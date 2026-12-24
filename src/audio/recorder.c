#include "recorder.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "loudness.h"
#include "wav.h"

#define RING (1u << 21)             /* writer ring: ~43 s at 48 kHz */
#define HIST (REC_PREROLL + REC_BLOCK)
#define CLIP 0.999f                 /* this close to full scale counts as clipped */
#define SILENT_DB (-200.0f)
#define MAX_IN_CH 8                 /* SDL's most */
#define CH_FLOOR 1e-10              /* mean square of -100 dBFS: below it a side is silent */

_Static_assert(REC_SETTLE % REC_BLOCK == 0, "the settle time is whole meter blocks");

struct recorder {
    SDL_Mutex *mu;                  /* guards everything below except the writer side */
    SDL_AudioStream *in;            /* capture stream, NULL without a device */
    SDL_AudioDeviceID dev, logical;
    SDL_AudioStream *out;           /* play-through */
    SDL_AudioDeviceID out_dev;      /* its device, 0 = the default */
    int out_volume;
    rec_tap_fn tap;
    void *tap_ud;

    rec_state state;
    int autostop;
    int autostop_s;                 /* the silence that ends it, seconds */
    int bits;                       /* of the next file: 16 or 24 */
    int64_t frames, fed, dropped;
    int64_t keep;                   /* after an auto-stop: frames to keep, else -1 */
    int frozen;                     /* auto-stop fired: write nothing more */
    int autostopped, heard, clipped, clips, blk_clip;
    float peak_db;
    double avg_ms;                  /* mean square of the sound, ~3 s average */
    int64_t silent;
    Uint64 (*clock)(void *);        /* watchdog clock, NULL = SDL_GetTicks */
    void *clock_ud;
    Uint64 last_ms;                 /* when samples last arrived (or the open) */

    /* the block being measured */
    int blk_n;
    float blk_peak;
    double blk_sq;
    float level_db, hold_db, rms_db;
    int hold_age;
    float trend[REC_TREND], trend_cur;
    int trend_n;

    /* the last HIST samples, for the pre-roll */
    float hist[HIST];
    int hist_pos, hist_fill;
    /* the newest REC_RECENT samples (the analysers), and the blocks as measured */
    float recent[REC_RECENT];
    int recent_pos, recent_fill;
    lufs_kw kw;
    double blk_k, blk_sum;          /* the block in progress: K-weighted sum of squares, sum */
    rec_block blocks[REC_BLOCKS_KEPT];
    int64_t n_blocks;
    int drops;
    int device_frames;

    /* stereo input: collected a meter block at a time, then reduced to mono */
    int in_ch;                      /* channels the capture stream delivers, 0 = no device */
    int ch_mode;                    /* REC_CH_* */
    int ch_use;                     /* REC_CH_LEFT, _RIGHT or _BOTH: the reduction in use */
    int ch_fixed;                   /* Auto chose for this recording */
    rec_dc dc[2];                   /* the device's sides, capture thread only */
    int64_t ch_at;
    float st_buf[2 * REC_BLOCK];
    int st_n;
    float st_mono[REC_BLOCK];
    double ch_sq[2][REC_CH_WIN];    /* sum of squares per side and block, the last second */
    int ch_len[REC_CH_WIN];         /* frames of each */
    int ch_pos, ch_n;

    /* writer: single producer (feed, under mu) and single consumer (thread) */
    float *ring;
    SDL_AtomicU32 wpos, rpos;
    SDL_AtomicInt quit, failed;
    SDL_AtomicInt saved;            /* frames the header says (the writer's) */
    SDL_Semaphore *sem;
    SDL_Thread *thread;
    wav_writer *w;
};

static float to_db(double v) { return v > 0 ? (float)(20.0 * log10(v)) : SILENT_DB; }

static Uint64 now_ms(recorder *r) { return r->clock ? r->clock(r->clock_ud) : SDL_GetTicks(); }

/* ---- writer thread ---- */

