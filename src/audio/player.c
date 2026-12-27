#include "player.h"

#include "loudness.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "peaks.h"
#include "wav.h"

typedef struct {
    char *path;
    int64_t a, b;
    double start_s, start_frac;
    int paused;
    double speed;
    uint64_t gen;
} request;

typedef struct {
    request rq;                 /* path already freed */
    float *data;
    int64_t n;
    int rate, rc;
    float peaks[PLAYER_PEAKS];
} result;

struct player {
    SDL_AudioStream *stream;    /* NULL: no output device */
    int stream_rate;            /* input rate configured on the stream */
    SDL_AudioDeviceID dev;      /* 0 = the default */
    float gain;
    int blocked;                /* player_set_blocked: silent (gain 0) and nothing starts */
    double speed;               /* 0.5..2 */
    /* the audio being played; guarded by the stream lock, read by feed() */
    float *buf;
    int64_t n, fed;
    int rate;

    pl_state state;
    int64_t tag;
    float peaks[PLAYER_PEAKS];
    int has_peaks;
    char err[160];

    /* loader thread: latest request wins */
    SDL_Thread *thread;
    SDL_Mutex *mu;
    SDL_Condition *cv;
    int quit;
    request req;
    int has_req;
    result res;
    int has_res;
    uint64_t gen;
    Uint32 wake;
};

/* Audio thread, stream locked: tops the stream up from the buffer. */
static void SDLCALL feed(void *ud, SDL_AudioStream *s, int additional, int total)
{
    player *p = ud;
    (void)total;
    if (!p->buf || additional <= 0) return;
    int64_t want = (additional + 3) / 4;
    if (want < 1024) want = 1024;
    if (want > p->n - p->fed) want = p->n - p->fed;
    if (want <= 0) return;
    SDL_PutAudioStreamData(s, p->buf + p->fed, (int)(want * (int64_t)sizeof(float)));
    p->fed += want;
    if (p->fed >= p->n) SDL_FlushAudioStream(s);   /* the resampler holds back the tail otherwise */
}

static int SDLCALL loader(void *ud)
{
    player *p = ud;
    SDL_LockMutex(p->mu);
    for (;;) {
        while (!p->quit && !p->has_req) SDL_WaitCondition(p->cv, p->mu);
        if (p->quit) break;
        request rq = p->req;
        p->has_req = 0;
        SDL_UnlockMutex(p->mu);

        result r;
        memset(&r, 0, sizeof r);
        r.rq = rq;
        r.rc = rq.b < 0 ? wav_read(rq.path, &r.data, &r.n, &r.rate)
                        : wav_read_range(rq.path, rq.a, rq.b, &r.data, &r.n, &r.rate);
        if (r.rc == TC_OK) peaks_abs(r.data, r.n, PLAYER_PEAKS, r.peaks);
        free(rq.path);
        r.rq.path = NULL;

        SDL_LockMutex(p->mu);
        if (rq.gen == p->gen) {
            if (p->has_res) free(p->res.data);
            p->res = r;
            p->has_res = 1;
            if (p->wake) {
                SDL_Event ev;
                SDL_zero(ev);
                ev.type = p->wake;
                SDL_PushEvent(&ev);
            }
        } else {
            free(r.data);
        }
    }
    SDL_UnlockMutex(p->mu);
    return 0;
}

player *player_create(Uint32 wake_event)
{
    player *p = calloc(1, sizeof *p);
    if (!p) return NULL;
    p->wake = wake_event;
    p->gain = 1;
    p->speed = 1;
    p->mu = SDL_CreateMutex();
    p->cv = SDL_CreateCondition();
    if (p->mu && p->cv) p->thread = SDL_CreateThread(loader, "player-loader", p);
    if (!p->thread) {
        snprintf(p->err, sizeof p->err, "cannot start the loader: %s", SDL_GetError());
        return p;
    }
    SDL_AudioSpec spec = { SDL_AUDIO_F32, 1, 48000 };
    p->stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, feed, p);
    if (p->stream) p->stream_rate = spec.freq;
    else snprintf(p->err, sizeof p->err, "no audio output: %s", SDL_GetError());
    return p;
}

void player_destroy(player *p)
{
    if (!p) return;
    if (p->thread) {
        SDL_LockMutex(p->mu);
        p->quit = 1;
        SDL_SignalCondition(p->cv);
        SDL_UnlockMutex(p->mu);
        SDL_WaitThread(p->thread, NULL);
    }
    if (p->stream) SDL_DestroyAudioStream(p->stream);
    if (p->has_req) free(p->req.path);
    if (p->has_res) free(p->res.data);
    free(p->buf);
    SDL_DestroyCondition(p->cv);
    SDL_DestroyMutex(p->mu);
    free(p);
}

