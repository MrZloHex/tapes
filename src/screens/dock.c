/* Dock: see dock_screen.h. */
#include "dock_screen.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common.h"
#include "record_screen.h"

#define KEYS_MIN 196                    /* the readout and a row of keys at their smallest */
#define COPY_H 150                      /* Copy whole tape: the rewind and the button, the bar, the line */
#define COPY_MIN 136
#define TOP_MIN (KEYS_MIN + 8 + COPY_MIN)
#define DOCK_W 1000                     /* the lower row's default widths: Dock | On the recorder */
#define DOCK_MIN_W 300
#define REC_W 420
#define REC_MIN_W 290
#define REC_MAX_W 560
#define ROW_H 32                        /* a row of On the recorder */
#define REC_H (UI_STRIP + 1 + 10 + 4 * ROW_H + 4 + 14 + 8)
#define KEY_GAP 12
#define HOLD_MS 1500                    /* the level's held peak */

/* the tabs of a small window: split 0 the upper part and the lower row, split 1 the upper part,
 * split 2 the lower row */
enum { TAB_MAIN, TAB_LOWER };
enum { TAB_KEYS, TAB_COPY };
enum { TAB_DOCKP, TAB_RECORDER };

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

/* A hardware-style key: a vector glyph over its name. lit: the dock pressed this one last (an LED
 * dot); red: REC; armed: REC asking for its second press; dim: greyed, not clickable. */
static void hw_key(ui *u, float x, float y, float w, float h, int icon, const char *label, int red, int lit, int dim,
                   int armed, int id)
{
    const ui_theme *t = u->t;
    int hover = !dim && id && ui_hover(u, x, y, w, h);
    ui_key_face(u, x, y, w, h, armed ? KEY_REC : KEY_PLAIN, hover);
    if (red && !armed) ui_frame(u, x, y, w, h, t->r_key, ui_mix(ui_key_edge(u), UK(u, K_RED), dim ? 0.25f : 0.55f));
    if (lit) ui_frame(u, x, y, w, h, t->r_key, UK(u, K_ACCENT));
    uint32_t face = armed ? UK(u, K_RECBG) : UK(u, K_KEY);
    uint32_t ic = armed ? 0xFFFFFF : red ? UK(u, K_RED) : UK(u, K_TEXT);
    uint32_t tc = armed ? 0xFFFFFF : UK(u, K_KEYTEXT);
    if (dim) {
        ic = ui_mix(ic, face, 0.65f);
        tc = ui_mix(tc, face, 0.6f);
    }
    float k = fminf(2.5f, fmaxf(1.45f, 1.45f * fminf(h, w) / 66));       /* the glyph grows with the key */
    ui_icon_k(u, icon, x + w / 2, y + h / 2 - 4 - 4 * k / 1.45f, k, ic);
    ui_clip(u, x + 2, y, w - 4, h);
    ui_str_c(u, (ui_font){ T_SEMI, 0, h >= 96 ? 11 : 10, 0.12f }, x + w / 2, y + h - (h >= 96 ? 17 : 14), label, tc);
    ui_unclip(u);
    if (lit) {
        ui_circle_a(u, x + w - 10, y + 10, 5.5f, UK(u, K_ACCENT), 0.25f);
        ui_circle(u, x + w - 10, y + 10, 3, UK(u, K_ACCENT));
    }
    if (!id || dim) u->tip_off = 1;
    else ui_hit(u, x, y, w, h, id, 0);
}

