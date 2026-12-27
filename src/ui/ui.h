/* Immediate-mode drawing and widgets in logical pixels (the mockup's units),
 * painted through the current style (theme.h) at any scale: shapes and text are
 * drawn in device pixels, so every size stays sharp. Clickable things register
 * hit rectangles while drawing; input handlers look them up in the last drawn
 * frame with ui_hit_at (topmost = added last). Drop-down menus, knob dragging and
 * tooltips are handled here; the owner gets the result through ui_menu_event and
 * ui_knob_event. */
#ifndef UI_UI_H
#define UI_UI_H

#include <stdint.h>
#include <SDL3/SDL.h>

#include "font.h"
#include "theme.h"

enum { UI_HIT_CLICK, UI_HIT_KNOB, UI_HIT_TEXT };

typedef struct {
    float x, y, w, h;
    int id, arg;
    int kind;
    float value, step;      /* knobs: 0..1 and the wheel step */
    const char *tip;        /* tooltip (static text) */
} ui_hitbox;

typedef struct { int start, len; } ui_span;   /* byte range of a wrapped line */

/* text styles: role (face from the style), size in logical px, letter spacing in em */
enum { T_SANS, T_SEMI, T_MONO, T_LCD };     /* T_LCD: digits on an LCD window (the style's LCD face) */
typedef struct {
    uint8_t role, upper;
    float px, ls;
} ui_font;

/* The command key: Cmd on a Mac, Ctrl elsewhere (and its name in hints). */
#ifdef __APPLE__
#define UI_KMOD_CMD SDL_KMOD_GUI
#define UI_CMD "Cmd"
#else
#define UI_KMOD_CMD SDL_KMOD_CTRL
#define UI_CMD "Ctrl"
#endif

#define UI_MENU_MAX 128
#define UI_MENU_CELLS 8
#define UI_MENU_CELL 24             /* bytes of a cell's word ("More languages…") */
#define UI_MENU_ROWS 8
/* a panel's ui_menu_event index for cell c of its k-th setting (k counts its settings
 * from 0), and for its k-th switch (+ the new state) */
#define UI_MENU_SEG 1000
#define UI_MENU_TOGGLE 2000
#define UI_MENU_SEG_AT(k, c) (UI_MENU_SEG + (k) * UI_MENU_CELLS + (c))
#define UI_MENU_TOGGLE_AT(k, on) (UI_MENU_TOGGLE + (k) * 2 + (on))
#define UI_MENU_SEG_PAD 8           /* a panel's setting cells: room beside their text */
typedef struct {
    char name[72], info[56];
    int dim;                        /* greyed: shown, but nothing to choose (ui_menu_dim_last) */
} ui_menu_item;

enum { UI_ROW_SEG = 1, UI_ROW_TOGGLE, UI_ROW_READ, UI_ROW_RULE };
typedef struct {
    int kind, gap;                  /* gap: only its room, so rows below stay put */
    int ord;                        /* among rows of its kind (gaps too): the index it answers with */
    char label[64], unit[64];       /* a reading's value is in unit */
    int n, sel, on;
    char cell[UI_MENU_CELLS][UI_MENU_CELL];
    float x, y, w, h, cell_x[UI_MENU_CELLS], cell_w[UI_MENU_CELLS];     /* where it was drawn */
} ui_menu_row;

typedef struct {
    int open, id, arg;
    float ax, ay, aw, ah;   /* the button it hangs from */
    int up, right;
    int n, sel, hover;
    int top, vis;           /* first row shown, rows that fit */
    ui_menu_item item[UI_MENU_MAX];
    float x, y, w, h;       /* where it was drawn */
    /* a panel (ui_menu_panel) stays open when something in it is chosen and can
     * have, under its list, rows: labelled segmented settings, switches, readings */
    int panel;
    float min_w;
    int nrows;
    ui_menu_row row[UI_MENU_ROWS];
    int focus, keys;                /* focus: 0 the list, i + 1 row i; keys: last used */
    float wheel;                    /* a touchpad's turn not yet worth a row */
} ui_menu;

