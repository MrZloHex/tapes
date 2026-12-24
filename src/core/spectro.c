#include "spectro.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define PI 3.14159265358979323846

/* ---- the frequency scale ---- */

int spectro_fft_size(int sr) { return sr >= 32000 ? 2048 : sr >= 16000 ? 1024 : 512; }

double spectro_f_hi(int sr)
{
    double h = sr > 0 ? sr / 2.0 : 24000;
    return h > 24000 ? 24000 : h < 2 * SPECTRO_F_LO ? 2 * SPECTRO_F_LO : h;
}

float spectro_freq_pos(int sr, double f)
{
    if (f <= SPECTRO_F_LO) return 0;
    return (float)(log(f / SPECTRO_F_LO) / log(spectro_f_hi(sr) / SPECTRO_F_LO));
}

double spectro_pos_freq(int sr, float t) { return SPECTRO_F_LO * pow(spectro_f_hi(sr) / SPECTRO_F_LO, t); }

float spectro_top_db(float peak_db)
{
    /* speech's strongest harmonics stand some 10 dB under the peak of the sound */
    if (!(peak_db > -120)) peak_db = -6;
    float t = peak_db - 8;
    return t < -60 ? -60 : t > 0 ? 0 : t;
}

/* ---- the colour map ---- */

uint32_t spectro_cmap(float t)
{
    /* inferno's stops, its orange swapped for Tapes' own (theme.c's accent) */
    static const struct { float t; uint8_t r, g, b; } st[] = {
        { 0.00f, 0x05, 0x04, 0x0C }, { 0.14f, 0x1A, 0x0C, 0x3E }, { 0.30f, 0x45, 0x0E, 0x6C },
        { 0.46f, 0x7A, 0x1E, 0x7A }, { 0.60f, 0xAE, 0x30, 0x68 }, { 0.72f, 0xDB, 0x45, 0x40 },
        { 0.82f, 0xFF, 0x6A, 0x1F }, { 0.91f, 0xFB, 0xA4, 0x2C }, { 1.00f, 0xFC, 0xF4, 0xB0 },
    };
    enum { N = sizeof st / sizeof *st };
    if (!(t > 0)) t = 0;
    if (t > 1) t = 1;
    int i = 0;
    while (i < N - 2 && t > st[i + 1].t) i++;
    float f = (t - st[i].t) / (st[i + 1].t - st[i].t);
    if (f < 0) f = 0;
    if (f > 1) f = 1;
    int r = (int)lroundf(st[i].r + (st[i + 1].r - st[i].r) * f);
    int g = (int)lroundf(st[i].g + (st[i + 1].g - st[i].g) * f);
    int b = (int)lroundf(st[i].b + (st[i + 1].b - st[i].b) * f);
    return (uint32_t)r << 16 | (uint32_t)g << 8 | (uint32_t)b;
}

/* stops of the other maps (t, then 0xRRGGBB) */
typedef struct { float t; uint32_t rgb; } cstop;
static const cstop GREY[] = { { 0, 0x050505 }, { 0.5f, 0x5A5A5A }, { 0.8f, 0xB4B4B4 }, { 1, 0xFFFFFF } };
static const cstop ICE[] = { { 0, 0x03060E }, { 0.25f, 0x0B1E4A }, { 0.5f, 0x1F5FA8 }, { 0.72f, 0x2FA8D8 },
                             { 0.88f, 0x8FE3F2 }, { 1, 0xF4FCFF } };
static const cstop GREEN[] = { { 0, 0x020502 }, { 0.3f, 0x08280C }, { 0.55f, 0x16681E }, { 0.78f, 0x3FBF3A },
                               { 0.92f, 0xA8EE6A }, { 1, 0xF0FFD0 } };

static uint32_t stops(const cstop *st, int n, float t)
{
    if (!(t > 0)) t = 0;
    if (t > 1) t = 1;
    int i = 0;
    while (i < n - 2 && t > st[i + 1].t) i++;
    float f = (t - st[i].t) / (st[i + 1].t - st[i].t);
    if (f < 0) f = 0;
    if (f > 1) f = 1;
    uint32_t c = 0;
    for (int k = 16; k >= 0; k -= 8) {
        float a = (float)(st[i].rgb >> k & 0xFF), b = (float)(st[i + 1].rgb >> k & 0xFF);
        c |= (uint32_t)lroundf(a + (b - a) * f) << k;
    }
    return c;
}

