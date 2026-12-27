/* Dock: see dock_screen.h. */
#include "dock_screen.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <time.h>

#include "cassette.h"
#include "common.h"
#include "dockname.h"
#include "flashdlg.h"
#include "instr.h"
#include "library_screen.h"
#include "record_screen.h"
#include "textfield.h"
#include "totape.h"

#define HEAD_H 40                       /* the Dock panel's title strip: it holds the keys */
#define COPY_W 1000                     /* the middle row's default widths: Copy whole tape | On the recorder */
#define COPY_MIN_W 280
#define REC_W 420
#define REC_MIN_W 290
#define REC_MAX_W 560
#define LOG_MIN_W COPY_MIN_W            /* the lower row, divided as the middle row (the same widths, so */
#define CMP_MIN_W REC_MIN_W             /* that it divides at the same place): Dock log | Level */
#define LOW_MIN_H 170
#define ROW_H 32                        /* a row of On the recorder */
#define HOLD_MS 1500                    /* the level's held peak */

/* the tabs of a small window: split 0 the Dock panel, the middle row and the lower row; split 1 the
 * middle row, split 2 the lower row */
enum { TAB_DOCKP, TAB_LOWER, TAB_LOGS };
enum { TAB_BOTTOM_TT, TAB_BOTTOM_LOW };         /* split 3: Copy to tape | the lower row, as tabs when short */
enum { TAB_COPY, TAB_RECORDER };
enum { TAB_LOG, TAB_COMPARE };

typedef struct {
    int visible;
    float hold_db;                      /* the dock's level: the held peak, and since when */
    Uint64 hold_at;
    /* the log scrolled back with the wheel: lines up from its end (0: the newest show, and new
     * ones come in at the bottom), a touchpad's turn not yet worth a line, the lines counted when
     * it was last drawn (new ones keep the lines shown where they are), and where it was drawn */
    int log_back;
    float log_wheel;
    long log_seen;
    float r_log[4];
    /* the counter being typed: its digits, and what it was before (Esc puts it back) */
    int typing;
    textfield num;
    int num_old;
} dockscreen;

#if defined(_WIN32)
#define PORT_EXAMPLE "COM3"
#elif defined(__APPLE__)
#define PORT_EXAMPLE "/dev/cu.usbmodem1101"
#else
#define PORT_EXAMPLE "/dev/ttyACM0"
#endif

/* ---- drawing ---- */

/* "11:26", "1:02:03": a time span of seconds. */
static void fmt_ago(char *out, size_t cap, double secs)
{
    if (secs < 0) secs = 0;
    long t = (long)secs;
    if (t >= 3600) snprintf(out, cap, "%ld:%02ld:%02ld", t / 3600, t / 60 % 60, t % 60);
    else snprintf(out, cap, "%02ld:%02ld", t / 60, t % 60);
}



static const float KEY_W[4] = { 34, 44, 34, 34 };      /* REVIEW, PLAY, STOP, REC: as the toolbar's */
#define KEYS_W (34 + 44 + 34 + 34 + 3 * 4)

/* The Dock panel's title strip: its name, the keys REVIEW / PLAY / STOP / REC as the toolbar's
 * transport keys, the key the dock pressed last (lit, and in a word beside them) or REC's question,
 * and Search at the right. */
static void draw_head(app *a, const record_dock_view *v, float x, float y, float w)
{
    ui *u = &a->ui;
    const ui_theme *t = u->t;
    const dock_status *d = &v->st;
    int conn = d->connected, tt = totape_running(a), run = v->running || tt, off = !conn;
    float cy = y + HEAD_H / 2 + 0.5f, right = x + w - 6;
    if (v->searching) {
        int paused = d->paused;
        right -= ui_hb(u, right, cy, "Search", conn || paused ? UK(u, K_DIM) : UK(u, K_ACCENT), conn || paused ? 0 : DH_SCAN, 0);
        if (!conn && !paused)
            ui_tip(u, v->looking ? "Look for the dock again now (it is looked for every few seconds anyway)"
                                 : "Look for the dock now: Connect automatically is off, so it is not looked for by itself");
    }
    /* always there: a blank or broken board is flashed without a dock connected */
    right -= 4;
    right -= ui_hb(u, right, cy, "Firmware update" ELLIPSIS, UK(u, K_ACCENT), DH_FIRMWARE, 0);
    ui_tip(u, "Write a firmware file (tapes-dock-<version>.bin) into the dock through the board's COM socket");
    right -= 12;
    if (conn && d->last_key_ms > 0 && w > 700) {
        /* when a key last went to the recorder */
        char ago[24], txt[48];
        fmt_ago(ago, sizeof ago, (double)(d->at_ms - d->last_key_ms) / 1000);
        snprintf(txt, sizeof txt, "last key sent %s ago", ago);
        float tw = ui_str_w(u, in_cap(), txt);
        ui_str(u, in_cap(), right - tw, cy, txt, UK(u, K_DIM));
        right -= tw + 12;
        app_wake_in(a, 1000);
    }
    ui_font tf = { (uint8_t)(t->strip_semi ? T_SEMI : T_SANS), 1, t->strip_px, t->strip_ls };
    float kx = x + 10 + ui_str_w(u, tf, "Dock") + 18, ky = y + (HEAD_H - UI_TP_H) / 2;

    /* which key the dock pressed last (the recorder itself says nothing) */
    int pr = d->pressed_known ? (int)d->pressed : (int)DOCK_POS_UNKNOWN;
    int lit = -1;                                       /* 0 REVIEW, 1 PLAY, 2 STOP, 3 REC */
    if (conn) {
        if (d->review || v->review_held) lit = 0;
        else if (pr == DOCK_POS_PLAY) lit = 1;
        else if (pr == DOCK_POS_STOP) lit = 2;
        else if (pr == DOCK_POS_REC) lit = 3;
    }
    int armed = v->rec_armed && !off && !run;
    static const int icon[4] = { ICON_REWIND, ICON_PLAY, ICON_STOP, ICON_RECORD };
    static const char *const word[4] = { "REVIEW", "PLAY", "STOP", "REC" };
    static const char *const tip[4] = {
        "REVIEW" DOT "W " DASH " hold to rewind; a click rewinds to the start by the Counter (STOP ends it)",
        "PLAY",
        "STOP" DOT "S",
        "REC " DASH " press twice: records over the tape",
    };
    static const char *const tip_off[4] = {
        "REVIEW " DASH " no dock", "PLAY " DASH " no dock", "STOP " DASH " no dock", "REC " DASH " no dock",
    };
    static const char *const tip_run[4] = {
        "REVIEW " DASH " Copy whole tape is pressing the keys", "PLAY " DASH " Copy whole tape is pressing the keys",
        "STOP" DOT "S " DASH " ends Copy whole tape; what was copied is kept for Review",
        "REC " DASH " Copy whole tape is pressing the keys",
    };
    static const char *const tip_tt[4] = {
        "REVIEW " DASH " Copy to tape is pressing the keys", "PLAY " DASH " Copy to tape is pressing the keys",
        "STOP" DOT "S " DASH " ends Copy to tape: the sound stops", "REC " DASH " Copy to tape is pressing the keys",
    };
    static const int id[4] = { DH_REVIEW, DH_PLAY, DH_STOP, DH_REC };
    float x0 = x;
    for (int k = 0; k < 4; k++) {
        int dim = off || (run && k != 2);
        int kind = KEY_PLAIN;
        uint32_t ic = k == 3 ? UK(u, K_RED) : UK(u, K_TEXT);
        if (k == 3 && (armed || lit == 3)) {
            kind = KEY_REC;
            ic = 0xFFFFFF;
        } else if (k == lit) {
            ic = UK(u, K_ACCENT);
        }
        const char *tp = off ? tip_off[k] : tt ? tip_tt[k] : run ? tip_run[k] : tip[k];
        ui_tp_key(u, kx, ky, KEY_W[k], icon[k], ic, kind, dim, ui_strip_rgb(u, (kx - x0) / w), dim ? DH_NONE_TIP : id[k],
                  0, tp);
        kx += KEY_W[k] + 4;
    }
    kx += 10;

    /* beside them: REC's question, or the key pressed last; a word on MAN / REMOTE where there is room */
    float room = right - kx;
    if (room < 24) return;
    if (armed) {
        ui_font f = ui_f(T_SEMI, 11);
        const char *q = "Press REC again to record over the tape";
        float qw = fminf(room, ui_str_w(u, f, q));
        ui_str_fit(u, f, kx, cy, qw, q, UK(u, K_RED));
        ui_hit(u, kx, y + 4, qw, HEAD_H - 8, DH_NONE_TIP, 0);
        ui_tip(u, "REC records over what is on the tape. Press REC again within 5 s to send it; anything else takes it back");
        return;
    }
    if (!conn) return;
    ui_font mf = ui_f(T_MONO, 12);
    float lx = kx;
    uint32_t lc = lit == 3 ? UK(u, K_RED) : lit >= 0 ? UK(u, K_ACCENT) : UK(u, K_DIM);
    if (lit >= 0) {
        ui_icon_k(u, icon[lit], lx + 6, cy, 0.75f, lc);
        lx += 16;
    }
    const char *wd = lit >= 0 ? word[lit] : DASH;
    float ww = ui_str_w(u, mf, wd);
    ui_str_fit(u, mf, lx, cy, right - lx, wd, lc);
    ui_hit(u, kx, y + 4, lx + ww - kx, HEAD_H - 8, DH_NONE_TIP, 0);
    ui_tip(u, "The key the dock pressed last, not what the tape is doing: the recorder gives no feedback");
    lx += ww + 16;
    if (!v->remote && !run) {
        ui_font f = ui_f(T_SANS, 11);
        const char *m = "The keys need MAN " DOT " REMOTE on REMOTE";
        float mw = ui_str_w(u, f, m);
        if (lx + mw <= right) {
            ui_str(u, f, lx, cy, m, UK(u, K_ORANGE));
            ui_hit(u, lx, y + 4, mw, HEAD_H - 8, DH_NONE_TIP, 0);
            ui_tip(u, "The recorder's MAN" DOT "REMOTE switch must be on REMOTE for the dock's keys to work: say so under On the recorder");
        }
    }
}

/* "14:02:11.200": the wall clock at w (seconds since 1970); ms 0: without the milliseconds. */
static void fmt_wall(char *out, size_t cap, double w, int ms)
{
    time_t t = (time_t)w;
    struct tm *tm = localtime(&t);
    if (!tm) {
        snprintf(out, cap, DASH);
        return;
    }
    if (ms) snprintf(out, cap, "%02d:%02d:%02d.%03d", tm->tm_hour, tm->tm_min, tm->tm_sec, (int)((w - (double)t) * 1000));
    else snprintf(out, cap, "%02d:%02d:%02d", tm->tm_hour, tm->tm_min, tm->tm_sec);
}

/* ---- Copy whole tape ---- */

/* Copy whole tape: the cassette at the left when there is room; beside it the recorder's Counter and
 * the key, the one bar and the one line about the copy, the side's lane as it grows, and the tiles. */
#define COPY_KEY_W 190
#define COPY_CASS_W 250                 /* the cassette's room */
#define CNT_W 50                        /* the counter's three digits */
static float copy_ctrl_w(ui *u) { return 24 + 4 + CNT_W + 4 + 24 + 4 + ui_key_w(u, "At start"); }
static int copy_cass(float w) { return w >= 720; }
#define COPY_TILES_ONE_ROW 440           /* the tiles in one row from this width, else 3 over 2 */
static float copy_body_h(ui *u, float w)
{
    float rw = w - 32 - (copy_cass(w) ? COPY_CASS_W + 16 : 0);
    int wide = copy_ctrl_w(u) + 16 + 150 <= rw;
    return 16 + (wide ? 26 : 26 + 8 + 30) + 12 + 6 + 8 + 16 + 8 + 40 + 14 + 10 + IN_TILE_H +
           (rw < COPY_TILES_ONE_ROW ? 6 + IN_TILE_H : 0);
}
static float copy_h(ui *u, float w) { return UI_STRIP + 1 + 10 + copy_body_h(u, w) + 12; }

