#include <stdlib.h>
#include <string.h>

#include "dsp.h"
#include "measure.h"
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

/* Faint "speech": 600 ms of syllables (4 Hz) in every second, a 220 Hz voice of rms_db
 * (about; the syllables' swell lifts its peaks) */
static void add_syllables(float *x, int64_t n, double rms_db)
{
    double amp = pow(10.0, rms_db / 20.0) * 1.6;
    for (int64_t i = 0; i < n; i++) {
        double t = (double)i / SR;
        if (fmod(t, 1.0) >= 0.6) continue;
        x[i] += (float)(amp * (0.5 + 0.5 * sin(2 * TPI * 4 * t)) * sin(2 * TPI * 220 * t));
    }
}

/* A note of hiss alone is not lifted (it was: its peak to -1 dBFS, 60 dB and more), nor one of
 * hiss and a click; a faint voice over hiss, even one under the rider's gate, is, its loudest to
 * -1 dBFS as ever; the step lifts at most 50 dB (all a near-silent note's hiss gets). */
static void test_level_hiss_only(void)
{
    int64_t n = SEC(8);
    float *x = zeros(n), *y = zeros(n);
    add_noise(x, 0, n, -75);
    memcpy(y, x, n * sizeof *x);
    CHECK(dsp_level_out(y, n, SR) == TC_OK);
    double in = rms_db_range(x, 0, n), out = rms_db_range(y, 0, n);
    printf("level, hiss only: %.1f -> %.1f dBFS\n", in, out);
    CHECK(out <= in + 0.1);
    memcpy(y, x, n * sizeof *x);
    CHECK(dsp_level_out_to(y, n, SR, CLEAN_LEVEL_MAX) == TC_OK);   /* a louder target does not lift it either */
    CHECK(rms_db_range(y, 0, n) <= in + 0.1);

    /* nor with a click in it (a button, a knock), here or with the presets */
    add_sine(x, SEC(1), SEC(1.002), 3000, 0.5, SR);
    in = rms_db_range(x, 0, n);
    memcpy(y, x, n * sizeof *x);
    CHECK(dsp_level_out(y, n, SR) == TC_OK);
    printf("level, hiss and a click: %.1f -> %.1f dBFS\n", in, rms_db_range(y, 0, n));
    CHECK(rms_db_range(y, 0, n) <= in + 0.1);
    for (int p = CLEAN_PRESET_LIGHT; p <= CLEAN_PRESET_STRONG; p++) {
        clean_settings cs;
        clean_settings_default(&cs);
        clean_preset(&cs, p, 0);
        float *o = NULL;
        int64_t on = 0;
        CHECK(clean_apply(x, n, SR, &cs, &o, &on) == TC_OK);
        CHECK(rms_db_range(o, SEC(2), SEC(8)) <= rms_db_range(x, SEC(2), SEC(8)) + 0.1);
        free(o);
    }

    /* a faint voice 10 dB over the hiss, and one about as loud as the hiss (under the gate) */
    double voice[2] = { -50, -56 };
    for (int v = 0; v < 2; v++) {
        memset(x, 0, (size_t)n * sizeof *x);
        add_noise(x, 0, n, -60);
        add_syllables(x, n, voice[v]);
        memcpy(y, x, n * sizeof *x);
        CHECK(dsp_level_out(y, n, SR) == TC_OK);
        float pk, rms, rms_in;
        dsp_level(x, n, NULL, &rms_in);
        dsp_level(y, n, &pk, &rms);
        printf("level, voice at %.0f over hiss at -60: %.1f -> %.1f dBFS, peak %.1f\n", voice[v], rms_in, rms, pk);
        CHECK(rms - rms_in > 30);
        CHECK_NEAR(pk, -1.0, 0.2);                  /* the quieter one too: its 43 dB are under the cap */
    }

    /* a whisper of a tone over deep hiss */
    memset(x, 0, (size_t)n * sizeof *x);
    add_noise(x, 0, n, -100);
    add_sine(x, SEC(2), SEC(6), 440, 0.0003, SR);
    memcpy(y, x, n * sizeof *x);
    CHECK(dsp_level_out(y, n, SR) == TC_OK);
    double t_in = tone_db(x, SEC(3), SEC(5), 440, SR), t_out = tone_db(y, SEC(3), SEC(5), 440, SR);
    double h_in = rms_db_range(x, SEC(7), SEC(8)), h_out = rms_db_range(y, SEC(7), SEC(8));
    printf("level, near silence: tone %.1f -> %.1f dB, hiss %.1f -> %.1f dBFS\n", t_in, t_out, h_in, h_out);
    CHECK(t_out - t_in <= 18 + 50 + 0.5 && t_out - t_in > 50);
    CHECK(h_out - h_in <= 50.5);
    free(x); free(y);
}

/* One word of len s at t0 s: a voice of 180 Hz at amp_db and two overtones, two syllables to the
 * 0.5 s (its rms 6 dB under amp_db) */
static void add_word(float *x, double t0, double len, double amp_db)
{
    double amp = pow(10.0, amp_db / 20.0);
    for (int64_t i = SEC(t0); i < SEC(t0 + len); i++) {
        double t = (double)i / SR, e = 0.5 + 0.5 * sin(2 * TPI * 4 * (t - t0) - TPI / 2);
        x[i] += (float)(amp * e * (sin(2 * TPI * 180 * t) + 0.5 * sin(2 * TPI * 540 * t) + 0.3 * sin(2 * TPI * 1260 * t)));
    }
}

/* What the level step lifts x by (its peak's dB), and what the volume graph says it would
 * (dsp_level_gain_db on x's 20 ms frames, its most); x is left alone. */