uint32_t spectro_cmap_of(int map, float t)
{
    switch (map) {
    case SPEC_CMAP_GREY: return stops(GREY, (int)(sizeof GREY / sizeof *GREY), t);
    case SPEC_CMAP_ICE: return stops(ICE, (int)(sizeof ICE / sizeof *ICE), t);
    case SPEC_CMAP_GREEN: return stops(GREEN, (int)(sizeof GREEN / sizeof *GREEN), t);
    default: return spectro_cmap(t);
    }
}

static const char *const CMAP_KEY[SPEC_CMAPS] = { "tapes", "grey", "ice", "green" };
static const char *const CMAP_NAME[SPEC_CMAPS] = { "Tapes", "Grey", "Ice", "Green" };

const char *spectro_cmap_key(int map) { return CMAP_KEY[map >= 0 && map < SPEC_CMAPS ? map : 0]; }
const char *spectro_cmap_name(int map) { return CMAP_NAME[map >= 0 && map < SPEC_CMAPS ? map : 0]; }

int spectro_cmap_find(const char *key)
{
    for (int i = 0; key && i < SPEC_CMAPS; i++)
        if (!strcmp(key, CMAP_KEY[i])) return i;
    return -1;
}

/* ---- columns ---- */

int spectro_init(spectro *s, int sr)
{
    memset(s, 0, sizeof *s);
    if (sr < 1000) return TC_E_ARG;
    s->sr = sr;
    s->n = spectro_fft_size(sr);
    int n = s->n, nb = n / 2 + 1;
    int rc = fft_plan_init(&s->plan, n);
    if (rc != TC_OK) return rc;
    s->win = malloc((size_t)n * sizeof *s->win);
    s->re = malloc((size_t)n * sizeof *s->re);
    s->im = malloc((size_t)n * sizeof *s->im);
    s->x = malloc((size_t)n * sizeof *s->x);
    s->pw = malloc((size_t)nb * sizeof *s->pw);
    s->acc = calloc((size_t)nb, sizeof *s->acc);
    s->b0 = malloc(SPECTRO_ROWS * sizeof *s->b0);
    s->b1 = malloc(SPECTRO_ROWS * sizeof *s->b1);
    s->pos = malloc(SPECTRO_ROWS * sizeof *s->pos);
    if (!s->win || !s->re || !s->im || !s->x || !s->pw || !s->acc || !s->b0 || !s->b1 || !s->pos) {
        spectro_free(s);
        return TC_E_NOMEM;
    }
    for (int i = 0; i < n; i++) s->win[i] = (float)(0.5 - 0.5 * cos(2 * PI * i / n));   /* periodic Hann */
    double bin_hz = (double)sr / n;
    for (int r = 0; r < SPECTRO_ROWS; r++) {
        /* row r spans [lo, hi) on the log scale, top row first */
        float t1 = 1 - (float)r / SPECTRO_ROWS, t0 = 1 - (float)(r + 1) / SPECTRO_ROWS;
        double lo = spectro_pos_freq(sr, t0) / bin_hz, hi = spectro_pos_freq(sr, t1) / bin_hz;
        double mid = spectro_pos_freq(sr, (t0 + t1) / 2) / bin_hz;
        int k0 = (int)ceil(lo), k1 = (int)ceil(hi);
        if (k1 > nb) k1 = nb;
        if (k1 - k0 >= 2) {
            s->b0[r] = k0;
            s->b1[r] = k1;
        } else {
            s->b0[r] = s->b1[r] = 0;
            s->pos[r] = (float)(mid < nb - 1 ? mid : nb - 1);
        }
    }
    return TC_OK;
}

void spectro_free(spectro *s)
{
    fft_plan_free(&s->plan);
    free(s->win);
    free(s->re);
    free(s->im);
    free(s->x);
    free(s->pw);
    free(s->acc);
    free(s->b0);
    free(s->b1);
    free(s->pos);
    memset(s, 0, sizeof *s);
}

void spectro_add_power(spectro *s, const float *x)
{
    int n = s->n;
    for (int i = 0; i < n; i++) {
        s->re[i] = x[i] * s->win[i];
        s->im[i] = 0;
    }
    fft_run(&s->plan, s->re, s->im);
    /* as fft_power: a sine of amplitude A centred on a bin reads A^2 */
    float k = 4.0f / n;
    for (int b = 0; b <= n / 2; b++) {
        float r = s->re[b] * k, m = s->im[b] * k;
        s->acc[b] += r * r + m * m;
    }
}