static int SDLCALL writer_main(void *ud)
{
    recorder *r = ud;
    for (;;) {
        Uint32 rd = SDL_GetAtomicU32(&r->rpos), avail = SDL_GetAtomicU32(&r->wpos) - rd;
        if (!avail) {
            if (SDL_GetAtomicInt(&r->quit)) break;
            SDL_WaitSemaphoreTimeout(r->sem, 100);
            continue;
        }
        Uint32 off = rd & (RING - 1), k = avail < RING - off ? avail : RING - off;
        if (!SDL_GetAtomicInt(&r->failed) && wav_writer_append(r->w, r->ring + off, k) != TC_OK)
            SDL_SetAtomicInt(&r->failed, 1);
        SDL_SetAtomicInt(&r->saved, (int)wav_writer_patched(r->w));
        SDL_SetAtomicU32(&r->rpos, rd + k);
    }
    return 0;
}

/* Hands samples to the writer (mu held). Drops what does not fit. */
static void push(recorder *r, const float *x, int64_t n)
{
    Uint32 w = SDL_GetAtomicU32(&r->wpos), space = RING - (w - SDL_GetAtomicU32(&r->rpos));
    if (n > (int64_t)space) {
        r->dropped += n - space;
        r->drops++;
        n = space;
    }
    for (int64_t done = 0; done < n;) {
        Uint32 off = (w + (Uint32)done) & (RING - 1);
        int64_t k = n - done < (int64_t)(RING - off) ? n - done : (int64_t)(RING - off);
        memcpy(r->ring + off, x + done, (size_t)k * sizeof *x);
        done += k;
    }
    SDL_SetAtomicU32(&r->wpos, w + (Uint32)n);
    if (r->tap && n) r->tap(r->tap_ud, x, n, r->frames);
    r->frames += n;
    if (n) SDL_SignalSemaphore(r->sem);
}

/* ---- metering ---- */

static void reset_meter(recorder *r)
{
    r->blk_n = 0;
    r->blk_peak = 0;
    r->blk_sq = 0;
    r->blk_k = r->blk_sum = 0;
    lufs_kw_init(&r->kw, REC_RATE);
    r->recent_pos = r->recent_fill = 0;
    r->n_blocks = 0;
    r->level_db = r->hold_db = r->rms_db = SILENT_DB;
    r->hold_age = 0;
    for (int i = 0; i < REC_TREND; i++) r->trend[i] = SILENT_DB;
    r->trend_cur = SILENT_DB;
    r->trend_n = 0;
    r->hist_pos = r->hist_fill = 0;
    r->clipped = r->clips = r->blk_clip = 0;
    r->peak_db = SILENT_DB;
    r->avg_ms = 0;
    r->st_n = 0;
    r->ch_pos = r->ch_n = 0;
    r->ch_fixed = 0;
    r->ch_at = 0;
    r->ch_use = r->ch_mode == REC_CH_AUTO ? REC_CH_BOTH : r->ch_mode;
}