/* The side's lane: the peaks so far against full scale, the playhead, the ruler of the side. */
static void copy_lane(ui *u, const record_dock_view *v, float x, float y, float w, float h)
{
    ui_rect(u, x, y, w, h, UK(u, K_ROOT));
    double total = v->total > 0 ? v->total : 30 * 60;
    float f = (float)(v->recorded ? v->secs / total : 0);
    if (f > 1) f = 1;
    float pxp = x + f * w;
    ui_hatch(u, pxp, y, x + w - pxp, h);
    if (v->track && v->n_track > 0 && pxp - x >= 1) {
        enum { NB = 1024 };
        static float lin[1 << 15], vv[NB], tops[NB], bots[NB];
        static uint32_t cc[NB];
        int nc = v->n_track > (int)(sizeof lin / sizeof *lin) ? (int)(sizeof lin / sizeof *lin) : v->n_track;
        const float *tr = v->track + (v->n_track - nc);
        for (int i = 0; i < nc; i++) {
            float d = (tr[i] - REC_METER_MIN) / -REC_METER_MIN;
            lin[i] = d < 0.02f ? 0.02f : d > 1 ? 1 : d;
        }
        int nb = (int)(pxp - x);
        if (nb > NB) nb = NB;
        if (nb > nc * 4) nb = nc * 4;
        if (nb > 0) {
            peaks_to(lin, nc, vv, nb);
            float mid = y + h / 2;
            for (int i = 0; i < nb; i++) {
                float hh = (h - 6) * 0.5f * vv[i];
                tops[i] = mid - hh;
                bots[i] = mid + hh;
                cc[i] = UK(u, K_WAVE);
            }
            ui_columns(u, x, (pxp - x) / nb, nb, tops, bots, cc, 0.9f);
        }
    }
    if (v->recorded) ui_rect(u, pxp - 1, y, 2, h, UK(u, K_RED));
    ui_font ax = in_ax();
    int step = total > 40 * 60 ? 10 * 60 : 5 * 60;
    while (step < total && w * step / total < 52) step *= 2;            /* room for each label */
    for (int t = 0; t <= (int)total + 1; t += step) {
        char lb[16];
        fmt_mmss(lb, sizeof lb, t);
        float fx = x + w * (float)(t / total);
        ui_rect(u, floorf(fx), y + h, 1, 3, UK(u, K_LEDOFF));
        if (t == 0) ui_str(u, ax, fx, y + h + 9, lb, UK(u, K_FAINT));
        else if (t + step > total + 1) ui_str_r(u, ax, fx, y + h + 9, lb, UK(u, K_FAINT));
        else ui_str_c(u, ax, fx, y + h + 9, lb, UK(u, K_FAINT));
    }
}

static void draw_copy(app *a, dockscreen *s, const record_dock_view *v, float x, float y, float w, float h)
{
    ui *u = &a->ui;
    float top = ui_panel(u, x, y, w, h, "Copy whole tape", v->target);
    ui_clip(u, x + 1, top, w - 2, y + h - 1 - top);
    float px = x + 16, pr = x + w - 16;
    if (copy_cass(w)) {
        /* the cassette in the recorder, turning as the copy goes */
        float bx = px, by = top + 10, bw = COPY_CASS_W, bh = fminf(y + h - 12 - by, copy_body_h(u, w));
        ui_box(u, bx, by, bw, bh, 2, UK(u, K_WELL), UK(u, K_EDGE));
        cass_pose p;
        cass_pose_at(v->recorded ? v->secs : 0, v->total > 0 ? v->total : 1800, v->speed_cms > 0 ? v->speed_cms : 2.4,
                     v->cass_minutes, &p);
        float cw = bw - 20, ch = roundf(cw * 140 / 199);
        if (ch > bh - 20) {
            ch = bh - 20;
            cw = roundf(ch * 199 / 140);
        }
        float cx = bx + (bw - cw) / 2, cy = by + (bh - ch) / 2;
        ui_cassette(u, cx, cy, cw, ch, &p, v->running && v->copy == CT_COPYING);
        const char *tg = v->target;
        char lab[96];
        snprintf(lab, sizeof lab, "%s", tg);
        char *d = strstr(lab, DOT "side ");
        if (d) snprintf(d, sizeof lab - (size_t)(d - lab), DOT "%c", d[strlen(DOT "side ")]);
        ui_cassette_label(u, cx, cy, cw, ch, lab);
        px += COPY_CASS_W + 16;
    }
    float cy = top + 10 + 16;
    /* the recorder's counter, left; the key, right (or under it) */
    int wide = copy_ctrl_w(u) + 16 + 150 <= pr - px;
    int fixed = v->counter_fixed;                       /* a copy or REVIEW moves the tape: not said meanwhile */
    float lx = px + ui_label(u, px, cy - 9, "Counter", UK(u, K_DIM)) + 10;
    {   /* and what follows from it: how long the rewind to the start takes */
        char rt[32] = "", t[16];
        fmt_mmss(t, sizeof t, (v->rewind_ms + 500) / 1000);
        if (v->counter_big) snprintf(rt, sizeof rt, "too large");
        else if (v->rewind_ms > 0) snprintf(rt, sizeof rt, "rewind %s", t);
        else if (v->rewind_ms == 0) snprintf(rt, sizeof rt, "no rewind");
        if (rt[0]) ui_str_fit(u, in_cap(), lx, cy - 9, px + copy_ctrl_w(u) - lx, rt, UK(u, v->counter_big ? K_ORANGE : K_DIM));
    }
    float ky = cy, bx = px;
    ui_key(u, bx, ky, 24, 22, MINUS, KEY_PLAIN, fixed, fixed ? 0 : DH_CNT_DEC, 0);
    ui_tip(u, "1 less");
    bx += 24 + 4;
    ui_box(u, bx, ky, CNT_W, 22, 2, UK(u, K_WELL), UK(u, s->typing ? K_ACCENT : K_EDGE));
    if (s->typing) {
        tf_draw(u, &s->num, ui_f(T_MONO, 13), bx + 13, ky + 11, CNT_W - 16, UK(u, K_TEXT), 1);
    } else {
        char ct[16] = "---";
        if (v->counter >= 0) snprintf(ct, sizeof ct, "%03d", v->counter);
        ui_str_c(u, ui_f(T_MONO, 13), bx + CNT_W / 2, ky + 11, ct, UK(u, v->counter < 0 || fixed ? K_DIM : K_TEXT));
    }
    ui_hit(u, bx, ky, CNT_W, 22, fixed ? DH_NONE_TIP : DH_COUNTER, 0);
    ui_tip(u, fixed ? "The recorder's counter: said again when the tape has stopped"
                    : "What the recorder's counter shows now: click to type it. Copy whole tape and a click on REVIEW "
                      "rewind by it. It must count from the start of the tape: there, open and close the lid (000)");
    bx += CNT_W + 4;
    ui_key(u, bx, ky, 24, 22, "+", KEY_PLAIN, fixed, fixed ? 0 : DH_CNT_INC, 0);
    ui_tip(u, "1 more");
    bx += 24 + 4;
    ui_key(u, bx, ky, 0, 22, "At start", v->counter == 0 ? KEY_ON : KEY_PLAIN, fixed, fixed ? 0 : DH_CNT_START, 0);
    ui_tip(u, "The tape is at its start and the counter shows 000: nothing to rewind");
    const char *bl = v->running ? "Cancel copy" : "Copy whole tape";
    float kw = fminf(fmaxf(ui_key_w(u, bl), COPY_KEY_W), pr - px);
    float kx = wide ? pr - kw : px, kyy = wide ? cy - 4 : cy + 26 + 8;
    if (v->running) {
        ui_key(u, kx, kyy, kw, 30, bl, KEY_PLAIN, 0, DH_COPY, 0);
        ui_tip(u, "Stops the recorder and ends the copy; what was copied is kept for Review");
    } else {
        int off = !v->st.connected;                     /* greyed; with a dock but not ready, it says why when clicked */
        /* blocked: greyed as a plain key (a lit key would look ready); a click says why */
        ui_key(u, kx, kyy, kw, 30, bl, off || v->blocked ? KEY_PLAIN : KEY_GO, off || v->blocked != NULL, off ? 0 : DH_COPY, 0);
        if (!off) ui_tip(u, "Rewinds to the start by the Counter, starts the recording, presses PLAY and waits for the end of the side. It never presses REC");
    }
    cy += (wide ? 26 : 26 + 8 + 30) + 12;
    /* how far it is: the rewind, then the side; one bar */
    in_bar(u, px, cy, pr - px, 6, v->frac, UK(u, v->frac_k));
    cy += 6 + 8 + 8;
    /* and the one line about it, with how far in per cent */
    {
        char pc[16] = "";
        if (v->frac >= 0 && v->copy != CT_IDLE) snprintf(pc, sizeof pc, "%.0f %%", v->frac * 100);
        ui_font mf = ui_f(T_MONO, 12), bf = ui_body(u);
        float pw = pc[0] ? ui_str_w(u, mf, pc) + 12 : 0;
        if (pc[0]) ui_str_r(u, mf, pr, cy, pc, UK(u, K_TEXT));
        float lw = ui_str_fit(u, bf, px, cy, pr - px - pw, v->line, UK(u, v->line_k));
        if (v->line_more[0] && lw < pr - px - pw - 20)
            ui_str_fit(u, bf, px + lw, cy, pr - px - pw - lw, v->line_more, UK(u, K_DIM));
    }
    cy += 8 + 8;
    copy_lane(u, v, px, cy, pr - px, 40);
    ui_hit(u, px, cy, pr - px, 40, DH_NONE_TIP, 0);
    ui_tip(u, "The side as it is copied: its peaks so far, the red line where the copy is");
    cy += 40 + 14 + 10;
    /* the tiles: copying, left, rewound, the silence count, written */
    char val[5][32];
    const char *lb[5] = { "Copying", "Left", "Rewound", "Silence", "Written" };
    char sil[24];
    int as = a->set.rec_autostop_s;                    /* the auto-stop's silence (Preferences, Audio) */
    snprintf(sil, sizeof sil, "/ %d s", as >= SET_AUTOSTOP_MIN && as <= SET_AUTOSTOP_MAX ? as : REC_AUTOSTOP_S);
    const char *un[5] = { NULL, NULL, NULL, sil, "MB" };
    if (v->recorded) fmt_mmss(val[0], sizeof val[0], v->secs);
    else snprintf(val[0], sizeof val[0], DASH);
    if (v->recorded && v->total > 0) {
        char t[16];
        fmt_mmss(t, sizeof t, v->total - v->secs > 0 ? v->total - v->secs : 0);
        snprintf(val[1], sizeof val[1], "~%s", t);
    } else snprintf(val[1], sizeof val[1], DASH);
    if (v->rewound_s >= 0) fmt_mmss(val[2], sizeof val[2], v->rewound_s);
    else snprintf(val[2], sizeof val[2], DASH);
    if (v->silent_s >= 0) snprintf(val[3], sizeof val[3], "%.1f", v->silent_s);
    else {
        snprintf(val[3], sizeof val[3], DASH);
        un[3] = NULL;
    }
    if (v->written_mb >= 0) snprintf(val[4], sizeof val[4], "%.1f", v->written_mb);
    else snprintf(val[4], sizeof val[4], DASH);
    int per = pr - px < COPY_TILES_ONE_ROW ? 3 : 5;
    float tw = (pr - px - (per - 1) * 6) / per;
    for (int k = 0; k < 5; k++)
        in_tile(u, px + (k % per) * (tw + 6), cy + (k / per) * (IN_TILE_H + 6), tw, IN_TILE_H, lb[k], val[k], un[k], 0);
    ui_unclip(u);
}

/* ---- Copy to tape ---- */

#define TT_ROW 28                       /* a row of Copy to tape */
#define TT_LANE_H 14
#define TT_PANEL_H (UI_STRIP + 1 + 8 + 3 * TT_ROW + 2 + TT_LANE_H + 6 + 14 + 8)
#define TT_ROW_SMALL 25                 /* compact, where the window is short: tighter rows and no lane */
#define TT_PANEL_MIN (UI_STRIP + 1 + 4 + 3 * TT_ROW_SMALL + 2 + 14 + 4)

/* The program as a lane: lead-in, header, the silence after it, the sound, the tail; the short parts
 * at widths of their own (the header would be a sliver beside a side), the sound taking the rest.
 * What has played is solid, what is to come hatched, the red line where it is. */
