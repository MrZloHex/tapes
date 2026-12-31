/* Copy to tape in the app: see totape.h. */
#include "totape.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "common.h"
#include "dock.h"
#include "record_screen.h"
#include "tapeout.h"
#include "tapeprog.h"
#include "utf8.h"
#include "wav.h"

typedef struct {
    char path[1100];                    /* absolute */
    int64_t a, b;                       /* frames of the file at its own rate; b < 0: to its end */
    int64_t frames;                     /* at TT_RATE, once measured */
} tt_item;

typedef struct totape {
    to_tape m;
    int mode;                           /* TTM_* asked or running */
    /* what is copied */
    tt_item *items;
    int n;
    char name[200];
    double secs;                        /* the sound's length with the silences between; -1 measuring, 0 none */
    int gen;                            /* the measure asked for last */
    /* the run */
    tprog *prog;                        /* built at the second press, handed to the output at TTA_PLAY */
    tapeout *out;
    long floor, rec_ticket;             /* dock tickets up to floor are not this run's; its REC */
    th_info hdr;                        /* the header it writes */
    char target[96];
    int told;                           /* the end of the run was said */
    int demo;                           /* screenshot: a run that only looks like one */
    int quiet;                          /* Tapes' own sound is held off for the run (player, play-through) */
    SDL_AtomicInt stopped;              /* the output's thread pressed STOP at the end of the program */
    double leadin_s, tail_s;            /* totape_set_times; < 0: the settings' */
} totape;

static totape *self(app *a) { return a ? a->totape : NULL; }
static long long now_ms(void) { return (long long)SDL_GetTicks(); }

void totape_init(app *a)
{
    totape *t = calloc(1, sizeof *t);
    if (!t) return;
    tt_init(&t->m);
    t->leadin_s = t->tail_s = -1;
    a->totape = t;
}

static void drop_items(totape *t)
{
    free(t->items);
    t->items = NULL;
    t->n = 0;
    t->name[0] = 0;
    t->secs = 0;
}

void totape_quit(app *a)
{
    totape *t = self(a);
    if (!t) return;
    tapeout_stop(t->out);
    t->out = NULL;
    tprog_free(t->prog);
    t->prog = NULL;
    if (tt_running(&t->m)) {
        tt_cancel(&t->m, now_ms());
        if (a->dock) dock_send(a->dock, DOCK_CMD_STOP, 0);     /* and the dock presses STOP again as it closes */
    }
    t->m.qn = 0;
}

void totape_free(app *a)
{
    totape *t = self(a);
    if (!t) return;
    totape_quit(a);
    drop_items(t);
    free(t);
    a->totape = NULL;
}

static double leadin_s(app *a, const totape *t)
{
    if (t->leadin_s >= 0) return t->leadin_s;
    int s = a->set.totape_leadin_s;
    return s >= SET_LEADIN_MIN && s <= SET_LEADIN_MAX ? s : TT_LEADIN_S;
}

static double tail_s(const totape *t) { return t->tail_s >= 0 ? t->tail_s : TT_TAIL_S; }

static int level_db(app *a)
{
    int l = a->set.totape_level_db;
    return l >= SET_TOTAPE_LEVEL_MIN && l <= SET_TOTAPE_LEVEL_MAX ? l : SET_TOTAPE_LEVEL_DEF;
}

/* ---- what is copied ---- */

typedef struct {
    int gen, n, rc;
    int skipped;                        /* old tape headers left out */
    tt_item *items;
    char err[300];
} measure_job;

/* A tape header already in the sound (a side copied off a tape that had one) is not copied again: one in
 * its first or last TH_LOOK_S seconds is left out of the stretch. Returns 1 if one was. */
