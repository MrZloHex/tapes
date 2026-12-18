/* Review: see review_screen.h. Layout after docs/mockup/v2 (demo-*.dc.html).
 *
 * The side is read once on the worker (speech levels for the split, waveform
 * peaks, mains hum); it is never held in memory. Splitting again only needs the
 * levels. Cleaned previews are WAV files next to the original (played by the
 * player, reused by Save); the hiss before/after is measured on the worker too.
 * Save can store the original (always a WAV while it waits) as FLAC, MP3 or
 * Opus instead, or put an MP3 or Opus copy beside it (Format; store.h). */
#include "review_screen.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common.h"
#include "dsp.h"
#include "library_screen.h"
#include "record_screen.h"
#include "split.h"
#include "store.h"
#include "textfield.h"
#include "utf8.h"
#include "wav.h"

#define FINE 8192                       /* waveform columns kept for the whole side */
#define RV_TAG (-7)                     /* player tag of Review audio */
#define ROW 26

enum { RV_NONE, RV_LOADING, RV_READY, RV_FAILED };
enum { CF_NONE, CF_RESPLIT, CF_DISCARD };

typedef struct {
    int id;
    int64_t a, b;
    clean_settings cs;
    char path[1100];
    float after_db;
    int state;                          /* 1 computing, 2 ready, -1 failed */
    int moving;                         /* Save is renaming it into a note file */
} rv_prev;

typedef struct review review;

struct review {
    int state;
    int pending_gen;
    lib_pending p;
    int has_p;
    char tape_name[256];
    char orig[1100];                    /* absolute path of the original */
    char stem[700];                     /* relative path of the side without the suffix */
    char err[1300];
    int load_gen;
    int sr, bits;                       /* the original's rate and depth (wav.h) */
    int64_t n;
    double *lv;                         /* speech levels per 20 ms (split) */
    int64_t nlv;
    float *fine;                        /* FINE peak columns */
    int nfine;
    int hum;

    rv_note *notes;
    int n_notes, cap_notes, sel, top, rows;
    int64_t playhead;                   /* frame of the line, -1 = none */
    int edited;                         /* cut or joined by hand since the split */
    split_params sp, sp_ask;
    int split_gen, split_done_gen;      /* the newest split asked for / applied */
    clean_settings cs;

    int confirm, renaming;
    Uint64 confirm_until;               /* Discard asks until then */
    textfield title;
    char msg[300];
    int msg_k;
    Uint64 msg_until;

    int cleaned;                        /* Cleaned is chosen */
    int playing;                        /* note in the player, -1 = none */
    int play_wait;                      /* start the note once its preview is ready */
    double play_frac;
    rv_prev *prev;
    int n_prev, cap_prev, prev_seq;
    SDL_AtomicInt want_prev;            /* newest preview request; older queued ones are skipped */

    int saving, save_total;
    SDL_AtomicInt save_done;
    int visible;
    /* layout of the last frame */
    float r_lang[4], r_quality[4], r_format[4];
    float wave_x, wave_w;
};

static review *self(app *a) { return a->n_screens > TAB_REVIEW ? a->state[TAB_REVIEW] : NULL; }

static char *dupstr(const char *s)
{
    size_t n = strlen(s) + 1;
    char *p = malloc(n);
    if (p) memcpy(p, s, n);
    return p;
}

static void say(app *a, review *s, int k, Uint32 ms, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s->msg, sizeof s->msg, fmt, ap);
    va_end(ap);
    s->msg_k = k;
    s->msg_until = SDL_GetTicks() + ms;
    app_wake_in(a, ms + 1);
}

static double secs(const review *s, int64_t frames) { return s->sr > 0 ? (double)frames / s->sr : 0; }

static int clean_enabled(const clean_settings *c) { return c->hiss_on || c->hum_on || c->level_on || c->speed_on; }

/* Same cleaning result (fields of disabled steps do not matter). */
static int cs_same(const clean_settings *x, const clean_settings *y)
{
    if (x->hiss_on != y->hiss_on || x->hum_on != y->hum_on || x->level_on != y->level_on || x->speed_on != y->speed_on)
        return 0;
    if (x->hiss_on && x->hiss_strength != y->hiss_strength) return 0;
    if (x->hum_on && x->hum_f0 != y->hum_f0) return 0;
    if (x->speed_on && (x->speed_coarse != y->speed_coarse || fabs(x->speed_fine_pct - y->speed_fine_pct) > 1e-9))
        return 0;
    return 1;
}

static int kept(const review *s, double *seconds)
{
    int k = 0;
    double t = 0;
    for (int i = 0; i < s->n_notes; i++)
        if (s->notes[i].keep) { k++; t += secs(s, s->notes[i].b - s->notes[i].a); }
    if (seconds) *seconds = t;
    return k;
}

static void note_title(const review *s, int i, char *out, size_t cap)
{
    if (s->notes[i].title && *s->notes[i].title) snprintf(out, cap, "%s", s->notes[i].title);
    else snprintf(out, cap, "Untitled note %d", i + 1);
}

static int note_at(const review *s, int64_t f)
{
    for (int i = 0; i < s->n_notes; i++)
        if (f >= s->notes[i].a && f < s->notes[i].b) return i;
    return -1;
}

/* ---- notes ---- */

static void free_notes(review *s)
{
    for (int i = 0; i < s->n_notes; i++) free(s->notes[i].title);
    s->n_notes = 0;
}

static int insert_note(review *s, int at, int64_t a, int64_t b, char *title, int keep)
{
    if (s->n_notes == s->cap_notes) {
        int nc = s->cap_notes ? s->cap_notes * 2 : 16;
        rv_note *nv = realloc(s->notes, (size_t)nc * sizeof *nv);
        if (!nv) return -1;
        s->notes = nv;
        s->cap_notes = nc;
    }
    memmove(&s->notes[at + 1], &s->notes[at], (size_t)(s->n_notes - at) * sizeof *s->notes);
    s->notes[at] = (rv_note){ a, b, title, keep, 0, 0 };
    s->n_notes++;
    return 0;
}

static void remove_note(review *s, int at)
{
    free(s->notes[at].title);
    memmove(&s->notes[at], &s->notes[at + 1], (size_t)(s->n_notes - at - 1) * sizeof *s->notes);
    s->n_notes--;
}

/* ---- previews ---- */

static void drop_preview(review *s, int i)
{
    if (s->prev[i].state == 2) SDL_RemovePath(s->prev[i].path);
    s->prev[i] = s->prev[--s->n_prev];
}

/* Removes previews that no longer match the settings or any note (keep_all: none). */
static void prune_previews(review *s, int keep_all)
{
    for (int i = s->n_prev - 1; i >= 0; i--) {
        rv_prev *p = &s->prev[i];
        int live = keep_all && cs_same(&p->cs, &s->cs);
        if (live) {
            live = 0;
            for (int k = 0; k < s->n_notes; k++)
                if (s->notes[k].a == p->a && s->notes[k].b == p->b) live = 1;
        }
        if (!live) drop_preview(s, i);          /* in-flight ones: done() finds no entry and deletes */
    }
}

/* After a failed save: previews that were not moved are usable again, the
 * others are gone (moved, then removed with the rest of the save). */
static void unmark_moving(review *s)
{
    for (int i = s->n_prev - 1; i >= 0; i--) {
        if (!s->prev[i].moving) continue;
        s->prev[i].moving = 0;
        if (!SDL_GetPathInfo(s->prev[i].path, NULL)) {
            s->prev[i].state = 0;
            drop_preview(s, i);
        }
    }
}

static rv_prev *find_preview(review *s, int64_t a, int64_t b)
{
    for (int i = 0; i < s->n_prev; i++)
        if (s->prev[i].a == a && s->prev[i].b == b && cs_same(&s->prev[i].cs, &s->cs)) return &s->prev[i];
    return NULL;
}

typedef struct {
    int id;
    SDL_AtomicInt *want;
    char src[1100], dst[1100];
    int64_t a, b;
    clean_settings cs;
    int rc, skipped;
    float after_db;
} prev_job;

static void prev_run(void *d)
{
    prev_job *j = d;
    if (SDL_GetAtomicInt(j->want) != j->id) { j->skipped = 1; return; }   /* superseded */
    float *x, *y = NULL;
    int64_t n, ny;
    int sr;
    j->rc = wav_read_range(j->src, j->a, j->b, &x, &n, &sr);
    if (j->rc != TC_OK) return;
    j->rc = clean_apply(x, n, sr, &j->cs, &y, &ny);
    free(x);
    if (j->rc == TC_OK) j->rc = wav_write(j->dst, y, ny, sr);
    if (j->rc == TC_OK) j->after_db = dsp_noise_floor_db(y, ny, sr);
    else SDL_RemovePath(j->dst);
    free(y);
}

static void start_play(app *a, review *s, int i, double frac);
static void want_preview(app *a, review *s, int i);

static void prev_done(void *ctx, void *d)
{
    app *a = ctx;
    prev_job *j = d;
    review *s = a ? self(a) : NULL;
    int idx = -1;
    for (int i = 0; s && i < s->n_prev; i++)
        if (s->prev[i].id == j->id) idx = i;
    if (idx < 0) {                          /* no longer wanted */
        if (!j->skipped && j->rc == TC_OK) SDL_RemovePath(j->dst);
        free(j);
        return;
    }
    if (j->skipped || j->rc != TC_OK) {
        drop_preview(s, idx);
        if (j->skipped) {
            want_preview(a, s, s->sel);     /* the selected note may still need one */
        } else {
            say(a, s, K_RED, 8000, "cannot clean the note: %s", tc_strerror(j->rc));
            s->play_wait = 0;
        }
        free(j);
        return;
    }
    s->prev[idx].state = 2;
    s->prev[idx].after_db = j->after_db;
    if (s->play_wait && s->sel >= 0 && s->sel < s->n_notes && s->notes[s->sel].a == j->a &&
        s->notes[s->sel].b == j->b) {
        s->play_wait = 0;
        start_play(a, s, s->sel, s->play_frac);
    }
    free(j);
}

/* Makes sure the selected note's preview exists or is on its way. */
static void want_preview(app *a, review *s, int i)
{
    if (i < 0 || i >= s->n_notes || !clean_enabled(&s->cs) || s->state != RV_READY) return;
    rv_note *n = &s->notes[i];
    rv_prev *p = find_preview(s, n->a, n->b);
    if (p && p->state != -1) {
        if (p->state == 1) SDL_SetAtomicInt(&s->want_prev, p->id);
        return;
    }
    if (s->n_prev == s->cap_prev) {
        int nc = s->cap_prev ? s->cap_prev * 2 : 16;
        rv_prev *nv = realloc(s->prev, (size_t)nc * sizeof *nv);
        if (!nv) return;
        s->prev = nv;
        s->cap_prev = nc;
    }
    prev_job *j = calloc(1, sizeof *j);
    if (!j) return;
    p = &s->prev[s->n_prev++];
    memset(p, 0, sizeof *p);
    p->id = ++s->prev_seq;
    p->a = n->a;
    p->b = n->b;
    p->cs = s->cs;
    p->state = 1;
    char rel[800];
    snprintf(rel, sizeof rel, "%s-preview-%d.wav", s->stem, p->id);
    app_path(a, rel, p->path, sizeof p->path);
    j->id = p->id;
    j->want = &s->want_prev;
    snprintf(j->src, sizeof j->src, "%s", s->orig);
    snprintf(j->dst, sizeof j->dst, "%s", p->path);
    j->a = n->a;
    j->b = n->b;
    j->cs = s->cs;
    SDL_SetAtomicInt(&s->want_prev, p->id);
    jobs_submit(a->jobs, prev_run, prev_done, j);
}

/* ---- hiss before cleaning ---- */

typedef struct { char src[1100]; int64_t a, b; float db; int rc; } measure_job;

static void measure_run(void *d)
{
    measure_job *j = d;
    float *x;
    int64_t n;
    int sr;
    j->rc = wav_read_range(j->src, j->a, j->b, &x, &n, &sr);
    if (j->rc == TC_OK) j->db = dsp_noise_floor_db(x, n, sr);
    if (j->rc == TC_OK) free(x);
}

