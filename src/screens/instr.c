/* The shared instruments: see instr.h. */
#include "instr.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "common.h"

uint32_t in_lit(const ui *u) { return ui_mix(UK(u, K_ACCENT), 0xFFFFFF, 0.18f); }
uint32_t in_cyan(const ui *u) { return UK(u, K_CURSOR); }
ui_font in_ax(void) { return ui_f(T_MONO, 9.5f); }

const char *in_colour_name(uint32_t rgb)
{
    float r = (float)(rgb >> 16 & 255) / 255, g = (float)(rgb >> 8 & 255) / 255, b = (float)(rgb & 255) / 255;
    float mx = fmaxf(r, fmaxf(g, b)), mn = fminf(r, fminf(g, b)), d = mx - mn;
    if (mx <= 0 || d / mx < 0.25f) return mx > 0.75f ? "white" : mx > 0.3f ? "grey" : "dark grey";
    float h = mx == r ? 60 * fmodf((g - b) / d + 6, 6) : mx == g ? 60 * ((b - r) / d + 2) : 60 * ((r - g) / d + 4);
    return h < 12 || h >= 340 ? "red" : h < 40 ? "orange" : h < 70 ? "yellow" : h < 165 ? "green" : h < 195 ? "cyan"
         : h < 255 ? "blue" : h < 290 ? "violet" : "pink";
}
ui_font in_cap(void) { return ui_f(T_SANS, 11); }

void in_db(char *out, size_t cap, double v, int decimals)
{
    if (!(v > IN_NONE)) {
        snprintf(out, cap, DASH);
        return;
    }
    double r = decimals ? round(v * 10) / 10 : round(v);
    if (r == 0) r = 0;
    snprintf(out, cap, "%s%.*f", r < 0 ? MINUS : "", decimals, fabs(r));
}

void in_tile(ui *u, float x, float y, float w, float h, const char *label, const char *value, const char *unit,
             uint32_t rgb)
{
    ui_box(u, x, y, w, h, 2, UK(u, K_WELL), UK(u, K_EDGE));
    ui_clip(u, x + 1, y + 1, w - 2, h - 2);
    ui_str(u, (ui_font){ T_SEMI, 1, 10.5f, 0.06f }, x + 8, y + 11, label, UK(u, K_FAINT));
    float vw = ui_str(u, ui_f(T_MONO, 14), x + 8, y + h - 13, value, rgb ? rgb : UK(u, K_TEXT));
    if (unit && *unit && strcmp(value, DASH))
        ui_str(u, ui_f(T_SANS, 10.5f), x + 8 + vw + 2, y + h - 12.5f, unit, UK(u, K_DIM));
    ui_unclip(u);
}

void in_row(ui *u, float x, float cy, float w, const char *label, const char *value, uint32_t rgb)
{
    ui_font lf = ui_f(T_SANS, 11.5f), vf = ui_f(T_MONO, 12);
    float vw = ui_str_w(u, vf, value), lw = ui_str_w(u, lf, label);
    if (vw > w - lw - 10) vw = w - lw - 10;
    ui_str_fit(u, lf, x, cy, w - vw - 10, label, UK(u, K_DIM));
    if (vw > 0) ui_str_fit(u, vf, x + w - vw, cy, vw, value, rgb ? rgb : UK(u, K_TEXT));
}

/* ---- level history ---- */

static float lvl_y(double db, double lo, double hi, float y, float h)
{
    if (!(db > lo)) db = lo;
    if (db > hi) db = hi;
    return y + h * (float)(1 - (db - lo) / (hi - lo));
}

/* Levels (n columns, cw wide from ix) as a line over lo..hi dB; it goes on over up to join columns
 * without a level (a reading that came late) and breaks at a longer gap. A lone level is a dot. */
