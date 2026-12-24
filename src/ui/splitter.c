#include "splitter.h"

enum { CUR_NONE, CUR_EW, CUR_NS };
static SDL_Cursor *cursor[3];
static int cursor_now = CUR_NONE;

int splitter_event(lay_frame *f, const SDL_Event *e)
{
    switch (e->type) {
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
        if (e->button.button != SDL_BUTTON_LEFT) return 0;
        if (lay_tab_press(f, e->button.x, e->button.y)) return lay_take_changed(f) ? 2 : 1;
        if (!lay_press(f, e->button.x, e->button.y, e->button.clicks)) return 0;
        return lay_take_changed(f) ? 2 : 1;
    case SDL_EVENT_MOUSE_MOTION:
        return lay_move(f, e->motion.x, e->motion.y);
    case SDL_EVENT_MOUSE_BUTTON_UP:
        if (e->button.button != SDL_BUTTON_LEFT || !lay_release(f)) return 0;
        return lay_take_changed(f) ? 2 : 1;
    default:
        return 0;
    }
}

static void set_cursor(int kind)
{
    if (kind == cursor_now) return;
    if (kind != CUR_NONE && !cursor[kind])
        cursor[kind] = SDL_CreateSystemCursor(kind == CUR_EW ? SDL_SYSTEM_CURSOR_EW_RESIZE : SDL_SYSTEM_CURSOR_NS_RESIZE);
    cursor_now = kind;
    SDL_SetCursor(kind != CUR_NONE && cursor[kind] ? cursor[kind] : SDL_GetDefaultCursor());
}

/* The strip of a tab group: the segmented look, one equal cell per tab, the chosen one in the accent. */
static void draw_tabs(ui *u, const lay_split *s, int allowed)
{
    if (u->t->sg_lit) {
        /* a panel's title strip with text tabs: the chosen one in the panel's colour, lit along its top */
        const lay_rect *st = &s->strip;
        const ui_theme *t = u->t;
        float room = s->sp.tab_room > 0 ? s->sp.tab_room : 0;   /* the view paints its part of the strip */
        if (room > 0) ui_clip(u, st->x, st->y, st->w - room, st->h);
        ui_box(u, st->x, st->y, st->w, st->h, t->r_panel, t->strip_a, UK(u, K_EDGE));
        ui_rect(u, st->x + 1, st->y + st->h - 1, st->w - 2, 1, t->strip_edge ? t->strip_edge : UK(u, K_EDGE));
        if (room > 0) ui_unclip(u);
        for (int k = 0; k < s->sp.n; k++) {
            lay_rect r;
            if (!lay_tab_rect(s, k, &r)) continue;
            int on = k == s->sel, hov = !on && allowed && ui_hover(u, r.x, r.y, r.w, r.h);
            if (on) {
                ui_rect(u, r.x + 1, r.y + 1, r.w - 1, r.h - 1, t->pn_top);
                ui_rect(u, r.x + 1, r.y + 1, r.w - 1, 2, UK(u, K_ACCENT));
            }
            ui_font f = { (uint8_t)(on ? T_SEMI : T_SANS), 0, 12, 0 };
            ui_clip(u, r.x, r.y, r.w, r.h);
            ui_str_c(u, f, r.x + r.w / 2, r.y + r.h / 2 + 0.5f, s->sp.label[k] ? s->sp.label[k] : "",
                     on ? UK(u, K_TEXT) : hov ? UK(u, K_TEXT) : UK(u, K_DIM));
            ui_unclip(u);
        }
        return;
    }
    /* the cells where lay_tab_rect puts the tabs (where a click lands): tabs of their own widths
     * from the left, and the view's room at the right end left to the view */
    float wt[LAY_SLOTS], right = s->strip.x;
    int nv = 0;
    for (int k = 0; k < s->sp.n; k++) {
        lay_rect r;
        if (!lay_tab_rect(s, k, &r)) continue;
        wt[nv++] = r.w;
        if (r.x + r.w > right) right = r.x + r.w;
    }
    if (nv == 0) return;
    ui_segbox g;
    ui_seg_frame(u, s->strip.x, s->strip.y, right - s->strip.x, s->strip.h, &g);
    ui_font nf = { T_SEMI, (uint8_t)u->t->sg_upper, 11, u->t->sg_ls };
    for (int k = 0, at = 0; k < s->sp.n; k++) {
        lay_rect r;
        if (!lay_tab_rect(s, k, &r)) continue;
        float bx, cw;
        ui_seg_cell(u, &g, wt, nv, at++, &bx, &cw);
        int on = k == s->sel;
        uint32_t tc = ui_seg_cell_look(u, &g, bx, cw, on, allowed && ui_hover(u, bx, g.y, cw, g.h), 0);
        ui_clip(u, bx, g.y, cw, g.h);
        ui_str_c(u, nf, bx + cw / 2, g.y + g.h / 2, s->sp.label[k] ? s->sp.label[k] : "", tc);
        ui_unclip(u);
    }
}

void splitter_draw(ui *u, lay_frame *f, int allowed)
{
    for (int i = 0; i < f->n; i++)
        if (f->sp[i].tabbed) draw_tabs(u, &f->sp[i], allowed);
    lay_hover_at(f, allowed && u->mouse_in, u->mx, u->my);
    int i, a;
    lay_rect r;
    if (!allowed || !lay_active(f, &i, &a) || !lay_band(&f->sp[i], a, &r)) {
        set_cursor(CUR_NONE);
        return;
    }
    int row = f->sp[i].sp.dir == LAY_ROW;
    set_cursor(row ? CUR_EW : CUR_NS);
    /* a thin line in the middle of the gap, in the accent: fainter when only hovered */
    float alpha = f->dragging ? 0.95f : 0.6f;
    if (row) ui_rect_a(u, r.x + r.w / 2 - 1, r.y, 2, r.h, UK(u, K_ACCENT), alpha);
    else ui_rect_a(u, r.x, r.y + r.h / 2 - 1, r.w, 2, UK(u, K_ACCENT), alpha);
}

void splitter_shutdown(void)
{
    for (int k = 1; k < 3; k++) {
        if (cursor[k]) SDL_DestroyCursor(cursor[k]);
        cursor[k] = NULL;
    }
    cursor_now = CUR_NONE;
}