static void measure_done(void *ctx, void *d)
{
    app *a = ctx;
    measure_job *j = d;
    review *s = a ? self(a) : NULL;
    for (int i = 0; s && i < s->n_notes; i++)
        if (s->notes[i].a == j->a && s->notes[i].b == j->b && s->notes[i].before_state == 1) {
            s->notes[i].before_state = j->rc == TC_OK ? 2 : 0;
            s->notes[i].before_db = j->db;
        }
    free(j);
}

/* Measures and previews what the selected note needs. */
static void selected_changed(app *a, review *s)
{
    if (s->state != RV_READY || s->sel < 0 || s->sel >= s->n_notes) return;
    rv_note *n = &s->notes[s->sel];
    if (n->before_state == 0) {
        measure_job *j = calloc(1, sizeof *j);
        if (j) {
            n->before_state = 1;
            snprintf(j->src, sizeof j->src, "%s", s->orig);
            j->a = n->a;
            j->b = n->b;
            jobs_submit(a->jobs, measure_run, measure_done, j);
        }
    }
    want_preview(a, s, s->sel);
}

static void select_note(app *a, review *s, int i)
{
    if (!s->n_notes) { s->sel = 0; return; }
    if (i < 0) i = 0;
    if (i >= s->n_notes) i = s->n_notes - 1;
    s->sel = i;
    int rows = s->rows > 0 ? s->rows : 1;
    if (s->sel < s->top) s->top = s->sel;
    if (s->sel >= s->top + rows) s->top = s->sel - rows + 1;
    selected_changed(a, s);
}

/* ---- playback ---- */

static int owns_player(app *a) { return !a->has_now && player_tag(a->pl) == RV_TAG && player_state(a->pl) != PL_IDLE; }

static void stop_play(app *a, review *s)
{
    if (owns_player(a)) player_stop(a->pl);
    s->playing = -1;
    s->play_wait = 0;
}

static void start_play(app *a, review *s, int i, double frac)
{
    if (i < 0 || i >= s->n_notes || s->saving) return;
    rv_note *n = &s->notes[i];
    player_src src;
    memset(&src, 0, sizeof src);
    src.tag = RV_TAG;
    src.start_frac = frac < 0 ? 0 : frac >= 1 ? 0 : frac;
    if (s->cleaned && clean_enabled(&s->cs)) {
        rv_prev *p = find_preview(s, n->a, n->b);
        if (!p || p->state != 2) {
            s->play_wait = 1;
            s->play_frac = src.start_frac;
            s->playing = i;
            want_preview(a, s, i);
            return;
        }
        src.path = p->path;
        src.a = 0;
        src.b = -1;
    } else {
        src.path = s->orig;
        src.a = n->a;
        src.b = n->b;
    }
    s->play_wait = 0;
    s->playing = i;
    app_play_src(a, &src);
}

/* Enter: the selected note from its start, or from the playhead inside it. */
static void play_selected(app *a, review *s)
{
    if (s->state != RV_READY || !s->n_notes) return;
    rv_note *n = &s->notes[s->sel];
    double frac = 0;
    if (s->playhead >= n->a && s->playhead < n->b) frac = (double)(s->playhead - n->a) / (double)(n->b - n->a);
    start_play(a, s, s->sel, frac);
}

static void toggle_pause(app *a, review *s)
{
    if (!owns_player(a)) { play_selected(a, s); return; }
    pl_state st = player_state(a->pl);
    if (st == PL_PLAYING) player_pause(a->pl, 1);
    else if (st == PL_PAUSED || st == PL_ENDED) player_pause(a->pl, 0);
}

/* The playhead follows the player. */
static void follow_player(app *a, review *s)
{
    if (s->playing < 0 || s->playing >= s->n_notes || !owns_player(a)) return;
    double len = player_len(a->pl);
    if (len <= 0) return;
    double f = player_state(a->pl) == PL_ENDED ? 1 : player_pos(a->pl) / len;
    rv_note *n = &s->notes[s->playing];
    s->playhead = n->a + (int64_t)(f * (double)(n->b - n->a));
    if (s->playhead >= n->b) s->playhead = n->b - 1;
}

static void set_cleaned(app *a, review *s, int on)
{
    if (s->cleaned == on) return;
    s->cleaned = on;
    if (owns_player(a) && s->playing >= 0 && s->playing < s->n_notes) {
        pl_state st = player_state(a->pl);
        double len = player_len(a->pl), f = len > 0 ? player_pos(a->pl) / len : 0;
        if (st == PL_PLAYING || st == PL_LOADING) start_play(a, s, s->playing, f);
        else stop_play(a, s);
    }
    if (on) want_preview(a, s, s->sel);
}

/* ---- starting values ---- */

/* The split a new side starts with. */
static void start_split(app *a, split_params *p)
{
    const split_start *st = &a->set.split;
    split_params_default(p);
    p->pause_longer_than_s = st->pause_s;
    p->quieter_than_db = -st->quiet_db;
    p->trim_ends = st->trim;
    p->no_split = st->one_note;
}

/* The cleaning this side starts with (the hum as detected unless a frequency
 * was kept). */
static void start_clean(app *a, const review *s, clean_settings *c)
{
    const clean_start *st = &a->set.clean;
    clean_settings_default(c);
    c->hiss_on = st->hiss;
    c->hiss_strength = st->strength;
    c->level_on = st->even;
    if (st->hum_hz) {
        c->hum_on = st->hum;
        c->hum_f0 = st->hum_hz;
    } else {
        c->hum_on = st->hum && s->hum != 0;
        c->hum_f0 = s->hum ? s->hum : 50;
    }
}

static int split_is_start(app *a, const review *s)
{
    split_params p;
    start_split(a, &p);
    return fabs(p.pause_longer_than_s - s->sp.pause_longer_than_s) < 1e-6 &&
           fabs(p.quieter_than_db - s->sp.quieter_than_db) < 1e-6 && p.trim_ends == s->sp.trim_ends &&
           p.no_split == s->sp.no_split;
}

static int clean_is_start(app *a, const review *s)
{
    clean_settings c;
    start_clean(a, s, &c);
    return c.hiss_on == s->cs.hiss_on && c.hiss_strength == s->cs.hiss_strength && c.hum_on == s->cs.hum_on &&
           (!c.hum_on || c.hum_f0 == s->cs.hum_f0) && c.level_on == s->cs.level_on;
}

static void keep_split(app *a, review *s)
{
    split_start *st = &a->set.split;
    st->pause_s = s->sp.pause_longer_than_s;
    st->quiet_db = -s->sp.quieter_than_db;
    st->trim = s->sp.trim_ends;
    st->one_note = s->sp.no_split;
    app_save_settings(a);
}

static void keep_clean(app *a, review *s)
{
    clean_start *st = &a->set.clean;
    st->hiss = s->cs.hiss_on;
    st->strength = s->cs.hiss_strength;
    st->hum = s->cs.hum_on;
    st->hum_hz = s->cs.hum_f0;
    st->even = s->cs.level_on;
    app_save_settings(a);
}

/* ---- loading and splitting ---- */

typedef struct {
    char path[1100];
    int gen, rc, sr, bits, hum;
    int64_t n, nlv, nnotes;
    double *lv;
    float *fine;
    int nfine;
    split_params sp;
    split_note *notes;
} load_job;

static void load_run(void *d)
{
    load_job *j = d;
    wav_reader *r;
    wav_info info;
    j->rc = wav_reader_open(j->path, &r, &info);
    if (j->rc != TC_OK) return;
    j->sr = info.sample_rate;
    j->bits = info.bits;
    j->n = info.frames;
    if (j->n <= 0 || j->sr < 8000) {
        j->rc = TC_E_FORMAT;
        wav_reader_close(r);
        return;
    }
    split_levels *lv = split_levels_begin(j->sr);
    j->nfine = (int)(j->n < FINE ? j->n : FINE);
    j->fine = calloc((size_t)(j->nfine > 0 ? j->nfine : 1), sizeof *j->fine);
    /* up to 30 one-second blocks spread over the side, for the hum */
    int64_t bl = j->n < j->sr ? j->n : j->sr, nb = bl > 0 ? (j->n / bl < 30 ? j->n / bl : 30) : 0;
    float *hum = malloc((size_t)(nb * bl > 0 ? nb * bl : 1) * sizeof *hum);
    float *buf = malloc(65536 * sizeof *buf);
    if (!lv || !j->fine || !hum || !buf) j->rc = TC_E_NOMEM;
    int64_t at = 0, got = 0;
    while (j->rc == TC_OK && (got = wav_reader_read(r, buf, 65536)) > 0) {
        split_levels_feed(lv, buf, got);
        for (int64_t i = 0; i < got; i++) {
            int c = (int)((at + i) * j->nfine / j->n);
            float v = fabsf(buf[i]);
            if (v > j->fine[c]) j->fine[c] = v;
        }
        for (int64_t k = 0; k < nb; k++) {
            int64_t s0 = nb > 1 ? k * (j->n - bl) / (nb - 1) : 0, lo = s0 > at ? s0 : at;
            int64_t hi = s0 + bl < at + got ? s0 + bl : at + got;
            if (lo < hi) memcpy(hum + k * bl + (lo - s0), buf + (lo - at), (size_t)(hi - lo) * sizeof *buf);
        }
        at += got;
    }
    if (j->rc == TC_OK && got < 0) j->rc = (int)got;
    wav_reader_close(r);
    int64_t fed = 0;
    if (lv) {
        int rc = split_levels_end(lv, &j->lv, &j->nlv, &fed);
        if (j->rc == TC_OK) j->rc = rc;
    }
    if (j->rc == TC_OK) {
        j->hum = dsp_hum_detect(hum, nb * bl, j->sr);
        j->rc = split_notes_levels(j->lv, j->nlv, j->n, j->sr, &j->sp, &j->notes, &j->nnotes);
    }
    free(hum);
    free(buf);
}

static void free_load_job(load_job *j)
{
    free(j->lv);
    free(j->fine);
    free(j->notes);
    free(j);
}

static void install_split(app *a, review *s, const split_note *v, int64_t n)
{
    stop_play(a, s);
    /* titles and keep switches stay with notes that still start where they did */
    rv_note *old = s->notes;
    int n_old = s->n_notes;
    s->notes = NULL;
    s->n_notes = s->cap_notes = 0;
    for (int64_t i = 0; i < n; i++) {
        char *title = NULL;
        int keep = 1;
        for (int k = 0; k < n_old; k++)
            if (old[k].a == v[i].start_frame) {
                title = old[k].title;
                old[k].title = NULL;
                keep = old[k].keep;
            }
        if (insert_note(s, s->n_notes, v[i].start_frame, v[i].end_frame, title, keep) != 0) free(title);
    }
    for (int k = 0; k < n_old; k++) free(old[k].title);
    free(old);
    s->edited = 0;
    s->top = 0;
    prune_previews(s, 1);
    select_note(a, s, s->sel < s->n_notes ? s->sel : 0);
}

static void load_done(void *ctx, void *d)
{
    app *a = ctx;
    load_job *j = d;
    review *s = a ? self(a) : NULL;
    if (!s || j->gen != s->load_gen) { free_load_job(j); return; }
    if (j->rc != TC_OK) {
        s->state = RV_FAILED;
        snprintf(s->err, sizeof s->err, "cannot read the side (%s): %s", tc_strerror(j->rc), s->orig);
        free_load_job(j);
        return;
    }
    s->sr = j->sr;
    s->bits = j->bits;
    s->n = j->n;
    s->hum = j->hum;
    s->lv = j->lv;
    s->nlv = j->nlv;
    s->fine = j->fine;
    s->nfine = j->nfine;
    j->lv = NULL;
    j->fine = NULL;
    start_clean(a, s, &s->cs);
    s->state = RV_READY;
    s->sel = 0;
    install_split(a, s, j->notes, j->nnotes);
    free_load_job(j);
}

typedef struct {
    int gen, rc, sr;
    int64_t n, nlv, count;
    double *lv;
    split_params sp;
    split_note *notes;
} split_job;

static void split_run(void *d)
{
    split_job *j = d;
    j->rc = split_notes_levels(j->lv, j->nlv, j->n, j->sr, &j->sp, &j->notes, &j->count);
}