static double level_lift(const float *x, int64_t n, double *graph_db)
{
    float *y = malloc((size_t)n * sizeof *y);
    memcpy(y, x, (size_t)n * sizeof *y);
    CHECK(dsp_level_out(y, n, SR) == TC_OK);
    float pin, pout;
    dsp_level(x, n, &pin, NULL);
    dsp_level(y, n, &pout, NULL);
    free(y);
    int64_t fl = SR / 50, nf = (n + fl - 1) / fl;
    float *ms = calloc((size_t)nf, sizeof *ms), *pk = calloc((size_t)nf, sizeof *pk), *g = calloc((size_t)nf, sizeof *g);
    for (int64_t f = 0; f < nf; f++) {
        int64_t a = f * fl, b = a + fl < n ? a + fl : n;
        double s2 = 0;
        for (int64_t i = a; i < b; i++) {
            s2 += (double)x[i] * x[i];
            if (fabsf(x[i]) > pk[f]) pk[f] = fabsf(x[i]);
        }
        ms[f] = (float)(s2 / (double)(b - a));
    }
    clean_settings off;
    clean_defaults(&off);
    int hiss = clean_level_hiss(x, n, SR, &off);
    CHECK(hiss == 0 || hiss == 1);
    CHECK(dsp_level_gain_db(ms, pk, nf, fl, SR, -20, hiss, g) == TC_OK);
    *graph_db = -1e9;
    for (int64_t f = 0; f < nf; f++) if (g[f] > *graph_db) *graph_db = g[f];
    free(ms); free(pk); free(g);
    return pout - pin;
}

/* A single short word in a long note of hiss, as loud as the hiss: lifted as ever (its
 * loudest to -1 dBFS), though most of the note's 100 ms blocks are hiss alone; and so is a
 * note of a single word too short to tell its level's moves from hiss's (0.15 s, over hiss or
 * digital silence). The volume graph says the same. */
static void test_level_short_word(void)
{
    const double secs[3] = { 2, 8, 30 };
    for (int k = 0; k < 3; k++) {
        int64_t n = SEC(secs[k]);
        float *x = zeros(n);
        add_noise(x, 0, n, -60);
        add_word(x, secs[k] / 3, 0.4, -54);          /* its rms about -60: as loud as the hiss */
        double g, lift = level_lift(x, n, &g);
        float pin;
        dsp_level(x, n, &pin, NULL);
        printf("level, a word in %.0f s of hiss: lift %.1f dB (to %.1f dBFS), graph %.1f dB\n", secs[k], lift,
               pin + lift, g);
        CHECK_NEAR(pin + lift, -1.0, 0.2);
        CHECK_NEAR(g, lift, 0.5);
        free(x);
    }

    struct { double len, hiss_db, amp_db; } sh[3] = { { 0.15, -60, -50 }, { 0.14, 0, -30 }, { 0.3, -60, -50 } };
    for (int k = 0; k < 3; k++) {
        int64_t n = SEC(sh[k].len);
        float *x = zeros(n);
        if (sh[k].hiss_db < 0) add_noise(x, 0, n, sh[k].hiss_db);
        add_word(x, 0, sh[k].len, sh[k].amp_db);
        double g, lift = level_lift(x, n, &g);
        float pin;
        dsp_level(x, n, &pin, NULL);
        printf("level, a %.2f s word at %.0f over %s: lift %.1f dB (to %.1f dBFS), graph %.1f dB\n", sh[k].len,
               sh[k].amp_db, sh[k].hiss_db < 0 ? "hiss" : "silence", lift, pin + lift, g);
        CHECK_NEAR(pin + lift, -1.0, 0.2);
        CHECK(g >= lift - 0.5 && g <= lift + 1.5);   /* the graph's frame gains peak a little over the whole's */
        free(x);
    }
}

/* The peak step lifts up to 50 dB: a voice 2 dB over hiss at -60 to -1 dBFS (it needs 47),
 * tone bursts at -65 over hiss at -70 by all 50 dB (they need more). */
static void test_level_step_cap(void)
{
    int64_t n = SEC(8);
    float *x = zeros(n);
    add_noise(x, 0, n, -60);
    add_syllables(x, n, -58);
    double g, lift = level_lift(x, n, &g);
    float pin;
    dsp_level(x, n, &pin, NULL);
    printf("level, voice at -58 over hiss at -60: lift %.1f dB (to %.1f dBFS)\n", lift, pin + lift);
    CHECK_NEAR(pin + lift, -1.0, 0.2);

    memset(x, 0, (size_t)n * sizeof *x);
    add_noise(x, 0, n, -70);
    for (double t = 0; t + 0.12 <= 8; t += 0.25) add_sine(x, SEC(t), SEC(t + 0.12), 500, pow(10.0, -65 / 20.0) * sqrt(2.0), SR);
    lift = level_lift(x, n, &g);
    dsp_level(x, n, &pin, NULL);
    printf("level, tone bursts at -65 over hiss at -70: lift %.1f dB (to %.1f dBFS)\n", lift, pin + lift);
    CHECK_NEAR(lift, 50.0, 0.1);
    free(x);
}

/* Pink hiss of rms_db (Kellet's filter on the test noise: much of it low, so its level swings
 * more than white hiss's) added to x[a, b). */
static void add_pink(float *x, int64_t a, int64_t b, double rms_db)
{
    float *p = zeros(b - a);
    double b0 = 0, b1 = 0, b2 = 0, b3 = 0, b4 = 0, b5 = 0, b6 = 0, s2 = 0;
    for (int64_t i = 0; i < b - a; i++) {
        double w = lcg_noise();
        b0 = 0.99886 * b0 + w * 0.0555179; b1 = 0.99332 * b1 + w * 0.0750759; b2 = 0.96900 * b2 + w * 0.1538520;
        b3 = 0.86650 * b3 + w * 0.3104856; b4 = 0.55000 * b4 + w * 0.5329522; b5 = -0.7616 * b5 - w * 0.0168980;
        p[i] = (float)(b0 + b1 + b2 + b3 + b4 + b5 + b6 + w * 0.5362);
        b6 = w * 0.115926;
        s2 += (double)p[i] * p[i];
    }
    double g = pow(10.0, rms_db / 20.0) / sqrt(s2 / (double)(b - a) + 1e-30);
    for (int64_t i = 0; i < b - a; i++) x[a + i] += (float)(g * p[i]);
    free(p);
}

