#include "layout.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static float maxf(float a, float b) { return a > b ? a : b; }
static float minf(float a, float b) { return a < b ? a : b; }

static int flexible(const lay_item *it) { return !(it->fixed > 0); }

/* ---- solving ---- */

void lay_weights(const lay_spec *sp, const float *group, float *out)
{
    int saved = group != NULL;
    for (int i = 0; i < sp->n && saved; i++)
        if (flexible(&sp->item[i]) && !(group[i] > 0 && isfinite(group[i]))) saved = 0;
    for (int i = 0; i < sp->n; i++) {
        float w = saved ? group[i] : sp->item[i].weight;
        out[i] = flexible(&sp->item[i]) ? maxf(w, 1e-6f) : 0;
    }
}

void lay_solve(const lay_spec *sp, const float *group, float length, float *size)
{
    int n = sp->n < LAY_SLOTS ? sp->n : LAY_SLOTS;
    float w[LAY_SLOTS], avail = length, mn[LAY_SLOTS] = { 0 }, mx[LAY_SLOTS] = { 0 };
    int frozen[LAY_SLOTS], nv = 0;
    lay_spec s = *sp;
    s.n = n;
    lay_weights(&s, group, w);
    for (int i = 0; i < n; i++) {
        const lay_item *it = &sp->item[i];
        size[i] = 0;
        frozen[i] = 1;
        if (it->hidden) continue;
        nv++;
        if (!flexible(it)) {
            size[i] = it->fixed;
            avail -= it->fixed;
            continue;
        }
        frozen[i] = 0;
        mn[i] = maxf(it->min, 0);
        mx[i] = it->max > 0 ? maxf(it->max, mn[i]) : 0;
    }
    if (nv > 1) avail -= sp->gap * (float)(nv - 1);
    float min_sum = 0;
    for (int i = 0; i < n; i++)
        if (!frozen[i]) min_sum += mn[i];
    if (avail <= 0) return;                          /* the fixed items alone fill it: the others get nothing */
    if (min_sum > avail) {                           /* the minimums do not fit: all shrink alike */
        for (int i = 0; i < n; i++)
            if (!frozen[i]) size[i] = mn[i] * avail / min_sum;
        return;
    }
    /* share by weight; whoever is pushed outside its min or max is held there and the rest share again */
    for (int round = 0; round <= n; round++) {
        float pool = avail, wsum = 0;
        for (int i = 0; i < n; i++) {
            if (sp->item[i].hidden) continue;
            if (!flexible(&sp->item[i])) continue;
            if (frozen[i]) pool -= size[i];
            else wsum += w[i];
        }
        if (wsum <= 0) break;
        float viol = 0;
        for (int i = 0; i < n; i++) {
            if (frozen[i]) continue;
            float v = pool * w[i] / wsum;
            if (v < mn[i]) viol += mn[i] - v;
            else if (mx[i] > 0 && v > mx[i]) viol -= v - mx[i];
        }
        int any = 0;
        for (int i = 0; i < n; i++) {
            if (frozen[i]) continue;
            float v = pool * w[i] / wsum;
            if (v < mn[i] && viol >= 0) { size[i] = mn[i]; frozen[i] = 1; any = 1; }
            else if (mx[i] > 0 && v > mx[i] && viol <= 0) { size[i] = mx[i]; frozen[i] = 1; any = 1; }
        }
        if (!any) {
            for (int i = 0; i < n; i++)
                if (!frozen[i]) size[i] = pool * w[i] / wsum;
            break;
        }
    }
}

/* ---- resolving ---- */

void lay_frame_begin(lay_frame *f) { f->n = 0; }

static int next_visible(const lay_spec *sp, int a)
{
    for (int b = a + 1; b < sp->n; b++)
        if (!sp->item[b].hidden) return b;
    return -1;
}

void lay_resolve(lay_frame *f, lay_state *st, int id, const lay_spec *sp, float x, float y, float w, float h,
                 lay_rect *out)
{
    lay_split s;
    memset(&s, 0, sizeof s);
    s.sp = *sp;
    if (s.sp.n > LAY_SLOTS) s.sp.n = LAY_SLOTS;
    s.st = st;
    s.id = id;
    s.x = x; s.y = y; s.w = w; s.h = h;
    int row = sp->dir == LAY_ROW;
    lay_solve(&s.sp, st && id >= 0 && id < LAY_SPLITS ? st->w[id] : NULL, row ? w : h, s.size);
    float at = row ? x : y;
    int seen = 0;
    for (int i = 0; i < s.sp.n; i++) {
        lay_rect r = { x, y, 0, 0 };
        if (!s.sp.item[i].hidden) {
            if (seen++) at += sp->gap;
            r = row ? (lay_rect){ at, y, s.size[i], h } : (lay_rect){ x, at, w, s.size[i] };
            at += s.size[i];
        }
        s.rect[i] = r;
    }
    for (int i = 0; out && i < sp->n && i < LAY_SLOTS; i++) out[i] = s.rect[i];
    if (st && f && f->n < LAY_FRAME_MAX) f->sp[f->n++] = s;
}

