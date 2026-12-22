#include "loudness.h"

#include <math.h>
#include <stdlib.h>

#define PI 3.14159265358979323846

/* The sections as the analogue prototypes of BS.1770 put through the bilinear
 * transform (as libebur128 does): at 48 kHz they are the standard's table. */
void lufs_kw_init(lufs_kw *k, int sr)
{
    double fs = sr > 0 ? sr : 48000;
    /* pre-filter: a high shelf */
    double f0 = 1681.974450955533, G = 3.999843853973347, Q = 0.7071752369554196;
    double K = tan(PI * f0 / fs), Vh = pow(10.0, G / 20.0), Vb = pow(Vh, 0.4996667741545416);
    double a0 = 1.0 + K / Q + K * K;
    k->pre.b0 = (Vh + Vb * K / Q + K * K) / a0;
    k->pre.b1 = 2.0 * (K * K - Vh) / a0;
    k->pre.b2 = (Vh - Vb * K / Q + K * K) / a0;
    k->pre.a1 = 2.0 * (K * K - 1.0) / a0;
    k->pre.a2 = (1.0 - K / Q + K * K) / a0;
    k->pre.z1 = k->pre.z2 = 0;
    /* RLB: a second-order high-pass (its numerator is 1, -2, 1 unnormalized) */
    f0 = 38.13547087602444;
    Q = 0.5003270373238773;
    K = tan(PI * f0 / fs);
    a0 = 1.0 + K / Q + K * K;
    k->rlb.b0 = 1.0;
    k->rlb.b1 = -2.0;
    k->rlb.b2 = 1.0;
    k->rlb.a1 = 2.0 * (K * K - 1.0) / a0;
    k->rlb.a2 = (1.0 - K / Q + K * K) / a0;
    k->rlb.z1 = k->rlb.z2 = 0;
}

double lufs_of_power(double ms) { return ms > 1e-20 ? -0.691 + 10.0 * log10(ms) : LUFS_NONE; }

double lufs_window(const float *x, int64_t n, int sr)
{
    if (!x || n <= 0) return LUFS_NONE;
    lufs_kw k;
    lufs_kw_init(&k, sr);
    double s = 0;
    for (int64_t i = 0; i < n; i++) {
        double y = lufs_kw_run(&k, x[i]);
        s += y * y;
    }
    return lufs_of_power(s / (double)n);
}

double lufs_gated(const float *ms, int64_t n, int per_block, int hop)
{
    if (!ms || n <= 0 || per_block < 1 || hop < 1) return LUFS_NONE;
    if (n < per_block) {
        double s = 0;
        for (int64_t i = 0; i < n; i++) s += ms[i];
        return lufs_of_power(s / (double)n);
    }
    int64_t nb = (n - per_block) / hop + 1;
    double *e = malloc((size_t)nb * sizeof *e);
    if (!e) return LUFS_NONE;
    /* the blocks' mean squares from a running sum over the frames */
    double run = 0;
    for (int64_t i = 0; i < per_block; i++) run += ms[i];
    for (int64_t b = 0; b < nb; b++) {
        if (b > 0) {
            int64_t a0 = (b - 1) * hop, a1 = b * hop;
            for (int64_t i = a0; i < a1; i++) run -= ms[i];
            for (int64_t i = a0 + per_block; i < a1 + per_block; i++) run += ms[i];
        }
        e[b] = run > 0 ? run / per_block : 0;
    }
    /* the absolute gate, then the relative one under what passed it */
    double abs_ms = pow(10.0, (LUFS_ABS_GATE + 0.691) / 10.0), sum = 0;
    int64_t cnt = 0;
    for (int64_t b = 0; b < nb; b++)
        if (e[b] > abs_ms) { sum += e[b]; cnt++; }
    if (!cnt) { free(e); return LUFS_NONE; }
    double rel_ms = (sum / (double)cnt) * pow(10.0, LUFS_REL_GATE / 10.0);
    double sum2 = 0;
    int64_t cnt2 = 0;
    for (int64_t b = 0; b < nb; b++)
        if (e[b] > abs_ms && e[b] > rel_ms) { sum2 += e[b]; cnt2++; }
    free(e);
    return cnt2 ? lufs_of_power(sum2 / (double)cnt2) : LUFS_NONE;
}

double lufs_integrated(const float *x, int64_t n, int sr)
{
    if (!x || n <= 0 || sr <= 0) return LUFS_NONE;
    int64_t step = sr / 10, ns = n / step;
    if (ns < 4) return lufs_window(x, n, sr);
    float *ms = malloc((size_t)ns * sizeof *ms);
    if (!ms) return LUFS_NONE;
    lufs_kw k;
    lufs_kw_init(&k, sr);
    for (int64_t s = 0; s < ns; s++) {
        double a = 0;
        for (int64_t i = s * step; i < (s + 1) * step; i++) {
            double y = lufs_kw_run(&k, x[i]);
            a += y * y;
        }
        ms[s] = (float)(a / (double)step);
    }
    double l = lufs_gated(ms, ns, 4, 1);
    free(ms);
    return l;
}
