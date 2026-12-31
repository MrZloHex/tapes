/* Record: see record_screen.h. Layout after docs/design/mockup/v2 (demo-*.dc.html). */
#include "record_screen.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "cassette.h"
#include "common.h"
#include "copy_tape.h"
#include "dock.h"
#include "fft.h"
#include "instr.h"
#include "levelhist.h"
#include "loudness.h"
#include "measure.h"
#include "recovery.h"
#include "review_screen.h"
#include "split.h"
#include "utf8.h"
#include "speech.h"
#include "store.h"
#include "tcfile.h"
#include "totape.h"
#include "wav.h"

#define ROW 24
#define LEFT_W 262                      /* default widths of the left and right columns; the centre takes the rest */
#define LEFT_MIN 240
#define RIGHT_W 300
#define RIGHT_MIN 210
#define CENTRE_MIN 600
#define NOTE_H 60                       /* the line under Side: room for the "already has audio" warning and its keys */
#define DECK_BODY_H 180                 /* the Deck: the cassette; beside it the state, the counter and the keys */
#define DECK_H (UI_STRIP + 1 + DECK_BODY_H)
#define SIDE_H 104                      /* Side so far */
#define INPUT_MIN (UI_STRIP + 1 + 6 + 22 + 40 + 14 + 182)    /* the graphs at their least, the lower part with two rows of tiles */
#define TRACK_COL (REC_RATE / 2)        /* track lane: one peak per 0.5 s, as the trend */
#define CHK_MAX 256
#define IN_COL_BLOCKS 2                 /* the level history: 0.1 s columns ... */
#define IN_COLS 1200                    /* ... 2 minutes of them */
#define IN_SHOW 600                     /* Input shows the last 60 s */
#define IN_BLOCKS 1200                  /* blocks kept for the loudness and the DC offset (60 s) */
#define IN_FFT 2048                     /* the live spectrum */
#define HUM_FFT 16384                   /* the hum: a finer spectrum of the quiet input */

enum { V_NONE, V_NOSOUND, V_QUIET, V_GOOD, V_LOUD, V_CLIP };

/* What was ticked off on the recorder for one tape (its switches cannot be set
 * from the dock): MAN/HOLD-REMOTE on REMOTE, the speed switch (the speed that
 * was confirmed, in tenths of cm/s; 0 none), auto reverse off. */
typedef struct {
    int64_t tape;                       /* 0 = the new tape that is not made yet */
    unsigned char remote, speed10, autorev;
} dock_chk;

typedef struct {
    lib_tape *tapes;
    size_t n_tapes;
    double side_s[64][2];               /* digitized per tape and side (first 64 tapes) */
    int64_t made_tape;                  /* the tape the running copy made (taken back if nothing is kept), 0 none */
    int64_t tape_id;                    /* the tape to record onto; 0 = a new tape, made when a copy starts */
    char side;
    double speed;
    int visible;
    int first_cass;                     /* the cassette chosen while the tape is new (CASS) */
    int first_cass_set;                 /* and it was picked on the switch, not left as it starts */
    int64_t cass_tape;                  /* a tape whose cassette was picked on the switch since Tapes started, 0 none */
    int importing;
    struct import_job *imp;             /* the import running (its progress), or NULL */
    char abs[1100], rel[600];           /* the file being recorded */
    int bits;                           /* its bits per sample */
    /* the side as recorded in this visit */
    int ended;                          /* auto-stopped at the end: "side finished" */
    int64_t ended_frames;
    float *track;                       /* peak dBFS per 0.5 s of the recording */
    int n_track, cap_track;
    int64_t track_frames;
    time_t started_at;                  /* the wall clock when the sound began to be recorded, 0 not yet */
    int64_t last_frames;                /* what the last recording kept (finish), for the end of a copy */
    int copy_kept;                      /* the copy that ran last kept a side */
    /* what is said about this recording while it runs */
    int verdict;                        /* the level verdict while recording and since when */
    int64_t verdict_since;              /* frame */
    int64_t clip_at;                    /* frame where clipping held for a second, -1 none */
    int64_t dropped;                    /* frames lost to a slow disk in this copy */
    int clip_told, drop_told;           /* the notices about clipping and lost frames: said once per recording */
    int disk_warned;                    /* little room left on the disk: said once */
    int heard, heard_vol;               /* the play-through as last asked for (rec_tick) */
    /* live text */
    int live_flushing;
    Uint64 live_flush_at;
    /* the dock */
    copy_tape ct;                       /* Copy whole tape */
    int ct_seen;                        /* the end of the last copy was told */
    long ct_floor;                      /* dock tickets up to this one are not the copy's */
    long play_ticket;                   /* the copy's PLAY */
    long stop_ticket;                   /* the last STOP the program sent, for saying when it was not obeyed */
    int stop_told;
    int by_hand;                        /* the recording that runs was started by Record, not by a copy */
    long auto_ticket;                   /* Auto control's PLAY, until the dock answered it; 0 none */
    long long pause_at;                 /* Auto control pressed STOP for a pause: when the recording pauses (ms), 0 none */
    long long auto_play_at;             /* Auto control pressed PLAY then (ms) and nothing was heard yet; 0 none */
    int auto_hear_ms;                   /* record_dock_auto_hear (tests): 0 = AUTO_HEAR_MS */
    long long ct_rewind_end;            /* when the rewind is meant to end (ms ticks), for its bar */
    int ct_hear_ms, ct_max_ms;          /* record_dock_copy_limits (tests): 0 = the usual */
    int ct_turn_ms;                     /* record_dock_copy_turn (tests): 0 = the usual */
    int next_side;                      /* recording side B of an auto reverse copy behind side A, which waits */
    dock_rec_guard recg;                /* REC asks twice */
    dock_status dst;                    /* the dock as of the last tick */
    int dock_up;                        /* it was connected at the last tick */
    int review_held;                    /* the REVIEW key is down */
    int review_sent;                    /* and REVIEW went to the dock: it is held for longer than a click */
    Uint64 review_down;
    Uint64 rev_until, rev_refresh;      /* a timed REVIEW (a quick click): when it ends, last refreshed; 0 none */
    int counter;                        /* the recorder's counter as the user said it, 0..999; -1 not said.
                                         * True only until the tape moves: forgotten when it does or may have */
    dock_chk chk[CHK_MAX];
    int n_chk;
    dock_chk chk_new;                   /* for the new tape */
    /* the input as measured, block by block (in_follow): the level history, the loudness, the
     * DC offset, the pauses of the recording, the analysers */
    lvh lh;                             /* IN_COL columns of 0.1 s: 2 minutes */
    int64_t blk_next;                   /* recorder_blocks: the next block to ask for */
    int64_t blk_seen;                   /* blocks taken in since the input opened */
    float bkms[IN_BLOCKS], bmean[IN_BLOCKS];    /* per block: K-weighted mean square, mean */
    float last_rms;                     /* of the newest block */
    pause_track pauses;                 /* pauses of this recording */
    float *spec, *spec_floor;           /* IN_FFT / 2 + 1 bins: now (smoothed), and the hiss floor */
    int spec_have, floor_n;
    int64_t spec_fed, hum_fed;          /* rec_status.fed at the last update */
    float *hum_pw;                      /* HUM_FFT / 2 + 1 bins: the quiet input, averaged */
    int hum_n, hum_hz;                  /* snapshots taken; the mains hum found (0 none) */
    /* the tape list: the first row shown, the chosen row and the rows that fit when it last scrolled
     * to the chosen one (-1 none) */
    int list_first, list_sel, list_fit;
    float list_wheel;                   /* a touchpad's turn not yet worth a row */
    /* the quick model for live text: found at the last look, and when that was */
    int quick_ok;
    Uint64 quick_at;
    /* layout of the last frame */
    float r_input[4], r_channel[4], r_lang[4], r_list[4];
} recscreen;

static recscreen *self(app *a) { return a->n_screens > TAB_RECORD ? a->state[TAB_RECORD] : NULL; }

static void chk_load(app *a, recscreen *s);
static void dock_drain(app *a, recscreen *s);
static void dock_hold_off(recscreen *s);
static void stop_and_review(app *a, recscreen *s);
static int copy_line(app *a, recscreen *s, const rec_status *st, char *out, size_t n);
static void set_speed(app *a, recscreen *s, int slow, int said);

/* "48 kHz · 24 bit · mono": the format of a file of these bits per sample. */
static const char *format_text(int bits)
{
    return bits == 16 ? "48 kHz" DOT "16 bit" DOT "mono" : "48 kHz" DOT "24 bit" DOT "mono";
}

/* Megabytes (2^20 bytes) of secs of a file of these bits per sample. */
static double file_mb(double secs, int bits) { return secs * REC_RATE * (bits / 8) / 1048576.0; }

/* ---- data ---- */

static const lib_tape *chosen_tape(const recscreen *s)
{
    for (size_t i = 0; i < s->n_tapes; i++)
        if (s->tapes[i].id == s->tape_id) return &s->tapes[i];
    return NULL;
}

static void reload_tapes(app *a, recscreen *s)
{
    lib_tapes_free(s->tapes, s->n_tapes);
    s->tapes = NULL;
    s->n_tapes = 0;
    if (lib_tapes_list(a->lib, &s->tapes, &s->n_tapes) != TC_OK) {
        s->tapes = NULL;
        s->n_tapes = 0;
    }
    memset(s->side_s, 0, sizeof s->side_s);
    lib_note *v;
    size_t n;
    if (lib_notes_all(a->lib, &v, &n) == TC_OK) {
        for (size_t i = 0; i < n; i++)
            for (size_t k = 0; k < s->n_tapes && k < 64; k++)
                if (s->tapes[k].id == v[i].tape_id && v[i].sample_rate > 0) {
                    /* the side reaches as far as its last note */
                    double end = (double)v[i].end_frame / v[i].sample_rate;
                    double *d = &s->side_s[k][v[i].side == 'B'];
                    if (end > *d) *d = end;
                }
        lib_notes_free(v, n);
    }
    if (!chosen_tape(s) && s->tape_id) {                /* gone: a new tape, never another one */
        s->tape_id = 0;
        s->counter = -1;
    }
    chk_load(a, s);
}

static int tape_index(const recscreen *s, int64_t id)
{
    for (size_t i = 0; i < s->n_tapes; i++)
        if (s->tapes[i].id == id) return (int)i;
    return -1;
}

/* The name a new tape gets when its copy starts. */
static void new_tape_name(const recscreen *s, char *out, size_t cap)
{
    snprintf(out, cap, "Tape %02u", (unsigned)(s->n_tapes + 1));
}

/* src into out[cap]; what does not fit is cut at a character (never inside one) and ends in an ellipsis. */
static void fit_text(char *out, size_t cap, const char *src)
{
    size_t n = strlen(src);
    if (n < cap) {
        memcpy(out, src, n + 1);
        return;
    }
    if (cap < 4) {
        if (cap) out[0] = 0;
        return;
    }
    memcpy(out, src, cap - 3);
    out[cap - 3] = 0;
    utf8_cut(out, (int)cap - 4);
    strcat(out, "\xE2\x80\xA6");
}

/* One of Tapes' events in the dock log, its detail fitted to the log's line. */
static void dock_event(app *a, const char *what, const char *detail)
{
    char t[sizeof ((dock_log_line *)0)->text];
    fit_text(t, sizeof t, detail);
    dock_log_event(a->dock, what, t);
}

/* "Tape 01", or "Tape 04 (new)" while the tape is still to be made; a long name ends in an ellipsis. */
static void tape_label(const recscreen *s, char *out, size_t cap)
{
    const lib_tape *t = chosen_tape(s);
    if (t) {
        fit_text(out, cap, t->name);
        return;
    }
    new_tape_name(s, out, cap);
    size_t n = strlen(out);
    snprintf(out + n, cap - n, " (new)");
}

/* Seconds of the side as "1:21" (minutes are not padded). */
static void fmt_len(char *out, size_t cap, double secs)
{
    int t = (int)(secs + 0.5);
    snprintf(out, cap, "%d:%02d", t / 60, t % 60);
}

/* Seconds already digitized from a side of the chosen tape (0: none, or a new tape). */
static double side_has(const recscreen *s, char side)
{
    int i = tape_index(s, s->tape_id);
    return i >= 0 && i < 64 ? s->side_s[i][side == 'B'] : 0;
}

/* The cassette switch, left to right: as stored, and as it reads. */
static const char *const CASS[3] = { "MC-30", "MC-60", "MC-90" };

/* The cassette in the recorder: the chosen tape's, or the one picked for the first tape. */
static const char *cassette(const recscreen *s)
{
    const lib_tape *t = chosen_tape(s);
    return t ? t->cassette : CASS[s->first_cass];
}

/* Its cell on the switch. */
static int cass_cell(const recscreen *s)
{
    int m = lib_cassette_minutes(cassette(s));
    return m == 15 ? 0 : m == 45 ? 2 : 1;
}

/* A tape just picked starts on its first side with nothing digitized yet. */
static void choose_new_tape(recscreen *s);

static void first_free_side(recscreen *s)
{
    int i = tape_index(s, s->tape_id);
    if (i < 0 || i >= 64) return;
    if (s->side_s[i][0] <= 0) s->side = 'A';
    else if (s->side_s[i][1] <= 0) s->side = 'B';
}

static double side_total(const recscreen *s)
{
    return cass_side_seconds(lib_cassette_minutes(cassette(s)), s->speed);
}

/* Was the cassette in the recorder said, or is it only what a tape starts with (MC-60, not a required
 * check)? Any other type was picked by someone. */
static int cass_said(const recscreen *s)
{
    const lib_tape *t = chosen_tape(s);
    if (!t) return s->first_cass_set;
    return strcmp(t->cassette, "MC-60") != 0 || t->id == s->cass_tape;
}

static rec_state rstate(app *a)
{
    rec_status st;
    recorder_status(a->rec, &st);
    return st.state;
}

static int busy(rec_state st) { return st == REC_ARMED || st == REC_RECORDING || st == REC_PAUSED; }

/* The frames the counters show: the side that ended, the recording that runs, else none (what the
 * recorder last counted belongs to a recording that is over). */
static int64_t shown_frames(const recscreen *s, const rec_status *st)
{
    return s->ended ? s->ended_frames : busy(st->state) ? st->frames : 0;
}

/* The silence that ends a side (Preferences, Audio). */
static int autostop_s(const app *a)
{
    int v = a->set.rec_autostop_s;
    return v >= SET_AUTOSTOP_MIN && v <= SET_AUTOSTOP_MAX ? v : REC_AUTOSTOP_S;
}

/* The auto reverse switch's tooltip (static: drawn after the caller returns). */
const char *record_autorev_tip(const app *a)
{
    static char t[400];
    snprintf(t, sizeof t, "The recorder's auto reverse, as you set it on the recorder. On: when side A ends the recorder "
             "turns over and side B follows. A recording keeps both in one file and ends after %d s of silence; "
             "Copy whole tape keeps each side in a file of its own, side B from the silence of the turn, both "
             "waiting in Review.", autostop_s(a));
    return t;
}

/* ---- the dock: what is ticked per tape, the counter ---- */

static int dock_here(const recscreen *s) { return s->dst.connected; }

static dock_chk *chk_find(recscreen *s, int64_t tape)
{
    if (!tape) return &s->chk_new;
    for (int i = 0; i < s->n_chk; i++)
        if (s->chk[i].tape == tape) return &s->chk[i];
    return NULL;
}

static dock_chk *chk_ensure(recscreen *s, int64_t tape)
{
    dock_chk *c = chk_find(s, tape);
    if (c) return c;
    if (s->n_chk >= CHK_MAX) {                          /* the oldest goes */
        memmove(s->chk, s->chk + 1, (CHK_MAX - 1) * sizeof *s->chk);
        s->n_chk--;
    }
    c = &s->chk[s->n_chk++];
    memset(c, 0, sizeof *c);
    c->tape = tape;
    return c;
}

static void chk_load(app *a, recscreen *s)
{
    char path[1200];
    app_path(a, "dock.txt", path, sizeof path);
    FILE *f = fopen(path, "r");
    s->n_chk = 0;
    if (!f) return;
    char line[160];
    while (fgets(line, sizeof line, f)) {
        long long id;
        int r, sp, ar;
        if (sscanf(line, "tape %lld %d %d %d", &id, &r, &sp, &ar) == 4 && id > 0 && s->n_chk < CHK_MAX) {
            dock_chk *c = &s->chk[s->n_chk++];
            c->tape = id;
            c->remote = r != 0;
            c->speed10 = (unsigned char)(sp == 12 || sp == 24 ? sp : 0);
            c->autorev = ar == 1 || ar == 2 ? (unsigned char)ar : 0;
        }
    }
    fclose(f);
}

static void chk_save(app *a, recscreen *s)
{
    char path[1200], tmp[1210];
    app_path(a, "dock.txt", path, sizeof path);
    snprintf(tmp, sizeof tmp, "%s.part", path);
    FILE *f = fopen(tmp, "w");
    if (!f) return;
    fprintf(f, "# Tapes dock: what was ticked off on the recorder, per tape (id remote speed*10 auto-reverse: 0 not said, 1 off, 2 on)\n");
    for (int i = 0; i < s->n_chk; i++) {
        const dock_chk *c = &s->chk[i];
        int known = 0;                                  /* tapes that are gone are left out */
        for (size_t k = 0; k < s->n_tapes; k++)
            if (s->tapes[k].id == c->tape) known = 1;
        if (known && (c->remote || c->speed10 || c->autorev))
            fprintf(f, "tape %lld %d %d %d\n", (long long)c->tape, c->remote, c->speed10, c->autorev);
    }
    int bad = ferror(f);
    if (fclose(f) != 0) bad = 1;
    if (bad || rename(tmp, path) != 0) remove(tmp);
}

static int speed10(const recscreen *s) { return (int)(s->speed * 10 + 0.5); }

/* The three ticks of the chosen tape as the panel shows them. */
static void chk_state(recscreen *s, int out[3])
{
    dock_chk *c = chk_find(s, s->tape_id);
    out[0] = c && c->remote;
    out[1] = c && c->speed10 && c->speed10 == speed10(s);
    out[2] = c ? c->autorev : 0;                        /* 0 not said, 1 off, 2 on */
}

static void chk_toggle(app *a, recscreen *s, int which)
{
    dock_chk *c = chk_ensure(s, s->tape_id);
    int on[3];
    chk_state(s, on);
    if (which == 0) c->remote = !on[0];
    else if (which == 1) c->speed10 = on[1] ? 0 : (unsigned char)speed10(s);
    else c->autorev = on[2] == which - 1 ? 0 : (unsigned char)(which - 1);    /* 2: off (1), 3: on (2); again: not said */
    if (s->tape_id) chk_save(a, s);
}

/* The ticks of a new tape go to the tape that was made for it. */
static void chk_made(app *a, recscreen *s, int64_t id)
{
    dock_chk n = s->chk_new;
    memset(&s->chk_new, 0, sizeof s->chk_new);
    if (!id || !(n.remote || n.speed10 || n.autorev)) return;
    dock_chk *c = chk_ensure(s, id);
    *c = n;
    c->tape = id;
    chk_save(a, s);
}

/* Seconds REVIEW winds a whole side of the cassette back: the longest a held REVIEW key lasts. */
static int full_rewind_s(const recscreen *s)
{
    return dock_auto_rewind_s(lib_cassette_minutes(cassette(s)));
}

/* The counter as said is more than a side of the cassette can show: it does not count from the
 * start of the tape, and a rewind by it would run past the start. */
static int counter_too_large(const recscreen *s)
{
    return s->counter > dock_counter_max(lib_cassette_minutes(cassette(s)));
}

/* Milliseconds a rewind to the start takes from the counter as said: 0 at the start, -1 when it is
 * not said or cannot be. */
static int counter_rewind_ms(const recscreen *s)
{
    return s->counter < 0 || counter_too_large(s) ? -1 : dock_rewind_ms(s->counter);
}

/* The side waits in Review (while recording, the pending side is the recording). */
static int waiting(app *a, int64_t tape, char side)
{
    return a->has_pending && !busy(rstate(a)) && a->pending.tape_id == tape && a->pending.side == side;
}

/* Forgets what was said about the last recording. */
static void track_reset(recscreen *s)
{
    s->verdict = V_NONE;
    s->clip_at = -1;
    s->dropped = 0;
    s->clip_told = s->drop_told = 0;
    s->disk_warned = 0;
}

/* Whether the input is heard now: never, while a side records, or always. */
static int listening(app *a)
{
    if (totape_running(a)) return 0;                    /* Copy to tape: nothing of Tapes' own may reach the dock */
    int m = a->set.rec_speakers;
    return m == 2 || (m == 1 && busy(rstate(a)));
}

/* Opens the chosen input for monitoring when the view shows and nothing waits. */
static void monitor(app *a, recscreen *s)
{
    if (busy(rstate(a))) return;
    recorder_close(a->rec);
    if (!a->has_pending) track_reset(s);                /* a fresh copy: nothing is said yet */
    if ((!s->visible && !ct_running(&s->ct)) || a->has_pending || !a->n_inputs || a->input_sel < 0) return;
    SDL_AudioDeviceID dev = a->virtual_input ? 0 : a->inputs[a->input_sel].id;
    if (recorder_open(a->rec, dev) != 0) {
        app_notice(a, K_RED, 8000, "cannot open %s: %s", a->input_name, SDL_GetError());
        return;
    }
    recorder_set_autostop(a->rec, a->set.rec_autostop);
    recorder_set_autostop_s(a->rec, autostop_s(a));
}

/* ---- recording ---- */

/* Removes a recording and its tape folder if that is left empty. */
static void remove_file(const char *path)
{
    if (!path[0]) return;
    SDL_RemovePath(path);
    char dir[1100];
    snprintf(dir, sizeof dir, "%s", path);
    char *slash = strrchr(dir, '/');
    if (slash) {
        *slash = 0;
        SDL_RemovePath(dir);                            /* fails, harmlessly, unless empty */
    }
}

/* Forgets the pending record of the recording that runs: side B of a copy waits behind side A,
 * which stays. */
static void pending_drop(app *a, recscreen *s)
{
    if (s->next_side) lib_pending_clear_next(a->lib);
    else lib_pending_clear(a->lib);
}

/* A free name for a new side file under audio/tape-<id>/. */
static int side_path(app *a, int64_t tape, char side, char *rel, size_t rcap, char *abs, size_t acap)
{
    char dir[1100], stamp[32];
    snprintf(rel, rcap, "audio/tape-%lld", (long long)tape);
    app_path(a, rel, dir, sizeof dir);
    if (!SDL_CreateDirectory(dir)) return -1;
    time_t now = time(NULL);
    struct tm *tm = localtime(&now);
    if (!tm || !strftime(stamp, sizeof stamp, "%Y%m%d-%H%M%S", tm)) snprintf(stamp, sizeof stamp, "%lld", (long long)now);
    for (int k = 1; k < 100; k++) {
        char extra[8] = "";
        if (k > 1) snprintf(extra, sizeof extra, "-%d", k);
        snprintf(rel, rcap, "audio/tape-%lld/side-%c-%s%s-original.wav", (long long)tape, side, stamp, extra);
        app_path(a, rel, abs, acap);
        if (!SDL_GetPathInfo(abs, NULL)) return 0;
    }
    return -1;
}

static void live_begin(app *a, int64_t frame)
{
    if (!a->set.live_text || !a->live) return;
    live_start(a->live, frame);
    self(a)->live_flushing = 0;
}

/* The side is over: what is left of the draft is turned into text, then the
 * session ends (tick). */
static void live_end(app *a, recscreen *s)
{
    if (!a->live) return;
    live_status ls;
    live_get_status(a->live, &ls);
    if (ls.state == LIVE_OFF) return;
    live_flush(a->live);
    s->live_flushing = 1;
    s->live_flush_at = SDL_GetTicks();
}

/* Makes the new tape the copy goes onto (named like the next in the list, with
 * the cassette in the recorder) and chooses it. 0 on success. */
static int make_tape(app *a, recscreen *s)
{
    char name[32];
    int64_t id;
    new_tape_name(s, name, sizeof name);
    if (lib_tape_create(a->lib, name, CASS[s->first_cass], &id) != TC_OK) {
        app_notice(a, K_RED, 6000, "cannot make the tape: %s", lib_errmsg(a->lib));
        return -1;
    }
    s->tape_id = id;
    if (s->first_cass_set) s->cass_tape = id;           /* its cassette was picked */
    app_library_changed(a);
    if (!chosen_tape(s)) reload_tapes(a, s);
    chk_made(a, s, id);
    return 0;
}

