/* Dock: see dock_screen.h. */
#include "dock_screen.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common.h"
#include "record_screen.h"

#define HEAD_H 40                       /* the Dock panel's title strip: it holds the keys */
#define COPY_W 1000                     /* the lower row's default widths: Copy whole tape | On the recorder */
#define COPY_MIN_W 280
#define REC_W 420
#define REC_MIN_W 290
#define REC_MAX_W 560
#define ROW_H 32                        /* a row of On the recorder */
#define REC_H (UI_STRIP + 1 + 10 + 4 * ROW_H + 4 + 14 + 8)
#define HOLD_MS 1500                    /* the level's held peak */

/* the tabs of a small window: split 0 the Dock panel and the lower row, split 1 the lower row */
enum { TAB_DOCKP, TAB_LOWER };
enum { TAB_COPY, TAB_RECORDER };

typedef struct {
    int visible;
    float hold_db;                      /* the dock's level: the held peak, and since when */
    Uint64 hold_at;
} dockscreen;

#if defined(_WIN32)
#define PORT_EXAMPLE "COM3"
#elif defined(__APPLE__)
#define PORT_EXAMPLE "/dev/cu.usbmodem1101"
#else
#define PORT_EXAMPLE "/dev/ttyACM0"
#endif

/* ---- drawing ---- */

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
    int conn = d->connected, run = v->running, off = !conn;
    float cy = y + HEAD_H / 2 + 0.5f, right = x + w - 6;
    if (v->searching) {
        right -= ui_hb(u, right, cy, "Search", conn ? UK(u, K_DIM) : UK(u, K_ACCENT), conn ? 0 : DH_SCAN, 0);
        if (!conn) ui_tip(u, "Look for the dock again now (it is looked for every few seconds anyway)");
    }
    right -= 12;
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
        "REVIEW" DOT "W " DASH " hold to rewind; a click rewinds for the Rewind time (STOP ends it)",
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
        const char *tp = off ? tip_off[k] : run ? tip_run[k] : tip[k];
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
            ui_tip(u, "The recorder's MAN / HOLD" DOT "REMOTE switch must be on REMOTE for the dock's keys to work: say so under On the recorder");
        }
    }
}

/* Copy whole tape: the Rewind time and the button on one line when there is room, else the button
 * under the Rewind time. The height of what is in it, and of the panel, at width w. */
#define COPY_KEY_W 150
static float copy_ctrl_w(ui *u) { return ui_label_w(u, "Rewind") + 12 + 24 + 4 + 50 + 4 + 24 + 4 + 44; }
static int copy_wide(ui *u, float w) { return 16 + copy_ctrl_w(u) + 16 + COPY_KEY_W + 16 <= w; }
static float copy_block(ui *u, float w) { return (copy_wide(u, w) ? 34 : 22 + 12 + 34) + 18 + 10 + 18 + 8; }
static float copy_h(ui *u, float w) { return UI_STRIP + 1 + 14 + copy_block(u, w) + 10; }