static void draw_keys(app *a, const record_dock_view *v, float x, float y, float w, float h)
{
    ui *u = &a->ui;
    const ui_theme *t = u->t;
    const dock_status *d = &v->st;
    int conn = d->connected;
    float top = ui_panel(u, x, y, w, h, "Keys", NULL);
    float room = y + h - top;
    /* the readout over a row of four keys, as one block in the middle of the panel; they grow
     * with the panel up to a size */
    float lcd_h = room >= 420 ? 76 : room >= 300 ? 64 : room >= 230 ? 54 : 44;
    float kw = fminf(180, fmaxf(60, (w - 48 - 3 * KEY_GAP) / 4));
    float kh = fminf(fminf(150, kw * 0.95f), fmaxf(66, room - 10 - lcd_h - 14 - 12 - 16 - 10));
    if (kh < 66) kh = 66;
    float bw = 4 * kw + 3 * KEY_GAP, bh = lcd_h + 16 + kh + 14 + 14;
    float bx = x + roundf((w - bw) / 2), by = top + fmaxf(10, roundf((room - bh) / 2));

    /* the readout: what the dock pressed last (the recorder itself says nothing) */
    uint32_t lc = ui_lcd(u, bx, by, bw, lcd_h, UK(u, K_ACCENT));
    uint32_t ldim = t->lcd ? ui_mix(lc, t->lcd_bg, 0.55f) : UK(u, K_DIM);
    const char *word = "NO DOCK";
    int icon = -1;
    if (conn) {
        if (d->review) { word = "REVIEW"; icon = ICON_REWIND; }
        else if (d->pressed_known && d->pressed == DOCK_POS_PLAY) { word = "PLAY"; icon = ICON_PLAY; }
        else if (d->pressed_known && d->pressed == DOCK_POS_REC) { word = "REC"; icon = ICON_RECORD; }
        else if (d->pressed_known && d->pressed == DOCK_POS_STOP) { word = "STOP"; icon = ICON_STOP; }
        else word = DASH;
    }
    ui_font big = { T_MONO, 0, lcd_h >= 76 ? 36 : lcd_h >= 54 ? 28 : 22, 0.04f };
    float lx = bx + 16, lcy = by + lcd_h / 2;
    uint32_t wc = !conn ? ldim : icon == ICON_RECORD && !t->lcd ? UK(u, K_RED) : lc;
    if (icon >= 0) {
        float ik = lcd_h >= 76 ? 1.7f : lcd_h >= 54 ? 1.35f : 1.1f;
        ui_icon_k(u, icon, lx + 9 * ik / 1.35f, lcy, ik, wc);
        lx += 30 * ik / 1.35f;
    }
    float ww = ui_str(u, big, lx, lcy + 1, word, wc);
    /* right: what it is, and what goes on */
    char sub[96] = "";
    uint32_t sc = ldim;
    if (v->rec_armed) {
        snprintf(sub, sizeof sub, "PRESS REC AGAIN");
        sc = t->lcd ? lc : UK(u, K_RED);
    } else if (v->running) {
        const char *ph = v->copy == CT_REWIND ? "REWINDING" : v->copy == CT_COPYING ? "COPYING" : "STARTING";
        snprintf(sub, sizeof sub, "COPY WHOLE TAPE" DOT "%s", ph);
        sc = lc;
    } else if (conn) {
        snprintf(sub, sizeof sub, "%.90s", d->port);
    }
    float rx = bx + bw - 14, rmax = bw - (lx - bx) - ww - 40;
    if (rmax > 60 && conn) {
        ui_font lf = ui_label_font(u), mf = ui_f(T_MONO, 11);
        const char *what = "Last key the dock pressed";
        float tw = fminf(rmax, ui_str_w(u, lf, what));
        if (lcd_h >= 54 && sub[0]) {
            ui_str_fit(u, lf, rx - tw, lcy - 9, tw, what, ldim);
            float sw = fminf(rmax, ui_str_w(u, mf, sub));
            ui_str_fit(u, mf, rx - sw, lcy + 9, sw, sub, sc);
        } else if (sub[0]) {
            float sw = fminf(rmax, ui_str_w(u, mf, sub));
            ui_str_fit(u, mf, rx - sw, lcy, sw, sub, sc);
        } else {
            ui_str_fit(u, lf, rx - tw, lcy, tw, what, ldim);
        }
    }
    ui_hit(u, bx, by, bw, lcd_h, DH_NONE_TIP, 0);
    ui_tip(u, "The key the dock pressed last, not what the tape is doing: the recorder gives no feedback");

    /* the four keys */
    float ky = by + lcd_h + 16, kx = bx;
    int off = !conn, run = v->running;
    int pr = d->pressed_known ? (int)d->pressed : (int)DOCK_POS_UNKNOWN;
    hw_key(u, kx, ky, kw, kh, ICON_REWIND, "REVIEW", 0, conn && (d->review || v->review_held), off || run, 0, DH_REVIEW);
    if (!off && !run) ui_tip(u, "Rewind. Hold it down to rewind while you hold; a quick click rewinds for the whole Rewind time (STOP ends it)");
    kx += kw + KEY_GAP;
    hw_key(u, kx, ky, kw, kh, ICON_PLAY, "PLAY", 0, conn && !d->review && pr == DOCK_POS_PLAY, off || run, 0, DH_PLAY);
    if (!off && !run) ui_tip(u, "Presses PLAY on the recorder. The lit dot marks the key the dock pressed last, not what the tape is doing");
    kx += kw + KEY_GAP;
    hw_key(u, kx, ky, kw, kh, ICON_STOP, "STOP", 0, conn && !d->review && pr == DOCK_POS_STOP, off, 0, DH_STOP);
    if (!off) ui_tip(u, run ? "Stops the recorder and ends the copy; what was copied is kept for Review" : "Presses STOP on the recorder");
    kx += kw + KEY_GAP;
    hw_key(u, kx, ky, kw, kh, ICON_RECORD, v->rec_armed ? "SURE?" : "REC", 1, conn && !d->review && pr == DOCK_POS_REC,
           off || run, v->rec_armed && !off && !run, DH_REC);
    if (!off && !run) ui_tip(u, "REC records over what is on the tape. It asks every time: press it twice");

    /* one line under them */
    float hy = ky + kh + 14 + 7;
    ui_font f = ui_f(T_SANS, 11);
    if (v->rec_armed && !off && !run)
        ui_str_fit(u, ui_f(T_SEMI, 11), bx, hy, bw, "REC records over the tape. Press REC again within 5 s to confirm", UK(u, K_RED));
    else if (off)
        ui_str_fit(u, f, bx, hy, bw, "No dock: the keys work once the dock is connected", UK(u, K_DIM));
    else if (run)
        ui_str_fit(u, f, bx, hy, bw, "Copy whole tape is pressing the keys: STOP ends it", UK(u, K_DIM));
    else if (!v->remote)
        ui_str_fit(u, f, bx, hy, bw, "The keys work with the recorder's MAN " DOT " REMOTE switch on REMOTE (say so under On the recorder)", UK(u, K_ORANGE));
    else
        ui_str_fit(u, f, bx, hy, bw, "The lit key is the one the dock pressed last: the recorder itself gives no feedback", UK(u, K_DIM));
}

