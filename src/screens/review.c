/* Review: see review_screen.h. Layout after docs/design/mockup/v2 (demo-*.dc.html).
 *
 * The side is read once in the background (speech levels for the split, waveform
 * peaks, mains hum); it is never held in memory. The view is ready after the split;
 * the clicks, the hiss profile and what Auto judges by follow ("measuring"), the
 * side read again a few windows at a time on the pool's threads. Splitting again
 * only needs the levels. Cleaned previews are WAV files next to the original
 * (played by the player, reused by Save); the hiss before/after is measured in the
 * background too. Save cleans the notes side by side, and can store the original
 * (always a WAV while it waits) as FLAC, MP3 or Opus instead, or put an MP3 or
 * Opus copy beside it (Save options; store.h). */
#include "review_screen.h"
#include "tapehdr.h"
#include "totape.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "common.h"
#include "dsp.h"
#include "fft.h"
#include "library_screen.h"
#include "loudness.h"
#include "measure.h"
#include "record_screen.h"
#include "recovery.h"
#include "specgram.h"
#include "split.h"
#include "speech.h"
#include "store.h"
#include "tcfile.h"
#include "textfield.h"
#include "utf8.h"
#include "wav.h"

#define FINE 8192                       /* waveform columns kept for the whole side */
#define RV_TAG (-7)                     /* player tag of Review audio */
#define ROW 26
#define SEEK_S 5.0                      /* Back and Forward */
#define NUDGE_S 0.5                     /* Cut earlier and later */
#define TIMES "\xC3\x97"                 /* × */
#define MIN_VIEW_S 0.25                 /* zoomed in all the way, the view shows at least this much ... */
#define DEEP_PER_VIEW 4096              /* deep zoom: peaks read for the view, this many to a view's length */
#define EDGE_PX 24                      /* dragging the line this near the waveform's edge (or past it) scrolls */
#define EDGE_VIEWS_S 0.6                /* ... this many views a second */
#define THUMB_MIN 6                     /* the overview's box is at least this wide, px */
#define ZOOM_SETTLE_MS 150              /* a pinch or Ctrl+wheel: the view's peaks are read once it stops this long */
#define ZOOM_NOTCH 0.5                  /* Ctrl+wheel: a notch zooms by 2^this (the square root of 2) */

enum { RV_NONE, RV_LOADING, RV_READY, RV_FAILED };
enum { CF_NONE, CF_RESPLIT, CF_DISCARD, CF_AGAIN, CF_LOSE };  /* CF_LOSE: Save would delete notes of a saved side */

typedef struct {
    int id;
    int64_t a, b;
    clean_settings cs;
    char path[1100];
    float after_db;
    int state;                          /* 1 computing, 2 ready, -1 failed */
    int moving;                         /* Save is renaming it into a note file */
    Uint32 made_ms;                     /* how long the cleaning took */
    int64_t frames;                     /* its length */
    sg_source sg;                       /* its spectrogram (ready ones) */
} rv_prev;

#define SPEC_N 4096                     /* the analyser's FFT, and the hiss profile's */
#define SPEC_BINS (SPEC_N / 2 + 1)
#define HIST_BINS 80                    /* level histograms: 1 dB bins from HIST_LO to HIST_HI */
#define HIST_LO (-90.0)
#define HIST_HI (-10.0)
#define QUIET_STRETCHES 48              /* the hiss profile: spectra of this many of the quietest stretches */

typedef struct { int64_t *pos, n, cap; } clicklist;
typedef struct {
    int64_t *pos, n;                    /* the clicks found at a strength */
    int state, id;                      /* 0 not yet, 1 being found (by job id; 0: the side's measuring), 2 found,
                                         * -1 could not */
} rv_clicks;

typedef struct review review;

struct review {
    int state;
    int pending_gen;
    lib_pending p;
    int has_p;
    char tape_name[256];
    /* a side of the library open again (review_open_saved): its id, its notes and cleaning as they are
     * there, and the notes' key as they came (saved_changed) */
    int64_t saved;
    lib_note *was;
    size_t n_was;
    clean_settings was_cs;
    uint64_t was_key;
    int64_t want_note;                  /* the note to choose once it is read */
    /* a tape header found at the start (or end) of the side (tapehdr.h): shown, and offered: the tape and
     * side it names (when they differ), the speed it measured; no note is made of it */
    th_found hdr;
    int has_hdr;
    int hdr_end;                        /* it is at the end of the side (said so, or found there): notes before it */
    char hdr_tape[256];                 /* the name of the tape it names, "" when that tape is not in the library */
    int hdr_other;                      /* the library has a tape of its id, but not the one it names (another
                                           label, or made after the header was written: ids come again) */
    char orig[1100];                    /* absolute path of the original */
    char stem[700];                     /* relative path of the side without the suffix */
    char err[1300];
    int load_gen;
    int sr, bits;                       /* the original's rate and depth (wav.h) */
    int64_t n;
    int64_t n_read;                     /* samples read when it was loaded (n, unless the file is short) */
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
    unsigned notes_gen, drawn_gen;      /* the notes changed / as the last frame drew them (its hits' indexes) */
    clean_settings cs;

    int confirm, renaming;
    int64_t rename_a;                   /* the note being named: its start frame */
    Uint64 typed_ms;                    /* the last key typed into a title */
    int type_guard;                     /* the title box closed by itself (the side was read again) while
                                         * typing: the keys that follow at once are not shortcuts */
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
    double zoom;                        /* 1 = the whole side, up to max_zoom (a power of 2); any value
                                         * between (a pinch, Ctrl+wheel), the keys and buttons twice it */
    int64_t view_a;                     /* first frame shown */
    int64_t seen_line;                  /* the line when the view last followed it */
    /* the line dragged along the waveform: where the pointer is; playing when it was taken (it plays
     * on from where it is let go); held silent while out of the note playing; the last edge scroll */
    int wave_drag, drag_play, drag_held, drag_moved;
    float drag_x, drag_x0;
    Uint64 drag_ms;
    /* deep zoom: the side's min and max read for the view (deep_q frames each, from deep_a0), and the
     * read under way (deep_seq; what it reads) */
    float *deep_mn, *deep_mx;
    int64_t deep_a0, deep_q;
    int deep_nb, deep_gen, deep_fail;     /* deep_fail: the load_gen whose read failed */
    int deep_seq, deep_out, out_nb;
    int64_t out_a0, out_q;
    SDL_AtomicInt want_deep;
    Uint64 deep_hold;                   /* zoomed by a pinch or Ctrl+wheel: no new read until then */
    float row_wheel;                    /* the notes table: a touchpad's turn not yet worth a row */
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
    float low_need[2];                  /* and how tall their contents are */
    float clean_scroll;

    /* measured on the side when it was read (measure.h): the frames, the whole side, the hiss
     * profile and how far the hum lines stand over it, the levels' histograms */
    meas_side ms;
    int have_ms;
    meas_range all;
    float *hiss_pw;                     /* SPEC_BINS mean powers, NULL: none */
    float hum_over[5];
    int hum_lines;
    float hist_lv[HIST_BINS];           /* the split's levels (speech band), frames of 20 ms */
    float hist_ms[HIST_BINS];           /* the whole band's (what the gate judges) */
    /* the clicks the click tool finds on the side at clicks_strength (one of cc), and those found at
     * each strength so far: found once, a strength chosen again is there at once */
    int64_t *clicks, nclicks;
    int clicks_strength, clicks_state;  /* 0 none, 1 finding, 2 found, -1 could not */
    rv_clicks cc[CLEAN_CLICK_MAX + 1];
    int clicks_seq, clicks_epoch;       /* the newest job; the side they are of */
    SDL_AtomicInt want_clicks;
    int side_state;                     /* 1: the clicks, the hiss profile and Auto's measures are on their way */
    int autosave;                       /* saving by itself (review_autosave) */
    int as_notes, as_sides;             /* what it saved so far */
    int64_t as_tape;
    char as_what[300];                  /* "Tape 01 \xC2\xB7 side A", of the last side */
    int auto_wait;                      /* Auto chosen (or kept) before the side was measured: set once it is */
    /* what Auto judges the side by (measured with the rest when it was read), and whether Auto was
     * chosen (the switch shows it while the knobs are as Auto set them) */
    clean_auto_meas am;
    int have_am, auto_on;
    char auto_tip[400];                 /* the Auto line's tooltip, in the last frame */
    /* the volume tool's gain over the side (per frame of ms, NAN outside the notes) and what it was for */
    float *vol_db;
    int64_t vol_n;
    uint64_t vol_key;
    /* whether the volume tool finds each note hiss alone, as the export judges it (clean_level_hiss
     * on the note's samples after the steps before it), for the steps' settings vh_key; worked out
     * in the background, a few notes at a time (vh_state 1) */
    struct { int64_t a, b; uint64_t key; int hiss; } *vh;
    int vh_n, vh_cap, vh_state, vh_seq, vh_need, vh_gen;
    SDL_AtomicInt want_vh;
    /* the round under way (vh_state 1): its settings and notes, the notes to judge, the next of
     * them to hand out, the jobs out */
    uint64_t vh_key;
    unsigned vh_notes_gen;
    struct { int64_t a, b; } *vh_todo;
    int vh_ntodo, vh_next, vh_out;
    /* the analyser at the line: original and cleaned spectra (dB), and where they were taken */
    float sp_orig[SPEC_BINS], sp_clean[SPEC_BINS];
    int sp_have_orig, sp_have_clean, sp_prev;
    int64_t sp_at;
    /* the meters: the held peak */
    float hold_db;
    Uint64 hold_until;
    sg_source sg;                       /* the side's spectrogram (specgram.h; key 0: none yet) */
    float sg_cover;                     /* the share of it drawn in the last frame, -1 not shown */
    float wave_y, wave_h;
    float ed_r[4];                      /* the editor: the overview, the lane, the sound and the ruler (zoom, pan) */
    int narrow;                         /* the last frame was laid out narrow (tabs) */

    /* the work on the side not saved yet, kept in the library (lib_draft_*) so that it comes back
     * after an unexpected stop: written when something was changed by hand (the notes at once,
     * the knobs, a title being typed and the view JR_DELAY_MS after the first change) */
    int jr_user;                        /* the user did something since the side was read */
    uint64_t jr_edit, jr_view;          /* of what was written last */
    Uint64 jr_at;                       /* a write of the view is due then (0: none) */
    int jr_said;                        /* "restored" was said once this run */
};

static review *self(app *a) { return a->n_screens > TAB_REVIEW ? a->state[TAB_REVIEW] : NULL; }

/* the splits of the view (layout.h: LAY_REVIEW) and the tabs of the lower row */
enum { RS_VIEW, RS_TOP, RS_LEFT, RS_LOW, RS_RIGHT };
enum { RTAB_NOTES, RTAB_SPLIT, RTAB_CLEAN, RTAB_SPECTRUM };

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
 * is not part of a preset. Auto, when it was chosen, before the fixed ones (what it
 * set may be one of them). */
static int clean_preset_now(const review *s)
{
    if (s->auto_wait) return CLEAN_PRESET_AUTO;         /* it sets the knobs once the side is measured */
    if (s->auto_on && s->have_am) {
        clean_settings c = s->cs;
        clean_auto(&c, &s->am);
        if (cs_same(&c, &s->cs)) return CLEAN_PRESET_AUTO;
    }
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
    s->notes_gen++;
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
    s->notes[at] = (rv_note){ .a = a, .b = b, .title = title, .keep = keep };
    s->n_notes++;
    s->notes_gen++;
    return 0;
}

static void remove_note(review *s, int at)
{
    free(s->notes[at].title);
    memmove(&s->notes[at], &s->notes[at + 1], (size_t)(s->n_notes - at - 1) * sizeof *s->notes);
    s->n_notes--;
    s->notes_gen++;
}

/* ---- a side of the library open again ---- */

/* The notes as they stand: where each is, whether it is kept, its title. */
static uint64_t notes_key(const review *s)
{
    uint64_t h = 1469598103934665603ull;
    for (int i = 0; i < s->n_notes; i++) {
        const rv_note *n = &s->notes[i];
        const char *t = n->title ? n->title : "";
        int64_t v[3] = { n->a, n->b, n->keep };
        for (size_t k = 0; k < sizeof v; k++) h = (h ^ ((const unsigned char *)v)[k]) * 1099511628211ull;
        for (; *t; t++) h = (h ^ (unsigned char)*t) * 1099511628211ull;
        h = (h ^ 1) * 1099511628211ull;
    }
    return h;
}

static int saved_cuts_changed(const review *s) { return notes_key(s) != s->was_key; }
static int saved_changed(const review *s) { return saved_cuts_changed(s) || !cs_same(&s->cs, &s->was_cs); }

/* There is something Undo my cuts takes back. */
static int can_undo(const review *s) { return s->saved ? saved_cuts_changed(s) : s->edited; }

/* The notes as the library has them; they count as cut by hand, so a knob of Split asks first. */
static int saved_notes(review *s)
{
    free_notes(s);
    for (size_t i = 0; i < s->n_was; i++) {
        const lib_note *w = &s->was[i];
        int64_t b = w->end_frame < s->n ? w->end_frame : s->n;
        char *t = dupstr(w->title);
        if (w->start_frame >= b || insert_note(s, s->n_notes, w->start_frame, b, t, 1) != 0) {
            free(t);
            return -1;
        }
    }
    s->edited = 1;
    s->was_key = notes_key(s);
    return s->n_notes ? 0 : -1;
}

/* Notes of the library none of the kept ones has any sound of: Save would delete them. */
static int saved_lost(const review *s)
{
    int lost = 0;
    for (size_t i = 0; i < s->n_was; i++) {
        int in = 0;
        for (int k = 0; !in && k < s->n_notes; k++)
            in = s->notes[k].keep && s->notes[k].a < s->was[i].end_frame && s->notes[k].b > s->was[i].start_frame;
        lost += !in;
    }
    return lost;
}

/* The note of the library that note i still is: the same sound; NULL when it was changed. */
static const lib_note *saved_same(const review *s, const rv_note *n)
{
    for (size_t i = 0; i < s->n_was; i++)
        if (s->was[i].start_frame == n->a && s->was[i].end_frame == n->b) return &s->was[i];
    return NULL;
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
    Uint32 ms;
    int64_t frames;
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
    Uint64 t0 = SDL_GetTicks();
    j->rc = clean_apply(x, n, sr, &j->cs, &y, &ny);
    j->ms = (Uint32)(SDL_GetTicks() - t0);
    j->frames = ny;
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
    s->prev[idx].made_ms = j->ms;
    s->prev[idx].frames = j->frames;
    /* coloured as the side is, so the two compare */
    sg_source_set(&s->prev[idx].sg, j->dst, 0, j->frames, s->sr, s->sg.top_db);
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
    if (s->auto_wait) return;                   /* Auto is about to set the knobs */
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
    jobs_submit_lane(a->jobs, JOB_URGENT, prev_run, prev_done, j);       /* the selected note's: listened to next */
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
            jobs_submit_lane(a->jobs, JOB_URGENT, measure_run, measure_done, j);
        }
    }
    want_preview(a, s, s->sel);
}

static void rename_commit(app *a, review *s);

static void select_note(app *a, review *s, int i)
{
    if (!s->n_notes) { s->sel = 0; return; }
    if (i < 0) i = 0;
    if (i >= s->n_notes) i = s->n_notes - 1;
    /* the title box is on the chosen row: a title being typed is saved to its note before another is chosen */
    if (s->renaming && s->notes[i].a != s->rename_a) rename_commit(a, s);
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
    p->shortest_note_s = st->shortest_s >= 0 && st->shortest_s <= 30 ? st->shortest_s : p->shortest_note_s;
}

/* The cleaning this side starts with (the hum as detected unless a frequency
 * was kept; Auto as this side measures, once it is measured). */
static void start_clean(app *a, const review *s, clean_settings *c)
{
    const clean_start *st = &a->set.clean;
    clean_settings_default(c);
    if (st->auto_on && s->have_am) {
        clean_auto(c, &s->am);
        return;
    }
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
    const split_params *q = s->confirm == CF_RESPLIT ? &s->sp_ask : &s->sp;     /* the values the panel shows */
    return fabs(p.pause_longer_than_s - q->pause_longer_than_s) < 1e-6 &&
           fabs(p.quieter_than_db - q->quieter_than_db) < 1e-6 && p.trim_ends == q->trim_ends &&
           p.no_split == q->no_split && fabs(p.shortest_note_s - q->shortest_note_s) < 1e-6;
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
    st->shortest_s = s->sp.shortest_note_s;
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
    st->auto_on = clean_preset_now(s) == CLEAN_PRESET_AUTO;    /* Auto: each side measured anew */
    app_save_settings(a);
}

/* ---- clicks on the side ---- */

/* The click tool's finder along the side, as dsp_click_find sees it in windows of CH samples plus
 * a margin M each side (a click at a window's edge is found in the next one): window k holds
 * samples [k CH, (k + 1) CH + 2 M) (the last one: to the end) and keeps the clicks from M into it
 * (the first: from 0) to M into the next (the last: to the end). The windows do not depend on each
 * other, so they are searched a few at a time on the pool's threads and put together in order:
 * the same clicks as one pass along the side. */
#define CS_WIN_S 5                      /* CH, seconds */
#define CS_CHUNK 6                      /* windows read and searched at once */
#define CS_MAXC 4096                    /* clicks kept of a window */
#define CS_SKIPPED 1                    /* no longer wanted (not a TC_E_*) */

typedef struct {
    const char *src;
    int sr, ns;
    const int *strength;
    int64_t n, M, CH, K;                /* K full windows; the last one, to the end, after them */
    int nw;
    clicklist *out;                     /* [chunk * ns + k] */
    int *rc;                            /* per chunk */
    SDL_AtomicInt *want, *stopping;     /* want != id: no longer wanted (want NULL: always wanted) */
    int id;
} cside;

static int cl_add(clicklist *l, int64_t p)
{
    if (l->n == l->cap) {
        int64_t nc = l->cap ? l->cap * 2 : 256;
        int64_t *np = realloc(l->pos, (size_t)nc * sizeof *np);
        if (!np) return TC_E_NOMEM;
        l->pos = np;
        l->cap = nc;
    }
    l->pos[l->n++] = p;
    return TC_OK;
}

static int64_t cs_end(const cside *c, int64_t k) { return k < c->K ? (k + 1) * c->CH + 2 * c->M : c->n; }

static void cs_chunk(void *ctx, int ch)
{
    cside *c = ctx;
    if ((c->want && SDL_GetAtomicInt(c->want) != c->id) || SDL_GetAtomicInt(c->stopping)) {
        c->rc[ch] = CS_SKIPPED;
        return;
    }
    int64_t w0 = (int64_t)ch * CS_CHUNK, w1 = w0 + CS_CHUNK < c->nw ? w0 + CS_CHUNK : c->nw;
    int64_t a = w0 * c->CH, got;
    float *x;
    int sr;
    int rc = wav_read_range(c->src, a, cs_end(c, w1 - 1), &x, &got, &sr);
    if (rc != TC_OK) { c->rc[ch] = rc; return; }
    int64_t tmp[CS_MAXC];
    for (int64_t k = w0; rc == TC_OK && k < w1; k++) {
        int64_t ws = k * c->CH, lo = k ? ws + c->M : 0, hi = k < c->K ? ws + c->M + c->CH : INT64_MAX;
        for (int s = 0; rc == TC_OK && s < c->ns; s++) {
            int64_t cnt = 0;
            if (c->strength[s] == 0) continue;          /* finds none */
            rc = dsp_click_find(x + (ws - a), cs_end(c, k) - ws, c->sr, c->strength[s], tmp, CS_MAXC, &cnt);
            for (int64_t q = 0; rc == TC_OK && q < cnt && q < CS_MAXC; q++) {
                int64_t p = ws + tmp[q];
                if (p >= lo && p < hi) rc = cl_add(&c->out[ch * c->ns + s], p);
            }
        }
    }
    free(x);
    c->rc[ch] = rc;
}

/* The clicks at ns strengths in the first n samples of src, into out[0..ns) (the caller frees
 * their pos): TC_OK, CS_SKIPPED when no longer wanted or the app is closing, or TC_E_*. */
static int side_clicks(jobs *jq, const char *src, int sr, int64_t n, int ns, const int *strength, SDL_AtomicInt *want,
                       int id, SDL_AtomicInt *stopping, clicklist *out)
{
    memset(out, 0, (size_t)ns * sizeof *out);
    if (sr <= 0 || n <= 0) return TC_OK;
    cside c = { src, sr, ns, strength, n, sr / 25, (int64_t)sr * CS_WIN_S, 0, 0, NULL, NULL, want, stopping, id };
    c.K = n >= c.CH + 2 * c.M ? (n - 2 * c.M) / c.CH : 0;
    c.nw = (int)(c.K + (n > c.K * c.CH ? 1 : 0));
    int any = 0, nch = (c.nw + CS_CHUNK - 1) / CS_CHUNK;
    for (int s = 0; s < ns; s++) {
        if (strength[s] < 0 || strength[s] > 100) return TC_E_ARG;
        any |= strength[s] != 0;
    }
    if (!any || nch <= 0) return TC_OK;
    c.out = calloc((size_t)nch * (size_t)ns, sizeof *c.out);
    c.rc = calloc((size_t)nch, sizeof *c.rc);
    int rc = c.out && c.rc ? TC_OK : TC_E_NOMEM;
    if (rc == TC_OK) jobs_parallel(jq, nch, cs_chunk, &c);
    for (int ch = 0; rc == TC_OK && ch < nch; ch++) rc = c.rc[ch];
    for (int s = 0; rc == TC_OK && s < ns; s++) {
        int64_t total = 0;
        for (int ch = 0; ch < nch; ch++) total += c.out[ch * ns + s].n;
        out[s].pos = malloc((size_t)(total > 0 ? total : 1) * sizeof *out[s].pos);
        if (!out[s].pos) { rc = TC_E_NOMEM; break; }
        for (int ch = 0; ch < nch; ch++) {
            const clicklist *l = &c.out[ch * ns + s];
            if (l->n) memcpy(out[s].pos + out[s].n, l->pos, (size_t)l->n * sizeof *l->pos);
            out[s].n += l->n;
        }
        out[s].cap = out[s].n;
    }
    for (int i = 0; c.out && i < nch * ns; i++) free(c.out[i].pos);
    free(c.out);
    free(c.rc);
    if (rc != TC_OK)
        for (int s = 0; s < ns; s++) { free(out[s].pos); out[s] = (clicklist){ 0 }; }
    return rc;
}

int review_side_clicks(jobs *jq, const char *path, int strength, int64_t **pos, int64_t *n)
{
    wav_reader *r;
    wav_info info;
    *pos = NULL;
    *n = 0;
    int rc = wav_reader_open(path, &r, &info);
    if (rc != TC_OK) return rc;
    wav_reader_close(r);
    SDL_AtomicInt stop;
    SDL_SetAtomicInt(&stop, 0);
    clicklist l;
    rc = side_clicks(jq, path, info.sample_rate, info.frames, 1, &strength, NULL, 0, &stop, &l);
    if (rc == TC_OK) { *pos = l.pos; *n = l.n; }
    return rc;
}

/* What is shown: the clicks at the click tool's strength when they are found (while they are
 * being found, the last ones found stay). */
static void clicks_show(review *s)
{
    int st = s->cs.click_strength;
    s->clicks_strength = st;
    if (st < 0 || st > CLEAN_CLICK_MAX) { s->clicks_state = -1; return; }
    if (s->cc[st].state == 2) {
        s->clicks = s->cc[st].pos;
        s->nclicks = s->cc[st].n;
    }
    s->clicks_state = s->cc[st].state;
}

typedef struct {
    char src[1100];
    int id, epoch, strength, sr, rc;
    int64_t n;
    jobs *jq;
    SDL_AtomicInt *want, *stopping;
    clicklist found;
} click_job;

static void clicks_run(void *d)
{
    click_job *j = d;
    if (SDL_GetAtomicInt(j->want) != j->id) { j->rc = CS_SKIPPED; return; }
    j->rc = side_clicks(j->jq, j->src, j->sr, j->n, 1, &j->strength, j->want, j->id, j->stopping, &j->found);
}

/* Keeps clicks found at a strength (rc TC_OK), or marks them as not found (skipped: asked again
 * when wanted; failed: not again at this strength). */
static void clicks_keep(review *s, int strength, int rc, clicklist *l)
{
    if (strength < 0 || strength > CLEAN_CLICK_MAX) return;
    rv_clicks *e = &s->cc[strength];
    if (rc == TC_OK) {
        if (s->clicks == e->pos) s->clicks = NULL, s->nclicks = 0;
        free(e->pos);
        e->pos = l->pos;
        e->n = l->n;
        e->state = 2;
        l->pos = NULL;
    } else if (e->state == 1) {
        e->state = rc == CS_SKIPPED ? 0 : -1;
    }
    clicks_show(s);
}

static void clicks_done(void *ctx, void *d)
{
    app *a = ctx;
    click_job *j = d;
    review *s = a ? self(a) : NULL;
    if (s && j->epoch == s->clicks_epoch && s->cc[j->strength].id == j->id)
        clicks_keep(s, j->strength, j->rc, &j->found);
    free(j->found.pos);
    free(j);
}

/* The clicks at the click tool's strength, found or on their way. */
static void want_clicks(app *a, review *s)
{
    if (s->state != RV_READY) return;
    clicks_show(s);
    int st = s->cs.click_strength;
    if (st < 0 || st > CLEAN_CLICK_MAX) return;
    rv_clicks *e = &s->cc[st];
    if (e->state == 2 || e->state == -1) return;       /* found (maybe none), or failed */
    if (e->state == 1) {                                /* on its way: the others need not be */
        SDL_SetAtomicInt(&s->want_clicks, e->id);
        return;
    }
    click_job *j = calloc(1, sizeof *j);
    if (!j) return;
    snprintf(j->src, sizeof j->src, "%s", s->orig);
    j->id = ++s->clicks_seq;
    j->epoch = s->clicks_epoch;
    j->strength = st;
    j->sr = s->sr;
    j->n = s->n_read;
    j->jq = a->jobs;
    j->want = &s->want_clicks;
    j->stopping = &a->stopping;
    e->state = 1;
    e->id = j->id;
    clicks_show(s);
    SDL_SetAtomicInt(&s->want_clicks, j->id);
    jobs_submit(a->jobs, clicks_run, clicks_done, j);
}

/* ---- the volume tool's judgement of the notes ---- */

/* The settings of the steps before the level step's judgement (clean_level_hiss), as one key. */
static uint64_t vh_key_of(const clean_settings *c)
{
    uint64_t key = 1469598103934665603ull;
#define MIX(v) (key = (key ^ (uint64_t)(v)) * 1099511628211ull)
    MIX(c->speed_on);
    if (c->speed_on) { MIX(llround(c->speed_coarse * 1e6)); MIX(llround(c->speed_fine_pct * 1e6)); }
    MIX(c->lowcut_on);
    if (c->lowcut_on) MIX(c->lowcut_hz);
    MIX(c->hum_on);
    if (c->hum_on) { MIX(c->hum_f0); MIX(c->hum_strength); }
    MIX(c->click_on);
    if (c->click_on) MIX(c->click_strength);
#undef MIX
    return key;
}

/* The volume tool's judgement of frames [a, b) at those settings: 1 hiss alone, 0 not, -1 not known. */
static int vh_find(const review *s, int64_t a, int64_t b, uint64_t key)
{
    for (int i = 0; i < s->vh_n; i++)
        if (s->vh[i].a == a && s->vh[i].b == b && s->vh[i].key == key) return s->vh[i].hiss;
    return -1;
}

#define VH_BATCH 2                      /* notes a job judges at most, so a preview is not kept waiting long */

typedef struct {
    char src[1100];
    int id, n, done;
    uint64_t key;
    clean_settings cs;
    SDL_AtomicInt *want, *stopping;
    int64_t a[VH_BATCH], b[VH_BATCH];
    int hiss[VH_BATCH];
} vh_job;

static void vh_run(void *d)
{
    vh_job *j = d;
    for (int i = 0; i < j->n; i++) {
        if (SDL_GetAtomicInt(j->want) != j->id || SDL_GetAtomicInt(j->stopping)) break;
        float *x;
        int64_t n;
        int sr;
        int rc = wav_read_range(j->src, j->a[i], j->b[i], &x, &n, &sr);
        if (rc == TC_OK) {
            rc = clean_level_hiss(x, n, sr, &j->cs);
            free(x);
        }
        j->hiss[i] = rc == 0 || rc == 1 ? rc : 0;   /* could not be judged: drawn lifted, as before */
        j->done = i + 1;
    }
}

static void vh_done(void *ctx, void *d);

/* Jobs of a round at once: all the threads but one (for a preview, the peaks), one while a
 * preview is made (it gets the cores; the rest come back at the next frame). */
static int vh_par(app *a)
{
    int n = jobs_threads(a->jobs) - 1;
    return n < 1 || jobs_urgent(a->jobs) > 0 ? 1 : n;
}

/* The round's next notes to a job; 0 if there are none (or it could not be queued). */
static int vh_submit(app *a, review *s)
{
    if (s->vh_next >= s->vh_ntodo) return 0;
    vh_job *j = calloc(1, sizeof *j);
    if (!j) return 0;
    while (j->n < VH_BATCH && s->vh_next < s->vh_ntodo) {
        j->a[j->n] = s->vh_todo[s->vh_next].a;
        j->b[j->n] = s->vh_todo[s->vh_next].b;
        j->n++;
        s->vh_next++;
    }
    snprintf(j->src, sizeof j->src, "%s", s->orig);
    j->id = s->vh_seq;
    j->key = s->vh_key;
    j->cs = s->cs;
    j->want = &s->want_vh;
    j->stopping = &a->stopping;
    s->vh_out++;
    if (!jobs_submit(a->jobs, vh_run, vh_done, j)) { s->vh_out--; return 0; }   /* vh_done(NULL, j) freed it */
    return 1;
}

static void vh_done(void *ctx, void *d)
{
    app *a = ctx;
    vh_job *j = d;
    review *s = a ? self(a) : NULL;
    if (s && j->id == s->vh_seq) {
        if (s->vh_n + j->done > s->vh_cap) {
            int nc = s->vh_n + j->done + 64;
            void *nv = realloc(s->vh, (size_t)nc * sizeof *s->vh);
            if (nv) { s->vh = nv; s->vh_cap = nc; }
        }
        for (int i = 0; i < j->done && s->vh_n < s->vh_cap; i++) {
            s->vh[s->vh_n].a = j->a[i];
            s->vh[s->vh_n].b = j->b[i];
            s->vh[s->vh_n].key = j->key;
            s->vh[s->vh_n].hiss = j->hiss[i];
            s->vh_n++;
        }
        s->vh_gen++;
        s->vh_out--;
        while (s->vh_out < vh_par(a) && vh_submit(a, s)) {}     /* the next notes now, not at the next frame */
        if (s->vh_out == 0) s->vh_state = 0;
    }
    free(j);
}

/* The notes the volume graph has no judgement for yet, judged in the background: a round of them,
 * a few notes a job, as many jobs at once as leave a thread for the rest. A round for other
 * settings or notes than these is left (its jobs stop after the note they are at). */
static void want_vol_hiss(app *a, review *s)
{
    if (s->state != RV_READY || !s->vh_need || s->auto_wait) return;
    s->vh_need = 0;
    if (s->sr <= 0) return;
    uint64_t key = vh_key_of(&s->cs);
    if (s->vh_state == 1 && s->vh_key == key && s->vh_notes_gen == s->notes_gen) {      /* under way */
        while (s->vh_out < vh_par(a) && vh_submit(a, s)) {}
        return;
    }
    /* what is kept: the notes there are now, at any settings (a step turned off and on again) */
    int keep = 0;
    for (int i = 0; i < s->vh_n; i++) {
        int now = 0;
        for (int k = 0; k < s->n_notes && !now; k++) now = s->notes[k].a == s->vh[i].a && s->notes[k].b == s->vh[i].b;
        if (now) s->vh[keep++] = s->vh[i];
    }
    s->vh_n = keep;
    void *nv = realloc(s->vh_todo, (size_t)(s->n_notes > 0 ? s->n_notes : 1) * sizeof *s->vh_todo);
    if (!nv) return;
    s->vh_todo = nv;
    s->vh_ntodo = s->vh_next = s->vh_out = 0;
    for (int k = 0; k < s->n_notes; k++) {
        if (vh_find(s, s->notes[k].a, s->notes[k].b, key) >= 0) continue;
        s->vh_todo[s->vh_ntodo].a = s->notes[k].a;
        s->vh_todo[s->vh_ntodo].b = s->notes[k].b;
        s->vh_ntodo++;
    }
    s->vh_seq++;                        /* the jobs of the round before are not wanted */
    SDL_SetAtomicInt(&s->want_vh, s->vh_seq);
    s->vh_key = key;
    s->vh_notes_gen = s->notes_gen;
    s->vh_state = 0;
    while (s->vh_out < vh_par(a) && vh_submit(a, s)) {}
    if (s->vh_out > 0) s->vh_state = 1;
}

/* ---- loading and splitting ---- */

typedef struct {
    char path[1100];
    int gen, rc, sr, bits, hum;
    int64_t n, nlv, nnotes;
    int64_t n_read;                     /* samples read (n, unless the file is shorter than it says) */
    double *lv;
    float *fine;
    int nfine;
    split_params sp;
    split_note *notes;
    meas_side ms;                       /* the frames of the side */
    int meas_ok;
    /* where the hiss profile and Auto's voice spectrum are taken (measured after the split) */
    int nq, nl;
    int64_t qst[QUIET_STRETCHES], lst[MEAS_LOUD_COUNT];
    SDL_AtomicInt permille;             /* how far, 0..1000 */
    SDL_AtomicInt *stopping;            /* the app is quitting: stop reading */
    jobs *jq;
    th_found hdr;                       /* a tape header in the first or the last TH_LOOK_S seconds */
    int has_hdr;
    int hdr_end;                        /* found in the last ones (or said to be at the end) */
} load_job;

/* The side is read in blocks of pieces; while one block is read, the one before goes to the
 * split's levels (with the waveform and the hum) and to the frames' measures, on three threads.
 * Each gets the pieces in order, as the reader gave them, as in one pass along the side. */
#define LOAD_PIECE 65536
#define LOAD_PIECES 16                  /* a block */

