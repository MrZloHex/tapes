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
    int slot = st && id >= 0 && id < LAY_SPLITS;
    if (sp->tabs && slot) {
        /* what the items need: their minimums, the fixed ones, the gaps */
        float need = 0;
        int nv = 0;
        for (int i = 0; i < s.sp.n; i++) {
            const lay_item *it = &s.sp.item[i];
            if (it->hidden) continue;
            nv++;
            need += flexible(it) ? maxf(it->min, 0) : it->fixed;
        }
        if (nv > 1) need += sp->gap * (float)(nv - 1);
        float length = row ? w : h;
        int was = st->tabbed[id];
        int tabbed = nv > 1 && (was ? need + LAY_HYST > length : need > length);
        st->tabbed[id] = (unsigned char)tabbed;
        if (tabbed) {
            s.tabbed = 1;
            s.sel = lay_tab_sel(&s.sp, st, id);
            s.strip = (lay_rect){ x, y, w, LAY_TAB_H };
            float top = LAY_TAB_H + (sp->tab_attached ? 0 : LAY_TAB_GAP);
            for (int i = 0; i < s.sp.n; i++) {
                s.rect[i] = i == s.sel ? (lay_rect){ x, y + top, w, h > top ? h - top : 0 } : (lay_rect){ x, y, 0, 0 };
                s.size[i] = 0;
            }
            for (int i = 0; out && i < sp->n && i < LAY_SLOTS; i++) out[i] = s.rect[i];
            if (f && f->n < LAY_FRAME_MAX) f->sp[f->n++] = s;
            return;
        }
    } else if (slot) {
        st->tabbed[id] = 0;
    }
    lay_solve(&s.sp, slot ? st->w[id] : NULL, row ? w : h, s.size);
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

/* ---- tabs ---- */

int lay_tab_sel(const lay_spec *sp, const lay_state *st, int id)
{
    int want = sp->tab_def;
    if (st && id >= 0 && id < LAY_SPLITS && st->tab[id] > 0) want = st->tab[id] - 1;
    if (want >= 0 && want < sp->n && want < LAY_SLOTS && !sp->item[want].hidden) return want;
    for (int i = 0; i < sp->n && i < LAY_SLOTS; i++)
        if (!sp->item[i].hidden) return i;
    return 0;
}

int lay_tabbed(const lay_state *st, int id)
{
    return st && id >= 0 && id < LAY_SPLITS && st->tabbed[id];
}

int lay_tab_rect(const lay_split *s, int item, lay_rect *out)
{
    if (!s->tabbed || item < 0 || item >= s->sp.n || s->sp.item[item].hidden) return 0;
    int nv = 0, at = 0;
    for (int i = 0; i < s->sp.n; i++) {
        if (s->sp.item[i].hidden) continue;
        if (i < item) at++;
        nv++;
    }
    float room = s->strip.w - (s->sp.tab_room > 0 ? s->sp.tab_room : 0);
    int sized = 0;
    for (int i = 0; i < s->sp.n; i++)
        if (s->sp.tab_w[i] > 0) sized = 1;
    out->y = s->strip.y;
    out->h = s->strip.h;
    if (sized) {                /* tabs of their own widths, from the left */
        float x = s->strip.x;
        for (int i = 0; i < item; i++)
            if (!s->sp.item[i].hidden) x += s->sp.tab_w[i];
        out->x = x;
        out->w = s->sp.tab_w[item];
        return 1;
    }
    float cw = room / (float)nv;
    out->x = s->strip.x + cw * (float)at;
    out->w = at == nv - 1 ? s->strip.x + room - out->x : cw;
    return 1;
}

void lay_select(lay_frame *f, lay_state *st, int id, int item)
{
    if (!st || id < 0 || id >= LAY_SPLITS || item < 0 || item >= LAY_SLOTS || st->tab[id] == item + 1) return;
    st->tab[id] = item + 1;
    if (f) f->changed = 1;
}

