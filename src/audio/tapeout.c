/* Copy to tape's sound: see tapeout.h. */
#include "tapeout.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define AHEAD_S 1.0                     /* kept queued in the stream */
#define PIECE 2048                      /* frames read from the program at a time */
#define DONE_S 0.01                     /* all handed over and less than this queued: played (the tail is silence,
                                           and a resampler may keep a few frames back) */

struct tapeout {
    SDL_AudioStream *stream;
    SDL_AudioDeviceID dev;
    tprog *prog;
    int rate;
    SDL_Thread *thread;
    SDL_AtomicInt quit;
    SDL_Mutex *mu;
    int64_t put;                        /* frames handed to the stream */
    int ended;                          /* the program is all in the stream */
    int failed;
    int done;                           /* it has all played: on_end was called */
    char err[200];
    void (*on_end)(void *ud);
    void *ud;
};

/* All of it handed over and (nearly) nothing left queued. Locked. */
static int played_out(tapeout *t, int queued)
{
    return t->ended && !t->failed && queued >= 0 && queued <= (int)(DONE_S * t->rate) * (int)sizeof(float);
}

static tapeout_tap_fn g_tap;
static void *g_tap_ud;

void tapeout_set_tap(tapeout_tap_fn fn, void *ud)
{
    g_tap = fn;
    g_tap_ud = ud;
}

static int SDLCALL feeder(void *ud)
{
    tapeout *t = ud;
    float buf[PIECE];
    int64_t ahead = (int64_t)(AHEAD_S * t->rate);
    while (!SDL_GetAtomicInt(&t->quit)) {
        SDL_LockMutex(t->mu);
        int done = t->ended || t->failed;
        int queued = SDL_GetAudioStreamQueued(t->stream);
        int fire = !t->done && played_out(t, queued);
        if (fire) t->done = 1;
        SDL_UnlockMutex(t->mu);
        if (fire && t->on_end) t->on_end(t->ud);       /* here, not in the UI: it comes when no frame is drawn too */
        if (done || queued < 0 || queued / (int)sizeof(float) >= ahead) {
            SDL_Delay(10);
            continue;
        }
        int64_t n = tprog_read(t->prog, buf, PIECE);
        SDL_LockMutex(t->mu);
        if (n < 0) {
            t->failed = 1;
            snprintf(t->err, sizeof t->err, "the sound could not be read (%s)", tc_strerror((int)n));
        } else if (n == 0) {
            t->ended = 1;
        }
        SDL_UnlockMutex(t->mu);
        if (n <= 0) {
            SDL_FlushAudioStream(t->stream);
            continue;
        }
        if (g_tap) g_tap(g_tap_ud, buf, n);
        /* put and counted under the lock, so that what played (put less what is queued) never
         * counts frames that are not in the stream yet */
        SDL_LockMutex(t->mu);
        if (SDL_PutAudioStreamData(t->stream, buf, (int)(n * (int64_t)sizeof(float)))) {
            t->put += n;
        } else {
            t->failed = 1;
            snprintf(t->err, sizeof t->err, "the sound could not go to the dock: %s", SDL_GetError());
        }
        SDL_UnlockMutex(t->mu);
    }
    return 0;
}

tapeout *tapeout_start(SDL_AudioDeviceID dev, tprog *prog, int rate, void (*on_end)(void *ud), void *ud, char *err,
                       size_t cap)
{
    if (err && cap) err[0] = 0;
    tapeout *t = calloc(1, sizeof *t);
    if (!t) {
        tprog_free(prog);
        if (err) snprintf(err, cap, "out of memory");
        return NULL;
    }
    t->prog = prog;
    t->rate = rate;
    t->dev = dev;
    t->on_end = on_end;
    t->ud = ud;
    t->mu = SDL_CreateMutex();
    SDL_AudioSpec spec = { SDL_AUDIO_F32, 1, rate };
    t->stream = dev ? SDL_OpenAudioDeviceStream(dev, &spec, NULL, NULL) : NULL;
    if (!t->stream || !t->mu) {
        if (err) snprintf(err, cap, "the dock's sound output could not be opened: %s", dev ? SDL_GetError() : "no device");
        tapeout_stop(t);
        return NULL;
    }
    SDL_SetAtomicInt(&t->quit, 0);
    t->thread = SDL_CreateThread(feeder, "tapeout", t);
    if (!t->thread) {
        if (err) snprintf(err, cap, "cannot start the sound: %s", SDL_GetError());
        tapeout_stop(t);
        return NULL;
    }
    SDL_ResumeAudioStreamDevice(t->stream);
    return t;
}

void tapeout_stop(tapeout *t)
{
    if (!t) return;
    SDL_SetAtomicInt(&t->quit, 1);
    if (t->thread) SDL_WaitThread(t->thread, NULL);
    if (t->stream) {
        SDL_PauseAudioStreamDevice(t->stream);
        SDL_ClearAudioStream(t->stream);
        SDL_DestroyAudioStream(t->stream);
    }
    tprog_free(t->prog);
    if (t->mu) SDL_DestroyMutex(t->mu);
    free(t);
}

int64_t tapeout_played(tapeout *t)
{
    if (!t) return 0;
    SDL_LockMutex(t->mu);
    int queued = SDL_GetAudioStreamQueued(t->stream);
    int64_t p = played_out(t, queued) ? t->put : t->put - (queued > 0 ? queued / (int64_t)sizeof(float) : 0);
    SDL_UnlockMutex(t->mu);
    return p < 0 ? 0 : p;
}

int tapeout_state(tapeout *t)
{
    if (!t) return -1;
    SDL_LockMutex(t->mu);
    int queued = SDL_GetAudioStreamQueued(t->stream);
    int s = t->failed ? -1 : played_out(t, queued) ? 1 : 0;
    SDL_UnlockMutex(t->mu);
    return s;
}

const char *tapeout_error(tapeout *t) { return t ? t->err : ""; }

SDL_AudioDeviceID tapeout_device(const tapeout *t) { return t ? t->dev : 0; }
