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
