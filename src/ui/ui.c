#include "ui.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gfx.h"
#include "utf8.h"

#define PI_F 3.14159265358979f
#define TIP_DELAY 600

void ui_init(ui *u, SDL_Renderer *r, fonts *f, int style)
{
    memset(u, 0, sizeof *u);
    u->r = r;
    u->f = f;
    u->s = 1;
    ui_set_style(u, style);
    SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_BLEND);
}

void ui_free(ui *u)
{
    free(u->hits);
    free(u->trace);
    u->hits = NULL;
    u->trace = NULL;
}

void ui_set_style(ui *u, int style)
{
    u->t = theme_get(style);
    u->k = u->t->k;
}

void ui_begin(ui *u, float s, float w, float h, uint64_t now_ms)
{
    u->s = s > 0 ? s : 1;
    u->w = w;
    u->h = h;
    u->now = now_ms;
    u->n_hits = 0;
    u->hits_gen++;
    u->n_clip = 0;
    u->trace_len = 0;
    if (u->trace) u->trace[0] = 0;
    SDL_SetRenderScale(u->r, 1, 1);
    SDL_SetRenderClipRect(u->r, NULL);
    SDL_SetRenderDrawBlendMode(u->r, SDL_BLENDMODE_BLEND);
}

/* ---- colours ---- */

uint32_t ui_mix(uint32_t a, uint32_t b, float t)
{
    if (t <= 0) return a;
    if (t >= 1) return b;
    uint32_t out = 0;
    for (int sh = 0; sh <= 16; sh += 8) {
        float ca = (float)((a >> sh) & 255), cb = (float)((b >> sh) & 255);
        out |= (uint32_t)lroundf(ca + (cb - ca) * t) << sh;
    }
    return out;
}

uint32_t ui_bright(uint32_t c, float f)
{
    uint32_t out = 0;
    for (int sh = 0; sh <= 16; sh += 8) {
        float v = ((c >> sh) & 255) * f;
        out |= (uint32_t)(v > 255 ? 255 : lroundf(v)) << sh;
    }
    return out;
}

/* ---- device pixels ---- */

float ui_px(const ui *u, float v) { return v * u->s; }
static float sn(const ui *u, float v) { return roundf(v * u->s); }
static float bw(const ui *u) { float b = roundf(u->s); return b < 1 ? 1 : b; }

typedef struct { float x, y, w, h; } drect;

static drect dev(const ui *u, float x, float y, float w, float h)
{
    float x0 = sn(u, x), y0 = sn(u, y), x1 = sn(u, x + w), y1 = sn(u, y + h);
    return (drect){ x0, y0, x1 - x0, y1 - y0 };
}

/* ---- primitives ---- */

void ui_rect_a(ui *u, float x, float y, float w, float h, uint32_t rgb, float a)
{
    if (w <= 0 || h <= 0) return;
    drect d = dev(u, x, y, w, h);
    gpaint p = gp_solid(rgb, a);
    g_fill_rrect(u->r, d.x, d.y, d.w, d.h, 0, &p);
}

void ui_rect(ui *u, float x, float y, float w, float h, uint32_t rgb) { ui_rect_a(u, x, y, w, h, rgb, 1); }

void ui_rrect_a(ui *u, float x, float y, float w, float h, float r, uint32_t rgb, float a)
{
    if (w <= 0 || h <= 0) return;
    drect d = dev(u, x, y, w, h);
    gpaint p = gp_solid(rgb, a);
    g_fill_rrect(u->r, d.x, d.y, d.w, d.h, r * u->s, &p);
}

void ui_rrect(ui *u, float x, float y, float w, float h, float r, uint32_t rgb) { ui_rrect_a(u, x, y, w, h, r, rgb, 1); }

void ui_rrect_v(ui *u, float x, float y, float w, float h, float r, uint32_t top, uint32_t bot)
{
    if (w <= 0 || h <= 0) return;
    drect d = dev(u, x, y, w, h);
    gpaint p = top == bot ? gp_solid(top, 1) : gp_vert(d.y, top, 1, d.y + d.h, bot, 1);
    g_fill_rrect(u->r, d.x, d.y, d.w, d.h, r * u->s, &p);
}

void ui_box(ui *u, float x, float y, float w, float h, float r, uint32_t face, uint32_t edge)
{
    if (w <= 0 || h <= 0) return;
    drect d = dev(u, x, y, w, h);
    float b = bw(u), rr = r * u->s;
    gpaint pe = gp_solid(edge, 1), pf = gp_solid(face, 1);
    g_fill_rrect(u->r, d.x, d.y, d.w, d.h, rr, &pe);
    g_fill_rrect(u->r, d.x + b, d.y + b, d.w - 2 * b, d.h - 2 * b, rr > b ? rr - b : 0, &pf);
}

void ui_frame(ui *u, float x, float y, float w, float h, float r, uint32_t edge)
{
    if (w <= 0 || h <= 0) return;
    drect d = dev(u, x, y, w, h);
    float b = bw(u), rr = r * u->s;
    if (rr <= 0.01f) {
        gpaint p = gp_solid(edge, 1);
        g_fill_rrect(u->r, d.x, d.y, d.w, b, 0, &p);
        g_fill_rrect(u->r, d.x, d.y + d.h - b, d.w, b, 0, &p);
        g_fill_rrect(u->r, d.x, d.y + b, b, d.h - 2 * b, 0, &p);
        g_fill_rrect(u->r, d.x + d.w - b, d.y + b, b, d.h - 2 * b, 0, &p);
        return;
    }
    gpt pts[4 * (GFX_ARC_MAX + 1)];
    int n = g_rrect_path(d.x + b / 2, d.y + b / 2, d.w - b, d.h - b, rr - b / 2, pts);
    gpaint p = gp_solid(edge, 1);
    g_stroke(u->r, pts, n, 1, b, &p, 0);
}

void ui_shadow(ui *u, float x, float y, float w, float h, float r, const ui_shade *sh)
{
    if (!sh || sh->a <= 0) return;
    drect d = dev(u, x, y + sh->dy, w, h);
    g_shadow(u->r, d.x, d.y, d.w, d.h, r * u->s, sh->blur * u->s, sh->rgb, sh->a);
}

void ui_inset(ui *u, float x, float y, float w, float h, float r, const ui_shade *sh)
{
    if (!sh || sh->a <= 0) return;
    ui_clip(u, x, y, w, h);
    drect d = dev(u, x, y, w, h);
    g_inset(u->r, d.x, d.y, d.w, d.h, r * u->s, sh->dy * u->s, sh->blur * u->s, sh->rgb, sh->a);
    ui_unclip(u);
}

void ui_line_a(ui *u, float x0, float y0, float x1, float y1, float w, uint32_t rgb, float a)
{
    gpaint p = gp_solid(rgb, a);
    float s = u->s;
    /* axis-aligned lines: crisp rectangles */
    if (x0 == x1 || y0 == y1) {
        float lw = roundf(w * s);
        if (lw < 1) lw = 1;
        if (x0 == x1) {
            float cx = roundf(x0 * s - lw / 2), ya = sn(u, y0 < y1 ? y0 : y1), yb = sn(u, y0 < y1 ? y1 : y0);
            g_fill_rrect(u->r, cx, ya, lw, yb - ya, 0, &p);
        } else {
            float cy = roundf(y0 * s - lw / 2), xa = sn(u, x0 < x1 ? x0 : x1), xb = sn(u, x0 < x1 ? x1 : x0);
            g_fill_rrect(u->r, xa, cy, xb - xa, lw, 0, &p);
        }
        return;
    }
    g_line(u->r, x0 * s, y0 * s, x1 * s, y1 * s, w * s, &p, 0);
}

void ui_line(ui *u, float x0, float y0, float x1, float y1, float w, uint32_t rgb)
{
    ui_line_a(u, x0, y0, x1, y1, w, rgb, 1);
}

void ui_circle_a(ui *u, float cx, float cy, float r, uint32_t rgb, float a)
{
    gpaint p = gp_solid(rgb, a);
    g_fill_circle(u->r, cx * u->s, cy * u->s, r * u->s, &p);
}

void ui_circle(ui *u, float cx, float cy, float r, uint32_t rgb) { ui_circle_a(u, cx, cy, r, rgb, 1); }

void ui_ring(ui *u, float cx, float cy, float r, float w, uint32_t rgb)
{
    gpt pts[400];
    int n = g_arc_path(cx * u->s, cy * u->s, r * u->s, 0, 2 * PI_F, pts, 400);
    gpaint p = gp_solid(rgb, 1);
    g_stroke(u->r, pts, n - 1, 1, w * u->s, &p, 0);
}

void ui_hatch(ui *u, float x, float y, float w, float h)
{
    if (w <= 0 || h <= 0) return;
    ui_clip(u, x, y, w, h);
    drect d = dev(u, x, y, w, h);
    float s = u->s, period = 12 * 1.41421356f * s, band = 6 * 1.41421356f * s;
    gpaint p = gp_solid(u->t->hatch, u->t->hatch_a);
    /* stripes where x + y falls in [k period, k period + band) */
    float lo = d.x + d.y, hi = d.x + d.w + d.y + d.h;
    for (float k = floorf(lo / period) * period; k < hi; k += period) {
        float a = k, b = k + band;
        gpt q[4] = { { a - d.y, d.y }, { b - d.y, d.y }, { b - (d.y + d.h), d.y + d.h }, { a - (d.y + d.h), d.y + d.h } };
        g_fill_path(u->r, q, 4, &p, 1);
    }
    ui_unclip(u);
}

void ui_polyline(ui *u, const float *x, const float *y, int n, float w, uint32_t rgb, float a)
{
    enum { CH = 256 };
    gpt p[CH];
    gpaint pa = gp_solid(rgb, a);
    /* in pieces that share their end points */
    for (int i = 0; i < n - 1; i += CH - 1) {
        int m = n - i < CH ? n - i : CH;
        for (int k = 0; k < m; k++) p[k] = (gpt){ x[i + k] * u->s, y[i + k] * u->s };
        g_stroke(u->r, p, m, 0, w * u->s, &pa, 0);
    }
}

void ui_area(ui *u, const float *x, const float *y, int n, float base, uint32_t rgb, float a)
{
    gpaint pa = gp_solid(rgb, a);
    float b = base * u->s;
    for (int i = 0; i + 1 < n; i++) {
        float y0 = y[i] * u->s, y1 = y[i + 1] * u->s;
        if ((y0 - b) * (y1 - b) < 0) {          /* it crosses the base: two triangles */
            float t = (b - y0) / (y1 - y0), xc = (x[i] + (x[i + 1] - x[i]) * t) * u->s;
            gpt q0[3] = { { x[i] * u->s, y0 }, { xc, b }, { x[i] * u->s, b } };
            gpt q1[3] = { { xc, b }, { x[i + 1] * u->s, y1 }, { x[i + 1] * u->s, b } };
            g_fill_path(u->r, q0, 3, &pa, 0);
            g_fill_path(u->r, q1, 3, &pa, 0);
            continue;
        }
        gpt q[4] = { { x[i] * u->s, y0 }, { x[i + 1] * u->s, y1 }, { x[i + 1] * u->s, b }, { x[i] * u->s, b } };
        g_fill_path(u->r, q, 4, &pa, 0);
    }
}

void ui_dashed(ui *u, float x0, float y0, float x1, float y1, float w, float dash, float gap, uint32_t rgb, float a)
{
    gpt p[2] = { { x0 * u->s, y0 * u->s }, { x1 * u->s, y1 * u->s } };
    gpaint pa = gp_solid(rgb, a);
    g_dash(u->r, p, 2, 0, w * u->s, &pa, dash * u->s, gap * u->s, 0, 0);
}

void ui_columns(ui *u, float x, float colw, int n, const float *top, const float *bot, const uint32_t *rgb, float a)
{
    enum { CH = 1024 };
    SDL_Vertex v[CH * 4];
    int ix[CH * 6];
    for (int i0 = 0; i0 < n; i0 += CH) {
        int m = n - i0 < CH ? n - i0 : CH;
        for (int k = 0; k < m; k++) {
            int i = i0 + k;
            float x0 = sn(u, x + i * colw), x1 = sn(u, x + (i + 1) * colw), y0 = top[i] * u->s, y1 = bot[i] * u->s;
            if (x1 - x0 < 1) x1 = x0 + 1;
            if (y1 - y0 < 1) { float c = (y0 + y1) / 2; y0 = c - 0.5f; y1 = c + 0.5f; }
            SDL_FColor c = g_col(rgb[i], a);
            v[k * 4 + 0] = (SDL_Vertex){ { x0, y0 }, c, { 0, 0 } };
            v[k * 4 + 1] = (SDL_Vertex){ { x1, y0 }, c, { 0, 0 } };
            v[k * 4 + 2] = (SDL_Vertex){ { x1, y1 }, c, { 0, 0 } };
            v[k * 4 + 3] = (SDL_Vertex){ { x0, y1 }, c, { 0, 0 } };
            int b = k * 4;
            int q[6] = { b, b + 1, b + 2, b, b + 2, b + 3 };
            memcpy(ix + k * 6, q, sizeof q);
        }
        SDL_RenderGeometry(u->r, NULL, v, m * 4, ix, m * 6);
    }
}

void ui_dashed_poly(ui *u, const float *x, const float *y, int n, float w, float dash, float gap, uint32_t rgb, float a)
{
    enum { CH = 1024 };
    gpt p[CH];
    if (n > CH) n = CH;
    for (int k = 0; k < n; k++) p[k] = (gpt){ x[k] * u->s, y[k] * u->s };
    gpaint pa = gp_solid(rgb, a);
    g_dash(u->r, p, n, 0, w * u->s, &pa, dash * u->s, gap * u->s, 0, 0);
}