typedef struct ui {
    SDL_Renderer *r;
    fonts *f;
    const ui_theme *t;
    const uint32_t *k;      /* t->k */
    float s;                /* device pixels per logical pixel */
    float w, h;             /* logical size of the frame */
    uint64_t now;           /* ms */
    float mx, my;           /* mouse, logical */
    int mouse_in;
    int band;               /* drawing on the toolbar band: keys take its edge colour if it is dark */
    int calm;               /* reduce motion (Preferences): nothing turns or runs by itself */
    ui_hitbox *hits;
    int n_hits, cap_hits;
    int hits_gen;               /* counts the frames (ui_begin): which frame the hit boxes are of */
    int tip_off;                /* the last control had no hit box: ui_tip does nothing */
    SDL_Rect clip[8];
    int n_clip;
    /* tooltips */
    int tip_id, tip_arg;
    uint64_t tip_since;
    int tip_show;           /* tests: show at once */
    /* drop-down menu */
    ui_menu menu;
    /* knob drag */
    int drag, drag_id, drag_arg;
    float drag_x, drag_y, drag_v0, drag_step;
    /* knob under the wheel: the one turned last, its turn not yet worth a step, and the value it
     * was given (later events before the next frame turn on from there) */
    int wheel_id, wheel_arg, wheel_hits;
    float wheel_acc, wheel_v;
    /* tests: with trace_on, every string drawn in the frame is kept, one per line */
    int trace_on;
    char *trace;
    size_t trace_len, trace_cap;
} ui;

void ui_init(ui *u, SDL_Renderer *r, fonts *f, int style);
void ui_free(ui *u);
void ui_set_style(ui *u, int style);
/* Starts a frame of w x h logical pixels at scale s; forgets last frame's hits. */
void ui_begin(ui *u, float s, float w, float h, uint64_t now_ms);
/* Draws what floats above everything: the open menu and the tooltip. */
void ui_end(ui *u);
/* When a tooltip will appear (0: none pending), so the owner can wake up for it. */
uint64_t ui_tip_due(const ui *u);

/* ---- colours ---- */
uint32_t ui_mix(uint32_t a, uint32_t b, float t);       /* a..b */
uint32_t ui_bright(uint32_t c, float f);                /* f > 1 lighter */
#define UK(u, role) ((u)->k[role])

/* ---- primitives ---- */
void ui_rect(ui *u, float x, float y, float w, float h, uint32_t rgb);
void ui_rect_a(ui *u, float x, float y, float w, float h, uint32_t rgb, float a);
void ui_rrect(ui *u, float x, float y, float w, float h, float r, uint32_t rgb);
void ui_rrect_a(ui *u, float x, float y, float w, float h, float r, uint32_t rgb, float a);
void ui_rrect_v(ui *u, float x, float y, float w, float h, float r, uint32_t top, uint32_t bot);
/* Box with a 1 px border: border colour outside, face inside. */
void ui_box(ui *u, float x, float y, float w, float h, float r, uint32_t face, uint32_t edge);
void ui_frame(ui *u, float x, float y, float w, float h, float r, uint32_t edge);   /* border only */
void ui_shadow(ui *u, float x, float y, float w, float h, float r, const ui_shade *sh);
void ui_inset(ui *u, float x, float y, float w, float h, float r, const ui_shade *sh);
void ui_line(ui *u, float x0, float y0, float x1, float y1, float w, uint32_t rgb);
void ui_line_a(ui *u, float x0, float y0, float x1, float y1, float w, uint32_t rgb, float a);
void ui_circle(ui *u, float cx, float cy, float r, uint32_t rgb);
void ui_circle_a(ui *u, float cx, float cy, float r, uint32_t rgb, float a);
void ui_ring(ui *u, float cx, float cy, float r, float w, uint32_t rgb);
void ui_hatch(ui *u, float x, float y, float w, float h);
/* A line through n points (graphs), and the area between it and a level y = base; a dashed line. */
void ui_polyline(ui *u, const float *x, const float *y, int n, float w, uint32_t rgb, float a);
void ui_area(ui *u, const float *x, const float *y, int n, float base, uint32_t rgb, float a);
void ui_dashed(ui *u, float x0, float y0, float x1, float y1, float w, float dash, float gap, uint32_t rgb, float a);
/* n columns side by side from x, colw wide each: column i from top[i] to bot[i], in rgb[i]; one draw. */
void ui_columns(ui *u, float x, float colw, int n, const float *top, const float *bot, const uint32_t *rgb, float a);
void ui_dashed_poly(ui *u, const float *x, const float *y, int n, float w, float dash, float gap, uint32_t rgb, float a);
void ui_clip(ui *u, float x, float y, float w, float h);
void ui_unclip(ui *u);
/* device pixel helpers for drawings with their own geometry */
float ui_px(const ui *u, float v);

