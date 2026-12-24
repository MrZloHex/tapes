#include "cassette.h"

#include <math.h>

#include "gfx.h"

#define PI_D 3.14159265358979323846
#define PI_F 3.14159265358979f

double cass_side_seconds(int side_minutes, double speed_cms)
{
    double minutes = side_minutes > 0 ? side_minutes : 30;
    if (speed_cms <= 0) speed_cms = 2.4;
    return minutes * 60 * (2.4 / speed_cms);
}

void cass_pose_at(double t, double total, double speed_cms, int side_minutes, cass_pose *p)
{
    /* in the drawing's units, 0.1 mm */
    const double a = CASS_HUB_MM * CASS_HUB_MM * 100, kf = CASS_FULL_MM * CASS_FULL_MM * 100 - a;
    /* pack area is proportional to the tape length: an MC-90 side fills the window, shorter ones less */
    double q = (side_minutes > 0 ? side_minutes : 30) / (double)CASS_FULL_SIDE_MIN;
    if (q > 1) q = 1;
    double k = kf * q;
    if (total <= 0) total = 1;
    if (t < 0) t = 0;
    if (t > total) t = total;
    double f = t / total, v = speed_cms * 100;   /* 0.1 mm per second */
    double rl = sqrt(a + k * f), rr = sqrt(a + k * (1 - f));
    /* integral of v / sqrt(a + k s / T) ds = v 2T/k (sqrt(a + k t/T) - sqrt(a)) */
    double c = v * 2 * total / k;
    double al = c * (rl - sqrt(a)), ar = c * (sqrt(a + k) - rr);
    double deg = 180 / PI_D;
    p->r_left = rl / 10;
    p->r_right = rr / 10;
    p->a_left = fmod(20 + al * deg, 360);
    p->a_right = fmod(75 + ar * deg, 360);
    p->a_pinch = fmod(v / 15 * t * deg, 360);
    p->flow = fmod(v * t, 40);
}

/* ---- drawing in the SVG's coordinates ---- */

typedef struct {
    ui *u;
    float ox, oy, sc;         /* device = o + svg * sc */
    const uint32_t *c;
} cv;

static float X(const cv *v, float x) { return v->ox + x * v->sc; }
static float Y(const cv *v, float y) { return v->oy + y * v->sc; }

static void circ(const cv *v, float cx, float cy, float r, uint32_t rgb, float a)
{
    gpaint p = gp_solid(rgb, a);
    g_fill_circle(v->u->r, X(v, cx), Y(v, cy), r * v->sc, &p);
}

static void circ_stroke(const cv *v, float cx, float cy, float r, float w, uint32_t rgb, float a)
{
    gpt pts[400];
    int n = g_arc_path(X(v, cx), Y(v, cy), r * v->sc, 0, 2 * PI_F, pts, 400);
    gpaint p = gp_solid(rgb, a);
    g_stroke(v->u->r, pts, n - 1, 1, w * v->sc, &p, 0);
}

/* radial gradient like SVG's objectBoundingBox one: centre (gx, gy) and radius gr in box fractions */
static void circ_radial(const cv *v, float cx, float cy, float r, float gx, float gy, float gr, uint32_t c0, uint32_t c1)
{
    float bx = cx - r, by = cy - r, s = 2 * r;
    const float off[2] = { 0, 1 };
    const uint32_t c[2] = { c0, c1 };
    gpaint p = gp_radial(X(v, bx + gx * s), Y(v, by + gy * s), gr * s * v->sc, 2, off, c, 1);
    g_fill_circle(v->u->r, X(v, cx), Y(v, cy), r * v->sc, &p);
}

static void rrect_fill(const cv *v, float x, float y, float w, float h, float r, const gpaint *p)
{
    gpt pts[4 * (GFX_ARC_MAX + 1)];
    int n = g_rrect_path(X(v, x), Y(v, y), w * v->sc, h * v->sc, r * v->sc, pts);
    g_fill_path(v->u->r, pts, n, p, 1);
}

static void rrect_solid(const cv *v, float x, float y, float w, float h, float r, uint32_t rgb, float a)
{
    gpaint p = gp_solid(rgb, a);
    rrect_fill(v, x, y, w, h, r, &p);
}

static void rrect_stroke(const cv *v, float x, float y, float w, float h, float r, float sw, uint32_t rgb, float a)
{
    gpt pts[4 * (GFX_ARC_MAX + 1)];
    int n = g_rrect_path(X(v, x), Y(v, y), w * v->sc, h * v->sc, r * v->sc, pts);
    gpaint p = gp_solid(rgb, a);
    g_stroke(v->u->r, pts, n, 1, sw * v->sc, &p, 0);
}