static void tt_lane(ui *u, const totape_view *v, float x, float y, float w, float h)
{
    ui_rect(u, x, y, w, h, UK(u, K_ROOT));
    double rate = v->plan.rate > 0 ? v->plan.rate : TT_RATE;
    double part[5];
    if (v->plan.rate > 0) {
        part[0] = v->plan.leadin / rate;
        part[1] = v->plan.header / rate;
        part[2] = v->plan.gap / rate;
        part[3] = v->plan.audio / rate;
        part[4] = v->plan.tail / rate;
    } else {                            /* what Copy to tape would write */
        part[0] = v->leadin_s;
        part[1] = v->header ? (double)th_length(TT_RATE) / TT_RATE : 0;
        part[2] = v->header ? TT_HEADER_GAP_S : 0;
        part[3] = v->source_s > 0 ? v->source_s : 0;
        part[4] = v->tail_s;
    }
    static const float fixed[5] = { 26, 70, 10, -1, 20 };
    static const int col[5] = { K_LEDOFF, K_ACCENT, K_LEDOFF, K_WAVE, K_LEDOFF };
    static const char *const name[5] = { "lead-in", "header", "", "sound", "tail" };
    float fw = 0;
    for (int k = 0; k < 5; k++)
        if (fixed[k] > 0 && part[k] > 0) fw += fixed[k];
    float aw = w - fw - 4 * 2;
    double played = v->plan.rate > 0 ? (double)v->played / rate : -1, t0 = 0;
    float cx = x, head = -1;
    ui_font f = in_ax();
    for (int k = 0; k < 5; k++) {
        if (part[k] <= 0) continue;
        float pw = fixed[k] > 0 ? fixed[k] : (part[3] > 0 ? fmaxf(aw, 20) : 0);
        if (pw <= 0) continue;
        ui_rect(u, cx, y + 2, pw, h - 4, UK(u, col[k]));
        double t1 = t0 + part[k];
        if (played >= 0 && played < t1) {
            /* what is to come of this part: hatched */
            float from = played > t0 ? cx + (float)((played - t0) / part[k]) * pw : cx;
            ui_rect_a(u, from, y + 2, cx + pw - from, h - 4, UK(u, K_ROOT), 0.6f);
            ui_hatch(u, from, y + 2, cx + pw - from, h - 4);
            if (played >= t0) head = from;
        }
        if (name[k][0] && ui_str_w(u, f, name[k]) + 6 <= pw)
            ui_str_c(u, f, cx + pw / 2, y + h / 2.0f, name[k], k == 1 || k == 3 ? UK(u, K_ROOT) : UK(u, K_DIM));
        cx += pw + 2;
        t0 = t1;
    }
    if (played >= t0 && played > 0) head = cx - 2;
    if (head >= 0) ui_rect(u, head - 1, y, 2, h, UK(u, K_RED));
}

/* Copy to tape: three rows (what is copied | its keys; its length and the room | the level and Test 10 s;
 * the header | Write header only and Copy to tape), the program's lane and one line. */
static void draw_totape(app *a, float x, float y, float w, float h)
{
    ui *u = &a->ui;
    static totape_view v;
    totape_view_get(a, &v);
    float top = ui_panel(u, x, y, w, h, "Copy to tape", v.target);
    ui_clip(u, x + 1, top, w - 2, y + h - 1 - top);
    float px = x + 16, pr = x + w - 16, lw = ui_label_w(u, "Header") + 18;
    lw = fmaxf(lw, ui_label_w(u, "Source") + 18);
    lw = fmaxf(lw, ui_label_w(u, "Length") + 18);
    ui_font mf = ui_f(T_MONO, 12);
    int run = v.running, ask = v.asking;
    int small = h < TT_PANEL_H;                         /* compact: tighter rows, no lane */
    float row = small ? TT_ROW_SMALL : TT_ROW;
    char t[300], l1[16], l2[16];
    float cy = top + (small ? 4 : 8) + row / 2.0f;

    /* row 1: what is copied, and where it comes from */
    float kx = pr;
    float kw = ui_key_w(u, "Choose file" ELLIPSIS);
    kx -= kw;
    ui_key(u, kx, cy - 11, kw, 22, "Choose file" ELLIPSIS, KEY_PLAIN, run, run ? 0 : DH_TT_FILE, 0);
    ui_tip(u, "Copy a sound file onto the tape: WAV, FLAC, MP3, Opus or M4A");
    kw = ui_key_w(u, "From Library");
    kx -= kw + 6;
    ui_key(u, kx, cy - 11, kw, 22, "From Library", KEY_PLAIN, run, run ? 0 : DH_TT_LIBRARY, 0);
    ui_tip(u, "Copy what is chosen in the Library: the picked notes, else the chosen note (right-click a note or a "
              "tape there: Copy to tape" ELLIPSIS ")");
    ui_label(u, px, cy, "Source", UK(u, K_DIM));
    if (v.source[0]) snprintf(t, sizeof t, "%s", v.source);
    else snprintf(t, sizeof t, "nothing chosen: notes or a tape from the Library, or a file");
    ui_str_fit(u, mf, px + lw, cy, kx - 12 - px - lw, t, UK(u, v.source[0] ? K_TEXT : K_DIM));
    cy += row;

    /* row 2: how long against the room; the level to tape and its test */
    kx = pr;
    kw = ui_key_w(u, "Test 10 s");
    kx -= kw;
    int tone_ask = ask && v.mode == TTM_TONE;
    ui_key(u, kx, cy - 11, kw, 22, "Test 10 s", tone_ask ? KEY_REC : KEY_PLAIN, run || v.blocked[TTM_TONE] != NULL,
           run ? 0 : DH_TT_TEST, 0);
    ui_tip(u, v.blocked[TTM_TONE] ? v.blocked[TTM_TONE]
                                  : "Records 10 s of 1 kHz at the level to tape (press twice: REC records over the tape). "
                                    "Copy it back with Record to see the level it gives");
    kx -= 12;
    float vw = ui_str_w(u, mf, MINUS "30 dB") + 8;
    kx -= 24;
    ui_key(u, kx, cy - 11, 24, 22, "+", KEY_PLAIN, run || v.level_db >= SET_TOTAPE_LEVEL_MAX, run ? 0 : DH_TT_LEVEL_INC, 0);
    ui_tip(u, "1 dB louder onto the tape");
    kx -= vw + 4;
    ui_box(u, kx, cy - 11, vw, 22, 2, UK(u, K_WELL), UK(u, K_EDGE));
    snprintf(t, sizeof t, "%s%d dB", v.level_db < 0 ? MINUS : "", abs(v.level_db));
    ui_str_c(u, mf, kx + vw / 2, cy, t, UK(u, K_TEXT));
    ui_hit(u, kx, cy - 11, vw, 22, DH_NONE_TIP, 0);
    ui_tip(u, "Level to tape: the sound's level at the dock's DAC, which feeds the recorder's MIC jack (0 dB is about "
              "21 mV there). -6 dB suits most recorders; Test 10 s shows what it gives");
    kx -= 24 + 4;
    ui_key(u, kx, cy - 11, 24, 22, MINUS, KEY_PLAIN, run || v.level_db <= SET_TOTAPE_LEVEL_MIN, run ? 0 : DH_TT_LEVEL_DEC, 0);
    ui_tip(u, "1 dB quieter onto the tape");
    float llw = ui_label_w(u, "Level to tape");
    kx -= llw + 10;
    ui_label(u, kx, cy, "Level to tape", UK(u, K_DIM));
    ui_label(u, px, cy, "Length", UK(u, K_DIM));
    fmt_mmss(l2, sizeof l2, v.room_s);
    if (v.source_s < 0) snprintf(t, sizeof t, "measuring" ELLIPSIS);
    else if (v.source_s == 0) snprintf(t, sizeof t, DASH DOT "room %s on %s%s", l2, v.target, v.room_known ? "" : " from its start");
    else {
        fmt_mmss(l1, sizeof l1, v.program_s);
        char s1[16];
        fmt_mmss(s1, sizeof s1, v.source_s);
        snprintf(t, sizeof t, "%s" DOT "%s on the tape" DOT "room %s%s", s1, l1, l2, v.room_known ? "" : " from its start");
    }
    int over = v.source_s > 0 && v.program_s > v.room_s;
    ui_str_fit(u, mf, px + lw, cy, kx - 12 - px - lw, t, UK(u, over ? K_ORANGE : v.source_s > 0 ? K_TEXT : K_DIM));
    ui_hit(u, px, cy - 9, kx - 12 - px, 18, DH_NONE_TIP, 0);
    ui_tip(u, "The sound; what goes onto the tape with the lead-in, the header and the tail; and what is left of the "
              "side by the recorder's counter (under Copy whole tape), or the whole side when it was not said");
    cy += row;

    /* row 3: the header; Write header only and Copy to tape */
    kx = pr;
    int copy_ask = ask && v.mode == TTM_COPY;
    const char *go = run ? "Cancel" : "Copy to tape";
    kw = fmaxf(ui_key_w(u, "Copy to tape"), 150);
    kx -= kw;
    if (run) {
        ui_key(u, kx, cy - 13, kw, 26, go, KEY_PLAIN, 0, DH_TT_GO, 0);
        ui_tip(u, "Stops the sound and presses STOP");
    } else {
        int bl = v.blocked[TTM_COPY] != NULL;
        ui_key(u, kx, cy - 13, kw, 26, go, copy_ask ? KEY_REC : bl ? KEY_PLAIN : KEY_GO, bl, DH_TT_GO, 0);
        ui_tip(u, bl ? v.blocked[TTM_COPY]
                     : "Presses REC (press twice: it records over the tape), plays the lead-in, the header and the sound to "
                       "the dock, then STOP");
    }
    int hdr_ask = ask && v.mode == TTM_HEADER;
    kw = ui_key_w(u, "Write header only");
    kx -= kw + 6;
    ui_key(u, kx, cy - 11, kw, 22, "Write header only", hdr_ask ? KEY_REC : KEY_PLAIN, run || v.blocked[TTM_HEADER] != NULL,
           run ? 0 : DH_TT_HEADER_ONLY, 0);
    ui_tip(u, v.blocked[TTM_HEADER] ? v.blocked[TTM_HEADER]
                                    : "Labels the tape before use: only the header, 4.7 s (press twice: REC records over the tape)");
    ui_label(u, px, cy, "Header", UK(u, K_DIM));
    static const char *const onoff[2] = { "Off", "On" };
    float sw = ui_seg_w(u, onoff, 2, 9);
    ui_seg(u, px + lw, cy - 11, sw, 22, onoff, 2, v.header, run ? -1 : 0, run ? 0 : DH_TT_HEADER);
    ui_tip(u, "Write a tape header first: 4.7 s of tones that say the tape and side and give the exact playback "
              "speed; Record finds it when the side is copied back");
    snprintf(t, sizeof t, "%s" DOT "4.7 s", v.header_text);
    ui_str_fit(u, ui_f(T_SANS, 11.5f), px + lw + sw + 10, cy, kx - 12 - (px + lw + sw + 10), t,
               UK(u, v.header ? K_TEXT : K_DIM));
    cy += row / 2.0f + 2;

    /* the program and where it is */
    if (!small) {
        tt_lane(u, &v, px, cy, pr - px, TT_LANE_H);
        ui_hit(u, px, cy, pr - px, TT_LANE_H, DH_NONE_TIP, 0);
        ui_tip(u, "What is written: the lead-in after REC, the header, the sound, the tail before STOP; the red line where it is");
        cy += TT_LANE_H + 6;
    }
    cy += 7;
    char pc[16] = "";
    if (v.frac >= 0) snprintf(pc, sizeof pc, "%.0f %%", v.frac * 100);
    float pw = pc[0] ? ui_str_w(u, mf, pc) + 12 : 0;
    if (pc[0]) ui_str_r(u, mf, pr, cy, pc, UK(u, K_TEXT));
    /* at the right, before the per cent: whatever else the computer sends to the dock's output is recorded too */
    const char *warn = "other sound sent to the dock is recorded too";
    ui_font hf = ui_f(T_SANS, 11);
    float ww = ui_str_w(u, hf, warn), room = pr - px - pw;
    float linew = ui_str_w(u, ui_body(u), v.line);
    if (linew + 24 + ww <= room) {
        ui_str_r(u, hf, pr - pw, cy, warn, UK(u, K_ORANGE));
        ui_hit(u, pr - pw - ww, cy - 8, ww, 16, DH_NONE_TIP, 0);
        ui_tip(u, "Tapes' own sound is held off while it writes (nothing plays, Listen is off), but if the dock is the "
                  "computer's sound output, other programs' sounds and the system's alerts reach the tape too");
        room -= ww + 24;
    }
    ui_str_fit(u, ui_body(u), px, cy, room, v.line, UK(u, v.line_k));
    if (run || ask) app_wake_in(a, 200);
    ui_unclip(u);
}

/* A label and its value, one row of the Dock panel. */
static void kv_row(ui *u, float px, float lw, float pw, float cy, const char *label, const char *value, uint32_t c)
{
    ui_str(u, ui_f(T_SANS, 11.5f), px, cy, label, UK(u, K_DIM));
    ui_str_fit(u, ui_f(T_MONO, 12), px + lw, cy, pw - lw, value, c);
}

#define LINE_H 15                       /* a line of the small text */
#define HINT "Plug the dock into the recorder's REMOTE jack and its USB port into this computer: it is " \
             "found by itself. If it is not, start Tapes with --dock-port " PORT_EXAMPLE "."
#define HINT_OFF "Connect automatically is off (Preferences, Dock): plug the dock into the recorder's REMOTE " \
                 "jack and its USB port into this computer, then press Search."

/* Not looking by itself (Connect automatically off, Search not pressed yet). */
static int waiting(const record_dock_view *v) { return v->searching && !v->looking && !v->st.connected; }

