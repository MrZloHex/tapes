/* The measurements behind Review's graphs: the FFT, the BS.1770 loudness meter,
 * the side measurement (ranges, histograms, quiet stretches, hum lines), the
 * cleaning tools' filter curves, the click finder and the volume tool's gains. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dsp.h"
#include "fft.h"
#include "loudness.h"
#include "measure.h"
#include "testutil.h"
#include "wav.h"

static void test_fft(void)
{
    /* against a plain DFT */
    enum { N = 64 };
    fft_plan p;
    CHECK(fft_plan_init(&p, N) == TC_OK);
    float re[N], im[N], x[N];
    for (int i = 0; i < N; i++) x[i] = re[i] = lcg_noise(), im[i] = 0;
    fft_run(&p, re, im);
    double worst = 0;
    for (int k = 0; k < N; k++) {
        double r = 0, m = 0;
        for (int i = 0; i < N; i++) {
            r += x[i] * cos(2 * TPI * k * i / N);
            m -= x[i] * sin(2 * TPI * k * i / N);
        }
        worst = fmax(worst, fmax(fabs(r - re[k]), fabs(m - im[k])));
    }
    CHECK(worst < 1e-4);
    /* forward, then the inverse (swapped) gives n times the input */
    fft_run(&p, im, re);
    for (int i = 0; i < N; i++) CHECK_NEAR(re[i] / N, x[i], 1e-5);
    fft_plan_free(&p);
    CHECK(fft_plan_init(&p, 100) == TC_E_ARG);

    /* a full-scale sine on a bin reads 0 dB, at half amplitude -6 dB, and nothing far away */
    enum { M = 4096 };
    static float s[M], a[M], b[M], out[M / 2 + 1];
    CHECK(fft_plan_init(&p, M) == TC_OK);
    int sr = 48000, bin = 100;
    double f = (double)bin * sr / M;
    for (int i = 0; i < M; i++) s[i] = (float)sin(2 * TPI * f * i / sr);
    fft_power_db(&p, s, a, b, out);
    CHECK_NEAR(out[bin], 0, 0.01);
    CHECK(out[bin + 20] < -100);
    for (int i = 0; i < M; i++) s[i] *= 0.5f;
    fft_power_db(&p, s, a, b, out);
    CHECK_NEAR(out[bin], -6.02, 0.02);
    fft_plan_free(&p);
}

static double sine_lufs(int sr, double freq, double amp_db, double secs)
{
    int64_t n = (int64_t)(sr * secs);
    float *x = calloc((size_t)n, sizeof *x);
    add_sine(x, 0, n, freq, pow(10, amp_db / 20), sr);
    double l = lufs_integrated(x, n, sr);
    free(x);
    return l;
}

