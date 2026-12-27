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
    /* a name Windows keeps for a device (CON, NUL, COM1...: any case, any extension) gets a "_" */
    size_t stem = strcspn(out, "."), len = strlen(out);
    char lo[5] = "";
    for (size_t i = 0; i < stem && i < 4; i++) lo[i] = (char)(out[i] >= 'A' && out[i] <= 'Z' ? out[i] + 32 : out[i]);
    lo[stem < 4 ? stem : 4] = 0;
    int dev = (stem == 3 && (!strcmp(lo, "con") || !strcmp(lo, "prn") || !strcmp(lo, "aux") || !strcmp(lo, "nul"))) ||
              (stem == 4 && (!strncmp(lo, "com", 3) || !strncmp(lo, "lpt", 3)) && lo[3] >= '1' && lo[3] <= '9');
    if (dev) {
        if (len + 2 > cap) len = cap > stem + 2 ? cap - 2 : stem;      /* room for the "_": the end goes */
        if (len < stem) len = stem;
        if (stem + 2 <= cap) {
            memmove(out + stem + 1, out + stem, len - stem);
            out[stem] = '_';
            out[len + 1] = 0;
        }
    }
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

/* ---- characters ---- */

/* The character at s (U+FFFD for a byte that starts none, or a sequence cut short or too long)
 * and its length in bytes. */
static uint32_t decode(const unsigned char *s, int *len)
{
    int ok;
    *len = seq(s, &ok);
    if (!ok) {
        *len = 1;
        return 0xFFFD;
    }
    switch (*len) {
    case 1: return s[0];
    case 2: return (uint32_t)(s[0] & 0x1F) << 6 | (s[1] & 0x3F);
    case 3: {
        uint32_t c = (uint32_t)(s[0] & 0x0F) << 12 | (uint32_t)(s[1] & 0x3F) << 6 | (s[2] & 0x3F);
        if (c < 0x800 || (c >= 0xD800 && c < 0xE000)) {
            *len = 1;
            return 0xFFFD;
        }
        return c;
    }
    default: {
        uint32_t c = (uint32_t)(s[0] & 0x07) << 18 | (uint32_t)(s[1] & 0x3F) << 12 | (uint32_t)(s[2] & 0x3F) << 6 |
                     (s[3] & 0x3F);
        if (c < 0x10000 || c > 0x10FFFF) {
            *len = 1;
            return 0xFFFD;
        }
        return c;
    }
    }
}

static int encode(uint32_t c, char *o)
{
    if (c < 0x80) { o[0] = (char)c; return 1; }
    if (c < 0x800) { o[0] = (char)(0xC0 | c >> 6); o[1] = (char)(0x80 | (c & 0x3F)); return 2; }
    if (c < 0x10000) {
        o[0] = (char)(0xE0 | c >> 12);
        o[1] = (char)(0x80 | (c >> 6 & 0x3F));
        o[2] = (char)(0x80 | (c & 0x3F));
        return 3;
    }
    o[0] = (char)(0xF0 | c >> 18);
    o[1] = (char)(0x80 | (c >> 12 & 0x3F));
    o[2] = (char)(0x80 | (c >> 6 & 0x3F));
    o[3] = (char)(0x80 | (c & 0x3F));
    return 4;
}

/* Characters in s. */
static size_t chars(const char *s)
{
    size_t n = 0;
    for (const unsigned char *p = (const unsigned char *)s; *p; n++) {
        int len;
        decode(p, &len);
        p += len;
    }
    return n;
}

/* Small letters and capitals: Latin (ASCII, Latin-1), Greek, Cyrillic. */
static uint32_t upper(uint32_t c)
{
    if (c >= 'a' && c <= 'z') return c - 32;
    if (c >= 0xE0 && c <= 0xFE && c != 0xF7) return c - 0x20;
    if (c >= 0x3B1 && c <= 0x3C9 && c != 0x3C2) return c - 0x20;
    if (c >= 0x430 && c <= 0x44F) return c - 0x20;
    if (c >= 0x450 && c <= 0x45F) return c - 0x50;
    return c;
}

static uint32_t lower(uint32_t c)
{
    if (c >= 'A' && c <= 'Z') return c + 32;
    if (c >= 0xC0 && c <= 0xDE && c != 0xD7) return c + 0x20;
    if (c >= 0x391 && c <= 0x3A9) return c + 0x20;
    if (c >= 0x410 && c <= 0x42F) return c + 0x20;
    if (c >= 0x400 && c <= 0x40F) return c + 0x50;
    return c;
}

/* A letter or a digit (as far as a title needs to know: everything past ASCII that is not
 * punctuation counts). */
static int wordy(uint32_t c)
{
    if (c < 0x80) return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
    if (c == 0xA0 || c == 0xAB || c == 0xBB || c == 0xB7 || c == 0xBF || c == 0xA1) return 0;
    if (c >= 0x2000 && c <= 0x206F) return 0;          /* dashes, quotes, the ellipsis... */
    if (c >= 0x3000 && c <= 0x303F) return 0;          /* CJK punctuation */
    if (c == 0xFFFD) return 0;
    return 1;
}

/* ---- the one document ---- */

const char *textout_doc_ext(int format)
{
    static const char *const e[TEXTOUT_DOC_COUNT] = { ".txt", ".md", ".rtf", ".srt" };
    return format >= 0 && format < TEXTOUT_DOC_COUNT ? e[format] : "";
}