static const char *hint_of(const app *a, const record_dock_view *v)
{
    (void)a;
    return waiting(v) ? HINT_OFF : HINT;
}

static const char *looked_in(const app *a, const record_dock_view *v)
{
    (void)a;
    if (v->st.paused) return v->st.paused_why[0] ? v->st.paused_why : "nowhere: paused";
    if (waiting(v)) return "nowhere yet: Connect automatically is off";
    return v->looking ? (v->st.searched[0] ? v->st.searched : "no port") : "nowhere";
}

static float label_col(ui *u) { return fmaxf(ui_str_w(u, ui_f(T_SANS, 11.5f), "Last error"), ui_str_w(u, ui_f(T_SANS, 11.5f), "Looked in")) + 14; }

/* Lines of text wrapped to w (at most max). */
static int lines_of(ui *u, const char *text, float w, int max)
{
    ui_span sp[8];
    int n = ui_wrap(u, ui_f(T_SANS, 11), text, w, sp, 8);
    return n < 1 ? 1 : n > max ? max : n;
}

/* The heights of the Dock panel's parts at width pw (inside): the state, the link, the hint without a
 * dock (how to connect one), the level with its history. */
static float status_h(app *a, const record_dock_view *v, float pw)
{
    ui *u = &a->ui;
    return 10 + 26 + 5 * 21 + (lines_of(u, looked_in(a, v), pw - label_col(u), 2) - 1) * LINE_H + 6;
}
#define LINK_H (10 + 18 + 46 + 3 * 21 + 6)
static float hint_h(app *a, const record_dock_view *v, float pw)
{
    return v->st.connected ? 0 : 4 + lines_of(&a->ui, hint_of(a, v), pw, 5) * LINE_H + 4;
}
#define HIST_H 70                       /* the level's last 2 minutes */
#define LEVEL_H (10 + 20 + 14 + 3 + 12 + 8 + HIST_H + 18)
/* three columns from this inside width; below, the state and the link side by side over the level */
#define DOCK_THREE_COLS 1060

/* The Dock panel's columns at width w: their widths, and where the second and third start (from the
 * inside left edge). split (from the panel's left edge) is where the rows below divide, 0 when they do
 * not: the column border nearest to it is put there, so the borders line up down the view. */
typedef struct {
    int three;
    float c1, c2, c3, x2, x3;
} dock_cols;

static void cols_of(float w, float split, dock_cols *k)
{
    float pw = w - 28;
    k->three = pw >= DOCK_THREE_COLS;
    if (k->three) {
        float c1 = (pw - 56) / 3.4f, c2 = c1 * 1.15f, c3 = pw - 56 - c1 - c2;
        if (split > 0) {
            float l = split - 28, r = w - split - 28;  /* the state and the link | the level */
            float a1 = (l - 28) / 2.15f;
            if (r >= 250 && a1 >= 220) {
                c1 = a1;
                c2 = a1 * 1.15f;
                c3 = r;
            }
        }
        k->c1 = c1;
        k->c2 = c2;
        k->c3 = c3;
        k->x2 = c1 + 28;
        k->x3 = c1 + c2 + 56;
    } else {
        float c1 = (pw - 28) / 2, c2 = c1;
        if (split > 0) {
            float l = split - 28, r = w - split - 28;  /* the state | the link */
            if (l >= 220 && r >= 250) {
                c1 = l;
                c2 = r;
            }
        }
        k->c1 = c1;
        k->c2 = c2;
        k->c3 = pw;
        k->x2 = c1 + 28;
        k->x3 = 0;
    }
}

/* The Dock panel's height for width w, with the level's history as high as it can be. */
static float dock_h(app *a, const record_dock_view *v, float w, float split)
{
    float pw = w - 28;
    dock_cols k;
    cols_of(w, split, &k);
    if (k.three) return HEAD_H + 1 + fmaxf(fmaxf(status_h(a, v, k.c1), LINK_H), LEVEL_H) + hint_h(a, v, pw) + 6;
    return HEAD_H + 1 + fmaxf(status_h(a, v, k.c1), LINK_H) + hint_h(a, v, pw) + 1 + LEVEL_H + 6;
}

/* The input level the dock measures: a label and the held peak, the meter, its scale, and its last
 * 2 minutes. */
static void draw_level(app *a, dockscreen *s, const record_dock_view *v, float px, float cy, float pw, float hist_h)
{
    ui *u = &a->ui;
    const dock_status *d = &v->st;
    int conn = d->connected, live = conn && d->has_level;
    Uint64 now = SDL_GetTicks();
    if (live && (d->level_db >= s->hold_db || now - s->hold_at > HOLD_MS)) {
        s->hold_db = d->level_db;
        s->hold_at = now;
    }
    if (!live) s->hold_db = -200;
    ui_font lab = { T_SEMI, 0, 11.5f, 0.02f };
    float tw = ui_str(u, lab, px, cy + 8, "Input at the dock", UK(u, K_TEXT));
    char val[48];
    uint32_t vc = UK(u, K_TEXT);
    if (live) {
        snprintf(val, sizeof val, "%s%.1f dB", s->hold_db < -0.05f ? MINUS : "", fabsf(s->hold_db));
        if (s->hold_db > REC_LIMIT_DB) vc = UK(u, K_RED);
    } else {
        snprintf(val, sizeof val, "%s", conn && d->level_unsupported ? "not reported by this firmware" : DASH);
        vc = UK(u, K_DIM);
    }
    ui_font vf = live ? ui_f(T_MONO, 18) : ui_f(T_SANS, 11);
    float vw = fminf(ui_str_w(u, vf, val), pw - tw - 12);
    ui_str_fit(u, vf, px + pw - vw, cy + 8, vw, val, vc);
    cy += 20;
    float lv = live ? (d->level_db - REC_METER_MIN) / -REC_METER_MIN : 0;
    float hd = live ? (s->hold_db - REC_METER_MIN) / -REC_METER_MIN : -1;
    ui_meter_h(u, px, cy, pw, 14, lv < 0 ? 0 : lv, -1, hd);
    if (!live) ui_rect_a(u, px, cy, pw, 14, UK(u, K_PANEL), 0.45f);
    ui_hit(u, px, cy, pw, 14, DH_NONE_TIP, 0);
    ui_tip(u, "The peak the dock measures at its input, four times a second, before the sound reaches this computer. Peaks between " MINUS "24 and " MINUS "4 dB are good for a tape");
    ui_font tf = in_ax();
    const char *sc[5] = { MINUS "48", MINUS "36", MINUS "24", MINUS "12", "0 dB" };
    for (int k = 0; k < 5; k++) {
        float fx = px + pw * k / 4;
        if (k == 0) ui_str(u, tf, fx, cy + 14 + 3 + 6, sc[k], UK(u, K_FAINT));
        else if (k == 4) ui_str_r(u, tf, fx, cy + 14 + 3 + 6, sc[k], UK(u, K_FAINT));
        else ui_str_c(u, tf, fx, cy + 14 + 3 + 6, sc[k], UK(u, K_FAINT));
    }
    cy += 14 + 3 + 12 + 8;
    if (hist_h <= 0) {                          /* no room for it (a small window's tab) */
        if (live) app_wake_in(a, 250);
        return;
    }
    /* the last 2 minutes of it */
    static float lvq[DOCK_LV_N];
    int have = conn ? dock_tring_get(&d->lv, d->at_ms, 0, lvq, DOCK_LV_N) : 0;
    float pk = -200, fl = -200;
    if (have) {
        static float srt[DOCK_LV_N];
        int n = 0;
        for (int i = 0; i < DOCK_LV_N; i++) {
            if (isnan(lvq[i])) lvq[i] = -200;
            else srt[n++] = lvq[i];
            if (lvq[i] > pk) pk = lvq[i];
        }
        for (int i = 1; i < n; i++)
            for (int j = i; j > 0 && srt[j - 1] > srt[j]; j--) {
                float t = srt[j];
                srt[j] = srt[j - 1];
                srt[j - 1] = t;
            }
        fl = srt[(int)(0.1 * (n - 1) + 0.5)];
        /* a quarter second whose reading came late (up to four in a row, between two that came)
         * is drawn at the level before it, not as a drop to the floor */
        for (int i = 1; i < DOCK_LV_N; i++) {
            if (lvq[i] > IN_NONE || lvq[i - 1] <= IN_NONE) continue;
            int j = i;
            while (j < DOCK_LV_N && lvq[j] <= IN_NONE) j++;
            if (j < DOCK_LV_N && j - i <= 4)
                for (int k = i; k < j; k++) lvq[k] = lvq[i - 1];
            i = j;
        }
    }
    in_hist g = { .pk = have ? lvq : NULL, .n = DOCK_LV_N, .lo = -60, .hi = 0, .limit_db = -200, .hiss_db = -200,
                  .axis = 1 };
    in_history(u, px - 4, cy, pw + 4, hist_h, &g);
    ui_hit(u, px + IN_AX_W, cy, pw - IN_AX_W, hist_h, DH_NONE_TIP, 0);
    ui_tip(u, "What the dock measured over the last 2 minutes, the highest of each quarter second (only while this view shows)");
    cy += hist_h + 10;
    ui_font cf = in_cap();
    ui_str(u, cf, px + IN_AX_W - 4, cy, "last 2 min", UK(u, K_DIM));
    if (have) {
        char p1[16], p2[16], t[64];
        in_db(p1, sizeof p1, pk, 1);
        in_db(p2, sizeof p2, fl, 1);
        snprintf(t, sizeof t, "peak %s" DOT "floor %s dB", p1, p2);
        ui_str_r(u, cf, px + pw, cy, t, UK(u, K_DIM));
    }
    if (live) app_wake_in(a, 250);              /* the meter and its history move */
}

/* The dock's sound: its recording device there or not, and whether Record uses it (Use it when Record
 * uses another). The USB socket that carries the keys carries the sound too. */
static void draw_sound(app *a, const record_dock_view *v, float px, float lw, float pw, float cy)
{
    ui *u = &a->ui;
    char t[800], other[300];
    uint32_t c = UK(u, K_TEXT);
    int use = 0;
    if (a->input_dock < 0) {
        snprintf(t, sizeof t, "not found: is the dock's USB socket plugged in?");
        c = UK(u, K_DIM);
    } else if (a->input_on_dock) {
        snprintf(t, sizeof t, DOCKNAME DOT "in use by Record");
    } else if (a->input_dock_wait) {
        snprintf(t, sizeof t, DOCKNAME DOT "Record takes it %s",
                 app_recording(a) || v->running ? "after the recording" : "when Listen stops");
        c = UK(u, K_ORANGE);
    } else {
        input_value(a, other, sizeof other);
        snprintf(t, sizeof t, DOCKNAME DOT "there, Record uses %s", other);
        use = 1;
    }
    ui_str(u, ui_f(T_SANS, 11.5f), px, cy, "Sound", UK(u, K_DIM));
    float kw = use ? ui_key_w(u, "Use it") : 0;
    ui_str_fit(u, ui_f(T_MONO, 12), px + lw, cy, pw - lw - (use ? kw + 6 : 0), t, c);
    if (use) snprintf(t, sizeof t, "The dock's sound is the recording device %s (its name in this computer's list); "
                                   "Record uses %s, chosen by hand. Use it makes the dock's sound Record's input again",
                      a->input_dock_raw, other);
    else if (a->input_dock >= 0) snprintf(t, sizeof t, "The dock's sound is the recording device %s (its name in this "
                                                       "computer's list)", a->input_dock_raw);
    else snprintf(t, sizeof t, "The dock's sound is not in this computer's list of recording devices: the dock's USB "
                               "socket carries the sound and the keys (the COM socket only updates the firmware)");
    ui_hit(u, px, cy - 9, pw - (use ? kw + 6 : 0), 18, DH_NONE_TIP, 0);
    ui_tip(u, t);
    if (use) {
        int rec = app_recording(a);
        ui_key(u, px + pw - kw, cy - 9, kw, 18, "Use it", KEY_PLAIN, rec, rec ? DH_NONE_TIP : DH_SOUND_USE, 0);
        ui_tip(u, rec ? "Not while recording" : "Record takes the dock's sound as its input");
    }
}

/* Connected or not (and for how long), the port, the firmware, the dock's sound, the last error, where
 * it looked. */
