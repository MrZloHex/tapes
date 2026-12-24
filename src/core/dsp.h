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

/* The same with a strength 0..100: 100 is dsp_hum_remove, less mixes the
 * notched signal with the original, so the lines are only partly taken out
 * (50: about -6 dB, 0: untouched). */
int dsp_hum_remove_by(float *x, int64_t n, int sample_rate, int f0, int strength);

/* In place: a steep (24 dB/octave) high-pass at hz, for rumble and handling noise. */
int dsp_lowcut(float *x, int64_t n, int sample_rate, double hz);

/* In place: a steep (24 dB/octave) low-pass at hz, for hiss above the voice. */
int dsp_highcut(float *x, int64_t n, int sample_rate, double hz);

/* In place: a wide peaking boost of gain_db around 3 kHz (voice presence). */
int dsp_presence(float *x, int64_t n, int sample_rate, double gain_db);

/* In place: repairs short impulsive clicks by interpolating over them.
 * strength 0..100 (how readily a spike counts as a click); a burst longer than
 * about 1.5 ms is speech (a plosive), not a click, and stays. *repaired (may be
 * NULL) gets the number of clicks fixed. */
int dsp_click_remove(float *x, int64_t n, int sample_rate, int strength, int64_t *repaired);

/* The clicks dsp_click_remove would mend, without changing x: *count of them, and the
 * sample in the middle of each (the first max of them) into pos (NULL: only count). */
int dsp_click_find(const float *x, int64_t n, int sample_rate, int strength, int64_t *pos, int64_t max,
                   int64_t *count);

/* In place: downward expander for the quiet parts between words. It opens at
 * a few dB over the hiss (dsp_noise_floor_db of x) and sinks the rest by up
 * to depth_db (0..30), closing slowly after the last word. */
int dsp_gate(float *x, int64_t n, int sample_rate, double depth_db);
#define DSP_GATE_CLOSED_DB 3.0  /* the gate is shut at or under the hiss + this ... */
#define DSP_GATE_OPEN_DB 12.0   /* ... and open at or over the hiss + this */

/* In place: STFT spectral gating. strength 0..100 (gentle: -6 dB floor, strong: -30 dB). */
int dsp_hiss_reduce(float *x, int64_t n, int sample_rate, int strength);
/* How far (dB, <= 0) the spectral gate sinks what is only hiss at that strength. */
double dsp_hiss_floor_db(int strength);

/* In place: slow gain riding toward -20 dBFS RMS (max +18 dB), then peak to -1 dBFS (that step
 * lifts at most +50 dB). A note of hiss alone it does not lift at all: one with nothing over
 * -80 dBFS on it, or one of 0.5 s or more in which no 60 ms (three 20 ms frames in a row, measured
 * above 80 Hz) stands 2.5 dB over the note's own hiss (its quietest tenth of frames) or reaches
 * -38 dBFS. Any other note, a short one or one in doubt, it lifts as it always did. */
int dsp_level_out(float *x, int64_t n, int sample_rate);

/* The same with a target: the peak step lands target_db + 20 dB from -1 dBFS
 * (-20 is dsp_level_out; quieter sinks the whole file, louder lifts it and a
 * look-ahead limiter holds the peaks at -1 dBFS). */
int dsp_level_out_to(float *x, int64_t n, int sample_rate, double target_db);

/* The gain (dB) dsp_level_out_to gives each 20 ms frame of a recording, worked out from
 * the frames alone: their mean squares ms[] and peaks pk[] (nf frames of frame_len
 * samples, as dsp_level_out_to cuts them), hiss_alone the note's judgement (1 or 0,
 * clean_level_hiss). The riding and the peak step are the tool's own; the look-ahead
 * limiter a louder target adds is not in it. */
int dsp_level_gain_db(const float *ms, const float *pk, int64_t nf, int64_t frame_len, int sample_rate,
                      double target_db, int hiss_alone, float *gain_db);

/* Resamples by `factor`: 2.0 gives twice the length, an octave lower. Allocates *out. */
int dsp_speed_fix(const float *in, int64_t n, int sample_rate, double factor,
                  float **out, int64_t *n_out);