/* Takes back a tape made for a copy that did not start. */
static void unmake_tape(app *a, recscreen *s, int64_t id)
{
    /* what was ticked off for it goes back to the new tape it was made for (chk_made) */
    dock_chk *c = id ? chk_find(s, id) : NULL;
    if (c) {
        if (!(s->chk_new.remote || s->chk_new.speed10 || s->chk_new.autorev)) {
            s->chk_new = *c;
            s->chk_new.tape = 0;
        }
        int i = (int)(c - s->chk);
        memmove(s->chk + i, s->chk + i + 1, (size_t)(s->n_chk - i - 1) * sizeof *s->chk);
        s->n_chk--;
        chk_save(a, s);                                 /* a tape made later with its id starts afresh */
    }
    app_tape_delete(a, id, NULL);
    if (s->tape_id == id) s->tape_id = 0;
    if (s->made_tape == id) s->made_tape = 0;
    app_library_changed(a);
}

/* Auto control works the recorder for the recording that runs: it is on, there is a dock, and the
 * recording is Record's own (a copy presses its own keys). */
static int auto_on(const app *a, const recscreen *s)
{
    return s->by_hand && a->set.dock_autoctl && a->dock && dock_here(s);
}

/* Auto control: the recording runs (Record was pressed, or it goes on after a pause); now PLAY on the
 * recorder. When it cannot be pressed the recording goes on, and what to do is said. */
static void auto_play(app *a, recscreen *s)
{
    s->auto_ticket = 0;
    s->pause_at = 0;
    s->auto_play_at = 0;
    if (!auto_on(a, s)) return;
    dock_hold_off(s);
    dock_rec_disarm(&s->recg);
    long t = dock_send(a->dock, DOCK_CMD_PLAY, 0);
    if (t < 0) {
        app_notice(a, K_RED, 15000, "Auto control: PLAY could not be sent to the dock: press PLAY on the recorder");
        return;
    }
    s->auto_ticket = t;
    s->auto_play_at = (long long)SDL_GetTicks();
    int on[3];
    chk_state(s, on);
    if (!on[0]) app_notice(a, K_ORANGE, 10000, "Auto control pressed PLAY: if the tape does not move, set MAN " DOT
                           " REMOTE on the recorder to REMOTE");
}

/* Auto control: STOP on the recorder. A STOP the dock does not obey is said by dock_tick. */
static void auto_stop_key(app *a, recscreen *s)
{
    s->auto_ticket = 0;                 /* STOP throws away a PLAY still waiting: that is no failure */
    s->pause_at = 0;
    s->auto_play_at = 0;
    if (!auto_on(a, s)) return;
    dock_hold_off(s);
    dock_rec_disarm(&s->recg);
    long t = dock_send(a->dock, DOCK_CMD_STOP, 0);
    if (t > 0) {
        s->stop_ticket = t;
        s->stop_told = 0;
    }
}

/* The recording Record started has ended (Stop, the auto-stop, a problem). */
static void auto_stop(app *a, recscreen *s)
{
    auto_stop_key(a, s);
    s->by_hand = 0;
}

/* Auto control: nothing is heard after its PLAY (no cassette, a flat battery, MAN instead of REMOTE, a
 * loose cable): said once, the recording goes on (a tape may begin with silence). The first moment
 * does not count: the keys and the motor can be heard too. */
#define AUTO_HEAR_MS 30000
#define AUTO_CLICK_MS 2000
static void auto_listen(app *a, recscreen *s, const rec_status *rs)
{
    if (!s->auto_play_at) return;
    int hear = s->auto_hear_ms > 0 ? s->auto_hear_ms : AUTO_HEAR_MS;
    long long t = (long long)SDL_GetTicks() - s->auto_play_at;
    if (t >= (hear / 2 < AUTO_CLICK_MS ? hear / 2 : AUTO_CLICK_MS) && rs->level_db > REC_SOUND_DB) {
        s->auto_play_at = 0;                            /* the tape plays */
    } else if (t >= hear) {
        s->auto_play_at = 0;
        app_notice(a, K_RED, 30000, "no sound since PLAY: check the cassette, the battery, the cable and MAN " DOT " REMOTE");
        app_notify(a, 1, "No sound from the tape. Check the cassette, the battery, the cable and the MAN " DOT " REMOTE switch.");
    }
}

void record_dock_auto_hear(app *a, int ms)
{
    recscreen *s = self(a);
    if (s) s->auto_hear_ms = ms > 0 ? ms : 0;
}

/* A side (or a copy) ended by itself: said outside the window too, or first saved by itself, which says
 * so when it is done. */
static void side_over(app *a, const char *what)
{
    if (a->set.rec_autosave && a->has_pending) review_autosave(a);
    else app_notify(a, 0, "%s", what);
}

/* Pauses the recording, or goes on. With Auto control the tape stops and starts with it: STOP goes out
 * first and the recording pauses when the tape stands still, so what still plays is recorded; going on,
 * it records before PLAY. */
#define AUTO_PAUSE_MS 300
static void rec_pause(app *a, recscreen *s, int paused)
{
    if (!paused) {
        recorder_pause(a->rec, 0);
        auto_play(a, s);
    } else if (auto_on(a, s)) {
        if (s->pause_at) return;                        /* pausing already */
        auto_stop_key(a, s);
        s->pause_at = (long long)SDL_GetTicks() + AUTO_PAUSE_MS;
        app_wake_in(a, AUTO_PAUSE_MS);
    } else {
        recorder_pause(a->rec, 1);
    }
}

int record_start(app *a)
{
    recscreen *s = self(a);
    if (!s || busy(rstate(a))) return -1;
    if (totape_running(a)) {
        app_notice(a, K_ORANGE, 6000, "Copy to tape is writing onto the tape: cancel it first");
        return -1;
    }
    if (a->has_pending && !s->next_side) {              /* side B of a copy waits behind side A */
        if (review_autosaving(a)) app_notice(a, K_ORANGE, 6000, "the side before is being saved: a moment");
        else app_notice(a, K_ORANGE, 6000, "%s", app_pending_says(a));
        return -1;
    }
    if (s->importing) {                 /* it becomes the side in Review when it is in */
        app_notice(a, K_ORANGE, 6000, "a file is being imported: wait for it, then save or discard it in Review");
        return -1;
    }
    if (!a->n_inputs) {
        app_notice(a, K_ORANGE, 6000, "no sound input: plug in the cable");
        return -1;
    }
    if (rstate(a) != REC_MONITORING) monitor(a, s);
    if (rstate(a) != REC_MONITORING) return -1;
    /* a new tape becomes a row only now that a copy really starts; if it does
     * not, the tape goes again */
    int made = 0;
    if (!chosen_tape(s)) {
        if (make_tape(a, s) != 0) return -1;
        made = 1;
    }
    int64_t tape = s->tape_id;
    s->made_tape = made ? tape : 0;
    if (side_path(a, tape, s->side, s->rel, sizeof s->rel, s->abs, sizeof s->abs) != 0) {
        app_notice(a, K_RED, 8000, "cannot make a file in %s/audio", a->root);
        if (made) unmake_tape(a, s, tape);
        return -1;
    }
    /* the pending record first: if the program dies, the side is still found */
    lib_pending p = { s->tape_id, s->side, s->speed, s->rel, REC_RATE, 0 };
    if ((s->next_side ? lib_pending_set_next(a->lib, &p) : lib_pending_set(a->lib, &p)) != TC_OK) {
        app_notice(a, K_RED, 8000, "cannot write to the library: %s", lib_errmsg(a->lib));
        remove_file(s->abs);
        if (made) unmake_tape(a, s, tape);
        return -1;
    }
    recorder_set_autostop(a->rec, a->set.rec_autostop);
    recorder_set_autostop_s(a->rec, autostop_s(a));
    s->bits = a->set.rec_bits == 16 ? 16 : 24;      /* the Recording quality of Preferences */
    recorder_set_bits(a->rec, s->bits);
    if (recorder_start(a->rec, s->abs, a->set.rec_wait || s->next_side) != 0) {     /* side B: from its sound */
        pending_drop(a, s);
        remove_file(s->abs);                        /* the empty file it may have made */
        app_notice(a, K_RED, 8000, "cannot record: %s", SDL_GetError());
        if (made) unmake_tape(a, s, tape);
        return -1;
    }
    if (player_state(a->pl) == PL_PLAYING) player_pause(a->pl, 1);
    a->quit_armed = 0;
    {                                   /* for the notice after an unexpected stop (recovery.h) */
        char act[900];
        snprintf(act, sizeof act, "rec tape=%lld side=%c made=%lld copy=%d autorev=%d path=%s", (long long)tape,
                 s->side, (long long)s->made_tape, ct_running(&s->ct), s->ct.turn_ms > 0 || s->next_side, s->rel);
        rcv_activity(a, act);
    }
    rcv_frame(a);                       /* the pending row on the disk now, not at the next frame */
    app_pending_reload(a);
    s->ended = 0;
    s->counter = -1;                    /* a recording: the tape plays, by the recorder's own key or the copy's */
    s->started_at = 0;
    s->last_frames = 0;
    s->n_track = 0;
    s->track_frames = 0;
    pause_reset(&s->pauses);
    track_reset(s);
    live_begin(a, 0);
    if (a->dock && dock_here(s)) {
        char nm[64], det[200];
        tape_label(s, nm, sizeof nm);
        snprintf(det, sizeof det, "%s" DOT "side %c" DOT "%s", nm, s->side, path_name(s->rel));
        dock_event(a, "recording started", det);
    }
    s->by_hand = !ct_running(&s->ct);
    auto_play(a, s);
    return 0;
}

/* Ends the recording; returns frames kept (the file and pending record are
 * removed when nothing was recorded). */
static int64_t finish(app *a, recscreen *s)
{
    int64_t frames = 0;
    int rc = recorder_stop(a->rec, &frames);
    a->quit_armed = 0;
    s->last_frames = frames;
    if (frames > 0) s->copy_kept = 1;
    if (frames == 0) {
        remove_file(s->abs);
        pending_drop(a, s);
        if (s->made_tape && s->made_tape == s->tape_id) unmake_tape(a, s, s->made_tape);   /* no empty tape stays */
    } else if (rc != 0) {
        app_notice(a, K_RED, 10000, "the file could not be written completely; what was written is kept");
    }
    s->next_side = 0;
    rcv_activity(a, NULL);
    app_pending_reload(a);
    live_end(a, s);
    return frames;
}

static void stop_and_review(app *a, recscreen *s)
{
    if (!busy(rstate(a))) return;
    if (ct_running(&s->ct)) ct_cancel(&s->ct, (long long)SDL_GetTicks());     /* stopping ends the copy: STOP to the dock */
    int64_t f = finish(a, s);
    dock_drain(a, s);
    auto_stop(a, s);
    if (f == 0) {
        app_notice(a, K_ORANGE, 6000, "nothing was recorded");
        monitor(a, s);
        return;
    }
    recorder_close(a->rec);
    app_set_tab(a, TAB_REVIEW);
}

void record_stop_keep(app *a)
{
    recscreen *s = self(a);
    if (s && busy(rstate(a))) finish(a, s);
}

void record_discard(app *a)
{
    recscreen *s = self(a);
    if (!s) return;
    if (ct_running(&s->ct)) ct_cancel(&s->ct, (long long)SDL_GetTicks());
    int gone = 0;
    if (busy(rstate(a))) {
        int64_t f;
        recorder_stop(a->rec, &f);
        remove_file(s->abs);
        pending_drop(a, s);
        s->next_side = 0;
        app_pending_reload(a);
        auto_stop(a, s);
        gone = 1;
    } else if (s->ended && a->has_pending && !a->pending_saved && a->pending.path && !strcmp(a->pending.path, s->rel)) {
        remove_file(s->abs);
        lib_pending_clear(a->lib);
        app_pending_reload(a);
        s->ended = 0;
        gone = 1;
    }
    if (gone) {
        s->last_frames = 0;
        /* the tape made for it goes too, unless something of it was saved meanwhile: no empty tape stays */
        if (s->made_tape && s->made_tape == s->tape_id && !a->has_pending) {
            reload_tapes(a, s);
            int i = tape_index(s, s->made_tape);
            if (i >= 0 && (i >= 64 || (s->side_s[i][0] <= 0 && s->side_s[i][1] <= 0))) unmake_tape(a, s, s->made_tape);
        }
        s->made_tape = 0;
    }
    if (gone) rcv_activity(a, NULL);
    if (a->live) live_stop(a->live);
    dock_drain(a, s);
}

/* Ends a recording for a reason the user did not choose. */
static void stop_for(app *a, recscreen *s, const char *why)
{
    ct_recording_ended(&s->ct, (long long)SDL_GetTicks(), 0, why);
    if (s->by_hand) app_notify(a, 1, "The recording stopped: %s. What was recorded is kept.", why);  /* a copy says its own */
    int64_t frames = finish(a, s);
    dock_drain(a, s);
    auto_stop(a, s);
    recorder_close(a->rec);
    if (frames) app_notice(a, K_RED, 30000, "%s: recording stopped, %lld s kept for Review", why,
                           (long long)(frames / REC_RATE));
    else app_notice(a, K_RED, 30000, "%s: recording stopped, nothing was recorded", why);
}

void record_select(app *a, int64_t tape_id, char side, double speed)
{
    recscreen *s = self(a);
    if (!s || busy(rstate(a))) return;
    reload_tapes(a, s);
    int64_t tape0 = s->tape_id;
    char side0 = s->side;
    if (tape_id) {
        s->tape_id = tape_id;
        if (!chosen_tape(s)) reload_tapes(a, s);
        first_free_side(s);
    }
    if (side == 'A' || side == 'B') s->side = side;
    if (speed > 0) s->speed = speed;
    if (s->tape_id != tape0 || s->side != side0) s->counter = -1;       /* another tape or side in the recorder */
}

/* ---- synthetic and file audio (screenshot mode) ---- */

static void follow(app *a, recscreen *s, const rec_status *rs);
static void rec_tick(app *a, void *st_);

/* Feeds n samples as the input would, following the recording every 5 s of
 * audio. live: also lets the draft keep up, as it would at real time. */
static void feed(app *a, const float *x, int64_t n, int live)
{
    recscreen *s = self(a);
    const int64_t step = REC_RATE;                      /* as often as the views follow a real one, near enough */
    for (int64_t at = 0; at < n; at += step) {
        int64_t k = n - at < step ? n - at : step;
        for (int64_t i = 0; i < k; i += REC_BLOCK)
            recorder_feed(a->rec, x + at + i, k - i < REC_BLOCK ? k - i : REC_BLOCK);
        while (recorder_backlog(a->rec) > REC_BLOCK) SDL_Delay(1);   /* the counter is what is in the file */
        rec_status rs;
        recorder_status(a->rec, &rs);
        if (s) follow(a, s, &rs);
        if (!live || !a->live || !a->set.live_text) continue;
        Uint64 until = SDL_GetTicks() + 60000;
        for (;;) {
            live_status ls;
            live_get_status(a->live, &ls);
            double fed = (double)rs.frames / REC_RATE;
            if (ls.state == LIVE_OFF || ls.state == LIVE_NO_MODEL || ls.state == LIVE_FAILED) break;
            if (ls.pieces_s + ls.skipped_s >= fed - LIVE_PIECE_S || SDL_GetTicks() > until) break;
            SDL_Delay(20);
        }
    }
}

void record_feed_demo(app *a, double seconds)
{
    enum { CH = 4800 };
    float buf[CH];
    uint32_t seed = 7;
    double ph = 0, amp = 0.3, phrase_end = 0, gap_end = 0, t = 0;
    int64_t total = (int64_t)(seconds * REC_RATE);
    for (int64_t at = 0; at < total; at += CH) {
        int64_t k = total - at < CH ? total - at : CH;
        for (int64_t i = 0; i < k; i++, t += 1.0 / REC_RATE) {
            seed = seed * 1664525u + 1013904223u;
            float noise = ((float)(seed >> 9) / 4194304.0f - 1.0f) * 0.004f;
            if (t >= phrase_end && t >= gap_end) {             /* next phrase after a pause */
                double r1 = (double)(seed >> 8) / 16777216.0;
                gap_end = t + 0.3 + 1.5 * r1;
                phrase_end = gap_end + 4 + 10 * r1;
                amp = 0.25 + 0.4 * r1;
                if (seconds - t < 25 && seconds - t > 1) amp = 0.5;
            }
            double v = 0;
            if (t >= gap_end && t < phrase_end) {
                double f0 = 125 + 30 * sin(t * 2.1) + 12 * sin(t * 13.0);
                ph += 2 * 3.14159265358979 * f0 / REC_RATE;
                double word = fmax(0, sin(t * 2 * 3.14159265358979 / 0.42)) * (0.55 + 0.45 * sin(t * 1.7));
                double phrase = 0.6 + 0.4 * sin(t * 0.61) * sin(t * 0.27 + 1);
                if (seconds - t < 0.4) phrase *= 0.35;                 /* the last syllable fades */
                for (int h = 1; h <= 6; h++) v += sin(h * ph) / h;
                v *= amp * word * phrase / 2.0;
            }
            buf[i] = (float)v + noise;
        }
        feed(a, buf, k, 0);
    }
}

void record_feed_end(app *a)
{
    enum { CH = REC_RATE };
    float buf[CH];
    uint32_t seed = 11;
    for (int i = 0; i < CH; i++) {
        seed = seed * 1664525u + 1013904223u;
        buf[i] = ((float)(seed >> 9) / 4194304.0f - 1.0f) * 0.002f;   /* tape hiss after the last word */
    }
    for (int k = 0; k < autostop_s(a) + 1; k++) feed(a, buf, CH, 0);
    /* the end is handled where the app handles it: in the view's tick */
    rec_tick(a, self(a));
}

int record_feed_wav(app *a, const char *path, double seconds)
{
    float *x = NULL;
    int64_t n = 0;
    int sr = 0;
    if (wav_read(path, &x, &n, &sr) != TC_OK || sr <= 0 || n <= 0) {
        free(x);
        return -1;
    }
    /* to the input's rate (linear: this is for checks, not for keeping) */
    int64_t m = (int64_t)((double)n * REC_RATE / sr);
    float *y = malloc((size_t)(m + REC_RATE) * sizeof *y);
    if (!y) {
        free(x);
        return -1;
    }
    for (int64_t i = 0; i < m; i++) {
        double p = (double)i * sr / REC_RATE;
        int64_t j = (int64_t)p;
        double f = p - (double)j;
        /* at -6 dB: where a recorder with its volume wheel set well sits */
        y[i] = (float)(0.5 * (x[j] * (1 - f) + (j + 1 < n ? x[j + 1] : x[j]) * f));
    }
    free(x);
    memset(y + m, 0, REC_RATE * sizeof *y);           /* a second of pause between repeats */
    /* the file again and again until `seconds` (0: once) */
    int64_t want = seconds > 0 ? (int64_t)(seconds * REC_RATE) : m;
    for (int64_t done = 0; done < want;) {
        int64_t k = m + REC_RATE;
        if (k > want - done) k = want - done;
        feed(a, y, k, 1);
        done += k;
    }
    free(y);
    return 0;
}

/* ---- import ---- */

typedef struct import_job {
    char src[1100], dst[1100], rel[600];
    int64_t tape;
    char side;
    double speed;
    int rc, sample_rate;
    int made_tape;                      /* the tape was made for this file: it goes if the file does not come in */
    SDL_AtomicInt permille;             /* how far, 0..1000; -1: the length is not known */
    SDL_AtomicInt *stopping;            /* the app is quitting: stop copying */
} import_job;

static void import_run(void *d)
{
    import_job *j = d;
    wav_reader *r;
    wav_writer *w;
    wav_info info;
    j->rc = wav_reader_open(j->src, &r, &info);
    if (j->rc != TC_OK) return;
    j->sample_rate = info.sample_rate;
    /* any format the app reads comes in as a WAV side: 24 bit if the file has
     * more than 16 (24-bit and float WAV, 24-bit FLAC), else 16 */
    j->rc = wav_writer_open_bits(j->dst, info.sample_rate, info.bits > 16 ? 24 : 16, &w);
    if (j->rc == TC_OK) {
        float *buf = malloc(65536 * sizeof *buf);
        int64_t got = buf ? 1 : TC_E_NOMEM, done = 0;
        SDL_SetAtomicInt(&j->permille, info.frames > 0 ? 0 : -1);
        while (buf && (got = wav_reader_read(r, buf, 65536)) > 0 && wav_writer_append(w, buf, got) == TC_OK) {
            done += got;
            rcv_crash_point("import-copy");     /* tests: the program killed halfway */
            if (SDL_GetAtomicInt(j->stopping)) { got = TC_E_IO; break; }
            if (info.frames > 0) SDL_SetAtomicInt(&j->permille, (int)(done >= info.frames ? 1000 : done * 1000 / info.frames));
        }
        if (got < 0) j->rc = (int)got;
        else if (got > 0) j->rc = TC_E_IO;
        free(buf);
        int rc2 = wav_writer_close(w);
        if (j->rc == TC_OK) j->rc = rc2;
        if (j->rc == TC_OK) tc_fsync_parent(j->dst);   /* its name on the disk before the library names it */
        if (j->rc != TC_OK) SDL_RemovePath(j->dst);
    }
    wav_reader_close(r);
}

static void import_done(void *ctx, void *d)
{
    app *a = ctx;
    import_job *j = d;
    recscreen *s = a ? self(a) : NULL;
    if (!a) {
        if (j->rc == TC_OK) SDL_RemovePath(j->dst);   /* shutting down: no pending record for it */
        free(j);
        return;
    }
    if (s) {
        s->importing = 0;
        if (s->imp == j) s->imp = NULL;
    }
    a->notice[0] = 0;                                   /* "importing ..." is over */
    rcv_activity(a, NULL);
    int kept = 0;
    if (j->rc != TC_OK) {
        app_notice(a, K_RED, 10000, "cannot import %s: %s", j->src, tc_strerror(j->rc));
    } else if (a->has_pending || busy(rstate(a))) {
        /* a side came first (it cannot, but never replace one): the copy goes */
        SDL_RemovePath(j->dst);
        app_notice(a, K_ORANGE, 10000, "%s was not imported: a side is waiting in Review", path_name(j->src));
    } else {
        lib_pending p = { j->tape, j->side, j->speed, j->rel, j->sample_rate, 0 };
        if (lib_pending_set(a->lib, &p) != TC_OK) {
            SDL_RemovePath(j->dst);
            app_notice(a, K_RED, 10000, "cannot write to the library: %s", lib_errmsg(a->lib));
        } else {
            kept = 1;
            app_pending_reload(a);
            recorder_close(a->rec);
            app_set_tab(a, TAB_REVIEW);
        }
    }
    if (!kept && j->made_tape) {
        remove_file(j->dst);                            /* its folder, if empty */
        if (s) {
            unmake_tape(a, s, j->tape);
        } else {
            app_tape_delete(a, j->tape, NULL);
        }
    }
    free(j);
}

void record_import(app *a, const char *path)
{
    recscreen *s = self(a);
    if (!s) return;
    if (busy(rstate(a))) {
        app_notice(a, K_ORANGE, 6000, "recording: stop it before importing");
        return;
    }
    if (a->has_pending) {
        app_notice(a, K_ORANGE, 6000, "%s", app_pending_says(a));
        return;
    }
    if (s->importing) return;
    if (!chosen_tape(s)) reload_tapes(a, s);
    import_job *j = calloc(1, sizeof *j);
    if (!j) return;
    /* a file brought in without a tape chosen goes onto a new one */
    if (!chosen_tape(s)) {
        if (make_tape(a, s) != 0) {
            free(j);
            return;
        }
        j->made_tape = 1;
    }
    snprintf(j->src, sizeof j->src, "%s", path);
    j->tape = s->tape_id;
    j->side = s->side;
    j->speed = s->speed;
    j->stopping = &a->stopping;
    if (side_path(a, j->tape, j->side, j->rel, sizeof j->rel, j->dst, sizeof j->dst) != 0) {
        app_notice(a, K_RED, 8000, "cannot make a file in %s/audio", a->root);
        if (j->made_tape) unmake_tape(a, s, j->tape);
        free(j);
        return;
    }
    s->importing = 1;
    s->imp = j;
    /* the copy is loose until the pending row names it: cut off halfway, the next start removes it */
    const char *loose = j->rel;
    lib_loose_add(a->lib, &loose, 1);
    char act[900];
    snprintf(act, sizeof act, "import tape=%lld made=%lld path=%s", (long long)j->tape,
             (long long)(j->made_tape ? j->tape : 0), j->rel);
    rcv_activity(a, act);
    app_notice(a, K_TEXT, 60000, "importing %s" ELLIPSIS, path_name(path));
    jobs_submit_lane(a->jobs, JOB_LANE_LIBRARY, import_run, import_done, j);
}

