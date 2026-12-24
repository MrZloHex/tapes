#include "textout.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* ---- a growing string ---- */

typedef struct {
    char *s;
    size_t n, cap;
    int oom;
} buf;

static void put(buf *b, const char *fmt, ...)
{
    if (b->oom) return;
    for (;;) {
        va_list ap;
        va_start(ap, fmt);
        int k = vsnprintf(b->s ? b->s + b->n : NULL, b->s ? b->cap - b->n : 0, fmt, ap);
        va_end(ap);
        if (k < 0) {
            b->oom = 1;
            return;
        }
        if (b->s && b->n + (size_t)k < b->cap) {
            b->n += (size_t)k;
            return;
        }
        size_t nc = b->cap ? b->cap * 2 : 256;
        while (nc < b->n + (size_t)k + 1) nc *= 2;
        char *ns = realloc(b->s, nc);
        if (!ns) {
            b->oom = 1;
            return;
        }
        b->s = ns;
        b->cap = nc;
    }
}

static char *done(buf *b)
{
    if (b->oom) {
        free(b->s);
        return NULL;
    }
    return b->s;
}

/* ---- times ---- */

void textout_stamp(char *out, size_t cap, int64_t ms, char sep)
{
    if (ms < 0) ms = 0;
    long long h = ms / 3600000, m = ms / 60000 % 60, s = ms / 1000 % 60, f = ms % 1000;
    snprintf(out, cap, "%02lld:%02lld:%02lld%c%03lld", h, m, s, sep, f);
}

/* Segment i's start and end, as the subtitles show it. */
static void span_of(const lib_segment *v, size_t n, size_t i, int64_t *t0, int64_t *t1)
{
    *t0 = v[i].t0_ms > 0 ? v[i].t0_ms : 0;
    *t1 = v[i].t1_ms;
    if (*t1 <= *t0) *t1 = i + 1 < n && v[i + 1].t0_ms > *t0 ? v[i + 1].t0_ms : *t0 + 2000;
}

/* A segment's text on subtitle lines: no empty line inside it (that would end the cue). */
static void put_cue_text(buf *b, const char *t)
{
    int nl = 0;
    for (const char *p = t ? t : ""; *p; p++) {
        if (*p == '\r') continue;
        if (*p == '\n') {
            nl = 1;
            continue;
        }
        if (nl) put(b, "\n");
        nl = 0;
        put(b, "%c", *p);
    }
    put(b, "\n");
}

char *textout_txt(const lib_segment *v, size_t n)
{
    if (!v || !n) return NULL;
    buf b = { 0 };
    for (size_t i = 0; i < n; i++) {
        int64_t t = v[i].t0_ms > 0 ? v[i].t0_ms / 1000 : 0;
        if (t > 359999) t = 359999;
        put(&b, "%02d:%02d  %s\n", (int)(t / 60 % 6000), (int)(t % 60), v[i].text ? v[i].text : "");
    }
    return done(&b);
}

char *textout_srt(const lib_segment *v, size_t n)
{
    if (!v || !n) return NULL;
    buf b = { 0 };
    for (size_t i = 0; i < n; i++) {
        int64_t t0, t1;
        span_of(v, n, i, &t0, &t1);
        char a[32], z[32];
        textout_stamp(a, sizeof a, t0, ',');
        textout_stamp(z, sizeof z, t1, ',');
        put(&b, "%zu\n%s --> %s\n", i + 1, a, z);
        put_cue_text(&b, v[i].text);
        put(&b, "\n");
    }
    return done(&b);
}

char *textout_vtt(const lib_segment *v, size_t n)
{
    if (!v || !n) return NULL;
    buf b = { 0 };
    put(&b, "WEBVTT\n\n");
    for (size_t i = 0; i < n; i++) {
        int64_t t0, t1;
        span_of(v, n, i, &t0, &t1);
        char a[32], z[32];
        textout_stamp(a, sizeof a, t0, '.');
        textout_stamp(z, sizeof z, t1, '.');
        put(&b, "%s --> %s\n", a, z);
        /* "-->" may not be in a cue's text */
        const char *t = v[i].text ? v[i].text : "";
        buf c = { 0 };
        for (const char *p = t; *p; p++) {
            if (p[0] == '-' && p[1] == '-' && p[2] == '>') {
                put(&c, "--&gt;");
                p += 2;
            } else {
                put(&c, "%c", *p);
            }
        }
        char *ct = done(&c);
        put_cue_text(&b, ct ? ct : "");
        free(ct);
        put(&b, "\n");
    }
    return done(&b);
}