static void split_done(void *ctx, void *d)
{
    app *a = ctx;
    split_job *j = d;
    review *s = a ? self(a) : NULL;
    if (s && j->gen == s->split_gen && s->state == RV_READY) {     /* stale results are dropped */
        s->split_done_gen = j->gen;
        if (j->rc == TC_OK) install_split(a, s, j->notes, j->count);
        else say(a, s, K_RED, 8000, "cannot split: %s", tc_strerror(j->rc));
    }
    free(j->lv);
    free(j->notes);
    free(j);
}

static void resplit(app *a, review *s)
{
    if (s->state != RV_READY) return;
    split_job *j = calloc(1, sizeof *j);
    double *lv = malloc((size_t)(s->nlv > 0 ? s->nlv : 1) * sizeof *lv);
    if (!j || !lv) { free(j); free(lv); return; }
    memcpy(lv, s->lv, (size_t)s->nlv * sizeof *lv);
    j->gen = ++s->split_gen;
    j->lv = lv;
    j->nlv = s->nlv;
    j->n = s->n;
    j->sr = s->sr;
    j->sp = s->sp;
    jobs_submit(a->jobs, split_run, split_done, j);
}

/* A split value changed: re-split, but ask first if that throws away hand edits. */
static void propose_split(app *a, review *s, const split_params *np)
{
    if (s->edited) {
        s->sp_ask = *np;
        s->confirm = CF_RESPLIT;
        return;
    }
    s->sp = *np;
    resplit(a, s);
}

static void reset(app *a, review *s)
{
    stop_play(a, s);
    prune_previews(s, 0);
    free_notes(s);
    free(s->lv);
    free(s->fine);
    s->lv = NULL;
    s->fine = NULL;
    s->nlv = 0;
    s->nfine = 0;
    if (s->has_p) lib_pending_free(&s->p);
    s->has_p = 0;
    s->state = RV_NONE;
    s->confirm = CF_NONE;
    s->renaming = 0;
    s->confirm_until = 0;
    s->playhead = -1;
    s->edited = 0;
    s->err[0] = 0;
    s->load_gen++;
    s->split_done_gen = ++s->split_gen;
    app_text_input(a, 0);
}

/* Starts reading the pending side (or forgets the old one). */
static void load_pending(app *a, review *s)
{
    reset(a, s);
    s->pending_gen = a->pending_gen;
    if (!a->has_pending) return;
    s->p = a->pending;
    s->p.path = dupstr(a->pending.path);
    if (!s->p.path) return;
    s->has_p = 1;
    s->tape_name[0] = 0;
    lib_tape *t;
    size_t nt;
    if (lib_tapes_list(a->lib, &t, &nt) == TC_OK) {
        for (size_t i = 0; i < nt; i++)
            if (t[i].id == s->p.tape_id) snprintf(s->tape_name, sizeof s->tape_name, "%s", t[i].name);
        lib_tapes_free(t, nt);
    }
    app_path(a, s->p.path, s->orig, sizeof s->orig);
    snprintf(s->stem, sizeof s->stem, "%s", s->p.path);
    size_t L = strlen(s->stem);
    const char *suf = "-original.wav";
    if (L > strlen(suf) && !strcmp(s->stem + L - strlen(suf), suf)) s->stem[L - strlen(suf)] = 0;
    else if (L > 4 && !SDL_strcasecmp(s->stem + L - 4, ".wav")) s->stem[L - 4] = 0;

    /* previews left behind by a crash */
    char dir[1100], pattern[300];
    const char *slash = strrchr(s->stem, '/');
    app_path(a, s->stem, dir, sizeof dir);
    char *ds = strrchr(dir, '/');
    if (ds && slash) {
        *ds = 0;
        snprintf(pattern, sizeof pattern, "%s-preview-*.wav", slash + 1);
        int count = 0;
        char **found = SDL_GlobDirectory(dir, pattern, 0, &count);
        for (int i = 0; found && i < count; i++) {
            char full[1500];
            snprintf(full, sizeof full, "%s/%s", dir, found[i]);
            SDL_RemovePath(full);
        }
        SDL_free(found);
    }

    start_split(a, &s->sp);
    s->hum = 0;
    start_clean(a, s, &s->cs);
    s->cleaned = 0;
    load_job *j = calloc(1, sizeof *j);
    if (!j) return;
    snprintf(j->path, sizeof j->path, "%s", s->orig);
    j->gen = s->load_gen;
    j->sp = s->sp;
    s->state = RV_LOADING;
    jobs_submit(a->jobs, load_run, load_done, j);
}

/* ---- editing ---- */

static int64_t half_second(const review *s) { return s->sr / 2; }

static void cut_here(app *a, review *s)
{
    if (s->state != RV_READY) return;
    int i = s->playhead >= 0 ? note_at(s, s->playhead) : -1;
    if (i < 0) { say(a, s, K_ORANGE, 5000, "put the line into a note first: click the waveform"); return; }
    rv_note *n = &s->notes[i];
    if (s->playhead - n->a < half_second(s) || n->b - s->playhead < half_second(s)) {
        say(a, s, K_ORANGE, 5000, "both parts must be at least 0.5 s long");
        return;
    }
    stop_play(a, s);
    int64_t b = n->b;
    int keep = n->keep;
    n->b = s->playhead;
    n->before_state = 0;
    if (insert_note(s, i + 1, s->playhead, b, NULL, keep) != 0) { s->notes[i].b = b; return; }
    s->edited = 1;
    prune_previews(s, 1);
    select_note(a, s, i + 1);
}

static void join_next(app *a, review *s)
{
    if (s->state != RV_READY || s->sel + 1 >= s->n_notes) return;
    stop_play(a, s);
    rv_note *x = &s->notes[s->sel], *y = &s->notes[s->sel + 1];
    x->b = y->b;
    x->keep = x->keep || y->keep;
    x->before_state = 0;
    if (!x->title && y->title) { x->title = y->title; y->title = NULL; }
    remove_note(s, s->sel + 1);
    s->edited = 1;
    prune_previews(s, 1);
    select_note(a, s, s->sel);
}

static void toggle_keep(review *s, int i)
{
    if (s->state != RV_READY || i < 0 || i >= s->n_notes) return;
    s->notes[i].keep = !s->notes[i].keep;
}

static void rename_start(app *a, review *s)
{
    if (s->state != RV_READY || !s->n_notes) return;
    char t[512];
    note_title(s, s->sel, t, sizeof t);
    tf_set(&s->title, s->notes[s->sel].title ? t : "");
    s->renaming = 1;
    app_text_input(a, 1);
}

static void rename_commit(app *a, review *s)
{
    if (!s->renaming) return;
    s->renaming = 0;
    app_text_input(a, 0);
    const char *t = s->title.s;
    while (*t == ' ') t++;
    char *nt = *t ? dupstr(s->title.s) : NULL;
    if (*t && !nt) return;
    rv_note *n = &s->notes[s->sel];
    free(n->title);
    n->title = nt;
}

static void move_playhead(app *a, review *s, double ds)
{
    if (s->state != RV_READY) return;
    int64_t ph = s->playhead >= 0 ? s->playhead : s->n_notes ? s->notes[s->sel].a : 0;
    ph += (int64_t)(ds * s->sr);
    if (ph < 0) ph = 0;
    if (ph >= s->n) ph = s->n - 1;
    if (owns_player(a)) stop_play(a, s);
    s->playhead = ph;
    int i = note_at(s, ph);
    if (i >= 0 && i != s->sel) select_note(a, s, i);
}

/* ---- save and discard ---- */

typedef struct {
    int64_t a, b;
    char title[512];
    char rel[800], abs[1100], prev[1100];
} save_item;

typedef struct {
    char src[1100];
    clean_settings cs;
    int clean, n, rc;
    save_item *items;
    SDL_AtomicInt *done;
    int written;                        /* files created so far */
    /* the original in another format (Format; store.h) */
    store_opts store;
    int conv;                           /* asked for */
    int keep;                           /* MP3, Opus with the full-quality copy kept: the WAV stays the original */
    char conv_rel[800], conv_abs[1100];
    int conv_rc;                        /* TC_OK: in place and checked; STORE_MISMATCH; TC_E_* */
} save_job;

static int app_stopping(void *ud) { return SDL_GetAtomicInt(&((app *)ud)->stopping) != 0; }

static void save_run(void *d)
{
    save_job *j = d;
    for (int i = 0; j->clean && i < j->n && j->rc == TC_OK; i++) {
        save_item *it = &j->items[i];
        if (it->prev[0] && SDL_RenamePath(it->prev, it->abs)) {
            it->prev[0] = 0;                /* the preview became the note */
        } else {
            float *x, *y = NULL;
            int64_t n, ny;
            int sr;
            j->rc = wav_read_range(j->src, it->a, it->b, &x, &n, &sr);
            if (j->rc == TC_OK) {
                j->rc = clean_apply(x, n, sr, &j->cs, &y, &ny);
                free(x);
            }
            if (j->rc == TC_OK) j->rc = wav_write(it->abs, y, ny, sr);
            free(y);
            if (j->rc != TC_OK) { SDL_RemovePath(it->abs); break; }
        }
        j->written = i + 1;
        SDL_AddAtomicInt(j->done, 1);
    }
    if (j->conv && j->rc == TC_OK) {
        j->conv_rc = store_original(j->src, j->conv_abs, &j->store);
        SDL_AddAtomicInt(j->done, 1);
    }
}

static void remove_written(save_job *j)
{
    for (int i = 0; i < j->written; i++) SDL_RemovePath(j->items[i].abs);
    if (j->conv && j->conv_rc == TC_OK) SDL_RemovePath(j->conv_abs);     /* the WAV stays, alone */
}

static void save_done(void *ctx, void *d)
{
    app *a = ctx;
    save_job *j = d;
    review *s = a ? self(a) : NULL;
    if (!s) {                               /* shutting down: the pending side stays */
        remove_written(j);
        free(j->items);
        free(j);
        return;
    }
    s->saving = 0;
    if (j->rc != TC_OK) {
        remove_written(j);
        unmark_moving(s);
        say(a, s, K_RED, 15000, "could not save: %s (nothing was saved)", tc_strerror(j->rc));
        free(j->items);
        free(j);
        return;
    }
    lib_side_new side;
    memset(&side, 0, sizeof side);
    side.tape_id = s->p.tape_id;
    side.side = s->p.side;
    side.speed_cms = s->p.speed_cms;
    side.sample_rate = s->sr;
    side.frames = s->n;
    int conv = j->conv && j->conv_rc == TC_OK;
    side.original_path = conv && !j->keep ? j->conv_rel : s->p.path;   /* kept: the copy is beside it */
    side.clean = s->cs;
    side.clean.trim_on = s->sp.trim_ends;
    lib_note_new *nn = calloc((size_t)j->n, sizeof *nn);
    int64_t *ids = calloc((size_t)j->n, sizeof *ids);
    int rc = nn && ids ? TC_OK : TC_E_NOMEM;
    for (int i = 0; rc == TC_OK && i < j->n; i++) {
        nn[i].title = j->items[i].title;
        nn[i].start_frame = j->items[i].a;
        nn[i].end_frame = j->items[i].b;
        nn[i].cleaned_path = j->clean ? j->items[i].rel : NULL;
        nn[i].recorded_text = "";
        nn[i].notes_text = "";
    }
    if (rc == TC_OK) rc = lib_side_add_pending(a->lib, &side, nn, (size_t)j->n, NULL, ids);
    if (rc != TC_OK) {
        remove_written(j);
        unmark_moving(s);
        say(a, s, K_RED, 15000, "could not save: %s (nothing was saved)", lib_errmsg(a->lib));
    } else {
        if (conv && !j->keep) SDL_RemovePath(s->orig);     /* the library has the new file now */
        int64_t tape = s->p.tape_id, first = ids[0];
        int count = j->n, queued = 0;
        if (a->set.tr_after_save && app_has_model(a))
            for (int i = 0; i < count; i++) queued += app_transcribe(a, ids[i]) == 0;
        reset(a, s);                        /* the remaining previews go too */
        app_pending_reload(a);
        s->pending_gen = a->pending_gen;
        app_library_changed(a);
        app_set_tab(a, TAB_LIBRARY);
        library_show(a, tape, first);
        const store_codec *c = store_codec_of(j->store.format);
        char why[120];
        snprintf(why, sizeof why, j->conv_rc == STORE_MISMATCH ? "the %s copy did not match the recording"
                                  : j->conv_rc == TC_E_FORMAT  ? "this recording cannot be stored as %s"
                                                               : "the %s copy could not be written",
                 c ? c->name : "");
        if (j->conv && !conv && j->keep)
            app_notice(a, K_ORANGE, 15000, "saved %d note%s" DOT "only the WAV: %s", count, count == 1 ? "" : "s",
                       why);
        else if (j->conv && !conv)
            app_notice(a, K_ORANGE, 15000, "saved %d note%s" DOT "the original stays WAV: %s", count,
                       count == 1 ? "" : "s", why);
        else if (queued) app_notice(a, K_TEXT, 6000, "saved %d note%s" DOT "speech to text is running", count,
                                    count == 1 ? "" : "s");
        else app_notice(a, K_TEXT, 6000, "saved %d note%s", count, count == 1 ? "" : "s");
    }
    free(nn);
    free(ids);
    free(j->items);
    free(j);
}

