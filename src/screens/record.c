/* Record: see record_screen.h. Layout after docs/mockup/v2 (demo-*.dc.html),
 * with the Steps panel in place of the file and the log. */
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
#include "utf8.h"
#include "speech.h"
#include "store.h"
#include "wav.h"

#define ROW 24
#define SIDE_W 240
#define STEPS_W 264                     /* the right column: Live text and Steps */
#define TOP_H 168
#define TRACK_H 150
#define LEVEL_H 153
#define WARN_H 64                       /* room under Side for the line about a side that has audio */
#define LIVE_MIN_H 150
#define STEPS_H 266                     /* the Steps panel, as tall as it gets with no warning on it */
#define TRACK_COL (REC_RATE / 2)        /* track lane: one peak per 0.5 s, as the trend */
#define DOCK_H 424                      /* the dock panel in the right column */
#define DOCK_LIVE_MIN 120               /* Live text keeps at least this much beside it */
#define CHK_MAX 256

enum { V_NONE, V_NOSOUND, V_QUIET, V_GOOD, V_LOUD, V_CLIP };

/* What was ticked off on the recorder for one tape (its switches cannot be set
 * from the dock): MAN/HOLD-REMOTE on REMOTE, the speed switch (the speed that
 * was confirmed, in tenths of cm/s; 0 none), auto reverse off. */
typedef struct {
    int64_t tape;                       /* 0 = the new tape that is not made yet */
    unsigned char remote, speed10, autorev;
} dock_chk;

/* One line under a step: what went wrong, or is worth knowing, with its colour. */
typedef struct {
    int k;                              /* K_* */
    char text[120];
} step_note;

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
    /* the steps: what has happened so far in this copy */
    int level_ok;                       /* 1: the level was GOOD for a second while monitoring */
    int64_t good_since;                 /* recorder frames fed when the level turned GOOD, -1 none */
    int sound_seen;                     /* 1: this copy is recording and sound has arrived */
    int verdict;                        /* the level verdict while recording and since when */
    int64_t verdict_since;              /* frame */
    int64_t clip_at;                    /* frame where clipping held for a second, -1 none */
    int64_t dropped;                    /* frames lost to a slow disk in this copy */
    step_note end_note;                 /* disk nearly full, write failure, unplugged: k 0 = none */
    int disk_warned;                    /* little room left on the disk: said once */
    int heard, heard_vol;               /* the play-through as last asked for (rec_tick) */
    /* live text */
    int live_flushing;
    Uint64 live_flush_at;
    /* the dock */
    copy_tape ct;                       /* Copy whole tape */
    int ct_seen;                        /* the end of the last copy was told */
    long long ct_rewind_end;            /* when the rewind is meant to end (ms ticks), for its bar */
    dock_rec_guard recg;                /* REC asks twice */
    dock_status dst;                    /* the dock as of the last tick */
    int dock_up;                        /* it was connected at the last tick */
    int dock_drawn;                     /* the panel was drawn in the last frame */
    int review_held;                    /* the REVIEW key is down */
    Uint64 review_down;
    Uint64 rev_until, rev_refresh;      /* a timed REVIEW (a quick click): when it ends, last refreshed; 0 none */
    dock_chk chk[CHK_MAX];
    int n_chk;
    dock_chk chk_new;                   /* for the new tape */
    /* layout of the last frame */
    float r_input[4], r_channel[4], r_lang[4];
} recscreen;

static recscreen *self(app *a) { return a->n_screens > TAB_RECORD ? a->state[TAB_RECORD] : NULL; }

static void chk_load(app *a, recscreen *s);
static void dock_drain(app *a, recscreen *s);
static void stop_and_review(app *a, recscreen *s);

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
    if (!chosen_tape(s)) s->tape_id = 0;                /* gone: a new tape, never another one */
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

/* "Tape 01", or "Tape 04 (new)" while the tape is still to be made. */
static void tape_label(const recscreen *s, char *out, size_t cap)
{
    const lib_tape *t = chosen_tape(s);
    if (t) {
        snprintf(out, cap, "%s", t->name);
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
static const char *const CASS_LABEL[3] = { "30 min", "60 min", "90 min" };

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

static rec_state rstate(app *a)
{
    rec_status st;
    recorder_status(a->rec, &st);
    return st.state;
}

static int busy(rec_state st) { return st == REC_ARMED || st == REC_RECORDING || st == REC_PAUSED; }

/* ---- the dock: what is ticked per tape, the rewind time ---- */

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
            c->autorev = ar != 0;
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
    fprintf(f, "# Tapes dock: what was ticked off on the recorder, per tape (id remote speed*10 autoreverse-off)\n");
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
    out[2] = c && c->autorev;
}

static void chk_toggle(app *a, recscreen *s, int which)
{
    dock_chk *c = chk_ensure(s, s->tape_id);
    int on[3];
    chk_state(s, on);
    if (which == 0) c->remote = !on[0];
    else if (which == 1) c->speed10 = on[1] ? 0 : (unsigned char)speed10(s);
    else c->autorev = !on[2];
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

/* Seconds REVIEW is held to rewind: what was set, else worked out from the cassette. */
static int rewind_s(app *a, const recscreen *s)
{
    if (a->set.dock_rewind_s > 0) return a->set.dock_rewind_s;
    const lib_tape *t = chosen_tape(s);
    return dock_auto_rewind_s(lib_cassette_minutes(t ? t->cassette : CASS[s->first_cass]));
}

/* The side waits in Review (while recording, the pending side is the recording). */
static int waiting(app *a, int64_t tape, char side)
{
    return a->has_pending && !busy(rstate(a)) && a->pending.tape_id == tape && a->pending.side == side;
}

/* Forgets what the steps of the last copy showed. */
static void steps_reset(recscreen *s)
{
    s->level_ok = 0;
    s->good_since = -1;
    s->sound_seen = 0;
    s->verdict = V_NONE;
    s->clip_at = -1;
    s->dropped = 0;
    s->end_note.text[0] = 0;
    s->disk_warned = 0;
}

/* The line under the last step: what ended the copy early, or a warning about the disk. */
static void end_note(recscreen *s, int k, const char *fmt, ...)
{
    s->end_note.k = k;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s->end_note.text, sizeof s->end_note.text, fmt, ap);
    va_end(ap);
    if (s->end_note.text[0] >= 'a' && s->end_note.text[0] <= 'z') s->end_note.text[0] = (char)(s->end_note.text[0] - 32);
}

/* Whether the input is heard now: never, while a side records, or always. */
static int listening(app *a)
{
    int m = a->set.rec_speakers;
    return m == 2 || (m == 1 && busy(rstate(a)));
}

/* Opens the chosen input for monitoring when the view shows and nothing waits. */
static void monitor(app *a, recscreen *s)
{
    if (busy(rstate(a))) return;
    recorder_close(a->rec);
    if (!a->has_pending) steps_reset(s);                /* a fresh copy: nothing is done yet */
    if (!s->visible || a->has_pending || !a->n_inputs || a->input_sel < 0) return;
    SDL_AudioDeviceID dev = a->virtual_input ? 0 : a->inputs[a->input_sel].id;
    if (recorder_open(a->rec, dev) != 0) {
        app_notice(a, K_RED, 8000, "cannot open %s: %s", a->input_name, SDL_GetError());
        return;
    }
    recorder_set_autostop(a->rec, a->set.rec_autostop);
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
    app_library_changed(a);
    if (!chosen_tape(s)) reload_tapes(a, s);
    chk_made(a, s, id);
    return 0;
}

/* Takes back a tape made for a copy that did not start. */
static void unmake_tape(app *a, recscreen *s, int64_t id)
{
    lib_tape_delete(a->lib, id, NULL);
    if (s->tape_id == id) s->tape_id = 0;
    app_library_changed(a);
}

int record_start(app *a)
{
    recscreen *s = self(a);
    if (!s || busy(rstate(a))) return -1;
    if (a->has_pending) {
        app_notice(a, K_ORANGE, 6000, "a side is waiting in Review: save or discard it first");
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
    if (lib_pending_set(a->lib, &p) != TC_OK) {
        app_notice(a, K_RED, 8000, "cannot write to the library: %s", lib_errmsg(a->lib));
        remove_file(s->abs);
        if (made) unmake_tape(a, s, tape);
        return -1;
    }
    recorder_set_autostop(a->rec, a->set.rec_autostop);
    s->bits = a->set.rec_bits == 16 ? 16 : 24;      /* the Recording quality of Preferences */
    recorder_set_bits(a->rec, s->bits);
    if (recorder_start(a->rec, s->abs, a->set.rec_wait) != 0) {
        lib_pending_clear(a->lib);
        remove_file(s->abs);                        /* the empty file it may have made */
        app_notice(a, K_RED, 8000, "cannot record: %s", SDL_GetError());
        if (made) unmake_tape(a, s, tape);
        return -1;
    }
    if (player_state(a->pl) == PL_PLAYING) player_pause(a->pl, 1);
    a->quit_armed = 0;
    app_pending_reload(a);
    s->ended = 0;
    s->n_track = 0;
    s->track_frames = 0;
    s->sound_seen = 0;
    s->verdict = V_NONE;
    s->clip_at = -1;
    s->dropped = 0;
    s->end_note.text[0] = 0;
    s->disk_warned = 0;
    live_begin(a, 0);
    return 0;
}

/* Ends the recording; returns frames kept (the file and pending record are
 * removed when nothing was recorded). */
static int64_t finish(app *a, recscreen *s)
{
    int64_t frames = 0;
    int rc = recorder_stop(a->rec, &frames);
    a->quit_armed = 0;
    if (frames == 0) {
        remove_file(s->abs);
        lib_pending_clear(a->lib);
        if (s->made_tape && s->made_tape == s->tape_id) unmake_tape(a, s, s->made_tape);   /* no empty tape stays */
    } else if (rc != 0) {
        app_notice(a, K_RED, 10000, "the file could not be written completely; what was written is kept");
    }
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
    if (busy(rstate(a))) {
        int64_t f;
        recorder_stop(a->rec, &f);
        remove_file(s->abs);
        lib_pending_clear(a->lib);
        app_pending_reload(a);
    } else if (s->ended && a->has_pending && a->pending.path && !strcmp(a->pending.path, s->rel)) {
        remove_file(s->abs);
        lib_pending_clear(a->lib);
        app_pending_reload(a);
        s->ended = 0;
    }
    if (a->live) live_stop(a->live);
    dock_drain(a, s);
}

/* Ends a recording for a reason the user did not choose. */
static void stop_for(app *a, recscreen *s, const char *why)
{
    ct_recording_ended(&s->ct, (long long)SDL_GetTicks(), 0, why);
    int64_t frames = finish(a, s);
    dock_drain(a, s);
    recorder_close(a->rec);
    end_note(s, K_RED, "%s: stopped%s", why, frames ? ", what was copied is kept" : "");
    if (frames) app_notice(a, K_RED, 30000, "%s: recording stopped, %lld s kept for Review", why,
                           (long long)(frames / REC_RATE));
    else app_notice(a, K_RED, 30000, "%s: recording stopped, nothing was recorded", why);
}

void record_select(app *a, int64_t tape_id, char side, double speed)
{
    recscreen *s = self(a);
    if (!s || busy(rstate(a))) return;
    reload_tapes(a, s);
    if (tape_id) {
        s->tape_id = tape_id;
        if (!chosen_tape(s)) reload_tapes(a, s);
        first_free_side(s);
    }
    if (side == 'A' || side == 'B') s->side = side;
    if (speed > 0) s->speed = speed;
}

/* ---- synthetic and file audio (screenshot mode) ---- */

static void follow(app *a, recscreen *s, const rec_status *rs);
static void rec_tick(app *a, void *st_);

/* Feeds n samples as the input would, following the recording every 5 s of
 * audio. live: also lets the draft keep up, as it would at real time. */
static void feed(app *a, const float *x, int64_t n, int live)
{
    recscreen *s = self(a);
    const int64_t step = 5 * REC_RATE;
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
    for (int k = 0; k < REC_AUTOSTOP_S + 1; k++) feed(a, buf, CH, 0);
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
            if (SDL_GetAtomicInt(j->stopping)) { got = TC_E_IO; break; }
            if (info.frames > 0) SDL_SetAtomicInt(&j->permille, (int)(done >= info.frames ? 1000 : done * 1000 / info.frames));
        }
        if (got < 0) j->rc = (int)got;
        else if (got > 0) j->rc = TC_E_IO;
        free(buf);
        int rc2 = wav_writer_close(w);
        if (j->rc == TC_OK) j->rc = rc2;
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
        if (s) unmake_tape(a, s, j->tape);
        else lib_tape_delete(a->lib, j->tape, NULL);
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
        app_notice(a, K_ORANGE, 6000, "a side is waiting in Review: save or discard it first");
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
    app_notice(a, K_TEXT, 60000, "importing %s" ELLIPSIS, path_name(path));
    jobs_submit(a->jobs, import_run, import_done, j);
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
        return;
    }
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
    } else if (o == RO_SPEAKERS) {
        a->set.rec_speakers = (a->set.rec_speakers + 1) % 3;      /* the M key goes round */
    } else if (o == RO_WAIT) {
        a->set.rec_wait = !a->set.rec_wait;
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

static void fmt_db(char *out, size_t cap, float db)
{
    if (db <= -99) snprintf(out, cap, DASH);
    else snprintf(out, cap, "%s%.1f", db < -0.05f ? MINUS : "", fabsf(db));
}

/* Height of what the tape panel holds under the tape list: Side, the line
 * about it, Cassette and Speed. */
static float tape_rest(void)
{
    return 4 + (14 + 5) + (24 + 5) + WARN_H + (14 + 5) + (24 + 8) + (14 + 5) + 24 + 8;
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
        char nm[48], len[16], msg[200];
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
        ui_str_fit(u, f, x, y + 7, w, "nothing copied from this side yet", UK(u, K_DIM));
    }
}