typedef struct {
    load_job *j;
    wav_reader *r;
    float *buf[2];
    int64_t piece[2][LOAD_PIECES];      /* the pieces' lengths */
    int np[2], cur, rc;                 /* pieces in each block (rc: a read failed); the block in hand */
    int64_t at;                         /* its first sample */
    split_levels *lv;
    int meas_ok;
    int64_t bl, nb;                     /* the hum's blocks */
    float *hum;
    int c;                              /* the fine column of sample g is g nfine / n: c, until next_c */
    int64_t next_c;
} load_pass;

static void load_read(load_pass *p, int k)
{
    int64_t off = 0, got = 0;
    p->np[k] = 0;
    while (p->np[k] < LOAD_PIECES && (got = wav_reader_read(p->r, p->buf[k] + off, LOAD_PIECE)) > 0) {
        p->piece[k][p->np[k]++] = got;
        off += got;
    }
    if (got < 0) p->rc = (int)got;
}

static void load_part(void *d, int part)
{
    load_pass *p = d;
    load_job *j = p->j;
    const float *x = p->buf[p->cur];
    int64_t n = 0;
    for (int i = 0; i < p->np[p->cur]; i++) n += p->piece[p->cur][i];
    if (part == 0) {
        load_read(p, !p->cur);                  /* the next block */
    } else if (part == 1) {
        const float *q = x;
        for (int i = 0; i < p->np[p->cur]; q += p->piece[p->cur][i], i++)
            split_levels_feed(p->lv, q, p->piece[p->cur][i]);
        for (int64_t i = 0; i < n; i++) {
            while (p->at + i >= p->next_c && p->c < j->nfine) {
                p->c++;
                p->next_c = ((int64_t)(p->c + 1) * j->n + j->nfine - 1) / j->nfine;
            }
            float v = fabsf(x[i]);
            if (p->c < j->nfine && v > j->fine[p->c]) j->fine[p->c] = v;
        }
        for (int64_t k = 0; k < p->nb; k++) {
            int64_t s0 = p->nb > 1 ? k * (j->n - p->bl) / (p->nb - 1) : 0, lo = s0 > p->at ? s0 : p->at;
            int64_t hi = s0 + p->bl < p->at + n ? s0 + p->bl : p->at + n;
            if (lo < hi) memcpy(p->hum + k * p->bl + (lo - s0), x + (lo - p->at), (size_t)(hi - lo) * sizeof *x);
        }
    } else {
        const float *q = x;
        for (int i = 0; p->meas_ok && i < p->np[p->cur]; q += p->piece[p->cur][i], i++)
            if (meas_feed(&j->ms, q, p->piece[p->cur][i]) != TC_OK) p->meas_ok = 0;
    }
}

/* Is t the tape the header names? Its id alone is not enough: the library gives a deleted tape's id to the
 * next one made. So the label it gives must be the header's (when the header has one), and it must have
 * been made by the day the header was written (a day of slack for the clock and time zones). */
static int header_names(const th_info *h, const lib_tape *t)
{
    if (h->label[0]) {
        char l[TH_LABEL + 1];
        totape_label_of(t->name ? t->name : "", l);
        if (strcmp(l, h->label)) return 0;
    }
    if (h->year && t->created_at > 0) {
        time_t c = (time_t)t->created_at;
        struct tm *tm = localtime(&c);
        if (tm && th_days(tm->tm_year + 1900, tm->tm_mon + 1, tm->tm_mday) > th_days(h->year, h->month, h->day) + 1)
            return 0;
    }
    return 1;
}

/* A tape header (Copy to tape writes one) in the first TH_LOOK_S seconds of the side, else in the last. */
static void find_header(load_job *j)
{
    int64_t look = (int64_t)TH_LOOK_S * j->sr;
    for (int end = 0; end < 2 && !j->has_hdr; end++) {
        int64_t a = end ? j->n - look : 0, b = end ? j->n : (look < j->n ? look : j->n);
        if (end && a <= 0) break;                       /* a short side: its start was all of it */
        if (a < 0) a = 0;
        float *x = NULL;
        int64_t n = 0;
        int sr = 0;
        if (wav_read_range(j->path, a, b, &x, &n, &sr) == TC_OK && n > 0) {
            th_found f;
            if (th_find(x, n, sr, &f) == 1) {
                f.start += a;
                f.end += a;
                j->hdr = f;
                j->has_hdr = 1;
                /* where it is decides which way the notes are cut, whatever it says of itself */
                j->hdr_end = f.info.at_end || end || f.start > j->n / 2;
            }
        }
        free(x);
    }
}

/* The header is no note: a note inside it goes, one that runs into it is cut at its edge (a header
 * at the start: the note begins after it; at the end: it ends before it). Returns how many are left. */
static int64_t header_cut(const th_found *h, int at_end, int sr, split_note *v, int64_t n)
{
    int64_t k = 0, min = sr / 4;
    for (int64_t i = 0; i < n; i++) {
        split_note x = v[i];
        if (x.end_frame > h->start && x.start_frame < h->end) {
            if (x.start_frame >= h->start && x.end_frame <= h->end) continue;
            if (x.start_frame < h->start && (at_end || x.end_frame <= h->end)) x.end_frame = h->start;
            else x.start_frame = h->end;
        }
        if (x.end_frame - x.start_frame < min) continue;
        v[k++] = x;
    }
    return k;
}

static void load_run(void *d)
{
    load_job *j = d;
    load_pass p;
    memset(&p, 0, sizeof p);
    p.j = j;
    wav_info info;
    j->rc = wav_reader_open(j->path, &p.r, &info);
    if (j->rc != TC_OK) return;
    j->sr = info.sample_rate;
    j->bits = info.bits;
    j->n = info.frames;
    if (j->n <= 0 || j->sr < 8000) {
        j->rc = TC_E_FORMAT;
        wav_reader_close(p.r);
        return;
    }
    p.lv = split_levels_begin(j->sr);
    p.meas_ok = meas_begin(&j->ms, j->sr) == TC_OK;
    j->nfine = (int)(j->n < FINE ? j->n : FINE);
    j->fine = calloc((size_t)(j->nfine > 0 ? j->nfine : 1), sizeof *j->fine);
    p.next_c = (j->n + j->nfine - 1) / j->nfine;
    /* up to 30 one-second blocks spread over the side, for the hum */
    p.bl = j->n < j->sr ? j->n : j->sr;
    p.nb = p.bl > 0 ? (j->n / p.bl < 30 ? j->n / p.bl : 30) : 0;
    p.hum = malloc((size_t)(p.nb * p.bl > 0 ? p.nb * p.bl : 1) * sizeof *p.hum);
    for (int k = 0; k < 2; k++) p.buf[k] = malloc((size_t)LOAD_PIECE * LOAD_PIECES * sizeof *p.buf[k]);
    if (!p.lv || !j->fine || !p.hum || !p.buf[0] || !p.buf[1]) j->rc = TC_E_NOMEM;
    if (j->rc == TC_OK) load_read(&p, 0);
    while (j->rc == TC_OK && p.rc == TC_OK && p.np[p.cur] > 0) {
        jobs_parallel(j->jq, 3, load_part, &p);
        for (int i = 0; i < p.np[p.cur]; i++) p.at += p.piece[p.cur][i];
        p.cur = !p.cur;
        if (SDL_GetAtomicInt(j->stopping)) { j->rc = TC_E_IO; break; }
        SDL_SetAtomicInt(&j->permille, (int)(p.at >= j->n ? 950 : p.at * 950 / j->n));   /* the split: the rest */
    }
    if (j->rc == TC_OK && p.rc != TC_OK) j->rc = p.rc;
    wav_reader_close(p.r);
    j->n_read = p.at;
    int64_t fed = 0;
    if (p.lv) {
        int rc = split_levels_end(p.lv, &j->lv, &j->nlv, &fed);
        if (j->rc == TC_OK) j->rc = rc;
    }
    if (j->rc == TC_OK) {
        j->hum = dsp_hum_detect(p.hum, p.nb * p.bl, j->sr);
        j->rc = split_notes_levels(j->lv, j->nlv, j->n, j->sr, &j->sp, &j->notes, &j->nnotes);
    }
    free(p.hum);
    free(p.buf[0]);
    free(p.buf[1]);
    int meas_ok = p.meas_ok;
    if (meas_ok) meas_end(&j->ms);
    else meas_free(&j->ms);
    j->meas_ok = meas_ok;
    if (j->rc == TC_OK && meas_ok) {
        j->nq = meas_quiet_starts(&j->ms, SPEC_N, QUIET_STRETCHES, j->qst);
        j->nl = meas_loud_starts(&j->ms, meas_auto_fft(j->sr), MEAS_LOUD_COUNT, j->lst);
    }
    if (j->rc == TC_OK) find_header(j);
}

static void free_load_job(load_job *j)
{
    free(j->lv);
    free(j->fine);
    free(j->notes);
    meas_free(&j->ms);
    free(j);
}

/* ---- measured after the split: the clicks, the hiss profile, what Auto judges by ---- */

typedef struct {
    char path[1100];
    int gen, sr, hum, nq, nl, meas_ok;
    int64_t n_read;
    int64_t qst[QUIET_STRETCHES], lst[MEAS_LOUD_COUNT];
    meas_side ms;                       /* the frames' mean squares only (meas_auto) */
    int ns, strength[2], crc;           /* the clicks at the starting strength, and at Auto's (if not the same) */
    clicklist clicks[2];
    float *hiss_pw;                     /* the hiss profile (SPEC_BINS), NULL: none */
    float *loud;                        /* the voice's spectrum (meas_auto_fft), NULL: none */
    clean_auto_meas am;
    int have_am;
    jobs *jq;
    SDL_AtomicInt *stopping;
} side_job;

/* The mean spectrum (nfft / 2 + 1 bins) of k stretches of nfft samples from their starts
 * (meas_profile's maths, one stretch at a time); NULL: none. */
static float *side_profile(wav_reader *r, const int64_t *st, int k, int nfft)
{
    int nb = nfft / 2 + 1, used = 0;
    float *acc = calloc((size_t)nb, sizeof *acc), *pw = malloc((size_t)nb * sizeof *pw);
    float *x = malloc((size_t)nfft * sizeof *x);
    for (int i = 0; r && acc && pw && x && i < k; i++) {
        if (wav_reader_seek(r, st[i]) != TC_OK || wav_reader_read(r, x, nfft) != nfft) continue;
        int64_t at = 0;
        if (meas_profile(x, nfft, &at, 1, nfft, pw) == 1) {
            for (int b = 0; b < nb; b++) acc[b] += pw[b];
            used++;
        }
    }
    free(x);
    free(pw);
    if (!acc || !used) { free(acc); return NULL; }
    for (int b = 0; b < nb; b++) acc[b] /= (float)used;
    return acc;
}

static void side_part(void *d, int part)
{
    side_job *j = d;
    if (part == 0) {
        j->crc = side_clicks(j->jq, j->path, j->sr, j->n_read, j->ns, j->strength, NULL, 0, j->stopping, j->clicks);
        return;
    }
    if (!j->meas_ok) return;
    /* the hiss: the mean spectrum of the quietest stretches of the side; Auto: the voice's spectrum
     * too, fine enough to tell rumble from the mains lines (the file opened once for both) */
    wav_reader *r = NULL;
    wav_info info;
    if (wav_reader_open(j->path, &r, &info) != TC_OK) r = NULL;
    j->hiss_pw = side_profile(r, j->qst, j->nq, SPEC_N);
    j->loud = side_profile(r, j->lst, j->nl, meas_auto_fft(j->sr));
    if (r) wav_reader_close(r);
}

static void side_run(void *d)
{
    side_job *j = d;
    jobs_parallel(j->jq, 2, side_part, j);
    if (!j->meas_ok || SDL_GetAtomicInt(j->stopping)) return;
    int64_t auto_clicks = -1;
    for (int k = 0; k < j->ns; k++)
        if (j->crc == TC_OK && j->strength[k] == CLEAN_CLICK_DEF) auto_clicks = j->clicks[k].n;
    int ln = meas_auto_fft(j->sr);
    meas_spectrum q = { j->hiss_pw, SPEC_BINS, (double)j->sr / SPEC_N }, l = { j->loud, ln / 2 + 1, (double)j->sr / ln };
    meas_auto(&j->ms, &q, &l, j->hum, auto_clicks, &j->am);
    j->have_am = 1;
}

static void free_side_job(side_job *j)
{
    for (int k = 0; k < 2; k++) free(j->clicks[k].pos);
    free(j->ms.ms);
    free(j->hiss_pw);
    free(j->loud);
    free(j);
}

static void free_measures(review *s)
{
    meas_free(&s->ms);
    s->have_ms = 0;
    free(s->hiss_pw);
    s->hiss_pw = NULL;
    s->hum_lines = 0;
    s->have_am = 0;
    s->side_state = 0;
    s->auto_wait = 0;
    for (int i = 0; i <= CLEAN_CLICK_MAX; i++) {
        free(s->cc[i].pos);
        s->cc[i] = (rv_clicks){ 0 };
    }
    s->clicks = NULL;
    s->nclicks = 0;
    s->clicks_state = 0;
    s->clicks_epoch++;                  /* ones on their way are not wanted */
    SDL_SetAtomicInt(&s->want_clicks, 0);
    free(s->vol_db);
    s->vol_db = NULL;
    s->vol_n = 0;
    s->vol_key = 0;
    free(s->vh);
    s->vh = NULL;
    s->vh_n = s->vh_cap = s->vh_need = 0;
    s->vh_state = 0;
    s->vh_ntodo = s->vh_next = s->vh_out = 0;
    s->vh_seq++;                        /* ones on their way are not wanted */
    SDL_SetAtomicInt(&s->want_vh, 0);
    s->sp_have_orig = s->sp_have_clean = 0;
    s->sp_at = -1;
    s->hold_db = -200;
}

/* The note at frame f, or the nearest one when f is between notes (-1: none). */
static int note_near(const review *s, int64_t f)
{
    int best = -1;
    int64_t bd = INT64_MAX;
    for (int i = 0; i < s->n_notes; i++) {
        const rv_note *n = &s->notes[i];
        int64_t d = f < n->a ? n->a - f : f >= n->b ? f - n->b + 1 : 0;
        if (d < bd) { bd = d; best = i; }
    }
    return best;
}

static void resplit(app *a, review *s);

static void install_split(app *a, review *s, const split_note *v, int64_t n)
{
    stop_play(a, s);
    /* the selection stays where it was in the tape: at the line when the line is in the chosen
     * note (not while a title is typed: then at the start of the note being named), else at its start */
    int64_t at = -1;
    if (s->n_notes && s->sel >= 0 && s->sel < s->n_notes) {
        const rv_note *o = &s->notes[s->sel];
        at = !s->renaming && s->playhead >= o->a && s->playhead < o->b ? s->playhead : o->a;
        if (s->renaming) at = s->rename_a;
    }
    /* titles and keep switches stay with notes that still start where they did; a title being
     * typed stays open, below */
    rv_note *old = s->notes;
    int n_old = s->n_notes;
    s->notes = NULL;
    s->n_notes = s->cap_notes = 0;
    s->notes_gen++;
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
    int i = at >= 0 ? note_near(s, at) : 0;
    if (s->renaming) {
        /* the title box stays open with its text, on the note now there (the selected one); the
         * keys typed on go on into it, and none of them becomes a shortcut */
        if (i >= 0) s->rename_a = s->notes[i].a;
        else rename_commit(a, s);
    }
    select_note(a, s, i >= 0 ? i : 0);
    /* the hand cuts are gone: a question about them has no more to ask (the knob's values,
     * which it held back, now split the side) */
    if (s->confirm == CF_AGAIN) s->confirm = CF_NONE;
    if (s->confirm == CF_RESPLIT) {
        s->confirm = CF_NONE;
        if (memcmp(&s->sp_ask, &s->sp, sizeof s->sp)) {
            s->sp = s->sp_ask;
            resplit(a, s);
        }
    }
}

static void clean_changed(app *a, review *s);

static void side_done(void *ctx, void *d)
{
    app *a = ctx;
    side_job *j = d;
    review *s = a ? self(a) : NULL;
    if (!s || j->gen != s->load_gen || s->state != RV_READY) { free_side_job(j); return; }
    s->side_state = 0;
    /* not found (the app closing, or a failure): asked for again when wanted, as by the click tool */
    for (int k = 0; k < j->ns; k++) clicks_keep(s, j->strength[k], j->crc == TC_OK ? TC_OK : CS_SKIPPED, &j->clicks[k]);
    s->hiss_pw = j->hiss_pw;
    j->hiss_pw = NULL;
    if (s->hiss_pw)
        s->hum_lines = meas_hum_lines(s->hiss_pw, SPEC_BINS, (double)s->sr / SPEC_N, s->hum ? s->hum : 50, s->hum_over);
    s->am = j->am;
    s->have_am = j->have_am;
    int wait = s->auto_wait;
    s->auto_wait = 0;
    if (wait && s->auto_on && s->have_am) {     /* Auto, chosen (or kept) while the side was measured */
        clean_auto(&s->cs, &s->am);
        clean_changed(a, s);
    } else {
        want_preview(a, s, s->sel);             /* held while Auto waited */
    }
    free_side_job(j);
}

/* After the split: the clicks at the starting strength (and at Auto's), the hiss profile and
 * what Auto judges the side by, in the background ("measuring" until then). */
static void measure_side(app *a, review *s, load_job *lj)
{
    side_job *j = calloc(1, sizeof *j);
    if (j && lj->meas_ok && s->ms.nf > 0) {
        j->ms.ms = malloc((size_t)s->ms.nf * sizeof *j->ms.ms);
        if (j->ms.ms) {
            memcpy(j->ms.ms, s->ms.ms, (size_t)s->ms.nf * sizeof *j->ms.ms);
            j->ms.sr = s->ms.sr;
            j->ms.fl = s->ms.fl;
            j->ms.nf = j->ms.cap = s->ms.nf;
            j->ms.n = s->ms.n;
            j->meas_ok = 1;
        }
    }
    if (!j) { s->auto_wait = 0; return; }
    snprintf(j->path, sizeof j->path, "%s", s->orig);
    j->gen = s->load_gen;
    j->sr = s->sr;
    j->hum = s->hum;
    j->n_read = s->n_read;
    j->nq = lj->nq;
    j->nl = lj->nl;
    memcpy(j->qst, lj->qst, sizeof j->qst);
    memcpy(j->lst, lj->lst, sizeof j->lst);
    j->jq = a->jobs;
    j->stopping = &a->stopping;
    int st = s->cs.click_strength;
    if (st >= 0 && st <= CLEAN_CLICK_MAX) j->strength[j->ns++] = st;
    if (st != CLEAN_CLICK_DEF) j->strength[j->ns++] = CLEAN_CLICK_DEF;
    for (int k = 0; k < j->ns; k++) s->cc[j->strength[k]] = (rv_clicks){ NULL, 0, 1, 0 };     /* id 0: this job's */
    clicks_show(s);
    s->side_state = 1;
    if (!jobs_submit(a->jobs, side_run, side_done, j)) {   /* side_done(NULL, j) freed it */
        s->side_state = 0;
        s->auto_wait = 0;
        for (int i = 0; i <= CLEAN_CLICK_MAX; i++) if (s->cc[i].state == 1) s->cc[i].state = 0;
    }
}

static void jr_write(app *a, review *s);
static void jr_restore(app *a, review *s);
static uint64_t jr_edit_key(const review *s);
static uint64_t jr_view_key(app *a, const review *s);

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
    s->n_read = j->n_read;
    s->hum = j->hum;
    s->lv = j->lv;
    s->nlv = j->nlv;
    s->have_lv = s->nlv > 0 && split_measure(s->lv, s->nlv, &s->hiss_db, &s->speech_db) == TC_OK;
    s->fine = j->fine;
    s->nfine = j->nfine;
    j->lv = NULL;
    j->fine = NULL;
    free_measures(s);
    s->ms = j->ms;
    memset(&j->ms, 0, sizeof j->ms);
    s->have_ms = s->ms.nf > 0;
    if (s->have_ms) meas_all(&s->ms, &s->all);
    sg_source_set(&s->sg, s->orig, 0, s->n, s->sr, spectro_top_db(s->have_ms ? s->all.peak_db : MEAS_NONE));
    meas_hist_db(s->lv, s->nlv, HIST_LO, HIST_HI, HIST_BINS, s->hist_lv);
    if (s->have_ms) meas_hist_ms(s->ms.ms, s->ms.nf, HIST_LO, HIST_HI, HIST_BINS, s->hist_ms);
    start_clean(a, s, &s->cs);                  /* Auto, if kept, once the side is measured */
    s->auto_wait = s->auto_on;
    s->state = RV_READY;
    s->sel = 0;
    s->zoom = 1;
    s->view_a = 0;
    measure_side(a, s, j);
    s->hdr = j->hdr;
    s->has_hdr = j->has_hdr;
    s->hdr_end = j->hdr_end;
    s->hdr_tape[0] = 0;
    s->hdr_other = 0;
    if (s->has_hdr && s->hdr.info.tape_id) {
        lib_tape *t;
        size_t nt;
        if (lib_tapes_list(a->lib, &t, &nt) == TC_OK) {
            for (size_t i = 0; i < nt; i++)
                if (t[i].id == (int64_t)s->hdr.info.tape_id) {
                    if (header_names(&s->hdr.info, &t[i])) snprintf(s->hdr_tape, sizeof s->hdr_tape, "%s", t[i].name);
                    else s->hdr_other = 1;
                }
            lib_tapes_free(t, nt);
        }
    }
    if (s->has_hdr) j->nnotes = header_cut(&s->hdr, s->hdr_end, s->sr, j->notes, j->nnotes);
    install_split(a, s, j->notes, j->nnotes);
    free_load_job(j);
    if (s->saved) {                             /* not a new split: the side as it is in the library */
        s->cs = s->was_cs;
        s->sp.trim_ends = s->was_cs.trim_on != 0;
        if (saved_notes(s) != 0) {
            free_notes(s);
            s->state = RV_FAILED;
            snprintf(s->err, sizeof s->err, "the file is shorter than its notes say: %s", s->orig);
            return;
        }
        int at = 0;
        for (size_t i = 0; i < s->n_was; i++)
            if (s->was[i].id == s->want_note) at = (int)i;
        prune_previews(s, 1);
        select_note(a, s, at);
    }
    s->jr_edit = jr_edit_key(s);                /* as read: nothing to keep until something changes */
    s->jr_view = jr_view_key(a, s);
    if (rcv_restore_review(a)) jr_restore(a, s);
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
        if (j->rc == TC_OK && s->has_hdr) j->count = header_cut(&s->hdr, s->hdr_end, s->sr, j->notes, j->count);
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

static void drop_deep(review *s);

static void reset(app *a, review *s)
{
    stop_play(a, s);
    for (int i = 0; i < s->n_prev; i++) sg_forget(a->spec, s->prev[i].sg.key);
    sg_forget(a->spec, s->sg.key);
    memset(&s->sg, 0, sizeof s->sg);
    prune_previews(s, 0);
    free_notes(s);
    free(s->lv);
    free(s->fine);
    s->lv = NULL;
    s->fine = NULL;
    free_measures(s);
    s->nlv = 0;
    s->have_lv = 0;
    s->nfine = 0;
    if (s->has_p) lib_pending_free(&s->p);
    s->has_p = 0;
    lib_notes_free(s->was, s->n_was);
    s->was = NULL;
    s->n_was = 0;
    s->saved = 0;
    s->has_hdr = 0;
    s->hdr_end = 0;
    s->hdr_other = 0;
    s->state = RV_NONE;
    s->confirm = CF_NONE;
    if (s->renaming) s->type_guard = 1;  /* the side went away under the title box: what was typed next is not a shortcut */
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
    s->wave_drag = 0;
    drop_deep(s);
    s->err[0] = 0;
    s->load_gen++;
    s->split_done_gen = ++s->split_gen;
    s->jr_user = 0;
    s->jr_edit = s->jr_view = 0;
    s->jr_at = 0;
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
    s->saved = a->pending_saved;
    size_t L = strlen(s->stem);
    const char *suf = "-original.wav", *ext = strrchr(s->stem, '.');
    if (s->saved && ext && !strchr(ext, '/')) {         /* stored as FLAC, MP3...: named as the WAV was */
        s->stem[ext - s->stem] = 0;
        L = strlen(s->stem);
        if (L > 9 && !strcmp(s->stem + L - 9, "-original")) s->stem[L - 9] = 0;
    } else if (L > strlen(suf) && !strcmp(s->stem + L - strlen(suf), suf)) s->stem[L - strlen(suf)] = 0;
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
    s->have_am = 0;
    s->auto_on = a->set.clean.auto_on;              /* Auto kept: this side is measured for it */
    start_clean(a, s, &s->cs);
    s->cleaned = 0;
    if (s->saved) {
        s->auto_on = 0;                             /* the cleaning it was saved with */
        if (lib_side_notes(a->lib, s->saved, &s->was, &s->n_was) != TC_OK || !s->n_was ||
            lib_side_clean(a->lib, s->saved, &s->was_cs) != TC_OK) {
            s->state = RV_FAILED;
            snprintf(s->err, sizeof s->err, "its notes cannot be read from the library: %s", lib_errmsg(a->lib));
            return;
        }
    }
    load_job *j = calloc(1, sizeof *j);
    if (!j) return;
    snprintf(j->path, sizeof j->path, "%s", s->orig);
    j->gen = s->load_gen;
    j->sp = s->sp;
    j->stopping = &a->stopping;
    j->jq = a->jobs;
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
    lay_show(&a->lay, &a->set.layout[LAY_REVIEW], RS_LOW, item);
}

static void rename_start(app *a, review *s)
{
    if (s->state != RV_READY || !s->n_notes) return;
    show_low(a, RTAB_NOTES);
    char t[512];
    note_title(s, s->sel, t, sizeof t);
    tf_set(&s->title, s->notes[s->sel].title ? t : "");
    s->renaming = 1;
    s->rename_a = s->notes[s->sel].a;
    app_text_input(a, 1);
}

static void rename_commit(app *a, review *s)
{
    if (!s->renaming) return;
    s->renaming = 0;
    app_text_input(a, 0);
    int i = -1;                                 /* the note it was started on: the notes may have changed since */
    for (int k = 0; k < s->n_notes && i < 0; k++)
        if (s->notes[k].a == s->rename_a) i = k;
    if (i < 0) return;
    const char *t = s->title.s;
    while (*t == ' ') t++;
    char *nt = *t ? dupstr(s->title.s) : NULL;
    if (*t && !nt) return;
    if (nt) utf8_cut(nt, TITLE_MAX);           /* fits every buffer a title is copied to */
    rv_note *n = &s->notes[i];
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
    int64_t len = (int64_t)((double)s->n / (s->zoom > 1 ? s->zoom : 1));
    return len < 1 ? 1 : len;
}

/* How far in it zooms (a power of 2): until the view shows MIN_VIEW_S, or a frame a pixel of the
 * waveform (as wide as in the last frame) if that is more. */
static int max_zoom(const review *s)
{
    double cols = s->wave_w > 2 ? s->wave_w - 2 : 1400, least = fmax(MIN_VIEW_S * s->sr, cols);
    int z = 1;
    while (z < (1 << 24) && (double)s->n / (2.0 * z) >= least) z *= 2;
    return z;
}

/* Zoomed in, the overview's box is the view (THUMB_MIN wide at least): its width and its left. */
static float thumb_w(const review *s)
{
    float th = s->bar_w / (float)(s->zoom > 1 ? s->zoom : 1);
    return th < THUMB_MIN ? fminf(THUMB_MIN, s->bar_w) : th;
}

static float thumb_x(const review *s)
{
    int64_t room = s->n - view_len(s);
    return s->bar_x + (s->bar_w - thumb_w(s)) * (float)(room > 0 ? (double)s->view_a / (double)room : 0);
}

static void view_clamp(review *s)
{
    if (s->view_a > s->n - view_len(s)) s->view_a = s->n - view_len(s);
    if (s->view_a < 0) s->view_a = 0;
}

/* Zooms to z (kept between 1 and max_zoom; a hair from a whole number, that number) with frame pin
 * where it is in the view (rel: 0 its left edge, 1 its right). 0: no change. */
static int zoom_pin(review *s, double z, double pin, double rel)
{
    if (s->state != RV_READY || s->n <= 0 || !(z > 0)) return 0;
    double mz = max_zoom(s);
    if (z > mz) z = mz;
    if (z < 1.005) z = 1;                       /* a pinch back out ends at the whole side, not a hair in */
    if (fabs(z - round(z)) < 1e-6 * z) z = round(z);
    if (z == s->zoom) return 0;
    s->zoom = z;
    s->view_a = (int64_t)llround(pin - rel * (double)view_len(s));
    view_clamp(s);
    s->seen_line = line_at(s);                  /* the view moved itself: it does not go after the line */
    return 1;
}

/* Zoom in or out (the keys and buttons); the line keeps its place on the screen (or the middle is
 * kept when the line is out of sight). */
static void set_zoom(review *s, double z)
{
    if (s->state != RV_READY || s->n <= 0) return;
    int64_t len = view_len(s), at = line_at(s);
    int in = at >= s->view_a && at < s->view_a + len;
    double rel = in ? (double)(at - s->view_a) / (double)len : 0.5;
    double pin = in ? (double)at : (double)s->view_a + (double)len / 2;
    zoom_pin(s, z, pin, rel);
}

/* The editor (the overview, the notes' lane, the sound, the ruler) in the last frame holds x, y. */
static int on_editor(const review *s, float x, float y)
{
    const float *r = s->ed_r;
    return s->state == RV_READY && r[2] > 0 && x >= r[0] && x < r[0] + r[2] && y >= r[1] && y < r[1] + r[3];
}

/* A pinch or Ctrl+wheel: zooms k times further in (k < 1: out) around the time under x, which stays
 * under it; the view's peaks are read once it has stopped (ZOOM_SETTLE_MS). */
static void zoom_around(review *s, double k, float x)
{
    if (s->wave_w <= 2 || !(k > 0)) return;
    double rel = (x - s->wave_x - 1) / (s->wave_w - 2);
    rel = rel < 0 ? 0 : rel > 1 ? 1 : rel;
    double pin = (double)s->view_a + rel * (double)view_len(s);
    if (!zoom_pin(s, s->zoom * k, pin, rel)) return;
    s->deep_hold = SDL_GetTicks() + ZOOM_SETTLE_MS;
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
    float th = thumb_w(s), room = s->bar_w - th;
    double f = room > 0 ? (x - s->bar_grab - s->bar_x) / room : 0;
    s->view_a = (int64_t)(f * (double)(s->n - vl));
    view_clamp(s);
}