/* settled: the block lies after the REC_SETTLE frames that follow the open. */
static void end_block(recorder *r, int settled)
{
    if (!settled) {
        r->blk_n = 0;
        r->blk_clip = 0;
        r->blk_k = r->blk_sum = 0;
        return;
    }
    float pk = to_db(r->blk_peak);
    float rms = r->blk_sq > 0 ? (float)(10.0 * log10(r->blk_sq / REC_BLOCK)) : SILENT_DB;
    {
        rec_block *b = &r->blocks[r->n_blocks % REC_BLOCKS_KEPT];
        b->peak_db = pk;
        b->rms_db = rms;
        b->kms = (float)(r->blk_k / REC_BLOCK);
        b->mean = (float)(r->blk_sum / REC_BLOCK);
        b->recorded = r->state == REC_RECORDING && !r->frozen;
        b->frame = r->frames;           /* an armed start pushes the pre-roll below: fixed up there */
        r->n_blocks++;
        r->blk_k = r->blk_sum = 0;
    }
    r->level_db = pk;
    r->rms_db = rms;
    if (pk > r->peak_db) r->peak_db = pk;
    if (r->blk_clip) r->clips++;
    r->blk_clip = 0;
    if (rms >= REC_SILENCE_DB) r->avg_ms += (r->blk_sq / REC_BLOCK - r->avg_ms) / 60;   /* 60 blocks: 3 s */
    if (pk >= r->hold_db || ++r->hold_age >= REC_HOLD_BLOCKS) {
        r->hold_db = pk;
        r->hold_age = 0;
    }
    if (pk > r->trend_cur) r->trend_cur = pk;
    if (++r->trend_n == REC_TREND_BLOCKS) {
        memmove(r->trend, r->trend + 1, (REC_TREND - 1) * sizeof *r->trend);
        r->trend[REC_TREND - 1] = r->trend_cur;
        r->trend_cur = SILENT_DB;
        r->trend_n = 0;
    }

    if (r->state == REC_ARMED && pk > REC_SOUND_DB) {
        /* start with the pre-roll and this block, oldest first */
        int start = (r->hist_pos - r->hist_fill + HIST) % HIST, first = HIST - start;
        if (first > r->hist_fill) first = r->hist_fill;
        push(r, r->hist + start, first);
        push(r, r->hist, r->hist_fill - first);
        r->state = REC_RECORDING;
        r->heard = 1;
        r->silent = 0;
        r->blocks[(r->n_blocks - 1) % REC_BLOCKS_KEPT].frame = r->frames;
        r->blocks[(r->n_blocks - 1) % REC_BLOCKS_KEPT].recorded = 1;
    } else if (r->state == REC_RECORDING && !r->frozen) {
        if (pk > REC_SOUND_DB) r->heard = 1;
        r->silent = rms < REC_SILENCE_DB ? r->silent + REC_BLOCK : 0;
        if (r->autostop && r->heard && r->silent >= (int64_t)r->autostop_s * REC_RATE) {
            r->frozen = 1;
            r->autostopped = 1;
            r->keep = r->frames - r->silent + (int64_t)REC_TAIL_S * REC_RATE;
        }
    }
    r->blk_n = 0;
    r->blk_peak = 0;
    r->blk_sq = 0;
}

/* Mono samples into the meter, the file and the play-through (mu held, not off). */
static void feed_locked(recorder *r, const float *x, int64_t n)
{
    int64_t at = r->fed;            /* frames since the open, before this call */
    r->fed += n;
    r->last_ms = now_ms(r);
    if (r->out) {
        /* keep the speakers within a quarter second of the input */
        if (SDL_GetAudioStreamQueued(r->out) > REC_RATE / 4 * (int)sizeof(float)) SDL_ClearAudioStream(r->out);
        SDL_PutAudioStreamData(r->out, x, (int)(n * (int64_t)sizeof(float)));
    }
    for (int64_t i = 0; i < n;) {
        int64_t k = n - i < REC_BLOCK - r->blk_n ? n - i : REC_BLOCK - r->blk_n;
        const float *p = x + i;
        /* blocks start at the open and REC_SETTLE is whole blocks: a block is
         * either settled or not */
        int settled = at + i - r->blk_n >= REC_SETTLE;
        for (int64_t j = 0; j < k; j++) {
            float v = p[j], a = fabsf(v);
            if (settled) {
                if (a > r->blk_peak) r->blk_peak = a;
                r->blk_sq += (double)v * v;
                float kv = lufs_kw_run(&r->kw, v);
                r->blk_k += (double)kv * kv;
                r->blk_sum += v;
                if (a >= CLIP) r->clipped = r->blk_clip = 1;
            }
            r->hist[r->hist_pos] = v;
            r->hist_pos = (r->hist_pos + 1) % HIST;
            if (r->hist_fill < HIST) r->hist_fill++;
            r->recent[r->recent_pos] = v;
            r->recent_pos = (r->recent_pos + 1) % REC_RECENT;
            if (r->recent_fill < REC_RECENT) r->recent_fill++;
        }
        if (r->state == REC_RECORDING && !r->frozen) push(r, p, k);
        r->blk_n += (int)k;
        i += k;
        if (r->blk_n == REC_BLOCK) end_block(r, settled);
    }
}

