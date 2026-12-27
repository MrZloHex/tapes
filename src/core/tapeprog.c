/* What Copy to tape plays: see tapeprog.h. */
#include "tapeprog.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "wav.h"

enum { PT_SILENCE, PT_SAMPLES, PT_FILE };

typedef struct {
    int kind;
    int64_t frames;             /* at the program's rate */
    float *x;                   /* PT_SAMPLES */
    char *path;                 /* PT_FILE */
    int64_t a, b;
} part;

#define SRC_CHUNK 8192
#define TAPS 16                         /* the resampler: taps either side of a sample */
#define PHASES 512                      /* and the fractional positions its kernel is made for */
#define KEEP (2 * TAPS + 8)             /* frames kept behind when the window moves on */

struct tprog {
    int rate;
    float gain;
    part *parts;
    int n, cap;
    int64_t total;
    /* reading */
    int cur;                    /* the part being read */
    int64_t in_part;            /* frames of it given */
    int64_t pos;
    /* the file of the part being read, and the window of its samples (its rate) */
    wav_reader *r;
    int src_rate;
    int64_t src_left;           /* frames of the stretch not read from the file yet */
    float *buf;                 /* src frames [buf0, buf0 + nbuf) of the stretch */
    int64_t buf0, nbuf;
    int src_end;
    float *kern;                /* PHASES x 2 TAPS: a windowed sinc low-passed below the lower Nyquist */
};

tprog *tprog_new(int rate)
{
    if (rate < 8000) return NULL;
    tprog *p = calloc(1, sizeof *p);
    if (!p) return NULL;
    p->rate = rate;
    p->gain = 1;
    return p;
}

static void close_file(tprog *p)
{
    if (p->r) wav_reader_close(p->r);
    p->r = NULL;
    free(p->buf);
    p->buf = NULL;
    p->nbuf = p->buf0 = 0;
    free(p->kern);
    p->kern = NULL;
}

void tprog_free(tprog *p)
{
    if (!p) return;
    close_file(p);
    for (int i = 0; i < p->n; i++) {
        free(p->parts[i].x);
        free(p->parts[i].path);
    }
    free(p->parts);
    free(p);
}

void tprog_set_gain(tprog *p, double gain_db) { p->gain = (float)pow(10, gain_db / 20); }

static part *add(tprog *p, int kind, int64_t frames)
{
    if (frames < 0) return NULL;
    if (p->n == p->cap) {
        int c = p->cap ? p->cap * 2 : 8;
        part *v = realloc(p->parts, (size_t)c * sizeof *v);
        if (!v) return NULL;
        p->parts = v;
        p->cap = c;
    }
    part *t = &p->parts[p->n++];
    memset(t, 0, sizeof *t);
    t->kind = kind;
    t->frames = frames;
    p->total += frames;
    return t;
}

int tprog_silence(tprog *p, int64_t frames) { return add(p, PT_SILENCE, frames) ? TC_OK : TC_E_NOMEM; }

int tprog_samples(tprog *p, const float *x, int64_t n)
{
    float *c = malloc((size_t)(n > 0 ? n : 1) * sizeof *c);
    if (!c) return TC_E_NOMEM;
    if (n > 0) memcpy(c, x, (size_t)n * sizeof *c);
    part *t = add(p, PT_SAMPLES, n);
    if (!t) {
        free(c);
        return TC_E_NOMEM;
    }
    t->x = c;
    return TC_OK;
}

int tprog_file(tprog *p, const char *path, int64_t a, int64_t b, int64_t frames)
{
    size_t len = strlen(path);
    char *c = malloc(len + 1);
    if (!c) return TC_E_NOMEM;
    memcpy(c, path, len + 1);
    part *t = add(p, PT_FILE, frames);
    if (!t) {
        free(c);
        return TC_E_NOMEM;
    }
    t->path = c;
    t->a = a < 0 ? 0 : a;
    t->b = b;
    return TC_OK;
}

int64_t tprog_length(const tprog *p) { return p->total; }
int64_t tprog_pos(const tprog *p) { return p->pos; }

/* Opens the file of part t at its stretch. */
static int open_file(tprog *p, const part *t)
{
    wav_info info;
    int rc = wav_reader_open(t->path, &p->r, &info);
    if (rc != TC_OK) return rc;
    if (t->a > 0 && (rc = wav_reader_seek(p->r, t->a)) != TC_OK) {
        close_file(p);
        return rc;
    }
    p->src_rate = info.sample_rate > 0 ? info.sample_rate : p->rate;
    p->src_left = t->b >= 0 ? t->b - t->a : INT64_MAX;
    p->buf = malloc((size_t)(SRC_CHUNK + KEEP + 8) * sizeof *p->buf);
    if (!p->buf) {
        close_file(p);
        return TC_E_NOMEM;
    }
    p->buf0 = p->nbuf = 0;
    p->src_end = 0;
    if (p->src_rate != p->rate) {
        /* the kernel: a sinc cut off a little below the lower of the two Nyquists (no aliasing going down,
         * no images going up), Blackman-windowed over 2 TAPS, each phase summing to 1 */
        p->kern = malloc((size_t)PHASES * 2 * TAPS * sizeof *p->kern);
        if (!p->kern) {
            close_file(p);
            return TC_E_NOMEM;
        }
        double fc = 0.9 * (p->rate < p->src_rate ? (double)p->rate / p->src_rate : 1.0);
        for (int ph = 0; ph < PHASES; ph++) {
            double d = (double)ph / PHASES, sum = 0;
            float *k = p->kern + ph * 2 * TAPS;
            for (int i = 0; i < 2 * TAPS; i++) {
                double x = d + TAPS - 1 - i;            /* from source frame j - TAPS + 1 + i to the point */
                double sx = 3.14159265358979 * fc * x, sinc = fabs(x) < 1e-9 ? 1 : sin(sx) / sx;
                double wt = (x + TAPS) / (2.0 * TAPS);  /* 0..1 across the window */
                double win = wt <= 0 || wt >= 1 ? 0
                           : 0.42 - 0.5 * cos(2 * 3.14159265358979 * wt) + 0.08 * cos(4 * 3.14159265358979 * wt);
                k[i] = (float)(sinc * win);
                sum += k[i];
            }
            for (int i = 0; i < 2 * TAPS; i++) k[i] = (float)(k[i] / sum);
        }
    }
    return TC_OK;
}

