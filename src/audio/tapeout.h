/* Copy to tape's sound: a program (tapeprog.h) played on one SDL playback device, the dock's, and
 * nowhere else. A thread of its own reads the program ahead (files too) and keeps about a second of
 * it queued in an SDL audio stream bound to the device; what the device has taken from the stream
 * is what has played. Nothing waits on the audio thread, and the UI never waits for the disk.
 *
 * For tests, a tap (tapeout_set_tap) sees every frame as it is handed to the stream, so a test with
 * SDL's dummy audio driver can check what was sent. */
#ifndef AUDIO_TAPEOUT_H
#define AUDIO_TAPEOUT_H

#include <stdint.h>
#include <SDL3/SDL.h>

#include "tapeprog.h"

typedef struct tapeout tapeout;

/* Starts playing prog (tapeout owns it from here: freed with tapeout_stop) on dev at the program's
 * rate. on_end (may be NULL) is called once, on tapeout's own thread, when all of it has played: so the
 * end is known (and the dock's STOP can be sent) whether or not the UI gets round to it. NULL, and why
 * in err, when the device cannot be opened.
 *
 * What has played is what was handed to the stream less what it still holds as input
 * (SDL_GetAudioStreamQueued counts input bytes, before any conversion to the device's rate); once
 * all is handed over and less than 10 ms is left (a resampler may hold a few frames back even after a
 * flush) it counts as all played, so the end never waits on those. */
tapeout *tapeout_start(SDL_AudioDeviceID dev, tprog *prog, int rate, void (*on_end)(void *ud), void *ud, char *err,
                       size_t cap);
/* Stops at once (what was not played is not) and frees it. NULL: nothing. */
void tapeout_stop(tapeout *t);
/* Frames the device has taken so far. */
int64_t tapeout_played(tapeout *t);
/* 0 playing, 1 all of it played, -1 failed (tapeout_error says why). */
int tapeout_state(tapeout *t);
const char *tapeout_error(tapeout *t);
/* The SDL device it plays on (to tell its removal). */
SDL_AudioDeviceID tapeout_device(const tapeout *t);

/* Tests: fn sees every frame handed to the device, on the feeding thread. NULL: none. */
typedef void (*tapeout_tap_fn)(void *ud, const float *x, int64_t n);
void tapeout_set_tap(tapeout_tap_fn fn, void *ud);

#endif
