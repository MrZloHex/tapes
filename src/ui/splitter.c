#include "splitter.h"

enum { CUR_NONE, CUR_EW, CUR_NS };
static SDL_Cursor *cursor[3];
static int cursor_now = CUR_NONE;

int splitter_event(lay_frame *f, const SDL_Event *e)
{
    switch (e->type) {
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
        if (e->button.button != SDL_BUTTON_LEFT) return 0;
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

void splitter_draw(ui *u, lay_frame *f, int allowed)
{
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
