#include "gfx.h"

#include <math.h>
#include <stdlib.h>

#define PI_F 3.14159265358979f

/* One geometry batch at a time (the UI draws from one thread). */
static SDL_Vertex *V;
static int nV, capV;
static int *IX;
static int nI, capI;
static gpt *TMP;
static int capT;

static int reserve(int more_v, int more_i)
{
    if (nV + more_v > capV) {
        int c = capV ? capV : 1024;
        while (c < nV + more_v) c *= 2;
        SDL_Vertex *v = realloc(V, (size_t)c * sizeof *v);
        if (!v) return 0;
        V = v;
        capV = c;
    }
    if (nI + more_i > capI) {
        int c = capI ? capI : 2048;
        while (c < nI + more_i) c *= 2;
        int *ix = realloc(IX, (size_t)c * sizeof *ix);
        if (!ix) return 0;
        IX = ix;
        capI = c;
    }
    return 1;
}

static gpt *tmp_pts(int n)
{
    if (n > capT) {
        int c = capT ? capT : 256;
        while (c < n) c *= 2;
        gpt *t = realloc(TMP, (size_t)c * sizeof *t);
        if (!t) return NULL;
        TMP = t;
        capT = c;
    }
    return TMP;
}

static int vert(float x, float y, SDL_FColor c)
{
    V[nV] = (SDL_Vertex){ { x, y }, c, { 0, 0 } };
    return nV++;
}

/* Triangles without area are left out: SDL's software renderer takes two
 * same-coloured triangles that share an edge for a rectangle, and a flat one
 * with a repeated point can make it drop its real neighbour. */
static void tri(int a, int b, int c)
{
    float ax = V[a].position.x, ay = V[a].position.y;
    float area = (V[b].position.x - ax) * (V[c].position.y - ay) - (V[b].position.y - ay) * (V[c].position.x - ax);
    if (fabsf(area) < 1e-4f) return;
    IX[nI++] = a;
    IX[nI++] = b;
    IX[nI++] = c;
}

static void quad(int a, int b, int c, int d)
{
    tri(a, b, c);
    tri(a, c, d);
}

static void flush(SDL_Renderer *r)
{
    if (nI) SDL_RenderGeometry(r, NULL, V, nV, IX, nI);
    nV = nI = 0;
}

SDL_FColor g_col(uint32_t rgb, float a)
{
    return (SDL_FColor){ ((rgb >> 16) & 255) / 255.0f, ((rgb >> 8) & 255) / 255.0f, (rgb & 255) / 255.0f, a };
}

gpaint gp_solid(uint32_t rgb, float a)
{
    gpaint p = { 0 };
    p.kind = GP_SOLID;
    p.n = 1;
    p.c[0] = g_col(rgb, a);
    return p;
}

gpaint gp_vert(float y0, uint32_t c0, float a0, float y1, uint32_t c1, float a1)
{
    gpaint p = { 0 };
    p.kind = GP_LINEAR;
    p.x0 = p.x1 = 0;
    p.y0 = y0;
    p.y1 = y1;
    p.n = 2;
    p.off[0] = 0;
    p.off[1] = 1;
    p.c[0] = g_col(c0, a0);
    p.c[1] = g_col(c1, a1);
    return p;
}

gpaint gp_radial(float cx, float cy, float r, int n, const float *off, const uint32_t *c, float a)
{
    gpaint p = { 0 };
    p.kind = GP_RADIAL;
    p.x0 = cx;
    p.y0 = cy;
    p.x1 = r;
    p.n = n < 1 ? 1 : n > 4 ? 4 : n;
    for (int i = 0; i < p.n; i++) {
        p.off[i] = off[i];
        p.c[i] = g_col(c[i], a);
    }
    return p;
}

static SDL_FColor lerp_col(SDL_FColor a, SDL_FColor b, float t)
{
    return (SDL_FColor){ a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t, a.a + (b.a - a.a) * t };
}