void ui_clip(ui *u, float x, float y, float w, float h)
{
    drect d = dev(u, x, y, w, h);
    SDL_Rect r = { (int)d.x, (int)d.y, (int)d.w, (int)d.h };
    if (r.w < 0) r.w = 0;
    if (r.h < 0) r.h = 0;
    if (u->n_clip > 0) {
        SDL_Rect out;
        if (!SDL_GetRectIntersection(&u->clip[u->n_clip - 1], &r, &out)) out = (SDL_Rect){ r.x, r.y, 0, 0 };
        r = out;
    }
    if (u->n_clip < 8) u->clip[u->n_clip++] = r;
    SDL_SetRenderClipRect(u->r, &r);
}

void ui_unclip(ui *u)
{
    if (u->n_clip > 0) u->n_clip--;
    SDL_SetRenderClipRect(u->r, u->n_clip ? &u->clip[u->n_clip - 1] : NULL);
}

/* ---- text ---- */

ui_font ui_f(int role, float px) { return (ui_font){ (uint8_t)role, 0, px, 0 }; }
ui_font ui_body(const ui *u) { return (ui_font){ T_SANS, 0, u->t->base_px, 0 }; }

ui_font ui_label_font(const ui *u)
{
    return (ui_font){ (uint8_t)(u->t->lb_semi ? T_SEMI : T_SANS), 1, u->t->lb_px > 0 ? u->t->lb_px : 10, u->t->lb_ls };
}

static int face_of(const ui *u, ui_font f)
{
    if (f.role == T_LCD) return u->t->lcd_face > 0 ? u->t->lcd_face : u->t->mono;
    return f.role == T_MONO ? u->t->mono : f.role == T_SEMI ? u->t->semi : u->t->sans;
}

static void trace(ui *u, const char *s, int n)
{
    if (!u->trace_on || n <= 0) return;
    size_t need = u->trace_len + (size_t)n + 2;
    if (need > u->trace_cap) {
        size_t cap = u->trace_cap ? u->trace_cap : 4096;
        while (cap < need) cap *= 2;
        char *t = realloc(u->trace, cap);
        if (!t) return;
        u->trace = t;
        u->trace_cap = cap;
    }
    memcpy(u->trace + u->trace_len, s, (size_t)n);
    u->trace_len += (size_t)n;
    u->trace[u->trace_len++] = '\n';
    u->trace[u->trace_len] = 0;
}

/* ASCII uppercase into buf (other characters unchanged). */
static const char *upper(const char *s, int *n, char *buf, int cap)
{
    if (*n < 0) *n = (int)strlen(s);
    if (*n >= cap) *n = cap - 1;
    for (int i = 0; i < *n; i++) buf[i] = (s[i] >= 'a' && s[i] <= 'z') ? (char)(s[i] - 32) : s[i];
    buf[*n] = 0;
    return buf;
}

float ui_strn_w(ui *u, ui_font f, const char *s, int n)
{
    char buf[512];
    if (!s) return 0;
    if (f.upper) s = upper(s, &n, buf, sizeof buf);
    float px = f.px * u->s;
    return fonts_width(u->f, face_of(u, f), px, f.ls * px, s, n) / u->s;
}

float ui_str_w(ui *u, ui_font f, const char *s) { return ui_strn_w(u, f, s, -1); }

float ui_ascent(ui *u, ui_font f)
{
    float a, d;
    fonts_metrics(u->f, face_of(u, f), f.px * u->s, &a, &d);
    return a / u->s;
}

float ui_strn(ui *u, ui_font f, float x, float cy, const char *s, int n, uint32_t rgb)
{
    char buf[512];
    if (!s) return 0;
    if (n < 0) n = (int)strlen(s);
    if (f.upper) s = upper(s, &n, buf, sizeof buf);
    trace(u, s, n);
    int face = face_of(u, f);
    float px = f.px * u->s, a, d;
    fonts_metrics(u->f, face, px, &a, &d);
    float base = cy * u->s + (a - d) / 2;
    return fonts_draw(u->f, face, px, f.ls * px, x * u->s, base, s, n, g_col(rgb, 1)) / u->s;
}

float ui_str(ui *u, ui_font f, float x, float cy, const char *s, uint32_t rgb)
{
    return ui_strn(u, f, x, cy, s, -1, rgb);
}

void ui_str_r(ui *u, ui_font f, float right, float cy, const char *s, uint32_t rgb)
{
    ui_str(u, f, right - ui_str_w(u, f, s), cy, s, rgb);
}

void ui_str_c(ui *u, ui_font f, float cx, float cy, const char *s, uint32_t rgb)
{
    ui_str(u, f, cx - ui_str_w(u, f, s) / 2, cy, s, rgb);
}

float ui_str_fit(ui *u, ui_font f, float x, float cy, float maxw, const char *s, uint32_t rgb)
{
    if (!s) return 0;
    int n = (int)strlen(s);
    float w = ui_strn_w(u, f, s, n);
    if (w <= maxw) return ui_strn(u, f, x, cy, s, n, rgb);
    const char *ell = "\xE2\x80\xA6";
    float ew = ui_str_w(u, f, ell);
    /* longest prefix that fits with the ellipsis (advances summed, kerning left out) */
    int lo = 0;
    float acc = 0;
    while (lo < n) {
        int nx = utf8_next(s, n, lo);
        acc += ui_strn_w(u, f, s + lo, nx - lo);
        if (acc + ew > maxw) break;
        lo = nx;
    }
    while (lo > 0 && s[lo - 1] == ' ') lo--;
    float dw = ui_strn(u, f, x, cy, s, lo, rgb);
    return dw + ui_str(u, f, x + dw, cy, ell, rgb);
}

ui_text_key ui_text_key_of(ui *u, ui_font f)
{
    float px = f.px * u->s;
    return (ui_text_key){ face_of(u, f), f.upper, px, f.ls * px, u->s };
}

int ui_text_key_eq(ui_text_key a, ui_text_key b)
{
    return a.face == b.face && a.upper == b.upper && a.px == b.px && a.ls == b.ls && a.s == b.s;
}

/* One pass per line: the width of the line so far grows a character at a time (fonts_run), which
 * is what measuring it again from its start would give, so the breaks are where they always were:
 * before the first character that takes the line past maxw (never before its first), back at the
 * last space when there is one. */
int ui_wrap(ui *u, ui_font f, const char *s, float maxw, ui_span *lines, int max)
{
    int count = 0, n = s ? (int)strlen(s) : 0, i = 0;
    int face = face_of(u, f);
    float px = f.px * u->s, ls = f.ls * px;
    while (i < n) {
        int start = i, last_space = -1, j = i;
        fonts_run run;
        fonts_run_init(&run);
        while (j < n && s[j] != '\n') {
            int nx = utf8_next(s, n, j);
            float w;
            if (f.upper && nx - start >= 512) {
                w = ui_strn_w(u, f, s + start, nx - start);     /* as it measures: its buffer's length */
            } else if (f.upper) {
                char up[8];
                int k = nx - j;
                for (int b = 0; b < k; b++) up[b] = (s[j + b] >= 'a' && s[j + b] <= 'z') ? (char)(s[j + b] - 32) : s[j + b];
                w = fonts_run_add(u->f, face, px, ls, &run, up, k) / u->s;
            } else {
                w = fonts_run_add(u->f, face, px, ls, &run, s + j, nx - j) / u->s;
            }
            if (w > maxw && j > start) break;
            if (s[j] == ' ') last_space = j;
            j = nx;
        }
        int end = j, next = j;
        if (j < n && s[j] == '\n') next = j + 1;
        else if (j < n) {
            if (last_space > start) {
                end = last_space;
                next = last_space + 1;
            }
        }
        if (count < max) lines[count] = (ui_span){ start, end - start };
        count++;
        i = next;
        if (j >= n) break;
    }
    return count;
}

int ui_str_hit(ui *u, ui_font f, const char *s, int n, float dx)
{
    float px = f.px * u->s;
    return fonts_hit(u->f, face_of(u, f), px, f.ls * px, s, n, dx * u->s);
}

float ui_label(ui *u, float x, float cy, const char *s, uint32_t rgb) { return ui_str(u, ui_label_font(u), x, cy, s, rgb); }
float ui_label_w(ui *u, const char *s) { return ui_str_w(u, ui_label_font(u), s); }

/* ---- hits ---- */

ui_hitbox *ui_hit(ui *u, float x, float y, float w, float h, int id, int arg)
{
    static ui_hitbox dummy;
    if (u->n_hits == u->cap_hits) {
        int cap = u->cap_hits ? u->cap_hits * 2 : 256;
        ui_hitbox *nh = realloc(u->hits, (size_t)cap * sizeof *nh);
        if (!nh) return &dummy;
        u->hits = nh;
        u->cap_hits = cap;
    }
    ui_hitbox *b = &u->hits[u->n_hits++];
    *b = (ui_hitbox){ x, y, w, h, id, arg, UI_HIT_CLICK, 0, 0, NULL };
    u->tip_off = 0;
    return b;
}

void ui_tip(ui *u, const char *tip)
{
    /* after a control drawn without a hit box (disabled) the tip has no owner:
     * it must not land on whatever was registered before it */
    if (u->n_hits && !u->tip_off) u->hits[u->n_hits - 1].tip = tip;
}

void ui_hits_clip(ui *u, int first, float x, float y, float w, float h)
{
    int to = first < 0 ? 0 : first > u->n_hits ? u->n_hits : first;
    for (int i = to; i < u->n_hits; i++) {
        ui_hitbox b = u->hits[i];
        float x0 = b.x > x ? b.x : x, y0 = b.y > y ? b.y : y;
        float x1 = b.x + b.w < x + w ? b.x + b.w : x + w, y1 = b.y + b.h < y + h ? b.y + b.h : y + h;
        if (x1 <= x0 || y1 <= y0) continue;
        b.x = x0; b.y = y0; b.w = x1 - x0; b.h = y1 - y0;
        u->hits[to++] = b;
    }
    u->n_hits = to;
}

const ui_hitbox *ui_hit_at(const ui *u, float x, float y)
{
    for (int i = u->n_hits - 1; i >= 0; i--) {
        const ui_hitbox *b = &u->hits[i];
        if (x >= b->x && x < b->x + b->w && y >= b->y && y < b->y + b->h) return b;
    }
    return NULL;
}

static int in_menu(const ui *u, float x, float y)
{
    const ui_menu *m = &u->menu;
    return m->open && m->w > 0 && x >= m->x && x < m->x + m->w && y >= m->y && y < m->y + m->h;
}

int ui_hover(const ui *u, float x, float y, float w, float h)
{
    if (!u->mouse_in || in_menu(u, u->mx, u->my)) return 0;
    return u->mx >= x && u->mx < x + w && u->my >= y && u->my < y + h;
}

/* ---- widgets ---- */

float ui_panel(ui *u, float x, float y, float w, float h, const char *title, const char *meta)
{
    return ui_panel_strip(u, x, y, w, h, title, meta, UI_STRIP);
}

uint32_t ui_strip_rgb(const ui *u, float f)
{
    const ui_theme *t = u->t;
    if (t->strip == STRIP_FILL) return t->strip_a;
    if (t->strip == STRIP_GRADIENT) return ui_mix(t->strip_a, t->strip_b, f < 0 ? 0 : f > 1 ? 1 : f);
    return t->pn_top;
}

float ui_panel_strip(ui *u, float x, float y, float w, float h, const char *title, const char *meta, float sh)
{
    const ui_theme *t = u->t;
    ui_shadow(u, x, y, w, h, t->r_panel, &t->pn_shadow);
    ui_box(u, x, y, w, h, t->r_panel, t->pn_top, UK(u, K_EDGE));
    if (t->pn_top != t->pn_bot) ui_rrect_v(u, x + 1, y + 1, w - 2, h - 2, t->r_panel - 1, t->pn_top, t->pn_bot);
    if (t->pn_hi > 0) ui_line_a(u, x + t->r_panel, y + 1.5f, x + w - t->r_panel, y + 1.5f, 1, 0xFFFFFF, t->pn_hi);
    if (!title) return y + 1;
    if (t->strip == STRIP_FILL) {
        ui_clip(u, x + 1, y + 1, w - 2, sh - 1);
        ui_rrect(u, x + 1, y + 1, w - 2, sh + 4, t->r_panel - 1, t->strip_a);
        ui_unclip(u);
        ui_rect(u, x + 1, y + sh, w - 2, 1, t->strip_edge ? t->strip_edge : UK(u, K_EDGE));
    } else if (t->strip == STRIP_GRADIENT) {
        drect d = dev(u, x + 1, y + 1, w - 2, sh - 1);
        gpaint p = gp_solid(0, 1);
        p.kind = GP_LINEAR;
        p.x0 = d.x;
        p.x1 = d.x + d.w;
        p.y0 = p.y1 = d.y;
        p.n = 2;
        p.off[1] = 1;
        p.c[0] = g_col(t->strip_a, 1);
        p.c[1] = g_col(t->strip_b, 1);
        g_fill_rrect(u->r, d.x, d.y, d.w, d.h, 0, &p);
        ui_rect(u, x + 1, y + sh, w - 2, 1, UK(u, K_EDGE));
    } else {
        ui_rect(u, x + 1, y + sh, w - 2, 1, UK(u, K_EDGE));
        if (t->strip_line > 0) ui_rect_a(u, x + 1, y + sh + 1, w - 2, 1, 0xFFFFFF, t->strip_line);
    }
    ui_font tf = { (uint8_t)(t->strip_semi ? T_SEMI : T_SANS), 1, t->strip_px, t->strip_ls };
    float cy = y + sh / 2 + 0.5f, tx = x + 10, room = w - 20;
    /* the title first, cut with an ellipsis only when it would leave the meta under 80 px */
    ui_font mf = t->meta_sans ? ui_f(T_SANS, t->meta_px) : ui_f(T_MONO, 11);
    float mw = meta && *meta ? ui_str_w(u, mf, meta) : 0;
    float tmax = mw > 0 ? room - 10 - fminf(mw, 80) : room;
    float tw = ui_str_fit(u, tf, tx, cy, tmax > 0 ? tmax : 0, title, t->strip_text);
    if (mw > 0) {
        float mx = x + w - 10 - mw;
        if (mx < tx + tw + 10) {            /* too long: shortened with an ellipsis */
            mx = tx + tw + 10;
            if (x + w - 10 - mx >= 24) ui_str_fit(u, mf, mx, cy, x + w - 10 - mx, meta, UK(u, K_DIM));
        } else {
            ui_str(u, mf, mx, cy, meta, UK(u, K_DIM));
        }
    }
    return y + sh + 1;
}

