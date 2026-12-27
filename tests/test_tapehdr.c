/* The tape header (src/core/tapehdr.c): the bytes and their CRC, written and read back as they are,
 * and through a simulated microcassette: another speed (0.9 to 1.1, and half and double), wow and
 * flutter, a band of 300 Hz to 5 kHz, hiss, another level, a DC offset, clipping; amid speech-like
 * sound, at the start and at the end of a stretch. A wrong CRC, a lone tone and noise are no header.
 * Prints how far the speed read is from the speed the tape ran at, and the hiss it still reads
 * through. TAPES_HEADER_WAV=FILE.wav writes a header to listen to. */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "tapehdr.h"
#include "testutil.h"
#include "wav.h"

#define SR 48000

static th_info sample_info(void)
{
    th_info h;
    memset(&h, 0, sizeof h);
    h.tape_id = 7;
    h.side = 'A';
    snprintf(h.label, sizeof h.label, "T07");
    h.year = 2026;
    h.month = 12;
    h.day = 27;
    h.speed10 = 24;
    return h;
}

static int same_info(const th_info *a, const th_info *b)
{
    return a->tape_id == b->tape_id && a->side == b->side && !strcmp(a->label, b->label) && a->year == b->year &&
           a->month == b->month && a->day == b->day && a->speed10 == b->speed10 && a->at_end == b->at_end;
}

/* ---- a microcassette, simulated ---- */

typedef struct {
    double speed;               /* playback against writing: 1.05 plays 5 % fast */
    double wow, wow_hz;         /* slow speed changes: 0.003 is 0.3 % */
    double flutter, flutter_hz;
    int band;                   /* 300 Hz .. 5 kHz, fourth order each side */
    double snr_db;              /* hiss in the band against the header's RMS (0: none) */
    double gain_db;             /* the level after the tape */
    double ramp;                /* the level rises by this factor along the audio (0: none) */
    double dc;
    double clip_gain;           /* > 0: multiplied by it, then clipped at full scale */
} chan;

/* Biquads (RBJ): high-pass 300 Hz and low-pass 5 kHz, twice each. */
static void bandpass(float *y, int64_t m)
{
    for (int st = 0; st < 4; st++) {
        int hp = st < 2;
        double f0 = hp ? 300 : 5000, w0 = 2 * TPI * f0 / SR, al = sin(w0) / (2 * 0.7071), cw = cos(w0);
        double b0 = hp ? (1 + cw) / 2 : (1 - cw) / 2, b1 = hp ? -(1 + cw) : 1 - cw, b2 = b0;
        double a0 = 1 + al, a1 = -2 * cw, a2 = 1 - al;
        double x1 = 0, x2 = 0, y1 = 0, y2 = 0;
        for (int64_t i = 0; i < m; i++) {
            double v = (b0 * y[i] + b1 * x1 + b2 * x2 - a1 * y1 - a2 * y2) / a0;
            x2 = x1;
            x1 = y[i];
            y2 = y1;
            y1 = v;
            y[i] = (float)v;
        }
    }
}

/* x as played back: resampled along the speed (cubic), then the rest. The mean speed over the
 * input frames [a, b) (the pilot) goes to *mean_speed. */
