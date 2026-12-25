/* The five styles: one table of colours, faces and finishes per style, after the
 * approved mockups (docs/design/mockup/v2: demo-*.dc.html and skins-reference.py). Every
 * screen draws through it; nothing on a screen picks a colour of its own. */
#ifndef UI_THEME_H
#define UI_THEME_H

#include <stdint.h>

enum { STYLE_STUDIO, STYLE_LIGHT, STYLE_DECK, STYLE_CLASSIC, STYLE_L400, STYLE_COUNT };
#define STYLE_DEFAULT STYLE_DECK

/* Colour roles, named after what they paint in the studio style. */
enum {
    K_ROOT,         /* deepest ground: meters, time display */
    K_APP,          /* window ground, cassette window */
    K_PANEL,        /* panel face */
    K_STRIP,        /* panel title strip, menus, side cells */
    K_EDGE,         /* borders */
    K_KEY,          /* button face, selected row */
    K_TEXT,
    K_DIM,          /* secondary text */
    K_HEAD,         /* panel titles */
    K_KEYTEXT,      /* unselected segment text */
    K_ACCENT,       /* the one accent colour */
    K_ONACCENT,     /* text on the accent */
    K_RED,
    K_RECBG,        /* record key while recording */
    K_RECREADY,     /* record key, ready to record */
    K_ARMREADY,
    K_GREEN,
    K_YELLOW,
    K_ORANGE,
    K_WELL,         /* fields, lanes, cells */
    K_WELLHOVER,
    K_BAR,          /* toolbar, status bar, table head */
    K_ROWLINE,      /* table row lines */
    K_BLACK,        /* menu and time display borders */
    K_CLIPHEAD,     /* clip title (not selected), kept region */
    K_FAINT,        /* empty cells */
    K_ACCENTDIM,    /* selected clip, recorded lane */
    K_CLIPBODY,     /* clip body, dropped region */
    K_LIMIT,        /* level limit lines */
    K_CURSOR,       /* playhead in Review */
    K_LEDOFF,
    K_WAVE,         /* waveform bars */
    K_PLACEHOLDER,
    K_GRID,         /* lane grid lines */
    K_LCDEND,       /* counter after the side ended */
    K_SCOPE,        /* input scope bars */
    K_COUNT
};

/* Colours of the cassette drawing (named by their studio value). */
enum {
    C_SHELL_TOP, C_SHELL_BOT, C_SHELL_EDGE, C_DARK, C_PACK_SHADOW, C_HEADBLOCK, C_HEADBLOCK_EDGE, C_HOLE,
    C_GUIDE_MARK, C_SCREW_LINE, C_WINDOW, C_HUB_TAB, C_LABEL_STRIP, C_LABEL, C_LABEL_LINE, C_WINDOW_EDGE,
    C_PINCH, C_PINCH_LINE, C_METAL_HI, C_METAL_LO, C_BLACK, C_WHITE, C_PAD, C_PACK_A,
    C_PACK_B, C_PACK_EDGE, C_PACK_SHEEN, C_TAPE, C_FLOW, C_HUB_HI, C_HUB_LO, C_HUB_EDGE,
    C_HUB_RING, C_HUB_TEETH, C_HEAD_L, C_HEAD_HI, C_HEAD_R,
    C_COUNT
};

enum { KNOB_STUDIO, KNOB_LIGHT, KNOB_DECK, KNOB_CLASSIC, KNOB_L400 };
enum { STRIP_FILL, STRIP_CLEAR, STRIP_GRADIENT };

/* How a level meter looks (ui_meter_v / ui_meter_h): the kind, and the colours
 * it needs. lo, mid and hi are the lit colours below -12 dB, up to the limit
 * (-4 dB) and past it. */
enum { METER_VFD, METER_LCD, METER_SMOOTH, METER_STUDIO, METER_PRINT };
typedef struct {
    int kind;
    uint32_t ground, edge;      /* the well the meter sits in */
    uint32_t lo, mid, hi;
    uint32_t off;               /* unlit segments (segment kinds) */
    uint32_t hold;              /* peak-hold mark (0: the colour of its level) */
    uint32_t tick;              /* scale ticks (kinds that have them) */
} ui_meter_look;

typedef struct {
    float dy, blur, a;
    uint32_t rgb;
} ui_shade;

typedef struct ui_theme {
    int id;
    const char *key;            /* settings value */
    const char *name;           /* shown in Preferences */
    const uint32_t *k;          /* K_* */
    const uint32_t *cass;       /* C_* */
    int sans, semi, mono;       /* FACE_* */
    float base_px;              /* body text size */
    /* window, toolbar and status bar */
    uint32_t app_top, app_bot;
    uint32_t tb_top, tb_bot, tb_edge, tb_text, tb_dim, tb_mark;
    int tb_dark;                /* dark toolbar on a light body */
    uint32_t sb_top, sb_bot;
    int sb_clear;
    /* panels */
    uint32_t pn_top, pn_bot;
    float r_panel, pn_hi;       /* inset top highlight (white alpha) */
    ui_shade pn_shadow;
    int strip;
    uint32_t strip_a, strip_b, strip_text;
    float strip_px, strip_ls, strip_line;   /* line under a clear strip (white alpha) */
    int strip_semi;
    float lb_ls;
    int lb_semi;
    /* keys */
    float r_key, key_ls;
    int key_upper;
    float bev_hi;               /* top highlight, white alpha */
    float bev_lo, bev_lo_w;     /* bottom shade */
    uint32_t bev_lo_rgb;
    ui_shade key_shadow;
    /* segmented choice */
    float sg_pad, r_sg, r_sgb, sg_ls, sg_hi, sg_lo;
    int sg_upper;
    int led_round;
    /* wells: fields, drop-downs, lanes, cells */
    float r_field, r_lane, r_hb;
    ui_shade well_inset;
    /* LCD windows (time display, counter) */
    int lcd;
    uint32_t lcd_bg, lcd_edge, lcd_text;
    float lcd_inset;
    /* menus */
    uint32_t menu_bg;
    ui_shade menu_shadow;
    ui_meter_look meter;
    int knob;
    uint32_t hatch;
    float hatch_a;
    int cass_outline_label;     /* classic: dark label with a green edge */
    float cass_shadow;
    uint32_t swatch[3];         /* Preferences: ground, panel, accent */
    /* the workstation look (the default style; 0 everywhere else: the older look) */
    int lcd_face;               /* FACE_* of the digits on LCD windows (T_LCD; 0: the mono face) */
    float key_px;               /* key labels (0: base_px) */
    float key_grad;             /* key faces this much lighter at the top, darker at the bottom */
    uint32_t strip_edge;        /* the line under a filled title strip (0: K_EDGE) */
    int meta_sans;              /* a strip's meta text in the body face, meta_px (else mono 11) */
    float meta_px;
    int sg_lit;                 /* the chosen cell of a segmented control: a raised face with a short
                                 * accent bar under its text (else filled with the accent) */
    uint32_t sg_on_top, sg_on_bot, sg_on_text;
    int led_glow;               /* lights: small, with a glow when on */
    uint32_t row_sel;           /* the selected row of a table (0: K_KEY) */
    float lb_px;                /* small labels (0: 10) */
} ui_theme;

const ui_theme *theme_get(int id);
/* STYLE_* for a settings key ("studio", "light", "deck", "classic", "l400"); -1 if unknown. */
int theme_find(const char *key);

#endif