int lay_band(const lay_split *s, int a, lay_rect *out)
{
    if (!s->st || a < 0 || a >= s->sp.n || s->sp.item[a].hidden || !flexible(&s->sp.item[a])) return 0;
    int b = next_visible(&s->sp, a);
    if (b < 0 || !flexible(&s->sp.item[b])) return 0;
    const lay_rect *ra = &s->rect[a], *rb = &s->rect[b];
    if (s->sp.dir == LAY_ROW) {
        float c = (ra->x + ra->w + rb->x) / 2;
        *out = (lay_rect){ c - LAY_BAND / 2.0f, s->y, LAY_BAND, s->h };
    } else {
        float c = (ra->y + ra->h + rb->y) / 2;
        *out = (lay_rect){ s->x, c - LAY_BAND / 2.0f, s->w, LAY_BAND };
    }
    return 1;
}

int lay_hit(const lay_frame *f, float x, float y, int *split, int *a)
{
    for (int i = f->n - 1; i >= 0; i--)
        for (int k = 0; k < f->sp[i].sp.n; k++) {
            lay_rect r;
            if (lay_band(&f->sp[i], k, &r) && x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h) {
                if (split) *split = i;
                if (a) *a = k;
                return 1;
            }
        }
    return 0;
}

/* ---- the mouse ---- */

int lay_press(lay_frame *f, float x, float y, int clicks)
{
    int i, a;
    if (!lay_hit(f, x, y, &i, &a)) return 0;
    const lay_split *s = &f->sp[i];
    if (clicks >= 2) {
        lay_reset_split(s->st, s->id);
        f->dragging = 0;
        f->changed = 1;
        return 1;
    }
    f->dragging = 1;
    f->drag_st = s->st;
    f->drag_id = s->id;
    f->drag_a = a;
    f->drag_b = next_visible(&s->sp, a);
    f->drag_from = s->sp.dir == LAY_ROW ? x : y;
    f->drag_at = *s;
    return 1;
}

int lay_move(lay_frame *f, float x, float y)
{
    if (!f->dragging) return 0;
    const lay_split *s = &f->drag_at;
    int a = f->drag_a, b = f->drag_b;
    float d = (s->sp.dir == LAY_ROW ? x : y) - f->drag_from;
    float tot = s->size[a] + s->size[b];
    const lay_item *ia = &s->sp.item[a], *ib = &s->sp.item[b];
    float lo = maxf(maxf(ia->min, 0), ib->max > 0 ? tot - maxf(ib->max, ib->min) : 0);
    float hi = minf(ia->max > 0 ? maxf(ia->max, ia->min) : tot, tot - maxf(ib->min, 0));
    float sa = s->size[a] + d;
    if (lo > hi) sa = s->size[a];
    else sa = sa < lo ? lo : sa > hi ? hi : sa;
    /* every visible flexible item gets a weight in proportion to its size, so the others stay where they are */
    float eff[LAY_SLOTS], old_sum = 0, size_sum = 0;
    lay_weights(&s->sp, s->st->w[s->id], eff);
    float size[LAY_SLOTS];
    memcpy(size, s->size, sizeof size);
    size[a] = sa;
    size[b] = tot - sa;
    for (int k = 0; k < s->sp.n; k++)
        if (!s->sp.item[k].hidden && flexible(&s->sp.item[k])) {
            old_sum += eff[k];
            size_sum += s->size[k];
        }
    if (!(size_sum > 0)) return 1;
    float scale = old_sum / size_sum;
    float *g = f->drag_st->w[f->drag_id];
    for (int k = 0; k < LAY_SLOTS; k++) {
        if (k >= s->sp.n || !flexible(&s->sp.item[k])) g[k] = 0;
        else if (s->sp.item[k].hidden) g[k] = eff[k];
        else g[k] = size[k] * scale;
    }
    if (d != 0) f->changed = 1;
    return 1;
}

int lay_release(lay_frame *f)
{
    int was = f->dragging;
    f->dragging = 0;
    return was;
}

int lay_take_changed(lay_frame *f)
{
    int c = f->changed;
    f->changed = 0;
    return c;
}

