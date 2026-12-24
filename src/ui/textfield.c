#include "textfield.h"

#include <stdlib.h>
#include <string.h>

#include "utf8.h"

static int reserve(textfield *t, int extra)
{
    if (t->len + extra + 1 <= t->cap) return 1;
    int nc = t->cap ? t->cap : 64;
    while (nc < t->len + extra + 1) nc *= 2;
    char *ns = realloc(t->s, (size_t)nc);
    if (!ns) return 0;
    t->s = ns;
    t->cap = nc;
    return 1;
}

void tf_init(textfield *t)
{
    memset(t, 0, sizeof *t);
    if (reserve(t, 0)) t->s[0] = 0;
}

void tf_free(textfield *t)
{
    free(t->s);
    memset(t, 0, sizeof *t);
}

void tf_set(textfield *t, const char *s)
{
    t->len = 0;
    t->cur = 0;
    t->first = 0;
    if (t->s) t->s[0] = 0;
    tf_insert(t, s ? s : "");
}

void tf_insert(textfield *t, const char *s)
{
    int n = (int)strlen(s);
    if (!reserve(t, n)) return;
    memmove(t->s + t->cur + n, t->s + t->cur, (size_t)(t->len - t->cur + 1));
    for (int i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        t->s[t->cur + i] = c < 0x20 || c == 0x7F ? ' ' : (char)c;
    }
    t->len += n;
    t->cur += n;
}

static void erase(textfield *t, int a, int b)
{
    if (b <= a) return;
    memmove(t->s + a, t->s + b, (size_t)(t->len - b + 1));
    t->len -= b - a;
    t->cur = a;
}

int tf_event(textfield *t, const SDL_Event *e)
{
    if (e->type == SDL_EVENT_TEXT_INPUT) {
        tf_insert(t, e->text.text);
        return TF_CHANGED;
    }
    if (e->type != SDL_EVENT_KEY_DOWN) return TF_IGNORED;
    SDL_Keymod mod = e->key.mod;
    switch (e->key.key) {
    case SDLK_RETURN: case SDLK_KP_ENTER: return TF_ENTER;
    case SDLK_ESCAPE: return TF_ESCAPE;
    case SDLK_TAB: return mod & SDL_KMOD_SHIFT ? TF_BACKTAB : TF_TAB;
    case SDLK_BACKSPACE:
        if (t->cur == 0) return TF_NONE;
        erase(t, utf8_prev(t->s, t->cur), t->cur);
        return TF_CHANGED;
    case SDLK_DELETE:
        if (t->cur >= t->len) return TF_NONE;
        erase(t, t->cur, utf8_next(t->s, t->len, t->cur));
        return TF_CHANGED;
    case SDLK_LEFT: t->cur = utf8_prev(t->s, t->cur); return TF_NONE;
    case SDLK_RIGHT: t->cur = utf8_next(t->s, t->len, t->cur); return TF_NONE;
    case SDLK_HOME: t->cur = 0; return TF_NONE;
    case SDLK_END: t->cur = t->len; return TF_NONE;
    case SDLK_V:
#ifdef __APPLE__
        if (mod & SDL_KMOD_GUI) {
#else
        if (mod & SDL_KMOD_CTRL) {
#endif
            char *clip = SDL_GetClipboardText();
            int changed = clip && *clip;
            if (changed) tf_insert(t, clip);
            SDL_free(clip);
            return changed ? TF_CHANGED : TF_NONE;
        }
        return TF_NONE;
    default:
        /* with Ctrl (Cmd on macOS) a key types nothing: it is for the app (Ctrl+Q, Ctrl+, ...) */
#ifdef __APPLE__
        if (mod & SDL_KMOD_GUI) return TF_IGNORED;
#else
        if (mod & SDL_KMOD_CTRL) return TF_IGNORED;
#endif
        /* other keys produce text input events (or nothing); keep them away from shortcuts */
        return TF_NONE;
    }
}

void tf_draw(ui *u, textfield *t, ui_font f, float x, float cy, float w, uint32_t rgb, int focused)
{
    /* scroll by whole characters so the cursor stays inside w */
    int total = utf8_count(t->s, t->len), ccol = utf8_count(t->s, t->cur);
    if (t->first > ccol) t->first = ccol;
    if (t->first > total) t->first = total;
    for (;;) {
        int a = utf8_offset(t->s, t->len, t->first);
        if (ui_strn_w(u, f, t->s + a, t->cur - a) <= w - 2 || t->first >= ccol) break;
        t->first++;
    }
    /* scroll back when there is room again */
    while (t->first > 0) {
        int a = utf8_offset(t->s, t->len, t->first - 1);
        if (ui_strn_w(u, f, t->s + a, t->len - a) > w - 2) break;
        t->first--;
    }
    int a = utf8_offset(t->s, t->len, t->first);
    ui_clip(u, x, cy - 12, w, 24);
    ui_strn(u, f, x, cy, t->s + a, t->len - a, rgb);
    if (focused) {
        float cx = x + ui_strn_w(u, f, t->s + a, t->cur - a);
        float hh = f.px * 0.75f;
        ui_rect(u, cx, cy - hh, 1.5f, 2 * hh, UK(u, K_ACCENT));
    }
    ui_unclip(u);
}

int tf_hit(ui *u, textfield *t, ui_font f, float dx)
{
    int a = utf8_offset(t->s, t->len, t->first);
    return a + ui_str_hit(u, f, t->s + a, t->len - a, dx);
}