static float *channel(const float *x, int64_t n, const chan *c, int64_t *nout, int64_t a, int64_t b, double *mean_speed)
{
    int64_t m = (int64_t)(n / (c->speed * (1 - c->wow - c->flutter))) + 16;
    float *y = calloc((size_t)m, sizeof *y);
    double p = 0, sum = 0;
    int64_t cnt = 0, k = 0;
    for (; k < m; k++) {
        double t = (double)k / SR;
        double sp = c->speed * (1 + c->wow * sin(2 * TPI * c->wow_hz * t) + c->flutter * sin(2 * TPI * c->flutter_hz * t + 1));
        int64_t i = (int64_t)floor(p);
        if (i + 2 >= n) break;
        double f = p - (double)i;
        double y0 = i > 0 ? x[i - 1] : x[i], y1 = x[i], y2 = x[i + 1], y3 = x[i + 2];
        y[k] = (float)(y1 + 0.5 * f * (y2 - y0 + f * (2 * y0 - 5 * y1 + 4 * y2 - y3 + f * (3 * (y1 - y2) + y3 - y0))));
        if (p >= (double)a && p < (double)b) {
            sum += sp;
            cnt++;
        }
        p += sp;
    }
    m = k;
    if (mean_speed) *mean_speed = cnt ? sum / (double)cnt : c->speed;
    if (c->band) bandpass(y, m);
    double g = pow(10, c->gain_db / 20);
    for (int64_t i = 0; i < m; i++) y[i] *= (float)(g * (c->ramp > 0 ? 1 + (c->ramp - 1) * (double)i / (double)m : 1));
    if (c->snr_db != 0) {
        /* hiss in the tape's band, against the header's own loudness (where it sounds) */
        double sum = 0, nsum = 0;
        int64_t cn = 0;
        for (int64_t i = 0; i < m; i++)
            if (fabsf(y[i]) > 1e-4f) {
                sum += (double)y[i] * y[i];
                cn++;
            }
        double rms = cn ? sqrt(sum / (double)cn) : 0.1;
        float *hiss = calloc((size_t)m, sizeof *hiss);
        add_noise(hiss, 0, m, 0);
        bandpass(hiss, m);
        for (int64_t i = 0; i < m; i++) nsum += (double)hiss[i] * hiss[i];
        double k = rms * pow(10, -c->snr_db / 20) / sqrt(nsum / (double)m + 1e-30);
        for (int64_t i = 0; i < m; i++) y[i] += (float)(k * hiss[i]);
        free(hiss);
    }
    for (int64_t i = 0; i < m; i++) {
        double v = y[i] + c->dc;
        if (c->clip_gain > 0) {
            v *= c->clip_gain;
            if (v > 1) v = 1;
            if (v < -1) v = -1;
        }
        y[i] = (float)v;
    }
    *nout = m;
    return y;
}

/* Speech-like sound: voiced bursts of harmonics with pauses, at about -20 dBFS. */
static void add_speech(float *x, int64_t a, int64_t b, uint32_t seed)
{
    double ph = 0;
    for (int64_t i = a; i < b; i++) {
        double t = (double)(i - a) / SR;
        double f0 = 120 + 40 * sin(t * 1.9 + seed) + 15 * sin(t * 11.0);
        ph += 2 * TPI * f0 / SR;
        double env = fmax(0, sin(t * 2 * TPI / 0.45 + seed)) * (0.6 + 0.4 * sin(t * 0.7));
        double v = 0;
        for (int h = 1; h <= 8; h++) v += sin(h * ph) / h;
        x[i] += (float)(0.12 * v * env);
    }
}

/* The header at `at` seconds into `len` seconds of quiet hiss (and speech after it when speech). */
static float *side_with_header(const th_info *h, double at, double len, int speech, int64_t *n, int64_t *h0, int64_t *h1)
{
    float *hd;
    int64_t hn;
    CHECK(th_encode(h, SR, &hd, &hn) == 0);
    *n = (int64_t)(len * SR);
    float *x = calloc((size_t)*n, sizeof *x);
    add_noise(x, 0, *n, -70);
    *h0 = (int64_t)(at * SR);
    *h1 = *h0 + hn;
    for (int64_t i = 0; i < hn && *h0 + i < *n; i++) x[*h0 + i] += hd[i];
    if (speech) {
        if (*h0 > SR) add_speech(x, SR / 4, *h0 - SR / 2, 3);
        if (*h1 + SR < *n) add_speech(x, *h1 + SR, *n - SR / 4, 5);
    }
    free(hd);
    return x;
}

static double g_max_err = 0;            /* the largest speed error read, in per cent */
static int g_cases = 0;

/* Plays the side through c and reads it: 1 when the header is found as written, with the speed
 * within tol_pct of what the tape ran at over the pilot. */