static void save(app *a, review *s)
{
    if (s->state != RV_READY || s->saving) return;
    rename_commit(a, s);
    int k = kept(s, NULL);
    if (!k) { say(a, s, K_ORANGE, 5000, "keep at least one note to save"); return; }
    save_job *j = calloc(1, sizeof *j);
    save_item *items = calloc((size_t)k, sizeof *items);
    if (!j || !items) { free(j); free(items); return; }
    stop_play(a, s);
    snprintf(j->src, sizeof j->src, "%s", s->orig);
    j->cs = s->cs;
    j->clean = clean_enabled(&s->cs);
    j->items = items;
    j->n = k;
    j->done = &s->save_done;
    const store_codec *codec = store_codec_of(a->set.save_format);
    j->conv = codec && codec->encode;
    j->store = (store_opts){ codec ? codec->format : AF_WAV, codec ? a->set.save_value[codec->format] : 0,
                             app_stopping, a };
    j->keep = j->conv && !codec->lossless && a->set.save_keep_full;
    j->conv_rc = TC_E_IO;                   /* not made yet */
    if (j->conv) {
        snprintf(j->conv_rel, sizeof j->conv_rel, "%s-original%s", s->stem, codec->ext);
        app_path(a, j->conv_rel, j->conv_abs, sizeof j->conv_abs);
    }
    for (int i = 0, m = 0; i < s->n_notes; i++) {
        if (!s->notes[i].keep) continue;
        save_item *it = &items[m++];
        it->a = s->notes[i].a;
        it->b = s->notes[i].b;
        note_title(s, i, it->title, sizeof it->title);
        snprintf(it->rel, sizeof it->rel, "%s-note-%02d.wav", s->stem, m);
        app_path(a, it->rel, it->abs, sizeof it->abs);
        rv_prev *p = find_preview(s, it->a, it->b);
        if (j->clean && p && p->state == 2) {
            snprintf(it->prev, sizeof it->prev, "%s", p->path);
            p->moving = 1;
        }
    }
    SDL_SetAtomicInt(&s->save_done, 0);
    s->save_total = k + j->conv;
    s->saving = 1;
    if (ui_menu_is_open(&a->ui, MENU_SAVE_FORMAT)) ui_menu_close(&a->ui);   /* Format waits for the save */
    jobs_submit(a->jobs, save_run, save_done, j);
}

static void discard(app *a, review *s)
{
    if (s->saving) return;
    char path[1100];
    snprintf(path, sizeof path, "%s", s->orig);
    reset(a, s);
    if (lib_pending_clear(a->lib) != TC_OK) {
        say(a, s, K_RED, 8000, "cannot update the library: %s", lib_errmsg(a->lib));
        return;
    }
    if (path[0]) {
        SDL_RemovePath(path);
        char *slash = strrchr(path, '/');
        if (slash) {
            *slash = 0;
            SDL_RemovePath(path);                       /* the tape folder, only if now empty */
        }
    }
    app_pending_reload(a);
    s->pending_gen = a->pending_gen;
    app_notice(a, K_TEXT, 6000, "the recording was deleted");
}

/* ---- drawing ---- */

static double side_len(const review *s)
{
    /* what the side will be after a speed repair */
    double f = s->cs.speed_on ? s->cs.speed_coarse * (1 + s->cs.speed_fine_pct / 100) : 1;
    return f > 0 ? secs(s, s->n) / f : secs(s, s->n);
}

static int64_t line_at(const review *s)
{
    if (s->playhead >= 0) return s->playhead;
    return s->n_notes ? s->notes[s->sel].a : 0;
}

/* Peaks of the side between frames a and b in m columns (0..1). */
static void side_peaks(const review *s, int64_t a, int64_t b, float *out, int m)
{
    for (int i = 0; i < m; i++) out[i] = 0;
    if (!s->fine || s->nfine <= 0 || s->n <= 0 || b <= a) return;
    for (int i = 0; i < m; i++) {
        int64_t f0 = a + (b - a) * i / m, f1 = a + (b - a) * (i + 1) / m;
        int c0 = (int)(f0 * s->nfine / s->n), c1 = (int)(f1 * s->nfine / s->n);
        if (c1 <= c0) c1 = c0 + 1;
        float mx = 0;
        for (int c = c0; c < c1 && c < s->nfine; c++)
            if (s->fine[c] > mx) mx = s->fine[c];
        out[i] = mx;
    }
}

static void draw_side(app *a, review *s, float x, float y, float w, float h, float wh)
{
    ui *u = &a->ui;
    char title[400], meta[96], len[16];
    fmt_mmss(len, sizeof len, side_len(s));
    snprintf(title, sizeof title, "Side" DOT "%s" DOT "side %c" DOT "%s", s->tape_name[0] ? s->tape_name : "Tape",
             s->p.side, len);
    int cuts = s->n_notes > 1 ? s->n_notes - 1 : 0;
    snprintf(meta, sizeof meta, "%d %s found" DOT "%d %s", s->n_notes, s->n_notes == 1 ? "note" : "notes", cuts,
             cuts == 1 ? "cut" : "cuts");
    float top = ui_panel(u, x, y, w, h, title, meta);
    ui_hit(u, x, y, w, h, VH_PANEL, 0);

    /* cut, join, undo; original or cleaned */
    float bx = x + 10, by = top + 8;
    bx += ui_key(u, bx, by, 0, 30, "Cut at the line", KEY_PLAIN, 0, VH_CUT, 0) + 6;
    ui_tip(u, "Cut the note in two at the blue line \xC2\xB7 \\");
    char join[48];
    int can_join = s->sel + 1 < s->n_notes;
    if (can_join) snprintf(join, sizeof join, "Join %d with %d", s->sel + 1, s->sel + 2);
    else snprintf(join, sizeof join, "Join");
    bx += ui_key(u, bx, by, 0, 30, join, KEY_PLAIN, !can_join, can_join ? VH_JOIN : 0, 0) + 6;
    if (can_join) ui_tip(u, "One note instead of two \xC2\xB7 J");
    ui_key(u, bx, by, 0, 30, "Undo my cuts", KEY_PLAIN, !s->edited, s->edited ? VH_UNDO : 0, 0);
    if (s->edited) ui_tip(u, "Back to the cuts the split found \xC2\xB7 U");
    const char *ver[2] = { "Original", "Cleaned" };
    float sw = ui_seg_w(u, ver, 2, 10);
    int can_clean = clean_enabled(&s->cs);
    ui_seg(u, x + w - 10 - sw, by + 4, sw, 22, ver, 2, s->cleaned && can_clean, can_clean ? 0 : 2, VH_VERSION);
    ui_tip(u, "Hear the note as recorded or cleaned \xC2\xB7 O");

    /* the waveform with the notes over it */
    float wx = x + 10, wy = top + 46, ww = w - 20;
    s->wave_x = wx;
    s->wave_w = ww;
    ui_box(u, wx, wy, ww, wh, u->t->r_lane, UK(u, K_WELL), UK(u, K_EDGE));
    ui_hit(u, wx, wy, ww, wh, VH_WAVE, 0);
    ui_clip(u, wx + 1, wy + 1, ww - 2, wh - 2);
    int nb = (int)(ww / 4.8f);
    if (nb > 400) nb = 400;
    if (nb < 10) nb = 10;
    float pk[400];
    side_peaks(s, 0, s->n, pk, nb);
    float mx = 0;
    for (int i = 0; i < nb; i++)
        if (pk[i] > mx) mx = pk[i];
    float ay = wy + 22, ah = wh - 22 - 2, gap = 1, bw = (ww - 2 - (nb - 1) * gap) / nb;
    for (int i = 0; i < nb; i++) {
        int64_t f = (int64_t)((i + 0.5) * (double)s->n / nb);
        int ni = note_at(s, f);
        uint32_t c = ni < 0 ? UK(u, K_LEDOFF) : ni == s->sel ? UK(u, K_ACCENT)
                   : s->notes[ni].keep ? UK(u, K_WAVE) : UK(u, K_CLIPHEAD);
        float v = mx > 0 ? pk[i] / mx : 0;
        float bh = fmaxf(2, ah * 0.96f * v);
        ui_rect(u, wx + 1 + i * (bw + gap), ay + (ah - bh) / 2, bw, bh, c);
    }
    /* note labels and their start lines */
    ui_font lf = ui_f(T_SEMI, 11);
    for (int i = 0; i < s->n_notes; i++) {
        const rv_note *n = &s->notes[i];
        float lx = wx + 1 + (float)((double)n->a / s->n) * (ww - 2);
        float rx = wx + 1 + (float)((double)n->b / s->n) * (ww - 2);
        float lw = rx - lx;
        if (lw < 3) lw = 3;
        int on = i == s->sel;
        uint32_t bg = on ? UK(u, K_ACCENT) : n->keep ? UK(u, K_CLIPHEAD) : UK(u, K_CLIPBODY);
        uint32_t fg = on ? UK(u, K_ONACCENT) : n->keep ? UK(u, K_TEXT) : UK(u, K_DIM);
        ui_rect(u, lx, wy + 2, lw, 18, bg);
        ui_rect(u, lx, wy + 2, 2, 18, UK(u, K_ACCENT));
        ui_rect_a(u, lx, wy + 20, 1, wh - 21, UK(u, K_ACCENT), 0.6f);
        char t[300], lb[400], l2[16];
        note_title(s, i, t, sizeof t);
        fmt_mmss(l2, sizeof l2, secs(s, n->b - n->a));
        snprintf(lb, sizeof lb, "%d" DOT "%s" DOT "%s", i + 1, t, l2);
        if (lw > 14) {
            ui_clip(u, lx + 2, wy + 2, lw - 2, 18);
            ui_str(u, lf, lx + 8, wy + 11, lb, fg);
            ui_unclip(u);
        }
        ui_hit(u, lx, wy + 2, lw, 18, VH_MARK, i);
    }
    /* the blue line */
    int64_t lf_ = line_at(s);
    float cx = wx + 1 + (float)((double)lf_ / (s->n > 0 ? s->n : 1)) * (ww - 2);
    ui_rect(u, cx - 1, wy + 20, 2, wh - 21, UK(u, K_CURSOR));
    char ct[16];
    fmt_mmss(ct, sizeof ct, secs(s, lf_));
    ui_font tf = ui_f(T_MONO, 10);
    float ctw = ui_str_w(u, tf, ct);
    float ctx = cx + 6 + ctw > wx + ww - 4 ? cx - 6 - ctw : cx + 6;
    ui_str(u, tf, ctx, wy + wh - 3 - 6, ct, UK(u, K_CURSOR));
    ui_unclip(u);

    /* time ticks */
    float ty = wy + wh + 3 + 6;
    for (int k = 0; k <= 5; k++) {
        char t[16];
        fmt_mmss(t, sizeof t, secs(s, s->n) * k / 5);
        float fx = wx + ww * k / 5;
        if (k == 0) ui_str(u, tf, fx, ty, t, UK(u, K_DIM));
        else if (k == 5) ui_str_r(u, tf, fx, ty, t, UK(u, K_DIM));
        else ui_str_c(u, tf, fx, ty, t, UK(u, K_DIM));
    }
}

