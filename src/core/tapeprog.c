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
    p->buf = malloc((size_t)SRC_CHUNK * 2 * sizeof *p->buf);
    if (!p->buf) {
        close_file(p);
        return TC_E_NOMEM;
    }
    p->buf0 = p->nbuf = 0;
    p->src_end = 0;
    return TC_OK;
}

/* Makes sure source frames [i, i + 1] are in the window (unless the stretch ended). */
static int window_has(tprog *p, int64_t i)
{
    while (!p->src_end && i + 1 >= p->buf0 + p->nbuf) {
        /* keep the last frame, read more after it */
        if (p->nbuf > 1) {
            p->buf[0] = p->buf[p->nbuf - 1];
            p->buf0 += p->nbuf - 1;
            p->nbuf = 1;
        }
        int64_t want = SRC_CHUNK;
        if (want > p->src_left) want = p->src_left;
        int64_t got = want > 0 ? wav_reader_read(p->r, p->buf + p->nbuf, want) : 0;
        if (got < 0) return (int)got;
        if (got == 0) p->src_end = 1;
        p->nbuf += got;
        p->src_left -= got;
    }
    return TC_OK;
}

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
            double step = (double)p->src_rate / p->rate;
            for (int64_t i = 0; i < k; i++) {
                double at = (double)(p->in_part + i) * step;
                int64_t j = (int64_t)at;
                int rc = window_has(p, j);
                if (rc != TC_OK) return rc;
                float f = (float)(at - (double)j), v = src_at(p, j) * (1 - f) + src_at(p, j + 1) * f;
                out[done + i] = v * p->gain;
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
