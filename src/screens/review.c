/* Review: see review_screen.h. Layout after docs/mockup/v2 (demo-*.dc.html).
 *
 * The side is read once on the worker (speech levels for the split, waveform
 * peaks, mains hum); it is never held in memory. Splitting again only needs the
 * levels. Cleaned previews are WAV files next to the original (played by the
 * player, reused by Save); the hiss before/after is measured on the worker too.
 * Save can store the original (always a WAV while it waits) as FLAC, MP3 or
 * Opus instead, or put an MP3 or Opus copy beside it (Save options; store.h). */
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
#define SEEK_S 5.0                      /* Back and Forward */
#define NUDGE_S 0.5                     /* Cut earlier and later */
#define TIMES "\xC3\x97"                 /* × */
#define MAX_ZOOM 16                     /* the peaks kept (FINE columns) show this much */

enum { RV_NONE, RV_LOADING, RV_READY, RV_FAILED };
enum { CF_NONE, CF_RESPLIT, CF_DISCARD, CF_AGAIN };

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
    double hiss_db, speech_db;          /* what the split measured (valid with have_lv) */
    int have_lv;
    void *loading;                      /* the load_job running (its progress), or NULL */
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
    Uint64 confirm_until;               /* Discard and Split again ask until then */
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

    /* the deck */
    int loop;                           /* play the selected note again and again */
    double speed;                       /* playback speed, 0.5..2; nothing saved is changed */
    int zoom;                           /* 1 = the whole side, up to MAX_ZOOM */
    int64_t view_a;                     /* first frame shown */
    int64_t seen_line;                  /* the line when the view last followed it */
    int jog_drag;
    float jog_x, jog_turns;             /* where the drag took hold; the wheel's turn */
    int64_t jog_seen;                   /* the line when the wheel last turned with it, -1 none */

    int scale_drag;                     /* the Fewer / More notes slider is being dragged */
    float scale_x, scale_w;             /* its track in the last frame */

    int saving, save_total;
    SDL_AtomicInt save_done;
    int visible;
    /* layout of the last frame */
    float r_save[4];                    /* the Save options button */
    float wave_x, wave_w;
    float bar_x, bar_w;                 /* zoomed: the scroll bar under the waveform */
    int bar_drag;
    float bar_grab;                     /* where in the thumb it was taken, px */
    float low_scroll;                   /* Split and Clean, when the panel is shorter than they are: how far scrolled */
    float low_r[2][4];                  /* the panels' rectangles in the last frame (Split, Clean), for the wheel */
};

static review *self(app *a) { return a->n_screens > TAB_REVIEW ? a->state[TAB_REVIEW] : NULL; }

/* the tabs of the lower row (layout.h), when the window is narrow */
enum { RTAB_NOTES, RTAB_SPLIT, RTAB_CLEAN };

#define TITLE_MAX 400                   /* bytes of a note's title */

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

static int clean_enabled(const clean_settings *c)
{
    return c->hiss_on || c->hum_on || c->level_on || c->speed_on || c->lowcut_on || c->highcut_on || c->clarity_on ||
           c->click_on || c->gate_on;
}

/* Same cleaning result (fields of disabled steps do not matter). */
static int cs_same(const clean_settings *x, const clean_settings *y)
{
    if (x->hiss_on != y->hiss_on || x->hum_on != y->hum_on || x->level_on != y->level_on || x->speed_on != y->speed_on)
        return 0;
    if (x->lowcut_on != y->lowcut_on || x->highcut_on != y->highcut_on || x->clarity_on != y->clarity_on ||
        x->click_on != y->click_on || x->gate_on != y->gate_on)
        return 0;
    if (x->hiss_on && x->hiss_strength != y->hiss_strength) return 0;
    if (x->hum_on && (x->hum_f0 != y->hum_f0 || x->hum_strength != y->hum_strength)) return 0;
    if (x->level_on && fabs(x->level_db - y->level_db) > 1e-9) return 0;
    if (x->lowcut_on && x->lowcut_hz != y->lowcut_hz) return 0;
    if (x->highcut_on && x->highcut_hz != y->highcut_hz) return 0;
    if (x->clarity_on && fabs(x->clarity_db - y->clarity_db) > 1e-9) return 0;
    if (x->click_on && x->click_strength != y->click_strength) return 0;
    if (x->gate_on && fabs(x->gate_db - y->gate_db) > 1e-9) return 0;
    if (x->speed_on && (x->speed_coarse != y->speed_coarse || fabs(x->speed_fine_pct - y->speed_fine_pct) > 1e-9))
        return 0;
    return 1;
}

/* Which preset the cleaning is (CLEAN_PRESET_*), or -1: Custom. The speed repair
 * is not part of a preset. */