static void draw_notes(app *a, review *s, float x, float y, float w, float h)
{
    ui *u = &a->ui;
    char title[48];
    snprintf(title, sizeof title, "Notes" DOT "%d", s->n_notes);
    float top = ui_panel(u, x, y, w, h, title, NULL);
    ui_hit(u, x, y, w, h, VH_PANEL, 0);
    cols c;
    /* a narrow panel gives the wave's room to the title first */
    float room = w - 2 - 24 - 50 - (26 + 60 + 60 + 44), wave = fminf(150, room - 130);
    int has_wave = wave >= 64;
    float spec[6] = { 26, 0, has_wave ? wave : 1, 60, 60, 44 };
    cols_layout(&c, x + 1, w - 2, spec, 6, 10, 12);
    const char *heads[6] = { "#", "Title", has_wave ? "Wave" : "", "Start", "Length", "Keep" };
    table_head(u, x + 1, top, w - 2, &c, heads, 1);
    float ry = top + 24, bottom = y + h - 1;
    s->rows = (int)((bottom - ry) / ROW);
    if (s->rows < 1) s->rows = 1;
    if (s->top > s->n_notes - s->rows) s->top = s->n_notes - s->rows > 0 ? s->n_notes - s->rows : 0;
    if (s->sel < s->top) s->top = s->sel;
    if (s->sel >= s->top + s->rows) s->top = s->sel - s->rows + 1;
    ui_clip(u, x + 1, ry, w - 2, bottom - ry);
    ui_font b = ui_body(u), m = ui_f(T_MONO, 12), tb = { T_SEMI, 0, 0, 0 };
    tb.px = b.px;
    for (int i = s->top; i < s->n_notes && ry < bottom; i++) {
        const rv_note *n = &s->notes[i];
        int on = i == s->sel;
        if (on) ui_rect(u, x + 1, ry, w - 2, ROW, UK(u, K_KEY));
        ui_rect(u, x + 1, ry + ROW - 1, w - 2, 1, UK(u, K_ROWLINE));
        ui_hit(u, x + 1, ry, w - 2, ROW, VH_ROW, i);
        float cy = ry + ROW / 2;
        char t[300];
        snprintf(t, sizeof t, "%02d", i + 1);
        ui_str(u, m, c.x[0], cy, t, on ? UK(u, K_ACCENT) : UK(u, K_DIM));
        /* the title, typed in place */
        if (s->renaming && on) {
            ui_well(u, c.x[1] - 4, ry + 3, c.w[1] + 4, ROW - 6, 2, 0);
            tf_draw(u, &s->title, tb, c.x[1], cy, c.w[1] - 4, UK(u, K_ACCENT), 1);
        } else if (n->title && *n->title) {
            ui_str_fit(u, tb, c.x[1], cy, c.w[1], n->title,
                       !n->keep ? UK(u, K_FAINT) : on ? UK(u, K_ACCENT) : UK(u, K_TEXT));
        } else {
            snprintf(t, sizeof t, "Untitled note %d", i + 1);
            ui_str_fit(u, b, c.x[1], cy, c.w[1], t, !n->keep ? UK(u, K_FAINT) : UK(u, K_PLACEHOLDER));
        }
        ui_hit(u, c.x[1] - 4, ry, c.w[1] + 4, ROW, VH_TITLE, i);
        ui_tip(u, "Type to name the note \xC2\xB7 E");
        /* its sound */
        if (has_wave) {
            float pk[32];
            side_peaks(s, n->a, n->b, pk, 32);
            float mx = 0;
            for (int k = 0; k < 32; k++)
                if (pk[k] > mx) mx = pk[k];
            uint32_t wc = !n->keep ? UK(u, K_LEDOFF) : on ? UK(u, K_ACCENT) : UK(u, K_DIM);
            float bw = (c.w[2] - 31) / 32;
            for (int k = 0; k < 32; k++) {
                float bh = fmaxf(2, 16 * (mx > 0 ? pk[k] / mx : 0));
                ui_rect(u, c.x[2] + k * (bw + 1), cy - bh / 2, bw, bh, wc);
            }
        }
        fmt_mmss(t, sizeof t, secs(s, n->a));
        ui_str(u, m, c.x[3], cy, t, UK(u, K_DIM));
        fmt_mmss(t, sizeof t, secs(s, n->b - n->a));
        ui_str(u, m, c.x[4], cy, t, n->keep ? UK(u, K_TEXT) : UK(u, K_FAINT));
        float kx = c.x[5] + c.w[5] - 12;
        uint32_t kc = n->keep ? UK(u, K_ACCENT) : UK(u, K_LEDOFF);
        if (u->t->led_round) ui_circle(u, kx + 6, cy, 6, kc);        /* the style's LED, 12 big */
        else ui_rrect(u, kx, cy - 6, 12, 12, 2, kc);
        ui_hit(u, kx - 8, ry, 28, ROW, VH_KEEP, i);
        ui_tip(u, n->keep ? "Kept: goes into the library \xC2\xB7 X" : "Left out of the library \xC2\xB7 X");
        ry += ROW;
    }
    ui_unclip(u);
}

/* A knob with its value and label under it (.kb), centred on cx. */
static void knob_block(ui *u, float cx, float y, float v, int steps, int arg, const char *value, const char *label)
{
    ui_knob(u, cx - 22, y, v, steps, VH_KNOB, arg);
    ui_str_c(u, ui_f(T_MONO, 12), cx, y + 44 + 3 + 8, value, UK(u, K_TEXT));
    ui_font lf = ui_label_font(u);
    ui_str_c(u, lf, cx, y + 44 + 3 + 16 + 3 + 6, label, UK(u, K_DIM));
}

static float keep_button(app *a, float right, float cy, int same, int id)
{
    ui *u = &a->ui;
    if (same) return ui_hb(u, right, cy, "Starting values \xE2\x9C\x93", UK(u, K_DIM), 0, 0);
    float w = ui_hb(u, right, cy, "Keep as starting values", UK(u, K_ACCENT), id, 0);
    ui_tip(u, "Every new side starts with these values");
    return w;
}

static void draw_split(app *a, review *s, float x, float y, float w, float h)
{
    ui *u = &a->ui;
    float top = ui_panel(u, x, y, w, h, "Split", NULL);
    ui_hit(u, x, y, w, h, VH_PANEL, 0);
    keep_button(a, x + w - 8, y + UI_STRIP / 2, split_is_start(a, s), VH_SPLIT_KEEP);
    const split_params *p = s->confirm == 1 ? &s->sp_ask : &s->sp;
    char v1[32], v2[32];
    snprintf(v1, sizeof v1, "%.1f s", p->pause_longer_than_s);
    snprintf(v2, sizeof v2, MINUS "%.0f dB", p->quieter_than_db);
    float ky = top + 12;
    knob_block(u, x + w * 0.27f, ky, (float)((p->pause_longer_than_s - 0.5) / 9.5), 19, VK_PAUSE, v1, "Pause length");
    ui_tip(u, "Longer pauses start a new note \xC2\xB7 drag or turn; double-click: starting value");
    knob_block(u, x + w * 0.73f, ky, (float)((60 - p->quieter_than_db) / 50), 25, VK_QUIET, v2, "Quiet below");
    ui_tip(u, "How quiet a pause is, under the speech \xC2\xB7 drag or turn; double-click: starting value");
    float cy = ky + 44 + 3 + 16 + 3 + 12 + 8 + 11;
    ui_clip(u, x + 1, top, w - 2, y + h - top - 1);
    ui_toggle(u, x + 10, cy, "trim silence at both ends", NULL, p->trim_ends, 0, VH_SPLIT_OPT, 0);
    cy += 24;
    ui_toggle(u, x + 10, cy, "do not cut, keep the side as one note", NULL, p->no_split, 0, VH_SPLIT_OPT, 1);
    cy += 24;
    /* the shortest note kept */
    char v3[32];
    snprintf(v3, sizeof v3, "%.0f s", p->shortest_note_s);
    ui_str(u, ui_body(u), x + 10, cy, "shortest note", UK(u, K_TEXT));
    float r = x + w - 10;
    r -= ui_hb(u, r, cy, "+", UK(u, K_ACCENT), VH_SHORTEST, 1) + 4;
    ui_tip(u, "Notes shorter than this are left out");
    ui_str_r(u, ui_f(T_MONO, 12), r - 4, cy, v3, UK(u, K_TEXT));
    r -= ui_str_w(u, ui_f(T_MONO, 12), v3) + 12;
    ui_hb(u, r, cy, MINUS, UK(u, K_ACCENT), VH_SHORTEST, -1);
    ui_tip(u, "Notes shorter than this are left out");

    /* at the bottom: what the split did, or the question about hand cuts */
    float by = y + h - 10 - 7;
    if (s->confirm == 1) {
        float rr = x + w - 8;
        rr -= ui_hb(u, rr, by, "Keep my cuts", UK(u, K_DIM), VH_RESPLIT, 0) + 6;
        rr -= ui_hb(u, rr, by, "Split again", UK(u, K_ACCENT), VH_RESPLIT, 1) + 6;
        ui_str_fit(u, ui_f(T_SANS, 11), x + 10, by, rr - x - 10, "your cuts will go", UK(u, K_ORANGE));
    } else {
        char note[64];
        int cuts = s->n_notes > 1 ? s->n_notes - 1 : 0;
        if (s->sp.no_split) snprintf(note, sizeof note, "no cuts");
        else snprintf(note, sizeof note, "%d %s" DOT "%d %s", cuts, cuts == 1 ? "cut" : "cuts", s->n_notes,
                      s->n_notes == 1 ? "note" : "notes");
        ui_str(u, ui_f(T_SANS, 11), x + 10, by, note, UK(u, K_DIM));
    }
    ui_unclip(u);
}

static void hiss_row(ui *u, float x, float cy, float w, const char *name, int have, float db, int k)
{
    ui_str(u, ui_body(u), x, cy, name, UK(u, K_DIM));
    float mx = x + 54, mw = w - 54 - 62;
    ui_box(u, mx, cy - 7, mw, 14, 3, UK(u, K_ROOT), UK(u, K_EDGE));
    int on = have ? (int)lroundf((db + 66) / 3) : 0;
    if (have && on < 1) on = 1;
    if (on > 16) on = 16;
    float bw = (mw - 6 - 15 * 2) / 16;
    for (int i = 0; i < 16; i++)
        ui_rrect(u, mx + 3 + i * (bw + 2), cy - 4, bw, 8, 1, i < on ? UK(u, k) : UK(u, K_KEY));
    char v[24];
    if (have) snprintf(v, sizeof v, "%s%.0f dB", db < 0 ? MINUS : "", fabsf(db));
    else snprintf(v, sizeof v, DASH);
    ui_str_r(u, ui_f(T_MONO, 12), x + w, cy, v, UK(u, k));
}