const char *textout_doc_label(int format)
{
    static const char *const e[TEXTOUT_DOC_COUNT] = { "TXT", "Markdown", "RTF", "SRT" };
    return format >= 0 && format < TEXTOUT_DOC_COUNT ? e[format] : "";
}

#define MDOT "\xC2\xB7"                 /* · */

/* "01:05", or "1:02:05" from an hour on. */
static void put_clock(buf *b, double s)
{
    long long t = s > 0 && s < 1e9 ? (long long)s : 0;
    if (t >= 3600) put(b, "%lld:%02lld:%02lld", t / 3600, t / 60 % 60, t % 60);
    else put(b, "%02lld:%02lld", t / 60, t % 60);
}

static void put_day(buf *b, int64_t date)
{
    if (date <= 0) return;
    time_t tt = (time_t)date;
    struct tm tmv, *tm;
#ifdef _WIN32
    tm = localtime_s(&tmv, &tt) == 0 ? &tmv : NULL;
#else
    tm = localtime_r(&tt, &tmv);
#endif
    if (tm) put(b, "%04d-%02d-%02d", tm->tm_year + 1900, tm->tm_mon + 1, tm->tm_mday);
}

static int has(const char *s) { return s && *s; }

void textout_doc_opts_default(textout_doc_opts *o, int format)
{
    memset(o, 0, sizeof *o);
    o->format = format;
    o->times = o->details = o->tags = o->recorded = o->empty = 1;
    o->layout = TEXTOUT_LINES;
    o->order = TEXTOUT_AS_LISTED;
}

/* A note's line under its title: "Tape 01, side A · 2026-12-24 · 03:42 · recorded spring 1996"; its
 * details, its Recorded field or both ("" when neither). */
static char *meta_of(const textout_doc_note *n, int details, int recorded)
{
    buf b = { 0 };
    put(&b, "%s", "");
    if (details) {
        if (has(n->tape)) put(&b, "%s", n->tape);
        if (n->side) put(&b, "%sside %c", has(n->tape) ? ", " : "", n->side);
        if (n->date > 0) {
            if (b.n) put(&b, " " MDOT " ");
            put_day(&b, n->date);
        }
        if (b.n) put(&b, " " MDOT " ");
        put_clock(&b, n->length_s);
    }
    if (recorded && has(n->recorded)) put(&b, b.n ? " " MDOT " recorded %s" : "Recorded %s", n->recorded);
    return done(&b);
}

/* A segment's text on one line: line breaks and tabs as spaces, no space at either end or twice. */
static char *one_line(const char *t)
{
    buf b = { 0 };
    put(&b, "%s", "");
    int sp = 0;
    for (const char *p = t ? t : ""; *p; p++) {
        unsigned char c = (unsigned char)*p;
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f') {
            sp = 1;
            continue;
        }
        if (c < 0x20 || c == 0x7F) continue;
        if (sp && b.n) put(&b, " ");
        sp = 0;
        put(&b, "%c", *p);
    }
    return done(&b);
}

/* The Notes field as the document has it: its lines without spaces at their ends, no empty lines,
 * no control characters (tabs as spaces); "" when nothing is left. */
static char *notes_of(const char *t)
{
    buf b = { 0 };
    put(&b, "%s", "");
    size_t line = 0;                    /* where the line being written starts */
    for (const char *p = t ? t : ""; *p; p++) {
        unsigned char c = (unsigned char)*p;
        if (c == '\n') {
            while (b.n > line && b.s[b.n - 1] == ' ') b.n--;
            if (b.n > line) {
                put(&b, "\n");
                line = b.n;
            }
            continue;
        }
        if (c == '\t') c = ' ';
        if (c < 0x20 || c == 0x7F) continue;
        if (c == ' ' && b.n == line) continue;
        put(&b, "%c", c);
    }
    if (b.s) {
        while (b.n && (b.s[b.n - 1] == ' ' || b.s[b.n - 1] == '\n')) b.n--;
        b.s[b.n] = 0;
    }
    return done(&b);
}

/* A note's lines (its segments with text), each as one line, and when each starts and ends in it. */
typedef struct {
    char **text;
    int64_t *ms, *end;
    size_t n;
} lines;

static int lines_of(const textout_doc_note *nt, lines *ls)
{
    size_t cap = nt->n_segs ? nt->n_segs : 1;
    ls->n = 0;
    ls->text = calloc(cap, sizeof *ls->text);
    ls->ms = calloc(cap, sizeof *ls->ms);
    ls->end = calloc(cap, sizeof *ls->end);
    if (!ls->text || !ls->ms || !ls->end) return -1;
    for (size_t i = 0; i < nt->n_segs; i++) {
        char *t = one_line(nt->segs[i].text);
        if (!t) return -1;
        if (!*t) {
            free(t);
            continue;
        }
        int64_t t0 = nt->segs[i].t0_ms > 0 ? nt->segs[i].t0_ms : 0;
        ls->text[ls->n] = t;
        ls->ms[ls->n] = t0;
        ls->end[ls->n++] = nt->segs[i].t1_ms > t0 ? nt->segs[i].t1_ms : t0;
    }
    return 0;
}