static int skip_header(tt_item *it)
{
    wav_info info;
    int64_t len;
    if (wav_probe(it->path, &info) != TC_OK || info.sample_rate < 8000) return 0;
    int sr = info.sample_rate;
    if (tprog_measure(it->path, it->a, it->b, sr, &len) != TC_OK || len <= 0) return 0;
    int64_t a = it->a < 0 ? 0 : it->a, b = a + len, look = (int64_t)TH_LOOK_S * sr, a2 = a, b2 = b;
    for (int end = 0; end < 2; end++) {
        int64_t from = end ? (b - look > a2 ? b - look : a2) : a, to = end ? b : (a + look < b ? a + look : b);
        if (to - from < sr) continue;
        float *x = NULL;
        int64_t n = 0;
        int xr = 0;
        th_found f;
        if (wav_read_range(it->path, from, to, &x, &n, &xr) == TC_OK && th_find(x, n, xr, &f) == 1) {
            if (end) b2 = from + f.start;
            else a2 = from + f.end;
        }
        free(x);
    }
    if (a2 == a && b2 == b) return 0;
    it->a = a2;
    it->b = b2 > a2 ? b2 : a2;
    return 1;
}

static void measure_run(void *d)
{
    measure_job *j = d;
    for (int i = 0; i < j->n && j->rc == TC_OK; i++) {
        tt_item *it = &j->items[i];
        j->skipped += skip_header(it);
        int rc = tprog_measure(it->path, it->a, it->b, TT_RATE, &it->frames);
        if (rc != TC_OK) {
            j->rc = rc;
            snprintf(j->err, sizeof j->err, "%s: %s", path_name(it->path), tc_strerror(rc));
        }
    }
}

static void measure_done(void *ctx, void *d)
{
    app *a = ctx;
    measure_job *j = d;
    totape *t = self(a);
    if (t && j->gen == t->gen && j->n == t->n) {
        if (j->rc != TC_OK) {
            app_notice(a, K_RED, 10000, "Copy to tape cannot read %s", j->err);
            drop_items(t);
        } else {
            double s = 0;
            for (int i = 0; i < j->n; i++) {
                t->items[i] = j->items[i];                  /* with an old header left out */
                s += (double)j->items[i].frames / TT_RATE + (i ? TT_BETWEEN_S : 0);
            }
            t->secs = s > 0 ? s : 0;
            if (j->skipped) {
                size_t l = strlen(t->name);
                snprintf(t->name + l, sizeof t->name - l, DOT "old header left out");
                app_notice(a, K_TEXT, 8000, "Copy to tape: a tape header already in the sound is left out (a new one is written)");
            }
            if (t->secs == 0) app_notice(a, K_ORANGE, 6000, "Copy to tape: %s has no sound in it", t->name);
        }
    }
    free(j->items);
    free(j);
}

/* The items just set are measured in the background. */
static int measure(app *a, totape *t)
{
    measure_job *j = calloc(1, sizeof *j);
    tt_item *c = j ? malloc((size_t)t->n * sizeof *c) : NULL;
    if (!j || !c) {
        free(j);
        free(c);
        drop_items(t);
        return -1;
    }
    memcpy(c, t->items, (size_t)t->n * sizeof *c);
    j->items = c;
    j->n = t->n;
    j->gen = ++t->gen;
    t->secs = -1;
    jobs_submit(a->jobs, measure_run, measure_done, j);
    app_wake_in(a, 50);
    return 0;
}

/* Refused while a run uses what is copied. */
static int source_locked(app *a, totape *t)
{
    if (!tt_running(&t->m)) return 0;
    app_notice(a, K_ORANGE, 6000, "Copy to tape is writing: what it copies stays until it ends");
    return 1;
}

static int add_item(totape *t, const char *path, int64_t a, int64_t b)
{
    tt_item *v = realloc(t->items, (size_t)(t->n + 1) * sizeof *v);
    if (!v) return -1;
    t->items = v;
    tt_item *it = &v[t->n++];
    memset(it, 0, sizeof *it);
    snprintf(it->path, sizeof it->path, "%s", path);
    it->a = a;
    it->b = b;
    return 0;
}

/* The name of a tape by its id ("" when it is not there). */
static void tape_name_of(app *a, int64_t id, char *out, size_t cap)
{
    out[0] = 0;
    lib_tape *v;
    size_t n;
    if (lib_tapes_list(a->lib, &v, &n) != TC_OK) return;
    for (size_t i = 0; i < n; i++)
        if (v[i].id == id) snprintf(out, cap, "%s", v[i].name);
    lib_tapes_free(v, n);
}