static void draw_clean(app *a, review *s, float x, float y, float w, float h)
{
    ui *u = &a->ui;
    char meta[96] = "";
    if (s->cs.speed_on) {
        char l[16];
        fmt_mmss(l, sizeof l, side_len(s));
        snprintf(meta, sizeof meta, "speed repair" DOT "side is now %s", l);
    }
    float top = ui_panel(u, x, y, w, h, "Clean", NULL);
    ui_hit(u, x, y, w, h, VH_PANEL, 0);
    float kw = keep_button(a, x + w - 8, y + UI_STRIP / 2, clean_is_start(a, s), VH_CLEAN_KEEP);
    if (meta[0]) ui_str_r(u, ui_f(T_MONO, 11), x + w - 8 - kw - 10, y + UI_STRIP / 2, meta, u->t->strip_text);
    ui_clip(u, x + 1, top, w - 2, y + h - top - 1);

    /* left: tape hiss and its strength */
    float lx = x + 10, lw = 110, cy = top + 12 + 11;
    float tw = ui_toggle(u, 0, -100, "Tape hiss", NULL, 0, 0, 0, 0);
    ui_toggle(u, lx + (lw - 12 - tw) / 2, cy, "Tape hiss", NULL, s->cs.hiss_on, 0, VH_HISS, 0);
    char v[32];
    snprintf(v, sizeof v, "%d %%", s->cs.hiss_strength);
    knob_block(u, lx + (lw - 12) / 2, cy + 11 + 8, s->cs.hiss_strength / 100.0f, 20, VK_STRENGTH, v, "Strength");
    ui_tip(u, "More takes away more hiss, and some of the voice \xC2\xB7 double-click: starting value");
    ui_rect(u, lx + lw - 1, top + 12, 1, y + h - 10 - top - 12, UK(u, K_ROWLINE));

    /* right */
    float rx = lx + lw + 14, rw = x + w - 10 - rx;
    cy = top + 12 + 12;
    ui_toggle(u, rx, cy, "Mains hum", NULL, s->cs.hum_on, 0, VH_HUM, 0);
    if (s->hum) ui_tip(u, s->hum == 50 ? "Found 50 Hz hum on this side" : "Found 60 Hz hum on this side");
    const char *hz[2] = { "50 Hz", "60 Hz" };
    ui_seg(u, rx + rw - 130, cy - 12, 130, 24, hz, 2, s->cs.hum_f0 == 60, s->cs.hum_on ? 0 : -1, VH_HZ);
    cy += 24 + 6;
    ui_toggle(u, rx, cy, "Even out the volume", NULL, s->cs.level_on, 0, VH_EVEN, 0);
    cy += 22 + 6;
    ui_str(u, ui_body(u), rx, cy, "Tape was played at", UK(u, K_TEXT));
    const char *pl[3] = { "Half", "Right", "Double" };
    int coarse = !s->cs.speed_on || fabs(s->cs.speed_coarse - 1) < 1e-9 ? 1 : s->cs.speed_coarse < 1 ? 0 : 2;
    ui_seg(u, rx + rw - 150, cy - 12, 150, 24, pl, 3, coarse, 0, VH_PLAYED);
    ui_tip(u, "Half: the recorder ran at 1.2 cm/s but the tape was played at 2.4");
    cy += 24 + 4;
    /* fine speed */
    char fv[32];
    double fine = s->cs.speed_on ? s->cs.speed_fine_pct : 0;
    snprintf(fv, sizeof fv, "%s%.1f %%", fine < -0.04 ? MINUS : "+", fabs(fine));
    ui_str(u, ui_body(u), rx, cy, "fine", UK(u, K_DIM));
    float r = rx + rw;
    r -= ui_hb(u, r, cy, "+", UK(u, K_ACCENT), VH_FINE, 1) + 4;
    ui_tip(u, "A little faster: voices sound higher");
    ui_str_r(u, ui_f(T_MONO, 12), r - 4, cy, fv, UK(u, K_TEXT));
    r -= ui_str_w(u, ui_f(T_MONO, 12), fv) + 12;
    ui_hb(u, r, cy, MINUS, UK(u, K_ACCENT), VH_FINE, -1);
    ui_tip(u, "A little slower: voices sound lower");
    cy += 22;

    /* hiss between the words, before and after */
    ui_label(u, rx, cy + 7, "Hiss between the words", UK(u, K_DIM));
    cy += 14 + 6 + 8;
    const rv_note *n = s->n_notes ? &s->notes[s->sel] : NULL;
    rv_prev *p = n ? find_preview(s, n->a, n->b) : NULL;
    hiss_row(u, rx, cy, rw, "before", n && n->before_state == 2, n ? n->before_db : 0, K_TEXT);
    cy += 22;
    hiss_row(u, rx, cy, rw, "after", p && p->state == 2, p ? p->after_db : 0, K_GREEN);
    ui_unclip(u);
}

/* ---- Format: what the saved side's original is stored as ---- */

/* The field fits its widest text, so the bar does not move as the choice changes. */
static float format_field_w(app *a)
{
    ui *u = &a->ui;
    ui_font bf = ui_body(u);
    float w = 0;
    char t[64];
    for (int i = 0; i < store_count(); i++) {
        const store_codec *c = store_codec_at(i);
        for (int v = 0; v < (c->n ? c->n : 1); v++) {
            store_describe(c->format, c->values[v], t, sizeof t);
            w = fmaxf(w, ui_str_w(u, bf, t));
        }
    }
    return ceilf(8 + ui_str_w(u, bf, "Format") + 7 + w + 28);
}

#define KEEP_LABEL "Keep the full-quality copy"

/* Fills the Format panel (opened, or again after a change in it). */
static void format_panel(app *a, review *s)
{
    ui *u = &a->ui;
    const float *r = s->r_format;
    const settings *st = &a->set;
    ui_menu_open(u, MENU_SAVE_FORMAT, 0, r[0], r[1], r[2], r[3], 1, 0);
    float min_w = 0;
    int lossy = 0;
    for (int i = 0; i < store_count(); i++) {
        const store_codec *c = store_codec_at(i);
        ui_menu_add(u, c->name, c->info, c->format == st->save_format);
        if (c->n) min_w = fmaxf(min_w, 20 + ui_seg_w(u, c->labels, c->n, UI_MENU_SEG_PAD));
        lossy |= !c->lossless;
    }
    ui_menu_panel(u, 1, lossy, min_w);
    const store_codec *c = store_codec_of(st->save_format);
    if (!c) return;
    int value = st->save_value[c->format], keep = !c->lossless && st->save_keep_full;
    char t[48], size[64];
    if (c->n) {
        ui_menu_seg(u, c->setting, c->unit, c->labels, c->n, store_value_index(c, value));
    } else {                            /* WAV: as it was recorded */
        if (s->bits == 32) snprintf(t, sizeof t, "32 bit float");
        else snprintf(t, sizeof t, "%d bit", s->bits);
        ui_menu_seg(u, "Depth", t, NULL, 0, -1);
    }
    if (!c->lossless) ui_menu_toggle(u, KEEP_LABEL, keep);
    /* this side, with the WAV it keeps; one the format does not take (an imported
     * rate) stays WAV */
    int64_t bytes = store_estimate(c->format, value, s->n, s->sr, s->bits);
    if (keep) bytes += store_estimate(AF_WAV, 0, s->n, s->sr, s->bits);
    fmt_size(t, sizeof t, bytes);
    if (store_takes(c->format, s->sr, s->bits)) snprintf(size, sizeof size, "about %s", t);
    else snprintf(size, sizeof size, "stays WAV");
    ui_menu_reading(u, "This side", size);
}

static void format_choose(app *a, review *s, int index)
{
    if (s->saving) return;
    const store_codec *c = store_codec_of(a->set.save_format);
    if (index >= 0 && index < store_count()) {
        app_set_save_format(a, store_codec_at(index)->format);
    } else if (c && index >= UI_MENU_SEG && index < UI_MENU_SEG + c->n) {
        app_set_save_value(a, c->format, c->values[index - UI_MENU_SEG]);
    } else if (c && !c->lossless && (index == UI_MENU_TOGGLE || index == UI_MENU_TOGGLE + 1)) {
        app_set_save_keep_full(a, index - UI_MENU_TOGGLE);
    }
    if (ui_menu_is_open(&a->ui, MENU_SAVE_FORMAT)) format_panel(a, s);
}

static void draw_bar(app *a, review *s, float x, float y, float w, float h)
{
    ui *u = &a->ui;
    ui_panel(u, x, y, w, h, NULL, NULL);
    ui_hit(u, x, y, w, h, VH_PANEL, 0);
    float cy = y + h / 2;
    double kl;
    int k = kept(s, &kl);
    char sum[96], l1[16], l2[16], goes[300];
    fmt_mmss(l1, sizeof l1, kl);
    fmt_mmss(l2, sizeof l2, secs(s, s->n));
    snprintf(sum, sizeof sum, "%d %s" DOT "%s kept of %s", k, k == 1 ? "note" : "notes", l1, l2);
    snprintf(goes, sizeof goes, DOT "goes to %s" DOT "side %c", s->tape_name, s->p.side);

    /* from the right: save, discard, format, quality, language, speech to text */
    float r = x + w - 8;
    char save[48];
    if (s->saving) snprintf(save, sizeof save, "Saving %d of %d" ELLIPSIS, SDL_GetAtomicInt(&s->save_done) + 1, s->save_total);
    else snprintf(save, sizeof save, "Save %d %s", k, k == 1 ? "note" : "notes");
    float sw = ui_key_w(u, save);
    r -= sw;
    ui_key(u, r, cy - 15, sw, 30, save, KEY_GO, !k || s->saving, k && !s->saving ? VH_SAVE : 0, 0);
    ui_tip(u, "Put the kept notes into the library \xC2\xB7 W");
    int asking = s->confirm == 2 && SDL_GetTicks() < s->confirm_until;
    const char *dl = asking ? "Delete the side? Click again" : "Discard";
    float dw = ui_key_w(u, dl);
    r -= 12 + dw;
    ui_key(u, r, cy - 15, dw, 30, dl, asking ? KEY_REC : KEY_PLAIN, s->saving, s->saving ? 0 : VH_DISCARD, 0);
    ui_tip(u, "Delete this recording without saving");
    char fmt[64];
    store_describe(a->set.save_format, a->set.save_value[a->set.save_format], fmt, sizeof fmt);
    /* what gives way when the bar is short: Language and Quality narrow (to 140)
     * so that the switch keeps its place beside the start of the summary; with
     * no room for it (a small window at Biggest) they narrow to 100, then Format
     * is only as wide as its text */
    const char *after = "Speech to text after saving";
    float fw = format_field_w(a), ddw = 168, avail = r - 12 - (x + 14);
    float tw = ui_toggle(u, 0, -100, after, NULL, 0, 0, 0, 0), with = 12 + tw + 120;
    float over = fw + 2 * (12 + ddw) + with - avail;
    if (over > 0) ddw = fmaxf(140, ddw - over / 2);
    int toggle = fw + 2 * (12 + ddw) + with <= avail;
    if (!toggle) {
        ddw = 168;
        if (fw + 2 * (12 + ddw) > avail) ddw = fmaxf(100, (avail - fw) / 2 - 12);
        if (fw + 2 * (12 + ddw) > avail)
            fw = ceilf(8 + ui_str_w(u, ui_body(u), "Format") + 7 + ui_str_w(u, ui_body(u), fmt) + 28);
    }
    r -= 12 + fw;
    s->r_format[0] = r;
    s->r_format[1] = cy - 13;
    s->r_format[2] = fw;
    s->r_format[3] = 26;
    ui_dd(u, r, cy - 13, fw, 26, "Format", fmt, s->saving ? 0 : VH_DD_FORMAT, 0);
    r -= 12 + ddw;
    s->r_quality[0] = r;
    s->r_quality[1] = cy - 13;
    s->r_quality[2] = ddw;
    s->r_quality[3] = 26;
    ui_dd(u, r, cy - 13, ddw, 26, "Quality", quality_value(a), VH_DD_QUALITY, 0);
    r -= 12 + ddw;
    char lang[64];
    lang_value(a, lang, sizeof lang);
    s->r_lang[0] = r;
    s->r_lang[1] = cy - 13;
    s->r_lang[2] = ddw;
    s->r_lang[3] = 26;
    ui_dd(u, r, cy - 13, ddw, 26, "Language", lang, VH_DD_LANG, 0);
    if (toggle) {
        r -= 12 + tw;
        ui_toggle(u, r, cy, after, NULL, a->set.tr_after_save, !app_has_model(a), VH_AFTER, 0);
        ui_tip(u, app_has_model(a) ? "The saved notes are turned into text, one after another"
                                   : "No speech to text model: see Quality");
    }

    /* the summary, or a message */
    float lx = x + 14, room = r - 12 - lx;
    const char *msg = review_message(a);
    if (*msg) {
        ui_str_fit(u, ui_body(u), lx, cy, room, msg, UK(u, s->msg_k));
    } else {
        ui_font sb = { T_SEMI, 0, 0, 0 };
        sb.px = ui_body(u).px;
        float wsum = ui_str_fit(u, sb, lx, cy, room, sum, UK(u, K_TEXT));
        if (room - wsum > 40) ui_str_fit(u, ui_body(u), lx + wsum + 6, cy, room - wsum - 6, goes, UK(u, K_DIM));
    }
}