static void SDLCALL file_chosen(void *ud, const char *const *list, int filter)
{
    app *a = ud;
    (void)filter;
    if (!list || !list[0]) return;                  /* cancelled or failed */
    SDL_Event e;
    SDL_zero(e);
    e.type = a->ev_file;
    e.user.data1 = SDL_strdup(list[0]);
    if (!SDL_PushEvent(&e)) SDL_free(e.user.data1);
}

int record_import_progress(app *a, float *frac, const char **name)
{
    recscreen *s = self(a);
    if (!s || !s->importing || !s->imp) return 0;
    int pm = SDL_GetAtomicInt(&s->imp->permille);
    if (frac) *frac = pm < 0 ? -1 : pm / 1000.0f;
    if (name) *name = path_name(s->imp->src);
    return 1;
}

void record_choose_import(app *a)
{
    /* every format the app reads (the list of formats a side is stored in,
     * so M4A only in a build with it); they are told apart by their content */
    static char pattern[96];
    static SDL_DialogFileFilter filters[2] = { { "Audio files", pattern }, { "All files", "*" } };
    size_t n = 0;
    pattern[0] = 0;
    for (int i = 0; i < store_count(); i++) {
        const store_codec *c = store_codec_at(i);
        if (!c || !c->ext || c->ext[0] != '.') continue;
        n += (size_t)snprintf(pattern + n, sizeof pattern - n, "%s%s", n ? ";" : "", c->ext + 1);
        if (c->format == AF_OPUS) n += (size_t)snprintf(pattern + n, sizeof pattern - n, ";ogg");
        if (n >= sizeof pattern - 8) break;
    }
    if (a->win) SDL_ShowOpenFileDialog(file_chosen, a, a->win, filters, 2, NULL, false);
}

/* ---- setup actions ---- */

static void set_cassette(app *a, recscreen *s, int cell)
{
    if (cell < 0 || cell > 2) return;
    const lib_tape *t = chosen_tape(s);
    if (!t) {
        s->first_cass = cell;           /* kept for the tape the first recording makes */
        s->first_cass_set = 1;
        return;
    }
    s->cass_tape = t->id;
    if (cass_cell(s) == cell) return;
    if (lib_tape_set_cassette(a->lib, t->id, CASS[cell]) != TC_OK)
        app_notice(a, K_RED, 6000, "cannot change the tape: %s", lib_errmsg(a->lib));
    app_library_changed(a);
}

static void toggle_option(app *a, int o)
{
    if (o == RO_AUTOSTOP) {
        a->set.rec_autostop = !a->set.rec_autostop;
        recorder_set_autostop(a->rec, a->set.rec_autostop);
        recorder_set_autostop_s(a->rec, autostop_s(a));
    } else if (o == RO_SPEAKERS) {
        a->set.rec_speakers = (a->set.rec_speakers + 1) % 3;      /* the M key goes round */
    } else if (o == RO_WAIT) {
        a->set.rec_wait = !a->set.rec_wait;
    } else if (o == RO_AUTOSAVE) {
        a->set.rec_autosave = !a->set.rec_autosave;
    }
    app_save_settings(a);
}

static void toggle_live(app *a)
{
    a->set.live_text = !a->set.live_text;
    app_save_settings(a);
    if (!a->live) return;
    if (!a->set.live_text) {
        live_stop(a->live);
    } else {
        rec_status st;
        recorder_status(a->rec, &st);
        if (busy(st.state)) live_begin(a, st.frames);
    }
}

void record_set_live_text(app *a, int on)
{
    if ((a->set.live_text != 0) != (on != 0)) toggle_live(a);
}

int record_set_option(app *a, int which, int on)
{
    if (busy(rstate(a))) return -1;                         /* set before a side, as on Record */
    int *v = which == 0 ? &a->set.rec_autostop : &a->set.rec_wait;
    if ((*v != 0) != (on != 0)) toggle_option(a, which == 0 ? RO_AUTOSTOP : RO_WAIT);
    return 0;
}

void record_set_autostop_s(app *a, int seconds)
{
    a->set.rec_autostop_s = seconds >= SET_AUTOSTOP_MIN && seconds <= SET_AUTOSTOP_MAX ? seconds : REC_AUTOSTOP_S;
    recorder_set_autostop_s(a->rec, autostop_s(a));
    app_save_settings(a);
}

/* ---- the input as measured ---- */

static fft_plan in_plan, hum_plan;
static int in_plan_ok, hum_plan_ok;

/* Forgets what was measured of the input (it was opened again). */
static void in_reset(recscreen *s)
{
    lvh_reset(&s->lh);
    s->blk_next = s->blk_seen = 0;
    s->last_rms = LVH_NONE;
    s->spec_have = s->floor_n = 0;
    s->spec_fed = s->hum_fed = 0;
    s->hum_n = s->hum_hz = 0;
}

/* The hiss floor and the speech level of the last n columns (the low and high percentile of
 * their RMS, as split_measure takes them). */
static float in_floor(const recscreen *s, int n) { return lvh_rms_pct(&s->lh, n, 0.10); }
static float in_speech(const recscreen *s, int n) { return lvh_rms_pct(&s->lh, n, 0.95); }

/* Loudness of the last 3 s (60 blocks), LUFS; MEAS_NONE without them. */
static float in_lufs_s(const recscreen *s)
{
    int64_t n = s->blk_seen < 60 ? s->blk_seen : 60;
    if (n < 20) return MEAS_NONE;                       /* a second at least */
    double sum = 0;
    for (int64_t k = 1; k <= n; k++) sum += s->bkms[(s->blk_seen - k) % IN_BLOCKS];
    double l = lufs_of_power(sum / (double)n);
    return l > LUFS_NONE ? (float)l : MEAS_NONE;
}

/* The DC offset: the mean of the samples of the last minute, as a fraction of full scale. */
static int in_dc(const recscreen *s, double *dc)
{
    int64_t n = s->blk_seen < IN_BLOCKS ? s->blk_seen : IN_BLOCKS;
    if (n < 20) return 0;
    double sum = 0;
    for (int64_t k = 1; k <= n; k++) sum += s->bmean[(s->blk_seen - k) % IN_BLOCKS];
    *dc = sum / (double)n;
    return 1;
}

/* Where the peaks of the speech sit over the last 10 s: the 80th percentile of the 0.1 s
 * columns with sound; MEAS_NONE without any. */
static float in_speech_peak(const recscreen *s)
{
    float pk[100], v[100];
    lvh_get(&s->lh, 100, pk, NULL);
    int n = 0;
    for (int i = 0; i < 100; i++)
        if (pk[i] > REC_SOUND_DB) v[n++] = pk[i];
    if (n < 3) return MEAS_NONE;
    for (int i = 1; i < n; i++)                         /* insertion sort: at most 100 */
        for (int j = i; j > 0 && v[j - 1] > v[j]; j--) {
            float t = v[j];
            v[j] = v[j - 1];
            v[j - 1] = t;
        }
    return v[(int)(0.8 * (n - 1) + 0.5)];
}

/* Takes in the blocks the recorder measured since the last call, and now and then a spectrum:
 * the level history, the pauses of the recording, the live spectrum with its hiss floor, and the
 * mains hum of the quiet input. Timed by the audio taken in, so fed audio gives the same. */
static void in_follow(app *a, recscreen *s, const rec_status *rs)
{
    if (rs->state == REC_OFF) return;
    if (rs->blocks < s->blk_next) in_reset(s);          /* the input was opened again */
    enum { MAXB = 512 };
    rec_block b[MAXB];
    for (int guard = 0; guard < 8; guard++) {
        int64_t next;
        int n = recorder_blocks(a->rec, s->blk_next, b, MAXB, &next);
        /* the thresholds of a pause: where quiet starts between this side's hiss and speech */
        float fl = in_floor(s, IN_SHOW), sp = in_speech(s, IN_SHOW);
        double thr = fl > LVH_NONE && sp > LVH_NONE ? split_threshold_db(fl, sp, -a->set.split.quiet_db > 0 ? -a->set.split.quiet_db : 30)
                                                    : REC_SILENCE_DB;
        s->pauses.min_blocks = (int64_t)(a->set.split.pause_s * REC_RATE / REC_BLOCK + 0.5);
        if (s->pauses.min_blocks < 1) s->pauses.min_blocks = 1;
        for (int i = 0; i < n; i++) {
            lvh_add(&s->lh, b[i].peak_db, b[i].rms_db);
            s->bkms[s->blk_seen % IN_BLOCKS] = b[i].kms;
            s->bmean[s->blk_seen % IN_BLOCKS] = b[i].mean;
            s->blk_seen++;
            s->last_rms = b[i].rms_db;
            if (b[i].recorded) pause_feed(&s->pauses, b[i].rms_db < thr, b[i].frame, REC_BLOCK);
        }
        s->blk_next = next;
        if (n < MAXB) break;
    }
    /* the spectrum, 15 times a second of input; the hiss floor from the quiet moments */
    if (!in_plan_ok) in_plan_ok = fft_plan_init(&in_plan, IN_FFT) == TC_OK ? 1 : -1;
    if (in_plan_ok > 0 && s->spec && rs->fed - s->spec_fed >= REC_RATE / 15) {
        static float x[IN_FFT], re[IN_FFT], im[IN_FFT], pw[IN_FFT / 2 + 1];
        s->spec_fed = rs->fed;
        if (recorder_recent(a->rec, x, IN_FFT)) {
            fft_power(&in_plan, x, re, im, pw);
            for (int k = 0; k <= IN_FFT / 2; k++) s->spec[k] = s->spec_have ? 0.5f * (s->spec[k] + pw[k]) : pw[k];
            s->spec_have = 1;
            float fl = in_floor(s, IN_SHOW);
            if (fl > LVH_NONE && s->last_rms <= fl + 3) {
                float k0 = s->floor_n ? 0.15f : 1;
                for (int k = 0; k <= IN_FFT / 2; k++) s->spec_floor[k] += k0 * (pw[k] - s->spec_floor[k]);
                s->floor_n++;
            }
        }
    }
    /* the hum: once a second, a fine spectrum of the input when it is quiet */
    if (!hum_plan_ok) hum_plan_ok = fft_plan_init(&hum_plan, HUM_FFT) == TC_OK ? 1 : -1;
    if (hum_plan_ok > 0 && s->hum_pw && rs->fed - s->hum_fed >= REC_RATE) {
        static float x[HUM_FFT], re[HUM_FFT], im[HUM_FFT], pw[HUM_FFT / 2 + 1];
        s->hum_fed = rs->fed;
        if (recorder_recent(a->rec, x, HUM_FFT)) {
            double sq = 0;
            for (int i = 0; i < HUM_FFT; i++) sq += (double)x[i] * x[i];
            /* only the quiet input (no more than 3 dB over the hiss): a voice's harmonics are no hum */
            float db = meas_db(sq / HUM_FFT), fl = in_floor(s, IN_SHOW);
            if (db > MEAS_NONE && fl > LVH_NONE && db <= fl + 3) {
                fft_power(&hum_plan, x, re, im, pw);
                float k0 = s->hum_n ? 0.2f : 1;
                for (int k = 0; k <= HUM_FFT / 2; k++) s->hum_pw[k] += k0 * (pw[k] - s->hum_pw[k]);
                s->hum_n++;
                if (s->hum_n >= 5) {
                    float o50[5], o60[5];
                    double bin = (double)REC_RATE / HUM_FFT;
                    int f50 = meas_hum_lines(s->hum_pw, HUM_FFT / 2 + 1, bin, 50, o50);
                    int f60 = meas_hum_lines(s->hum_pw, HUM_FFT / 2 + 1, bin, 60, o60);
                    s->hum_hz = f50 >= 2 && f50 >= f60 ? 50 : f60 >= 2 ? 60 : 0;
                }
            }
        }
    }
}

int record_input_levels(app *a, int m, float *pk, float *rms)
{
    recscreen *s = self(a);
    if (!s || !s->lh.cap || m <= 0) return 0;
    return lvh_get(&s->lh, m, pk, rms);
}

/* ---- the level verdict ---- */

/* Loudest of the last `cols` trend columns (0.5 s each). */
static float recent_peak(const rec_status *st, int cols)
{
    float m = -200;
    for (int i = REC_TREND - cols; i < REC_TREND; i++)
        if (st->trend[i] > m) m = st->trend[i];
    if (st->hold_db > m) m = st->hold_db;
    return m;
}

static int verdict_of(app *a, const rec_status *st)
{
    if (st->state == REC_OFF) return V_NONE;
    if (st->stalled && !a->virtual_input) return V_NOSOUND;
    float pk = recent_peak(st, 20);                 /* the last 10 s */
    if (pk >= -0.5f) return V_CLIP;
    if (pk < REC_SOUND_DB) return V_NOSOUND;
    if (pk > REC_LIMIT_DB) return V_LOUD;
    if (pk < -24) return V_QUIET;
    return V_GOOD;
}

/* ---- drawing ---- */


/* Lines of msg wrapped to w and drawn right-aligned, the first at centre cy; what does not
 * fit in `lines` lines is cut with an ellipsis. */
static void str_r_wrap(ui *u, ui_font f, float right, float cy, float w, float lh, int lines, const char *msg,
                       uint32_t rgb)
{
    ui_span sp[6];
    int nl = ui_wrap(u, f, msg, w, sp, 6);
    if (nl > 6) nl = 6;
    for (int l = 0; l < nl && l < lines; l++) {
        char buf[200];
        const char *p = msg + sp[l].start;
        int n = sp[l].len;
        if (l == lines - 1 && l < nl - 1) {                 /* more follows: this one takes the rest, cut */
            ui_str_fit(u, f, right - w, cy + l * lh, w, p, rgb);
            break;
        }
        if (n > (int)sizeof buf - 1) n = (int)sizeof buf - 1;
        memcpy(buf, p, (size_t)n);
        buf[n] = 0;
        ui_str_r(u, f, right, cy + l * lh, buf, rgb);
    }
}

/* ---- the left column: Tape, On the recorder, Options ---- */

/* "A 11:08 · B 13:20" for tape i: what is digitized per side ("A review" while it waits in
 * Review), or a dash. */
static void side_lengths(app *a, const recscreen *s, size_t i, char *out, size_t cap)
{
    const lib_tape *t = &s->tapes[i];
    size_t n = 0;
    out[0] = 0;
    for (int sd = 0; sd < 2; sd++) {
        char v[24];
        if (waiting(a, t->id, sd ? 'B' : 'A')) snprintf(v, sizeof v, "%c review", sd ? 'B' : 'A');
        else if (i < 64 && s->side_s[i][sd] > 0) {
            char len[16];
            fmt_len(len, sizeof len, s->side_s[i][sd]);
            snprintf(v, sizeof v, "%c %s", sd ? 'B' : 'A', len);
        } else continue;
        n += (size_t)snprintf(out + n, cap - n, "%s%s", n ? DOT : "", v);
    }
    if (!n) snprintf(out, cap, DASH);
}

/* The room the line under Side takes: the warning with its keys, else one line. */
static float side_note_h(app *a, const recscreen *s, int locked)
{
    const lib_tape *t = chosen_tape(s);
    if (locked || waiting(a, t ? t->id : 0, s->side) || side_has(s, s->side) <= 0) return 22;
    return NOTE_H;
}

/* The line under Side: the copy that runs, a side waiting in Review, or the
 * warning that the side already has audio (with what to do about it). */
static void draw_side_note(app *a, recscreen *s, float x, float y, float w, int locked)
{
    ui *u = &a->ui;
    ui_font f = ui_f(T_SANS, 11);
    const lib_tape *t = chosen_tape(s);
    double have = side_has(s, s->side);
    if (locked) {
        ui_str_fit(u, f, x, y + 7, w, "recording this side", UK(u, K_DIM));
    } else if (waiting(a, t ? t->id : 0, s->side)) {
        ui_str_fit(u, f, x, y + 7, w, "this side is waiting in Review", UK(u, K_ORANGE));
    } else if (have > 0) {
        char nm[72], len[16], msg[240];                 /* 16 characters of up to 4 bytes, and the ellipsis */
        fmt_middle(nm, sizeof nm, t ? t->name : "", 16);
        fmt_len(len, sizeof len, have);
        snprintf(msg, sizeof msg, "Side %c of %s already has %s copied: a new copy is added after it", s->side, nm, len);
        ui_span sp[4];
        int nl = ui_wrap(u, f, msg, w, sp, 4);
        if (nl > 2) nl = 2;
        for (int l = 0; l < nl; l++) ui_strn(u, f, x, y + 7 + l * 14, msg + sp[l].start, sp[l].len, UK(u, K_ORANGE));
        float by = y + nl * 14 + 4, bw = (w - 6) / 2;
        ui_key(u, x, by, bw, 22, "New tape", KEY_PLAIN, 0, RH_WARN_NEW, 0);
        ui_key(u, x + bw + 6, by, bw, 22, "Other side", KEY_PLAIN, 0, RH_WARN_OTHER, 0);
    } else {
        char msg[64];
        snprintf(msg, sizeof msg, "Nothing copied from side %c yet", s->side);
        ui_str_fit(u, f, x, y + 7, w, msg, UK(u, K_DIM));
    }
}

static float tape_min_h(void) { return UI_STRIP + 1 + 4 + 2 * ROW + 4 + (24 + 6) + NOTE_H + 6; }
/* the tape panel's default: the list up to 7 rows, then the Side switch and the note */
static float tape_h(const recscreen *s)
{
    size_t rows = s->n_tapes + 1;
    return UI_STRIP + 1 + 4 + (float)(rows > 7 ? 7 : rows) * ROW + 4 + (24 + 6) + NOTE_H + 6;
}
#define KV_H 18                         /* a row of readings */
static float recorder_h(void) { return UI_STRIP + 1 + 10 + 3 * 32 + 4 + 14 + 8 + 1 + 6 + 3 * KV_H + 4; }
static float options_min_h(void) { return UI_STRIP + 1 + 8 + 3 * 24 + 18 + 4 + 14 + 5 + 24 + 10; }
static float file_min_h(void) { return UI_STRIP + 1 + 8 + 8 * KV_H + 8 + 4 + 8; }

static void draw_tape_panel(app *a, recscreen *s, float x, float y, float w, float h, int locked)
{
    ui *u = &a->ui;
    float top = ui_panel(u, x, y, w, h, "Tape", locked ? "locked" : NULL);
    ui_hit(u, x, y, w, h, RH_TAPEPANEL, 0);
    if (!locked) {
        ui_hb(u, x + w - 6, y + UI_STRIP / 2 + 0.5f, "+ New tape", UK(u, K_ACCENT), RH_NEWTAPE, 1);
        ui_tip(u, "The tape is made when the copy starts");
    }
    ui_font b = ui_body(u), m = ui_f(T_MONO, 11);
    float cy = top + 4, rx = x + 1, rw = w - 2;
    /* the list: the new tape first (the default), then the tapes of the library with what is
     * digitized of each side; it keeps the room the rest leaves, scrolls to the one chosen when it
     * changes, and with the wheel */
    int fit = (int)((y + h - (4 + 24 + 6 + side_note_h(a, s, locked) + 6) - cy) / ROW);
    if (fit < 2) fit = 2;
    int rows = (int)s->n_tapes + 1, ti = tape_index(s, s->tape_id) + 1;
    if (ti != s->list_sel || fit != s->list_fit) {
        s->list_sel = ti;
        s->list_fit = fit;
        if (ti < s->list_first) s->list_first = ti;
        if (ti >= s->list_first + fit) s->list_first = ti - fit + 1;
    }
    if (s->list_first > rows - fit) s->list_first = rows - fit;
    if (s->list_first < 0) s->list_first = 0;
    int first = s->list_first;
    s->r_list[0] = rx;
    s->r_list[1] = cy;
    s->r_list[2] = rw;
    s->r_list[3] = (float)(rows < fit ? rows : fit) * ROW;
    if (rows > fit) {                                   /* where the rows shown are in the list */
        float lh = (float)fit * ROW;
        ui_rect(u, rx + rw - 3, cy + lh * first / rows, 2, fmaxf(6, lh * fit / rows), UK(u, K_DIM));
    }
    for (int r = first; r < rows && r < first + fit; r++) {
        int on = r == ti;
        if (on) {
            ui_rect(u, rx, cy, rw, ROW, UK(u, K_KEY));
            ui_rect(u, rx, cy, 3, ROW, UK(u, K_ACCENT));
        }
        char info[48], fresh[48];
        const char *name = fresh;                       /* the whole name: ui_str_fit shortens it */
        if (r == 0) {
            new_tape_name(s, fresh, sizeof fresh);
            snprintf(info, sizeof info, DASH);
        } else {
            name = s->tapes[r - 1].name ? s->tapes[r - 1].name : "";
            side_lengths(a, s, (size_t)r - 1, info, sizeof info);
        }
        float iw = ui_str_w(u, m, info);
        uint32_t fg = on ? UK(u, K_ACCENT) : UK(u, K_TEXT);
        float nw = rw - 32 - iw;
        float used = ui_str_fit(u, b, rx + 12, cy + ROW / 2, nw, name, fg);
        if (r == 0 && used + 36 < nw) ui_str(u, b, rx + 12 + used + 6, cy + ROW / 2, "new", UK(u, K_DIM));
        ui_str(u, m, rx + rw - 10 - iw, cy + ROW / 2, info, UK(u, K_DIM));
        if (!locked) ui_hit(u, rx, cy, rw, ROW, r == 0 ? RH_NEWTAPE : RH_TAPE, r == 0 ? 0 : r - 1);
        cy += ROW;
    }
    cy += 4;

    float px = x + 10, pw = w - 20;
    const char *sides[2] = { "Side A", "Side B" };
    ui_seg(u, px, cy, pw, 24, sides, 2, s->side == 'B', 0, locked ? 0 : RH_SIDE);
    cy += 24 + 6;
    draw_side_note(a, s, px, cy, pw, locked);
}

/* One row of On the recorder: a label and a segmented switch. */
static void rec_row(ui *u, float px, float pw, float lw, float cy, const char *label, const char *const *cells, int n,
                    int sel, int dim, int id, const char *tip)
{
    ui_str_fit(u, ui_f(T_SANS, 12), px, cy + 12, lw - 2, label, UK(u, K_KEYTEXT));
    ui_seg(u, px + lw, cy, pw - lw, 24, cells, n, sel, dim, id);
    if (tip && id) ui_tip(u, tip);
}

static void draw_recorder_panel(app *a, recscreen *s, float x, float y, float w, float h, int locked)
{
    ui *u = &a->ui;
    float top = ui_panel(u, x, y, w, h, "On the recorder", NULL);
    float px = x + 10, pw = w - 20, cy = top + 10;
    float lw = ui_str_w(u, ui_f(T_SANS, 12), "MAN " DOT " REMOTE") + 12;
    if (pw - lw < 112) lw = pw - 112;
    int dock = dock_here(s), on[3];
    chk_state(s, on);
    int lk = locked ? -1 : 0;
    static const char *const cass[3] = { "30", "60", "90 min" };
    rec_row(u, px, pw, lw, cy, "Cassette", cass, 3, cass_cell(s), lk, locked ? 0 : RH_CASSETTE,
            "The cassette in the recorder: sets how long a side is");
    cy += 32;
    static const char *const speeds[2] = { "2.4 cm/s", "1.2" };
    /* with a dock the speed counts as set once it was chosen here for this tape */
    int sp = s->speed < 1.8 ? 1 : 0;
    rec_row(u, px, pw, lw, cy, "Speed switch", speeds, 2, dock && !on[1] ? -1 : sp, lk, locked ? 0 : RH_SPEED,
            "The recorder's speed switch. With a dock, choose it once for the tape (here or on Dock): Copy whole tape needs it");
    cy += 32;
    static const char *const ar[2] = { "Off", "On" };
    rec_row(u, px, pw, lw, cy, "Auto reverse", ar, 2, on[2] - 1, 0, RH_DOCK_AUTOREV,
            record_autorev_tip(a));
    cy += 32;
    ui_str_fit(u, ui_f(T_SANS, 11), px, cy + 3 + 7, pw, "Set these on the L400 itself.", UK(u, K_DIM));
    cy += 14 + 8;
    /* the side and the tape it runs on: a side's length, its tape (seconds times the speed) and what
     * of it has gone by */
    ui_rect(u, x + 1, cy, w - 2, 1, UK(u, K_ROWLINE));
    cy += 6 + KV_H / 2;
    rec_status st;
    recorder_status(a->rec, &st);
    double total = side_total(s), secs = (double)shown_frames(s, &st) / REC_RATE;
    if (!busy(st.state) && !s->ended) secs = 0;
    char v[48], len[16];
    fmt_mmss(len, sizeof len, total);
    in_row(u, px, cy, pw, "One side", len, 0);
    cy += KV_H;
    snprintf(v, sizeof v, "%.1f m", total * s->speed / 100);
    in_row(u, px, cy, pw, "Tape length", v, 0);
    cy += KV_H;
    snprintf(v, sizeof v, "%.1f m" DOT "%.0f %%", secs * s->speed / 100, total > 0 ? fmin(100, 100 * secs / total) : 0);
    in_row(u, px, cy, pw, "Tape passed", v, 0);
}