/* Second-order IIR section (transposed direct form II) used by dsp and split. */
typedef struct { double b0, b1, b2, a1, a2, z1, z2; } dsp_biquad;
void dsp_biquad_notch(dsp_biquad *b, double f, double q, double sample_rate);
void dsp_biquad_highpass(dsp_biquad *b, double f, double q, double sample_rate);
void dsp_biquad_lowpass(dsp_biquad *b, double f, double q, double sample_rate);
void dsp_biquad_peak(dsp_biquad *b, double f, double q, double gain_db, double sample_rate);
/* |H| in dB of a section at f Hz. */
double dsp_biquad_db(const dsp_biquad *b, double f, double sample_rate);
static inline float dsp_biquad_run(dsp_biquad *b, float x)
{
    double y = b->b0 * x + b->z1;
    b->z1 = b->b1 * x - b->a1 * y + b->z2;
    b->z2 = b->b2 * x - b->a2 * y;
    return (float)y;
}

/* Knobs of the cleaning chain: range, step and default of each (for the Review screen). */
#define CLEAN_LEVEL_MIN (-30.0)
#define CLEAN_LEVEL_MAX (-12.0)
#define CLEAN_LEVEL_STEP 1.0
#define CLEAN_LEVEL_DEF (-20.0)
#define CLEAN_HUM_MIN 0
#define CLEAN_HUM_MAX 100
#define CLEAN_HUM_STEP 5
#define CLEAN_HUM_DEF 100
#define CLEAN_LOWCUT_MIN 40
#define CLEAN_LOWCUT_MAX 300
#define CLEAN_LOWCUT_STEP 10
#define CLEAN_LOWCUT_DEF 80
#define CLEAN_HIGHCUT_MIN 3000
#define CLEAN_HIGHCUT_MAX 12000
#define CLEAN_HIGHCUT_STEP 250
#define CLEAN_HIGHCUT_DEF 7000
#define CLEAN_CLARITY_MIN 0.0
#define CLEAN_CLARITY_MAX 9.0
#define CLEAN_CLARITY_STEP 0.5
#define CLEAN_CLARITY_DEF 3.0
#define CLEAN_CLICK_MIN 0
#define CLEAN_CLICK_MAX 100
#define CLEAN_CLICK_STEP 5
#define CLEAN_CLICK_DEF 50
#define CLEAN_GATE_MIN 0.0
#define CLEAN_GATE_MAX 30.0
#define CLEAN_GATE_STEP 1.0
#define CLEAN_GATE_DEF 12.0

/* One-stop cleaning chain. A knob's value is kept while its _on is off, so
 * switching it on starts from the last (or default) value. */
typedef struct {
    int hiss_on, hiss_strength;          /* strength 0..100 */
    int hum_on, hum_f0;                  /* 50 or 60 */
    int level_on;
    int speed_on;
    double speed_coarse;                 /* e.g. 1.0, 2.0, 0.5 */
    double speed_fine_pct;               /* e.g. 2.0 means x1.02 */
    int trim_on;                         /* used by split (trim_ends); clean_apply ignores it */
    double level_db;                     /* volume target, CLEAN_LEVEL_*, with level_on */
    int hum_strength;                    /* CLEAN_HUM_*, with hum_on */
    int lowcut_on, lowcut_hz;            /* rumble: high-pass, CLEAN_LOWCUT_* */
    int highcut_on, highcut_hz;          /* hiss above the voice: low-pass, CLEAN_HIGHCUT_* */
    int clarity_on;
    double clarity_db;                   /* voice clarity (presence) boost, CLEAN_CLARITY_* */
    int click_on, click_strength;        /* click and pop removal, CLEAN_CLICK_* */
    int gate_on;
    double gate_db;                      /* how far the gaps between words sink, CLEAN_GATE_* */
} clean_settings;

/* Every step off, every knob at its default (same as clean_settings_default). */
void clean_defaults(clean_settings *s);
void clean_settings_default(clean_settings *s);

/* The Review view's Off / Light / Strong / Auto. clean_preset sets every cleaning
 * step (not the speed repair, not trim_on) at once and leaves the rest of s alone:
 *   Off     every step off, the knobs at their defaults;
 *   Light   hiss 30 % (the spectral gate sinks to -13 dB), mains hum out when the
 *           side has any, the volume evened out: gentle, safe on any tape;
 *   Strong  hiss 60 % (-20 dB, the voice stays natural), hum, low cut 80 Hz, high
 *           cut 7 kHz, clicks 40 %, the volume evened out: clearly less hiss.
 * Neither touches the gate (it pumps on some voices) or clarity (a taste).
 * mains_hz is the hum found on the side (50 or 60, 0 = none): the hum step is
 * on only when there is hum, at that frequency.
 * Auto is not a fixed set: clean_auto sets the same steps from what the side
 * measures (below). CLEAN_PRESETS counts the fixed ones, which clean_preset sets. */