uint32_t ui_key_edge(const ui *u);

static uint32_t key_face(const ui *u, int kind)
{
    switch (kind) {
    case KEY_GO: return UK(u, K_ACCENT);
    case KEY_REC: return UK(u, K_RECBG);
    case KEY_RECREADY: return UK(u, K_RECREADY);
    case KEY_ON: return UK(u, K_ACCENT);
    default: return UK(u, K_KEY);
    }
}

static uint32_t key_text(const ui *u, int kind)
{
    switch (kind) {
    case KEY_ON: return u->t->sg_lit ? ui_mix(UK(u, K_ACCENT), 0xFFFFFF, 0.25f) : UK(u, K_ONACCENT);
    case KEY_GO: return UK(u, K_ONACCENT);
    case KEY_REC: return 0xFFFFFF;
    default: return UK(u, K_TEXT);
    }
}

void ui_key_face(ui *u, float x, float y, float w, float h, int kind, int hover)
{
    const ui_theme *t = u->t;
    uint32_t face = key_face(u, kind);
    if (kind == KEY_ON && t->sg_lit) face = t->sg_on_bot;      /* lit: a raised face, the text in the accent */
    if (hover) face = ui_bright(face, t->id == STYLE_LIGHT || t->id == STYLE_L400 ? 1.04f : 1.12f);
    ui_shadow(u, x, y, w, h, t->r_key, &t->key_shadow);
    uint32_t edge = ui_key_edge(u);
    if (t->key_grad > 0 && (kind == KEY_GO || kind == KEY_ON)) edge = kind == KEY_GO ? ui_bright(face, 0.35f) : edge;
    ui_box(u, x, y, w, h, t->r_key, face, edge);
    if (t->key_grad > 0) {
        uint32_t top = kind == KEY_GO ? ui_mix(face, 0xFFFFFF, 0.1f) : ui_bright(face, 1 + t->key_grad);
        uint32_t bot = ui_bright(face, 1 - t->key_grad);
        ui_rrect_v(u, x + 1, y + 1, w - 2, h - 2, t->r_key - 1, top, bot);
    }
    if (t->bev_hi > 0) ui_line_a(u, x + t->r_key, y + 1.5f, x + w - t->r_key, y + 1.5f, 1, 0xFFFFFF, t->bev_hi);
    if (t->bev_lo > 0)
        ui_rect_a(u, x + 1 + t->r_key * 0.5f, y + h - 1 - t->bev_lo_w, w - 2 - t->r_key, t->bev_lo_w,
                  t->bev_lo_rgb, t->bev_lo);
}

static ui_font key_font(const ui *u)
{
    return (ui_font){ T_SEMI, (uint8_t)u->t->key_upper, u->t->key_px > 0 ? u->t->key_px : u->t->base_px, u->t->key_ls };
}

void ui_tp_key(ui *u, float x, float y, float w, int icon, uint32_t icol, int kind, int dim, uint32_t veil, int id,
               int arg, const char *tip)
{
    const ui_theme *t = u->t;
    ui_key_face(u, x, y, w, UI_TP_H, kind, !dim && ui_hover(u, x, y, w, UI_TP_H));
    ui_icon(u, icon, x + w / 2, y + UI_TP_H / 2, icol);
    if (dim) ui_rrect_a(u, x - 1, y - 1, w + 2, UI_TP_H + 2, t->r_key + 1, veil, 0.62f);
    if (!id) {
        u->tip_off = 1;
        return;
    }
    ui_hit(u, x, y, w, UI_TP_H, id, arg);
    if (tip) ui_tip(u, tip);
}

float ui_key_w(ui *u, const char *label) { return ui_str_w(u, key_font(u), label) + 28; }

float ui_key(ui *u, float x, float y, float w, float h, const char *label, int kind, int dim, int id, int arg)
{
    if (w <= 0) w = ui_key_w(u, label);
    int hover = !dim && ui_hover(u, x, y, w, h);
    ui_key_face(u, x, y, w, h, kind, hover);
    uint32_t tc = key_text(u, kind);
    if (dim) tc = ui_mix(tc, key_face(u, kind), 0.6f);
    ui_font f = key_font(u);
    ui_clip(u, x + 2, y, w - 4, h);
    ui_str_c(u, f, x + w / 2, y + h / 2, label, tc);
    ui_unclip(u);
    if (!id) u->tip_off = 1;
    else ui_hit(u, x, y, w, h, id, arg);
    return w;
}

static ui_font seg_font(const ui *u)
{
    return (ui_font){ T_SEMI, (uint8_t)u->t->sg_upper, 11, u->t->sg_ls };
}

float ui_seg_w(ui *u, const char *const *labels, int n, float pad)
{
    float w = 2 * u->t->sg_pad + (n - 1);
    for (int i = 0; i < n; i++) w += ui_str_w(u, seg_font(u), labels[i]) + 2 * pad;
    return w;
}

uint32_t ui_key_edge(const ui *u)
{
    return u->band && u->t->tb_dark ? u->t->tb_edge : UK(u, K_EDGE);
}

/* A segmented control is one framed shape cut into cells by hairlines: only
 * its outer corners are round. Everything is laid out in whole device pixels,
 * so the frame and the dividers are the same width at any display scale. */
static void seg_inside(const ui *u, float x, float y, float w, float h, ui_segbox *g)
{
    drect d = dev(u, x, y, w, h);
    float b = bw(u) * u->t->sg_pad;
    g->x = (d.x + b) / u->s;
    g->y = (d.y + b) / u->s;
    g->w = (d.w - 2 * b) / u->s;
    g->h = (d.h - 2 * b) / u->s;
}

void ui_seg_frame(ui *u, float x, float y, float w, float h, ui_segbox *g)
{
    const ui_theme *t = u->t;
    drect d = dev(u, x, y, w, h);
    gpaint pe = gp_solid(ui_key_edge(u), 1);
    g_fill_rrect(u->r, d.x, d.y, d.w, d.h, t->r_sg * u->s, &pe);
    if (t->sg_lit) {                /* the cells sit in a well */
        float b = bw(u);
        gpaint pw = gp_solid(UK(u, K_WELL), 1);
        g_fill_rrect(u->r, d.x + b, d.y + b, d.w - 2 * b, d.h - 2 * b, (t->r_sg - 1) * u->s, &pw);
    }
    seg_inside(u, x, y, w, h, g);
}

uint32_t ui_seg_cell_look(ui *u, const ui_segbox *g, float cx, float cw, int on, int hover, int dim)
{
    const ui_theme *t = u->t;
    if (t->sg_lit) {
        if (on) {
            ui_clip(u, cx, g->y, cw, g->h);
            ui_rrect_v(u, g->x, g->y, g->w, g->h, t->r_sgb, t->sg_on_top, t->sg_on_bot);
            ui_unclip(u);
            ui_rect_a(u, cx, g->y, cw, 1, 0xFFFFFF, 0.07f);
            float in = cw >= 30 ? 6 : 3;
            ui_rect(u, cx + in, g->y + g->h - 2, cw - 2 * in, 2, dim ? UK(u, K_FAINT) : UK(u, K_ACCENT));
            return dim ? UK(u, K_DIM) : t->sg_on_text;
        }
        if (hover && !dim) {
            ui_clip(u, cx, g->y, cw, g->h);
            ui_rrect(u, g->x, g->y, g->w, g->h, t->r_sgb, ui_mix(UK(u, K_WELL), t->sg_on_bot, 0.45f));
            ui_unclip(u);
        }
        return dim ? UK(u, K_FAINT) : UK(u, K_KEYTEXT);
    }
    uint32_t face = on ? UK(u, K_ACCENT) : UK(u, K_KEY), tc = on ? UK(u, K_ONACCENT) : UK(u, K_KEYTEXT);
    if (!on && !dim && hover) face = ui_bright(face, 1.1f);
    ui_seg_face(u, g, cx, cw, face);
    if (dim) tc = ui_mix(tc, face, 0.55f);
    return tc;
}

/* Cell i of n: widths in proportion to weight[] (NULL: equal). */
void ui_seg_cell(const ui *u, const ui_segbox *g, const float *weight, int n, int i, float *cx, float *cw)
{
    float gap = bw(u), x0 = roundf(g->x * u->s), wd = roundf(g->w * u->s) - (float)(n - 1) * gap;
    float sum = 0, before = 0;
    for (int j = 0; j < n; j++) {
        float wj = weight ? weight[j] : 1;
        if (j < i) before += wj;
        sum += wj;
    }
    float wi = weight ? weight[i] : 1;
    float a = x0 + roundf(wd * before / sum) + (float)i * gap;
    float b = i == n - 1 ? x0 + wd + (float)(n - 1) * gap : x0 + roundf(wd * (before + wi) / sum) + (float)i * gap;
    *cx = a / u->s;
    *cw = (b - a) / u->s;
}

void ui_seg_face(ui *u, const ui_segbox *g, float cx, float cw, uint32_t face)
{
    const ui_theme *t = u->t;
    ui_clip(u, cx, g->y, cw, g->h);
    ui_rrect(u, g->x, g->y, g->w, g->h, t->r_sgb, face);
    ui_unclip(u);
    if (t->sg_hi > 0) ui_rect_a(u, cx, g->y, cw, 1, 0xFFFFFF, t->sg_hi);
    if (t->sg_lo > 0) ui_rect_a(u, cx, g->y + g->h - 1, cw, 1, 0x000000, t->sg_lo);
}

void ui_seg(ui *u, float x, float y, float w, float h, const char *const *labels, int n, int sel, int dim, int id)
{
    ui_segbox g;
    ui_seg_frame(u, x, y, w, h, &g);
    if (n <= 0) return;
    ui_font f = seg_font(u);
    /* Equal cells, unless a label would not fit its cell with 6 px each side (Wave | Spectrum |
     * Both in a style with mixed-case labels): then the room left over after the labels is
     * shared equally, so each label gets the same padding. */
    float tw[16], wt[16], sum = 0;
    int fit = 1, nw = n < 16 ? n : 16;
    for (int i = 0; i < nw; i++) {
        tw[i] = ui_str_w(u, f, labels[i]);
        sum += tw[i];
        if (tw[i] + 12 > g.w / n) fit = 0;
    }
    if (!fit && n <= 16) {
        float spare = fmaxf(0, g.w - (float)(n - 1) - sum) / n;
        for (int i = 0; i < n; i++) wt[i] = tw[i] + spare;
    }
    for (int i = 0; i < n; i++) {
        float bx, bw_;
        ui_seg_cell(u, &g, fit || n > 16 ? NULL : wt, n, i, &bx, &bw_);
        int on = i == sel, dm = (dim >> i) & 1;
        uint32_t tc = ui_seg_cell_look(u, &g, bx, bw_, on, ui_hover(u, bx, g.y, bw_, g.h), dm);
        ui_clip(u, bx, g.y, bw_, g.h);
        ui_str_c(u, f, bx + bw_ / 2, g.y + g.h / 2, labels[i], tc);
        ui_unclip(u);
        if (!id) u->tip_off = 1;
    else ui_hit(u, bx, g.y, bw_, g.h, id, i);
    }
}

void ui_led(ui *u, float x, float cy, int on, uint32_t on_rgb, int round)
{
    float y = cy - 4.5f;
    uint32_t c = on ? on_rgb : UK(u, K_LEDOFF);
    if (u->t->led_glow) {           /* a small light in a dark ring; lit, it glows */
        float lx = x + 4.5f;
        ui_circle_a(u, lx, cy, 4.6f, 0xFFFFFF, 0.08f);
        if (on) {
            ui_shade glow = { 0, 5, 0.75f, on_rgb };
            ui_shadow(u, lx - 3.5f, cy - 3.5f, 7, 7, 3.5f, &glow);
            ui_circle(u, lx, cy, 3.6f, on_rgb);
            ui_circle_a(u, lx - 0.8f, cy - 1, 1.6f, ui_mix(on_rgb, 0xFFFFFF, 0.65f), 0.9f);
        } else {
            ui_circle(u, lx, cy, 3.6f, c);
            ui_circle_a(u, lx, cy - 0.5f, 3.1f, 0x000000, 0.25f);
            ui_circle(u, lx, cy + 0.4f, 2.8f, c);
        }
        return;
    }
    if (round || u->t->led_round) {
        if (u->t->led_round) ui_circle(u, x + 4.5f, y + 4.5f, 5.5f, u->t->tb_edge);
        ui_circle(u, x + 4.5f, y + 4.5f, 4.5f, c);
        if (u->t->led_round) ui_line_a(u, x + 2.5f, y + 1.2f, x + 6.5f, y + 1.2f, 0.8f, 0xFFFFFF, 0.35f);
    } else {
        ui_rrect(u, x, y, 9, 9, 2, c);
    }
}