/* Silences the device and drops the current audio. */
static void drop_audio(player *p)
{
    if (p->stream) {
        SDL_PauseAudioStreamDevice(p->stream);
        SDL_LockAudioStream(p->stream);
        SDL_ClearAudioStream(p->stream);
    }
    free(p->buf);
    p->buf = NULL;
    p->n = p->fed = 0;
    if (p->stream) SDL_UnlockAudioStream(p->stream);
    p->has_peaks = 0;
}

void player_load(player *p, const player_src *src)
{
    drop_audio(p);
    p->tag = src->tag;
    if (!p->stream || !p->thread) { p->state = PL_ERROR; return; }
    char *path = malloc(strlen(src->path) + 1);
    if (!path) { p->state = PL_ERROR; snprintf(p->err, sizeof p->err, "out of memory"); return; }
    strcpy(path, src->path);
    p->state = PL_LOADING;
    SDL_LockMutex(p->mu);
    if (p->has_req) free(p->req.path);
    p->req = (request){ path, src->a, src->b, src->start_s, src->start_frac, src->paused,
                         src->speed > 0 ? src->speed : 1, ++p->gen };
    p->has_req = 1;
    SDL_SignalCondition(p->cv);
    SDL_UnlockMutex(p->mu);
}

void player_stop(player *p)
{
    drop_audio(p);
    if (p->mu) {
        SDL_LockMutex(p->mu);
        p->gen++;                       /* a load in flight is dropped */
        SDL_UnlockMutex(p->mu);
    }
    p->state = PL_IDLE;
}

static void install(player *p, result *r)
{
    if (r->rate != p->stream_rate) {
        SDL_AudioSpec spec = { SDL_AUDIO_F32, 1, r->rate };
        SDL_SetAudioStreamFormat(p->stream, &spec, NULL);
        p->stream_rate = r->rate;
    }
    int64_t start = r->rq.start_frac >= 0 ? (int64_t)(r->rq.start_frac * (double)r->n)
                                          : (int64_t)(r->rq.start_s * r->rate);
    if (start < 0) start = 0;
    if (start > r->n) start = r->n;
    SDL_LockAudioStream(p->stream);
    SDL_ClearAudioStream(p->stream);
    free(p->buf);
    p->buf = r->data;
    p->n = r->n;
    p->fed = start;
    p->rate = r->rate;
    SDL_UnlockAudioStream(p->stream);
    player_set_speed(p, r->rq.speed);
    memcpy(p->peaks, r->peaks, sizeof p->peaks);
    p->has_peaks = 1;
    if (r->rq.paused) {
        p->state = PL_PAUSED;
    } else {
        p->state = PL_PLAYING;
        SDL_ResumeAudioStreamDevice(p->stream);
    }
}

void player_update(player *p)
{
    result r;
    int got = 0;
    memset(&r, 0, sizeof r);
    if (p->mu) {
        SDL_LockMutex(p->mu);
        if (p->has_res) { r = p->res; p->has_res = 0; got = 1; }
        SDL_UnlockMutex(p->mu);
    }
    if (got) {
        if (r.rq.gen != p->gen || p->state != PL_LOADING) {
            free(r.data);
        } else if (r.rc != TC_OK) {
            free(r.data);
            p->state = PL_ERROR;
            snprintf(p->err, sizeof p->err, "cannot read the audio: %s", tc_strerror(r.rc));
        } else {
            install(p, &r);
        }
    }
    if (p->state == PL_PLAYING) {
        SDL_LockAudioStream(p->stream);
        int ended = p->fed >= p->n && SDL_GetAudioStreamQueued(p->stream) == 0;
        SDL_UnlockAudioStream(p->stream);
        if (ended) {
            SDL_PauseAudioStreamDevice(p->stream);
            p->state = PL_ENDED;
        }
    }
}

pl_state player_state(player *p) { return p->state; }
int64_t player_tag(const player *p) { return p->tag; }
const char *player_error(const player *p) { return p->err; }
const float *player_peaks(const player *p) { return p->has_peaks ? p->peaks : NULL; }
double player_len(const player *p) { return p->rate > 0 && p->buf ? (double)p->n / p->rate : 0; }

double player_pos(player *p)
{
    if (!p->stream || !p->buf || p->rate <= 0) return 0;
    SDL_LockAudioStream(p->stream);
    int64_t pos = p->fed - SDL_GetAudioStreamQueued(p->stream) / (int64_t)sizeof(float);
    SDL_UnlockAudioStream(p->stream);
    if (pos < 0) pos = 0;
    return (double)pos / p->rate;
}

void player_pause(player *p, int paused)
{
    if (!p->stream) return;
    if (paused && p->state == PL_PLAYING) {
        SDL_PauseAudioStreamDevice(p->stream);
        p->state = PL_PAUSED;
    } else if (!paused && (p->state == PL_PAUSED || p->state == PL_ENDED)) {
        if (p->state == PL_ENDED) player_seek(p, 0);
        SDL_ResumeAudioStreamDevice(p->stream);
        p->state = PL_PLAYING;
    }
}