static int clean_preset_now(const review *s)
{
    for (int p = 0; p < CLEAN_PRESETS; p++) {
        clean_settings c = s->cs;
        clean_preset(&c, p, s->hum);
        if (cs_same(&c, &s->cs)) return p;
    }
    return -1;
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
    src.speed = s->speed;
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
    c->level_db = st->level_db;
    c->hum_strength = st->hum_strength;
    c->lowcut_on = st->lowcut;
    c->lowcut_hz = st->lowcut_hz;
    c->highcut_on = st->highcut;
    c->highcut_hz = st->highcut_hz;
    c->clarity_on = st->clarity;
    c->clarity_db = st->clarity_db;
    c->click_on = st->click;
    c->click_strength = st->click_strength;
    c->gate_on = st->gate;
    c->gate_db = st->gate_db;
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
           (!c.hum_on || c.hum_f0 == s->cs.hum_f0) && c.level_on == s->cs.level_on &&
           fabs(c.level_db - s->cs.level_db) < 1e-9 && c.hum_strength == s->cs.hum_strength &&
           c.lowcut_on == s->cs.lowcut_on && c.lowcut_hz == s->cs.lowcut_hz && c.highcut_on == s->cs.highcut_on &&
           c.highcut_hz == s->cs.highcut_hz && c.clarity_on == s->cs.clarity_on &&
           fabs(c.clarity_db - s->cs.clarity_db) < 1e-9 && c.click_on == s->cs.click_on &&
           c.click_strength == s->cs.click_strength && c.gate_on == s->cs.gate_on &&
           fabs(c.gate_db - s->cs.gate_db) < 1e-9;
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
    st->level_db = s->cs.level_db;
    st->hum_strength = s->cs.hum_strength;
    st->lowcut = s->cs.lowcut_on;
    st->lowcut_hz = s->cs.lowcut_hz;
    st->highcut = s->cs.highcut_on;
    st->highcut_hz = s->cs.highcut_hz;
    st->clarity = s->cs.clarity_on;
    st->clarity_db = s->cs.clarity_db;
    st->click = s->cs.click_on;
    st->click_strength = s->cs.click_strength;
    st->gate = s->cs.gate_on;
    st->gate_db = s->cs.gate_db;
    if (clean_preset_now(s) >= 0) st->hum_hz = 0;       /* a preset: the hum of each side as found */
    if (clean_preset_now(s) > CLEAN_PRESET_OFF) st->hum = 1;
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
    SDL_AtomicInt permille;             /* how far, 0..1000 */
    SDL_AtomicInt *stopping;            /* the app is quitting: stop reading */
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
        if (SDL_GetAtomicInt(j->stopping)) { j->rc = TC_E_IO; break; }
        SDL_SetAtomicInt(&j->permille, (int)(at >= j->n ? 950 : at * 950 / j->n));   /* the split: the rest */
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
    if (s && s->loading == j) s->loading = NULL;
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
    s->have_lv = s->nlv > 0 && split_measure(s->lv, s->nlv, &s->hiss_db, &s->speech_db) == TC_OK;
    s->fine = j->fine;
    s->nfine = j->nfine;
    j->lv = NULL;
    j->fine = NULL;
    start_clean(a, s, &s->cs);
    s->state = RV_READY;
    s->sel = 0;
    s->zoom = 1;
    s->view_a = 0;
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
    s->have_lv = 0;
    s->nfine = 0;
    if (s->has_p) lib_pending_free(&s->p);
    s->has_p = 0;
    s->state = RV_NONE;
    s->confirm = CF_NONE;
    s->renaming = 0;
    s->confirm_until = 0;
    s->playhead = -1;
    s->edited = 0;
    s->zoom = 1;
    s->view_a = 0;
    s->seen_line = 0;
    s->bar_drag = 0;
    s->scale_drag = 0;
    s->jog_drag = 0;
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
    j->stopping = &a->stopping;
    s->state = RV_LOADING;
    s->loading = j;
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

/* Brings a panel of the lower row up when it is tabs (RTAB_*): the keys that act on the notes list
 * must show it. */
static void show_low(app *a, int item)
{
    lay_show(&a->lay, &a->set.layout[LAY_REVIEW], 1, item);
}

static void rename_start(app *a, review *s)
{
    if (s->state != RV_READY || !s->n_notes) return;
    show_low(a, RTAB_NOTES);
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
    if (nt) utf8_cut(nt, TITLE_MAX);           /* fits every buffer a title is copied to */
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


/* ---- the deck: the line, the view, zoom, speed ---- */

/* The blue line: the play line, or the start of the chosen note. */
static int64_t line_at(const review *s)
{
    if (s->playhead >= 0) return s->playhead;
    return s->n_notes ? s->notes[s->sel].a : 0;
}

static int64_t view_len(const review *s)
{
    int64_t len = s->n / (s->zoom > 0 ? s->zoom : 1);
    return len < 1 ? 1 : len;
}

static void view_clamp(review *s)
{
    if (s->view_a > s->n - view_len(s)) s->view_a = s->n - view_len(s);
    if (s->view_a < 0) s->view_a = 0;
}

/* Zoom in or out; the line keeps its place on the screen (or the middle is kept
 * when the line is out of sight). */
static void set_zoom(review *s, int z)
{
    if (s->state != RV_READY || s->n <= 0) return;
    if (z < 1) z = 1;
    if (z > MAX_ZOOM) z = MAX_ZOOM;
    if (z == s->zoom) return;
    int64_t len = view_len(s), at = line_at(s);
    double rel = at >= s->view_a && at < s->view_a + len ? (double)(at - s->view_a) / (double)len : 0.5;
    int64_t pin = at >= s->view_a && at < s->view_a + len ? at : s->view_a + len / 2;
    s->zoom = z;
    s->view_a = pin - (int64_t)(rel * (double)view_len(s));
    view_clamp(s);
    s->seen_line = at;
}

/* The view goes after the line when the line moved (playing, a click on a note,
 * the keys), not when only the view did (the wheel over the waveform). */
static void view_follow(review *s)
{
    int64_t at = line_at(s);
    if (at == s->seen_line) return;
    s->seen_line = at;
    int64_t len = view_len(s);
    if (len >= s->n) return;
    if (at >= s->view_a && at < s->view_a + len) return;
    if (at < s->view_a - len / 2 || at >= s->view_a + len + len / 2) s->view_a = at - len / 2;
    else if (at < s->view_a) s->view_a = at - len * 7 / 8;
    else s->view_a = at - len / 8;
    view_clamp(s);
}

/* The scroll bar's thumb taken at bar_grab, now under x. */
static void bar_to(review *s, float x)
{
    if (s->zoom <= 1 || s->bar_w <= 0) return;
    int64_t vl = view_len(s);
    float th = fmaxf(16, s->bar_w / s->zoom), room = s->bar_w - th;
    double f = room > 0 ? (x - s->bar_grab - s->bar_x) / room : 0;
    s->view_a = (int64_t)(f * (double)(s->n - vl));
    view_clamp(s);
}

static void scroll_view(review *s, int notches)
{
    if (s->zoom <= 1) return;
    s->view_a += (int64_t)notches * view_len(s) / 8;
    view_clamp(s);
}

/* Moves the line by ds seconds. Where a note plays and the line stays in it, it
 * plays on from there; with follow, a playing deck goes on into the note it
 * reaches. Otherwise the line moves and playing stops. */
static void seek_line(app *a, review *s, double ds, int follow)
{
    if (s->state != RV_READY || !s->n_notes) return;
    int64_t at = line_at(s) + (int64_t)(ds * s->sr);
    if (at < 0) at = 0;
    if (at >= s->n) at = s->n - 1;
    if (owns_player(a) && s->playing >= 0 && s->playing < s->n_notes) {
        const rv_note *n = &s->notes[s->playing];
        double len = player_len(a->pl);
        if (at >= n->a && at < n->b && len > 0) {
            player_seek(a->pl, (double)(at - n->a) / (double)(n->b - n->a) * len);
            s->playhead = at;
            return;
        }
        int i = note_at(s, at);
        if (follow && player_state(a->pl) == PL_PLAYING && i >= 0) {
            s->playhead = at;
            select_note(a, s, i);
            start_play(a, s, i, (double)(at - s->notes[i].a) / (double)(s->notes[i].b - s->notes[i].a));
            return;
        }
    }
    move_playhead(a, s, ds);
}

static void set_speed(app *a, review *s, double v)
{
    s->speed = v < 0.5 ? 0.5 : v > 2 ? 2 : v;
    if (owns_player(a)) player_set_speed(a->pl, s->speed);
}

/* The speed knob goes in 20 steps from 0.5 to 2, the middle one 1: a twentieth
 * (0.05) each below 1, a tenth above. */
static double speed_of(float v)
{
    int k = (int)lround(v * 20) - 10;
    return k < 0 ? 1 + 0.05 * k : 1 + 0.1 * k;
}

static float speed_knob(double sp)
{
    int k = sp < 1 ? (int)lround((sp - 1) / 0.05) : (int)lround((sp - 1) / 0.1);
    return (float)(k + 10) / 20;
}

/* ---- note edges: start and end here, nudge ---- */

/* Moves the start (which 0) or end (1) of note i to frame f. A neighbour that the
 * new place runs into is cut back to it; with pull, one that touched the old
 * place (a cut) goes along. Both parts keep at least 0.5 s. Counts as a hand cut
 * (Undo my cuts). */
static int move_edge(app *a, review *s, int i, int which, int64_t f, int pull)
{
    if (s->state != RV_READY || i < 0 || i >= s->n_notes) return 0;
    rv_note *n = &s->notes[i];
    rv_note *o = which ? (i + 1 < s->n_notes ? &s->notes[i + 1] : NULL) : (i > 0 ? &s->notes[i - 1] : NULL);
    int64_t half = half_second(s), *mine = which ? &n->b : &n->a, *theirs = o ? (which ? &o->a : &o->b) : NULL;
    if (f < 0) f = 0;
    if (f > s->n) f = s->n;
    if (f == *mine) return 0;
    int drag = o && ((which ? f > *theirs : f < *theirs) || (pull && *theirs == *mine));
    int ok = which ? f - n->a >= half : n->b - f >= half;
    if (ok && drag) ok = which ? o->b - f >= half : f - o->a >= half;
    if (!ok) {
        say(a, s, K_ORANGE, 5000, "a note must stay at least 0.5 s long");
        return 0;
    }
    stop_play(a, s);
    *mine = f;
    n->before_state = 0;
    if (drag) {
        *theirs = f;
        o->before_state = 0;
    }
    s->edited = 1;
    prune_previews(s, 1);
    select_note(a, s, i);
    return 1;
}

/* Start here, End here: the chosen note starts or ends at the line. */
static void edge_here(app *a, review *s, int which)
{
    if (s->state != RV_READY || !s->n_notes) return;
    if (s->playhead < 0) {
        say(a, s, K_ORANGE, 5000, "put the line where the note should %s: click the waveform", which ? "end" : "start");
        return;
    }
    move_edge(a, s, s->sel, which, s->playhead, 0);
}

/* The cut next to the line (the nearer end of the chosen note) 0.5 s earlier or later. */
static void nudge(app *a, review *s, int dir)
{
    if (s->state != RV_READY || !s->n_notes) return;
    const rv_note *n = &s->notes[s->sel];
    int64_t at = line_at(s);
    int which = llabs(at - n->a) <= llabs(at - n->b) ? 0 : 1;
    move_edge(a, s, s->sel, which, (which ? n->b : n->a) + dir * (int64_t)(NUDGE_S * s->sr), 1);
}

static void keep_all(review *s, int on)
{
    if (s->state != RV_READY) return;
    for (int i = 0; i < s->n_notes; i++) s->notes[i].keep = on;
}

/* Split again with the knobs as they are; the hand cuts go, so it asks first (a
 * second click within 5 s) when there are any. */
static void split_again(app *a, review *s)
{
    if (s->state != RV_READY || s->saving) return;
    if (s->confirm == CF_RESPLIT) {                 /* the question a knob asked: yes */
        s->confirm = 0;
        s->sp = s->sp_ask;
        resplit(a, s);
        return;
    }
    if (s->edited && !(s->confirm == CF_AGAIN && SDL_GetTicks() < s->confirm_until)) {
        s->confirm = CF_AGAIN;
        s->confirm_until = SDL_GetTicks() + 5000;
        app_wake_in(a, 5001);
        return;
    }
    s->confirm = 0;
    resplit(a, s);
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
    if (ui_menu_is_open(&a->ui, MENU_SAVE)) ui_menu_close(&a->ui);   /* Save options wait for the save */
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

/* From the strip of the side panel down to the waveform: one row of icon keys
 * in groups (editing, then the deck) and the deck's wheel and knobs at the right. */
#define DECK_H 60
#define DECK2_H 82                      /* the deck in two rows: the keys, then the speed, the volume and the version */
#define DECK_WIDE 880                   /* a side panel narrower than this has the two rows */
#define LOW_H 340                       /* Notes, Split, Clean: what their contents need (Clean with its knobs) */
/* The panels' default shares (their sizes at 1440 x 900) and the least each needs. */
#define SIDE_MIN (UI_STRIP + 1 + DECK_H + 100 + 21)     /* the waveform keeps at least 100 */
#define LOW_MIN LOW_H                   /* below this Clean's rows run into each other */
#define LOW_TAB_MIN 130                 /* a tab of the lower row, under its strip: what is taller scrolls */
#define NOTES_MIN 320
#define SPLIT_MIN 250
#define CLEAN_MIN 380
#define SPLIT_MAX 380                   /* what the contents of Split and Clean can use: Notes gets the rest */
#define CLEAN_MAX 560
/* Split and Clean: one spacing scale (logical px) and one grid. The contents sit PAD in from the
 * sides and start LOW_TOP under the strip in both panels, so side by side their rows line up. */
#define SP_XS 4
#define SP_S 8
#define SP_M 12
#define SP_L 16
#define SP_XL 24
#define PAD SP_L                        /* inside the Split and Clean panels, left and right */
#define LOW_TOP SP_M                    /* from the strip down to the first row */
#define LOW_LINE 12                     /* a line of small text (a label, a count) */
#define LOW_ROW 24                      /* a row of switches (Off | Light | Strong, Half | Right | Double) */
#define TOOL_COLS 4                     /* Clean: four tools a row */
#define TOOL_KNOB 44
#define CLEAN_W 412                     /* Clean's default share (its width at 1440 x 900) */
#define METER_ROW 16                    /* Clean's hiss meters */
/* The last row's middle under the first row's top, in both panels: Clean's hiss meters (the
 * presets, two rows of tools, the line, the speed row, the label, the meters), Split's count. */
#define LOW_LAST (LOW_ROW + SP_M + 2 * (TOOL_KNOB + KNOB_TEXT) + SP_M + SP_S + 1 + SP_S + LOW_ROW + SP_M + LOW_LINE \
                  + SP_S + METER_ROW / 2)

#define IKEY 30                         /* an icon key, square */

/* One icon key at *bx, which moves on past it; dim: drawn faint, no hit box. */
static void icon_key(ui *u, float *bx, float by, int icon, int kind, int dim, int id, int arg, const char *tip)
{
    ui_key_face(u, *bx, by, IKEY, IKEY, kind, !dim && ui_hover(u, *bx, by, IKEY, IKEY));
    uint32_t c = dim ? UK(u, K_FAINT) : kind == KEY_PLAIN ? UK(u, K_TEXT) : UK(u, K_ONACCENT);
    ui_icon(u, icon, *bx + IKEY / 2, by + IKEY / 2, c);
    if (!dim) {
        ui_hit(u, *bx, by, IKEY, IKEY, id, arg);
        ui_tip(u, tip);
    }
    *bx += IKEY + 3;
}

/* The gap between two groups of keys, with a thin rule in it. */
static void key_gap(ui *u, float *bx, float by)
{
    *bx += 6;
    ui_rect(u, *bx, by + 5, 1, IKEY - 10, UK(u, K_EDGE));
    *bx += 9;
}

/* A knob with its name and value to the right of it (the volume's look): 44 high
 * at x, centred on cy. */
static void side_knob_sized(ui *u, float x, float cy, float size, float v, int steps, int id, int arg,
                            const char *name, const char *value, const char *tip)
{
    ui_knob_sized(u, x, cy - size / 2, size, v, steps, id, arg);
    ui_tip(u, tip);
    ui_label(u, x + size + 8, cy - 8, name, UK(u, K_DIM));
    ui_str(u, ui_f(T_MONO, 12), x + size + 8, cy + 8, value, UK(u, K_TEXT));
}

/* The deck's height: one row, or in a narrower side panel two. */
static float deck_h(float w) { return w < DECK_WIDE ? DECK2_H : DECK_H; }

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

    /* right to left: Original | Cleaned, the volume, the speed, the jog wheel; in a narrow panel the keys
     * have a row to themselves and these are under them (smaller knobs, no wheel unless it fits) */
    int two = w < DECK_WIDE;
    float kc = two ? top + 10 + IKEY / 2.0f : top + 8 + 22, right = x + w - 10, ky = kc - IKEY / 2;
    float kc2 = two ? top + 10 + IKEY + 8 + 16 : kc, ksz = two ? 32 : 44;
    const char *ver[2] = { "Original", "Cleaned" };
    float sw = ui_seg_w(u, ver, 2, 10);
    int can_clean = clean_enabled(&s->cs);
    ui_seg(u, right - sw, kc2 - 11, sw, 22, ver, 2, s->cleaned && can_clean, can_clean ? 0 : 2, VH_VERSION);
    ui_tip(u, can_clean ? "Hear the note as recorded or cleaned \xC2\xB7 O"
                        : "Every cleaning tool is off, so there is nothing cleaned to hear: switch one on with the light at its knob");
    ui_font lb = ui_label_font(u), mf = ui_f(T_MONO, 12);
    float vw = fmaxf(ui_str_w(u, lb, "Volume"), ui_str_w(u, mf, "100 %"));
    float kx = right - sw - 16 - vw - 8 - ksz;
    snprintf(meta, sizeof meta, "%d %%", a->set.volume);
    side_knob_sized(u, kx, kc2, ksz, a->set.volume / 100.0f, 20, VH_VOLUME, 0, "Volume", meta,
                    "Volume of what you hear here and in the library \xC2\xB7 drag or turn; double-click: 67 %");
    char sv[16];
    snprintf(sv, sizeof sv, s->speed < 0.995 ? "%.2f" TIMES : "%.1f" TIMES, s->speed);
    float sx = kx - 16 - fmaxf(ui_str_w(u, lb, "Speed"), ui_str_w(u, mf, "0.50" TIMES)) - 8 - ksz;
    side_knob_sized(u, sx, kc2, ksz, speed_knob(s->speed), 20, VH_KNOB, VK_SPEED, "Speed", sv,
                    "Listen faster or slower; nothing saved changes \xC2\xB7 drag or turn; double-click: 1" TIMES);
    float jd = two ? 36 : 44, jx = two ? right - jd : sx - 30 - jd;

    /* left to right: cut, join, undo, split again | start, end, the cut earlier,
     * later | 5 s back, on | loop | zoom out, how far, zoom in */
    float bx = x + 10;
    int can_edit = s->state == RV_READY && s->n_notes > 0 && !s->saving;
    icon_key(u, &bx, ky, ICON_CUT, KEY_PLAIN, 0, VH_CUT, 0, "Cut the note in two at the blue line \xC2\xB7 \\");
    int can_join = s->sel + 1 < s->n_notes;
    static char join[64];               /* static: the tooltip is drawn after this returns */
    join[0] = 0;
    if (can_join) snprintf(join, sizeof join, "Join note %d with %d \xC2\xB7 J", s->sel + 1, s->sel + 2);
    icon_key(u, &bx, ky, ICON_JOIN, KEY_PLAIN, !can_join, VH_JOIN, 0, join);
    icon_key(u, &bx, ky, ICON_UNDO, KEY_PLAIN, !s->edited, VH_UNDO, 0, "Undo my cuts: back to the cuts the split found \xC2\xB7 U");
    int asking = s->confirm == CF_AGAIN && SDL_GetTicks() < s->confirm_until;
    icon_key(u, &bx, ky, ICON_RESPLIT, asking ? KEY_REC : KEY_PLAIN, s->saving, VH_AGAIN, 0,
             asking ? "Click again to split once more; the cuts I made go"
                    : "Split again with the Split knobs; the cuts I made go");
    key_gap(u, &bx, ky);
    icon_key(u, &bx, ky, ICON_START, KEY_PLAIN, !can_edit || s->playhead < 0, VH_START_HERE, 0,
             "Start here: the chosen note starts at the blue line \xC2\xB7 [");
    icon_key(u, &bx, ky, ICON_END, KEY_PLAIN, !can_edit || s->playhead < 0, VH_END_HERE, 0,
             "End here: the chosen note ends at the blue line \xC2\xB7 ]");
    icon_key(u, &bx, ky, ICON_NUDGE_L, KEY_PLAIN, !can_edit, VH_NUDGE, -1,
             "Cut earlier: the cut next to the blue line moves 0.5 s earlier \xC2\xB7 <");
    icon_key(u, &bx, ky, ICON_NUDGE_R, KEY_PLAIN, !can_edit, VH_NUDGE, 1,
             "Cut later: the cut next to the blue line moves 0.5 s later \xC2\xB7 >");
    key_gap(u, &bx, ky);
    icon_key(u, &bx, ky, ICON_BACK, KEY_PLAIN, s->state != RV_READY, VH_SEEK, -1, "5 s back \xC2\xB7 ,");
    icon_key(u, &bx, ky, ICON_FWD, KEY_PLAIN, s->state != RV_READY, VH_SEEK, 1, "5 s on \xC2\xB7 .");
    icon_key(u, &bx, ky, ICON_LOOP, s->loop ? KEY_ON : KEY_PLAIN, 0, VH_LOOP, 0,
             s->loop ? "Loop note: on; the chosen note plays again and again \xC2\xB7 L"
                     : "Loop note: play the chosen note again and again \xC2\xB7 L");
    key_gap(u, &bx, ky);
    icon_key(u, &bx, ky, ICON_ZOOM_OUT, KEY_PLAIN, s->zoom <= 1, VH_ZOOM, -1, "Zoom out: more of the side \xC2\xB7 " MINUS);
    char zt[16];
    snprintf(zt, sizeof zt, "%d" TIMES, s->zoom);
    float zw = ui_str_w(u, mf, "16" TIMES);
    ui_str_c(u, mf, bx + zw / 2, kc, zt, UK(u, s->zoom > 1 ? K_TEXT : K_DIM));
    bx += zw + 3;
    icon_key(u, &bx, ky, ICON_ZOOM_IN, KEY_PLAIN, s->zoom >= MAX_ZOOM, VH_ZOOM, 1,
             "Zoom in: look closer; turn the wheel over the sound to move along \xC2\xB7 +");

    /* the jog wheel, when there is room for it */
    if (bx + 8 <= jx) {
        ui_jog(u, jx, kc - jd / 2, jd, s->jog_turns, VH_JOG, 0);
        ui_tip(u, "Drag or turn the wheel to scrub: it moves the blue line along the side");
    }

    /* the waveform with the notes over it (zoomed: part of the side) */
    float wx = x + 10, wy = top + deck_h(w), ww = w - 20;
    s->wave_x = wx;
    s->wave_w = ww;
    int64_t va = s->view_a, vl = view_len(s), vb = va + vl;
    ui_box(u, wx, wy, ww, wh, u->t->r_lane, UK(u, K_WELL), UK(u, K_EDGE));
    ui_hit(u, wx, wy, ww, wh, VH_WAVE, 0);
    ui_clip(u, wx + 1, wy + 1, ww - 2, wh - 2);
    int nb = (int)(ww / 4.8f);
    if (nb > 400) nb = 400;
    if (nb < 10) nb = 10;
    float pk[400];
    side_peaks(s, va, vb, pk, nb);
    float mx = 0;
    for (int i = 0; i < nb; i++)
        if (pk[i] > mx) mx = pk[i];
    float ay = wy + 22, ah = wh - 22 - 2 - (s->zoom > 1 ? 12 : 0), gap = 1, bw = (ww - 2 - (nb - 1) * gap) / nb;
    for (int i = 0; i < nb; i++) {
        int64_t f = va + (int64_t)((i + 0.5) * (double)vl / nb);
        int ni = note_at(s, f);
        uint32_t c = ni < 0 ? UK(u, K_LEDOFF) : ni == s->sel ? UK(u, K_ACCENT)
                   : s->notes[ni].keep ? UK(u, K_WAVE) : UK(u, K_CLIPHEAD);
        /* square root: speech fills the height, a few loud clicks do not flatten it,
         * and the hiss between the notes stays low */
        float v = mx > 0 ? sqrtf(pk[i] / mx) : 0;
        float bh = fmaxf(2, ah * 0.96f * v);
        ui_rect(u, wx + 1 + i * (bw + gap), ay + (ah - bh) / 2, bw, bh, c);
    }
    /* note labels and their start lines */
    ui_font lf = ui_f(T_SEMI, 11);
    double px = (ww - 2) / (double)vl;                 /* wave pixels per frame */
    for (int i = 0; i < s->n_notes; i++) {
        const rv_note *n = &s->notes[i];
        if (n->b <= va || n->a >= vb) continue;
        float lx = wx + 1 + (float)((double)(n->a - va) * px);
        float rx = wx + 1 + (float)((double)(n->b - va) * px);
        float cl = fmaxf(lx, wx + 1), cr = fminf(rx, wx + ww - 1);       /* what is in view */
        float lw = cr - cl;
        if (lw < 3) lw = 3;
        int on = i == s->sel;
        uint32_t bg = on ? UK(u, K_ACCENT) : n->keep ? UK(u, K_CLIPHEAD) : UK(u, K_CLIPBODY);
        uint32_t fg = on ? UK(u, K_ONACCENT) : n->keep ? UK(u, K_TEXT) : UK(u, K_DIM);
        ui_rect(u, cl, wy + 2, lw, 18, bg);
        if (n->a >= va) {
            ui_rect(u, lx, wy + 2, 2, 18, UK(u, K_ACCENT));
            ui_rect_a(u, lx, wy + 20, 1, wh - 21, UK(u, K_ACCENT), 0.6f);
        }
        char t[300], lb[400], l2[16];
        note_title(s, i, t, sizeof t);
        fmt_mmss(l2, sizeof l2, secs(s, n->b - n->a));
        snprintf(lb, sizeof lb, "%d" DOT "%s" DOT "%s", i + 1, t, l2);
        if (lw > 14) {
            ui_clip(u, cl + 2, wy + 2, lw - 2, 18);
            ui_str(u, lf, cl + 8, wy + 11, lb, fg);
            ui_unclip(u);
        }
        ui_hit(u, cl, wy + 2, lw, 18, VH_MARK, i);
    }
    /* the blue line */
    int64_t lf_ = line_at(s);
    if (lf_ >= va && lf_ < vb) {
        float cx = wx + 1 + (float)((double)(lf_ - va) * px);
        ui_rect(u, cx - 1, wy + 20, 2, wh - 21, UK(u, K_CURSOR));
        char ct[16];
        fmt_mmss(ct, sizeof ct, secs(s, lf_));
        ui_font tf = ui_f(T_MONO, 10);
        float ctw = ui_str_w(u, tf, ct);
        float ctx = cx + 6 + ctw > wx + ww - 4 ? cx - 6 - ctw : cx + 6;
        ui_str(u, tf, ctx, wy + wh - 3 - 6 - (s->zoom > 1 ? 13 : 0), ct, UK(u, K_CURSOR));
    }
    /* zoomed: a bar with where the view is in the side; drag it to move along */
    if (s->zoom > 1) {
        float tx = wx + 6, tw = ww - 12, by = wy + wh - 10;
        float th = fmaxf(16, tw / s->zoom), thx = tx + (tw - th) * (float)((double)va / (double)(s->n - vl > 0 ? s->n - vl : 1));
        int hot = s->bar_drag || ui_hover(u, tx, by - 4, tw, 14);
        s->bar_x = tx;
        s->bar_w = tw;
        ui_rrect(u, tx, by, tw, 6, 3, UK(u, K_KEY));
        ui_rrect(u, thx, by, th, 6, 3, hot ? ui_bright(UK(u, K_ACCENT), 1.15f) : UK(u, K_ACCENT));
        ui_hit(u, tx, by - 4, tw, 14, VH_SCROLL, 0);
        ui_tip(u, "Drag to move along the side \xC2\xB7 or the mouse wheel over the waveform");
    }
    ui_unclip(u);

    /* time ticks */
    ui_font tf = ui_f(T_MONO, 10);
    float ty = wy + wh + 3 + 6;
    for (int k = 0; k <= 5; k++) {
        char t[16];
        fmt_mmss(t, sizeof t, secs(s, va + vl * k / 5));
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
    /* in the strip: every note in or out */
    {
        int can_edit = s->state == RV_READY && s->n_notes > 0 && !s->saving;
        int k = kept(s, NULL), drop_ok = can_edit && k > 0, keep_ok = can_edit && k < s->n_notes;
        float rr = x + w - 8, cy = y + UI_STRIP / 2.0f;
        rr -= ui_hb(u, rr, cy, "Drop all", UK(u, drop_ok ? K_DIM : K_FAINT), drop_ok ? VH_KEEP_ALL : 0, 0) + 4;
        if (drop_ok) ui_tip(u, "Leave every note out of the library");
        ui_hb(u, rr, cy, "Keep all", UK(u, keep_ok ? K_ACCENT : K_FAINT), keep_ok ? VH_KEEP_ALL : 0, 1);
        if (keep_ok) ui_tip(u, "Every note goes into the library");
    }
    cols c;
    /* a narrow panel gives the wave's room to the title first */
    int has_start = w >= 350;           /* the start gives way when the panel is narrow */
    float room = w - 2 - 24 - 50 - (26 + (has_start ? 60 : 0) + 60 + 44), wave = fminf(150, room - 130);
    int has_wave = wave >= 64;
    float spec[6] = { 26, 0, has_wave ? wave : 1, has_start ? 60 : 1, 60, 44 };
    cols_layout(&c, x + 1, w - 2, spec, 6, 10, 12);
    const char *heads[6] = { "#", "Title", has_wave ? "Wave" : "", has_start ? "Start" : "", "Length", "Keep" };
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
        if (has_start) {
            fmt_mmss(t, sizeof t, secs(s, n->a));
            ui_str(u, m, c.x[3], cy, t, UK(u, K_DIM));
        }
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

/* The value a knob of the later steps shows at position v (0..1), in steps of its own. */
static double knob_value(float v, double mn, double mx, double step)
{
    return mn + round((double)v * (mx - mn) / step) * step;
}

static float knob_pos(double x, double mn, double mx) { return (float)((x - mn) / (mx - mn)); }

/* Under a knob: its value (a line of KNOB_VALUE_H), then its name (LOW_LINE); KNOB_TEXT in all. */
#define KNOB_VALUE_H 14
#define KNOB_TEXT (SP_XS + KNOB_VALUE_H + 2 + LOW_LINE)
_Static_assert(UI_STRIP + 1 + LOW_TOP + LOW_LAST + METER_ROW / 2 + SP_M <= LOW_H, "Split and Clean fit LOW_H");

static void knob_text(ui *u, float cx, float ky, float size, const char *value, const char *label, uint32_t vk,
                      uint32_t lk)
{
    ui_str_c(u, ui_f(T_MONO, 12), cx, ky + size + SP_XS + KNOB_VALUE_H / 2, value, vk);
    ui_str_c(u, ui_label_font(u), cx, ky + size + SP_XS + KNOB_VALUE_H + 2 + LOW_LINE / 2, label, lk);
}

/* A knob with its value and label under it (.kb), centred on cx. */
static void knob_block(ui *u, float cx, float y, float size, float v, int steps, int arg, const char *value,
                       const char *label)
{
    ui_knob_sized(u, cx - size / 2, y, size, v, steps, VH_KNOB, arg);
    knob_text(u, cx, y, size, value, label, UK(u, K_TEXT), UK(u, K_DIM));
}

static float keep_button(app *a, float right, float cy, int same, int id)
{
    ui *u = &a->ui;
    if (same) return ui_hb(u, right, cy, "Starting values \xE2\x9C\x93", UK(u, K_DIM), 0, 0);
    float w = ui_hb(u, right, cy, "Keep as starting values", UK(u, K_ACCENT), id, 0);
    ui_tip(u, "Every new side starts with these values");
    return w;
}

/* The nearest slider position to the split's values (for a hand-set split, which is
 * drawn as a hollow thumb there). */
static int scale_near(const split_params *p)
{
    int at = split_scale_of(p->pause_longer_than_s, p->quieter_than_db), best = SPLIT_SCALE_DEFAULT;
    double bd = 1e9;
    for (int i = 0; at < 0 && i <= SPLIT_SCALE_MAX; i++) {
        double ps, q;
        split_scale(i, &ps, &q);
        double d = fabs(log(ps / p->pause_longer_than_s));
        if (d < bd) { bd = d; best = i; }
    }
    return at < 0 ? best : at;
}

/* The Fewer notes / More notes slider: a label at each end, the track with a tick at each
 * position and the thumb; click or drag. y is the top; SCALE_H tall (the labels, SP_S, the
 * thumb and the ticks under the track). */
#define SCALE_H (LOW_LINE + SP_S + 20)

static void draw_scale(ui *u, review *s, const split_params *p, float x, float y, float w)
{
    ui_font lf = ui_f(T_SANS, 11);
    ui_str(u, lf, x, y + LOW_LINE / 2, "Fewer notes", UK(u, K_DIM));
    ui_str_r(u, lf, x + w, y + LOW_LINE / 2, "More notes", UK(u, K_DIM));
    float tx = x + 9, tw = w - 18, ty = y + LOW_LINE + SP_S + 8;    /* the thumb's middle: 8 under its top */
    int pos = scale_near(p), exact = split_scale_of(p->pause_longer_than_s, p->quieter_than_db) >= 0 && !p->no_split;
    s->scale_x = tx;
    s->scale_w = tw;
    ui_rrect(u, tx, ty - 2, tw, 4, 2, UK(u, K_WELL));
    for (int i = 0; i <= SPLIT_SCALE_MAX; i++)
        ui_rect(u, tx + tw * i / SPLIT_SCALE_MAX - 0.5f, ty + 6, 1, i == SPLIT_SCALE_DEFAULT ? 5 : 3, UK(u, K_FAINT));
    float cx = tx + tw * pos / SPLIT_SCALE_MAX;
    int hot = s->scale_drag || ui_hover(u, x, ty - 12, w, 24);
    uint32_t face = hot ? ui_bright(UK(u, K_ACCENT), 1.15f) : UK(u, K_ACCENT);
    ui_circle(u, cx, ty, 8, UK(u, K_FAINT));
    ui_circle(u, cx, ty, 6.5f, exact ? face : UK(u, K_WELL));
    if (!exact) ui_circle(u, cx, ty, 3, UK(u, K_DIM));
    ui_hit(u, x, ty - 12, w, 24, VH_SCALE, 0);
    ui_tip(u, "More notes cuts at shorter pauses; fewer only at long ones \xC2\xB7 click or drag; double-click: the usual setting");
}

/* Split and Clean keep their contents LOW_H tall; in a shorter panel they scroll (the wheel), and
 * the bar shows it. Returns the offset to draw at (<= 0). */
static float low_offset(review *s, float h)
{
    float most = LOW_H > h ? LOW_H - h : 0;
    if (s->low_scroll > most) s->low_scroll = most;
    if (s->low_scroll < 0) s->low_scroll = 0;
    return -s->low_scroll;
}

static void low_bar(ui *u, const review *s, float x, float top, float y, float w, float h)
{
    float most = LOW_H > h ? LOW_H - h : 0;
    if (most <= 0) return;
    float vh = y + h - 6 - top, th = vh * vh / (vh + most);
    ui_rrect_a(u, x + w - 6, top + 2 + (vh - th) * s->low_scroll / most, 3, th, 1.5f, UK(u, K_DIM), 0.6f);
}

static void draw_split(app *a, review *s, float x, float y, float w, float h)
{
    ui *u = &a->ui;
    float top = ui_panel(u, x, y, w, h, "Split", NULL);
    ui_hit(u, x, y, w, h, VH_PANEL, 0);
    keep_button(a, x + w - 8, y + UI_STRIP / 2, split_is_start(a, s), VH_SPLIT_KEEP);
    const split_params *p = s->confirm == 1 ? &s->sp_ask : &s->sp;
    ui_clip(u, x + 1, top, w - 2, y + h - top - 1);
    int first_hit = u->n_hits;
    memcpy(s->low_r[0], (float[4]){ x, y, w, h }, sizeof s->low_r[0]);
    float off = low_offset(s, h);                   /* a taller panel: the contents stay at the top */
    float lx = x + PAD, iw = w - 2 * PAD;
    /* top to bottom, SP_M apart: the slider, the knobs, the switches, the levels, and at the
     * bottom what the split did (or the question about hand cuts), level with Clean's last row */
    float y0 = top + off + LOW_TOP, cy = y0;
    draw_scale(u, s, p, lx, cy, iw);
    cy += SCALE_H + SP_M;
    float by = y0 + LOW_LAST;

    {
        char v1[32], v2[32], v3[32];
        snprintf(v1, sizeof v1, "%.1f s", p->pause_longer_than_s);
        snprintf(v2, sizeof v2, MINUS "%.0f dB", p->quieter_than_db);
        snprintf(v3, sizeof v3, "%.0f s", p->shortest_note_s);
        /* the knobs in a row, the two switches under them */
        float ks = fminf(48, iw / 3 - 24);
        if (ks < 36) ks = 36;
        float ky = cy, cw = iw / 3;
        knob_block(u, lx + cw * 0.5f, ky, ks, (float)((p->pause_longer_than_s - 0.5) / 9.5), 19, VK_PAUSE, v1, "Pause");
        ui_tip(u, "Pause length: longer pauses start a new note \xC2\xB7 drag or turn; double-click: starting value");
        knob_block(u, lx + cw * 1.5f, ky, ks, (float)((60 - p->quieter_than_db) / 50), 25, VK_QUIET, v2, "Quiet below");
        ui_tip(u, "How far under the speech a pause is (on a hissy tape: between hiss and speech) \xC2\xB7 drag or turn; double-click: starting value");
        knob_block(u, lx + cw * 2.5f, ky, ks, (float)(p->shortest_note_s / 30), 30, VK_SHORTEST, v3, "Shortest");
        ui_tip(u, "Notes shorter than this are left out \xC2\xB7 drag or turn; double-click: starting value");
        cy = ky + ks + KNOB_TEXT + SP_M;
        /* the switches: rows of 20, SP_XS apart */
        ui_toggle(u, lx, cy + 10, "trim silence at both ends", NULL, p->trim_ends, 0, VH_SPLIT_OPT, 0);
        ui_toggle(u, lx, cy + 20 + SP_XS + 10, "do not cut, keep the side as one note", NULL, p->no_split, 0,
                  VH_SPLIT_OPT, 1);
        cy += 2 * 20 + SP_XS;

        /* over the bottom row: where the hiss and the speech of the side sit, and
         * where quiet starts between them (what Quiet below picks). The label, SP_S, the bar
         * (its marks 5 over it, 8 tall), the readings under it; SP_M over the bottom row. */
        float gy = by - LOW_LINE / 2 - SP_M - 36;
        if (s->have_lv && s->speech_db > -90 && gy - 5 - SP_S - LOW_LINE >= cy + SP_M) {
            double thr = split_threshold_db(s->hiss_db, s->speech_db, p->quieter_than_db);
            double lo = fmin(s->hiss_db, thr) - 8, hi = s->speech_db + 8;
            float gx = lx, gw = iw;
#define GX(db) (gx + gw * (float)(((db) - lo) / (hi - lo)))
            ui_font f = ui_f(T_MONO, 10);
            char t[32];
            ui_label(u, gx, gy - 5 - SP_S - LOW_LINE / 2, "Levels of this side", UK(u, K_DIM));
            ui_rrect(u, gx, gy, gw, 8, 3, UK(u, K_WELL));
            ui_rect_a(u, gx, gy, GX(thr) - gx, 8, UK(u, K_FAINT), 0.9f);                  /* counts as a pause */
            ui_rect_a(u, GX(thr), gy, GX(s->speech_db) - GX(thr), 8, UK(u, K_ACCENT), 0.35f);
            ui_rect(u, GX(s->hiss_db) - 1, gy - 3, 2, 14, UK(u, K_DIM));
            ui_rect(u, GX(s->speech_db) - 1, gy - 3, 2, 14, UK(u, K_TEXT));
            ui_rect(u, GX(thr) - 1, gy - 5, 3, 18, UK(u, K_ACCENT));
            snprintf(t, sizeof t, "hiss " MINUS "%.0f", fabs(s->hiss_db));
            ui_str(u, f, fmaxf(gx, GX(s->hiss_db) - ui_str_w(u, f, t) / 2), gy + 8 + 10, t, UK(u, K_DIM));
            snprintf(t, sizeof t, "speech " MINUS "%.0f", fabs(s->speech_db));
            ui_str_r(u, f, fminf(gx + gw, GX(s->speech_db) + ui_str_w(u, f, t) / 2), gy + 8 + 10, t, UK(u, K_TEXT));
            snprintf(t, sizeof t, "pause " MINUS "%.0f", fabs(thr));
            float tw = ui_str_w(u, f, t), tx = fminf(fmaxf(gx, GX(thr) - tw / 2), gx + gw - tw);
            ui_str(u, f, tx, gy + 8 + 22, t, UK(u, K_ACCENT));
            ui_hit(u, gx, gy - 6, gw, 20, VH_PANEL, 0);
            ui_tip(u, "Grey: counts as a pause; coloured: as speech. Quiet below moves the line between them");
#undef GX
        }
    }
    if (s->confirm == 1) {
        float rr = x + w - 8;
        rr -= ui_hb(u, rr, by, "Keep my cuts", UK(u, K_DIM), VH_RESPLIT, 0) + 6;
        rr -= ui_hb(u, rr, by, "Split again", UK(u, K_ACCENT), VH_RESPLIT, 1) + 6;
        ui_str_fit(u, ui_f(T_SANS, 11), lx, by, rr - lx, "your cuts will go", UK(u, K_ORANGE));
    } else {
        char note[64];
        int cuts = s->n_notes > 1 ? s->n_notes - 1 : 0;
        if (s->sp.no_split) snprintf(note, sizeof note, "no cuts");
        else snprintf(note, sizeof note, "%d %s" DOT "%d %s", cuts, cuts == 1 ? "cut" : "cuts", s->n_notes,
                      s->n_notes == 1 ? "note" : "notes");
        ui_str(u, ui_f(T_SANS, 11), lx, by, note, UK(u, K_DIM));
    }
    ui_unclip(u);
    ui_hits_clip(u, first_hit, x, top, w, y + h - top);
    low_bar(u, s, x, top, y, w, h);
}

/* One hiss reading: the name in a column name_w wide, the meter, the value right-aligned in a
 * column val_w wide at x + w. */
static void hiss_row(ui *u, float x, float cy, float w, float name_w, float val_w, const char *name, int have,
                     float db, int k)
{
    ui_str(u, ui_body(u), x, cy, name, UK(u, K_DIM));
    float mx = x + name_w + SP_S, mw = w - name_w - SP_S - SP_M - val_w;
    int on = have ? (int)lroundf((db + 66) / 3) : 0;
    if (have && on < 1) on = 1;
    if (on > 16) on = 16;
    ui_meter_bar_h(u, mx, cy - 7, mw, 14, on / 16.0f, UK(u, k));
    char v[24];
    if (have) snprintf(v, sizeof v, "%s%.0f dB", db < 0 ? MINUS : "", fabsf(db));
    else snprintf(v, sizeof v, DASH);
    ui_str_r(u, ui_f(T_MONO, 12), x + w, cy, v, UK(u, k));
}

/* The Clean panel: eight tools alike, four a row across the panel (Noise: hiss,
 * hum, clicks, gate; Tone: low cut, high cut, clarity, volume). A tool is its
 * knob, the light at the knob's corner (on or off; the name switches it too),
 * the value and the name under it. Under them, in one row: the speed the tape
 * was played at and the mains. */
typedef struct { float x0, y0, cell, row; } tgrid;

static void tool_unit(ui *u, const tgrid *g, int row, int col, float v, int steps, int arg, const char *value,
                      const char *name, const char *tip, int on, int sw, const char *sw_tip)
{
    float cx = g->x0 + (col + 0.5f) * g->cell, ky = g->y0 + row * g->row;
    ui_knob_sized(u, cx - TOOL_KNOB / 2, ky, TOOL_KNOB, v, steps, VH_KNOB, arg);
    ui_tip(u, tip);
    /* the light at the top right corner, clear of the knob's scale */
    float lcx = cx + TOOL_KNOB / 2 + 6, lcy = ky + 4;
    ui_led(u, lcx - 4.5f, lcy, on, UK(u, K_ACCENT), 1);
    ui_hit(u, lcx - 6, lcy - 8, 14, 16, sw, 0);
    ui_tip(u, sw_tip);
    knob_text(u, cx, ky, TOOL_KNOB, value, name, UK(u, on ? K_TEXT : K_DIM), UK(u, on ? K_TEXT : K_DIM));
    ui_hit(u, cx - g->cell / 2 + 4, ky + TOOL_KNOB + SP_XS + KNOB_VALUE_H + 2 + LOW_LINE / 2 - 9, g->cell - 8, 18, sw, 0);
    ui_tip(u, sw_tip);
}

/* The Off | Light | Strong row, "Custom" when the knobs match none of them. cy is the middle of the row. */
static void draw_presets(ui *u, review *s, float x, float cy)
{
    static const char *const names[CLEAN_PRESETS] = { "Off", "Light", "Strong" };
    int now = clean_preset_now(s);
    float sw = ui_seg_w(u, names, CLEAN_PRESETS, 14);
    ui_seg(u, x, cy - LOW_ROW / 2, sw, LOW_ROW, names, CLEAN_PRESETS, now, 0, VH_PRESET);
    ui_tip(u, "Off, Light or Strong: sets every cleaning tool at once.");
    if (now < 0) ui_str(u, ui_body(u), x + sw + SP_M, cy, "Custom", UK(u, K_ORANGE));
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
    if (meta[0]) ui_str_r(u, ui_f(T_MONO, 11), x + w - 24 - kw, y + UI_STRIP / 2, meta, u->t->strip_text);
    ui_clip(u, x + 1, top, w - 2, y + h - top - 1);

    /* top to bottom: the presets, two rows of tools, a line, the speed and mains row, the hiss
     * readings; all from the panel's padding, across its whole width */
    int first_hit = u->n_hits;
    memcpy(s->low_r[1], (float[4]){ x, y, w, h }, sizeof s->low_r[1]);
    float off = low_offset(s, h);                   /* a taller panel: the contents stay at the top */
    float lx = x + PAD, iw = w - 2 * PAD;
    float y0 = top + off + LOW_TOP;
    draw_presets(u, s, lx, y0 + LOW_ROW / 2);
    const float unit = TOOL_KNOB + KNOB_TEXT;
    tgrid g = { lx, y0 + LOW_ROW + SP_M, iw / TOOL_COLS, unit + SP_M };
    float line_y = g.y0 + 2 * unit + SP_M + SP_S;
    float speed_y = line_y + 1 + SP_S;              /* the speed and mains row */
    const clean_settings *c = &s->cs;
    char fv[32];
    {
    snprintf(fv, sizeof fv, "%d %%", c->hiss_strength);
    tool_unit(u, &g, 0, 0, c->hiss_strength / 100.0f, 20, VK_STRENGTH, fv, "Hiss",
              "More takes away more hiss, and some of the voice \xC2\xB7 drag or turn; double-click: starting value",
              c->hiss_on, VH_HISS, "Tape hiss removal on or off");
    snprintf(fv, sizeof fv, "%d %%", c->hum_strength);
    tool_unit(u, &g, 0, 1, knob_pos(c->hum_strength, CLEAN_HUM_MIN, CLEAN_HUM_MAX),
              (CLEAN_HUM_MAX - CLEAN_HUM_MIN) / CLEAN_HUM_STEP, VK_HUM, fv, "Hum",
              "How fully the mains hum is taken out \xC2\xB7 drag or turn; double-click: starting value",
              c->hum_on, VH_HUM, s->hum == 50 ? "Mains hum removal on or off \xC2\xB7 found 50 Hz hum on this side"
                                  : s->hum == 60 ? "Mains hum removal on or off \xC2\xB7 found 60 Hz hum on this side"
                                                 : "Mains hum removal on or off");
    snprintf(fv, sizeof fv, "%d %%", c->click_strength);
    tool_unit(u, &g, 0, 2, knob_pos(c->click_strength, CLEAN_CLICK_MIN, CLEAN_CLICK_MAX),
              (CLEAN_CLICK_MAX - CLEAN_CLICK_MIN) / CLEAN_CLICK_STEP, VK_CLICK, fv, "Clicks",
              "Mends clicks and pops; more is stronger, and may touch the voice \xC2\xB7 drag or turn; double-click: starting value",
              c->click_on, VH_CLICK, "Click and pop removal on or off");
    snprintf(fv, sizeof fv, MINUS "%.0f dB", c->gate_db);
    tool_unit(u, &g, 0, 3, knob_pos(c->gate_db, CLEAN_GATE_MIN, CLEAN_GATE_MAX),
              (int)((CLEAN_GATE_MAX - CLEAN_GATE_MIN) / CLEAN_GATE_STEP), VK_GATE, fv, "Gate",
              "How far the quiet between the words is turned down \xC2\xB7 drag or turn; double-click: starting value",
              c->gate_on, VH_GATE, "Gate on or off");
    snprintf(fv, sizeof fv, "%d Hz", c->lowcut_hz);
    tool_unit(u, &g, 1, 0, knob_pos(c->lowcut_hz, CLEAN_LOWCUT_MIN, CLEAN_LOWCUT_MAX),
              (CLEAN_LOWCUT_MAX - CLEAN_LOWCUT_MIN) / CLEAN_LOWCUT_STEP, VK_LOWCUT, fv, "Low cut",
              "Takes away rumble below this pitch \xC2\xB7 drag or turn; double-click: starting value",
              c->lowcut_on, VH_LOWCUT, "Low cut on or off");
    snprintf(fv, sizeof fv, "%.1f kHz", c->highcut_hz / 1000.0);
    tool_unit(u, &g, 1, 1, knob_pos(c->highcut_hz, CLEAN_HIGHCUT_MIN, CLEAN_HIGHCUT_MAX),
              (CLEAN_HIGHCUT_MAX - CLEAN_HIGHCUT_MIN) / CLEAN_HIGHCUT_STEP, VK_HIGHCUT, fv, "High cut",
              "Takes away hiss above this pitch \xC2\xB7 drag or turn; double-click: starting value",
              c->highcut_on, VH_HIGHCUT, "High cut on or off");
    snprintf(fv, sizeof fv, "+%.1f dB", c->clarity_db);
    tool_unit(u, &g, 1, 2, knob_pos(c->clarity_db, CLEAN_CLARITY_MIN, CLEAN_CLARITY_MAX),
              (int)((CLEAN_CLARITY_MAX - CLEAN_CLARITY_MIN) / CLEAN_CLARITY_STEP), VK_CLARITY, fv, "Clarity",
              "Lifts the part of the sound that makes words clear \xC2\xB7 drag or turn; double-click: starting value",
              c->clarity_on, VH_CLARITY, "Voice clarity on or off");
    snprintf(fv, sizeof fv, MINUS "%.0f dB", -c->level_db);
    tool_unit(u, &g, 1, 3, knob_pos(c->level_db, CLEAN_LEVEL_MIN, CLEAN_LEVEL_MAX),
              (int)((CLEAN_LEVEL_MAX - CLEAN_LEVEL_MIN) / CLEAN_LEVEL_STEP), VK_LEVEL, fv, "Volume",
              "How loud the speech is made \xC2\xB7 drag or turn; double-click: starting value",
              c->level_on, VH_EVEN, "Even out the volume on or off");
    }

    /* one row: played at (Half | Right | Double), the fine speed, the mains */
    ui_rect(u, lx, line_y, iw, 1, UK(u, K_ROWLINE));
    const char *pl[3] = { "Half", "Right", "Double" };
    int coarse = !s->cs.speed_on || fabs(s->cs.speed_coarse - 1) < 1e-9 ? 1 : s->cs.speed_coarse < 1 ? 0 : 2;
    float plw = ui_seg_w(u, pl, 3, 10), mid = speed_y + LOW_ROW / 2;
    ui_seg(u, lx, speed_y, plw, LOW_ROW, pl, 3, coarse, 0, VH_PLAYED);
    ui_tip(u, "How fast the tape was played: Half if the recorder ran at 1.2 cm/s but the tape was played at 2.4");
    double fine = s->cs.speed_on ? s->cs.speed_fine_pct : 0;
    snprintf(fv, sizeof fv, "%s%.1f %%", fine < -0.04 ? MINUS : "+", fabs(fine));
    const char *hz[2] = { "50 Hz", "60 Hz" };
    float hzw = ui_seg_w(u, hz, 2, 8), fk = 28;
    /* the gaps (SP_M, SP_S, at least SP_M before the mains) shrink alike in a narrow panel */
    float free = iw - plw - fk - ui_str_w(u, ui_f(T_MONO, 12), "+0.0 %") - hzw;
    float gk = fminf(1, fmaxf(0, free) / (2 * SP_M + SP_S));
    float fx = lx + plw + SP_M * gk;
    ui_knob_sized(u, fx, mid - fk / 2, fk, (float)((fine + 5) / 10), 100, VH_KNOB, VK_FINE);
    ui_tip(u, "Fine speed: a little faster (voices sound higher) or slower (lower) \xC2\xB7 drag or turn; double-click: 0");
    ui_str(u, ui_f(T_MONO, 12), fx + fk + SP_S * gk, mid, fv, UK(u, K_TEXT));
    if (free >= 3 * SP_XS) {
        ui_seg(u, lx + iw - hzw, speed_y, hzw, LOW_ROW, hz, 2, s->cs.hum_f0 == 60, s->cs.hum_on ? 0 : -1, VH_HZ);
        ui_tip(u, "The mains where the tape was recorded, for the hum: 50 Hz in Europe, 60 Hz in America");
    }

    /* at the bottom: the hiss between the words, before and after; the two halves alike, SP_XL apart */
    const rv_note *n = s->n_notes ? &s->notes[s->sel] : NULL;
    rv_prev *p = n ? find_preview(s, n->a, n->b) : NULL;
    float hy = y0 + LOW_LAST, hw = (iw - SP_XL) / 2;
    ui_label(u, lx, hy - METER_ROW / 2 - SP_S - LOW_LINE / 2, "Hiss between the words", UK(u, K_DIM));
    float nw = fmaxf(ui_str_w(u, ui_body(u), "before"), ui_str_w(u, ui_body(u), "after"));
    float vw = ui_str_w(u, ui_f(T_MONO, 12), MINUS "00 dB");
    hiss_row(u, lx, hy, hw, nw, vw, "before", n && n->before_state == 2, n ? n->before_db : 0, K_TEXT);
    hiss_row(u, lx + hw + SP_XL, hy, hw, nw, vw, "after", p && p->state == 2, p ? p->after_db : 0, K_GREEN);
    ui_unclip(u);
    ui_hits_clip(u, first_hit, x, top, w, y + h - top);
    low_bar(u, s, x, top, y, w, h);
}

/* ---- Save options: what the saved side is stored as, and its speech to text ---- */

#define KEEP_LABEL "Keep the full-quality copy"
#define AFTER_LABEL "Speech to text after saving"

/* The settings of the panel, in the order it asks for them (UI_MENU_SEG_AT, UI_MENU_TOGGLE_AT). */
enum { SO_VALUE, SO_LANG, SO_QUALITY };
enum { SO_KEEP, SO_AFTER };

/* What the button says: the format, and what happens to the text. */
static void save_summary(app *a, char *out, size_t cap)
{
    const settings *st = &a->set;
    char fmt[64], lang[64];
    store_describe(st->save_format, st->save_value[st->save_format], fmt, sizeof fmt);
    lang_value(a, lang, sizeof lang);
    if (!st->tr_after_save) snprintf(out, cap, "%s" DOT "text: off", fmt);
    else if (!app_has_model(a)) snprintf(out, cap, "%s" DOT "text: on, no model", fmt);
    else snprintf(out, cap, "%s" DOT "text: %s, %s", fmt, lang, quality_value(a));
}

/* Fills the Save options panel (opened, or again after a change in it). */
static void save_panel(app *a, review *s)
{
    ui *u = &a->ui;
    const float *r = s->r_save;
    const settings *st = &a->set;
    ui_menu_open(u, MENU_SAVE, 0, r[0], r[1], r[2], r[3], 1, 1);
    float min_w = 0;
    for (int i = 0; i < store_count(); i++) {
        const store_codec *c = store_codec_at(i);
        ui_menu_add(u, c->name, c->info, c->format == st->save_format);
        if (c->n) min_w = fmaxf(min_w, 20 + ui_seg_w(u, c->labels, c->n, UI_MENU_SEG_PAD));
    }
    ui_menu_panel(u, min_w);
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
    else ui_menu_gap(u, UI_ROW_TOGGLE);             /* the rows below stay put */
    /* this side, with the WAV it keeps; one the format does not take (an imported
     * rate) stays WAV */
    int64_t bytes = store_estimate(c->format, value, s->n, s->sr, s->bits);
    if (keep) bytes += store_estimate(AF_WAV, 0, s->n, s->sr, s->bits);
    fmt_size(t, sizeof t, bytes);
    if (store_takes(c->format, s->sr, s->bits)) snprintf(size, sizeof size, "about %s", t);
    else snprintf(size, sizeof size, "stays WAV");
    ui_menu_reading(u, "This side", size);
    /* speech to text, for the notes once they are saved */
    ui_menu_rule(u);
    ui_menu_toggle(u, app_has_model(a) ? AFTER_LABEL : AFTER_LABEL " (no model: see Quality)", st->tr_after_save);
    char cell[UI_MENU_CELLS][16];
    const char *cells[UI_MENU_CELLS];
    int sel, n = lang_cells(a, cell, &sel);
    for (int i = 0; i < n; i++) cells[i] = cell[i];
    ui_menu_seg(u, "Language", NULL, cells, n, sel);
    int q = app_quality(a);
    ui_menu_seg(u, "Quality", NULL, quality_names, Q_COUNT, q);
}

static void save_choose(app *a, review *s, int index)
{
    if (s->saving) return;
    const store_codec *c = store_codec_of(a->set.save_format);
    int more = 0;
    if (index >= 0 && index < store_count()) {
        app_set_save_format(a, store_codec_at(index)->format);
    } else if (c && c->n && index >= UI_MENU_SEG_AT(SO_VALUE, 0) && index < UI_MENU_SEG_AT(SO_VALUE, c->n)) {
        app_set_save_value(a, c->format, c->values[index - UI_MENU_SEG_AT(SO_VALUE, 0)]);
    } else if (c && !c->lossless && (index == UI_MENU_TOGGLE_AT(SO_KEEP, 0) || index == UI_MENU_TOGGLE_AT(SO_KEEP, 1))) {
        app_set_save_keep_full(a, index - UI_MENU_TOGGLE_AT(SO_KEEP, 0));
    } else if (index == UI_MENU_TOGGLE_AT(SO_AFTER, 0) || index == UI_MENU_TOGGLE_AT(SO_AFTER, 1)) {
        a->set.tr_after_save = index - UI_MENU_TOGGLE_AT(SO_AFTER, 0);
        app_save_settings(a);
    } else if (index >= UI_MENU_SEG_AT(SO_LANG, 0) && index < UI_MENU_SEG_AT(SO_LANG, UI_MENU_CELLS)) {
        int cell = index - UI_MENU_SEG_AT(SO_LANG, 0);
        lang_pick(a, cell);
        more = ui_menu_is_open(&a->ui, MENU_LANG);      /* the full list took the panel's place */
    } else if (index >= UI_MENU_SEG_AT(SO_QUALITY, 0) && index < UI_MENU_SEG_AT(SO_QUALITY, Q_COUNT)) {
        menu_choose(a, MENU_QUALITY, 0, index - UI_MENU_SEG_AT(SO_QUALITY, 0));
    }
    if (!more && ui_menu_is_open(&a->ui, MENU_SAVE)) save_panel(a, s);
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

    /* from the right: save, discard, save options */
    float r = x + w - 8;
    char save[48];
    if (s->saving) snprintf(save, sizeof save, "Saving %d of %d" ELLIPSIS, SDL_GetAtomicInt(&s->save_done) + 1, s->save_total);
    else snprintf(save, sizeof save, "Save %d %s", k, k == 1 ? "note" : "notes");
    float sw = ui_key_w(u, save);
    r -= sw;
    ui_key(u, r, cy - 15, sw, 30, save, KEY_GO, !k || s->saving, k && !s->saving ? VH_SAVE : 0, 0);
    ui_tip(u, "Put the kept notes into the library \xC2\xB7 W");
    if (!k && !s->saving) {                 /* say why it cannot be pressed */
        ui_hit(u, r, cy - 15, sw, 30, VH_PANEL, 0);
        ui_tip(u, "No note is kept: switch Keep on for the notes to save");
    }
    int asking = s->confirm == 2 && SDL_GetTicks() < s->confirm_until;
    const char *dl = asking ? (w < 760 ? "Delete? Again" : "Delete the side? Click again") : "Discard";
    float dw = ui_key_w(u, dl);
    r -= 12 + dw;
    ui_key(u, r, cy - 15, dw, 30, dl, asking ? KEY_REC : KEY_PLAIN, s->saving, s->saving ? 0 : VH_DISCARD, 0);
    ui_tip(u, "Delete this recording without saving");
    /* the options as they stand; it gives way to the summary on its left when the
     * bar is short (first its label, then its text) */
    char opt[160];
    save_summary(a, opt, sizeof opt);
    ui_font bf = ui_body(u);
    const char *olabel = "Save options";
    float avail = r - 12 - (x + 14) - (w < 760 ? 110 : 200), ow = ceilf(8 + ui_str_w(u, bf, olabel) + 7 + ui_str_w(u, bf, opt) + 28);
    if (ow > avail) {
        olabel = NULL;
        ow = ceilf(8 + ui_str_w(u, bf, opt) + 28);
    }
    if (ow > avail) ow = fmaxf(120, avail);
    r -= 12 + ow;
    s->r_save[0] = r;
    s->r_save[1] = cy - 13;
    s->r_save[2] = ow;
    s->r_save[3] = 26;
    ui_dd(u, r, cy - 13, ow, 26, olabel, opt, s->saving ? 0 : VH_DD_SAVE, 0);
    if (!s->saving) ui_tip(u, "Format, speech to text, language and quality for saving");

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
    float cy = y + h * 0.46f;           /* a little over the middle looks like the middle */
    ui_font hf = { T_SEMI, 0, 18, 0 };
    /* a file chosen: first it is copied in, then read; a bar for each step */
    float fr = 0;
    const char *name = NULL;
    int importing = s->state != RV_LOADING && record_import_progress(a, &fr, &name);
    if (importing || s->state == RV_LOADING) {
        char head[160], step[96], pc[16] = "";
        if (importing) {
            snprintf(head, sizeof head, "Bringing in %s", name ? name : "the file");
            snprintf(step, sizeof step, "1 of 2" DOT "copying it into the library");
        } else {
            load_job *j = s->loading;
            fr = j ? SDL_GetAtomicInt(&j->permille) / 1000.0f : 0;
            snprintf(head, sizeof head, "Reading the side");
            snprintf(step, sizeof step, "%s", fr < 0.95f ? "2 of 2" DOT "reading its levels" : "2 of 2" DOT "finding the notes");
        }
        float bw = fminf(420, w - 80), bx = x + (w - bw) / 2;
        ui_str_fit(u, hf, bx, cy - 26, bw, head, UK(u, K_TEXT));
        ui_rrect(u, bx, cy, bw, 8, 4, UK(u, K_WELL));
        if (fr >= 0) {
            ui_rrect(u, bx, cy, fmaxf(8, bw * fr), 8, 4, UK(u, K_ACCENT));
            snprintf(pc, sizeof pc, "%d%%", (int)(fr * 100 + 0.5f));
        } else {                        /* length not known: a block that runs along */
            float t = (float)(SDL_GetTicks() % 1400) / 1400.0f, bl = bw * 0.25f;
            ui_rrect(u, bx + (bw - bl) * (0.5f - 0.5f * cosf(t * 6.2831853f)), cy, bl, 8, 4, UK(u, K_ACCENT));
        }
        ui_str(u, ui_body(u), bx, cy + 26, step, UK(u, K_DIM));
        if (pc[0]) ui_str_r(u, ui_f(T_MONO, 12), bx + bw, cy + 26, pc, UK(u, K_TEXT));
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
    /* the waveform over the lower row, then the bar (a fixed height); both borders of the
     * lower row can be dragged, and the one between the waveform and the lower row. Narrow, the
     * deck has two rows, and the lower row is tabs (Notes | Split | Clean), each with the whole
     * width; the least height of the lower row is then what a tab needs under its strip. */
    float dh = deck_h(w), low_need = NOTES_MIN + SPLIT_MIN + CLEAN_MIN + 16;
    int tabs = lay_tabbed(&a->set.layout[LAY_REVIEW], 1) ? w < low_need + LAY_HYST : w < low_need;
    float side_min = UI_STRIP + 1 + dh + (dh == DECK_H ? 100 : 70) + 21;
    float low_min = tabs ? LAY_TAB_H + LAY_TAB_GAP + LOW_TAB_MIN : LOW_MIN;
    lay_spec col = { LAY_COL, 8, 3, {
        { .weight = 409, .min = side_min },
        { .weight = LOW_H + (tabs ? LAY_TAB_H + LAY_TAB_GAP : 0), .min = low_min },
        { .fixed = 46 },
    }, .tabs = 0 };
    lay_rect cr[3];
    memset(s->low_r, 0, sizeof s->low_r);
    lay_resolve(&a->lay, &a->set.layout[LAY_REVIEW], 0, &col, x, y, w, h, cr);
    draw_side(a, s, cr[0].x, cr[0].y, cr[0].w, cr[0].h, cr[0].h - (UI_STRIP + 1 + dh + 21));
    lay_spec low = { LAY_ROW, 8, 3, {
        { .weight = 682, .min = NOTES_MIN },
        { .weight = 250, .min = SPLIT_MIN, .max = SPLIT_MAX },
        { .weight = CLEAN_W, .min = CLEAN_MIN, .max = CLEAN_MAX },
    }, .tabs = 1, .tab_def = RTAB_NOTES, .label = { "Notes", "Split", "Clean" } };
    lay_rect lr[3];
    lay_resolve(&a->lay, &a->set.layout[LAY_REVIEW], 1, &low, cr[1].x, cr[1].y, cr[1].w, cr[1].h, lr);
    if (lr[0].w > 0) draw_notes(a, s, lr[0].x, lr[0].y, lr[0].w, lr[0].h);
    if (lr[1].w > 0) draw_split(a, s, lr[1].x, lr[1].y, lr[1].w, lr[1].h);
    if (lr[2].w > 0) draw_clean(a, s, lr[2].x, lr[2].y, lr[2].w, lr[2].h);
    draw_bar(a, s, cr[2].x, cr[2].y, cr[2].w, cr[2].h);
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

/* The Fewer / More notes slider taken at pixel x (reset: the usual position). Cutting
 * is switched on again if "do not cut" was on. */
static void scale_to(app *a, review *s, float x, int reset)
{
    if (s->scale_w <= 0 && !reset) return;
    int pos = reset ? SPLIT_SCALE_DEFAULT : (int)lroundf((x - s->scale_x) / s->scale_w * SPLIT_SCALE_MAX);
    split_params p = s->confirm == 1 ? s->sp_ask : s->sp;
    split_scale(pos, &p.pause_longer_than_s, &p.quieter_than_db);
    p.no_split = 0;
    set_split(a, s, &p);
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

static void open_save(app *a, review *s)
{
    if (ui_menu_is_open(&a->ui, MENU_SAVE)) ui_menu_close(&a->ui);
    else save_panel(a, s);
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
    show_low(a, RTAB_NOTES);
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
    case SDLK_COMMA:                    /* , . 5 s back and on; < > (shift) nudge the cut */
        if (shift) { if (editable(a, s)) nudge(a, s, -1); }
        else seek_line(a, s, -SEEK_S, 1);
        return 1;
    case SDLK_PERIOD:
        if (shift) { if (editable(a, s)) nudge(a, s, 1); }
        else seek_line(a, s, SEEK_S, 1);
        return 1;
    case SDLK_LEFTBRACKET: if (editable(a, s)) edge_here(a, s, 0); return 1;
    case SDLK_RIGHTBRACKET: if (editable(a, s)) edge_here(a, s, 1); return 1;
    case SDLK_EQUALS: case SDLK_PLUS: case SDLK_KP_PLUS: set_zoom(s, s->zoom * 2); return 1;
    case SDLK_MINUS: case SDLK_KP_MINUS: set_zoom(s, s->zoom / 2); return 1;
    case SDLK_L: s->loop = !s->loop; return 1;
    case SDLK_SPACE: toggle_pause(a, s); return 1;
    case SDLK_RETURN: case SDLK_KP_ENTER: play_selected(a, s); return 1;
    case SDLK_BACKSLASH: case SDLK_PIPE: if (editable(a, s)) cut_here(a, s); return 1;
    case SDLK_J: if (editable(a, s)) join_next(a, s); return 1;
    case SDLK_U: if (editable(a, s)) undo_cuts(a, s); return 1;
    case SDLK_X: if (editable(a, s)) { show_low(a, RTAB_NOTES); toggle_keep(s, s->sel); } return 1;
    case SDLK_E: if (editable(a, s)) rename_start(a, s); return 1;
    case SDLK_O:
        if (clean_enabled(&s->cs)) set_cleaned(a, s, !s->cleaned);
        else say(a, s, K_ORANGE, 6000, "every cleaning tool is off: switch one on with the light at its knob");
        return 1;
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
    s->playhead = s->view_a + (int64_t)(f * (double)view_len(s));
    if (s->playhead >= s->n) s->playhead = s->n - 1;
    int i = note_at(s, s->playhead);
    if (i >= 0 && i != s->sel) select_note(a, s, i);
}

/* The jog wheel moved the line ds seconds; it turns to match (a turn is 10 s). */
static void jog_turn(review *s, double ds)
{
    s->jog_turns += (float)(ds / 10);
    s->jog_turns -= floorf(s->jog_turns);
}

static void jog_by(app *a, review *s, double ds)
{
    jog_turn(s, ds);
    seek_line(a, s, ds, 0);
    s->jog_seen = s->state == RV_READY ? line_at(s) : -1;  /* turned already: playing does not turn it again */
}

static int on_click(app *a, review *s, const SDL_MouseButtonEvent *b)
{
    if (b->button != SDL_BUTTON_LEFT) return 0;
    const ui_hitbox *h = ui_hit_at(&a->ui, b->x, b->y);
    int id = h ? h->id : 0, arg = h ? h->arg : 0;
    if (s->renaming && !(id == VH_TITLE && arg == s->sel)) rename_commit(a, s);
    if ((s->confirm == CF_DISCARD && id != VH_DISCARD) || (s->confirm == CF_AGAIN && id != VH_AGAIN)) s->confirm = 0;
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
    case VH_START_HERE: if (editable(a, s)) edge_here(a, s, 0); break;
    case VH_END_HERE: if (editable(a, s)) edge_here(a, s, 1); break;
    case VH_NUDGE: if (editable(a, s)) nudge(a, s, arg < 0 ? -1 : 1); break;
    case VH_AGAIN: if (editable(a, s)) split_again(a, s); break;
    case VH_KEEP_ALL: if (editable(a, s)) keep_all(s, arg); break;
    case VH_SEEK: seek_line(a, s, arg < 0 ? -SEEK_S : SEEK_S, 1); break;
    case VH_ZOOM: set_zoom(s, arg < 0 ? s->zoom / 2 : s->zoom * 2); break;
    case VH_LOOP: s->loop = !s->loop; break;
    case VH_SCROLL:
        if (s->zoom > 1 && s->bar_w > 0) {
            int64_t vl = view_len(s);
            float th = fmaxf(16, s->bar_w / s->zoom);
            float thx = s->bar_x + (s->bar_w - th) * (float)((double)s->view_a / (double)(s->n - vl > 0 ? s->n - vl : 1));
            /* on the thumb: it keeps where it was taken; beside it: it jumps there */
            s->bar_grab = b->x >= thx && b->x < thx + th ? b->x - thx : th / 2;
            s->bar_drag = 1;
            bar_to(s, b->x);
        }
        break;
    case VH_JOG:
        s->jog_drag = 1;
        s->jog_x = b->x;
        break;
    case VH_VERSION:
        if (arg && !clean_enabled(&s->cs))      /* nothing to hear: say so, not a switch that does not move */
            say(a, s, K_ORANGE, 6000, "every cleaning tool is off: switch one on with the light at its knob");
        else set_cleaned(a, s, arg);
        break;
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
    case VH_SPLIT_KEEP: keep_split(a, s); break;
    case VH_SCALE:
        if (!editable(a, s)) break;
        s->scale_drag = b->clicks < 2;
        scale_to(a, s, b->x, b->clicks >= 2);
        break;
    case VH_PRESET:
        if (editable(a, s)) {
            clean_preset(&s->cs, arg < 0 ? 0 : arg >= CLEAN_PRESETS ? CLEAN_PRESETS - 1 : arg, s->hum);
            clean_changed(a, s);
        }
        break;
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
    case VH_LOWCUT: if (editable(a, s)) { s->cs.lowcut_on = !s->cs.lowcut_on; clean_changed(a, s); } break;
    case VH_HIGHCUT: if (editable(a, s)) { s->cs.highcut_on = !s->cs.highcut_on; clean_changed(a, s); } break;
    case VH_CLARITY: if (editable(a, s)) { s->cs.clarity_on = !s->cs.clarity_on; clean_changed(a, s); } break;
    case VH_CLICK: if (editable(a, s)) { s->cs.click_on = !s->cs.click_on; clean_changed(a, s); } break;
    case VH_GATE: if (editable(a, s)) { s->cs.gate_on = !s->cs.gate_on; clean_changed(a, s); } break;
    case VH_PLAYED:
        if (editable(a, s)) {
            static const double xv[3] = { 0.5, 1, 2 };
            s->cs.speed_coarse = xv[arg < 0 ? 0 : arg > 2 ? 2 : arg];
            clean_changed(a, s);
        }
        break;
    case VH_CLEAN_KEEP: keep_clean(a, s); break;
    case VH_DD_SAVE: open_save(a, s); break;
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
    float dy = w->y, dx = w->x;
    if (w->direction == SDL_MOUSEWHEEL_FLIPPED) { dy = -dy; dx = -dx; }
    /* sideways (a touchpad, a tilted wheel) over the waveform: along the side */
    if (h && (h->id == VH_WAVE || h->id == VH_MARK || h->id == VH_SCROLL) && s->zoom > 1 && fabsf(dx) > fabsf(dy)) {
        scroll_view(s, dx > 0 ? 1 : -1);
        return 1;
    }
    int d = dy > 0 ? 1 : dy < 0 ? -1 : 0;
    if (!h || !d) return 0;
    if (h->id == VH_JOG) {
        jog_by(a, s, d * 0.5);                      /* half a second a notch, and the wheel turns */
    } else if (h->id == VH_WAVE || h->id == VH_MARK || h->id == VH_SCROLL) {
        if (s->zoom <= 1) return 0;
        scroll_view(s, -d);
    } else if (h->id == VH_ROW || h->id == VH_TITLE || h->id == VH_KEEP) {
        s->top -= 3 * d;
        if (s->top < 0) s->top = 0;
        if (s->top > s->n_notes - s->rows) s->top = s->n_notes - s->rows > 0 ? s->n_notes - s->rows : 0;
        if (s->sel < s->top) select_note(a, s, s->top);
        if (s->sel >= s->top + s->rows) select_note(a, s, s->top + s->rows - 1);
    } else {
        for (int k = 0; k < 2; k++) {
            const float *r = s->low_r[k];
            if (r[2] > 0 && LOW_H > r[3] && w->mouse_x >= r[0] && w->mouse_x < r[0] + r[2] && w->mouse_y >= r[1] &&
                w->mouse_y < r[1] + r[3]) {
                s->low_scroll -= (float)d * 40;
                return 1;
            }
        }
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
    case SDL_EVENT_MOUSE_MOTION:
        if (s->bar_drag) { bar_to(s, e->motion.x); return 1; }
        if (s->scale_drag) { scale_to(a, s, e->motion.x, 0); return 1; }
        if (!s->jog_drag) return 0;
        jog_by(a, s, (e->motion.x - s->jog_x) * 0.05);      /* 20 px a second */
        s->jog_x = e->motion.x;
        return 1;
    case SDL_EVENT_MOUSE_BUTTON_UP:
        if (s->bar_drag) { s->bar_drag = 0; return 1; }
        if (s->scale_drag) { s->scale_drag = 0; return 1; }
        if (!s->jog_drag) return 0;
        s->jog_drag = 0;
        return 1;
    default: return 0;
    }
}

/* A knob of the later steps turned (reset: back to the starting value); it
 * switches its step on, as the Strength knob does. */
static void clean_turn(app *a, review *s, int arg, float v, int reset)
{
    clean_settings c, *k = &s->cs;
    start_clean(a, s, &c);
    int same;
    switch (arg) {
    case VK_LEVEL: {
        double x = reset ? c.level_db : knob_value(v, CLEAN_LEVEL_MIN, CLEAN_LEVEL_MAX, CLEAN_LEVEL_STEP);
        same = k->level_on && fabs(x - k->level_db) < 1e-9;
        k->level_db = x;
        k->level_on = 1;
        break;
    }
    case VK_HUM: {
        int x = reset ? c.hum_strength : (int)knob_value(v, CLEAN_HUM_MIN, CLEAN_HUM_MAX, CLEAN_HUM_STEP);
        same = k->hum_on && x == k->hum_strength;
        k->hum_strength = x;
        k->hum_on = 1;
        break;
    }
    case VK_LOWCUT: {
        int x = reset ? c.lowcut_hz : (int)knob_value(v, CLEAN_LOWCUT_MIN, CLEAN_LOWCUT_MAX, CLEAN_LOWCUT_STEP);
        same = k->lowcut_on && x == k->lowcut_hz;
        k->lowcut_hz = x;
        k->lowcut_on = 1;
        break;
    }
    case VK_HIGHCUT: {
        int x = reset ? c.highcut_hz : (int)knob_value(v, CLEAN_HIGHCUT_MIN, CLEAN_HIGHCUT_MAX, CLEAN_HIGHCUT_STEP);
        same = k->highcut_on && x == k->highcut_hz;
        k->highcut_hz = x;
        k->highcut_on = 1;
        break;
    }
    case VK_CLARITY: {
        double x = reset ? c.clarity_db : knob_value(v, CLEAN_CLARITY_MIN, CLEAN_CLARITY_MAX, CLEAN_CLARITY_STEP);
        same = k->clarity_on && fabs(x - k->clarity_db) < 1e-9;
        k->clarity_db = x;
        k->clarity_on = 1;
        break;
    }
    case VK_CLICK: {
        int x = reset ? c.click_strength : (int)knob_value(v, CLEAN_CLICK_MIN, CLEAN_CLICK_MAX, CLEAN_CLICK_STEP);
        same = k->click_on && x == k->click_strength;
        k->click_strength = x;
        k->click_on = 1;
        break;
    }
    default: {                                          /* VK_GATE */
        double x = reset ? c.gate_db : knob_value(v, CLEAN_GATE_MIN, CLEAN_GATE_MAX, CLEAN_GATE_STEP);
        same = k->gate_on && fabs(x - k->gate_db) < 1e-9;
        k->gate_db = x;
        k->gate_on = 1;
        break;
    }
    }
    if (!same) clean_changed(a, s);
}

static void rv_knob(app *a, void *st, int id, int arg, float v, int reset)
{
    review *s = st;
    if (id == VH_VOLUME) {                      /* the one volume of the app; fine while saving */
        app_set_volume(a, reset ? 67 : (int)lroundf(v * 100));
        return;
    }
    if (id == VH_KNOB && arg == VK_SPEED) {             /* listening only; fine while saving */
        set_speed(a, s, reset ? 1 : speed_of(v));
        return;
    }
    if (id != VH_KNOB || !editable(a, s)) return;
    if (arg == VK_FINE) {
        double nv = reset ? 0 : round(v * 100) / 10 - 5;
        if (fabs(nv - (s->cs.speed_on ? s->cs.speed_fine_pct : 0)) < 1e-9) return;
        s->cs.speed_fine_pct = nv;
        clean_changed(a, s);
        return;
    }
    if (arg >= VK_LEVEL && arg <= VK_GATE) {
        clean_turn(a, s, arg, v, reset);
        return;
    }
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
    else if (arg == VK_SHORTEST)
        p.shortest_note_s = reset ? start.shortest_note_s : round(v * 30);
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
    if (id == MENU_SAVE) save_choose(a, st, index);
    else {
        menu_choose(a, id, arg, index);
        /* the full language list came from the Save options: back to them */
        if (id == MENU_LANG && !ui_menu_is_open(&a->ui, MENU_LANG)) save_panel(a, st);
    }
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
    /* playing, the wheel turns with the line as when it is dragged (a turn is 10 s): a pause stops
     * it, a seek jumps it, double speed turns it twice as fast; a hand on it wins */
    if (s->state == RV_READY) {
        int64_t at = line_at(s);
        if (s->jog_seen >= 0 && at != s->jog_seen && !s->jog_drag && s->sr > 0 && owns_player(a)
            && player_state(a->pl) == PL_PLAYING)
            jog_turn(s, (double)(at - s->jog_seen) / s->sr);
        s->jog_seen = at;
    } else s->jog_seen = -1;
    /* loop: the note again as soon as it has ended */
    if (s->loop && s->playing >= 0 && owns_player(a) && player_state(a->pl) == PL_ENDED) player_pause(a->pl, 0);
    view_follow(s);
    if ((s->confirm == CF_DISCARD || s->confirm == CF_AGAIN) && SDL_GetTicks() >= s->confirm_until) s->confirm = 0;
    if (s->saving || s->state == RV_LOADING || s->play_wait || record_import_progress(a, NULL, NULL)) app_wake_in(a, 100);
    if (owns_player(a) && player_state(a->pl) == PL_PLAYING) app_wake_in(a, 50);
}

static void rv_shown(app *a, void *st, int on)
{
    review *s = st;
    s->visible = on;
    s->jog_drag = 0;
    s->bar_drag = 0;
    s->scale_drag = 0;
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
    s->jog_seen = -1;
    s->speed = 1;
    s->zoom = 1;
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
    { "volume", "the knob beside Original / Cleaned: how loud you hear it, here and in the library" },
    { "speed", "the knob under it: listen faster or slower (0.5 to 2 times); nothing saved changes" },
    { "split", "Fewer notes / More notes: how long a pause must be to start a new note" },
    { "clean", "Off, Light or Strong cleaning; eight tools: click a tool's name to switch it on or off, turn its knob for how much" },
    { "jog", "drag the wheel sideways or turn it: the blue line moves along the side" },
    { "options", "Save options beside Save: format, and speech to text with its language and quality" },
    { "title", "click a title to name the note" },
    { "keep", "a note that is not kept is left out of the library; the original file stays whole (Keep all, Drop all)" },
    { "enter", "play the note" },
    { "space", "play or pause" },
    { "\xE2\x86\x91 \xE2\x86\x93", "the note before or after" },
    { "\xE2\x86\x90 \xE2\x86\x92", "move the line 1 s; with shift 10 s" },
    { ", .", "5 s back, 5 s on (Back 5 s, Forward 5 s)" },
    { "+ \xE2\x88\x92", "zoom in, zoom out on the waveform; to move along: drag the bar under it, or the wheel over it" },
    { "l", "play the note again and again" },
    { "[ ]", "the note starts, ends at the line (Start here, End here)" },
    { "< >", "shift with , and . : the cut next to the line 0.5 s earlier, later" },
    { "|", "cut at the line (the \\ key)" },
    { "j", "join with the next note" },
    { "u", "undo my cuts (Split again does the split once more, also without them)" },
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

int64_t review_line(app *a) { review *s = self(a); return s ? line_at(s) : 0; }
int review_zoom(app *a) { review *s = self(a); return s ? s->zoom : 1; }
int64_t review_view_start(app *a) { review *s = self(a); return s ? s->view_a : 0; }
const clean_settings *review_clean(app *a) { review *s = self(a); return s ? &s->cs : NULL; }
int review_loop(app *a) { review *s = self(a); return s ? s->loop : 0; }
double review_speed(app *a) { review *s = self(a); return s ? s->speed : 1; }
float review_jog(app *a) { review *s = self(a); return s ? s->jog_turns : 0; }
int review_ready(app *a) { review *s = self(a); return s && s->state == RV_READY; }
int review_note_count(app *a) { review *s = self(a); return s ? s->n_notes : 0; }
const rv_note *review_note(app *a, int i) { review *s = self(a); return s && i >= 0 && i < s->n_notes ? &s->notes[i] : NULL; }
int review_selected(app *a) { review *s = self(a); return s ? s->sel : -1; }
void review_select(app *a, int i) { review *s = self(a); if (s && s->state == RV_READY) select_note(a, s, i); }
void review_set_cleaned(app *a, int on) { review *s = self(a); if (s) set_cleaned(a, s, on); }
int64_t review_side_frames(app *a) { review *s = self(a); return s ? s->n : 0; }
int review_sample_rate(app *a) { review *s = self(a); return s ? s->sr : 0; }
int review_hum(app *a) { review *s = self(a); return s ? s->hum : 0; }
int review_clean_preset(app *a) { review *s = self(a); return s ? clean_preset_now(s) : -1; }
int review_split_scale(app *a)
{
    review *s = self(a);
    return s && !s->sp.no_split ? split_scale_of(s->sp.pause_longer_than_s, s->sp.quieter_than_db) : -1;
}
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
        s->cs.level_db = c.level_db;
        s->cs.hum_strength = c.hum_strength;
        s->cs.lowcut_on = c.lowcut_on;
        s->cs.lowcut_hz = c.lowcut_hz;
        s->cs.highcut_on = c.highcut_on;
        s->cs.highcut_hz = c.highcut_hz;
        s->cs.clarity_on = c.clarity_on;
        s->cs.clarity_db = c.clarity_db;
        s->cs.click_on = c.click_on;
        s->cs.click_strength = c.click_strength;
        s->cs.gate_on = c.gate_on;
        s->cs.gate_db = c.gate_db;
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
    if ((s->confirm == CF_DISCARD || s->confirm == CF_AGAIN) && SDL_GetTicks() >= s->confirm_until) return 0;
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
    /* "format" was its own panel once */
    if ((!strcmp(name, "save") || !strcmp(name, "format")) && s->r_save[2] > 0) open_save(a, s);
    else return 0;
    return 1;
}