static void draw_options(app *a, recscreen *s, float x, float y, float w, float h, int locked)
{
    (void)s;
    ui *u = &a->ui;
    float top = ui_panel(u, x, y, w, h, "Options", NULL);
    static const char *const title[RO_COUNT] = { "Stop at the end", "", "Start with the sound", "Save by itself" };
    /* static: the tooltips are drawn after this returns */
    static char stop_note[32], stop_tip[96], sil_tip[120];
    int as = autostop_s(a);
    snprintf(stop_note, sizeof stop_note, DOT "%d s of silence", as);
    snprintf(stop_tip, sizeof stop_tip, "Stops by itself after %d s of silence at the end of the side", as);
    snprintf(sil_tip, sizeof sil_tip, "The silence so far (quieter than " MINUS "50 dB); at %d s the side ends by itself",
             as);
    const char *const note[RO_COUNT] = { stop_note, "", "", a->set.rec_autostop ? "" : DOT "needs Stop at the end" };
    const char *const tip[RO_COUNT] = { stop_tip, "", "Recording begins when the sound does",
        "A side that ended by itself goes into the Library without Review: split and cleaned as a new side is there. "
        "One with no note in it, or with another tape's header, waits in Review" };
    int on[RO_COUNT] = { a->set.rec_autostop, 0, a->set.rec_wait, a->set.rec_autosave };
    float cy = top + 8 + 11;
    for (int o = 0; o < RO_COUNT; o++) {
        if (o == RO_SPEAKERS) continue;             /* its own switch, below */
        ui_clip(u, x + 1, cy - 11, w - 2, 22);
        /* how a side is saved can still be changed while it is recorded; the others are set before */
        int fixed = o == RO_AUTOSAVE ? !a->set.rec_autostop : locked;
        ui_toggle(u, x + 10, cy, title[o], note[o], on[o], fixed, fixed ? 0 : RH_OPTION, o);
        ui_unclip(u);
        if (!fixed) ui_tip(u, tip[o]);
        cy += 24;
        if (o == RO_AUTOSTOP) {
            /* the silence that counts towards it, while recording */
            rec_status st;
            recorder_status(a->rec, &st);
            int counting = st.state == REC_RECORDING && a->set.rec_autostop;
            double sil = counting ? (double)st.silent / REC_RATE : 0;
            char t[32];
            if (counting) snprintf(t, sizeof t, "%.1f / %d s", sil, as);
            else snprintf(t, sizeof t, DASH " / %d s", as);
            ui_font mf = ui_f(T_MONO, 12);
            float tw = ui_str_w(u, mf, t), bx = x + 32, bw = w - 10 - tw - 12 - bx;
            ui_str(u, mf, x + w - 10 - tw, cy - 5, t, counting ? UK(u, K_TEXT) : UK(u, K_DIM));
            if (bw > 20) in_bar(u, bx, cy - 6, bw, 2, counting ? (float)(sil / as) : 0, UK(u, K_ACCENT));
            ui_hit(u, x + 10, cy - 12, w - 20, 14, RH_NONE_TIP, 0);
            ui_tip(u, sil_tip);
            cy += 18;
        }
    }
    /* hearing the input can change while recording; the others are set before */
    cy += -11 + 4;
    ui_label(u, x + 10, cy + 7, "Listen", UK(u, K_DIM));
    cy += 14 + 5;
    static const char *const when[3] = { "Off", "Recording", "Always" };
    ui_seg(u, x + 10, cy, w - 20, 24, when, 3, a->set.rec_speakers, 0, RH_LISTEN);
    ui_tip(u, "Hear the input through the speakers (the M key goes round)");
}

/* ---- the centre column: Deck (below), Side so far, Input ---- */

/* What the Deck's headline says. */
static void headline(app *a, recscreen *s, const rec_status *st, const char **head, int *k, char *sub, size_t cap,
                     int *open_review)
{
    *open_review = 0;
    if (ct_running(&s->ct)) {                           /* Copy whole tape: the copy is in charge */
        int on[3];
        chk_state(s, on);
        if (on[2] == 2 && s->side == 'A') snprintf(sub, cap, "Copy whole tape" DOT "side A, then B (auto reverse)");
        else snprintf(sub, cap, "Copy whole tape" DOT "side %c", s->side);
        if (busy(st->state)) {
            *head = "COPYING";
            *k = K_RED;
        } else if (s->ct.state == CT_REWIND) {
            *head = "REWINDING";
            *k = K_ORANGE;
        } else {
            *head = "STARTING";
            *k = K_ORANGE;
        }
        return;
    }
    switch (st->state) {
    case REC_RECORDING:
        *head = "RECORDING";
        *k = K_RED;
        if (!a->set.rec_autostop) snprintf(sub, cap, "auto-stop off");
        else if (st->heard && st->silent >= 5 * REC_RATE)
            snprintf(sub, cap, "silence" DOT "stops in %lld s", (long long)(autostop_s(a) - st->silent / REC_RATE));
        else snprintf(sub, cap, "%s", format_text(s->bits));
        return;
    case REC_ARMED:
        *head = "WAITING";
        *k = K_ORANGE;
        snprintf(sub, cap, "press PLAY on the recorder");
        return;
    case REC_PAUSED:
        *head = "PAUSED";
        *k = K_ORANGE;
        snprintf(sub, cap, "input is not being recorded");
        return;
    default:
        break;
    }
    if (s->ended) {
        *head = "SIDE FINISHED";
        *k = K_GREEN;
        snprintf(sub, cap, "auto-stopped");
        *open_review = a->has_pending;
    } else if (a->has_pending) {
        *head = a->pending_saved ? "SIDE IN REVIEW" : "SIDE WAITING";
        *k = K_ORANGE;
        snprintf(sub, cap, "%s it in Review first", a->pending_saved ? "save or close" : "save or discard");
        *open_review = 1;
    } else if (!a->n_inputs) {
        *head = "NO INPUT";
        *k = K_RED;
        snprintf(sub, cap, "plug in the cable");
    } else {
        *head = "READY";
        *k = K_TEXT;
        snprintf(sub, cap, "%s", format_text(a->set.rec_bits));
    }
}

/* Side so far: the track of the recording (waveform so far, the pauses over the split's pause
 * length, the playhead, the ruler). */
static void draw_side(app *a, recscreen *s, float x, float y, float w, float h, const rec_status *st)
{
    ui *u = &a->ui;
    double total = side_total(s), secs = (double)shown_frames(s, st) / REC_RATE;
    int bits = s->rel[0] ? s->bits : a->set.rec_bits;
    char title[48], meta[160], a1[16], a2[16];
    fmt_mmss(a1, sizeof a1, secs);
    fmt_mmss(a2, sizeof a2, total);
    snprintf(title, sizeof title, "Side %c so far", s->side);
    snprintf(meta, sizeof meta, "%s of about %s" DOT "%s" DOT "%.1f MB", a1, a2, format_text(bits), file_mb(secs, bits));
    float top = ui_panel(u, x, y, w, h, title, NULL);
    /* the counter after the title, the pauses at the right */
    {
        const ui_theme *t = u->t;
        ui_font tf = { (uint8_t)(t->strip_semi ? T_SEMI : T_SANS), 1, t->strip_px, t->strip_ls };
        float ax = x + 10 + ui_str_w(u, tf, title) + 10, cy = y + UI_STRIP / 2.0f + 0.5f;
        char pz[64] = "";
        int recorded = busy(st->state) || s->ended;
        if (recorded) {
            int np = s->pauses.n;
            char ps[16];
            snprintf(ps, sizeof ps, "%.0f", a->set.split.pause_s);
            snprintf(pz, sizeof pz, "%d pause%s over %s s so far", np, np == 1 ? "" : "s", ps);
        }
        float pw_ = pz[0] ? ui_str_w(u, in_cap(), pz) + 14 : 0, room = x + w - 10 - pw_ - ax;
        ui_str_fit(u, in_cap(), ax, cy, room, meta, UK(u, K_DIM));
        if (pz[0] && room > 80) {
            float px_ = x + w - 10 - pw_ + 14;
            ui_str(u, in_cap(), px_, cy, pz, UK(u, K_DIM));
            float tx = px_ - 8, ty = cy;
            float xs[3] = { tx - 4, tx, tx + 4 }, ys[3] = { ty - 3, ty + 3, ty - 3 };
            ui_area(u, xs, ys, 3, ty - 3, UK(u, K_ACCENT), 1);
            ui_hit(u, px_ - 14, y + 4, pw_, UI_STRIP - 8, RH_NONE_TIP, 0);
            ui_tip(u, "Pauses as long as Review's PAUSE so far (marked on the lane): where Review is likely to cut the side into notes");
        }
    }

    float lx = x + 10, lw = w - 20, ly = top + 9, lh = h - 1 - (ly - y) - 24;
    if (lh < 20) lh = 20;
    ui_rect(u, lx, ly, lw, lh, UK(u, K_ROOT));
    ui_font tf = in_ax();
    /* minutes between labels: the smallest step that leaves room for them */
    static const int steps[] = { 5, 10, 15, 30 };
    int step = 30;
    for (int k = 0; k < 4; k++)
        if (total > 0 && lw * (float)(steps[k] * 60 / total) >= 56) {
            step = steps[k];
            break;
        }
    float lbw = ui_str_w(u, tf, "00:00"), ty = ly + lh + 12;
    for (int m = 0; m * 60 <= total + 1; m += step) {
        float fx = lx + (float)(m * 60 / total) * lw;
        char lb[16];
        snprintf(lb, sizeof lb, "%02d:00", m);
        int last = m * 60 >= total - 1, end_label = (int)lround(total) % (step * 60) < 2;
        if (m == 0) ui_str(u, tf, fx, ty, lb, UK(u, K_FAINT));
        else if (last) ui_str_r(u, tf, fx, ty, lb, UK(u, K_FAINT));
        else if (!end_label || fx + lbw / 2 < lx + lw - 8 - lbw - 8)       /* clear of the end's label */
            ui_str_c(u, tf, fx, ty, lb, UK(u, K_FAINT));
        ui_rect(u, floorf(fx), ly + lh, 1, 3, UK(u, K_LEDOFF));
    }
    float f = total > 0 ? (float)(secs / total) : 0;
    if (f > 1) f = 1;
    float pxp = lx + f * lw;
    ui_hatch(u, pxp, ly, lx + lw - pxp, lh);
    int cols = s->n_track;
    if (pxp - lx >= 1 && cols > 0) {
        /* the peaks against full scale, mirrored about the middle */
        int nb = (int)(pxp - lx);
        if (nb > cols * 4) nb = cols * 4;
        if (nb > 2048) nb = 2048;
        if (nb > 0) {
            static float lin[1 << 16], v[2048], tops[2048], bots[2048];
            static uint32_t cc[2048];
            int nc = cols > (int)(sizeof lin / sizeof *lin) ? (int)(sizeof lin / sizeof *lin) : cols;
            const float *tr = s->track + (cols - nc);
            for (int i = 0; i < nc; i++) {
                float d = (tr[i] - REC_METER_MIN) / -REC_METER_MIN;
                lin[i] = d < 0.02f ? 0.02f : d > 1 ? 1 : d;
            }
            peaks_to(lin, nc, v, nb);
            float cwid = (pxp - lx) / nb, mid = ly + lh / 2;
            for (int i = 0; i < nb; i++) {
                float hh = (lh - 6) * 0.5f * v[i];
                tops[i] = mid - hh;
                bots[i] = mid + hh;
                cc[i] = UK(u, K_WAVE);
            }
            ui_columns(u, lx, cwid, nb, tops, bots, cc, 0.9f);
        }
    }
    /* the pauses: a mark at the top and a dashed line where each began */
    if ((busy(st->state) || s->ended) && total > 0)
        for (int i = 0; i < s->pauses.n; i++) {
            float mx = roundf(lx + lw * (float)((double)s->pauses.at[i] / REC_RATE / total)) + 0.5f;
            if (mx > pxp) continue;
            ui_dashed(u, mx, ly + 6, mx, ly + lh, 1, 2, 2, UK(u, K_ACCENT), 0.6f);
            float xs[3] = { mx - 4, mx, mx + 4 }, ys[3] = { ly, ly + 6, ly };
            ui_area(u, xs, ys, 3, ly, UK(u, K_ACCENT), 1);
        }
    if (st->state != REC_OFF || s->ended || secs > 0) ui_rect(u, pxp - 1, ly, 2, lh, UK(u, K_RED));
}

/* The Channel drop-down's value: the setting, and what Auto uses now. */
static void channel_value(app *a, const rec_status *st, char *out, size_t cap)
{
    static const char *const name[REC_CH_COUNT] = { "Auto", "Left", "Right", "Both" };
    static const char *const side[REC_CH_COUNT] = { "", "left", "right", "both" };
    int m = a->set.rec_channel >= 0 && a->set.rec_channel < REC_CH_COUNT ? a->set.rec_channel : REC_CH_AUTO;
    if (st->channels == 1) snprintf(out, cap, "Mono");
    else if (m == REC_CH_AUTO && (st->channels == 2 || st->channel_fixed) && st->state != REC_OFF && st->channel > REC_CH_AUTO &&
             st->channel < REC_CH_COUNT)
        snprintf(out, cap, "Auto" DOT "%s", side[st->channel]);
    else snprintf(out, cap, "%s", name[m]);
}

/* Width of a drop-down button with this label and value (cut to max). */
static float dd_w(ui *u, const char *label, const char *value, float max)
{
    ui_font b = ui_body(u);
    float w = 8 + ui_str_w(u, b, label) + 7 + ui_str_w(u, b, value) + 26;
    return w > max ? max : w;
}

/* Input's lower part: the verdict line, the PEAK / RMS bars with their scale, the tiles (one row
 * of 9 when there is room, else two of 5 with Lost buffers). */
static int in_tile_rows(float pw) { return pw >= 9 * 88 + 8 * 6 ? 1 : 2; }
static float in_lower_h(int rows) { return 8 + 24 + 4 + 13 + 3 + 9 + 15 + 6 + rows * IN_TILE_H + (rows - 1) * 6 + 10; }
#define IN_LABEL_H 22                   /* "Level · last 60 s" over the graphs */
#define IN_GRAPH_MIN (40 + IN_AX_H)

/* A small key of a graph's legend: a dashed line sample and its word, drawn leftwards from right;
 * returns the new right edge. */
static float legend_dash(ui *u, float right, float cy, const char *word, uint32_t rgb)
{
    ui_font f = in_cap();
    float tw = ui_str_w(u, f, word);
    ui_str(u, f, right - tw, cy, word, UK(u, K_DIM));
    ui_dashed(u, right - tw - 16, cy + 0.5f, right - tw - 4, cy + 0.5f, 1.2f, 3, 2, rgb, 1);
    return right - tw - 16 - 8;
}

/* Input: the sound's source and channel in the header; the level history of the last minute
 * beside the live spectrum; the verdict with the PEAK and RMS bars; the readings. */
static void draw_input(app *a, recscreen *s, float x, float y, float w, float h, const rec_status *st)
{
    ui *u = &a->ui;
    float top = ui_panel(u, x, y, w, h, "Input", NULL);

    /* where the sound comes from: the input and the side of it, in the header; both are set
     * before recording */
    char in[300], ch[48];
    input_value(a, in, sizeof in);
    channel_value(a, st, ch, sizeof ch);
    int rec_on = busy(st->state);
    int ch_off = rec_on || st->channels == 1;
    float dh = 20, dy = y + (UI_STRIP - dh) / 2 + 0.5f;
    float chw = dd_w(u, "Channel", ch, w * 0.3f), inw = dd_w(u, "From", in, w * 0.5f - 10);
    float chx = x + w - 6 - chw, inx = chx - 6 - inw;
    s->r_input[0] = inx;
    s->r_input[1] = dy;
    s->r_input[2] = inw;
    s->r_input[3] = dh;
    ui_dd(u, inx, dy, inw, dh, "From", in, rec_on ? 0 : RH_DD_INPUT, 0);
    if (rec_on) ui_rrect_a(u, inx + 1, dy + 1, inw - 2, dh - 2, u->t->r_field - 1, UK(u, K_WELL), 0.55f);
    s->r_channel[0] = chx;
    s->r_channel[1] = dy;
    s->r_channel[2] = chw;
    s->r_channel[3] = dh;
    ui_dd(u, chx, dy, chw, dh, "Channel", ch, ch_off ? 0 : RH_DD_CHANNEL, 0);
    if (ch_off) {
        ui_rrect_a(u, chx + 1, dy + 1, chw - 2, dh - 2, u->t->r_field - 1, UK(u, K_WELL), 0.55f);
        ui_hit(u, chx, dy, chw, dh, RH_NONE_TIP, 0);             /* only to say why */
        ui_tip(u, rec_on ? "Locked while recording" : "This input has one channel: there is nothing to choose");
    } else ui_tip(u, "The side of a stereo input that is recorded; Auto finds the one with the sound");

    int live = st->state != REC_OFF;
    float px = x + 10, pw = w - 20;
    int rows = in_tile_rows(pw);
    float lower = in_lower_h(rows);
    float gy = top + 6, gh = y + h - 1 - lower - gy - IN_LABEL_H;
    if (gh < IN_GRAPH_MIN) gh = IN_GRAPH_MIN;
    float sw = fmaxf(170, fminf(pw * 0.36f, 420)), lw = pw - sw - 16;
    float fl = live ? in_floor(s, IN_SHOW) : LVH_NONE, sp = live ? in_speech(s, IN_SHOW) : LVH_NONE;
    ui_font lab = { T_SEMI, 0, 11.5f, 0.02f };

    /* the level of the last 60 s */
    {
        float cy = gy + IN_LABEL_H / 2;
        ui_str(u, lab, px, cy, "Level" DOT "last 60 s", UK(u, K_TEXT));
        float r = px + lw;
        if (lw > 300) {
            r = legend_dash(u, r, cy, "hiss", ui_mix(UK(u, K_TEXT), UK(u, K_ACCENT), 0.3f));
            r = legend_dash(u, r, cy, "limit", UK(u, K_RED));
            ui_str_r(u, in_cap(), r, cy, "peak and RMS", UK(u, K_DIM));
        }
        static float pk[IN_SHOW], rm[IN_SHOW];
        if (live) lvh_get(&s->lh, IN_SHOW, pk, rm);
        in_hist g = { .pk = live ? pk : NULL, .rms = live ? rm : NULL, .n = IN_SHOW, .lo = -66, .hi = 0, .limit_db = REC_LIMIT_DB,
                      .hiss_db = fl, .span_s = 60, .axis = 1 };
        in_history(u, px, gy + IN_LABEL_H, lw, gh, &g);
        ui_hit(u, px + IN_AX_W, gy + IN_LABEL_H, lw - IN_AX_W, gh - IN_AX_H, RH_NONE_TIP, 0);
        ui_tip(u, "The input of the last 60 s: the peaks (light) and the loudness (RMS, dark) every 0.1 s; dashed red the "
                  "limit, dashed light the hiss of the input (its quietest tenth)");
    }
    /* the spectrum now */
    {
        float sx = px + lw + 16, cy = gy + IN_LABEL_H / 2;
        ui_str(u, lab, sx, cy, "Spectrum" DOT "now", UK(u, K_TEXT));
        if (sw > 200) ui_str_r(u, in_cap(), sx + sw, cy, "2048-point FFT", UK(u, K_DIM));
        in_spec g = { .pw = live && s->spec_have ? s->spec : NULL, .nb = IN_FFT / 2 + 1, .bin_hz = (double)REC_RATE / IN_FFT,
                      .floor_pw = live && s->floor_n ? s->spec_floor : NULL, .hum = live ? s->hum_hz : 0, .lo = -110,
                      .hi = -30, .top_hz = 20000, .axis = 1 };
        in_spectrum(u, sx, gy + IN_LABEL_H, sw, gh, &g);
        ui_hit(u, sx + IN_AX_W, gy + IN_LABEL_H, sw - IN_AX_W, gh - IN_AX_H, RH_NONE_TIP, 0);
        /* the colours as this style draws them (static: the tooltip is drawn after this returns) */
        static char tip[320];
        snprintf(tip, sizeof tip, "The input now (2048 samples, 15 times a second): the dashed %s curve its hiss in the "
                 "quiet moments, the dashed %s upright lines the mains hum and its harmonics when found, shaded the band "
                 "of speech", in_colour_name(in_cyan(u)), in_colour_name(UK(u, K_YELLOW)));
        ui_tip(u, tip);
    }

    /* the verdict */
    float cy = gy + IN_LABEL_H + gh + 8;
    int v = verdict_of(a, st);
    static const char *const head[] = { "NO READING", "NO SOUND", "TOO QUIET", "GOOD LEVEL", "TOO LOUD", "TOO LOUD" };
    static const int col[] = { K_DIM, K_RED, K_ORANGE, K_GREEN, K_RED, K_RED };
    char fix[160], pk[16];
    in_db(pk, sizeof pk, recent_peak(st, 20), 1);
    switch (v) {
    case V_NOSOUND:
        /* exact digital zero for 10 s of a recording: no tape hiss at all, so the
         * system hands over silence; on a Mac or Windows a blocked microphone does */
        if (!st->stalled && busy(st->state) && st->frames > 10 * (int64_t)REC_RATE && recent_peak(st, 20) <= -199)
#if defined(__APPLE__)
            snprintf(fix, sizeof fix, "pure silence" DOT "allow Tapes in System Settings, Privacy & Security, Microphone");
#elif defined(_WIN32)
            snprintf(fix, sizeof fix, "pure silence" DOT "allow apps in Settings, Privacy & security, Microphone");
#else
            snprintf(fix, sizeof fix, "pure silence" DOT "is the input muted in the sound settings?");
#endif
        else snprintf(fix, sizeof fix, "nothing is arriving on the input");
        break;
    case V_QUIET: snprintf(fix, sizeof fix, "peak %s dB" DOT "raise the volume on the recorder", pk); break;
    case V_GOOD: {
        float spk = in_speech_peak(s);
        char t[16];
        in_db(t, sizeof t, spk, 0);
        if (spk > MEAS_NONE) snprintf(fix, sizeof fix, "speech peaks around %s dB, %s the limit", t, spk < REC_LIMIT_DB - 4 ? "well under" : "under");
        else snprintf(fix, sizeof fix, "peak %s dB", pk);
        break;
    }
    case V_LOUD: snprintf(fix, sizeof fix, "peak %s dB" DOT "lower the volume on the recorder", pk); break;
    case V_CLIP: snprintf(fix, sizeof fix, "clipping" DOT "lower the volume on the recorder"); break;
    default:
        if (!a->n_inputs) {
            v = V_NOSOUND;
            snprintf(fix, sizeof fix, "no sound input" DOT "plug in the cable");
            break;
        }
        snprintf(fix, sizeof fix, "%s", s->ended ? "side ended" : a->has_pending ? "a side is waiting in Review" : "the input is closed"); break;
    }
    /* at the right: the hum and the DC offset */
    double dc = 0;
    int have_dc = live && in_dc(s, &dc);
    char dct[32] = "";
    if (have_dc) snprintf(dct, sizeof dct, "DC %.2f %%", fabs(dc) * 100);
    ui_font cf = in_cap();
    float right = px + pw;
    if (have_dc) {
        right -= ui_str_w(u, cf, dct);
        ui_str(u, cf, right, cy + 11, dct, UK(u, K_DIM));
    }
    if (live && s->hum_n >= 5) {
        char hz[16];
        const char *tail = s->hum_hz ? " found" DOT : "no mains hum" DOT;
        snprintf(hz, sizeof hz, "%d Hz", s->hum_hz);
        float tw = ui_str_w(u, cf, tail);
        right -= tw;
        ui_str(u, cf, right, cy + 11, tail, UK(u, K_DIM));
        if (s->hum_hz) {
            right -= ui_str_w(u, cf, hz);
            ui_str(u, cf, right, cy + 11, hz, UK(u, K_YELLOW));
            right -= ui_str_w(u, cf, "hum ");
            ui_str(u, cf, right, cy + 11, "hum ", UK(u, K_DIM));
        }
    }
    ui_font hf = { T_SEMI, 0, 15, 0.06f };
    float hw = ui_str(u, hf, px, cy + 11, head[v], UK(u, col[v]));
    ui_str_fit(u, ui_body(u), px + hw + 12, cy + 11, right - 16 - (px + hw + 12), fix, UK(u, K_TEXT));
    ui_hit(u, px, cy, pw, 22, RH_NONE_TIP, 0);
    ui_tip(u, "Peaks between " MINUS "24 and " MINUS "4 dB are good for a tape");
    cy += 24 + 4;

    /* the PEAK and RMS bars with their scale */
    ui_font tf = in_ax();
    float mlw = 30, mx = px + mlw, mw = pw - mlw;
    float lv = live ? (st->level_db - REC_METER_MIN) / -REC_METER_MIN : 0;      /* fractions of the 48 dB scale */
    float rmf = live && st->rms_db > REC_METER_MIN ? (st->rms_db - REC_METER_MIN) / -REC_METER_MIN : 0;
    float hd = live ? (st->hold_db - REC_METER_MIN) / -REC_METER_MIN : -1;
    ui_str(u, tf, px, cy + 6.5f, "PEAK", UK(u, K_DIM));
    ui_meter_h(u, mx, cy, mw, 13, lv < 0 ? 0 : lv, -1, hd);
    cy += 13 + 3;
    ui_str(u, tf, px, cy + 4.5f, "RMS", UK(u, K_DIM));
    ui_meter_h(u, mx, cy, mw, 9, rmf, -1, -1);
    cy += 9;
    int step = mw > 520 ? 6 : 12;
    for (int db = -48; db <= 0; db += step) {
        char t[16];
        if (db == 0) snprintf(t, sizeof t, "0 dB");
        else in_db(t, sizeof t, db, 0);
        float fx = mx + mw * (db + 48) / 48.0f;
        if (db == -48) ui_str(u, tf, fx, cy + 9, t, UK(u, K_FAINT));
        else if (db == 0) ui_str_r(u, tf, fx, cy + 9, t, UK(u, K_FAINT));
        else ui_str_c(u, tf, fx, cy + 9, t, UK(u, K_FAINT));
    }
    cy += 15 + 6;

    /* the readings */
    float lufs = live ? in_lufs_s(s) : MEAS_NONE;
    char val[10][24];
    const char *unit[10] = { "dB", "dB", NULL, NULL, "dB", "dB", "Hz", "%", "s", NULL };
    uint32_t vc[10] = { 0 };
    static const char *const lb[10] = { "Peak", "Average", "Clip", "LUFS-S", "Floor", "SNR", "Hum", "DC offset", "Silence",
                                        "Lost buffers" };
    in_db(val[0], sizeof val[0], live ? st->peak_db : -200, 1);
    in_db(val[1], sizeof val[1], live ? st->avg_db : -200, 1);
    if (live && st->peak_db > IN_NONE) snprintf(val[2], sizeof val[2], "%d", st->clips);   /* a count once there is a reading */
    else snprintf(val[2], sizeof val[2], DASH);
    if (live && st->clips > 0) vc[2] = UK(u, K_RED);
    in_db(val[3], sizeof val[3], lufs, 1);
    in_db(val[4], sizeof val[4], fl, 1);
    if (fl > LVH_NONE && sp > LVH_NONE) snprintf(val[5], sizeof val[5], "%.0f", sp - fl);
    else snprintf(val[5], sizeof val[5], DASH);
    if (live && s->hum_hz) {
        snprintf(val[6], sizeof val[6], "%d", s->hum_hz);
        vc[6] = UK(u, K_YELLOW);
    } else if (live && s->hum_n >= 5) {
        snprintf(val[6], sizeof val[6], "none");
        unit[6] = NULL;
    } else snprintf(val[6], sizeof val[6], DASH);
    if (have_dc) snprintf(val[7], sizeof val[7], "%.2f", fabs(dc) * 100);
    else snprintf(val[7], sizeof val[7], DASH);
    if (st->state == REC_RECORDING) snprintf(val[8], sizeof val[8], "%.1f", (double)st->silent / REC_RATE);
    else snprintf(val[8], sizeof val[8], DASH);
    if (busy(st->state)) {
        snprintf(val[9], sizeof val[9], "%d", st->drops);
        vc[9] = st->drops ? UK(u, K_RED) : UK(u, K_GREEN);
    } else snprintf(val[9], sizeof val[9], DASH);
    int nt = rows == 1 ? 9 : 10, per = rows == 1 ? 9 : 5;
    float tw = (pw - (per - 1) * 6) / per;
    for (int k = 0; k < nt; k++) {
        float tx = px + (k % per) * (tw + 6), ty = cy + (k / per) * (IN_TILE_H + 6);
        in_tile(u, tx, ty, tw, IN_TILE_H, lb[k], val[k], unit[k], vc[k]);
    }
}