/* Along the side by notches of an eighth of the view (a touchpad: parts of one), > 0 later. */
static void scroll_view(review *s, double notches)
{
    if (s->zoom <= 1) return;
    s->view_a += (int64_t)llround(notches * (double)view_len(s) / 8);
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
    int owned = owns_player(a);
    if ((owned || s->play_wait) && s->playing >= 0 && s->playing < s->n_notes) {
        const rv_note *n = &s->notes[s->playing];
        double len = owned ? player_len(a->pl) : 0;
        /* just started (the player still loading it, or the cleaned copy still being made): it
         * starts again from the new place, as it would play on from there once loaded */
        int starting = s->play_wait || !owned || player_state(a->pl) == PL_LOADING;
        if (at >= n->a && at < n->b && (starting || len > 0)) {
            s->playhead = at;
            if (starting) start_play(a, s, s->playing, (double)(at - n->a) / (double)(n->b - n->a));
            else player_seek(a->pl, (double)(at - n->a) / (double)(n->b - n->a) * len);
            return;
        }
        int i = note_at(s, at);
        if (follow && (starting || player_state(a->pl) == PL_PLAYING) && i >= 0) {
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
    int rc, written;                    /* how its file went; it was made */
    int same;                           /* a saved side's: the note and its cleaned copy are as they were */
} save_item;

#define SAVE_SKIPPED 1                  /* a note not made: another one failed first (not a TC_E_*) */
#define SAVE_AT_ONCE_S 600              /* seconds of notes cleaned at once at most (their memory) */

typedef struct {
    char src[1100];
    clean_settings cs;
    int clean, n, rc;
    save_item *items;
    SDL_AtomicInt *done;
    /* the original in another format (Format; store.h) */
    store_opts store;
    int conv;                           /* asked for */
    int keep;                           /* MP3, Opus with the full-quality copy kept: the WAV stays the original */
    char conv_rel[800], conv_abs[1100];
    int conv_rc;                        /* TC_OK: in place and checked; STORE_MISMATCH; TC_E_* */
    /* the notes are made side by side (jobs_parallel), as many as their length allows */
    jobs *jq;
    SDL_AtomicInt *stopping, failed;
    SDL_Mutex *mu;
    SDL_Condition *cv;
    int64_t busy, cap;                  /* samples of the notes being cleaned, and how many at most */
} save_job;

static int save_stop(void *ud)
{
    save_job *j = ud;
    return SDL_GetAtomicInt(j->stopping) || SDL_GetAtomicInt(&j->failed);
}

/* Room to clean w samples (always, when nothing else is being cleaned). */
static void save_room(save_job *j, int64_t w, int take)
{
    SDL_LockMutex(j->mu);
    if (take) {
        while (j->busy > 0 && j->busy + w > j->cap) SDL_WaitCondition(j->cv, j->mu);
        j->busy += w;
    } else {
        j->busy -= w;
        SDL_BroadcastCondition(j->cv);
    }
    SDL_UnlockMutex(j->mu);
}

/* Part 0 is the original in another format, when asked for; the rest the notes, in order. */
static void save_part(void *d, int part)
{
    save_job *j = d;
    if (j->conv && part == 0) {
        j->conv_rc = store_original(j->src, j->conv_abs, &j->store);
        SDL_AddAtomicInt(j->done, 1);
        return;
    }
    save_item *it = &j->items[part - j->conv];
    if (it->same) { SDL_AddAtomicInt(j->done, 1); return; }
    if (save_stop(j)) { it->rc = SDL_GetAtomicInt(j->stopping) ? TC_E_IO : SAVE_SKIPPED; return; }
    if (it->prev[0] && SDL_RenamePath(it->prev, it->abs)) {
        it->prev[0] = 0;                /* the preview became the note */
    } else {
        int64_t w = it->b - it->a;
        save_room(j, w, 1);
        float *x, *y = NULL;
        int64_t n, ny;
        int sr;
        it->rc = save_stop(j) ? SAVE_SKIPPED : wav_read_range(j->src, it->a, it->b, &x, &n, &sr);
        if (it->rc == TC_OK) {
            it->rc = clean_apply(x, n, sr, &j->cs, &y, &ny);
            free(x);
        }
        if (it->rc == TC_OK) it->rc = wav_write(it->abs, y, ny, sr);
        free(y);
        save_room(j, w, 0);
        if (it->rc != TC_OK) {
            if (it->rc != SAVE_SKIPPED) {
                SDL_RemovePath(it->abs);
                SDL_SetAtomicInt(&j->failed, 1);
            }
            return;
        }
    }
    it->written = 1;
    rcv_crash_point("save-part");       /* tests: killed while the notes are being made */
    SDL_AddAtomicInt(j->done, 1);
}

static void save_run(void *d)
{
    save_job *j = d;
    j->mu = SDL_CreateMutex();
    j->cv = SDL_CreateCondition();
    if (!j->mu || !j->cv) j->rc = TC_E_NOMEM;
    if (j->rc == TC_OK) jobs_parallel(j->jq, (j->clean ? j->n : 0) + j->conv, save_part, j);
    /* the notes and the new original are in the side's folder: their names on the disk before the
     * library names them (each file was synced as it was closed) */
    if (j->n && j->clean) tc_fsync_parent(j->items[0].abs);
    else if (j->conv) tc_fsync_parent(j->conv_abs);
    /* the first note that could not be made says why */
    for (int i = 0; j->clean && j->rc == TC_OK && i < j->n; i++)
        if (j->items[i].rc != TC_OK && j->items[i].rc != SAVE_SKIPPED) j->rc = j->items[i].rc;
    SDL_DestroyCondition(j->cv);
    SDL_DestroyMutex(j->mu);
    j->cv = NULL;
    j->mu = NULL;
}

static void remove_written(save_job *j)
{
    for (int i = 0; i < j->n; i++)
        if (j->items[i].written) SDL_RemovePath(j->items[i].abs);
    if (j->conv && j->conv_rc == TC_OK) SDL_RemovePath(j->conv_abs);     /* the WAV stays, alone */
}

/* Saving by itself ends with this side still waiting in Review, and says why. */
static void autosave_hold(app *a, review *s, const char *why)
{
    if (!s->autosave) return;
    s->autosave = 0;
    app_notice(a, K_ORANGE, 30000, "%s" DOT "side %c was not saved by itself: %s", s->tape_name, s->p.side, why);
    app_notify(a, 1, "%s" DOT "side %c waits in Review: %s.", s->tape_name, s->p.side, why);
}

/* A side of the library saved again: its rows changed in place, then the files no note names go. */
static void saved_done(app *a, review *s, save_job *j)
{
    int n = j->n;
    lib_note_new *nn = calloc((size_t)n, sizeof *nn);
    lib_resaved *res = calloc((size_t)n, sizeof *res);
    lib_paths gone = { NULL, 0 };
    int rc = nn && res ? TC_OK : TC_E_NOMEM;
    for (int i = 0; rc == TC_OK && i < n; i++) {
        nn[i].title = j->items[i].title;
        nn[i].start_frame = j->items[i].a;
        nn[i].end_frame = j->items[i].b;
        nn[i].cleaned_path = j->clean ? j->items[i].rel : NULL;
        /* renamed in the Library meanwhile, and not here: that title */
        for (size_t k = 0; k < s->n_was; k++) {
            const lib_note *w = &s->was[k];
            lib_note now;
            if (w->start_frame >= nn[i].end_frame || w->end_frame <= nn[i].start_frame || strcmp(w->title, j->items[i].title))
                continue;
            if (lib_note_get(a->lib, w->id, &now) != TC_OK) continue;
            snprintf(j->items[i].title, sizeof j->items[i].title, "%s", now.title);
            lib_note_clear(&now);
            break;
        }
    }
    clean_settings cs = s->cs;
    cs.trim_on = s->sp.trim_ends;
    rcv_crash_point("save-files");
    if (rc == TC_OK) rc = lib_side_resave(a->lib, s->saved, &cs, nn, (size_t)n, res, &gone);
    if (rc != TC_OK) {
        remove_written(j);
        unmark_moving(s);
        say(a, s, K_RED, 15000, "could not save: %s (nothing was changed)", rc == TC_E_DB ? lib_errmsg(a->lib) : tc_strerror(rc));
        free(nn);
        free(res);
        return;
    }
    rcv_crash_point("save-commit");
    int64_t tape = s->p.tape_id, show = res[0].id;
    for (int i = 0, m = 0; i < s->n_notes; i++) {
        if (i == s->sel && m < n) show = res[m].id;
        m += s->notes[i].keep != 0;
    }
    /* what was playing, waiting for its text or measured is of the notes as they were */
    int queued = 0;
    for (size_t k = 0; k < s->n_was; k++) {
        int64_t id = s->was[k].id;
        int at = -1;
        for (int i = 0; i < n; i++)
            if (res[i].id == id) at = i;
        if (at >= 0 && !res[at].changed) continue;
        int asked = tr_note_state(a->tr, id, NULL) != TR_NONE;
        if (asked) app_transcribe_cancel(a, id);
        app_note_forgotten(a, id);
        if (at >= 0 && asked) queued += app_transcribe(a, id) == 0;
    }
    for (int i = 0; i < n; i++) {
        if (res[i].fresh && a->set.tr_after_save) queued += app_transcribe(a, res[i].id) == 0;
        if (res[i].changed) app_measure(a, res[i].id);
    }
    char side = s->p.side, name[256];
    snprintf(name, sizeof name, "%s", s->tape_name);
    reset(a, s);
    for (size_t k = 0; k < gone.n; k++) {
        char abs[1400];
        app_path(a, gone.v[k], abs, sizeof abs);
        app_remove_later(a, abs);
    }
    lib_paths_free(&gone);
    app_pending_reload(a);
    s->pending_gen = a->pending_gen;
    app_library_changed(a);
    app_set_tab(a, TAB_LIBRARY);
    library_show(a, tape, show);
    app_notice(a, K_TEXT, 6000, "%s" DOT "side %c is saved again" DOT "%d note%s%s", name, side, n, n == 1 ? "" : "s",
               queued ? DOT "speech to text is running" : "");
    free(nn);
    free(res);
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
        autosave_hold(a, s, "it could not be saved");
        free(j->items);
        free(j);
        return;
    }
    if (s->saved) {
        saved_done(a, s, j);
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
    rcv_crash_point("save-files");      /* tests: killed with the files made, the library not told */
    /* one commit, on the disk before it returns: the side, its notes, the pending side gone (and its
     * Review work). Only then can the WAV go when another format took its place */
    if (rc == TC_OK) rc = lib_side_add_pending(a->lib, &side, nn, (size_t)j->n, NULL, ids);
    if (rc != TC_OK) {
        remove_written(j);
        unmark_moving(s);
        say(a, s, K_RED, 15000, "could not save: %s (nothing was saved)", lib_errmsg(a->lib));
        autosave_hold(a, s, "it could not be saved");
    } else {
        rcv_crash_point("save-commit"); /* tests: killed between the commit and removing the WAV */
        if (conv && !j->keep) SDL_RemovePath(s->orig);     /* the library has the new file now */
        int64_t tape = s->p.tape_id, first = ids[0];
        int count = j->n, queued = 0;
        if (a->set.tr_after_save && app_has_model(a))
            for (int i = 0; i < count; i++) queued += app_transcribe(a, ids[i]) == 0;
        for (int i = 0; i < count; i++) app_measure(a, ids[i]);     /* their levels, kept with them */
        if (s->autosave) {
            s->as_notes += count;
            s->as_sides++;
            s->as_tape = tape;
            snprintf(s->as_what, sizeof s->as_what, "%s" DOT "side %c", s->tape_name, s->p.side);
        }
        reset(a, s);                        /* the remaining previews go too */
        app_pending_reload(a);
        s->pending_gen = a->pending_gen;
        app_library_changed(a);
        if (!s->autosave || a->cur == TAB_REVIEW) {     /* saved by itself: the view stays, but for Review, now empty */
            app_set_tab(a, TAB_LIBRARY);
            library_show(a, tape, first);
        }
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
    if (s->saved && a->set.ask_delete && saved_lost(s) && !(s->confirm == CF_LOSE && SDL_GetTicks() < s->confirm_until)) {
        s->confirm = CF_LOSE;
        s->confirm_until = SDL_GetTicks() + 5000;
        app_wake_in(a, 5001);
        return;
    }
    if (s->confirm == CF_LOSE) s->confirm = CF_NONE;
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
    j->conv = codec && codec->encode && !s->saved;      /* a saved side's original stays as it is stored */
    j->store = (store_opts){ codec ? codec->format : AF_WAV, codec ? a->set.save_value[codec->format] : 0,
                             save_stop, j };     /* stops too when a note cannot be made */
    j->jq = a->jobs;
    j->stopping = &a->stopping;
    j->cap = (int64_t)(s->sr > 0 ? s->sr : 48000) * SAVE_AT_ONCE_S;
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
        for (size_t v = 0; s->saved && v < s->n_was; v++)      /* it has none in the library: it stays so */
            if (!s->was[v].title[0] && !(s->notes[i].title && s->notes[i].title[0]) &&
                s->was[v].start_frame < it->b && s->was[v].end_frame > it->a) it->title[0] = 0;
        snprintf(it->rel, sizeof it->rel, "%s-note-%02d.wav", s->stem, m);
        app_path(a, it->rel, it->abs, sizeof it->abs);
        if (s->saved) {
            const lib_note *w = saved_same(s, &s->notes[i]);
            if (w && w->cleaned_path && cs_same(&s->cs, &s->was_cs)) {
                snprintf(it->rel, sizeof it->rel, "%s", w->cleaned_path);
                app_path(a, it->rel, it->abs, sizeof it->abs);
                it->same = SDL_GetPathInfo(it->abs, NULL);
            }
            /* never over a file the library plays from: the notes had theirs already */
            for (int v = 2; !it->same && SDL_GetPathInfo(it->abs, NULL); v++) {
                snprintf(it->rel, sizeof it->rel, "%s-note-%02d-%d.wav", s->stem, m, v);
                app_path(a, it->rel, it->abs, sizeof it->abs);
            }
            if (it->same) continue;
        }
        rv_prev *p = find_preview(s, it->a, it->b);
        if (j->clean && p && p->state == 2) {
            snprintf(it->prev, sizeof it->prev, "%s", p->path);
            p->moving = 1;
        }
    }
    /* every file the Save makes, and the WAV it may replace, is loose until the commit names it (or
     * not): cut off before, the next start removes whatever no row names (lib_sweep) */
    {
        const char **lp = calloc((size_t)k + 3, sizeof *lp);
        char conv_part[820];
        size_t nl = 0;
        for (int i = 0; lp && j->clean && i < k; i++)
            if (!items[i].same) lp[nl++] = items[i].rel;
        if (lp && j->conv) {
            snprintf(conv_part, sizeof conv_part, "%s.part", j->conv_rel);
            lp[nl++] = j->conv_rel;
            lp[nl++] = conv_part;
            if (!j->keep) lp[nl++] = s->p.path;
        }
        if (lp) lib_loose_add(a->lib, lp, nl);
        free(lp);
    }
    jr_write(a, s);                     /* the titles as Save takes them (rename_commit), should it be cut off */
    SDL_SetAtomicInt(&s->save_done, 0);
    s->save_total = k + j->conv;
    s->saving = 1;
    if (ui_menu_is_open(&a->ui, MENU_SAVE)) ui_menu_close(&a->ui);   /* Save options wait for the save */
    jobs_submit_lane(a->jobs, JOB_LANE_LIBRARY, save_run, save_done, j);
}

void review_autosave(app *a)
{
    review *s = self(a);
    if (!s || !a->has_pending || a->pending_saved || s->saving) return;
    s->autosave = 1;
    s->as_notes = s->as_sides = 0;
    app_wake_in(a, 50);
}

int review_autosaving(app *a)
{
    review *s = self(a);
    return s && s->autosave;
}

int review_open_saved(app *a, int64_t note_id)
{
    review *s = self(a);
    lib_note n;
    float fr;
    const char *name;
    if (!s) return -1;
    if (app_recording(a)) {
        app_notice(a, K_ORANGE, 5000, "recording: stop it first (S)");
        return -1;
    }
    record_dock_view dv;
    record_dock_view_get(a, &dv);
    if (dv.running) {
        app_notice(a, K_ORANGE, 6000, "a copy is running: its side goes to Review next");
        return -1;
    }
    if (lib_note_get(a->lib, note_id, &n) != TC_OK) return -1;
    int64_t side = n.side_id;
    char file[1100];
    app_path(a, n.original_path, file, sizeof file);
    lib_note_clear(&n);
    s->want_note = note_id;
    if (a->pending_saved == side) {                     /* it is open: there */
        app_set_tab(a, TAB_REVIEW);
        for (size_t i = 0; s->state == RV_READY && !saved_changed(s) && i < s->n_was; i++)
            if (s->was[i].id == note_id) select_note(a, s, (int)i);
        return 0;
    }
    if (a->has_pending || record_import_progress(a, &fr, &name)) {
        app_notice(a, K_ORANGE, 6000, "%s", a->has_pending ? app_pending_says(a) : "a file is being imported: wait for it first");
        return -1;
    }
    if (!SDL_GetPathInfo(file, NULL)) {
        app_notice(a, K_ORANGE, 8000, "the original of this side is missing: %s", file);
        return -1;
    }
    int rc = lib_side_reopen(a->lib, side);
    if (rc != TC_OK) {
        app_notice(a, K_ORANGE, 8000, "cannot open it in Review: %s", rc == TC_E_FORMAT ? "notes of this side overlap"
                                                                     : rc == TC_E_DB ? lib_errmsg(a->lib) : tc_strerror(rc));
        return -1;
    }
    app_pending_reload(a);
    app_library_changed(a);
    app_set_tab(a, TAB_REVIEW);
    return 0;
}

static int header_file_offered(const review *s);

void review_autosave_tick(app *a)
{
    review *s = self(a);
    if (!s || !s->autosave) return;
    app_wake_in(a, 100);
    if (s->saving) return;
    if (!a->has_pending) {                              /* all of it is in the library */
        s->autosave = 0;
        if (!s->as_sides) return;                       /* discarded meanwhile */
        char next[96], what[320];
        record_next_side(a, s->as_tape, next, sizeof next);
        if (s->as_sides > 1) snprintf(what, sizeof what, "Sides A and B are saved");
        else snprintf(what, sizeof what, "%s is saved", s->as_what);
        app_notice(a, K_GREEN, 15000, "%s" DOT "%d note%s" DOT "next: %s", what, s->as_notes, s->as_notes == 1 ? "" : "s", next);
        app_notify(a, 0, "%s: %d note%s. Next: %s.", what, s->as_notes, s->as_notes == 1 ? "" : "s", next);
        return;
    }
    if (a->cur == TAB_REVIEW) {                         /* someone looks at it: theirs to save */
        s->autosave = 0;
        app_notice(a, K_TEXT, 10000, "Review is open: the side is not saved by itself, press Save");
        return;
    }
    if (s->pending_gen != a->pending_gen || s->state == RV_NONE) load_pending(a, s);
    if (s->state == RV_FAILED || s->state == RV_NONE) {
        autosave_hold(a, s, "it could not be read");
        return;
    }
    if (s->state != RV_READY || s->auto_wait || s->split_done_gen != s->split_gen) return;     /* being read, or measured for Auto */
    if (header_file_offered(s)) autosave_hold(a, s, "its header names another tape or side");
    else if (!kept(s, NULL)) autosave_hold(a, s, "no note was found in it");
    else {
        save(a, s);
        if (!s->saving) autosave_hold(a, s, "it could not be saved");
    }
}

/* Close: a side of the library stays as it is there. */
static void close_saved(app *a, review *s)
{
    int64_t tape = s->p.tape_id, show = s->n_was ? s->was[0].id : 0;
    if (s->sel >= 0 && s->sel < s->n_notes)
        for (size_t i = 0; i < s->n_was; i++)
            if (s->notes[s->sel].a < s->was[i].end_frame && s->notes[s->sel].b > s->was[i].start_frame) show = s->was[i].id;
    reset(a, s);
    if (lib_pending_clear(a->lib) != TC_OK) {
        say(a, s, K_RED, 8000, "cannot update the library: %s", lib_errmsg(a->lib));
        return;
    }
    app_pending_reload(a);
    s->pending_gen = a->pending_gen;
    app_library_changed(a);
    app_set_tab(a, TAB_LIBRARY);
    library_show(a, tape, show);
    app_notice(a, K_TEXT, 6000, "closed: the side is as it was");
}

static void discard(app *a, review *s)
{
    if (s->saving) return;
    if (a->pending_saved) {
        close_saved(a, s);
        return;
    }
    char path[1100];
    snprintf(path, sizeof path, "%s", s->orig);
    reset(a, s);
    if (lib_pending_clear(a->lib) != TC_OK) {
        say(a, s, K_RED, 8000, "cannot update the library: %s", lib_errmsg(a->lib));
        return;
    }
    app_remove_later(a, path);          /* and the tape folder, if now empty; a job still reading it: soon after */
    app_pending_reload(a);
    s->pending_gen = a->pending_gen;
    if (a->has_pending) {                               /* the side recorded after it (auto reverse) is next */
        load_pending(a, s);
        app_notice(a, K_TEXT, 6000, "the recording was deleted" DOT "side %c waits next", a->pending.side);
        return;
    }
    app_notice(a, K_TEXT, 6000, "the recording was deleted");
}

/* ---- drawing ---- */

/* ---- drawing: the workstation layout (docs/design/rx) ----
 * Wide: the editor (the tool row, an overview of the whole side, the notes' lane, the sound,
 * a ruler) over Notes | Split | Spectrum on the left; Clean, a rack of the eight tools, over
 * Meters on the right; the Save bar under all. Narrow (or short): the editor over the tabs
 * Notes · Split · Clean · Spectrum (Clean in two columns), a line of output meters, the bar.
 * Every graph is drawn from what was measured on the side (measure.h) or from the tools' own
 * maths (dsp.h); what is not known yet shows a dash. */

#define KEY_W 28                        /* the tool row's keys */
#define KEY_H 24
#define TOOLS_H 34
#define OV_H 20                         /* the overview of the whole side */
#define LANE_H 20                       /* the notes' lane */
#define RULER_H 18
#define AX_L 34                         /* the dB scale left of the sound */
#define AX_R 14
#define AX_HZ 30                        /* the Hz scale right of the spectrogram */
#define BOX_MIN 40                      /* the sound keeps at least this */
#define RACK_W 392                      /* Clean, on the right */
#define METERS_H 172
#define BAR_H 42                        /* the Save bar; narrow it has two lines */
#define BAR2_H 50
#define OUT_H 30                        /* narrow: the output meters in a line */
#define NARROW_W 1000                   /* narrower (or lower) than this: the tabs */
#define NARROW_H 760
#define MOD_H 63                        /* a tool of the rack, and the least it can be */
#define MOD_MIN 46
#define RACK_PRESETS 34
#define RACK_SPEED 36
#define RACK_HISS 66
#define NOTES_MIN 380
#define SPLIT_W 330
#define LOW_MIN 362                     /* the lower row, wide: what Split holds under its strip */
#define SPLIT_MIN 300
#define SPEC_W 380
#define SPEC_MIN 300
#define TILE_H 38
#define ROW_H 24                        /* a row of the notes table */
#define IKEY KEY_W

enum { G_HISS, G_HUM, G_CLICKS, G_GATE, G_LOWCUT, G_HIGHCUT, G_CLARITY, G_VOLUME };

/* colours: roles of the style, mixed where the mockup has a shade between them */
static uint32_t c_line(const ui *u) { return u->t->strip_edge ? u->t->strip_edge : UK(u, K_EDGE); }
static uint32_t c_tools(const ui *u) { return ui_mix(UK(u, K_PANEL), 0xFFFFFF, 0.02f); }
static uint32_t c_lit(const ui *u) { return ui_mix(UK(u, K_ACCENT), 0xFFFFFF, 0.18f); }     /* the chosen note, a tool that is on */
static uint32_t c_cyan(const ui *u) { return UK(u, K_CURSOR); }
static uint32_t c_tick(const ui *u) { return ui_mix(UK(u, K_FAINT), UK(u, K_PANEL), 0.35f); }
static uint32_t c_block(const ui *u) { return ui_mix(UK(u, K_PANEL), UK(u, K_WELL), 0.25f); }   /* a block set off in a panel */

/* A tooltip with the colours named as the style draws them: %L the line (K_CURSOR), %A the
 * accent (the cleaned sound, the pause threshold). Made once per tip and style, and kept, as
 * ui_tip keeps the pointer. */
static const char *tip_c(const ui *u, const char *tip)
{
    static const char *const line[STYLE_COUNT] = { [STYLE_STUDIO] = "blue", [STYLE_LIGHT] = "blue", [STYLE_DECK] = "blue",
                                                   [STYLE_CLASSIC] = "yellow", [STYLE_L400] = "orange" };
    static const char *const accent[STYLE_COUNT] = { [STYLE_STUDIO] = "amber", [STYLE_LIGHT] = "orange", [STYLE_DECK] = "orange",
                                                     [STYLE_CLASSIC] = "cyan", [STYLE_L400] = "blue" };
    enum { SLOTS = 32 };
    static struct { const char *src; int style; char out[480]; } made[SLOTS];
    static int next;
    int st = u->t->id >= 0 && u->t->id < STYLE_COUNT ? u->t->id : 0;
    for (int i = 0; i < SLOTS; i++)
        if (made[i].src == tip && made[i].style == st) return made[i].out;
    char *o = made[next].out;
    size_t n = 0, cap = sizeof made[next].out;
    for (const char *p = tip; *p && n + 1 < cap; p++) {
        const char *w = p[0] == '%' && p[1] == 'L' ? line[st] : p[0] == '%' && p[1] == 'A' ? accent[st] : NULL;
        if (!w) { o[n++] = *p; continue; }
        for (; *w && n + 1 < cap; w++) o[n++] = *w;
        p++;
    }
    o[n] = 0;
    made[next].src = tip;
    made[next].style = st;
    next = (next + 1) % SLOTS;
    return o;
}

static ui_font f_mono(float px) { return ui_f(T_MONO, px); }
static ui_font f_cap(void) { return (ui_font){ T_SEMI, 0, 11, 0.02f }; }
static ui_font f_hint(void) { return ui_f(T_SANS, 11.5f); }
static ui_font f_ax(void) { return ui_f(T_MONO, 9.5f); }
static ui_font f_tile(void) { return (ui_font){ T_SEMI, 1, 10.5f, 0.06f }; }

/* "01:21.4" */
static void fmt_t(char *out, size_t cap, double s)
{
    if (s < 0) s = 0;
    int t = (int)(s * 10 + 0.5);
    snprintf(out, cap, "%02d:%02d.%d", t / 600, t / 10 % 60, t % 10);
}

/* A level with the real minus sign ("−23.6"), a dash when it is not known. */
static void fmt_db(char *out, size_t cap, double v, int decimals)
{
    if (!(v > -199)) { snprintf(out, cap, DASH); return; }
    double r = decimals ? round(v * 10) / 10 : round(v);
    if (r == 0) r = 0;
    snprintf(out, cap, "%s%.*f", r < 0 ? MINUS : "", decimals, fabs(r));
}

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

/* ---- deep zoom: the view's peaks read from the side ----
 *
 * Zoomed in past what the FINE columns show, the view's least and greatest sample in each of
 * DEEP_PER_VIEW steps of its length are read from the side on the pool's threads: the view and
 * half a view either side, once when the view leaves what was read (or the zoom changes), and
 * the kept peaks drawn until they come. */

#define DEEP_SKIPPED 1                  /* a newer read was asked for (not a TC_E_*) */

typedef struct {
    char path[1100];
    int64_t a0, q;                      /* from frame a0, nb steps of q frames */
    int nb, seq, gen, rc;
    float *mn, *mx;
    SDL_AtomicInt *want, *stopping;
} deep_job;

static void deep_run(void *d)
{
    deep_job *j = d;
    wav_reader *r = NULL;
    wav_info info;
    float *buf = malloc((size_t)LOAD_PIECE * sizeof *buf);
    j->mn = malloc((size_t)j->nb * sizeof *j->mn);
    j->mx = malloc((size_t)j->nb * sizeof *j->mx);
    if (!buf || !j->mn || !j->mx) { j->rc = TC_E_NOMEM; free(buf); return; }
    for (int k = 0; k < j->nb; k++) { j->mn[k] = 2; j->mx[k] = -2; }
    j->rc = wav_reader_open(j->path, &r, &info);
    if (j->rc == TC_OK) j->rc = wav_reader_seek(r, j->a0);
    int64_t at = j->a0, end = j->a0 + (int64_t)j->nb * j->q;
    while (j->rc == TC_OK && at < end) {
        if (SDL_GetAtomicInt(j->want) != j->seq || SDL_GetAtomicInt(j->stopping)) { j->rc = DEEP_SKIPPED; break; }
        int64_t got = wav_reader_read(r, buf, end - at < LOAD_PIECE ? end - at : LOAD_PIECE);
        if (got < 0) { j->rc = (int)got; break; }
        if (got == 0) break;                    /* the file is shorter than it says: the rest is silence */
        for (int64_t i = 0; i < got;) {
            int64_t k = (at + i - j->a0) / j->q, stop = j->a0 + (k + 1) * j->q - at;
            if (stop > got) stop = got;
            float lo = j->mn[k], hi = j->mx[k];
            for (; i < stop; i++) {
                float v = buf[i];
                lo = v < lo ? v : lo;
                hi = v > hi ? v : hi;
            }
            j->mn[k] = lo;
            j->mx[k] = hi;
        }
        at += got;
    }
    for (int k = 0; k < j->nb; k++)
        if (j->mn[k] > j->mx[k]) j->mn[k] = j->mx[k] = 0;
    if (r) wav_reader_close(r);
    free(buf);
}

static void deep_done(void *ctx, void *d)
{
    app *a = ctx;
    deep_job *j = d;
    review *s = a ? self(a) : NULL;
    if (s && j->seq == s->deep_seq) s->deep_out = 0;
    if (s && j->gen == s->load_gen && s->state == RV_READY) {
        if (j->rc == TC_OK) {
            free(s->deep_mn);
            free(s->deep_mx);
            s->deep_mn = j->mn;
            s->deep_mx = j->mx;
            s->deep_a0 = j->a0;
            s->deep_q = j->q;
            s->deep_nb = j->nb;
            s->deep_gen = j->gen;
            j->mn = j->mx = NULL;
        } else if (j->rc != DEEP_SKIPPED) {
            s->deep_fail = j->gen;              /* not asked again for this side: the kept peaks it is */
        }
    }
    free(j->mn);
    free(j->mx);
    free(j);
}

static void drop_deep(review *s)
{
    free(s->deep_mn);
    free(s->deep_mx);
    s->deep_mn = s->deep_mx = NULL;
    s->deep_nb = 0;
    s->deep_out = 0;
    SDL_SetAtomicInt(&s->want_deep, ++s->deep_seq);     /* a read under way stops */
}

/* The frames [lo, hi) are read in steps of q. */
static int deep_has(const review *s, int64_t q, int64_t lo, int64_t hi)
{
    return s->deep_nb > 0 && s->deep_gen == s->load_gen && s->deep_q == q && s->deep_a0 <= lo &&
           s->deep_a0 + (int64_t)s->deep_nb * s->deep_q >= hi;
}

/* What was read serves a view whose own steps would be q: it covers [lo, hi), in steps no more than
 * twice as long as q (a pinch zoomed in a little: the same read), and at single frames where q is
 * one (the samples are drawn as a line there). */
static int deep_fits(const review *s, int64_t q, int64_t lo, int64_t hi)
{
    if (s->deep_nb <= 0 || s->deep_gen != s->load_gen || s->deep_a0 > lo || s->deep_a0 + (int64_t)s->deep_nb * s->deep_q < hi)
        return 0;
    return q <= 1 ? s->deep_q == 1 : s->deep_q <= 2 * q;
}

/* The view [va, va + vl) drawn in cols columns: reads its peaks when the kept ones are too coarse
 * for it and what was read does not cover it (with a quarter of a view to spare). */
static void want_deep(app *a, review *s, int64_t va, int64_t vl, int cols)
{
    if (s->state != RV_READY || !s->fine || s->nfine <= 0 || cols <= 0 || vl <= 0 || s->deep_fail == s->load_gen) return;
    if ((double)s->n / s->nfine <= (double)vl / cols) return;      /* the kept peaks are fine enough */
    int64_t q = vl / DEEP_PER_VIEW, m = vl / 4;
    if (q < 1) q = 1;
    int64_t lo = va - m < 0 ? 0 : va - m, hi = va + vl + m > s->n ? s->n : va + vl + m;
    if (deep_fits(s, q, lo, hi)) return;
    if (s->deep_out && (q <= 1 ? s->out_q == 1 : s->out_q <= 2 * q) && s->out_a0 <= lo &&
        s->out_a0 + (int64_t)s->out_nb * s->out_q >= hi)
        return;
    Uint64 now = SDL_GetTicks();
    if (now < s->deep_hold) {                   /* a pinch going on: once it stops (the kept peaks meanwhile) */
        app_wake_in(a, (Uint32)(s->deep_hold - now + 1));
        return;
    }
    int64_t a0 = va - vl / 2 < 0 ? 0 : va - vl / 2, b0 = va + vl + vl / 2 > s->n ? s->n : va + vl + vl / 2;
    a0 = a0 / q * q;
    deep_job *j = calloc(1, sizeof *j);
    if (!j) return;
    snprintf(j->path, sizeof j->path, "%s", s->orig);
    j->a0 = a0;
    j->q = q;
    j->nb = (int)((b0 - a0 + q - 1) / q);
    j->gen = s->load_gen;
    j->seq = ++s->deep_seq;
    j->want = &s->want_deep;
    j->stopping = &a->stopping;
    SDL_SetAtomicInt(&s->want_deep, j->seq);            /* an older read stops */
    s->deep_out = 1;
    s->out_a0 = j->a0;
    s->out_q = j->q;
    s->out_nb = j->nb;
    if (!jobs_submit_lane(a->jobs, JOB_URGENT, deep_run, deep_done, j)) s->deep_out = 0;   /* deep_done(NULL, j) freed it */
}

/* The least and greatest sample of frames [f0, f1) from what was read, when it covers them and
 * is finer than the kept peaks; 0: it does not. */
static int deep_peak(const review *s, int64_t f0, int64_t f1, float *lo, float *hi)
{
    if (!s->deep_nb || s->deep_gen != s->load_gen || !s->nfine || (double)s->deep_q * s->nfine >= (double)s->n) return 0;
    int64_t k0 = (f0 - s->deep_a0) / s->deep_q, k1 = (f1 - s->deep_a0 + s->deep_q - 1) / s->deep_q;
    if (f0 < s->deep_a0 || k1 > s->deep_nb) return 0;
    if (k1 <= k0) k1 = k0 + 1;
    float l = s->deep_mn[k0], h = s->deep_mx[k0];
    for (int64_t k = k0 + 1; k < k1; k++) {
        l = s->deep_mn[k] < l ? s->deep_mn[k] : l;
        h = s->deep_mx[k] > h ? s->deep_mx[k] : h;
    }
    *lo = l;
    *hi = h;
    return 1;
}

/* The colour of the sound at frame f: the chosen note, a kept one, one left out, between notes. */
static uint32_t sound_rgb(const ui *u, const review *s, int64_t f)
{
    int ni = note_at(s, f);
    return ni < 0 ? UK(u, K_FAINT) : ni == s->sel ? c_lit(u) : s->notes[ni].keep ? UK(u, K_WAVE) : UK(u, K_CLIPHEAD);
}

/* The cuts: one between each note and the next; it is drawn where the next note starts. */
static int is_cut(const review *s, int i) { return i + 1 < s->n_notes; }
static int64_t cut_at(const review *s, int i) { return s->notes[i + 1].a; }

/* The panel's title strip as the mockup has it: the title, a few words after it, and returns
 * the content top; *after: where the words end. */
static float panel_head(ui *u, float x, float y, float w, float h, const char *title, const char *meta, float *after)
{
    float top = ui_panel(u, x, y, w, h, title, NULL);
    const ui_theme *t = u->t;
    ui_font tf = { (uint8_t)(t->strip_semi ? T_SEMI : T_SANS), 1, t->strip_px, t->strip_ls };
    float ax = x + 10 + ui_str_w(u, tf, title) + 8;
    if (meta && *meta) ax += ui_str(u, f_hint(), ax, y + UI_STRIP / 2.0f + 0.5f, meta, UK(u, K_DIM));
    if (after) *after = ax;
    return top;
}

/* A tile: a small label over a value in mono, with its unit after it (unit NULL: none). */
static void tile(ui *u, float x, float y, float w, float h, const char *label, const char *value, const char *unit)
{
    ui_box(u, x, y, w, h, 2, UK(u, K_WELL), UK(u, K_EDGE));
    ui_clip(u, x + 1, y + 1, w - 2, h - 2);
    ui_str(u, f_tile(), x + 7, y + 10, label, UK(u, K_FAINT));
    float vw = ui_str(u, f_mono(13), x + 7, y + h - 12, value, UK(u, K_TEXT));
    if (unit && *unit && strcmp(value, DASH)) ui_str(u, ui_f(T_SANS, 10.5f), x + 7 + vw + 2, y + h - 11.5f, unit, UK(u, K_DIM));
    ui_unclip(u);
}

/* One key of the tool row at *bx, which moves on past it; dim: drawn faint, no hit box. */
static void ed_key(ui *u, float *bx, float by, int icon, int kind, int dim, int id, int arg, const char *tip)
{
    ui_key_face(u, *bx, by, KEY_W, KEY_H, kind, !dim && ui_hover(u, *bx, by, KEY_W, KEY_H));
    uint32_t c = dim ? UK(u, K_FAINT) : kind == KEY_PLAIN ? UK(u, K_TEXT) : kind == KEY_ON && u->t->sg_lit ? c_lit(u)
                                                                         : UK(u, K_ONACCENT);
    ui_icon(u, icon, *bx + KEY_W / 2.0f, by + KEY_H / 2.0f, c);
    if (!dim) {
        ui_hit(u, *bx, by, KEY_W, KEY_H, id, arg);
        ui_tip(u, tip);
    }
    *bx += KEY_W + 2;
}

/* The gap between two groups of keys, with a rule in it. */
static void ed_sep(ui *u, float *bx, float cy)
{
    *bx += 6;
    ui_rect(u, *bx, cy - 9, 1, 18, c_line(u));
    *bx += 8;
}

/* A small knob with its name over its value to the right (SPEED, VOLUME): its width. */
static float kl_w(ui *u, const char *name, const char *widest)
{
    return 26 + 6 + fmaxf(ui_str_w(u, (ui_font){ T_SEMI, 1, 10.5f, 0.07f }, name), ui_str_w(u, f_mono(11.5f), widest));
}

static void kl_draw(ui *u, float x, float cy, float v, int steps, int id, int arg, const char *name, const char *value,
                    const char *tip)
{
    ui_knob_sized(u, x, cy - 13, 26, v, steps, id, arg);
    ui_tip(u, tip);
    ui_str(u, (ui_font){ T_SEMI, 1, 10.5f, 0.07f }, x + 32, cy - 6, name, UK(u, K_DIM));
    ui_str(u, f_mono(11.5f), x + 32, cy + 6, value, UK(u, K_TEXT));
}

/* The chosen note as the tool row reads it: "note 2 01:21.4 – 02:49.0 · 01:27.6". */
static float readout_draw(ui *u, const review *s, float x, float cy, int draw)
{
    if (!s->n_notes) return 0;
    const rv_note *n = &s->notes[s->sel];
    char a0[16], a1[16], l[16], lead[24], mid[48];
    fmt_t(a0, sizeof a0, secs(s, n->a));
    fmt_t(a1, sizeof a1, secs(s, n->b));
    fmt_t(l, sizeof l, secs(s, n->b - n->a));
    snprintf(lead, sizeof lead, "note %d ", s->sel + 1);
    snprintf(mid, sizeof mid, "%s \xE2\x80\x93 %s", a0, a1);
    ui_font m = f_mono(11.5f);
    float w = ui_str_w(u, m, lead) + ui_str_w(u, m, mid) + ui_str_w(u, m, DOT) + ui_str_w(u, m, l);
    if (!draw) return w;
    float px = x;
    px += ui_str(u, m, px, cy, lead, UK(u, K_DIM));
    px += ui_str(u, m, px, cy, mid, UK(u, K_TEXT));
    px += ui_str(u, m, px, cy, DOT, UK(u, K_DIM));
    ui_str(u, m, px, cy, l, UK(u, K_TEXT));
    return w;
}

/* The zoom as the tool row reads it: 2×, 3.4×, 12×, 1.2k×, 8k× (k: 1024, so the halvings read 1k, 2k ...). */
static void zoom_text(char *t, size_t n, double z)
{
    double k = z >= 1000 ? z / 1024 : z;
    const char *u = z >= 1000 ? "k" TIMES : TIMES;
    if (k < 9.95 && fabs(k - round(k)) >= 0.05) snprintf(t, n, "%.1f%s", k, u);
    else snprintf(t, n, "%.0f%s", k, u);
}

/* The ruler's steps: a label every lab seconds, a tick every tick (zoomed far in, down to
 * milliseconds); *dec: the decimals its labels need. */
static void ruler_steps(double span_s, float w, double *lab, double *tick, int *dec)
{
    static const double st[] = { 0.001, 0.002, 0.005, 0.01, 0.02, 0.05, 0.1, 0.2, 0.5, 1, 2, 5, 10, 15, 20, 30, 60,
                                 120, 300, 600, 900, 1200, 1800, 3600 };
    static const int parts[] = { 5, 4, 5, 5, 4, 5, 5, 4, 5, 5, 4, 5, 5, 3, 4, 3, 4, 4, 5, 5, 3, 4, 3, 4 };
    int n = (int)(sizeof st / sizeof *st), k = 0;
    while (k < n - 1 && span_s / st[k] * 70 > w) k++;
    *lab = st[k];
    *tick = st[k] / parts[k];
    *dec = st[k] >= 1 ? 0 : st[k] >= 0.1 ? 1 : st[k] >= 0.01 ? 2 : 3;
}

/* A time on the ruler: "01:23", with decimals far in ("01:23.46"). */
static void fmt_ruler(char *out, size_t cap, double t, int dec)
{
    if (dec <= 0) { fmt_mmss(out, cap, t); return; }
    int64_t p = dec == 1 ? 10 : dec == 2 ? 100 : 1000, units = llround((t < 0 ? 0 : t) * (double)p);
    char w[16];
    fmt_mmss(w, sizeof w, (double)(units / p));
    int f = (int)(units % p);
    if (dec == 1) snprintf(out, cap, "%s.%01d", w, f);
    else if (dec == 2) snprintf(out, cap, "%s.%02d", w, f);
    else snprintf(out, cap, "%s.%03d", w, f);
}

static int editable(app *a, review *s);
static void clean_changed(app *a, review *s);

#define HDR_FINE_MAX 10.0               /* the fine rest a header may set, per cent */

/* What a speed fix the header's speed needs: the coarse step nearest to it and the fine rest, in per cent.
 * 0 when the rest is more than HDR_FINE_MAX (between the steps: the fix cannot say it). */
static int header_fix(double speed, double *coarse, double *fine)
{
    *coarse = speed < 0.75 ? 0.5 : speed > 1.5 ? 2 : 1;
    *fine = round((speed / *coarse - 1) * 10000) / 100;    /* to 0.01 % */
    return fabs(*fine) <= HDR_FINE_MAX;
}

/* The speed fix is not yet what the header measured (to 0.05 %), and it is worth fixing (0.3 % or more). */
static int header_fix_offered(const review *s)
{
    if (!s->has_hdr || fabs(th_speed_pct(s->hdr.speed)) < 0.3) return 0;
    double f = s->cs.speed_on ? s->cs.speed_coarse * (1 + s->cs.speed_fine_pct / 100) : 1;
    return fabs(f / s->hdr.speed - 1) > 0.0005;
}

/* The header names a tape of the library and a side other than the ones the side is filed under. */
static int header_file_offered(const review *s)
{
    if (!s->has_hdr || !s->hdr_tape[0] || s->saved) return 0;
    return (int64_t)s->hdr.info.tape_id != s->p.tape_id || (s->hdr.info.side && s->hdr.info.side != s->p.side);
}

/* In the editor's strip from x to right: "Header T07 side A, written 2026-12-27 · speed +2.3 %", and its
 * keys File under ... and Fix speed. Returns where it ends. */
static float header_strip(app *a, review *s, float x, float cy, float right)
{
    ui *u = &a->ui;
    if (right - x < 80) return x;
    float r = right;
    static char file[300], tip[800];
    if (header_fix_offered(s)) {
        double co, fi;
        int can = header_fix(s->hdr.speed, &co, &fi);
        float kw = ui_key_w(u, "Fix speed");
        if (r - kw > x + 60) {
            r -= kw;
            int dim = s->saving || !can;
            ui_key(u, r, cy - 10, kw, 20, "Fix speed", KEY_PLAIN, dim, dim ? 0 : VH_HDR_SPEED, 0);
            if (!can) ui_hit(u, r, cy - 10, kw, 20, VH_HDR, 0);
            ui_tip(u, can ? "Sets Clean's speed fix (Played at, Fine speed) to the speed the header's pilot tone measured"
                          : "The speed measured is too far between Half, Right and Double for the speed fix (its fine "
                            "speed goes 10 % either way): set Played at and Fine speed by hand");
            r -= 6;
        }
    }
    if (header_file_offered(s)) {
        snprintf(file, sizeof file, "File under %.60s" DOT "%c", s->hdr_tape, s->hdr.info.side ? s->hdr.info.side : s->p.side);
        float kw = ui_key_w(u, file);
        if (r - kw > x + 60) {
            r -= kw;
            ui_key(u, r, cy - 10, kw, 20, file, KEY_PLAIN, s->saving, s->saving ? 0 : VH_HDR_FILE, 0);
            ui_tip(u, "The header says this is another tape or side than the one the side was recorded for: file it there");
            r -= 6;
        }
    }
    char d[96], t[200], who[48], date[24] = "";
    th_describe(&s->hdr.info, d, sizeof d);
    double pct = th_speed_pct(s->hdr.speed);
    /* the tape and side, the speed, then the date: what matters most first, as the strip may cut the end */
    th_info w = s->hdr.info;
    w.year = 0;
    th_describe(&w, who, sizeof who);
    if (s->hdr.info.year) snprintf(date, sizeof date, DOT "written %04d-%02d-%02d", s->hdr.info.year, s->hdr.info.month,
                                   s->hdr.info.day);
    snprintf(t, sizeof t, "Header %s" DOT "speed %s%.1f %%%s", who, pct < -0.05 ? MINUS : "+", fabs(pct), date);
    float tw = ui_str_fit(u, f_hint(), x, cy + 0.5f, r - x - 4, t, UK(u, K_ACCENT));
    snprintf(tip, sizeof tip, "A tape header (Copy to tape writes one) at %.1f s .. %.1f s: %s; tape id %lu%s. Its pilot tone "
             "measured the speed: %.2f %% %s than it was written. It is no note: %s",
             secs(s, s->hdr.start), secs(s, s->hdr.end), d, (unsigned long)s->hdr.info.tape_id,
             s->hdr_other ? " (the library's tape of that id is another one: it is not offered)"
                          : !s->hdr_tape[0] ? " (not in this library)" : "",
             fabs(pct), pct >= 0 ? "faster" : "slower",
             s->hdr_end ? "the last note ends before it" : "the first note starts after it");
    ui_hit(u, x, cy - 9, tw, 18, VH_HDR, 0);
    ui_tip(u, tip);
    return x + tw;
}

int review_header_file(app *a)
{
    review *s = self(a);
    if (!s || !header_file_offered(s) || s->saving) return -1;
    lib_pending p;
    if (lib_pending_get(a->lib, &p) != TC_OK) return -1;
    p.tape_id = (int64_t)s->hdr.info.tape_id;
    if (s->hdr.info.side) p.side = s->hdr.info.side;
    int rc = lib_pending_set(a->lib, &p);
    char side = p.side;
    lib_pending_free(&p);
    if (rc != TC_OK) {
        say(a, s, K_RED, 8000, "cannot write to the library: %s", lib_errmsg(a->lib));
        return -1;
    }
    app_pending_reload(a);
    s->pending_gen = a->pending_gen;                    /* the same side: not read again */
    s->p.tape_id = (int64_t)s->hdr.info.tape_id;
    s->p.side = side;
    snprintf(s->tape_name, sizeof s->tape_name, "%s", s->hdr_tape);
    say(a, s, K_GREEN, 6000, "filed under %s" DOT "side %c, as its header says", s->hdr_tape, side);
    app_library_changed(a);
    return 0;
}

int review_header_speed(app *a)
{
    review *s = self(a);
    if (!s || !s->has_hdr || !editable(a, s)) return -1;
    double coarse, fine;
    if (!header_fix(s->hdr.speed, &coarse, &fine)) {
        say(a, s, K_ORANGE, 8000, "the speed measured (%.3f) is beyond what the speed fix can set: set it by hand",
            s->hdr.speed);
        return -1;
    }
    s->cs.speed_coarse = coarse;
    s->cs.speed_fine_pct = fine;
    clean_changed(a, s);
    say(a, s, K_GREEN, 6000, "speed fix: played at %s, fine %s%.2f %%, as the header measured",
        coarse < 1 ? "half" : coarse > 1 ? "double" : "right", fine < 0 ? MINUS : "+", fabs(fine));
    return 0;
}

const th_found *review_header_found(app *a)
{
    review *s = self(a);
    return s && s->has_hdr && s->state == RV_READY ? &s->hdr : NULL;
}

/* The editor: its strip (title, View), the tool row (one or two lines), then the side. */
static float tools_h(ui *u, review *s, float w, int *two);

static void draw_editor(app *a, review *s, float x, float y, float w, float h)
{
    ui *u = &a->ui;
    char title[400], meta[96], len[16];
    fmt_mmss(len, sizeof len, side_len(s));
    snprintf(title, sizeof title, "Side" DOT "%s" DOT "side %c" DOT "%s", s->tape_name[0] ? s->tape_name : "Tape",
             s->p.side, len);
    int cuts = 0;
    for (int i = 0; i < s->n_notes; i++) cuts += is_cut(s, i);
    snprintf(meta, sizeof meta, "%d %s found" DOT "%d %s", s->n_notes, s->n_notes == 1 ? "note" : "notes", cuts,
             cuts == 1 ? "cut" : "cuts");
    float after;
    float top = panel_head(u, x, y, w, h, title, meta, &after);
    ui_hit(u, x, y, w, h, VH_PANEL, 0);

    /* in the strip, at the right: View WAVE | SPECTRUM | BOTH; before it a tape header found */
    int vmode = a->set.view_review;
    {
        static const char *const vm[3] = { "Wave", "Spectrum", "Both" };
        float sw = ui_seg_w(u, vm, 3, 9), sx = x + w - 6 - sw, cy = y + UI_STRIP / 2.0f;
        float vw = ui_str_w(u, f_hint(), "View");
        if (s->has_hdr && s->state == RV_READY) after = header_strip(a, s, after + 14, cy, sx - 8 - vw - 12);
        if (sx - 8 - vw > after + 8) ui_str(u, f_hint(), sx - 8 - vw, cy + 0.5f, "View", UK(u, K_DIM));
        ui_seg(u, sx, cy - 11, sw, 22, vm, 3, vmode, 0, VH_VIEW);
        ui_tip(u, "Wave: the sound \xC2\xB7 Spectrum: its frequencies over time, low at the bottom, loud ones bright "
                  "\xC2\xB7 Both: the sound over its spectrogram");
    }

    /* the tool row: keys in groups, then the chosen note; at the right the wheel, Speed, Volume and
     * Original | Cleaned. Narrow, the keys have the first line and the rest the second */
    int two;
    float th = tools_h(u, s, w, &two);
    ui_rect(u, x + 1, top, w - 2, th, c_tools(u));
    ui_rect(u, x + 1, top + th - 1, w - 2, 1, c_line(u));
    float cy = top + TOOLS_H / 2.0f - 0.5f, ky = cy - KEY_H / 2.0f, bx = x + 8;
    int can_edit = s->state == RV_READY && s->n_notes > 0 && !s->saving;
    ed_key(u, &bx, ky, ICON_CUT, KEY_PLAIN, 0, VH_CUT, 0, tip_c(u, "Cut the note in two at the %L line \xC2\xB7 \\"));
    int can_join = s->sel + 1 < s->n_notes;
    static char join[64];               /* static: the tooltip is drawn after this returns */
    join[0] = 0;
    if (can_join) snprintf(join, sizeof join, "Join note %d with %d \xC2\xB7 J", s->sel + 1, s->sel + 2);
    ed_key(u, &bx, ky, ICON_JOIN, KEY_PLAIN, !can_join, VH_JOIN, 0, join);
    ed_key(u, &bx, ky, ICON_UNDO, KEY_PLAIN, !can_undo(s), VH_UNDO, 0,
           s->saved ? "Undo my cuts: back to the notes as they are saved \xC2\xB7 U"
                    : "Undo my cuts: back to the cuts the split found \xC2\xB7 U");
    int asking = s->confirm == CF_AGAIN && SDL_GetTicks() < s->confirm_until;
    ed_key(u, &bx, ky, ICON_RESPLIT, asking ? KEY_REC : KEY_PLAIN, s->saving, VH_AGAIN, 0,
           asking ? "Click again to split once more; the cuts I made go"
                  : "Split again with the Split knobs; the cuts I made go");
    ed_sep(u, &bx, cy);
    ed_key(u, &bx, ky, ICON_START, KEY_PLAIN, !can_edit || s->playhead < 0, VH_START_HERE, 0,
           tip_c(u, "Start here: the chosen note starts at the %L line \xC2\xB7 ["));
    ed_key(u, &bx, ky, ICON_END, KEY_PLAIN, !can_edit || s->playhead < 0, VH_END_HERE, 0,
           tip_c(u, "End here: the chosen note ends at the %L line \xC2\xB7 ]"));
    ed_key(u, &bx, ky, ICON_NUDGE_L, KEY_PLAIN, !can_edit, VH_NUDGE, -1,
           tip_c(u, "Cut earlier: the cut next to the %L line moves 0.5 s earlier \xC2\xB7 <"));
    ed_key(u, &bx, ky, ICON_NUDGE_R, KEY_PLAIN, !can_edit, VH_NUDGE, 1,
           tip_c(u, "Cut later: the cut next to the %L line moves 0.5 s later \xC2\xB7 >"));
    ed_sep(u, &bx, cy);
    ed_key(u, &bx, ky, ICON_BACK, KEY_PLAIN, s->state != RV_READY, VH_SEEK, -1, "5 s back \xC2\xB7 ,");
    ed_key(u, &bx, ky, ICON_FWD, KEY_PLAIN, s->state != RV_READY, VH_SEEK, 1, "5 s on \xC2\xB7 .");
    ed_key(u, &bx, ky, ICON_LOOP, s->loop ? KEY_ON : KEY_PLAIN, 0, VH_LOOP, 0,
           s->loop ? "Loop note: on; the chosen note plays again and again \xC2\xB7 L"
                   : "Loop note: play the chosen note again and again \xC2\xB7 L");
    ed_sep(u, &bx, cy);
    ed_key(u, &bx, ky, ICON_ZOOM_OUT, KEY_PLAIN, s->zoom <= 1, VH_ZOOM, -1, "Zoom out: more of the side \xC2\xB7 " MINUS);
    char zt[16];
    zoom_text(zt, sizeof zt, s->zoom);
    ui_str_c(u, f_mono(11.5f), bx + 19, cy, zt, UK(u, K_DIM));
    bx += 38 + 2;
    ed_key(u, &bx, ky, ICON_ZOOM_IN, KEY_PLAIN, s->state != RV_READY || s->zoom >= max_zoom(s), VH_ZOOM, 1,
           "Zoom in: look closer, down to a quarter of a second across (or pinch, or Ctrl+wheel over the sound); turn the wheel over it to move along \xC2\xB7 +");

    /* right to left on the first line (wide) or the second (narrow) */
    float rcy = two ? top + TOOLS_H + TOOLS_H / 2.0f - 0.5f : cy, right = x + w - 8;
    const char *ver[2] = { "Original", "Cleaned" };
    float vsw = ui_seg_w(u, ver, 2, 9);
    int can_clean = clean_enabled(&s->cs);
    ui_seg(u, right - vsw, rcy - 11, vsw, 22, ver, 2, s->cleaned && can_clean, can_clean ? 0 : 2, VH_VERSION);
    ui_tip(u, can_clean ? "Hear the note as recorded or cleaned \xC2\xB7 O"
                        : "Every cleaning tool is off, so there is nothing cleaned to hear: switch one on with the light at the start of its row in Clean");
    char vv[16], sv[16];
    snprintf(vv, sizeof vv, "%d %%", a->set.volume);
    float kx = right - vsw - 12 - kl_w(u, "Volume", "100 %");
    kl_draw(u, kx, rcy, a->set.volume / 100.0f, 20, VH_VOLUME, 0, "Volume", vv,
            "Volume of what you hear here and in the library \xC2\xB7 drag or turn; double-click: 67 %");
    snprintf(sv, sizeof sv, s->speed < 0.995 ? "%.2f" TIMES : "%.1f" TIMES, s->speed);
    kx -= 12 + kl_w(u, "Speed", "0.50" TIMES);
    kl_draw(u, kx, rcy, speed_knob(s->speed), 20, VH_KNOB, KN_SPEED, "Speed", sv,
            "Listen faster or slower; nothing saved changes \xC2\xB7 drag or turn; double-click: 1" TIMES);
    float jx = kx - 12 - 30;
    float lx = two ? x + 10 : bx + 6;           /* where the readout goes */
    float rw = readout_draw(u, s, 0, 0, 0);
    if (jx >= lx + 8) {
        ui_jog(u, jx, rcy - 15, 30, s->jog_turns, VH_JOG, 0);
        ui_tip(u, tip_c(u, "Drag or turn the wheel to scrub: it moves the %L line along the side"));
    } else {
        jx = kx;
    }
    if (rw > 0 && lx + rw + 12 <= jx) {
        if (!two) {
            ui_rect(u, lx, rcy - 9, 1, 18, c_line(u));
            lx += 9;
        }
        if (lx + rw + 12 <= jx) readout_draw(u, s, lx, rcy, 1);
    }

    /* the side: the overview, the notes' lane, the sound with its dB scale, the ruler */
    int spec = vmode != SET_VIEW_WAVE;
    float ex = x + 1 + AX_L, ew = w - 2 - AX_L - (spec ? AX_HZ : AX_R);
    float oy = top + th + 4, ly = oy + OV_H + 4, wy = ly + LANE_H, ry = y + h - 2 - RULER_H, wh = ry - wy;
    if (wh < 10) wh = 10;
    int64_t va = s->view_a, vl = view_len(s), vb = va + vl;
    double fpx = (double)vl / ew;                       /* frames per pixel in the view */

    /* overview: the whole side, coloured by note, the view boxed; click or drag to move along */
    ui_box(u, ex, oy, ew, OV_H, 2, UK(u, K_WELL), UK(u, K_EDGE));
    s->bar_x = ex;
    s->bar_w = ew;
    ui_clip(u, ex + 1, oy + 1, ew - 2, OV_H - 2);
    {
        int cols = (int)(ew - 2);
        if (cols > 2000) cols = 2000;
        float pk[2000];
        side_peaks(s, 0, s->n, pk, cols);
        float mid = oy + OV_H / 2.0f, half = OV_H / 2.0f - 2;
        static float t0[2000], t1[2000];
        static uint32_t tc[2000];
        for (int c = 0; c < cols; c++) {
            int64_t f = (int64_t)((c + 0.5) * (double)s->n / cols);
            float hh = fmaxf(0.5f, sqrtf(fminf(1, pk[c])) * half);     /* no scale here: the square root lets speech show */
            t0[c] = mid - hh;
            t1[c] = mid + hh;
            tc[c] = sound_rgb(u, s, f);
        }
        ui_columns(u, ex + 1, 1, cols, t0, t1, tc, 1);
        for (int i = 0; i < s->n_notes; i++)
            if (is_cut(s, i)) {
                float cx = ex + 1 + (float)((double)cut_at(s, i) / s->n * (ew - 2));
                ui_dashed(u, cx, oy + 1, cx, oy + OV_H - 1, 1, 3, 2, UK(u, K_ACCENT), 0.9f);
            }
        if (s->zoom > 1) {                              /* the view; far in, a box of THUMB_MIN */
            float wx0 = thumb_x(s), tw = thumb_w(s);
            int hot = s->bar_drag || ui_hover(u, ex, oy, ew, OV_H);
            ui_rect_a(u, wx0, oy, tw, OV_H, c_cyan(u), hot ? 0.14f : 0.08f);
            ui_frame(u, wx0, oy, tw, OV_H, 0, c_cyan(u));
        }
    }
    ui_unclip(u);
    ui_hit(u, ex, oy, ew, OV_H, VH_SCROLL, 0);
    ui_tip(u, s->zoom > 1 ? "The whole side; the box is what is shown \xC2\xB7 drag it, or click to move there"
                          : tip_c(u, "The whole side \xC2\xB7 click to put the %L line there"));

    /* the dB and the Hz scale's names over the sound */
    if (vmode != SET_VIEW_SPECTRUM)
        ui_str_r(u, (ui_font){ T_SEMI, 0, 10.5f, 0.06f }, ex - 4, ly + LANE_H / 2.0f, "dB", UK(u, K_FAINT));
    if (spec) ui_str(u, (ui_font){ T_SEMI, 0, 10.5f, 0.06f }, ex + ew + 4, ly + LANE_H / 2.0f, "Hz", UK(u, K_FAINT));

    /* the lane: each note as a chip over its time, the chosen one lit; the cuts as handles */
    ui_clip(u, ex, ly, ew, LANE_H);
    ui_font lf = ui_f(T_SANS, 11), lfs = ui_f(T_SEMI, 11);
    for (int i = 0; i < s->n_notes; i++) {
        const rv_note *n = &s->notes[i];
        if (n->b <= va || n->a >= vb) continue;
        float lx0 = ex + (float)((double)(n->a - va) / fpx), rx0 = ex + (float)((double)(n->b - va) / fpx);
        float cl = fmaxf(lx0, ex) + (n->a > va ? 1 : 0), cr = fminf(rx0, ex + ew) - 1, cw = cr - cl;
        if (cw < 2) cw = 2;
        int on = i == s->sel;
        uint32_t bg = on ? ui_mix(UK(u, K_PANEL), UK(u, K_ACCENT), 0.16f) : UK(u, K_CLIPBODY);
        uint32_t tb = on ? UK(u, K_ACCENT) : n->keep ? UK(u, K_CLIPHEAD) : ui_mix(UK(u, K_CLIPHEAD), UK(u, K_PANEL), 0.5f);
        ui_rect(u, cl, ly + 2, cw, LANE_H - 2, bg);
        ui_rect(u, cl, ly + 2, cw, 2, tb);
        char t[TITLE_MAX + 1], lb[TITLE_MAX + 64], l2[16];
        note_title(s, i, t, sizeof t);
        fmt_mmss(l2, sizeof l2, secs(s, n->b - n->a));
        snprintf(lb, sizeof lb, "%d" DOT "%s" DOT "%s%s", i + 1, t, l2, on ? (n->keep ? DOT "kept" : DOT "left out") : "");
        if (cw > 16) {
            ui_clip(u, cl + 1, ly + 2, cw - 2, LANE_H - 2);
            ui_str_fit(u, on ? lfs : lf, cl + 6, ly + 11.5f, cw - 10, lb,
                       on ? UK(u, K_TEXT) : n->keep ? UK(u, K_DIM) : UK(u, K_FAINT));
            ui_unclip(u);
        }
        ui_hit(u, cl, ly, cw, LANE_H, VH_MARK, i);
        ui_tip(u, "Choose the note \xC2\xB7 double-click: play it");
    }
    for (int i = 0; i < s->n_notes; i++) {
        if (!is_cut(s, i) || cut_at(s, i) < va || cut_at(s, i) > vb) continue;
        float cx = ex + (float)((double)(cut_at(s, i) - va) / fpx);
        float tx[3] = { cx - 5, cx, cx + 5 }, tyv[3] = { ly, ly + 7, ly };
        ui_area(u, tx, tyv, 3, ly, UK(u, K_ACCENT), 1);
    }
    ui_unclip(u);

    /* the sound: linear amplitude, so the scale on its left reads true; the chosen note shaded
     * with its edges, the cuts dashed, the blue line */
    ui_box(u, ex, wy, ew, wh, 0, UK(u, K_WELL), UK(u, K_EDGE));
    s->wave_x = ex;
    s->wave_w = ew;
    s->wave_y = wy;
    s->wave_h = wh;
    s->ed_r[0] = ex;
    s->ed_r[1] = oy;
    s->ed_r[2] = ew;
    s->ed_r[3] = ry + RULER_H - oy;
    ui_hit(u, ex, wy, ew, wh, VH_WAVE, 0);
    ui_tip(u, tip_c(u, "Click or drag to put the %L line there; playing, it plays on from there \xC2\xB7 zoomed in, "
                       "drag to the edge or turn the wheel to move along"));
    float mid = wy + wh / 2, half = wh / 2 - 3;
    ui_clip(u, ex + 1, wy + 1, ew - 2, wh - 2);
    /* the spectrogram: the side's, and with Cleaned the cleaned copies over their notes where
     * they are made (the original shows until they are) */
    float cover = 1;
    if (spec && a->spec && s->sg.key) {
        cover = sg_draw(a->spec, u, &s->sg, (double)va, (double)vb, ex, wy + 1, ew, wh - 2);
        for (int i = 0; s->cleaned && clean_enabled(&s->cs) && i < s->n_notes; i++) {
            const rv_note *n = &s->notes[i];
            if (n->b <= va || n->a >= vb) continue;
            rv_prev *p = find_preview(s, n->a, n->b);
            if (!p || p->state != 2 || !p->sg.key || n->b <= n->a) continue;
            double k = (double)p->frames / (double)(n->b - n->a);
            int64_t fa = n->a > va ? n->a : va, fb = n->b < vb ? n->b : vb;
            float x0 = ex + (float)((double)(fa - va) / fpx), x1 = ex + (float)((double)(fb - va) / fpx);
            sg_draw(a->spec, u, &p->sg, (double)(fa - n->a) * k, (double)(fb - n->a) * k, x0, wy + 1, x1 - x0, wh - 2);
        }
    } else if (spec) {
        cover = 0;
    }
    s->sg_cover = spec ? cover : -1;
    if (s->n_notes && s->notes[s->sel].b > va && s->notes[s->sel].a < vb) {
        const rv_note *n = &s->notes[s->sel];
        /* far in, the note's ends are far outside: kept near the view, so the floats stay exact */
        int64_t na = n->a > va - vl ? n->a : va - vl, nb = n->b < vb + vl ? n->b : vb + vl;
        float x0 = ex + (float)((double)(na - va) / fpx), x1 = ex + (float)((double)(nb - va) / fpx);
        ui_rect_a(u, x0, wy + 1, x1 - x0, wh - 2, c_cyan(u), 0.10f);
        ui_rect_a(u, x0, wy + 1, 1, wh - 2, c_cyan(u), 0.55f);
        ui_rect_a(u, x1 - 1, wy + 1, 1, wh - 2, c_cyan(u), 0.55f);
    }
    /* the sound: alone (Wave, and Spectrum while nothing of it is made), or pale over the
     * spectrogram (Both, and Spectrum while it is being made) */
    int wave = !spec || vmode == SET_VIEW_BOTH || cover < 0.999f, over = spec && cover > 0;
    if (!over) ui_rect_a(u, ex + 1, mid, ew - 2, 1, 0xFFFFFF, 0.05f);
    if (wave) {
        int cols = (int)(ew - 2), step = cols > 1400 ? 2 : 1, nc = cols / step;
        static float pk[2000];
        if (nc > 2000) nc = 2000;
        want_deep(a, s, va, vl, nc);
        int64_t q1 = vl / DEEP_PER_VIEW < 1 ? 1 : vl / DEEP_PER_VIEW;
        if (fpx <= 3 && vl < 4096 && deep_has(s, 1, va, vb) && q1 == 1) {
            /* a few frames a pixel: the samples as a line, in the colour of their note */
            static float px[4097], py[4097];
            int np = 0;
            uint32_t rgb = over ? 0xD9D0FF : sound_rgb(u, s, va);
            for (int64_t f = va; f <= vb && f < s->n && f - s->deep_a0 < s->deep_nb; f++) {
                uint32_t cf = over ? rgb : sound_rgb(u, s, f);
                if (cf != rgb && np > 0) {
                    ui_polyline(u, px, py, np, 1.2f, rgb, over ? 0.5f : 0.95f);
                    px[0] = px[np - 1];
                    py[0] = py[np - 1];
                    np = 1;
                    rgb = cf;
                }
                float v = s->deep_mn[f - s->deep_a0];
                px[np] = ex + (float)((double)(f - va) / fpx);
                py[np++] = mid - fmaxf(-1, fminf(1, v)) * half;
            }
            if (np > 1) ui_polyline(u, px, py, np, 1.2f, rgb, over ? 0.5f : 0.95f);
        } else {
            side_peaks(s, va, vb, pk, nc);
            static float t0[2000], t1[2000];
            static uint32_t tc[2000];
            for (int c = 0; c < nc; c++) {
                int64_t f = va + (int64_t)((c + 0.5) * (double)vl / nc);
                int64_t f0 = va + vl * c / nc, f1 = va + vl * (c + 1) / nc;
                float lo, hi;
                /* with the step before: the columns join up where the sound moves fast */
                int64_t fp = f0 - s->deep_q >= s->deep_a0 ? f0 - s->deep_q : f0;
                if (deep_peak(s, fp, f1 > f0 ? f1 : f0 + 1, &lo, &hi)) {
                    /* read for the view: its real lowest and highest, at least a pixel */
                    float y0 = mid - fminf(1, fmaxf(-1, hi)) * half, y1 = mid - fminf(1, fmaxf(-1, lo)) * half;
                    if (y1 - y0 < 1) { float cm = (y0 + y1) / 2; y0 = cm - 0.5f; y1 = cm + 0.5f; }
                    t0[c] = y0;
                    t1[c] = y1;
                } else {
                    float hh = fmaxf(0.5f, fminf(1, pk[c]) * half);
                    t0[c] = mid - hh;
                    t1[c] = mid + hh;
                }
                tc[c] = over ? 0xD9D0FF : sound_rgb(u, s, f);
            }
            ui_columns(u, ex + 1, (float)step, nc, t0, t1, tc, over ? 0.34f : 0.92f);
        }
    }
    if (spec && cover < 0.999f && s->state == RV_READY) {
        const char *cm = "making the spectrogram" ELLIPSIS;
        ui_font cf = f_hint();
        float cw = ui_str_w(u, cf, cm) + 12;
        ui_rrect_a(u, ex + 6, wy + 6, cw, 18, 2, UK(u, K_PANEL), 0.85f);
        ui_str(u, cf, ex + 12, wy + 15, cm, UK(u, K_DIM));
    }
    for (int i = 0; i < s->n_notes; i++) {
        if (!is_cut(s, i) || cut_at(s, i) < va || cut_at(s, i) > vb) continue;
        float cx = roundf(ex + (float)((double)(cut_at(s, i) - va) / fpx)) + 0.5f;
        ui_dashed(u, cx, wy + 1, cx, wy + wh - 1, 1, 4, 3, c_lit(u), 0.95f);
    }
    int64_t at = line_at(s);
    float px_line = -1;
    if (at >= va && at < vb) {
        px_line = roundf(ex + (float)((double)(at - va) / fpx));
        ui_rect_a(u, px_line - 2, wy + 1, 6, wh - 2, c_cyan(u), 0.22f);
        ui_rect(u, px_line, wy + 1, 2, wh - 2, c_cyan(u));
    }
    ui_unclip(u);
    /* the scale: 0 at the edges, -6 at half the height, -inf in the middle; the Hz scale on the right */
    ui_font af = f_ax();
    if (spec) sg_hz_axis(u, s->sr, ex + ew + 4, wy + 1, wh - 2, af, UK(u, K_FAINT));
    if (vmode != SET_VIEW_SPECTRUM) {
        ui_str_r(u, af, ex - 4, wy + 6, "0", UK(u, K_FAINT));
        ui_str_r(u, af, ex - 4, wy + wh - 6, "0", UK(u, K_FAINT));
    }
    if (wh > 70 && vmode != SET_VIEW_SPECTRUM) {
        ui_str_r(u, af, ex - 4, mid - half * 0.5f, MINUS "6", UK(u, K_FAINT));
        ui_str_r(u, af, ex - 4, mid + half * 0.5f, MINUS "6", UK(u, K_FAINT));
        ui_str_r(u, af, ex - 4, mid, MINUS "\xE2\x88\x9E", UK(u, K_FAINT));
    }

    /* the ruler, and the time of the blue line on it */
    {
        double span = secs(s, vl), lab, tick, t0 = secs(s, va);
        int dec;
        ruler_steps(span, ew, &lab, &tick, &dec);
        float last_r = -1e9f;
        /* the line's time first: the labels under it are left out */
        char ltl[32];
        ui_font pf = f_mono(10.5f);
        float ltw = 0, ltx = 0;
        if (px_line >= 0) {
            fmt_ruler(ltl, sizeof ltl, secs(s, at), s->zoom <= 1 ? 0 : dec < 1 ? 1 : 3);   /* finer than the labels */
            ltw = ui_str_w(u, pf, ltl) + 6;
            ltx = fminf(fmaxf(px_line + 1 - ltw / 2, ex), ex + ew - ltw);
        }
        /* counted in ticks (whole numbers), so far in along a long side the times stay exact */
        int64_t per = (int64_t)llround(lab / tick);
        for (int64_t k = (int64_t)ceil(t0 / tick - 1e-6), k1 = (int64_t)floor((t0 + span) / tick + 1e-6); k <= k1; k++) {
            double t = (double)k * tick;
            float tx = ex + (float)((t - t0) / span * ew);
            int big = per > 0 && k % per == 0;
            ui_rect(u, fminf(fmaxf(tx, ex), ex + ew - 1), ry, 1, big ? 6 : 3, c_tick(u));
            if (!big) continue;
            char tl[32];
            fmt_ruler(tl, sizeof tl, t, dec);
            float tw = ui_str_w(u, af, tl), lx0 = tx < ex + 20 ? tx : tx > ex + ew - 24 ? tx - tw : tx - tw / 2;
            if (ltw > 0 && lx0 < ltx + ltw + 4 && lx0 + tw > ltx - 4) continue;
            if (lx0 > last_r + 6) {
                ui_str(u, af, lx0, ry + 12, tl, UK(u, K_FAINT));
                last_r = lx0 + tw;
            }
        }
        if (ltw > 0) {
            ui_rrect(u, ltx, ry + 3, ltw, 13, 2, c_cyan(u));
            ui_str(u, pf, ltx + 3, ry + 9.5f, ltl, UK(u, K_WELL));
        }
    }
}

/* How tall the tool row is: one line, or two when the keys and the rest do not fit side by side. */
static float tools_h(ui *u, review *s, float w, int *two)
{
    const char *ver[2] = { "Original", "Cleaned" };
    float keys = 8 + 15 * (KEY_W + 2) + 38 + 2 + 3 * 14 + 8;
    float right = ui_seg_w(u, ver, 2, 9) + 12 + kl_w(u, "Volume", "100 %") + 12 + kl_w(u, "Speed", "0.50" TIMES) + 12 + 30 + 8;
    (void)s;
    *two = keys + right + 16 > w;
    return *two ? 2 * TOOLS_H : TOOLS_H;
}

/* How tall the editor must at least be. */
static float editor_min(ui *u, review *s, float w)
{
    int two;
    return UI_STRIP + 1 + tools_h(u, s, w, &two) + 4 + OV_H + 4 + LANE_H + BOX_MIN + RULER_H + 2;
}

/* ---- notes ---- */

/* The note's measurements (from the side's frames), up to date with where it is. */
static const meas_range *note_meas(review *s, int i)
{
    rv_note *n = &s->notes[i];
    if (!s->have_ms) return NULL;
    if (n->meas_a != n->a || n->meas_b != n->b) {
        meas_get(&s->ms, n->a, n->b, &n->m);
        n->meas_a = n->a;
        n->meas_b = n->b;
    }
    return &n->m;
}

/* From the split's levels: how much of the note is speech, its pauses over 0.5 s and the longest. */
static void note_speech(const review *s, const rv_note *n, double *pct, int *pauses, double *longest)
{
    *pct = -1;
    *pauses = 0;
    *longest = 0;
    if (!s->have_lv || s->nlv <= 0 || s->sr <= 0) return;
    double thr = split_threshold_db(s->hiss_db, s->speech_db, s->sp.quieter_than_db);
    int64_t fl = s->sr / 50, f0 = n->a / fl, f1 = n->b / fl;
    if (f1 > s->nlv) f1 = s->nlv;
    if (f1 <= f0) return;
    int64_t sp = 0, run = 0, best = 0;
    for (int64_t f = f0; f <= f1; f++) {
        int quiet = f == f1 || s->lv[f] < thr;
        if (f < f1 && !quiet) sp++;
        if (quiet && f < f1) { run++; continue; }
        if (run >= 25) (*pauses)++;
        if (run > best) best = run;
        run = 0;
    }
    *pct = 100.0 * (double)sp / (double)(f1 - f0);
    *longest = best * 0.02;
}

static int64_t clicks_in(const review *s, int64_t a, int64_t b)
{
    int64_t c = 0;
    for (int64_t k = 0; k < s->nclicks; k++)
        if (s->clicks[k] >= a && s->clicks[k] < b) c++;
    return c;
}

/* The "Note N · measured" tiles, in cols columns, at y; their height. */
static float measured_h(int cols) { return 10 + 14 + 6 + (12 / cols) * TILE_H + (12 / cols - 1) * 4 + 8; }

static void draw_measured(app *a, review *s, float x, float y, float w, int cols)
{
    ui *u = &a->ui;
    float h = measured_h(cols);
    ui_rect(u, x, y, w, h, c_block(u));
    ui_rect(u, x, y, w, 1, c_line(u));
    if (!s->n_notes) return;
    const rv_note *n = &s->notes[s->sel];
    char cap[48];
    snprintf(cap, sizeof cap, "Note %d" DOT "measured", s->sel + 1);
    ui_str(u, f_cap(), x + 10, y + 10 + 7, cap, UK(u, K_DIM));
    ui_str_r(u, f_hint(), x + w - 10, y + 10 + 7, "from the original", UK(u, K_DIM));
    const meas_range *m = note_meas(s, s->sel);
    double pct, longest;
    int pauses;
    note_speech(s, n, &pct, &pauses, &longest);
    char v[12][24];
    const char *unit[12] = { NULL, NULL, NULL, "%", "dBFS", "dBFS", "dB", "dB", ">0.5 s", "s", NULL, NULL };
    static const char *const lab[12] = { "Start", "End", "Length", "Speech", "Peak", "RMS", "Floor", "SNR",
                                         "Pauses", "Longest", "Clicks", "Clipped" };
    fmt_t(v[0], sizeof v[0], secs(s, n->a));
    fmt_t(v[1], sizeof v[1], secs(s, n->b));
    fmt_t(v[2], sizeof v[2], secs(s, n->b - n->a));
    if (pct >= 0) snprintf(v[3], sizeof v[3], "%.0f", pct);
    else snprintf(v[3], sizeof v[3], DASH);
    fmt_db(v[4], sizeof v[4], m ? m->peak_db : -200, 1);
    fmt_db(v[5], sizeof v[5], m ? m->rms_db : -200, 1);
    fmt_db(v[6], sizeof v[6], m ? m->floor_db : -200, 1);
    if (m && m->snr_db > -199) snprintf(v[7], sizeof v[7], "%.0f", m->snr_db);
    else snprintf(v[7], sizeof v[7], DASH);
    if (pct >= 0) {
        snprintf(v[8], sizeof v[8], "%d", pauses);
        snprintf(v[9], sizeof v[9], "%.1f", longest);
    } else {
        snprintf(v[8], sizeof v[8], DASH);
        snprintf(v[9], sizeof v[9], DASH);
    }
    if (s->clicks_state == 2 && s->clicks_strength == s->cs.click_strength)
        snprintf(v[10], sizeof v[10], "%lld", (long long)clicks_in(s, n->a, n->b));
    else snprintf(v[10], sizeof v[10], DASH);
    if (m) snprintf(v[11], sizeof v[11], "%lld", (long long)m->clipped);
    else snprintf(v[11], sizeof v[11], DASH);
    float tx = x + 10, tw = (w - 20 - (cols - 1) * 4) / cols, ty = y + 10 + 14 + 6;
    for (int k = 0; k < 12; k++) {
        int r = k / cols, c = k % cols;
        tile(u, tx + c * (tw + 4), ty + r * (TILE_H + 4), tw, TILE_H, lab[k], v[k], unit[k]);
    }
    ui_hit(u, x, y, w, h, VH_GRAPH, 1);
    ui_tip(u, "Measured on the original: Speech and the pauses from the split's levels (frames of 20 ms), "
              "Floor is the hiss (the quietest tenth), SNR the speech over it, Clicks what the Clicks tool finds at its strength");
}

/* The strip's keys of Notes (in its own strip, or in the tab strip): Keep all, Drop all. */
static void notes_keys(app *a, review *s, float right, float cy)
{
    ui *u = &a->ui;
    int can_edit = s->state == RV_READY && s->n_notes > 0 && !s->saving;
    int k = kept(s, NULL), drop_ok = can_edit && k > 0, keep_ok = can_edit && k < s->n_notes;
    right -= ui_hb(u, right, cy, "Drop all", UK(u, drop_ok ? K_DIM : K_FAINT), drop_ok ? VH_KEEP_ALL : 0, 0) + 4;
    if (drop_ok) ui_tip(u, "Leave every note out of the library");
    ui_hb(u, right, cy, "Keep all", UK(u, keep_ok ? (u->t->sg_lit ? K_TEXT : K_ACCENT) : K_FAINT), keep_ok ? VH_KEEP_ALL : 0, 1);
    if (keep_ok) ui_tip(u, "Every note goes into the library");
}

#define TITLE_MIN_W 130                 /* the notes table's Title column, before the waveform column shows */

static void draw_notes(app *a, review *s, float x, float y, float w, float h, int tabbed)
{
    ui *u = &a->ui;
    char title[48];
    snprintf(title, sizeof title, "Notes" DOT "%d", s->n_notes);
    float top = tabbed ? ui_panel(u, x, y, w, h, NULL, NULL) : ui_panel(u, x, y, w, h, title, NULL);
    ui_hit(u, x, y, w, h, VH_PANEL, 0);
    if (!tabbed) notes_keys(a, s, x + w - 6, y + UI_STRIP / 2.0f);
    /* the measured tiles at the bottom (six to a row when it is wide), when there is room for them
     * and two rows of the table */
    int tcols = w >= 640 ? 6 : 4;
    float mh = measured_h(tcols), bottom = y + h - 1;
    int tiles = bottom - top - 24 - 2 * ROW_H >= mh;
    if (tiles) bottom -= mh;
    cols c;
    /* the title keeps room for a title; the little waveform gives way first (narrower, then
     * none), then Start */
    float room = w - 2 - 2 * 8 - 7 * 6 - (30 + 1 + 48 + 44 + 46 + 34);     /* title, wave and start */
    int has_start = room - 48 >= TITLE_MIN_W - 30;
    if (has_start) room -= 48;
    float wave_w = fminf(84, room - TITLE_MIN_W);
    int has_wave = wave_w >= 40;
    float spec[8] = { 30, 0, has_wave ? wave_w : 1, has_start ? 48 : 1, 48, 44, 46, 34 };
    cols_layout(&c, x + 1, w - 2, spec, 8, 6, 8);
    const char *heads[8] = { "#", "Title", has_wave ? "Wave" : "", has_start ? "Start" : "", "Length", "Peak", "LUFS", "Keep" };
    table_head_r(u, x + 1, top, w - 2, &c, heads, 0xF8u);
    float ry = top + 24;
    s->rows = (int)((bottom - ry) / ROW_H);
    if (s->rows < 1) s->rows = 1;
    if (s->top > s->n_notes - s->rows) s->top = s->n_notes - s->rows > 0 ? s->n_notes - s->rows : 0;
    if (s->sel < s->top) s->top = s->sel;
    if (s->sel >= s->top + s->rows) s->top = s->sel - s->rows + 1;
    ui_clip(u, x + 1, ry, w - 2, bottom - ry);
    int first_hit = u->n_hits;
    float rows_top = ry;
    ui_font b = ui_body(u), m = f_mono(11.5f), tb = { T_SEMI, 0, 0, 0 };
    tb.px = b.px;
    for (int i = s->top; i < s->n_notes && i < s->top + s->rows; i++) {      /* whole rows only */
        const rv_note *n = &s->notes[i];
        int on = i == s->sel;
        if (on) ui_row_sel(u, x + 1, ry, w - 2, ROW_H);
        ui_rect(u, x + 1, ry + ROW_H - 1, w - 2, 1, UK(u, K_ROWLINE));
        ui_hit(u, x + 1, ry, w - 2, ROW_H, VH_ROW, i);
        float cy = ry + ROW_H / 2.0f;
        char t[300];
        snprintf(t, sizeof t, "%02d", i + 1);
        ui_str(u, m, c.x[0], cy, t, on ? c_lit(u) : UK(u, K_DIM));
        uint32_t txt = !n->keep ? UK(u, K_FAINT) : UK(u, K_TEXT);
        if (s->renaming && on) {
            ui_well(u, c.x[1] - 4, ry + 2, c.w[1] + 4, ROW_H - 4, 2, 0);
            tf_draw(u, &s->title, tb, c.x[1], cy, c.w[1] - 4, UK(u, K_ACCENT), 1);
        } else if (n->title && *n->title) {
            ui_str_fit(u, on ? tb : b, c.x[1], cy, c.w[1], n->title, txt);
        } else {
            snprintf(t, sizeof t, "Untitled note %d", i + 1);
            ui_str_fit(u, on ? tb : b, c.x[1], cy, c.w[1], t, !n->keep ? UK(u, K_FAINT) : on ? UK(u, K_TEXT) : UK(u, K_PLACEHOLDER));
        }
        ui_hit(u, c.x[1] - 4, ry, c.w[1] + 4, ROW_H, VH_TITLE, i);
        ui_tip(u, "Type to name the note \xC2\xB7 E");
        if (has_wave) {
            int nb = (int)c.w[2];
            if (nb > 120) nb = 120;
            float pk[120];
            side_peaks(s, n->a, n->b, pk, nb);
            uint32_t wc = !n->keep ? UK(u, K_CLIPHEAD) : on ? c_lit(u) : UK(u, K_WAVE);
            float t0[120], t1[120];
            uint32_t tc[120];
            for (int k = 0; k < nb; k++) {
                float hh = fmaxf(0.5f, sqrtf(fminf(1, pk[k])) * 7);
                t0[k] = cy - hh;
                t1[k] = cy + hh;
                tc[k] = wc;
            }
            ui_columns(u, c.x[2], 1, nb, t0, t1, tc, 1);
        }
        if (has_start) {
            fmt_mmss(t, sizeof t, secs(s, n->a));
            ui_str_r(u, m, c.x[3] + c.w[3], cy, t, UK(u, K_DIM));
        }
        fmt_mmss(t, sizeof t, secs(s, n->b - n->a));
        ui_str_r(u, m, c.x[4] + c.w[4], cy, t, txt);
        const meas_range *mr = note_meas(s, i);
        fmt_db(t, sizeof t, mr ? mr->peak_db : -200, 1);
        ui_str_r(u, m, c.x[5] + c.w[5], cy, t, txt);
        fmt_db(t, sizeof t, mr ? mr->lufs : -200, 1);
        ui_str_r(u, m, c.x[6] + c.w[6], cy, t, txt);
        float kx = c.x[7] + c.w[7] - 9;
        ui_led(u, kx, cy, n->keep, UK(u, K_ACCENT), 1);
        ui_hit(u, kx - 12, ry, 30, ROW_H, VH_KEEP, i);
        ui_tip(u, n->keep ? "Kept: goes into the library \xC2\xB7 X" : "Left out of the library \xC2\xB7 X");
        ry += ROW_H;
    }
    ui_unclip(u);
    ui_hits_clip(u, first_hit, x + 1, rows_top, w - 2, bottom - rows_top);     /* a row taller than the room */
    if (tiles) draw_measured(a, s, x + 1, y + h - 1 - mh, w - 2, tcols);
}

/* The value a knob of the later steps shows at position v (0..1), in steps of its own. */
static double knob_value(float v, double mn, double mx, double step)
{
    return mn + round((double)v * (mx - mn) / step) * step;
}

static float knob_pos(double x, double mn, double mx) { return (float)((x - mn) / (mx - mn)); }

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

/* The Fewer notes / More notes slider in a line: its labels at the ends, the track with a tick at
 * each position under it, the thumb; click or drag. cy is the line's middle. */
static void draw_scale(ui *u, review *s, const split_params *p, float x, float cy, float w)
{
    ui_font lf = f_hint();
    float l0 = ui_str(u, lf, x, cy, "Fewer notes", UK(u, K_DIM));
    float l1 = ui_str_w(u, lf, "More notes");
    ui_str(u, lf, x + w - l1, cy, "More notes", UK(u, K_DIM));
    float tx = x + l0 + 8 + 7, tw = w - l0 - l1 - 16 - 14;
    int pos = scale_near(p), exact = split_scale_of(p->pause_longer_than_s, p->quieter_than_db) >= 0 && !p->no_split;
    s->scale_x = tx;
    s->scale_w = tw;
    ui_box(u, tx - 7, cy - 2, tw + 14, 4, 2, UK(u, K_WELL), UK(u, K_EDGE));
    for (int i = 0; i <= SPLIT_SCALE_MAX; i++)
        ui_rect(u, tx + tw * i / SPLIT_SCALE_MAX - 0.5f, cy + 7, 1, i == SPLIT_SCALE_DEFAULT ? 4 : 3, c_tick(u));
    float cx = tx + tw * pos / SPLIT_SCALE_MAX;
    int hot = s->scale_drag || ui_hover(u, tx - 8, cy - 10, tw + 16, 20);
    ui_circle_a(u, cx, cy + 1, 7.5f, 0x000000, 0.6f);
    ui_circle(u, cx, cy, 7, hot ? 0xFFFFFF : 0xE6E1D6);
    ui_circle(u, cx, cy, 3, exact ? 0x2A2B2D : UK(u, K_ACCENT));
    ui_hit(u, tx - 8, cy - 10, tw + 16, 20, VH_SCALE, 0);
    ui_tip(u, "More notes cuts at shorter pauses; fewer only at long ones \xC2\xB7 click or drag; double-click: the usual setting");
}

/* A knob with its value and name under it, centred on cx; its height. */
static float knob_block(ui *u, float cx, float y, float size, float v, int steps, int arg, const char *value,
                        const char *label, const char *tip)
{
    ui_knob_sized(u, cx - size / 2, y, size, v, steps, VH_KNOB, arg);
    ui_tip(u, tip);
    ui_str_c(u, f_mono(11.5f), cx, y + size + 3 + 7, value, UK(u, K_TEXT));
    ui_str_c(u, (ui_font){ T_SEMI, 1, 11, 0.07f }, cx, y + size + 3 + 14 + 1 + 7, label, UK(u, K_DIM));
    return size + 3 + 14 + 1 + 14;
}

/* A level histogram in a well: bars per dB (square root of the count, so the rare levels show),
 * those under thr grey and those over it light (thr -999: all alike). */
static void hist_draw(ui *u, const float *bins, float x, float y, float w, float h, double thr, int on, int gate)
{
    ui_box(u, x, y, w, h, 2, UK(u, K_WELL), UK(u, K_EDGE));
    float mx = 0;
    for (int b = 0; b < HIST_BINS; b++) mx = fmaxf(mx, sqrtf(bins[b]));
    if (mx <= 0) return;
    float iw = w - 2, ih = h - 3;
    for (int b = 0; b < HIST_BINS; b++) {
        float x0 = roundf(x + 1 + iw * b / HIST_BINS), x1 = roundf(x + 1 + iw * (b + 1) / HIST_BINS);
        float bh = sqrtf(bins[b]) / mx * ih;
        if (bh <= 0) continue;
        int pause = HIST_LO + b < thr;
        uint32_t c = gate || pause ? UK(u, K_DIM) : UK(u, K_TEXT);
        float al = gate ? (on ? 0.6f : 0.4f) : pause ? 0.45f : 0.55f;
        ui_rect_a(u, x0, y + h - 1 - bh, fmaxf(1, x1 - x0 - 1), bh, c, al);
    }
}

static float hist_x(float x, float w, double db) { return x + 1 + (w - 2) * (float)((db - HIST_LO) / (HIST_HI - HIST_LO)); }

/* Split and Clean keep their contents need tall; in a shorter panel they scroll (the wheel),
 * and a bar shows it. */
static float low_offset(review *s, int k, float h)
{
    float *sc = k ? &s->clean_scroll : &s->low_scroll;
    float most = s->low_need[k] > h ? s->low_need[k] - h : 0;
    if (*sc > most) *sc = most;
    if (*sc < 0) *sc = 0;
    return -*sc;
}

static void low_bar(ui *u, const review *s, int k, float x, float top, float y, float w, float h)
{
    float need = s->low_need[k], sc = k ? s->clean_scroll : s->low_scroll, vh = y + h - 2 - top;
    float most = need > vh ? need - vh : 0;
    if (most <= 0) return;
    float th = vh * vh / (vh + most);
    ui_rrect_a(u, x + w - 6, top + 2 + (vh - 4 - th) * sc / most, 3, th, 1.5f, UK(u, K_DIM), 0.6f);
}

static void draw_split(app *a, review *s, float x, float y, float w, float h, int tabbed)
{
    ui *u = &a->ui;
    float top = tabbed ? ui_panel(u, x, y, w, h, NULL, NULL) : ui_panel(u, x, y, w, h, "Split", NULL);
    ui_hit(u, x, y, w, h, VH_PANEL, 0);
    if (!tabbed) keep_button(a, x + w - 6, y + UI_STRIP / 2.0f, split_is_start(a, s), VH_SPLIT_KEEP);
    const split_params *p = s->confirm == CF_RESPLIT ? &s->sp_ask : &s->sp;
    memcpy(s->low_r[0], (float[4]){ x, top, w, y + h - 1 - top }, sizeof s->low_r[0]);
    /* the contents: the slider, the knobs, the two switches, the levels and their legend, the count */
    float need = 10 + 14 + 10 + 36 + 32 + 8 + 1 + 4 + 44 + 4 + 1 + 8 + 14 + 5 + 64 + 14 + 22 + 10 + 14 + 8;
    s->low_need[0] = need;
    if (s->confirm == CF_RESPLIT) s->low_scroll = need;  /* the question about hand cuts is at the bottom: in view */
    float avail = y + h - 1 - top, off = low_offset(s, 0, avail), stretch = avail > need ? avail - need : 0;
    ui_clip(u, x + 1, top, w - 2, avail);
    int first_hit = u->n_hits;
    float lx = x + 10, iw = w - 20, cy = top + off + 10;
    draw_scale(u, s, p, lx, cy + 7, iw);
    cy += 14 + 10;
    {
        char v1[32], v2[32], v3[32];
        snprintf(v1, sizeof v1, "%.1f s", p->pause_longer_than_s);
        snprintf(v2, sizeof v2, MINUS "%.0f dB", p->quieter_than_db);
        snprintf(v3, sizeof v3, "%.0f s", p->shortest_note_s);
        float cw = iw / 3;
        knob_block(u, lx + cw * 0.5f, cy, 36, (float)((p->pause_longer_than_s - 0.5) / 9.5), 19, KN_PAUSE, v1, "Pause",
                   "Pause length: longer pauses start a new note \xC2\xB7 drag or turn; double-click: starting value");
        knob_block(u, lx + cw * 1.5f, cy, 36, (float)((60 - p->quieter_than_db) / 50), 25, KN_QUIET, v2, "Quiet below",
                   "How far under the speech a pause is (on a hissy tape: between hiss and speech) \xC2\xB7 drag or turn; double-click: starting value");
        knob_block(u, lx + cw * 2.5f, cy, 36, (float)(p->shortest_note_s / 30), 30, KN_SHORTEST, v3, "Shortest",
                   "A stretch of sound shorter than this joins its neighbour, so nothing is left out \xC2\xB7 drag or turn; double-click: starting value");
        cy += 36 + 32 + 8;
    }
    ui_rect(u, lx, cy, iw, 1, c_line(u));
    cy += 1 + 4;
    ui_toggle(u, lx, cy + 11, "trim silence at both ends", NULL, p->trim_ends, 0, VH_SPLIT_OPT, 0);
    ui_toggle(u, lx, cy + 22 + 11, "do not cut, keep the side as one note", NULL, p->no_split, 0, VH_SPLIT_OPT, 1);
    cy += 44 + 4;
    ui_rect(u, lx, cy, iw, 1, c_line(u));
    cy += 1 + 8 + stretch * 0.5f;

    /* the levels of the side's 20 ms frames, with where the hiss, the pause threshold and the speech
     * sit; their readings in a legend under it, apart, so they never run into each other */
    ui_str(u, f_cap(), lx, cy + 7, "Levels of this side", UK(u, K_DIM));
    ui_str_r(u, f_hint(), lx + iw, cy + 7, "frames of 20 ms", UK(u, K_DIM));
    cy += 14 + 5;
    double thr = s->have_lv ? split_threshold_db(s->hiss_db, s->speech_db, p->quieter_than_db) : -999;
    hist_draw(u, s->hist_lv, lx, cy, iw, 64, thr, 1, 0);
    if (s->have_lv) {
        ui_rect(u, roundf(hist_x(lx, iw, s->hiss_db)) - 1, cy + 1, 2, 62, UK(u, K_DIM));
        ui_rect(u, roundf(hist_x(lx, iw, thr)) - 1, cy + 1, 2, 62, UK(u, K_ACCENT));
        ui_rect(u, roundf(hist_x(lx, iw, s->speech_db)) - 1, cy + 1, 2, 62, UK(u, K_TEXT));
    }
    ui_hit(u, lx, cy, iw, 64, VH_GRAPH, 2);
    ui_tip(u, tip_c(u, "How often each level comes in the side (speech band, frames of 20 ms). Under the %A line counts as "
                       "a pause; Quiet below moves it"));
    cy += 64 + 2;
    static const char *const sc[5] = { MINUS "90", MINUS "70", MINUS "50", MINUS "30", MINUS "10 dB" };
    for (int k = 0; k < 5; k++) {
        float sx = lx + iw * k / 4.0f;
        if (k == 0) ui_str(u, f_ax(), sx, cy + 6, sc[k], UK(u, K_FAINT));
        else if (k == 4) ui_str_r(u, f_ax(), sx, cy + 6, sc[k], UK(u, K_FAINT));
        else ui_str_c(u, f_ax(), sx, cy + 6, sc[k], UK(u, K_FAINT));
    }
    cy += 12 + 6;
    {
        char hv[16], pv[16], sv[16];
        fmt_db(hv, sizeof hv, s->have_lv ? s->hiss_db : -200, 0);
        fmt_db(pv, sizeof pv, s->have_lv ? thr : -200, 0);
        fmt_db(sv, sizeof sv, s->have_lv ? s->speech_db : -200, 0);
        const char *nm[3] = { "hiss", "pause", "speech" }, *vals[3] = { hv, pv, sv };
        uint32_t sw[3] = { UK(u, K_DIM), UK(u, K_ACCENT), UK(u, K_TEXT) }, vc[3] = { UK(u, K_TEXT), c_lit(u), UK(u, K_TEXT) };
        ui_font b = f_hint(), m = f_mono(11.5f);
        for (int k = 0; k < 3; k++) {
            float wk = 8 + 5 + ui_str_w(u, b, nm[k]) + 5 + ui_str_w(u, m, vals[k]);
            float bx = k == 0 ? lx : k == 1 ? lx + (iw - wk) / 2 : lx + iw - wk;
            ui_rect(u, bx, cy + 7 - 4, 8, 8, sw[k]);
            bx += 13;
            bx += ui_str(u, b, bx, cy + 7, nm[k], UK(u, K_DIM)) + 5;
            ui_str(u, m, bx, cy + 7, vals[k], vc[k]);
        }
    }
    cy += 14 + stretch * 0.5f + 10;
    if (s->confirm == CF_RESPLIT) {
        float rr = x + w - 8;
        rr -= ui_hb(u, rr, cy + 7, "Keep my cuts", UK(u, K_DIM), VH_RESPLIT, 0) + 6;
        rr -= ui_hb(u, rr, cy + 7, "Split again", UK(u, K_ACCENT), VH_RESPLIT, 1) + 6;
        ui_str_fit(u, f_hint(), lx, cy + 7, rr - lx, "your cuts will go", UK(u, K_ORANGE));
    } else {
        char note[64], sh[48] = "";
        int cuts = 0;
        for (int i = 0; i < s->n_notes; i++) cuts += is_cut(s, i);
        if (s->sp.no_split) snprintf(note, sizeof note, "no cuts");
        else snprintf(note, sizeof note, "%d %s" DOT "%d %s", cuts, cuts == 1 ? "cut" : "cuts", s->n_notes,
                      s->n_notes == 1 ? "note" : "notes");
        ui_str(u, f_hint(), lx, cy + 7, note, UK(u, K_DIM));
        if (s->n_notes) {
            int64_t m = INT64_MAX;
            for (int i = 0; i < s->n_notes; i++) m = s->notes[i].b - s->notes[i].a < m ? s->notes[i].b - s->notes[i].a : m;
            char l[16];
            fmt_mmss(l, sizeof l, secs(s, m));
            snprintf(sh, sizeof sh, "shortest note %s", l);
            ui_str_r(u, f_hint(), lx + iw, cy + 7, sh, UK(u, K_DIM));
        }
    }
    ui_unclip(u);
    ui_hits_clip(u, first_hit, x, top, w, avail);
    low_bar(u, s, 0, x, top, y, w, h);
}

/* ---- the analyser at the line ---- */

static fft_plan spec_plan;              /* the UI thread's */
static int spec_plan_ok;

/* The power spectrum of SPEC_N samples of a WAV around frame at (of len frames). */
static int read_spectrum(const char *path, int64_t at, int64_t len, float *out)
{
    if (!spec_plan_ok) spec_plan_ok = fft_plan_init(&spec_plan, SPEC_N) == TC_OK ? 1 : -1;
    if (spec_plan_ok < 0 || len <= 0) return 0;
    int64_t a0 = at - SPEC_N / 2;
    if (a0 > len - SPEC_N) a0 = len - SPEC_N;
    if (a0 < 0) a0 = 0;
    float *x;
    int64_t n;
    int sr;
    if (wav_read_range(path, a0, a0 + SPEC_N, &x, &n, &sr) != TC_OK) return 0;
    static float buf[SPEC_N], re[SPEC_N], im[SPEC_N];
    for (int i = 0; i < SPEC_N; i++) buf[i] = i < n ? x[i] : 0;
    free(x);
    fft_power(&spec_plan, buf, re, im, out);
    return 1;
}

/* The selected note's cleaned copy when it is ready (and the line is in the note), else NULL. */
static rv_prev *line_preview(review *s, int64_t at)
{
    if (!s->n_notes || !clean_enabled(&s->cs)) return NULL;
    const rv_note *n = &s->notes[s->sel];
    rv_prev *p = find_preview(s, n->a, n->b);
    return p && p->state == 2 && !p->moving && at >= n->a && at < n->b ? p : NULL;
}

/* The two spectra at the line, read again only when the line or the cleaned copy changed. */
static void spectrum_update(review *s)
{
    int64_t at = line_at(s);
    rv_prev *p = line_preview(s, at);
    int pid = p ? p->id : 0;
    if (at == s->sp_at && pid == s->sp_prev) return;
    s->sp_at = at;
    s->sp_prev = pid;
    s->sp_have_orig = read_spectrum(s->orig, at, s->n, s->sp_orig);
    s->sp_have_clean = 0;
    if (p) {
        const rv_note *n = &s->notes[s->sel];
        int64_t pos = (int64_t)((double)(at - n->a) * (double)p->frames / (double)(n->b - n->a));
        s->sp_have_clean = read_spectrum(p->path, pos, p->frames, s->sp_clean);
    }
}

/* A spectrum's level (dB) over [f0, f1): the mean power of the bins in it, or between the two
 * nearest where no bin falls in it. */
static float spec_db(const float *pw, double f0, double f1, double bin_hz)
{
    int b0 = (int)ceil(f0 / bin_hz), b1 = (int)floor(f1 / bin_hz);
    if (b1 > SPEC_BINS - 1) b1 = SPEC_BINS - 1;
    double v;
    if (b1 >= b0) {
        v = 0;
        for (int b = b0; b <= b1; b++) v += pw[b];
        v /= b1 - b0 + 1;
    } else {
        double fb = sqrt(f0 * f1) / bin_hz;
        int i = (int)fb;
        if (i >= SPEC_BINS - 1) i = SPEC_BINS - 2;
        double t = fb - i;
        v = pw[i] * (1 - t) + pw[i + 1] * t;
    }
    return v > 1e-20 ? (float)(10 * log10(v)) : -200;
}

/* Frequency on a log axis from 20 Hz to the top of the side's band. */
static double f_top(const review *s) { return s->sr > 0 && s->sr / 2.0 < 24000 ? s->sr / 2.0 : 24000; }
static double f_at(const review *s, float t) { return 20 * pow(f_top(s) / 20, t); }
static float f_x(const review *s, double f) { return (float)(log(f / 20) / log(f_top(s) / 20)); }

static void draw_spectrum(app *a, review *s, float x, float y, float w, float h, int tabbed)
{
    ui *u = &a->ui;
    spectrum_update(s);
    char meta[64], at[16];
    fmt_mmss(at, sizeof at, secs(s, line_at(s)));
    snprintf(meta, sizeof meta, "at %s" DOT "%d-point FFT", at, SPEC_N);
    float after = 0;
    float top = tabbed ? ui_panel(u, x, y, w, h, NULL, NULL) : panel_head(u, x, y, w, h, "Spectrum", meta, &after);
    ui_hit(u, x, y, w, h, VH_PANEL, 0);
    const char *what = s->sp_have_clean ? "original + cleaned" : "original";
    /* what is drawn, at the right of the strip where it fits (the legend says it too) */
    if (!tabbed) {
        if (x + w - 10 - ui_str_w(u, f_hint(), what) >= after + 12)
            ui_str_r(u, f_hint(), x + w - 10, y + UI_STRIP / 2.0f + 0.5f, what, UK(u, K_DIM));
    } else {
        ui_str(u, f_hint(), x + 10, top + 10, meta, UK(u, K_DIM));
        ui_str_r(u, f_hint(), x + w - 10, top + 10, what, UK(u, K_DIM));
        top += 18;
    }
    /* the plot, its scales, the legend and the hum under it; a short panel makes the plot smaller,
     * its margins thinner, then leaves out the hum's line, and the legend only when even then the
     * plot would be too small */
    ui_font lf = f_hint();
    const char *nm[5] = { "original", "cleaned", "hiss floor", NULL, "speech band" };
    char hum[32];
    snprintf(hum, sizeof hum, "hum %d Hz " TIMES "5", s->hum ? s->hum : 50);
    nm[3] = hum;
    int rows = 1;
    float rx = x + 10;
    for (int k = 0; k < 5; k++) {               /* the legend's rows, as it is laid out below */
        if (k == 3 && !s->hum) continue;
        float wk = 12 + 4 + ui_str_w(u, lf, nm[k]);
        if (rx + wk > x + w - 8) { rx = x + 10; rows++; }
        rx += wk + 12;
    }
    const float ph_min = 24, below[3] = { 52 + 16.0f * (rows - 1), 32 + 16.0f * (rows - 1), 16 };
    int show = 2;                               /* 0 legend and hum line, 1 legend, 2 the scale only */
    float pad = 8;
    for (int k = 0; k < 2 && show == 2; k++)
        for (float m = 8; m >= 4; m -= 4)
            if (y + h - 1 - top - 2 * m - below[k] >= ph_min) {
                show = k;
                pad = m;
                break;
            }
    float px = x + 36, pw = w - 36 - 10, py = top + pad;
    float ph = y + h - 1 - pad - below[show] - py;
    if (ph < 20) ph = 20;
    ui_box(u, px, py, pw, ph, 0, UK(u, K_WELL), UK(u, K_EDGE));
    const double lo = -120, hi = -20, bin_hz = (double)s->sr / SPEC_N;
#define SY(db) (py + ph * (1 - (float)(((db) - lo) / (hi - lo))))
    ui_clip(u, px + 1, py + 1, pw - 2, ph - 2);
    static const int fl[9] = { 50, 100, 200, 500, 1000, 2000, 5000, 10000, 20000 };
    for (int k = 0; k < 9; k++)
        if (fl[k] < f_top(s)) ui_rect_a(u, roundf(px + pw * f_x(s, fl[k])), py, 1, ph, 0xFFFFFF, 0.06f);
    for (int db = -100; db < hi; db += 20) ui_rect_a(u, px, roundf(SY(db)), pw, 1, 0xFFFFFF, 0.06f);
    /* the speech band */
    float b0 = px + pw * f_x(s, 300), b1 = px + pw * f_x(s, 3400);
    ui_rect_a(u, b0, py + 1, b1 - b0, ph - 2, c_cyan(u), 0.07f);
    enum { NP = 600 };
    static float xs[NP], ys[NP];
    int np = (int)pw - 2 > NP ? NP : (int)pw - 2;
    if (np < 2) np = 2;
    if (s->sp_have_orig) {
        for (int i = 0; i < np; i++) {
            float t0 = (float)i / np, t1 = (float)(i + 1) / np;
            xs[i] = px + 1 + (pw - 2) * (t0 + t1) / 2;
            ys[i] = SY(fmax(lo - 5, spec_db(s->sp_orig, f_at(s, t0), f_at(s, t1), bin_hz)));
        }
        ui_area(u, xs, ys, np, py + ph, UK(u, K_DIM), 0.16f);
        ui_polyline(u, xs, ys, np, 1.2f, ui_mix(UK(u, K_DIM), UK(u, K_TEXT), 0.4f), 0.75f);
    }
    if (s->sp_have_clean) {
        for (int i = 0; i < np; i++) {
            float t0 = (float)i / np, t1 = (float)(i + 1) / np;
            ys[i] = SY(fmax(lo - 5, spec_db(s->sp_clean, f_at(s, t0), f_at(s, t1), bin_hz)));
        }
        ui_polyline(u, xs, ys, np, 1.2f, c_lit(u), 1);
    }
    if (s->hiss_pw) {               /* the hiss floor: the quietest stretches of the side */
        int nh = np / 3 > 2 ? np / 3 : 2;
        for (int i = 0; i < nh; i++) {
            float t0 = (float)i / nh, t1 = (float)(i + 1) / nh;
            ys[i] = SY(fmax(lo - 5, spec_db(s->hiss_pw, f_at(s, t0), f_at(s, t1), bin_hz)));
            xs[i] = px + 1 + (pw - 2) * (t0 + t1) / 2;
        }
        ui_dashed_poly(u, xs, ys, nh, 1.2f, 3, 3, c_cyan(u), 0.85f);
    }
    if (s->hum)
        for (int k = 1; k <= 5; k++)
            if (s->hum * k < f_top(s)) {
                float hx = roundf(px + pw * f_x(s, s->hum * k)) + 0.5f;
                ui_dashed(u, hx, py + 1, hx, py + ph - 1, 1, 2, 2, UK(u, K_YELLOW), 0.55f);
            }
    if (!s->sp_have_orig) ui_str_c(u, f_hint(), px + pw / 2, py + ph / 2, DASH, UK(u, K_DIM));
    ui_unclip(u);
    ui_hit(u, px, py, pw, ph, VH_GRAPH, 3);
    ui_tip(u, tip_c(u, "The sound at the %L line (4096 samples): grey the original, %A the cleaned copy of the note; "
                       "dashed %L the hiss of the side, upright yellow dashes its mains hum; shaded the band of speech"));
    int dstep = 20;                             /* a short plot: fewer dB labels, so they do not overlap */
    while (ph * dstep / (hi - lo) < 11 && dstep < 80) dstep += 20;
    for (int db = -100; db < hi; db += dstep) {
        char t[16];
        fmt_db(t, sizeof t, db, 0);
        ui_str_r(u, f_ax(), px - 4, SY(db), t, UK(u, K_FAINT));
    }
#undef SY
    float last = -1e9f;
    for (int k = 0; k < 9; k++) {
        if (fl[k] >= f_top(s)) continue;
        char t[16];
        if (fl[k] >= 1000) snprintf(t, sizeof t, "%dk", fl[k] / 1000);
        else snprintf(t, sizeof t, "%d", fl[k]);
        float tw = ui_str_w(u, f_ax(), t), tx = px + pw * f_x(s, fl[k]) - tw / 2;
        if (tx < last + 4) continue;
        ui_str(u, f_ax(), tx, py + ph + 8, t, UK(u, K_FAINT));
        last = tx + tw;
    }
    /* the legend, and what was found of the hum */
    float ly = py + ph + 16 + 9, lx = x + 10;
    if (show < 2) {
        ui_font f = lf;
        for (int k = 0; k < 5; k++) {
            if (k == 3 && !s->hum) continue;
            float wk = 12 + 4 + ui_str_w(u, f, nm[k]);
            if (lx + wk > x + w - 8) { lx = x + 10; ly += 16; }
            if (k == 0) ui_rect(u, lx, ly - 4, 8, 8, ui_mix(UK(u, K_DIM), UK(u, K_TEXT), 0.4f));
            else if (k == 1) ui_rect(u, lx, ly - 4, 8, 8, c_lit(u));
            else if (k == 2) ui_dashed(u, lx, ly, lx + 12, ly, 1.5f, 3, 2, c_cyan(u), 1);
            else if (k == 3) ui_dashed(u, lx + 4, ly - 5, lx + 4, ly + 5, 1.5f, 2, 2, UK(u, K_YELLOW), 1);
            else ui_rect_a(u, lx, ly - 4, 8, 8, c_cyan(u), 0.3f);
            ui_str(u, f, lx + (k == 2 ? 16 : 12), ly, nm[k], UK(u, K_TEXT));
            lx += wk + 12;
        }
        ly += 18;
        char line[160];
        if (show == 0 && s->hum) {
            int harm = 0;
            float most = -200;
            for (int k = 0; k < 5; k++) {
                if (k > 0 && s->hum_over[k] >= 6) harm++;
                most = fmaxf(most, s->hum_over[k]);
            }
            if (most >= 6)
                snprintf(line, sizeof line, "Hum found: %d Hz" "\x01" " and %d harmonic%s, up to %.0f dB over the hiss", s->hum, harm,
                         harm == 1 ? "" : "s", most);
            else snprintf(line, sizeof line, "Hum found: %d Hz" "\x01", s->hum);
            char *cut = strchr(line, '\x01');
            *cut = 0;
            ui_circle(u, x + 13, ly, 3, UK(u, K_YELLOW));
            float hw = ui_str(u, f, x + 20, ly, line, UK(u, K_YELLOW));
            ui_str_fit(u, f, x + 20 + hw, ly, x + w - 10 - (x + 20 + hw), cut + 1, UK(u, K_DIM));
        } else if (show == 0) {
            ui_str_fit(u, f, x + 10, ly, w - 20, "No mains hum found on this side", UK(u, K_DIM));
        }
    }
}

/* ---- the Clean rack ---- */

/* The volume tool's gain over the side, worked out again when the notes or its target changed. */
static void vol_update(review *s)
{
    if (!s->have_ms) return;
    uint64_t key = 1469598103934665603ull;
#define MIX(v) (key = (key ^ (uint64_t)(v)) * 1099511628211ull)
    MIX(llround(s->cs.level_db * 10));
    MIX(vh_key_of(&s->cs));
    MIX(s->vh_gen);
    MIX(s->n_notes);
    for (int i = 0; i < s->n_notes; i++) {
        MIX(s->notes[i].a);
        MIX(s->notes[i].b);
    }
#undef MIX
    if (key == s->vol_key && s->vol_db) return;
    float *g = realloc(s->vol_db, (size_t)s->ms.nf * sizeof *g);
    if (!g) return;
    s->vol_db = g;
    s->vol_n = s->ms.nf;
    s->vol_key = key;
    for (int64_t k = 0; k < s->vol_n; k++) g[k] = NAN;
    /* each note is cleaned by itself, so its gain is worked out over it alone, with the export's
     * judgement of it (hiss alone or not); a note not judged yet is left out until it is */
    uint64_t hk = vh_key_of(&s->cs);
    for (int i = 0; i < s->n_notes; i++) {
        int64_t f0 = s->notes[i].a / s->ms.fl, f1 = (s->notes[i].b + s->ms.fl - 1) / s->ms.fl;
        if (f1 > s->vol_n) f1 = s->vol_n;
        int hiss = vh_find(s, s->notes[i].a, s->notes[i].b, hk);
        if (hiss < 0) s->vh_need = 1;
        else if (f1 > f0)
            dsp_level_gain_db(s->ms.ms + f0, s->ms.pk + f0, f1 - f0, s->ms.fl, s->sr, s->cs.level_db, hiss, g + f0);
    }
}

/* A tool's graph in its well: what it does, from its own maths or from the side. Its caption. */
static void tool_graph(ui *u, review *s, int kind, float gx, float gy, float gw, float gh, int on, char *cap, size_t ncap)
{
    cap[0] = 0;
    ui_box(u, gx, gy, gw, gh, 0, UK(u, K_WELL), UK(u, K_EDGE));
    /* the graphs that say something in words keep a band of their own at the top for it: the words
     * never sit on the curve */
    float band = kind == G_HISS || kind == G_HUM || kind == G_CLICKS || kind == G_GATE || kind == G_VOLUME ? 13 : 0;
    float ix = gx + 1, iy = gy + 1 + band, iw = gw - 2, ih = gh - 2 - band;
    if (band) ui_rect(u, ix, iy - 1, iw, 1, UK(u, K_ROWLINE));
    uint32_t col = on ? c_lit(u) : UK(u, K_DIM);
    enum { NP = 160 };
    float xs[NP], ys[NP];
    int np = (int)iw > NP ? NP : (int)iw;
    if (np < 2) np = 2;
    ui_clip(u, ix, iy, iw, ih);
    if (kind != G_CLICKS && kind != G_VOLUME && kind != G_GATE)
        for (int f = 100; f <= 10000; f *= 10) ui_rect_a(u, roundf(ix + iw * f_x(s, f)), iy, 1, ih, 0xFFFFFF, 0.05f);
    switch (kind) {
    case G_HISS: {
        if (!s->hiss_pw) {
            snprintf(cap, ncap, s->side_state == 1 ? "measuring" ELLIPSIS : DASH);
            break;
        }
        double bin_hz = (double)s->sr / SPEC_N, top = -200;
        float db[NP];
        for (int i = 0; i < np; i++) {
            float t0 = (float)i / np, t1 = (float)(i + 1) / np;
            db[i] = spec_db(s->hiss_pw, f_at(s, t0), f_at(s, t1), bin_hz);
            if (f_at(s, t0) > 60) top = fmax(top, db[i]);
            xs[i] = ix + iw * (t0 + t1) / 2;
        }
        double hi = top + 4, lo = hi - 45, cut = dsp_hiss_floor_db(s->cs.hiss_strength);
        for (int i = 0; i < np; i++) ys[i] = iy + ih * (1 - (float)((fmax(lo - 5, db[i]) - lo) / (hi - lo)));
        ui_area(u, xs, ys, np, iy + ih, UK(u, K_DIM), 0.16f);
        ui_polyline(u, xs, ys, np, 1, ui_mix(UK(u, K_DIM), UK(u, K_TEXT), 0.4f), 0.7f);
        for (int i = 0; i < np; i++) ys[i] = iy + ih * (1 - (float)((fmax(lo - 5, db[i] + cut) - lo) / (hi - lo)));
        ui_polyline(u, xs, ys, np, 1.4f, col, 1);
        char cv[16];
        fmt_db(cv, sizeof cv, cut, 0);                  /* 0 at none, not "-0" */
        snprintf(cap, ncap, "%s dB under the hiss", cv);
        break;
    }
    case G_HUM: case G_LOWCUT: case G_HIGHCUT: case G_CLARITY: {
        int curve = kind == G_HUM ? CURVE_HUM : kind == G_LOWCUT ? CURVE_LOWCUT : kind == G_HIGHCUT ? CURVE_HIGHCUT : CURVE_CLARITY;
        const double lo = -30, hi = 6;
        float y0 = roundf(iy + ih * (1 - (float)((0 - lo) / (hi - lo))));
        ui_rect_a(u, ix, y0, iw, 1, 0xFFFFFF, 0.12f);
        for (int i = 0; i < np; i++) {
            float t = (float)i / (np - 1);
            xs[i] = ix + iw * t;
            double d = clean_curve_db(curve, &s->cs, f_at(s, t), s->sr);
            ys[i] = fminf(iy + ih + 2, iy + ih * (1 - (float)((fmax(lo - 5, d) - lo) / (hi - lo))));
        }
        ui_area(u, xs, ys, np, y0, on ? UK(u, K_ACCENT) : UK(u, K_DIM), on ? 0.14f : 0.08f);
        ui_polyline(u, xs, ys, np, 1.4f, col, on ? 1 : 0.75f);
        if (kind == G_HUM) snprintf(cap, ncap, s->hum ? "%d Hz found" : "no hum found", s->hum);
        break;
    }
    case G_CLICKS: {
        ui_rect_a(u, ix, roundf(iy + ih / 2), iw, 1, 0xFFFFFF, 0.05f);
        int ready = s->clicks_state == 2 && s->clicks_strength == s->cs.click_strength;
        if (ready || s->clicks_state == 1)
            for (int64_t k = 0; k < s->nclicks && s->n > 0; k++) {
                float cx = ix + iw * (float)((double)s->clicks[k] / (double)s->n);
                ui_rect_a(u, roundf(cx), iy + ih * 0.2f, 1.5f, ih * 0.6f, col, ready ? (on ? 1 : 0.75f) : 0.3f);
            }
        if (ready) {
            if (s->nclicks) snprintf(cap, ncap, "%lld found on the side", (long long)s->nclicks);
            else snprintf(cap, ncap, "none found on the side");
        } else {
            snprintf(cap, ncap, s->clicks_state == 1 ? "finding" ELLIPSIS : DASH);
        }
        break;
    }
    case G_GATE: {
        ui_unclip(u);
        double open = s->have_ms && s->all.floor_db > -199 ? s->all.floor_db + DSP_GATE_OPEN_DB : -999;
        hist_draw(u, s->hist_ms, gx, iy - 1, gw, ih + 2, -999, on, 1);
        ui_clip(u, ix, iy, iw, ih);
        if (open > -999) {
            ui_rect(u, roundf(hist_x(gx, gw, open)), iy, 1, ih, on ? c_lit(u) : UK(u, K_DIM));
            char d[16];
            fmt_db(d, sizeof d, open, 0);
            snprintf(cap, ncap, "opens at %s dB", d);
        } else {
            snprintf(cap, ncap, DASH);
        }
        break;
    }
    case G_VOLUME: {
        vol_update(s);
        if (!s->vol_db || s->vol_n <= 0) {
            snprintf(cap, ncap, DASH);
            break;
        }
        float gmin = 0, gmax = 0;
        for (int64_t k = 0; k < s->vol_n; k++)
            if (!isnan(s->vol_db[k])) {
                gmin = fminf(gmin, s->vol_db[k]);
                gmax = fmaxf(gmax, s->vol_db[k]);
            }
        double lo = gmin - 3, hi = gmax + 3;
        float y0 = roundf(iy + ih * (1 - (float)((0 - lo) / (hi - lo))));
        ui_rect_a(u, ix, y0, iw, 1, 0xFFFFFF, 0.12f);
        int n = 0;
        for (int i = 0; i <= np; i++) {
            int ok = 0;
            if (i < np) {
                int64_t k0 = (int64_t)((double)i / np * s->vol_n), k1 = (int64_t)((double)(i + 1) / np * s->vol_n);
                double sum = 0;
                int cnt = 0;
                for (int64_t k = k0; k < k1 || (k == k0 && k < s->vol_n); k++)
                    if (!isnan(s->vol_db[k])) { sum += s->vol_db[k]; cnt++; }
                if (cnt) {
                    xs[n] = ix + iw * (i + 0.5f) / np;
                    ys[n] = iy + ih * (1 - (float)((sum / cnt - lo) / (hi - lo)));
                    n++;
                    ok = 1;
                }
            }
            if (!ok && n) {
                if (n == 1) { xs[1] = xs[0] + 1; ys[1] = ys[0]; n = 2; }
                ui_polyline(u, xs, ys, n, 1.3f, col, 1);
                n = 0;
            }
        }
        snprintf(cap, ncap, "gain over the side");
        break;
    }
    default: break;
    }
    ui_unclip(u);
    if (cap[0] && band) {
        ui_font f = ui_f(T_SANS, 10.5f);
        ui_clip(u, ix, gy + 1, iw, band - 1);
        ui_str_r(u, f, gx + gw - 5, gy + 1 + band / 2.0f, cap, kind == G_HUM && s->hum ? UK(u, K_YELLOW) : UK(u, K_DIM));
        ui_unclip(u);
    }
}

typedef struct {
    const char *name, *sub;
    int on, steps, arg, sw;
    float pos;
    char value[24];
    const char *tip, *sw_tip;
} tool_row;

static void tool_rows(review *s, tool_row *t)
{
    const clean_settings *c = &s->cs;
    t[G_HISS] = (tool_row){ "Hiss", "steady hiss", c->hiss_on, 20, KN_STRENGTH, VH_HISS, c->hiss_strength / 100.0f, "",
                            "More takes away more hiss, and some of the voice \xC2\xB7 drag or turn; double-click: starting value",
                            "Tape hiss removal on or off" };
    snprintf(t[G_HISS].value, sizeof t[0].value, "%d %%", c->hiss_strength);
    t[G_HUM] = (tool_row){ "Hum", "mains buzz", c->hum_on, (CLEAN_HUM_MAX - CLEAN_HUM_MIN) / CLEAN_HUM_STEP, KN_HUM,
                           VH_HUM, knob_pos(c->hum_strength, CLEAN_HUM_MIN, CLEAN_HUM_MAX), "",
                           "How fully the mains hum is taken out \xC2\xB7 drag or turn; double-click: starting value",
                           s->hum == 50 ? "Mains hum removal on or off \xC2\xB7 found 50 Hz hum on this side"
                           : s->hum == 60 ? "Mains hum removal on or off \xC2\xB7 found 60 Hz hum on this side"
                                          : "Mains hum removal on or off" };
    snprintf(t[G_HUM].value, sizeof t[0].value, "%d %%", c->hum_strength);
    t[G_CLICKS] = (tool_row){ "Clicks", "pops, ticks", c->click_on, (CLEAN_CLICK_MAX - CLEAN_CLICK_MIN) / CLEAN_CLICK_STEP,
                              KN_CLICK, VH_CLICK, knob_pos(c->click_strength, CLEAN_CLICK_MIN, CLEAN_CLICK_MAX), "",
                              "Mends clicks and pops; more is stronger, and may touch the voice \xC2\xB7 drag or turn; double-click: starting value",
                              "Click and pop removal on or off" };
    snprintf(t[G_CLICKS].value, sizeof t[0].value, "%d %%", c->click_strength);
    t[G_GATE] = (tool_row){ "Gate", "quiets gaps", c->gate_on, (int)((CLEAN_GATE_MAX - CLEAN_GATE_MIN) / CLEAN_GATE_STEP), KN_GATE,
                            VH_GATE, knob_pos(c->gate_db, CLEAN_GATE_MIN, CLEAN_GATE_MAX), "",
                            "How far the quiet between the words is turned down \xC2\xB7 drag or turn; double-click: starting value",
                            "Gate on or off" };
    {
        char gv[16];
        fmt_db(gv, sizeof gv, -c->gate_db, 0);          /* 0 at none, not "-0" */
        snprintf(t[G_GATE].value, sizeof t[0].value, "%s dB", gv);
    }
    t[G_LOWCUT] = (tool_row){ "Low cut", "deep rumble", c->lowcut_on, (CLEAN_LOWCUT_MAX - CLEAN_LOWCUT_MIN) / CLEAN_LOWCUT_STEP,
                              KN_LOWCUT, VH_LOWCUT, knob_pos(c->lowcut_hz, CLEAN_LOWCUT_MIN, CLEAN_LOWCUT_MAX), "",
                              "Takes away rumble below this pitch \xC2\xB7 drag or turn; double-click: starting value",
                              "Low cut on or off" };
    snprintf(t[G_LOWCUT].value, sizeof t[0].value, "%d Hz", c->lowcut_hz);
    t[G_HIGHCUT] = (tool_row){ "High cut", "top-end hiss", c->highcut_on, (CLEAN_HIGHCUT_MAX - CLEAN_HIGHCUT_MIN) / CLEAN_HIGHCUT_STEP,
                               KN_HIGHCUT, VH_HIGHCUT, knob_pos(c->highcut_hz, CLEAN_HIGHCUT_MIN, CLEAN_HIGHCUT_MAX), "",
                               "Takes away hiss above this pitch \xC2\xB7 drag or turn; double-click: starting value",
                               "High cut on or off" };
    snprintf(t[G_HIGHCUT].value, sizeof t[0].value, "%.1f kHz", c->highcut_hz / 1000.0);
    t[G_CLARITY] = (tool_row){ "Clarity", "clearer voices", c->clarity_on, (int)((CLEAN_CLARITY_MAX - CLEAN_CLARITY_MIN) / CLEAN_CLARITY_STEP),
                               KN_CLARITY, VH_CLARITY, knob_pos(c->clarity_db, CLEAN_CLARITY_MIN, CLEAN_CLARITY_MAX), "",
                               "Lifts the part of the sound that makes words clear \xC2\xB7 drag or turn; double-click: starting value",
                               "Voice clarity on or off" };
    snprintf(t[G_CLARITY].value, sizeof t[0].value, "+%.1f dB", c->clarity_db);
    t[G_VOLUME] = (tool_row){ "Loudness", "evens it out", c->level_on, (int)((CLEAN_LEVEL_MAX - CLEAN_LEVEL_MIN) / CLEAN_LEVEL_STEP),
                              KN_LEVEL, VH_EVEN, knob_pos(c->level_db, CLEAN_LEVEL_MIN, CLEAN_LEVEL_MAX), "",
                              "How loud the speech is made \xC2\xB7 drag or turn; double-click: starting value",
                              "Loudness: evens out quiet and loud speech, on or off" };
    snprintf(t[G_VOLUME].value, sizeof t[0].value, MINUS "%.0f dB", -c->level_db);
}

/* One tool of the rack: its light, its name and what it is, its knob, its value, its graph. */
static void draw_tool(app *a, review *s, const tool_row *t, int kind, float x, float y, float w, float h)
{
    ui *u = &a->ui;
    if (t->on)
        for (int k = 0; k < 8; k++) ui_rect_a(u, x + w * 0.05f * k, y, w * 0.05f, h, UK(u, K_ACCENT), 0.05f * (1 - k / 8.0f));
    ui_rect(u, x, y + h - 1, w, 1, UK(u, K_ROWLINE));
    float cy = y + h / 2 - 0.5f;
    ui_led(u, x + 10, cy, t->on, UK(u, K_ACCENT), 1);
    ui_str(u, (ui_font){ T_SEMI, 1, 11.5f, 0.07f }, x + 32, cy - 7, t->name, t->on ? UK(u, K_TEXT) : UK(u, K_DIM));
    ui_str_fit(u, ui_f(T_SANS, 11), x + 32, cy + 8, 74, t->sub, UK(u, K_FAINT));
    ui_hit(u, x, y, 104, h - 1, t->sw, 0);
    ui_tip(u, t->sw_tip);
    float ks = h >= 52 ? 32 : 28;
    ui_knob_dim(u, x + 110 + (32 - ks) / 2, cy - ks / 2, ks, t->pos, t->steps, VH_KNOB, t->arg, !t->on);
    ui_tip(u, t->tip);
    ui_str(u, f_mono(12), x + 150, cy, t->value, t->on ? UK(u, K_TEXT) : UK(u, K_DIM));
    float gx = x + 214, gw = x + w - 8 - gx, gh = fminf(48, h - 14);
    if (gw >= 40) {
        char cap[64];
        tool_graph(u, s, kind, gx, cy - gh / 2, gw, gh, t->on, cap, sizeof cap);
    }
}

/* Off | Light | Strong | Auto | Custom: the last is lit when the knobs were set by hand, and is
 * not a key. The cells are as wide as their words and a margin, the margin narrower where
 * room is short (maxw). Returns the width. */
static float draw_presets(ui *u, review *s, float x, float cy, float maxw)
{
    enum { NP = 5, CUSTOM = NP - 1 };
    static const char *const names[NP] = { "Off", "Light", "Strong", "Auto", "Custom" };
    static const int preset[CUSTOM] = { CLEAN_PRESET_OFF, CLEAN_PRESET_LIGHT, CLEAN_PRESET_STRONG, CLEAN_PRESET_AUTO };
    int now = clean_preset_now(s);
    float tw[NP], wt[NP], words = 0;
    for (int i = 0; i < NP; i++) {
        tw[i] = ui_str_w(u, (ui_font){ T_SEMI, 1, 11, u->t->sg_ls }, names[i]);
        words += tw[i];
    }
    float frame = 2 * u->t->sg_pad + NP - 1, margin = (maxw - frame - words) / NP;
    margin = margin > 18 ? 18 : margin < 8 ? 8 : margin;
    for (int i = 0; i < NP; i++) wt[i] = tw[i] + margin;
    float sw = frame + words + NP * margin;
    ui_segbox g;
    ui_seg_frame(u, x, cy - 12, sw, 24, &g);
    for (int i = 0; i < NP; i++) {
        float cx, cw;
        ui_seg_cell(u, &g, wt, NP, i, &cx, &cw);
        int key = i < CUSTOM, on = key ? preset[i] == now : now < 0;
        uint32_t tc = ui_seg_cell_look(u, &g, cx, cw, on, key && ui_hover(u, cx, g.y, cw, g.h), 0);
        ui_font f = key || on ? (ui_font){ T_SEMI, (uint8_t)u->t->sg_upper, 11, u->t->sg_ls } : ui_f(T_SANS, 11);
        ui_str_c(u, f, cx + cw / 2, g.y + g.h / 2, names[i], !key && !on ? UK(u, K_FAINT) : tc);
        if (key) {
            ui_hit(u, cx, g.y, cw, g.h, VH_PRESET, preset[i]);
            ui_tip(u, preset[i] == CLEAN_PRESET_AUTO
                          ? "Auto: measures this side (hiss, hum, rumble, clicks) and sets every cleaning tool to suit it."
                          : "Off, Light, Strong or Auto: sets every cleaning tool at once.");
        } else {
            ui_hit(u, cx, g.y, cw, g.h, VH_GRAPH, 4);
            ui_tip(u, "Custom: the knobs are set by hand (not a preset)");
        }
    }
    return sw;
}

#define RACK_AUTO 18                    /* the line under the presets that says what Auto chose */

/* What Auto chose and why, in words: full (0), or short (1). */
static void auto_text(const review *s, int brief, char *out, size_t cap)
{
    const clean_settings *c = &s->cs;
    const clean_auto_meas *m = &s->am;
    int have = m->hiss_db > CLEAN_AUTO_NONE + 1 && m->speech_db > CLEAN_AUTO_NONE + 1;
    size_t k = 0;
    out[0] = 0;
#define PART(...) do { if (k < cap) k += (size_t)snprintf(out + k, cap - k, __VA_ARGS__); } while (0)
#define SEP (k ? " \xC2\xB7 " : "")
    if (c->hiss_on && have && !brief) PART("hiss %d %% (%.0f dB over the hiss)", c->hiss_strength, m->speech_db - m->hiss_db);
    else if (c->hiss_on) PART("hiss %d %%", c->hiss_strength);
    else if (have && !brief) PART("hiss off (%.0f dB over the hiss)", m->speech_db - m->hiss_db);
    else PART("hiss off");
    if (c->hum_on) PART("%shum %d Hz", SEP, c->hum_f0);
    else if (!brief) PART("%sno hum", SEP);
    if (c->lowcut_on) PART(brief ? "%slow cut" : "%slow cut %d Hz (rumble)", SEP, c->lowcut_hz);
    if (c->highcut_on) PART(brief ? "%shigh cut" : "%shigh cut %.0f kHz (hiss above)", SEP, c->highcut_hz / 1000.0);
    if (c->click_on && !brief) PART("%sclicks %d %% (%.0f a minute)", SEP, c->click_strength, m->clicks_min);
    else if (c->click_on) PART("%sclicks %d %%", SEP, c->click_strength);
    else if (!brief) PART("%sno clicks", SEP);
#undef SEP
#undef PART
}

/* The Auto line: its label and what it chose, as much as fits in w (the whole in the tooltip). */
static void auto_line(ui *u, review *s, float x, float cy, float w)
{
    ui_font fl = f_cap(), ft = f_hint();
    float lw = ui_str_w(u, fl, "Auto") + 8;
    ui_str(u, fl, x, cy, "Auto", c_lit(u));
    char t[300];
    if (!s->have_am) {                          /* chosen while the side is measured */
        snprintf(s->auto_tip, sizeof s->auto_tip, "Auto is measuring this side: it sets the knobs when it is done");
        ui_str_fit(u, ft, x + lw, cy, w - lw, "measuring" ELLIPSIS, UK(u, K_DIM));
        ui_hit(u, x, cy - 8, w, 16, VH_GRAPH, 7);
        ui_tip(u, s->auto_tip);
        return;
    }
    auto_text(s, 0, t, sizeof t);
    snprintf(s->auto_tip, sizeof s->auto_tip, "Auto measured this side: %s", t);
    if (ui_str_w(u, ft, t) > w - lw) auto_text(s, 1, t, sizeof t);
    ui_str_fit(u, ft, x + lw, cy, w - lw, t, UK(u, K_TEXT));
    ui_hit(u, x, cy - 8, w, 16, VH_GRAPH, 7);
    ui_tip(u, s->auto_tip);
}

/* One hiss reading: the name, the meter, the value right-aligned at x + w. */
static void hiss_row(ui *u, float x, float cy, float w, float name_w, const char *name, int have, float db, int k)
{
    ui_str(u, f_hint(), x, cy, name, UK(u, K_DIM));
    float vw = ui_str_w(u, f_mono(11.5f), MINUS "00 dB"), mx = x + name_w + 8, mw = w - name_w - 8 - 10 - vw;
    int on = have ? (int)lroundf((db + 66) / 3) : 0;
    if (have && on < 1) on = 1;
    if (on > 16) on = 16;
    if (mw > 20) ui_meter_bar_h(u, mx, cy - 4, mw, 8, on / 16.0f, UK(u, k));
    char v[24];
    if (have) snprintf(v, sizeof v, "%s%.0f dB", db < 0 ? MINUS : "", fabsf(db));
    else snprintf(v, sizeof v, DASH);
    ui_str_r(u, f_mono(11.5f), x + w, cy, v, UK(u, K_TEXT));
}

/* Played at (Half | Right | Double), the fine speed, the mains: one row, across w. */
static void speed_row(ui *u, review *s, float x, float cy, float w)
{
    const char *pl[3] = { "Half", "Right", "Double" };
    int coarse = !s->cs.speed_on || fabs(s->cs.speed_coarse - 1) < 1e-9 ? 1 : s->cs.speed_coarse < 1 ? 0 : 2;
    float plw = ui_seg_w(u, pl, 3, 9);
    ui_seg(u, x, cy - 12, plw, 24, pl, 3, coarse, 0, VH_PLAYED);
    ui_tip(u, "How fast the tape was played: Half if the recorder ran at 1.2 cm/s but the tape was played at 2.4");
    double fine = s->cs.speed_on ? s->cs.speed_fine_pct : 0;
    char fv[24];
    snprintf(fv, sizeof fv, "%s%.1f %%", fine < -0.04 ? MINUS : "+", fabs(fine));
    const char *hz[2] = { "50 Hz", "60 Hz" };
    float hzw = ui_seg_w(u, hz, 2, 9), fx = x + plw + 10;
    float kv = (float)((fine + 5) / 10);
    ui_knob_sized(u, fx, cy - 11, 22, kv < 0 ? 0 : kv > 1 ? 1 : kv, 100, VH_KNOB, KN_FINE);   /* a header may set more */
    ui_tip(u, "Fine speed: a little faster (voices sound higher) or slower (lower) \xC2\xB7 drag or turn; double-click: 0");
    float vx = fx + 22 + 6;
    ui_str(u, f_mono(11.5f), vx, cy, fv, UK(u, K_TEXT));
    float hx = fmaxf(x + w - hzw, vx + ui_str_w(u, f_mono(11.5f), "+0.0 %") + 8);
    ui_seg(u, hx, cy - 12, hzw, 24, hz, 2, s->cs.hum_f0 == 60, s->cs.hum_on ? 0 : -1, VH_HZ);
    ui_tip(u, "The mains where the tape was recorded, for the hum: 50 Hz in Europe, 60 Hz in America");
}

/* What the rack says about the cleaned copy of the chosen note (brief: in fewer words). */
static void made_text(review *s, int brief, char *out, size_t cap)
{
    out[0] = 0;
    if (!clean_enabled(&s->cs)) { snprintf(out, cap, brief ? "all off" : "every tool off"); return; }
    if (!s->n_notes) return;
    rv_prev *p = find_preview(s, s->notes[s->sel].a, s->notes[s->sel].b);
    if (p && p->state == 2) snprintf(out, cap, brief ? "made in %.1f s" : "cleaned copy made in %.1f s", p->made_ms / 1000.0);
    else if (p && p->state == 1) snprintf(out, cap, brief ? "cleaning" ELLIPSIS : "cleaning the note" ELLIPSIS);
}

static int tools_on(const clean_settings *c)
{
    return c->hiss_on + c->hum_on + c->click_on + c->gate_on + c->lowcut_on + c->highcut_on + c->clarity_on + c->level_on;
}

static void draw_rack(app *a, review *s, float x, float y, float w, float h, int tabbed)
{
    ui *u = &a->ui;
    char meta[32];
    snprintf(meta, sizeof meta, "%d of 8 on", tools_on(&s->cs));
    float top = tabbed ? ui_panel(u, x, y, w, h, NULL, NULL) : panel_head(u, x, y, w, h, "Clean", meta, NULL);
    ui_hit(u, x, y, w, h, VH_PANEL, 0);
    if (!tabbed) keep_button(a, x + w - 6, y + UI_STRIP / 2.0f, clean_is_start(a, s), VH_CLEAN_KEEP);
    int two = tabbed && w >= 700, rows = two ? 4 : 8;
    int is_auto = clean_preset_now(s) == CLEAN_PRESET_AUTO;
    float pre = RACK_PRESETS + (is_auto ? RACK_AUTO : 0);    /* the presets, and what Auto chose */
    float bottom = two ? 44 : RACK_SPEED + RACK_HISS, avail = y + h - 1 - top;
    float mh = (avail - pre - bottom) / rows;
    if (mh > MOD_H) mh = MOD_H;
    if (mh < MOD_MIN) mh = MOD_MIN;
    s->low_need[1] = pre + rows * mh + bottom;
    memcpy(s->low_r[1], (float[4]){ x, top, w, avail }, sizeof s->low_r[1]);
    float off = low_offset(s, 1, avail);
    ui_clip(u, x + 1, top, w - 2, avail);
    int first_hit = u->n_hits;
    float cy = top + off;
    /* the presets, and the cleaned copy; under them, what Auto chose */
    float pw = draw_presets(u, s, x + 10, cy + RACK_PRESETS / 2.0f, w - 20);
    char made[64];
    made_text(s, 0, made, sizeof made);
    float room = w - 20 - pw - 12;
    if (made[0] && ui_str_w(u, f_hint(), made) > room) made_text(s, 1, made, sizeof made);
    if (made[0] && ui_str_w(u, f_hint(), made) <= room)
        ui_str_r(u, f_hint(), x + w - 10, cy + RACK_PRESETS / 2.0f, made, UK(u, K_DIM));
    else if (made[0] && room >= 40)
        ui_str_fit(u, f_hint(), x + w - 10 - room, cy + RACK_PRESETS / 2.0f, room, made, UK(u, K_DIM));
    if (is_auto) auto_line(u, s, x + 10, cy + RACK_PRESETS + RACK_AUTO / 2.0f - 6, w - 20);
    ui_rect(u, x + 1, cy + pre - 1, w - 2, 1, c_line(u));
    cy += pre;
    tool_row t[8];
    tool_rows(s, t);
    float cw = two ? (w - 2) / 2 : w - 2;
    for (int k = 0; k < 8; k++) {
        int col = two ? k / 4 : 0, row = two ? k % 4 : k;
        draw_tool(a, s, &t[k], k, x + 1 + col * cw, cy + row * mh, cw - (two && col == 0 ? 1 : 0), mh);
    }
    if (two) ui_rect(u, x + 1 + cw - 1, cy, 1, rows * mh, c_line(u));
    cy += rows * mh;
    const rv_note *n = s->n_notes ? &s->notes[s->sel] : NULL;
    rv_prev *p = n ? find_preview(s, n->a, n->b) : NULL;
    if (two) {
        /* one row: the speed and mains on the left, the hiss between the words on the right */
        float half = (w - 2) / 2;
        speed_row(u, s, x + 10, cy + 22, half - 20);
        float hx = x + 1 + half + 9, hw = half - 18;
        ui_str(u, f_cap(), hx, cy + 10, "Hiss between the words", UK(u, K_DIM));
        float rw = (hw - 12) / 2;
        hiss_row(u, hx, cy + 30, rw, ui_str_w(u, f_hint(), "before"), "before", n && n->before_state == 2,
                 n ? n->before_db : 0, K_TEXT);
        hiss_row(u, hx + rw + 12, cy + 30, rw, ui_str_w(u, f_hint(), "after"), "after", p && p->state == 2,
                 p ? p->after_db : 0, K_TEXT);
    } else {
        speed_row(u, s, x + 10, cy + RACK_SPEED / 2.0f, w - 20);
        ui_rect(u, x + 1, cy + RACK_SPEED - 1, w - 2, 1, UK(u, K_ROWLINE));
        cy += RACK_SPEED;
        ui_str(u, f_cap(), x + 10, cy + 6 + 7, "Hiss between the words", UK(u, K_DIM));
        float nw = fmaxf(ui_str_w(u, f_hint(), "before"), ui_str_w(u, f_hint(), "after"));
        hiss_row(u, x + 10, cy + 6 + 14 + 4 + 8, w - 20, nw, "before", n && n->before_state == 2, n ? n->before_db : 0, K_TEXT);
        hiss_row(u, x + 10, cy + 6 + 14 + 4 + 8 + 20, w - 20, nw, "after", p && p->state == 2, p ? p->after_db : 0, K_TEXT);
    }
    ui_unclip(u);
    ui_hits_clip(u, first_hit, x, top, w, avail);
    low_bar(u, s, 1, x, top, y, w, h);
}

/* ---- meters ---- */

/* What is heard from Review now: peak, RMS (50 ms), short-term loudness; -200 when nothing plays. */
static void out_levels(app *a, review *s, float *pk, float *rms, float *lufs)
{
    *pk = *rms = *lufs = -200;
    if (owns_player(a) && player_state(a->pl) == PL_PLAYING) {
        *pk = player_level_db(a->pl);
        *rms = player_rms_db(a->pl);
        *lufs = player_lufs_short(a->pl);
    }
    Uint64 now = SDL_GetTicks();
    if (*pk > s->hold_db || now >= s->hold_until) {
        s->hold_db = *pk;
        s->hold_until = now + 2000;
    }
}

static float meter_frac(float db) { return db > -200 ? fmaxf(0, fminf(1, (db + 48) / 48)) : 0; }

/* A vertical bar of the meters: the level in the meter's colours, a hold mark. */
static void vbar(ui *u, float x, float y, float w, float h, float lev, float hold, float alpha)
{
    const ui_meter_look *m = &u->t->meter;
    ui_box(u, x, y, w, h, 0, UK(u, K_WELL), UK(u, K_EDGE));
    float ih = h - 2, lh = ih * lev;
    if (lh > 0) {
        ui_clip(u, x + 1, y + 1 + ih - lh, w - 2, lh);
        float warm = ih * 12 / 48.0f;
        ui_rect_a(u, x + 1, y + 1 + warm, w - 2, ih - warm, m->lo, alpha);
        ui_rrect_v(u, x + 1, y + 1, w - 2, warm, 0, m->mid, m->lo);
        if (alpha < 1) ui_rect_a(u, x + 1, y + 1, w - 2, warm, UK(u, K_WELL), 1 - alpha);
        ui_unclip(u);
    }
    if (hold > 0) ui_rect(u, x, y + 1 + ih * (1 - hold) - 1, w, 1.5f, m->hold ? m->hold : m->mid);
}

static void draw_meters(app *a, review *s, float x, float y, float w, float h)
{
    ui *u = &a->ui;
    float pk, rms, lufs;
    out_levels(a, s, &pk, &rms, &lufs);
    float top = panel_head(u, x, y, w, h, "Meters", s->cleaned && clean_enabled(&s->cs) ? "out" DOT "cleaned" : "out" DOT "original", NULL);
    ui_hit(u, x, y, w, h, VH_PANEL, 0);
    ui_str_r(u, f_hint(), x + w - 10, y + UI_STRIP / 2.0f + 0.5f, "peak hold 2 s", UK(u, K_DIM));
    float iy = top + 8, ih = y + h - 1 - 8 - iy, sx = x + 10;
    /* the scale and the two bars */
    static const char *const sc[5] = { "0", MINUS "12", MINUS "24", MINUS "36", MINUS "48" };
    float bh = ih - 14, sw = ui_str_w(u, f_ax(), MINUS "48");
    for (int k = 0; k < 5; k++) ui_str_r(u, f_ax(), sx + sw, iy + 1 + bh * k / 4.0f + (k == 0 ? 4 : k == 4 ? -4 : 0), sc[k], UK(u, K_FAINT));
    float bx = sx + sw + 6;
    vbar(u, bx, iy, 12, bh, meter_frac(pk), s->hold_db > -200 ? meter_frac(s->hold_db) : -1, 0.55f);
    vbar(u, bx + 18, iy, 12, bh, meter_frac(rms), -1, 1);
    ui_str_c(u, f_ax(), bx + 6, iy + bh + 8, "PK", UK(u, K_FAINT));
    ui_str_c(u, f_ax(), bx + 24, iy + bh + 8, "RMS", UK(u, K_FAINT));
    ui_hit(u, bx, iy, 30, bh, VH_GRAPH, 5);
    ui_tip(u, "What you hear from Review now: the peak (held 2 s) and the average of the last 50 ms");
    /* the tiles */
    float tx = bx + 30 + 14, tw = x + w - 10 - tx;
    int cols = tw >= 270 ? 3 : 2;
    float cw = (tw - (cols - 1) * 4) / cols;
    char v[9][24], d[16];
    const char *lab[9] = { "Peak", "RMS", "LUFS-S", "LUFS-I", "Floor", "SNR", "Clipped", "DC offset", "Rate" };
    const char *unit[9] = { "dBFS", "dBFS", NULL, "side", "dB", "dB", NULL, "%", "kHz" };
    fmt_db(v[0], sizeof v[0], s->hold_db, 1);
    fmt_db(v[1], sizeof v[1], rms, 1);
    fmt_db(v[2], sizeof v[2], lufs, 1);
    fmt_db(v[3], sizeof v[3], s->have_ms ? s->all.lufs : -200, 1);
    fmt_db(v[4], sizeof v[4], s->have_ms ? s->all.floor_db : -200, 1);
    if (s->have_ms && s->all.snr_db > -199) snprintf(v[5], sizeof v[5], "%.0f", s->all.snr_db);
    else snprintf(v[5], sizeof v[5], DASH);
    if (s->have_ms) snprintf(v[6], sizeof v[6], "%lld", (long long)s->all.clipped);
    else snprintf(v[6], sizeof v[6], DASH);
    if (s->have_ms) {
        snprintf(d, sizeof d, "%.2f", fabs(s->all.dc) * 100);
        snprintf(v[7], sizeof v[7], "%s%s", s->all.dc < -0.00005 ? MINUS : "", d);
    } else snprintf(v[7], sizeof v[7], DASH);
    if (s->sr % 1000) snprintf(v[8], sizeof v[8], "%.1f", s->sr / 1000.0);
    else snprintf(v[8], sizeof v[8], "%d", s->sr / 1000);
    int rows = (9 + cols - 1) / cols;
    float th = fminf(TILE_H, (ih - (rows - 1) * 4) / rows);
    for (int k = 0; k < 9; k++)
        tile(u, tx + (k % cols) * (cw + 4), iy + (k / cols) * (th + 4), cw, th, lab[k], v[k], unit[k]);
    ui_hit(u, tx, iy, tw, ih, VH_GRAPH, 6);
    ui_tip(u, "Peak, RMS and LUFS-S (3 s, BS.1770) of what plays; LUFS-I, Floor, SNR, Clipped and DC offset of the whole side");
}

/* Narrow: the output meters in one line over the Save bar. */
static void draw_out(app *a, review *s, float x, float y, float w, float h)
{
    ui *u = &a->ui;
    float pk, rms, lufs;
    out_levels(a, s, &pk, &rms, &lufs);
    ui_panel(u, x, y, w, h, NULL, NULL);
    ui_hit(u, x, y, w, h, VH_PANEL, 0);
    float cy = y + h / 2, lx = x + 10;
    ui_str(u, (ui_font){ T_SEMI, 1, 10.5f, 0.06f }, lx, cy, "Out", UK(u, K_FAINT));
    lx += 30;
    float mw = fminf(150, w * 0.2f);
    ui_meter_h(u, lx, cy - 5, mw, 10, meter_frac(pk), meter_frac(rms), s->hold_db > -200 ? meter_frac(s->hold_db) : -1);
    ui_hit(u, lx, cy - 8, mw, 16, VH_GRAPH, 5);
    ui_tip(u, "What you hear from Review now: the peak (held 2 s) and the average");
    lx += mw + 14;
    char v[6][24];
    fmt_db(v[0], sizeof v[0], s->hold_db, 1);
    fmt_db(v[1], sizeof v[1], rms, 1);
    fmt_db(v[2], sizeof v[2], lufs, 1);
    fmt_db(v[3], sizeof v[3], s->have_ms ? s->all.floor_db : -200, 1);
    if (s->have_ms && s->all.snr_db > -199) snprintf(v[4], sizeof v[4], "%.0f dB", s->all.snr_db);
    else snprintf(v[4], sizeof v[4], DASH);
    if (s->have_ms) snprintf(v[5], sizeof v[5], "%lld", (long long)s->all.clipped);
    else snprintf(v[5], sizeof v[5], DASH);
    const char *lab[6] = { "Peak", "RMS", "LUFS-S", "Floor", "SNR", "Clipped" };
    for (int k = 0; k < 6; k++) {
        float need = ui_str_w(u, f_hint(), lab[k]) + 6 + ui_str_w(u, f_mono(11.5f), v[k]);
        if (lx + need > x + w - 10) break;
        lx += ui_str(u, f_hint(), lx, cy, lab[k], UK(u, K_DIM)) + 6;
        lx += ui_str(u, f_mono(11.5f), lx, cy, v[k], UK(u, K_TEXT)) + 14;
    }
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
    else if (speech_cannot()) snprintf(out, cap, "%s" DOT "text: not on this computer", fmt);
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
    ui_menu_toggle(u, app_has_model(a) ? AFTER_LABEL
                      : speech_cannot() ? AFTER_LABEL " (not on this computer)"
                                        : AFTER_LABEL " (no model: see Quality)", st->tr_after_save);
    char cell[UI_MENU_CELLS][UI_MENU_CELL];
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

static void draw_bar(app *a, review *s, float x, float y, float w, float h, int narrow)
{
    ui *u = &a->ui;
    ui_panel(u, x, y, w, h, NULL, NULL);
    ui_hit(u, x, y, w, h, VH_PANEL, 0);
    float cy = y + h / 2;
    double kl;
    int k = kept(s, &kl);
    char l1[16], l2[16], goes[300], size[96] = "";
    fmt_mmss(l1, sizeof l1, kl);
    fmt_mmss(l2, sizeof l2, secs(s, s->n));
    snprintf(goes, sizeof goes, s->saved ? "saved: %s" DOT "side %c" : "goes to %s" DOT "side %c", s->tape_name, s->p.side);
    {   /* what the kept notes take in the format they are saved in (an estimate, as store.h makes it) */
        const store_codec *c = store_codec_of(a->set.save_format);
        int64_t frames = (int64_t)(kl * s->sr), est = c ? store_estimate(a->set.save_format,
                         a->set.save_value[a->set.save_format], frames, s->sr, s->bits) : 0;
        if (est > 0 && k > 0) {
            char sz[32];
            fmt_size(sz, sizeof sz, est);
            snprintf(size, sizeof size, "about %s as %s", sz, c->name);
        }
    }

    /* from the right: save, discard, save options */
    float r = x + w - 8;
    char save[48];
    int lose = s->confirm == CF_LOSE && SDL_GetTicks() < s->confirm_until ? saved_lost(s) : 0;
    if (lose) snprintf(save, sizeof save, "Deletes %d note%s. Again", lose, lose == 1 ? "" : "s");
    else if (s->saving) snprintf(save, sizeof save, "Saving %d of %d" ELLIPSIS, SDL_GetAtomicInt(&s->save_done) + 1, s->save_total);
    else snprintf(save, sizeof save, "Save %d %s", k, k == 1 ? "note" : "notes");
    float kh = 30, sw = ui_key_w(u, save);
    r -= sw;
    ui_key(u, r, cy - kh / 2, sw, kh, save, lose ? KEY_REC : KEY_GO, !k || s->saving, k && !s->saving ? VH_SAVE : 0, 0);
    ui_tip(u, s->saved ? "Change the side in the library to this: titles, tags and text stay with their sound \xC2\xB7 W"
                       : "Put the kept notes into the library \xC2\xB7 W");
    if (!k && !s->saving) {                 /* say why it cannot be pressed */
        ui_hit(u, r, cy - kh / 2, sw, kh, VH_PANEL, 0);
        ui_tip(u, "No note is kept: switch Keep on for the notes to save");
    }
    int asking = s->confirm == CF_DISCARD && SDL_GetTicks() < s->confirm_until;
    const char *dl = s->saved ? (!asking ? "Close" : w < 760 ? "Undo all? Again" : "Drop the changes? Click again")
                   : asking ? (w < 760 ? "Delete? Again" : "Delete the side? Click again") : "Discard";
    float dw = ui_key_w(u, dl);
    r -= 10 + dw;
    ui_key(u, r, cy - kh / 2, dw, kh, dl, asking ? KEY_REC : KEY_PLAIN, s->saving, s->saving ? 0 : VH_DISCARD, 0);
    ui_tip(u, s->saved ? "Leave the side in the library as it was" : "Delete this recording without saving");
    /* the options as they stand; it gives way to the summary on its left when the bar is short
     * (first its label, then its text) */
    char opt[160];
    save_summary(a, opt, sizeof opt);
    ui_font bf = ui_body(u);
    const char *olabel = "Save options";
    /* the summary's first part ("3 notes · 03:17 kept of 03:18") keeps its room */
    ui_font sb = { T_SEMI, 0, 13, 0 }, hint = f_hint(), sm = { T_MONO, 0, 12.5f, 0 };
    char n1[32];
    snprintf(n1, sizeof n1, "%d %s" DOT, k, k == 1 ? "note" : "notes");
    float sumw = ui_str_w(u, sb, n1) + ui_str_w(u, sm, l1) + ui_str_w(u, sb, " kept of ") + ui_str_w(u, sm, l2);
    float avail = r - 12 - (x + 14) - fmaxf(w < 760 ? 110 : 200, ceilf(sumw) + 2), ow = ceilf(8 + ui_str_w(u, bf, olabel) + 7 + ui_str_w(u, bf, opt) + 28);
    if (ow > avail) {
        olabel = NULL;
        ow = ceilf(8 + ui_str_w(u, bf, opt) + 28);
    }
    if (ow > avail) ow = fmaxf(120, avail);
    if (s->saved) {                         /* its original stays as it is stored, its text with it: no options */
        s->r_save[2] = 0;
    } else {
        r -= 12 + ow;
        s->r_save[0] = r;
        s->r_save[1] = cy - 12;
        s->r_save[2] = ow;
        s->r_save[3] = 24;
        ui_dd(u, r, cy - 12, ow, 24, olabel, opt, s->saving ? 0 : VH_DD_SAVE, 0);
        if (!s->saving) ui_tip(u, "Format, speech to text, language and quality for saving");
    }

    /* the summary (on two lines when narrow), or a message */
    float lx = x + 14, room = r - 12 - lx;
    const char *msg = review_message(a);
    if (*msg) {
        ui_str_fit(u, ui_body(u), lx, cy, room, msg, UK(u, s->msg_k));
        return;
    }
    /* "3 notes · 03:17 kept of 03:18", the times in mono */
    float ly = narrow ? cy - 8 : cy;
    if (sumw <= room) {
        float px = lx;
        px += ui_str(u, sb, px, ly, n1, UK(u, K_TEXT));
        px += ui_str(u, sm, px, ly, l1, UK(u, K_TEXT));
        px += ui_str(u, sb, px, ly, " kept of ", UK(u, K_TEXT));
        px += ui_str(u, sm, px, ly, l2, UK(u, K_TEXT));
        char rest[420];
        snprintf(rest, sizeof rest, "%s%s%s%s", narrow ? "" : DOT, goes, size[0] ? DOT : "", size);
        if (narrow) ui_str_fit(u, hint, lx, cy + 9, room, rest, UK(u, K_DIM));
        else if (room - (px - lx) > 40) ui_str_fit(u, hint, px + 4, cy, room - (px - lx) - 4, rest, UK(u, K_DIM));
    } else {
        char sum[96];
        snprintf(sum, sizeof sum, "%d %s" DOT "%s kept of %s", k, k == 1 ? "note" : "notes", l1, l2);
        ui_str_fit(u, sb, lx, ly, room, sum, UK(u, K_TEXT));
        if (narrow) ui_str_fit(u, hint, lx, cy + 9, room, goes, UK(u, K_DIM));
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
        } else if (u->calm) {           /* length not known, and nothing may run: a block in the middle */
            float bl = bw * 0.25f;
            ui_rrect(u, bx + (bw - bl) / 2, cy, bl, 8, 4, UK(u, K_ACCENT));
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
        const char *dl = a->pending_saved ? "Close" : asking ? "Delete the side? Click again" : "Discard";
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

/* The keys of the shown tab at the right of the lower row's tab strip (which the view paints there). */
#define TAB_ROOM 190

static void tab_room(app *a, review *s, int sel, float x, float y, float w)
{
    ui *u = &a->ui;
    float rx = x + w - TAB_ROOM;
    ui_clip(u, rx, y, TAB_ROOM, LAY_TAB_H);
    ui_box(u, rx - 8, y, TAB_ROOM + 8, LAY_TAB_H, u->t->r_panel, u->t->strip_a, UK(u, K_EDGE));
    ui_rect(u, rx - 8, y + LAY_TAB_H - 1, TAB_ROOM + 8 - 1, 1, c_line(u));
    ui_unclip(u);
    float cy = y + LAY_TAB_H / 2.0f;
    if (sel == RTAB_NOTES) notes_keys(a, s, x + w - 6, cy);
    else if (sel == RTAB_SPLIT) keep_button(a, x + w - 6, cy, split_is_start(a, s), VH_SPLIT_KEEP);
    else if (sel == RTAB_CLEAN) keep_button(a, x + w - 6, cy, clean_is_start(a, s), VH_CLEAN_KEEP);
}

static void rv_draw(app *a, void *st, float x, float y, float w, float h)
{
    review *s = st;
    if (s->state != RV_READY) {
        draw_empty(a, s, x, y, w, h);
        return;
    }
    s->drawn_gen = s->notes_gen;        /* the hits of this frame carry these notes' indexes */
    ui *u = &a->ui;
    lay_state *ls = &a->set.layout[LAY_REVIEW];
    /* narrow (or low): Clean joins the tabs of the lower row, and the meters are a line */
    int narrow = w < NARROW_W || h < NARROW_H, tiny = h < 520;     /* tiny: the bar in one line */
    s->narrow = narrow;
    memset(s->low_r, 0, sizeof s->low_r);
    memset(s->ed_r, 0, sizeof s->ed_r);
    lay_spec root = { LAY_COL, APP_GAP, 3, {
        { .weight = 1, .min = 200 },
        { .fixed = OUT_H, .hidden = !narrow },
        { .fixed = narrow && !tiny ? BAR2_H : BAR_H },
    }, .tabs = 0 };
    lay_rect r0[3];
    lay_resolve(&a->lay, ls, RS_VIEW, &root, x, y, w, h, r0);
    lay_spec top = { LAY_ROW, APP_GAP, 2, {
        { .weight = 1, .min = 300 },
        { .fixed = RACK_W, .hidden = narrow },
    }, .tabs = 0 };
    lay_rect r1[2];
    lay_resolve(&a->lay, ls, RS_TOP, &top, r0[0].x, r0[0].y, r0[0].w, r0[0].h, r1);
    lay_spec left = { LAY_COL, APP_GAP, 2, {
        { .weight = narrow ? 420 : 506, .min = editor_min(u, s, r1[0].w) },
        { .weight = narrow ? 380 : 365, .min = narrow ? LAY_TAB_H + (tiny ? 80 : 140) : LOW_MIN },
    }, .tabs = 0 };
    lay_rect r2[2];
    lay_resolve(&a->lay, ls, RS_LEFT, &left, r1[0].x, r1[0].y, r1[0].w, r1[0].h, r2);
    draw_editor(a, s, r2[0].x, r2[0].y, r2[0].w, r2[0].h);

    /* the lower row; as tabs each tab is as wide as its name, and the shown one's keys are at the right */
    static char ln[32], lc[32];
    snprintf(ln, sizeof ln, "Notes" DOT "%d", s->n_notes);
    snprintf(lc, sizeof lc, "Clean" DOT "%d of 8 on", tools_on(&s->cs));
    lay_spec low = { LAY_ROW, APP_GAP, 4, {
        { .weight = 473, .min = NOTES_MIN },
        { .weight = SPLIT_W, .min = SPLIT_MIN, .max = 420 },
        { .weight = RACK_W, .min = 640, .hidden = !narrow },
        { .weight = SPEC_W, .min = SPEC_MIN, .max = 560 },
    }, .tabs = 1, .tab_def = RTAB_NOTES, .label = { ln, "Split", lc, "Spectrum" }, .tab_room = TAB_ROOM, .tab_attached = 1 };
    for (int i = 0; i < 4; i++)
        low.tab_w[i] = ui_str_w(u, (ui_font){ T_SEMI, 0, 12, 0 }, low.label[i]) + 26;
    lay_rect lr[4];
    lay_resolve(&a->lay, ls, RS_LOW, &low, r2[1].x, r2[1].y, r2[1].w, r2[1].h, lr);
    int tabbed = lay_tabbed(ls, RS_LOW);
    if (tabbed) tab_room(a, s, lay_tab_sel(&low, ls, RS_LOW), r2[1].x, r2[1].y, r2[1].w);
    if (lr[0].w > 0) draw_notes(a, s, lr[0].x, lr[0].y, lr[0].w, lr[0].h, tabbed);
    if (lr[1].w > 0) draw_split(a, s, lr[1].x, lr[1].y, lr[1].w, lr[1].h, tabbed);
    if (lr[2].w > 0) draw_rack(a, s, lr[2].x, lr[2].y, lr[2].w, lr[2].h, tabbed);
    if (lr[3].w > 0) draw_spectrum(a, s, lr[3].x, lr[3].y, lr[3].w, lr[3].h, tabbed);
    if (!narrow) {
        lay_spec right = { LAY_COL, APP_GAP, 2, {
            { .weight = 1, .min = 200 },
            { .fixed = METERS_H },
        }, .tabs = 0 };
        lay_rect r4[2];
        lay_resolve(&a->lay, ls, RS_RIGHT, &right, r1[1].x, r1[1].y, r1[1].w, r1[1].h, r4);
        draw_rack(a, s, r4[0].x, r4[0].y, r4[0].w, r4[0].h, 0);
        draw_meters(a, s, r4[1].x, r4[1].y, r4[1].w, r4[1].h);
    } else {
        draw_out(a, s, r0[1].x, r0[1].y, r0[1].w, r0[1].h);
    }
    draw_bar(a, s, r0[2].x, r0[2].y, r0[2].w, r0[2].h, narrow && !tiny);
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
    s->auto_wait = 0;                           /* the knobs as they are now, not Auto's when it comes */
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
    if (!can_undo(s)) return;
    if (s->saved) {                         /* back to the library's notes, whatever the split was set to since */
        s->split_done_gen = ++s->split_gen;
        s->confirm = CF_NONE;
        if (saved_notes(s) != 0) return;
        prune_previews(s, 1);
        s->top = 0;
        select_note(a, s, s->sel < s->n_notes ? s->sel : 0);
        return;
    }
    /* asked whether the cuts may go for a knob's values: undoing them answers it, so the
     * side is split with those values; a Split again waiting for its second click is done too */
    if (s->confirm == CF_RESPLIT) s->sp = s->sp_ask;
    if (s->confirm == CF_RESPLIT || s->confirm == CF_AGAIN) s->confirm = CF_NONE;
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
    if (a->pending_saved && (s->state != RV_READY || !saved_changed(s))) {     /* nothing to lose */
        s->confirm = 0;
        discard(a, s);
        return;
    }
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

#define TYPE_GUARD_MS 1500

/* A key that types into a title: a character, space, Enter, Backspace, Delete (the keys of
 * characters are their character; the others, as the arrows, carry the scancode mask). */
static int typing_key(SDL_Keycode k)
{
    if (k & SDLK_SCANCODE_MASK) return k == SDLK_KP_ENTER;
    return k != SDLK_ESCAPE && k != SDLK_TAB;
}

/* Keys whose repeat (held down) is wanted: moving along the notes, the line, the cut, the zoom. */
static int repeats(SDL_Keycode k)
{
    switch (k) {
    case SDLK_UP: case SDLK_DOWN: case SDLK_HOME: case SDLK_END: case SDLK_LEFT: case SDLK_RIGHT:
    case SDLK_COMMA: case SDLK_PERIOD: case SDLK_EQUALS: case SDLK_PLUS: case SDLK_KP_PLUS:
    case SDLK_MINUS: case SDLK_KP_MINUS:
        return 1;
    default: return 0;
    }
}

static int on_key(app *a, review *s, const SDL_Event *e)
{
    SDL_Keycode k = e->key.key;
    SDL_Keymod mod = e->key.mod;
    if (mod & (SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_GUI)) return 0;
    /* the title box closed by itself while a title was typed: the keys that go on at once were
     * meant for the title, not as shortcuts (a "w" would save the side) */
    if (s->type_guard) {
        Uint64 now = SDL_GetTicks();
        if (now - s->typed_ms < TYPE_GUARD_MS && typing_key(k)) {
            s->typed_ms = now;
            return 1;
        }
        s->type_guard = 0;
    }
    /* a key held down repeats only where that moves along (the notes, the line, the cut, the zoom);
     * the one-time ones (save, play, cut, join, keep...) act once */
    if (e->key.repeat && !repeats(k)) return 1;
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
        else say(a, s, K_ORANGE, 6000, "every cleaning tool is off: switch one on with the light at the start of its row in Clean");
        return 1;
    case SDLK_W: save(a, s); return 1;
    default: return 0;
    }
}

static int on_rename(app *a, review *s, const SDL_Event *e)
{
    int r = tf_event(&s->title, e);
    if (r != TF_IGNORED) s->typed_ms = SDL_GetTicks();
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

/* ---- the line dragged along the waveform ----
 *
 * A press puts the line under the pointer, and it goes with the pointer while the button is
 * held; zoomed in, held near an edge or past it the view moves along at EDGE_VIEWS_S views a
 * second, the line with it. The note under the line is chosen (what it needs is measured and
 * cleaned once the line is let go). Playing when it was pressed, it is heard from the line
 * while the line stays in the note playing (silent elsewhere), and plays on from where it is
 * let go: a click while playing jumps there; let go between notes, it stops. Paused or
 * stopped, it stays so. */

/* The frame under x, inside the view. */
static int64_t wave_frame(const review *s, float mx)
{
    double f = s->wave_w > 2 ? (mx - s->wave_x - 1) / (s->wave_w - 2) : 0;
    f = f < 0 ? 0 : f > 1 ? 1 : f;
    int64_t vl = view_len(s), at = s->view_a + (int64_t)(f * (double)vl);
    if (at >= s->view_a + vl) at = s->view_a + vl - 1;
    return at >= s->n ? s->n - 1 : at < 0 ? 0 : at;
}

/* A note playing or about to (its cleaned copy being made, the player loading it). */
static int deck_playing(app *a, const review *s)
{
    if (s->playing < 0 || s->playing >= s->n_notes) return 0;
    if (s->play_wait) return 1;
    if (!owns_player(a)) return 0;
    pl_state st = player_state(a->pl);
    return st == PL_PLAYING || st == PL_LOADING;
}

/* Plays on from frame at: in the note playing, from there; in another note, that one from there;
 * between notes, nothing (it stops). */
static void play_on_at(app *a, review *s, int64_t at)
{
    int i = note_at(s, at);
    if (i < 0) { stop_play(a, s); return; }
    const rv_note *n = &s->notes[i];
    double frac = (double)(at - n->a) / (double)(n->b - n->a);
    pl_state st = owns_player(a) ? player_state(a->pl) : PL_IDLE;
    if (i == s->playing && !s->play_wait && (st == PL_PLAYING || st == PL_PAUSED || st == PL_ENDED) && player_len(a->pl) > 0) {
        player_seek(a->pl, frac * player_len(a->pl));
        if (player_state(a->pl) == PL_PAUSED) player_pause(a->pl, 0);
    } else {
        start_play(a, s, i, frac);
    }
}

/* The pointer is at x: the line goes there. */
static void drag_line(app *a, review *s, float mx)
{
    if (s->state != RV_READY) return;
    s->drag_x = mx;
    s->playhead = wave_frame(s, mx);
    int i = note_at(s, s->playhead);
    if (i >= 0 && i != s->sel) {                /* chosen; measured and cleaned when let go */
        s->sel = i;
        int rows = s->rows > 0 ? s->rows : 1;
        if (s->sel < s->top) s->top = s->sel;
        if (s->sel >= s->top + rows) s->top = s->sel - rows + 1;
    }
    if (!s->drag_play || !owns_player(a) || s->play_wait) return;
    pl_state st = player_state(a->pl);
    if (i >= 0 && i == s->playing && (st == PL_PLAYING || (st == PL_PAUSED && s->drag_held)) && player_len(a->pl) > 0) {
        const rv_note *n = &s->notes[i];
        player_seek(a->pl, (double)(s->playhead - n->a) / (double)(n->b - n->a) * player_len(a->pl));
        if (s->drag_held) player_pause(a->pl, 0);
        s->drag_held = 0;
    } else if (i != s->playing && st == PL_PLAYING) {
        player_pause(a->pl, 1);                 /* out of the note playing: silent until let go */
        s->drag_held = 1;
    }
}

static void drag_start(app *a, review *s, float mx)
{
    if (s->state != RV_READY || s->wave_w <= 2) return;
    s->drag_play = deck_playing(a, s);
    s->drag_held = 0;
    if (!s->drag_play && owns_player(a)) stop_play(a, s);   /* paused or at its end: stopped, as before */
    s->wave_drag = 1;
    s->drag_ms = SDL_GetTicks();
    s->drag_moved = 0;
    s->drag_x0 = mx;
    drag_line(a, s, mx);
}

static void drag_end(app *a, review *s)
{
    if (!s->wave_drag) return;
    s->wave_drag = 0;
    if (s->state == RV_READY && s->n_notes) {
        select_note(a, s, s->sel);              /* what the chosen note needs */
        if (s->drag_play) play_on_at(a, s, s->playhead);
    }
    s->drag_play = s->drag_held = 0;
}

/* Each frame while the line is dragged: zoomed in and near an edge or past it, the view moves
 * along at a steady speed and the line with it. */
static void drag_edge(app *a, review *s)
{
    if (!s->wave_drag || s->state != RV_READY) return;
    Uint64 now = SDL_GetTicks();
    double dt = (double)(now - s->drag_ms) / 1000;
    s->drag_ms = now;
    if (dt > 0.05) dt = 0.05;                   /* a slow frame does not jump */
    int dir = s->drag_x < s->wave_x + EDGE_PX ? -1 : s->drag_x > s->wave_x + s->wave_w - EDGE_PX ? 1 : 0;
    /* only once it is dragged (a click near the edge stays where it is), or held past the edge */
    int past = s->drag_x < s->wave_x || s->drag_x >= s->wave_x + s->wave_w;
    if (!dir || s->zoom <= 1 || !(s->drag_moved || past)) return;
    int64_t by = (int64_t)(dir * EDGE_VIEWS_S * dt * (double)view_len(s)), v0 = s->view_a;
    if (!by) by = dir;
    s->view_a += by;
    view_clamp(s);
    if (s->view_a == v0) return;                /* at the side's end: nothing until the pointer moves */
    drag_line(a, s, s->drag_x);
    s->seen_line = line_at(s);                  /* the view moved itself: it does not go after the line */
    app_wake_in(a, 16);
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
    /* a note's index from the last frame, and the notes changed since (a split came in, a cut
     * earlier in the same batch of events): it may be another note now, so the click does nothing */
    if ((id == VH_ROW || id == VH_TITLE || id == VH_KEEP || id == VH_MARK) && s->notes_gen != s->drawn_gen) {
        id = VH_PANEL;
        arg = 0;
    }
    if (s->renaming && !(id == VH_TITLE && arg == s->sel)) rename_commit(a, s);
    if ((s->confirm == CF_DISCARD && id != VH_DISCARD) || (s->confirm == CF_AGAIN && id != VH_AGAIN) ||
        (s->confirm == CF_LOSE && id != VH_SAVE)) s->confirm = 0;
    switch (id) {
    case VH_WAVE: drag_start(a, s, b->x); break;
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
    case VH_VIEW:
        if (arg >= SET_VIEW_WAVE && arg <= SET_VIEW_BOTH && arg != a->set.view_review) {
            a->set.view_review = arg;
            app_save_settings(a);
        }
        break;
    case VH_GRAPH: break;
    case VH_SCROLL:
        if (s->zoom <= 1 && s->bar_w > 0 && s->state == RV_READY) {      /* the overview: the line goes there */
            double f = (b->x - s->bar_x) / s->bar_w;
            if (owns_player(a)) stop_play(a, s);
            s->playhead = (int64_t)(fmin(1, fmax(0, f)) * (double)(s->n - 1));
            int i = note_at(s, s->playhead);
            if (i >= 0 && i != s->sel) select_note(a, s, i);
            break;
        }
        if (s->zoom > 1 && s->bar_w > 0) {
            float th = thumb_w(s), thx = thumb_x(s);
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
            say(a, s, K_ORANGE, 6000, "every cleaning tool is off: switch one on with the light at the start of its row in Clean");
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
            s->auto_on = arg == CLEAN_PRESET_AUTO;
            if (s->auto_on && s->have_am) clean_auto(&s->cs, &s->am);
            else if (!s->auto_on) clean_preset(&s->cs, arg < 0 ? 0 : arg >= CLEAN_PRESETS ? CLEAN_PRESETS - 1 : arg, s->hum);
            clean_changed(a, s);
            s->auto_wait = s->auto_on && !s->have_am && s->side_state == 1;     /* set when the side is measured */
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
    case VH_HDR_FILE: review_header_file(a); break;
    case VH_HDR_SPEED: review_header_speed(a); break;
    case VH_HDR: break;
    case VH_PANEL: break;
    default: return 0;
    }
    return 1;
}

static int on_wheel(app *a, review *s, const SDL_MouseWheelEvent *w)
{
    float mx = w->mouse_x, my = w->mouse_y;
    const ui_hitbox *h = ui_hit_at(&a->ui, mx, my);
    SDL_Keymod mod = SDL_GetModState();
    float dx, dy, hx, hy;
    ui_wheel_d(w, 0, &dx, &dy);                 /* the content's way (natural scrolling as the system has it) */
    ui_wheel_d(w, 1, &hx, &hy);                 /* the hand's way: the jog wheel */
    int ed = on_editor(s, mx, my);
    /* Ctrl: zooms around the time under the pointer, a notch by the square root of 2 (a touchpad in
     * proportion); nothing anywhere else */
    if (mod & SDL_KMOD_CTRL) {
        if (ed && dy != 0) zoom_around(s, pow(2, dy * ZOOM_NOTCH), mx);
        return 1;
    }
    if (ed) {
        /* along the side: sideways (a touchpad's swipe, a tilted wheel), Shift+wheel, or the wheel
         * as it is (down: on); an eighth of the view a notch, a touchpad in proportion */
        if ((mod & SDL_KMOD_SHIFT) && dx == 0) { dx = -dy; dy = 0; }
        float along = fabsf(dx) > fabsf(dy) ? dx : -dy;
        if (s->zoom <= 1 || along == 0) return 0;
        scroll_view(s, along);
        return 1;
    }
    if (hy == 0) hy = hx;
    if (!h || (dy == 0 && hy == 0)) return 0;
    if (h->id == VH_JOG) {
        jog_by(a, s, hy * 0.5);                     /* half a second a notch, and the wheel turns */
    } else if (h->id == VH_ROW || h->id == VH_TITLE || h->id == VH_KEEP) {
        int d = ui_wheel_take(&s->row_wheel, dy * 3);      /* 3 rows a notch; a touchpad's add up to rows */
        if (!d) return 1;
        s->top -= d;
        if (s->top < 0) s->top = 0;
        if (s->top > s->n_notes - s->rows) s->top = s->n_notes - s->rows > 0 ? s->n_notes - s->rows : 0;
        if (s->sel < s->top) select_note(a, s, s->top);
        if (s->sel >= s->top + s->rows) select_note(a, s, s->top + s->rows - 1);
    } else {
        /* Split and Clean when they are taller than their panel */
        for (int k = 0; k < 2; k++) {
            const float *r = s->low_r[k];
            if (r[2] > 0 && s->low_need[k] > r[3] && mx >= r[0] && mx < r[0] + r[2] && my >= r[1] && my < r[1] + r[3]) {
                *(k ? &s->clean_scroll : &s->low_scroll) -= dy * 40;
                return 1;
            }
        }
        return 0;
    }
    return 1;
}

#if UI_HAS_PINCH
/* Two fingers drawn apart or together over the editor: it zooms in or out around the pointer. */
static int on_pinch(app *a, review *s, const SDL_PinchFingerEvent *p)
{
    if (p->type != SDL_EVENT_PINCH_UPDATE || !on_editor(s, a->ui.mx, a->ui.my)) return 0;
    zoom_around(s, p->scale, a->ui.mx);
    return 1;
}
#endif

/* ---- the work not saved yet, kept for after an unexpected stop ---- */

#define JR_DELAY_MS 1500                /* the knobs, a title being typed, the view: written this long after a change */
#define JR_HEAD "tapes-review-draft 1"

static uint64_t jr_mix(uint64_t h, const void *p, size_t n)
{
    const unsigned char *c = p;
    for (size_t i = 0; i < n; i++) h = (h ^ c[i]) * 1099511628211ull;
    return h;
}

/* The title note i would get now: a title being typed on it counts as given (as rename_commit). */
static const char *jr_title(const review *s, int i)
{
    if (s->renaming && s->notes[i].a == s->rename_a) {
        const char *t = s->title.s;
        while (*t == ' ') t++;
        return *t ? s->title.s : "";
    }
    return s->notes[i].title ? s->notes[i].title : "";
}

/* The notes as they stand: written at once when they change (a cut, a join, Keep / Drop, a title). */
static uint64_t jr_edit_key(const review *s)
{
    uint64_t h = 1469598103934665603ull;
    h = jr_mix(h, &s->n_notes, sizeof s->n_notes);
    h = jr_mix(h, &s->edited, sizeof s->edited);
    for (int i = 0; i < s->n_notes; i++) {
        const rv_note *n = &s->notes[i];
        const char *t = n->title ? n->title : "";
        h = jr_mix(h, &n->a, sizeof n->a);
        h = jr_mix(h, &n->b, sizeof n->b);
        h = jr_mix(h, &n->keep, sizeof n->keep);
        h = jr_mix(h, t, strlen(t) + 1);
    }
    return h;
}

/* The rest: split and clean, the view (not while it plays: the line runs on by itself). */
static int jr_rest(app *a, const review *s, char *out, size_t cap)
{
    const split_params *p = &s->sp;
    const clean_settings *c = &s->cs;
    int playing = owns_player(a) && player_state(a->pl) == PL_PLAYING;
    return snprintf(out, cap,
        "edited=%d\nsel=%d\nline=%lld\nzoom=%.17g\nview=%lld\ncleaned=%d\nauto=%d\n"
        "split=%.17g %.17g %.17g %d %d\n"
        "clean=%d %d %d %d %d %d %.17g %.17g %d %.17g %d %d %d %d %d %d %.17g %d %d %d %.17g\n"
        "typing=%d %lld %s\n",
        s->edited, s->sel, (long long)(playing ? -2 : s->playhead), s->zoom, (long long)(playing ? -2 : s->view_a),
        s->cleaned, s->auto_on,
        p->quieter_than_db, p->pause_longer_than_s, p->shortest_note_s, p->trim_ends, p->no_split,
        c->hiss_on, c->hiss_strength, c->hum_on, c->hum_f0, c->level_on, c->speed_on, c->speed_coarse,
        c->speed_fine_pct, c->trim_on, c->level_db, c->hum_strength, c->lowcut_on, c->lowcut_hz, c->highcut_on,
        c->highcut_hz, c->clarity_on, c->clarity_db, c->click_on, c->click_strength, c->gate_on, c->gate_db,
        s->renaming, (long long)s->rename_a, s->renaming ? s->title.s : "");
}

static uint64_t jr_view_key(app *a, const review *s)
{
    char rest[2048];
    int n = jr_rest(a, s, rest, sizeof rest);
    return jr_mix(1469598103934665603ull, rest, n > 0 ? (size_t)n : 0);
}

static void jr_write(app *a, review *s)
{
    if (s->state != RV_READY || !s->has_p || !s->p.path) return;
    char rest[2048];
    jr_rest(a, s, rest, sizeof rest);
    size_t cap = strlen(rest) + 64, k = 0;
    for (int i = 0; i < s->n_notes; i++) cap += 64 + 2 * strlen(jr_title(s, i));
    char *t = malloc(cap);
    if (!t) return;
    k += (size_t)snprintf(t + k, cap - k, JR_HEAD "\n%s", rest);
    for (int i = 0; i < s->n_notes; i++) {
        const rv_note *n = &s->notes[i];
        k += (size_t)snprintf(t + k, cap - k, "note=%lld %lld %d ", (long long)n->a, (long long)n->b, n->keep ? 1 : 0);
        for (const char *c = jr_title(s, i); *c && k + 3 < cap; c++) {     /* one line: \ and line ends escaped */
            if (*c == '\\') { t[k++] = '\\'; t[k++] = '\\'; }
            else if (*c == '\n') { t[k++] = '\\'; t[k++] = 'n'; }
            else if (*c != '\r') t[k++] = *c;
        }
        t[k++] = '\n';
        t[k] = 0;
    }
    if (lib_draft_put(a->lib, s->p.path, s->n, t) == TC_OK) {
        s->jr_edit = jr_edit_key(s);
        s->jr_view = jr_view_key(a, s);
        s->jr_at = 0;
    }
    free(t);
}

/* Each frame Review shows: what changed by hand since the last write goes into the library. Nothing
 * changed, nothing is done (and no wake-up is asked for). */
static void jr_tick(app *a, review *s, int now)
{
    if (!s->jr_user || s->state != RV_READY || s->saving || !s->has_p) return;
    if (jr_edit_key(s) != s->jr_edit) { jr_write(a, s); return; }
    if (jr_view_key(a, s) == s->jr_view) { s->jr_at = 0; return; }
    Uint64 t = SDL_GetTicks();
    if (now || (s->jr_at && t >= s->jr_at)) { jr_write(a, s); return; }
    if (!s->jr_at) s->jr_at = t + JR_DELAY_MS;
    app_wake_in(a, (Uint32)(s->jr_at - t + 1));
}

static void jr_restore(app *a, review *s)
{
    char *text = NULL;
    if (lib_draft_get(a->lib, s->p.path, s->n, &text) != TC_OK) return;
    if (strncmp(text, JR_HEAD "\n", strlen(JR_HEAD) + 1)) { free(text); return; }
    int edited = 0, sel = 0, cleaned = 0, auto_on = s->auto_on, have_notes = 0;
    double zoom = 1;
    long long line = -1, view = 0;
    split_params p = s->sp;
    clean_settings c = s->cs;
    rv_note *old = s->notes;
    int n_old = s->n_notes;
    s->notes = NULL;
    s->n_notes = s->cap_notes = 0;
    int ok = 1;
    for (char *l = text + strlen(JR_HEAD) + 1; ok && *l;) {
        char *e = strchr(l, '\n');
        if (e) *e = 0;
        long long na, nb;
        int keep, used = 0;
        if (sscanf(l, "edited=%d", &edited) == 1 || sscanf(l, "sel=%d", &sel) == 1 || sscanf(l, "line=%lld", &line) == 1
            || sscanf(l, "zoom=%lf", &zoom) == 1 || sscanf(l, "view=%lld", &view) == 1
            || sscanf(l, "cleaned=%d", &cleaned) == 1 || sscanf(l, "auto=%d", &auto_on) == 1) {
        } else if (!strncmp(l, "split=", 6)) {
            ok = sscanf(l + 6, "%lg %lg %lg %d %d", &p.quieter_than_db, &p.pause_longer_than_s, &p.shortest_note_s,
                        &p.trim_ends, &p.no_split) == 5;
        } else if (!strncmp(l, "clean=", 6)) {
            ok = sscanf(l + 6, "%d %d %d %d %d %d %lg %lg %d %lg %d %d %d %d %d %d %lg %d %d %d %lg", &c.hiss_on,
                        &c.hiss_strength, &c.hum_on, &c.hum_f0, &c.level_on, &c.speed_on, &c.speed_coarse,
                        &c.speed_fine_pct, &c.trim_on, &c.level_db, &c.hum_strength, &c.lowcut_on, &c.lowcut_hz,
                        &c.highcut_on, &c.highcut_hz, &c.clarity_on, &c.clarity_db, &c.click_on, &c.click_strength,
                        &c.gate_on, &c.gate_db) == 21;
        } else if (sscanf(l, "note=%lld %lld %d %n", &na, &nb, &keep, &used) == 3 && used > 0) {
            ok = na >= 0 && nb > na && nb <= s->n && (!s->n_notes || na >= s->notes[s->n_notes - 1].b);
            char *title = NULL;
            if (ok && l[used]) {                /* unescaped in place: it only gets shorter */
                char *w = l + used;
                for (const char *r = l + used; *r; r++) {
                    if (*r == '\\' && r[1] == 'n') { *w++ = '\n'; r++; }
                    else if (*r == '\\' && r[1] == '\\') { *w++ = '\\'; r++; }
                    else *w++ = *r;
                }
                *w = 0;
                title = dupstr(l + used);
                if (title) utf8_cut(title, TITLE_MAX);
            }
            if (ok && insert_note(s, s->n_notes, na, nb, title, keep != 0) != 0) { free(title); ok = 0; }
            have_notes = 1;
        }
        l = e ? e + 1 : l + strlen(l);
    }
    free(text);
    if (!ok || !have_notes) {                   /* not this program's, or damaged: the split as it came stays */
        free_notes(s);
        free(s->notes);
        s->notes = old;
        s->n_notes = s->cap_notes = n_old;
        s->notes_gen++;
        return;
    }
    for (int k = 0; k < n_old; k++) free(old[k].title);
    free(old);
    s->notes_gen++;
    s->edited = edited != 0;
    s->sp = p;
    s->cs = c;
    s->auto_on = auto_on != 0;
    s->auto_wait = 0;                           /* the knobs as they were, not Auto's anew */
    prune_previews(s, 1);
    s->top = 0;
    select_note(a, s, sel);
    set_cleaned(a, s, cleaned && clean_enabled(&s->cs));
    set_zoom(s, zoom > 0 ? zoom : 1);
    if (view >= 0) s->view_a = view;
    view_clamp(s);
    if (line >= 0 && line < s->n) s->playhead = line;
    want_preview(a, s, s->sel);
    s->jr_user = 1;                             /* what comes back is kept again as it changes */
    s->jr_edit = jr_edit_key(s);
    s->jr_view = jr_view_key(a, s);
    if (!s->jr_said) {
        s->jr_said = 1;
        say(a, s, K_ORANGE, 30000, "restored after an unexpected stop: the cuts, titles and settings of this side");
    }
}

static int rv_event(app *a, void *st, const SDL_Event *e)
{
    review *s = st;
    if (e->type == SDL_EVENT_KEY_DOWN || e->type == SDL_EVENT_TEXT_INPUT || e->type == SDL_EVENT_MOUSE_BUTTON_DOWN ||
        e->type == SDL_EVENT_MOUSE_WHEEL)
        s->jr_user = 1;                         /* from now on its work is kept (jr_tick) */
#if UI_HAS_PINCH
    if (e->type == SDL_EVENT_PINCH_UPDATE) s->jr_user = 1;
#endif
    if (s->renaming && (e->type == SDL_EVENT_TEXT_INPUT || e->type == SDL_EVENT_KEY_DOWN)) {
        int r = on_rename(a, s, e);
        if (r) return 1;
    }
    switch (e->type) {
    case SDL_EVENT_KEY_DOWN: return on_key(a, s, e);
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
        s->type_guard = 0;                      /* a hand on the mouse: typing is over */
        return on_click(a, s, &e->button);
    case SDL_EVENT_MOUSE_WHEEL: return on_wheel(a, s, &e->wheel);
#if UI_HAS_PINCH
    case SDL_EVENT_PINCH_BEGIN: case SDL_EVENT_PINCH_UPDATE: case SDL_EVENT_PINCH_END:
        return on_pinch(a, s, &e->pinch);
#endif
    case SDL_EVENT_MOUSE_MOTION:
        if (s->wave_drag) {
            if (fabsf(e->motion.x - s->drag_x0) >= 3) s->drag_moved = 1;
            drag_line(a, s, e->motion.x);
            return 1;
        }
        if (s->bar_drag) { bar_to(s, e->motion.x); return 1; }
        if (s->scale_drag) { scale_to(a, s, e->motion.x, 0); return 1; }
        if (!s->jog_drag) return 0;
        jog_by(a, s, (e->motion.x - s->jog_x) * 0.05);      /* 20 px a second */
        s->jog_x = e->motion.x;
        return 1;
    case SDL_EVENT_MOUSE_BUTTON_UP:
        if (s->wave_drag) { drag_end(a, s); return 1; }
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
    case KN_LEVEL: {
        double x = reset ? c.level_db : knob_value(v, CLEAN_LEVEL_MIN, CLEAN_LEVEL_MAX, CLEAN_LEVEL_STEP);
        same = k->level_on && fabs(x - k->level_db) < 1e-9;
        k->level_db = x;
        k->level_on = 1;
        break;
    }
    case KN_HUM: {
        int x = reset ? c.hum_strength : (int)knob_value(v, CLEAN_HUM_MIN, CLEAN_HUM_MAX, CLEAN_HUM_STEP);
        same = k->hum_on && x == k->hum_strength;
        k->hum_strength = x;
        k->hum_on = 1;
        break;
    }
    case KN_LOWCUT: {
        int x = reset ? c.lowcut_hz : (int)knob_value(v, CLEAN_LOWCUT_MIN, CLEAN_LOWCUT_MAX, CLEAN_LOWCUT_STEP);
        same = k->lowcut_on && x == k->lowcut_hz;
        k->lowcut_hz = x;
        k->lowcut_on = 1;
        break;
    }
    case KN_HIGHCUT: {
        int x = reset ? c.highcut_hz : (int)knob_value(v, CLEAN_HIGHCUT_MIN, CLEAN_HIGHCUT_MAX, CLEAN_HIGHCUT_STEP);
        same = k->highcut_on && x == k->highcut_hz;
        k->highcut_hz = x;
        k->highcut_on = 1;
        break;
    }
    case KN_CLARITY: {
        double x = reset ? c.clarity_db : knob_value(v, CLEAN_CLARITY_MIN, CLEAN_CLARITY_MAX, CLEAN_CLARITY_STEP);
        same = k->clarity_on && fabs(x - k->clarity_db) < 1e-9;
        k->clarity_db = x;
        k->clarity_on = 1;
        break;
    }
    case KN_CLICK: {
        int x = reset ? c.click_strength : (int)knob_value(v, CLEAN_CLICK_MIN, CLEAN_CLICK_MAX, CLEAN_CLICK_STEP);
        same = k->click_on && x == k->click_strength;
        k->click_strength = x;
        k->click_on = 1;
        break;
    }
    default: {                                          /* KN_GATE */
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
    s->jr_user = 1;
    rename_commit(a, s);                        /* a knob is turned without a click on the screen first */
    if (id == VH_VOLUME) {                      /* the one volume of the app; fine while saving */
        app_set_volume(a, reset ? 67 : (int)lroundf(v * 100));
        return;
    }
    if (id == VH_KNOB && arg == KN_SPEED) {             /* listening only; fine while saving */
        set_speed(a, s, reset ? 1 : speed_of(v));
        return;
    }
    if (id != VH_KNOB || !editable(a, s)) return;
    if (arg == KN_FINE) {
        double nv = reset ? 0 : round(v * 100) / 10 - 5;
        if (fabs(nv - (s->cs.speed_on ? s->cs.speed_fine_pct : 0)) < 1e-9) return;
        s->cs.speed_fine_pct = nv;
        clean_changed(a, s);
        return;
    }
    if (arg >= KN_LEVEL && arg <= KN_GATE) {
        clean_turn(a, s, arg, v, reset);
        return;
    }
    if (arg == KN_STRENGTH) {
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
    if (arg == KN_PAUSE)
        p.pause_longer_than_s = reset ? start.pause_longer_than_s : 0.5 + round(v * 19) * 0.5;
    else if (arg == KN_QUIET)
        p.quieter_than_db = reset ? start.quieter_than_db : 60 - round(v * 25) * 2;
    else if (arg == KN_SHORTEST)
        p.shortest_note_s = reset ? start.shortest_note_s : round(v * 30);
    else return;
    set_split(a, s, &p);
}

static void rv_transport(app *a, void *st, int action)
{
    review *s = st;
    s->jr_user = 1;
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
    ((review *)st)->jr_user = 1;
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
    snprintf(vi->status_sub, sizeof vi->status_sub, DOT "%s", !s->saved ? "not saved yet"
             : saved_changed(s) ? "changes not saved" : "as saved in the Library");
}

static void rv_tick(app *a, void *st)
{
    review *s = st;
    if (s->pending_gen != a->pending_gen) load_pending(a, s);
    if (s->playing >= 0 && !owns_player(a) && !s->play_wait) s->playing = -1;
    if (!s->wave_drag) follow_player(a, s);     /* dragged, the line is where the pointer is */
    drag_edge(a, s);
    if (s->state == RV_READY && s->zoom > max_zoom(s)) set_zoom(s, max_zoom(s));   /* the waveform got wider */
    /* playing, the wheel turns with the line as when it is dragged (a turn is 10 s): a pause stops
     * it, a seek jumps it, double speed turns it twice as fast; a hand on it wins */
    if (s->state == RV_READY) {
        int64_t at = line_at(s);
        if (s->jog_seen >= 0 && at != s->jog_seen && !s->jog_drag && s->sr > 0 && owns_player(a)
            && player_state(a->pl) == PL_PLAYING && !a->set.reduce_motion)
            jog_turn(s, (double)(at - s->jog_seen) / s->sr);
        s->jog_seen = at;
    } else s->jog_seen = -1;
    /* loop: the note again as soon as it has ended */
    if (s->loop && s->playing >= 0 && owns_player(a) && player_state(a->pl) == PL_ENDED) player_pause(a->pl, 0);
    view_follow(s);
    if (s->state == RV_READY) want_clicks(a, s);
    if (s->state == RV_READY) want_vol_hiss(a, s);
    if ((s->confirm == CF_DISCARD || s->confirm == CF_AGAIN || s->confirm == CF_LOSE) &&
        SDL_GetTicks() >= s->confirm_until) s->confirm = 0;
    if (s->saving || s->state == RV_LOADING || s->play_wait || s->clicks_state == 1 || s->side_state == 1 ||
        record_import_progress(a, NULL, NULL))
        app_wake_in(a, 100);
    if (s->hold_db > -200) app_wake_in(a, 200);         /* the held peak falls back */
    if (owns_player(a) && player_state(a->pl) == PL_PLAYING) app_wake_in(a, 50);
    jr_tick(a, s, 0);
}

static void rv_shown(app *a, void *st, int on)
{
    review *s = st;
    s->visible = on;
    s->jog_drag = 0;
    s->wave_drag = 0;
    s->bar_drag = 0;
    s->scale_drag = 0;
    if (on) {
        if (s->pending_gen != a->pending_gen || (a->has_pending && s->state == RV_NONE)) load_pending(a, s);
    } else {
        rename_commit(a, s);
        s->confirm = 0;
        stop_play(a, s);
        jr_tick(a, s, 1);                       /* leaving: the work as it is now */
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
    s->sp_at = -1;
    s->hold_db = -200;
    s->sg_cover = -1;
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
    free(s->deep_mn);
    free(s->deep_mx);
    free_measures(s);
    free(s->vh_todo);
    if (s->has_p) lib_pending_free(&s->p);
    tf_free(&s->title);
    free(s);
}

static const help_row rv_help[] = {
    { "click", "in the sound to put the line there, or hold and drag it along; while a note plays it plays on from where you let go (between notes it stops); zoomed in, drag to an edge and the view moves along" },
    { "view", "Wave, Spectrum or Both over the side: the sound, its spectrogram (low sounds at the bottom, loud ones bright, the Hz scale on the right), or the sound over it; with Cleaned, a note's cleaned copy once it is made" },
    { "panels", "Spectrum: the sound at the line as recorded and cleaned, with the hiss, the hum and the speech band; Meters: what you hear and the side's loudness; Note \xC2\xB7 measured: the chosen note in figures" },
    { "knob", "drag sideways or up, or turn the wheel; double-click: the starting value" },
    { "volume", "the knob beside Original / Cleaned: how loud you hear it, here and in the library" },
    { "speed", "the knob left of Volume: listen faster or slower (0.5 to 2 times); nothing saved changes" },
    { "split", "Fewer notes / More notes: how long a pause must be to start a new note" },
    { "clean", "Off, Light, Strong or Auto cleaning (Auto measures the side: its hiss, hum, rumble and clicks, and sets the knobs to suit it); eight tools: click a tool's name to switch it on or off, turn its knob for how much" },
    { "jog", "drag the wheel sideways or turn it: the line moves along the side" },
    { "options", "Save options beside Save: format, and speech to text with its language and quality" },
    { "title", "click a title to name the note" },
    { "keep", "a note that is not kept is left out of the library; the original file stays whole (Keep all, Drop all)" },
    { "enter", "play the note" },
    { "space", "play or pause" },
    { "\xE2\x86\x91 \xE2\x86\x93", "the note before or after" },
    { "home end", "the first note, the last note" },
    { "\xE2\x86\x90 \xE2\x86\x92", "move the line 1 s; with shift 10 s" },
    { ", .", "5 s back, 5 s on (Back 5 s, Forward 5 s)" },
    { "+ \xE2\x88\x92", "zoom in, zoom out on the waveform, twice as far each time, until about a quarter of a second fills it (the sound's own waves show); to move along: drag the box in the whole-side strip over it, turn the wheel over it, or drag the line to an edge" },
    { "pinch", "two fingers on a touchpad over the side (the sound, the strip over it, the ruler): zoom in or out by any amount; what is under the pointer stays there" },
    { "ctrl wheel", "the same with the wheel over the side: a notch zooms 1.4 times" },
    { "wheel", "zoomed in, over the side: along it (down: later); a sideways swipe on a touchpad and shift+wheel too; over the notes, Split and Clean: scroll" },
    { "l", "play the note again and again" },
    { "[ ]", "the note starts, ends at the line (Start here, End here)" },
    { "< >", "shift with , and . : the cut next to the line 0.5 s earlier, later" },
    { "|", "cut at the line (the \\ key)" },
    { "j", "join with the next note" },
    { "u", "undo my cuts (Split again does the split once more, also without them)" },
    { "x", "keep or drop" },
    { "e", "name the note" },
    { "tab", "naming a note: the next note's title (with shift, the one before)" },
    { "o", "original / cleaned" },
    { "w", "save" },
};

const screen review_screen = {
    "Review", rv_create, rv_destroy, rv_draw, rv_event, rv_tick, NULL, rv_shown, rv_info,
    rv_transport, rv_choose, rv_knob, rv_help, (int)(sizeof rv_help / sizeof *rv_help)
};

/* ---- state for tests and the screenshot mode ---- */

int64_t review_line(app *a) { review *s = self(a); return s ? line_at(s) : 0; }
double review_zoom(app *a) { review *s = self(a); return s ? s->zoom : 1; }
int review_max_zoom(app *a) { review *s = self(a); return s && s->state == RV_READY ? max_zoom(s) : 1; }
int review_dragging(app *a) { review *s = self(a); return s && s->wave_drag; }

int review_view_peaks(app *a)
{
    review *s = self(a);
    if (!s || s->state != RV_READY || !s->nfine || s->wave_w <= 2) return -1;
    int64_t vl = view_len(s);
    int cols = (int)(s->wave_w - 2), step = cols > 1400 ? 2 : 1, nc = cols / step > 2000 ? 2000 : cols / step;
    if ((double)s->n / s->nfine <= (double)vl / nc) return -1;
    int64_t q = vl / DEEP_PER_VIEW < 1 ? 1 : vl / DEEP_PER_VIEW;
    return deep_fits(s, q, s->view_a, s->view_a + vl);
}

void review_zoom_at(app *a, double zoom, double sec)
{
    review *s = self(a);
    if (!s || s->state != RV_READY) return;
    if (sec >= 0) {
        int64_t at = (int64_t)(sec * s->sr);
        s->playhead = at < 0 ? 0 : at >= s->n ? s->n - 1 : at;
        int i = note_at(s, s->playhead);
        if (i >= 0) select_note(a, s, i);
    }
    set_zoom(s, 1);
    set_zoom(s, zoom);
    s->view_a = line_at(s) - view_len(s) / 3;
    view_clamp(s);
    s->seen_line = line_at(s);
}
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
const clean_auto_meas *review_auto_meas(app *a) { review *s = self(a); return s && s->have_am ? &s->am : NULL; }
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
    p.shortest_note_s = st.shortest_note_s;
    set_split(a, s, &p);
    s->auto_on = a->set.clean.auto_on;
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
    if (s->auto_on && !s->have_am && s->side_state == 1) s->auto_wait = 1;
}

float review_spec_cover(app *a) { review *s = self(a); return s ? s->sg_cover : -1; }
void review_wave_rect(app *a, float r[4])
{
    review *s = self(a);
    r[0] = s ? s->wave_x : 0;
    r[1] = s ? s->wave_y : 0;
    r[2] = s ? s->wave_w : 0;
    r[3] = s ? s->wave_h : 0;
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
    if ((s->confirm == CF_DISCARD || s->confirm == CF_AGAIN || s->confirm == CF_LOSE) &&
        SDL_GetTicks() >= s->confirm_until) return 0;
    return s->confirm;
}

int review_working(app *a)
{
    review *s = self(a);
    if (!s || !s->visible) return 0;
    if (s->pending_gen != a->pending_gen || (a->has_pending && s->state == RV_NONE)) return 1;
    if (s->state == RV_LOADING || s->saving || s->play_wait) return 1;
    if (s->state == RV_READY && s->deep_out) return 1;             /* the view's peaks being read */
    if (s->state == RV_READY && s->split_done_gen != s->split_gen) return 1;
    if (s->state == RV_READY && (s->clicks_state == 1 || s->side_state == 1)) return 1;
    if (s->state == RV_READY && (s->vh_state == 1 || s->vh_need)) return 1;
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

const meas_range *review_side_measure(app *a)
{
    review *s = self(a);
    return s && s->state == RV_READY && s->have_ms ? &s->all : NULL;
}

int64_t review_clicks_found(app *a)
{
    review *s = self(a);
    return s && s->clicks_state == 2 && s->clicks_strength == s->cs.click_strength ? s->nclicks : -1;
}

int review_hiss_bins(app *a)
{
    review *s = self(a);
    return s && s->hiss_pw ? SPEC_BINS : 0;
}