void spectro_rows_db(const spectro *s, int count, float *out)
{
    float inv = count > 0 ? 1.0f / count : 0;
    int nb = s->n / 2 + 1;
    for (int r = 0; r < SPECTRO_ROWS; r++) {
        double p;
        if (s->b1[r] > s->b0[r]) {
            double mx = 0;              /* the strongest bin: a tone keeps its level in a wide row */
            for (int b = s->b0[r]; b < s->b1[r]; b++)
                if (s->acc[b] > mx) mx = s->acc[b];
            p = mx;
        } else {
            float q = s->pos[r];
            int b = (int)q;
            float f = q - b;
            p = b + 1 < nb ? s->acc[b] * (1 - f) + s->acc[b + 1] * f : s->acc[b];
        }
        p *= inv;
        out[r] = p > 1e-20 ? (float)(10 * log10(p)) : -200.0f;
    }
}

int spectro_level_for(double fpx)
{
    int k = fpx > 1 ? (int)lround(log2(fpx)) : 0;
    return k < SPECTRO_LEVEL_MIN ? SPECTRO_LEVEL_MIN : k > SPECTRO_LEVEL_MAX ? SPECTRO_LEVEL_MAX : k;
}

/* Frames [at, at + n) of the source [a, b) into s->x: zeros outside it; reading on from where r
 * is when that is close, else seeking. */
static int fetch(spectro *s, wav_reader *r, int64_t *rpos, int64_t a, int64_t b, int64_t at, float *x, int n,
                 float *skip)
{
    int64_t lo = at < a ? a : at, hi = at + n > b ? b : at + n;
    if (hi <= lo) {
        memset(x, 0, (size_t)n * sizeof *x);
        return TC_OK;
    }
    if (lo > at) memset(x, 0, (size_t)(lo - at) * sizeof *x);
    if (hi < at + n) memset(x + (hi - at), 0, (size_t)(at + n - hi) * sizeof *x);
    if (*rpos < 0 || lo < *rpos || lo - *rpos > s->sr) {
        int rc = wav_reader_seek(r, lo);
        if (rc != TC_OK) return rc;
        *rpos = lo;
    }
    while (*rpos < lo) {                /* a little way on: read past it */
        int64_t k = lo - *rpos > s->n ? s->n : lo - *rpos;
        int64_t got = wav_reader_read(r, skip, k);
        if (got <= 0) return got < 0 ? (int)got : TC_E_IO;
        *rpos += got;
    }
    int64_t got = wav_reader_read(r, x + (lo - at), hi - lo);
    if (got < 0) return (int)got;
    *rpos += got;
    if (got < hi - lo) memset(x + (lo - at) + got, 0, (size_t)(hi - lo - got) * sizeof *x);
    return TC_OK;
}

int spectro_tile(spectro *s, wav_reader *r, int64_t *rpos, int64_t a, int64_t b, int level, int64_t index,
                 float top_db, uint8_t *rgba, const volatile int *stop)
{
    return spectro_tile_look(s, r, rpos, a, b, level, index, top_db, SPEC_CMAP_TAPES, SPECTRO_RANGE_DB, rgba, stop);
}