void recorder_feed(recorder *r, const float *x, int64_t n)
{
    if (!r || !x || n <= 0) return;
    SDL_LockMutex(r->mu);
    if (r->state != REC_OFF) feed_locked(r, x, n);
    SDL_UnlockMutex(r->mu);
}

/* ---- channels ---- */

/* What Auto picks from the last second: one side if the other is at least
 * REC_CH_DEAD_DB quieter, else both (also when both are silent). */
static int ch_auto(const recorder *r)
{
    double s[2] = { 0, 0 }, len = 0;
    for (int i = 0; i < r->ch_n; i++) {
        s[0] += r->ch_sq[0][i];
        s[1] += r->ch_sq[1][i];
        len += r->ch_len[i];
    }
    if (len <= 0) return REC_CH_BOTH;
    double l = fmax(s[0] / len, CH_FLOOR), rt = fmax(s[1] / len, CH_FLOOR), k = pow(10, REC_CH_DEAD_DB / 10.0);
    if (l >= k * rt) return REC_CH_LEFT;
    if (rt >= k * l) return REC_CH_RIGHT;
    /* a side already in use is kept until the other comes within
     * REC_CH_KEEP_DB of it, so an input near the line does not flip */
    double kk = pow(10, REC_CH_KEEP_DB / 10.0);
    if (r->ch_use == REC_CH_LEFT && l >= kk * rt) return REC_CH_LEFT;
    if (r->ch_use == REC_CH_RIGHT && rt >= kk * l) return REC_CH_RIGHT;
    return REC_CH_BOTH;
}

/* The collected stereo frames (n) to mono and on (mu held). whole: they end a
 * meter block, so they also go into Auto's second and may decide a recording;
 * else they are what is left at a pause, start or stop. */
static void st_block(recorder *r, int n, int whole)
{
    const float *x = r->st_buf;
    int fix = 0;
    if (whole) {
        int settled = r->fed - r->blk_n >= REC_SETTLE;      /* as the meter's block */
        double sq[2] = { 0, 0 };
        float pk = 0;
        for (int i = 0; i < 2 * n; i++) {
            float v = x[i];
            sq[i & 1] += (double)v * v;
            if (fabsf(v) > pk) pk = fabsf(v);
        }
        if (settled) {
            r->ch_sq[0][r->ch_pos] = sq[0];
            r->ch_sq[1][r->ch_pos] = sq[1];
            r->ch_len[r->ch_pos] = n;
            r->ch_pos = (r->ch_pos + 1) % REC_CH_WIN;
            if (r->ch_n < REC_CH_WIN) r->ch_n++;
        }
        if (r->ch_mode == REC_CH_AUTO && !r->ch_fixed) {
            r->ch_use = ch_auto(r);
            /* the first sound of a recording decides, with this block in view */
            int rec = (r->state == REC_ARMED || r->state == REC_RECORDING) && !r->frozen;
            if (rec && settled && to_db(pk) > REC_SOUND_DB) r->ch_fixed = fix = 1;
        }
    }
    float *y = r->st_mono;
    if (r->ch_use == REC_CH_LEFT) for (int i = 0; i < n; i++) y[i] = x[2 * i];
    else if (r->ch_use == REC_CH_RIGHT) for (int i = 0; i < n; i++) y[i] = x[2 * i + 1];
    else for (int i = 0; i < n; i++) y[i] = 0.5f * (x[2 * i] + x[2 * i + 1]);
    rec_state was = r->state;
    int64_t before = r->frames;
    feed_locked(r, y, n);
    /* where the block is in the file: after the pre-roll if it started the recording */
    if (fix) r->ch_at = was == REC_ARMED && r->state == REC_RECORDING ? r->frames - n : before;
}

/* Hands on what is collected of a block (mu held). */
static void st_flush(recorder *r)
{
    if (r->st_n && r->state != REC_OFF) st_block(r, r->st_n, 0);
    r->st_n = 0;
}