float ui_toggle(ui *u, float x, float cy, const char *label, const char *note, int on, int dim, int id, int arg)
{
    ui_font b = ui_body(u);
    float w = 9 + 8 + ui_str_w(u, b, label);
    ui_led(u, x, cy, on, UK(u, K_ACCENT), 0);
    uint32_t tc = dim ? UK(u, K_DIM) : UK(u, K_TEXT);
    ui_str(u, b, x + 17, cy, label, tc);
    if (note && *note) w += 6 + ui_str(u, b, x + w + 6, cy, note, UK(u, K_DIM));
    if (!id) u->tip_off = 1;
    else ui_hit(u, x, cy - 11, w, 22, id, arg);
    return w;
}

void ui_well(ui *u, float x, float y, float w, float h, float r, int hover)
{
    ui_box(u, x, y, w, h, r, hover ? UK(u, K_WELLHOVER) : UK(u, K_WELL), UK(u, K_EDGE));
    ui_inset(u, x + 1, y + 1, w - 2, h - 2, r - 1, &u->t->well_inset);
}

void ui_dd(ui *u, float x, float y, float w, float h, const char *label, const char *value, int id, int arg)
{
    int open = u->menu.open && u->menu.id == id && u->menu.arg == arg;
    ui_well(u, x, y, w, h, u->t->r_field, open || (id && ui_hover(u, x, y, w, h)));
    ui_font b = ui_body(u);
    float cy = y + h / 2, tx = x + 8;
    ui_clip(u, x + 1, y, w - 22, h);
    if (label && *label) tx += ui_str(u, b, tx, cy, label, UK(u, K_DIM)) + 7;
    ui_str_fit(u, b, tx, cy, x + w - 24 - tx, value, UK(u, K_TEXT));
    ui_unclip(u);
    ui_icon(u, ICON_CHEVRON, x + w - 12, cy, UK(u, K_DIM));
    if (!id) u->tip_off = 1;
    else ui_hit(u, x, y, w, h, id, arg);
}

float ui_hb(ui *u, float right, float cy, const char *label, uint32_t rgb, int id, int arg)
{
    if (u->t->sg_lit) {         /* a small key */
        ui_font f = { T_SANS, 0, 11.5f, 0 };
        float w = ui_str_w(u, f, label) + 16, x = right - w;
        ui_key_face(u, x, cy - 10, w, 20, KEY_PLAIN, id && ui_hover(u, x, cy - 10, w, 20));
        ui_str(u, f, x + 8, cy, label, rgb);
        if (!id) u->tip_off = 1;
        else ui_hit(u, x, cy - 10, w, 20, id, arg);
        return w;
    }
    ui_font f = { T_SEMI, 0, 10, 0.04f };
    float w = ui_str_w(u, f, label) + 12, x = right - w;
    if (id && ui_hover(u, x, cy - 9, w, 18)) ui_rrect(u, x, cy - 9, w, 18, u->t->r_hb, UK(u, K_KEY));
    ui_str(u, f, x + 6, cy, label, rgb);
    if (!id) u->tip_off = 1;
    else ui_hit(u, x, cy - 9, w, 18, id, arg);
    return w;
}

void ui_row_sel(ui *u, float x, float y, float w, float h)
{
    ui_rect(u, x, y, w, h, u->t->row_sel ? u->t->row_sel : UK(u, K_KEY));
    if (u->t->row_sel) ui_rect(u, x, y, 2, h, UK(u, K_ACCENT));
}

/* knob geometry: a 44 x 44 drawing scaled to device pixels */
typedef struct { float ox, oy, s; } kmap;
static float KX(kmap m, float v) { return m.ox + v * m.s; }
static float KY(kmap m, float v) { return m.oy + v * m.s; }

static void k_arc(ui *u, kmap m, float r, float f0, float f1, float w, uint32_t rgb, int round)
{
    if (f1 <= f0) return;
    float a0 = 0.75f * PI_F + f0 * 1.5f * PI_F, a1 = 0.75f * PI_F + f1 * 1.5f * PI_F;
    gpt p[256];
    int n = g_arc_path(KX(m, 22), KY(m, 22), r * m.s, a0, a1, p, 256);
    gpaint pa = gp_solid(rgb, 1);
    g_stroke(u->r, p, n, 0, w * m.s, &pa, round);
}

static void k_arc_dash(ui *u, kmap m, float r, float w, uint32_t rgb, float dash, float gap)
{
    /* dash and gap in pathLength units (the whole arc is 100) */
    float len = 1.5f * PI_F * r * m.s;
    gpt p[256];
    int n = g_arc_path(KX(m, 22), KY(m, 22), r * m.s, 0.75f * PI_F, 2.25f * PI_F, p, 256);
    gpaint pa = gp_solid(rgb, 1);
    g_dash(u->r, p, n, 0, w * m.s, &pa, dash * len / 100, gap * len / 100, 0, 0);
}

static void k_circle(ui *u, kmap m, float cx, float cy, float r, uint32_t rgb, float a)
{
    gpaint p = gp_solid(rgb, a);
    g_fill_circle(u->r, KX(m, cx), KY(m, cy), r * m.s, &p);
}

static void k_ring(ui *u, kmap m, float r, float w, uint32_t rgb, float dash)
{
    gpt p[400];
    int n = g_arc_path(KX(m, 22), KY(m, 22), r * m.s, 0, 2 * PI_F, p, 400);
    gpaint pa = gp_solid(rgb, 1);
    if (dash > 0) g_dash(u->r, p, n, 0, w * m.s, &pa, dash * m.s, dash * m.s, 0, 0);
    else g_stroke(u->r, p, n - 1, 1, w * m.s, &pa, 0);
}

static void k_radial(ui *u, kmap m, float r, float gx, float gy, float gr, int n, const float *off, const uint32_t *c)
{
    /* gradient centre and radius as fractions of the circle's box (SVG objectBoundingBox) */
    float bx = 22 - r, size = 2 * r;
    gpaint p = gp_radial(KX(m, bx + gx * size), KY(m, bx + gy * size), gr * size * m.s, n, off, c, 1);
    g_fill_circle(u->r, KX(m, 22), KY(m, 22), r * m.s, &p);
}

static void k_pointer(ui *u, kmap m, float v, float y0, float y1, float w, uint32_t rgb, int round)
{
    float ang = (-135 + 270 * v) * PI_F / 180;
    float sx = sinf(ang), cy_ = -cosf(ang);
    /* the line runs from (22, y0) to (22, y1) before rotation about the centre */
    float d0 = 22 - y0, d1 = 22 - y1;
    gpaint p = gp_solid(rgb, 1);
    g_line(u->r, KX(m, 22 + sx * d0), KY(m, 22 + cy_ * d0), KX(m, 22 + sx * d1), KY(m, 22 + cy_ * d1), w * m.s, &p, round);
}

void ui_knob_sized(ui *u, float x, float y, float size, float value, int steps, int id, int arg)
{
    ui_knob_dim(u, x, y, size, value, steps, id, arg, 0);
}

void ui_knob_dim(ui *u, float x, float y, float size, float value, int steps, int id, int arg, int dim)
{
    if (value < 0) value = 0;
    if (value > 1) value = 1;
    kmap m = { x * u->s, y * u->s, u->s * size / 44 };
    switch (u->t->knob) {
    case KNOB_LIGHT:
        k_circle(u, m, 22, 23, 13.5f, 0xB5B0A6, 0.5f);
        k_circle(u, m, 22, 22, 14, 0xB5B0A6, 1);
        k_circle(u, m, 22, 22, 13, 0xFFFFFF, 1);
        k_arc(u, m, 16, 0, 1, 2, 0xDAD6CE, 0);
        k_arc(u, m, 16, 0, value, 2, 0xC2410C, 1);
        {
            float ang = (-135 + 270 * value) * PI_F / 180;
            k_circle(u, m, 22 + sinf(ang) * 9, 22 - cosf(ang) * 9, 2.2f, 0xC2410C, 1);
        }
        break;
    case KNOB_DECK: {
        /* a dark cap with an orange pointer; big ones have a scale of 11 ticks and the value's arc */
        int small = size < 30;
        float r = small ? 19.4f : 15.4f;
        if (!small) {
            for (int i = 0; i <= 10; i++) {
                float a = (-225 + 27 * i) * PI_F / 180, ca = cosf(a), sa = sinf(a);
                gpaint p = gp_solid(0x575A60, 1);
                g_line(u->r, KX(m, 22 + 18.9f * ca), KY(m, 22 + 18.9f * sa), KX(m, 22 + 21.5f * ca), KY(m, 22 + 21.5f * sa),
                       1.1f * m.s, &p, 1);
            }
            if (value > 0.005f) k_arc(u, m, 17.7f, 0, value, 1.6f, dim ? 0x6A6D74 : 0xE8641F, 0);
        }
        k_circle(u, m, 22, 23.2f, r, 0x000000, 0.55f);
        k_circle(u, m, 22, 22, r + 0.6f, 0x08090A, 1);
        static const float off[3] = { 0, 0.55f, 1 };
        static const uint32_t c[3] = { 0x484A50, 0x2A2C30, 0x17181B };
        k_radial(u, m, r, 0.40f, 0.32f, 0.75f, 3, off, c);
        {
            float ang = (-135 + 270 * value) * PI_F / 180, sx = sinf(ang), cy_ = -cosf(ang);
            gpaint p = gp_solid(dim ? 0x9A9DA4 : 0xFF6A1F, 1);
            g_line(u->r, KX(m, 22 + sx * r * 0.15f), KY(m, 22 + cy_ * r * 0.15f), KX(m, 22 + sx * r * 0.86f),
                   KY(m, 22 + cy_ * r * 0.86f), (small ? 2.6f : 2.2f) * m.s, &p, 1);
        }
        break;
    }
    case KNOB_CLASSIC:
        k_arc_dash(u, m, 16, 1.5f, 0x2A3A52, 1, 3.5f);
        k_arc(u, m, 16, 0, value, 1.5f, 0x4FD1FF, 0);
        k_circle(u, m, 22, 22, 12.6f, 0x4FD1FF, 1);
        k_circle(u, m, 22, 22, 11.4f, 0x060B14, 1);
        k_circle(u, m, 22, 22, 1.6f, 0x4FD1FF, 1);
        k_pointer(u, m, value, 20.5f, 10.5f, 1.6f, 0xFFD23F, 0);
        break;
    case KNOB_L400: {
        k_arc(u, m, 16, 0, 1, 2.5f, 0xB7BDAE, 0);
        k_arc(u, m, 16, 0, value, 2.5f, 0x24231F, 0);
        k_circle(u, m, 22, 23, 13, 0x5A4A2A, 0.35f);
        k_circle(u, m, 22, 22, 13.8f, 0x8E8572, 1);
        k_circle(u, m, 22, 22, 12.2f, 0xCFC5AF, 1);
        k_ring(u, m, 13, 1.6f, 0x8E8572, 0.9f);
        k_circle(u, m, 22, 22, 11.1f, 0x9A917D, 1);
        static const float off[3] = { 0, 0.6f, 1 };
        static const uint32_t c[3] = { 0xFBF7EC, 0xDCD2BC, 0xB7AC92 };
        k_radial(u, m, 10.8f, 0.4f, 0.3f, 0.9f, 3, off, c);
        k_pointer(u, m, value, 18, 12.5f, 2.2f, 0x24231F, 1);
        break;
    }
    default:
        k_circle(u, m, 22, 22, 13.5f, UK(u, K_EDGE), 1);
        k_circle(u, m, 22, 22, 12.5f, UK(u, K_KEY), 1);
        k_arc(u, m, 16, 0, 1, 3, UK(u, K_WELL), 0);
        k_arc(u, m, 16, 0, value, 3, dim ? UK(u, K_DIM) : UK(u, K_ACCENT), 0);
        k_pointer(u, m, value, 20, 11, 2.5f, UK(u, K_TEXT), 1);
        break;
    }
    if (!id) u->tip_off = 1;
    if (id) {
        ui_hitbox *b = ui_hit(u, x, y, size, size, id, arg);
        b->kind = UI_HIT_KNOB;
        b->value = value;
        b->step = steps > 0 ? 1.0f / steps : 0.02f;
    }
}

void ui_knob(ui *u, float x, float y, float value, int steps, int id, int arg)
{
    ui_knob_sized(u, x, y, 44, value, steps, id, arg);
}

/* The jog wheel: a disc of d x d at x, y with a grip of ridges that turn with
 * `turns` (one turn = 1), in the colours of the style's knobs. */
/* A dot or tick at angle a (turns, clockwise from the top), radius r, in the
 * jog's 44 box. */
static void j_dot(ui *u, kmap m, float a, float r, float size, uint32_t rgb, float alpha)
{
    float t = a * 2 * PI_F;
    k_circle(u, m, 22 + sinf(t) * r, 22 - cosf(t) * r, size, rgb, alpha);
}

static void j_tick(ui *u, kmap m, float a, float r0, float r1, float w, uint32_t rgb)
{
    float t = a * 2 * PI_F, sx = sinf(t), cy = -cosf(t);
    gpaint p = gp_solid(rgb, 1);
    g_line(u->r, KX(m, 22 + sx * r0), KY(m, 22 + cy * r0), KX(m, 22 + sx * r1), KY(m, 22 + cy * r1), w * m.s, &p, 1);
}

