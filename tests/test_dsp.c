#include <stdlib.h>
#include <string.h>

#include "dsp.h"
#include "testutil.h"

#define SR 48000
#define SEC(s) ((int64_t)((s) * SR))

static float *zeros(int64_t n) { return calloc((size_t)n, sizeof(float)); }

static void test_level_and_floor(void)
{
    float *x = zeros(SEC(2));
    add_sine(x, 0, SEC(2), 1000, 0.5, SR);
    float peak, rms;
    dsp_level(x, SEC(2), &peak, &rms);
    CHECK_NEAR(peak, -6.02, 0.05);
    CHECK_NEAR(rms, -9.03, 0.05);

    /* noise floor sees the quiet part, not the loud part */
    memset(x, 0, SEC(2) * sizeof *x);
    add_noise(x, 0, SEC(2), -50);
    add_sine(x, SEC(1), SEC(2), 1000, 0.5, SR);
    CHECK_NEAR(dsp_noise_floor_db(x, SEC(2), SR), -50, 1.0);
    dsp_level(x, 0, &peak, &rms);
    CHECK(rms <= -199);
    free(x);
}

static void test_hum(void)
{
    int64_t n = SEC(6);
    float *x = zeros(n), *y = zeros(n);
    add_sine(x, 0, n, 50, 0.3, SR);
    add_sine(x, 0, n, 1000, 0.3, SR);
    memcpy(y, x, n * sizeof *x);
    CHECK(dsp_hum_remove(y, n, SR, 50) == TC_OK);
    int64_t a = SEC(3), b = SEC(6);   /* after the notches settle */
    double drop = tone_db(x, a, b, 50, SR) - tone_db(y, a, b, 50, SR);
    double change = tone_db(y, a, b, 1000, SR) - tone_db(x, a, b, 1000, SR);
    printf("hum: 50 Hz reduced by %.1f dB, 1 kHz changed by %.3f dB\n", drop, change);
    CHECK(drop >= 30);
    CHECK(fabs(change) < 1.0);
    CHECK(dsp_hum_remove(y, n, SR, 55) == TC_E_ARG);
    free(x); free(y);
}

static void test_hiss(void)
{
    int64_t n = SEC(12);
    float *x = zeros(n), *y = zeros(n);
    for (int b = 0; b < 3; b++) add_sine(x, SEC(1 + 4 * b), SEC(3 + 4 * b), 1000, 0.3, SR);
    add_noise(x, 0, n, -38);
    memcpy(y, x, n * sizeof *x);

    CHECK(dsp_hiss_reduce(y, n, SR, 60) == TC_OK);
    double gap_in = rms_db_range(x, SEC(3.5), SEC(4.5)), gap_out = rms_db_range(y, SEC(3.5), SEC(4.5));
    double gap2_in = rms_db_range(x, SEC(7.5), SEC(8.5)), gap2_out = rms_db_range(y, SEC(7.5), SEC(8.5));
    double tone_in = tone_db(x, SEC(5.5), SEC(6.5), 1000, SR), tone_out = tone_db(y, SEC(5.5), SEC(6.5), 1000, SR);
    printf("hiss 60: gap noise %.1f -> %.1f dBFS, %.1f -> %.1f dBFS; tone %.2f -> %.2f dB\n",
           gap_in, gap_out, gap2_in, gap2_out, tone_in, tone_out);
    CHECK(gap_in - gap_out >= 10);
    CHECK(gap2_in - gap2_out >= 10);
    CHECK(fabs(tone_out - tone_in) < 2.0);
    CHECK(dsp_noise_floor_db(x, n, SR) - dsp_noise_floor_db(y, n, SR) >= 10);

    /* strength 0 leaves the signal alone; stronger removes more */
    float *z = zeros(n);
    memcpy(z, x, n * sizeof *x);
    CHECK(dsp_hiss_reduce(z, n, SR, 0) == TC_OK);
    double worst = 0;
    for (int64_t i = 0; i < n; i++) worst = fmax(worst, fabs(z[i] - x[i]));
    CHECK(worst < 1e-5);
    CHECK(dsp_hiss_reduce(z, n, SR, 100) == TC_OK);
    CHECK(rms_db_range(z, SEC(3.5), SEC(4.5)) < gap_out);
    CHECK(dsp_hiss_reduce(z, n, SR, 101) == TC_E_ARG);

    /* works at other rates and on odd lengths */
    int64_t m = 44100 * 3 + 123;
    float *w = zeros(m);
    add_noise(w, 0, m, -40);
    add_sine(w, 44100, 2 * 44100, 800, 0.3, 44100);
    CHECK(dsp_hiss_reduce(w, m, 44100, 50) == TC_OK);
    CHECK(rms_db_range(w, 0, 20000) < -48);
    free(w); free(x); free(y); free(z);
}