static void draw_status(app *a, const record_dock_view *v, float px, float cy, float pw)
{
    ui *u = &a->ui;
    const dock_status *d = &v->st;
    int conn = d->connected;
    ui_led(u, px, cy + 10, conn, UK(u, K_GREEN), 1);
    float nw = ui_str(u, ui_f(T_SEMI, 13), px + 14, cy + 10, conn ? "Connected" : d->paused ? "Paused" : "No dock",
                      conn ? UK(u, K_TEXT) : d->paused ? UK(u, K_ORANGE) : UK(u, K_DIM));
    if (conn && d->connected_ms > 0) {
        char t[48], ago[24];
        double secs = (double)(d->at_ms - d->connected_ms) / 1000;
        if (secs < 60) snprintf(ago, sizeof ago, "%.0f s", secs);
        else if (secs < 3600) snprintf(ago, sizeof ago, "%.0f min", floor(secs / 60));
        else snprintf(ago, sizeof ago, "%.0f h %02.0f min", floor(secs / 3600), floor(fmod(secs, 3600) / 60));
        snprintf(t, sizeof t, DOT "for %s", ago);
        ui_str_fit(u, ui_f(T_SANS, 11.5f), px + 14 + nw, cy + 10, pw - 14 - nw, t, UK(u, K_DIM));
    }
    cy += 26 + 10;
    float lw = label_col(u);
    kv_row(u, px, lw, pw, cy, "Port", conn ? d->port : DASH, conn ? UK(u, K_TEXT) : UK(u, K_DIM));
    if (conn) {
        ui_hit(u, px, cy - 9, pw, 18, DH_NONE_TIP, 0);
        ui_tip(u, d->port);
    }
    cy += 21;
    kv_row(u, px, lw, pw, cy, "Firmware", conn && d->version[0] ? d->version : DASH, conn ? UK(u, K_TEXT) : UK(u, K_DIM));
    cy += 21;
    draw_sound(a, v, px, lw, pw, cy);
    cy += 21;
    int now_err = d->error[0] && !strcmp(d->error, d->last_error);
    kv_row(u, px, lw, pw, cy, "Last error", d->last_error[0] ? d->last_error : DASH, now_err ? UK(u, K_RED) : UK(u, K_DIM));
    if (d->last_error[0]) {
        ui_hit(u, px, cy - 9, pw, 18, DH_NONE_TIP, 0);
        ui_tip(u, d->last_error);
    }
    cy += 21;
    ui_str(u, ui_f(T_SANS, 11.5f), px, cy, "Looked in", UK(u, K_DIM));
    ui_font f = ui_f(T_SANS, 11);
    const char *where = looked_in(a, v);
    ui_span sp[8];
    int all = ui_wrap(u, f, where, pw - lw, sp, 8), nl = all > 2 ? 2 : all;
    for (int l = 0; l < nl; l++) {
        if (l == nl - 1 && all > nl) ui_str_fit(u, f, px + lw, cy + l * LINE_H, pw - lw, where + sp[l].start, UK(u, K_TEXT));
        else ui_strn(u, f, px + lw, cy + l * LINE_H, where + sp[l].start, sp[l].len, UK(u, K_TEXT));
    }
    if (all > nl) {
        ui_hit(u, px, cy - 9, pw, nl * LINE_H + 4, DH_NONE_TIP, 0);
        ui_tip(u, where);
    }
}

/* The link, as Tapes measures it: the reply time now with its last 2 minutes, the keepalive, the
 * commands and what became of them, the level polls. */
static void draw_link(app *a, const record_dock_view *v, float px, float cy, float pw)
{
    ui *u = &a->ui;
    const dock_status *d = &v->st;
    int conn = d->connected;
    ui_font lab = { T_SEMI, 0, 11.5f, 0.02f };
    ui_str(u, lab, px, cy + 8, "Link", UK(u, K_TEXT));
    ui_str_r(u, in_cap(), px + pw, cy + 8, "measured by Tapes", UK(u, K_DIM));
    cy += 18 + 6;
    /* the reply time: now, big; its 2 minutes as a sparkline; the average and the highest */
    static float rt[DOCK_RT_SECS];
    float mean = 0, mx = 0;
    int have = conn ? dock_tring_get(&d->rt, d->at_ms, 1, rt, DOCK_RT_SECS) : 0;
    int cnt = conn ? dock_tring_stats(&d->rt, d->at_ms, DOCK_RT_SECS, &mean, &mx) : 0;
    ui_str(u, ui_f(T_SANS, 9.5f), px, cy + 4, "REPLY TIME", UK(u, K_FAINT));
    char now_t[16];
    if (conn && d->reply_ms >= 0) snprintf(now_t, sizeof now_t, "%d", d->reply_ms);
    else snprintf(now_t, sizeof now_t, DASH);
    float nw = ui_str(u, ui_f(T_MONO, 20), px, cy + 22, now_t, UK(u, K_TEXT));
    ui_str(u, ui_f(T_SANS, 10.5f), px + nw + 4, cy + 24, "ms", UK(u, K_DIM));
    float sx = px + 72, sw = pw - 72;
    if (have) {
        float hi = fmaxf(10, mx * 1.2f);
        in_spark(u, sx, cy, sw, 22, rt, DOCK_RT_SECS, 0, hi, in_cyan(u));
    } else {
        ui_rect_a(u, sx, cy + 21, sw, 1, 0xFFFFFF, 0.08f);
    }
    ui_hit(u, sx, cy, sw, 30, DH_NONE_TIP, 0);
    ui_tip(u, "The time from a command to its answer, per second over the last 2 minutes (every exchange: keys, PING, STATE?, LEVEL?)");
    ui_font cf = in_cap();
    ui_str(u, cf, sx, cy + 34, "2 min ago", UK(u, K_FAINT));
    char st[48];
    if (cnt) snprintf(st, sizeof st, "avg %.0f" DOT "max %.0f ms", mean, mx);
    else snprintf(st, sizeof st, "avg " DASH DOT "max " DASH);
    ui_str_r(u, ui_f(T_MONO, 11), px + pw, cy + 34, st, UK(u, K_DIM));
    cy += 46 + 8;
    float lw = 90;
    char t[96];
    /* the keepalive */
    if (conn) {
        double since = d->last_reply_ms ? (double)(d->at_ms - d->last_reply_ms) / 1000 : -1;
        if (since >= 0) snprintf(t, sizeof t, "PING every %.1f s" DOT "last answer %.1f s ago", d->keepalive_ms / 1000.0, since);
        else snprintf(t, sizeof t, "PING every %.1f s", d->keepalive_ms / 1000.0);
        if (ui_str_w(u, ui_f(T_MONO, 11.5f), t) > pw - 76 && since >= 0)
            snprintf(t, sizeof t, "every %.1f s" DOT "%.1f s ago", d->keepalive_ms / 1000.0, since);
    } else snprintf(t, sizeof t, DASH);
    kv_row(u, px, lw, pw, cy, "Keepalive", "", 0);
    ui_str_r(u, ui_f(T_MONO, 11.5f), px + pw, cy, t, conn ? UK(u, K_TEXT) : UK(u, K_DIM));
    ui_hit(u, px, cy - 9, pw, 18, DH_NONE_TIP, 0);
    ui_tip(u, "While a key is held on the recorder the dock wants to hear from Tapes: a PING every 1.5 s (when all is stopped, a STATE? every 3 s)");
    cy += 21;
    /* the commands */
    long sent = d->issued_seq, done = d->done_seq;
    ui_str(u, ui_f(T_SANS, 11.5f), px, cy, "Commands", UK(u, K_DIM));
    {
        ui_font mf = ui_f(T_MONO, 11.5f);
        char a1[32], a2[32], a3[32];
        snprintf(a1, sizeof a1, "%ld sent" DOT, sent);
        snprintf(a2, sizeof a2, "%ld done" DOT, done);
        /* the keys in the log that got no right answer */
        long nf = 0;
        for (int i = 0; i < dock_log_count(&d->log); i++) {
            const dock_log_line *e = dock_log_at(&d->log, i);
            if (e->kind == DL_CMD && !e->ok && strcmp(e->what, "PING") && strcmp(e->what, "STATE?") && strcmp(e->what, "LEVEL?"))
                nf++;
        }
        snprintf(a3, sizeof a3, "%ld failed", nf);
        float r = px + pw;
        if (conn || sent) {
            r -= ui_str_w(u, mf, a3);
            ui_str(u, mf, r, cy, a3, nf ? UK(u, K_RED) : UK(u, K_GREEN));
            r -= ui_str_w(u, mf, a2);
            ui_str(u, mf, r, cy, a2, UK(u, K_TEXT));
            r -= ui_str_w(u, mf, a1);
            ui_str(u, mf, r, cy, a1, UK(u, K_TEXT));
        } else ui_str_r(u, mf, r, cy, DASH, UK(u, K_DIM));
        ui_hit(u, px, cy - 9, pw, 18, DH_NONE_TIP, 0);
        ui_tip(u, "The keys sent to the dock since Tapes started, how many it has dealt with, and how many of those in the log got no right answer");
    }
    cy += 21;
    /* the level polls */
    if (conn && d->level_asked) snprintf(t, sizeof t, "5" "\xC3\x97" " a second" DOT "%ld unanswered", d->level_missed);
    else if (conn && d->level_unsupported) snprintf(t, sizeof t, "not in this firmware");
    else snprintf(t, sizeof t, conn ? "only while this view shows" : DASH);
    ui_str(u, ui_f(T_SANS, 11.5f), px, cy, "Level asked", UK(u, K_DIM));
    ui_str_r(u, ui_f(T_MONO, 11.5f), px + pw, cy, t, conn ? UK(u, K_TEXT) : UK(u, K_DIM));
}

/* Without a dock: how to connect one, from cy (hint_h high). */
static void draw_hint(app *a, const record_dock_view *v, float px, float cy, float pw)
{
    ui *u = &a->ui;
    ui_font f = ui_f(T_SANS, 11);
    const char *hint = hint_of(a, v);
    ui_span sp[8];
    int all = ui_wrap(u, f, hint, pw, sp, 8), nl = all > 5 ? 5 : all;
    for (int l = 0; l < nl; l++) ui_strn(u, f, px, cy + 4 + 7 + l * LINE_H, hint + sp[l].start, sp[l].len, UK(u, K_TEXT));
}

/* h: the room there is; when it is less than the panel needs (a small window's tab), the level's
 * history gets lower, and goes when it would be too low to read. */
static void draw_dock(app *a, dockscreen *s, const record_dock_view *v, float x, float y, float w, float h, float split)
{
    ui *u = &a->ui;
    float top = ui_panel_strip(u, x, y, w, h, "Dock", NULL, HEAD_H);
    draw_head(a, v, x, y, w);
    float px = x + 14, pw = w - 28;
    float hist = HIST_H - fmaxf(0, dock_h(a, v, w, split) - h);
    if (hist < 30) hist = 0;
    dock_cols k;
    cols_of(w, split, &k);
    ui_clip(u, x + 1, top, w - 2, y + h - 1 - top);
    if (k.three) {
        /* the state, the link, the level; without a dock, how to connect one under them */
        float colh = fmaxf(fmaxf(status_h(a, v, k.c1), LINK_H), LEVEL_H - (HIST_H - hist) - (hist ? 0 : 18));
        draw_status(a, v, px, top + 8, k.c1);
        ui_rect(u, px + k.x2 - 14, top, 1, colh, UK(u, K_ROWLINE));
        draw_link(a, v, px + k.x2, top + 8, k.c2);
        ui_rect(u, px + k.x3 - 14, top, 1, colh, UK(u, K_ROWLINE));
        draw_level(a, s, v, px + k.x3, top + 8, k.c3, hist);
        if (!v->st.connected) draw_hint(a, v, px, top + colh, pw);
    } else {
        float rowh = fmaxf(status_h(a, v, k.c1), LINK_H);
        draw_status(a, v, px, top + 8, k.c1);
        ui_rect(u, px + k.x2 - 14, top, 1, rowh, UK(u, K_ROWLINE));
        draw_link(a, v, px + k.x2, top + 8, k.c2);
        float cy = top + rowh;
        if (!v->st.connected) draw_hint(a, v, px, cy, pw);
        cy += hint_h(a, v, pw);
        ui_rect(u, x + 1, cy, w - 2, 1, UK(u, K_ROWLINE));
        draw_level(a, s, v, px, cy + 8, pw, hist);
    }
    ui_unclip(u);
}

/* One row of On the recorder: a label and a segmented switch. */
static void sw_row(ui *u, float px, float pw, float lw, float cy, const char *label, const char *const *cells, int n,
                   int sel, int dim, int id, const char *tip)
{
    ui_str_fit(u, ui_f(T_SANS, 12), px, cy + 12, lw - 2, label, UK(u, K_KEYTEXT));
    ui_seg(u, px + lw, cy, pw - lw, 24, cells, n, sel, dim, id);
    if (tip && id) ui_tip(u, tip);
}