static void draw_copy(app *a, const record_dock_view *v, float x, float y, float w, float h)
{
    ui *u = &a->ui;
    float top = ui_panel(u, x, y, w, h, "Copy whole tape", v->target);
    float px = x + 16, pr = x + w - 16, cy = top + fmaxf(14, roundf((y + h - top - (34 + 18 + 10 + 16 + 8)) / 2));
    ui_clip(u, x + 1, top, w - 2, y + h - 1 - top);
    /* the rewind time, left; the button, right */
    char rwt[16];
    fmt_mmss(rwt, sizeof rwt, v->rewind_s);
    float lw = ui_label(u, px, cy + 17, "Rewind", UK(u, K_DIM));
    float bx = px + lw + 12, ky = cy + 6;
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
    bx += 44;
    const char *bl = v->running ? "Cancel copy" : "Copy whole tape";
    float kw = fmaxf(ui_key_w(u, bl), 150);
    if (pr - kw < bx + 16) kw = fmaxf(100, pr - bx - 16);
    if (v->running) {
        ui_key(u, pr - kw, cy, kw, 34, bl, KEY_PLAIN, 0, DH_COPY, 0);
        ui_tip(u, "Stops the recorder and ends the copy; what was copied is kept for Review");
    } else {
        int off = !v->st.connected;                     /* greyed; with a dock but not ready, it says why when clicked */
        ui_key(u, pr - kw, cy, kw, 34, bl, off ? KEY_PLAIN : KEY_GO, off || v->blocked != NULL, off ? 0 : DH_COPY, 0);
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

/* The heights of the Dock panel's two parts at width pw (inside): the state, and the level. */
static float status_h(ui *u, const record_dock_view *v, float pw)
{
    float h = 10 + 30 + 3 * 20 + lines_of(u, looked_in(v), pw - label_col(u), 2) * LINE_H + 6;
    if (!v->st.connected) h += 4 + lines_of(u, HINT, pw, 5) * LINE_H + 4;
    return h;
}
#define LEVEL_H (12 + 20 + 16 + 3 + 12 + 10)
/* side by side (the level beside the state) from this inside width */
#define DOCK_TWO_COLS 560

/* The Dock panel's height for width w. */
static float dock_h(ui *u, const record_dock_view *v, float w)
{
    float pw = w - 28;
    if (pw >= DOCK_TWO_COLS) return UI_STRIP + 1 + fmaxf(status_h(u, v, (pw - 28) / 2), 10 + LEVEL_H) + 8;
    return UI_STRIP + 1 + status_h(u, v, pw) + 6 + 1 + LEVEL_H + 4;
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
    cy += (nl > 1 ? nl : 1) * LINE_H + 6;
    if (!conn) {
        all = ui_wrap(u, f, HINT, pw, sp, 8);
        nl = all > 5 ? 5 : all;
        cy += 4;
        for (int l = 0; l < nl; l++) ui_strn(u, f, px, cy + 7 + l * LINE_H, HINT + sp[l].start, sp[l].len, UK(u, K_TEXT));
    }
}

static void draw_dock(app *a, dockscreen *s, const record_dock_view *v, float x, float y, float w, float h)
{
    ui *u = &a->ui;
    int conn = v->st.connected;
    float top = ui_panel(u, x, y, w, h, "Dock", NULL);
    if (v->searching) {
        ui_hb(u, x + w - 6, y + UI_STRIP / 2 + 0.5f, "Search", conn ? UK(u, K_DIM) : UK(u, K_ACCENT), conn ? 0 : DH_SCAN, 0);
        if (!conn) ui_tip(u, "Look for the dock again now (it is looked for every few seconds anyway)");
    }
    float px = x + 14, pw = w - 28;
    ui_clip(u, x + 1, top, w - 2, y + h - 1 - top);
    if (pw >= DOCK_TWO_COLS) {
        /* the state on the left, the level on the right */
        float cw = (pw - 28) / 2;
        draw_status(a, v, px, top + 10, cw);
        ui_rect(u, px + cw + 14, top + 12, 1, y + h - top - 24, UK(u, K_ROWLINE));
        draw_level(a, s, v, px + cw + 28, top + 10 + 30 + 2, cw);
    } else {
        float sh = status_h(u, v, pw);
        draw_status(a, v, px, top + 10, pw);
        float cy = top + sh + 6;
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
    /* the lower row: Dock | On the recorder (tabs when they do not fit side by side) */
    lay_spec row = { LAY_ROW, 8, 2, {
        { .weight = DOCK_W, .min = DOCK_MIN_W },
        { .weight = REC_W, .min = REC_MIN_W, .max = REC_MAX_W },
    }, .tabs = 1, .tab_def = TAB_DOCKP, .label = { "Dock", "On the recorder" } };
    /* its height: what the Dock panel needs at the width it gets */
    float size[LAY_SLOTS];
    float dock_w = w;
    if (DOCK_MIN_W + 8 + REC_MIN_W <= w) {
        lay_solve(&row, ls->w[2], w, size);
        dock_w = size[0];
    }
    float low = fmaxf(dock_h(u, &v, dock_w), REC_H);
    /* Keys and Copy whole tape above it; the two as tabs when the window is too short */
    lay_spec root = { LAY_COL, 8, 2, {
        { .weight = fmaxf(TOP_MIN, h - 8 - low), .min = TOP_MIN },
        { .weight = low, .min = low, .max = low + 60 },
    }, .tabs = 1, .tab_def = TAB_MAIN, .label = { "Keys", "Dock" } };
    lay_rect r[2];
    lay_resolve(&a->lay, ls, 0, &root, x, y, w, h, r);
    if (r[0].w > 0) {
        lay_spec col = { LAY_COL, 8, 2, {
            { .weight = fmaxf(KEYS_MIN, r[0].h - 8 - COPY_H), .min = KEYS_MIN },
            { .weight = COPY_H, .min = COPY_MIN, .max = COPY_H + 40 },
        }, .tabs = 1, .tab_def = TAB_KEYS, .label = { "Keys", "Copy whole tape" } };
        lay_rect c[2];
        lay_resolve(&a->lay, ls, 1, &col, r[0].x, r[0].y, r[0].w, r[0].h, c);
        if (c[0].w > 0) draw_keys(a, &v, c[0].x, c[0].y, c[0].w, c[0].h);
        if (c[1].w > 0) draw_copy(a, &v, c[1].x, c[1].y, c[1].w, c[1].h);
    }
    if (r[1].w > 0) {
        lay_rect c[2];
        lay_resolve(&a->lay, ls, 2, &row, r[1].x, r[1].y, r[1].w, r[1].h, c);
        if (c[0].w > 0) draw_dock(a, s, &v, c[0].x, c[0].y, c[0].w, c[0].h);
        if (c[1].w > 0) draw_recorder(a, &v, c[1].x, c[1].y, c[1].w, c[1].h);
    }
}

/* ---- input ---- */

/* Brings up the panel a key acts on, when the window shows tabs. */
static void show_keys(app *a)
{
    lay_show(&a->lay, &a->set.layout[LAY_DOCK], 0, TAB_MAIN);
    lay_show(&a->lay, &a->set.layout[LAY_DOCK], 1, TAB_KEYS);
}

static void show_copy(app *a)
{
    lay_show(&a->lay, &a->set.layout[LAY_DOCK], 0, TAB_MAIN);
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
    { "keys", "REVIEW rewinds while held down; a quick click rewinds for the whole Rewind time. REC records over the tape, so it asks twice. The lit key is the one the dock pressed last: the recorder gives no feedback." },
    { "level", "Input at the dock is the peak the dock measures, before the sound reaches this computer." },
    { "c", "Copy whole tape, or cancel it" },
    { "w", "rewind for the Rewind time (STOP ends it)" },
    { "s", "STOP on the recorder; during a copy: end it" },
};

const screen dock_screen = {
    "Dock", dk_create, dk_destroy, dk_draw, dk_event, NULL, NULL, dk_shown, dk_info,
    dk_transport, NULL, NULL, dk_help, (int)(sizeof dk_help / sizeof *dk_help)
};
