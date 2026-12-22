#include "fft.h"

#include <math.h>
#include <stdlib.h>

#define PI 3.14159265358979323846

int fft_plan_init(fft_plan *p, int n)
{
    p->n = n;
    p->wr = p->wi = NULL;
    if (n < 2 || (n & (n - 1))) return TC_E_ARG;
    p->wr = malloc((size_t)n / 2 * sizeof(float));
    p->wi = malloc((size_t)n / 2 * sizeof(float));
    if (!p->wr || !p->wi) {
        free(p->wr);
        free(p->wi);
        p->wr = p->wi = NULL;
        return TC_E_NOMEM;
    }
    for (int k = 0; k < n / 2; k++) {
        p->wr[k] = (float)cos(2 * PI * k / n);
        p->wi[k] = (float)-sin(2 * PI * k / n);
    }
    return TC_OK;
}

void fft_plan_free(fft_plan *p)
{
    free(p->wr);
    free(p->wi);
    p->wr = p->wi = NULL;
}

void fft_run(const fft_plan *p, float *re, float *im)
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

void fft_power(const fft_plan *p, const float *x, float *re, float *im, float *out)
{
    int n = p->n;
    /* periodic Hann; a sine of amplitude A on a bin gives |X| = A n / 4 */
    for (int i = 0; i < n; i++) {
        re[i] = x[i] * (float)(0.5 - 0.5 * cos(2 * PI * i / n));
        im[i] = 0;
    }
    fft_run(p, re, im);
    double k = 4.0 / n;
    for (int b = 0; b <= n / 2; b++) {
        double r = re[b] * k, m = im[b] * k;
        out[b] = (float)(r * r + m * m);
    }
}

void fft_power_db(const fft_plan *p, const float *x, float *re, float *im, float *out)
{
    fft_power(p, x, re, im, out);
    for (int b = 0; b <= p->n / 2; b++) out[b] = out[b] > 1e-20f ? 10.0f * log10f(out[b]) : -200.0f;
}