int lay_show(lay_frame *f, lay_state *st, int id, int item)
{
    if (!lay_tabbed(st, id)) return 0;
    lay_select(f, st, id, item);
    return 1;
}

int lay_tab_press(lay_frame *f, float x, float y)
{
    for (int i = f->n - 1; i >= 0; i--) {
        const lay_split *s = &f->sp[i];
        if (!s->tabbed || !s->st) continue;
        for (int k = 0; k < s->sp.n; k++) {
            lay_rect r;
            if (lay_tab_rect(s, k, &r) && x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h) {
                lay_select(f, s->st, s->id, k);
                return 1;
            }
        }
    }
    return 0;
}

int lay_band(const lay_split *s, int a, lay_rect *out)
{
    if (!s->st || s->tabbed || a < 0 || a >= s->sp.n || s->sp.item[a].hidden || !flexible(&s->sp.item[a])) return 0;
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

void lay_state_reset(lay_state *st) { memset(st->w, 0, sizeof st->w); }

/* ---- the settings file ---- */

/* Per view: its key and how many items each of its splits has. */
static const struct {
    const char *key;
    int n;
    int slots[LAY_SPLITS];
} SHAPE[LAY_VIEWS] = {
    [LAY_LIBRARY] = { "layout_library", 2, { 3, 4 } },      /* browser | middle | inspector; the middle: head, Note, notes, text */
    /* the view, then the top's row, the left column and the lower row of it, the right column:
     * top | out strip | bar; left | right; editor | lower row; Notes, Split, Clean, Spectrum
     * (Clean is in the lower row only when the window is narrow); Clean | Meters */
    [LAY_REVIEW] = { "layout_review", 5, { 3, 2, 2, 4, 2 } },
    /* left | centre | right; the centre: Deck, Side so far, Input; the left: Tape, On the recorder, Options,
     * Recording file */
    [LAY_RECORD] = { "layout_record", 3, { 3, 3, 4 } },
    /* the Dock panel, the middle row and the lower part; the middle row: Copy whole tape, On the recorder;
     * the lower row: Dock log, Level · dock and recording; the lower part: Copy to tape, the lower row */
    [LAY_DOCK] = { "layout_dock", 4, { 3, 2, 2, 2 } },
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
    memcpy(st->w, got.w, sizeof st->w);
    return 1;
}

/* ---- the tabs in the settings file ---- */

static const char *const TAB_KEY[LAY_VIEWS] = {
    [LAY_LIBRARY] = "tabs_library", [LAY_REVIEW] = "tabs_review", [LAY_RECORD] = "tabs_record", [LAY_DOCK] = "tabs_dock",
};

const char *lay_tabs_key(int view) { return view >= 0 && view < LAY_VIEWS ? TAB_KEY[view] : NULL; }

int lay_tabs_format(const lay_state *st, int view, char *out, size_t cap)
{
    if (!cap) return 0;
    out[0] = 0;
    if (view < 0 || view >= LAY_VIEWS) return 0;
    int any = 0;
    size_t len = 0;
    for (int g = 0; g < SHAPE[view].n; g++) {
        int t = st->tab[g] > 0 && st->tab[g] <= LAY_SLOTS ? st->tab[g] - 1 : -1;
        if (t >= 0) any = 1;
        int nw = snprintf(out + len, cap - len, "%s%d", g ? "," : "", t);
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

int lay_tabs_parse(lay_state *st, int view, const char *text)
{
    if (view < 0 || view >= LAY_VIEWS || !text) return 0;
    int got[LAY_SPLITS] = { 0 };
    const char *p = text;
    for (int g = 0; g < SHAPE[view].n; g++) {
        char *end;
        long v = strtol(p, &end, 10);
        if (end == p || v < -1 || v >= SHAPE[view].slots[g]) return 0;
        got[g] = (int)v + 1;
        p = end;
        if (g + 1 < SHAPE[view].n) {
            if (*p != ',') return 0;
            p++;
        }
    }
    if (*p) return 0;
    for (int g = 0; g < LAY_SPLITS; g++) st->tab[g] = got[g];
    return 1;
}