static void draw_live(app *a, recscreen *s, float x, float y, float w, float h, const rec_status *st)
{
    ui *u = &a->ui;
    float top = ui_panel(u, x, y, w, h, "Live text" DOT "draft", NULL);
    /* the switch in the title strip */
    int on = a->set.live_text;
    ui_font b = ui_body(u);
    float tw = 9 + 6 + ui_str_w(u, b, on ? "On" : "Off"), tx = x + w - 10 - tw;
    ui_led(u, tx, y + UI_STRIP / 2, on, UK(u, K_ACCENT), 0);
    ui_str(u, b, tx + 15, y + UI_STRIP / 2 + 0.5f, on ? "On" : "Off", u->t->strip_text);
    ui_hit(u, tx - 4, y + 3, tw + 8, UI_STRIP - 6, RH_LIVE, 0);
    ui_tip(u, "A quick draft of what is said, while recording; not saved");
    float px = x + 10, pw = w - 20, cy = top + 8;
    live_status ls;
    memset(&ls, 0, sizeof ls);
    if (a->live) live_get_status(a->live, &ls);
    char lang[64];
    lang_value(a, lang, sizeof lang);
    int kept = speech_lang_find(ls.lang);
    if (on && ls.lang[0] && kept >= 0 && !strcmp(lang, "Auto")) {     /* "Auto · Russian" */
        size_t k = strlen(lang) + strlen(DOT);
        snprintf(lang + strlen(lang), sizeof lang - strlen(lang), DOT "%s", speech_lang_name(kept));
        if (lang[k] >= 'a' && lang[k] <= 'z') lang[k] = (char)(lang[k] - 'a' + 'A');
    }
    s->r_lang[0] = px;
    s->r_lang[1] = cy;
    s->r_lang[2] = pw;
    s->r_lang[3] = 26;
    ui_dd(u, px, cy, pw, 26, "Language", lang, RH_DD_LANG, 0);
    cy += 26 + 10;
    if (on) {
        /* the model, how fast it goes, how far behind the tape it is, the words so far */
        char model[96], speed[32], behind[32], words[32];
        snprintf(model, sizeof model, "%s", ls.model[0] ? ls.model : DASH);
        char *dot = strrchr(model, '.');
        if (dot && !strcmp(dot, ".bin")) *dot = 0;
        if (!strncmp(model, "ggml-", 5)) memmove(model, model + 5, strlen(model + 5) + 1);
        if (ls.rtf > 0) snprintf(speed, sizeof speed, "%.1f" "\xC3\x97" " real time", 1 / ls.rtf);
        else snprintf(speed, sizeof speed, DASH);
        if (ls.state == LIVE_LISTENING || ls.state == LIVE_WORKING) snprintf(behind, sizeof behind, "%.1f s", ls.behind_s);
        else snprintf(behind, sizeof behind, DASH);
        int nw = -1;
        if (ls.lines > 0 && a->live) {
            live_line *ll = malloc(LIVE_LINES * sizeof *ll);
            if (ll) {
                int k = live_get_lines(a->live, ll, LIVE_LINES);
                nw = 0;
                for (int i = 0; i < k; i++) {
                    int inw = 0;
                    for (const unsigned char *q = (const unsigned char *)ll[i].text; *q; q++) {
                        int sp = *q <= ' ';
                        if (!sp && !inw) nw++;
                        inw = !sp;
                    }
                }
                free(ll);
            }
        }
        if (nw >= 0) snprintf(words, sizeof words, "%d", nw);
        else snprintf(words, sizeof words, DASH);
        float half = (pw - 12) / 2;
        ui_font lf = ui_f(T_SANS, 11), vf = ui_f(T_MONO, 12);
        ui_str(u, lf, px, cy + 6, "Model", UK(u, K_DIM));
        ui_str_fit(u, vf, px + 40, cy + 6, half - 40, model, UK(u, K_TEXT));
        in_row(u, px + half + 12, cy + 6, half, "Behind", behind, 0);
        cy += 18;
        ui_str(u, lf, px, cy + 6, "Speed", UK(u, K_DIM));
        if (ls.rtf > 0 && ui_str_w(u, vf, speed) > half - 40)
            snprintf(speed, sizeof speed, "%.1f" "\xC3\x97", 1 / ls.rtf);       /* "8.4×": real time goes */
        ui_str_fit(u, vf, px + 40, cy + 6, half - 40, speed, UK(u, K_TEXT));
        ui_hit(u, px, cy + 6 - 8, half, 16, RH_NONE_TIP, 0);
        ui_tip(u, "How fast the draft model goes: seconds of sound per second of work");
        in_row(u, px + half + 12, cy + 6, half, "Words", words, 0);
        cy += 18 + 8;
        ui_rect(u, x + 1, cy - 4, w - 2, 1, UK(u, K_ROWLINE));
        cy += 4;
    }

    /* the quick model is looked for now and then (the folder is read): a missing one is said before a
     * recording starts, not only once it runs */
    if (on && a->live && (!s->quick_at || SDL_GetTicks() - s->quick_at >= 3000)) {
        char path[1200];
        s->quick_ok = !speech_cannot() && app_quality_model(a, Q_QUICK, path, sizeof path);
        s->quick_at = SDL_GetTicks();
    }
    int no_model = on && a->live && (ls.state == LIVE_NO_MODEL ||
                                     (!s->quick_ok && ls.state != LIVE_LISTENING && ls.state != LIVE_WORKING));
    const char *state;
    char buf[96];
    if (!on) state = "off";
    else if (no_model && speech_cannot()) state = speech_cannot();
    else if (no_model)
        state = "Live text needs the Quick model installed (it is used for live text whatever Quality says): "
                "download it in Preferences, Speech to text";
    else if (ls.state == LIVE_FAILED) state = "the quick model would not load";
    else if (app_live_preparing(a)) state = "preparing the graphics card, once, up to a minute" ELLIPSIS;
    else if (st->state == REC_RECORDING) {
        if (ls.skipped_s >= 1) {
            snprintf(buf, sizeof buf, "listening" ELLIPSIS DOT "%.0f s left out to keep up", ls.skipped_s);
            state = buf;
        } else {
            state = ls.last_empty && ls.lines ? "no speech" : ls.state == LIVE_WORKING ? "writing" ELLIPSIS : "listening" ELLIPSIS;
        }
    } else if (st->state == REC_PAUSED) state = "paused";
    else if (st->state == REC_ARMED) state = "waiting for the sound";
    else if (s->live_flushing) state = "writing the last words" ELLIPSIS;
    else if (s->ended) state = "side ended";
    else state = "idle";

    /* the lines, newest last, as many as fit */
    float bottom = y + h - 10 - 16 - 6;
    live_line *lines = NULL;
    int n = 0;
    if (a->live && on) {
        lines = malloc(64 * sizeof *lines);
        if (lines) n = live_get_lines(a->live, lines, 64);
        /* a line with nothing the fonts can draw (a language they lack) is not shown */
        int keep = 0;
        for (int i = 0; i < n; i++)
            if (fonts_visible(lines[i].text)) lines[keep++] = lines[i];
        n = keep;
    }
    float textw = pw - 40 - 6;
    int first = n;
    float need = 0;
    while (first > 0) {
        int nl = ui_wrap(u, b, lines[first - 1].text, textw, NULL, 0);
        if (nl < 1) nl = 1;
        float hh = nl * 16 + (need > 0 ? 6 : 0);
        if (cy + need + hh > bottom) break;
        need += hh;
        first--;
    }
    ui_font m = ui_f(T_MONO, 11);
    for (int i = first; i < n; i++) {
        ui_span sp[16];
        int nl = ui_wrap(u, b, lines[i].text, textw, sp, 16);
        if (nl > 16) nl = 16;
        int last = i == n - 1;
        fmt_mmss(buf, sizeof buf, lines[i].t);
        ui_str(u, m, px, cy + 9, buf, last && st->state == REC_RECORDING ? UK(u, K_ACCENT) : UK(u, K_DIM));
        for (int l = 0; l < nl; l++)
            ui_strn(u, b, px + 46, cy + 8 + l * 16, lines[i].text + sp[l].start, sp[l].len,
                    last ? UK(u, K_TEXT) : UK(u, K_KEYTEXT));
        cy += (nl < 1 ? 1 : nl) * 16 + 6;
    }
    free(lines);
    if (no_model) {                                     /* what to do, said whole: as many lines as it takes */
        ui_span sp[6];
        int nl = ui_wrap(u, b, state, pw, sp, 6);
        if (nl > 6) nl = 6;
        for (int l = 0; l < nl && cy + 8 + l * 16 <= y + h - 10; l++)
            ui_strn(u, b, px, cy + 8 + l * 16, state + sp[l].start, sp[l].len, UK(u, K_DIM));
        return;
    }
    ui_str_fit(u, b, px, cy + 8, pw, state, UK(u, K_DIM));
}

/* ---- the dock: actions ---- */

static long long ms_now(void) { return (long long)SDL_GetTicks(); }

static void dock_hold_off(recscreen *s)
{
    s->review_held = 0;
    s->rev_until = 0;
}

/* Auto reverse turned the tape: side A's recording ends at the silence of the turn and waits in
 * Review; side B is recorded into a file of its own, from its first sound, and waits behind it. No
 * key is pressed: the recorder plays on. */
static void copy_turn(app *a, recscreen *s)
{
    if (!busy(rstate(a)) || s->side != 'A') {
        ct_recording_ended(&s->ct, ms_now(), 0, "the recording of side A had already ended");
        return;
    }
    if (finish(a, s) == 0) {                            /* cannot be: sound came first */
        ct_recording_ended(&s->ct, ms_now(), 0, "nothing of side A was recorded");
        return;
    }
    s->side = 'B';
    s->next_side = 1;
    if (record_start(a) != 0) {
        s->next_side = 0;
        ct_recording_ended(&s->ct, ms_now(), 0, "side B could not be recorded; side A is kept for Review");
        return;
    }
    char nm[64], det[160];
    tape_label(s, nm, sizeof nm);
    snprintf(det, sizeof det, "%s" DOT "side A kept for Review" DOT "side B from its first sound", nm);
    dock_event(a, "auto reverse turned the tape", det);
    app_notice(a, K_TEXT, 10000, "Copy whole tape: side A is done and waits in Review; side B follows in a file of its own");
}

/* Does what the copy machine asks of the dock and of Tapes. */
static void dock_drain(app *a, recscreen *s)
{
    for (;;) {
        ct_action x = ct_next(&s->ct);
        if (x == CTA_NONE) break;
        switch (x) {
        case CTA_REVIEW_ON:
            if (!a->dock || dock_send(a->dock, DOCK_CMD_REVIEW_ON, 0) < 0)
                ct_dock_failed(&s->ct, ms_now(), "REVIEW could not be sent to the dock");
            break;
        case CTA_REVIEW_OFF: if (a->dock) dock_send(a->dock, DOCK_CMD_REVIEW_OFF, 0); break;
        case CTA_STOP:
            if (a->dock) {
                long t = dock_send(a->dock, DOCK_CMD_STOP, 0);
                if (t > 0) { s->stop_ticket = t; s->stop_told = 0; }
            }
            break;
        case CTA_PLAY: {
            long t = a->dock ? dock_send(a->dock, DOCK_CMD_PLAY, 0) : -1;
            if (t < 0) ct_dock_failed(&s->ct, ms_now(), "PLAY could not be sent to the dock");
            else s->play_ticket = t;
            break;
        }
        case CTA_START_RECORDING: {
            int rc = record_start(a);
            ct_recording_started(&s->ct, ms_now(), rc == 0, "Tapes could not start the recording");
            break;
        }
        case CTA_STOP_RECORDING:
            if (busy(rstate(a))) stop_and_review(a, s);
            break;
        case CTA_TURN: copy_turn(a, s); break;
        case CTA_DISCARD_RECORDING:                     /* PLAY never confirmed: that recording is silence */
            if (busy(rstate(a))) record_discard(a);     /* and the tape made just for it */
            monitor(a, s);
            break;
        default: break;
        }
    }
}

#define COUNTER_ASK "say what the recorder's counter shows (000 at the start of the tape)"
#define COUNTER_BIG "the counter is more than this cassette can have: rewind by hand, then open and close the " \
                    "recorder's lid so it starts at 000"

/* Why a copy cannot start now, or NULL. */
static const char *copy_blocked(app *a, recscreen *s)
{
    int on[3];
    chk_state(s, on);
    if (!dock_here(s)) return "no dock is connected";
    if (ct_running(&s->ct)) return "a copy is running";
    if (totape_running(a)) return "Copy to tape is running";
    if (busy(rstate(a))) return "a recording is running";
    if (review_autosaving(a)) return "the side before is being saved: a moment";
    if (a->has_pending) return app_pending_says(a);
    if (s->importing) return "a file is being imported";
    if (!a->n_inputs) return "no sound input: plug in the cable";
    if (!a->set.rec_autostop) return "turn on \"Stop at the end\" in Options: the copy ends by itself";
    if (!on[0] || !on[1]) return "set MAN " DOT " REMOTE to REMOTE and the Speed switch under On the recorder first";
    if (s->counter < 0) return COUNTER_ASK;             /* how far to rewind is not known */
    if (counter_too_large(s)) return COUNTER_BIG;
    return NULL;
}

/* "rewind 01:49" for a rewind of ms, "no rewind" for none. */
static void rewind_text(char *out, size_t cap, int ms)
{
    char t[16];
    fmt_mmss(t, sizeof t, (ms + 500) / 1000);
    if (ms > 0) snprintf(out, cap, "rewind %s", t);
    else snprintf(out, cap, "no rewind");
}

/* The longest a copy records of one side (with auto reverse each side has its own: side B starts
 * anew at the turn): the side and a margin for a tape longer than it says (Preferences, Dock: 10 %,
 * at least 2 minutes). A cassette that was not said counts as the longest there is. Past it the
 * auto-stop is not coming (hiss above its silence, a recorder that does not stop at the end). */
static long long copy_max_ms(app *a, recscreen *s)
{
    double total = cass_said(s) ? side_total(s) : cass_side_seconds(lib_cassette_minutes(CASS[2]), s->speed);
    return ct_copy_max_ms(total, a->set.dock_margin_pct, a->set.dock_margin_min_s);
}

/* Auto reverse from side A (unless it was said to be off): how long side A runs before a silence can
 * be the turn, 90 % of the side as the cassette says (0: one side only). Earlier, a silence is a pause
 * on side A. */
static long long copy_turn_ms(recscreen *s)
{
    int on[3];
    chk_state(s, on);
    if (on[2] == 1 || s->side != 'A') return 0;
    if (s->ct_turn_ms > 0) return s->ct_turn_ms;
    double side = side_total(s);
    return side > 0 ? (long long)(side * 0.9 * 1000) : 0;
}

void record_dock_copy_turn(app *a, int turn_ms)
{
    recscreen *s = self(a);
    if (s) s->ct_turn_ms = turn_ms > 0 ? turn_ms : 0;
}

void record_dock_copy_limits(app *a, int hear_ms, int max_ms)
{
    recscreen *s = self(a);
    if (!s) return;
    s->ct_hear_ms = hear_ms > 0 ? hear_ms : 0;
    s->ct_max_ms = max_ms > 0 ? max_ms : 0;
}

long long record_dock_copy_max_ms(app *a)
{
    recscreen *s = self(a);
    return s ? s->ct.max_ms : 0;
}

int record_dock_copy(app *a)
{
    recscreen *s = self(a);
    if (!s) return -1;
    const char *why = copy_blocked(a, s);
    if (why) {
        app_notice(a, K_ORANGE, 6000, "Copy whole tape: %s", why);
        return -1;
    }
    dock_hold_off(s);
    dock_rec_disarm(&s->recg);
    track_reset(s);
    s->ended = 0;
    s->ct_seen = 0;
    s->copy_kept = 0;
    s->last_frames = 0;
    long long now = ms_now();
    dock_status ds;
    dock_get(a->dock, &ds);
    s->ct_floor = ds.issued_seq;                        /* what the dock answers to from here on is the copy's */
    s->play_ticket = 0;
    int counter = s->counter, rew_ms = counter_rewind_ms(s);    /* said, and not too large (copy_blocked) */
    s->counter = -1;                                    /* the tape moves from here on: rewound from it once */
    s->ct_rewind_end = now + rew_ms;
    ct_start(&s->ct, now, rew_ms);
    int hear_s = a->set.dock_hear_s >= SET_HEAR_MIN && a->set.dock_hear_s <= SET_HEAR_MAX ? a->set.dock_hear_s : 120;
    ct_set_limits(&s->ct, s->ct_hear_ms > 0 ? s->ct_hear_ms : hear_s * 1000LL,
                  s->ct_max_ms > 0 ? s->ct_max_ms : copy_max_ms(a, s));
    ct_set_turn(&s->ct, copy_turn_ms(s));
    {
        char nm[64], rw[32], det[160];
        tape_label(s, nm, sizeof nm);
        rewind_text(rw, sizeof rw, rew_ms);
        snprintf(det, sizeof det, "%s" DOT "side %c" DOT "counter %03d, %s", nm, s->side, counter, rw);
        dock_event(a, "copy whole tape", det);
    }
    dock_drain(a, s);
    app_wake_in(a, 100);
    return 0;
}

static void copy_cancel(app *a, recscreen *s)
{
    if (!ct_running(&s->ct)) return;
    ct_cancel(&s->ct, ms_now());
    dock_drain(a, s);
}

#define REVIEW_CLICK_MS 300             /* a press of the REVIEW key shorter than this is a click */

/* A click on REVIEW: rewinds to the start of the tape by the counter as said, once. Not said (or more
 * than the cassette can have), nothing is pressed: how long to hold REVIEW is not known, and held
 * past the start of the tape the recorder turns round and plays the other side. */
static void review_click(app *a, recscreen *s)
{
    int ms = counter_rewind_ms(s);
    if (ms < 0) {
        app_notice(a, K_ORANGE, 10000, "REVIEW was not pressed: %s", s->counter < 0
                   ? "type the recorder's counter first (Counter, under Copy whole tape), or hold REVIEW down"
                   : COUNTER_BIG);
        return;
    }
    if (ms == 0) {
        app_notice(a, K_TEXT, 6000, "REVIEW was not pressed: at counter %03d the tape is at its start", s->counter);
        return;
    }
    s->counter = -1;                                    /* the tape moves: rewound from it once */
    if (dock_send(a->dock, DOCK_CMD_REVIEW_ON, 0) < 0) return;
    s->rev_until = SDL_GetTicks() + (Uint64)ms;
    s->rev_refresh = SDL_GetTicks();
    app_wake_in(a, 100);
}

/* The REVIEW key has been down for longer than a click: REVIEW goes to the dock, until it is let go. */
static void review_hold(app *a, recscreen *s)
{
    s->review_sent = 1;
    s->counter = -1;                                    /* the tape moves */
    dock_send(a->dock, DOCK_CMD_REVIEW_ON, 0);
}

/* The REVIEW key goes up at at_ms (SDL ticks; 0 now): let go, or a quick click. Down and up are told
 * by the events' own times, not by when a frame got round to them. */
