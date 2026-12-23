#include "levelhist.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

int lvh_init(lvh *h, int cap, int per)
{
    memset(h, 0, sizeof *h);
    if (cap < 1) cap = 1;
    if (per < 1) per = 1;
    h->pk = malloc((size_t)cap * sizeof *h->pk);
    h->ms = malloc((size_t)cap * sizeof *h->ms);
    if (!h->pk || !h->ms) {
        lvh_free(h);
        return -1;
    }
    h->cap = cap;
    h->per = per;
    lvh_reset(h);
    return 0;
}

void lvh_free(lvh *h)
{
    free(h->pk);
    free(h->ms);
    h->pk = NULL;
    h->ms = NULL;
    h->cap = 0;
}

void lvh_reset(lvh *h)
{
    h->n = 0;
    h->c_pk = LVH_NONE;
    h->c_ms = 0;
    h->c_n = 0;
}

void lvh_add(lvh *h, float peak_db, float rms_db)
{
    if (!h->cap) return;
    if (peak_db > h->c_pk) h->c_pk = peak_db;
    if (rms_db > LVH_NONE) h->c_ms += pow(10.0, rms_db / 10.0);
    if (++h->c_n < h->per) return;
    int i = (int)(h->n % h->cap);
    h->pk[i] = h->c_pk;
    h->ms[i] = h->c_ms / h->per;
    h->n++;
    h->c_pk = LVH_NONE;
    h->c_ms = 0;
    h->c_n = 0;
}

static float db_of(double ms) { return ms > 1e-20 ? (float)(10.0 * log10(ms)) : LVH_NONE; }

int lvh_get(const lvh *h, int m, float *pk_db, float *rms_db)
{
    int have = h->n < h->cap ? (int)h->n : h->cap;
    if (have > m) have = m;
    for (int k = 0; k < m; k++) {
        int back = m - k;                              /* columns back from the newest (1 = newest) */
        if (back > have) {
            if (pk_db) pk_db[k] = LVH_NONE;
            if (rms_db) rms_db[k] = LVH_NONE;
            continue;
        }
        int i = (int)((h->n - back) % h->cap);
        if (pk_db) pk_db[k] = h->pk[i];
        if (rms_db) rms_db[k] = db_of(h->ms[i]);
    }
    return have;
}

static int cmp_d(const void *a, const void *b)
{
    double x = *(const double *)a, y = *(const double *)b;
    return x < y ? -1 : x > y;
}

float lvh_rms_pct(const lvh *h, int m, double q)
{
    int have = h->n < h->cap ? (int)h->n : h->cap;
    if (have > m) have = m;
    if (have <= 0) return LVH_NONE;
    double *v = malloc((size_t)have * sizeof *v);
    if (!v) return LVH_NONE;
    int nv = 0;
    for (int back = 1; back <= have; back++) {
        double ms = h->ms[(h->n - back) % h->cap];
        if (ms > 1e-20) v[nv++] = ms;
    }
    float out = LVH_NONE;
    if (nv) {
        qsort(v, (size_t)nv, sizeof *v, cmp_d);
        if (q < 0) q = 0;
        if (q > 1) q = 1;
        int k = (int)floor(q * (nv - 1) + 0.5);
        out = db_of(v[k]);
    }
    free(v);
    return out;
}

float lvh_peak(const lvh *h, int m)
{
    int have = h->n < h->cap ? (int)h->n : h->cap;
    if (have > m) have = m;
    float mx = LVH_NONE;
    for (int back = 1; back <= have; back++) {
        float p = h->pk[(h->n - back) % h->cap];
        if (p > mx) mx = p;
    }
    return mx;
}

/* ---- pauses ---- */

void pause_init(pause_track *p, int64_t min_blocks)
{
    memset(p, 0, sizeof *p);
    p->min_blocks = min_blocks > 0 ? min_blocks : 1;
}

void pause_free(pause_track *p)
{
    free(p->at);
    p->at = NULL;
    p->n = p->cap = 0;
}

void pause_reset(pause_track *p)
{
    p->n = 0;
    p->run = 0;
    p->counted = 0;
}

int pause_feed(pause_track *p, int quiet, int64_t end, int64_t len)
{
    if (!quiet) {
        p->run = 0;
        p->counted = 0;
        return 0;
    }
    if (p->run++ == 0) p->run_at = end - len;
    if (p->counted || p->run < p->min_blocks) return 0;
    p->counted = 1;
    if (p->n == p->cap) {
        int nc = p->cap ? p->cap * 2 : 32;
        int64_t *nv = realloc(p->at, (size_t)nc * sizeof *nv);
        if (!nv) return 0;
        p->at = nv;
        p->cap = nc;
    }
    p->at[p->n++] = p->run_at;
    return 1;
}