int spectro_tile_look(spectro *s, wav_reader *r, int64_t *rpos, int64_t a, int64_t b, int level, int64_t index,
                      float top_db, int map, float range_db, uint8_t *rgba, const volatile int *stop)
{
    if (!(range_db > 0) || range_db > 1000) range_db = SPECTRO_RANGE_DB;
    if (!s->n || level < 0 || level > 40 || index < 0 || b < a) return TC_E_ARG;
    int n = s->n, nb = n / 2 + 1;
    int64_t hop = (int64_t)1 << level;
    float *skip = s->re;                /* re is free while reading */
    float lut_lo = top_db - range_db;
    uint32_t lut[512];
    for (int i = 0; i < 512; i++) lut[i] = spectro_cmap_of(map, i / 511.0f);
    float db[SPECTRO_ROWS];
    int64_t xa = INT64_MIN;             /* s->x holds frames [xa, xa + n) */
    int rc = TC_OK;
    for (int c = 0; c < SPECTRO_COLS; c++) {
        if (stop && *stop) { rc = TC_E_IO; break; }
        int64_t f0 = a + (index * SPECTRO_COLS + c) * hop;     /* the column: [f0, f0 + hop) */
        if (f0 >= b) {
            for (int y = 0; y < SPECTRO_ROWS; y++) memset(rgba + ((size_t)y * SPECTRO_COLS + c) * 4, 0, 4);
            continue;
        }
        int m = (int)((hop + n - 1) / n);
        if (m < 1) m = 1;
        if (m > SPECTRO_SUB) m = SPECTRO_SUB;
        memset(s->acc, 0, (size_t)nb * sizeof *s->acc);
        for (int j = 0; j < m; j++) {
            int64_t at = f0 + (int64_t)((j + 0.5) * (double)hop / m) - n / 2;
            if (xa != INT64_MIN && at > xa && at < xa + n) {
                /* overlapping the last window: keep what it shares, read only what is new */
                int keep = (int)(xa + n - at);
                memmove(s->x, s->x + (n - keep), (size_t)keep * sizeof *s->x);
                rc = fetch(s, r, rpos, a, b, xa + n, s->x + keep, n - keep, skip);
            } else if (at != xa) {
                rc = fetch(s, r, rpos, a, b, at, s->x, n, skip);
            }
            if (rc != TC_OK) break;
            xa = at;
            spectro_add_power(s, s->x);
        }
        if (rc != TC_OK) break;
        spectro_rows_db(s, m, db);
        for (int y = 0; y < SPECTRO_ROWS; y++) {
            float t = (db[y] - lut_lo) / range_db;
            int q = t <= 0 ? 0 : t >= 1 ? 511 : (int)(t * 511 + 0.5f);
            uint32_t c3 = lut[q];
            uint8_t *p = rgba + ((size_t)y * SPECTRO_COLS + c) * 4;
            p[0] = (uint8_t)(c3 >> 16);
            p[1] = (uint8_t)(c3 >> 8);
            p[2] = (uint8_t)c3;
            p[3] = 255;
        }
    }
    return rc;
}

/* ---- the table ---- */

int spectro_table_init(spectro_table *t, int cap)
{
    t->slot = calloc((size_t)(cap > 0 ? cap : 1), sizeof *t->slot);
    t->cap = t->slot ? cap : 0;
    return t->slot ? TC_OK : TC_E_NOMEM;
}

void spectro_table_free(spectro_table *t)
{
    free(t->slot);
    t->slot = NULL;
    t->cap = 0;
}

int spectro_key_eq(spectro_key x, spectro_key y) { return x.src == y.src && x.level == y.level && x.index == y.index; }

int spectro_find(const spectro_table *t, spectro_key k)
{
    for (int i = 0; i < t->cap; i++)
        if (t->slot[i].state != SPECTRO_FREE && spectro_key_eq(t->slot[i].key, k)) return i;
    return -1;
}

int spectro_take(spectro_table *t, spectro_key k, uint64_t now, uint32_t order, spectro_slot *evicted)
{
    memset(evicted, 0, sizeof *evicted);
    int best = -1;
    for (int i = 0; i < t->cap; i++) {
        const spectro_slot *sl = &t->slot[i];
        if (sl->state == SPECTRO_FREE) { best = i; break; }
        if (sl->state == SPECTRO_WORKING || sl->used >= now) continue;
        if (best < 0 || sl->used < t->slot[best].used) best = i;
    }
    if (best < 0) return -1;
    spectro_slot *sl = &t->slot[best];
    *evicted = *sl;
    memset(sl, 0, sizeof *sl);
    sl->key = k;
    sl->state = SPECTRO_WANTED;
    sl->used = now;
    sl->order = order;
    return best;
}

int spectro_next(spectro_table *t, uint64_t now)
{
    int best = -1;
    for (int i = 0; i < t->cap; i++) {
        spectro_slot *sl = &t->slot[i];
        if (sl->state != SPECTRO_WANTED) continue;
        if (sl->used + 1 < now) {                   /* no longer on the screen */
            memset(sl, 0, sizeof *sl);
            continue;
        }
        if (best < 0 || sl->used > t->slot[best].used ||
            (sl->used == t->slot[best].used && sl->order < t->slot[best].order))
            best = i;
    }
    if (best >= 0) t->slot[best].state = SPECTRO_WORKING;
    return best;
}

int spectro_count(const spectro_table *t, int state)
{
    int c = 0;
    for (int i = 0; i < t->cap; i++) c += t->slot[i].state == state;
    return c;
}

uint64_t spectro_hash(uint64_t h, const void *p, size_t n)
{
    if (!h) h = 1469598103934665603ull;
    const uint8_t *b = p;
    for (size_t i = 0; i < n; i++) h = (h ^ b[i]) * 1099511628211ull;
    return h;
}