static void lines_free(lines *ls)
{
    for (size_t i = 0; ls->text && i < ls->n; i++) free(ls->text[i]);
    free(ls->text);
    free(ls->ms);
    free(ls->end);
}

/* Whether a line ends a sentence: . ! ? or "…" at its end (a closing quote or bracket after it). */
static int sentence_end(const char *t)
{
    size_t k = strlen(t);
    while (k && strchr("\"')]", t[k - 1])) k--;
    if (k >= 2 && (unsigned char)t[k - 2] == 0xC2 && (unsigned char)t[k - 1] == 0xBB) k -= 2;      /* » */
    if (k >= 3 && (unsigned char)t[k - 3] == 0xE2 && (unsigned char)t[k - 2] == 0x80 &&
        ((unsigned char)t[k - 1] == 0x9D || (unsigned char)t[k - 1] == 0x99)) k -= 3;             /* ” ’ */
    if (k && strchr(".!?", t[k - 1])) return 1;
    return k >= 3 && (unsigned char)t[k - 3] == 0xE2 && (unsigned char)t[k - 2] == 0x80 && (unsigned char)t[k - 1] == 0xA6;
}

/* Paragraphs: whether line k starts one, the one before it holding in lines. */
static int para_starts(const lines *ls, size_t k, size_t in)
{
    if (!k) return 1;
    if (ls->ms[k] - ls->end[k - 1] >= TEXTOUT_PARA_PAUSE_MS) return 1;
    return in >= TEXTOUT_PARA_LINES && sentence_end(ls->text[k - 1]);
}

static const char *title_of(const textout_doc_note *n, const textout_doc_opts *o)
{
    if (o->proposed && has(n->proposed)) return n->proposed;
    return has(n->title) ? n->title : "Untitled note";
}

/* Plain text: titles underlined. */
static void doc_txt(buf *b, const textout_doc_opts *o, const char *title, const textout_doc_note *v, size_t n)
{
    if (has(title)) {
        put(b, "%s\n", title);
        for (size_t k = chars(title); k; k--) put(b, "=");
        put(b, "\n\n");
    }
    int first = 1;
    for (size_t i = 0; i < n && !b->oom; i++) {
        lines ls;
        if (lines_of(&v[i], &ls) != 0) b->oom = 1;
        if (b->oom || (!ls.n && !o->empty)) {
            lines_free(&ls);
            continue;
        }
        if (!first) put(b, "\n");
        first = 0;
        const char *t = title_of(&v[i], o);
        put(b, "%s\n", t);
        for (size_t k = chars(t); k; k--) put(b, "-");
        put(b, "\n");
        char *meta = meta_of(&v[i], o->details, o->recorded);
        if (!meta) b->oom = 1;
        else if (*meta) put(b, "%s\n", meta);
        free(meta);
        if (o->tags && has(v[i].tags)) put(b, "Tags: %s\n", v[i].tags);
        char *nf = o->notes ? notes_of(v[i].notes) : NULL;
        if (nf && *nf) put(b, "Notes: %s\n", nf);
        free(nf);
        put(b, "\n");
        if (o->layout == TEXTOUT_PARAS) {
            for (size_t k = 0, in = 0; k < ls.n; k++, in++) {
                if (para_starts(&ls, k, in)) {
                    if (k) put(b, "\n\n");
                    in = 0;
                    if (o->times) {
                        put(b, "[");
                        put_clock(b, (double)(ls.ms[k] / 1000));
                        put(b, "] ");
                    }
                } else {
                    put(b, " ");
                }
                put(b, "%s", ls.text[k]);
            }
            if (ls.n) put(b, "\n");
        } else {
            for (size_t k = 0; k < ls.n; k++) {
                if (o->times) {
                    put(b, "[");
                    put_clock(b, (double)(ls.ms[k] / 1000));
                    put(b, "] ");
                }
                put(b, "%s\n", ls.text[k]);
            }
        }
        if (!ls.n) put(b, "(no text)\n");
        lines_free(&ls);
    }
}

/* Markdown: what would be read as markup is escaped (\* \_ \# ...), and an & only where it would
 * start an entity ("&amp;"). */
static void md_text(buf *b, const char *s)
{
    for (const char *p = s ? s : ""; *p; p++) {
        if (strchr("\\`*_[]<>#|~", *p)) {
            put(b, "\\%c", *p);
        } else if (*p == '&') {
            const char *q = p + 1;
            while ((*q >= 'a' && *q <= 'z') || (*q >= 'A' && *q <= 'Z') || (*q >= '0' && *q <= '9') || *q == '#') q++;
            put(b, q > p + 1 && *q == ';' ? "\\&" : "&");
        } else {
            put(b, "%c", *p);
        }
    }
}

/* The same at the start of a line (or of a list item): a dash, plus or equals sign there, or a
 * number with a dot or bracket, is not a list or an underline. */
static void md_line(buf *b, const char *s)
{
    s = s ? s : "";
    size_t d = strspn(s, "0123456789");
    if (*s == '-' || *s == '+' || *s == '=') {
        put(b, "\\%c", *s);
        s++;
    } else if (d && d <= 9 && (s[d] == '.' || s[d] == ')')) {
        put(b, "%.*s\\%c", (int)d, s, s[d]);
        s += d + 1;
    }
    md_text(b, s);
}