static void test_loudness(void)
{
    /* the standard's coefficients at 48 kHz */
    lufs_kw k;
    lufs_kw_init(&k, 48000);
    CHECK_NEAR(k.pre.b0, 1.53512485958697, 1e-8);
    CHECK_NEAR(k.pre.b1, -2.69169618940638, 1e-8);
    CHECK_NEAR(k.pre.b2, 1.19839281085285, 1e-8);
    CHECK_NEAR(k.pre.a1, -1.69065929318241, 1e-8);
    CHECK_NEAR(k.pre.a2, 0.73248077421585, 1e-8);
    CHECK_NEAR(k.rlb.a1, -1.99004745483398, 1e-8);
    CHECK_NEAR(k.rlb.a2, 0.99007225036621, 1e-8);

    /* a 997 Hz sine of amplitude A reads 20 log10 A - 3.01 (one channel of EBU 3341's
     * stereo -23 dBFS tone, which reads -23 LUFS) at 48 and 44.1 kHz */
    CHECK_NEAR(sine_lufs(48000, 997, -23, 20), -26.01, 0.05);
    CHECK_NEAR(sine_lufs(44100, 997, -23, 20), -26.01, 0.05);
    CHECK_NEAR(sine_lufs(48000, 997, -3, 5), -6.01, 0.05);
    /* the shelf lifts the highs about 4 dB, the RLB takes the lows down */
    CHECK(sine_lufs(48000, 8000, -23, 5) > -26.01 + 3.0);
    CHECK(sine_lufs(48000, 30, -23, 5) < -26.01 - 2.0);

    /* EBU 3341 cases 3 and 4 (mono): the quiet parts are gated out */
    int sr = 48000;
    int64_t n = (int64_t)sr * 80;
    float *x = calloc((size_t)n, sizeof *x);
    add_sine(x, 0, sr * 10, 997, pow(10, -36 / 20.0), sr);
    add_sine(x, sr * 10, sr * 70, 997, pow(10, -23 / 20.0), sr);
    add_sine(x, sr * 70, n, 997, pow(10, -36 / 20.0), sr);
    CHECK_NEAR(lufs_integrated(x, n, sr), -26.01, 0.1);
    free(x);
    n = (int64_t)sr * 100;
    x = calloc((size_t)n, sizeof *x);
    add_sine(x, 0, sr * 10, 997, pow(10, -72 / 20.0), sr);
    add_sine(x, sr * 10, sr * 20, 997, pow(10, -36 / 20.0), sr);
    add_sine(x, sr * 20, sr * 80, 997, pow(10, -23 / 20.0), sr);
    add_sine(x, sr * 80, sr * 90, 997, pow(10, -36 / 20.0), sr);
    add_sine(x, sr * 90, n, 997, pow(10, -72 / 20.0), sr);
    CHECK_NEAR(lufs_integrated(x, n, sr), -26.01, 0.1);
    /* short-term: the last 3 s */
    CHECK_NEAR(lufs_window(x + sr * 50, sr * 3, sr), -26.01, 0.1);
    free(x);

    /* silence has no loudness; under the absolute gate neither */
    float z[4800] = { 0 };
    CHECK(lufs_integrated(z, 4800, 48000) == LUFS_NONE);
    CHECK(sine_lufs(48000, 997, -80, 3) == LUFS_NONE);

    /* gated blocks from 20 ms frames give the same as from the samples */
    n = (int64_t)sr * 12;
    x = calloc((size_t)n, sizeof *x);
    add_sine(x, 0, sr * 6, 440, 0.3, sr);
    add_noise(x, sr * 6, n, -30);
    meas_side m;
    CHECK(meas_begin(&m, sr) == TC_OK);
    meas_feed(&m, x, n / 3);
    meas_feed(&m, x + n / 3, n - n / 3);        /* in pieces of any size */
    meas_end(&m);
    CHECK(m.nf == 600);
    CHECK_NEAR(lufs_gated(m.kms, m.nf, 20, 5), lufs_integrated(x, n, sr), 0.05);
    meas_free(&m);
    free(x);
}

