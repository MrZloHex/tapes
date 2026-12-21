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
    ui_segbox g;
    ui_seg_frame(u, s->strip.x, s->strip.y, s->strip.w, s->strip.h, &g);
    ui_font nf = { T_SEMI, (uint8_t)u->t->sg_upper, 11, u->t->sg_ls };
    for (int k = 0; k < s->sp.n; k++) {
        lay_rect r;
        if (!lay_tab_rect(s, k, &r)) continue;
        int nv = 0, at = 0;
        for (int j = 0; j < s->sp.n; j++) {
            if (s->sp.item[j].hidden) continue;
            if (j < k) at++;
            nv++;
        }
        float bx, cw;
        ui_seg_cell(u, &g, NULL, nv, at, &bx, &cw);
        int on = k == s->sel;
        uint32_t face = on ? UK(u, K_ACCENT) : UK(u, K_KEY), tc = on ? UK(u, K_ONACCENT) : UK(u, K_KEYTEXT);
        if (!on && allowed && ui_hover(u, bx, g.y, cw, g.h)) face = ui_bright(face, 1.1f);
        ui_seg_face(u, &g, bx, cw, face);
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