static int through(const th_info *h, const chan *c, double tol_pct, int quiet)
{
    int64_t n, h0, h1, m;
    float *x = side_with_header(h, 2.0, 12.0, 1, &n, &h0, &h1);
    double mean = 1;
    float *y = channel(x, n, c, &m, h0, h0 + (int64_t)(TH_PILOT_S * SR), &mean);
    th_found f;
    int rc = th_find(y, m, SR, &f);
    int ok = rc == 1 && same_info(&f.info, h);
    double err = ok ? fabs(f.speed / mean - 1) * 100 : 0;
    if (ok) {
        /* where it was found: the header as played, from its start to its end */
        double s_exp = (double)h0 / mean, e_exp = (double)h1 / mean;
        ok = fabs((double)f.start - s_exp) < 0.02 * SR && f.end >= (int64_t)e_exp - SR / 50 && f.end < (int64_t)e_exp + SR / 5;
        if (!ok && !quiet) printf("  at %.3f s .. %.3f s, expected %.3f .. %.3f\n", (double)f.start / SR,
                                  (double)f.end / SR, s_exp / SR, e_exp / SR);
    }
    if (ok && err > tol_pct) ok = 0;
    if (!quiet || !ok)
        printf("  speed %.3f wow %.1f %% band %d snr %4.1f dB gain %+5.1f dB dc %.2f clip %.0f: %s (speed read %.5f, ran %.5f, "
               "error %.4f %%, %d copies right)\n", c->speed, c->wow * 100, c->band, c->snr_db, c->gain_db, c->dc,
               c->clip_gain, ok ? "read" : rc == 1 ? "WRONG" : "not found", rc == 1 ? f.speed : 0, mean, err,
               rc == 1 ? f.copies : 0);
    if (ok) {
        if (err > g_max_err) g_max_err = err;
        g_cases++;
    }
    free(x);
    free(y);
    return ok;
}

static void test_bytes(void)
{
    th_info h = sample_info(), r;
    uint8_t b[TH_BYTES];
    th_pack(&h, b);
    CHECK(b[0] == 'T' && b[1] == 'H' && b[2] == TH_VERSION && b[3] == 'A');
    CHECK(th_unpack(b, &r) == 0 && same_info(&h, &r));
    /* every single bit wrong is caught by the CRC (or the magic) */
    int caught = 0;
    for (int i = 0; i < TH_BYTES * 8; i++) {
        uint8_t c[TH_BYTES];
        memcpy(c, b, sizeof c);
        c[i / 8] ^= (uint8_t)(1 << (i % 8));
        caught += th_unpack(c, &r) != 0;
    }
    CHECK(caught == TH_BYTES * 8);
    /* and two bits wrong in the payload, any two of a sample */
    int two = 0, tried = 0;
    for (int i = 24; i < 20 * 8; i += 7)
        for (int j = i + 1; j < 20 * 8; j += 11) {
            uint8_t c[TH_BYTES];
            memcpy(c, b, sizeof c);
            c[i / 8] ^= (uint8_t)(1 << (i % 8));
            c[j / 8] ^= (uint8_t)(1 << (j % 8));
            two += th_unpack(c, &r) != 0;
            tried++;
        }
    CHECK(two == tried);
    /* the CRC of "123456789" (CRC-16/CCITT-FALSE) */
    CHECK(th_crc16((const uint8_t *)"123456789", 9) == 0x29B1);
    /* dates */
    int y, m, d;
    th_date(th_days(2026, 12, 27), &y, &m, &d);
    CHECK(y == 2026 && m == 12 && d == 27);
    th_date(th_days(2000, 2, 29), &y, &m, &d);
    CHECK(y == 2000 && m == 2 && d == 29);
    CHECK(th_days(2000, 1, 1) == 0 && th_days(2000, 1, 2) == 1);
    /* the label: at most TH_LABEL, and no control characters */
    th_info l = h;
    memcpy(l.label, "Tape\x01" "1234", TH_LABEL);
    l.label[TH_LABEL] = 0;
    th_pack(&l, b);
    CHECK(th_unpack(b, &r) == 0 && !strcmp(r.label, "Tape?1234"));
    char t[96];
    th_describe(&h, t, sizeof t);
    CHECK(!strcmp(t, "T07 side A, written 2026-12-27"));
    /* the length: 4.65 s */
    CHECK_NEAR((double)th_length(SR) / SR, 4.65, 0.002);
    CHECK_NEAR((double)th_length(44100) / 44100, 4.65, 0.002);
}