void ui_jog(ui *u, float x, float y, float d, float turns, int id, int arg)
{
    kmap m = { x * u->s, y * u->s, u->s * d / 44 };
    float t = turns - floorf(turns);
    switch (u->t->knob) {
    case KNOB_DECK: {       /* a dark wheel: a ridged rim, a ring, a finger dimple that turns */
        k_circle(u, m, 22, 23.2f, 21, 0x000000, 0.5f);
        k_circle(u, m, 22, 22, 21.6f, 0x08090A, 1);
        static const float off[2] = { 0, 1 };
        static const uint32_t c[2] = { 0x55575C, 0x1E1F22 };
        k_radial(u, m, 21, 0.45f, 0.35f, 0.7f, 2, off, c);
        for (int i = 0; i < 48; i++) j_tick(u, m, (float)i / 48 + t, 18, 21, 0.9f, 0x0E0F11);
        k_ring(u, m, 13.4f, 0.8f, 0x2E3034, 0);
        j_dot(u, m, t + 0.14f, 9.6f, 3.6f, 0x141517, 1);
        j_dot(u, m, t + 0.14f, 9.6f, 3.6f, 0x000000, 0.25f);
        break;
    }
    case KNOB_LIGHT: {      /* printed: a white disc, a fixed scale of ticks, one line that turns */
        for (int i = 0; i < 36; i++) j_tick(u, m, (float)i / 36, 19.5f, i % 3 ? 20.8f : 21.8f, 1, 0xB5B0A6);
        k_circle(u, m, 22, 22.8f, 16.5f, 0xB5B0A6, 0.45f);
        k_circle(u, m, 22, 22, 16.5f, 0xB5B0A6, 1);
        k_circle(u, m, 22, 22, 15.5f, 0xFFFFFF, 1);
        k_ring(u, m, 11, 0.8f, 0xDAD6CE, 0);
        j_tick(u, m, t, 4, 14.5f, 2, 0xC2410C);
        k_circle(u, m, 22, 22, 2.2f, 0xC2410C, 1);
        break;
    }
    case KNOB_CLASSIC: {    /* an LED ring: the dots near the turn light up */
        k_circle(u, m, 22, 22, 21.5f, 0x060B14, 1);
        k_ring(u, m, 21, 1, 0x2A3A52, 0);
        for (int i = 0; i < 24; i++) {
            float f = (float)i / 24, dd = fabsf(f - t);
            if (dd > 0.5f) dd = 1 - dd;
            float lit = dd < 0.13f ? 1 - dd / 0.13f : 0;
            j_dot(u, m, f, 17.5f, 1.4f, lit > 0 ? 0x4FD1FF : 0x2A3A52, lit > 0 ? 0.35f + 0.65f * lit : 1);
        }
        k_circle(u, m, 22, 22, 12.6f, 0x4FD1FF, 1);
        k_circle(u, m, 22, 22, 11.4f, 0x0B1424, 1);
        j_tick(u, m, t, 3, 9.5f, 1.6f, 0xFFD23F);
        k_circle(u, m, 22, 22, 1.8f, 0xFFD23F, 1);
        break;
    }
    case KNOB_L400: {       /* the recorder's thumbwheel: a knurled edge round a machined face */
        k_circle(u, m, 22, 23, 21.5f, 0x5A4A2A, 0.35f);
        k_circle(u, m, 22, 22, 21.5f, 0x8E8572, 1);
        for (int i = 0; i < 60; i++) j_tick(u, m, (float)i / 60 + t, 18.6f, 21.2f, 0.9f, 0x6E6655);
        static const float off[3] = { 0, 0.6f, 1 };
        static const uint32_t c[3] = { 0xFBF7EC, 0xDCD2BC, 0xB7AC92 };
        k_radial(u, m, 18, 0.4f, 0.3f, 0.95f, 3, off, c);
        k_ring(u, m, 14, 0.6f, 0xB7AC92, 0);
        k_ring(u, m, 10, 0.6f, 0xB7AC92, 0);
        k_ring(u, m, 6, 0.6f, 0xB7AC92, 0);
        j_dot(u, m, t, 14, 2.2f, 0x24231F, 1);
        break;
    }
    default: {              /* studio: flat and quiet; a short lit arc shows the turn */
        k_circle(u, m, 22, 22, 21, UK(u, K_EDGE), 1);
        k_circle(u, m, 22, 22, 20, UK(u, K_KEY), 1);
        k_ring(u, m, 17, 2.5f, UK(u, K_WELL), 0);
        for (int i = -3; i <= 3; i++) j_dot(u, m, t + i * 0.012f, 17, 1.35f, UK(u, K_ACCENT), 1 - fabsf((float)i) * 0.25f);
        k_circle(u, m, 22, 22, 12, UK(u, K_WELL), 1);
        j_dot(u, m, t, 7.5f, 1.8f, UK(u, K_TEXT), 1);
        break;
    }
    }
    if (!id) u->tip_off = 1;
    else ui_hit(u, x, y, d, d, id, arg);
}

/* ---- level meters ----
 * One scale of 48 dB (the recorder's REC_METER_MIN..0), drawn in the style's own
 * way (theme.h: ui_meter_look). Levels are fractions of the scale: peak and
 * rms are what is heard now (rms < 0: not known), hold is the held peak
 * (< 0: none). The scale runs from the bottom (vertical) or the left. */

#define METER_PAD 3
#define METER_LIMIT (44.0f / 48)        /* -4 dB: the limit; red from here */
#define METER_WARM (36.0f / 48)         /* -12 dB: yellow from here */

typedef struct {
    ui *u;
    int vert;
    float x, y, len, thick;             /* the inside of the well */
} mgeo;

/* a0..a1 along the scale, c0..c1 across it */
static void m_rect(const mgeo *g, float a0, float a1, float c0, float c1, uint32_t rgb, float a, float r)
{
    if (a1 <= a0 || c1 <= c0) return;
    if (g->vert) ui_rrect_a(g->u, g->x + c0, g->y + g->len - a1, c1 - c0, a1 - a0, r, rgb, a);
    else ui_rrect_a(g->u, g->x + a0, g->y + c0, a1 - a0, c1 - c0, r, rgb, a);
}

static float m_clamp(float f) { return f < 0 ? 0 : f > 1 ? 1 : f; }

/* the lit colour of a place on the scale */
static uint32_t m_zone(const ui_meter_look *m, float f, uint32_t tint)
{
    if (tint) return tint;
    return f >= METER_LIMIT ? m->hi : f >= METER_WARM ? m->mid : m->lo;
}

/* a bar up to `end` (along the scale) in the zone colours, across c0..c1 */
static void m_zbar(const mgeo *g, const ui_meter_look *m, float end, float c0, float c1, uint32_t tint, float lighten)
{
    static const float z[4] = { 0, METER_WARM, METER_LIMIT, 1 };
    for (int k = 0; k < 3; k++) {
        float a0 = z[k] * g->len, a1 = end < z[k + 1] * g->len ? end : z[k + 1] * g->len;
        uint32_t c = m_zone(m, z[k], tint);
        m_rect(g, a0, a1, c0, c1, lighten > 0 ? ui_mix(c, 0xFFFFFF, lighten) : c, 1, 0);
    }
}

/* ticks at both edges of the well, every `step` of the scale */
static void m_ticks(const mgeo *g, int step_n, int long_n, float tlen, uint32_t rgb)
{
    for (int k = 1; k < step_n; k++) {
        float a = g->len * k / step_n - 0.5f;
        float l = k % long_n == 0 ? tlen + 1 : tlen;
        m_rect(g, a, a + 1, 0, l, rgb, 0.8f, 0);
        m_rect(g, a, a + 1, g->thick - l, g->thick, rgb, 0.8f, 0);
    }
}

/* the colour of the smooth bar at a place on the scale: green, then yellow, then red */
static uint32_t m_grad(const ui_meter_look *m, float f, uint32_t tint)
{
    if (tint) return tint;
    if (f <= METER_WARM) return ui_mix(m->lo, m->mid, m_clamp((f - 0.40f) / (METER_WARM - 0.40f)));
    return ui_mix(m->mid, m->hi, m_clamp((f - METER_WARM) / (METER_LIMIT - METER_WARM)));
}

static void meter(ui *u, int vert, float x, float y, float w, float h, float peak, float rms, float hold, uint32_t tint)
{
    const ui_meter_look *m = &u->t->meter;
    if (w <= 2 * METER_PAD || h <= 2 * METER_PAD) return;
    ui_box(u, x, y, w, h, 3, m->ground, m->edge);
    mgeo g = { u, vert, x + METER_PAD, y + METER_PAD, vert ? h - 2 * METER_PAD : w - 2 * METER_PAD,
               vert ? w - 2 * METER_PAD : h - 2 * METER_PAD };
    peak = m_clamp(peak);
    if (m->kind == METER_LCD) tint = 0;
    ui_clip(u, x + 1, y + 1, w - 2, h - 2);

    switch (m->kind) {
    case METER_VFD:
    case METER_LCD: {
        /* segments: one per dB, or per 2 dB where the meter is short */
        int n = g.len / 48 >= 3 ? 48 : 24;
        float gap = g.len / n >= 5 ? 2 : 1, pitch = (g.len + gap) / n, sw = pitch - gap;
        int lit = (int)lroundf(peak * n), hs = hold > 0 ? (int)ceilf(m_clamp(hold) * n) - 1 : -1;
        int vfd = m->kind == METER_VFD;
        if (vfd && lit > 0) {
            /* the glow of the lit part, in its own colours */
            int warm = (int)ceilf(METER_WARM * n);
            ui_shade lo = { 0, 6, 0.5f, m_zone(m, 0, tint) }, hot = { 0, 6, 0.5f, m_zone(m, METER_WARM, tint) };
            float e = lit * pitch - gap, e2 = warm * pitch - gap, el = lit < warm ? e : e2;
            if (vert) ui_shadow(u, g.x, g.y + g.len - el, g.thick, el, 1, &lo);
            else ui_shadow(u, g.x, g.y, el, g.thick, 1, &lo);
            if (lit > warm) {
                if (vert) ui_shadow(u, g.x, g.y + g.len - e, g.thick, e - e2, 1, &hot);
                else ui_shadow(u, g.x + e2, g.y, e - e2, g.thick, 1, &hot);
            }
        }
        for (int i = 0; i < n; i++) {
            float a0 = i * pitch, f = (float)i / n;
            int on = i < lit || i == hs;
            uint32_t c = on ? m_zone(m, f, tint) : m->off;
            m_rect(&g, a0, a0 + sw, 0, g.thick, c, 1, vfd ? 1 : 0);
            /* a brighter core, like the glass of a fluorescent tube */
            if (vfd && on && g.thick >= 8)
                m_rect(&g, a0, a0 + sw, g.thick * 0.32f, g.thick * 0.68f, ui_mix(c, 0xFFFFFF, 0.4f), 1, 0);
        }
        break;
    }
    case METER_SMOOTH: {
        /* a continuous bar, the colour of each place fixed on the scale; the
         * track behind it is the same gradient, very dim */
        enum { N = 48 };
        float end = peak * g.len;
        for (int i = 0; i < N; i++) {
            float f = (i + 0.5f) / N, a0 = (float)i / N * g.len;
            uint32_t c = m_grad(m, f, tint);
            m_rect(&g, a0, g.len, 0, g.thick, ui_mix(m->ground, c, 0.14f), 1, 0);
        }
        for (int i = 0; i < N && (float)i / N * g.len < end; i++) {
            float f = (i + 0.5f) / N, a0 = (float)i / N * g.len;
            m_rect(&g, a0, end, 0, g.thick, m_grad(m, f, tint), 1, 0);
        }
        if (hold > 0) {
            float a = m_clamp(hold) * g.len;
            m_rect(&g, a - 1.5f, a, 0, g.thick, m->hold, 1, 0);
        }
        break;
    }
    case METER_STUDIO: {
        /* the average in a slim bar, inside the wider, lighter bar of the peak */
        float tk = g.thick >= 8 ? 2 : 0, c0 = tk, c1 = g.thick - tk, mid = g.thick / 2;
        m_ticks(&g, 8, 2, tk, m->tick);
        m_zbar(&g, m, peak * g.len, c0, c1, tint, 0.35f);
        if (rms >= 0) {
            float sl = (c1 - c0) * 0.4f;
            if (sl < 2) sl = 2;
            m_zbar(&g, m, m_clamp(rms) * g.len, mid - sl / 2, mid + sl / 2, tint, 0);
        }
        if (hold > 0) {
            float a = m_clamp(hold) * g.len;
            m_rect(&g, a - 1.5f, a, c0, c1, m->hold, 1, 0);
        }
        break;
    }
    default: {
        /* printed: one ink on paper, fine ticks, red only past the limit */
        float tk = g.thick >= 8 ? 3 : 0, bt = g.thick * 0.45f;
        if (bt < 3) bt = 3;
        float c0 = (g.thick - bt) / 2, c1 = c0 + bt;
        m_ticks(&g, 16, 4, tk - 1, m->tick);
        m_zbar(&g, m, peak * g.len, c0, c1, tint, 0);
        if (hold > 0) {
            float a = m_clamp(hold) * g.len;
            m_rect(&g, a - 1.5f, a, tk > 0 ? tk : 0, tk > 0 ? g.thick - tk : g.thick, m->hold, 1, 0);
        }
        break;
    }
    }
    ui_unclip(u);
}

void ui_meter_v(ui *u, float x, float y, float w, float h, float peak, float rms, float hold)
{
    meter(u, 1, x, y, w, h, peak, rms, hold, 0);
}