/* A steady word of len s at t0 s: 180 Hz and two overtones, rms_db all through. */
static void add_tone_word(float *x, double t0, double len, double rms_db)
{
    double amp = pow(10.0, rms_db / 20.0) / sqrt((1 + 0.25 + 0.09) / 2);
    for (int64_t i = SEC(t0); i < SEC(t0 + len); i++) {
        double t = (double)i / SR;
        x[i] += (float)(amp * (sin(2 * TPI * 180 * t) + 0.5 * sin(2 * TPI * 540 * t) + 0.3 * sin(2 * TPI * 1260 * t)));
    }
}

/* The volume graph's most over x placed at sample at of a side (its 20 ms frames on the side's grid,
 * not the note's), with the judgement hiss. */
static double side_graph_db(const float *x, int64_t n, int64_t at, int hiss)
{
    int64_t fl = SR / 50, f0 = at / fl, f1 = (at + n + fl - 1) / fl, nf = f1 - f0;
    float *ms = calloc((size_t)nf, sizeof *ms), *pk = calloc((size_t)nf, sizeof *pk), *g = calloc((size_t)nf, sizeof *g);
    for (int64_t f = 0; f < nf; f++) {
        double s2 = 0;
        for (int64_t k = (f0 + f) * fl; k < (f0 + f + 1) * fl; k++) {
            double v = k >= at && k < at + n ? x[k - at] : 0;   /* the side is silent around the note */
            s2 += v * v;
            if (fabs(v) > pk[f]) pk[f] = (float)fabs(v);
        }
        ms[f] = (float)(s2 / (double)fl);
    }
    CHECK(dsp_level_gain_db(ms, pk, nf, fl, SR, -20, hiss, g) == TC_OK);
    double most = -1e9;
    for (int64_t f = 0; f < nf; f++) if (g[f] > most) most = g[f];
    free(ms); free(pk); free(g);
    return most;
}

/* The hiss-alone rule (dsp.h). A lone short word as loud as the hiss (0.1 and 0.2 s in 8 s) is
 * lifted as ever, and so is faint speech in a short note (1 to 2 s); a last frame of a sample
 * or a few does not make pink hiss look like more than hiss (0.5 to 3 s); and the judgement
 * is made after the steps before the level step, as the volume graph shows it. */