static void doc_md(buf *b, const textout_doc_opts *o, const char *title, const textout_doc_note *v, size_t n)
{
    if (has(title)) {
        put(b, "# ");
        md_text(b, title);
        put(b, "\n\n");
    }
    int first = 1;
    for (size_t i = 0; i < n && !b->oom; i++) {
        lines ls;
        if (lines_of(&v[i], &ls) != 0) b->oom = 1;
        if (b->oom || (!ls.n && !o->empty)) {
            lines_free(&ls);
            continue;
        }
        if (!first) put(b, "\n");
        first = 0;
        put(b, "## ");
        md_text(b, title_of(&v[i], o));
        put(b, "\n\n");
        char *meta = meta_of(&v[i], o->details, o->recorded);
        if (!meta) {
            b->oom = 1;
        } else if (*meta) {
            put(b, "*");
            md_text(b, meta);
            put(b, "*\n\n");
        }
        free(meta);
        if (o->tags && has(v[i].tags)) {
            put(b, "Tags: ");
            md_text(b, v[i].tags);
            put(b, "\n\n");
        }
        char *nf = o->notes ? notes_of(v[i].notes) : NULL;
        if (nf && *nf) {
            put(b, "Notes: ");
            for (char *l = nf, *e; l; l = e ? e + 1 : NULL) {
                e = strchr(l, '\n');
                if (e) *e = 0;
                if (l == nf) md_text(b, l);
                else md_line(b, l);
                if (e) put(b, "\\\n");                 /* a line break, the same paragraph */
            }
            put(b, "\n\n");
        }
        free(nf);
        if (o->layout == TEXTOUT_PARAS) {
            for (size_t k = 0, in = 0; k < ls.n; k++, in++) {
                if (para_starts(&ls, k, in)) {
                    if (k) put(b, "\n\n");
                    in = 0;
                    if (o->times) {
                        put(b, "`");
                        put_clock(b, (double)(ls.ms[k] / 1000));
                        put(b, "` ");
                        md_text(b, ls.text[k]);
                    } else {
                        md_line(b, ls.text[k]);
                    }
                } else {
                    put(b, " ");
                    md_text(b, ls.text[k]);
                }
            }
            if (ls.n) put(b, "\n");
        } else {
            for (size_t k = 0; k < ls.n; k++) {
                put(b, "- ");
                if (o->times) {
                    put(b, "`");
                    put_clock(b, (double)(ls.ms[k] / 1000));
                    put(b, "` ");
                    md_text(b, ls.text[k]);
                } else {
                    md_line(b, ls.text[k]);
                }
                put(b, "\n");
            }
        }
        if (!ls.n) put(b, "*(no text)*\n");
        lines_free(&ls);
    }
}

/* RTF: plain ASCII; \ { } escaped, every other character as \uN? (N the UTF-16 unit as a signed
 * 16-bit number, two of them past U+FFFF; '?' what a reader without Unicode shows). */
static void rtf_text(buf *b, const char *s)
{
    for (const unsigned char *p = (const unsigned char *)(s ? s : ""); *p;) {
        int len;
        uint32_t c = decode(p, &len);
        p += len;
        if (c == '\\' || c == '{' || c == '}') put(b, "\\%c", (int)c);
        else if (c == '\t') put(b, "\\tab ");
        else if (c == '\n') put(b, "\\line ");
        else if (c < 0x20 || c == 0x7F) continue;
        else if (c < 0x80) put(b, "%c", (int)c);
        else if (c < 0x10000) put(b, "\\u%d?", (int)(int16_t)(uint16_t)c);
        else {
            c -= 0x10000;
            put(b, "\\u%d?\\u%d?", (int)(int16_t)(uint16_t)(0xD800 | c >> 10), (int)(int16_t)(uint16_t)(0xDC00 | (c & 0x3FF)));
        }
    }
}

