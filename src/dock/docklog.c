#include "docklog.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

void dock_log_add(dock_log *l, double wall, int kind, int ok, int ms, const char *what, const char *text)
{
    dock_log_line *e = &l->line[l->n % DOCK_LOG_N];
    e->wall = wall;
    e->kind = kind;
    e->ok = ok;
    e->ms = ms;
    snprintf(e->what, sizeof e->what, "%s", what ? what : "");
    snprintf(e->text, sizeof e->text, "%s", text ? text : "");
    l->n++;
}

int dock_log_count(const dock_log *l) { return l->n < DOCK_LOG_N ? (int)l->n : DOCK_LOG_N; }

const dock_log_line *dock_log_at(const dock_log *l, int i)
{
    int n = dock_log_count(l);
    if (i < 0 || i >= n) return NULL;
    return &l->line[(l->n - n + i) % DOCK_LOG_N];
}

void dock_fold_add(dock_fold *f, double wall, int answered, int ms, const char *text)
{
    if (!f->count) f->first = wall;
    f->last = wall;
    f->count++;
    if (answered) {
        if (!f->answered || ms < f->min_ms) f->min_ms = ms;
        if (!f->answered || ms > f->max_ms) f->max_ms = ms;
        f->answered++;
        f->last_ms = ms;
        snprintf(f->last_text, sizeof f->last_text, "%s", text ? text : "");
    }
}

void dock_tring_init(dock_tring *t, int n, int bucket_ms)
{
    memset(t, 0, sizeof *t);
    t->n = n < 1 ? 1 : n > DOCK_TR_MAX ? DOCK_TR_MAX : n;
    t->bucket_ms = bucket_ms < 1 ? 1 : bucket_ms;
    for (int i = 0; i < DOCK_TR_MAX; i++) t->slot[i] = -1;
}

void dock_tring_add(dock_tring *t, long long now_ms, float v)
{
    if (!t->n) return;
    long long s = now_ms / t->bucket_ms;
    int i = (int)(s % t->n);
    if (t->slot[i] != s) {
        t->slot[i] = s;
        t->sum[i] = 0;
        t->max[i] = v;
        t->cnt[i] = 0;
    }
    t->sum[i] += v;
    if (v > t->max[i]) t->max[i] = v;
    t->cnt[i]++;
}

int dock_tring_get(const dock_tring *t, long long now_ms, int mean, float *out, int m)
{
    if (!t->n) return 0;
    long long s = now_ms / t->bucket_ms;
    int have = 0;
    for (int k = 0; k < m; k++) {
        long long want = s - (m - 1 - k);
        out[k] = NAN;
        if (want < 0 || s - want >= t->n) continue;
        int i = (int)(want % t->n);
        if (t->slot[i] != want || !t->cnt[i]) continue;
        out[k] = mean ? t->sum[i] / t->cnt[i] : t->max[i];
        have++;
    }
    return have;
}

int dock_tring_stats(const dock_tring *t, long long now_ms, int m, float *mean, float *max)
{
    if (!t->n) return 0;
    long long s = now_ms / t->bucket_ms;
    double sum = 0;
    long cnt = 0;
    float mx = 0;
    if (m > t->n) m = t->n;
    for (int k = 0; k < m; k++) {
        long long want = s - k;
        if (want < 0) break;
        int i = (int)(want % t->n);
        if (t->slot[i] != want || !t->cnt[i]) continue;
        sum += t->sum[i];
        if (!cnt || t->max[i] > mx) mx = t->max[i];
        cnt += t->cnt[i];
    }
    if (mean) *mean = cnt ? (float)(sum / cnt) : 0;
    if (max) *max = mx;
    return (int)cnt;
}

double dock_wall_now(void)
{
    struct timespec ts;
    if (timespec_get(&ts, TIME_UTC) != TIME_UTC) return (double)time(NULL);
    return (double)ts.tv_sec + ts.tv_nsec / 1e9;
}
