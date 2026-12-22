/* Loudness of mono audio after ITU-R BS.1770-4 (EBU R 128): the K-weighting
 * (a high shelf of +4 dB above about 1.5 kHz, then the RLB high-pass at 38 Hz),
 * the mean square of the weighted signal, and
 *   momentary   400 ms,
 *   short-term  3 s,
 *   integrated  blocks of 400 ms every 100 ms, gated at -70 LUFS and then at
 *               10 LU under the loudness of the blocks that passed the first gate.
 * A 1 kHz sine of amplitude A reads 20 log10(A) - 3.01 LUFS (as one channel of
 * the standard's stereo test tones, which read 0 dB lower in stereo). */
#ifndef TC_LOUDNESS_H
#define TC_LOUDNESS_H

#include <stdint.h>
#include "dsp.h"

#define LUFS_NONE (-200.0)              /* nothing to measure, or digital silence */
#define LUFS_ABS_GATE (-70.0)
#define LUFS_REL_GATE (-10.0)

typedef struct { dsp_biquad pre, rlb; } lufs_kw;

/* The two K-weighting sections for a sample rate (the standard's coefficients at 48 kHz,
 * derived from the analogue prototypes at any other). */
void lufs_kw_init(lufs_kw *k, int sample_rate);
static inline float lufs_kw_run(lufs_kw *k, float x) { return dsp_biquad_run(&k->rlb, dsp_biquad_run(&k->pre, x)); }

/* LUFS of a K-weighted mean square; LUFS_NONE for silence. */
double lufs_of_power(double ms);

/* Ungated loudness of a whole buffer (momentary over 400 ms, short-term over 3 s). */
double lufs_window(const float *x, int64_t n, int sample_rate);

/* Gated loudness from K-weighted mean squares of consecutive equal frames: a gating block
 * is per_block frames, one starts every hop frames (for 20 ms frames: 20 and 5). With
 * fewer frames than one block, the whole range is one block. */
double lufs_gated(const float *frame_ms, int64_t n, int per_block, int hop);

/* Integrated loudness of a buffer. */
double lufs_integrated(const float *x, int64_t n, int sample_rate);

#endif