static void test_level_out(void)
{
    int64_t n = SEC(16);
    float *x = zeros(n), *y = zeros(n);
    add_sine(x, 0, SEC(6), 440, 0.02, SR);          /* quiet "speech" */
    add_sine(x, SEC(10), SEC(16), 440, 0.5, SR);    /* loud "speech" */
    add_noise(x, 0, n, -60);                        /* hiss everywhere, alone in 6..10 s */
    memcpy(y, x, n * sizeof *x);
    CHECK(dsp_level_out(y, n, SR) == TC_OK);

    double quiet_in = rms_db_range(x, SEC(2), SEC(5)), quiet_out = rms_db_range(y, SEC(2), SEC(5));
    double loud_in = rms_db_range(x, SEC(12), SEC(15)), loud_out = rms_db_range(y, SEC(12), SEC(15));
    double hiss_in = rms_db_range(x, SEC(7), SEC(9)), hiss_out = rms_db_range(y, SEC(7), SEC(9));
    float peak;
    dsp_level(y, n, &peak, NULL);
    printf("level: quiet %.1f -> %.1f, loud %.1f -> %.1f, hiss-only %.1f -> %.1f, peak %.2f dBFS\n",
           quiet_in, quiet_out, loud_in, loud_out, hiss_in, hiss_out, peak);
    CHECK(fabs(quiet_out - loud_out) < 6);
    CHECK_NEAR(peak, -1.0, 0.2);
    /* hiss gets only the final normalization gain, speech got much more on top */
    CHECK((hiss_out - hiss_in) <= (quiet_out - quiet_in) - 6);
    CHECK(dsp_level_out(y, 0, SR) == TC_OK);
    free(x); free(y);
}

static int peak_freq(const float *x, int64_t a, int64_t b, int sr)
{
    int best = 0;
    double bv = -1e9;
    for (int f = 50; f < 0.45 * sr && f < 6000; f += 5) {
        double v = tone_db(x, a, b, f, sr);
        if (v > bv) { bv = v; best = f; }
    }
    return best;
}

static void test_speed(void)
{
    int64_t n = SEC(1);
    float *x = zeros(n), *y;
    int64_t m;
    add_sine(x, 0, n, 1000, 0.5, SR);

    CHECK(dsp_speed_fix(x, n, SR, 2.0, &y, &m) == TC_OK);
    CHECK(m == 2 * n);
    if (m == 2 * n) {
        CHECK(abs(peak_freq(y, SEC(0.2), SEC(1.8), SR) - 500) <= 5);
        CHECK_NEAR(tone_db(y, SEC(0.2), SEC(1.8), 500, SR), -6.0, 0.3);
    }
    free(y);

    CHECK(dsp_speed_fix(x, n, SR, 0.5, &y, &m) == TC_OK);
    CHECK(m == n / 2);
    CHECK(abs(peak_freq(y, SEC(0.1), SEC(0.4), SR) - 2000) <= 10);
    free(y);

    CHECK(dsp_speed_fix(x, n, SR, 1.02, &y, &m) == TC_OK);
    CHECK(m == (int64_t)llround(n * 1.02));
    CHECK(abs(peak_freq(y, SEC(0.2), SEC(0.9), SR) - 980) <= 5);
    free(y);

    /* content above the new Nyquist is filtered, not folded back */
    memset(x, 0, n * sizeof *x);
    add_sine(x, 0, n, 20000, 0.5, SR);
    CHECK(dsp_speed_fix(x, n, SR, 0.5, &y, &m) == TC_OK);
    CHECK(rms_db_range(y, SEC(0.05), SEC(0.4)) < -50);
    free(y);
    CHECK(dsp_speed_fix(x, n, SR, 0.0, &y, &m) == TC_E_ARG);
    free(x);
}