/* ---- text (cy is the vertical centre of the line) ---- */
ui_font ui_f(int role, float px);
ui_font ui_body(const ui *u);                           /* body text of the style */
ui_font ui_label_font(const ui *u);                     /* small uppercase label */
float ui_ascent(ui *u, ui_font f);
float ui_str_w(ui *u, ui_font f, const char *s);
float ui_strn_w(ui *u, ui_font f, const char *s, int n);
float ui_strn(ui *u, ui_font f, float x, float cy, const char *s, int n, uint32_t rgb);
float ui_str(ui *u, ui_font f, float x, float cy, const char *s, uint32_t rgb);
void ui_str_r(ui *u, ui_font f, float right, float cy, const char *s, uint32_t rgb);
void ui_str_c(ui *u, ui_font f, float cx, float cy, const char *s, uint32_t rgb);
/* Cut to maxw with a trailing "…" when it does not fit; returns the drawn width. */
float ui_str_fit(ui *u, ui_font f, float x, float cy, float maxw, const char *s, uint32_t rgb);
/* Lines of at most maxw at spaces ('\n' forces one); returns the total count. */
int ui_wrap(ui *u, ui_font f, const char *s, float maxw, ui_span *lines, int max);
/* What measuring and wrapping in f depends on besides the text (the face the style gives it, its
 * size and spacing in device pixels, the scale): text measured under equal keys measures alike,
 * so a key kept with a wrap tells whether it still holds. */
typedef struct {
    int face, upper;
    float px, ls, s;
} ui_text_key;
ui_text_key ui_text_key_of(ui *u, ui_font f);
int ui_text_key_eq(ui_text_key a, ui_text_key b);
int ui_str_hit(ui *u, ui_font f, const char *s, int n, float dx);
float ui_label(ui *u, float x, float cy, const char *s, uint32_t rgb);   /* .lb */
float ui_label_w(ui *u, const char *s);

/* ---- hits ---- */
ui_hitbox *ui_hit(ui *u, float x, float y, float w, float h, int id, int arg);
void ui_tip(ui *u, const char *tip);                    /* for the last hit */
const ui_hitbox *ui_hit_at(const ui *u, float x, float y);
/* Cuts the hit boxes added since the n_hits was first to the rectangle, and drops those outside it
 * (a scrolled panel's controls that are out of view). */
void ui_hits_clip(ui *u, int first, float x, float y, float w, float h);
int ui_hover(const ui *u, float x, float y, float w, float h);

/* ---- widgets ---- */
#define UI_STRIP 26
/* Panel with a title strip (title NULL: none); returns the content top. */
float ui_panel(ui *u, float x, float y, float w, float h, const char *title, const char *meta);
/* The same with a title strip sh high (one that holds keys); ui_strip_rgb: the strip's colour at
 * f (0..1) across it, for what is drawn over it. */
float ui_panel_strip(ui *u, float x, float y, float w, float h, const char *title, const char *meta, float sh);
uint32_t ui_strip_rgb(const ui *u, float f);
enum { KEY_PLAIN, KEY_GO, KEY_REC, KEY_RECREADY, KEY_PLAYING, KEY_ON };
float ui_key_w(ui *u, const char *label);
/* Button (.btn) of height h; returns its width (w <= 0: fits the label). */
float ui_key(ui *u, float x, float y, float w, float h, const char *label, int kind, int dim, int id, int arg);
/* Key face only, for icon keys. */
void ui_key_face(ui *u, float x, float y, float w, float h, int kind, int hover);
/* A transport key, as on the toolbar: an icon (in icol) on a key face w x UI_TP_H. dim: greyed,
 * veiled in veil (the colour around it), no hover. id 0: no hit box and no tooltip. */