int totape_set_notes(app *a, const int64_t *ids, size_t n)
{
    totape *t = self(a);
    if (!t || source_locked(a, t)) return -1;
    drop_items(t);
    int64_t tape = 0;
    int one_tape = 1;
    char first[160] = "";
    for (size_t i = 0; i < n; i++) {
        lib_note nt;
        if (lib_note_get(a->lib, ids[i], &nt) != TC_OK) continue;
        char path[1100];
        int cleaned = a->prefer_cleaned && nt.cleaned_path && nt.cleaned_path[0];
        app_path(a, cleaned ? nt.cleaned_path : nt.original_path, path, sizeof path);
        add_item(t, path, cleaned ? 0 : nt.start_frame, cleaned ? -1 : nt.end_frame);
        if (!first[0]) snprintf(first, sizeof first, "%s", nt.title && nt.title[0] ? nt.title : "Untitled note");
        if (tape && nt.tape_id != tape) one_tape = 0;
        tape = nt.tape_id;
        lib_note_clear(&nt);
    }
    if (!t->n) {
        app_notice(a, K_ORANGE, 6000, "Copy to tape: no note to copy");
        return -1;
    }
    char tn[160] = "";
    if (one_tape) tape_name_of(a, tape, tn, sizeof tn);
    if (t->n == 1) snprintf(t->name, sizeof t->name, "%.120s%s%.60s", first, tn[0] ? DOT : "", tn);
    else snprintf(t->name, sizeof t->name, "%d notes%s%.150s", t->n, tn[0] ? DOT : "", tn);
    return measure(a, t);
}

int totape_set_tape(app *a, int64_t tape_id)
{
    totape *t = self(a);
    if (!t || source_locked(a, t)) return -1;
    drop_items(t);
    lib_note *v;
    size_t n;
    if (lib_notes_of_tape(a->lib, tape_id, &v, &n) != TC_OK) return -1;
    /* each side's recording once, whole, in the order of the notes (side A first) */
    int sides = 0;
    for (size_t i = 0; i < n; i++) {
        if (!v[i].original_path) continue;
        int seen = 0;
        for (size_t k = 0; k < i; k++)
            if (v[k].original_path && !strcmp(v[k].original_path, v[i].original_path)) seen = 1;
        if (seen) continue;
        char path[1100];
        app_path(a, v[i].original_path, path, sizeof path);
        add_item(t, path, 0, -1);
        sides |= v[i].side == 'B' ? 2 : 1;
    }
    lib_notes_free(v, n);
    if (!t->n) {
        app_notice(a, K_ORANGE, 6000, "Copy to tape: the tape has no recording to copy");
        return -1;
    }
    char tn[160];
    tape_name_of(a, tape_id, tn, sizeof tn);
    snprintf(t->name, sizeof t->name, "%.120s" DOT "%s", tn[0] ? tn : "tape",
             sides == 3 ? "sides A and B, whole" : sides == 2 ? "side B, whole" : "side A, whole");
    return measure(a, t);
}

int totape_set_file(app *a, const char *path)
{
    totape *t = self(a);
    if (!t || !path || source_locked(a, t)) return -1;
    drop_items(t);
    if (add_item(t, path, 0, -1) != 0) return -1;
    snprintf(t->name, sizeof t->name, "%.190s", path_name(path));
    return measure(a, t);
}

static void SDLCALL file_chosen(void *ud, const char *const *list, int filter)
{
    app *a = ud;
    (void)filter;
    if (!list || !list[0]) return;
    SDL_Event e;
    SDL_zero(e);
    e.type = a->ev_totape_file;
    e.user.data1 = SDL_strdup(list[0]);
    if (!SDL_PushEvent(&e)) SDL_free(e.user.data1);
}

void totape_choose_file(app *a)
{
    static SDL_DialogFileFilter filters[2] = { { "Audio files", "wav;flac;mp3;opus;ogg;m4a" }, { "All files", "*" } };
    if (a->win) SDL_ShowOpenFileDialog(file_chosen, a, a->win, filters, 2, NULL, false);
}

void totape_set_level(app *a, int db)
{
    if (db < SET_TOTAPE_LEVEL_MIN) db = SET_TOTAPE_LEVEL_MIN;
    if (db > SET_TOTAPE_LEVEL_MAX) db = SET_TOTAPE_LEVEL_MAX;
    totape *t = self(a);
    if (t && tt_running(&t->m)) return;                 /* the program is made: it stays as it was asked */
    a->set.totape_level_db = db;
    app_save_settings(a);
}