static void level_line(ui *u, const float *v, int n, float ix, float cw, double lo, double hi, float iy, float ih,
                       int join, uint32_t rgb)
{
    enum { CH = 1024 };
    float xs[CH], ys[CH];
    int m = 0, gap = 0;
    if (n > CH) n = CH;
    for (int i = 0; i <= n; i++) {
        if (i < n && v[i] > IN_NONE && !isnan(v[i])) {
            xs[m] = ix + cw * (i + 0.5f);
            ys[m] = lvl_y(v[i], lo, hi, iy, ih);
            m++;
            gap = 0;
            continue;
        }
        if (i < n && m > 0 && ++gap <= join) continue;
        if (m > 1) ui_polyline(u, xs, ys, m, 1.3f, rgb, 0.95f);
        else if (m == 1) ui_rect(u, xs[0] - 0.65f, ys[0] - 0.65f, 1.3f, 1.3f, rgb);
        m = 0;
        gap = 0;
    }
}

float in_history(ui *u, float x, float y, float w, float h, const in_hist *g)
{
    float px = x + (g->axis ? IN_AX_W : 0), pw = x + w - px, ph = h - (g->span_s > 0 ? IN_AX_H : 0);
    if (pw < 4 || ph < 4) return px;
    ui_box(u, px, y, pw, ph, 0, UK(u, K_ROOT), UK(u, K_EDGE));
    float ix = px + 1, iy = y + 1, iw = pw - 2, ih = ph - 2;
    double lo = g->lo, hi = g->hi;
    int step = ih / ((hi - lo) / 12) < 20 ? 24 : 12;         /* dB between grid lines and labels */
    ui_clip(u, ix, iy, iw, ih);
    for (int db = -step; db > lo; db -= step) ui_rect_a(u, ix, roundf(lvl_y(db, lo, hi, iy, ih)), iw, 1, 0xFFFFFF, 0.05f);
    for (int k = 1; k < 4; k++) ui_rect_a(u, roundf(ix + iw * k / 4), iy, 1, ih, 0xFFFFFF, 0.04f);
    enum { CH = 1024 };
    float top[CH], bot[CH];
    uint32_t col[CH];
    int n = g->n > CH ? CH : g->n;
    if (n > 0) {
        float cw = iw / n, base = iy + ih;
        uint32_t pc = g->pk_rgb ? g->pk_rgb : UK(u, K_ACCENT);
        uint32_t rc = g->rms_rgb ? g->rms_rgb : ui_mix(UK(u, K_ACCENT), UK(u, K_ROOT), 0.45f);
        const float *src = g->pk ? g->pk + (g->n - n) : NULL;
        if (g->pk && !g->pk_line) {
            for (int i = 0; i < n; i++) {
                top[i] = src[i] > IN_NONE ? lvl_y(src[i], lo, hi, iy, ih) : base;
                bot[i] = base;
                col[i] = pc;
            }
            ui_columns(u, ix, cw, n, top, bot, col, 0.7f);
        }
        if (g->rms) {
            const float *r = g->rms + (g->n - n);
            for (int i = 0; i < n; i++) {
                top[i] = r[i] > IN_NONE ? lvl_y(r[i], lo, hi, iy, ih) : base;
                bot[i] = base;
                col[i] = rc;
            }
            ui_columns(u, ix, cw, n, top, bot, col, 0.95f);
        }
        if (g->pk && !g->pk_line) {                   /* the outline of the peaks */
            float xs[CH], ys[CH];
            int m = 0;
            for (int i = 0; i < n; i++) {
                xs[m] = ix + cw * (i + 0.5f);
                ys[m] = src[i] > IN_NONE ? lvl_y(src[i], lo, hi, iy, ih) : base;
                m++;
            }
            ui_polyline(u, xs, ys, m, 1, ui_mix(UK(u, K_TEXT), pc, 0.25f), 0.8f);
        } else if (g->pk) {                           /* the peaks as a line */
            level_line(u, src, n, ix, cw, lo, hi, iy, ih, g->join, pc);
        }
        if (g->pk2) level_line(u, g->pk2 + (g->n - n), n, ix, cw, lo, hi, iy, ih, g->join,
                               g->pk2_rgb ? g->pk2_rgb : in_cyan(u));
    }
    if (g->limit_db > IN_NONE) {
        float ly = roundf(lvl_y(g->limit_db, lo, hi, iy, ih)) + 0.5f;
        ui_dashed(u, ix, ly, ix + iw, ly, 1, 4, 3, UK(u, K_RED), 0.9f);
    }
    if (g->hiss_db > IN_NONE && g->hiss_db > lo) {
        float ly = roundf(lvl_y(g->hiss_db, lo, hi, iy, ih)) + 0.5f;
        ui_dashed(u, ix, ly, ix + iw, ly, 1, 2, 3, ui_mix(UK(u, K_TEXT), UK(u, K_ACCENT), 0.3f), 0.85f);
    }
    ui_unclip(u);
    ui_font ax = in_ax();
    if (g->axis)
        for (int db = -step; db > lo; db -= step) {
            char t[16];
            in_db(t, sizeof t, db, 0);
            ui_str_r(u, ax, px - 5, lvl_y(db, lo, hi, iy, ih), t, UK(u, K_FAINT));
        }
    if (g->span_s > 0) {
        float ty = y + ph + 8;
        for (int k = 0; k <= 4; k++) {
            char t[16];
            if (k == 4) snprintf(t, sizeof t, "now");
            else snprintf(t, sizeof t, MINUS "%.0f s", g->span_s * (4 - k) / 4);
            float fx = px + pw * k / 4;
            if (k == 0) ui_str(u, ax, fx + 2, ty, t, UK(u, K_FAINT));
            else if (k == 4) ui_str_r(u, ax, fx - 2, ty, t, UK(u, K_FAINT));
            else ui_str_c(u, ax, fx, ty, t, UK(u, K_FAINT));
        }
    }
    return px;
}