static void review_release(app *a, recscreen *s, Uint64 at_ms)
{
    if (!s->review_held) return;
    s->review_held = 0;
    if (!a->dock) return;
    if (s->review_sent) {
        dock_send(a->dock, DOCK_CMD_REVIEW_OFF, 0);
        return;
    }
    if (!at_ms) at_ms = SDL_GetTicks();
    if (at_ms - s->review_down < REVIEW_CLICK_MS && !ct_running(&s->ct)) review_click(a, s);
}

/* The REVIEW key goes down. Nothing is pressed yet: a click and a held key part after REVIEW_CLICK_MS
 * (dock_tick), and a click may press nothing at all. While a click's rewind runs the key does nothing
 * (STOP ends the rewind). */
static void review_press(app *a, recscreen *s, Uint64 at_ms)
{
    if (!a->dock || ct_running(&s->ct) || !dock_here(s) || s->rev_until) return;
    s->review_held = 1;
    s->review_sent = 0;
    s->review_down = at_ms ? at_ms : SDL_GetTicks();
    dock_rec_disarm(&s->recg);
    app_wake_in(a, REVIEW_CLICK_MS);
}

static void dock_manual(app *a, recscreen *s, dock_cmd c)
{
    if (!a->dock || !dock_here(s)) return;
    if (c == DOCK_CMD_STOP) {
        dock_hold_off(s);
        dock_rec_disarm(&s->recg);
        if (ct_running(&s->ct)) {
            copy_cancel(a, s);
            return;
        }
    } else if (ct_running(&s->ct)) {
        return;                                         /* the copy is in charge */
    }
    dock_rec_disarm(&s->recg);
    if (c == DOCK_CMD_PLAY) {
        dock_hold_off(s);
        s->counter = -1;                                /* the tape moves */
    }
    long t = dock_send(a->dock, c, 0);
    if (c == DOCK_CMD_STOP && t > 0) {                  /* said when it is not obeyed, as the copy's */
        s->stop_ticket = t;
        s->stop_told = 0;
    }
}

static void dock_rec_click(app *a, recscreen *s)
{
    if (!a->dock || !dock_here(s) || ct_running(&s->ct)) return;
    if (dock_rec_press(&s->recg, ms_now())) {
        dock_hold_off(s);
        s->counter = -1;                                /* the tape moves */
        dock_send(a->dock, DOCK_CMD_REC, 0);
        app_notice(a, K_RED, 8000, "REC sent: the recorder records over the tape");
    } else {
        dock_log_event(a->dock, "REC", "not sent: press it again within 5 s");
        app_wake_in(a, DOCK_REC_CONFIRM_MS + 50);
    }
}

/* Tapes is moving the tape (a copy, REVIEW): what the counter shows is not said meanwhile. */
static int tape_moving(const recscreen *s) { return ct_running(&s->ct) || s->review_held || s->rev_until; }

int record_dock_set_counter(app *a, int counter)
{
    recscreen *s = self(a);
    if (!s || counter > DOCK_COUNTER_MAX || tape_moving(s)) return -1;
    s->counter = counter < 0 ? -1 : counter;
    return 0;
}

/* From the tick: the dock's status, a timed REVIEW, the copy machine. */
static void dock_tick(app *a, recscreen *s)
{
    if (!a->dock) {
        memset(&s->dst, 0, sizeof s->dst);
        return;
    }
    dock_get(a->dock, &s->dst);
    long long now = ms_now();
    if (s->dock_up && !s->dst.connected) {
        dock_hold_off(s);
        dock_rec_disarm(&s->recg);
        s->counter = -1;                                /* what the dock's keys did is not known */
        if (ct_running(&s->ct)) {
            ct_dock_lost(&s->ct, now, "the dock was lost; the recorder was stopped by the dock");
            app_notice(a, K_RED, 15000, "the dock was lost: the copy stopped, what was copied is kept for Review");
        } else {
            app_notice(a, K_ORANGE, 6000, "the dock was unplugged");
        }
    }
    s->dock_up = s->dst.connected;
    if (ct_running(&s->ct)) {
        /* the dock has to do what the copy asks: a command it refused, did not answer or did not
         * obey ends the copy (STOP, and nothing that never played is kept as a side) */
        if (s->dst.failed_seq > s->ct_floor) {
            ct_dock_failed(&s->ct, now, s->dst.failed_text);
        } else if (s->ct.state == CT_PLAY && s->play_ticket > 0 && s->dst.done_seq >= s->play_ticket) {
            ct_play_acked(&s->ct, now);                 /* "OK STATE PLAY": the dock pressed it */
        }
        ct_tick(&s->ct, now);
        /* the rewind ends on time: late, REVIEW would run on past the start of the tape */
        long long left = s->ct.state == CT_REWIND ? s->ct_rewind_end - now : 100;
        app_wake_in(a, left < 100 ? (Uint32)(left > 0 ? left : 0) : 100);
    }
    if (s->pause_at) {                                  /* Auto control pressed STOP for a pause: the tape stands now */
        if (now >= s->pause_at) {
            s->pause_at = 0;
            recorder_pause(a->rec, 1);
        } else app_wake_in(a, (Uint32)(s->pause_at - now));
    }
    /* Auto control's PLAY the dock did not press: the recording goes on, the tape is started by hand */
    if (s->auto_ticket > 0 && s->dst.done_seq >= s->auto_ticket) {
        if (s->dst.failed_seq >= s->auto_ticket) {
            s->auto_play_at = 0;                        /* said now; silence is no news after it */
            app_notice(a, K_RED, 20000, "Auto control: the dock did not confirm PLAY: press PLAY on the recorder (%s)",
                       s->dst.failed_text);
        }
        s->auto_ticket = 0;
    }
    /* a STOP the dock did not obey: the recorder may still be running */
    if (s->stop_ticket > 0 && !s->stop_told && s->dst.done_seq >= s->stop_ticket &&
        s->dst.stop_failed_seq == s->stop_ticket) {    /* that STOP itself, not a later command */
        s->stop_told = 1;
        app_notice(a, K_RED, 30000, "the dock did not confirm STOP: press STOP on the recorder (%s)", s->dst.stop_failed_text);
        app_notify(a, 1, "The dock did not confirm STOP: press STOP on the recorder.");
    }
    if (s->rev_until) {
        Uint64 t = SDL_GetTicks();
        if (t >= s->rev_until) {
            s->rev_until = 0;
            dock_send(a->dock, DOCK_CMD_REVIEW_OFF, 0);
        } else {
            if (t - s->rev_refresh >= CT_REFRESH_MS) {                      /* the dock lets go after its maximum */
                s->rev_refresh = t;
                dock_send(a->dock, DOCK_CMD_REVIEW_ON, 0);
            }
            /* it ends on time: late, REVIEW would run on past the start of the tape */
            app_wake_in(a, s->rev_until - t < 250 ? (Uint32)(s->rev_until - t) : 250);
        }
    }
    if (s->review_held) {
        Uint64 t = SDL_GetTicks(), held = t > s->review_down ? t - s->review_down : 0;
        if (!s->review_sent && held >= REVIEW_CLICK_MS) review_hold(a, s);
        /* a mouse-up that never came must not leave REVIEW held: a whole side is the limit */
        if (held > (Uint64)full_rewind_s(s) * 1000) review_release(a, s, 0);
        else app_wake_in(a, s->review_sent ? 250 : (Uint32)(REVIEW_CLICK_MS - held));
    }
    dock_drain(a, s);
    if (dock_rec_armed(&s->recg, now)) app_wake_in(a, 250);
    /* the end of a copy, told once */
    if ((s->ct.state == CT_DONE || s->ct.state == CT_FAILED) && !s->ct_seen) {
        s->ct_seen = 1;
        if (s->ct.state == CT_FAILED) {
            app_notice(a, K_RED, 20000, "Copy whole tape stopped: %s", s->ct.why);
            app_notify(a, 1, "Copy whole tape stopped: %s", s->ct.why);
        } else if (s->ct.turned && s->ct.why[0]) {
            app_notice(a, K_GREEN, 15000, "Copy whole tape: side A is done and waits in Review (%s)", s->ct.why);
            side_over(a, "Side A is copied and waits in Review.");
        } else if (s->ct.turned) {
            app_notice(a, K_GREEN, 10000, "Copy whole tape: sides A and B are done and wait in Review, A first");
            side_over(a, "Sides A and B are copied and wait in Review.");
        } else {
            app_notice(a, K_GREEN, 10000, "Copy whole tape: the side is done and waits in Review");
            side_over(a, "The side is copied and waits in Review.");
        }
    }
}

int record_dock_action(app *a, const char *name)
{
    recscreen *s = self(a);
    if (!s || !name) return -1;
    if (!strcmp(name, "scan")) return app_dock_search(a);
    /* the counter and the switches do not need the dock */
    if (!strcmp(name, "counter-") || !strcmp(name, "counter+")) {       /* not said: from 000 */
        int v = s->counter < 0 ? 0 : s->counter + (name[7] == '-' ? -1 : 1);
        return record_dock_set_counter(a, v < 0 ? 0 : v > DOCK_COUNTER_MAX ? DOCK_COUNTER_MAX : v);
    }
    if (!strcmp(name, "counter-start")) return record_dock_set_counter(a, 0);
    if (!strncmp(name, "check", 5) && name[5] >= '0' && name[5] <= '3' && !name[6]) {
        chk_toggle(a, s, name[5] - '0');
        return 0;
    }
    if (!dock_here(s)) return -1;
    if (totape_running(a)) {
        /* Copy to tape is pressing the keys: STOP ends it, nothing else is pressed */
        if (!strcmp(name, "stop") || !strcmp(name, "cancel")) {
            totape_cancel(a);
            return 0;
        }
        app_notice(a, K_ORANGE, 6000, "Copy to tape is writing onto the tape: STOP ends it");
        return -1;
    }
    if (!strcmp(name, "review")) {
        review_press(a, s, 0);
        if (s->review_held) review_hold(a, s);          /* a held press, not a click */
        review_release(a, s, 0);
    } else if (!strcmp(name, "review-click")) {
        review_press(a, s, 0);
        review_release(a, s, 0);
    } else if (!strcmp(name, "play")) dock_manual(a, s, DOCK_CMD_PLAY);
    else if (!strcmp(name, "stop")) dock_manual(a, s, DOCK_CMD_STOP);
    else if (!strcmp(name, "rec")) dock_rec_click(a, s);
    else if (!strcmp(name, "copy")) return record_dock_copy(a);
    else if (!strcmp(name, "cancel")) copy_cancel(a, s);
    else return -1;
    return 0;
}

void record_dock_review(app *a, int down, Uint64 at_ms)
{
    recscreen *s = self(a);
    if (!s) return;
    if (down > 0) {
        review_press(a, s, at_ms);
    } else if (down == 0) {
        review_release(a, s, at_ms);                    /* the key lets go wherever the mouse is */
    } else if (s->review_held) {                        /* the window lost the mouse: let go at once */
        s->review_held = 0;
        if (a->dock && s->review_sent) dock_send(a->dock, DOCK_CMD_REVIEW_OFF, 0);
    }
}

void record_dock_switch(app *a, int which, int value)
{
    recscreen *s = self(a);
    if (!s) return;
    int locked = busy(rstate(a)), on[3];
    chk_state(s, on);
    switch (which) {
    case RSW_CASSETTE: if (!locked) set_cassette(a, s, value); break;
    case RSW_SPEED: if (!locked && (value == 0 || value == 1)) set_speed(a, s, value, 1); break;
    case RSW_AUTOREV: if (value == 0 || value == 1) chk_toggle(a, s, 2 + value); break;
    case RSW_REMOTE: if ((value == 0 || value == 1) && on[0] != value) chk_toggle(a, s, 0); break;
    default: break;
    }
}

void record_dock_view_get(app *a, record_dock_view *v)
{
    memset(v, 0, sizeof *v);
    v->frac = -1;
    v->copy = CT_IDLE;
    recscreen *s = self(a);
    if (!s) return;
    rec_status st;
    recorder_status(a->rec, &st);
    v->st = s->dst;
    v->searching = a->dock != NULL;
    v->looking = a->dock != NULL && !a->dock_waiting;     /* "Connect automatically" off: nothing is searched */
    long long now = ms_now();
    v->rec_armed = dock_rec_armed(&s->recg, now);
    v->review_held = s->review_held;
    v->running = ct_running(&s->ct);
    v->copy = s->ct.state;
    v->blocked = copy_blocked(a, s);
    v->line_k = copy_line(a, s, &st, v->line, sizeof v->line);
    if (!dock_here(s) && s->ct.state == CT_IDLE) v->line_k = K_DIM;       /* no dock: nothing to warn about */
    v->counter = s->counter;
    v->counter_big = s->counter >= 0 && counter_too_large(s);
    v->counter_fixed = tape_moving(s);
    v->rewind_ms = counter_rewind_ms(s);
    int on[3];
    chk_state(s, on);
    /* the bar: how far the rewind is, then how far the side (with auto reverse, side A, then side B) */
    double total = side_total(s);
    double secs = (double)shown_frames(s, &st) / REC_RATE, bar_secs = secs;
    if ((s->ct.state == CT_CANCELLED || s->ct.state == CT_FAILED) && !busy(st.state) && !s->ended)
        bar_secs = (double)s->last_frames / REC_RATE;  /* the bar stays where the copy got to */
    switch (s->ct.state) {
    case CT_REWIND: {
        long long left = s->ct_rewind_end - now;
        v->frac = s->ct.rewind_ms > 0 ? 1.0f - (float)((double)(left > 0 ? left : 0) / (double)s->ct.rewind_ms) : 1;
        v->frac_k = K_ORANGE;
        break;
    }
    case CT_SETTLE: case CT_STARTING: case CT_PLAY: v->frac = 0; v->frac_k = K_ACCENT; break;
    case CT_COPYING: case CT_CANCELLED: case CT_FAILED:
        v->frac = total > 0 ? (float)(bar_secs / total) : 0;
        v->frac_k = s->ct.state == CT_COPYING ? K_ACCENT : s->ct.state == CT_FAILED ? K_RED : K_ORANGE;
        break;
    case CT_DONE: v->frac = 1; v->frac_k = K_GREEN; break;
    default: break;
    }
    if (v->frac > 1) v->frac = 1;
    char nm[64];
    tape_label(s, nm, sizeof nm);
    snprintf(v->target, sizeof v->target, "%s" DOT "side %c", nm, s->side);
    v->cassette = cass_cell(s);
    v->speed = s->speed < 1.8 ? 1 : 0;
    v->speed_said = on[1];
    v->autorev = on[2];
    v->remote = on[0];
    v->locked = busy(st.state);
    v->secs = secs;
    v->total = total;
    v->recorded = busy(st.state) || s->ended;
    v->track = v->recorded ? s->track : NULL;
    v->n_track = v->recorded ? s->n_track : 0;
    v->silent_s = st.state == REC_RECORDING && a->set.rec_autostop ? (double)st.silent / REC_RATE : -1;
    v->written_mb = v->recorded ? (44.0 + (double)shown_frames(s, &st) * (s->bits / 8)) / 1e6 : -1;
    v->rewound_s = -1;
    if (s->ct.state == CT_REWIND) {
        long long left = s->ct_rewind_end - now;
        v->rewound_s = (double)(s->ct.rewind_ms - (left > 0 ? left : 0)) / 1000;
    } else if (s->ct.state != CT_IDLE) v->rewound_s = (double)s->ct.rewind_ms / 1000;
    v->cass_minutes = lib_cassette_minutes(cassette(s));
    v->speed_cms = s->speed;
    v->auto_rewind_s = dock_auto_rewind_s(v->cass_minutes);
    if (s->ct.state == CT_COPYING) {
        char t[16];
        fmt_mmss(t, sizeof t, total);
        char ends[48] = "";
        if (a->set.rec_autostop) snprintf(ends, sizeof ends, DOT "ends after %d s of silence", autostop_s(a));
        snprintf(v->line_more, sizeof v->line_more, " of about %s%s", t, ends);
    }
}

unsigned record_dock_checks(app *a)
{
    recscreen *s = self(a);
    int on[3] = { 0, 0, 0 };
    if (s) chk_state(s, on);
    return (unsigned)(on[0] | on[1] << 1 | (on[2] == 1) << 2 | (on[2] == 2) << 3);
}

const char *record_dock_copy_why(app *a)
{
    recscreen *s = self(a);
    return s ? s->ct.why : "";
}

ct_state record_dock_copy_state(app *a)
{
    recscreen *s = self(a);
    return s ? s->ct.state : CT_IDLE;
}

void record_target(app *a, record_target_info *t)
{
    memset(t, 0, sizeof *t);
    t->side = 'A';
    t->speed = 2.4;
    t->counter = -1;
    recscreen *s = self(a);
    if (!s) return;
    t->tape_id = chosen_tape(s) ? s->tape_id : 0;
    t->side = s->side;
    t->speed = s->speed;
    tape_label(s, t->label, sizeof t->label);
    const lib_tape *tp = chosen_tape(s);
    if (tp) snprintf(t->name, sizeof t->name, "%s", tp->name);
    else new_tape_name(s, t->name, sizeof t->name);
    t->cass_minutes = lib_cassette_minutes(cassette(s));
    t->side_s = side_total(s);
    t->counter = s->counter;
    t->counter_max = (int)(DOCK_REW_SIDE30 * (t->cass_minutes > 0 ? t->cass_minutes : 30) / 30.0 + 0.5);
    int on[3];
    chk_state(s, on);
    t->remote = on[0];
    t->busy = busy(rstate(a)) ? "a recording is running"
            : ct_running(&s->ct) ? "Copy whole tape is running"
            : s->review_held || s->rev_until ? "REVIEW is winding the tape"
            : s->importing ? "a file is being imported" : NULL;
}

int record_target_make(app *a)
{
    recscreen *s = self(a);
    if (!s) return -1;
    if (chosen_tape(s)) return 0;
    return make_tape(a, s);
}

void record_sound_follow(app *a, int quiet)
{
    recscreen *s = self(a);
    if (quiet && a->rec) recorder_set_playthrough(a->rec, 0, a->set.volume);
    if (s) s->heard = -1;                               /* rec_tick sets the play-through anew */
}

void record_tape_moved(app *a)
{
    recscreen *s = self(a);
    if (!s) return;
    s->counter = -1;
    dock_hold_off(s);
    dock_rec_disarm(&s->recg);
}

int record_dock_demo(app *a, const char *name)
{
    recscreen *s = self(a);
    if (!s || !a->dock) return -1;
    dock_status st;
    for (Uint64 end = SDL_GetTicks() + 5000; SDL_GetTicks() < end;) {
        dock_get(a->dock, &st);
        if (st.connected) break;
        app_step(a, 20);
    }
    if (!st.connected) return -1;
    app_step(a, 20);
    /* the Dock view watches the dock's level: its first answer */
    for (Uint64 end = SDL_GetTicks() + 1500; SDL_GetTicks() < end && a->cur == TAB_DOCK;) {
        dock_get(a->dock, &st);
        if (st.has_level || st.level_unsupported) break;
        app_step(a, 20);
    }
    int on[3];
    chk_state(s, on);
    int want_all = strcmp(name, "idle") != 0;
    for (int i = 0; i < 3; i++) {
        chk_state(s, on);
        if (i < 2 && !on[i]) chk_toggle(a, s, i);
    }
    if (want_all) chk_toggle(a, s, 3);                  /* auto reverse on: A then B follow */
    if (!strcmp(name, "copy")) {
        s->counter = 2;                                 /* a screenshot does not wait for a rewind */
        if (record_dock_copy(a) != 0) return 0;
        for (Uint64 end = SDL_GetTicks() + 8000; SDL_GetTicks() < end && s->ct.state != CT_COPYING;) app_step(a, 20);
        if (s->ct.state != CT_COPYING) return 0;
        record_feed_demo(a, 95);
        return 1;
    }
    if (!strcmp(name, "rec")) record_dock_action(a, "rec");
    return 0;
}

/* ---- the Deck: the cassette, the counter, and the recorder's keys ---- */

/* The one line about Copy whole tape under its button; returns its colour. */
static int copy_line(app *a, recscreen *s, const rec_status *st, char *out, size_t n)
{
    char t[16];
    double secs = (double)shown_frames(s, st) / REC_RATE;
    switch (s->ct.state) {
    case CT_REWIND: {
        long long left = s->ct_rewind_end - (long long)SDL_GetTicks();
        fmt_mmss(t, sizeof t, (double)(left > 0 ? left : 0) / 1000);
        snprintf(out, n, "Rewinding" DOT "%s left", t);
        return K_TEXT;
    }
    case CT_SETTLE: case CT_STARTING: case CT_PLAY:
        snprintf(out, n, "Starting" DOT "PLAY next");
        return K_TEXT;
    case CT_COPYING: {
        int on[3];
        chk_state(s, on);
        fmt_mmss(t, sizeof t, secs);
        if (on[2] == 2 && s->side == 'A') snprintf(out, n, "Copying" DOT "side A, then B" DOT "%s", t);
        else snprintf(out, n, "Copying" DOT "side %c" DOT "%s", s->side, t);
        return K_TEXT;
    }
    case CT_DONE:
        if (review_autosaving(a)) snprintf(out, n, "Done" DOT "saving" ELLIPSIS);
        else if (!a->has_pending) snprintf(out, n, "Done");
        else if (s->ct.turned && !s->ct.why[0]) snprintf(out, n, "Done" DOT "sides A and B waiting in Review");
        else snprintf(out, n, "Done" DOT "side waiting in Review");
        return K_GREEN;
    case CT_FAILED:
        snprintf(out, n, "Stopped: %s", s->ct.why[0] ? s->ct.why : "the dock did not answer");
        return K_RED;
    case CT_CANCELLED:
        snprintf(out, n, "Cancelled" DOT "%s", s->copy_kept ? "what was copied is kept" : "nothing was copied");
        return K_ORANGE;
    default: break;
    }
    const char *why = copy_blocked(a, s);
    snprintf(out, n, "%s", why ? why : "Ready");
    return why ? K_ORANGE : K_DIM;
}

/* A key with a vector icon before its name; returns its width (w <= 0: fits it). */
static float icon_key(ui *u, float x, float y, float w, float h, int icon, uint32_t icol, const char *label, int kind,
                      int dim, int id)
{
    const ui_theme *t = u->t;
    ui_font f = { T_SEMI, (uint8_t)t->key_upper, t->base_px, t->key_ls };
    float tw = ui_str_w(u, f, label);
    if (w <= 0) w = 14 + 16 + tw + 16;
    int hover = !dim && id && ui_hover(u, x, y, w, h);
    ui_key_face(u, x, y, w, h, kind, hover);
    uint32_t face = kind == KEY_RECREADY ? UK(u, K_RECREADY) : UK(u, K_KEY);
    uint32_t tc = kind == KEY_RECREADY ? 0xFFFFFF : UK(u, K_TEXT);
    if (dim) {
        tc = ui_mix(tc, face, 0.6f);
        icol = ui_mix(icol, face, 0.6f);
    }
    float cx = x + (w - (16 + tw)) / 2;
    ui_icon_k(u, icon, cx + 5, y + h / 2, 0.85f, icol);
    ui_str(u, f, cx + 16, y + h / 2, label, tc);
    if (!id || dim) u->tip_off = 1;
    else ui_hit(u, x, y, w, h, id, 0);
    return w;
}

/* "14:02": the wall clock at t. */
static void fmt_clock(char *out, size_t cap, time_t t)
{
    struct tm *tm = localtime(&t);
    if (!tm || !strftime(out, cap, "%H:%M", tm)) snprintf(out, cap, DASH);
}

/* The cassette's label: "name · B". A name too long for it is shortened (never inside a character), not
 * the side: the room and the font as ui_cassette_label has them. */
static void cass_label(ui *u, const recscreen *s, float x, float y, float w, float h)
{
    char name[300], side[16], lab[340];
    tape_label(s, name, sizeof name);
    snprintf(side, sizeof side, DOT "%c", s->side);
    snprintf(lab, sizeof lab, "%s%s", name, side);
    float sc = fminf(w / 516.0f, h / 362.0f), px = fminf(26 * sc, 15), room = 300 * sc;
    ui_font f = ui_f(T_SEMI, px);
    if (px >= 9 && ui_str_w(u, f, lab) > room) {
        int n = (int)strlen(name);
        while (n > 0) {
            n = utf8_prev(name, n);
            while (n > 0 && name[n - 1] == ' ') n--;            /* no space before the ellipsis */
            name[n] = 0;
            snprintf(lab, sizeof lab, "%s" ELLIPSIS "%s", name, side);
            if (ui_str_w(u, f, lab) <= room) break;
        }
    }
    ui_cassette_label(u, x, y, w, h, lab);
}

