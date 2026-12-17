#include "resample.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "wav.h"

#define PI 3.14159265358979323846
#define ATTEN_DB 65.0               /* stopband rejection the filter is designed for */
#define CHUNK_OUT 65536             /* output frames per piece */

struct resampler {
    int identity;                   /* 16 kHz in: copy */
    int64_t L, M;                   /* in_rate / 16000 = M / L, lowest terms */
    int P;                          /* phases in the table: L, or RS_MAX_PHASES */
    int H;                          /* taps reach input frames n0 - H + 1 .. n0 + H */
    int taps;                       /* 2H, a multiple of 8 */
    float *tab;                     /* P x taps; phase p is the fraction p / P */
};

static int64_t gcd64(int64_t a, int64_t b)
{
    while (b) {
        int64_t t = a % b;
        a = b;
        b = t;
    }
    return a;
}

static double bessel_i0(double x)
{
    double sum = 1, term = 1, q = x * x / 4;
    for (int k = 1; k < 500; k++) {
        term *= q / ((double)k * k);
        sum += term;
        if (term < sum * 1e-17) break;
    }
    return sum;
}

resampler *resampler_new(int in_rate)
{
    if (in_rate < 1000 || in_rate > 768000) return NULL;
    resampler *r = calloc(1, sizeof *r);
    if (!r) return NULL;
    int64_t g = gcd64(in_rate, RS_OUT_RATE);
    r->L = RS_OUT_RATE / g;
    r->M = in_rate / g;
    if (in_rate == RS_OUT_RATE) {
        r->identity = 1;
        return r;
    }
    r->P = r->L <= RS_MAX_PHASES ? (int)r->L : RS_MAX_PHASES;

    /* Kaiser design: transition band [pass, stop], ATTEN_DB beyond stop */
    double stop = fmin(8000.0, in_rate / 2.0), pass = 0.85 * stop;
    double fc = (pass + stop) / 2 / in_rate;                 /* cycles per input frame */
    double dw = 2 * PI * (stop - pass) / in_rate;
    double beta = 0.1102 * (ATTEN_DB - 8.7);
    int order = (int)ceil((ATTEN_DB - 7.95) / (2.285 * dw));
    r->H = (order / 2 + 4) & ~3;
    r->taps = 2 * r->H;
    r->tab = malloc((size_t)r->P * (size_t)r->taps * sizeof *r->tab);
    double *h = malloc((size_t)r->taps * sizeof *h);
    if (!r->tab || !h) {
        free(h);
        resampler_free(r);
        return NULL;
    }
    double i0b = bessel_i0(beta);
    for (int p = 0; p < r->P; p++) {
        double frac = (double)p / r->P, sum = 0;
        for (int j = 0; j < r->taps; j++) {
            double d = (double)(j - r->H + 1) - frac;          /* input frame - output position */
            double u = d / r->H;
            double w = fabs(u) < 1 ? bessel_i0(beta * sqrt(1 - u * u)) / i0b : 0;
            double x = 2 * fc * d;
            double s = fabs(x) < 1e-12 ? 1 : sin(PI * x) / (PI * x);
            h[j] = 2 * fc * s * w;
            sum += h[j];
        }
        float *t = r->tab + (size_t)p * (size_t)r->taps;
        for (int j = 0; j < r->taps; j++) t[j] = (float)(h[j] / sum);   /* unity gain at DC */
    }
    free(h);
    return r;
}

void resampler_free(resampler *r)
{
    if (!r) return;
    free(r->tab);
    free(r);
}

int64_t resampler_out_len(const resampler *r, int64_t n_in)
{
    return n_in > 0 ? n_in * r->L / r->M : 0;
}

/* Output k: the first frame of its window (n0) and its filter phase. */
static void locate(const resampler *r, int64_t k, int64_t *n0, int *phase)
{
    int64_t km = k * r->M, n = km / r->L, rem = km % r->L;
    int p;
    if (r->P == r->L) {
        p = (int)rem;
    } else {
        p = (int)((rem * r->P + r->L / 2) / r->L);
        if (p == r->P) {
            p = 0;
            n++;
        }
    }
    *n0 = n;
    *phase = p;
}

void resampler_span(const resampler *r, int64_t k0, int64_t k1, int64_t *a, int64_t *b)
{
    if (k1 <= k0) {
        *a = *b = 0;
        return;
    }
    if (r->identity) {
        *a = k0;
        *b = k1;
        return;
    }
    int64_t n_first = k0 * r->M / r->L, n_last = (k1 - 1) * r->M / r->L + (r->P != r->L);
    *a = n_first - r->H + 1;
    *b = n_last + r->H + 1;
}