void recorder_feed_stereo(recorder *r, const float *lr, int64_t frames)
{
    if (!r || !lr || frames <= 0) return;
    SDL_LockMutex(r->mu);
    if (r->state == REC_OFF) { SDL_UnlockMutex(r->mu); return; }
    r->last_ms = now_ms(r);
    for (int64_t i = 0; i < frames;) {
        int64_t need = REC_BLOCK - r->blk_n - r->st_n;        /* to the end of the meter's block */
        if (need <= 0) {                                       /* mono was fed in between */
            st_flush(r);
            continue;
        }
        int64_t k = frames - i < need ? frames - i : need;
        memcpy(r->st_buf + 2 * r->st_n, lr + 2 * i, (size_t)k * 2 * sizeof *lr);
        r->st_n += (int)k;
        i += k;
        if (r->blk_n + r->st_n == REC_BLOCK) {
            st_block(r, r->st_n, 1);
            r->st_n = 0;
        }
    }
    SDL_UnlockMutex(r->mu);
}

void recorder_set_channel(recorder *r, int mode)
{
    if (!r) return;
    if (mode < 0 || mode >= REC_CH_COUNT) mode = REC_CH_AUTO;
    SDL_LockMutex(r->mu);
    r->ch_mode = mode;
    if (mode != REC_CH_AUTO) {
        r->ch_use = mode;
        r->ch_fixed = 0;
    } else if (!r->ch_fixed) {
        r->ch_use = ch_auto(r);
    }
    SDL_UnlockMutex(r->mu);
}

/* ---- device ---- */

void rec_dc_block(rec_dc *d, float *x, int n, int stride)
{
    /* one pole, one zero: y = x - x1 + k y1, -3 dB at REC_DC_HZ */
    const double k = exp(-2.0 * 3.14159265358979323846 * REC_DC_HZ / REC_RATE);
    if (!d || !x || n <= 0) return;
    if (!d->primed) {               /* start on the offset: no step at the open */
        d->x1 = x[0];
        d->y1 = 0;
        d->primed = 1;
    }
    double x1 = d->x1, y1 = d->y1;
    for (int i = 0; i < n; i++) {
        double v = x[(size_t)i * (size_t)stride];
        y1 = v - x1 + k * y1;
        x1 = v;
        x[(size_t)i * (size_t)stride] = (float)y1;
    }
    d->x1 = x1;
    d->y1 = y1;
}

static void SDLCALL capture_cb(void *ud, SDL_AudioStream *s, int additional, int total)
{
    recorder *r = ud;
    float buf[2048];
    int got, ch = r->in_ch, fsz = ch * (int)sizeof(float);
    (void)additional;
    (void)total;
    if (ch < 1) return;                 /* set before the stream exists: cannot happen */
    while ((got = SDL_GetAudioStreamData(s, buf, (int)sizeof buf / fsz * fsz)) > 0) {
        int n = got / fsz;
        /* a converter's constant offset is not sound: it would read as level,
         * hold off the auto-stop and pass a dead side for the live one */
        if (ch == 1) {
            rec_dc_block(&r->dc[0], buf, n, 1);
            recorder_feed(r, buf, n);
            continue;
        }
        if (ch > 2)                     /* the first two channels, in place */
            for (int i = 0; i < n; i++) {
                buf[2 * i] = buf[ch * i];
                buf[2 * i + 1] = buf[ch * i + 1];
            }
        rec_dc_block(&r->dc[0], buf, n, 2);
        rec_dc_block(&r->dc[1], buf + 1, n, 2);
        recorder_feed_stereo(r, buf, n);
    }
}

recorder *recorder_create(void)
{
    recorder *r = calloc(1, sizeof *r);
    if (!r) return NULL;
    r->autostop_s = REC_AUTOSTOP_S;
    r->mu = SDL_CreateMutex();
    r->ring = malloc(RING * sizeof *r->ring);
    if (!r->mu || !r->ring) {
        SDL_DestroyMutex(r->mu);
        free(r->ring);
        free(r);
        return NULL;
    }
    r->keep = -1;
    r->bits = REC_BITS;
    reset_meter(r);
    return r;
}