static void doc_rtf(buf *b, const textout_doc_opts *o, const char *title, const textout_doc_note *v, size_t n)
{
    put(b, "{\\rtf1\\ansi\\ansicpg1252\\deff0\\uc1\n"
           "{\\fonttbl{\\f0\\fswiss\\fcharset0 Arial;}}\n"
           "{\\colortbl;\\red110\\green110\\blue110;}\n"
           "\\viewkind4\\pard\\plain\\f0\\fs22\n");
    if (has(title)) {
        put(b, "{\\pard\\plain\\f0\\sa240\\b\\fs36 ");
        rtf_text(b, title);
        put(b, "\\par}\n");
    }
    for (size_t i = 0; i < n && !b->oom; i++) {
        lines ls;
        if (lines_of(&v[i], &ls) != 0) b->oom = 1;
        if (b->oom || (!ls.n && !o->empty)) {
            lines_free(&ls);
            continue;
        }
        put(b, "{\\pard\\plain\\f0\\keepn\\sb240\\sa60\\b\\fs28 ");
        rtf_text(b, title_of(&v[i], o));
        put(b, "\\par}\n");
        char *meta = meta_of(&v[i], o->details, o->recorded);
        if (!meta) {
            b->oom = 1;
        } else if (*meta) {
            put(b, "{\\pard\\plain\\f0\\keepn\\sa60\\cf1\\fs20 ");
            rtf_text(b, meta);
            put(b, "\\par}\n");
        }
        free(meta);
        if (o->tags && has(v[i].tags)) {
            put(b, "{\\pard\\plain\\f0\\keepn\\sa60\\fs20 Tags: ");
            rtf_text(b, v[i].tags);
            put(b, "\\par}\n");
        }
        char *nf = o->notes ? notes_of(v[i].notes) : NULL;
        if (nf && *nf) {
            put(b, "{\\pard\\plain\\f0\\keepn\\sa60\\fs20 Notes: ");
            rtf_text(b, nf);
            put(b, "\\par}\n");
        }
        free(nf);
        if (o->layout == TEXTOUT_PARAS) {
            for (size_t k = 0, in = 0; k < ls.n; k++, in++) {
                if (para_starts(&ls, k, in)) {
                    if (k) put(b, "\\par}\n");
                    in = 0;
                    put(b, "{\\pard\\plain\\f0\\sa120\\fs22");
                    if (o->times) {
                        put(b, "{\\cf1 [");
                        put_clock(b, (double)(ls.ms[k] / 1000));
                        put(b, "]}");
                    }
                    put(b, " ");
                } else {
                    put(b, " ");
                }
                rtf_text(b, ls.text[k]);
            }
            if (ls.n) put(b, "\\par}\n");
        } else {
            for (size_t k = 0; k < ls.n; k++) {
                if (o->times) {
                    put(b, "{\\pard\\plain\\f0\\fi-900\\li900\\tx900\\sa60\\fs22{\\cf1 [");
                    put_clock(b, (double)(ls.ms[k] / 1000));
                    put(b, "]}\\tab ");
                } else {
                    put(b, "{\\pard\\plain\\f0\\sa60\\fs22 ");
                }
                rtf_text(b, ls.text[k]);
                put(b, "\\par}\n");
            }
        }
        if (!ls.n) put(b, "{\\pard\\plain\\f0\\sa60\\i\\cf1\\fs22 (no text)\\par}\n");
        lines_free(&ls);
    }
    put(b, "}\n");
}

/* One SubRip timeline: each note at its place on its side, never back over a cue before it. */
static void doc_srt(buf *b, const textout_doc_note *v, size_t n)
{
    int64_t last = 0;
    size_t cue = 0;
    for (size_t i = 0; i < n && !b->oom; i++) {
        const textout_doc_note *nt = &v[i];
        int64_t at = nt->place_s > 0 && nt->place_s < 1e9 ? (int64_t)(nt->place_s * 1000 + 0.5) : 0;
        int64_t first = nt->n_segs && nt->segs[0].t0_ms > 0 ? nt->segs[0].t0_ms : 0;
        if (at + first < last) at = last - first;
        for (size_t k = 0; k < nt->n_segs; k++) {
            char *t = one_line(nt->segs[k].text);
            if (!t) {
                b->oom = 1;
                break;
            }
            if (*t) {
                int64_t t0, t1;
                span_of(nt->segs, nt->n_segs, k, &t0, &t1);
                char sa[32], sz[32];
                textout_stamp(sa, sizeof sa, at + t0, ',');
                textout_stamp(sz, sizeof sz, at + t1, ',');
                put(b, "%zu\n%s --> %s\n%s\n\n", ++cue, sa, sz, t);
                if (at + t1 > last) last = at + t1;
            }
            free(t);
        }
    }
}

/* The order "as on the tape": by tape, side and place on the side; notes alike stay as given. */
typedef struct {
    const textout_doc_note *p;
    size_t i;
} placed;

static int placed_cmp(const void *pa, const void *pb)
{
    const placed *a = pa, *b = pb;
    if (a->p->tape_rank != b->p->tape_rank) return a->p->tape_rank < b->p->tape_rank ? -1 : 1;
    if (a->p->side != b->p->side) return a->p->side < b->p->side ? -1 : 1;
    if (a->p->place_s != b->p->place_s) return a->p->place_s < b->p->place_s ? -1 : 1;
    return a->i < b->i ? -1 : a->i > b->i;
}

char *textout_doc_with(const textout_doc_opts *o, const char *title, const textout_doc_note *v, size_t n)
{
    if (!o || o->format < 0 || o->format >= TEXTOUT_DOC_COUNT || (n && !v)) return NULL;
    /* by tape: a shallow copy in that order */
    textout_doc_note *sv = NULL;
    if (n > 1 && (o->order == TEXTOUT_TAPE_ORDER || o->format == TEXTOUT_DOC_SRT)) {
        placed *pv = malloc(n * sizeof *pv);
        sv = malloc(n * sizeof *sv);
        if (!pv || !sv) {
            free(pv);
            free(sv);
            return NULL;
        }
        for (size_t i = 0; i < n; i++) pv[i] = (placed){ &v[i], i };
        qsort(pv, n, sizeof *pv, placed_cmp);
        for (size_t i = 0; i < n; i++) sv[i] = *pv[i].p;
        free(pv);
        v = sv;
    }
    buf b = { 0 };
    put(&b, "%s", "");                  /* nothing: still a string */
    switch (o->format) {
    case TEXTOUT_DOC_TXT: doc_txt(&b, o, title, v, n); break;
    case TEXTOUT_DOC_MD: doc_md(&b, o, title, v, n); break;
    case TEXTOUT_DOC_RTF: doc_rtf(&b, o, title, v, n); break;
    default: doc_srt(&b, v, n); break;
    }
    free(sv);
    return done(&b);
}