/* ---- spectrum ---- */

static double f_at(double top, float t) { return 20 * pow(top / 20, t); }
static float f_x(double top, double f) { return (float)(log(f / 20) / log(top / 20)); }

/* The level (dB) of a spectrum over [f0, f1): the mean power of its bins, or between the two
 * nearest where no bin falls in it. */
static float band_db(const float *pw, int nb, double bin_hz, double f0, double f1)
{
    int b0 = (int)ceil(f0 / bin_hz), b1 = (int)floor(f1 / bin_hz);
    if (b1 > nb - 1) b1 = nb - 1;
    double v;
    if (b1 >= b0) {
        v = 0;
        for (int b = b0; b <= b1; b++) v += pw[b];
        v /= b1 - b0 + 1;
    } else {
        double fb = sqrt(f0 * f1) / bin_hz;
        int i = (int)fb;
        if (i >= nb - 1) i = nb - 2;
        if (i < 0) i = 0;
        double t = fb - i;
        v = pw[i] * (1 - t) + pw[i + 1] * t;
    }
    return v > 1e-20 ? (float)(10 * log10(v)) : -200;
}

void in_spectrum(ui *u, float x, float y, float w, float h, const in_spec *g)
{
    float px = x + (g->axis ? IN_AX_W : 0), pw = x + w - px, ph = h - IN_AX_H;
    if (pw < 4 || ph < 4) return;
    double top = g->top_hz > 100 ? g->top_hz : 20000, lo = g->lo, hi = g->hi;
    ui_box(u, px, y, pw, ph, 0, UK(u, K_ROOT), UK(u, K_EDGE));
    float ix = px + 1, iy = y + 1, iw = pw - 2, ih = ph - 2;
#define SY(db) (iy + ih * (1 - (float)((fmax(lo - 5, fmin(hi, (db))) - lo) / (hi - lo))))
    ui_clip(u, ix, iy, iw, ih);
    static const int fl[9] = { 50, 100, 200, 500, 1000, 2000, 5000, 10000, 20000 };
    for (int k = 0; k < 9; k++)
        if (fl[k] < top) ui_rect_a(u, roundf(ix + iw * f_x(top, fl[k])), iy, 1, ih, 0xFFFFFF, 0.05f);
    for (int db = (int)(ceil(lo / 20) * 20); db < hi; db += 20) ui_rect_a(u, ix, roundf(SY(db)), iw, 1, 0xFFFFFF, 0.05f);
    float b0 = ix + iw * f_x(top, 300), b1 = ix + iw * f_x(top, 3400);
    ui_rect_a(u, b0, iy, b1 - b0, ih, in_cyan(u), 0.07f);
    enum { NP = 600 };
    float xs[NP], ys[NP];
    int np = (int)iw > NP ? NP : (int)iw;
    if (np < 2) np = 2;
    if (g->pw && g->nb > 2) {
        for (int i = 0; i < np; i++) {
            float t0 = (float)i / np, t1 = (float)(i + 1) / np;
            xs[i] = ix + iw * (t0 + t1) / 2;
            ys[i] = SY(band_db(g->pw, g->nb, g->bin_hz, f_at(top, t0), f_at(top, t1)));
        }
        ui_area(u, xs, ys, np, iy + ih, UK(u, K_DIM), 0.2f);
        ui_polyline(u, xs, ys, np, 1.2f, ui_mix(UK(u, K_DIM), UK(u, K_TEXT), 0.55f), 0.9f);
    }
    if (g->floor_pw && g->nb > 2) {
        int nh = np / 3 > 2 ? np / 3 : 2;
        for (int i = 0; i < nh; i++) {
            float t0 = (float)i / nh, t1 = (float)(i + 1) / nh;
            xs[i] = ix + iw * (t0 + t1) / 2;
            ys[i] = SY(band_db(g->floor_pw, g->nb, g->bin_hz, f_at(top, t0), f_at(top, t1)));
        }
        ui_dashed_poly(u, xs, ys, nh, 1.2f, 3, 3, in_cyan(u), 0.85f);
    }
    if (g->hum > 0)
        for (int k = 1; k <= 5; k++)
            if (g->hum * k < top) {
                float hx = roundf(ix + iw * f_x(top, g->hum * k)) + 0.5f;
                ui_dashed(u, hx, iy, hx, iy + ih, 1, 2, 2, UK(u, K_YELLOW), 0.55f);
            }
    if (!g->pw) ui_str_c(u, in_cap(), ix + iw / 2, iy + ih / 2, DASH, UK(u, K_DIM));
    ui_unclip(u);
    ui_font ax = in_ax();
    if (g->axis)
        for (int db = (int)(ceil(lo / 20) * 20); db < hi; db += 20) {
            if (db <= lo) continue;
            char t[16];
            in_db(t, sizeof t, db, 0);
            ui_str_r(u, ax, px - 5, SY(db), t, UK(u, K_FAINT));
        }
#undef SY
    float last = -1e9f;
    static const int lab[6] = { 50, 200, 1000, 5000, 20000, 0 };
    for (int k = 0; lab[k]; k++) {
        if (lab[k] > top + 1) continue;
        char t[16];
        if (lab[k] >= 1000) snprintf(t, sizeof t, "%dk", lab[k] / 1000);
        else snprintf(t, sizeof t, "%d", lab[k]);
        float tw = ui_str_w(u, ax, t), tx = ix + iw * f_x(top, lab[k]) - tw / 2;
        if (tx + tw > px + pw) tx = px + pw - tw;
        if (tx < last + 6) continue;
        ui_str(u, ax, tx, y + ph + 8, t, UK(u, K_FAINT));
        last = tx + tw;
    }
}