/* The splitter (st, id, a) in this frame's splits, or -1. */
static int find_split(const lay_frame *f, const lay_state *st, int id)
{
    for (int i = 0; i < f->n; i++)
        if (f->sp[i].st == st && f->sp[i].id == id) return i;
    return -1;
}

int lay_active(const lay_frame *f, int *split, int *a)
{
    const lay_state *st = f->dragging ? f->drag_st : f->hover ? f->hover_st : NULL;
    if (!st) return 0;
    int id = f->dragging ? f->drag_id : f->hover_id, k = f->dragging ? f->drag_a : f->hover_a;
    int i = find_split(f, st, id);
    lay_rect r;
    if (i < 0 || !lay_band(&f->sp[i], k, &r)) return 0;
    if (split) *split = i;
    if (a) *a = k;
    return 1;
}

void lay_hover_at(lay_frame *f, int mouse_in, float x, float y)
{
    if (f->dragging) return;
    int i, a;
    f->hover = 0;
    if (mouse_in && lay_hit(f, x, y, &i, &a)) {
        f->hover = 1;
        f->hover_st = f->sp[i].st;
        f->hover_id = f->sp[i].id;
        f->hover_a = a;
    }
}

void lay_reset_split(lay_state *st, int id)
{
    if (st && id >= 0 && id < LAY_SPLITS) memset(st->w[id], 0, sizeof st->w[id]);
}

void lay_state_reset(lay_state *st) { memset(st, 0, sizeof *st); }

/* ---- the settings file ---- */

/* Per view: its key and how many items each of its splits has. */
static const struct {
    const char *key;
    int n;
    int slots[LAY_SPLITS];
} SHAPE[LAY_VIEWS] = {
    { "layout_library", 2, { 3, 3 } },      /* browser | middle | inspector; the middle: head, notes, text */
    { "layout_review", 2, { 3, 3 } },       /* side, lower row, bar; the lower row: Notes, Split, Clean */
    { "layout_record", 3, { 3, 3, 3 } },    /* left | centre | right; the centre: Deck, Side so far, Input; the left: Tape, On the recorder, Options */
};

const char *lay_view_key(int view) { return view >= 0 && view < LAY_VIEWS ? SHAPE[view].key : NULL; }

int lay_state_format(const lay_state *st, int view, char *out, size_t cap)
{
    if (!cap) return 0;
    out[0] = 0;
    if (view < 0 || view >= LAY_VIEWS) return 0;
    int any = 0;
    size_t len = 0;
    for (int g = 0; g < SHAPE[view].n; g++) {
        float sum = 0;
        for (int k = 0; k < SHAPE[view].slots[g]; k++) sum += st->w[g][k] > 0 ? st->w[g][k] : 0;
        if (sum > 0) any = 1;
        char part[16 * LAY_SLOTS];
        size_t pl = 0;
        part[0] = 0;
        if (!(sum > 0)) {
            snprintf(part, sizeof part, "0");
        } else {
            for (int k = 0; k < SHAPE[view].slots[g]; k++) {
                float v = st->w[g][k] > 0 ? st->w[g][k] / sum : 0;
                pl += (size_t)snprintf(part + pl, sizeof part - pl, "%s%.5g", k ? "," : "", (double)v);
            }
        }
        int nw = snprintf(out + len, cap - len, "%s%s", g ? ";" : "", part);
        if (nw < 0 || (size_t)nw >= cap - len) {
            out[0] = 0;
            return 0;
        }
        len += (size_t)nw;
    }
    if (!any) {
        out[0] = 0;
        return 0;
    }
    return (int)len;
}

int lay_state_parse(lay_state *st, int view, const char *text)
{
    if (view < 0 || view >= LAY_VIEWS || !text) return 0;
    lay_state got;
    memset(&got, 0, sizeof got);
    const char *p = text;
    for (int g = 0; g < SHAPE[view].n; g++) {
        int count = 0;
        for (;;) {
            char *end;
            if (count >= LAY_SLOTS) return 0;
            double v = strtod(p, &end);
            if (end == p || !isfinite(v) || v < 0 || v > 1e6) return 0;
            got.w[g][count++] = (float)v;
            p = end;
            if (*p == ',') { p++; continue; }
            break;
        }
        int allzero = 1;
        for (int k = 0; k < count; k++)
            if (got.w[g][k] > 0) allzero = 0;
        if (count == 1 && allzero) {
            /* "0": this split has its defaults */
        } else if (count != SHAPE[view].slots[g]) {
            return 0;
        }
        if (g + 1 < SHAPE[view].n) {
            if (*p != ';') return 0;
            p++;
        }
    }
    if (*p) return 0;
    *st = got;
    return 1;
}
