#include "help.h"

#include <stdio.h>
#include <string.h>

const help_row help_common[] = {
    { "1 2 3 4", "Library, Record, Review, Dock" },
    { "ctrl ,", "Preferences: style, size, library folder, recording quality, speech to text, reset" },
    { "ctrl + \xE2\x88\x92 0", "bigger, smaller, normal size" },
    { "ctrl q", "quit" },
    { "? F1 esc", "open and close this help" },
};
const int help_common_n = (int)(sizeof help_common / sizeof *help_common);

#define KEY_W 84
#define LINE 16
#define GAP 7

/* Height of the rows at width w; draws them when draw is set. */
static float rows(ui *u, const help_row *r, int n, float x, float y, float w, int draw)
{
    ui_font b = ui_body(u), m = ui_f(T_MONO, 12);
    float cy = y;
    for (int i = 0; i < n; i++) {
        ui_span sp[8];
        int nl = ui_wrap(u, b, r[i].what, w - KEY_W - 10, sp, 8);
        if (nl > 8) nl = 8;
        if (draw) {
            ui_str(u, m, x, cy + LINE / 2, r[i].key, UK(u, K_ACCENT));
            for (int k = 0; k < nl; k++)
                ui_strn(u, b, x + KEY_W + 10, cy + LINE / 2 + k * LINE, r[i].what + sp[k].start, sp[k].len,
                        UK(u, K_TEXT));
        }
        cy += nl * LINE + GAP;
    }
    return cy - y;
}

/* A thin bar at the right edge when the dialog is scrolled. */
static void scroll_bar(ui *u, float x, float y, float h, const app *a)
{
    if (a->dlg_max <= 0) return;
    float total = h + a->dlg_max, th = h * h / total, ty = y + (h - th) * a->dlg_scroll / a->dlg_max;
    ui_rrect_a(u, x, ty, 3, th, 1.5f, UK(u, K_DIM), 0.6f);
}

void help_draw(app *a, const screen *sc)
{
    ui *u = &a->ui;
    float w = a->lw - 24 < 560 ? a->lw - 24 : 560, inner = w - 28;
    float h1 = rows(u, sc->help, sc->n_help, 0, 0, inner, 0);
    float h2 = rows(u, help_common, help_common_n, 0, 0, inner, 0);
    float h = UI_STRIP + 1 + 14 + h1 + 8 + 1 + 12 + h2 + 14 - GAP;
    /* too tall for the window: two columns, the common keys at the end of the second */
    int split = -1;
    float cw = 0;
    if (h > a->lh - 40 && a->lw >= 900) {
        w = a->lw - 80 < 1000 ? a->lw - 80 : 1000;
        cw = (w - 28 - 24) / 2;
        float best = 1e9f;
        float tail = 8 - GAP + 1 + 12 + rows(u, help_common, help_common_n, 0, 0, cw, 0);
        for (int k = 1; k < sc->n_help; k++) {
            float hl = rows(u, sc->help, k, 0, 0, cw, 0) - GAP;
            float hr = rows(u, sc->help + k, sc->n_help - k, 0, 0, cw, 0) + tail;
            float m = hl > hr ? hl : hr;
            if (m < best) { best = m; split = k; h = UI_STRIP + 1 + 14 + m + 14; }
        }
    }
    /* still too tall: it scrolls (wheel, Page Up and Down, Home, End) */
    float full = h;
    if (h > a->lh - 40) h = a->lh - 40;
    a->dlg_max = full - h;
    if (a->dlg_scroll > a->dlg_max) a->dlg_scroll = a->dlg_max;
    if (a->dlg_scroll < 0) a->dlg_scroll = 0;
    float x = (float)(int)((a->lw - w) / 2), y = (float)(int)((a->lh - h) / 2);
    ui_shade sh = { 16, 48, 0.6f, 0x000000 };
    ui_shadow(u, x, y, w, h, u->t->r_panel, &sh);
    char title[64];
    snprintf(title, sizeof title, "Help \xC2\xB7 %s", sc->name);
    float top = ui_panel(u, x, y, w, h, title, NULL);
    ui_hit(u, x, y, w, h, HIT_DIALOG, 0);
    ui_hb(u, x + w - 8, y + UI_STRIP / 2, "Close", UK(u, K_ACCENT), HIT_DIALOG_CLOSE, 0);
    ui_clip(u, x, top, w, h - (top - y));
    float cy = top + 14 - a->dlg_scroll;
    if (split > 0) {
        float x2 = x + 14 + cw + 24;
        rows(u, sc->help, split, x + 14, cy, cw, 1);
        ui_rect(u, x + 14 + cw + 11, cy, 1, h - (top - y) - 28, UK(u, K_ROWLINE));
        float c2 = cy + rows(u, sc->help + split, sc->n_help - split, x2, cy, cw, 1);
        c2 += 8 - GAP;
        ui_rect(u, x2, c2, cw, 1, UK(u, K_ROWLINE));
        rows(u, help_common, help_common_n, x2, c2 + 13, cw, 1);
        ui_unclip(u);
        scroll_bar(u, x + w - 6, top, y + h - 4 - top, a);
        return;
    }
    cy += rows(u, sc->help, sc->n_help, x + 14, cy, inner, 1);
    cy += 8 - GAP;
    ui_rect(u, x + 14, cy, inner, 1, UK(u, K_ROWLINE));
    cy += 12;
    rows(u, help_common, help_common_n, x + 14, cy, inner, 1);
    ui_unclip(u);
    scroll_bar(u, x + w - 6, top, y + h - 4 - top, a);
}