#define UI_TP_H 30
void ui_tp_key(ui *u, float x, float y, float w, int icon, uint32_t icol, int kind, int dim, uint32_t veil, int id,
               int arg, const char *tip);
/* Segmented choice: n equal parts across w, hit arg = index; dim: bit i dims
 * part i (-1 all). */
/* the pieces of a segmented control, for one with cells of its own widths */
typedef struct { float x, y, w, h; } ui_segbox;     /* the inside of the frame */
uint32_t ui_key_edge(const ui *u);                  /* the edge of keys here (the band has its own) */
void ui_seg_frame(ui *u, float x, float y, float w, float h, ui_segbox *g);
void ui_seg_cell(const ui *u, const ui_segbox *g, const float *weight, int n, int i, float *cx, float *cw);
void ui_seg_face(ui *u, const ui_segbox *g, float cx, float cw, uint32_t face);
/* One cell of a segmented control in the style's look (the accent fill, or a raised face with
 * a short accent bar); returns the colour for its text. */
uint32_t ui_seg_cell_look(ui *u, const ui_segbox *g, float cx, float cw, int on, int hover, int dim);
void ui_seg(ui *u, float x, float y, float w, float h, const char *const *labels, int n, int sel, int dim,
            int id);
float ui_seg_w(ui *u, const char *const *labels, int n, float pad);
void ui_led(ui *u, float x, float cy, int on, uint32_t on_rgb, int round);
/* LED toggle (.tg): LED, label and optional dim note; returns its width. */
float ui_toggle(ui *u, float x, float cy, const char *label, const char *note, int on, int dim, int id, int arg);
/* Well (.fld/.ddb): face and border. */
void ui_well(ui *u, float x, float y, float w, float h, float r, int hover);
/* Drop-down button: a dim label, the value and a chevron on the right (id 0:
 * not clickable, no hover). */
void ui_dd(ui *u, float x, float y, float w, float h, const char *label, const char *value, int id, int arg);
/* Header button (.hb): small text button in a title strip; returns its width. */
float ui_hb(ui *u, float right, float cy, const char *label, uint32_t rgb, int id, int arg);
/* Knob (44 x 44 at x, y); value 0..1, steps for the wheel. */
void ui_knob(ui *u, float x, float y, float value, int steps, int id, int arg);
/* The same, size x size (a smaller or larger one). */
void ui_knob_sized(ui *u, float x, float y, float size, float value, int steps, int id, int arg);
/* The same, drawn quieter (its tool is off: a grey pointer and scale). */
void ui_knob_dim(ui *u, float x, float y, float size, float value, int steps, int id, int arg, int dim);
/* The selected row of a table: its ground, and (where the style has it) a short accent mark at its left. */
void ui_row_sel(ui *u, float x, float y, float w, float h);
/* Jog wheel of d x d at x, y, its grip turned by `turns` (1 = a full turn); a
 * plain hit box (id 0: none), which the owner drags and turns itself. */
void ui_jog(ui *u, float x, float y, float d, float turns, int id, int arg);
/* A level meter with its well, in the style's own look (theme.h). The levels are
 * fractions of the 48 dB scale: peak and rms (< 0: not known) are what is heard
 * now, hold is the held peak (< 0: none). */
void ui_meter_v(ui *u, float x, float y, float w, float h, float peak, float rms, float hold);
void ui_meter_h(ui *u, float x, float y, float w, float h, float peak, float rms, float hold);
/* The same, as a plain bar in one colour (Review's hiss between the words). */
void ui_meter_bar_h(ui *u, float x, float y, float w, float h, float frac, uint32_t rgb);
/* LCD window (deck, L400) or the dark time display; returns the text colour. */
uint32_t ui_lcd(ui *u, float x, float y, float w, float h, uint32_t text_rgb);
/* Waveform bars from v (normalised to its max), centred vertically. */
void ui_bars(ui *u, float x, float y, float w, float h, const float *v, int n, float gap, int played,
             uint32_t on, uint32_t off);