static void test_clean_apply(void)
{
    int64_t n = SEC(2), m;
    float *x = zeros(n), *y;
    add_sine(x, 0, n, 440, 0.4, SR);
    clean_settings s;
    clean_settings_default(&s);
    CHECK(clean_apply(x, n, SR, &s, &y, &m) == TC_OK);     /* everything off: copy */
    CHECK(m == n && memcmp(x, y, n * sizeof *x) == 0);
    free(y);

    s.speed_on = 1; s.speed_coarse = 2.0; s.speed_fine_pct = 0;
    s.hum_on = 1; s.hum_f0 = 50; s.hiss_on = 1; s.hiss_strength = 40; s.level_on = 1;
    CHECK(clean_apply(x, n, SR, &s, &y, &m) == TC_OK);
    CHECK(m == 2 * n);
    float peak;
    dsp_level(y, m, &peak, NULL);
    CHECK_NEAR(peak, -1.0, 0.2);                            /* level ran last */
    free(y);
    free(x);
}

/* Voice-like sound: harmonics of a wandering pitch (95..175 Hz) in bursts with pauses. */
static void add_voice(float *x, int64_t n, int sr)
{
    double ph = 0;
    for (int64_t i = 0; i < n; i++) {
        double t = (double)i / sr;
        double f0 = 135 + 30 * sin(2 * TPI * t / 1.7) + 10 * sin(2 * TPI * t / 0.37);
        ph += 2 * TPI * f0 / sr;
        double env = fmax(0, sin(2 * TPI * t / 2.3)) * (0.5 + 0.5 * sin(2 * TPI * t / 0.29));
        double v = 0;
        for (int k = 1; k <= 12; k++) v += sin(k * ph) / k;
        x[i] += (float)(0.12 * env * v);
    }
}

static void test_hum_detect(void)
{
    int64_t n = SEC(40);
    float *x = zeros(n);
    add_voice(x, n, SR);
    add_noise(x, 0, n, -45);
    CHECK(dsp_hum_detect(x, n, SR) == 0);                 /* voice and hiss only */
    float *y = malloc(n * sizeof *y);
    for (int f0 = 50; f0 <= 60; f0 += 10) {
        memcpy(y, x, n * sizeof *y);
        add_sine(y, 0, n, f0, 0.003, SR);                 /* -50 dBFS, under the hiss */
        add_sine(y, 0, n, 2 * f0, 0.0015, SR);
        add_sine(y, 0, n, 3 * f0, 0.001, SR);
        CHECK(dsp_hum_detect(y, n, SR) == f0);
        memcpy(y, x, n * sizeof *y);
        add_sine(y, 0, n, 3 * f0, 0.004, SR);             /* only the third harmonic is strong */
        add_sine(y, 0, n, f0, 0.001, SR);
        add_sine(y, 0, n, 2 * f0, 0.001, SR);
        CHECK(dsp_hum_detect(y, n, SR) == f0);
    }
    /* steady tones that belong to neither family (music, a test tone) are no hum */
    memcpy(y, x, n * sizeof *y);
    add_sine(y, 0, n, 440, 0.05, SR);
    add_sine(y, 0, n, 85, 0.01, SR);
    CHECK(dsp_hum_detect(y, n, SR) == 0);
    memset(y, 0, n * sizeof *y);
    CHECK(dsp_hum_detect(y, n, SR) == 0);                 /* digital silence */
    CHECK(dsp_hum_detect(y, SEC(0.2), SR) == 0);          /* too short */
    free(x); free(y);
}

int main(void)
{
    test_level_and_floor();
    test_hum();
    test_hum_detect();
    test_hiss();
    test_level_out();
    test_speed();
    test_clean_apply();
    TEST_DONE();
}