char *textout_doc(int format, const char *title, const textout_doc_note *v, size_t n)
{
    textout_doc_opts o;
    textout_doc_opts_default(&o, format);
    return textout_doc_with(&o, title, v, n);
}

int textout_doc_name(const char *pattern, const textout_fields *f, char *out, size_t cap)
{
    int rc = 0;
    if (!pattern || !*pattern) {
        pattern = TEXTOUT_PATTERN_DEFAULT;
        rc = -1;
    }
    /* the pattern without {n} and {side} */
    buf b = { 0 };
    put(&b, "%s", "");
    for (const char *p = pattern; *p;) {
        if (!strncmp(p, "{n}", 3)) p += 3;
        else if (!strncmp(p, "{side}", 6)) p += 6;
        else put(&b, "%c", *p++);
    }
    char *pat = done(&b);
    if (!pat) {
        textout_safe_name(f->title, out, cap);
        return rc;
    }
    /* nothing but those: the title */
    textout_name(pat[strspn(pat, " -_.,")] ? pat : "{title}", f, out, cap);
    free(pat);
    /* what stood beside them in the middle: spaces once, a dash between them once ("a -  - b") */
    size_t w = 0;
    for (size_t r = 0; out[r]; r++)
        if (!(out[r] == ' ' && w && out[w - 1] == ' ')) out[w++] = out[r];
    out[w] = 0;
    for (char *d; (d = strstr(out, " - - ")) != NULL;) memmove(d, d + 2, strlen(d + 2) + 1);
    /* nothing filled: "untitled" stands for nothing, the title then */
    if (!strcmp(out, "untitled")) out[0] = 0;
    /* what stood beside them, at either end */
    size_t o = strlen(out), lead = 0;
    while (o && strchr(" -_.,", out[o - 1])) out[--o] = 0;
    while (out[lead] && strchr(" -_.,", out[lead])) lead++;
    if (lead) memmove(out, out + lead, o - lead + 1);
    if (!out[0]) textout_safe_name(f->title, out, cap);
    return rc;
}

/* ---- proposed titles ---- */

/* A word of the text: bytes [a, b). */
typedef struct {
    const char *a, *b;
} span;

/* The next word at or after *p (runs between spaces); 0 at the end. */
static int next_word(const char **p, span *w)
{
    const unsigned char *s = (const unsigned char *)*p;
    for (;;) {
        if (!*s) return 0;
        int len;
        uint32_t c = decode(s, &len);
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == 0xA0 || c == 0x2009 || c == 0x202F) s += len;
        else break;
    }
    w->a = (const char *)s;
    while (*s) {
        int len;
        uint32_t c = decode(s, &len);
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == 0xA0 || c == 0x2009 || c == 0x202F) break;
        s += len;
    }
    w->b = (const char *)s;
    *p = (const char *)s;
    return 1;
}

/* The word's letters (digits too) small, into out (cap bytes), without what is not a letter
 * (dashes inside, punctuation at its ends); with squeeze, a letter said longer ("ummm", "э-э-э")
 * once. Returns how many letters the word had (before squeezing). */
static int letters(span w, char *out, size_t cap, int squeeze)
{
    size_t o = 0;
    uint32_t prev = 0;
    int n = 0;
    for (const unsigned char *s = (const unsigned char *)w.a; s < (const unsigned char *)w.b;) {
        int len;
        uint32_t c = decode(s, &len);
        s += len;
        if (!wordy(c) || c == '\'') continue;
        c = lower(c);
        n++;
        if (squeeze && c == prev) continue;
        prev = c;
        char e[4];
        int k = encode(c, e);
        if (o + (size_t)k + 1 > cap) break;
        memcpy(out + o, e, (size_t)k);
        o += (size_t)k;
    }
    out[o] = 0;
    return n;
}

static int in_list(const char *w, const char *const *list)
{
    for (; *list; list++)
        if (!strcmp(w, *list)) return 1;
    return 0;
}

/* Whether the word ends in punctuation (a comma, a dash, dots...). */
static int ends_marked(span w)
{
    const unsigned char *e = (const unsigned char *)w.b;
    if (e == (const unsigned char *)w.a) return 0;
    const unsigned char *s = e - 1;
    while (s > (const unsigned char *)w.a && (*s & 0xC0) == 0x80) s--;
    int len;
    return !wordy(decode(s, &len));
}

/* A sound that is not a word, said at the start: "um", "э-э" always; "well", "ну" and the like
 * when a comma (or other mark) follows them; "ну" always. */