/* Written and read back as it is, at a few rates; the tones are where they should be. */
static void test_clean(void)
{
    th_info h = sample_info();
    float *hd;
    int64_t hn;
    CHECK(th_encode(&h, SR, &hd, &hn) == 0);
    float pk = 0;
    for (int64_t i = 0; i < hn; i++) pk = fmaxf(pk, fabsf(hd[i]));
    CHECK_NEAR(pk, TH_AMP, 0.01);
    CHECK(fabsf(hd[0]) < 0.01f && fabsf(hd[hn - 1]) < 0.01f);          /* the fades */
    CHECK(tone_db(hd, SR / 10, SR, 1000, SR) > -7.5);                   /* the pilot: 1 kHz at -6 dB */
    const char *wav = getenv("TAPES_HEADER_WAV");
    if (wav && *wav) {
        CHECK(wav_write(wav, hd, hn, SR) == TC_OK);
        printf("a header (T07 side A) written to %s\n", wav);
    }
    free(hd);
    int rates[3] = { 48000, 44100, 16000 };
    for (int k = 0; k < 3; k++) {
        int sr = rates[k];
        CHECK(th_encode(&h, sr, &hd, &hn) == 0);
        int64_t n = hn + 5 * sr;
        float *x = calloc((size_t)n, sizeof *x);
        memcpy(x + 3 * sr, hd, (size_t)hn * sizeof *x);
        th_found f;
        CHECK(th_find(x, n, sr, &f) == 1);
        CHECK(same_info(&f.info, &h) && f.copies == TH_COPIES);
        CHECK_NEAR(f.speed, 1.0, 1e-4);
        CHECK_NEAR((double)f.start / sr, 3.0, 0.006);
        CHECK(f.end >= 3 * sr + hn && f.end <= 3 * sr + hn + sr / 10);
        printf("rate %d: speed read %.6f, header at %.4f .. %.4f s\n", sr, f.speed, (double)f.start / sr,
               (double)f.end / sr);
        free(x);
        free(hd);
    }
}

/* What is not a header: silence, hiss, speech, a lone tone, a header whose CRC is wrong. */
static void test_not_found(void)
{
    th_found f;
    int64_t n = 10 * SR;
    float *x = calloc((size_t)n, sizeof *x);
    CHECK(th_find(x, n, SR, &f) == 0);
    add_noise(x, 0, n, -30);
    CHECK(th_find(x, n, SR, &f) == 0);
    add_speech(x, 0, n, 1);
    CHECK(th_find(x, n, SR, &f) == 0);
    add_sine(x, SR, 6 * SR, 1000, 0.5, SR);                              /* a pilot with nothing after it */
    CHECK(th_find(x, n, SR, &f) == 0);
    free(x);
    /* every copy with one bit wrong: the CRC says no, alone and added up */
    th_info h = sample_info();
    uint8_t b[TH_BYTES];
    th_pack(&h, b);
    b[7] ^= 0x10;
    float *hd;
    int64_t hn;
    CHECK(th_encode_bytes(b, SR, &hd, &hn) == 0);
    n = hn + 4 * SR;
    x = calloc((size_t)n, sizeof *x);
    memcpy(x + 2 * SR, hd, (size_t)hn * sizeof *x);
    CHECK(th_find(x, n, SR, &f) == 0);
    free(x);
    free(hd);
    /* a header cut short (the recording began in its middle): not taken for one */
    CHECK(th_encode(&h, SR, &hd, &hn) == 0);
    int64_t from = (int64_t)(TH_PILOT_S * SR) + 2 * (int64_t)(TH_BYTES * 10 * SR / TH_BAUD + TH_GAP_S * SR);
    n = hn - from + SR;
    x = calloc((size_t)n, sizeof *x);
    memcpy(x, hd + from, (size_t)(hn - from) * sizeof *x);
    CHECK(th_find(x, n, SR, &f) == 0);
    free(x);
    free(hd);
}