void totape_set_header(app *a, int on)
{
    totape *t = self(a);
    if (t && tt_running(&t->m)) return;
    a->set.totape_header = on != 0;
    app_save_settings(a);
}

void totape_set_times(app *a, double leadin, double tail)
{
    totape *t = self(a);
    if (!t) return;
    t->leadin_s = leadin;
    t->tail_s = tail;
}

/* ---- the header ---- */

/* The label a tape's name gives: "Tape 07" is "T07"; any other name its first characters (ASCII). */
void totape_label_of(const char *name, char *out)
{
    memset(out, 0, TH_LABEL + 1);
    const char *d = name + 5;
    if (!strncmp(name, "Tape ", 5) && *d) {
        int digits = 1;
        for (const char *p = d; *p; p++)
            if (*p < '0' || *p > '9') digits = 0;
        if (digits && strlen(d) < TH_LABEL) {
            snprintf(out, TH_LABEL + 1, "T%s", d);
            return;
        }
    }
    int k = 0;
    for (const unsigned char *p = (const unsigned char *)name; *p && k < TH_LABEL; p++)
        if (*p >= 32 && *p < 127) out[k++] = (char)*p;
}

/* The header for the cassette in the recorder, written today. */
static void header_for(const record_target_info *rt, th_info *h)
{
    memset(h, 0, sizeof *h);
    h->tape_id = rt->tape_id > 0 && rt->tape_id <= 0xFFFFFFFF ? (uint32_t)rt->tape_id : 0;
    h->side = rt->side;
    totape_label_of(rt->name, h->label);
    time_t now = time(NULL);
    struct tm *tm = localtime(&now);
    if (tm) {
        h->year = tm->tm_year + 1900;
        h->month = tm->tm_mon + 1;
        h->day = tm->tm_mday;
    }
    h->speed10 = rt->speed < 1.8 ? 12 : 24;
    /* written in the second half of the side by the counter as said: a header at the end, after the sound
     * (Write header only; one Copy to tape writes ahead of its sound is at a start) */
    h->at_end = rt->counter >= 0 && rt->counter_max > 0 && rt->counter * 2 > rt->counter_max;
}

/* ---- the run ---- */

static int with_header(app *a, int mode) { return mode == TTM_HEADER || (mode == TTM_COPY && a->set.totape_header); }

/* Seconds of the program a key would write; -1 while what is copied is measured, 0 nothing. */
static double program_s(app *a, const totape *t, int mode)
{
    double s = leadin_s(a, t) + tail_s(t);
    double hdr = (double)th_length(TT_RATE) / TT_RATE;
    if (mode == TTM_HEADER) return s + hdr;
    if (mode == TTM_TONE) return s + TT_TONE_S;
    if (t->secs < 0) return -1;
    if (t->secs == 0) return 0;
    return s + t->secs + (with_header(a, mode) ? hdr + TT_HEADER_GAP_S : 0);
}

/* What is left of the side by the counter as said; the whole side when it was not. */
static double room_of(const record_target_info *rt, int *known)
{
    *known = rt->counter >= 0;
    if (!*known || rt->counter_max <= 0) return rt->side_s;
    double f = (double)rt->counter / rt->counter_max;
    if (f > 1) f = 1;
    return rt->side_s * (1 - f);
}

static const char *blocked(app *a, totape *t, int mode, const record_target_info *rt)
{
    tt_check c;
    memset(&c, 0, sizeof c);
    dock_status st;
    if (a->dock) dock_get(a->dock, &st);
    c.dock = a->dock && st.connected;
    c.output = a->output_dock >= 0;
    c.remote = rt->remote;
    c.side = rt->side;
    int known;
    c.room_s = room_of(rt, &known);
    c.program_s = program_s(a, t, mode);
    c.busy = tt_running(&t->m) ? "Copy to tape is running" : rt->busy;
    return tt_blocked(&c);
}