enum { CLEAN_PRESET_OFF, CLEAN_PRESET_LIGHT, CLEAN_PRESET_STRONG, CLEAN_PRESETS,
       CLEAN_PRESET_AUTO = CLEAN_PRESETS };
void clean_preset(clean_settings *s, int preset, int mains_hz);

/* What Auto judges a recording by (meas_auto in measure.h fills it, from the frames
 * and spectra the Review screen measures when it reads a side). */
typedef struct {
    double speech_db;   /* the voice: RMS dBFS of the 20 ms frame at the 95th percentile */
    double hiss_db;     /* the hiss: RMS of the quietest tenth of the frames that have sound */
    double rumble_db;   /* the loudest stretches' spectrum, per Hz: 20..75 Hz over 150..400 Hz
                         * (the mains lines, 50 and 60 Hz and their multiples, left out of both),
                         * dB; CLEAN_AUTO_NONE: not measured */
    double top_db;      /* per Hz, 7..10 kHz (or up to 95 % of half the rate): the loudest
                         * stretches over the quietest (the hiss), dB; CLEAN_AUTO_NONE: not measured */
    double clicks_min;  /* clicks the click tool finds at CLEAN_CLICK_DEF a minute (a side
                         * shorter than a minute counts as one) */
    int mains_hz;       /* the hum found: 50, 60, 0 none (dsp_hum_detect) */
} clean_auto_meas;
#define CLEAN_AUTO_NONE (-200.0)

/* Auto: every step from the measurements, each to the nearest step of its knob:
 *   hiss      from the speech over the hiss (m->speech_db - m->hiss_db), straight
 *             lines between 12 dB or less: 60 % (Strong, never more), 20 dB: 45 %,
 *             30 dB: 30 % (Light), 40 dB: 10 %, 45 dB: 0; off under 10 %
 *             (over about 41 dB) and with no hiss at all;
 *   hum       on at the mains found, as Light and Strong;
 *   low cut   80 Hz when the band under 75 Hz is within CLEAN_AUTO_RUMBLE_DB of the
 *             voice's 150..400 Hz (speech alone puts 20 dB and more less there);
 *   high cut  7 kHz when the loud parts stand less than CLEAN_AUTO_TOP_DB over the
 *             hiss above 7 kHz (the band is mostly hiss) and the hiss step is on;
 *   clicks    off under CLEAN_AUTO_CLICKS_MIN a minute; from 30 % there to 60 % at
 *             20 times as many (40 a minute) and over, by the logarithm;
 *   volume    evened out, as Light and Strong; gate and clarity off.
 * The rest of s (the speed repair, trim_on) is left alone. */
#define CLEAN_AUTO_RUMBLE_DB (-12.0)
#define CLEAN_AUTO_TOP_DB 6.0
#define CLEAN_AUTO_CLICKS_MIN 2.0
void clean_auto(clean_settings *s, const clean_auto_meas *m);
/* Its hiss strength for a distance of snr_db between the speech and the hiss (0: off),
 * and its click strength for that many clicks a minute (0: off). */
int clean_auto_hiss(double snr_db);
int clean_auto_clicks(double per_min);

/* Runs enabled steps in the order speed, low cut, hum, clicks, hiss, high cut,
 * clarity, gate, level (the reasons are in dsp.c). Each call judges only the
 * audio it gets (hiss floor, click scale, noise profile), so a side cleaned
 * as one piece or note by note may differ a little. Allocates *out. */
/* The response (dB) at f Hz of one cleaning tool with these settings, from the tool's own
 * filters: the low and high cuts (two sections each), clarity (the bell at 3 kHz), the hum
 * notches at the mains and four harmonics mixed by the strength. 0 where the tool does nothing. */
enum { CURVE_LOWCUT, CURVE_HIGHCUT, CURVE_CLARITY, CURVE_HUM };
double clean_curve_db(int tool, const clean_settings *s, double f, int sample_rate);

int clean_apply(const float *in, int64_t n, int sample_rate, const clean_settings *s,
                float **out, int64_t *n_out);

/* Whether clean_apply's level step finds the note in hiss alone (1) or not (0), judged as it
 * judges it, after the steps before it in s (speed, low cut, hum, clicks); TC_E_* on error.
 * With those off it is dsp_level_out's judgement of in. */
int clean_level_hiss(const float *in, int64_t n, int sample_rate, const clean_settings *s);

#endif