static int filler(span w)
{
    static const char *const always[] = {
        "um", "uhm", "uh", "er", "erm", "ehm", "ah", "eh", "hm", "m", "mhm", "mm",
        "\xD1\x8D",                                     /* э */
        "\xD1\x8D\xD0\xBC",                             /* эм */
        "\xD0\xBC",                                     /* м */
        "\xD1\x85\xD0\xBC",                             /* хм */
        "\xD0\xBD\xD1\x83",                             /* ну */
        NULL,
    };
    static const char *const marked[] = {
        "well", "so", "okay", "ok", "right", "like", "oh", "yeah", "alright", "anyway", "now",
        "\xD1\x82\xD0\xB0\xD0\xBA",                                     /* так */
        "\xD0\xB2\xD0\xBE\xD1\x82",                                     /* вот */
        "\xD0\xB7\xD0\xBD\xD0\xB0\xD1\x87\xD0\xB8\xD1\x82",             /* значит */
        "\xD0\xBA\xD0\xBE\xD1\x80\xD0\xBE\xD1\x87\xD0\xB5",             /* короче */
        "\xD1\x81\xD0\xBB\xD1\x83\xD1\x88\xD0\xB0\xD0\xB9",             /* слушай */
        "\xD0\xBB\xD0\xB0\xD0\xB4\xD0\xBD\xD0\xBE",                     /* ладно */
        "\xD0\xB0\xD0\xB3\xD0\xB0",                                     /* ага */
        "\xD0\xBE\xD0\xB9",                                             /* ой */
        "\xD1\x82\xD0\xB8\xD0\xBF\xD0\xB0",                             /* типа */
        "\xD0\xB8\xD1\x82\xD0\xB0\xD0\xBA",                             /* итак */
        "\xD0\xB0",                                                     /* а */
        NULL,
    };
    char sq[64], plain[64];
    int n = letters(w, sq, sizeof sq, 1);
    letters(w, plain, sizeof plain, 0);
    if (!n) return 1;                   /* a dash, dots: nothing said */
    if (in_list(sq, always)) return 1;
    /* "а-а", "ааа": a sound; "а" alone is a word ("А потом...") unless marked */
    if ((!strcmp(sq, "\xD0\xB0") || !strcmp(sq, "a")) && n > 1) return 1;     /* and "a-a-a" */
    return ends_marked(w) && in_list(plain, marked);
}

/* A short word not to end a cut title on. */
static int weak(span w)
{
    static const char *const list[] = {
        "a", "an", "the", "and", "or", "but", "of", "to", "in", "on", "at", "for", "with", "from", "by", "is",
        "that", "so", "as", "if", "about", "into", "than", "my", "your", "our", "his", "her", "their", "its", "are",
        "was", "were", "be",
        "\xD0\xB8", "\xD0\xB0", "\xD0\xBD\xD0\xBE", "\xD0\xB2", "\xD0\xB2\xD0\xBE", "\xD0\xBD\xD0\xB0",
        "\xD1\x81", "\xD1\x81\xD0\xBE", "\xD0\xBA", "\xD0\xBF\xD0\xBE", "\xD0\xBE", "\xD0\xBE\xD0\xB1",
        "\xD0\xBE\xD1\x82", "\xD0\xB4\xD0\xBE", "\xD0\xB7\xD0\xB0", "\xD0\xB8\xD0\xB7", "\xD1\x83",
        "\xD1\x87\xD1\x82\xD0\xBE", "\xD0\xBA\xD0\xB0\xD0\xBA", "\xD0\xBD\xD0\xB5", "\xD0\xB6\xD0\xB5",
        "\xD0\xBB\xD0\xB8", "\xD0\xB1\xD1\x8B", "\xD0\xBF\xD1\x80\xD0\xBE", "\xD0\xBF\xD1\x80\xD0\xB8",
        "\xD0\xB4\xD0\xBB\xD1\x8F", "\xD0\xBF\xD0\xBE\xD0\xB4", "\xD0\xBD\xD0\xB0\xD0\xB4",
        "\xD0\xB1\xD0\xB5\xD0\xB7", "\xD0\xB8\xD0\xBB\xD0\xB8", "\xD1\x87\xD1\x82\xD0\xBE\xD0\xB1\xD1\x8B",
        /* и а но в во на с со к по о об от до за из у что как не же ли бы про при для под над без или чтобы */
        NULL,
    };
    if (ends_marked(w)) return 0;       /* "and," ends a clause: keep the mark's word as said */
    char t[64];
    letters(w, t, sizeof t, 0);
    return in_list(t, list);
}

/* The last character of a word that ends a sentence there: '.', '!', '?', '…' (after closing
 * quotes and brackets). */
static int ends_sentence(span w)
{
    const unsigned char *s = (const unsigned char *)w.b;
    while (s > (const unsigned char *)w.a) {
        const unsigned char *c = s - 1;
        while (c > (const unsigned char *)w.a && (*c & 0xC0) == 0x80) c--;
        int len;
        uint32_t u = decode(c, &len);
        if (u == '"' || u == '\'' || u == ')' || u == ']' || u == 0xBB || u == 0x201D || u == 0x2019) {
            s = c;
            continue;
        }
        return u == '.' || u == '!' || u == '?' || u == 0x2026;
    }
    return 0;
}

/* Whether the word opens a [bracketed] or (bracketed) or *starred* mark, and the character that closes it. */
static char opens_mark(span w)
{
    return *w.a == '[' ? ']' : *w.a == '(' ? ')' : *w.a == '*' ? '*' : 0;
}

static int closes_mark(span w, char close)
{
    const char *p = w.b;
    while (p > w.a && strchr(".,;:!?", p[-1])) p--;
    return p > w.a && p[-1] == close && (close != '*' || p - 1 > w.a);
}