/* The program a key writes, and its plan. NULL: no memory, or the tone or header could not be made. */
static tprog *build(app *a, totape *t, int mode, tt_plan *plan)
{
    memset(plan, 0, sizeof *plan);
    plan->rate = TT_RATE;
    tprog *p = tprog_new(TT_RATE);
    if (!p) return NULL;
    tprog_set_gain(p, level_db(a));
    int rc = TC_OK;
    plan->leadin = llround(leadin_s(a, t) * TT_RATE);
    rc |= tprog_silence(p, plan->leadin);
    if (with_header(a, mode)) {
        float *hd;
        int64_t hn;
        if (th_encode(&t->hdr, TT_RATE, &hd, &hn) != 0) rc = TC_E_NOMEM;
        else {
            rc |= tprog_samples(p, hd, hn);
            plan->header = hn;
            free(hd);
        }
        if (mode == TTM_COPY) {
            plan->gap = llround(TT_HEADER_GAP_S * TT_RATE);
            rc |= tprog_silence(p, plan->gap);
        }
    }
    if (mode == TTM_COPY) {
        for (int i = 0; i < t->n; i++) {
            if (i) {
                int64_t g = llround(TT_BETWEEN_S * TT_RATE);
                rc |= tprog_silence(p, g);
                plan->audio += g;
            }
            rc |= tprog_file(p, t->items[i].path, t->items[i].a, t->items[i].b, t->items[i].frames);
            plan->audio += t->items[i].frames;
        }
    } else if (mode == TTM_TONE) {
        float *x;
        int64_t n;
        if (th_tone(TH_TONE_HZ, TT_TONE_S, TH_AMP, TT_RATE, &x, &n) != 0) rc = TC_E_NOMEM;
        else {
            rc |= tprog_samples(p, x, n);
            plan->audio = n;
            free(x);
        }
    }
    plan->tail = llround(tail_s(t) * TT_RATE);
    rc |= tprog_silence(p, plan->tail);
    if (rc != TC_OK || tprog_length(p) != tt_total(plan)) {
        tprog_free(p);
        return NULL;
    }
    return p;
}

static void log_event(app *a, const char *what, const char *detail)
{
    if (!a->dock) return;
    char d[sizeof ((dock_log_line *)0)->text];
    size_t n = strlen(detail);
    if (n >= sizeof d) n = sizeof d - 1;
    memcpy(d, detail, n);
    d[n] = 0;
    utf8_cut(d, (int)n);                                /* never inside a character */
    dock_log_event(a->dock, what, d);
}

/* The output's thread, at the end of the program: STOP now, whatever the UI is doing (a minimised window,
 * a dialog). The steps press it again when they see the end: a second STOP does nothing. */
static void SDLCALL sound_ended(void *ud)
{
    app *a = ud;
    totape *t = self(a);
    if (a->dock && dock_send(a->dock, DOCK_CMD_STOP, 0) > 0 && t) SDL_SetAtomicInt(&t->stopped, 1);
}

/* Does what the steps ask of the dock and of the sound. */
static void drain(app *a, totape *t)
{
    for (;;) {
        tt_action x = tt_next(&t->m);
        if (x == TTA_NONE) break;
        long long now = now_ms();
        switch (x) {
        case TTA_REC: {
            dock_status st;
            long k = -1;
            if (a->dock) {
                dock_get(a->dock, &st);
                t->floor = st.issued_seq;                   /* what the dock answers from here on is the run's */
                k = dock_send(a->dock, DOCK_CMD_REC, 0);
            }
            if (k < 0) tt_dock_failed(&t->m, now, "REC could not be sent to the dock");
            else t->rec_ticket = k;
            record_tape_moved(a);
            break;
        }
        case TTA_PLAY: {
            SDL_AudioDeviceID dev;
            char why[300];
            if (t->demo) break;
            if (app_dock_output(a, &dev, why, sizeof why) != 0) {
                tt_sound_failed(&t->m, now, why);
                break;
            }
            tprog *p = t->prog;
            t->prog = NULL;
            SDL_SetAtomicInt(&t->stopped, 0);
            t->out = p ? tapeout_start(dev, p, TT_RATE, sound_ended, a, why, sizeof why) : NULL;
            if (!t->out) tt_sound_failed(&t->m, now, p ? why : "nothing to play");
            break;
        }
        case TTA_STOP_SOUND:
            tapeout_stop(t->out);
            t->out = NULL;
            tprog_free(t->prog);
            t->prog = NULL;
            break;
        case TTA_STOP:
            if (t->m.state == TT_DONE && SDL_GetAtomicInt(&t->stopped)) break;    /* pressed at the end already */
            if (!a->dock || dock_send(a->dock, DOCK_CMD_STOP, 0) < 0)
                app_notice(a, K_RED, 30000, "STOP could not be sent to the dock: press STOP on the recorder");
            break;
        default: break;
        }
    }
}

