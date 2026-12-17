#include "dsp.h"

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

/* ---- FFT (radix-2, in place) ---- */

typedef struct { int n; float *wr, *wi; } fft_plan;

static int fft_plan_init(fft_plan *p, int n)
{
    p->n = n;
    p->wr = malloc((size_t)n / 2 * sizeof(float));
    p->wi = malloc((size_t)n / 2 * sizeof(float));
    if (!p->wr || !p->wi) { free(p->wr); free(p->wi); return TC_E_NOMEM; }
    for (int k = 0; k < n / 2; k++) {
        p->wr[k] = (float)cos(2 * PI * k / n);
        p->wi[k] = (float)-sin(2 * PI * k / n);
    }
    return TC_OK;
}

static void fft_plan_free(fft_plan *p) { free(p->wr); free(p->wi); }

/* Forward FFT; calling with (im, re) swapped gives the unnormalized inverse. */
static void fft(const fft_plan *p, float *re, float *im)
{
    int n = p->n;
    for (int i = 1, j = 0; i < n; i++) {
        int bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) {
            float t = re[i]; re[i] = re[j]; re[j] = t;
            t = im[i]; im[i] = im[j]; im[j] = t;
        }
    }
    for (int len = 2; len <= n; len <<= 1) {
        int half = len / 2, step = n / len;
        for (int i = 0; i < n; i += len) {
            for (int k = 0; k < half; k++) {
                float wr = p->wr[k * step], wi = p->wi[k * step];
                int a = i + k, b = a + half;
                float tr = re[b] * wr - im[b] * wi;
                float ti = re[b] * wi + im[b] * wr;
                re[b] = re[a] - tr; im[b] = im[a] - ti;
                re[a] += tr; im[a] += ti;
            }
        }
    }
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
    fft(&s->plan, re, im);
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
    float gmin = (float)pow(10.0, (-6.0 - 24.0 * t) / 20.0);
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
        fft(&s.plan, im, re);                      /* inverse; result in re */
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

int dsp_level_out(float *x, int64_t n, int sr)
{
    if ((!x && n > 0) || n < 0 || sr <= 0) return TC_E_ARG;
    if (n == 0) return TC_OK;

    int64_t nf, fl;
    double *pw = frame_powers(x, n, sr, &nf, &fl);
    if (!pw) return TC_E_NOMEM;
    float *g = malloc((size_t)nf * sizeof(float));
    if (!g) { free(pw); return TC_E_NOMEM; }

    double gate_db = dsp_noise_floor_db(x, n, sr) + 6.0;
    double frame_s = (double)fl / sr;
    double a_att = exp(-frame_s / 0.050), a_rel = exp(-frame_s / 0.500);
    int64_t half = (int64_t)(0.2 / frame_s + 0.5);       /* 400 ms window, centered */
    if (half < 1) half = 1;

    /* running sum of frame powers for the 400 ms window */
    double *cum = malloc((size_t)(nf + 1) * sizeof(double));
    if (!cum) { free(pw); free(g); return TC_E_NOMEM; }
    cum[0] = 0;
    for (int64_t i = 0; i < nf; i++) cum[i + 1] = cum[i] + pw[i];

    double gain_db = 0;
    for (int64_t k = 0; k < nf; k++) {
        int64_t a = k - half < 0 ? 0 : k - half, b = k + half > nf ? nf : k + half;
        double rms_db = pow_to_db((cum[b] - cum[a]) / (double)(b - a));
        double want = LEVEL_TARGET_DB - rms_db;
        if (want > LEVEL_MAX_BOOST_DB) want = LEVEL_MAX_BOOST_DB;
        if (want < -LEVEL_MAX_CUT_DB) want = -LEVEL_MAX_CUT_DB;
        if (rms_db < gate_db && want > 0) want = 0;       /* never boost noise */
        double c = want < gain_db ? a_att : a_rel;        /* gain falls fast, rises slowly */
        gain_db = c * gain_db + (1.0 - c) * want;
        g[k] = (float)pow(10.0, gain_db / 20.0);
    }
    free(cum);
    free(pw);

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
        float s = (float)(pow(10.0, LEVEL_PEAK_DB / 20.0) / peak);
        for (int64_t i = 0; i < n; i++) x[i] *= s;
    }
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

void clean_settings_default(clean_settings *s)
{
    memset(s, 0, sizeof *s);
    s->hiss_strength = 50;
    s->hum_f0 = 50;
    s->speed_coarse = 1.0;
    s->trim_on = 1;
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
    if (s->hum_on) rc = dsp_hum_remove(buf, len, sr, s->hum_f0);
    if (rc == TC_OK && s->hiss_on) rc = dsp_hiss_reduce(buf, len, sr, s->hiss_strength);
    if (rc == TC_OK && s->level_on) rc = dsp_level_out(buf, len, sr);
    if (rc != TC_OK) { free(buf); return rc; }
    *out = buf;
    *n_out = len;
    return TC_OK;
}