static void test_level_hiss_rule(void)
{
    clean_settings off;
    clean_defaults(&off);
    const double wl[2] = { 0.1, 0.2 };
    for (int k = 0; k < 2; k++) {
        int64_t n = SEC(8);
        float *x = zeros(n);
        add_noise(x, 0, n, -60);
        add_tone_word(x, 3.01, wl[k], -60);
        double g, lift = level_lift(x, n, &g);
        float pin;
        dsp_level(x, n, &pin, NULL);
        printf("level, a %.1f s word as loud as the hiss in 8 s: lift %.1f dB (to %.1f dBFS), graph %.1f dB\n", wl[k],
               lift, pin + lift, g);
        CHECK(clean_level_hiss(x, n, SR, &off) == 0);
        CHECK_NEAR(pin + lift, -1.0, 0.2);
        CHECK(g > 30);
        free(x);
    }

    const double ns[3] = { 1, 1.5, 2 };
    for (int k = 0; k < 3; k++) {
        int64_t n = SEC(ns[k]);
        float *x = zeros(n);
        add_noise(x, 0, n, -60);
        add_syllables(x, n, -60);
        double g, lift = level_lift(x, n, &g);
        float pin;
        dsp_level(x, n, &pin, NULL);
        printf("level, faint speech in %.1f s: lift %.1f dB (to %.1f dBFS), graph %.1f dB\n", ns[k], lift, pin + lift, g);
        CHECK(clean_level_hiss(x, n, SR, &off) == 0);
        CHECK_NEAR(pin + lift, -1.0, 0.2);
        free(x);
    }

    /* the tail silent: counted as a frame, it would sink the hiss under what the note's frames are */
    const double ps[3] = { 0.5, 0.6, 3 };
    const int64_t tail[3] = { 0, 1, SR / 100 - 1 };
    for (int k = 0; k < 3; k++)
        for (int t = 0; t < 3; t++) {
            int64_t n = SEC(ps[k]) + tail[t];
            float *x = zeros(n);
            add_pink(x, 0, n - tail[t], -60);
            double g, lift = level_lift(x, n, &g);
            printf("level, pink hiss %.1f s and %lld samples: lift %.1f dB, graph %.1f dB\n", ps[k], (long long)tail[t],
                   lift, g);
            CHECK(clean_level_hiss(x, n, SR, &off) == 1);
            CHECK(lift <= 0.1 && g <= 0.1);
            free(x);
        }

    /* a 150 Hz drone in half a note of hiss: more than hiss, but under a low cut at 300 Hz nothing is
     * left of it; the export with that cut does not lift the note, and nor does the graph */
    int64_t n = SEC(4);
    float *x = zeros(n);
    add_noise(x, 0, n, -60);
    add_sine(x, SEC(2), n, 150, pow(10.0, -45 / 20.0) * sqrt(2.0), SR);
    clean_settings cut = off;
    cut.lowcut_on = 1;
    cut.lowcut_hz = 300;
    cut.level_on = 1;
    int h_off = clean_level_hiss(x, n, SR, &off), h_cut = clean_level_hiss(x, n, SR, &cut);
    CHECK(h_off == 0 && h_cut == 1);
    float *y = NULL;
    int64_t m = 0;
    CHECK(clean_apply(x, n, SR, &cut, &y, &m) == TC_OK && m == n);
    float pin, pout;
    dsp_level(x, n, &pin, NULL);
    dsp_level(y, m, &pout, NULL);
    double g_cut = side_graph_db(x, n, 12345, h_cut), g_off = side_graph_db(x, n, 12345, h_off);
    printf("level, a drone under the low cut: export %.1f dB, graph %.1f dB (without the cut %.1f dB)\n", pout - pin,
           g_cut, g_off);
    CHECK(pout <= pin + 0.1 && g_cut <= 0.1);
    CHECK(g_off > 10);
    free(y);
    free(x);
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


/* ---- the optional cleaning steps ---- */

static void test_defaults_unchanged(void)
{
    /* the new knobs at their defaults leave the old results as they were, bit for bit */
    int64_t n = SEC(8), m;
    float *x = zeros(n), *a = zeros(n), *b = zeros(n), *y;
    add_voice(x, n, SR);
    add_sine(x, 0, n, 50, 0.01, SR);
    add_noise(x, 0, n, -50);
    memcpy(a, x, n * sizeof *x);
    memcpy(b, x, n * sizeof *x);
    CHECK(dsp_hum_remove(a, n, SR, 50) == TC_OK && dsp_hum_remove_by(b, n, SR, 50, 100) == TC_OK);
    CHECK(memcmp(a, b, n * sizeof *a) == 0);
    memcpy(a, x, n * sizeof *x);
    memcpy(b, x, n * sizeof *x);
    CHECK(dsp_level_out(a, n, SR) == TC_OK && dsp_level_out_to(b, n, SR, -20) == TC_OK);
    CHECK(memcmp(a, b, n * sizeof *a) == 0);

    clean_settings s, d;
    clean_defaults(&s);
    clean_settings_default(&d);
    CHECK(memcmp(&s, &d, sizeof s) == 0);
    CHECK(!s.lowcut_on && !s.highcut_on && !s.clarity_on && !s.click_on && !s.gate_on);
    CHECK(s.level_db == CLEAN_LEVEL_DEF && s.hum_strength == CLEAN_HUM_DEF);
    s.hum_on = 1; s.hum_f0 = 50; s.hiss_on = 1; s.hiss_strength = 40; s.level_on = 1;
    CHECK(clean_apply(x, n, SR, &s, &y, &m) == TC_OK);
    memcpy(a, x, n * sizeof *x);
    dsp_hum_remove(a, n, SR, 50);
    dsp_hiss_reduce(a, n, SR, 40);
    dsp_level_out(a, n, SR);
    CHECK(m == n && memcmp(a, y, n * sizeof *a) == 0);
    free(y); free(x); free(a); free(b);
}

static void test_hum_strength(void)
{
    int64_t n = SEC(6);
    float *x = zeros(n), *y = zeros(n);
    add_sine(x, 0, n, 50, 0.3, SR);
    add_sine(x, 0, n, 1000, 0.3, SR);
    double drop[3], prev = 1e9;
    int st[3] = { 25, 50, 75 };
    for (int k = 0; k < 3; k++) {
        memcpy(y, x, n * sizeof *x);
        CHECK(dsp_hum_remove_by(y, n, SR, 50, st[k]) == TC_OK);
        drop[k] = tone_db(x, SEC(3), SEC(6), 50, SR) - tone_db(y, SEC(3), SEC(6), 50, SR);
        CHECK(drop[k] > 0 && (k == 0 || drop[k] > prev));
        prev = drop[k];
        CHECK(fabs(tone_db(y, SEC(3), SEC(6), 1000, SR) - tone_db(x, SEC(3), SEC(6), 1000, SR)) < 1.0);
    }
    printf("hum strength 25/50/75: 50 Hz down %.1f / %.1f / %.1f dB\n", drop[0], drop[1], drop[2]);
    CHECK_NEAR(drop[1], 6.0, 1.0);
    memcpy(y, x, n * sizeof *x);
    CHECK(dsp_hum_remove_by(y, n, SR, 50, 0) == TC_OK && memcmp(x, y, n * sizeof *x) == 0);
    CHECK(dsp_hum_remove_by(y, n, SR, 50, 101) == TC_E_ARG);
    free(x); free(y);
}

static void test_cuts_and_presence(void)
{
    int64_t n = SEC(4);
    float *x = zeros(n), *y = zeros(n);
    /* rumble 30 Hz and a 1 kHz voice tone: low cut at 100 Hz */
    add_sine(x, 0, n, 30, 0.3, SR);
    add_sine(x, 0, n, 1000, 0.3, SR);
    memcpy(y, x, n * sizeof *x);
    CHECK(dsp_lowcut(y, n, SR, 100) == TC_OK);
    double drop = tone_db(x, SEC(2), SEC(4), 30, SR) - tone_db(y, SEC(2), SEC(4), 30, SR);
    double chg = tone_db(y, SEC(2), SEC(4), 1000, SR) - tone_db(x, SEC(2), SEC(4), 1000, SR);
    printf("low cut 100 Hz: 30 Hz down %.1f dB, 1 kHz %+.3f dB\n", drop, chg);
    CHECK(drop >= 20);
    CHECK(fabs(chg) < 0.2);
    /* a DC offset goes too */
    memset(y, 0, n * sizeof *y);
    for (int64_t i = 0; i < n; i++) y[i] = 0.2f;
    CHECK(dsp_lowcut(y, n, SR, 40) == TC_OK && fabs(y[n - 1]) < 1e-3);

    /* hiss/whistle at 10 kHz and a 1 kHz voice tone: high cut at 6 kHz */
    memset(x, 0, n * sizeof *x);
    add_sine(x, 0, n, 10000, 0.3, SR);
    add_sine(x, 0, n, 1000, 0.3, SR);
    memcpy(y, x, n * sizeof *x);
    CHECK(dsp_highcut(y, n, SR, 6000) == TC_OK);
    drop = tone_db(x, SEC(2), SEC(4), 10000, SR) - tone_db(y, SEC(2), SEC(4), 10000, SR);
    chg = tone_db(y, SEC(2), SEC(4), 1000, SR) - tone_db(x, SEC(2), SEC(4), 1000, SR);
    printf("high cut 6 kHz: 10 kHz down %.1f dB, 1 kHz %+.3f dB\n", drop, chg);
    CHECK(drop >= 10);
    CHECK(fabs(chg) < 0.2);
    CHECK(dsp_highcut(y, n, SR, 30000) == TC_OK);          /* above Nyquist: no cut */

    /* presence: +6 dB asked for, near 3 kHz; far away nothing */
    memset(x, 0, n * sizeof *x);
    add_sine(x, 0, n, 3000, 0.1, SR);
    add_sine(x, 0, n, 200, 0.1, SR);
    memcpy(y, x, n * sizeof *x);
    CHECK(dsp_presence(y, n, SR, 6.0) == TC_OK);
    double g3 = tone_db(y, SEC(2), SEC(4), 3000, SR) - tone_db(x, SEC(2), SEC(4), 3000, SR);
    double g2 = tone_db(y, SEC(2), SEC(4), 200, SR) - tone_db(x, SEC(2), SEC(4), 200, SR);
    printf("presence +6 dB: 3 kHz %+.2f dB, 200 Hz %+.2f dB\n", g3, g2);
    CHECK_NEAR(g3, 6.0, 0.3);
    CHECK(fabs(g2) < 0.5);
    memcpy(y, x, n * sizeof *x);
    CHECK(dsp_presence(y, n, SR, 0) == TC_OK && memcmp(x, y, n * sizeof *x) == 0);
    free(x); free(y);
}

/* Sets of clicks in speech: single-sample spikes and a ringing 12-sample click. */
static void put_click(float *x, int64_t at, int kind, float amp)
{
    if (kind == 0) { x[at] += amp; return; }
    for (int k = 0; k < 12; k++) x[at + k] += amp * (k % 2 ? -1.0f : 1.0f) * expf(-0.35f * (float)k);
}

static void test_clicks(void)
{
    int64_t n = SEC(10);
    float *ref = zeros(n), *x, *y;
    add_voice(ref, n, SR);
    add_noise(ref, 0, n, -55);
    /* plosives: 8 ms noise bursts with an abrupt start, in the pauses and on voice */
    int64_t plos[4] = { SEC(2.1), SEC(4.6), SEC(6.9), SEC(8.8) };
    for (int k = 0; k < 4; k++)
        for (int64_t i = 0; i < SEC(0.008); i++) ref[plos[k] + i] += 0.25f * lcg_noise();
    x = malloc(n * sizeof *x);
    y = malloc(n * sizeof *y);
    memcpy(x, ref, n * sizeof *x);
    int64_t cl[8];
    for (int k = 0; k < 8; k++) {
        cl[k] = SEC(0.5 + 1.2 * k) + 37 * k;
        put_click(x, cl[k], k % 2, k % 3 ? 0.6f : -0.4f);
    }
    memcpy(y, x, n * sizeof *x);
    int64_t fixed = 0;
    CHECK(dsp_click_remove(y, n, SR, 50, &fixed) == TC_OK);
    printf("clicks: %lld repaired (8 put in)\n", (long long)fixed);
    CHECK(fixed >= 8 && fixed <= 12);
    for (int k = 0; k < 8; k++) {
        double before = 0, after = 0;
        for (int64_t i = cl[k] - 3; i < cl[k] + 16; i++) {
            before = fmax(before, fabs(x[i] - ref[i]));
            after = fmax(after, fabs(y[i] - ref[i]));
        }
        printf("  click %d: error %.3f -> %.4f\n", k, before, after);
        CHECK(after < 0.03 && after < before / 8);
    }
    /* the plosives are untouched */
    for (int k = 0; k < 4; k++) {
        int64_t diff = 0;
        for (int64_t i = plos[k] - 10; i < plos[k] + SEC(0.008) + 10; i++) diff += y[i] != x[i];
        CHECK(diff == 0);
    }
    /* away from the clicks the audio is not changed either (a rare noise spike aside) */
    int64_t changed = 0;
    for (int64_t i = 0; i < n; i++) changed += y[i] != x[i];
    CHECK(changed < 8 * 40);
    /* strength 0 is off, and quiet digital silence is left alone */
    memcpy(y, x, n * sizeof *x);
    CHECK(dsp_click_remove(y, n, SR, 0, NULL) == TC_OK && memcmp(x, y, n * sizeof *x) == 0);
    memset(y, 0, n * sizeof *y);
    CHECK(dsp_click_remove(y, n, SR, 100, &fixed) == TC_OK && fixed == 0);
    CHECK(dsp_click_remove(y, 5, SR, 100, NULL) == TC_OK && dsp_click_remove(y, n, SR, 101, NULL) == TC_E_ARG);
    free(ref); free(x); free(y);
}

static void test_gate(void)
{
    int64_t n = SEC(12);
    float *x = zeros(n), *y = zeros(n);
    /* words (voice bursts) with hiss at -50 dBFS between them */
    for (int w = 0; w < 4; w++) add_sine(x, SEC(1 + 3 * w), SEC(2.5 + 3 * w), 300 + 100 * w, 0.2, SR);
    add_noise(x, 0, n, -50);
    memcpy(y, x, n * sizeof *x);
    CHECK(dsp_gate(y, n, SR, 20) == TC_OK);
    double gap_in = rms_db_range(x, SEC(3.2), SEC(3.9)), gap_out = rms_db_range(y, SEC(3.2), SEC(3.9));
    double w_in = rms_db_range(x, SEC(4.2), SEC(5.3)), w_out = rms_db_range(y, SEC(4.2), SEC(5.3));
    printf("gate 20 dB: gap %.1f -> %.1f dBFS, word %.2f -> %.2f dBFS\n", gap_in, gap_out, w_in, w_out);
    CHECK_NEAR(gap_in - gap_out, 20, 2.5);
    CHECK_NEAR(w_in - w_out, 0, 0.1);
    /* the word's own onset and tail are intact */
    double on_in = rms_db_range(x, SEC(4.0), SEC(4.05)), on_out = rms_db_range(y, SEC(4.0), SEC(4.05));
    double tl_in = rms_db_range(x, SEC(5.45), SEC(5.5)), tl_out = rms_db_range(y, SEC(5.45), SEC(5.5));
    CHECK_NEAR(on_in - on_out, 0, 0.3);
    CHECK_NEAR(tl_in - tl_out, 0, 0.3);
    /* a decaying word ending (down to near the hiss) is kept for its length */
    memset(x, 0, n * sizeof *x);
    for (int64_t i = 0; i < SEC(1.5); i++)
        x[SEC(2) + i] = (float)(0.2 * exp(-3.0 * (double)i / SR) * sin(2 * TPI * 440.0 * (double)i / SR));
    add_noise(x, 0, n, -50);
    memcpy(y, x, n * sizeof *x);
    CHECK(dsp_gate(y, n, SR, 30) == TC_OK);
    double d1 = rms_db_range(x, SEC(2.6), SEC(2.8)) - rms_db_range(y, SEC(2.6), SEC(2.8));
    printf("gate: tail loss at 0.6 s after the start %.2f dB\n", d1);
    CHECK(d1 < 0.5);
    CHECK(rms_db_range(x, SEC(9), SEC(11)) - rms_db_range(y, SEC(9), SEC(11)) > 25);
    CHECK(dsp_gate(y, n, SR, 0) == TC_OK && dsp_gate(y, n, SR, 61) == TC_E_ARG);
    free(x); free(y);
}

static void test_level_target(void)
{
    int64_t n = SEC(16), m;
    float *x = zeros(n);
    add_voice(x, n, SR);
    add_noise(x, 0, n, -60);
    float *a = malloc(n * sizeof *a), *b = malloc(n * sizeof *b), *c = malloc(n * sizeof *c);
    memcpy(a, x, n * sizeof *x); memcpy(b, x, n * sizeof *x); memcpy(c, x, n * sizeof *x);
    CHECK(dsp_level_out_to(a, n, SR, -30) == TC_OK);
    CHECK(dsp_level_out_to(b, n, SR, -20) == TC_OK);
    CHECK(dsp_level_out_to(c, n, SR, -12) == TC_OK);
    float pa, pb, pc, ra, rb, rc;
    dsp_level(a, n, &pa, &ra); dsp_level(b, n, &pb, &rb); dsp_level(c, n, &pc, &rc);
    printf("level target -30/-20/-12: rms %.1f / %.1f / %.1f dBFS, peak %.2f / %.2f / %.2f\n", ra, rb, rc, pa, pb, pc);
    CHECK_NEAR(rb - ra, 10, 1.0);                   /* the target moves the whole level (the rider differs a little) */
    CHECK_NEAR(pb, -1.0, 0.1);
    CHECK_NEAR(pa, -11.0, 0.1);
    CHECK(rc > rb + 2 && pc <= -0.9);               /* louder, the peaks held at -1 dBFS */
    CHECK(dsp_level_out_to(a, n, SR, 3) == TC_E_ARG);
    clean_settings s;
    clean_defaults(&s);
    s.level_on = 1; s.level_db = -26;
    float *y;
    CHECK(clean_apply(x, n, SR, &s, &y, &m) == TC_OK);
    float py;
    dsp_level(y, m, &py, NULL);
    CHECK_NEAR(py, -7.0, 0.1);
    free(y); free(x); free(a); free(b); free(c);
}

static void test_clean_chain_steps(void)
{
    int64_t n = SEC(12), m;
    float *x = zeros(n), *y;
    add_voice(x, n, SR);
    add_sine(x, 0, n, 25, 0.1, SR);
    add_noise(x, 0, n, -48);
    x[SEC(3)] += 0.7f;
    clean_settings s;
    clean_defaults(&s);
    s.lowcut_on = 1; s.highcut_on = 1; s.clarity_on = 1; s.click_on = 1; s.gate_on = 1;
    s.hiss_on = 1; s.hum_on = 1; s.level_on = 1;
    CHECK(clean_apply(x, n, SR, &s, &y, &m) == TC_OK && m == n);
    float peak;
    dsp_level(y, m, &peak, NULL);
    CHECK_NEAR(peak, -1.0, 0.2);                            /* the spike is gone: level sees the voice */
    CHECK(tone_db(x, SEC(6), SEC(11), 25, SR) - tone_db(y, SEC(6), SEC(11), 25, SR) > 15);
    free(y);
    CHECK(clean_apply(x, 0, SR, &s, &y, &m) == TC_OK && m == 0);   /* empty is fine */
    free(y);
    free(x);
}

/* The Off / Light / Strong presets: Off cleans nothing, Light takes some hiss out (and
 * the hum, when there is some), Strong clearly more, and the voice keeps its level
 * (the volume is evened out in both, so the voice-to-hiss distance is what is compared). */
static void test_presets(void)
{
    int64_t n = SEC(24);
    float *x = zeros(n), *y = NULL;
    for (int k = 0; k < 8; k++) {                       /* a voice-like buzz of 1.6 s every 3 s, over hiss and hum */
        int64_t a = SEC(0.5 + 3 * k), b = a + SEC(1.6);
        for (int h = 1; h <= 6; h++) add_sine(x, a, b, 140 * h + 23 * k, 0.12 / h, SR);
    }
    add_noise(x, 0, n, -40);
    add_sine(x, 0, n, 50, 0.01, SR);
    int64_t m;
    double dist[CLEAN_PRESETS];
    for (int p = 0; p < CLEAN_PRESETS; p++) {
        clean_settings c;
        clean_defaults(&c);
        c.speed_on = 0;
        clean_preset(&c, p, 50);
        CHECK(clean_apply(x, n, SR, &c, &y, &m) == TC_OK && m == n);
        double voice = rms_db_range(y, SEC(1.0), SEC(1.8)), hiss = dsp_noise_floor_db(y, m, SR);
        dist[p] = voice - hiss;
        printf("preset %d: voice %.1f dB, hiss %.1f dB, distance %.1f dB, hum %.1f dB\n", p, voice, hiss, dist[p],
               tone_db(y, SEC(12), SEC(24), 50, SR));
        free(y);
        CHECK((p == CLEAN_PRESET_OFF) == (!c.hiss_on && !c.hum_on && !c.level_on && !c.lowcut_on && !c.highcut_on &&
                                          !c.clarity_on && !c.click_on && !c.gate_on));
    }
    CHECK(dist[CLEAN_PRESET_LIGHT] > dist[CLEAN_PRESET_OFF] + 4);
    CHECK(dist[CLEAN_PRESET_STRONG] > dist[CLEAN_PRESET_LIGHT] + 4);
    /* the hum step is on only when the side has hum, at its frequency; a preset leaves the speed alone */
    clean_settings c;
    clean_defaults(&c);
    c.speed_on = 1;
    c.speed_coarse = 2.0;
    clean_preset(&c, CLEAN_PRESET_LIGHT, 0);
    CHECK(!c.hum_on && c.speed_on && c.speed_coarse == 2.0);
    clean_preset(&c, CLEAN_PRESET_STRONG, 60);
    CHECK(c.hum_on && c.hum_f0 == 60 && c.speed_on);
    free(x);
}

/* A side for Auto: 60 s of the voice over hiss at hiss_db, and whatever the test adds. */
static float *auto_side(int64_t n, double hiss_db)
{
    float *x = zeros(n);
    add_voice(x, n, SR);
    add_noise(x, 0, n, hiss_db);
    return x;
}

static void auto_of(const float *x, int64_t n, const char *what, clean_auto_meas *m, clean_settings *c)
{
    CHECK(meas_auto_buffer(x, n, SR, m) == TC_OK);
    clean_defaults(c);
    clean_auto(c, m);
    printf("auto, %s: speech %.1f, hiss %.1f (%.1f dB over), rumble %.1f dB, top %.1f dB, %.1f clicks a minute,"
           " mains %d -> hiss %s %d, hum %d, low cut %d, high cut %d, clicks %s %d\n", what, m->speech_db, m->hiss_db,
           m->speech_db - m->hiss_db, m->rumble_db, m->top_db, m->clicks_min, m->mains_hz, c->hiss_on ? "on" : "off",
           c->hiss_strength, c->hum_on ? c->hum_f0 : 0, c->lowcut_on, c->highcut_on, c->click_on ? "on" : "off",
           c->click_strength);
    /* what every Auto does: the volume evened out, no gate, no clarity, the knobs on their steps */
    CHECK(c->level_on && !c->gate_on && !c->clarity_on && c->hiss_strength % 5 == 0 && c->click_strength % 5 == 0);
    CHECK(!c->hiss_on || (c->hiss_strength >= 10 && c->hiss_strength <= 60));
    CHECK(c->lowcut_hz == CLEAN_LOWCUT_DEF && c->highcut_hz == CLEAN_HIGHCUT_DEF && c->hum_strength == CLEAN_HUM_DEF);
}

/* Auto: little or no hiss reduction on a clean tape, more on a hissy one (never more than Strong's),
 * hum only where there is hum, the low cut only with rumble, the high cut only where the band is
 * hiss, clicks only where there are clicks; the same audio, the same choice. */
static void test_auto(void)
{
    /* the mapping: smooth, monotonic, within Strong's 60 % */
    int prev = 100;
    for (double snr = -10; snr <= 70; snr += 0.25) {
        int k = clean_auto_hiss(snr);
        CHECK(k <= prev && k <= 60 && k % 5 == 0 && (k == 0 || k >= 10));
        if (prev != 100) CHECK(prev - k <= 5 || (prev == 10 && k == 0));      /* no jumps but to off */
        prev = k;
    }
    CHECK(clean_auto_hiss(8) == 60 && clean_auto_hiss(12) == 60 && clean_auto_hiss(50) == 0 && clean_auto_hiss(NAN) == 0);
    for (double snr = 20; snr <= 30; snr += 0.5) CHECK(clean_auto_hiss(snr) >= 30 && clean_auto_hiss(snr) <= 45);
    prev = -1;
    for (double r = 0; r <= 200; r += 0.25) {
        int k = clean_auto_clicks(r);
        CHECK(k >= prev && k <= 60 && (k == 0 || k >= 30));
        prev = k;
    }
    CHECK(clean_auto_clicks(0) == 0 && clean_auto_clicks(1) == 0 && clean_auto_clicks(2) == 30 &&
          clean_auto_clicks(40) == 60 && clean_auto_clicks(1000) == 60);

    int64_t n = SEC(60);
    clean_auto_meas m, m2;
    clean_settings c, c2;
    /* a clean tape: almost no hiss, nothing else */
    float *x = auto_side(n, -80);
    auto_of(x, n, "clean tape", &m, &c);
    CHECK(!c.hiss_on || c.hiss_strength <= 10);
    CHECK(!c.hum_on && !c.lowcut_on && !c.highcut_on && !c.click_on && m.mains_hz == 0);
    /* the same audio again: the same measurements and choice, to the bit */
    CHECK(meas_auto_buffer(x, n, SR, &m2) == TC_OK && m.speech_db == m2.speech_db && m.hiss_db == m2.hiss_db &&
          m.rumble_db == m2.rumble_db && m.top_db == m2.top_db && m.clicks_min == m2.clicks_min &&
          m.mains_hz == m2.mains_hz);
    clean_defaults(&c2);
    clean_auto(&c2, &m2);
    CHECK(memcmp(&c, &c2, sizeof c) == 0);
    free(x);
    /* a typical microcassette: hiss 20..30 dB under the speech */
    x = auto_side(n, -48);
    auto_of(x, n, "typical tape", &m, &c);
    double snr = m.speech_db - m.hiss_db;
    CHECK(snr > 18 && snr < 32 && c.hiss_on && c.hiss_strength >= 30 && c.hiss_strength <= 45);
    CHECK(!c.hum_on && !c.lowcut_on && !c.click_on);
    CHECK(c.highcut_on);                            /* the voice has nothing over 7 kHz: there it is hiss */
    int typical = c.hiss_strength;
    /* a voice with sound of its own over 7 kHz (here an 8.5 kHz whistle in its syllables): no high cut */
    for (int64_t i = 0; i < n; i++) {
        double t = (double)i / SR, env = fmax(0, sin(2 * TPI * t / 2.3));
        x[i] += (float)(0.02 * env * sin(2 * TPI * 8500 * t));
    }
    auto_of(x, n, "bright voice", &m, &c);
    CHECK(m.top_db > CLEAN_AUTO_TOP_DB && !c.highcut_on && c.hiss_on);
    free(x);
    /* a hissy one: more, at most Strong's */
    x = auto_side(n, -36);
    auto_of(x, n, "hissy tape", &m, &c);
    CHECK(c.hiss_on && c.hiss_strength > typical && c.hiss_strength <= 60 && c.highcut_on && !c.lowcut_on);
    free(x);
    /* hum: on at its frequency, and it is not rumble */
    for (int f0 = 50; f0 <= 60; f0 += 10) {
        x = auto_side(n, -48);
        add_sine(x, 0, n, f0, 0.01, SR);
        add_sine(x, 0, n, 2 * f0, 0.005, SR);
        add_sine(x, 0, n, 3 * f0, 0.003, SR);
        auto_of(x, n, f0 == 50 ? "50 Hz hum" : "60 Hz hum", &m, &c);
        CHECK(c.hum_on && c.hum_f0 == f0 && !c.lowcut_on);
        free(x);
    }
    /* rumble: low, wandering sound under 75 Hz all along (a motor, handling) */
    x = auto_side(n, -48);
    {
        dsp_biquad lp[2];
        dsp_biquad_lowpass(&lp[0], 60, 0.707, SR);
        dsp_biquad_lowpass(&lp[1], 60, 0.707, SR);
        for (int64_t i = 0; i < n; i++) {
            float r = dsp_biquad_run(&lp[1], dsp_biquad_run(&lp[0], lcg_noise()));
            x[i] += 0.3f * r;
        }
    }
    auto_of(x, n, "rumble", &m, &c);
    CHECK(c.lowcut_on && c.lowcut_hz == 80 && !c.hum_on);
    free(x);
    /* clicks: off for one or two, on for many, stronger for more */
    int str[3];
    const int per_min[3] = { 1, 10, 60 };
    for (int t = 0; t < 3; t++) {
        x = auto_side(n, -55);
        for (int k = 0; k < per_min[t]; k++) {
            int64_t at = SEC(0.37 + 59.0 * k / per_min[t]);
            x[at] += 0.6f;
            x[at + 1] -= 0.4f;
        }
        char what[32];
        snprintf(what, sizeof what, "%d clicks", per_min[t]);
        auto_of(x, n, what, &m, &c);
        str[t] = c.click_on ? c.click_strength : 0;
        free(x);
    }
    CHECK(str[0] == 0 && str[1] >= 30 && str[2] > str[1] && str[2] <= 60);
    /* Auto leaves the speed repair and trim alone, as the presets do */
    clean_defaults(&c);
    c.speed_on = 1;
    c.speed_coarse = 2.0;
    c.trim_on = 0;
    clean_auto(&c, &m);
    CHECK(c.speed_on && c.speed_coarse == 2.0 && !c.trim_on);
    /* nothing measured (silence): only the volume */
    memset(&m, 0, sizeof m);
    m.speech_db = m.hiss_db = m.rumble_db = m.top_db = CLEAN_AUTO_NONE;
    clean_auto(&c, &m);
    CHECK(!c.hiss_on && !c.hum_on && !c.lowcut_on && !c.highcut_on && !c.click_on && c.level_on);
}

int main(void)
{
    test_defaults_unchanged();
    test_hum_strength();
    test_cuts_and_presence();
    test_clicks();
    test_gate();
    test_level_target();
    test_clean_chain_steps();
    test_level_and_floor();
    test_hum();
    test_hum_detect();
    test_hiss();
    test_level_out();
    test_level_hiss_only();
    test_level_short_word();
    test_level_step_cap();
    test_level_hiss_rule();
    test_speed();
    test_clean_apply();
    test_presets();
    test_auto();
    TEST_DONE();
}