SDL_FColor gp_eval(const gpaint *p, float x, float y)
{
    if (p->kind == GP_SOLID || p->n < 2) return p->c[0];
    float t;
    if (p->kind == GP_LINEAR) {
        float dx = p->x1 - p->x0, dy = p->y1 - p->y0, l2 = dx * dx + dy * dy;
        t = l2 > 0 ? ((x - p->x0) * dx + (y - p->y0) * dy) / l2 : 0;
    } else {
        t = p->x1 > 0 ? hypotf(x - p->x0, y - p->y0) / p->x1 : 0;
    }
    if (t <= p->off[0]) return p->c[0];
    for (int i = 1; i < p->n; i++)
        if (t <= p->off[i]) {
            float span = p->off[i] - p->off[i - 1];
            return lerp_col(p->c[i - 1], p->c[i], span > 0 ? (t - p->off[i - 1]) / span : 1);
        }
    return p->c[p->n - 1];
}

static SDL_FColor with_alpha(SDL_FColor c, float a)
{
    c.a = a;
    return c;
}

static int corner_segs(float r)
{
    int s = (int)ceilf(r * 0.5f) + 1;
    return s < 1 ? 1 : s > GFX_ARC_MAX ? GFX_ARC_MAX : s;
}

static int rrect_path_n(float x, float y, float w, float h, float r, int seg, gpt *out)
{
    float m = (w < h ? w : h) / 2;
    if (r > m) r = m;
    if (r < 0) r = 0;
    const float cx[4] = { x + r, x + w - r, x + w - r, x + r };
    const float cy[4] = { y + r, y + r, y + h - r, y + h - r };
    int n = 0;
    for (int c = 0; c < 4; c++) {
        float a0 = PI_F + c * (PI_F / 2);
        for (int i = 0; i <= seg; i++) {
            float a = a0 + (PI_F / 2) * i / seg;
            out[n++] = (gpt){ cx[c] + r * cosf(a), cy[c] + r * sinf(a) };
        }
    }
    return n;
}

int g_rrect_path(float x, float y, float w, float h, float r, gpt *out)
{
    if (r <= 0.01f) {
        out[0] = (gpt){ x, y };
        out[1] = (gpt){ x + w, y };
        out[2] = (gpt){ x + w, y + h };
        out[3] = (gpt){ x, y + h };
        return 4;
    }
    return rrect_path_n(x, y, w, h, r, corner_segs(r), out);
}

int g_arc_path(float cx, float cy, float r, float a0, float a1, gpt *out, int max)
{
    int n = (int)ceilf(fabsf(a1 - a0) * r / 2.0f) + 1;
    if (n < 3) n = 3;
    if (n > max) n = max;
    for (int i = 0; i < n; i++) {
        float a = a0 + (a1 - a0) * i / (n - 1);
        out[i] = (gpt){ cx + r * cosf(a), cy + r * sinf(a) };
    }
    return n;
}

static float path_sign(const gpt *p, int n)
{
    float a = 0;
    for (int i = 0; i < n; i++) {
        const gpt *q = &p[(i + 1) % n];
        a += p[i].x * q->y - q->x * p[i].y;
    }
    return a >= 0 ? 1.0f : -1.0f;
}

/* Unit normal at point i (left of the direction of travel times sgn), with a miter
 * scale so offset edges stay parallel. Skips repeated points. */