static int propose(const char *text, char *out, size_t cap)
{
    const char *p = text;
    span w;
    /* what it starts with that is not words */
    int have = 0;
    while ((have = next_word(&p, &w))) {
        char close = opens_mark(w);
        if (close) {
            /* a mark of a few words ("[music]", "(laughs)"); one not closed soon is the text */
            const char *q = p;
            span x = w;
            int words = 1;
            while (!closes_mark(x, close) && words < 5 && next_word(&q, &x)) words++;
            if (closes_mark(x, close)) {
                p = q;
                continue;
            }
            continue;                   /* not closed: the word that opens it goes ("[music", "*") */
        }
        if (!filler(w)) break;
    }
    if (!have) return 0;
    /* the words: to the end of the first sentence (of three words or more), at most so many */
    span words[TEXTOUT_PROPOSE_WORDS];
    int k = 0, cut = 0, used = 0;
    for (;;) {
        span x = w;
        int wl = used + (k ? 1 : 0);
        for (const unsigned char *s = (const unsigned char *)x.a; s < (const unsigned char *)x.b; wl++) {
            int len;
            decode(s, &len);
            s += len;
        }
        if (wl > TEXTOUT_PROPOSE_CHARS && k) {
            cut = 1;
            break;
        }
        words[k++] = x;
        used = wl;
        if (wl > TEXTOUT_PROPOSE_CHARS) {   /* one long word: cut inside it */
            cut = 2;
            break;
        }
        if (ends_sentence(x) && k >= 3) break;
        if (!next_word(&p, &w)) break;
        if (k == TEXTOUT_PROPOSE_WORDS) {
            cut = 1;
            break;
        }
    }
    /* not ending on "the" or "и" */
    while (cut == 1 && k > 1 && weak(words[k - 1])) k--;
    /* the words as one line */
    buf b = { 0 };
    for (int i = 0; i < k; i++) put(&b, "%s%.*s", i ? " " : "", (int)(words[i].b - words[i].a), words[i].a);
    char *t = done(&b);
    if (!t) return 0;
    if (cut == 2) {                     /* that long word cut at so many characters */
        size_t at = 0;
        for (int c = 0; t[at] && c < TEXTOUT_PROPOSE_CHARS - 1; c++) {
            int len;
            decode((const unsigned char *)t + at, &len);
            at += (size_t)len;
        }
        t[at] = 0;
    }
    /* no dots, commas or dashes at the start; at the end none either, but for ? and ! where the
     * sentence ends there */
    size_t lead = 0;
    while (t[lead]) {
        int len;
        uint32_t c = decode((const unsigned char *)t + lead, &len);
        if (c == '.' || c == ',' || c == ';' || c == ':' || c == '-' || c == 0x2013 || c == 0x2014 || c == 0x2026 ||
            c == ' ')
            lead += (size_t)len;
        else break;
    }
    size_t n = strlen(t);
    memmove(t, t + lead, n - lead + 1);
    n -= lead;
    while (n) {
        size_t c0 = n - 1;
        while (c0 > 0 && ((unsigned char)t[c0] & 0xC0) == 0x80) c0--;
        int len;
        uint32_t c = decode((const unsigned char *)t + c0, &len);
        int strip = c == '.' || c == ',' || c == ';' || c == ':' || c == '-' || c == 0x2013 || c == 0x2014 ||
                    c == 0x2026 || c == ' ' || (cut && (c == '!' || c == '?'));
        if (!strip) break;
        n = c0;
        t[n] = 0;
    }
    if (!n) {
        free(t);
        return 0;
    }
    /* the first letter a capital */
    buf o = { 0 };
    int up = 1;
    for (const unsigned char *s = (const unsigned char *)t; *s;) {
        int len;
        uint32_t c = decode(s, &len);
        if (up && wordy(c)) {
            char e[4];
            put(&o, "%.*s", encode(upper(c), e), e);
            up = 0;
        } else {
            put(&o, "%.*s", len, (const char *)s);
        }
        s += len;
    }
    free(t);
    char *r = done(&o);
    if (!r) return 0;
    /* into out, never inside a character; cut for room, it ends in "…" too (where a character and
     * the "…" fit) */
    size_t rn = strlen(r), room = cap - 1, el = 0;
    if (cut || rn > room) el = 3;
    if (rn + el > room) {
        if (room < el + 1) el = 0;
        rn = room - el;
        while (rn > 0 && ((unsigned char)r[rn] & 0xC0) == 0x80) rn--;
        size_t sp = rn;                 /* at a word, where there is one before */
        while (sp > 0 && r[sp] != ' ') sp--;
        if (sp > 0) rn = sp;
        while (rn > 0 && r[rn - 1] == ' ') rn--;
    }
    memcpy(out, r, rn);
    memcpy(out + rn, "\xE2\x80\xA6", el);
    out[rn + el] = 0;
    free(r);
    return rn > 0;
}

int textout_propose_title(const char *text, char *out, size_t cap)
{
    if (!out || !cap) return 0;
    out[0] = 0;
    if (!text) return 0;
    /* the text without control characters (line breaks and tabs as spaces) and without bytes that
     * are no UTF-8: a title is always clean text */
    buf c = { 0 };
    put(&c, "%s", "");
    for (const unsigned char *q = (const unsigned char *)text; *q;) {
        int len;
        uint32_t u = decode(q, &len);
        if (u == '\t' || u == '\n' || u == '\r') put(&c, " ");
        else if (!(u == 0xFFFD && len == 1) && u >= 0x20 && u != 0x7F && !(u >= 0x80 && u < 0xA0))
            put(&c, "%.*s", len, (const char *)q);
        q += len;
    }
    char *clean = done(&c);
    if (!clean) return 0;
    int r = propose(clean, out, cap);
    free(clean);
    if (!r) out[0] = 0;
    return r;
}