void recorder_destroy(recorder *r)
{
    if (!r) return;
    recorder_close(r);
    recorder_set_playthrough(r, 0, 0);
    SDL_DestroyMutex(r->mu);
    free(r->ring);
    free(r);
}

int recorder_open(recorder *r, SDL_AudioDeviceID dev)
{
    recorder_close(r);
    SDL_LockMutex(r->mu);
    reset_meter(r);
    r->fed = 0;
    r->frames = 0;
    r->state = REC_MONITORING;
    r->last_ms = now_ms(r);
    r->in_ch = 0;
    r->device_frames = 0;
    SDL_UnlockMutex(r->mu);
    if (!dev) return 0;

    /* the device's own channels (stereo if it does not say): SDL would mix more
     * than two down, and the first two are wanted as they are */
    SDL_AudioSpec ds;
    int ch = 2, dev_frames = 0;
    if (SDL_GetAudioDeviceFormat(dev, &ds, &dev_frames) && ds.channels >= 1)
        ch = ds.channels > MAX_IN_CH ? MAX_IN_CH : ds.channels;
    SDL_LockMutex(r->mu);
    memset(r->dc, 0, sizeof r->dc);
    r->in_ch = ch;                          /* before any callback */
    r->device_frames = dev_frames > 0 ? dev_frames : 0;
    SDL_UnlockMutex(r->mu);
    SDL_AudioSpec spec = { SDL_AUDIO_F32, ch, REC_RATE };
    SDL_AudioStream *in = SDL_OpenAudioDeviceStream(dev, &spec, capture_cb, r);
    if (!in) {
        SDL_LockMutex(r->mu);
        r->state = REC_OFF;
        r->in_ch = 0;
        SDL_UnlockMutex(r->mu);
        return -1;
    }
    r->in = in;
    r->dev = dev;
    r->logical = SDL_GetAudioStreamDevice(in);
    SDL_ResumeAudioStreamDevice(in);
    return 0;
}

void recorder_close(recorder *r)
{
    if (!r) return;
    int64_t f;
    recorder_stop(r, &f);
    SDL_LockMutex(r->mu);
    r->state = REC_OFF;
    r->frames = 0;                          /* the last recording's length is not the next one's */
    SDL_AudioStream *in = r->in;
    r->in = NULL;
    r->dev = r->logical = 0;
    r->st_n = 0;
    SDL_UnlockMutex(r->mu);
    if (in) SDL_DestroyAudioStream(in);    /* waits for a running callback: mu not held */
}

int recorder_is_device(const recorder *r, SDL_AudioDeviceID id)
{
    return r && id && r->in && (id == r->dev || id == r->logical);
}

void recorder_set_autostop(recorder *r, int on)
{
    SDL_LockMutex(r->mu);
    r->autostop = on;
    SDL_UnlockMutex(r->mu);
}

void recorder_set_autostop_s(recorder *r, int seconds)
{
    SDL_LockMutex(r->mu);
    r->autostop_s = seconds > REC_TAIL_S ? seconds : REC_AUTOSTOP_S;
    SDL_UnlockMutex(r->mu);
}

void recorder_set_bits(recorder *r, int bits)
{
    SDL_LockMutex(r->mu);
    r->bits = bits == 16 || bits == 24 ? bits : REC_BITS;
    SDL_UnlockMutex(r->mu);
}

void recorder_set_playthrough(recorder *r, int on, int volume)
{
    SDL_LockMutex(r->mu);
    SDL_AudioStream *old = on ? NULL : r->out;
    if (!on) r->out = NULL;
    int need = on && !r->out;
    SDL_UnlockMutex(r->mu);
    if (old) SDL_DestroyAudioStream(old);
    if (need) {
        SDL_AudioSpec spec = { SDL_AUDIO_F32, 1, REC_RATE };
        SDL_AudioStream *s = SDL_OpenAudioDeviceStream(r->out_dev ? r->out_dev : SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK,
                                                       &spec, NULL, NULL);
        if (!s) return;                     /* no output: recording goes on without it */
        SDL_ResumeAudioStreamDevice(s);
        SDL_LockMutex(r->mu);
        r->out = s;
        SDL_UnlockMutex(r->mu);
    }
    r->out_volume = volume;
    if (on && r->out) {
        float g = (float)(volume < 0 ? 0 : volume > 100 ? 100 : volume) / 100.0f;
        SDL_SetAudioStreamGain(r->out, g * g);
    }
}