static void draw_tape_panel(app *a, recscreen *s, float x, float y, float w, float h, int locked)
{
    ui *u = &a->ui;
    float top = ui_panel(u, x, y, w, h, "Tape in the recorder", locked ? "locked" : "");
    ui_hit(u, x, y, w, h, RH_TAPEPANEL, 0);
    ui_font b = ui_body(u), m = ui_f(T_MONO, 12);
    float cy = top + 4, rx = x + 1, rw = w - 2;
    /* the list: "+ New tape" first (the default), then the tapes of the library; it
     * keeps the room the rest leaves, and scrolls to the one chosen */
    int fit = (int)((y + h - tape_rest() - cy) / ROW);
    if (fit < 2) fit = 2;
    int rows = (int)s->n_tapes + 1, ti = tape_index(s, s->tape_id) + 1, first = 0;
    if (rows > fit) first = ti - fit + 1 > 0 ? ti - fit + 1 : 0;
    if (first > rows - fit) first = rows - fit > 0 ? rows - fit : 0;
    for (int r = first; r < rows && r < first + fit; r++) {
        int on = r == ti;
        if (on) {
            ui_rect(u, rx, cy, rw, ROW, UK(u, K_KEY));
            ui_rect(u, rx, cy, 3, ROW, UK(u, K_ACCENT));
        }
        char info[32];
        const char *name;
        if (r == 0) {
            name = "+ New tape";
            new_tape_name(s, info, sizeof info);
        } else {
            const lib_tape *t = &s->tapes[r - 1];
            name = t->name;
            if (t->note_count) snprintf(info, sizeof info, "%lld notes", (long long)t->note_count);
            else snprintf(info, sizeof info, "empty");
        }
        float iw = ui_str_w(u, m, info);
        uint32_t fg = on ? UK(u, K_ACCENT) : r == 0 ? UK(u, K_DIM) : UK(u, K_TEXT);
        ui_str_fit(u, b, rx + 12, cy + ROW / 2, rw - 32 - iw, name, fg);
        ui_str(u, m, rx + rw - 10 - iw, cy + ROW / 2, info, UK(u, K_DIM));
        if (!locked) ui_hit(u, rx, cy, rw, ROW, r == 0 ? RH_NEWTAPE : RH_TAPE, r == 0 ? 0 : r - 1);
        cy += ROW;
    }
    cy += 4;

    float px = x + 10, pw = w - 20;
    int dim = 0;                    /* locked: the whole panel fades (rec_draw) */
    ui_label(u, px, cy + 7, "Side", UK(u, K_DIM));
    cy += 14 + 5;
    const char *sides[2] = { "Side A", "Side B" };
    ui_seg(u, px, cy, pw, 24, sides, 2, s->side == 'B', dim, locked ? 0 : RH_SIDE);
    cy += 24 + 5;
    draw_side_note(a, s, px, cy, pw, locked);
    cy += WARN_H;
    ui_label(u, px, cy + 7, "Cassette", UK(u, K_DIM));
    cy += 14 + 5;
    ui_seg(u, px, cy, pw, 24, CASS_LABEL, 3, cass_cell(s), dim, locked ? 0 : RH_CASSETTE);
    cy += 24 + 8;
    ui_label(u, px, cy + 7, "Speed switch on the recorder", UK(u, K_DIM));
    cy += 14 + 5;
    const char *speeds[2] = { "2.4 cm/s", "1.2 cm/s" };
    ui_seg(u, px, cy, pw, 24, speeds, 2, s->speed < 1.8, dim, locked ? 0 : RH_SPEED);
}

static void draw_options(app *a, float x, float y, float w, float h, int locked)
{
    ui *u = &a->ui;
    float top = ui_panel(u, x, y, w, h, "Options", NULL);
    static const char *const title[RO_COUNT] = { "stop at the end", "", "start with the sound" };
    static const char *const note[RO_COUNT] = { DOT "30 s of silence", "", DOT "waits" };
    static const char *const tip[RO_COUNT] = { "Stops by itself after 30 s of silence at the end of the side", "",
                                               "Recording begins when the sound does" };
    int on[RO_COUNT] = { a->set.rec_autostop, 0, a->set.rec_wait };
    float cy = top + 8 + 11;
    for (int o = 0; o < RO_COUNT; o++) {
        if (o == RO_SPEAKERS) continue;             /* its own switch, below */
        ui_clip(u, x + 1, cy - 11, w - 2, 22);
        ui_toggle(u, x + 10, cy, title[o], note[o], on[o], locked, locked ? 0 : RH_OPTION, o);
        ui_unclip(u);
        if (!locked) ui_tip(u, tip[o]);
        cy += 24;
    }
    /* hearing the input can change while recording; the others are set before */
    cy += -11 + 4;
    ui_label(u, x + 10, cy + 7, "Listen", UK(u, K_DIM));
    cy += 14 + 5;
    static const char *const when[3] = { "Off", "Recording", "Always" };
    ui_seg(u, x + 10, cy, w - 20, 24, when, 3, a->set.rec_speakers, 0, RH_LISTEN);
}

static void draw_digitized(app *a, recscreen *s, float x, float y, float w, float h)
{
    ui *u = &a->ui;
    float top = ui_panel(u, x, y, w, h, "Digitized", "length per side");
    cols c;
    float spec[3] = { 0, 56, 56 };
    cols_layout(&c, x + 1, w - 2, spec, 3, 10, 10);
    const char *heads[3] = { "Tape", "Side A", "Side B" };
    table_head(u, x + 1, top, w - 2, &c, heads, 0);
    ui_label(u, c.x[1] + c.w[1] - ui_label_w(u, "Side A"), top + 12, "", UK(u, K_DIM));
    ui_font b = ui_body(u), m = ui_f(T_MONO, 12);
    float cy = top + 24, bottom = y + h - 1;
    ui_clip(u, x + 1, cy, w - 2, bottom - cy);
    for (size_t i = 0; i < s->n_tapes && cy + ROW <= bottom; i++) {   /* whole rows only */
        const lib_tape *t = &s->tapes[i];
        ui_rect(u, x + 1, cy + ROW - 1, w - 2, 1, UK(u, K_ROWLINE));
        ui_str_fit(u, b, c.x[0], cy + ROW / 2, c.w[0], t->name, t->id == s->tape_id ? UK(u, K_ACCENT) : UK(u, K_TEXT));
        for (int sd = 0; sd < 2; sd++) {
            char v[16];
            uint32_t col;
            if (waiting(a, t->id, sd ? 'B' : 'A')) {
                snprintf(v, sizeof v, "review");
                col = UK(u, K_ACCENT);
            } else if (i < 64 && s->side_s[i][sd] > 0) {
                fmt_mmss(v, sizeof v, s->side_s[i][sd]);
                col = UK(u, K_TEXT);
            } else {
                snprintf(v, sizeof v, DASH);
                col = UK(u, K_FAINT);
            }
            ui_str_r(u, m, c.x[1 + sd] + c.w[1 + sd], cy + ROW / 2, v, col);
        }
        cy += ROW;
    }
    ui_unclip(u);
}