static const char *const MODE_NAME[TTM_COUNT] = { "Copy to tape", "Write header only", "Test 10 s" };

int totape_press(app *a, int mode)
{
    totape *t = self(a);
    if (!t || mode < 0 || mode >= TTM_COUNT) return -1;
    long long now = now_ms();
    if (tt_running(&t->m)) return -1;
    record_target_info rt;
    record_target(a, &rt);
    const char *why = blocked(a, t, mode, &rt);
    if (why) {
        if (tt_asking(&t->m, now)) tt_cancel(&t->m, now);
        app_notice(a, K_ORANGE, 6000, "%s: %s", MODE_NAME[mode], why);
        return -1;
    }
    if (tt_asking(&t->m, now) && t->mode == mode) {
        /* the second press: REC records over the tape, and it was asked */
        if (with_header(a, mode) && rt.tape_id == 0) {
            if (record_target_make(a) != 0) return -1;      /* the header names the tape by its id */
            record_target(a, &rt);
        }
        header_for(&rt, &t->hdr);
        if (mode != TTM_HEADER) t->hdr.at_end = 0;      /* before the sound it copies: a header at the start */
        tt_plan plan;
        tprog_free(t->prog);
        t->prog = build(a, t, mode, &plan);
        if (!t->prog) {
            app_notice(a, K_RED, 8000, "%s: the sound could not be made ready", MODE_NAME[mode]);
            tt_cancel(&t->m, now);
            return -1;
        }
        snprintf(t->target, sizeof t->target, "%.80s" DOT "side %c", rt.label, rt.side);
        now = now_ms();                                 /* making the tape may have taken a while (the disk) */
        if (now >= t->m.ask_until) t->m.ask_until = now + 1;    /* it was asked in time: the question holds */
        if (tt_press(&t->m, now, &plan) != 1) {
            tprog_free(t->prog);
            t->prog = NULL;
            return -1;
        }
        t->told = 0;
        t->demo = 0;
        /* nothing of Tapes' own may reach the tape: the dock's output may be the system's too */
        player_set_blocked(a->pl, 1);
        record_sound_follow(a, 1);
        t->quiet = 1;
        char det[200], len[16];
        fmt_mmss(len, sizeof len, (double)tt_total(&plan) / TT_RATE);
        snprintf(det, sizeof det, "%s" DOT "%s" DOT "%s at %d dB", MODE_NAME[mode], t->target, len, level_db(a));
        log_event(a, "copy to tape", det);
        drain(a, t);
        app_notice(a, K_RED, 8000, "REC sent: %s is written onto %s", mode == TTM_TONE ? "the test tone"
                   : mode == TTM_HEADER ? "the tape header" : "the sound", t->target);
        app_wake_in(a, 100);
        return 1;
    }
    if (tt_asking(&t->m, now)) tt_cancel(&t->m, now);    /* another key: its own question */
    t->mode = mode;
    tt_press(&t->m, now, NULL);
    log_event(a, "REC", "not sent: press the key again within 5 s");
    app_wake_in(a, TT_CONFIRM_MS + 50);
    return 0;
}

void totape_cancel(app *a)
{
    totape *t = self(a);
    if (!t) return;
    if (t->demo) {
        tt_init(&t->m);
        t->demo = 0;
        return;
    }
    tt_cancel(&t->m, now_ms());
    drain(a, t);
}

int totape_running(app *a)
{
    totape *t = self(a);
    return t && tt_running(&t->m);
}

const char *totape_why(app *a)
{
    totape *t = self(a);
    return t ? t->m.why : "";
}

tt_state totape_state(app *a)
{
    totape *t = self(a);
    return t ? t->m.state : TT_IDLE;
}