void player_seek(player *p, double s)
{
    if (!p->stream || !p->buf) return;
    int64_t f = (int64_t)(s * p->rate);
    if (f < 0) f = 0;
    if (f > p->n) f = p->n;
    SDL_LockAudioStream(p->stream);
    SDL_ClearAudioStream(p->stream);
    p->fed = f;
    SDL_UnlockAudioStream(p->stream);
    if (p->state == PL_ENDED && f < p->n) p->state = PL_PAUSED;
}

void player_set_volume(player *p, int volume)
{
    if (volume < 0) volume = 0;
    if (volume > 100) volume = 100;
    float g = (float)volume / 100.0f;
    p->gain = g * g;                /* closer to perceived loudness */
    if (p->stream) SDL_SetAudioStreamGain(p->stream, p->blocked ? 0.0f : p->gain);
}

void player_set_blocked(player *p, int on)
{
    if (!p) return;
    p->blocked = on != 0;
    if (on) player_pause(p, 1);
    if (p->stream) SDL_SetAudioStreamGain(p->stream, p->blocked ? 0.0f : p->gain);
}

int player_blocked(const player *p) { return p && p->blocked; }

void player_set_speed(player *p, double speed)
{
    if (!(speed >= 0.5)) speed = 0.5;
    if (speed > 2) speed = 2;
    p->speed = speed;
    if (p->stream) SDL_SetAudioStreamFrequencyRatio(p->stream, (float)speed);
}

double player_speed(const player *p) { return p->speed; }

int player_set_device(player *p, SDL_AudioDeviceID dev)
{
    if (dev == p->dev && p->stream) return 0;
    SDL_AudioSpec spec = { SDL_AUDIO_F32, 1, p->stream_rate > 0 ? p->stream_rate : 48000 };
    SDL_AudioStream *ns = SDL_OpenAudioDeviceStream(dev ? dev : SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, feed, p);
    if (!ns) return -1;
    SDL_SetAudioStreamGain(ns, p->blocked ? 0.0f : p->gain);
    SDL_SetAudioStreamFrequencyRatio(ns, (float)p->speed);
    SDL_AudioStream *old = p->stream;
    int64_t pos = 0;
    if (old) {
        SDL_PauseAudioStreamDevice(old);
        SDL_LockAudioStream(old);
        pos = p->fed - SDL_GetAudioStreamQueued(old) / (int64_t)sizeof(float);
        SDL_UnlockAudioStream(old);
        SDL_DestroyAudioStream(old);        /* no callback runs after this */
    }
    if (pos < 0) pos = 0;
    SDL_LockAudioStream(ns);
    if (p->buf && pos <= p->n) p->fed = pos;
    p->stream = ns;
    p->stream_rate = spec.freq;
    SDL_UnlockAudioStream(ns);
    p->dev = dev;
    if (p->state == PL_PLAYING) SDL_ResumeAudioStreamDevice(ns);
    return 0;
}

float player_level_db(player *p)
{
    if (p->state != PL_PLAYING || !p->buf || p->rate <= 0) return -200;
    double pos = player_pos(p);
    int64_t b = (int64_t)(pos * p->rate), a = b - p->rate / 20;
    if (a < 0) a = 0;
    if (b > p->n) b = p->n;
    float pk = 0;
    for (int64_t i = a; i < b; i++) {
        float v = p->buf[i] < 0 ? -p->buf[i] : p->buf[i];
        if (v > pk) pk = v;
    }
    pk *= p->gain;
    return pk > 0 ? 20.0f * log10f(pk) : -200;
}

float player_lufs_short(player *p)
{
    if (p->state != PL_PLAYING || !p->buf || p->rate <= 0) return -200;
    int64_t b = (int64_t)(player_pos(p) * p->rate), a = b - 3 * (int64_t)p->rate;
    if (a < 0) a = 0;
    if (b > p->n) b = p->n;
    if (b - a < p->rate / 10) return -200;
    double l = lufs_window(p->buf + a, b - a, p->rate);
    if (l <= LUFS_NONE || p->gain <= 0) return -200;
    return (float)(l + 20.0 * log10(p->gain));
}

float player_rms_db(player *p)
{
    if (p->state != PL_PLAYING || !p->buf || p->rate <= 0) return -200;
    double pos = player_pos(p);
    int64_t b = (int64_t)(pos * p->rate), a = b - p->rate / 20;
    if (a < 0) a = 0;
    if (b > p->n) b = p->n;
    if (b <= a) return -200;
    double sq = 0;
    for (int64_t i = a; i < b; i++) sq += (double)p->buf[i] * p->buf[i];
    sq = sq / (double)(b - a) * (double)p->gain * p->gain;
    return sq > 0 ? (float)(10.0 * log10(sq)) : -200;
}