static void line(const cv *v, float x0, float y0, float x1, float y1, float w, uint32_t rgb, float a)
{
    gpaint p = gp_solid(rgb, a);
    g_line(v->u->r, X(v, x0), Y(v, y0), X(v, x1), Y(v, y1), w * v->sc, &p, 0);
}

static gpt rot(float x, float y, float cx, float cy, float deg)
{
    float a = deg * PI_F / 180, c = cosf(a), s = sinf(a);
    return (gpt){ cx + (x - cx) * c - (y - cy) * s, cy + (x - cx) * s + (y - cy) * c };
}

static void rect_rot(const cv *v, float x, float y, float w, float h, float cx, float cy, float deg, uint32_t rgb)
{
    gpt q[4] = { rot(x, y, cx, cy, deg), rot(x + w, y, cx, cy, deg), rot(x + w, y + h, cx, cy, deg),
                 rot(x, y + h, cx, cy, deg) };
    for (int i = 0; i < 4; i++) q[i] = (gpt){ X(v, q[i].x), Y(v, q[i].y) };
    gpaint p = gp_solid(rgb, 1);
    g_fill_path(v->u->r, q, 4, &p, 1);
}

static void screw(const cv *v, float cx, float cy)
{
    circ_radial(v, cx, cy, 5.5f, 0.35f, 0.3f, 0.9f, v->c[C_METAL_HI], v->c[C_METAL_LO]);
    line(v, cx - 3.5f, cy, cx + 3.5f, cy, 1, v->c[C_SCREW_LINE], 1);
    line(v, cx, cy - 3.5f, cx, cy + 3.5f, 1, v->c[C_SCREW_LINE], 1);
}

static void pack(const cv *v, float cx, float r, float ang)
{
    const uint32_t *c = v->c;
    /* the fine wound layers blend at this size: the mid colour and a few rings */
    circ(v, cx, 150, r, ui_mix(c[C_PACK_A], c[C_PACK_B], 0.5f), 1);
    for (float rr = 56; rr < r - 3; rr += 9) circ_stroke(v, cx, 150, rr, 0.8f, c[C_PACK_A], 0.55f);
    circ_stroke(v, cx, 150, r, 0.8f, c[C_PACK_EDGE], 1);
    /* sheen across the pack */
    {
        float bx = cx - r, by = 150 - r, s = 2 * r;
        gpaint p = { 0 };
        p.kind = GP_LINEAR;
        p.x0 = X(v, bx);
        p.y0 = Y(v, by);
        p.x1 = X(v, bx + s);
        p.y1 = Y(v, by + s);
        p.n = 3;
        p.off[0] = 0.3f;
        p.off[1] = 0.5f;
        p.off[2] = 0.7f;
        p.c[0] = g_col(0xFFFFFF, 0);
        p.c[1] = g_col(c[C_PACK_SHEEN], 0.2f);
        p.c[2] = g_col(0xFFFFFF, 0);
        g_fill_circle(v->u->r, X(v, cx), Y(v, 150), r * v->sc, &p);
    }
    /* two marks in the pack that turn with it */
    for (int i = 0; i < 2; i++) {
        float d = ang + i * 140;
        gpt a = rot(cx + 52, 150, cx, 150, d), b = rot(cx + r - 2, 150, cx, 150, d);
        line(v, a.x, a.y, b.x, b.y, 0.7f, c[C_PACK_SHEEN], 0.22f);
    }
}

static void hub(const cv *v, float cx, float ang)
{
    const uint32_t *c = v->c;
    circ(v, cx, 150, 50.5f, c[C_HUB_EDGE], 1);
    circ_radial(v, cx, 150, 49.5f, 0.4f, 0.35f, 0.8f, c[C_HUB_HI], c[C_HUB_LO]);
    circ_stroke(v, cx, 150, 43, 0.8f, c[C_HUB_RING], 1);
    rect_rot(v, cx - 6, 101, 12, 6, cx, 150, ang, c[C_HUB_TAB]);
    const float hx[3] = { 0, 28.6f, -28.6f }, hy[3] = { 117, 166.5f, 166.5f };
    for (int i = 0; i < 3; i++) {
        gpt p = rot(cx + hx[i], hy[i], cx, 150, ang);
        circ(v, p.x, p.y, 5, c[C_DARK], 1);
    }
    circ(v, cx, 150, 20.5f, c[C_HUB_EDGE], 1);
    circ(v, cx, 150, 19.5f, c[C_WINDOW], 1);
    for (int i = 0; i < 6; i++) rect_rot(v, cx - 2.5f, 130, 5, 7, cx, 150, ang + i * 60, c[C_HUB_TEETH]);
}