static void test_measure(void)
{
    int sr = 48000;
    int64_t n = (int64_t)sr * 10;
    float *x = calloc((size_t)n, sizeof *x);
    /* hiss at -60 dB RMS all along, a tone of amplitude 0.5 in seconds 2..4, a clipped spike, DC */
    add_noise(x, 0, n, -60);
    add_sine(x, sr * 2, sr * 4, 500, 0.5, sr);
    for (int i = 0; i < 10; i++) x[sr * 6 + i] = 1.0f;
    for (int64_t i = 0; i < n; i++) x[i] += 0.0001f;   /* -80 dB: under the hiss */
    meas_side m;
    CHECK(meas_begin(&m, sr) == TC_OK);
    CHECK(meas_feed(&m, x, n) == TC_OK);
    meas_end(&m);
    meas_range r;
    meas_all(&m, &r);
    CHECK_NEAR(r.peak_db, 0, 0.01);
    CHECK(r.clipped == 10);
    CHECK_NEAR(r.dc, 0.0001 + 10.0 / n, 0.00001);
    CHECK_NEAR(r.floor_db, -60, 1.0);
    CHECK_NEAR(r.speech_db, -9.03, 0.5);        /* the tone's RMS: 0.5 / sqrt 2 */
    CHECK_NEAR(r.snr_db, 51, 1.5);
    /* a range: only the tone */
    meas_get(&m, sr * 2, sr * 4, &r);
    CHECK_NEAR(r.peak_db, -6.02, 0.1);
    CHECK_NEAR(r.rms_db, -9.03, 0.1);
    CHECK(r.clipped == 0);
    CHECK(r.dc == 0);
    CHECK_NEAR(r.lufs, lufs_integrated(x + sr * 2, sr * 2, sr), 0.05);
    /* the hiss only */
    meas_get(&m, sr * 7, sr * 9, &r);
    CHECK_NEAR(r.rms_db, -60, 0.5);
    CHECK(r.speech_db == MEAS_NONE);

    /* the quietest stretches are in the hiss, apart and in order */
    int64_t st[8];
    int got = meas_quiet_starts(&m, 4096, 8, st);
    CHECK(got == 8);
    for (int i = 0; i < got; i++) {
        CHECK(st[i] + 4096 <= n);
        CHECK(!(st[i] + 4096 > sr * 2 && st[i] < sr * 4));       /* never on the tone */
        CHECK(!(st[i] <= sr * 6 + 10 && st[i] + 4096 > sr * 6)); /* nor on the spike */
        if (i) CHECK(st[i] >= st[i - 1] + 4096);
    }
    meas_free(&m);
    free(x);

    /* histogram: values in their bins, outside left out */
    double db[6] = { -90, -85.5, -85, -40, -10.1, 5 };
    float h[8];
    meas_hist_db(db, 6, -90, -10, 8, h);
    CHECK(h[0] == 3 && h[5] == 1 && h[7] == 1);
    float sum = 0;
    for (int i = 0; i < 8; i++) sum += h[i];
    CHECK(sum == 5);
    float ms[3] = { 1.12e-6f, 1.12e-3f, 0 };           /* -59.5, -29.5, nothing */
    meas_hist_ms(ms, 3, -90, -10, 8, h);
    CHECK(h[3] == 1 && h[6] == 1);

    /* hum lines over a flat floor: 50 Hz and three harmonics */
    enum { NB = 2049 };
    static float pw[NB];
    double bin_hz = 48000.0 / 4096;
    for (int i = 0; i < NB; i++) pw[i] = 1e-8f;
    float over[5];
    int lines[4] = { 50, 100, 150, 200 };
    for (int k = 0; k < 4; k++) pw[(int)lround(lines[k] / bin_hz)] = 1e-6f;    /* 20 dB over */
    CHECK(meas_hum_lines(pw, NB, bin_hz, 50, over) == 4);
    CHECK_NEAR(over[0], 20, 0.1);
    CHECK(over[4] < 1);
    for (int i = 0; i < NB; i++) pw[i] = 1e-8f;
    CHECK(meas_hum_lines(pw, NB, bin_hz, 60, over) == 0);    /* a flat floor has none */
    CHECK_NEAR(over[1], 0, 0.01);
}