/* ---- names ---- */

/* The length of the UTF-8 sequence at s (1 for a byte that starts none, or one cut short) and
 * whether it is a valid one. */
static int seq(const unsigned char *s, int *ok)
{
    int n = s[0] < 0x80 ? 1 : (s[0] & 0xE0) == 0xC0 ? 2 : (s[0] & 0xF0) == 0xE0 ? 3 : (s[0] & 0xF8) == 0xF0 ? 4 : 0;
    *ok = n > 0;
    if (!n) return 1;
    for (int i = 1; i < n; i++)
        if ((s[i] & 0xC0) != 0x80) {
            *ok = 0;
            return 1;
        }
    if (n == 2 && s[0] < 0xC2) *ok = 0;             /* overlong */
    return n;
}

void textout_safe_name(const char *title, char *out, size_t cap)
{
    if (!cap) return;
    const unsigned char *s = (const unsigned char *)(title ? title : "");
    size_t o = 0;
    while (*s) {
        int ok, len = seq(s, &ok);
        if (o + (size_t)len + 1 > cap) break;
        int bad = !ok || s[0] < 0x20 || s[0] == 0x7F || (s[0] < 0x80 && strchr("/\\:*?\"<>|", s[0]));
        if (bad) {
            out[o++] = '_';
        } else {
            memcpy(out + o, s, (size_t)len);
            o += (size_t)len;
        }
        s += len;
    }
    out[o] = 0;
    while (o && (out[o - 1] == ' ' || out[o - 1] == '.')) out[--o] = 0;
    size_t lead = 0;
    while (out[lead] == ' ' || out[lead] == '.') lead++;
    if (lead) memmove(out, out + lead, o - lead + 1);
    if (!out[0]) snprintf(out, cap, "untitled");
}

int textout_pattern_numbers(const char *pattern) { return pattern && strstr(pattern, "{n}") != NULL; }

int textout_name(const char *pattern, const textout_fields *f, char *out, size_t cap)
{
    int rc = 0;
    if (!pattern || !*pattern) {
        pattern = TEXTOUT_PATTERN_DEFAULT;
        rc = -1;
    }
    buf b = { 0 };
    struct tm tmv, *tm = NULL;
    if (f->date > 0) {
        time_t tt = (time_t)f->date;
#ifdef _WIN32
        if (localtime_s(&tmv, &tt) == 0) tm = &tmv;
#else
        tm = localtime_r(&tt, &tmv);
#endif
    }
    for (const char *p = pattern; *p;) {
        const char *e = *p == '{' ? strchr(p, '}') : NULL;
        if (!e) {
            put(&b, "%c", *p++);
            continue;
        }
        size_t k = (size_t)(e - p - 1);
        const char *w = p + 1;
#define IS(s) (k == strlen(s) && !strncmp(w, s, k))
        if (IS("n")) put(&b, "%0*d", f->digits > 0 ? f->digits : 2, f->number);
        else if (IS("title") || IS("tape")) {
            /* each as a file name of its own first, as the names always were ("02 - " and the title) */
            const char *v = IS("title") ? f->title : f->tape;
            char safe[512] = "";
            if (IS("title") || (v && *v)) textout_safe_name(v, safe, sizeof safe);
            put(&b, "%s", safe);
        }
        else if (IS("side")) put(&b, "%c", f->side ? f->side : '-');
        else if (IS("date")) {
            if (tm) put(&b, "%04d-%02d-%02d", tm->tm_year + 1900, tm->tm_mon + 1, tm->tm_mday);
        } else if (IS("time")) {
            if (tm) put(&b, "%02d-%02d", tm->tm_hour, tm->tm_min);
        } else if (IS("length")) {
            long s = f->length_s > 0 && f->length_s < 1e7 ? (long)f->length_s : 0;
            put(&b, "%02ldm%02lds", s / 60, s % 60);
        } else {
            put(&b, "%.*s", (int)(k + 2), p);     /* not a field: as written */
        }
#undef IS
        p = e + 1;
    }
    char *s = done(&b);
    textout_safe_name(s ? s : "", out, cap);
    free(s);
    return rc;
}