/* ---- small things ---- */

void in_spark(ui *u, float x, float y, float w, float h, const float *v, int n, float lo, float hi, uint32_t rgb)
{
    enum { CH = 512 };
    float xs[CH], ys[CH];
    if (n > CH) {
        v += n - CH;
        n = CH;
    }
    if (n < 2 || hi <= lo) return;
    int m = 0;
    float lx = 0, ly = 0;
    int have = 0;
    for (int i = 0; i <= n; i++) {
        if (i < n && !isnan(v[i])) {
            float t = (v[i] - lo) / (hi - lo);
            if (t < 0) t = 0;
            if (t > 1) t = 1;
            xs[m] = x + w * i / (n - 1);
            ys[m] = y + h * (1 - t);
            lx = xs[m];
            ly = ys[m];
            have = 1;
            m++;
            continue;
        }
        if (m > 1) ui_polyline(u, xs, ys, m, 1.2f, rgb, 0.95f);
        else if (m == 1) ui_rect(u, xs[0] - 0.5f, ys[0] - 0.5f, 1, 1, rgb);
        m = 0;
    }
    if (have) ui_circle(u, lx, ly, 2, rgb);
}

void in_bar(ui *u, float x, float y, float w, float h, float frac, uint32_t rgb)
{
    ui_rect(u, x, y, w, h, UK(u, K_WELL));
    if (frac > 0) ui_rect(u, x, y, w * (frac > 1 ? 1 : frac), h, rgb);
}