static void test_curves(void)
{
    clean_settings c;
    clean_defaults(&c);
    int sr = 48000;
    /* fourth-order Butterworth: -3 dB at the corner, 24 dB an octave out, flat in the pass band */
    c.lowcut_hz = 100;
    CHECK_NEAR(clean_curve_db(CURVE_LOWCUT, &c, 100, sr), -3.01, 0.05);
    CHECK_NEAR(clean_curve_db(CURVE_LOWCUT, &c, 50, sr), -24.1, 0.5);
    CHECK_NEAR(clean_curve_db(CURVE_LOWCUT, &c, 2000, sr), 0, 0.01);
    c.highcut_hz = 7000;
    CHECK_NEAR(clean_curve_db(CURVE_HIGHCUT, &c, 7000, sr), -3.01, 0.05);
    CHECK(clean_curve_db(CURVE_HIGHCUT, &c, 14000, sr) < -20);
    CHECK_NEAR(clean_curve_db(CURVE_HIGHCUT, &c, 300, sr), 0, 0.01);
    /* the bell: its gain at 3 kHz, little far away */
    c.clarity_db = 6;
    CHECK_NEAR(clean_curve_db(CURVE_CLARITY, &c, 3000, sr), 6, 0.01);
    CHECK(fabs(clean_curve_db(CURVE_CLARITY, &c, 100, sr)) < 0.5);
    /* the curve is what the tool does to a tone */
    {
        int64_t n = sr;
        float *x = calloc((size_t)n, sizeof *x);
        add_sine(x, 0, n, 1500, 0.25, sr);
        dsp_presence(x, n, sr, 6);
        CHECK_NEAR(tone_db(x, sr / 2, n, 1500, sr) - 20 * log10(0.25), clean_curve_db(CURVE_CLARITY, &c, 1500, sr), 0.1);
        free(x);
    }
    /* hum: deep at the lines, nothing between them; half strength about -6 dB */
    c.hum_f0 = 50;
    c.hum_strength = 100;
    CHECK(clean_curve_db(CURVE_HUM, &c, 50, sr) < -40);
    CHECK(clean_curve_db(CURVE_HUM, &c, 150, sr) < -40);
    CHECK(fabs(clean_curve_db(CURVE_HUM, &c, 75, sr)) < 0.3);
    c.hum_strength = 50;
    CHECK_NEAR(clean_curve_db(CURVE_HUM, &c, 100, sr), -6.02, 0.2);
    CHECK(clean_curve_db(99, &c, 100, sr) == 0);
    /* the spectral gate's floor */
    CHECK_NEAR(dsp_hiss_floor_db(30), -13.2, 0.01);
    CHECK(dsp_hiss_floor_db(0) == 0);
}

static void test_clicks(void)
{
    int sr = 48000;
    int64_t n = sr * 2;
    float *x = calloc((size_t)n, sizeof *x);
    add_noise(x, 0, n, -40);
    int64_t at[3] = { 12000, 50000, 80000 };
    for (int k = 0; k < 3; k++) x[at[k]] += 0.8f;
    float *copy = malloc((size_t)n * sizeof *copy);
    memcpy(copy, x, (size_t)n * sizeof *copy);
    int64_t pos[8], count = -1;
    CHECK(dsp_click_find(x, n, sr, 50, pos, 8, &count) == TC_OK);
    CHECK(count == 3);
    for (int k = 0; k < 3 && k < count; k++) CHECK(llabs(pos[k] - at[k]) <= 4);
    CHECK(!memcmp(copy, x, (size_t)n * sizeof *x));           /* untouched */
    int64_t fixed = -1;
    dsp_click_remove(x, n, sr, 50, &fixed);
    CHECK(fixed == count);                                    /* the same clicks the tool mends */
    CHECK(dsp_click_find(copy, n, sr, 50, NULL, 0, &count) == TC_OK && count == 3);
    free(copy);
    free(x);
}