void totape_tick(app *a)
{
    totape *t = self(a);
    if (!t || t->demo) return;
    long long now = now_ms();
    if (t->m.state == TT_ASK || tt_running(&t->m)) {
        if (tt_running(&t->m)) {
            dock_status st;
            memset(&st, 0, sizeof st);
            if (a->dock) dock_get(a->dock, &st);
            if (!st.connected) {
                tt_dock_lost(&t->m, now, "the dock was lost (it stops the recorder by itself)");
            } else if (st.failed_seq > t->floor) {
                tt_dock_failed(&t->m, now, st.failed_text[0] ? st.failed_text : "the dock refused a key");
            } else if (t->m.state == TT_REC && t->rec_ticket > 0 && st.done_seq >= t->rec_ticket) {
                tt_rec_acked(&t->m, now);                   /* "OK STATE REC": the dock pressed it */
                drain(a, t);
            }
            if (t->out && t->m.state == TT_PLAYING) {
                int s = tapeout_state(t->out);
                tt_played(&t->m, now, tapeout_played(t->out));
                if (s < 0) tt_sound_failed(&t->m, now, tapeout_error(t->out));
                else if (a->output_dock < 0) tt_sound_failed(&t->m, now, "the dock's sound output went away");
            }
        }
        tt_tick(&t->m, now);
        drain(a, t);
        app_wake_in(a, 100);
    }
    if (t->quiet && !tt_running(&t->m)) {
        t->quiet = 0;
        player_set_blocked(a->pl, 0);
        record_sound_follow(a, 0);
    }
    if ((t->m.state == TT_DONE || t->m.state == TT_FAILED || t->m.state == TT_CANCELLED) && !t->told) {
        t->told = 1;
        const char *what = MODE_NAME[t->mode];
        if (t->m.state == TT_DONE) {
            app_notice(a, K_GREEN, 10000, "%s: done, STOP pressed", what);
            app_notify(a, 0, "%s is done, the recorder is stopped.", what);
            log_event(a, "copy to tape done", t->target);
        } else {
            app_notice(a, t->m.state == TT_FAILED ? K_RED : K_ORANGE, 20000, "%s stopped: %s", what, t->m.why);
            if (t->m.state == TT_FAILED) app_notify(a, 1, "%s stopped: %s", what, t->m.why);
            log_event(a, t->m.state == TT_FAILED ? "copy to tape failed" : "copy to tape cancelled", t->m.why);
        }
    }
}