static void draw_deck(app *a, recscreen *s, float x, float y, float w, float h, const rec_status *st)
{
    ui *u = &a->ui;
    const ui_theme *t = u->t;
    char title[128], nm[64], meta[64] = "";
    tape_label(s, nm, sizeof nm);
    snprintf(title, sizeof title, "Deck" DOT "%s" DOT "side %c", nm, s->side);
    double total = side_total(s), secs = (double)shown_frames(s, st) / REC_RATE;
    if (busy(st->state) && st->state != REC_ARMED) {
        /* when the sound began to be recorded, and when the side ends from here at this pace (a pause
         * moves the end, not the start) */
        char c0[16], c1[16];
        time_t now = time(NULL), t0 = s->started_at ? s->started_at : now - (time_t)secs;
        fmt_clock(c0, sizeof c0, t0);
        fmt_clock(c1, sizeof c1, now + (time_t)(total - secs > 0 ? total - secs : 0));
        snprintf(meta, sizeof meta, "started %s" DOT "ends about %s", c0, c1);
    }
    float top = ui_panel(u, x, y, w, h, title, meta[0] ? meta : NULL);

    /* the cassette */
    cass_pose p;
    cass_pose_at(secs, total, s->speed, lib_cassette_minutes(cassette(s)), &p);
    float ch = DECK_BODY_H - 20, cw = roundf(ch * 199 / 140);
    if (w < 600) {
        cw = 170;
        ch = roundf(cw * 140 / 199);
    }
    float cx0 = x + 10, cy0 = top + 10;
    ui_cassette(u, cx0, cy0, cw, ch, &p, st->state == REC_RECORDING);
    cass_label(u, s, cx0, cy0, cw, ch);

    /* the state, the counter and what is left */
    float rx = cx0 + cw + 16, rw = x + w - 12 - rx;
    const char *head;
    int k, open;
    char sub[128], buf[64];
    headline(a, s, st, &head, &k, sub, sizeof sub, &open);
    ui_font hf = { T_SEMI, 0, 15, 0.06f };
    float hx = rx, hcy = cy0 + 9;
    if (k == K_RED) {
        ui_led(u, hx, hcy, 1, UK(u, K_RED), 1);
        hx += 16;
    }
    float hw = ui_str(u, hf, hx, hcy, head, UK(u, k));
    float right = rx + rw;
    if (open) {
        float bw = ui_key_w(u, "Open in Review");
        right -= bw;
        ui_key(u, right, cy0 - 3, bw, 24, "Open in Review", KEY_GO, 0, RH_OPEN_REVIEW, 0);
        right -= 12;
    } else if (st->state != REC_OFF) {
        /* how long the sound takes from the input to the file: the device's buffer and what waits for the disk */
        char lat[48];
        double ms = (double)(st->device_frames + st->backlog) * 1000.0 / REC_RATE;
        snprintf(lat, sizeof lat, "input \xE2\x86\x92 disk %.0f ms", ms);
        ui_font mf = ui_f(T_MONO, 12);
        float lw = ui_str_w(u, mf, lat);
        if (right - lw > hx + hw + 120) {
            ui_str(u, mf, right - lw, hcy, lat, UK(u, K_DIM));
            ui_hit(u, right - lw, hcy - 8, lw, 16, RH_NONE_TIP, 0);
            ui_tip(u, "How long the sound takes from the input to the file: the sound device's buffer and what waits for the disk");
            right -= lw + 16;
        }
    }
    ui_str_fit(u, ui_body(u), hx + hw + 12, hcy, right - hx - hw - 12, sub, UK(u, K_DIM));

    float lcd_y = cy0 + 22, lcd_h = w < 600 ? 58 : 72;
    float barh = 5, by = lcd_y + lcd_h + 6;
    double f = total > 0 ? secs / total : 0;
    if (f > 1) f = 1;
    ui_rect(u, rx, by, rw, barh, UK(u, K_WELL));
    if (f > 0) ui_rect(u, rx, by, (float)(rw * f), barh, busy(st->state) ? UK(u, K_RED) : UK(u, K_ACCENT));

    ui_font lf = ui_label_font(u), mf = ui_f(T_MONO, 24);
    char left_t[16];
    fmt_mmss(left_t, sizeof left_t, total - secs > 0 ? total - secs : 0);
    float inset = t->lcd ? 12 : 0, inw = rw - 2 * inset;
    /* the digits take what the "left" block leaves */
    const char *left_l = "Left on this side";
    float blk = fmaxf(ui_str_w(u, lf, left_l), ui_str_w(u, mf, left_t));
    ui_font c56 = { T_LCD, 0, 56, -0.02f };
    fmt_mmss(buf, sizeof buf, secs);
    float w56 = ui_str_w(u, c56, buf), fs = lcd_h - (t->lcd ? 14 : 4);
    if (w56 * fs / 56 + 14 + blk > inw) {
        left_l = "Left";
        blk = fmaxf(ui_str_w(u, lf, left_l), ui_str_w(u, mf, left_t));
    }
    if (w56 * fs / 56 + 14 + blk > inw) fs = fmaxf(30, 56 * (inw - 14 - blk) / w56);
    uint32_t tc = s->ended ? UK(u, K_LCDEND) : UK(u, K_ACCENT);
    if (t->lcd) tc = ui_lcd(u, rx, lcd_y, rw, lcd_h, tc);
    float base_y = lcd_y + lcd_h - (t->lcd ? 5 : 0);
    ui_font cf = { T_LCD, 0, fs, -0.02f };
    float ca = ui_ascent(u, cf);
    ui_str(u, cf, rx + inset, base_y - ca * 0.45f, buf, tc);
    ui_str_r(u, lf, rx + inset + inw, base_y - 13 - 22, left_l, t->lcd ? tc : UK(u, K_DIM));
    ui_str_r(u, mf, rx + inset + inw, base_y - 15, left_t, t->lcd ? tc : UK(u, K_TEXT));

    /* the keys row, along the bottom of the cassette: the dock or how to do without one, what goes
     * on, and Record / Stop */
    float kh = 32, ky = cy0 + ch - kh, kend = rx + rw;
    char line[200];
    int running = ct_running(&s->ct);
    {
        /* the recorder's own keys and Tapes' own recording; the dock's keys are on the Dock view.
         * Stop also ends a copy of the dock (the rewind before it too) */
        int recording = busy(st->state);
        int can_rec = st->state == REC_MONITORING && !a->has_pending && a->n_inputs && !s->importing && !running;
        float bw = fmaxf(150, icon_key(u, 0, -100, 0, kh, ICON_STOP, 0, "Stop (S)", KEY_PLAIN, 0, 0));
        int autoctl = dock_here(s) && a->set.dock_autoctl;
        const char *al = "Auto control";
        float aw = dock_here(s) ? ui_key_w(u, al) : 0;
        if (aw > 0 && rw - bw - 8 - aw - 12 < 140)      /* a narrow deck: room for the words about the dock */
            bw = fmaxf(icon_key(u, 0, -100, 0, kh, ICON_STOP, 0, "Stop (S)", KEY_PLAIN, 0, 0),
                       icon_key(u, 0, -100, 0, kh, ICON_RECORD, 0, "Record (R)", KEY_PLAIN, 0, 0));
        if (recording || running) {
            icon_key(u, kend - bw, ky, bw, kh, ICON_STOP, UK(u, K_TEXT), "Stop (S)", KEY_PLAIN, 0, RH_REC_STOP);
            ui_tip(u, running ? "Stops the recorder and ends the copy; what was copied is kept for Review"
                              : autoctl ? "Stops the recording and the recorder, and opens it in Review"
                                        : "Stops the recording and opens it in Review");
        } else {
            icon_key(u, kend - bw, ky, bw, kh, ICON_RECORD, UK(u, K_RED), "Record (R)", KEY_PLAIN, !can_rec,
                     can_rec ? RH_REC_START : 0);
            if (can_rec) ui_tip(u, autoctl ? "Starts recording here and presses PLAY on the recorder"
                                           : "Starts recording here; then press PLAY on the recorder");
        }
        if (aw > 0) {                                   /* left of it; what follows is laid out beside both */
            ui_key(u, kend - bw - 8 - aw, ky, aw, kh, al, autoctl ? KEY_ON : KEY_PLAIN, running, running ? 0 : RH_AUTOCTL, 0);
            if (!running) ui_tip(u, "On: Record also presses PLAY on the recorder; Pause and Stop press STOP");
            bw += 8 + aw;
        }
        char tt[16];
        fmt_mmss(tt, sizeof tt, secs);
        int sk = K_DIM;
        if (running) sk = copy_line(a, s, st, line, sizeof line);     /* the copy says where it is */
        else switch (st->state) {
        case REC_RECORDING: snprintf(line, sizeof line, "Recording" DOT "%s", tt); sk = K_TEXT; break;
        case REC_PAUSED: snprintf(line, sizeof line, "Paused" DOT "%s", tt); sk = K_ORANGE; break;
        case REC_ARMED: snprintf(line, sizeof line, "Waiting for the sound"); sk = K_ORANGE; break;
        default:
            if (review_autosaving(a)) { snprintf(line, sizeof line, "Side finished" DOT "saving" ELLIPSIS); sk = K_GREEN; }
            else if (s->ended) { snprintf(line, sizeof line, "Side finished" DOT "%s", tt); sk = K_GREEN; }
            else if (a->has_pending) { snprintf(line, sizeof line, "A side is waiting in Review"); sk = K_ORANGE; }
            else if (!a->n_inputs) { snprintf(line, sizeof line, "No sound input"); sk = K_RED; }
            else snprintf(line, sizeof line, "Ready");
        }
        /* the line about it, left of the key (two lines at most) */
        ui_font bf = ui_body(u);
        float lr = kend - bw - 12, lwid, line_left = kend;
        if (rw - bw < 330) {
            /* a narrow deck: the line over the key (between the side's bar and it; under the key it
             * fell across the edge of the Deck), the room beside it for the words about the dock */
            lwid = 0;
            float lw_ = fminf(ui_str_w(u, bf, line), rw);
            line_left = kend - lw_;
            ui_str_fit(u, bf, kend - lw_, ky - 12, lw_, line, UK(u, sk));
        } else {
            lwid = fminf(ui_str_w(u, bf, line), fmaxf(110, (rw - bw) * 0.45f));
            int nl = ui_wrap(u, bf, line, lwid, NULL, 0);
            if (nl > 2) nl = 2;
            str_r_wrap(u, bf, lr, ky + kh / 2 - (nl - 1) * 7.5f, lwid, 15, 2, line, UK(u, sk));
        }
        float tx_w = lr - lwid - (lwid > 0 ? 16 : 0) - rx;
        ui_font f1 = ui_f(T_SANS, 12), f2 = ui_f(T_SANS, 11);
        if (tx_w < 60) {
            /* no room for the words about the dock */
        } else if (dock_here(s)) {
            ui_led(u, rx, ky + kh / 2, 1, UK(u, K_GREEN), 1);
            const char *m1 = "Dock connected" DOT "control it in Dock (4)";
            float lw;
            if (ui_str_w(u, f2, m1) <= tx_w - 14) {
                lw = ui_str(u, f2, rx + 14, ky + kh / 2, m1, UK(u, K_TEXT));
            } else {                                    /* two lines rather than "(4)" cut off */
                lw = ui_str_fit(u, f2, rx + 14, ky + kh / 2 - 7, tx_w - 14, "Dock connected", UK(u, K_TEXT));
                const char *m1b = "control it in Dock (4)";
                if (ui_str_w(u, f2, m1b) > tx_w - 14) m1b = "see Dock (4)";
                lw = fmaxf(lw, ui_str_fit(u, f2, rx + 14, ky + kh / 2 + 7, tx_w - 14, m1b, UK(u, K_TEXT)));
            }
            ui_hit(u, rx, ky + 2, fmaxf(lw + 14, 1), kh - 4, RH_GO_DOCK, 0);
            ui_tip(u, "The dock's keys, Copy whole tape and MAN " DOT " REMOTE are on the Dock view");
        } else {
            ui_span sp[3];
            const char *m2 = "Rewind with REVIEW, start here (R), then press PLAY on the recorder.";
            int all = ui_wrap(u, f2, m2, tx_w, sp, 3), max2 = tx_w < 260 ? 3 : 2;
            int n2 = all > max2 ? max2 : all;
            /* centred on the keys, but inside the Deck: under the side's bar (and the line over the key,
             * where it reaches this far left), over the panel's bottom edge; fewer lines if need be */
            float top_c = by + barh + 8, bot_c = y + h - 9, ty;
            if (line_left < rx + tx_w) top_c = fmaxf(top_c, ky - 12 + 14);
            for (;;) {
                ty = ky + kh / 2 - (n2 * 14) / 2.0f;
                if (ty + n2 * 14 > bot_c) ty = bot_c - n2 * 14;
                if (ty >= top_c || n2 <= 1) break;
                n2--;
            }
            if (ty < top_c) ty = top_c;
            ui_str_fit(u, f1, rx, ty, tx_w, "No dock: use the recorder's own keys.", UK(u, K_TEXT));
            for (int l = 0; l < n2; l++) {
                if (l == n2 - 1 && n2 < all)
                    ui_str_fit(u, f2, rx, ty + 14 + l * 14, tx_w, m2 + sp[l].start, UK(u, K_DIM));
                else ui_strn(u, f2, rx, ty + 14 + l * 14, m2 + sp[l].start, sp[l].len, UK(u, K_DIM));
            }
        }
    }
}

/* ---- the columns ---- */

/* The tabs of the narrow window: the root's items (left column, centre, right column) and, when
 * a column is too short for its panels, the panels of the left and the centre column. */
enum { RT_RECORDER, RT_DECK, RT_LIVE };         /* split 0 */
enum { CT_TAB_DECK, CT_TAB_SIDE, CT_TAB_INPUT };    /* split 1 */
enum { LT_TAPE, LT_RECORDER, LT_OPTIONS, LT_FILE };  /* split 2 */

/* Recording file: the file being written and the disk it goes to. */
static void draw_file(app *a, recscreen *s, float x, float y, float w, float h)
{
    ui *u = &a->ui;
    rec_status st;
    recorder_status(a->rec, &st);
    int rec = busy(st.state), have = rec || s->ended;
    float top = ui_panel(u, x, y, w, h, "Recording file", NULL);
    if (rec) ui_led(u, x + w - 14, y + UI_STRIP / 2.0f, 1, UK(u, K_RED), 1);
    float px = x + 10, pw = w - 20, cy = top + 8 + KV_H / 2;
    int bits = have ? s->bits : a->set.rec_bits, bytes = bits / 8;
    char v[64];
    {
        char fn[96];
        int cols = (int)((pw - 40) / 7.3f);
        fmt_middle(fn, sizeof fn, have && s->rel[0] ? path_name(s->rel) : DASH, cols < 8 ? 8 : cols);
        in_row(u, px, cy, pw, "File", fn, 0);
    }
    if (have && s->rel[0]) {
        ui_hit(u, px, cy - KV_H / 2, pw, KV_H, RH_NONE_TIP, 0);
        ui_tip(u, s->abs);
    }
    cy += KV_H;
    snprintf(v, sizeof v, "WAV" DOT "48 kHz" DOT "%d bit", bits);
    in_row(u, px, cy, pw, "Format", v, 0);
    cy += KV_H;
    int64_t frames = shown_frames(s, &st);
    if (have) snprintf(v, sizeof v, "%.1f MB", (44.0 + (double)frames * bytes) / 1e6);
    else snprintf(v, sizeof v, DASH);
    in_row(u, px, cy, pw, "Written", v, 0);
    cy += KV_H;
    snprintf(v, sizeof v, "%.0f kB/s", REC_RATE * bytes / 1000.0);
    in_row(u, px, cy, pw, "Data rate", v, 0);
    cy += KV_H;
    /* the header gets the length every 30 s: a crash loses no more than the rest */
    if (st.state == REC_RECORDING || st.state == REC_PAUSED) {
        double ago = (double)(st.frames - st.saved_frames) / REC_RATE;
        snprintf(v, sizeof v, "%.0f s ago", ago < 0 ? 0 : ago);
    } else snprintf(v, sizeof v, s->ended ? "at the end" : DASH);
    in_row(u, px, cy, pw, "Length saved", v, 0);
    ui_hit(u, px, cy - KV_H / 2, pw, KV_H, RH_NONE_TIP, 0);
    ui_tip(u, "The WAV header gets the length so far every 30 s, so even a file cut short by a crash opens anywhere");
    cy += KV_H;
    uint32_t lc = 0;
    if (have) {
        if (st.drops || st.dropped) snprintf(v, sizeof v, "%d" DOT "%.1f s", st.drops, (double)st.dropped / REC_RATE);
        else snprintf(v, sizeof v, "0");
        lc = st.drops ? UK(u, K_RED) : UK(u, K_GREEN);
    } else snprintf(v, sizeof v, DASH);
    in_row(u, px, cy, pw, "Lost buffers", v, lc);
    ui_hit(u, px, cy - KV_H / 2, pw, KV_H, RH_NONE_TIP, 0);
    ui_tip(u, "Times the disk fell behind and sound was lost (never while the disk keeps up)");
    cy += KV_H;
    int64_t fb = app_disk_free(a), tb = app_disk_total(a);
    if (fb >= 0) {
        char sz[32];
        fmt_size(sz, sizeof sz, fb);
        snprintf(v, sizeof v, "%s free", sz);
    } else snprintf(v, sizeof v, DASH);
    in_row(u, px, cy, pw, "Disk", v, 0);
    cy += KV_H;
    if (fb >= 0) {
        double hours = (double)fb / ((double)REC_RATE * bytes * 3600);
        if (hours >= 10) snprintf(v, sizeof v, "about %.0f h", hours);
        else if (hours >= 1) snprintf(v, sizeof v, "about %.1f h", hours);
        else snprintf(v, sizeof v, "about %.0f min", floor(hours * 60));    /* under an hour: minutes, never more than there is */
    } else snprintf(v, sizeof v, DASH);
    in_row(u, px, cy, pw, "Room for", v, fb >= 0 && fb < (int64_t)REC_RATE * bytes * 600 ? UK(u, K_ORANGE) : 0);
    cy += KV_H / 2 + 6;
    if (fb >= 0 && tb > 0) {
        in_bar(u, px, cy, pw, 3, (float)(1.0 - (double)fb / (double)tb), UK(u, K_DIM));
        ui_hit(u, px, cy - 4, pw, 11, RH_NONE_TIP, 0);
        ui_tip(u, "How full the disk of the library folder is");
    }
}

static void draw_left(app *a, recscreen *s, float x, float y, float w, float h, int locked)
{
    float th = tape_h(s), rh = recorder_h(), oh = options_min_h();
    /* Recording file has readings only: where the column has room for the panels with the controls but
     * not for it too, it gives way (rather than all of them turning into tabs); in tabs it has its own */
    float ctl = tape_min_h() + rh + oh + 2 * APP_GAP;
    int no_file = h < ctl + APP_GAP + file_min_h() && h >= ctl + LAY_HYST;
    lay_spec col = { LAY_COL, APP_GAP, 4, {
        { .weight = th, .min = tape_min_h() },
        { .weight = rh, .min = rh },
        { .weight = oh, .min = oh, .max = no_file ? 0 : oh + 40 },
        { .weight = fmaxf(file_min_h(), h - 24 - th - rh - oh), .min = file_min_h(), .hidden = no_file },
    }, .tabs = 1, .tab_def = LT_TAPE, .label = { "Tape", "Recorder", "Options", "Recording file" } };
    lay_rect r[4];
    lay_resolve(&a->lay, &a->set.layout[LAY_RECORD], 2, &col, x, y, w, h, r);
    if (r[0].w > 0) {
        draw_tape_panel(a, s, r[0].x, r[0].y, r[0].w, r[0].h, locked);
        if (locked) ui_rrect_a(&a->ui, r[0].x, r[0].y, r[0].w, r[0].h, a->ui.t->r_panel, UK(&a->ui, K_APP), 0.45f);
    }
    if (r[1].w > 0) draw_recorder_panel(a, s, r[1].x, r[1].y, r[1].w, r[1].h, locked);
    if (r[2].w > 0) draw_options(a, s, r[2].x, r[2].y, r[2].w, r[2].h, locked);
    if (r[3].w > 0) draw_file(a, s, r[3].x, r[3].y, r[3].w, r[3].h);
}

static void draw_centre(app *a, recscreen *s, float x, float y, float w, float h, const rec_status *st)
{
    lay_spec col = { LAY_COL, APP_GAP, 3, {
        { .weight = DECK_H, .min = DECK_H, .max = DECK_H + 30 },
        { .weight = SIDE_H, .min = SIDE_H, .max = SIDE_H + 40 },
        { .weight = fmaxf(INPUT_MIN, h - 16 - DECK_H - SIDE_H), .min = INPUT_MIN },
    }, .tabs = 1, .tab_def = CT_TAB_DECK, .label = { "Deck", "Side so far", "Input" } };
    lay_rect r[3];
    lay_resolve(&a->lay, &a->set.layout[LAY_RECORD], 1, &col, x, y, w, h, r);
    if (r[0].w > 0) draw_deck(a, s, r[0].x, r[0].y, r[0].w, r[0].h, st);
    if (r[1].w > 0) draw_side(a, s, r[1].x, r[1].y, r[1].w, r[1].h, st);
    if (r[2].w > 0) draw_input(a, s, r[2].x, r[2].y, r[2].w, r[2].h, st);
}

static void rec_draw(app *a, void *st_, float x, float y, float w, float h)
{
    recscreen *s = st_;
    rec_status st;
    recorder_status(a->rec, &st);
    int locked = busy(st.state);
    /* what a panel that is not on screen (behind a tab) had drawn is forgotten */
    memset(s->r_input, 0, sizeof s->r_input);
    memset(s->r_channel, 0, sizeof s->r_channel);
    memset(s->r_lang, 0, sizeof s->r_lang);
    memset(s->r_list, 0, sizeof s->r_list);
    /* left | centre | right; by default the centre takes what the sides leave. When they do not
     * fit side by side the three are tabs (Recorder | Deck | Live text), and a column that is too
     * short for its panels shows them as tabs too. */
    lay_spec root = { LAY_ROW, APP_GAP, 3, {
        { .weight = LEFT_W, .min = LEFT_MIN },
        { .weight = fmaxf(CENTRE_MIN, w - 16 - LEFT_W - RIGHT_W), .min = CENTRE_MIN },
        { .weight = RIGHT_W, .min = RIGHT_MIN },
    }, .tabs = 1, .tab_def = RT_DECK, .label = { "Recorder", "Deck", "Live text" } };
    lay_rect r[3];
    lay_resolve(&a->lay, &a->set.layout[LAY_RECORD], 0, &root, x, y, w, h, r);
    if (r[0].w > 0) draw_left(a, s, r[0].x, r[0].y, r[0].w, r[0].h, locked);
    if (r[1].w > 0) draw_centre(a, s, r[1].x, r[1].y, r[1].w, r[1].h, &st);
    if (r[2].w > 0) draw_live(a, s, r[2].x, r[2].y, r[2].w, r[2].h, &st);
}

/* Brings the Deck up (its keys act on it), or the Options, when the window shows tabs. */
static void show_deck(app *a)
{
    lay_show(&a->lay, &a->set.layout[LAY_RECORD], 0, RT_DECK);
    lay_show(&a->lay, &a->set.layout[LAY_RECORD], 1, CT_TAB_DECK);
}

static void show_options(app *a)
{
    lay_show(&a->lay, &a->set.layout[LAY_RECORD], 0, RT_RECORDER);
    lay_show(&a->lay, &a->set.layout[LAY_RECORD], 2, LT_OPTIONS);
}

/* ---- input ---- */

static void menu_channel(app *a, recscreen *s)
{
    static const char *const name[REC_CH_COUNT] = { "Auto", "Left", "Right", "Both" };
    static const char *const info[REC_CH_COUNT] = { "the side with the sound", "", "", "mixed" };
    ui *u = &a->ui;
    ui_menu_open(u, MENU_CHANNEL, 0, s->r_channel[0], s->r_channel[1], s->r_channel[2], s->r_channel[3], 1, 1);
    for (int i = 0; i < REC_CH_COUNT; i++) ui_menu_add(u, name[i], info[i], i == a->set.rec_channel);
}