static void draw_recorder(app *a, const record_dock_view *v, float x, float y, float w, float h)
{
    ui *u = &a->ui;
    float top = ui_panel(u, x, y, w, h, "On the recorder", v->locked ? "recording" : NULL);
    float px = x + 10, pw = w - 20, cy = top + 10;
    float lw = ui_str_w(u, ui_f(T_SANS, 12), "MAN " DOT " REMOTE") + 12;
    if (pw - lw < 112) lw = pw - 112;
    int lk = v->locked ? -1 : 0;
    static const char *const cass[3] = { "30", "60", "90 min" };
    sw_row(u, px, pw, lw, cy, "Cassette", cass, 3, v->cassette, lk, v->locked ? 0 : DH_CASSETTE,
           "The cassette in the recorder: sets how long a side is, and the largest Counter it can have");
    cy += ROW_H;
    static const char *const speeds[2] = { "2.4 cm/s", "1.2" };
    sw_row(u, px, pw, lw, cy, "Speed switch", speeds, 2, v->st.connected && !v->speed_said ? -1 : v->speed, lk,
           v->locked ? 0 : DH_SPEED, "The recorder's speed switch, chosen once for the tape: Copy whole tape needs it");
    cy += ROW_H;
    static const char *const ar[2] = { "Off", "On" };
    sw_row(u, px, pw, lw, cy, "Auto reverse", ar, 2, v->autorev - 1, 0, DH_AUTOREV, record_autorev_tip(a));
    cy += ROW_H;
    static const char *const rm[2] = { "MAN", "REMOTE" };
    sw_row(u, px, pw, lw, cy, "MAN " DOT " REMOTE", rm, 2, v->remote, 0, DH_REMOTE,
           "The recorder's MAN" DOT "REMOTE switch must be on REMOTE for the dock's keys to work. The dock cannot move it.");
    cy += ROW_H;
    ui_str_fit(u, ui_f(T_SANS, 11), px, cy + 3 + 7, pw, "Set these on the L400 itself; the dock cannot.", UK(u, K_DIM));
    cy += 14 + 10;
    ui_rect(u, x + 1, cy, w - 2, 1, UK(u, K_ROWLINE));
    cy += 6 + 9;
    /* what follows from them: a side, the full rewind, whether side B follows */
    char t[96], m[16];
    double side = v->cass_minutes * 60.0 * (v->speed ? 2 : 1);
    fmt_mmss(m, sizeof m, side);
    snprintf(t, sizeof t, "%s at %s cm/s", m, v->speed ? "1.2" : "2.4");
    in_row(u, px, cy, pw, "One side", t, 0);
    cy += 19;
    fmt_mmss(m, sizeof m, v->auto_rewind_s);
    snprintf(t, sizeof t, "about %s for this cassette", m);
    in_row(u, px, cy, pw, "Full rewind", t, 0);
    cy += 19;
    snprintf(t, sizeof t, "%s", v->autorev == 2 ? "yes (auto reverse on)" : v->autorev == 1 ? "no (auto reverse off)" : DASH " (auto reverse not said)");
    in_row(u, px, cy, pw, "Side B after A", t, 0);
}
#define REC_PANEL_H (UI_STRIP + 1 + 10 + 4 * ROW_H + 14 + 10 + 6 + 3 * 19 + 10)

/* ---- the dock log ---- */

static void draw_log(app *a, dockscreen *s, const record_dock_view *v, float x, float y, float w, float h)
{
    ui *u = &a->ui;
    const dock_status *d = &v->st;
    float top = ui_panel(u, x, y, w, h, "Dock log", NULL);
    {
        const ui_theme *t = u->t;
        ui_font tf = { (uint8_t)(t->strip_semi ? T_SEMI : T_SANS), 1, t->strip_px, t->strip_ls };
        float ax = x + 10 + ui_str_w(u, tf, "Dock log") + 10, cy = y + UI_STRIP / 2.0f + 0.5f;
        float rw = ui_str_w(u, in_cap(), "PING, STATE? and LEVEL? folded");
        int room = ax + ui_str_w(u, in_cap(), "what Tapes sent and what the dock answered") + 16 + rw < x + w - 10;
        if (room) ui_str(u, in_cap(), ax, cy, "what Tapes sent and what the dock answered", UK(u, K_DIM));
        if (ax + rw + 10 < x + w - 10) ui_str_r(u, in_cap(), x + w - 10, cy, "PING, STATE? and LEVEL? folded", UK(u, K_DIM));
    }
    ui_clip(u, x + 1, top, w - 2, y + h - 1 - top);
    ui_font mf = ui_f(T_MONO, 12), sf = ui_f(T_MONO, 11.5f);
    float px = x + 10, pw = w - 20, rh = 19;
    int short_t = pw < 640;                     /* narrow: the times without their milliseconds */
    float c_time = ui_str_w(u, sf, short_t ? "00:00:00" : "00:00:00.000") + 10, c_mark = 18, c_what = fminf(170, pw * 0.22f),
          c_ms = 50;
    if (!short_t) c_time = fmaxf(c_time, ui_str_w(u, sf, "00:00:00 " MINUS " now") + 10);
    float x_mark = px + c_time, x_what = x_mark + c_mark, x_text = x_what + c_what + 8, x_ms = px + pw;
    float text_w = x_ms - c_ms - x_text;
    /* the lines: the log, then the polls folded into one line each */
    enum { MAXR = DOCK_LOG_N + 3 };
    int n = dock_log_count(&d->log);
    int nf = (d->f_ping.count > 0) + (d->f_level.count > 0) + (d->f_state.count > 0);
    int fit = (int)((y + h - 8 - (top + 6)) / rh);
    if (fit < 1) fit = 1;
    int total = n + nf;
    /* scrolled back: the lines shown stay put as new ones come in (until they leave the ring) */
    if (s->log_back > 0 && d->log.n > s->log_seen) s->log_back += (int)(d->log.n - s->log_seen);
    s->log_seen = d->log.n;
    if (s->log_back > total - fit) s->log_back = total - fit;
    if (s->log_back < 0) s->log_back = 0;
    memcpy(s->r_log, (float[4]){ x, top, w, y + h - top }, sizeof s->r_log);
    int first = total > fit ? total - fit - s->log_back : 0;
    float cy = top + 6 + rh / 2;
    if (!total) ui_str(u, in_cap(), px, cy, v->st.connected ? "nothing yet" : "no dock connected", UK(u, K_DIM));
    for (int r = first; r < total && r < MAXR + first; r++) {
        char t1[32], ms[16] = "";
        if (r < n) {
            const dock_log_line *e = dock_log_at(&d->log, r);
            fmt_wall(t1, sizeof t1, e->wall, !short_t);
            ui_str(u, sf, px, cy, t1, UK(u, K_FAINT));
            int ev = e->kind == DL_EVENT;
            if (ev) ui_str_c(u, mf, x_mark + 6, cy, DOT + 1, UK(u, K_DIM));
            else ui_str_c(u, mf, x_mark + 6, cy, "\xE2\x86\x92", in_cyan(u));
            ui_str_fit(u, mf, x_what, cy, c_what, e->what, ev ? UK(u, K_DIM) : UK(u, K_TEXT));
            int bad = !ev && !e->ok, warn = ev && !strncmp(e->text, "not sent", 8);
            uint32_t tc = bad || warn ? UK(u, K_RED) : ev ? UK(u, K_DIM) : UK(u, K_TEXT);
            ui_str_fit(u, mf, x_text, cy, text_w, e->text, tc);
            if (e->ms >= 0) snprintf(ms, sizeof ms, "%d ms", e->ms);
        } else {
            /* a poll folded: from its first time to now, how often, what it says */
            int k = r - n, which = -1;
            for (int q = 0, seen = 0; q < 3; q++) {
                long c = q == 0 ? d->f_ping.count : q == 1 ? d->f_level.count : d->f_state.count;
                if (c > 0 && seen++ == k) { which = q; break; }
            }
            const dock_fold *f = which == 0 ? &d->f_ping : which == 1 ? &d->f_level : &d->f_state;
            const char *nm = which == 0 ? "PING" : which == 1 ? "LEVEL?" : "STATE?";
            char t2[24], wb[48], tx[128];
            fmt_wall(t2, sizeof t2, f->first, 0);
            if (short_t) snprintf(t1, sizeof t1, "%s", t2);
            else snprintf(t1, sizeof t1, "%s " MINUS " now", t2);
            ui_str(u, sf, px, cy, t1, UK(u, K_FAINT));
            ui_str_c(u, mf, x_mark + 6, cy, "\xE2\x8B\xAF", in_cyan(u));
            snprintf(wb, sizeof wb, "%s " "\xC3\x97" "%ld", nm, f->count);
            ui_str_fit(u, mf, x_what, cy, c_what, wb, UK(u, K_TEXT));
            if (which == 0) {
                if (f->answered == f->count) snprintf(tx, sizeof tx, "all answered" DOT "%d" "\xE2\x80\x93" "%d ms", f->min_ms, f->max_ms);
                else snprintf(tx, sizeof tx, "%ld not answered" DOT "%d" "\xE2\x80\x93" "%d ms", f->count - f->answered, f->min_ms, f->max_ms);
            } else {
                snprintf(tx, sizeof tx, "last %s", f->answered ? f->last_text : DASH);
            }
            ui_str_fit(u, mf, x_text, cy, text_w, tx, f->answered < f->count && which == 0 ? UK(u, K_ORANGE) : UK(u, K_TEXT));
            if (f->answered && which != 0) snprintf(ms, sizeof ms, "%d ms", f->last_ms);
        }
        if (ms[0]) ui_str_r(u, mf, x_ms, cy, ms, UK(u, K_DIM));
        cy += rh;
    }
    ui_unclip(u);
}

/* ---- the level at the dock against the recording ---- */

/* A colour's everyday name ("orange", "blue"), by its hue. */
static void colour_name(uint32_t rgb, char *out, size_t cap)
{
    float r = (float)((rgb >> 16) & 255) / 255, g = (float)((rgb >> 8) & 255) / 255, b = (float)(rgb & 255) / 255;
    float mx = fmaxf(r, fmaxf(g, b)), mn = fminf(r, fminf(g, b)), d = mx - mn;
    const char *n;
    if (d < 0.12f) n = mx > 0.8f ? "white" : mx < 0.2f ? "black" : "grey";
    else {
        float h = mx == r ? fmodf((g - b) / d, 6) : mx == g ? (b - r) / d + 2 : (r - g) / d + 4;
        h *= 60;
        if (h < 0) h += 360;
        n = h < 15 || h >= 340 ? "red" : h < 42 ? "orange" : h < 70 ? "yellow" : h < 165 ? "green"
            : h < 195 ? "cyan" : h < 255 ? "blue" : h < 290 ? "purple" : "pink";
    }
    snprintf(out, cap, "%s", n);
}

/* A message centred in w around cy, wrapped onto lines (at most three) where it is too long for one. */
static void msg_c(ui *u, float x, float cy, float w, const char *text)
{
    ui_font f = in_cap();
    ui_span sp[3];
    int n = ui_wrap(u, f, text, w - 8, sp, 3);
    if (n < 1) n = 1;
    float y0 = cy - (n - 1) * LINE_H / 2.0f;
    for (int l = 0; l < n; l++) {
        char line[200];
        int len = sp[l].len < (int)sizeof line - 1 ? sp[l].len : (int)sizeof line - 1;
        memcpy(line, text + sp[l].start, (size_t)len);
        line[len] = 0;
        if (l == n - 1 && sp[l].start + sp[l].len < (int)strlen(text))
            snprintf(line, sizeof line, "%s", text + sp[l].start);
        float lw = fminf(ui_str_w(u, f, line), w - 8);
        ui_str_fit(u, f, x + (w - lw) / 2, y0 + l * LINE_H, lw, line, UK(u, K_DIM));
    }
}

