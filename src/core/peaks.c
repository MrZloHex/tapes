#include "peaks.h"

#include <math.h>
#include <stdlib.h>

#include "wav.h"

#define READ_FRAMES 65536

typedef struct {
    int64_t len, pos;
    int cols;
    float *mins, *maxs;
} acc;

static void acc_init(acc *a, int64_t len, int cols, float *mins, float *maxs)
{
    a->len = len; a->pos = 0; a->cols = cols; a->mins = mins; a->maxs = maxs;
    for (int c = 0; c < cols; c++) { mins[c] = INFINITY; maxs[c] = -INFINITY; }
}

static void acc_push(acc *a, const float *x, int64_t n)
{
    for (int64_t i = 0; i < n; i++, a->pos++) {
        int c = (int)(a->pos * a->cols / a->len);
        if (x[i] < a->mins[c]) a->mins[c] = x[i];
        if (x[i] > a->maxs[c]) a->maxs[c] = x[i];
    }
}

/* Columns that got no frame copy their left neighbor. */
static void acc_finish(acc *a)
{
    for (int c = 1; c < a->cols; c++)
        if (a->mins[c] > a->maxs[c]) { a->mins[c] = a->mins[c - 1]; a->maxs[c] = a->maxs[c - 1]; }
}

static void abs_from_minmax(const float *mins, const float *maxs, int cols, float *out)
{
    for (int c = 0; c < cols; c++) {
        float lo = fabsf(mins[c]), hi = fabsf(maxs[c]);
        out[c] = lo > hi ? lo : hi;
    }
}

/* Empty input gives flat zero columns. */
static void zero_cols(int cols, float *mins, float *maxs)
{
    for (int c = 0; c < cols; c++) mins[c] = maxs[c] = 0;
}

int peaks_minmax(const float *x, int64_t n, int cols, float *mins, float *maxs)
{
    if (cols <= 0 || !mins || !maxs || n < 0 || (!x && n > 0)) return TC_E_ARG;
    if (n == 0) { zero_cols(cols, mins, maxs); return TC_OK; }
    acc a;
    acc_init(&a, n, cols, mins, maxs);
    acc_push(&a, x, n);
    acc_finish(&a);
    return TC_OK;
}

int peaks_abs(const float *x, int64_t n, int cols, float *out)
{
    if (cols <= 0 || !out) return TC_E_ARG;
    float *mins = malloc((size_t)cols * sizeof(float));
    if (!mins) return TC_E_NOMEM;
    int rc = peaks_minmax(x, n, cols, mins, out);
    if (rc == TC_OK) abs_from_minmax(mins, out, cols, out);
    free(mins);
    return rc;
}

int peaks_wav_minmax(const char *path, int64_t a, int64_t b, int cols, float *mins, float *maxs)
{
    wav_reader *r;
    wav_info info;
    if (cols <= 0 || !mins || !maxs || a < 0 || b < a) return TC_E_ARG;
    int rc = wav_reader_open(path, &r, &info);
    if (rc != TC_OK) return rc;
    if (b > info.frames) b = info.frames;
    if (a > b) a = b;
    if (a == b) { wav_reader_close(r); zero_cols(cols, mins, maxs); return TC_OK; }

    float *buf = malloc(READ_FRAMES * sizeof(float));
    if (!buf) { wav_reader_close(r); return TC_E_NOMEM; }
    acc ac;
    acc_init(&ac, b - a, cols, mins, maxs);
    rc = wav_reader_seek(r, a);
    for (int64_t left = b - a; rc == TC_OK && left > 0;) {
        int64_t got = wav_reader_read(r, buf, left < READ_FRAMES ? left : READ_FRAMES);
        if (got <= 0) { rc = got < 0 ? (int)got : TC_E_IO; break; }
        acc_push(&ac, buf, got);
        left -= got;
    }
    free(buf);
    wav_reader_close(r);
    if (rc == TC_OK) acc_finish(&ac);
    return rc;
}

int peaks_wav_abs(const char *path, int64_t a, int64_t b, int cols, float *out)
{
    if (cols <= 0 || !out) return TC_E_ARG;
    float *mins = malloc((size_t)cols * sizeof(float));
    if (!mins) return TC_E_NOMEM;
    int rc = peaks_wav_minmax(path, a, b, cols, mins, out);
    if (rc == TC_OK) abs_from_minmax(mins, out, cols, out);
    free(mins);
    return rc;
}