void ui_meter_h(ui *u, float x, float y, float w, float h, float peak, float rms, float hold)
{
    meter(u, 0, x, y, w, h, peak, rms, hold, 0);
}

void ui_meter_bar_h(ui *u, float x, float y, float w, float h, float frac, uint32_t rgb)
{
    meter(u, 0, x, y, w, h, frac, -1, -1, rgb);
}

uint32_t ui_lcd(ui *u, float x, float y, float w, float h, uint32_t text_rgb)
{
    const ui_theme *t = u->t;
    if (!t->lcd) {
        ui_box(u, x, y, w, h, 4, UK(u, K_ROOT), UK(u, K_BLACK));
        return text_rgb;
    }
    ui_rrect(u, x, y, w, h, 4, t->lcd_edge);
    ui_rrect(u, x + 2, y + 2, w - 4, h - 4, 2, t->lcd_bg);
    ui_shade sh = { 2, 6, t->lcd_inset, 0x14190A };
    ui_inset(u, x + 2, y + 2, w - 4, h - 4, 2, &sh);
    return t->lcd_text;
}

void ui_bars(ui *u, float x, float y, float w, float h, const float *v, int n, float gap, int played,
             uint32_t on, uint32_t off)
{
    if (n <= 0 || !v) return;
    if (w <= 0) return;
    float mx = 0;
    for (int i = 0; i < n; i++)
        if (v[i] > mx) mx = v[i];
    /* columns of at least a pixel: too many values for the width are taken a few at a time (the
     * loudest of each run), so the bars always stay inside w */
    int m = n;
    if ((w - (n - 1) * gap) / n < 1.0f) {
        m = (int)((w + gap) / (1.0f + gap));
        if (m < 1) m = 1;
        if (m > n) m = n;
    }
    float bwid = (w - (m - 1) * gap) / m;
    if (bwid < 0.5f) bwid = 0.5f;
    for (int c = 0; c < m; c++) {
        int i0 = (int)((long long)c * n / m), i1 = (int)((long long)(c + 1) * n / m);
        if (i1 <= i0) i1 = i0 + 1;
        float pv = 0;
        for (int i = i0; i < i1 && i < n; i++)
            if (v[i] > pv) pv = v[i];
        float f = mx > 0 ? pv / mx : 0, bh = h * f;
        if (bh < 1) bh = 1;
        ui_rect(u, x + c * (bwid + gap), y + (h - bh) / 2, bwid, bh, i0 < played ? on : off);
    }
}

void ui_icon_k(ui *u, int icon, float cx, float cy, float k, uint32_t rgb)
{
    float s = u->s * k, X = cx * u->s, Y = cy * u->s;
    gpaint p = gp_solid(rgb, 1);
#define PT(a, b) (gpt){ X + (a) * s, Y + (b) * s }
    switch (icon) {
    case ICON_PREV: {   /* M2 2h2v10H2z M12 2v10L5 7z in a 14 box */
        gpt bar[4] = { PT(-5, -5), PT(-3, -5), PT(-3, 5), PT(-5, 5) };
        gpt tr[3] = { PT(5, -5), PT(5, 5), PT(-2, 0) };
        g_fill_path(u->r, bar, 4, &p, 1);
        g_fill_path(u->r, tr, 3, &p, 1);
        break;
    }
    case ICON_NEXT: {
        gpt bar[4] = { PT(3, -5), PT(5, -5), PT(5, 5), PT(3, 5) };
        gpt tr[3] = { PT(-5, -5), PT(2, 0), PT(-5, 5) };
        g_fill_path(u->r, bar, 4, &p, 1);
        g_fill_path(u->r, tr, 3, &p, 1);
        break;
    }
    case ICON_PLAY: {   /* M3.5 1.5v11l9-5.5z */
        gpt tr[3] = { PT(-3.5f, -5.5f), PT(5.5f, 0), PT(-3.5f, 5.5f) };
        g_fill_path(u->r, tr, 3, &p, 1);
        break;
    }
    case ICON_PAUSE: {  /* M3 2h3v10H3z M8 2h3v10H8z */
        gpt a[4] = { PT(-4, -5), PT(-1, -5), PT(-1, 5), PT(-4, 5) };
        gpt b[4] = { PT(1, -5), PT(4, -5), PT(4, 5), PT(1, 5) };
        g_fill_path(u->r, a, 4, &p, 1);
        g_fill_path(u->r, b, 4, &p, 1);
        break;
    }
    case ICON_STOP: {
        gpt a[4] = { PT(-4.5f, -4.5f), PT(4.5f, -4.5f), PT(4.5f, 4.5f), PT(-4.5f, 4.5f) };
        g_fill_path(u->r, a, 4, &p, 1);
        break;
    }
    case ICON_RECORD:
        g_fill_circle(u->r, X, Y, 5 * s, &p);
        break;
    case ICON_GEAR: {
        gpt pts[64];
        int n = 0;
        for (int i = 0; i < 8; i++) {
            float a = i * PI_F / 4;
            float r1 = 6.2f, r0 = 4.6f, hw = 0.26f;
            pts[n++] = PT(cosf(a - hw - 0.12f) * r0, sinf(a - hw - 0.12f) * r0);
            pts[n++] = PT(cosf(a - hw) * r1, sinf(a - hw) * r1);
            pts[n++] = PT(cosf(a + hw) * r1, sinf(a + hw) * r1);
            pts[n++] = PT(cosf(a + hw + 0.12f) * r0, sinf(a + hw + 0.12f) * r0);
        }
        /* not convex: a ring for the body, the teeth as quads */
        gpt c[96];
        int k = g_arc_path(X, Y, 3.75f * s, 0, 2 * PI_F, c, 96);
        g_stroke(u->r, c, k - 1, 1, 2.5f * s, &p, 0);
        for (int i = 0; i < 8; i++) g_fill_path(u->r, pts + 4 * i, 4, &p, 1);
        break;
    }
    case ICON_CHEVRON: {
        gpt c[3] = { PT(-3.5f, -1.5f), PT(0, 2), PT(3.5f, -1.5f) };
        g_stroke(u->r, c, 3, 0, 1.4f * s, &p, 0);
        break;
    }
    case ICON_CHECK: {
        gpt c[3] = { PT(-4, 0), PT(-1.2f, 3), PT(4, -3.5f) };
        g_stroke(u->r, c, 3, 0, 1.6f * s, &p, 0);
        break;
    }
    case ICON_SEARCH: {
        gpt c[64];
        int n = g_arc_path(X - 1 * s, Y - 1 * s, 4 * s, 0, 2 * PI_F, c, 64);
        g_stroke(u->r, c, n - 1, 1, 1.3f * s, &p, 0);
        g_line(u->r, X + 2 * s, Y + 2 * s, X + 5 * s, Y + 5 * s, 1.5f * s, &p, 1);
        break;
    }
    case ICON_PLUS:
        g_line(u->r, X - 4 * s, Y, X + 4 * s, Y, 1.4f * s, &p, 0);
        g_line(u->r, X, Y - 4 * s, X, Y + 4 * s, 1.4f * s, &p, 0);
        break;
    case ICON_MARK: {   /* the app mark: a small cassette outline 24 x 16 */
        gpt o[4 * (GFX_ARC_MAX + 1)];
        int n = g_rrect_path(X - 11 * s, Y - 7 * s, 22 * s, 14 * s, 2.5f * s, o);
        g_stroke(u->r, o, n, 1, 1.5f * s, &p, 0);
        gpt c[64];
        int k = g_arc_path(X - 5 * s, Y - 1 * s, 2.6f * s, 0, 2 * PI_F, c, 64);
        g_stroke(u->r, c, k - 1, 1, 1.4f * s, &p, 0);
        k = g_arc_path(X + 5 * s, Y - 1 * s, 2.6f * s, 0, 2 * PI_F, c, 64);
        g_stroke(u->r, c, k - 1, 1, 1.4f * s, &p, 0);
        g_line(u->r, X - 5 * s, Y + 4.5f * s, X + 5 * s, Y + 4.5f * s, 1.4f * s, &p, 0);
        break;
    }
    case ICON_CUT: {    /* scissors: two rings, two blades crossing */
        gpt c[64];
        int k = g_arc_path(X - 3 * s, Y + 3.5f * s, 1.9f * s, 0, 2 * PI_F, c, 64);
        g_stroke(u->r, c, k - 1, 1, 1.3f * s, &p, 0);
        k = g_arc_path(X + 3 * s, Y + 3.5f * s, 1.9f * s, 0, 2 * PI_F, c, 64);
        g_stroke(u->r, c, k - 1, 1, 1.3f * s, &p, 0);
        g_line(u->r, X - 1.8f * s, Y + 2 * s, X + 3.5f * s, Y - 6 * s, 1.4f * s, &p, 1);
        g_line(u->r, X + 1.8f * s, Y + 2 * s, X - 3.5f * s, Y - 6 * s, 1.4f * s, &p, 1);
        break;
    }
    case ICON_JOIN: {   /* two blocks with a bridge */
        gpt a[4] = { PT(-6, -4), PT(-1.5f, -4), PT(-1.5f, 4), PT(-6, 4) };
        gpt b[4] = { PT(1.5f, -4), PT(6, -4), PT(6, 4), PT(1.5f, 4) };
        gpt m[4] = { PT(-2, -1), PT(2, -1), PT(2, 1), PT(-2, 1) };
        g_fill_path(u->r, a, 4, &p, 1);
        g_fill_path(u->r, b, 4, &p, 1);
        g_fill_path(u->r, m, 4, &p, 1);
        break;
    }
    case ICON_UNDO: {   /* a half turn back, the head at the left */
        gpt c[64];
        int k = g_arc_path(X + 0.5f * s, Y + 1.5f * s, 4.5f * s, PI_F, 2 * PI_F + 0.5f, c, 64);
        g_stroke(u->r, c, k, 0, 1.5f * s, &p, 0);
        gpt h[3] = { PT(-6.5f, 0), PT(-1.5f, 0.5f), PT(-4.5f, 4.5f) };
        g_fill_path(u->r, h, 3, &p, 1);
        break;
    }
    case ICON_RESPLIT: {    /* a turn all round: do it again */
        gpt c[64];
        int k = g_arc_path(X, Y, 4.8f * s, -PI_F / 2 + 0.7f, 1.5f * PI_F, c, 64);
        g_stroke(u->r, c, k, 0, 1.5f * s, &p, 0);
        gpt h[3] = { PT(-1.5f, -7.5f), PT(2.5f, -4.8f), PT(-1.5f, -2) };
        g_fill_path(u->r, h, 3, &p, 1);
        break;
    }
    case ICON_START: case ICON_END: {  /* [> and <] : a bracket and where the note goes */
        float d = icon == ICON_START ? 1 : -1;
        gpt b[4] = { PT(d * -2, -6), PT(d * -5.5f, -6), PT(d * -5.5f, 6), PT(d * -2, 6) };
        g_stroke(u->r, b, 4, 0, 1.5f * s, &p, 0);
        gpt t[3] = { PT(d * -1, -3.5f), PT(d * 5, 0), PT(d * -1, 3.5f) };
        g_fill_path(u->r, t, 3, &p, 1);
        break;
    }
    case ICON_NUDGE_L: case ICON_NUDGE_R: {    /* <| and |> : the cut moves */
        float d = icon == ICON_NUDGE_R ? 1 : -1;
        g_line(u->r, X - d * 4 * s, Y - 6 * s, X - d * 4 * s, Y + 6 * s, 1.5f * s, &p, 0);
        gpt t[3] = { PT(d * -1.5f, -4), PT(d * 5, 0), PT(d * -1.5f, 4) };
        g_fill_path(u->r, t, 3, &p, 1);
        break;
    }
    case ICON_BACK: case ICON_FWD: {   /* << and >> */
        float d = icon == ICON_FWD ? 1 : -1;
        gpt a[3] = { PT(d * -6, -4.5f), PT(d * 0, 0), PT(d * -6, 4.5f) };
        gpt b[3] = { PT(d * 0, -4.5f), PT(d * 6, 0), PT(d * 0, 4.5f) };
        g_fill_path(u->r, a, 3, &p, 1);
        g_fill_path(u->r, b, 3, &p, 1);
        break;
    }
    case ICON_LOOP: {   /* a loop with its arrow */
        gpt o[4 * (GFX_ARC_MAX + 1)];
        int n = g_rrect_path(X - 6 * s, Y - 4 * s, 12 * s, 8 * s, 3 * s, o);
        g_stroke(u->r, o, n, 1, 1.5f * s, &p, 0);
        gpt h[3] = { PT(-1, -7), PT(3, -4), PT(-1, -1) };
        g_fill_path(u->r, h, 3, &p, 1);
        break;
    }
    case ICON_ZOOM_IN: case ICON_ZOOM_OUT: {   /* a lens with + or - */
        gpt c[64];
        int n = g_arc_path(X - 1 * s, Y - 1 * s, 4.6f * s, 0, 2 * PI_F, c, 64);
        g_stroke(u->r, c, n - 1, 1, 1.4f * s, &p, 0);
        g_line(u->r, X + 2.4f * s, Y + 2.4f * s, X + 6 * s, Y + 6 * s, 1.8f * s, &p, 1);
        g_line(u->r, X - 3.4f * s, Y - 1 * s, X + 1.4f * s, Y - 1 * s, 1.3f * s, &p, 0);
        if (icon == ICON_ZOOM_IN) g_line(u->r, X - 1 * s, Y - 3.4f * s, X - 1 * s, Y + 1.4f * s, 1.3f * s, &p, 0);
        break;
    }
    case ICON_REWIND: {     /* two triangles pointing left */
        gpt a[3] = { PT(-1, -5), PT(-1, 5), PT(-8, 0) };
        gpt b[3] = { PT(7, -5), PT(7, 5), PT(0, 0) };
        g_fill_path(u->r, a, 3, &p, 1);
        g_fill_path(u->r, b, 3, &p, 1);
        break;
    }
    default: break;
    }
#undef PT
}

