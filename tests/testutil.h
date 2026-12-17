/* Tiny test helpers: CHECK macro, deterministic noise, tone generation, Goertzel. */
#ifndef TESTUTIL_H
#define TESTUTIL_H

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

static int g_failures = 0;

#define CHECK(cond) \
    do { if (!(cond)) { g_failures++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)

#define CHECK_NEAR(a, b, tol) \
    do { double a_ = (a), b_ = (b); if (!(fabs(a_ - b_) <= (tol))) { g_failures++; \
        printf("FAIL %s:%d: %s = %g, expected %g +- %g\n", __FILE__, __LINE__, #a, a_, b_, (double)(tol)); } } while (0)

#define TEST_DONE() \
    do { printf(g_failures ? "%d check(s) failed\n" : "all checks passed\n", g_failures); \
         return g_failures ? 1 : 0; } while (0)

#define TPI 3.14159265358979323846

/* Deterministic uniform noise in [-1, 1). */
static uint32_t g_lcg = 12345u;
static inline float lcg_noise(void)
{
    g_lcg = g_lcg * 1664525u + 1013904223u;
    return (float)((g_lcg >> 8) & 0xFFFF) / 32768.0f - 1.0f;
}

/* Adds white noise with the given RMS (dBFS) to x[a, b). */
static inline void add_noise(float *x, int64_t a, int64_t b, double rms_db)
{
    double amp = pow(10.0, rms_db / 20.0) * sqrt(3.0);   /* uniform: rms = amp/sqrt(3) */
    for (int64_t i = a; i < b; i++) x[i] += (float)(amp * lcg_noise());
}

/* Adds a sine of the given amplitude to x[a, b). */
static inline void add_sine(float *x, int64_t a, int64_t b, double freq, double amp, int sr)
{
    for (int64_t i = a; i < b; i++) x[i] += (float)(amp * sin(2 * TPI * freq * (double)i / sr));
}

/* Amplitude (dB re full scale sine) of one frequency in x[a, b). */
static inline double tone_db(const float *x, int64_t a, int64_t b, double freq, int sr)
{
    double re = 0, im = 0;
    for (int64_t i = a; i < b; i++) {
        double ph = 2 * TPI * freq * (double)i / sr;
        re += x[i] * cos(ph);
        im += x[i] * sin(ph);
    }
    double amp = 2.0 * sqrt(re * re + im * im) / (double)(b - a);
    return 20.0 * log10(amp + 1e-12);
}

static inline double rms_db_range(const float *x, int64_t a, int64_t b)
{
    double s = 0;
    for (int64_t i = a; i < b; i++) s += (double)x[i] * x[i];
    return 10.0 * log10(s / (double)(b - a) + 1e-20);
}

#endif