static void draw_empty(app *a, review *s, float x, float y, float w, float h)
{
    ui *u = &a->ui;
    ui_panel(u, x, y, w, h, NULL, NULL);
    ui_hit(u, x, y, w, h, VH_PANEL, 0);
    float cy = y + h / 2;
    ui_font hf = { T_SEMI, 0, 18, 0 };
    if (s->state == RV_LOADING) {
        ui_str_c(u, hf, x + w / 2, cy - 10, "Reading the side" ELLIPSIS, UK(u, K_TEXT));
        return;
    }
    if (s->state == RV_FAILED) {
        ui_str_c(u, hf, x + w / 2, cy - 30, "This side cannot be read", UK(u, K_TEXT));
        ui_str_c(u, ui_body(u), x + w / 2, cy - 4, s->err, UK(u, K_DIM));
        int asking = s->confirm == 2 && SDL_GetTicks() < s->confirm_until;
        const char *dl = asking ? "Delete the side? Click again" : "Discard";
        float dw = ui_key_w(u, dl);
        ui_key(u, x + (w - dw) / 2, cy + 16, dw, 30, dl, asking ? KEY_REC : KEY_PLAIN, 0, VH_DISCARD, 0);
        return;
    }
    ui_str_c(u, hf, x + w / 2, cy - 26, "Nothing to review", UK(u, K_TEXT));
    const char *b[3] = { "Record a side", "Bring in a sound file", "Go to the library" };
    float bw[3], tot = 16;
    for (int i = 0; i < 3; i++) tot += bw[i] = ui_key_w(u, b[i]);
    float bx = x + (w - tot) / 2;
    ui_key(u, bx, cy, bw[0], 30, b[0], KEY_GO, 0, VH_GO_RECORD, 0);
    bx += bw[0] + 8;
    ui_key(u, bx, cy, bw[1], 30, b[1], KEY_PLAIN, 0, VH_IMPORT, 0);
    ui_tip(u, "A WAV file of a side digitized elsewhere");
    bx += bw[1] + 8;
    ui_key(u, bx, cy, bw[2], 30, b[2], KEY_PLAIN, 0, VH_GO_LIBRARY, 0);
}

static void rv_draw(app *a, void *st, float x, float y, float w, float h)
{
    review *s = st;
    if (s->state != RV_READY) {
        draw_empty(a, s, x, y, w, h);
        return;
    }
    /* the waveform gives way first when the window is low */
    float wh = h - 8 - 46 - 8 - 250 - (UI_STRIP + 1 + 46 + 21);
    if (wh > 246) wh = 246;
    if (wh < 100) wh = 100;
    float sh = UI_STRIP + 1 + 46 + wh + 21;
    draw_side(a, s, x, y, w, sh, wh);
    float my = y + sh + 8, mh = h - sh - 8 - 46 - 8;
    float spw = 250, clw = 420;
    if (w < 1100) clw = 380;
    draw_notes(a, s, x, my, w - spw - clw - 16, mh);
    draw_split(a, s, x + w - spw - clw - 8, my, spw, mh);
    draw_clean(a, s, x + w - clw, my, clw, mh);
    draw_bar(a, s, x, y + h - 46, w, 46);
}

/* ---- input ---- */

static int editable(app *a, review *s)
{
    if (s->saving) { say(a, s, K_ORANGE, 3000, "saving" ELLIPSIS); return 0; }
    return s->state == RV_READY;
}

static void set_split(app *a, review *s, const split_params *np)
{
    if (memcmp(np, &s->sp, sizeof *np) || s->confirm == 1) propose_split(a, s, np);
}

/* Cleaning changed: previews start over. */
static void clean_changed(app *a, review *s)
{
    int was = owns_player(a) && s->cleaned && player_state(a->pl) == PL_PLAYING;
    double len = was ? player_len(a->pl) : 0, f = len > 0 ? player_pos(a->pl) / len : 0;
    s->cs.speed_on = fabs(s->cs.speed_coarse - 1) > 1e-9 || fabs(s->cs.speed_fine_pct) > 1e-9;
    prune_previews(s, 1);
    if (was) start_play(a, s, s->playing, f);
    else if (s->cleaned && owns_player(a)) stop_play(a, s);
    if (s->cleaned && !clean_enabled(&s->cs)) set_cleaned(a, s, 0);
    want_preview(a, s, s->sel);
}

static void undo_cuts(app *a, review *s)
{
    if (!s->edited) return;
    resplit(a, s);
}

static void open_dd(app *a, review *s, int id)
{
    int menu = id == VH_DD_LANG ? MENU_LANG : id == VH_DD_FORMAT ? MENU_SAVE_FORMAT : MENU_QUALITY;
    if (ui_menu_is_open(&a->ui, menu)) {
        ui_menu_close(&a->ui);
        return;
    }
    const float *r = id == VH_DD_LANG ? s->r_lang : id == VH_DD_FORMAT ? s->r_format : s->r_quality;
    if (id == VH_DD_LANG) menu_language(a, r[0], r[1], r[2], r[3], 1, 0);
    else if (id == VH_DD_FORMAT) format_panel(a, s);
    else menu_quality(a, r[0], r[1], r[2], r[3], 1, 0);
}

static void ask_discard(app *a, review *s)
{
    if (s->saving) return;
    if (s->confirm == 2 && SDL_GetTicks() < s->confirm_until) {
        s->confirm = 0;
        discard(a, s);
        return;
    }
    s->confirm = 2;
    s->confirm_until = SDL_GetTicks() + 5000;
    app_wake_in(a, 5001);
}

static void step_note(app *a, review *s, int d)
{
    if (s->state != RV_READY || !s->n_notes) return;
    int was = owns_player(a) && player_state(a->pl) == PL_PLAYING;
    select_note(a, s, s->sel + d);
    s->playhead = -1;
    if (was) play_selected(a, s);
    else stop_play(a, s);
}

static int on_key(app *a, review *s, const SDL_Event *e)
{
    SDL_Keycode k = e->key.key;
    SDL_Keymod mod = e->key.mod;
    if (mod & (SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_GUI)) return 0;
    if (k == SDLK_ESCAPE && s->confirm) {
        s->confirm = 0;
        return 1;
    }
    if (s->state == RV_NONE) return 0;
    int shift = (mod & SDL_KMOD_SHIFT) != 0;
    switch (k) {
    case SDLK_UP: case SDLK_DOWN:
        if (s->state == RV_READY) step_note(a, s, k == SDLK_UP ? -1 : 1);
        return 1;
    case SDLK_HOME: case SDLK_END:
        if (s->state == RV_READY) step_note(a, s, k == SDLK_HOME ? -s->n_notes : s->n_notes);
        return 1;
    case SDLK_LEFT: case SDLK_RIGHT:
        move_playhead(a, s, (k == SDLK_LEFT ? -1 : 1) * (shift ? 10.0 : 1.0));
        return 1;
    case SDLK_SPACE: toggle_pause(a, s); return 1;
    case SDLK_RETURN: case SDLK_KP_ENTER: play_selected(a, s); return 1;
    case SDLK_BACKSLASH: case SDLK_PIPE: if (editable(a, s)) cut_here(a, s); return 1;
    case SDLK_J: if (editable(a, s)) join_next(a, s); return 1;
    case SDLK_U: if (editable(a, s)) undo_cuts(a, s); return 1;
    case SDLK_X: if (editable(a, s)) toggle_keep(s, s->sel); return 1;
    case SDLK_E: if (editable(a, s)) rename_start(a, s); return 1;
    case SDLK_O: if (clean_enabled(&s->cs)) set_cleaned(a, s, !s->cleaned); return 1;
    case SDLK_W: save(a, s); return 1;
    default: return 0;
    }
}

static int on_rename(app *a, review *s, const SDL_Event *e)
{
    int r = tf_event(&s->title, e);
    switch (r) {
    case TF_ENTER: rename_commit(a, s); return 1;
    case TF_ESCAPE: s->renaming = 0; app_text_input(a, 0); return 1;
    case TF_TAB: case TF_BACKTAB: {
        rename_commit(a, s);
        int next = s->sel + (r == TF_TAB ? 1 : -1);
        if (next >= 0 && next < s->n_notes) { select_note(a, s, next); rename_start(a, s); }
        return 1;
    }
    case TF_IGNORED: return 0;
    default: return 1;
    }
}

static void line_to(app *a, review *s, float mx)
{
    if (s->state != RV_READY || s->wave_w <= 2) return;
    if (owns_player(a)) stop_play(a, s);
    double f = (mx - s->wave_x - 1) / (s->wave_w - 2);
    if (f < 0) f = 0;
    if (f > 1) f = 1;
    s->playhead = (int64_t)(f * (double)s->n);
    if (s->playhead >= s->n) s->playhead = s->n - 1;
    int i = note_at(s, s->playhead);
    if (i >= 0 && i != s->sel) select_note(a, s, i);
}

static int on_click(app *a, review *s, const SDL_MouseButtonEvent *b)
{
    if (b->button != SDL_BUTTON_LEFT) return 0;
    const ui_hitbox *h = ui_hit_at(&a->ui, b->x, b->y);
    int id = h ? h->id : 0, arg = h ? h->arg : 0;
    if (s->renaming && !(id == VH_TITLE && arg == s->sel)) rename_commit(a, s);
    if (s->confirm == 2 && id != VH_DISCARD) s->confirm = 0;
    switch (id) {
    case VH_WAVE: line_to(a, s, b->x); break;
    case VH_MARK:
        if (s->state == RV_READY) {
            select_note(a, s, arg);
            s->playhead = -1;
            if (b->clicks >= 2) play_selected(a, s);
            else stop_play(a, s);
        }
        break;
    case VH_CUT: if (editable(a, s)) cut_here(a, s); break;
    case VH_JOIN: if (editable(a, s)) join_next(a, s); break;
    case VH_UNDO: if (editable(a, s)) undo_cuts(a, s); break;
    case VH_VERSION: set_cleaned(a, s, arg); break;
    case VH_ROW:
        if (b->clicks >= 2) { select_note(a, s, arg); s->playhead = -1; play_selected(a, s); break; }
        if (arg != s->sel) { select_note(a, s, arg); s->playhead = -1; stop_play(a, s); }
        else toggle_pause(a, s);
        break;
    case VH_TITLE:
        if (arg != s->sel) { select_note(a, s, arg); s->playhead = -1; stop_play(a, s); }
        if (!s->renaming && editable(a, s)) rename_start(a, s);
        break;
    case VH_KEEP: if (editable(a, s)) toggle_keep(s, arg); break;
    case VH_SPLIT_OPT:
        if (editable(a, s)) {
            split_params p = s->confirm == 1 ? s->sp_ask : s->sp;
            if (arg) p.no_split = !p.no_split;
            else p.trim_ends = !p.trim_ends;
            set_split(a, s, &p);
        }
        break;
    case VH_SHORTEST:
        if (editable(a, s)) {
            split_params p = s->confirm == 1 ? s->sp_ask : s->sp;
            p.shortest_note_s = fmin(30, fmax(0, p.shortest_note_s + arg));
            set_split(a, s, &p);
        }
        break;
    case VH_SPLIT_KEEP: keep_split(a, s); break;
    case VH_RESPLIT:
        if (s->confirm == 1) {
            s->confirm = 0;
            if (arg) {
                s->sp = s->sp_ask;
                resplit(a, s);
            }
        }
        break;
    case VH_HISS: if (editable(a, s)) { s->cs.hiss_on = !s->cs.hiss_on; clean_changed(a, s); } break;
    case VH_HUM: if (editable(a, s)) { s->cs.hum_on = !s->cs.hum_on; clean_changed(a, s); } break;
    case VH_HZ:
        if (editable(a, s)) {
            s->cs.hum_f0 = arg ? 60 : 50;
            s->cs.hum_on = 1;
            clean_changed(a, s);
        }
        break;
    case VH_EVEN: if (editable(a, s)) { s->cs.level_on = !s->cs.level_on; clean_changed(a, s); } break;
    case VH_PLAYED:
        if (editable(a, s)) {
            static const double xv[3] = { 0.5, 1, 2 };
            s->cs.speed_coarse = xv[arg < 0 ? 0 : arg > 2 ? 2 : arg];
            clean_changed(a, s);
        }
        break;
    case VH_FINE:
        if (editable(a, s)) {
            s->cs.speed_fine_pct = fmin(5, fmax(-5, round((s->cs.speed_fine_pct + 0.1 * arg) * 10) / 10));
            clean_changed(a, s);
        }
        break;
    case VH_CLEAN_KEEP: keep_clean(a, s); break;
    case VH_AFTER:
        a->set.tr_after_save = !a->set.tr_after_save;
        app_save_settings(a);
        break;
    case VH_DD_LANG: case VH_DD_QUALITY: case VH_DD_FORMAT: open_dd(a, s, id); break;
    case VH_DISCARD: ask_discard(a, s); break;
    case VH_SAVE: save(a, s); break;
    case VH_GO_RECORD: app_set_tab(a, TAB_RECORD); break;
    case VH_IMPORT: record_choose_import(a); break;
    case VH_GO_LIBRARY: app_set_tab(a, TAB_LIBRARY); break;
    case VH_PANEL: break;
    default: return 0;
    }
    return 1;
}

