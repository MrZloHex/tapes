/* Sample-rate conversion to 16 kHz mono, the rate speech recognition wants.
 *
 * A rational polyphase FIR (Kaiser-windowed sinc): with in_rate / 16000 = M / L
 * in lowest terms, output frame k sits at input position k * M / L. 48 kHz is
 * the plain 3:1 case: one filter, every third input frame. Other rates use the L
 * filter phases (above RS_MAX_PHASES, the nearest of that many). The passband is
 * flat to 0.85 x the stop edge, the stop edge is min(8 kHz, input Nyquist) and
 * everything beyond it is down by at least 65 dB. Output frame k is centred on
 * input time k / 16000 s (no delay), and there are floor(n * 16000 / in_rate)
 * of them. Audio outside the input reads as silence. */
#ifndef TC_RESAMPLE_H
#define TC_RESAMPLE_H

#include <stdint.h>
#include "err.h"

#define RS_OUT_RATE 16000
#define RS_MAX_PHASES 4096

typedef struct resampler resampler;

resampler *resampler_new(int in_rate);         /* NULL: bad rate or out of memory */
void resampler_free(resampler *r);
int64_t resampler_out_len(const resampler *r, int64_t n_in);
/* The input frames [*a, *b) that outputs [k0, k1) read. */
void resampler_span(const resampler *r, int64_t k0, int64_t k1, int64_t *a, int64_t *b);
/* Outputs [k0, k1) into out; x[i - x0] must hold input frame i for the whole span
 * (with zeros wherever the input does not exist). */
void resampler_run(const resampler *r, const float *x, int64_t x0, int64_t k0, int64_t k1, float *out);

/* Polled between pieces (may be NULL); nonzero stops with RS_CANCELLED. */
typedef int (*rs_abort_fn)(void *ud);
#define RS_CANCELLED 1

/* A whole array; *out is malloc'd (free it). */
int resample_16k(const float *in, int64_t n, int in_rate, float **out, int64_t *n_out);
/* Frames [a, b) of a WAV file (b < 0: to the end), read in pieces so a long
 * file never sits in memory at its own rate. *out is malloc'd. Returns TC_OK,
 * RS_CANCELLED or a TC_E_* code. */
int resample_wav_16k(const char *path, int64_t a, int64_t b, float **out, int64_t *n_out,
                     rs_abort_fn abort_fn, void *ud);

#endif