static void draw_compare(app *a, const record_dock_view *v, float x, float y, float w, float h)
{
    ui *u = &a->ui;
    const dock_status *d = &v->st;
    float top = ui_panel(u, x, y, w, h, "Level" DOT "dock and recording", "last 2 min");
    /* both as the highest of each quarter second: the dock's LEVEL?, the recorded input's peaks */
    static float dk[DOCK_LV_N], rc[DOCK_LV_N], cols[1200];
    int hd = d->connected ? dock_tring_get(&d->lv, d->at_ms, 0, dk, DOCK_LV_N) : 0;
    for (int i = 0; i < DOCK_LV_N; i++)
        if (!hd || isnan(dk[i])) dk[i] = -200;
    int hr = record_input_levels(a, 1200, cols, NULL);
    for (int i = 0; i < DOCK_LV_N; i++) {
        int c0 = i * 1200 / DOCK_LV_N, c1 = (i + 1) * 1200 / DOCK_LV_N;
        float m = -200;
        for (int c = c0; c < c1; c++)
            if (cols[c] > m) m = cols[c];
        rc[i] = hr ? m : -200;
    }
    float px = x + 10, pw = w - 20, gy = top + 8, gh = y + h - 1 - 8 - 22 - gy;
    if (gh < 40) gh = 40;
    in_hist g = { .pk = hr ? rc : NULL, .n = DOCK_LV_N, .lo = -66, .hi = 0, .limit_db = -200, .hiss_db = -200,
                  .span_s = 120, .axis = 1, .pk_line = 1, .pk_rgb = UK(u, K_ACCENT), .pk2 = hd ? dk : NULL,
                  .pk2_rgb = in_cyan(u), .join = 4 };
    in_history(u, px, gy, pw, gh, &g);
    ui_hit(u, px + IN_AX_W, gy, pw - IN_AX_W, gh - IN_AX_H, DH_NONE_TIP, 0);
    {
        /* the colours by name, as this style draws them (static: the tooltip outlives the frame) */
        static char tip[300];
        char c1[16], c2[16];
        colour_name(UK(u, K_ACCENT), c1, sizeof c1);
        colour_name(in_cyan(u), c2, sizeof c2);
        c1[0] = (char)(c1[0] - 'a' + 'A');
        snprintf(tip, sizeof tip, "%s: the peaks of the input Tapes records; %s: what the dock measures at its input "
                 "(only while this view shows). A steady gap between them is the cable and the sound card", c1, c2);
        ui_tip(u, tip);
    }
    if (!hr && !hd) msg_c(u, px + IN_AX_W, gy + (gh - IN_AX_H) / 2, pw - IN_AX_W,
                          "the dock's level and the recorded input show here");
    else if (!hr) msg_c(u, px + IN_AX_W, gy + 16 + 7, pw - IN_AX_W,
                        "the recorded input shows while Record watches the input or a copy runs");
    /* the legend, and how far apart they read: the mean difference where both have sound */
    float ly = y + h - 1 - 8 - 7, lx = px;
    ui_font cf = in_cap();
    ui_rect(u, lx, ly, 12, 2, UK(u, K_ACCENT));
    lx += 16 + ui_str(u, cf, lx + 16, ly, "recorded input (peak)", UK(u, K_TEXT)) + 14;
    ui_rect(u, lx, ly, 12, 2, in_cyan(u));
    lx += 16 + ui_str(u, cf, lx + 16, ly, "at the dock (LEVEL?)", UK(u, K_TEXT)) + 14;
    double sum = 0;
    int nb = 0;
    for (int i = 0; i < DOCK_LV_N; i++)
        if (dk[i] > -40 && rc[i] > -40) {
            sum += dk[i] - rc[i];
            nb++;
        }
    char t[64];
    if (nb >= 8) {
        double off = sum / nb;
        snprintf(t, sizeof t, "dock reads %.1f dB %s", fabs(off), off < 0 ? "lower" : "higher");
    } else snprintf(t, sizeof t, "dock vs recording: " DASH);
    if (x + w - 10 - ui_str_w(u, cf, t) > lx) ui_str_r(u, cf, x + w - 10, ly, t, UK(u, K_DIM));
}

/* ---- the counter, typed ---- */

/* The number in the field; typed away to nothing, the one from before. */
static int counter_typed(const dockscreen *s) { return s->num.len ? atoi(s->num.s) : s->num_old; }

/* The field starts empty: what is typed takes the place of the number that was there. */
static void counter_begin(app *a, dockscreen *s)
{
    record_dock_view v;
    record_dock_view_get(a, &v);
    if (s->typing || v.counter_fixed) return;
    tf_set(&s->num, "");
    s->num_old = v.counter;
    s->typing = 1;
    app_text_input(a, 1);
}

/* Ends the typing: what was typed is the counter already (keep), or the one from before is again (Esc). */
static void counter_end(app *a, dockscreen *s, int keep)
{
    if (!s->typing) return;
    s->typing = 0;
    if (!keep) record_dock_set_counter(a, s->num_old);
    app_text_input(a, 0);
}

/* Up to three of the digits of text into out[4]; returns how many. */
static int digits3(const char *text, int room, char *out)
{
    int n = 0;
    for (const char *p = text; p && *p && n < room && n < 3; p++)
        if (*p >= '0' && *p <= '9') out[n++] = *p;
    out[n] = 0;
    return n;
}

/* A key or text while the counter is typed: digits only, three places, kept at once. 1 if it was
 * the field's. */
static int counter_event(app *a, dockscreen *s, const SDL_Event *e)
{
    textfield *t = &s->num;
    char d[4];
    int r = TF_NONE;
    if (e->type == SDL_EVENT_TEXT_INPUT) {
        if (digits3(e->text.text, 3 - t->len, d)) {
            tf_insert(t, d);
            r = TF_CHANGED;
        }
    } else {
        r = tf_event(t, e);
        if (r == TF_CHANGED) {                          /* pasted: its digits */
            digits3(t->s, 3, d);
            if (strcmp(d, t->s ? t->s : "")) tf_set(t, d);
        }
    }
    if (r == TF_CHANGED) record_dock_set_counter(a, counter_typed(s));
    else if (r == TF_ENTER || r == TF_TAB || r == TF_BACKTAB) counter_end(a, s, 1);
    else if (r == TF_ESCAPE) counter_end(a, s, 0);
    return r != TF_IGNORED;
}

static void dk_draw(app *a, void *st_, float x, float y, float w, float h)
{
    dockscreen *s = st_;
    ui *u = &a->ui;
    static record_dock_view v;
    record_dock_view_get(a, &v);
    /* typing ends when a dialog opens over it, and when the counter was forgotten or could not be
     * said meanwhile (the tape moved) */
    if (s->typing && (a->dialog || v.counter != counter_typed(s))) counter_end(a, s, 1);
    lay_state *ls = &a->set.layout[LAY_DOCK];
    /* the middle row: Copy whole tape | On the recorder (tabs when they do not fit side by side) */
    lay_spec row = { LAY_ROW, APP_GAP, 2, {
        { .weight = COPY_W, .min = COPY_MIN_W },
        { .weight = REC_W, .min = REC_MIN_W, .max = REC_MAX_W },
    }, .tabs = 1, .tab_def = TAB_COPY, .label = { "Copy whole tape", "On the recorder" } };
    /* the lower row: Dock log | Level · dock and recording, divided where the middle row is (the
     * same weights; a border dragged in either row moves both) */
    lay_spec low = { LAY_ROW, APP_GAP, 2, {
        { .weight = COPY_W, .min = LOG_MIN_W },
        { .weight = REC_W, .min = CMP_MIN_W, .max = REC_MAX_W },
    }, .tabs = 1, .tab_def = TAB_LOG, .label = { "Dock log", "Level" DOT "dock and recording" } };
    {
        static float seen[LAY_SLOTS];
        static int synced;
        if (synced && memcmp(ls->w[2], seen, sizeof seen)) memcpy(ls->w[1], ls->w[2], sizeof seen);
        else memcpy(ls->w[2], ls->w[1], sizeof seen);
        memcpy(seen, ls->w[2], sizeof seen);
        synced = 1;
    }
    /* the Dock panel and the middle row as high as what is in them, the lower row takes the rest */
    float size[LAY_SLOTS];
    float mid, split = 0;                   /* where the rows divide (the Dock panel's columns follow) */
    if (COPY_MIN_W + 8 + REC_MIN_W <= w) {
        lay_solve(&row, ls->w[1], w, size);
        mid = fmaxf(copy_h(u, size[0]), REC_PANEL_H);
        split = size[0] + APP_GAP / 2.0f;
    } else {
        mid = fmaxf(copy_h(u, w), REC_PANEL_H) + LAY_TAB_H + LAY_TAB_GAP;
    }
    float dh = dock_h(a, &v, w, split);
    float lmin = LOW_MIN_H + (LOG_MIN_W + 8 + CMP_MIN_W <= w ? 0 : LAY_TAB_H + LAY_TAB_GAP);
    /* the lower row has readings only: where the window has room for the two rows with the controls
     * but not for it too, it gives way (rather than everything turning into tabs); in tabs it has its own */
    float ctl = dh + APP_GAP + mid;
    /* the lower part: Copy to tape over Dock log | Level where there is room for both; tabs where there is
     * room for the lower row only (it shows first, as it did); where the lower row gives way (readings only),
     * Copy to tape alone, compact. With a dock Copy to tape never goes (it has keys): a window too short
     * for it too shows the view's parts as tabs */
    int no_low = h < ctl + APP_GAP + lmin && h >= ctl + LAY_HYST;
    /* without a dock Copy to tape can do nothing: then it gives way with the log, as the lower part did */
    int keep_tt = v.st.connected;
    lay_spec root = { LAY_COL, APP_GAP, 3, {
        { .fixed = dh },
        { .fixed = mid },
        { .weight = 1, .min = no_low ? TT_PANEL_MIN : lmin, .hidden = no_low && !keep_tt },
    }, .tabs = 1, .tab_def = TAB_DOCKP,
       /* the lower part holds Copy to tape wherever it is a tab (beside the log, or over it as a tab of its
        * own); the lower row's own tab, without it, stays "Log · Level" */
       .label = { "Dock", "Copy whole tape" DOT "On the recorder", "Log" DOT "Level" DOT "Copy to tape" } };
    lay_rect r[3];
    lay_resolve(&a->lay, ls, 0, &root, x, y, w, h, r);
    memset(s->r_log, 0, sizeof s->r_log);
    if (r[0].w > 0) draw_dock(a, s, &v, r[0].x, r[0].y, r[0].w, fminf(r[0].h, dh), split);
    if (r[1].w > 0) {
        lay_rect c[2];
        lay_resolve(&a->lay, ls, 1, &row, r[1].x, r[1].y, r[1].w, fminf(r[1].h, mid), c);
        if (c[0].w > 0) draw_copy(a, s, &v, c[0].x, c[0].y, c[0].w, c[0].h);
        if (c[1].w > 0) draw_recorder(a, &v, c[1].x, c[1].y, c[1].w, c[1].h);
    }
    lay_spec bottom = { LAY_COL, APP_GAP, 2, {
        { .fixed = TT_PANEL_H },
        { .weight = 1, .min = lmin },
    }, .tabs = 1, .tab_def = TAB_BOTTOM_LOW, .label = { "Copy to tape", "Log" DOT "Level" } };
    float lx = 0, ly = 0, lw = 0, lh = 0;
    int tabbed = lay_tabbed(ls, 0);
    if (r[2].w > 0 && no_low && !tabbed) {
        draw_totape(a, r[2].x, r[2].y, r[2].w, fminf(r[2].h, TT_PANEL_H));       /* the log gives way */
    } else if (r[2].w > 0) {
        lay_rect b[2];
        lay_resolve(&a->lay, ls, 3, &bottom, r[2].x, r[2].y, r[2].w, r[2].h, b);
        if (b[0].w > 0) draw_totape(a, b[0].x, b[0].y, b[0].w, fminf(b[0].h, TT_PANEL_H));
        if (b[1].w > 0) {
            lx = b[1].x;
            ly = b[1].y;
            lw = b[1].w;
            lh = b[1].h;
        }
    }
    if (lw > 0) {
        lay_rect c[2];
        lay_resolve(&a->lay, ls, 2, &low, lx, ly, lw, lh, c);
        if (c[0].w > 0) draw_log(a, s, &v, c[0].x, c[0].y, c[0].w, c[0].h);
        if (c[1].w > 0) draw_compare(a, &v, c[1].x, c[1].y, c[1].w, c[1].h);
    }
}

/* ---- input ---- */

/* Brings up the panel a key acts on, when the window shows tabs. */
static void show_keys(app *a)
{
    lay_show(&a->lay, &a->set.layout[LAY_DOCK], 0, TAB_DOCKP);
}

void dock_show_totape(app *a)
{
    lay_show(&a->lay, &a->set.layout[LAY_DOCK], 0, TAB_LOGS);
    /* chosen whether it is a tab group now or not: behind the view's tab it was not laid out yet */
    lay_select(&a->lay, &a->set.layout[LAY_DOCK], 3, TAB_BOTTOM_TT);
}

static void show_copy(app *a)
{
    lay_show(&a->lay, &a->set.layout[LAY_DOCK], 0, TAB_LOWER);
    lay_show(&a->lay, &a->set.layout[LAY_DOCK], 1, TAB_COPY);
}

static void copy_or_cancel(app *a)
{
    record_dock_view v;
    record_dock_view_get(a, &v);
    record_dock_action(a, v.running ? "cancel" : "copy");
}

static void dk_transport(app *a, void *st_, int action)
{
    (void)st_;
    record_dock_view v;
    record_dock_view_get(a, &v);
    const screen *rec = a->screens[TAB_RECORD];
    switch (action) {
    case TP_STOP:
        /* Tapes' recording (and the copy it belongs to) first; else STOP on the recorder */
        if (app_recording(a) || v.running) rec->transport(a, a->state[TAB_RECORD], TP_STOP);
        else record_dock_action(a, "stop");
        break;
    case TP_PLAY:
        /* pause or go on, as on Record: during a copy it is refused there with a notice (the recorder
         * would play on, and what it plays would be lost) */
        if (app_recording(a)) rec->transport(a, a->state[TAB_RECORD], TP_PLAY);
        break;
    default:
        break;
    }
}