static gpt normal_at(const gpt *p, int n, int i, int closed, float sgn)
{
    gpt a = p[i], e1 = { 0, 0 }, e2 = { 0, 0 };
    int h1 = 0, h2 = 0;
    for (int k = 1; k < n; k++) {
        int q = i - k;
        if (q < 0) {
            if (!closed) break;
            q += n;
        }
        float dx = a.x - p[q].x, dy = a.y - p[q].y;
        if (dx * dx + dy * dy > 1e-6f) {
            e1 = (gpt){ dx, dy };
            h1 = 1;
            break;
        }
    }
    for (int k = 1; k < n; k++) {
        int q = i + k;
        if (q >= n) {
            if (!closed) break;
            q -= n;
        }
        float dx = p[q].x - a.x, dy = p[q].y - a.y;
        if (dx * dx + dy * dy > 1e-6f) {
            e2 = (gpt){ dx, dy };
            h2 = 1;
            break;
        }
    }
    if (!h1 && !h2) return (gpt){ 0, 0 };
    if (!h1) e1 = e2;
    if (!h2) e2 = e1;
    float l1 = hypotf(e1.x, e1.y), l2 = hypotf(e2.x, e2.y);
    gpt n1 = { sgn * e1.y / l1, -sgn * e1.x / l1 }, n2 = { sgn * e2.y / l2, -sgn * e2.x / l2 };
    gpt m = { n1.x + n2.x, n1.y + n2.y };
    float lm = hypotf(m.x, m.y);
    if (lm < 1e-4f) return n1;
    m.x /= lm;
    m.y /= lm;
    float d = m.x * n1.x + m.y * n1.y;
    float s = 1.0f / (d > 0.35f ? d : 0.35f);
    return (gpt){ m.x * s, m.y * s };
}

void g_fill_path(SDL_Renderer *r, const gpt *p, int n, const gpaint *paint, float feather)
{
    if (n < 3 || !reserve(1 + 2 * n, 3 * n + 6 * n)) return;
    float cx = 0, cy = 0;
    for (int i = 0; i < n; i++) {
        cx += p[i].x;
        cy += p[i].y;
    }
    cx /= n;
    cy /= n;
    int c = vert(cx, cy, gp_eval(paint, cx, cy));
    if (feather <= 0) {
        int first = nV;
        for (int i = 0; i < n; i++) vert(p[i].x, p[i].y, gp_eval(paint, p[i].x, p[i].y));
        for (int i = 0; i < n; i++) tri(c, first + i, first + (i + 1) % n);
        flush(r);
        return;
    }
    float sgn = path_sign(p, n), h = feather / 2;
    int first = nV;
    for (int i = 0; i < n; i++) {
        gpt m = normal_at(p, n, i, 1, sgn);
        float ix = p[i].x - m.x * h, iy = p[i].y - m.y * h, ox = p[i].x + m.x * h, oy = p[i].y + m.y * h;
        vert(ix, iy, gp_eval(paint, ix, iy));
        vert(ox, oy, with_alpha(gp_eval(paint, ox, oy), 0));
    }
    for (int i = 0; i < n; i++) {
        int a = first + 2 * i, b = first + 2 * ((i + 1) % n);
        tri(c, a, b);
        quad(a, a + 1, b + 1, b);
    }
    flush(r);
}

void g_fill_fan(SDL_Renderer *r, const gpt *p, int n, const gpaint *paint)
{
    if (n < 3 || !reserve(n, 3 * n)) return;
    int first = nV;
    for (int i = 0; i < n; i++) vert(p[i].x, p[i].y, gp_eval(paint, p[i].x, p[i].y));
    for (int i = 1; i + 1 < n; i++) tri(first, first + i, first + i + 1);
    flush(r);
}

void g_fill_rrect(SDL_Renderer *r, float x, float y, float w, float h, float rad, const gpaint *paint)
{
    if (w <= 0 || h <= 0) return;
    if (rad <= 0.01f) {
        if (paint->kind == GP_SOLID) {
            SDL_FColor c = paint->c[0];
            SDL_SetRenderDrawColorFloat(r, c.r, c.g, c.b, c.a);
            SDL_RenderFillRect(r, &(SDL_FRect){ x, y, w, h });
            return;
        }
        gpt p[4];
        g_rrect_path(x, y, w, h, 0, p);
        g_fill_path(r, p, 4, paint, 0);
        return;
    }
    gpt p[4 * (GFX_ARC_MAX + 1)];
    int n = g_rrect_path(x, y, w, h, rad, p);
    g_fill_path(r, p, n, paint, 1);
}