static void draw_cassette_panel(app *a, recscreen *s, float x, float y, float w, float h, const rec_status *st)
{
    ui *u = &a->ui;
    const lib_tape *t = chosen_tape(s);
    double total = side_total(s), secs = (double)(s->ended ? s->ended_frames : st->frames) / REC_RATE;
    char title[128], meta[48];
    snprintf(title, sizeof title, "%s" DOT "side %c", t ? t->name : "New tape", s->side);
    snprintf(meta, sizeof meta, "%.1f / %.1f m", secs * s->speed / 100, total * s->speed / 100);
    float top = ui_panel(u, x, y, w, h, title, meta);
    ui_rect(u, x + 1, top, w - 2, y + h - 1 - top, UK(u, K_APP));
    cass_pose p;
    cass_pose_at(secs, total, s->speed, lib_cassette_minutes(cassette(s)), &p);
    float bh = y + h - 1 - top, cw = 196, ch = 138;
    ui_cassette(u, x + (w - cw) / 2, top + (bh - ch) / 2, cw, ch, &p, st->state == REC_RECORDING);
}

/* What the counter's headline says. */
static void headline(app *a, recscreen *s, const rec_status *st, const char **head, int *k, char *sub, size_t cap,
                     int *open_review)
{
    *open_review = 0;
    switch (st->state) {
    case REC_RECORDING:
        *head = "RECORDING";
        *k = K_RED;
        if (!a->set.rec_autostop) snprintf(sub, cap, "auto-stop off");
        else if (st->heard && st->silent >= 5 * REC_RATE)
            snprintf(sub, cap, "silence" DOT "stops in %lld s", (long long)(REC_AUTOSTOP_S - st->silent / REC_RATE));
        else snprintf(sub, cap, "auto-stop after 30 s of silence");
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
        *head = "SIDE WAITING";
        *k = K_ORANGE;
        snprintf(sub, cap, "save or discard it in Review first");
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

static void draw_counter(app *a, recscreen *s, float x, float y, float w, float h, const rec_status *st)
{
    ui *u = &a->ui;
    const ui_theme *t = u->t;
    double total = side_total(s), secs = (double)(s->ended ? s->ended_frames : st->frames) / REC_RATE;
    char meta[96], tot[16], buf[64];
    fmt_mmss(tot, sizeof tot, total);
    /* a narrow counter says it shorter */
    snprintf(meta, sizeof meta, w < 400 ? "%s" DOT "%.1f cm/s" DOT "%s a side" : "%s" DOT "%.1f cm/s" DOT "about %s a side",
             CASS_LABEL[cass_cell(s)], s->speed, tot);
    float top = ui_panel(u, x, y, w, h, "Counter", meta);
    float px = x + 14, pw = w - 28, py = top + 10, bot = y + h - 1 - 12;

    /* headline */
    const char *head;
    int k, open;
    char sub[96];
    headline(a, s, st, &head, &k, sub, sizeof sub, &open);
    ui_font hf = { T_SEMI, 0, 15, 0.06f };
    float hw = ui_str(u, hf, px, py + 15, head, UK(u, k));
    float right = px + pw;
    if (open) {
        float bw = ui_key_w(u, "Open in Review");
        right -= bw;
        ui_key(u, right, py, bw, 30, "Open in Review", KEY_GO, 0, RH_OPEN_REVIEW, 0);
        right -= 12;
    }
    ui_str_fit(u, ui_body(u), px + hw + 12, py + 15, right - px - hw - 12, sub, UK(u, K_DIM));

    /* the counter and what is left */
    float barh = 8, cy1 = bot - barh;
    float lcd_h = 56 + (t->lcd ? 10 : 0), ly = cy1 - 8 - lcd_h;
    uint32_t tc = s->ended ? UK(u, K_LCDEND) : UK(u, K_ACCENT);
    if (t->lcd) tc = ui_lcd(u, px, ly, pw, lcd_h, tc);
    float inx = px + (t->lcd ? 12 : 0), inw = pw - (t->lcd ? 24 : 0), base_y = ly + lcd_h - (t->lcd ? 4 : 0);
    ui_font cf = { T_MONO, 0, 56, -0.02f };
    fmt_mmss(buf, sizeof buf, secs);
    float ca = ui_ascent(u, cf);
    float cw = ui_str(u, cf, inx, base_y - ca * 0.42f, buf, tc);
    ui_font lf = ui_label_font(u), mf = ui_f(T_MONO, 22);
    fmt_mmss(buf, sizeof buf, total - secs > 0 ? total - secs : 0);
    /* a narrow counter keeps the big digits clear: the label shortens */
    const char *left = cw + 14 + ui_str_w(u, lf, "Left on this side") <= inw ? "Left on this side" : "Left";
    ui_str_r(u, lf, inx + inw, base_y - 24 - 2 - 7, left, t->lcd ? tc : UK(u, K_DIM));
    ui_str_r(u, mf, inx + inw, base_y - 12, buf, t->lcd ? tc : UK(u, K_TEXT));

    /* how far along the side */
    double f = total > 0 ? secs / total : 0;
    if (f > 1) f = 1;
    ui_box(u, px, cy1, pw, barh, 2, UK(u, K_WELL), UK(u, K_EDGE));
    if (f > 0) ui_rrect(u, px + 1, cy1 + 1, (float)((pw - 2) * f), barh - 2, 1, UK(u, K_ACCENT));
}

static void draw_track(app *a, recscreen *s, float x, float y, float w, float h, const rec_status *st)
{
    ui *u = &a->ui;
    double total = side_total(s), secs = (double)(s->ended ? s->ended_frames : st->frames) / REC_RATE;
    char meta[96], a1[16], a2[16];
    fmt_mmss(a1, sizeof a1, secs);
    fmt_mmss(a2, sizeof a2, total);
    snprintf(meta, sizeof meta, "Recorded so far: %s of about %s", a1, a2);
    float top = ui_panel(u, x, y, w, h, "Track" DOT "this side so far", meta);
    float bh = y + h - 1 - top;

    /* the track head: tape, input, size */
    float hx = x + 1, hw = 132;
    ui_rect(u, hx, top, hw, bh, UK(u, K_BAR));
    ui_rect(u, hx + hw - 1, top, 1, bh, UK(u, K_EDGE));
    char buf[128];
    char nm[64];
    tape_label(s, nm, sizeof nm);
    float cy = top + 10;
    ui_str_fit(u, ui_f(T_SEMI, (float)u->t->base_px), hx + 10, cy + 8, hw - 20, nm, UK(u, K_TEXT));
    cy += 16 + 4;
    snprintf(buf, sizeof buf, "side %c", s->side);
    ui_str(u, ui_f(T_SANS, 11), hx + 10, cy + 8, buf, UK(u, K_DIM));
    cy += 16 + 6;
    char in[64];
    input_value(a, in, sizeof in);
    snprintf(buf, sizeof buf, "%s" DOT "mono", in);
    ui_str_fit(u, ui_f(T_SANS, 11), hx + 10, cy + 8, hw - 20, buf, UK(u, K_DIM));
    cy += 16 + 6;
    snprintf(buf, sizeof buf, "%.1f MB", file_mb(secs, s->rel[0] ? s->bits : a->set.rec_bits));
    ui_str(u, ui_f(T_MONO, 10), hx + 10, cy + 7, buf, UK(u, K_DIM));
    cy += 14 + 2;
    ui_str_fit(u, ui_f(T_SANS, 10), hx + 10, cy + 7, hw - 20, format_text(s->rel[0] ? s->bits : a->set.rec_bits), UK(u, K_DIM));

    /* the lane with the time ruler */
    float lx = hx + hw, lw = x + w - 1 - lx;
    ui_rect(u, lx, top, lw, bh, UK(u, K_WELL));
    ui_rect(u, lx, top + 18, lw, 1, UK(u, K_EDGE));
    ui_font tf = ui_f(T_MONO, 10);
    /* minutes between labels: the smallest step that leaves room for them */
    static const int steps[] = { 5, 10, 15, 30 };
    int step = 30;
    for (int k = 0; k < 4; k++)
        if (total > 0 && lw * (float)(steps[k] * 60 / total) >= 56) {
            step = steps[k];
            break;
        }
    float lbw = ui_str_w(u, tf, "00:00");
    for (int m = 0; m * 60 <= total + 1; m += step) {
        float fx = lx + (float)(m * 60 / total) * lw;
        char lb[16];
        snprintf(lb, sizeof lb, "%d:00", m);
        int last = m * 60 >= total - 1, end_label = (int)lround(total) % (step * 60) < 2;
        if (m == 0) ui_str(u, tf, fx + 8, top + 9, lb, UK(u, K_DIM));
        else if (last) ui_str_r(u, tf, fx - 8, top + 9, lb, UK(u, K_DIM));
        else if (!end_label || fx + lbw / 2 < lx + lw - 8 - lbw - 8)       /* clear of the end's label */
            ui_str_c(u, tf, fx, top + 9, lb, UK(u, K_DIM));
        ui_rect(u, floorf(fx), top + 14, 1, 4, UK(u, K_LEDOFF));
    }
    float f = total > 0 ? (float)(secs / total) : 0;
    if (f > 1) f = 1;
    float pxp = lx + f * lw;
    ui_hatch(u, pxp, top + 19, lx + lw - pxp, bh - 19);
    if (pxp - lx >= 1) {
        float ry = top + 23, rh = bh - 23 - 4;
        ui_rrect(u, lx, ry, pxp - lx, rh, 2, UK(u, K_ACCENTDIM));
        int cols = s->n_track;
        if (cols > 0) {
            int nb = (int)((pxp - lx) / 2);
            if (nb > cols) nb = cols;
            if (nb > 0) {
                float *v = malloc((size_t)nb * sizeof *v);
                if (v) {
                    float *lin = malloc((size_t)cols * sizeof *lin);
                    if (lin) {
                        for (int i = 0; i < cols; i++) {
                            float d = (s->track[i] - REC_METER_MIN) / -REC_METER_MIN;
                            lin[i] = d < 0.03f ? 0.03f : d > 1 ? 1 : d;
                        }
                        peaks_to(lin, cols, v, nb);
                        /* heights against full scale, not the loudest so far */
                        float bw_ = (pxp - lx - (nb - 1)) / nb;
                        for (int i = 0; i < nb; i++) {
                            float hh = rh * 0.92f * v[i];
                            ui_rect(u, lx + i * (bw_ + 1), ry + (rh - hh) / 2, bw_, hh, UK(u, K_ACCENT));
                        }
                        free(lin);
                    }
                    free(v);
                }
            }
        }
    }
    if (st->state != REC_OFF || s->ended || secs > 0) ui_rect(u, pxp - 1, top, 2, bh, UK(u, K_RED));
}

static void draw_scope(app *a, recscreen *s, float x, float y, float w, float h, const rec_status *st)
{
    ui *u = &a->ui;
    (void)s;
    float top = ui_panel(u, x, y, w, h, "Input scope" DOT "last 60 s", MINUS "48 " ELLIPSIS " 0 dB");
    float bh = y + h - 1 - top - 18, bx = x + 1, bw = w - 2;
    ui_rect(u, bx, top, bw, bh, UK(u, K_WELL));
    for (int k = 1; k < 4; k++) ui_rect(u, floorf(bx + bw * k / 4), top, 1, bh, UK(u, K_GRID));
    ui_rect(u, bx, top + floorf(bh * 0.04f), bw, 1, UK(u, K_LIMIT));
    ui_rect(u, bx, top + bh - floorf(bh * 0.04f) - 1, bw, 1, UK(u, K_LIMIT));
    ui_rect(u, bx, top + floorf(bh / 2), bw, 1, UK(u, K_STRIP));
    int live = st->state != REC_OFF;
    float ix = bx + 6, iw = bw - 12, gap = 1, cw = (iw - (REC_TREND - 1) * gap) / REC_TREND;
    for (int i = 0; i < REC_TREND; i++) {
        float v = live ? (st->trend[i] - REC_METER_MIN) / -REC_METER_MIN : 0;
        if (v < 0.02f) v = 0.02f;
        if (v > 1) v = 1;
        float hh = fmaxf(2, v * bh);
        uint32_t c = v >= 0.96f ? UK(u, K_RED) : (i >= REC_TREND - 6 && st->state == REC_RECORDING) ? UK(u, K_ACCENT)
                   : UK(u, K_SCOPE);
        ui_rect(u, ix + i * (cw + gap), top + (bh - hh) / 2, cw, hh, c);
    }
    ui_str(u, ui_f(T_MONO, 10), bx + 8, top + 12, "limit", UK(u, K_RED));
    float fy = top + bh;
    ui_rect(u, bx, fy, bw, 1, UK(u, K_EDGE));
    ui_font tf = ui_f(T_MONO, 10);
    const char *ticks[5] = { MINUS "60 s", MINUS "45 s", MINUS "30 s", MINUS "15 s", "now" };
    for (int k = 0; k < 5; k++) {
        float fx = bx + 8 + (bw - 16) * k / 4;
        if (k == 0) ui_str(u, tf, fx, fy + 9.5f, ticks[k], UK(u, K_DIM));
        else if (k == 4) ui_str_r(u, tf, fx, fy + 9.5f, ticks[k], UK(u, K_DIM));
        else ui_str_c(u, tf, fx, fy + 9.5f, ticks[k], UK(u, K_DIM));
    }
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

static void draw_level(app *a, recscreen *s, float x, float y, float w, float h, const rec_status *st)
{
    ui *u = &a->ui;
    float top = ui_panel(u, x, y, w, h, "Input level", "target " MINUS "24 " ELLIPSIS " " MINUS "4 dB");
    float px = x + 12, pw = w - 24, cy = top + 8;
    float ddw = pw > 520 ? 250 : 200, mw = pw - ddw - 14, dx = px + pw - ddw;

    /* where the sound comes from: the input, and the side of it (over the
     * meter and the readings, in the same two columns) */
    char in[300];
    input_value(a, in, sizeof in);
    s->r_input[0] = px;
    s->r_input[1] = cy;
    s->r_input[2] = mw;
    s->r_input[3] = 26;
    /* both are set before recording */
    int rec_on = busy(st->state);
    ui_dd(u, px, cy, mw, 26, "Record from", in, rec_on ? 0 : RH_DD_INPUT, 0);
    if (rec_on) ui_rrect_a(u, px + 1, cy + 1, mw - 2, 24, u->t->r_field - 1, UK(u, K_WELL), 0.55f);
    char ch[48];
    channel_value(a, st, ch, sizeof ch);
    /* nothing to choose on a mono input */
    int ch_off = rec_on || st->channels == 1;
    s->r_channel[0] = dx;
    s->r_channel[1] = cy;
    s->r_channel[2] = ddw;
    s->r_channel[3] = 26;
    ui_dd(u, dx, cy, ddw, 26, "Channel", ch, ch_off ? 0 : RH_DD_CHANNEL, 0);
    if (ch_off) {
        ui_rrect_a(u, dx + 1, cy + 1, ddw - 2, 24, u->t->r_field - 1, UK(u, K_WELL), 0.55f);
        ui_hit(u, dx, cy, ddw, 26, RH_NONE_TIP, 0);             /* only to say why */
        ui_tip(u, rec_on ? "Locked while recording" : "This input has one channel: there is nothing to choose");
    } else ui_tip(u, "The side of a stereo input that is recorded; Auto finds the one with the sound");
    cy += 26 + 8;

    /* the verdict */
    int v = verdict_of(a, st);
    static const char *const head[] = { "NO READING", "NO SOUND", "TOO QUIET", "GOOD", "TOO LOUD", "TOO LOUD" };
    static const int col[] = { K_DIM, K_RED, K_ORANGE, K_GREEN, K_RED, K_RED };
    char fix[128], pk[16];
    fmt_db(pk, sizeof pk, recent_peak(st, 20));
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
    case V_GOOD: snprintf(fix, sizeof fix, "peak %s dB", pk); break;
    case V_LOUD: snprintf(fix, sizeof fix, "peak %s dB" DOT "lower the volume on the recorder", pk); break;
    case V_CLIP: snprintf(fix, sizeof fix, "clipping" DOT "lower the volume on the recorder"); break;
    default: snprintf(fix, sizeof fix, "%s", s->ended ? "side ended" : a->has_pending ? "a side is waiting in Review" : "the input is closed"); break;
    }
    ui_font hf = { T_SEMI, 0, 15, 0.06f };
    float hw = ui_str(u, hf, px, cy + 11, head[v], UK(u, col[v]));
    ui_str_fit(u, ui_body(u), px + hw + 12, cy + 11, pw - hw - 12, fix, UK(u, K_TEXT));
    cy += 22 + 6;

    /* the meter with its scale */
    int live = st->state != REC_OFF;
    /* fractions of the 48 dB scale */
    float lv = live ? (st->level_db - REC_METER_MIN) / -REC_METER_MIN : 0;
    float rm = live && st->rms_db > REC_METER_MIN ? (st->rms_db - REC_METER_MIN) / -REC_METER_MIN : 0;
    float hd = live ? (st->hold_db - REC_METER_MIN) / -REC_METER_MIN : -1;
    ui_meter_h(u, px, cy, mw, 24, lv, rm, hd);
    ui_font tf = ui_f(T_MONO, 10);
    const char *sc[5] = { MINUS "48", MINUS "36", MINUS "24", MINUS "12", "0 dB" };
    for (int k = 0; k < 5; k++) {
        float fx = px + mw * k / 4;
        if (k == 0) ui_str(u, tf, fx, cy + 24 + 3 + 7, sc[k], UK(u, K_DIM));
        else if (k == 4) ui_str_r(u, tf, fx, cy + 24 + 3 + 7, sc[k], UK(u, K_DIM));
        else ui_str_c(u, tf, fx, cy + 24 + 3 + 7, sc[k], UK(u, K_DIM));
    }

    /* peak, average, clips: as tall as the meter with its scale, and level with them */
    float cx = dx, cw3 = (ddw - 12) / 2.7f;
    cy -= 6;
    const char *lb[3] = { "Peak", "Average", "Clip" };
    char val[3][16];
    fmt_db(val[0], sizeof val[0], live ? st->peak_db : -200);
    fmt_db(val[1], sizeof val[1], live ? st->avg_db : -200);
    snprintf(val[2], sizeof val[2], "%d", live ? st->clips : 0);
    for (int k = 0; k < 3; k++) {
        float cwk = k == 2 ? cw3 * 0.7f : cw3;
        ui_box(u, cx, cy, cwk, 48, u->t->r_field, UK(u, K_WELL), UK(u, K_EDGE));
        ui_label(u, cx + 10, cy + 6 + 7, lb[k], UK(u, K_DIM));
        uint32_t c = k == 2 && live && st->clips > 0 ? UK(u, K_RED) : UK(u, K_TEXT);
        ui_str_fit(u, ui_f(T_MONO, 16), cx + 10, cy + 6 + 14 + 10, cwk - 14, val[k], c);
        cx += cwk + 6;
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

    const char *state;
    char buf[96];
    if (!on) state = "off";
    else if (ls.state == LIVE_NO_MODEL) state = "needs the Quick model (Quality)";
    else if (ls.state == LIVE_FAILED) state = "the quick model would not load";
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
    ui_str_fit(u, b, px, cy + 8, pw, state, UK(u, K_DIM));
}

/* ---- the steps ---- */

/* What one step shows: its number, whether it is done, the plain words, a
 * progress bar and a button if it has one, and one line (orange or red) for
 * what went wrong in it. */
typedef struct {
    int done, cur;
    char title[40], detail[140], note[120];
    int note_k;                         /* K_* of the note */
    float frac;                         /* progress bar, -1 none */
    const char *btn;                    /* a button after the title (inline) or under the words */
    int btn_id, btn_kind, btn_inline;
} step_view;

enum { N_STEPS = 4 };

static void say(char *out, size_t cap, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(out, cap, fmt, ap);
    va_end(ap);
}

/* The four steps of copying a side, as they stand now. */
static void build_steps(app *a, recscreen *s, const rec_status *st, step_view sv[N_STEPS])
{
    memset(sv, 0, N_STEPS * sizeof *sv);
    int on = busy(st->state);
    double total = side_total(s), secs = (double)(s->ended ? s->ended_frames : st->frames) / REC_RATE;
    for (int i = 0; i < N_STEPS; i++) sv[i].frac = -1;

    /* 1: the level */
    step_view *v = &sv[0];
    say(v->title, sizeof v->title, "Check the level");
    say(v->detail, sizeof v->detail, "Play a loud part of the tape until the level says GOOD.");
    v->done = s->level_ok || on || s->ended;
    int lv = verdict_of(a, st);
    v->note_k = K_ORANGE;
    if (!a->n_inputs) {
        v->note_k = K_RED;
        say(v->note, sizeof v->note, "No sound input: plug in the cable.");
    } else if (st->state == REC_MONITORING && st->stalled && !a->virtual_input) {
        v->note_k = K_RED;
        say(v->note, sizeof v->note, "Nothing is arriving on the input.");
    } else if (on || st->state == REC_MONITORING) {
        if (lv == V_QUIET) say(v->note, sizeof v->note, "Too quiet: raise the volume on the recorder.");
        else if (lv == V_LOUD) say(v->note, sizeof v->note, "Too loud: lower the volume on the recorder.");
        else if (lv == V_CLIP) {
            v->note_k = K_RED;
            say(v->note, sizeof v->note, "Clipping: lower the volume on the recorder.");
        }
    }
    if (!v->note[0] && s->clip_at >= 0) {
        char t[16];
        fmt_mmss(t, sizeof t, (double)s->clip_at / REC_RATE);
        v->note_k = K_RED;
        say(v->note, sizeof v->note, "It clipped at %s: lower the volume before the next copy.", t);
    }

    /* 2: rewind */
    v = &sv[1];
    say(v->title, sizeof v->title, "Rewind the tape");
    say(v->detail, sizeof v->detail, "Press REVIEW on the recorder.");
    v->done = on || s->ended;
    if (dock_here(s)) {
        long long left = s->ct.state == CT_REWIND ? s->ct_rewind_end - (long long)SDL_GetTicks() : 0;
        if (left < 0) left = 0;
        if (s->ct.state == CT_REWIND) {
            char t[16];
            fmt_mmss(t, sizeof t, (double)left / 1000);
            say(v->detail, sizeof v->detail, "The dock holds REVIEW: %s left.", t);
            v->frac = s->ct.rewind_ms > 0 ? 1.0f - (float)left / (float)s->ct.rewind_ms : 0;
        } else {
            char t[16];
            fmt_mmss(t, sizeof t, rewind_s(a, s));
            say(v->detail, sizeof v->detail, "The dock holds REVIEW for %s (Rewind).", t);
        }
        if (s->ct.state != CT_IDLE && s->ct.state != CT_REWIND && s->ct.state != CT_CANCELLED && s->ct.state != CT_FAILED)
            v->done = 1;
    }

    /* 3: start */
    v = &sv[2];
    say(v->title, sizeof v->title, "Start the copy");
    v->done = s->sound_seen;
    if (st->state == REC_ARMED) say(v->detail, sizeof v->detail, "Waiting for the sound: press PLAY on the recorder.");
    else if (st->state == REC_PAUSED) say(v->detail, sizeof v->detail, "Paused: the input is not being copied.");
    else if (on && !v->done) say(v->detail, sizeof v->detail, "Copying: now press PLAY on the recorder.");
    else if (v->done) say(v->detail, sizeof v->detail, "Copying the sound.");
    else say(v->detail, sizeof v->detail, "Press Start, then press PLAY on the recorder.");
    if (dock_here(s)) {
        if (s->ct.state == CT_SETTLE || s->ct.state == CT_STARTING)
            say(v->detail, sizeof v->detail, "Starting the recording, then the dock presses PLAY.");
        else if (on && !v->done) say(v->detail, sizeof v->detail, "Recording: the dock presses PLAY.");
        else if (!on && !v->done && !s->ended) say(v->detail, sizeof v->detail, "Copy whole tape starts the recording and presses PLAY.");
    }
    if (!on && !s->ended && !a->has_pending && !dock_here(s)) {
        v->btn = "Start";
        v->btn_id = RH_START;
        v->btn_kind = a->n_inputs ? KEY_REC : KEY_PLAIN;
        v->btn_inline = 1;
    }
    v->note_k = K_RED;
    if (on && st->stalled && !a->virtual_input) {
        say(v->note, sizeof v->note, "No sound is arriving: check the cable and the input.");
    } else if (on && st->frames > 10 * (int64_t)REC_RATE && recent_peak(st, 20) <= -199) {
        /* exact digital zero for 10 s: no tape hiss at all, so the system hands over silence;
         * on a Mac or Windows a blocked microphone does */
#if defined(__APPLE__)
        say(v->note, sizeof v->note, "Pure silence: allow Tapes in System Settings, Privacy & Security, Microphone.");
#elif defined(_WIN32)
        say(v->note, sizeof v->note, "Pure silence: allow apps in Settings, Privacy & security, Microphone.");
#else
        say(v->note, sizeof v->note, "Pure silence: is the input muted in the sound settings?");
#endif
    } else if (s->dropped > 0 || (on && st->dropped > 0)) {
        int64_t d = s->dropped > st->dropped ? s->dropped : st->dropped;
        say(v->note, sizeof v->note, "%.1f s lost: the disk was slow.", (double)d / REC_RATE);
    } else if (a->has_pending && !s->ended && !on) {
        v->note_k = K_ORANGE;
        say(v->note, sizeof v->note, "A side is waiting in Review: save or discard it first.");
    }

    /* 4: the end */
    v = &sv[3];
    say(v->title, sizeof v->title, "It stops by itself");
    v->done = s->ended;
    char c1[16], c2[16];
    fmt_mmss(c1, sizeof c1, secs);
    fmt_mmss(c2, sizeof c2, total);
    if (s->ended) {
        say(v->detail, sizeof v->detail, "Stopped after 30 s of silence: %s copied.", c1);
        v->frac = total > 0 ? (float)(secs / total) : 0;
        v->btn = a->has_pending ? "Open in Review" : NULL;
        v->btn_id = RH_OPEN_REVIEW;
        v->btn_kind = KEY_GO;
    } else if (on) {
        say(v->detail, sizeof v->detail, a->set.rec_autostop ? "%s of %s copied. It ends after 30 s of silence."
                                                              : "%s of %s copied. Auto-stop is off: stop it yourself.",
            c1, c2);
        v->frac = total > 0 ? (float)(secs / total) : 0;
    } else {
        say(v->detail, sizeof v->detail, a->set.rec_autostop ? "After 30 s of silence at the end of the side."
                                                              : "Auto-stop is off: stop it yourself at the end.");
        if (a->has_pending) v->frac = -1;
    }
    if (v->frac > 1) v->frac = 1;
    if (s->end_note.text[0]) {
        v->note_k = s->end_note.k;
        say(v->note, sizeof v->note, "%s", s->end_note.text);
    }
    if (dock_here(s) && (s->ct.state == CT_FAILED || s->ct.state == CT_CANCELLED) && s->ct.why[0] && !v->note[0]) {
        v->note_k = s->ct.state == CT_FAILED ? K_RED : K_ORANGE;
        if (s->ct.state == CT_FAILED) say(v->note, sizeof v->note, "Copy stopped: %s.", s->ct.why);
        else say(v->note, sizeof v->note, "Copy cancelled.");
    }

    int cur = 1;
    for (int i = 0; i < N_STEPS; i++) {
        sv[i].cur = !sv[i].done && cur;
        if (!sv[i].done) cur = 0;
    }
}

#define STEP_PAD 8
#define STEP_LINE 15

/* Lays out one step at x, y of width w and draws it (draw 0: only measures);
 * returns its height. */
static float step_row(app *a, const step_view *sv, int n, float x, float y, float w, int draw)
{
    ui *u = &a->ui;
    const float tx = x + 30, tw = w - 30;
    ui_font tf = ui_f(T_SEMI, (float)u->t->base_px), df = ui_f(T_SANS, 11);
    float cy = y;
    /* title and the button after it */
    float bw = sv->btn && sv->btn_inline ? ui_key_w(u, sv->btn) : 0;
    if (draw) {
        float mx = x + 10, my = y + 11;
        if (sv->done) {
            ui_circle(u, mx, my, 9, UK(u, K_GREEN));
            ui_line(u, mx - 4, my, mx - 1, my + 3, 2, 0xFFFFFF);
            ui_line(u, mx - 1, my + 3, mx + 4, my - 3, 2, 0xFFFFFF);
        } else {
            ui_circle(u, mx, my, 9, UK(u, K_WELL));
            ui_ring(u, mx, my, 9, sv->cur ? 2 : 1, sv->cur ? UK(u, K_ACCENT) : UK(u, K_EDGE));
            char num[4];
            snprintf(num, sizeof num, "%d", n);
            ui_str_c(u, ui_f(T_SEMI, 11), mx, my, num, sv->cur ? UK(u, K_ACCENT) : UK(u, K_DIM));
        }
        ui_str_fit(u, tf, tx, y + 11, tw - (bw ? bw + 8 : 0), sv->title, sv->done || sv->cur ? UK(u, K_TEXT) : UK(u, K_DIM));
        if (bw) ui_key(u, x + w - bw, y + 1, bw, 22, sv->btn, sv->btn_kind, 0, sv->btn_id, 0);
    }
    cy += 24;
    ui_span sp[6];
    int nl = ui_wrap(u, df, sv->detail, tw, sp, 6);
    if (nl > 3) nl = 3;
    for (int l = 0; l < nl && draw; l++)
        ui_strn(u, df, tx, cy + 7 + l * STEP_LINE, sv->detail + sp[l].start, sp[l].len, UK(u, K_DIM));
    cy += nl * STEP_LINE;
    if (sv->frac >= 0) {
        if (draw) {
            ui_box(u, tx, cy + 2, tw, 6, 2, UK(u, K_WELL), UK(u, K_EDGE));
            if (sv->frac > 0) ui_rrect(u, tx + 1, cy + 3, (tw - 2) * sv->frac, 4, 1, UK(u, K_ACCENT));
        }
        cy += 10;
    }
    if (sv->btn && !sv->btn_inline) {
        if (draw) ui_key(u, tx, cy + 3, 0, 24, sv->btn, sv->btn_kind, 0, sv->btn_id, 0);
        cy += 30;
    }
    if (sv->note[0]) {
        nl = ui_wrap(u, df, sv->note, tw, sp, 6);
        if (nl > 3) nl = 3;
        for (int l = 0; l < nl && draw; l++)
            ui_strn(u, df, tx, cy + 7 + l * STEP_LINE, sv->note + sp[l].start, sp[l].len, UK(u, sv->note_k));
        cy += 2 + nl * STEP_LINE;
    }
    return cy - y + STEP_PAD;
}

/* The height the Steps panel needs. */
static float steps_height(app *a, const step_view sv[N_STEPS], float w)
{
    float h = UI_STRIP + 1 + 6;
    for (int i = 0; i < N_STEPS; i++) h += step_row(a, &sv[i], i + 1, 0, 0, w - 20, 0);
    return h + 2;
}

static void draw_steps(app *a, const step_view sv[N_STEPS], float x, float y, float w, float h)
{
    ui *u = &a->ui;
    float top = ui_panel(u, x, y, w, h, "Steps", "copy a side");
    float cy = top + 8;
    ui_clip(u, x + 1, top, w - 2, y + h - 1 - top);
    for (int i = 0; i < N_STEPS; i++) cy += step_row(a, &sv[i], i + 1, x + 10, cy, w - 20, 1);
    ui_unclip(u);
}

/* ---- the dock: actions ---- */

static long long ms_now(void) { return (long long)SDL_GetTicks(); }

static void dock_hold_off(recscreen *s)
{
    s->review_held = 0;
    s->rev_until = 0;
}

/* Does what the copy machine asks of the dock and of Tapes. */
static void dock_drain(app *a, recscreen *s)
{
    for (;;) {
        ct_action x = ct_next(&s->ct);
        if (x == CTA_NONE) break;
        switch (x) {
        case CTA_REVIEW_ON: if (a->dock) dock_send(a->dock, DOCK_CMD_REVIEW_ON, 0); break;
        case CTA_REVIEW_OFF: if (a->dock) dock_send(a->dock, DOCK_CMD_REVIEW_OFF, 0); break;
        case CTA_STOP: if (a->dock) dock_send(a->dock, DOCK_CMD_STOP, 0); break;
        case CTA_PLAY: if (a->dock) dock_send(a->dock, DOCK_CMD_PLAY, 0); break;
        case CTA_START_RECORDING: {
            int rc = record_start(a);
            ct_recording_started(&s->ct, ms_now(), rc == 0, "Tapes could not start the recording");
            break;
        }
        case CTA_STOP_RECORDING:
            if (busy(rstate(a))) stop_and_review(a, s);
            break;
        default: break;
        }
    }
}

/* Why a copy cannot start now, or NULL. */
static const char *copy_blocked(app *a, recscreen *s)
{
    int on[3];
    chk_state(s, on);
    if (!dock_here(s)) return "no dock is connected";
    if (ct_running(&s->ct)) return "a copy is running";
    if (busy(rstate(a))) return "a recording is running";
    if (a->has_pending) return "a side is waiting in Review: save or discard it first";
    if (s->importing) return "a file is being imported";
    if (!a->n_inputs) return "no sound input: plug in the cable";
    if (!a->set.rec_autostop) return "turn on \"stop at the end\" in Options: the copy ends by itself";
    if (!on[0] || !on[1] || !on[2]) return "check the three things on the recorder first";
    return NULL;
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
    steps_reset(s);
    s->ended = 0;
    s->ct_seen = 0;
    long long now = ms_now();
    int secs = rewind_s(a, s);
    s->ct_rewind_end = now + secs * 1000LL;
    ct_start(&s->ct, now, secs * 1000LL);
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

/* The REVIEW key goes up (or the window lost the mouse): let go, or leave a quick click running. */
static void review_release(app *a, recscreen *s)
{
    if (!s->review_held) return;
    s->review_held = 0;
    if (!a->dock) return;
    if (SDL_GetTicks() - s->review_down < 300 && !ct_running(&s->ct)) {
        s->rev_until = SDL_GetTicks() + (Uint64)rewind_s(a, s) * 1000;      /* a click: the whole rewind */
        s->rev_refresh = SDL_GetTicks();
        app_wake_in(a, 100);
    } else {
        dock_send(a->dock, DOCK_CMD_REVIEW_OFF, 0);
    }
}

static void review_press(app *a, recscreen *s)
{
    if (!a->dock || ct_running(&s->ct) || !dock_here(s)) return;
    s->review_held = 1;
    s->rev_until = 0;
    s->review_down = SDL_GetTicks();
    dock_rec_disarm(&s->recg);
    dock_send(a->dock, DOCK_CMD_REVIEW_ON, 0);
    app_wake_in(a, 100);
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
    if (c == DOCK_CMD_PLAY) dock_hold_off(s);
    dock_send(a->dock, c, 0);
}

static void dock_rec_click(app *a, recscreen *s)
{
    if (!a->dock || !dock_here(s) || ct_running(&s->ct)) return;
    if (dock_rec_press(&s->recg, ms_now())) {
        dock_hold_off(s);
        dock_send(a->dock, DOCK_CMD_REC, 0);
        app_notice(a, K_RED, 8000, "REC sent: the recorder records over the tape");
    } else {
        app_wake_in(a, DOCK_REC_CONFIRM_MS + 50);
    }
}

static void rewind_nudge(app *a, recscreen *s, int delta)
{
    int v = rewind_s(a, s) + delta;
    a->set.dock_rewind_s = v < 10 ? 10 : v > 600 ? 600 : v;
    app_save_settings(a);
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
        if (ct_running(&s->ct)) {
            ct_dock_lost(&s->ct, now, "the dock was lost; the recorder was stopped by the dock");
            app_notice(a, K_RED, 15000, "the dock was lost: the copy stopped, what was copied is kept for Review");
        } else {
            app_notice(a, K_ORANGE, 6000, "the dock was unplugged");
        }
    }
    s->dock_up = s->dst.connected;
    if (ct_running(&s->ct)) {
        ct_tick(&s->ct, now);
        app_wake_in(a, 100);
    }
    if (s->rev_until) {
        if (SDL_GetTicks() >= s->rev_until) {
            s->rev_until = 0;
            dock_send(a->dock, DOCK_CMD_REVIEW_OFF, 0);
        } else {
            if (SDL_GetTicks() - s->rev_refresh >= CT_REFRESH_MS) {          /* the dock lets go after its maximum */
                s->rev_refresh = SDL_GetTicks();
                dock_send(a->dock, DOCK_CMD_REVIEW_ON, 0);
            }
            app_wake_in(a, 250);
        }
    }
    if (s->review_held) {
        /* a mouse-up that never came must not leave REVIEW held: the longest rewind is the limit */
        if (SDL_GetTicks() - s->review_down > (Uint64)rewind_s(a, s) * 1000) review_release(a, s);
        else app_wake_in(a, 250);
    }
    dock_drain(a, s);
    if (dock_rec_armed(&s->recg, now)) app_wake_in(a, 250);
    /* the end of a copy, told once */
    if ((s->ct.state == CT_DONE || s->ct.state == CT_FAILED) && !s->ct_seen) {
        s->ct_seen = 1;
        if (s->ct.state == CT_FAILED) {
            end_note(s, K_RED, "%s", s->ct.why);
            app_notice(a, K_RED, 20000, "Copy whole tape stopped: %s", s->ct.why);
        } else {
            app_notice(a, K_GREEN, 10000, "Copy whole tape: the side is done and waits in Review");
        }
    }
}

int record_dock_action(app *a, const char *name)
{
    recscreen *s = self(a);
    if (!s || !name) return -1;
    if (!strcmp(name, "scan")) {
        if (a->dock) dock_rescan(a->dock);
        return a->dock ? 0 : -1;
    }
    if (!dock_here(s)) return -1;
    if (!strcmp(name, "review")) {
        review_press(a, s);
        s->review_down -= 400;                          /* a held press, not a click */
        review_release(a, s);
    } else if (!strcmp(name, "review-click")) {
        review_press(a, s);
        review_release(a, s);
    } else if (!strcmp(name, "play")) dock_manual(a, s, DOCK_CMD_PLAY);
    else if (!strcmp(name, "stop")) dock_manual(a, s, DOCK_CMD_STOP);
    else if (!strcmp(name, "rec")) dock_rec_click(a, s);
    else if (!strcmp(name, "copy")) return record_dock_copy(a);
    else if (!strcmp(name, "cancel")) copy_cancel(a, s);
    else if (!strncmp(name, "check", 5) && name[5] >= '0' && name[5] <= '2' && !name[6]) chk_toggle(a, s, name[5] - '0');
    else return -1;
    return 0;
}

unsigned record_dock_checks(app *a)
{
    recscreen *s = self(a);
    int on[3] = { 0, 0, 0 };
    if (s) chk_state(s, on);
    return (unsigned)(on[0] | on[1] << 1 | on[2] << 2);
}

ct_state record_dock_copy_state(app *a)
{
    recscreen *s = self(a);
    return s ? s->ct.state : CT_IDLE;
}

int record_dock_shown(app *a)
{
    recscreen *s = self(a);
    return s && s->dock_drawn;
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
    int on[3];
    chk_state(s, on);
    int want_all = strcmp(name, "idle") != 0;
    for (int i = 0; i < 3; i++) {
        chk_state(s, on);
        if (!on[i] && (i < 2 || want_all)) chk_toggle(a, s, i);
    }
    if (!strcmp(name, "copy")) {
        a->set.dock_rewind_s = 1;                       /* a screenshot does not wait for a rewind */
        if (record_dock_copy(a) != 0) return 0;
        for (Uint64 end = SDL_GetTicks() + 8000; SDL_GetTicks() < end && s->ct.state != CT_COPYING;) app_step(a, 20);
        a->set.dock_rewind_s = 0;
        if (s->ct.state != CT_COPYING) return 0;
        record_feed_demo(a, 95);
        return 1;
    }
    if (!strcmp(name, "rec")) record_dock_action(a, "rec");
    return 0;
}

/* ---- the dock: drawing ---- */

/* The three steps of a copy, small, inside the dock panel. */
static void draw_dock_steps(app *a, const step_view sv[N_STEPS], float x, float y, float w, float bottom)
{
    ui *u = &a->ui;
    ui_font tf = ui_f(T_SEMI, 12), df = ui_f(T_SANS, 11);
    float cy = y;
    ui_clip(u, x, y, w, bottom - y);
    for (int i = 0; i < N_STEPS; i++) {
        const step_view *v = &sv[i];
        float mx = x + 8, my = cy + 9;
        if (v->done) {
            ui_circle(u, mx, my, 7.5f, UK(u, K_GREEN));
            ui_line(u, mx - 3.5f, my, mx - 1, my + 2.5f, 1.6f, 0xFFFFFF);
            ui_line(u, mx - 1, my + 2.5f, mx + 3.5f, my - 2.5f, 1.6f, 0xFFFFFF);
        } else {
            ui_circle(u, mx, my, 7.5f, UK(u, K_WELL));
            ui_ring(u, mx, my, 7.5f, v->cur ? 2 : 1, v->cur ? UK(u, K_ACCENT) : UK(u, K_EDGE));
            char num[4];
            snprintf(num, sizeof num, "%d", i + 1);
            ui_str_c(u, ui_f(T_SEMI, 10), mx, my, num, v->cur ? UK(u, K_ACCENT) : UK(u, K_DIM));
        }
        ui_str_fit(u, tf, x + 24, my, w - 24, v->title, v->done || v->cur ? UK(u, K_TEXT) : UK(u, K_DIM));
        cy += 20;
        float tx = x + 24, tw = w - 24;
        ui_span sp[4];
        if (v->cur || (v->done && i == N_STEPS - 1)) {
            int nl = ui_wrap(u, df, v->detail, tw, sp, 4);
            if (nl > 2) nl = 2;
            for (int l = 0; l < nl; l++) ui_strn(u, df, tx, cy + 6 + l * 14, v->detail + sp[l].start, sp[l].len, UK(u, K_DIM));
            cy += nl * 14 + 1;
            if (v->frac >= 0) {
                ui_box(u, tx, cy + 1, tw, 5, 2, UK(u, K_WELL), UK(u, K_EDGE));
                if (v->frac > 0) ui_rrect(u, tx + 1, cy + 2, (tw - 2) * v->frac, 3, 1, UK(u, K_ACCENT));
                cy += 8;
            }
        }
        if (v->note[0]) {
            int nl = ui_wrap(u, df, v->note, tw, sp, 4);
            if (nl > 2) nl = 2;
            for (int l = 0; l < nl; l++) ui_strn(u, df, tx, cy + 6 + l * 14, v->note + sp[l].start, sp[l].len, UK(u, v->note_k));
            cy += nl * 14 + 1;
        }
        cy += 3;
    }
    ui_unclip(u);
}

static void draw_dock(app *a, recscreen *s, const rec_status *st, float x, float y, float w, float h)
{
    ui *u = &a->ui;
    const dock_status *d = &s->dst;
    char meta[64];
    snprintf(meta, sizeof meta, "firmware %s", d->version[0] ? d->version : "?");
    float top = ui_panel(u, x, y, w, h, "Dock", meta);
    ui_font b = ui_body(u);
    float px = x + 10, pw = w - 20, cy = top + 8;
    int running = ct_running(&s->ct);
    ui_clip(u, x + 1, top, w - 2, y + h - 1 - top);

    /* status: connected, and the port (or what went wrong) */
    ui_led(u, px + 4, cy + 9, 1, UK(u, K_GREEN), 1);
    ui_str(u, ui_f(T_SEMI, 13), px + 17, cy + 9, "Connected", UK(u, K_TEXT));
    cy += 18;
    if (d->error[0]) {
        ui_str_fit(u, ui_f(T_SANS, 11), px, cy + 7, pw, d->error, UK(u, K_RED));
    } else {
        char pt[SERIAL_PATH];
        fmt_middle(pt, sizeof pt, d->port, 38);
        ui_str_fit(u, ui_f(T_MONO, 10), px, cy + 7, pw, pt, UK(u, K_DIM));
        ui_hit(u, px, cy, pw, 14, RH_NONE_TIP, 0);
        ui_tip(u, d->port);
    }
    cy += 14 + 6;

    /* what the remote cannot set: ticked per tape */
    char lbl[96];
    const lib_tape *t = chosen_tape(s);
    snprintf(lbl, sizeof lbl, "On the recorder" DOT "%s", t ? t->name : "new tape");
    ui_str_fit(u, ui_label_font(u), px, cy + 7, pw, lbl, UK(u, K_DIM));
    cy += 14 + 5;
    int on[3];
    chk_state(s, on);
    char sw[48];
    snprintf(sw, sizeof sw, "Speed switch at %.1f cm/s", s->speed);
    const char *name[3] = { "Switch on REMOTE", sw, "Auto reverse off" };
    static const char *const tip[3] = {
        "The recorder's MAN / HOLD" DOT "REMOTE switch must be on REMOTE for the dock's keys to work. The dock cannot move it.",
        "The speed switch is on the recorder; the dock cannot set it. This follows the Speed setting on the left.",
        "Auto reverse would turn the tape over at the end of the side; switch it off on the recorder."
    };
    for (int i = 0; i < 3; i++) {
        ui_toggle(u, px, cy + 11, name[i], NULL, on[i], 0, RH_DOCK_CHECK, i);
        ui_tip(u, tip[i]);
        cy += 22;
    }
    cy += 6;

    /* the dock's keys; REC is red and asks twice */
    int armed = dock_rec_armed(&s->recg, ms_now());
    float gap = 4, kw = (pw - 3 * gap) / 4, kx = px;
    ui_key(u, kx, cy, kw, 26, "REVIEW", KEY_PLAIN, running, running ? 0 : RH_DOCK_REVIEW, 0);
    if (!running) ui_tip(u, "Rewind. Hold it down to rewind while you hold; a quick click rewinds for the whole Rewind time (STOP ends it)");
    kx += kw + gap;
    ui_key(u, kx, cy, kw, 26, "PLAY", KEY_PLAIN, running, running ? 0 : RH_DOCK_PLAY, 0);
    kx += kw + gap;
    ui_key(u, kx, cy, kw, 26, "STOP", KEY_PLAIN, 0, RH_DOCK_STOP, 0);
    if (running) ui_tip(u, "Stops the recorder and ends the copy");
    kx += kw + gap;
    ui_key(u, kx, cy, kw, 26, armed ? "SURE?" : "REC", KEY_REC, running, running ? 0 : RH_DOCK_REC, 0);
    if (!running) ui_tip(u, "REC records over what is on the tape. It asks every time");
    cy += 26 + 5;

    /* what the dock sent: not what the tape does (the recorder gives no feedback) */
    char pr[64];
    if (!d->pressed_known) snprintf(pr, sizeof pr, "The dock pressed: " DASH);
    else if (d->review) snprintf(pr, sizeof pr, "The dock pressed: REVIEW (held)");
    else snprintf(pr, sizeof pr, "The dock pressed: %s", dock_pos_name(d->pressed));
    uint32_t pc = d->pressed_known && d->pressed == DOCK_POS_REC ? UK(u, K_RED) : UK(u, K_TEXT);
    if (!armed) {
        ui_str_fit(u, b, px, cy + 8, pw, pr, pc);
        ui_hit(u, px, cy, pw, 16, RH_NONE_TIP, 0);
        ui_tip(u, "What the dock last sent to the recorder, not what the tape is doing: the recorder gives no feedback");
    } else {
        ui_span sp[3];
        const char *msg = "REC records over the tape. Press again to confirm";
        int nl = ui_wrap(u, ui_f(T_SEMI, 11), msg, pw, sp, 3);
        if (nl > 2) nl = 2;
        for (int l = 0; l < nl; l++) ui_strn(u, ui_f(T_SEMI, 11), px, cy + 6 + l * 14, msg + sp[l].start, sp[l].len, UK(u, K_RED));
    }
    cy += 32;

    /* how long REVIEW is held for a copy and for a quick click */
    char rw[16];
    fmt_mmss(rw, sizeof rw, rewind_s(a, s));
    ui_label(u, px, cy + 11, "Rewind", UK(u, K_DIM));
    float bx = px + pw, aw = 40;
    bx -= aw;
    ui_key(u, bx, cy, aw, 22, "Auto", a->set.dock_rewind_s == 0 ? KEY_ON : KEY_PLAIN, 0, RH_DOCK_REW_AUTO, 0);
    ui_tip(u, "Worked out from the cassette: its tape over the recorder's rewind speed, with some to spare");
    bx -= 4 + 24;
    ui_key(u, bx, cy, 24, 22, "+", KEY_PLAIN, 0, RH_DOCK_REW_INC, 0);
    ui_tip(u, "10 s longer");
    bx -= 4 + 46;
    ui_str_c(u, ui_f(T_MONO, 13), bx + 23, cy + 11, rw, UK(u, K_TEXT));
    ui_hit(u, bx, cy, 46, 22, RH_NONE_TIP, 0);
    ui_tip(u, "How long REVIEW is held before a copy starts. Longer than needed does no harm: the tape just stops at its start");
    bx -= 4 + 24;
    ui_key(u, bx, cy, 24, 22, MINUS, KEY_PLAIN, 0, RH_DOCK_REW_DEC, 0);
    ui_tip(u, "10 s shorter");
    cy += 22 + 6;

    /* Copy whole tape */
    if (running) {
        ui_key(u, px, cy, pw, 28, "Cancel", KEY_PLAIN, 0, RH_DOCK_COPY, 0);
        ui_tip(u, "Stops the recorder and ends the copy; what was copied is kept for Review");
    } else {
        ui_key(u, px, cy, pw, 28, "Copy whole tape", KEY_GO, copy_blocked(a, s) != NULL, RH_DOCK_COPY, 0);
        ui_tip(u, "Rewinds, starts the recording, presses PLAY and waits for the end of the side. It never presses REC");
    }
    cy += 28 + 8;

    /* the steps */
    ui_rect(u, x + 1, cy - 4, w - 2, 1, UK(u, K_EDGE));
    step_view sv[N_STEPS];
    build_steps(a, s, st, sv);
    draw_dock_steps(a, sv, px, cy + 2, pw, y + h - 1);
    ui_unclip(u);
}

/* No dock: a line saying so and where it was looked for. */
static void draw_dock_missing(app *a, recscreen *s, float x, float y, float w, float h)
{
    ui *u = &a->ui;
    const dock_status *d = &s->dst;
    ui_box(u, x, y, w, h, a->ui.t->r_panel, UK(u, K_PANEL), UK(u, K_EDGE));
    char buf[300];
    snprintf(buf, sizeof buf, "looked in %s", d->searched[0] ? d->searched : "no port");
    ui_hit(u, x, y, w, h, RH_NONE_TIP, 0);
    ui_tip(u, buf);
    ui_led(u, x + 14, y + 14, 0, UK(u, K_GREEN), 1);
    ui_str(u, ui_f(T_SEMI, 12), x + 26, y + 14, "Dock: not connected", UK(u, K_DIM));
    float kw = ui_key_w(u, "Search");
    if (a->dock) {
        ui_key(u, x + w - 8 - kw, y + 4, kw, 20, "Search", KEY_PLAIN, 0, RH_DOCK_SCAN, 0);
        ui_tip(u, "Look for the dock again now (it is searched for every few seconds anyway)");
    }
    ui_span sp[3];
    ui_font sf = ui_f(T_SANS, 10);
    int nl = ui_wrap(u, sf, buf, w - 36, sp, 3);
    if (nl > 2) nl = 2;
    for (int l = 0; l < nl; l++) ui_strn(u, sf, x + 26, y + 33 + l * 12, buf + sp[l].start, sp[l].len, UK(u, K_FAINT));
}

static void rec_draw(app *a, void *st_, float x, float y, float w, float h)
{
    recscreen *s = st_;
    rec_status st;
    recorder_status(a->rec, &st);
    int locked = busy(st.state);

    /* left */
    float lx = x, lw = SIDE_W;
    float tape_h = UI_STRIP + 1 + 4 + ROW * ((float)(s->n_tapes < 6 ? s->n_tapes : 6) + 1) + tape_rest() + 4;
    float opt_h = UI_STRIP + 1 + 8 + 2 * 24 + 4 + 14 + 5 + 24 + 10;
    if (tape_h > h - opt_h - 8 - 120) tape_h = h - opt_h - 8 - 120;
    draw_tape_panel(a, s, lx, y, lw, tape_h, locked);
    if (locked) ui_rrect_a(&a->ui, lx, y, lw, tape_h, a->ui.t->r_panel, UK(&a->ui, K_APP), 0.45f);
    draw_options(a, lx, y + tape_h + 8, lw, opt_h, locked);
    float dy = y + tape_h + 8 + opt_h + 8;
    draw_digitized(a, s, lx, dy, lw, y + h - dy);

    /* right */
    float rx = x + w - STEPS_W;
    s->dock_drawn = 0;
    if (dock_here(s)) {
        /* a dock: its panel takes the place of Steps (the same steps are listed small inside it) */
        float dock_h = DOCK_H;
        if (dock_h > h - DOCK_LIVE_MIN - 8) dock_h = h - DOCK_LIVE_MIN - 8;
        float live_h = h - dock_h - 8;
        draw_live(a, s, rx, y, STEPS_W, live_h, &st);
        draw_dock(a, s, &st, rx, y + live_h + 8, STEPS_W, dock_h);
        s->dock_drawn = 1;
    } else {
        step_view sv[N_STEPS];
        build_steps(a, s, &st, sv);
        float miss_h = 54;                              /* "Dock: not connected" under Steps */
        float steps_h = steps_height(a, sv, STEPS_W);
        if (steps_h < STEPS_H) steps_h = STEPS_H;       /* the panels beside it stay put as the steps change */
        if (steps_h > h - LIVE_MIN_H - 8 - miss_h - 8) steps_h = h - LIVE_MIN_H - 8 - miss_h - 8;
        float live_h = h - steps_h - 8 - miss_h - 8;
        draw_live(a, s, rx, y, STEPS_W, live_h, &st);
        draw_steps(a, sv, rx, y + live_h + 8, STEPS_W, steps_h);
        draw_dock_missing(a, s, rx, y + h - miss_h, STEPS_W, miss_h);
    }

    /* middle */
    float mx = x + SIDE_W + 8, mw = w - SIDE_W - STEPS_W - 16;
    draw_cassette_panel(a, s, mx, y, 226, TOP_H, &st);
    draw_counter(a, s, mx + 226 + 8, y, mw - 226 - 8, TOP_H, &st);
    draw_track(a, s, mx, y + TOP_H + 8, mw, TRACK_H, &st);
    float sy = y + TOP_H + 8 + TRACK_H + 8, sh = h - (TOP_H + 8 + TRACK_H + 8) - LEVEL_H - 8;
    draw_scope(a, s, mx, sy, mw, sh, &st);
    draw_level(a, s, mx, y + h - LEVEL_H, mw, LEVEL_H, &st);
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

static void choose_side(app *a, recscreen *s, char side)
{
    (void)a;
    s->side = side;
    s->ended = 0;
}

/* A new tape (made when a copy starts), from its first side. */
static void choose_new_tape(recscreen *s)
{
    s->tape_id = 0;
    s->side = 'A';
    s->ended = 0;
}

static void rec_transport(app *a, void *st_, int action)
{
    recscreen *s = st_;
    rec_state rs = rstate(a);
    switch (action) {
    case TP_REC:
        if (rs == REC_MONITORING || rs == REC_OFF) record_start(a);
        else if (rs == REC_PAUSED) recorder_pause(a->rec, 0);
        break;
    case TP_PLAY:
        if (rs == REC_RECORDING || rs == REC_PAUSED) recorder_pause(a->rec, rs == REC_RECORDING);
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
    switch (k) {
    case SDLK_R: rec_transport(a, s, TP_REC); return 1;
    case SDLK_SPACE: rec_transport(a, s, TP_PLAY); return 1;
    case SDLK_S: rec_transport(a, s, TP_STOP); return 1;
    case SDLK_M: toggle_option(a, RO_SPEAKERS); return 1;
    case SDLK_C:
        if (!dock_here(s)) return 0;
        if (ct_running(&s->ct)) copy_cancel(a, s);
        else record_dock_copy(a);
        return 1;
    case SDLK_W:
        if (!dock_here(s)) return 0;
        review_press(a, s);                             /* a quick press: the whole rewind time */
        review_release(a, s);
        return 1;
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
            first_free_side(s);
        }
        break;
    case RH_NEWTAPE: choose_new_tape(s); break;
    case RH_WARN_NEW: choose_new_tape(s); break;
    case RH_WARN_OTHER: choose_side(a, s, s->side == 'A' ? 'B' : 'A'); break;
    case RH_START: record_start(a); break;
    case RH_SIDE: choose_side(a, s, arg ? 'B' : 'A'); break;
    case RH_CASSETTE: set_cassette(a, s, arg); break;
    case RH_SPEED:
        s->speed = arg ? 1.2 : 2.4;
        a->set.rec_slow = arg ? 1 : 0;
        app_save_settings(a);
        break;
    case RH_OPTION: toggle_option(a, arg); break;
    case RH_LISTEN:
        if (arg >= 0 && arg <= 2) a->set.rec_speakers = arg;
        app_save_settings(a);
        break;
    case RH_OPEN_REVIEW: app_set_tab(a, TAB_REVIEW); break;
    case RH_DOCK_REVIEW: review_press(a, s); break;
    case RH_DOCK_PLAY: dock_manual(a, s, DOCK_CMD_PLAY); break;
    case RH_DOCK_STOP: dock_manual(a, s, DOCK_CMD_STOP); break;
    case RH_DOCK_REC: dock_rec_click(a, s); break;
    case RH_DOCK_COPY:
        if (ct_running(&s->ct)) copy_cancel(a, s);
        else record_dock_copy(a);
        break;
    case RH_DOCK_CHECK: chk_toggle(a, s, arg); break;
    case RH_DOCK_REW_DEC: rewind_nudge(a, s, -10); break;
    case RH_DOCK_REW_INC: rewind_nudge(a, s, 10); break;
    case RH_DOCK_REW_AUTO: a->set.dock_rewind_s = 0; app_save_settings(a); break;
    case RH_DOCK_SCAN: if (a->dock) dock_rescan(a->dock); break;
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
            app_notice(a, K_ORANGE, 8000, "the sound input was unplugged");
        }
    }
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
    case SDL_EVENT_MOUSE_BUTTON_UP:
        review_release(a, s);                           /* the REVIEW key lets go wherever the mouse is */
        return 0;
    case SDL_EVENT_WINDOW_FOCUS_LOST: case SDL_EVENT_WINDOW_MOUSE_LEAVE:
        if (s->review_held) dock_send(a->dock, DOCK_CMD_REVIEW_OFF, 0);
        s->review_held = 0;
        return 0;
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

/* Follows the recording: the track lane, and what the steps are told. Timed by
 * the tape (frames), so fed audio gives the same as a real recording. */
static void follow(app *a, recscreen *s, const rec_status *rs)
{
    track_follow(s, rs);
    if (rs->state == REC_MONITORING) {
        /* the level counts as checked once it has been good for a second */
        if (verdict_of(a, rs) != V_GOOD) s->good_since = -1;
        else if (s->good_since < 0) s->good_since = rs->fed;
        else if (rs->fed - s->good_since >= REC_RATE) s->level_ok = 1;
    }
    if (rs->state == REC_RECORDING) {
        if (rs->heard) s->sound_seen = 1;
        s->level_ok = 1;
        /* clipping that held for a second stays on the first step */
        int v = verdict_of(a, rs);
        if (v != s->verdict) {
            s->verdict = v;
            s->verdict_since = rs->frames;
        } else if (v == V_CLIP && s->clip_at < 0 && rs->frames - s->verdict_since >= REC_RATE) {
            s->clip_at = s->verdict_since;
        }
    }
    if (busy(rs->state) && rs->dropped > s->dropped) s->dropped = rs->dropped;
}

static void rec_tick(app *a, void *st_)
{
    recscreen *s = st_;
    rec_status rs;
    recorder_status(a->rec, &rs);
    dock_tick(a, s);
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
            end_note(s, K_RED, "The disk is full: the side ended here and is kept.");
            ct_recording_ended(&s->ct, ms_now(), 0, "the disk is nearly full");
            app_notice(a, K_RED, 15000, "the disk is nearly full: the recording stopped and is kept for Review");
            stop_and_review(a, s);
            return;
        }
        if (free_b >= 0 && free_b < 10 * per_min && !s->disk_warned) {
            s->disk_warned = 1;
            end_note(s, K_ORANGE, "Less than 10 minutes of room left on the disk.");
            app_notice(a, K_ORANGE, 15000, "less than 10 minutes of room left on the disk");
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
        if (f > 0) s->sound_seen = 1;
        app_notice(a, K_GREEN, 8000, "side finished: stopped after 30 s of silence");
        ct_recording_ended(&s->ct, ms_now(), 1, NULL);  /* the copy: STOP to the dock */
        dock_drain(a, s);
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

static void rec_info(app *a, void *st_, view_info *vi)
{
    recscreen *s = st_;
    rec_status st;
    recorder_status(a->rec, &st);
    double total = side_total(s), secs = (double)(s->ended ? s->ended_frames : st.frames) / REC_RATE;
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
    case REC_RECORDING:
        snprintf(vi->chip, sizeof vi->chip, "Recording");
        vi->chip_k = K_RED;
        snprintf(vi->status, sizeof vi->status, "%s", format_text(s->bits));
        break;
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
            snprintf(vi->status, sizeof vi->status, "stopped after 30 s of silence");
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
        if (!busy(rstate(a))) recorder_close(a->rec);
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
    s->good_since = -1;
    s->clip_at = -1;
    reload_tapes(a, s);
    return s;
}

static void rec_destroy(app *a, void *st)
{
    recscreen *s = st;
    (void)a;
    lib_tapes_free(s->tapes, s->n_tapes);
    free(s->track);
    free(s);
}

static const help_row rec_help[] = {
    { "1", "Cable from EAR on the recorder to LINE IN on this computer." },
    { "2", "Play a loud bit and set the volume wheel until the level says GOOD. Rewind." },
    { "3", "Choose the tape (the list starts on a new tape) and the side, then press Start here." },
    { "4", "Press PLAY on the recorder." },
    { "5", "Wait. It stops by itself at the end of the side. The Steps panel ticks as it goes." },
    { "dock", "With the dock connected its panel replaces Steps: tick the switches you set on the recorder, then Copy whole tape does steps 2 to 5 for you." },
    { "6", "Review the notes and save them." },
    { "r", "record" },
    { "space", "pause or go on" },
    { "s", "stop and review" },
    { "m", "listen to the input: off, while recording, always" },
    { "c", "with a dock: Copy whole tape, or cancel it" },
    { "w", "with a dock: rewind for the Rewind time (STOP ends it)" },
};

const screen record_screen = {
    "Record", rec_create, rec_destroy, rec_draw, rec_event, rec_tick, rec_changed, rec_shown, rec_info,
    rec_transport, rec_choose, NULL, rec_help, (int)(sizeof rec_help / sizeof *rec_help)
};

unsigned record_steps_done(app *a)
{
    recscreen *s = self(a);
    if (!s) return 0;
    rec_status st;
    recorder_status(a->rec, &st);
    step_view sv[N_STEPS];
    build_steps(a, s, &st, sv);
    unsigned m = 0;
    for (int i = 0; i < N_STEPS; i++) m |= (unsigned)(sv[i].done != 0) << i;
    return m;
}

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