/* Through the simulated tape. */
static void test_tape(void)
{
    th_info h = sample_info();
    puts("through a simulated microcassette:");
    double speeds[] = { 0.90, 0.93, 0.97, 1.0, 1.02, 1.05, 1.08, 1.10 };
    for (int i = 0; i < (int)(sizeof speeds / sizeof *speeds); i++) {
        chan c = { speeds[i], 0.003, 0.6, 0.002, 4.5, 1, 30, -14, 0, 0.03, 0 };
        CHECK(through(&h, &c, 0.5, 0));
    }
    /* level: very quiet, rising, clipped hard */
    chan quiet = { 1.04, 0.003, 0.5, 0.002, 5, 1, 30, -40, 0, 0.0, 0 };
    CHECK(through(&h, &quiet, 0.5, 0));
    chan ramp = { 0.96, 0.003, 0.8, 0.002, 3, 1, 30, -20, 6, 0.0, 0 };
    CHECK(through(&h, &ramp, 0.5, 0));
    chan clip = { 1.06, 0.003, 0.5, 0.002, 4, 1, 30, 0, 0, 0.1, 8 };
    CHECK(through(&h, &clip, 0.5, 0));
    /* the speed switch set wrong: half and double */
    chan half = { 0.5, 0.003, 0.5, 0.002, 4, 1, 30, -10, 0, 0, 0 };
    CHECK(through(&h, &half, 0.5, 0));
    chan dbl = { 2.0, 0.003, 0.5, 0.002, 4, 1, 30, -10, 0, 0, 0 };
    CHECK(through(&h, &dbl, 0.5, 0));
    /* more wow than a working recorder has: 1 % at 1 Hz */
    chan wow = { 1.03, 0.01, 1.0, 0.003, 6, 1, 30, -10, 0, 0, 0 };
    CHECK(through(&h, &wow, 1.0, 0));
    printf("speed read: largest error %.4f %% over %d cases (against the tape's speed over the pilot)\n", g_max_err,
           g_cases);
    CHECK(g_max_err < 0.3);
    /* how much hiss it reads through, at 1.07 with wow */
    double lowest = 99;
    for (double snr = 30; snr >= -12; snr -= 3) {
        chan c = { 1.07, 0.003, 0.6, 0.002, 4.5, 1, snr, -12, 0, 0.02, 0 };
        int ok = 1;
        for (int k = 0; k < 3 && ok; k++) ok = through(&h, &c, 1.0, 1);
        if (!ok) break;
        lowest = snr;
    }
    printf("read through hiss down to %.0f dB SNR (three tries each, at 1.07 with wow)\n", lowest);
    CHECK(lowest <= 12);
}

/* Amid speech, near the start and near the end of what is searched; and at the end of a side
 * (written there with at_end). */
static void test_context(void)
{
    th_info h = sample_info();
    int64_t n, h0, h1;
    float *x = side_with_header(&h, 0.5, 30, 1, &n, &h0, &h1);
    th_found f;
    CHECK(th_find(x, n, SR, &f) == 1 && same_info(&f.info, &h));
    CHECK(f.end <= h1 + SR / 5 && f.end >= h1);
    free(x);
    h.at_end = 1;
    h.side = 'B';
    x = side_with_header(&h, 24, 30, 1, &n, &h0, &h1);
    CHECK(th_find(x, n, SR, &f) == 1 && same_info(&f.info, &h) && f.info.at_end);
    CHECK_NEAR((double)f.start / SR, 24.0, 0.01);
    free(x);
}

int main(void)
{
    test_bytes();
    test_clean();
    test_not_found();
    test_context();
    test_tape();
    TEST_DONE();
}