static void draw_copy(app *a, const record_dock_view *v, float x, float y, float w, float h)
{
    ui *u = &a->ui;
    float top = ui_panel(u, x, y, w, h, "Copy whole tape", v->target);
    int wide = copy_wide(u, w);
    float px = x + 16, pr = x + w - 16, cy = top + fmaxf(14, roundf((y + h - top - copy_block(u, w)) / 2));
    ui_clip(u, x + 1, top, w - 2, y + h - 1 - top);
    /* the rewind time, left; the button, right (or under it) */
    char rwt[16];
    fmt_mmss(rwt, sizeof rwt, v->rewind_s);
    float ky = wide ? cy + 6 : cy;
    float lw = ui_label(u, px, ky + 11, "Rewind", UK(u, K_DIM));
    float bx = px + lw + 12;
    ui_key(u, bx, ky, 24, 22, MINUS, KEY_PLAIN, 0, DH_REW_DEC, 0);
    ui_tip(u, "10 s shorter");
    bx += 24 + 4;
    ui_str_c(u, ui_f(T_MONO, 13), bx + 25, ky + 11, rwt, UK(u, K_TEXT));
    ui_hit(u, bx, ky, 50, 22, DH_NONE_TIP, 0);
    ui_tip(u, "How long REVIEW is held before a copy starts, and for a quick click on REVIEW. Longer than needed does no harm: the tape just stops at its start");
    bx += 50 + 4;
    ui_key(u, bx, ky, 24, 22, "+", KEY_PLAIN, 0, DH_REW_INC, 0);
    ui_tip(u, "10 s longer");
    bx += 24 + 4;
    ui_key(u, bx, ky, 44, 22, "Auto", v->rewind_auto ? KEY_ON : KEY_PLAIN, 0, DH_REW_AUTO, 0);
    ui_tip(u, "Worked out from the cassette: its tape over the recorder's rewind speed, with some to spare");
    const char *bl = v->running ? "Cancel copy" : "Copy whole tape";
    float kw = fminf(fmaxf(ui_key_w(u, bl), COPY_KEY_W), pr - px);
    float kx = wide ? pr - kw : px;
    if (!wide) cy += 22 + 12;
    if (v->running) {
        ui_key(u, kx, cy, kw, 34, bl, KEY_PLAIN, 0, DH_COPY, 0);
        ui_tip(u, "Stops the recorder and ends the copy; what was copied is kept for Review");
    } else {
        int off = !v->st.connected;                     /* greyed; with a dock but not ready, it says why when clicked */
        ui_key(u, kx, cy, kw, 34, bl, off ? KEY_PLAIN : KEY_GO, off || v->blocked != NULL, off ? 0 : DH_COPY, 0);
        if (!off) ui_tip(u, "Rewinds, starts the recording, presses PLAY and waits for the end of the side. It never presses REC");
    }
    cy += 34 + 18;
    /* how far it is: the rewind, then the side */
    float barh = 10;
    ui_box(u, px, cy, pr - px, barh, 2, UK(u, K_WELL), UK(u, K_EDGE));
    if (v->frac > 0) ui_rrect(u, px + 1, cy + 1, (pr - px - 2) * v->frac, barh - 2, 1, UK(u, v->frac_k));
    cy += barh + 18;
    /* and the one line about it */
    ui_str_fit(u, ui_body(u), px, cy, pr - px, v->line, UK(u, v->line_k));
    ui_unclip(u);
}

/* A label and its value, one row of the Dock panel. */
static void kv_row(ui *u, float px, float lw, float pw, float cy, const char *label, const char *value, uint32_t c)
{
    ui_label(u, px, cy, label, UK(u, K_DIM));
    ui_str_fit(u, ui_f(T_MONO, 12), px + lw, cy, pw - lw, value, c);
}

#define LINE_H 15                       /* a line of the small text */
#define HINT "Plug the dock into the recorder's REMOTE jack and its USB port into this computer: it is " \
             "found by itself. If it is not, start Tapes with --dock-port " PORT_EXAMPLE "."

static const char *looked_in(const record_dock_view *v)
{
    return v->searching ? (v->st.searched[0] ? v->st.searched : "no port") : "nowhere";
}

static float label_col(ui *u) { return fmaxf(ui_label_w(u, "Firmware"), ui_label_w(u, "Last error")) + 14; }

/* Lines of text wrapped to w (at most max). */
static int lines_of(ui *u, const char *text, float w, int max)
{
    ui_span sp[8];
    int n = ui_wrap(u, ui_f(T_SANS, 11), text, w, sp, 8);
    return n < 1 ? 1 : n > max ? max : n;
}

/* The heights of the Dock panel's parts at width pw (inside): the state, the hint without a dock
 * (how to connect one), and the level. */
static float status_h(ui *u, const record_dock_view *v, float pw)
{
    return 10 + 30 + 3 * 20 + lines_of(u, looked_in(v), pw - label_col(u), 2) * LINE_H + 6;
}
static float hint_h(ui *u, const record_dock_view *v, float pw)
{
    return v->st.connected ? 0 : 4 + lines_of(u, HINT, pw, 5) * LINE_H + 4;
}
#define LEVEL_H (12 + 20 + 16 + 3 + 12 + 10)
/* side by side (the level beside the state) from this inside width */
#define DOCK_TWO_COLS 560