void recorder_set_output(recorder *r, SDL_AudioDeviceID dev)
{
    if (r->out_dev == dev) return;
    r->out_dev = dev;
    SDL_LockMutex(r->mu);
    int on = r->out != NULL;
    SDL_UnlockMutex(r->mu);
    if (on) {                               /* move the play-through to the new device */
        int vol = r->out_volume;
        recorder_set_playthrough(r, 0, vol);
        recorder_set_playthrough(r, 1, vol);
    }
}

void recorder_set_tap(recorder *r, rec_tap_fn fn, void *ud)
{
    SDL_LockMutex(r->mu);
    r->tap = fn;
    r->tap_ud = ud;
    SDL_UnlockMutex(r->mu);
}

/* ---- recording ---- */

int recorder_start(recorder *r, const char *path, int wait_for_sound)
{
    if (!r || !path) return -1;
    SDL_LockMutex(r->mu);
    int ok = r->state == REC_MONITORING, bits = r->bits;
    SDL_UnlockMutex(r->mu);
    if (!ok) return -1;
    if (wav_writer_open_bits(path, REC_RATE, bits, &r->w) != TC_OK) {
        SDL_SetError("cannot create %s", path);
        return -1;
    }
    wav_writer_set_sync(r->w, 1);       /* a recording is on the disk every 2 s: a crash loses at most that */
    SDL_SetAtomicU32(&r->wpos, 0);
    SDL_SetAtomicU32(&r->rpos, 0);
    SDL_SetAtomicInt(&r->quit, 0);
    SDL_SetAtomicInt(&r->failed, 0);
    SDL_SetAtomicInt(&r->saved, 0);
    r->sem = SDL_CreateSemaphore(0);
    r->thread = r->sem ? SDL_CreateThread(writer_main, "recwriter", r) : NULL;
    if (!r->thread) {
        SDL_DestroySemaphore(r->sem);
        r->sem = NULL;
        wav_writer_close(r->w);
        r->w = NULL;
        return -1;
    }
    SDL_LockMutex(r->mu);
    st_flush(r);                            /* what came before is not recorded */
    r->frames = r->dropped = r->silent = 0;
    r->drops = 0;
    r->keep = -1;
    r->frozen = r->autostopped = r->heard = r->clipped = r->clips = 0;
    r->peak_db = SILENT_DB;
    r->ch_fixed = 0;
    r->ch_at = 0;
    r->state = wait_for_sound ? REC_ARMED : REC_RECORDING;
    SDL_UnlockMutex(r->mu);
    return 0;
}

void recorder_pause(recorder *r, int paused)
{
    SDL_LockMutex(r->mu);
    if (r->state == REC_RECORDING || r->state == REC_PAUSED) st_flush(r);
    if (paused && r->state == REC_RECORDING) r->state = REC_PAUSED;
    else if (!paused && r->state == REC_PAUSED) r->state = REC_RECORDING;
    SDL_UnlockMutex(r->mu);
}