/* Tangent from a pack (cx, cy, r) to a guide roller of radius 7 at (gx, gy). */
static void tangent(float cx, float cy, float r, float gx, float gy, float sign, gpt *on_pack, gpt *on_guide, float *ang)
{
    float dx = gx - cx, dy = gy - cy;
    float q = (r - 7) / hypotf(dx, dy);
    if (q > 1) q = 1;
    if (q < -1) q = -1;
    float a = atan2f(dy, dx) + sign * acosf(q);
    *on_pack = (gpt){ cx + r * cosf(a), cy + r * sinf(a) };
    *on_guide = (gpt){ gx + 7 * cosf(a), gy + 7 * sinf(a) };
    *ang = a;
}

static int arc_cw(float cx, float cy, float r, float a0, float a1, gpt *out, int max)
{
    while (a1 < a0) a1 += 2 * PI_F;
    int n = 10;
    if (n > max) n = max;
    for (int i = 0; i < n; i++) {
        float a = a0 + (a1 - a0) * i / (n - 1);
        out[i] = (gpt){ cx + r * cosf(a), cy + r * sinf(a) };
    }
    return n;
}

void ui_cassette(ui *u, float x, float y, float w, float h, const cass_pose *pose_in, int rec)
{
    const ui_theme *t = u->t;
    /* reduce motion: the packs still grow and shrink, the reels and the tape do not turn */
    cass_pose still = *pose_in;
    if (u->calm) still.a_left = still.a_right = still.a_pinch = still.flow = 0;
    const cass_pose *pose = &still;
    float s = u->s, sc = w / 516.0f;
    if (h / 362.0f < sc) sc = h / 362.0f;
    float dw = 516 * sc, dh = 362 * sc;
    cv v = { u, (x + (w - dw) / 2 + 8 * sc) * s, (y + (h - dh) / 2 + 8 * sc) * s, sc * s, t->cass };
    const uint32_t *c = t->cass;
    float rl = (float)pose->r_left * 10, rr = (float)pose->r_right * 10;

    /* shadow and shell */
    if (t->cass_shadow > 0) g_shadow(u->r, X(&v, 8), Y(&v, 20), 484 * v.sc, 326 * v.sc, 16 * v.sc, 22 * v.sc, 0x000000,
                                     t->cass_shadow);
    {
        gpaint p = gp_vert(Y(&v, 0), c[C_SHELL_TOP], 1, Y(&v, 330), c[C_SHELL_BOT], 1);
        rrect_solid(&v, -0.6f, -0.6f, 501.2f, 331.2f, 14.6f, c[C_SHELL_EDGE], 1);
        rrect_fill(&v, 0.6f, 0.6f, 498.8f, 328.8f, 13.4f, &p);
    }
    line(&v, 14, 1.5f, 486, 1.5f, 1, 0xFFFFFF, 0.22f);
    rrect_stroke(&v, 6, 6, 488, 318, 10, 1, c[C_BLACK], 0.35f);
    for (int i = 0; i < 2; i++) {
        float nx = i ? 438 : 40;
        rrect_solid(&v, nx, 0, 22, 7, 0, c[C_DARK], 1);
        line(&v, nx, 0, nx, 7, 1.2f, c[C_SHELL_EDGE], 1);
        line(&v, nx, 7, nx + 22, 7, 1.2f, c[C_SHELL_EDGE], 1);
        line(&v, nx + 22, 7, nx + 22, 0, 1.2f, c[C_SHELL_EDGE], 1);
    }
    /* the packs seen through the shell */
    circ(&v, 155, 150, rl, c[C_PACK_SHADOW], 0.5f);
    circ(&v, 345, 150, rr, c[C_PACK_SHADOW], 0.5f);
    circ_stroke(&v, 155, 150, rl, 1, c[C_BLACK], 0.25f);
    circ_stroke(&v, 345, 150, rr, 1, c[C_BLACK], 0.25f);

    /* head block */
    {
        gpt q[4] = { { X(&v, 88), Y(&v, 330) }, { X(&v, 108), Y(&v, 258) }, { X(&v, 392), Y(&v, 258) }, { X(&v, 412), Y(&v, 330) } };
        gpaint p = gp_solid(c[C_HEADBLOCK], 1);
        g_fill_path(u->r, q, 4, &p, 1);
        gpaint pe = gp_solid(c[C_HEADBLOCK_EDGE], 1);
        g_stroke(u->r, q, 4, 1, v.sc, &pe, 0);
    }
    line(&v, 109, 259.5f, 391, 259.5f, 1, 0xFFFFFF, 0.1f);
    rrect_solid(&v, 222, 290, 56, 40, 0, c[C_HOLE], 1);
    rrect_stroke(&v, 222, 290, 56, 40, 0, 0.8f, c[C_HEADBLOCK_EDGE], 1);
    line(&v, 250, 276, 250, 284, 0.9f, c[C_GUIDE_MARK], 1);
    line(&v, 244, 284, 256, 284, 0.9f, c[C_GUIDE_MARK], 1);
    rrect_solid(&v, 238, 290, 24, 7, 1, c[C_PAD], 1);
    for (int i = 0; i < 2; i++) {
        float hx = i ? 350 : 150;
        circ(&v, hx, 297, 6.9f, c[C_HEADBLOCK_EDGE], 1);
        circ(&v, hx, 297, 6.1f, c[C_HOLE], 1);
    }
    screw(&v, 22, 22);
    screw(&v, 478, 22);
    screw(&v, 22, 258);
    screw(&v, 478, 258);
    screw(&v, 250, 240);

    /* window and what turns inside it */
    rrect_solid(&v, 100, 98, 300, 104, 10, c[C_WINDOW], 1);
    ui_clip(u, (X(&v, 100)) / s, (Y(&v, 98)) / s, 300 * v.sc / s, 104 * v.sc / s);
    pack(&v, 155, rl, (float)pose->a_left);
    pack(&v, 345, rr, (float)pose->a_right);
    ui_unclip(u);
    /* the window's round corners over the packs */
    {
        const float cxs[4] = { 110, 390, 390, 110 }, cys[4] = { 108, 108, 192, 192 };
        const float kx[4] = { 100, 400, 400, 100 }, ky[4] = { 98, 98, 202, 202 };
        for (int i = 0; i < 4; i++) {
            gpt f[12];
            f[0] = (gpt){ X(&v, kx[i]), Y(&v, ky[i]) };
            float a0 = PI_F + i * PI_F / 2;
            for (int j = 0; j <= 10; j++) {
                float a = a0 + (PI_F / 2) * j / 10;
                f[1 + j] = (gpt){ X(&v, cxs[i] + 10 * cosf(a)), Y(&v, cys[i] + 10 * sinf(a)) };
            }
            gpaint p = gp_vert(Y(&v, 0), c[C_SHELL_TOP], 1, Y(&v, 330), c[C_SHELL_BOT], 1);
            g_fill_fan(u->r, f, 12, &p);
        }
    }

    /* the tape: from the supply pack (right) round the guides to the take-up pack (left) */
    {
        gpt rt, rg, lt, lg, path[40];
        float ar, al;
        tangent(345, 150, rr, 452, 296, -1, &rt, &rg, &ar);
        tangent(155, 150, rl, 48, 296, 1, &lt, &lg, &al);
        int n = 0;
        path[n++] = rt;
        n += arc_cw(452, 296, 7, ar, PI_F / 2, path + n, 12);
        n += arc_cw(48, 296, 7, PI_F / 2, al, path + n, 12);
        path[n++] = lt;
        for (int i = 0; i < n; i++) path[i] = (gpt){ X(&v, path[i].x), Y(&v, path[i].y) };
        gpaint tp = gp_solid(c[C_TAPE], 1);
        g_stroke(u->r, path, n, 0, 1.7f * v.sc, &tp, 0);
        if (rec) {
            gpaint fp = gp_solid(c[C_FLOW], 0.7f);
            g_dash(u->r, path, n, 0, 1.7f * v.sc, &fp, 3 * v.sc, 37 * v.sc, (float)pose->flow * v.sc, 0);
        }
    }
    for (int i = 0; i < 2; i++) {
        float gx = i ? 452 : 48;
        circ(&v, gx, 296, 7.4f, c[C_SCREW_LINE], 1);
        circ_radial(&v, gx, 296, 6.6f, 0.35f, 0.3f, 0.9f, c[C_METAL_HI], c[C_METAL_LO]);
    }
    hub(&v, 155, (float)pose->a_left);
    hub(&v, 345, (float)pose->a_right);

    /* glass over the window */
    {
        gpaint p = { 0 };
        p.kind = GP_LINEAR;
        p.x0 = X(&v, 100);
        p.y0 = Y(&v, 98);
        p.x1 = X(&v, 400);
        p.y1 = Y(&v, 202);
        p.n = 4;
        p.off[0] = 0;
        p.off[1] = 0.35f;
        p.off[2] = 0.6f;
        p.off[3] = 1;
        p.c[0] = g_col(c[C_WHITE], 0.16f);
        p.c[1] = g_col(c[C_WHITE], 0.02f);
        p.c[2] = g_col(c[C_WHITE], 0);
        p.c[3] = g_col(c[C_WHITE], 0.07f);
        rrect_fill(&v, 100, 98, 300, 104, 10, &p);
        rrect_stroke(&v, 100, 98, 300, 104, 10, 1, c[C_WINDOW_EDGE], 1);
    }
    const float tx[5] = { 220, 235, 250, 265, 280 }, ty[5] = { 195, 198, 195, 198, 195 };
    for (int i = 0; i < 5; i++) line(&v, tx[i], ty[i], tx[i], 202, 0.9f, c[C_WHITE], 0.45f);

    /* label */
    if (t->cass_outline_label) {
        rrect_solid(&v, 70, 24, 360, 52, 2.5f, 0x0A1524, 1);
        rrect_stroke(&v, 70, 24, 360, 52, 2.5f, 1, 0x45E07A, 1);
    } else {
        rrect_solid(&v, 70, 24, 360, 52, 2.5f, c[C_LABEL], 1);
    }
    rrect_solid(&v, 70, 24, 360, 7, 0, c[C_LABEL_STRIP], 1);
    line(&v, 84, 68, 300, 68, 0.7f, c[C_LABEL_LINE], 1);

    /* head, pinch roller, direction arrow */
    {
        uint32_t edge = rec ? UK(u, K_RED) : UK(u, K_DIM);
        rrect_solid(&v, 233.4f, 303.4f, 33.2f, 47.2f, 3.6f, edge, 1);
        gpaint p = { 0 };
        p.kind = GP_LINEAR;
        p.x0 = X(&v, 234);
        p.x1 = X(&v, 266);
        p.y0 = p.y1 = Y(&v, 304);
        p.n = 3;
        p.off[0] = 0;
        p.off[1] = 0.5f;
        p.off[2] = 1;
        p.c[0] = g_col(c[C_HEAD_L], 1);
        p.c[1] = g_col(c[C_HEAD_HI], 1);
        p.c[2] = g_col(c[C_HEAD_R], 1);
        rrect_fill(&v, 234.6f, 304.6f, 30.8f, 44.8f, 2.4f, &p);
        line(&v, 250, 304, 250, 314, 1, c[C_SCREW_LINE], 1);
    }
    circ_radial(&v, 150, 297, 4.4f, 0.35f, 0.3f, 0.9f, c[C_METAL_HI], c[C_METAL_LO]);
    {
        float a = -(float)pose->a_pinch;
        circ(&v, 150, 320, 15.5f, c[C_HEADBLOCK_EDGE], 1);
        circ(&v, 150, 320, 14.5f, c[C_PINCH], 1);
        gpt p0 = rot(150, 308, 150, 320, a), p1 = rot(150, 332, 150, 320, a);
        gpt p2 = rot(138, 320, 150, 320, a), p3 = rot(162, 320, 150, 320, a);
        line(&v, p0.x, p0.y, p1.x, p1.y, 0.9f, c[C_PINCH_LINE], 1);
        line(&v, p2.x, p2.y, p3.x, p3.y, 0.9f, c[C_PINCH_LINE], 1);
        circ_radial(&v, 150, 320, 3.2f, 0.35f, 0.3f, 0.9f, c[C_METAL_HI], c[C_METAL_LO]);
    }
    line(&v, 322, 317, 368, 317, 1, c[C_GUIDE_MARK], 1);
    line(&v, 322, 317, 329, 313, 1, c[C_GUIDE_MARK], 1);
    line(&v, 322, 317, 329, 321, 1, c[C_GUIDE_MARK], 1);
}

void ui_cassette_label(ui *u, float x, float y, float w, float h, const char *text)
{
    float sc = w / 516.0f;
    if (h / 362.0f < sc) sc = h / 362.0f;
    float ox = x + (w - 516 * sc) / 2 + 8 * sc, oy = y + (h - 362 * sc) / 2 + 8 * sc;
    float px = 26 * sc;                         /* between the strip and the writing line */
    if (px < 9) return;
    if (px > 15) px = 15;
    uint32_t ink = u->t->cass_outline_label ? 0x45E07A : ui_mix(u->t->cass[C_LABEL], 0x000000, 0.78f);
    ui_str_fit(u, ui_f(T_SEMI, px), ox + 84 * sc, oy + 52 * sc, 300 * sc, text, ink);
}