static void test_volume_curve(void)
{
    /* a quiet stretch then a loud one: the curve is what dsp_level_out_to does to them */
    int sr = 48000;
    int64_t n = sr * 12;
    float *x = calloc((size_t)n, sizeof *x);
    add_noise(x, 0, n, -70);
    add_sine(x, sr * 1, sr * 6, 300, 0.02, sr);
    add_sine(x, sr * 6, sr * 11, 300, 0.3, sr);
    meas_side m;
    meas_begin(&m, sr);
    meas_feed(&m, x, n);
    meas_end(&m);
    clean_settings off;
    clean_defaults(&off);
    float *g = malloc((size_t)m.nf * sizeof *g);
    CHECK(clean_level_hiss(x, n, sr, &off) == 0);
    CHECK(dsp_level_gain_db(m.ms, m.pk, m.nf, m.fl, sr, -20, 0, g) == TC_OK);
    float *y = malloc((size_t)n * sizeof *y);
    memcpy(y, x, (size_t)n * sizeof *y);
    dsp_level_out_to(y, n, sr, -20);
    double q_in = tone_db(x, sr * 4, sr * 5, 300, sr), q_out = tone_db(y, sr * 4, sr * 5, 300, sr);
    double l_in = tone_db(x, sr * 9, sr * 10, 300, sr), l_out = tone_db(y, sr * 9, sr * 10, 300, sr);
    CHECK_NEAR(g[225], q_out - q_in, 0.5);
    CHECK_NEAR(g[475], l_out - l_in, 0.5);
    CHECK(g[225] > g[475] + 10);        /* the quiet part lifted more */
    free(g);
    free(y);
    meas_free(&m);

    /* hiss alone: the curve says what the tool does, nothing lifted */
    memset(x, 0, (size_t)n * sizeof *x);
    add_noise(x, 0, n, -70);
    meas_begin(&m, sr);
    meas_feed(&m, x, n);
    meas_end(&m);
    g = malloc((size_t)m.nf * sizeof *g);
    CHECK(clean_level_hiss(x, n, sr, &off) == 1);
    CHECK(dsp_level_gain_db(m.ms, m.pk, m.nf, m.fl, sr, -20, 1, g) == TC_OK);
    float gmax = -200;
    for (int64_t i = 0; i < m.nf; i++) gmax = g[i] > gmax ? g[i] : gmax;
    y = malloc((size_t)n * sizeof *y);
    memcpy(y, x, (size_t)n * sizeof *y);
    dsp_level_out_to(y, n, sr, -20);
    double h_in = rms_db_range(x, 0, n), h_out = rms_db_range(y, 0, n);
    CHECK(gmax <= 0.1);
    CHECK_NEAR(g[m.nf / 2], h_out - h_in, 0.5);
    free(g);
    free(y);
    meas_free(&m);
    free(x);
}

/* A note measured from its file, streamed: a range of it and the whole; the level of a sine, its
 * loudness, the share of speech, the hum of quiet hiss, clicks put in on purpose; and a file that is
 * not there. */
static void test_meas_file(void)
{
    const int sr = 48000;
    int64_t n = 20 * (int64_t)sr;
    float *x = calloc((size_t)n, sizeof *x);
    if (!x) return;
    add_noise(x, 0, n, -70);
    /* 10 s of a 1 kHz sine at -20 dBFS from 5 s; mains hum at -60 dB all along; 4 clicks in the quiet */
    for (int64_t i = 5 * (int64_t)sr; i < 15 * (int64_t)sr; i++) x[i] += 0.1f * (float)sin(2 * TPI * 1000 * (double)i / sr);
    for (int64_t i = 0; i < n; i++) x[i] += 0.001f * (float)sin(2 * TPI * 50 * (double)i / sr);
    for (int k = 0; k < 4; k++) x[(int64_t)sr * (16 + k / 2) + 7000 * k] += 0.6f;
    const char *path = "test_meas_file.wav";
    CHECK(wav_write(path, x, n, sr) == TC_OK);
    meas_note m;
    CHECK(meas_file(path, 5 * (int64_t)sr, 15 * (int64_t)sr, CLEAN_CLICK_DEF, &m, NULL) == TC_OK);
    CHECK_NEAR(m.peak_db, -20, 0.2);
    CHECK_NEAR(m.lufs, -23.0, 0.5);
    CHECK(m.speech_pct < 5 && m.clipped == 0 && m.clicks == 0);   /* a steady tone: nothing 10 dB over its own floor */
    CHECK(meas_file(path, 0, -1, CLEAN_CLICK_DEF, &m, NULL) == TC_OK);
    CHECK(m.speech_pct > 40 && m.speech_pct < 60);                 /* the sine is half of it */
    CHECK(m.floor_db < -50 && m.snr_db > 20);
    CHECK(m.hum == 50);
    CHECK(m.clicks >= 3 && m.clicks <= 6);
    volatile int stop = 1;
    CHECK(meas_file(path, 0, -1, CLEAN_CLICK_DEF, &m, &stop) != TC_OK);
    CHECK(meas_file("no such file.wav", 0, -1, CLEAN_CLICK_DEF, &m, NULL) != TC_OK && m.lufs == MEAS_NONE);
    remove(path);
    free(x);
}

int main(void)
{
    test_fft();
    test_meas_file();
    test_loudness();
    test_measure();
    test_curves();
    test_clicks();
    test_volume_curve();
    TEST_DONE();
}