static void set_channel(app *a, int mode)
{
    if (mode < 0 || mode >= REC_CH_COUNT || busy(rstate(a))) return;     /* not in a recording */
    a->set.rec_channel = mode;
    recorder_set_channel(a->rec, mode);
    app_save_settings(a);
}

int record_set_channel(app *a, int mode)
{
    if (mode < 0 || mode >= REC_CH_COUNT || busy(rstate(a))) return -1;
    set_channel(a, mode);
    return 0;
}

static void open_dd(app *a, recscreen *s, int id)
{
    int menu = id == RH_DD_INPUT ? MENU_INPUT : id == RH_DD_CHANNEL ? MENU_CHANNEL : MENU_LANG;
    if (ui_menu_is_open(&a->ui, menu)) {
        ui_menu_close(&a->ui);
        return;
    }
    if (id == RH_DD_INPUT) menu_input(a, s->r_input[0], s->r_input[1], s->r_input[2], s->r_input[3], 1, 0);
    else if (id == RH_DD_CHANNEL) menu_channel(a, s);
    else menu_language(a, s->r_lang[0], s->r_lang[1], s->r_lang[2], s->r_lang[3], 0, 0);
}

/* Another side, or another tape, goes into the recorder: its counter is not the one that was said. */
static void choose_side(app *a, recscreen *s, char side)
{
    (void)a;
    if (side != s->side) s->counter = -1;
    s->side = side;
    s->ended = 0;
}

/* A new tape (made when a copy starts), from its first side. */
static void choose_new_tape(recscreen *s)
{
    if (s->tape_id || s->side != 'A') s->counter = -1;
    s->tape_id = 0;
    s->side = 'A';
    s->ended = 0;
}

void record_next_side(app *a, int64_t tape, char *out, size_t cap)
{
    recscreen *s = self(a);
    if (cap) out[0] = 0;
    if (!s || busy(rstate(a))) return;
    reload_tapes(a, s);
    if (s->tape_id == tape && tape_index(s, tape) >= 0 && tape_index(s, tape) < 64) {
        char side = s->side;
        if (side_has(s, 'A') > 0 && side_has(s, 'B') > 0) choose_new_tape(s);
        else first_free_side(s);
        if (s->side != side) s->counter = -1;
        s->ended = 0;                                   /* "side finished" was about the one before */
        if (s->visible) monitor(a, s);
    }
    char nm[64];
    tape_label(s, nm, sizeof nm);
    snprintf(out, cap, "%s" DOT "side %c", nm, s->side);
}

/* The speed switch as set (slow: 1.2 cm/s); said: it counts as said for the tape (the dock's copy needs it). */
static void set_speed(app *a, recscreen *s, int slow, int said)
{
    s->speed = slow ? 1.2 : 2.4;
    a->set.rec_slow = slow ? 1 : 0;
    app_save_settings(a);
    if (said) {
        dock_chk *c = chk_ensure(s, s->tape_id);
        c->speed10 = (unsigned char)speed10(s);
        if (s->tape_id) chk_save(a, s);
    }
}

static void rec_transport(app *a, void *st_, int action)
{
    recscreen *s = st_;
    rec_state rs = rstate(a);
    switch (action) {
    case TP_REC:
        if (rs == REC_MONITORING || rs == REC_OFF) record_start(a);
        else if (rs == REC_PAUSED) rec_pause(a, s, 0);
        break;
    case TP_PLAY:
        /* a copy of the dock is not paused: the recorder plays on, and what it played meanwhile
         * would be lost without a word */
        if (ct_running(&s->ct) && rs == REC_RECORDING)
            app_notice(a, K_ORANGE, 8000, "Copy whole tape cannot pause: the recorder plays on. Stop (S) ends the copy "
                       "and keeps what was copied");
        else if (rs == REC_RECORDING || rs == REC_PAUSED) rec_pause(a, s, rs == REC_RECORDING);
        break;
    case TP_STOP:
        if (busy(rs)) stop_and_review(a, s);
        else if (ct_running(&s->ct)) copy_cancel(a, s);        /* during the rewind: STOP the dock */
        break;
    default:
        break;
    }
}

static int on_key(app *a, recscreen *s, const SDL_Event *e)
{
    SDL_Keycode k = e->key.key;
    if (e->key.mod & (SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_GUI)) return 0;
    /* a key held down does its action once: the repeats would pause and go on, or go round Listen */
    if (e->key.repeat && (k == SDLK_R || k == SDLK_SPACE || k == SDLK_S || k == SDLK_M)) return 1;
    switch (k) {
    case SDLK_R: show_deck(a); rec_transport(a, s, TP_REC); return 1;
    case SDLK_SPACE: show_deck(a); rec_transport(a, s, TP_PLAY); return 1;
    case SDLK_S: show_deck(a); rec_transport(a, s, TP_STOP); return 1;
    case SDLK_M: show_options(a); toggle_option(a, RO_SPEAKERS); return 1;
    default: return 0;
    }
}

static int on_click(app *a, recscreen *s, const SDL_MouseButtonEvent *b)
{
    if (b->button != SDL_BUTTON_LEFT) return 0;
    const ui_hitbox *h = ui_hit_at(&a->ui, b->x, b->y);
    int id = h ? h->id : 0, arg = h ? h->arg : 0;
    switch (id) {
    case RH_TAPE:
        if (arg >= 0 && (size_t)arg < s->n_tapes && s->tapes[arg].id != s->tape_id) {
            s->tape_id = s->tapes[arg].id;
            s->ended = 0;
            s->counter = -1;
            first_free_side(s);
        }
        break;
    case RH_NEWTAPE: choose_new_tape(s); break;
    case RH_WARN_NEW: choose_new_tape(s); break;
    case RH_WARN_OTHER: choose_side(a, s, s->side == 'A' ? 'B' : 'A'); break;
    case RH_SIDE: choose_side(a, s, arg ? 'B' : 'A'); break;
    case RH_CASSETTE: set_cassette(a, s, arg); break;
    case RH_SPEED: set_speed(a, s, arg, dock_here(s)); break;     /* with a dock: this is the speed the recorder is set to */
    case RH_OPTION: toggle_option(a, arg); break;
    case RH_LISTEN:
        if (arg >= 0 && arg <= 2) a->set.rec_speakers = arg;
        app_save_settings(a);
        break;
    case RH_OPEN_REVIEW: app_set_tab(a, TAB_REVIEW); break;
    case RH_GO_DOCK: app_set_tab(a, TAB_DOCK); break;
    case RH_REC_START: rec_transport(a, s, TP_REC); break;
    case RH_AUTOCTL:
        a->set.dock_autoctl = !a->set.dock_autoctl;
        app_save_settings(a);
        break;
    case RH_REC_STOP: rec_transport(a, s, TP_STOP); break;
    case RH_DOCK_AUTOREV: chk_toggle(a, s, 2 + arg); break;
    case RH_DD_INPUT: open_dd(a, s, RH_DD_INPUT); break;
    case RH_DD_CHANNEL: open_dd(a, s, RH_DD_CHANNEL); break;
    case RH_DD_LANG: open_dd(a, s, RH_DD_LANG); break;
    case RH_LIVE: toggle_live(a); break;
    default: return 0;
    }
    return 1;
}

static void on_device(app *a, recscreen *s, const SDL_AudioDeviceEvent *d)
{
    if (!d->recording) return;
    if (d->type == SDL_EVENT_AUDIO_DEVICE_REMOVED && recorder_is_device(a->rec, d->which)) {
        if (busy(rstate(a))) {
            stop_for(a, s, "the sound input was unplugged");
        } else {
            recorder_close(a->rec);
            if (!a->input_dock_left) app_notice(a, K_ORANGE, 8000, "the sound input was unplugged");
        }
    }
    a->input_dock_left = 0;                             /* the input went back from the dock's sound: said */
    /* follow the chosen device (it may have come back, or the default changed) */
    if (s->visible && !busy(rstate(a)) && !a->virtual_input) {
        SDL_AudioDeviceID want = a->input_sel >= 0 ? a->inputs[a->input_sel].id : 0;
        if (!want || !recorder_is_device(a->rec, want)) monitor(a, s);
    }
}

static int rec_event(app *a, void *st, const SDL_Event *e)
{
    recscreen *s = st;
    switch (e->type) {
    case SDL_EVENT_KEY_DOWN: return on_key(a, s, e);
    case SDL_EVENT_MOUSE_BUTTON_DOWN: return on_click(a, s, &e->button);
    case SDL_EVENT_MOUSE_WHEEL: {
        /* the tape list scrolls (rows that do not fit are reached so) */
        float dx, dy, mx = e->wheel.mouse_x, my = e->wheel.mouse_y;
        ui_wheel_d(&e->wheel, 0, &dx, &dy);
        if (SDL_GetModState() & SDL_KMOD_CTRL) return 1;    /* Ctrl+wheel zooms; nothing here zooms */
        if (dy == 0 || s->r_list[2] <= 0 || mx < s->r_list[0] || mx >= s->r_list[0] + s->r_list[2] || my < s->r_list[1] ||
            my >= s->r_list[1] + s->r_list[3])
            return 0;
        s->list_first -= ui_wheel_take(&s->list_wheel, dy);      /* a row a notch (a short list); clamped when drawn */
        return 1;
    }
    case SDL_EVENT_AUDIO_DEVICE_ADDED: case SDL_EVENT_AUDIO_DEVICE_REMOVED:
        on_device(a, s, &e->adevice);
        return 1;
    default: return 0;
    }
}

/* The track lane grows by the trend columns the recording added. */
static void track_follow(recscreen *s, const rec_status *st)
{
    if (st->state != REC_RECORDING && st->state != REC_PAUSED) return;
    int64_t add = (st->frames - s->track_frames) / TRACK_COL;
    if (add <= 0) return;
    if (add > REC_TREND) add = REC_TREND;
    if (s->n_track + add > s->cap_track) {
        int nc = s->cap_track ? s->cap_track * 2 : 4096;
        while (nc < s->n_track + add) nc *= 2;
        float *nv = realloc(s->track, (size_t)nc * sizeof *nv);
        if (!nv) return;
        s->track = nv;
        s->cap_track = nc;
    }
    for (int64_t i = 0; i < add; i++) s->track[s->n_track++] = st->trend[REC_TREND - add + i];
    s->track_frames += add * TRACK_COL;
    if (s->track_frames < st->frames - (int64_t)REC_TREND * TRACK_COL) s->track_frames = st->frames;
}

/* Follows the recording: the track lane, and what is said about it. Timed by
 * the tape (frames), so fed audio gives the same as a real recording. */
static void follow(app *a, recscreen *s, const rec_status *rs)
{
    track_follow(s, rs);
    in_follow(a, s, rs);
    if (rs->state == REC_RECORDING && !s->started_at) s->started_at = time(NULL) - (time_t)(rs->frames / REC_RATE);
    if (rs->state == REC_RECORDING) {
        /* clipping that held for a second is said once, with where it was */
        int v = verdict_of(a, rs);
        if (v != s->verdict) {
            s->verdict = v;
            s->verdict_since = rs->frames;
        } else if (v == V_CLIP && s->clip_at < 0 && rs->frames - s->verdict_since >= REC_RATE) {
            s->clip_at = s->verdict_since;
        }
        if (s->clip_at >= 0 && !s->clip_told) {
            char t[16];
            s->clip_told = 1;
            fmt_mmss(t, sizeof t, (double)s->clip_at / REC_RATE);
            app_notice(a, K_RED, 20000, "it clipped at %s: lower the volume on the recorder before the next copy", t);
        }
    }
    if (busy(rs->state) && rs->dropped > s->dropped) s->dropped = rs->dropped;
    if (s->dropped > 0 && !s->drop_told) {                /* the status bar keeps saying how much */
        s->drop_told = 1;
        app_notice(a, K_ORANGE, 15000, "the disk is slow: some sound was lost (see the status bar)");
    }
}

int record_input_held(app *a)
{
    if (!a->rec) return 0;
    rec_state st = rstate(a);
    if (busy(st)) return 1;
    recscreen *s = self(a);
    return s && (ct_running(&s->ct) || (st == REC_MONITORING && listening(a)));
}

/* The dock's sound came while the input was held: it is taken now that the input is free. */
static void dock_input_follow(app *a, recscreen *s)
{
    if (!a->input_dock_wait || record_input_held(a)) return;
    app_refresh_inputs(a);
    if (a->input_on_dock && s->visible && !a->has_pending) monitor(a, s);
}

static void rec_tick(app *a, void *st_)
{
    recscreen *s = st_;
    rec_status rs;
    dock_input_follow(a, s);
    recorder_status(a->rec, &rs);
    /* the copy: sound after PLAY says the tape plays. The block just measured and the recording's own
     * flag; the peak hold (also while paused) only once copying ran as long as it reaches back: before,
     * it still holds the rewind and the keys */
    if ((s->ct.state == CT_PLAY || s->ct.state == CT_COPYING) && rs.state != REC_PAUSED) {
        /* only sound that is recorded counts: a pause (never during a copy) would hear what is lost */
        int h = rs.heard || rs.level_db > REC_SOUND_DB;
        if (s->ct.state == CT_COPYING && ms_now() - s->ct.t_state >= (long long)REC_HOLD_BLOCKS * REC_BLOCK * 1000 / REC_RATE &&
            rs.hold_db > REC_SOUND_DB)
            h = 1;
        if (h) ct_heard(&s->ct);
    }
    /* auto reverse: a silence late on side A is the turn */
    if (s->ct.state == CT_COPYING && rs.state == REC_RECORDING)
        ct_silence(&s->ct, ms_now(), rs.frames * 1000 / REC_RATE, rs.silent * 1000 / REC_RATE);
    dock_tick(a, s);
    auto_listen(a, s, &rs);
    /* heard or not follows the switch, the state and the volume knob */
    int hear = rs.state != REC_OFF && listening(a);
    if (hear != s->heard || a->set.volume != s->heard_vol) {
        recorder_set_playthrough(a->rec, hear, a->set.volume);
        s->heard = hear;
        s->heard_vol = a->set.volume;
    }
    follow(a, s, &rs);
    /* the disk filling up while recording: a warning with 10 minutes left, and
     * with one minute left the side ends and is kept, before a write fails */
    if (rs.state == REC_RECORDING) {
        int64_t free_b = app_disk_free(a), per_min = (int64_t)REC_RATE * (s->bits == 16 ? 2 : 3) * 60;
        if (free_b >= 0 && free_b < per_min) {
            ct_recording_ended(&s->ct, ms_now(), 0, "the disk is nearly full");
            app_notice(a, K_RED, 15000, "the disk is nearly full: the recording stopped and is kept for Review");
            if (s->by_hand) app_notify(a, 1, "The disk is nearly full: the recording stopped and is kept.");
            stop_and_review(a, s);
            return;
        }
        int warn = a->set.disk_warn_min >= 1 && a->set.disk_warn_min <= SET_DISK_WARN_MAX ? a->set.disk_warn_min : 10;
        if (free_b >= 0 && free_b < warn * per_min && !s->disk_warned) {
            s->disk_warned = 1;
            app_notice(a, K_ORANGE, 15000, "less than %d minutes of room left on the disk", warn);
            app_notify(a, 1, "Less than %d minutes of room left on the disk.", warn);
        }
    }
    if (s->ended && !a->has_pending && !busy(rs.state)) {
        /* the finished side was saved or discarded: ready for the next */
        s->ended = 0;
        monitor(a, s);
    }

    if (rs.autostopped && busy(rs.state)) {
        int64_t f = finish(a, s);
        recorder_close(a->rec);
        s->ended = f > 0;
        s->ended_frames = f;
        app_notice(a, K_GREEN, 8000, "side finished: stopped after %d s of silence", autostop_s(a));
        ct_recording_ended(&s->ct, ms_now(), 1, NULL);  /* the copy: STOP to the dock */
        dock_drain(a, s);
        int own = s->by_hand;                           /* a copy says its own end (dock_tick) */
        auto_stop(a, s);
        if (own && f > 0) {
            char nm[64], what[160];
            tape_label(s, nm, sizeof nm);
            snprintf(what, sizeof what, "%s" DOT "side %c is recorded and waits in Review.", nm, s->side);
            side_over(a, what);
        }
        return;
    }
    if (rs.failed && busy(rs.state)) {
        stop_for(a, s, "cannot write the file (is the disk full?)");
        return;
    }
    if (s->live_flushing && a->live) {
        live_status ls;
        live_get_status(a->live, &ls);
        /* done when the draft has written out the end (not just between two
         * pieces); 30 s at most, whatever whisper is doing */
        Uint64 since = SDL_GetTicks() - s->live_flush_at;
        if ((ls.state != LIVE_WORKING && !ls.flushing && since > 1500) || since > 30000) {
            live_stop(a->live);
            s->live_flushing = 0;
        } else {
            app_wake_in(a, 250);
        }
    }
    if (rs.state != REC_OFF) app_wake_in(a, 50);        /* the meter and the reels move */
}

/* The dock and a running copy do not stop when another view is showing. */
void record_background_tick(app *a)
{
    recscreen *s = self(a);
    if (!s) return;
    if (ct_running(&s->ct) || s->review_held || s->rev_until || busy(rstate(a))) rec_tick(a, s);   /* all of it */
    else {
        dock_input_follow(a, s);
        dock_tick(a, s);
    }
}

static void rec_info(app *a, void *st_, view_info *vi)
{
    recscreen *s = st_;
    rec_status st;
    recorder_status(a->rec, &st);
    double total = side_total(s), secs = (double)shown_frames(s, &st) / REC_RATE;
    vi->nav_ok = 0;
    vi->play_ok = st.state == REC_RECORDING || st.state == REC_PAUSED;
    vi->playing = st.state == REC_RECORDING;
    vi->rec_ready = st.state == REC_MONITORING && !a->has_pending;
    snprintf(vi->tc_label, sizeof vi->tc_label, "Tape");
    fmt_mmss(vi->tc, sizeof vi->tc, secs);
    char l[16];
    fmt_mmss(l, sizeof l, total - secs > 0 ? total - secs : 0);
    snprintf(vi->tc_sub, sizeof vi->tc_sub, "left %s", l);
    switch (st.state) {
    case REC_RECORDING: {
        snprintf(vi->chip, sizeof vi->chip, "Recording");
        vi->chip_k = K_RED;
        /* the tape and side, what is written, when the file's length was last saved in it */
        char nm[61];
        tape_label(s, nm, sizeof nm);
        snprintf(vi->status, sizeof vi->status, "%s" DOT "side %c" DOT "%.1f MB written" DOT "file length saved %lld s ago",
                 nm, s->side, (44.0 + (double)st.frames * (s->bits / 8)) / 1e6,
                 (long long)((st.frames - st.saved_frames) / REC_RATE));
        break;
    }
    case REC_ARMED:
        snprintf(vi->chip, sizeof vi->chip, "Waiting");
        vi->chip_k = K_ORANGE;
        snprintf(vi->status, sizeof vi->status, "recording starts with the sound");
        break;
    case REC_PAUSED:
        snprintf(vi->chip, sizeof vi->chip, "Paused");
        vi->chip_k = K_ORANGE;
        snprintf(vi->status, sizeof vi->status, "paused");
        break;
    default:
        if (s->ended) {
            snprintf(vi->chip, sizeof vi->chip, "End of side");
            vi->chip_k = K_GREEN;
            snprintf(vi->status, sizeof vi->status, "stopped after %d s of silence", autostop_s(a));
        } else {
            snprintf(vi->chip, sizeof vi->chip, "Ready");
            vi->chip_k = K_DIM;
            snprintf(vi->status, sizeof vi->status, "%s", st.state == REC_MONITORING ? "watching the input level"
                     : a->has_pending ? "a side is waiting in Review" : "the input is closed");
        }
        break;
    }
    if (busy(st.state) || s->ended) {
        if (st.dropped) snprintf(vi->status_sub, sizeof vi->status_sub, DOT "%.1f s lost: the disk was slow",
                                 (double)st.dropped / REC_RATE);
        else snprintf(vi->status_sub, sizeof vi->status_sub, DOT "no dropouts");
    }
}

static void rec_choose(app *a, void *st, int id, int arg, int index)
{
    recscreen *s = st;
    if (id == MENU_CHANNEL) {
        set_channel(a, index);
        return;
    }
    int input = id == MENU_INPUT;
    menu_choose(a, id, arg, index);
    if (input) monitor(a, s);
}

static void rec_shown(app *a, void *st, int on)
{
    recscreen *s = st;
    s->visible = on;
    if (on) {
        reload_tapes(a, s);
        monitor(a, s);
    } else {
        if (!busy(rstate(a)) && !ct_running(&s->ct)) recorder_close(a->rec);    /* a copy goes on without the view */
    }
}

static void rec_changed(app *a, void *st)
{
    recscreen *s = st;
    reload_tapes(a, s);
}

static void *rec_create(app *a)
{
    recscreen *s = calloc(1, sizeof *s);
    if (!s) return NULL;
    s->side = 'A';
    s->speed = a->set.rec_slow ? 1.2 : 2.4;   /* as last time */
    s->first_cass = 1;                  /* 60 min */
    s->counter = -1;
    s->clip_at = -1;
    s->list_sel = -1;
    if (lvh_init(&s->lh, IN_COLS, IN_COL_BLOCKS) != 0) {
        free(s);
        return NULL;
    }
    pause_init(&s->pauses, 80);
    s->spec = calloc(IN_FFT / 2 + 1, sizeof *s->spec);
    s->spec_floor = calloc(IN_FFT / 2 + 1, sizeof *s->spec_floor);
    s->hum_pw = calloc(HUM_FFT / 2 + 1, sizeof *s->hum_pw);
    in_reset(s);
    reload_tapes(a, s);
    return s;
}

static void rec_destroy(app *a, void *st)
{
    recscreen *s = st;
    (void)a;
    lib_tapes_free(s->tapes, s->n_tapes);
    free(s->track);
    lvh_free(&s->lh);
    pause_free(&s->pauses);
    free(s->spec);
    free(s->spec_floor);
    free(s->hum_pw);
    free(s);
}

static const help_row rec_help[] = {
    { "1", "Cable from EAR on the recorder to LINE IN on this computer." },
    { "2", "Play a loud bit and set the volume wheel until Input says GOOD LEVEL. Rewind." },
    { "3", "Choose the tape (the list starts on a new tape) and the side, then press r or Record on the Deck." },
    { "4", "Press PLAY on the recorder. It stops by itself at the end of the side." },
    { "5", "Review the notes and save them." },
    { "input", "the level of the last 60 s, the live spectrum with the hum and the hiss, and the readings under them; Recording file says what is being written" },
    { "dock", "With the dock connected, its keys, Copy whole tape and MAN \xC2\xB7 REMOTE are on the Dock view (4). A copy records here like any other side; Stop ends it." },
    { "auto", "Auto control, beside Record with the dock connected: Record also presses PLAY on the recorder, and STOP when the recording ends (Stop, the end of the side) or is paused; going on presses PLAY again. It never presses REC and does not rewind." },
    { "save", "Save by itself, in Options: a side that ended by itself goes into the Library without Review, and Record goes on to the next side. One ended with Stop, one with no note in it or with another tape's header waits in Review" },
    { "r", "record" },
    { "space", "pause or go on (not during a copy of the dock: the recorder would play on)" },
    { "s", "stop and review (during a copy of the dock: end the copy)" },
    { "m", "listen to the input: off, while recording, always" },
};

const screen record_screen = {
    "Record", rec_create, rec_destroy, rec_draw, rec_event, rec_tick, rec_changed, rec_shown, rec_info,
    rec_transport, rec_choose, NULL, rec_help, (int)(sizeof rec_help / sizeof *rec_help)
};

int record_open_menu(app *a, const char *name)
{
    recscreen *s = self(a);
    if (!s || !name) return 0;
    /* the channel only when it can be chosen (not while recording, not on a mono input) */
    const ui_hitbox *ch = ui_hit_at(&a->ui, s->r_channel[0] + 1, s->r_channel[1] + 1);
    if (!strcmp(name, "input") && s->r_input[2] > 0) open_dd(a, s, RH_DD_INPUT);
    else if (!strcmp(name, "channel") && s->r_channel[2] > 0 && ch && ch->id == RH_DD_CHANNEL) open_dd(a, s, RH_DD_CHANNEL);
    else if (!strcmp(name, "language") && s->r_lang[2] > 0) open_dd(a, s, RH_DD_LANG);
    else return 0;
    return 1;
}
