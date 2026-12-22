/* Radix-2 FFT (complex, in place) and the spectrum of a block of real samples,
 * shared by the hiss reduction (dsp.c) and the analysers of the views. */
#ifndef TC_FFT_H
#define TC_FFT_H

#include "err.h"

typedef struct { int n; float *wr, *wi; } fft_plan;

/* n must be a power of two, at least 2. */
int fft_plan_init(fft_plan *p, int n);
void fft_plan_free(fft_plan *p);
/* Forward transform in place; with (im, re) swapped it is the unnormalized inverse. */
void fft_run(const fft_plan *p, float *re, float *im);

/* Spectrum of p->n real samples x: Hann window, then the power of bins 0..n/2 in
 * dB where a full-scale sine centred on a bin reads 0 dB (-200 for nothing).
 * re and im are scratch of p->n floats; out has n/2 + 1. */
void fft_power_db(const fft_plan *p, const float *x, float *re, float *im, float *out);

/* The same as linear power (not dB), for averaging spectra. */
void fft_power(const fft_plan *p, const float *x, float *re, float *im, float *out);

#endif