void totape_view_get(app *a, totape_view *v)
{
    memset(v, 0, sizeof *v);
    v->frac = -1;
    v->program_s = -1;
    totape *t = self(a);
    if (!t) return;
    long long now = now_ms();
    record_target_info rt;
    record_target(a, &rt);
    v->state = t->m.state;
    v->mode = t->mode;
    v->asking = tt_asking(&t->m, now);
    v->running = tt_running(&t->m);
    for (int m = 0; m < TTM_COUNT; m++) v->blocked[m] = blocked(a, t, m, &rt);
    snprintf(v->source, sizeof v->source, "%s", t->name);
    v->source_s = t->secs;
    v->n_items = t->n;
    v->program_s = program_s(a, t, TTM_COPY);
    v->room_s = room_of(&rt, &v->room_known);
    snprintf(v->target, sizeof v->target, "%.80s" DOT "side %c", rt.label, rt.side);
    v->level_db = level_db(a);
    v->header = a->set.totape_header != 0;
    th_info h;
    header_for(&rt, &h);
    if (v->running || t->demo) h = t->hdr;
    if (!h.label[0] && rt.tape_id == 0) totape_label_of(rt.name, h.label);     /* the new tape: as it will be named */
    th_describe(&h, v->header_text, sizeof v->header_text);
    v->leadin_s = leadin_s(a, t);
    v->tail_s = tail_s(t);
    v->output = a->output_dock >= 0;
    if (v->output) snprintf(v->output_name, sizeof v->output_name, "%s", a->output_dock_raw);
    if (t->m.state != TT_IDLE && t->m.state != TT_ASK) {
        v->plan = t->m.plan;
        v->played = t->m.played;
        int64_t into = 0, tot = tt_total(&t->m.plan);
        v->phase = tt_phase_at(&t->m.plan, t->m.played, &into);
        v->frac = tot > 0 ? (float)((double)t->m.played / (double)tot) : 0;
    }
    /* the one line */
    char a0[16], a1[16];
    switch (t->m.state) {
    case TT_ASK:
        snprintf(v->line, sizeof v->line, "Press %s again within 5 s: REC records over what is on %s", MODE_NAME[t->mode],
                 v->target);
        v->line_k = K_RED;
        break;
    case TT_REC:
        snprintf(v->line, sizeof v->line, "REC sent" DOT "waiting for the dock to press it");
        v->line_k = K_RED;
        break;
    case TT_PLAYING: {
        int64_t into = 0;
        tt_phase ph = tt_phase_at(&t->m.plan, t->m.played, &into);
        const tt_plan *p = &t->m.plan;
        if (ph == TTP_AUDIO) {
            fmt_mmss(a0, sizeof a0, (double)into / p->rate);
            fmt_mmss(a1, sizeof a1, (double)p->audio / p->rate);
            snprintf(v->line, sizeof v->line, "Writing %s" DOT "%s of %s", t->mode == TTM_TONE ? "the test tone" : "the sound",
                     a0, a1);
        } else if (ph == TTP_HEADER) {
            snprintf(v->line, sizeof v->line, "Writing the header" DOT "%s", v->header_text);
        } else if (ph == TTP_LEADIN) {
            snprintf(v->line, sizeof v->line, "Recording" DOT "lead-in, %.0f s of silence", v->leadin_s);
        } else {
            snprintf(v->line, sizeof v->line, "Recording" DOT "the tail, then STOP");
        }
        v->line_k = K_RED;
        break;
    }
    case TT_DONE:
        snprintf(v->line, sizeof v->line, "Done" DOT "%s written onto %s, STOP pressed", t->mode == TTM_TONE ? "the test tone"
                 : t->mode == TTM_HEADER ? "the header" : "the sound", t->target);
        v->line_k = K_GREEN;
        break;
    case TT_FAILED:
        snprintf(v->line, sizeof v->line, "Stopped: %s", t->m.why);
        v->line_k = K_RED;
        break;
    case TT_CANCELLED:
        snprintf(v->line, sizeof v->line, "Cancelled: %s", t->m.why);
        v->line_k = K_ORANGE;
        break;
    default: {
        const char *b = v->blocked[TTM_COPY];
        snprintf(v->line, sizeof v->line, "%s", b ? b : "Ready" DOT "the key asks twice: REC records over the tape");
        v->line_k = b ? K_ORANGE : K_DIM;
        break;
    }
    }
}

int totape_demo(app *a, const char *name)
{
    totape *t = self(a);
    if (!t || !a->dock) return -1;
    if (!strcmp(name, "copy")) {
        /* a run that only looks like one: 1:12 into the sound of a 3:10 copy */
        record_target_info rt;
        record_target(a, &rt);
        header_for(&rt, &t->hdr);
        snprintf(t->target, sizeof t->target, "%.80s" DOT "side %c", rt.label, rt.side);
        tt_plan p;
        memset(&p, 0, sizeof p);
        p.rate = TT_RATE;
        p.leadin = llround(leadin_s(a, t) * TT_RATE);
        p.header = th_length(TT_RATE);
        p.gap = llround(TT_HEADER_GAP_S * TT_RATE);
        p.audio = t->secs > 0 ? llround(t->secs * TT_RATE) : 190LL * TT_RATE;
        p.tail = llround(tail_s(t) * TT_RATE);
        tt_init(&t->m);
        t->mode = TTM_COPY;
        t->m.plan = p;
        t->m.state = TT_PLAYING;
        t->m.rec_sent = 1;
        t->m.played = p.leadin + p.header + p.gap + 72LL * TT_RATE;
        t->demo = 1;
        dock_send(a->dock, DOCK_CMD_REC, 0);           /* the fake dock: REC lit, as in a real run */
        for (Uint64 end = SDL_GetTicks() + 1500; SDL_GetTicks() < end;) {
            dock_status st;
            dock_get(a->dock, &st);
            if (st.pressed_known && st.pressed == DOCK_POS_REC) break;
            app_step(a, 20);
        }
    }
    return 0;
}
