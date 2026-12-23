#include "dsp.h"
#include "fft.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define PI 3.14159265358979323846
#define SILENCE_DB (-200.0f)

static float pow_to_db(double p)
{
    return p > 1e-20 ? (float)(10.0 * log10(p)) : SILENCE_DB;
}

static int cmp_double(const void *a, const void *b)
{
    double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

/* ---- measurement ---- */

void dsp_level(const float *x, int64_t n, float *peak_db, float *rms_db)
{
    double peak = 0, sum = 0;
    for (int64_t i = 0; i < n; i++) {
        double a = fabs(x[i]);
        if (a > peak) peak = a;
        sum += (double)x[i] * x[i];
    }
    if (peak_db) *peak_db = pow_to_db(peak * peak);
    if (rms_db) *rms_db = n > 0 ? pow_to_db(sum / (double)n) : SILENCE_DB;
}

/* Mean-square of each 20 ms frame into a malloc'd array (last partial frame included). */
static double *frame_powers(const float *x, int64_t n, int sr, int64_t *count, int64_t *flen)
{
    int64_t fl = sr / 50;
    if (fl < 1) fl = 1;
    int64_t nf = (n + fl - 1) / fl;
    double *p = malloc((size_t)(nf > 0 ? nf : 1) * sizeof(double));
    if (!p) return NULL;
    for (int64_t f = 0; f < nf; f++) {
        int64_t a = f * fl, b = a + fl < n ? a + fl : n;
        double s = 0;
        for (int64_t i = a; i < b; i++) s += (double)x[i] * x[i];
        p[f] = s / (double)(b - a);
    }
    *count = nf;
    *flen = fl;
    return p;
}

float dsp_noise_floor_db(const float *x, int64_t n, int sr)
{
    int64_t nf, fl;
    if (n <= 0 || sr <= 0) return SILENCE_DB;
    double *p = frame_powers(x, n, sr, &nf, &fl);
    if (!p) return SILENCE_DB;
    qsort(p, (size_t)nf, sizeof(double), cmp_double);
    int64_t k = nf / 10 > 0 ? nf / 10 : 1;
    double s = 0;
    for (int64_t i = 0; i < k; i++) s += p[i];
    free(p);
    return pow_to_db(s / (double)k);
}

/* ---- biquads ---- */

static void biquad_set(dsp_biquad *b, double b0, double b1, double b2, double a0, double a1, double a2)
{
    b->b0 = b0 / a0; b->b1 = b1 / a0; b->b2 = b2 / a0;
    b->a1 = a1 / a0; b->a2 = a2 / a0;
    b->z1 = b->z2 = 0;
}

void dsp_biquad_notch(dsp_biquad *b, double f, double q, double sr)
{
    double w = 2 * PI * f / sr, c = cos(w), al = sin(w) / (2 * q);
    biquad_set(b, 1, -2 * c, 1, 1 + al, -2 * c, 1 - al);
}

void dsp_biquad_highpass(dsp_biquad *b, double f, double q, double sr)
{
    double w = 2 * PI * f / sr, c = cos(w), al = sin(w) / (2 * q);
    biquad_set(b, (1 + c) / 2, -(1 + c), (1 + c) / 2, 1 + al, -2 * c, 1 - al);
}

void dsp_biquad_lowpass(dsp_biquad *b, double f, double q, double sr)
{
    double w = 2 * PI * f / sr, c = cos(w), al = sin(w) / (2 * q);
    biquad_set(b, (1 - c) / 2, 1 - c, (1 - c) / 2, 1 + al, -2 * c, 1 - al);
}

/* RBJ peaking EQ: gain_db at f, width set by q. */
void dsp_biquad_peak(dsp_biquad *b, double f, double q, double gain_db, double sr)
{
    double w = 2 * PI * f / sr, c = cos(w), al = sin(w) / (2 * q), A = pow(10.0, gain_db / 40.0);
    biquad_set(b, 1 + al * A, -2 * c, 1 - al * A, 1 + al / A, -2 * c, 1 - al / A);
}

double dsp_biquad_db(const dsp_biquad *b, double f, double sr)
{
    double w = 2 * PI * f / sr, c1 = cos(w), s1 = sin(w), c2 = cos(2 * w), s2 = sin(2 * w);
    double nr = b->b0 + b->b1 * c1 + b->b2 * c2, ni = -(b->b1 * s1 + b->b2 * s2);
    double dr = 1 + b->a1 * c1 + b->a2 * c2, di = -(b->a1 * s1 + b->a2 * s2);
    double num = nr * nr + ni * ni, den = dr * dr + di * di;
    return den > 0 && num > 0 ? 10 * log10(num / den) : -200;
}

/* ---- hum detection ---- */

/* Power of one frequency in a windowed block (Goertzel). */
static double goertzel(const float *x, const float *win, int64_t n, double f, int sr)
{
    double c = 2 * cos(2 * PI * f / sr), s1 = 0, s2 = 0;
    for (int64_t i = 0; i < n; i++) {
        double s0 = x[i] * win[i] + c * s1 - s2;
        s2 = s1;
        s1 = s0;
    }
    return s1 * s1 + s2 * s2 - c * s1 * s2;
}

int dsp_hum_detect(const float *x, int64_t n, int sr)
{
    enum { MAXB = 60 };
    if (!x || sr < 400) return 0;
    int64_t bl = n < sr ? n : sr;
    if (bl < sr / 2) return 0;                    /* too short to resolve 5 Hz */
    int64_t nb = n / bl < MAXB ? n / bl : MAXB, start[MAXB];
    if (nb < 1) nb = 1;
    /* hum is there all the time, voices are not: judge by the quietest third of the blocks */
    double pw[MAXB], sorted[MAXB];
    for (int64_t k = 0; k < nb; k++) {
        start[k] = nb > 1 ? k * (n - bl) / (nb - 1) : 0;
        double e = 0;
        for (int64_t i = 0; i < bl; i++) e += (double)x[start[k] + i] * x[start[k] + i];
        pw[k] = sorted[k] = e;
    }
    qsort(sorted, (size_t)nb, sizeof(double), cmp_double);
    double limit = sorted[(nb - 1) / 3];
    if (limit <= 0) return 0;                     /* digital silence */
    float *win = malloc((size_t)bl * sizeof *win);
    if (!win) return 0;
    for (int64_t i = 0; i < bl; i++) win[i] = (float)(0.5 - 0.5 * cos(2 * PI * (double)i / (double)(bl - 1)));
    /* per block, how far each line stands above its neighbours (mean over the
     * harmonics); the median over the blocks ignores the few where a voice
     * harmonic happens to sit on a hum line */
    double sc[2][MAXB];
    int used = 0;
    for (int64_t k = 0; k < nb; k++) {
        if (pw[k] > limit) continue;
        const float *b = x + start[k];
        for (int m = 0; m < 2; m++) {
            sc[m][used] = 0;
            for (int h = 1; h <= 3; h++) {
                double f = (m ? 60.0 : 50.0) * h;
                double line = goertzel(b, win, bl, f, sr);
                double side = 0.5 * (goertzel(b, win, bl, f - 5, sr) + goertzel(b, win, bl, f + 5, sr));
                sc[m][used] += 10 * log10((line + 1e-20) / (side + 1e-20)) / 3;
            }
        }
        used++;
    }
    free(win);
    double score[2];
    for (int m = 0; m < 2; m++) {
        qsort(sc[m], (size_t)used, sizeof(double), cmp_double);
        score[m] = used % 2 ? sc[m][used / 2] : 0.5 * (sc[m][used / 2 - 1] + sc[m][used / 2]);
    }
    int best = score[1] > score[0];
    if (score[best] < 10 || score[best] < score[!best] + 3) return 0;
    return best ? 60 : 50;
}

int dsp_hum_remove(float *x, int64_t n, int sr, int f0)
{
    dsp_biquad bq[5];
    int nb = 0;
    if ((!x && n > 0) || n < 0 || sr <= 0 || (f0 != 50 && f0 != 60)) return TC_E_ARG;
    for (int h = 1; h <= 5; h++)
        if (f0 * h < 0.45 * sr) dsp_biquad_notch(&bq[nb++], f0 * h, 30.0, sr);
    for (int64_t i = 0; i < n; i++) {
        float v = x[i];
        for (int k = 0; k < nb; k++) v = dsp_biquad_run(&bq[k], v);
        x[i] = v;
    }
    return TC_OK;
}

int dsp_hum_remove_by(float *x, int64_t n, int sr, int f0, int strength)
{
    if (strength < 0 || strength > 100) return TC_E_ARG;
    if (strength == 100) return dsp_hum_remove(x, n, sr, f0);
    if ((!x && n > 0) || n < 0 || sr <= 0 || (f0 != 50 && f0 != 60)) return TC_E_ARG;
    if (strength == 0) return TC_OK;
    dsp_biquad bq[5];
    int nb = 0;
    float k = (float)strength / 100.0f;
    for (int h = 1; h <= 5; h++)
        if (f0 * h < 0.45 * sr) dsp_biquad_notch(&bq[nb++], f0 * h, 30.0, sr);
    for (int64_t i = 0; i < n; i++) {
        float v = x[i];
        for (int j = 0; j < nb; j++) v = dsp_biquad_run(&bq[j], v);
        x[i] = x[i] + k * (v - x[i]);          /* a shallower notch: the notched part mixed in */
    }
    return TC_OK;
}

/* ---- cuts and presence ---- */

/* Fourth-order Butterworth as two sections: the Q of each is fixed by the order. */
#define BW4_Q1 0.5411961
#define BW4_Q2 1.3065630

static int cut(float *x, int64_t n, int sr, double hz, int high)
{
    if ((!x && n > 0) || n < 0 || sr <= 0 || !(hz > 0)) return TC_E_ARG;
    if (hz >= 0.45 * sr) return TC_OK;         /* nothing to cut below Nyquist */
    dsp_biquad bq[2];
    if (high) { dsp_biquad_lowpass(&bq[0], hz, BW4_Q1, sr); dsp_biquad_lowpass(&bq[1], hz, BW4_Q2, sr); }
    else { dsp_biquad_highpass(&bq[0], hz, BW4_Q1, sr); dsp_biquad_highpass(&bq[1], hz, BW4_Q2, sr); }
    for (int64_t i = 0; i < n; i++) x[i] = dsp_biquad_run(&bq[1], dsp_biquad_run(&bq[0], x[i]));
    return TC_OK;
}

int dsp_lowcut(float *x, int64_t n, int sr, double hz) { return cut(x, n, sr, hz, 0); }
int dsp_highcut(float *x, int64_t n, int sr, double hz) { return cut(x, n, sr, hz, 1); }

#define PRESENCE_HZ 3000.0
#define PRESENCE_Q 0.7

int dsp_presence(float *x, int64_t n, int sr, double gain_db)
{
    if ((!x && n > 0) || n < 0 || sr <= 0 || gain_db < 0 || gain_db > 24) return TC_E_ARG;
    if (gain_db == 0 || PRESENCE_HZ >= 0.45 * sr) return TC_OK;
    dsp_biquad b;
    dsp_biquad_peak(&b, PRESENCE_HZ, PRESENCE_Q, gain_db, sr);
    for (int64_t i = 0; i < n; i++) x[i] = dsp_biquad_run(&b, x[i]);
    return TC_OK;
}

double clean_curve_db(int tool, const clean_settings *s, double f, int sr)
{
    if (!s || sr <= 0 || f <= 0) return 0;
    dsp_biquad b[5];
    double db = 0;
    switch (tool) {
    case CURVE_LOWCUT:
    case CURVE_HIGHCUT: {
        double hz = tool == CURVE_LOWCUT ? s->lowcut_hz : s->highcut_hz;
        if (!(hz > 0) || hz >= 0.45 * sr) return 0;                /* the tool leaves it alone */
        if (tool == CURVE_HIGHCUT) { dsp_biquad_lowpass(&b[0], hz, BW4_Q1, sr); dsp_biquad_lowpass(&b[1], hz, BW4_Q2, sr); }
        else { dsp_biquad_highpass(&b[0], hz, BW4_Q1, sr); dsp_biquad_highpass(&b[1], hz, BW4_Q2, sr); }
        return dsp_biquad_db(&b[0], f, sr) + dsp_biquad_db(&b[1], f, sr);
    }
    case CURVE_CLARITY:
        if (s->clarity_db <= 0 || PRESENCE_HZ >= 0.45 * sr) return 0;
        dsp_biquad_peak(&b[0], PRESENCE_HZ, PRESENCE_Q, s->clarity_db, sr);
        return dsp_biquad_db(&b[0], f, sr);
    case CURVE_HUM: {
        int f0 = s->hum_f0 == 60 ? 60 : 50, nb = 0;
        double k = s->hum_strength / 100.0;
        for (int h = 1; h <= 5; h++)
            if (f0 * h < 0.45 * sr) dsp_biquad_notch(&b[nb++], f0 * h, 30.0, sr);
        /* the notched signal mixed with the original by the strength: 1 + k (H - 1), complex */
        double w = 2 * PI * f / sr, c1 = cos(w), s1 = sin(w), c2 = cos(2 * w), s2 = sin(2 * w);
        double hr = 1, hi = 0;
        for (int j = 0; j < nb; j++) {
            double nr = b[j].b0 + b[j].b1 * c1 + b[j].b2 * c2, ni = -(b[j].b1 * s1 + b[j].b2 * s2);
            double dr = 1 + b[j].a1 * c1 + b[j].a2 * c2, di = -(b[j].a1 * s1 + b[j].a2 * s2);
            double den = dr * dr + di * di;
            double qr = (nr * dr + ni * di) / den, qi = (ni * dr - nr * di) / den;
            double tr = hr * qr - hi * qi, ti = hr * qi + hi * qr;
            hr = tr;
            hi = ti;
        }
        double mr = 1 + k * (hr - 1), mi = k * hi, p = mr * mr + mi * mi;
        db = p > 1e-20 ? 10 * log10(p) : -200;
        return db;
    }
    default:
        return 0;
    }
}

/* ---- click removal ---- */

#define CLICK_FLOOR 1e-3        /* |second difference| under this is never a click (-60 dBFS) */
#define CLICK_MAX_MS 1.5        /* longer than this is speech, not a click */

static inline float click_d2(const float *x, int64_t k, int64_t n)
{
    return k > 0 && k < n - 1 ? fabsf(x[k - 1] - 2.0f * x[k] + x[k + 1]) : 0.0f;
}

/* Hermite curve over x[s..e] from the two anchors each side; the slopes fade
 * out for long gaps so the curve cannot swing. */
static void click_fill(float *x, int64_t s, int64_t e)
{
    double p0 = x[s - 1], p1 = x[e + 1];
    double len = (double)(e - s + 2), damp = len > 16 ? 16.0 / len : 1.0;
    double m0 = 0.5 * (x[s - 1] - x[s - 3]) * len * damp, m1 = 0.5 * (x[e + 3] - x[e + 1]) * len * damp;
    for (int64_t k = s; k <= e; k++) {
        double t = (double)(k - (s - 1)) / len, t2 = t * t, t3 = t2 * t;
        x[k] = (float)((2 * t3 - 3 * t2 + 1) * p0 + (t3 - 2 * t2 + t) * m0 +
                       (-2 * t3 + 3 * t2) * p1 + (t3 - t2) * m1);
    }
}

/* Finds and mends clicks in x; the middle of each into pos (up to max) when pos is not NULL. */
static int click_scan(float *x, int64_t n, int sr, int strength, int64_t *repaired, int64_t *pos, int64_t max)
{
    if (repaired) *repaired = 0;
    if ((!x && n > 0) || n < 0 || sr <= 0 || strength < 0 || strength > 100) return TC_E_ARG;
    if (strength == 0 || n < 32) return TC_OK;

    /* A click is a sample whose second difference towers over the mean of its
     * surroundings (+-10 ms). Speech, even a plosive or an "s", is no sharper
     * than a few times its own mean, and its bursts are far longer than a click. */
    int64_t W = sr / 100 > 16 ? sr / 100 : 16, RS = 2 * W + 1;
    int64_t cap = (int64_t)(sr * CLICK_MAX_MS / 1000.0);
    if (cap < 4) cap = 4;
    double T = 24.0 - 0.18 * strength;                 /* 100: 6 times the mean, 0: 24 */
    double Tlow = T * 0.5 > 3.0 ? T * 0.5 : 3.0;       /* the rest of a click's body */
    float *ring = calloc((size_t)RS, sizeof *ring);
    if (!ring) return TC_E_NOMEM;
    double sum = 0;
    int64_t last = -1, count = 0;                      /* last repaired index */
    for (int64_t k = 0; k < W && k < n; k++) { ring[k % RS] = click_d2(x, k, n); sum += ring[k % RS]; }
    for (int64_t i = 0; i < n; i++) {
        if (i - W - 1 >= 0) sum -= ring[(i - W - 1) % RS];      /* before the slot is reused */
        if (i + W < n) { ring[(i + W) % RS] = click_d2(x, i + W, n); sum += ring[(i + W) % RS]; }
        float a = ring[i % RS];
        if (i <= last || a <= CLICK_FLOOR) continue;
        int64_t lo = i - W < 0 ? 0 : i - W, hi = i + W >= n ? n - 1 : i + W;
        double m = sum / (double)(hi - lo + 1);
        if (a <= T * m) continue;
        int64_t s = i, e = i;
        while (s - 1 > last && i - s < cap && ring[(s - 1) % RS] > Tlow * m) s--;
        for (int64_t k = i + 1; k <= e + 4 && k < n - 1 && k < i + W; k++)
            if (ring[k % RS] > Tlow * m) e = k;
        int64_t len = e - s + 1;
        s -= 2; e += 2;
        if (len <= cap && s >= 3 && e <= n - 4) {
            click_fill(x, s, e);
            /* the click must not raise the scale for what follows */
            for (int64_t k = s - 1 > 0 ? s - 1 : 0; k <= e + 1 && k < n; k++) {
                if (k >= i - W && k <= i + W) { sum -= ring[k % RS]; ring[k % RS] = 0; }
            }
            if (pos && count < max) pos[count] = (s + e) / 2;
            count++;
        }
        last = e;
    }
    free(ring);
    if (repaired) *repaired = count;
    return TC_OK;
}

int dsp_click_remove(float *x, int64_t n, int sr, int strength, int64_t *repaired)
{
    return click_scan(x, n, sr, strength, repaired, NULL, 0);
}

int dsp_click_find(const float *x, int64_t n, int sr, int strength, int64_t *pos, int64_t max, int64_t *count)
{
    if (count) *count = 0;
    if ((!x && n > 0) || n < 0 || sr <= 0 || strength < 0 || strength > 100 || max < 0) return TC_E_ARG;
    if (strength == 0 || n < 32) return TC_OK;
    float *y = malloc((size_t)n * sizeof *y);
    if (!y) return TC_E_NOMEM;
    memcpy(y, x, (size_t)n * sizeof *y);
    int rc = click_scan(y, n, sr, strength, count, pos, max);
    free(y);
    return rc;
}

/* ---- hiss reduction ---- */

typedef struct {
    int N, hop, nb;
    fft_plan plan;
    float *win;      /* sqrt-Hann (periodic): sin(pi i / N) */
    float *re[3], *im[3], *gain[3];
    float *tmp;      /* nb floats scratch */
    double *noise;   /* per-bin noise power */
} stft;

static void stft_free(stft *s)
{
    fft_plan_free(&s->plan);
    free(s->win);
    for (int i = 0; i < 3; i++) { free(s->re[i]); free(s->im[i]); free(s->gain[i]); }
    free(s->tmp);
    free(s->noise);
}

static int stft_init(stft *s, int sr)
{
    memset(s, 0, sizeof *s);
    int N = 1 << (int)lround(log2(2048.0 * sr / 48000.0));
    if (N < 256) N = 256;
    if (N > 16384) N = 16384;
    s->N = N; s->hop = N / 4; s->nb = N / 2 + 1;
    int rc = fft_plan_init(&s->plan, N);
    if (rc != TC_OK) return rc;
    s->win = malloc((size_t)N * sizeof(float));
    s->tmp = malloc((size_t)s->nb * sizeof(float));
    s->noise = calloc((size_t)s->nb, sizeof(double));
    int ok = s->win && s->tmp && s->noise;
    for (int i = 0; i < 3; i++) {
        s->re[i] = malloc((size_t)N * sizeof(float));
        s->im[i] = malloc((size_t)N * sizeof(float));
        s->gain[i] = malloc((size_t)s->nb * sizeof(float));
        ok = ok && s->re[i] && s->im[i] && s->gain[i];
    }
    if (!ok) { stft_free(s); return TC_E_NOMEM; }
    for (int i = 0; i < N; i++) s->win[i] = (float)sin(PI * i / N);
    return TC_OK;
}

/* Windowed frame starting at x index `start` (zero outside [0, n)) into re/im, then FFT. */
static void stft_analyze(const stft *s, const float *x, int64_t n, int64_t start, float *re, float *im)
{
    for (int k = 0; k < s->N; k++) {
        int64_t i = start + k;
        re[k] = (i >= 0 && i < n) ? x[i] * s->win[k] : 0.0f;
        im[k] = 0.0f;
    }
    fft_run(&s->plan, re, im);
}

/* Raw per-bin gain from the signal power in re/im against the noise profile. */
static void stft_raw_gain(const stft *s, const float *re, const float *im,
                          float alpha, float gmin, float *g, float *pw)
{
    int nb = s->nb;
    for (int b = 0; b < nb; b++) pw[b] = re[b] * re[b] + im[b] * im[b];
    for (int b = 0; b < nb; b++) {
        /* 5-bin smoothed power: steadier estimate than a single bin */
        float sum = 0; int cnt = 0;
        for (int d = -2; d <= 2; d++)
            if (b + d >= 0 && b + d < nb) { sum += pw[b + d]; cnt++; }
        float ps = sum / (float)cnt;
        float m = ps > 1e-20f ? 1.0f - alpha * (float)s->noise[b] / ps : 0.0f;
        float v = m > 0 ? sqrtf(m) : 0.0f;
        g[b] = v < gmin ? gmin : v;
    }
    /* light smoothing across frequency; pw is free to reuse as scratch */
    memcpy(pw, g, (size_t)nb * sizeof(float));
    for (int b = 1; b < nb - 1; b++) g[b] = 0.25f * pw[b - 1] + 0.5f * pw[b] + 0.25f * pw[b + 1];
}

double dsp_hiss_floor_db(int strength)
{
    if (strength <= 0) return 0;
    if (strength > 100) strength = 100;
    return -6.0 - 24.0 * (strength / 100.0);
}

int dsp_hiss_reduce(float *x, int64_t n, int sr, int strength)
{
    stft s;
    if ((!x && n > 0) || n < 0 || sr <= 0 || strength < 0 || strength > 100) return TC_E_ARG;
    if (strength == 0) return TC_OK;
    int rc = stft_init(&s, sr);
    if (rc != TC_OK) return rc;
    const int N = s.N, hop = s.hop, nb = s.nb;
    if (n < N) { stft_free(&s); return TC_OK; }

    /* frame f covers x[f*hop - N, f*hop) shifted by N: start = f*hop - N */
    int64_t F = (N + n - 1) / hop + 1;
    double t = strength / 100.0;
    float gmin = (float)pow(10.0, dsp_hiss_floor_db(strength) / 20.0);
    float alpha = (float)(1.0 + 2.0 * t);

    /* Pass 1: energy of the frames fully inside the signal. */
    int64_t first = N / hop, last = n / hop;        /* valid f in [first, last] */
    int64_t V = last - first + 1;
    double *en = malloc((size_t)V * sizeof(double));
    double *sorted = malloc((size_t)V * sizeof(double));
    float *y = calloc((size_t)n, sizeof(float));
    if (!en || !sorted || !y) { free(en); free(sorted); free(y); stft_free(&s); return TC_E_NOMEM; }
    for (int64_t f = first; f <= last; f++) {
        double e = 0;
        const float *p = x + (f * hop - N);
        for (int k = 0; k < N; k++) { double v = p[k] * s.win[k]; e += v * v; }
        en[f - first] = e;
    }
    memcpy(sorted, en, (size_t)V * sizeof(double));
    qsort(sorted, (size_t)V, sizeof(double), cmp_double);
    int64_t keep = V / 10 > 0 ? V / 10 : 1;
    double thr = sorted[keep - 1];

    /* Pass 2: mean power per bin over the quietest frames = noise profile. */
    int64_t used = 0;
    for (int64_t f = first; f <= last && used < keep; f++) {
        if (en[f - first] > thr) continue;
        stft_analyze(&s, x, n, f * hop - N, s.re[0], s.im[0]);
        for (int b = 0; b < nb; b++)
            s.noise[b] += (double)s.re[0][b] * s.re[0][b] + (double)s.im[0][b] * s.im[0][b];
        used++;
    }
    for (int b = 0; b < nb; b++) s.noise[b] /= (double)used;
    free(en);
    free(sorted);
    {   /* smooth the profile across 5 bins */
        double *sm = malloc((size_t)nb * sizeof(double));
        if (!sm) { free(y); stft_free(&s); return TC_E_NOMEM; }
        for (int b = 0; b < nb; b++) {
            double sum = 0; int cnt = 0;
            for (int d = -2; d <= 2; d++)
                if (b + d >= 0 && b + d < nb) { sum += s.noise[b + d]; cnt++; }
            sm[b] = sum / cnt;
        }
        memcpy(s.noise, sm, (size_t)nb * sizeof(double));
        free(sm);
    }

    /* Pass 3: analyze frame f, then synthesize frame f-1 with gains averaged over f-2..f. */
    const float norm = 1.0f / (2.0f * (float)N);   /* sum of sin^2 windows at 75% overlap is 2 */
    for (int64_t f = 0; f <= F; f++) {
        int cur = (int)(f % 3), prev = (int)((f + 2) % 3), pp = (int)((f + 1) % 3);
        if (f < F) {
            stft_analyze(&s, x, n, f * hop - N, s.re[cur], s.im[cur]);
            stft_raw_gain(&s, s.re[cur], s.im[cur], alpha, gmin, s.gain[cur], s.tmp);
        } else {
            memcpy(s.gain[cur], s.gain[prev], (size_t)nb * sizeof(float));
        }
        if (f == 0) continue;
        if (f == 1) pp = prev;
        float *re = s.re[prev], *im = s.im[prev];
        for (int b = 0; b < nb; b++) {
            float g = 0.25f * s.gain[pp][b] + 0.5f * s.gain[prev][b] + 0.25f * s.gain[cur][b];
            re[b] *= g; im[b] *= g;
            if (b > 0 && b < N / 2) { re[N - b] *= g; im[N - b] *= g; }
        }
        fft_run(&s.plan, im, re);                      /* inverse; result in re */
        int64_t start = (f - 1) * hop - N;
        for (int k = 0; k < N; k++) {
            int64_t i = start + k;
            if (i >= 0 && i < n) y[i] += re[k] * s.win[k] * norm;
        }
    }
    memcpy(x, y, (size_t)n * sizeof(float));
    free(y);
    stft_free(&s);
    return TC_OK;
}

/* ---- volume leveling ---- */

#define LEVEL_TARGET_DB (-20.0)
#define LEVEL_MAX_BOOST_DB 18.0
#define LEVEL_MAX_CUT_DB 18.0
#define LEVEL_PEAK_DB (-1.0)
#define LEVEL_HISS_MAX_DB (LEVEL_TARGET_DB - LEVEL_MAX_BOOST_DB)   /* -38 dBFS RMS */
#define LEVEL_HISS_SPREAD_DB 3.0     /* hiss: its loud 100 ms blocks over its 10th percentile under this */
#define LEVEL_HISS_TOP 2             /* a single short word: its 2nd loudest block (200 ms of it) */
#define LEVEL_HISS_SWING 3.0         /* ... and that over the hiss's own 90th - 10th percentile swing this times */
#define LEVEL_NOTHING_DB (-80.0)     /* nothing to hear under this */
#define LEVEL_HISS_FRAMES 8          /* 20 ms frames: fewer well over the hiss, still hiss alone */
#define LEVEL_HISS_BLOCK_MAX 64      /* frames in a block at most (a 100 ms block of 20 ms frames is 5) */
#define LEVEL_MAX_STEP_DB 50.0       /* the most the peak step lifts any other note */

int dsp_level_out(float *x, int64_t n, int sr) { return dsp_level_out_to(x, n, sr, LEVEL_TARGET_DB); }

/* Holds the peaks at ceiling (linear): the gain each 2 ms block needs, the
 * lowest of its neighbours 16 ms either side (so it is down before and stays
 * down after the peak), interpolated between block centres. */
static int limit_peaks(float *x, int64_t n, int sr, double ceiling)
{
    int64_t B = sr / 500 > 1 ? sr / 500 : 1, nb = (n + B - 1) / B;
    float *gb = malloc((size_t)nb * sizeof *gb), *env = malloc((size_t)nb * sizeof *env);
    if (!gb || !env) { free(gb); free(env); return TC_E_NOMEM; }
    int any = 0;
    for (int64_t k = 0; k < nb; k++) {
        float pk = 0;
        for (int64_t i = k * B; i < (k + 1) * B && i < n; i++) if (fabsf(x[i]) > pk) pk = fabsf(x[i]);
        gb[k] = pk > ceiling ? (float)(ceiling / pk) : 1.0f;
        if (gb[k] < 1.0f) any = 1;
    }
    if (any) {
        for (int64_t k = 0; k < nb; k++) {
            float m = 1.0f;
            for (int64_t j = k - 8 < 0 ? 0 : k - 8; j <= k + 8 && j < nb; j++) if (gb[j] < m) m = gb[j];
            env[k] = m;
        }
        for (int64_t i = 0; i < n; i++) {
            double pos = ((double)i + 0.5) / (double)B - 0.5;
            int64_t k = (int64_t)floor(pos);
            double fr = pos - (double)k;
            double g0 = env[k < 0 ? 0 : k], g1 = env[k + 1 >= nb ? nb - 1 : k + 1];
            if (g0 < 1.0 || g1 < 1.0) x[i] = (float)(x[i] * (g0 + (g1 - g0) * fr));
        }
    }
    free(gb);
    free(env);
    return TC_OK;
}

/* Whether 20 ms frames' mean squares (pwd, or pwf when pwd is NULL) are a note of hiss alone,
 * which the peak step must not lift (its loudest sample to -1 dBFS took such a note 60 dB and
 * more up, all hiss). It is when under LEVEL_HISS_FRAMES frames (160 ms: a word has more, a click
 * or a knock fewer) are 3 dB over the gate (9 dB over the hiss: hiss's own low end swings a 20 ms
 * frame up to about that) or as loud as LEVEL_HISS_MAX_DB (no tape hiss is; a steady tone has no
 * quieter part to tell it from hiss by), and the level hardly moves (hiss is steady; even a faint
 * voice, under the gate, comes and goes between syllables and words). Moves, of 100 ms blocks (a
 * block's level its middle frame's, so a click in it does not count) over their 10th percentile:
 * the 95th percentile by LEVEL_HISS_SPREAD_DB (talk, much of the note), or the LEVEL_HISS_TOP-th
 * loudest by that and by LEVEL_HISS_SWING times the 90th's (a single short word in a long note;
 * hiss whose low end swings it, as pink hiss's does, swings its loudest few blocks as far).
 * Or the note is hiss alone when under LEVEL_HISS_FRAMES frames are over LEVEL_NOTHING_DB: there
 * is nothing on it to hear. A note shorter than 4 x LEVEL_HISS_FRAMES frames may be a word all
 * through: the counts are a quarter of its frames instead, and one of two blocks or less (too
 * few to tell steady from not) is hiss alone only when there is nothing on it. The rider does not
 * lift such a note either (what the hiss step leaves of it flickers over its own gate).
 * 1 hiss alone, 0 not, TC_E_NOMEM. */
static int level_hiss(const double *pwd, const float *pwf, int64_t nf, int64_t fl, int sr, double gate_db)
{
    if (nf <= 0) return 1;
    int64_t need = (int64_t)(LEVEL_HISS_FRAMES * 0.02 * sr / (double)fl + 0.5), over = 0, loud = 0, some = 0;
    if (need > nf / 4) need = nf / 4;
    if (need < 1) need = 1;
    for (int64_t i = 0; i < nf; i++) {
        double d = pow_to_db(pwd ? pwd[i] : (double)pwf[i]);
        over += d >= gate_db + 3.0;
        loud += d >= LEVEL_HISS_MAX_DB;
        some += d >= LEVEL_NOTHING_DB;
    }
    if (some < need) return 1;
    if (over >= need || loud >= need) return 0;
    int64_t bl = (int64_t)(0.1 * sr / (double)fl + 0.5);
    if (bl < 1) bl = 1;
    if (bl > LEVEL_HISS_BLOCK_MAX) bl = LEVEL_HISS_BLOCK_MAX;
    int64_t nb = (nf + bl - 1) / bl;
    if (nb <= 2) return 0;
    double *lv = malloc((size_t)nb * sizeof *lv);
    if (!lv) return TC_E_NOMEM;
    for (int64_t j = 0; j < nb; j++) {
        int64_t a = j * bl, b = a + bl < nf ? a + bl : nf;
        double f[LEVEL_HISS_BLOCK_MAX];
        int64_t m = 0;
        for (int64_t i = a; i < b && m < LEVEL_HISS_BLOCK_MAX; i++) f[m++] = pwd ? pwd[i] : (double)pwf[i];
        qsort(f, (size_t)m, sizeof *f, cmp_double);
        lv[j] = pow_to_db(f[m / 2]);
    }
    qsort(lv, (size_t)nb, sizeof *lv, cmp_double);
    int64_t top = (nb - 1) / 4 < LEVEL_HISS_TOP - 1 ? (nb - 1) / 4 : LEVEL_HISS_TOP - 1;   /* from the loudest */
    double p10 = lv[(nb - 1) / 10], swing = lv[(nb - 1) * 9 / 10] - p10, up = lv[nb - 1 - top] - p10;
    int hiss = lv[(nb - 1) * 95 / 100] - p10 < LEVEL_HISS_SPREAD_DB &&
               (up < LEVEL_HISS_SPREAD_DB || up < LEVEL_HISS_SWING * swing);
    free(lv);
    return hiss;
}

/* The slow gain riding of the volume tool: the gain of each 20 ms frame (linear) from the
 * frames' mean squares (pwd, or pwf when pwd is NULL), riding toward target_db and never
 * lifting what is under gate_db. */
static int level_gains(const double *pwd, const float *pwf, int64_t nf, int64_t fl, int sr, double target_db,
                       double gate_db, float *g)
{
    double frame_s = (double)fl / sr;
    double a_att = exp(-frame_s / 0.050), a_rel = exp(-frame_s / 0.500);
    int64_t half = (int64_t)(0.2 / frame_s + 0.5);       /* 400 ms window, centered */
    if (half < 1) half = 1;

    /* running sum of frame powers for the 400 ms window */
    double *cum = malloc((size_t)(nf + 1) * sizeof(double));
    if (!cum) return TC_E_NOMEM;
    cum[0] = 0;
    for (int64_t i = 0; i < nf; i++) cum[i + 1] = cum[i] + (pwd ? pwd[i] : (double)pwf[i]);

    double gain_db = 0;
    for (int64_t k = 0; k < nf; k++) {
        int64_t a = k - half < 0 ? 0 : k - half, b = k + half > nf ? nf : k + half;
        double rms_db = pow_to_db((cum[b] - cum[a]) / (double)(b - a));
        double want = target_db - rms_db;
        if (want > LEVEL_MAX_BOOST_DB) want = LEVEL_MAX_BOOST_DB;
        if (want < -LEVEL_MAX_CUT_DB) want = -LEVEL_MAX_CUT_DB;
        if (rms_db < gate_db && want > 0) want = 0;       /* never boost noise */
        double c = want < gain_db ? a_att : a_rel;        /* gain falls fast, rises slowly */
        gain_db = c * gain_db + (1.0 - c) * want;
        g[k] = (float)pow(10.0, gain_db / 20.0);
    }
    free(cum);
    return TC_OK;
}

/* The peak step after the riding (linear): the loudest sample to -1 dBFS, moved by the target's
 * shift from -20. A note of hiss alone it does not lift at all, any other at most
 * LEVEL_MAX_STEP_DB (all the hiss in its pauses gets, the rider leaving that alone). */
static double peak_step(double peak, double target_db, int hiss)
{
    if (!(peak > 0)) return 1;
    double shift = target_db - LEVEL_TARGET_DB;      /* 0: exactly the old result */
    double s = pow(10.0, LEVEL_PEAK_DB / 20.0) / peak * (shift != 0 ? pow(10.0, shift / 20.0) : 1.0);
    double cap = hiss ? 1.0 : pow(10.0, LEVEL_MAX_STEP_DB / 20.0);
    return s > cap ? cap : s;
}

/* Whether samples are a note of hiss alone (level_hiss); 1, 0 or TC_E_NOMEM. */
static int level_hiss_of(const float *x, int64_t n, int sr)
{
    if (n <= 0) return 1;
    int64_t nf, fl;
    double *pw = frame_powers(x, n, sr, &nf, &fl);
    if (!pw) return TC_E_NOMEM;
    int hiss = level_hiss(pw, NULL, nf, fl, sr, dsp_noise_floor_db(x, n, sr) + 6.0);
    free(pw);
    return hiss;
}

/* dsp_level_out_to, the note judged hiss alone or not already (hiss 1 or 0) or on x (-1). */
static int level_out(float *x, int64_t n, int sr, double target_db, int hiss)
{
    if ((!x && n > 0) || n < 0 || sr <= 0 || !(target_db >= -60 && target_db <= 0)) return TC_E_ARG;
    if (n == 0) return TC_OK;

    int64_t nf, fl;
    double *pw = frame_powers(x, n, sr, &nf, &fl);
    if (!pw) return TC_E_NOMEM;
    float *g = malloc((size_t)nf * sizeof(float));
    if (!g) { free(pw); return TC_E_NOMEM; }
    double gate_db = dsp_noise_floor_db(x, n, sr) + 6.0;
    if (hiss < 0) hiss = level_hiss(pw, NULL, nf, fl, sr, gate_db);
    int rc = hiss < 0 ? hiss : level_gains(pw, NULL, nf, fl, sr, target_db, hiss ? HUGE_VAL : gate_db, g);
    free(pw);
    if (rc != TC_OK) { free(g); return rc; }

    /* apply with linear interpolation between frame centers */
    double peak = 0;
    for (int64_t i = 0; i < n; i++) {
        double pos = (double)i / (double)fl - 0.5;
        int64_t k = (int64_t)floor(pos);
        double fr = pos - (double)k;
        double g0 = g[k < 0 ? 0 : (k >= nf ? nf - 1 : k)];
        double g1 = g[k + 1 < 0 ? 0 : (k + 1 >= nf ? nf - 1 : k + 1)];
        float v = (float)(x[i] * (g0 + (g1 - g0) * fr));
        x[i] = v;
        if (fabsf(v) > peak) peak = fabsf(v);
    }
    free(g);
    if (peak > 0) {
        float s = (float)peak_step(peak, target_db, hiss);
        for (int64_t i = 0; i < n; i++) x[i] *= s;
        if (target_db > LEVEL_TARGET_DB) return limit_peaks(x, n, sr, pow(10.0, LEVEL_PEAK_DB / 20.0) * 0.9999);
    }
    return TC_OK;
}

int dsp_level_out_to(float *x, int64_t n, int sr, double target_db) { return level_out(x, n, sr, target_db, -1); }

int dsp_level_gain_db(const float *ms, const float *pk, int64_t nf, int64_t fl, int sr, double target_db,
                      float *gain_db)
{
    if (!ms || !pk || !gain_db || nf < 0 || fl <= 0 || sr <= 0 || !(target_db >= -60 && target_db <= 0))
        return TC_E_ARG;
    if (nf == 0) return TC_OK;
    /* the hiss as dsp_noise_floor_db finds it: the quietest tenth of the frames */
    double *tmp = malloc((size_t)nf * sizeof *tmp);
    if (!tmp) return TC_E_NOMEM;
    for (int64_t i = 0; i < nf; i++) tmp[i] = ms[i];
    qsort(tmp, (size_t)nf, sizeof *tmp, cmp_double);
    int64_t k = nf / 10 > 0 ? nf / 10 : 1;
    double q = 0;
    for (int64_t i = 0; i < k; i++) q += tmp[i];
    free(tmp);
    double gate_db = pow_to_db(q / (double)k) + 6.0;
    int hiss = level_hiss(NULL, ms, nf, fl, sr, gate_db);
    if (hiss < 0) return hiss;
    int rc = level_gains(NULL, ms, nf, fl, sr, target_db, hiss ? HUGE_VAL : gate_db, gain_db);
    if (rc != TC_OK) return rc;
    /* the peak step: the loudest frame after the riding lands at -1 dBFS (+ the target's shift),
     * within the same limits */
    double peak = 0;
    for (int64_t i = 0; i < nf; i++) {
        double v = (double)pk[i] * gain_db[i];
        if (v > peak) peak = v;
    }
    double step = peak_step(peak, target_db, hiss);
    for (int64_t i = 0; i < nf; i++) gain_db[i] = (float)(20.0 * log10(gain_db[i] * step + 1e-12));
    return TC_OK;
}

/* ---- gate ---- */

#define GATE_CLOSED_DB DSP_GATE_CLOSED_DB
#define GATE_OPEN_DB DSP_GATE_OPEN_DB

int dsp_gate(float *x, int64_t n, int sr, double depth_db)
{
    if ((!x && n > 0) || n < 0 || sr <= 0 || depth_db < 0 || depth_db > 60) return TC_E_ARG;
    if (n == 0 || depth_db == 0) return TC_OK;
    double floor_db = dsp_noise_floor_db(x, n, sr);
    if (floor_db <= SILENCE_DB + 1) return TC_OK;           /* digital silence: nothing to tell from hiss */

    /* control rate 2 ms; the detector looks 8 ms ahead so the gate is open
     * when a word starts; it closes only after 150 ms below the threshold,
     * then slowly, so a word's tail is not cut */
    int64_t C = sr / 500 > 1 ? sr / 500 : 1, L = 4 * C, nf = (n + C - 1) / C;
    double ct = (double)C / sr;
    double a_env = exp(-ct / 0.010), a_up = exp(-ct / 0.004), a_dn = exp(-ct / 0.200);
    int hold_max = (int)(0.150 / ct);
    float *G = malloc((size_t)(nf + 1) * sizeof *G);
    if (!G) return TC_E_NOMEM;
    double pw = 0, gdb = 0;
    int hold = 0;
    for (int64_t k = 0; k < nf; k++) {
        int64_t a = k * C + L, b = a + C < n ? a + C : n;
        if (a < n) {
            double e = 0;
            for (int64_t i = a; i < b; i++) e += (double)x[i] * x[i];
            e /= (double)(b - a);
            pw = k == 0 ? e : a_env * pw + (1.0 - a_env) * e;
        }
        double env_db = pow_to_db(pw);
        double open = (env_db - floor_db - GATE_CLOSED_DB) / (GATE_OPEN_DB - GATE_CLOSED_DB);
        open = open < 0 ? 0 : open > 1 ? 1 : open;
        double want = -depth_db * (1.0 - open);
        if (want > gdb - 0.05) { hold = hold_max; gdb = a_up * gdb + (1.0 - a_up) * want; }
        else if (hold > 0) hold--;
        else gdb = a_dn * gdb + (1.0 - a_dn) * want;
        if (gdb > -0.01) gdb = 0;                         /* fully open is exactly 1 */
        G[k] = gdb == 0 ? 1.0f : (float)pow(10.0, gdb / 20.0);
    }
    G[nf] = G[nf - 1];
    for (int64_t k = 0; k < nf; k++) {
        float g0 = G[k], g1 = G[k + 1];
        if (g0 == 1.0f && g1 == 1.0f) continue;
        int64_t a = k * C, b = a + C < n ? a + C : n;
        for (int64_t i = a; i < b; i++) x[i] *= g0 + (g1 - g0) * ((float)(i - a) / (float)C);
    }
    free(G);
    return TC_OK;
}

/* ---- speed correction ---- */

#define SINC_HALF_TAPS 16   /* 32 taps at unity cutoff */
#define KERNEL_RES 256      /* kernel table entries per input sample */

int dsp_speed_fix(const float *in, int64_t n, int sr, double factor, float **out, int64_t *n_out)
{
    if ((!in && n > 0) || n < 0 || sr <= 0 || !out || !n_out) return TC_E_ARG;
    if (!(factor >= 1.0 / 16 && factor <= 16)) return TC_E_ARG;

    int64_t m = (int64_t)llround((double)n * factor);
    float *y = malloc((size_t)(m > 0 ? m : 1) * sizeof(float));
    if (!y) return TC_E_NOMEM;

    /* cutoff below input Nyquist when output is sparser than input (anti-alias) */
    double fc = factor < 1.0 ? factor : 1.0;
    double half = SINC_HALF_TAPS / fc;
    int64_t tsize = (int64_t)(half * KERNEL_RES) + 2;
    float *tab = malloc((size_t)tsize * sizeof(float));
    if (!tab) { free(y); return TC_E_NOMEM; }
    for (int64_t i = 0; i < tsize; i++) {
        double d = (double)i / KERNEL_RES;
        double w = d >= half ? 0.0
                 : 0.42 + 0.5 * cos(PI * d / half) + 0.08 * cos(2 * PI * d / half); /* Blackman */
        double sinc = d == 0 ? 1.0 : sin(PI * fc * d) / (PI * fc * d);
        tab[i] = (float)(fc * sinc * w);
    }

    int64_t ihalf = (int64_t)ceil(half);
    for (int64_t j = 0; j < m; j++) {
        double pos = (double)j / factor;
        int64_t c = (int64_t)floor(pos);
        double acc = 0, wsum = 0;
        for (int64_t i = c - ihalf + 1; i <= c + ihalf; i++) {
            double t = fabs((double)i - pos) * KERNEL_RES;
            int64_t ti = (int64_t)t;
            if (ti >= tsize - 1) continue;
            double w = tab[ti] + (tab[ti + 1] - tab[ti]) * (t - (double)ti);
            wsum += w;
            if (i >= 0 && i < n) acc += w * in[i];
        }
        y[j] = wsum != 0 ? (float)(acc / wsum) : 0.0f;
    }
    free(tab);
    *out = y;
    *n_out = m;
    return TC_OK;
}

/* ---- chain ---- */

void clean_defaults(clean_settings *s)
{
    memset(s, 0, sizeof *s);
    s->hiss_strength = 50;
    s->hum_f0 = 50;
    s->speed_coarse = 1.0;
    s->trim_on = 1;
    s->level_db = CLEAN_LEVEL_DEF;
    s->hum_strength = CLEAN_HUM_DEF;
    s->lowcut_hz = CLEAN_LOWCUT_DEF;
    s->highcut_hz = CLEAN_HIGHCUT_DEF;
    s->clarity_db = CLEAN_CLARITY_DEF;
    s->click_strength = CLEAN_CLICK_DEF;
    s->gate_db = CLEAN_GATE_DEF;
}

void clean_settings_default(clean_settings *s) { clean_defaults(s); }

void clean_preset(clean_settings *s, int preset, int mains_hz)
{
    clean_settings d;
    clean_defaults(&d);
    s->hiss_on = s->hum_on = s->level_on = 0;
    s->lowcut_on = s->highcut_on = s->clarity_on = s->click_on = s->gate_on = 0;
    s->hiss_strength = d.hiss_strength;
    s->hum_strength = d.hum_strength;
    s->level_db = d.level_db;
    s->lowcut_hz = d.lowcut_hz;
    s->highcut_hz = d.highcut_hz;
    s->clarity_db = d.clarity_db;
    s->click_strength = d.click_strength;
    s->gate_db = d.gate_db;
    s->hum_f0 = mains_hz == 50 || mains_hz == 60 ? mains_hz : d.hum_f0;
    if (preset != CLEAN_PRESET_LIGHT && preset != CLEAN_PRESET_STRONG) return;
    int strong = preset == CLEAN_PRESET_STRONG;
    s->hiss_on = 1;
    s->hiss_strength = strong ? 60 : 30;
    s->hum_on = mains_hz == 50 || mains_hz == 60;
    s->level_on = 1;
    if (strong) {
        s->lowcut_on = 1;
        s->highcut_on = 1;
        s->click_on = 1;
        s->click_strength = 40;
    }
}

/* to the nearest multiple of 5 (the knobs' step) */
static int step5(double v) { return 5 * (int)floor(v / 5.0 + 0.5); }

int clean_auto_hiss(double snr_db)
{
    static const double X[] = { 12, 20, 30, 40, 45 }, Y[] = { 60, 45, 30, 10, 0 };
    enum { N = (int)(sizeof X / sizeof *X) };
    if (isnan(snr_db)) return 0;
    double v = Y[N - 1];
    if (snr_db <= X[0]) v = Y[0];
    for (int i = 0; i + 1 < N; i++)
        if (snr_db > X[i] && snr_db <= X[i + 1]) v = Y[i] + (Y[i + 1] - Y[i]) * (snr_db - X[i]) / (X[i + 1] - X[i]);
    int k = step5(v);
    return k < 10 ? 0 : k > 60 ? 60 : k;
}

int clean_auto_clicks(double per_min)
{
    if (!(per_min >= CLEAN_AUTO_CLICKS_MIN)) return 0;
    double v = 30 + 30 * log(per_min / CLEAN_AUTO_CLICKS_MIN) / log(20.0);
    int k = step5(v);
    return k < 30 ? 30 : k > 60 ? 60 : k;
}

void clean_auto(clean_settings *s, const clean_auto_meas *m)
{
    clean_preset(s, CLEAN_PRESET_OFF, m->mains_hz);
    int have_hiss = m->hiss_db > CLEAN_AUTO_NONE + 1 && m->speech_db > CLEAN_AUTO_NONE + 1;
    int hiss = have_hiss ? clean_auto_hiss(m->speech_db - m->hiss_db) : 0;
    if (hiss > 0) {
        s->hiss_on = 1;
        s->hiss_strength = hiss;
    }
    s->hum_on = m->mains_hz == 50 || m->mains_hz == 60;
    s->lowcut_on = m->rumble_db > CLEAN_AUTO_NONE + 1 && m->rumble_db >= CLEAN_AUTO_RUMBLE_DB;
    s->highcut_on = s->hiss_on && m->top_db > CLEAN_AUTO_NONE + 1 && m->top_db < CLEAN_AUTO_TOP_DB;
    int clicks = clean_auto_clicks(m->clicks_min);
    if (clicks > 0) {
        s->click_on = 1;
        s->click_strength = clicks;
    }
    s->level_on = 1;
}

int clean_apply(const float *in, int64_t n, int sr, const clean_settings *s,
                float **out, int64_t *n_out)
{
    if (!s || !out || !n_out || (!in && n > 0) || n < 0 || sr <= 0) return TC_E_ARG;
    float *buf = NULL;
    int64_t len = n;
    int rc = TC_OK;

    if (s->speed_on) {
        rc = dsp_speed_fix(in, n, sr, s->speed_coarse * (1.0 + s->speed_fine_pct / 100.0), &buf, &len);
        if (rc != TC_OK) return rc;
    } else {
        buf = malloc((size_t)(n > 0 ? n : 1) * sizeof(float));
        if (!buf) return TC_E_NOMEM;
        if (n > 0) memcpy(buf, in, (size_t)n * sizeof(float));
    }
    /* The order, and why:
     *  speed     first: everything after is tuned in real Hz
     *  low cut   rumble and DC would otherwise eat headroom and fool every detector below
     *  hum       narrow notches, on a signal that is still untouched
     *  clicks    before the hiss step (its FFT frames would smear a spike over ~40 ms
     *            into something no longer repairable) and before the cuts (a spike is
     *            sharpest, hence easiest to find, while unfiltered)
     *  hiss      spectral gating wants the broadband signal
     *  high cut, clarity   tone shaping after the noise work, so the boost does not
     *            lift hiss the gating has just removed
     *  gate      judges the hiss that is left, after all of the above
     *  level     last: it measures and sets the final loudness (and peak) of what
     *            the earlier steps left, and the gate must not be re-lifted by it;
     *            but whether the note is hiss alone it judges before the hiss step
     *            (and after the rumble, hum and clicks): the gating's left-over hiss
     *            flickers, and steady hiss would no longer look steady */
    if (rc == TC_OK && s->lowcut_on) rc = dsp_lowcut(buf, len, sr, s->lowcut_hz);
    if (rc == TC_OK && s->hum_on) rc = dsp_hum_remove_by(buf, len, sr, s->hum_f0, s->hum_strength);
    if (rc == TC_OK && s->click_on) rc = dsp_click_remove(buf, len, sr, s->click_strength, NULL);
    int hiss = -1;                       /* the level step's judgement, made here (see above) */
    if (rc == TC_OK && s->level_on && (hiss = level_hiss_of(buf, len, sr)) < 0) rc = hiss;
    if (rc == TC_OK && s->hiss_on) rc = dsp_hiss_reduce(buf, len, sr, s->hiss_strength);
    if (rc == TC_OK && s->highcut_on) rc = dsp_highcut(buf, len, sr, s->highcut_hz);
    if (rc == TC_OK && s->clarity_on) rc = dsp_presence(buf, len, sr, s->clarity_db);
    if (rc == TC_OK && s->gate_on) rc = dsp_gate(buf, len, sr, s->gate_db);
    if (rc == TC_OK && s->level_on) rc = level_out(buf, len, sr, s->level_db, hiss);
    if (rc != TC_OK) { free(buf); return rc; }
    *out = buf;
    *n_out = len;
    return TC_OK;
}