void ui_icon(ui *u, int icon, float cx, float cy, uint32_t rgb) { ui_icon_k(u, icon, cx, cy, 1, rgb); }

/* ---- drop-down menus ---- */

void ui_menu_open(ui *u, int id, int arg, float ax, float ay, float aw, float ah, int up, int right)
{
    ui_menu *m = &u->menu;
    int again = m->open && m->panel && m->id == id && m->arg == arg, focus = m->focus, keys = m->keys;
    float wheel = m->wheel;
    memset(m, 0, sizeof *m);
    if (again) {                /* a panel filled anew: the keyboard stays where it was */
        m->focus = focus;
        m->keys = keys;
        m->wheel = wheel;
    }
    m->open = 1;
    m->id = id;
    m->arg = arg;
    m->ax = ax;
    m->ay = ay;
    m->aw = aw;
    m->ah = ah;
    m->up = up;
    m->right = right;
    m->sel = -1;
    m->hover = -1;
}

void ui_menu_add(ui *u, const char *name, const char *info, int selected)
{
    ui_menu *m = &u->menu;
    if (!m->open || m->n == UI_MENU_MAX) return;
    ui_menu_item *it = &m->item[m->n];
    snprintf(it->name, sizeof it->name, "%s", name ? name : "");
    snprintf(it->info, sizeof it->info, "%s", info ? info : "");
    it->dim = 0;
    if (selected) {
        m->sel = m->hover = m->n;
        m->top = m->n - 3 > 0 ? m->n - 3 : 0;     /* the chosen one in view */
    }
    m->n++;
}

void ui_menu_dim_last(ui *u)
{
    ui_menu *m = &u->menu;
    if (m->open && m->n > 0) m->item[m->n - 1].dim = 1;
}

void ui_menu_close(ui *u) { u->menu.open = 0; }

void ui_menu_panel(ui *u, float min_w)
{
    ui_menu *m = &u->menu;
    m->panel = 1;
    m->min_w = min_w;
}

static ui_menu_row *add_row(ui_menu *m, int kind)
{
    if (!m->open || m->nrows == UI_MENU_ROWS) return NULL;
    ui_menu_row *r = &m->row[m->nrows++];
    memset(r, 0, sizeof *r);
    r->kind = kind;
    for (int i = 0; i < m->nrows - 1; i++)
        if (m->row[i].kind == kind) r->ord++;     /* gaps count: indexes stay put */
    return r;
}

void ui_menu_seg(ui *u, const char *label, const char *unit, const char *const *cells, int n, int sel)
{
    ui_menu_row *r = add_row(&u->menu, UI_ROW_SEG);
    if (!r) return;
    if (n > UI_MENU_CELLS) n = UI_MENU_CELLS;
    snprintf(r->label, sizeof r->label, "%s", label ? label : "");
    snprintf(r->unit, sizeof r->unit, "%s", unit ? unit : "");
    for (int i = 0; i < n; i++) snprintf(r->cell[i], sizeof r->cell[i], "%s", cells[i]);
    r->n = n;
    r->sel = sel;
}

void ui_menu_toggle(ui *u, const char *label, int on)
{
    ui_menu_row *r = add_row(&u->menu, UI_ROW_TOGGLE);
    if (!r) return;
    snprintf(r->label, sizeof r->label, "%s", label ? label : "");
    r->on = on != 0;
}

void ui_menu_gap(ui *u, int kind)
{
    ui_menu_row *r = add_row(&u->menu, kind);
    if (r) r->gap = 1;
}

void ui_menu_rule(ui *u) { add_row(&u->menu, UI_ROW_RULE); }

void ui_menu_reading(ui *u, const char *label, const char *value)
{
    ui_menu_row *r = add_row(&u->menu, UI_ROW_READ);
    if (!r) return;
    snprintf(r->label, sizeof r->label, "%s", label ? label : "");
    snprintf(r->unit, sizeof r->unit, "%s", value ? value : "");
}

int ui_menu_is_open(const ui *u, int id) { return u->menu.open && u->menu.id == id; }

#define MENU_ROW 24
/* a panel under its list: a hairline, then its rows: a setting (label row and
 * switch), a switch, a reading, a hairline */
#define PANEL_SEP 9
#define PANEL_SEG (16 + 26 + 8)
#define PANEL_TOGGLE 26
#define PANEL_READ 24

static float row_h(const ui_menu_row *r)
{
    switch (r->kind) {
    case UI_ROW_SEG: return PANEL_SEG;
    case UI_ROW_TOGGLE: return PANEL_TOGGLE;
    case UI_ROW_READ: return PANEL_READ;
    default: return PANEL_SEP;
    }
}

/* Can the keyboard stop on it? */
static int row_focus(const ui_menu_row *r)
{
    return !r->gap && ((r->kind == UI_ROW_SEG && r->n > 0) || r->kind == UI_ROW_TOGGLE);
}

/* The height of a panel's part under the list (0: a menu). */
static float panel_extra(const ui_menu *m)
{
    if (!m->panel) return 0;
    float h = PANEL_SEP + 2;
    for (int i = 0; i < m->nrows; i++) h += row_h(&m->row[i]);
    return h;
}

static void menu_layout(ui *u)
{
    ui_menu *m = &u->menu;
    ui_font b = ui_body(u);
    float nw = 0, iw = 0;
    for (int i = 0; i < m->n; i++) {
        float a = ui_str_w(u, b, m->item[i].name), c = ui_str_w(u, b, m->item[i].info);
        if (a > nw) nw = a;
        if (c > iw) iw = c;
    }
    float w = 20 + nw + (iw > 0 ? 18 + iw : 0) + 2;
    if (w < m->aw) w = m->aw;
    float extra = panel_extra(m);
    if (m->panel) {
        if (m->min_w > w) w = m->min_w;
        for (int i = 0; i < m->nrows; i++) {
            const ui_menu_row *r = &m->row[i];
            float need = 0;
            if (r->gap) continue;
            if (r->kind == UI_ROW_SEG && r->n > 0) {
                const char *cells[UI_MENU_CELLS];
                for (int k = 0; k < r->n; k++) cells[k] = r->cell[k];
                need = 20 + ui_seg_w(u, cells, r->n, UI_MENU_SEG_PAD);
            } else if (r->kind == UI_ROW_TOGGLE) {
                need = 20 + 17 + ui_str_w(u, b, r->label);
            } else if (r->kind == UI_ROW_READ) {
                need = 20 + ui_str_w(u, b, r->label) + 18 + ui_str_w(u, b, r->unit);
            }
            if (need > w) w = need;
        }
    }
    /* as many rows as fit on the side it opens to (the other side if that has more room) */
    float below = u->h - 4 - (m->ay + m->ah + 2), above = m->ay - 2 - 4;
    int up = m->up;
    float room = up ? above : below;
    if (m->n * MENU_ROW + 8 + extra > room && (up ? below : above) > room) {
        up = !up;
        room = up ? above : below;
    }
    int vis = (int)((room - 8 - extra) / MENU_ROW);
    if (vis < 1) vis = 1;
    if (vis > m->n) vis = m->n;
    m->vis = vis;
    if (m->top > m->n - vis) m->top = m->n - vis;
    if (m->top < 0) m->top = 0;
    float h = vis * MENU_ROW + 8 + extra;
    float x = m->right ? m->ax + m->aw - w : m->ax;
    float y = up ? m->ay - 2 - h : m->ay + m->ah + 2;
    if (x + w > u->w - 4) x = u->w - 4 - w;
    if (x < 4) x = 4;
    m->x = x;
    m->y = y;
    m->w = w;
    m->h = h;
    /* a panel's rows, top down from the list's end */
    float py = y + 4 + vis * MENU_ROW + 4 + PANEL_SEP;
    if (!m->panel) return;
    for (int i = 0; i < m->nrows; i++) {
        ui_menu_row *r = &m->row[i];
        r->w = r->h = 0;
        if (!r->gap && r->kind == UI_ROW_SEG && r->n > 0) {
            r->x = x + 10;
            r->y = py + 16;
            r->w = w - 20;
            r->h = 26;
            ui_segbox g;
            seg_inside(u, r->x, r->y, r->w, r->h, &g);
            /* cells of one width, unless a word would not fit in it ("More languages…"): then each as
             * wide as its word, and the room left shared alike */
            float wt[UI_MENU_CELLS], widest = 0, sum = 0;
            for (int k = 0; k < r->n; k++) {
                wt[k] = ui_str_w(u, seg_font(u), r->cell[k]) + 2 * UI_MENU_SEG_PAD;
                widest = fmaxf(widest, wt[k]);
                sum += wt[k];
            }
            int fit = widest <= g.w / r->n;
            for (int k = 0; k < r->n; k++) wt[k] += (g.w - sum) / r->n;
            for (int k = 0; k < r->n; k++)
                ui_seg_cell(u, &g, fit ? NULL : wt, r->n, k, &r->cell_x[k], &r->cell_w[k]);
        } else if (!r->gap && r->kind == UI_ROW_TOGGLE) {
            r->x = x + 6;
            r->y = py;
            r->w = w - 12;
            r->h = 22;
        }
        py += row_h(r);
    }
}

/* The panel under its list: hairline, then its rows (laid out by menu_layout). */
static void panel_draw(ui *u)
{
    ui_menu *m = &u->menu;
    ui_font b = ui_body(u);
    float sep = m->y + 4 + m->vis * MENU_ROW + 4;
    ui_rect(u, m->x + 1, sep + 4, m->w - 2, 1, UK(u, K_EDGE));
    float py = sep + PANEL_SEP;
    uint32_t ring = UK(u, K_ACCENT);
    for (int i = 0; i < m->nrows; i++) {
        const ui_menu_row *r = &m->row[i];
        int focus = m->keys && m->focus == i + 1;
        if (!r->gap && r->kind == UI_ROW_RULE) {
            ui_rect(u, m->x + 1, py + 4, m->w - 2, 1, UK(u, K_EDGE));
        } else if (!r->gap && r->kind == UI_ROW_SEG && r->n == 0 && r->label[0]) {
            /* a setting with nothing to choose: its label and text */
            ui_label(u, m->x + 10, py + 7, r->label, UK(u, K_DIM));
            ui_str(u, b, m->x + 10, py + 16 + 13, r->unit, UK(u, K_TEXT));
        } else if (!r->gap && r->kind == UI_ROW_SEG && r->n > 0) {
            ui_label(u, m->x + 10, py + 7, r->label, UK(u, K_DIM));
            if (r->unit[0]) ui_str_r(u, ui_label_font(u), m->x + m->w - 10, py + 7, r->unit, UK(u, K_DIM));
            ui_segbox g;
            ui_seg_frame(u, r->x, r->y, r->w, r->h, &g);
            ui_font f = { T_SEMI, (uint8_t)u->t->sg_upper, 11, u->t->sg_ls };
            for (int k = 0; k < r->n; k++) {
                float cx = r->cell_x[k], cw = r->cell_w[k];
                int on = k == r->sel;
                int hov = u->mouse_in && u->mx >= cx && u->mx < cx + cw && u->my >= g.y && u->my < g.y + g.h;
                uint32_t tc = ui_seg_cell_look(u, &g, cx, cw, on, hov, 0);
                ui_clip(u, cx, g.y, cw, g.h);
                ui_str_c(u, f, cx + cw / 2, g.y + g.h / 2, r->cell[k], tc);
                ui_unclip(u);
            }
            if (focus) ui_frame(u, r->x - 3, r->y - 3, r->w + 6, r->h + 6, u->t->r_sg + 3, ring);
        } else if (!r->gap && r->kind == UI_ROW_TOGGLE) {
            int hov = u->mouse_in && u->mx >= r->x && u->mx < r->x + r->w && u->my >= r->y && u->my < r->y + r->h;
            if (hov) ui_rect(u, m->x + 1, r->y, m->w - 2, r->h, UK(u, K_KEY));
            ui_toggle(u, m->x + 10, r->y + r->h / 2, r->label, NULL, r->on, 0, 0, 0);
            if (focus) ui_frame(u, r->x, r->y, r->w, r->h, u->t->r_field, ring);
        } else if (!r->gap && r->kind == UI_ROW_READ) {
            float cy = py + PANEL_READ / 2 - 2;
            ui_str(u, b, m->x + 10, cy, r->label, UK(u, K_DIM));
            ui_str_r(u, b, m->x + m->w - 10, cy, r->unit, UK(u, K_TEXT));
        }
        py += row_h(r);
    }
}