/* The Dock panel's height for width w. */
static float dock_h(ui *u, const record_dock_view *v, float w)
{
    float pw = w - 28;
    if (pw >= DOCK_TWO_COLS) return HEAD_H + 1 + fmaxf(status_h(u, v, (pw - 28) / 2), 10 + LEVEL_H) + hint_h(u, v, pw) + 8;
    return HEAD_H + 1 + status_h(u, v, pw) + hint_h(u, v, pw) + 6 + 1 + LEVEL_H + 4;
}

/* The input level the dock measures: a label and the held peak, the meter, its scale. */
static void draw_level(app *a, dockscreen *s, const record_dock_view *v, float px, float cy, float pw)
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
    float tw = ui_label(u, px, cy + 7, "Input at the dock", UK(u, K_DIM));
    char val[48];
    uint32_t vc = UK(u, K_TEXT);
    if (live) {
        snprintf(val, sizeof val, "%s%.1f dB", s->hold_db < -0.05f ? MINUS : "", fabsf(s->hold_db));
        if (s->hold_db > REC_LIMIT_DB) vc = UK(u, K_RED);
    } else {
        snprintf(val, sizeof val, "%s", conn && d->level_unsupported ? "not reported by this firmware" : DASH);
        vc = UK(u, K_DIM);
    }
    ui_font vf = live ? ui_f(T_MONO, 13) : ui_f(T_SANS, 11);
    float vw = fminf(ui_str_w(u, vf, val), pw - tw - 12);
    ui_str_fit(u, vf, px + pw - vw, cy + 7, vw, val, vc);
    cy += 20;
    float lv = live ? (d->level_db - REC_METER_MIN) / -REC_METER_MIN : 0;
    float hd = live ? (s->hold_db - REC_METER_MIN) / -REC_METER_MIN : -1;
    ui_meter_h(u, px, cy, pw, 16, lv < 0 ? 0 : lv, -1, hd);
    if (!live) ui_rect_a(u, px, cy, pw, 16, UK(u, K_PANEL), 0.45f);
    ui_hit(u, px, cy, pw, 16, DH_NONE_TIP, 0);
    ui_tip(u, "The peak the dock measures at its input, four times a second, before the sound reaches this computer. Peaks between " MINUS "24 and " MINUS "4 dB are good for a tape");
    ui_font tf = ui_f(T_MONO, 10);
    const char *sc[5] = { MINUS "48", MINUS "36", MINUS "24", MINUS "12", "0 dB" };
    for (int k = 0; k < 5; k++) {
        float fx = px + pw * k / 4;
        if (k == 0) ui_str(u, tf, fx, cy + 16 + 3 + 6, sc[k], UK(u, K_DIM));
        else if (k == 4) ui_str_r(u, tf, fx, cy + 16 + 3 + 6, sc[k], UK(u, K_DIM));
        else ui_str_c(u, tf, fx, cy + 16 + 3 + 6, sc[k], UK(u, K_DIM));
    }
    if (live) app_wake_in(a, HOLD_MS + 50);             /* the held peak lets go */
}

/* Connected or not, the port, the firmware, the last error, where it looked (and without a dock how
 * to connect one). */
