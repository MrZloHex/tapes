/* Audio cleaning and measurement. Buffers are mono float32 in [-1, 1]. */
#ifndef TC_DSP_H
#define TC_DSP_H

#include <stdint.h>
#include "err.h"

/* Peak and RMS of a block in dBFS (-200 for silence). Either output may be NULL. */
void dsp_level(const float *x, int64_t n, float *peak_db, float *rms_db);

/* RMS dBFS of the quietest ~10% of 20 ms frames: the hiss between the words. */
float dsp_noise_floor_db(const float *x, int64_t n, int sample_rate);

/* Mains hum in a recording: 50 or 60, or 0 if neither stands out. Compares the
 * narrow-band power at f0, 2 f0, 3 f0 with bands 5 Hz either side (Goertzel over
 * up to 30 one-second blocks spread over the buffer). */
int dsp_hum_detect(const float *x, int64_t n, int sample_rate);

/* In place: notch filters (Q=30) at f0 and harmonics 2..5. f0 is 50 or 60. */
int dsp_hum_remove(float *x, int64_t n, int sample_rate, int f0);

/* In place: STFT spectral gating. strength 0..100 (gentle: -6 dB floor, strong: -30 dB). */
int dsp_hiss_reduce(float *x, int64_t n, int sample_rate, int strength);

/* In place: slow gain riding toward -20 dBFS RMS (max +18 dB), then peak to -1 dBFS. */
int dsp_level_out(float *x, int64_t n, int sample_rate);

/* Resamples by `factor`: 2.0 gives twice the length, an octave lower. Allocates *out. */
int dsp_speed_fix(const float *in, int64_t n, int sample_rate, double factor,
                  float **out, int64_t *n_out);

/* Second-order IIR section (transposed direct form II) used by dsp and split. */
typedef struct { double b0, b1, b2, a1, a2, z1, z2; } dsp_biquad;
void dsp_biquad_notch(dsp_biquad *b, double f, double q, double sample_rate);
void dsp_biquad_highpass(dsp_biquad *b, double f, double q, double sample_rate);
void dsp_biquad_lowpass(dsp_biquad *b, double f, double q, double sample_rate);
static inline float dsp_biquad_run(dsp_biquad *b, float x)
{
    double y = b->b0 * x + b->z1;
    b->z1 = b->b1 * x - b->a1 * y + b->z2;
    b->z2 = b->b2 * x - b->a2 * y;
    return (float)y;
}

/* One-stop cleaning chain. */
typedef struct {
    int hiss_on, hiss_strength;          /* strength 0..100 */
    int hum_on, hum_f0;                  /* 50 or 60 */
    int level_on;
    int speed_on;
    double speed_coarse;                 /* e.g. 1.0, 2.0, 0.5 */
    double speed_fine_pct;               /* e.g. 2.0 means x1.02 */
    int trim_on;                         /* used by split (trim_ends); clean_apply ignores it */
} clean_settings;

void clean_settings_default(clean_settings *s);

/* Runs enabled steps in the order speed, hum, hiss, level. Allocates *out. */
int clean_apply(const float *in, int64_t n, int sample_rate, const clean_settings *s,
                float **out, int64_t *n_out);

#endif
