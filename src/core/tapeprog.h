/* What Copy to tape plays, as one stream of mono float frames at one rate (the dock's 48 kHz):
 * parts one after another, each silence, samples held in memory (the header, the test tone) or a
 * stretch of a sound file (any format wav.h reads, at any rate: resampled on the way by a windowed sinc,
 * 32 taps, cut off below the lower of the two Nyquists, so nothing aliases; at the program's own rate it
 * is taken as it is). The gain (the level to tape) is applied to everything but the
 * silences. Files are opened when their part begins and read in pieces, so a whole side never sits
 * in memory. Each part is exactly as long as it says (a file that turns out shorter is padded with
 * silence, a longer one cut), so the plan of the program and what plays agree to the frame. No SDL. */
#ifndef TC_TAPEPROG_H
#define TC_TAPEPROG_H

#include <stdint.h>

#include "err.h"

typedef struct tprog tprog;

tprog *tprog_new(int rate);
void tprog_free(tprog *p);
void tprog_set_gain(tprog *p, double gain_db);
int tprog_silence(tprog *p, int64_t frames);
/* n frames at the program's rate, copied. */
int tprog_samples(tprog *p, const float *x, int64_t n);
/* Frames [a, b) of a file at its own rate (b < 0: to its end) as `frames` frames at the program's
 * rate (tprog_measure says how many). */
int tprog_file(tprog *p, const char *path, int64_t a, int64_t b, int64_t frames);
int64_t tprog_length(const tprog *p);
/* The next frames (up to n): how many, 0 at the end, or a TC_E_* (a file that cannot be read). */
int64_t tprog_read(tprog *p, float *out, int64_t n);
/* Frames read so far. */
int64_t tprog_pos(const tprog *p);

/* How many frames at `rate` the stretch [a, b) of a file (b < 0: to its end) is: from its header,
 * or by reading it through when it does not say (MP3). TC_OK, or TC_E_*. */
int tprog_measure(const char *path, int64_t a, int64_t b, int rate, int64_t *frames);

#endif