/* Icons (logical size about 14). */
enum { ICON_PREV, ICON_NEXT, ICON_PLAY, ICON_PAUSE, ICON_STOP, ICON_RECORD, ICON_GEAR, ICON_CHEVRON,
       ICON_CHECK, ICON_SEARCH, ICON_PLUS, ICON_MARK,
       /* Review's editing and deck keys */
       ICON_CUT, ICON_JOIN, ICON_UNDO, ICON_RESPLIT, ICON_START, ICON_END, ICON_NUDGE_L, ICON_NUDGE_R,
       ICON_BACK, ICON_FWD, ICON_LOOP, ICON_ZOOM_IN, ICON_ZOOM_OUT,
       /* Record's deck keys: two triangles pointing left */
       ICON_REWIND };
void ui_icon(ui *u, int icon, float cx, float cy, uint32_t rgb);
/* The same, k times the size (the deck keys use bigger ones). */
void ui_icon_k(ui *u, int icon, float cx, float cy, float k, uint32_t rgb);

/* ---- drop-down menus ---- */
void ui_menu_open(ui *u, int id, int arg, float ax, float ay, float aw, float ah, int up, int right);
void ui_menu_add(ui *u, const char *name, const char *info, int selected);
/* The row just added is greyed: a click or Enter on it does nothing (the menu stays open). */
void ui_menu_dim_last(ui *u);
void ui_menu_close(ui *u);
int ui_menu_is_open(const ui *u, int id);
/* Makes the open menu a panel; opening it again while it is open keeps the
 * keyboard's place. min_w: narrowest. Its rows follow, top down, from the list. */
void ui_menu_panel(ui *u, float min_w);
/* A setting: a label (and a unit on the right) over a segmented switch; with
 * no cells (n 0), the unit is a plain line of text where the switch would be. */
void ui_menu_seg(ui *u, const char *label, const char *unit, const char *const *cells, int n, int sel);
void ui_menu_toggle(ui *u, const char *label, int on);
void ui_menu_reading(ui *u, const char *label, const char *value);
void ui_menu_gap(ui *u, int kind);      /* the room of a UI_ROW_SEG or UI_ROW_TOGGLE left empty */
void ui_menu_rule(ui *u);               /* a hairline between parts */
/* Feeds an event to an open menu. Returns 0: not for the menu; 1: used (closed,
 * moved); 2: an item was chosen (*id, *arg, *index): a list row, or in a panel
 * UI_MENU_SEG_AT(setting, cell) or UI_MENU_TOGGLE_AT(switch, its new state) (it stays open).
 * Panel keys: Up/Down through the rows, the setting and the switch, Tab and
 * Shift+Tab between them, Left/Right change the setting, Enter/Space choose or
 * flip, Esc closes. */
int ui_menu_event(ui *u, const SDL_Event *e, int *id, int *arg, int *index);

/* ---- the wheel ----
 * A mouse wheel turns in notches of 1; a touchpad (and a fine wheel) sends many events of a small
 * part of one. Everything moves in proportion, so a notch moves as before and a touchpad smoothly. */
/* The turn to scroll content by: y > 0 up (away from the user), x > 0 to the right, as the system
 * sends it (natural scrolling included). With hand, as the hand moved (natural scrolling undone):
 * for knobs, sliders and the jog wheel, which turn the way the finger goes. */
void ui_wheel_d(const SDL_MouseWheelEvent *w, int hand, float *dx, float *dy);
/* Adds d to *acc and takes out the whole units in it (a turn the other way starts afresh): what a
 * list that moves by whole rows moves now; the rest waits for the next event. */
int ui_wheel_take(float *acc, float d);
/* Two fingers drawn apart or together on a touchpad (SDL_EVENT_PINCH_*, SDL 3.4 and later). */
#define UI_HAS_PINCH SDL_VERSION_ATLEAST(3, 4, 0)

/* ---- knobs ---- */
/* Feeds mouse events. Returns 0: not a knob event; 1: used, no change; 2: new
 * value (*v); 3: reset to the starting value (double click). */
int ui_knob_event(ui *u, const SDL_Event *e, int *id, int *arg, float *v);

#endif