void g_fill_circle(SDL_Renderer *r, float cx, float cy, float rad, const gpaint *paint)
{
    if (rad <= 0) return;
    int n = (int)ceilf(2 * PI_F * rad / 2.5f);
    if (n < 12) n = 12;
    if (n > 360) n = 360;
    if (paint->kind == GP_SOLID) {
        gpt *p = tmp_pts(n);
        if (!p) return;
        for (int i = 0; i < n; i++) {
            float a = 2 * PI_F * i / n;
            p[i] = (gpt){ cx + rad * cosf(a), cy + rad * sinf(a) };
        }
        g_fill_path(r, p, n, paint, 1);
        return;
    }
    /* gradients: concentric rings so every stop shows */
    enum { RINGS = 8 };
    if (!reserve(1 + n * (RINGS + 1), n * 3 * (2 * RINGS + 2))) return;
    int c = vert(cx, cy, gp_eval(paint, cx, cy));
    int first = nV;
    for (int k = 1; k <= RINGS; k++) {
        float rr = k == RINGS ? rad - 0.5f : (rad - 0.5f) * k / RINGS;
        if (rr < 0) rr = 0;
        for (int i = 0; i < n; i++) {
            float a = 2 * PI_F * i / n, x = cx + rr * cosf(a), y = cy + rr * sinf(a);
            vert(x, y, gp_eval(paint, x, y));
        }
    }
    for (int i = 0; i < n; i++) {
        float a = 2 * PI_F * i / n, x = cx + (rad + 0.5f) * cosf(a), y = cy + (rad + 0.5f) * sinf(a);
        vert(x, y, with_alpha(gp_eval(paint, x, y), 0));
    }
    for (int i = 0; i < n; i++) {
        int j = (i + 1) % n;
        tri(c, first + i, first + j);
        for (int k = 0; k < RINGS; k++) {
            int a = first + k * n;
            quad(a + i, a + n + i, a + n + j, a + j);
        }
    }
    flush(r);
}

void g_shadow(SDL_Renderer *r, float x, float y, float w, float h, float rad, float blur, uint32_t rgb, float a)
{
    /* full strength blur/2 inside the edge, nothing blur/2 outside: two round
     * rects with the same number of points, so the ring between them never folds */
    enum { SEG = 8, N = 4 * (SEG + 1) };
    gpt in[N], out[N];
    float hb = blur < 1 ? 0.5f : blur / 2, ix = hb < w / 2 ? hb : w / 2, iy = hb < h / 2 ? hb : h / 2;
    float ir = rad - hb;
    rrect_path_n(x + ix, y + iy, w - 2 * ix, h - 2 * iy, ir > 0 ? ir : 0, SEG, in);
    rrect_path_n(x - hb, y - hb, w + 2 * hb, h + 2 * hb, (rad > 0 ? rad : 0) + hb, SEG, out);
    if (!reserve(2 * N + 1, 9 * N)) return;
    SDL_FColor on = g_col(rgb, a), off = g_col(rgb, 0);
    int c = vert(x + w / 2, y + h / 2, on), first = nV;
    for (int i = 0; i < N; i++) {
        vert(in[i].x, in[i].y, on);
        vert(out[i].x, out[i].y, off);
    }
    for (int i = 0; i < N; i++) {
        int a0 = first + 2 * i, b0 = first + 2 * ((i + 1) % N);
        tri(c, a0, b0);
        quad(a0, a0 + 1, b0 + 1, b0);
    }
    flush(r);
}

void g_inset(SDL_Renderer *r, float x, float y, float w, float h, float rad, float dy, float blur,
             uint32_t rgb, float a)
{
    enum { SEG = 6, N = 4 * (SEG + 1) };
    gpt in[N], out[N];
    float rr = rad < 0.5f ? 0.5f : rad, big = blur * 2 + 4;
    rrect_path_n(x, y + dy, w, h, rr, SEG, in);
    rrect_path_n(x - big, y - big, w + 2 * big, h + 2 * big, rr + big, SEG, out);
    if (!reserve(3 * N, 12 * N)) return;
    float sgn = path_sign(in, N), hh = blur / 2;
    SDL_FColor on = g_col(rgb, a), off = g_col(rgb, 0);
    int first = nV;
    for (int i = 0; i < N; i++) {
        gpt m = normal_at(in, N, i, 1, sgn);
        vert(out[i].x, out[i].y, on);
        vert(in[i].x + m.x * hh, in[i].y + m.y * hh, on);
        vert(in[i].x - m.x * hh, in[i].y - m.y * hh, off);
    }
    for (int i = 0; i < N; i++) {
        int a0 = first + 3 * i, b0 = first + 3 * ((i + 1) % N);
        quad(a0, b0, b0 + 1, a0 + 1);
        quad(a0 + 1, b0 + 1, b0 + 2, a0 + 2);
    }
    flush(r);
}