static void draw_status(app *a, const record_dock_view *v, float px, float cy, float pw)
{
    ui *u = &a->ui;
    const dock_status *d = &v->st;
    int conn = d->connected;
    ui_led(u, px, cy + 10, conn, UK(u, K_GREEN), 1);
    ui_str(u, ui_f(T_SEMI, 13), px + 16, cy + 10, conn ? "Connected" : "No dock", conn ? UK(u, K_TEXT) : UK(u, K_DIM));
    cy += 30;
    float lw = label_col(u);
    kv_row(u, px, lw, pw, cy + 7, "Port", conn ? d->port : DASH, conn ? UK(u, K_TEXT) : UK(u, K_DIM));
    if (conn) {
        ui_hit(u, px, cy - 2, pw, 18, DH_NONE_TIP, 0);
        ui_tip(u, d->port);
    }
    cy += 20;
    kv_row(u, px, lw, pw, cy + 7, "Firmware", conn && d->version[0] ? d->version : DASH,
           conn ? UK(u, K_TEXT) : UK(u, K_DIM));
    cy += 20;
    int now_err = d->error[0] && !strcmp(d->error, d->last_error);
    kv_row(u, px, lw, pw, cy + 7, "Last error", d->last_error[0] ? d->last_error : DASH,
           now_err ? UK(u, K_RED) : UK(u, K_DIM));
    if (d->last_error[0]) {
        ui_hit(u, px, cy - 2, pw, 18, DH_NONE_TIP, 0);
        ui_tip(u, d->last_error);
    }
    cy += 20;
    ui_label(u, px, cy + 7, "Looked in", UK(u, K_DIM));
    ui_font f = ui_f(T_SANS, 11);
    const char *where = looked_in(v);
    ui_span sp[8];
    int all = ui_wrap(u, f, where, pw - lw, sp, 8), nl = all > 2 ? 2 : all;
    for (int l = 0; l < nl; l++) {
        if (l == nl - 1 && all > nl) ui_str_fit(u, f, px + lw, cy + 7 + l * LINE_H, pw - lw, where + sp[l].start, UK(u, K_DIM));
        else ui_strn(u, f, px + lw, cy + 7 + l * LINE_H, where + sp[l].start, sp[l].len, UK(u, K_DIM));
    }
    if (all > nl) {
        ui_hit(u, px, cy - 2, pw, nl * LINE_H + 4, DH_NONE_TIP, 0);
        ui_tip(u, where);
    }
}

/* Without a dock: how to connect one, from cy (hint_h high). */
static void draw_hint(ui *u, float px, float cy, float pw)
{
    ui_font f = ui_f(T_SANS, 11);
    ui_span sp[8];
    int all = ui_wrap(u, f, HINT, pw, sp, 8), nl = all > 5 ? 5 : all;
    for (int l = 0; l < nl; l++) ui_strn(u, f, px, cy + 4 + 7 + l * LINE_H, HINT + sp[l].start, sp[l].len, UK(u, K_TEXT));
}

static void draw_dock(app *a, dockscreen *s, const record_dock_view *v, float x, float y, float w, float h)
{
    ui *u = &a->ui;
    float top = ui_panel_strip(u, x, y, w, h, "Dock", NULL, HEAD_H);
    draw_head(a, v, x, y, w);
    float px = x + 14, pw = w - 28;
    ui_clip(u, x + 1, top, w - 2, y + h - 1 - top);
    if (pw >= DOCK_TWO_COLS) {
        /* the state on the left, the level on the right; without a dock, how to connect one under both */
        float cw = (pw - 28) / 2, colh = fmaxf(status_h(u, v, cw), 10 + LEVEL_H);
        draw_status(a, v, px, top + 10, cw);
        ui_rect(u, px + cw + 14, top + 12, 1, colh - 18, UK(u, K_ROWLINE));
        draw_level(a, s, v, px + cw + 28, top + 10 + 30 + 2, cw);
        if (!v->st.connected) draw_hint(u, px, top + colh, pw);
    } else {
        float sh = status_h(u, v, pw);
        draw_status(a, v, px, top + 10, pw);
        float cy = top + sh;
        if (!v->st.connected) draw_hint(u, px, cy, pw);
        cy += hint_h(u, v, pw) + 6;
        ui_rect(u, x + 1, cy, w - 2, 1, UK(u, K_ROWLINE));
        draw_level(a, s, v, px, cy + 12, pw);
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
           "The cassette in the recorder: sets how long a side is, and the Auto rewind time");
    cy += ROW_H;
    static const char *const speeds[2] = { "2.4 cm/s", "1.2" };
    sw_row(u, px, pw, lw, cy, "Speed switch", speeds, 2, v->st.connected && !v->speed_said ? -1 : v->speed, lk,
           v->locked ? 0 : DH_SPEED, "The recorder's speed switch, chosen once for the tape: Copy whole tape needs it");
    cy += ROW_H;
    static const char *const ar[2] = { "Off", "On" };
    sw_row(u, px, pw, lw, cy, "Auto reverse", ar, 2, v->autorev - 1, 0, DH_AUTOREV,
           "The recorder's auto reverse, as you set it on the recorder. On: when side A ends the recorder turns over and side B follows, all in one recording that ends after 30 s of silence.");
    cy += ROW_H;
    static const char *const rm[2] = { "MAN", "REMOTE" };
    sw_row(u, px, pw, lw, cy, "MAN " DOT " REMOTE", rm, 2, v->remote, 0, DH_REMOTE,
           "The recorder's MAN / HOLD" DOT "REMOTE switch must be on REMOTE for the dock's keys to work. The dock cannot move it.");
    cy += ROW_H;
    ui_str_fit(u, ui_f(T_SANS, 11), px, cy + 3 + 7, pw, "Set these on the L400 itself; the dock cannot.", UK(u, K_DIM));
}