static void menu_draw(ui *u)
{
    ui_menu *m = &u->menu;
    if (!m->open) return;
    menu_layout(u);
    const ui_theme *t = u->t;
    ui_shadow(u, m->x, m->y, m->w, m->h, t->r_field, &t->menu_shadow);
    ui_box(u, m->x, m->y, m->w, m->h, t->r_field, t->menu_bg, UK(u, K_BLACK));
    ui_font b = ui_body(u);
    ui_clip(u, m->x, m->y + 1, m->w, m->h - 2);
    for (int i = m->top; i < m->n && i < m->top + m->vis; i++) {
        float ry = m->y + 4 + (i - m->top) * MENU_ROW;
        int hov = u->mouse_in && u->mx >= m->x && u->mx < m->x + m->w && u->my >= ry && u->my < ry + MENU_ROW;
        if (hov) m->hover = i;
        /* a panel marks the keyboard's row only while the keyboard is in the list */
        if (!m->item[i].dim && (hov || (i == m->hover && (!m->panel || (m->keys && m->focus == 0)))))
            ui_rect(u, m->x + 1, ry, m->w - 2, MENU_ROW, UK(u, K_KEY));
        uint32_t c = m->item[i].dim ? UK(u, K_FAINT) : i == m->sel ? UK(u, K_ACCENT) : UK(u, K_TEXT);
        ui_str(u, b, m->x + 10, ry + MENU_ROW / 2, m->item[i].name, c);
        if (m->item[i].info[0]) ui_str_r(u, b, m->x + m->w - 10, ry + MENU_ROW / 2, m->item[i].info, UK(u, K_DIM));
    }
    ui_unclip(u);
    if (m->vis < m->n) {     /* where in the list this is */
        float th = m->vis * MENU_ROW, bh = th * m->vis / m->n, by = m->y + 4 + th * m->top / m->n;
        ui_rrect(u, m->x + m->w - 5, by, 3, bh, 1.5f, UK(u, K_DIM));
    }
    if (m->panel) panel_draw(u);
}

static void menu_show(ui_menu *m, int i)
{
    if (i < m->top) m->top = i;
    if (m->vis > 0 && i >= m->top + m->vis) m->top = i - m->vis + 1;
}

static int chosen(ui_menu *m, int *id, int *arg, int *index, int i)
{
    *id = m->id;
    *arg = m->arg;
    *index = i;
    if (!m->panel) m->open = 0;
    return 2;
}

/* The keyboard's next part of a panel (d = +1 / -1): 0 the list, i + 1 row i;
 * absent ones are skipped. */
static int panel_next(const ui_menu *m, int from, int d)
{
    int np = m->nrows + 1;
    for (int k = 1; k <= np; k++) {
        int p = ((from + d * k) % np + np) % np;
        if ((p == 0 && m->n > 0) || (p > 0 && row_focus(&m->row[p - 1]))) return p;
    }
    return from;
}

static int panel_mouse(ui_menu *m, float x, float y, int *id, int *arg, int *index)
{
    if (x < m->x || x >= m->x + m->w || y < m->y || y >= m->y + m->h) {
        m->open = 0;
        return 1;
    }
    m->keys = 0;
    if (y >= m->y + 4 && y < m->y + 4 + m->vis * MENU_ROW) {
        int i = m->top + (int)((y - m->y - 4) / MENU_ROW);
        if (i >= m->n) return 1;
        m->focus = 0;
        m->hover = i;
        return chosen(m, id, arg, index, i);
    }
    for (int i = 0; i < m->nrows; i++) {
        const ui_menu_row *r = &m->row[i];
        if (!row_focus(r)) continue;
        if (r->kind == UI_ROW_SEG && y >= r->y && y < r->y + r->h) {
            for (int k = 0; k < r->n; k++)
                if (x >= r->cell_x[k] && x < r->cell_x[k] + r->cell_w[k]) {
                    m->focus = i + 1;
                    return chosen(m, id, arg, index, UI_MENU_SEG + r->ord * UI_MENU_CELLS + k);
                }
        } else if (r->kind == UI_ROW_TOGGLE && x >= r->x && x < r->x + r->w && y >= r->y && y < r->y + r->h) {
            m->focus = i + 1;
            return chosen(m, id, arg, index, UI_MENU_TOGGLE + r->ord * 2 + !r->on);
        }
    }
    return 1;
}

static int panel_key(ui_menu *m, const SDL_KeyboardEvent *k, int *id, int *arg, int *index)
{
    m->keys = 1;
    if (m->focus > m->nrows || (m->focus > 0 && !row_focus(&m->row[m->focus - 1]))) m->focus = 0;
    int f = m->focus;
    const ui_menu_row *r = f > 0 ? &m->row[f - 1] : NULL;
    switch (k->key) {
    case SDLK_ESCAPE: m->open = 0; return 1;
    case SDLK_TAB: m->focus = panel_next(m, f, (k->mod & SDL_KMOD_SHIFT) ? -1 : 1); return 1;
    case SDLK_UP:
    case SDLK_DOWN: {
        int d = k->key == SDLK_DOWN ? 1 : -1;
        if (f == 0 && m->hover + d >= 0 && m->hover + d < m->n && m->hover >= 0) {
            m->hover += d;
            menu_show(m, m->hover);
            return 1;
        }
        int p = panel_next(m, f, d);
        if (p == 0) m->hover = d > 0 ? 0 : m->n - 1;
        if (p == 0 && f == 0 && m->hover < 0) m->hover = 0;
        m->focus = p;
        if (p == 0) menu_show(m, m->hover);
        return 1;
    }
    case SDLK_LEFT:
    case SDLK_RIGHT: {
        if (!r || r->kind != UI_ROW_SEG) return 1;
        int i = r->sel + (k->key == SDLK_RIGHT ? 1 : -1);
        if (i < 0 || i >= r->n) return 1;
        return chosen(m, id, arg, index, UI_MENU_SEG + r->ord * UI_MENU_CELLS + i);
    }
    case SDLK_RETURN:
    case SDLK_KP_ENTER:
    case SDLK_SPACE:
        if (f == 0 && m->hover >= 0 && m->hover < m->n) return chosen(m, id, arg, index, m->hover);
        if (r && r->kind == UI_ROW_TOGGLE) return chosen(m, id, arg, index, UI_MENU_TOGGLE + r->ord * 2 + !r->on);
        return 1;
    default: return 1;
    }
}

int ui_menu_event(ui *u, const SDL_Event *e, int *id, int *arg, int *index)
{
    ui_menu *m = &u->menu;
    if (!m->open) return 0;
    if (m->panel) {
        if (m->w <= 0) menu_layout(u);         /* filled anew since it was drawn */
        switch (e->type) {
        case SDL_EVENT_MOUSE_BUTTON_DOWN: return panel_mouse(m, e->button.x, e->button.y, id, arg, index);
        case SDL_EVENT_MOUSE_BUTTON_UP:
        case SDL_EVENT_MOUSE_WHEEL:
        case SDL_EVENT_TEXT_INPUT: return 1;
        case SDL_EVENT_KEY_DOWN: return panel_key(m, &e->key, id, arg, index);
        default: return 0;
        }
    }
    switch (e->type) {
    case SDL_EVENT_MOUSE_BUTTON_DOWN: {
        float x = e->button.x, y = e->button.y;
        if (x >= m->x && x < m->x + m->w && y >= m->y + 4 && y < m->y + 4 + m->vis * MENU_ROW) {
            int i = m->top + (int)((y - m->y - 4) / MENU_ROW);
            if (i >= m->n || m->item[i].dim) return 1;
            *id = m->id;
            *arg = m->arg;
            *index = i;
            m->open = 0;
            return 2;
        }
        int on_button = x >= m->ax && x < m->ax + m->aw && y >= m->ay && y < m->ay + m->ah;
        m->open = 0;
        (void)on_button;
        return 1;
    }
    case SDL_EVENT_MOUSE_BUTTON_UP:
        return 1;
    case SDL_EVENT_MOUSE_WHEEL: {
        float dx, dy;
        ui_wheel_d(&e->wheel, 0, &dx, &dy);
        m->top -= ui_wheel_take(&m->wheel, dy * 3);         /* 3 rows a notch */
        if (m->top > m->n - m->vis) m->top = m->n - m->vis;
        if (m->top < 0) m->top = 0;
        return 1;
    }
    case SDL_EVENT_KEY_DOWN:
        switch (e->key.key) {
        case SDLK_ESCAPE: m->open = 0; return 1;
        case SDLK_UP: if (m->hover > 0) m->hover--; else m->hover = m->n - 1; menu_show(m, m->hover); return 1;
        case SDLK_DOWN: m->hover = m->hover + 1 < m->n ? m->hover + 1 : 0; menu_show(m, m->hover); return 1;
        case SDLK_RETURN:
        case SDLK_KP_ENTER:
        case SDLK_SPACE:
            if (m->hover >= 0 && m->hover < m->n && !m->item[m->hover].dim) {
                *id = m->id;
                *arg = m->arg;
                *index = m->hover;
                m->open = 0;
                return 2;
            }
            return 1;
        default: return 1;
        }
    case SDL_EVENT_TEXT_INPUT:
        return 1;
    default:
        return 0;
    }
}

/* ---- the wheel ---- */

void ui_wheel_d(const SDL_MouseWheelEvent *w, int hand, float *dx, float *dy)
{
    float k = hand && w->direction == SDL_MOUSEWHEEL_FLIPPED ? -1.0f : 1.0f;
    *dx = w->x * k;
    *dy = w->y * k;
}

int ui_wheel_take(float *acc, float d)
{
    if ((d > 0 && *acc < 0) || (d < 0 && *acc > 0)) *acc = 0;
    *acc += d;
    /* a hair over, so ten turns of 0.1 make a whole one */
    int n = (int)(*acc > 0 ? floorf(*acc + 1e-4f) : -floorf(-*acc + 1e-4f));
    *acc -= (float)n;
    if (fabsf(*acc) < 1e-4f) *acc = 0;
    return n;
}

/* ---- knobs ---- */

int ui_knob_event(ui *u, const SDL_Event *e, int *id, int *arg, float *v)
{
    switch (e->type) {
    case SDL_EVENT_MOUSE_BUTTON_DOWN: {
        if (e->button.button != SDL_BUTTON_LEFT) return 0;
        const ui_hitbox *b = ui_hit_at(u, e->button.x, e->button.y);
        if (!b || b->kind != UI_HIT_KNOB) return 0;
        *id = b->id;
        *arg = b->arg;
        if (e->button.clicks >= 2) {
            u->drag = 0;
            return 3;
        }
        u->drag = 1;
        u->drag_id = b->id;
        u->drag_arg = b->arg;
        u->drag_x = e->button.x;
        u->drag_y = e->button.y;
        u->drag_v0 = b->value;
        u->drag_step = b->step;
        return 1;
    }
    case SDL_EVENT_MOUSE_MOTION: {
        if (!u->drag) return 0;
        float d = (e->motion.x - u->drag_x) - (e->motion.y - u->drag_y);
        float nv = u->drag_v0 + d / 160.0f;
        if (nv < 0) nv = 0;
        if (nv > 1) nv = 1;
        *id = u->drag_id;
        *arg = u->drag_arg;
        *v = nv;
        return 2;
    }
    case SDL_EVENT_MOUSE_BUTTON_UP:
        if (!u->drag) return 0;
        u->drag = 0;
        return 1;
    case SDL_EVENT_MOUSE_WHEEL: {
        const ui_hitbox *b = ui_hit_at(u, e->wheel.mouse_x, e->wheel.mouse_y);
        if (!b || b->kind != UI_HIT_KNOB) return 0;
        float dx, dy;
        ui_wheel_d(&e->wheel, 1, &dx, &dy);
        if (dy == 0) dy = dx;
        /* a step a notch; a touchpad's small turns add up to steps (the knobs' values go in steps) */
        if (b->id != u->wheel_id || b->arg != u->wheel_arg) {
            u->wheel_id = b->id;
            u->wheel_arg = b->arg;
            u->wheel_acc = 0;
            u->wheel_hits = -1;
        }
        int n = ui_wheel_take(&u->wheel_acc, dy);
        *id = b->id;
        *arg = b->arg;
        if (!n) return 1;
        /* turned again before it was drawn anew: on from the value it was given, not the drawn one */
        float base = u->wheel_hits == u->hits_gen ? u->wheel_v : b->value;
        float nv = base + (float)n * b->step;
        if (nv < 0) nv = 0;
        if (nv > 1) nv = 1;
        u->wheel_v = nv;
        u->wheel_hits = u->hits_gen;
        *v = nv;
        return 2;
    }
    default:
        return 0;
    }
}

/* ---- the floating layer ---- */

static void tip_draw(ui *u)
{
    if (u->menu.open || u->drag || !u->mouse_in) {
        u->tip_id = 0;
        return;
    }
    const ui_hitbox *b = ui_hit_at(u, u->mx, u->my);
    if (!b || !b->tip || !*b->tip) {
        u->tip_id = 0;
        return;
    }
    if (b->id != u->tip_id || b->arg != u->tip_arg) {
        u->tip_id = b->id;
        u->tip_arg = b->arg;
        u->tip_since = u->now;
    }
    if (!u->tip_show && u->now - u->tip_since < TIP_DELAY) return;
    ui_font f = ui_body(u);
    float w = ui_str_w(u, f, b->tip) + 16, h = 24;
    float x = u->mx + 2 - w / 2, y = b->y + b->h + 6;
    if (y + h > u->h - 4) y = b->y - 6 - h;
    if (x + w > u->w - 4) x = u->w - 4 - w;
    if (x < 4) x = 4;
    ui_shade sh = { 4, 12, 0.35f, 0x000000 };
    ui_shadow(u, x, y, w, h, u->t->r_field, &sh);
    ui_box(u, x, y, w, h, u->t->r_field, u->t->menu_bg, UK(u, K_BLACK));
    ui_str(u, f, x + 8, y + h / 2, b->tip, UK(u, K_TEXT));
}

uint64_t ui_tip_due(const ui *u)
{
    if (!u->tip_id || u->tip_show) return 0;
    uint64_t due = u->tip_since + TIP_DELAY;
    return due > u->now ? due : 0;
}

void ui_end(ui *u)
{
    menu_draw(u);
    tip_draw(u);
}