int recorder_stop(recorder *r, int64_t *frames)
{
    SDL_LockMutex(r->mu);
    int active = r->state == REC_ARMED || r->state == REC_RECORDING || r->state == REC_PAUSED;
    if (active) {
        st_flush(r);                        /* the last few stereo frames are recorded too */
        r->state = REC_MONITORING;          /* feed writes nothing from here on */
        r->ch_fixed = 0;                    /* Auto follows the input again */
    }
    int64_t keep = r->keep;
    SDL_UnlockMutex(r->mu);
    if (!active || !r->w) return -1;

    SDL_SetAtomicInt(&r->quit, 1);
    SDL_SignalSemaphore(r->sem);
    SDL_WaitThread(r->thread, NULL);       /* drains the ring first */
    r->thread = NULL;
    SDL_DestroySemaphore(r->sem);
    r->sem = NULL;

    int rc = SDL_GetAtomicInt(&r->failed) ? -1 : 0;
    if (keep >= 0 && wav_writer_truncate(r->w, keep) != TC_OK) rc = -1;
    int64_t n = wav_writer_frames(r->w);
    if (wav_writer_close(r->w) != TC_OK) rc = -1;
    r->w = NULL;
    SDL_LockMutex(r->mu);
    r->frames = n;
    r->keep = -1;
    r->frozen = 0;
    SDL_UnlockMutex(r->mu);
    if (frames) *frames = n;
    return rc;
}

int64_t recorder_backlog(recorder *r)
{
    return (int64_t)(Uint32)(SDL_GetAtomicU32(&r->wpos) - SDL_GetAtomicU32(&r->rpos));
}

void recorder_status(recorder *r, rec_status *st)
{
    SDL_LockMutex(r->mu);
    st->state = r->state;
    st->frames = r->frozen && r->keep >= 0 ? r->keep : r->frames;
    st->level_db = r->level_db;
    st->hold_db = r->hold_db;
    st->rms_db = r->rms_db;
    st->clipped = r->clipped;
    st->clips = r->clips;
    st->peak_db = r->peak_db;
    st->avg_db = r->avg_ms > 0 ? (float)(10.0 * log10(r->avg_ms)) : SILENT_DB;
    memcpy(st->trend, r->trend, sizeof st->trend);
    st->heard = r->heard;
    st->silent = r->silent;
    st->autostopped = r->autostopped;
    st->dropped = r->dropped;
    st->fed = r->fed;
    st->stalled = r->state != REC_OFF && now_ms(r) - r->last_ms >= REC_STALL_MS;
    st->channels = r->in ? (r->in_ch >= 2 ? 2 : r->in_ch) : 0;
    st->channel = r->ch_use;
    st->channel_fixed = r->ch_fixed;
    st->channel_at = r->ch_at;
    st->drops = r->drops;
    st->device_frames = r->in ? r->device_frames : 0;
    st->blocks = r->n_blocks;
    SDL_UnlockMutex(r->mu);
    st->failed = SDL_GetAtomicInt(&r->failed);
    st->saved_frames = st->state == REC_OFF || st->state == REC_MONITORING ? 0 : SDL_GetAtomicInt(&r->saved);
    st->backlog = recorder_backlog(r);
}

int recorder_blocks(recorder *r, int64_t from, rec_block *out, int max, int64_t *next)
{
    SDL_LockMutex(r->mu);
    int64_t end = r->n_blocks, first = end - REC_BLOCKS_KEPT;
    if (first < 0) first = 0;
    if (from > first) first = from;
    if (end - first > max) first = end - max;
    int n = 0;
    for (int64_t b = first; b < end; b++) out[n++] = r->blocks[b % REC_BLOCKS_KEPT];
    SDL_UnlockMutex(r->mu);
    if (next) *next = end;
    return n;
}

int recorder_recent(recorder *r, float *out, int n)
{
    if (n <= 0 || n > REC_RECENT) return 0;
    SDL_LockMutex(r->mu);
    int ok = r->recent_fill >= n;
    if (ok) {
        int start = (r->recent_pos - n + REC_RECENT) % REC_RECENT, first = REC_RECENT - start;
        if (first > n) first = n;
        memcpy(out, r->recent + start, (size_t)first * sizeof *out);
        memcpy(out + first, r->recent, (size_t)(n - first) * sizeof *out);
    }
    SDL_UnlockMutex(r->mu);
    return ok ? n : 0;
}

void recorder_set_clock(recorder *r, Uint64 (*now)(void *ud), void *ud)
{
    SDL_LockMutex(r->mu);
    r->clock = now;
    r->clock_ud = ud;
    r->last_ms = now_ms(r);
    SDL_UnlockMutex(r->mu);
}