static void dk_draw(app *a, void *st_, float x, float y, float w, float h)
{
    dockscreen *s = st_;
    ui *u = &a->ui;
    record_dock_view v;
    record_dock_view_get(a, &v);
    lay_state *ls = &a->set.layout[LAY_DOCK];
    /* the lower row: Copy whole tape | On the recorder (tabs when they do not fit side by side) */
    lay_spec row = { LAY_ROW, APP_GAP, 2, {
        { .weight = COPY_W, .min = COPY_MIN_W },
        { .weight = REC_W, .min = REC_MIN_W, .max = REC_MAX_W },
    }, .tabs = 1, .tab_def = TAB_COPY, .label = { "Copy whole tape", "On the recorder" } };
    /* each panel as high as what is in it: the Dock panel at this width, the row as its taller
     * panel at the width it gets; what is left stays empty under them */
    float size[LAY_SLOTS];
    float low;
    if (COPY_MIN_W + 8 + REC_MIN_W <= w) {
        lay_solve(&row, ls->w[1], w, size);
        low = fmaxf(copy_h(u, size[0]), REC_H);
    } else {
        low = fmaxf(copy_h(u, w), REC_H) + LAY_TAB_H + LAY_TAB_GAP;
    }
    float dh = dock_h(u, &v, w);
    /* the two as tabs when the window is too short for both */
    lay_spec root = { LAY_COL, APP_GAP, 2, {
        { .fixed = dh },
        { .fixed = low },
    }, .tabs = 1, .tab_def = TAB_DOCKP, .label = { "Dock", "Copy whole tape" DOT "On the recorder" } };
    lay_rect r[2];
    lay_resolve(&a->lay, ls, 0, &root, x, y, w, h, r);
    if (r[0].w > 0) draw_dock(a, s, &v, r[0].x, r[0].y, r[0].w, fminf(r[0].h, dh));
    if (r[1].w > 0) {
        lay_rect c[2];
        lay_resolve(&a->lay, ls, 1, &row, r[1].x, r[1].y, r[1].w, fminf(r[1].h, low), c);
        if (c[0].w > 0) draw_copy(a, &v, c[0].x, c[0].y, c[0].w, c[0].h);
        if (c[1].w > 0) draw_recorder(a, &v, c[1].x, c[1].y, c[1].w, c[1].h);
    }
}

/* ---- input ---- */

/* Brings up the panel a key acts on, when the window shows tabs. */
static void show_keys(app *a)
{
    lay_show(&a->lay, &a->set.layout[LAY_DOCK], 0, TAB_DOCKP);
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
        if (app_recording(a)) rec->transport(a, a->state[TAB_RECORD], TP_PLAY);    /* pause or go on */
        break;
    default:
        break;
    }
}

static int on_key(app *a, const SDL_Event *e)
{
    if (e->key.mod & (SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_GUI)) return 0;
    switch (e->key.key) {
    case SDLK_S: show_keys(a); dk_transport(a, NULL, TP_STOP); return 1;
    case SDLK_SPACE: if (!app_recording(a)) return 0; dk_transport(a, NULL, TP_PLAY); return 1;
    case SDLK_C: show_copy(a); copy_or_cancel(a); return 1;
    case SDLK_W: show_keys(a); record_dock_action(a, "review-click"); return 1;
    default: return 0;
    }
}