void resampler_run(const resampler *r, const float *x, int64_t x0, int64_t k0, int64_t k1, float *out)
{
    if (r->identity) {
        if (k1 > k0) memcpy(out, x + (k0 - x0), (size_t)(k1 - k0) * sizeof *out);
        return;
    }
    const int taps = r->taps;
    for (int64_t k = k0; k < k1; k++) {
        int64_t n0;
        int p;
        locate(r, k, &n0, &p);
        const float *h = r->tab + (size_t)p * (size_t)taps;
        const float *xs = x + (n0 - r->H + 1 - x0);
        float acc[8] = { 0 };                           /* eight lanes: vectorizes, no serial chain */
        for (int j = 0; j < taps; j += 8)
            for (int u = 0; u < 8; u++) acc[u] += h[j + u] * xs[j + u];
        out[k - k0] = ((acc[0] + acc[1]) + (acc[2] + acc[3])) + ((acc[4] + acc[5]) + (acc[6] + acc[7]));
    }
}

/* ---- drivers ---- */

/* Fills buf with input frames [at, at + n), all inside the input. TC_OK or TC_E_*. */
typedef int (*fetch_fn)(void *ud, int64_t at, float *buf, int64_t n);

static int drive(const resampler *r, int64_t n_in, fetch_fn fetch, void *fud, float *out,
                 rs_abort_fn abort_fn, void *aud)
{
    int64_t n_out = resampler_out_len(r, n_in);
    float *buf = NULL;
    size_t cap = 0;
    int rc = TC_OK;
    for (int64_t k0 = 0; k0 < n_out && rc == TC_OK; k0 += CHUNK_OUT) {
        if (abort_fn && abort_fn(aud)) {
            rc = RS_CANCELLED;
            break;
        }
        int64_t k1 = k0 + CHUNK_OUT < n_out ? k0 + CHUNK_OUT : n_out, a, b;
        resampler_span(r, k0, k1, &a, &b);
        size_t need = (size_t)(b - a);
        if (need > cap) {
            float *nb = realloc(buf, need * sizeof *nb);
            if (!nb) {
                rc = TC_E_NOMEM;
                break;
            }
            buf = nb;
            cap = need;
        }
        memset(buf, 0, need * sizeof *buf);
        int64_t fa = a > 0 ? a : 0, fb = b < n_in ? b : n_in;
        if (fb > fa) rc = fetch(fud, fa, buf + (fa - a), fb - fa);
        if (rc == TC_OK) resampler_run(r, buf, a, k0, k1, out + k0);
    }
    free(buf);
    return rc;
}

static int fetch_array(void *ud, int64_t at, float *buf, int64_t n)
{
    memcpy(buf, (const float *)ud + at, (size_t)n * sizeof *buf);
    return TC_OK;
}

int resample_16k(const float *in, int64_t n, int in_rate, float **out, int64_t *n_out)
{
    if (!out || !n_out || n < 0 || (n > 0 && !in)) return TC_E_ARG;
    resampler *r = resampler_new(in_rate);
    if (!r) return TC_E_ARG;
    int64_t m = resampler_out_len(r, n);
    float *y = malloc((size_t)(m > 0 ? m : 1) * sizeof *y);
    if (!y) {
        resampler_free(r);
        return TC_E_NOMEM;
    }
    int rc = drive(r, n, fetch_array, (void *)in, y, NULL, NULL);
    resampler_free(r);
    if (rc != TC_OK) {
        free(y);
        return rc;
    }
    *out = y;
    *n_out = m;
    return TC_OK;
}

typedef struct {
    wav_reader *rd;
    int64_t a;
} wav_src;

static int fetch_wav(void *ud, int64_t at, float *buf, int64_t n)
{
    wav_src *s = ud;
    int rc = wav_reader_seek(s->rd, s->a + at);
    if (rc != TC_OK) return rc;
    int64_t got = wav_reader_read(s->rd, buf, n);
    return got < 0 ? (int)got : got == n ? TC_OK : TC_E_IO;
}

int resample_wav_16k(const char *path, int64_t a, int64_t b, float **out, int64_t *n_out,
                     rs_abort_fn abort_fn, void *ud)
{
    if (!path || !out || !n_out || a < 0) return TC_E_ARG;
    wav_src s;
    wav_info info;
    int rc = wav_reader_open(path, &s.rd, &info);
    if (rc != TC_OK) return rc;
    if (b < 0 || b > info.frames) b = info.frames;
    if (a > b) a = b;
    s.a = a;
    resampler *r = resampler_new(info.sample_rate);
    if (!r) {
        wav_reader_close(s.rd);
        return TC_E_FORMAT;
    }
    int64_t m = resampler_out_len(r, b - a);
    float *y = malloc((size_t)(m > 0 ? m : 1) * sizeof *y);
    rc = y ? drive(r, b - a, fetch_wav, &s, y, abort_fn, ud) : TC_E_NOMEM;
    resampler_free(r);
    wav_reader_close(s.rd);
    if (rc != TC_OK) {
        free(y);
        return rc;
    }
    *out = y;
    *n_out = m;
    return TC_OK;
}