static int on_wheel(app *a, review *s, const SDL_MouseWheelEvent *w)
{
    const ui_hitbox *h = ui_hit_at(&a->ui, w->mouse_x, w->mouse_y);
    float dy = w->y;
    if (w->direction == SDL_MOUSEWHEEL_FLIPPED) dy = -dy;
    int d = dy > 0 ? 1 : dy < 0 ? -1 : 0;
    if (!h || !d) return 0;
    if (h->id == VH_FINE && editable(a, s)) {
        s->cs.speed_fine_pct = fmin(5, fmax(-5, round((s->cs.speed_fine_pct + 0.1 * d) * 10) / 10));
        clean_changed(a, s);
    } else if (h->id == VH_ROW || h->id == VH_TITLE || h->id == VH_KEEP) {
        s->top -= 3 * d;
        if (s->top < 0) s->top = 0;
        if (s->top > s->n_notes - s->rows) s->top = s->n_notes - s->rows > 0 ? s->n_notes - s->rows : 0;
        if (s->sel < s->top) select_note(a, s, s->top);
        if (s->sel >= s->top + s->rows) select_note(a, s, s->top + s->rows - 1);
    } else {
        return 0;
    }
    return 1;
}

static int rv_event(app *a, void *st, const SDL_Event *e)
{
    review *s = st;
    if (s->renaming && (e->type == SDL_EVENT_TEXT_INPUT || e->type == SDL_EVENT_KEY_DOWN)) {
        int r = on_rename(a, s, e);
        if (r) return 1;
    }
    switch (e->type) {
    case SDL_EVENT_KEY_DOWN: return on_key(a, s, e);
    case SDL_EVENT_MOUSE_BUTTON_DOWN: return on_click(a, s, &e->button);
    case SDL_EVENT_MOUSE_WHEEL: return on_wheel(a, s, &e->wheel);
    default: return 0;
    }
}

static void rv_knob(app *a, void *st, int id, int arg, float v, int reset)
{
    review *s = st;
    if (id != VH_KNOB || !editable(a, s)) return;
    if (arg == VK_STRENGTH) {
        clean_settings c;
        start_clean(a, s, &c);
        int nv = reset ? c.hiss_strength : (int)lroundf(v * 20) * 5;
        if (nv == s->cs.hiss_strength && s->cs.hiss_on) return;
        s->cs.hiss_strength = nv;
        s->cs.hiss_on = 1;
        clean_changed(a, s);
        return;
    }
    split_params p = s->confirm == 1 ? s->sp_ask : s->sp, start;
    start_split(a, &start);
    if (arg == VK_PAUSE)
        p.pause_longer_than_s = reset ? start.pause_longer_than_s : 0.5 + round(v * 19) * 0.5;
    else if (arg == VK_QUIET)
        p.quieter_than_db = reset ? start.quieter_than_db : 60 - round(v * 25) * 2;
    else return;
    set_split(a, s, &p);
}

static void rv_transport(app *a, void *st, int action)
{
    review *s = st;
    if (s->state != RV_READY) return;
    switch (action) {
    case TP_PLAY: toggle_pause(a, s); break;
    case TP_STOP:
        stop_play(a, s);
        s->playhead = -1;
        break;
    case TP_PREV: step_note(a, s, -1); break;
    case TP_NEXT: step_note(a, s, 1); break;
    default: break;
    }
}

static void rv_choose(app *a, void *st, int id, int arg, int index)
{
    if (id == MENU_SAVE_FORMAT) format_choose(a, st, index);
    else menu_choose(a, id, arg, index);
}

static void rv_info(app *a, void *st, view_info *vi)
{
    review *s = st;
    int ready = s->state == RV_READY;
    vi->nav_ok = ready && s->n_notes > 1;
    vi->play_ok = ready && s->n_notes > 0;
    vi->playing = owns_player(a) && player_state(a->pl) == PL_PLAYING;
    snprintf(vi->tc_label, sizeof vi->tc_label, "Line");
    fmt_mmss(vi->tc, sizeof vi->tc, ready ? secs(s, line_at(s)) : 0);
    snprintf(vi->tc_sub, sizeof vi->tc_sub, "%s", ready ? "in the side" : "");
    snprintf(vi->chip, sizeof vi->chip, "Review");
    vi->chip_k = ready ? K_ACCENT : K_DIM;
    if (!ready) {
        snprintf(vi->status, sizeof vi->status, "%s", s->state == RV_LOADING ? "reading the side" ELLIPSIS
                 : s->state == RV_FAILED ? "the side cannot be read" : "nothing waiting");
        return;
    }
    int k = kept(s, NULL);
    snprintf(vi->status, sizeof vi->status, "%d of %d %s kept", k, s->n_notes, s->n_notes == 1 ? "note" : "notes");
    snprintf(vi->status_sub, sizeof vi->status_sub, DOT "not saved yet");
}

static void rv_tick(app *a, void *st)
{
    review *s = st;
    if (s->pending_gen != a->pending_gen) load_pending(a, s);
    if (s->playing >= 0 && !owns_player(a) && !s->play_wait) s->playing = -1;
    follow_player(a, s);
    if (s->confirm == 2 && SDL_GetTicks() >= s->confirm_until) s->confirm = 0;
    if (s->saving || s->state == RV_LOADING || s->play_wait) app_wake_in(a, 100);
    if (owns_player(a) && player_state(a->pl) == PL_PLAYING) app_wake_in(a, 50);
}

static void rv_shown(app *a, void *st, int on)
{
    review *s = st;
    s->visible = on;
    if (on) {
        if (s->pending_gen != a->pending_gen || (a->has_pending && s->state == RV_NONE)) load_pending(a, s);
    } else {
        rename_commit(a, s);
        s->confirm = 0;
        stop_play(a, s);
    }
}

static void *rv_create(app *a)
{
    review *s = calloc(1, sizeof *s);
    if (!s) return NULL;
    tf_init(&s->title);
    s->playhead = -1;
    s->playing = -1;
    s->pending_gen = a->pending_gen - 1;     /* load on first show */
    split_params_default(&s->sp);
    clean_settings_default(&s->cs);
    return s;
}

static void rv_destroy(app *a, void *st)
{
    review *s = st;
    (void)a;
    for (int i = s->n_prev - 1; i >= 0; i--) drop_preview(s, i);
    free(s->prev);
    free_notes(s);
    free(s->notes);
    free(s->lv);
    free(s->fine);
    if (s->has_p) lib_pending_free(&s->p);
    tf_free(&s->title);
    free(s);
}

static const help_row rv_help[] = {
    { "click", "in the sound to move the blue line" },
    { "knob", "drag sideways or up, or turn the wheel; double-click: the starting value" },
    { "title", "click a title to name the note" },
    { "keep", "a note that is not kept is left out of the library; the original file stays whole" },
    { "enter", "play the note" },
    { "space", "play or pause" },
    { "\xE2\x86\x91 \xE2\x86\x93", "the note before or after" },
    { "\xE2\x86\x90 \xE2\x86\x92", "move the line 1 s; with shift 10 s" },
    { "|", "cut at the line (the \\ key)" },
    { "j", "join with the next note" },
    { "u", "undo my cuts" },
    { "x", "keep or drop" },
    { "e", "name the note" },
    { "o", "original / cleaned" },
    { "w", "save" },
};

const screen review_screen = {
    "Review", rv_create, rv_destroy, rv_draw, rv_event, rv_tick, NULL, rv_shown, rv_info,
    rv_transport, rv_choose, rv_knob, rv_help, (int)(sizeof rv_help / sizeof *rv_help)
};

/* ---- state for tests and the screenshot mode ---- */

int review_ready(app *a) { review *s = self(a); return s && s->state == RV_READY; }
int review_note_count(app *a) { review *s = self(a); return s ? s->n_notes : 0; }
const rv_note *review_note(app *a, int i) { review *s = self(a); return s && i >= 0 && i < s->n_notes ? &s->notes[i] : NULL; }
int review_selected(app *a) { review *s = self(a); return s ? s->sel : -1; }
void review_select(app *a, int i) { review *s = self(a); if (s && s->state == RV_READY) select_note(a, s, i); }
void review_set_cleaned(app *a, int on) { review *s = self(a); if (s) set_cleaned(a, s, on); }
int64_t review_side_frames(app *a) { review *s = self(a); return s ? s->n : 0; }
int review_sample_rate(app *a) { review *s = self(a); return s ? s->sr : 0; }
int review_hum(app *a) { review *s = self(a); return s ? s->hum : 0; }
int review_split_is_start(app *a) { review *s = self(a); return s && split_is_start(a, s); }
int review_clean_is_start(app *a) { review *s = self(a); return s && clean_is_start(a, s); }

void review_starting_values(app *a)
{
    review *s = self(a);
    if (!s || s->state != RV_READY || s->saving) return;
    split_params p = s->confirm == CF_RESPLIT ? s->sp_ask : s->sp, st;
    start_split(a, &st);
    p.pause_longer_than_s = st.pause_longer_than_s;
    p.quieter_than_db = st.quieter_than_db;
    p.trim_ends = st.trim_ends;
    p.no_split = st.no_split;
    set_split(a, s, &p);
    if (!clean_is_start(a, s)) {
        clean_settings c;
        start_clean(a, s, &c);
        s->cs.hiss_on = c.hiss_on;
        s->cs.hiss_strength = c.hiss_strength;
        s->cs.hum_on = c.hum_on;
        s->cs.hum_f0 = c.hum_f0;
        s->cs.level_on = c.level_on;
        clean_changed(a, s);
    }
}

int review_preview_ready(app *a)
{
    review *s = self(a);
    if (!s || s->state != RV_READY || !s->n_notes) return 0;
    rv_prev *p = find_preview(s, s->notes[s->sel].a, s->notes[s->sel].b);
    return p && p->state == 2;
}

int review_confirm(app *a)
{
    review *s = self(a);
    if (!s) return 0;
    if (s->confirm == 2 && SDL_GetTicks() >= s->confirm_until) return 0;
    return s->confirm;
}

int review_working(app *a)
{
    review *s = self(a);
    if (!s || !s->visible) return 0;
    if (s->pending_gen != a->pending_gen || (a->has_pending && s->state == RV_NONE)) return 1;
    if (s->state == RV_LOADING || s->saving || s->play_wait) return 1;
    if (s->state == RV_READY && s->split_done_gen != s->split_gen) return 1;
    if (s->state != RV_READY || !s->n_notes) return 0;
    const rv_note *n = &s->notes[s->sel];
    if (n->before_state == 1) return 1;
    rv_prev *p = find_preview(s, n->a, n->b);
    return p && p->state == 1;
}

const char *review_message(app *a)
{
    review *s = self(a);
    return s && s->msg[0] && SDL_GetTicks() < s->msg_until ? s->msg : "";
}

int review_open_menu(app *a, const char *name)
{
    review *s = self(a);
    if (!s || !name || s->state != RV_READY) return 0;
    if (!strcmp(name, "language") && s->r_lang[2] > 0) open_dd(a, s, VH_DD_LANG);
    else if (!strcmp(name, "quality") && s->r_quality[2] > 0) open_dd(a, s, VH_DD_QUALITY);
    else if (!strcmp(name, "format") && s->r_format[2] > 0) open_dd(a, s, VH_DD_FORMAT);
    else return 0;
    return 1;
}
