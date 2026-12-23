/* What the views show about a recording, measured in one pass as its audio streams
 * by (the side is never held in memory): per 20 ms frame the mean square, the peak,
 * the K-weighted mean square (loudness.h) and the samples at full scale, and the sum
 * of all samples (the DC offset). Any range of the recording is then read from the
 * frames: peak, RMS, loudness, hiss floor, SNR, clipped samples. Also the small
 * pieces of analysis the graphs need: level histograms, the quietest stretches
 * (where the hiss profile is taken) and how far mains hum lines stand out. */
#ifndef TC_MEASURE_H
#define TC_MEASURE_H

#include <stdint.h>
#include "dsp.h"
#include "err.h"
#include "loudness.h"

#define MEAS_NONE (-200.0f)             /* no level: nothing measured, or silence */
#define MEAS_CLIP 0.999f                /* |x| at or over this counts as clipped */

typedef struct {
    int sr;
    int64_t fl;                         /* samples per frame (sr / 50) */
    int64_t nf, cap;                    /* frames */
    float *ms, *pk, *kms;               /* mean square, peak |x|, K-weighted mean square */
    uint16_t *clip;                     /* clipped samples per frame */
    double sum;                         /* of the samples */
    int64_t n;                          /* samples fed */
    /* the frame in progress */
    lufs_kw kw;
    double a_ms, a_k;
    float a_pk;
    int a_clip;
    int64_t a_n;
} meas_side;

int meas_begin(meas_side *m, int sample_rate);
int meas_feed(meas_side *m, const float *x, int64_t n);
/* Closes the last (partial) frame. */
void meas_end(meas_side *m);
void meas_free(meas_side *m);

typedef struct {
    float peak_db, rms_db;              /* dBFS */
    float lufs;                         /* gated (integrated) loudness, LUFS */
    float floor_db;                     /* the hiss: RMS of the quietest 10 % of frames */
    float snr_db;                       /* the speech frames (10 dB or more over the floor) over the floor */
    float speech_db;                    /* their level (MEAS_NONE: none) */
    double dc;                          /* mean of the samples (whole recording only; 0 for a range) */
    int64_t clipped;                    /* samples at full scale */
} meas_range;

/* Samples [a, b) (whole frames: the frames they touch). */
void meas_get(const meas_side *m, int64_t a, int64_t b, meas_range *out);
/* The whole recording, with the DC offset. */
void meas_all(const meas_side *m, meas_range *out);

/* The level of a mean square in dB (MEAS_NONE for nothing). */
float meas_db(double ms);

/* Histogram of levels (dB) into bins over [lo, hi): out[k] counts lo + k (hi - lo) / bins;
 * levels outside are left out. The float version takes mean squares. */
void meas_hist_db(const double *db, int64_t n, double lo, double hi, int bins, float *out);
void meas_hist_ms(const float *ms, int64_t n, double lo, double hi, int bins, float *out);

/* Up to `count` stretches of len samples, the quietest ones by their frames' mean square,
 * not overlapping, in order of time: their first samples into starts. Returns how many. */
int meas_quiet_starts(const meas_side *m, int64_t len, int count, int64_t *starts);

/* The same for the loudest stretches (those with sound in them only). */
int meas_loud_starts(const meas_side *m, int64_t len, int count, int64_t *starts);

/* A mean power spectrum (fft_power's, linear) of nb bins, bin_hz apart; pw NULL: none. */
typedef struct {
    const float *pw;
    int nb;
    double bin_hz;
} meas_spectrum;

/* The spectra Auto looks at: the quietest MEAS_QUIET_N-sample stretches (MEAS_QUIET_COUNT of
 * them: the hiss, as the Review screen's hiss profile) and the loudest meas_auto_fft(rate)
 * ones (MEAS_LOUD_COUNT: the voice), fine enough to tell rumble from the 50 and 60 Hz lines. */
#define MEAS_QUIET_N 4096
#define MEAS_QUIET_COUNT 48
#define MEAS_LOUD_COUNT 16
int meas_auto_fft(int sample_rate);

/* What the Clean rack's Auto judges a recording by (clean_auto_meas, dsp.h): from its frames,
 * the spectra of its quietest and loudest stretches (either may have no pw), its mains hum
 * (50, 60, 0) and the clicks dsp_click_find finds at CLEAN_CLICK_DEF (< 0: not known, none). */
void meas_auto(const meas_side *m, const meas_spectrum *quiet, const meas_spectrum *loud, int mains_hz,
               int64_t clicks, clean_auto_meas *out);

/* The mean spectrum (fft_power) of the nfft samples at each of starts[0..k) of x[0..n), into
 * pw (nfft / 2 + 1 bins); 0 when none of them fits, else how many were used. */
int meas_profile(const float *x, int64_t n, const int64_t *starts, int k, int nfft, float *pw);

/* All of it from a recording in memory, as the Review screen measures a side as it streams by
 * (the same frames, stretches, hum detection and clicks; the tests'). */
int meas_auto_buffer(const float *x, int64_t n, int sample_rate, clean_auto_meas *out);

/* How far the lines of mains hum f0 (50 or 60) and its harmonics 2..5 stand over the spectrum
 * around them: pw is a power spectrum of nb bins, bin_hz apart (a hiss profile). over_db[h - 1]
 * for harmonic h; harmonics above the spectrum are -200. Returns how many of 1..5 stand
 * out by 6 dB or more. */
int meas_hum_lines(const float *pw, int nb, double bin_hz, int f0, float *over_db);

/* A note as measured from its file, in one streaming pass (the note is never held whole):
 * the levels of meas_range, the share of speech frames, the mains hum (dsp_hum_detect over up to
 * 60 one-second pieces spread over it) and the clicks the Clean rack's tool would mend at
 * click_strength (dsp_click_find, 10 s at a time). */
typedef struct {
    float peak_db, rms_db, lufs, floor_db, snr_db;
    float speech_pct;                   /* frames 10 dB or more over the floor, % of all */
    int64_t clipped;
    int hum;                            /* 50, 60, 0 none */
    int64_t clicks;
} meas_note;

/* Frames [a, b) of a sound file (b < 0: to its end). stop (may be NULL) ends it early (TC_E_IO). */
int meas_file(const char *path, int64_t a, int64_t b, int click_strength, meas_note *out, const volatile int *stop);

#endif