void g_stroke(SDL_Renderer *r, const gpt *p, int n, int closed, float w, const gpaint *paint, int round)
{
    if (n < 2 || w <= 0) return;
    if (!reserve(4 * n, 18 * n)) return;
    float o_out, o_in, a_in;
    int thin = w < 1;
    if (thin) {
        o_out = 1;
        o_in = 0;
        a_in = w;
    } else {
        o_out = w / 2 + 0.5f;
        o_in = w / 2 - 0.5f;
        a_in = 1;
    }
    int first = nV;
    for (int i = 0; i < n; i++) {
        gpt m = normal_at(p, n, i, closed, 1);
        float x = p[i].x, y = p[i].y;
        SDL_FColor c = gp_eval(paint, x, y), ci = with_alpha(c, c.a * a_in), co = with_alpha(c, 0);
        vert(x + m.x * o_out, y + m.y * o_out, co);
        vert(x + m.x * o_in, y + m.y * o_in, ci);
        vert(x - m.x * o_in, y - m.y * o_in, ci);
        vert(x - m.x * o_out, y - m.y * o_out, co);
    }
    int segs = closed ? n : n - 1;
    for (int i = 0; i < segs; i++) {
        int a = first + 4 * i, b = first + 4 * ((i + 1) % n);
        quad(a, b, b + 1, a + 1);
        if (!thin) quad(a + 1, b + 1, b + 2, a + 2);
        quad(a + 2, b + 2, b + 3, a + 3);
    }
    flush(r);
    if (round && !closed && w >= 1.5f) {
        g_fill_circle(r, p[0].x, p[0].y, w / 2, paint);
        g_fill_circle(r, p[n - 1].x, p[n - 1].y, w / 2, paint);
    }
}

void g_dash(SDL_Renderer *r, const gpt *p, int n, int closed, float w, const gpaint *paint,
            float dash, float gap, float offset, int round)
{
    if (n < 2 || dash <= 0) return;
    float period = dash + gap;
    int segs = closed ? n : n - 1;
    gpt piece[64];
    int np = 0;
    /* position within the pattern at the start */
    float pos = fmodf(offset, period);
    if (pos < 0) pos += period;
    int on = pos < dash;
    float left = on ? dash - pos : period - pos;
    if (on) piece[np++] = p[0];
    for (int i = 0; i < segs; i++) {
        gpt a = p[i], b = p[(i + 1) % n];
        float len = hypotf(b.x - a.x, b.y - a.y), t = 0;
        while (len - t > left) {
            t += left;
            gpt q = { a.x + (b.x - a.x) * t / len, a.y + (b.y - a.y) * t / len };
            if (on) {
                piece[np++] = q;
                g_stroke(r, piece, np, 0, w, paint, round);
                np = 0;
                left = gap;
            } else {
                piece[np++] = q;
                left = dash;
            }
            on = !on;
        }
        left -= len - t;
        if (on) {
            if (np == 64) {
                g_stroke(r, piece, np, 0, w, paint, round);
                piece[0] = piece[63];
                np = 1;
            }
            piece[np++] = b;
        }
    }
    if (on && np >= 2) g_stroke(r, piece, np, 0, w, paint, round);
}

void g_line(SDL_Renderer *r, float x0, float y0, float x1, float y1, float w, const gpaint *paint, int round)
{
    gpt p[2] = { { x0, y0 }, { x1, y1 } };
    g_stroke(r, p, 2, 0, w, paint, round);
}