static int on_click(app *a, const SDL_MouseButtonEvent *b)
{
    if (b->button != SDL_BUTTON_LEFT) return 0;
    const ui_hitbox *h = ui_hit_at(&a->ui, b->x, b->y);
    int id = h ? h->id : 0, arg = h ? h->arg : 0;
    switch (id) {
    case DH_REVIEW: record_dock_review(a, 1); break;
    case DH_PLAY: record_dock_action(a, "play"); break;
    case DH_STOP: record_dock_action(a, "stop"); break;
    case DH_REC: record_dock_action(a, "rec"); break;
    case DH_COPY: copy_or_cancel(a); break;
    case DH_REW_DEC: record_dock_action(a, "rewind-"); break;
    case DH_REW_INC: record_dock_action(a, "rewind+"); break;
    case DH_REW_AUTO: record_dock_action(a, "rewind-auto"); break;
    case DH_SCAN: record_dock_action(a, "scan"); break;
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
    (void)st;
    switch (e->type) {
    case SDL_EVENT_KEY_DOWN: return on_key(a, e);
    case SDL_EVENT_MOUSE_BUTTON_DOWN: return on_click(a, &e->button);
    case SDL_EVENT_MOUSE_BUTTON_UP:
        record_dock_review(a, 0);                       /* the REVIEW key lets go wherever the mouse is */
        return 0;
    case SDL_EVENT_WINDOW_FOCUS_LOST:
        record_dock_review(a, -1);
        return 0;
    default: return 0;
    }
}

/* ---- the view ---- */

static void dk_info(app *a, void *st_, view_info *vi)
{
    (void)st_;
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
    } else if (d->connected) {
        snprintf(vi->chip, sizeof vi->chip, "Dock");
        vi->chip_k = K_GREEN;
        snprintf(vi->status, sizeof vi->status, "connected on %.120s" DOT "firmware %.30s", d->port,
                 d->version[0] ? d->version : "?");
        if (d->error[0]) snprintf(vi->status_sub, sizeof vi->status_sub, DOT "%.110s", d->error);
    } else {
        snprintf(vi->chip, sizeof vi->chip, "No dock");
        vi->chip_k = K_DIM;
        snprintf(vi->status, sizeof vi->status, "looked in %.185s", v.searching && d->searched[0] ? d->searched : "no port");
    }
}

static void dk_shown(app *a, void *st, int on)
{
    dockscreen *s = st;
    s->visible = on;
    if (a->dock) dock_watch_level(a->dock, on);             /* LEVEL? only while the meter shows */
    if (!on) record_dock_review(a, -1);                     /* a REVIEW held down lets go */
}

static void *dk_create(app *a)
{
    (void)a;
    dockscreen *s = calloc(1, sizeof *s);
    if (s) s->hold_db = -200;
    return s;
}

static void dk_destroy(app *a, void *st)
{
    (void)a;
    free(st);
}

static const help_row dk_help[] = {
    { "1", "Plug the dock into the recorder's REMOTE jack and its USB port into this computer. It is found by itself; Search looks again now. A dock on another serial port: start Tapes with --dock-port " PORT_EXAMPLE "." },
    { "2", "Under On the recorder, say how the L400 is set: MAN \xC2\xB7 REMOTE on REMOTE (the dock's keys need it), the speed switch, auto reverse. The dock cannot set them." },
    { "3", "Copy whole tape rewinds for the Rewind time, starts the recording of the side chosen on Record, presses PLAY and stops after 30 s of silence; the side then waits in Review. It never presses REC." },
    { "keys", "The keys in the Dock panel's title press the recorder's: REVIEW rewinds while held down, a quick click rewinds for the whole Rewind time; PLAY; STOP; REC records over the tape, so it asks twice. The lit key, named beside them, is the one the dock pressed last: the recorder gives no feedback." },
    { "level", "Input at the dock is the peak the dock measures, before the sound reaches this computer." },
    { "c", "Copy whole tape, or cancel it" },
    { "w", "rewind for the Rewind time (STOP ends it)" },
    { "s", "STOP on the recorder; during a copy: end it" },
};

const screen dock_screen = {
    "Dock", dk_create, dk_destroy, dk_draw, dk_event, NULL, NULL, dk_shown, dk_info,
    dk_transport, NULL, NULL, dk_help, (int)(sizeof dk_help / sizeof *dk_help)
};