/* Makes sure source frames up to hi are in the window (unless the stretch ended), keeping lo and on. */
static int window_has(tprog *p, int64_t lo, int64_t hi)
{
    while (!p->src_end && hi >= p->buf0 + p->nbuf) {
        /* drop what is no longer needed, keep the rest at the front, read more after it */
        int64_t drop = lo - p->buf0;
        if (drop > p->nbuf) drop = p->nbuf;
        if (drop > 0) {
            memmove(p->buf, p->buf + drop, (size_t)(p->nbuf - drop) * sizeof *p->buf);
            p->buf0 += drop;
            p->nbuf -= drop;
        }
        int64_t want = SRC_CHUNK + KEEP - p->nbuf;
        if (want > p->src_left) want = p->src_left;
        if (want <= 0 && p->src_left > 0) return TC_E_NOMEM;   /* cannot be: the window holds KEEP at most */
        int64_t got = want > 0 ? wav_reader_read(p->r, p->buf + p->nbuf, want) : 0;
        if (got < 0) return (int)got;
        if (got == 0) p->src_end = 1;
        p->nbuf += got;
        p->src_left -= got;
    }
    return TC_OK;
}

/* Source frame i of the stretch (0 before its start and past its end). */
static float src_at(const tprog *p, int64_t i)
{
    int64_t k = i - p->buf0;
    return k >= 0 && k < p->nbuf ? p->buf[k] : 0.0f;
}

int64_t tprog_read(tprog *p, float *out, int64_t n)
{
    int64_t done = 0;
    while (done < n && p->cur < p->n) {
        part *t = &p->parts[p->cur];
        int64_t k = t->frames - p->in_part;
        if (k > n - done) k = n - done;
        if (t->kind == PT_SILENCE) {
            memset(out + done, 0, (size_t)k * sizeof *out);
        } else if (t->kind == PT_SAMPLES) {
            for (int64_t i = 0; i < k; i++) out[done + i] = t->x[p->in_part + i] * p->gain;
        } else {
            if (!p->r) {
                int rc = open_file(p, t);
                if (rc != TC_OK) return rc;
            }
            if (!p->kern) {                     /* at the program's rate: as it is */
                for (int64_t i = 0; i < k; i++) {
                    int64_t j = p->in_part + i;
                    int rc = window_has(p, j, j);
                    if (rc != TC_OK) return rc;
                    out[done + i] = src_at(p, j) * p->gain;
                }
            } else {
                double step = (double)p->src_rate / p->rate;
                for (int64_t i = 0; i < k; i++) {
                    double at = (double)(p->in_part + i) * step;
                    int64_t j = (int64_t)at;
                    int rc = window_has(p, j - TAPS + 1, j + TAPS);
                    if (rc != TC_OK) return rc;
                    const float *kw = p->kern + (int)((at - (double)j) * PHASES) * 2 * TAPS;
                    float v = 0;
                    for (int t = 0; t < 2 * TAPS; t++) v += src_at(p, j - TAPS + 1 + t) * kw[t];
                    out[done + i] = v * p->gain;
                }
            }
        }
        done += k;
        p->in_part += k;
        p->pos += k;
        if (p->in_part >= t->frames) {
            close_file(p);
            p->cur++;
            p->in_part = 0;
        }
    }
    return done;
}

int tprog_measure(const char *path, int64_t a, int64_t b, int rate, int64_t *frames)
{
    *frames = 0;
    wav_reader *r;
    wav_info info;
    int rc = wav_reader_open(path, &r, &info);
    if (rc != TC_OK) return rc;
    int64_t n = info.frames;
    if (n <= 0) {
        /* the file does not say: read it through */
        float *buf = malloc(65536 * sizeof *buf);
        n = 0;
        int64_t got = buf ? 1 : TC_E_NOMEM;
        while (buf && (got = wav_reader_read(r, buf, 65536)) > 0) n += got;
        free(buf);
        if (got < 0) {
            wav_reader_close(r);
            return (int)got;
        }
    }
    wav_reader_close(r);
    if (a < 0) a = 0;
    if (b < 0 || b > n) b = n;
    if (b < a) b = a;
    int sr = info.sample_rate > 0 ? info.sample_rate : rate;
    *frames = (int64_t)floor((double)(b - a) * rate / sr + 0.5);
    return TC_OK;
}