static int on_key(app *a, const SDL_Event *e)
{
    if (e->key.mod & (SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_GUI)) return 0;
    /* every key here acts once: one held down does not go on pressing (pausing and going on, copy and
     * cancel, STOP again and again) */
    if (e->key.repeat) {
        SDL_Keycode k = e->key.key;
        return k == SDLK_S || k == SDLK_C || k == SDLK_W || (k == SDLK_SPACE && app_recording(a));
    }
    switch (e->key.key) {
    case SDLK_S: show_keys(a); dk_transport(a, NULL, TP_STOP); return 1;
    case SDLK_SPACE: if (!app_recording(a)) return 0; dk_transport(a, NULL, TP_PLAY); return 1;
    case SDLK_C: show_copy(a); copy_or_cancel(a); return 1;
    case SDLK_W: show_keys(a); record_dock_action(a, "review-click"); return 1;
    default: return 0;
    }
}

static int on_click(app *a, dockscreen *s, const SDL_MouseButtonEvent *b)
{
    if (b->button != SDL_BUTTON_LEFT) return 0;
    const ui_hitbox *h = ui_hit_at(&a->ui, b->x, b->y);
    int id = h ? h->id : 0, arg = h ? h->arg : 0;
    switch (id) {
    case DH_REVIEW: record_dock_review(a, 1, SDL_NS_TO_MS(b->timestamp)); break;
    case DH_PLAY: record_dock_action(a, "play"); break;
    case DH_STOP: record_dock_action(a, "stop"); break;
    case DH_REC: record_dock_action(a, "rec"); break;
    case DH_COPY: copy_or_cancel(a); break;
    case DH_CNT_DEC: record_dock_action(a, "counter-"); break;
    case DH_CNT_INC: record_dock_action(a, "counter+"); break;
    case DH_CNT_START: record_dock_action(a, "counter-start"); break;
    case DH_COUNTER: counter_begin(a, s); break;
    case DH_SCAN: record_dock_action(a, "scan"); break;
    case DH_FIRMWARE: flashdlg_open(a); break;
    case DH_SOUND_USE: app_use_dock_input(a); break;
    case DH_TT_GO:
        if (totape_running(a)) totape_cancel(a);
        else totape_press(a, TTM_COPY);
        break;
    case DH_TT_HEADER_ONLY: totape_press(a, TTM_HEADER); break;
    case DH_TT_TEST: totape_press(a, TTM_TONE); break;
    case DH_TT_HEADER: totape_set_header(a, arg); break;
    case DH_TT_LEVEL_DEC: totape_set_level(a, a->set.totape_level_db - 1); break;
    case DH_TT_LEVEL_INC: totape_set_level(a, a->set.totape_level_db + 1); break;
    case DH_TT_LIBRARY: library_copy_to_tape(a, 0); break;
    case DH_TT_FILE: totape_choose_file(a); break;
    case DH_CASSETTE: record_dock_switch(a, RSW_CASSETTE, arg); break;
    case DH_SPEED: record_dock_switch(a, RSW_SPEED, arg); break;
    case DH_AUTOREV: record_dock_switch(a, RSW_AUTOREV, arg); break;
    case DH_REMOTE: record_dock_switch(a, RSW_REMOTE, arg); break;
    default: return 0;
    }
    return 1;
}

static int dk_event(app *a, void *st, const SDL_Event *e)
{
    dockscreen *s = st;
    if (s->typing && (e->type == SDL_EVENT_TEXT_INPUT || e->type == SDL_EVENT_KEY_DOWN) && counter_event(a, s, e))
        return 1;                                       /* the keys are the field's, not the view's */
    if (s->typing && e->type == SDL_EVENT_MOUSE_BUTTON_DOWN) {
        const ui_hitbox *h = ui_hit_at(&a->ui, e->button.x, e->button.y);
        if (h && h->id == DH_COUNTER) return 1;
        counter_end(a, s, 1);                           /* a click elsewhere keeps what was typed */
    }
    switch (e->type) {
    case SDL_EVENT_MOUSE_WHEEL: {
        /* the log scrolls back, 3 lines a notch (a touchpad's turns add up to lines) */
        float dx, dy, mx = e->wheel.mouse_x, my = e->wheel.mouse_y;
        ui_wheel_d(&e->wheel, 0, &dx, &dy);
        const float *r = s->r_log;
        if ((SDL_GetModState() & SDL_KMOD_CTRL) || r[2] <= 0 || mx < r[0] || mx >= r[0] + r[2] || my < r[1] || my >= r[1] + r[3])
            return 1;
        s->log_back += ui_wheel_take(&s->log_wheel, dy * 3);   /* clamped when drawn */
        (void)a;
        return 1;
    }
    case SDL_EVENT_KEY_DOWN: return on_key(a, e);
    case SDL_EVENT_MOUSE_BUTTON_DOWN: return on_click(a, s, &e->button);
    case SDL_EVENT_MOUSE_BUTTON_UP:
        record_dock_review(a, 0, SDL_NS_TO_MS(e->button.timestamp));   /* the REVIEW key lets go wherever the mouse is */
        return 0;
    case SDL_EVENT_WINDOW_FOCUS_LOST:
        record_dock_review(a, -1, 0);
        return 0;
    default: return 0;
    }
}

/* ---- the view ---- */

static void make_copy_help(const app *a);

static void dk_info(app *a, void *st_, view_info *vi)
{
    (void)st_;
    make_copy_help(a);                                           /* Help follows Preferences */
    const screen *rec = a->screens[TAB_RECORD];
    if (rec->info) rec->info(a, a->state[TAB_RECORD], vi);       /* the counter of the side, as on Record */
    vi->rec_ready = 0;
    if (app_recording(a)) return;                                /* the recording speaks */
    record_dock_view v;
    record_dock_view_get(a, &v);
    const dock_status *d = &v.st;
    vi->status_sub[0] = 0;
    if (v.running) {
        snprintf(vi->chip, sizeof vi->chip, "Copy whole tape");
        vi->chip_k = K_ORANGE;
        snprintf(vi->status, sizeof vi->status, "%.190s", v.line);
    } else if (totape_running(a)) {
        static totape_view tv;
        totape_view_get(a, &tv);
        snprintf(vi->chip, sizeof vi->chip, "Copy to tape");
        vi->chip_k = K_RED;
        snprintf(vi->status, sizeof vi->status, "%.190s", tv.line);
    } else if (d->connected) {
        snprintf(vi->chip, sizeof vi->chip, "Dock");
        vi->chip_k = K_GREEN;
        snprintf(vi->status, sizeof vi->status, "connected on %.120s" DOT "firmware %.30s", d->port,
                 d->version[0] ? d->version : "?");
        if (d->error[0]) snprintf(vi->status_sub, sizeof vi->status_sub, DOT "%.110s", d->error);
    } else if (d->paused) {
        snprintf(vi->chip, sizeof vi->chip, "No dock");
        vi->chip_k = K_ORANGE;
        snprintf(vi->status, sizeof vi->status, "paused: %.150s", d->paused_why);
    } else {
        snprintf(vi->chip, sizeof vi->chip, "No dock");
        vi->chip_k = K_DIM;
        if (waiting(&v)) snprintf(vi->status, sizeof vi->status, "not looking: Connect automatically is off (Search looks now)");
        else snprintf(vi->status, sizeof vi->status, "looked in %.185s", v.looking && d->searched[0] ? d->searched : "no port");
    }
}

static void dk_shown(app *a, void *st, int on)
{
    dockscreen *s = st;
    s->visible = on;
    if (a->dock) dock_watch_level(a->dock, on);             /* LEVEL? only while the meter shows */
    if (!on) record_dock_review(a, -1, 0);                     /* a REVIEW held down lets go */
    if (!on) counter_end(a, s, 1);                             /* and a counter being typed is kept */
}

static void *dk_create(app *a)
{
    (void)a;
    dockscreen *s = calloc(1, sizeof *s);
    if (!s) return NULL;
    s->hold_db = -200;
    tf_init(&s->num);
    return s;
}

static void dk_destroy(app *a, void *st)
{
    (void)a;
    dockscreen *s = st;
    if (s) tf_free(&s->num);
    free(s);
}

/* Help's Copy whole tape row, with the limits as Preferences sets them (made by dk_info) */
#define COPY_HELP "Copy whole tape rewinds to the start by the Counter, starts the recording of the side chosen on Record, " \
                  "presses PLAY and stops after the auto-stop's silence (%d s; Preferences, Audio); the side then " \
                  "waits in Review. It also stops, keeping what was recorded, if nothing is heard within %s of PLAY " \
                  "or the side's length and a margin go by (both in Preferences, Dock). It never presses REC."
static char copy_help[600];

static void make_copy_help(const app *a)
{
    int as = a->set.rec_autostop_s, hs = a->set.dock_hear_s;
    if (as < SET_AUTOSTOP_MIN || as > SET_AUTOSTOP_MAX) as = REC_AUTOSTOP_S;
    if (hs < SET_HEAR_MIN || hs > SET_HEAR_MAX) hs = 120;
    char hear[24];
    if (hs >= 60 && hs % 60 == 0) snprintf(hear, sizeof hear, "%d min", hs / 60);
    else snprintf(hear, sizeof hear, "%d s", hs);
    snprintf(copy_help, sizeof copy_help, COPY_HELP, as, hear);
}

static help_row dk_help[] = {
    { "1", "Plug the dock into the recorder's REMOTE jack and its USB port into this computer. It is found by itself; Search looks again now. A dock on another serial port: choose it in Preferences, Dock, or start Tapes with --dock-port " PORT_EXAMPLE "." },
    { "2", "Under On the recorder, say how the L400 is set: MAN \xC2\xB7 REMOTE on REMOTE (the dock's keys need it), the speed switch, auto reverse. The dock cannot set them." },
    { "3", "Under Copy whole tape, say what the recorder's counter shows now (click the number to type it; At start says 000). The rewind is as long as the counter says, so the counter must count from the start of the tape: with the tape at its start, open and close the recorder's lid. The number is asked for again each time the tape has moved." },
    { "4", copy_help },
    { "keys", "The keys in the Dock panel's title press the recorder's: REVIEW rewinds while held down, a quick click rewinds to the start of the tape by the Counter (without one it presses nothing); PLAY; STOP; REC records over the tape, so it asks twice. The lit key, named beside them, is the one the dock pressed last: the recorder gives no feedback." },
    { "firmware", "Firmware update" ELLIPSIS " in the Dock panel's title writes a firmware file (tapes-dock-<version>.bin) into the dock, also with no dock connected: the board's COM socket (USB-to-serial, not the USB socket for sound), its port, the file, Flash twice. No answer: hold BOOT, tap RST, let go of BOOT, Flash again." },
    { "sound", "Sound: the dock's recording device (" DOCKNAME "), which Record takes as its input by itself when the dock is plugged in. Another input chosen on Record stays until the dock is plugged in again; Use it takes the dock's sound back." },
    { "level", "Input at the dock is the peak the dock measures, before the sound reaches this computer." },
    { "to tape", "Copy to tape writes sound onto the cassette chosen on Record: the dock presses REC and Tapes plays the lead-in, the tape header (when on), the sound (From Library, Choose file" ELLIPSIS ", or Copy to tape" ELLIPSIS " in the Library) at the Level to tape, and a tail to the dock's own output, never the speakers; then STOP. Write header only labels a tape; Test 10 s records a 1 kHz tone to check the level. Each key asks twice: REC records over the tape. Cancel or STOP stops it and says what got written." },
    { "header", "A tape header (4.7 s of tones) says the tape, the side and the date, and gives the exact speed. Review finds it at the start or end of a side: it is no note, File under files the side by it, Fix speed sets the speed fix to it." },
    { "log", "Link: how fast the dock answers; Dock log: what was sent and what came back (the wheel scrolls back through it); Level \xC2\xB7 dock and recording: both levels over the last 2 minutes." },
    { "c", "Copy whole tape, or cancel it" },
    { "w", "rewind to the start of the tape by the Counter (STOP ends it)" },
    { "s", "STOP on the recorder; during a copy: end it. While Tapes records by itself (not a copy), it ends that recording and the recorder plays on" },
    { "space", "While Tapes records: pause the recording or go on (not during a copy)" },
};

const screen dock_screen = {
    "Dock", dk_create, dk_destroy, dk_draw, dk_event, NULL, NULL, dk_shown, dk_info,
    dk_transport, NULL, NULL, dk_help, (int)(sizeof dk_help / sizeof *dk_help)
};
