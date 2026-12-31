#include "common.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dockname.h"
#include "speech.h"
#include "utf8.h"

void cols_layout(cols *c, float x, float w, const float *spec, int n, float gap, float pad)
{
    if (n > 10) n = 10;
    c->n = n;
    float fixed = 0;
    int flex = 0;
    for (int i = 0; i < n; i++) {
        if (spec[i] > 0) fixed += spec[i];
        else flex++;
    }
    float left = w - 2 * pad - fixed - gap * (n - 1);
    if (left < 0) left = 0;
    float cx = x + pad;
    for (int i = 0; i < n; i++) {
        c->x[i] = cx;
        c->w[i] = spec[i] > 0 ? spec[i] : flex ? left / flex : 0;
        cx += c->w[i] + gap;
    }
}

void table_head(ui *u, float x, float y, float w, const cols *c, const char *const *labels, int right_last)
{
    table_head_r(u, x, y, w, c, labels, right_last ? 1u << (c->n - 1) : 0);
}

ui_font table_head_font(const ui *u)
{
    return u->t->sg_lit ? (ui_font){ T_SEMI, 0, 11, 0 } : ui_label_font(u);
}

void table_head_r(ui *u, float x, float y, float w, const cols *c, const char *const *labels, unsigned right)
{
    ui_rect(u, x, y, w, 24, UK(u, K_BAR));
    ui_rect(u, x, y + 23, w, 1, u->t->strip_edge ? u->t->strip_edge : UK(u, K_ROWLINE));
    ui_font f = table_head_font(u);
    for (int i = 0; i < c->n; i++) {
        if (!labels[i] || !labels[i][0]) continue;
        if (right >> i & 1) ui_str_r(u, f, c->x[i] + c->w[i], y + 12, labels[i], UK(u, K_DIM));
        else ui_str(u, f, c->x[i], y + 12, labels[i], UK(u, K_DIM));
    }
}

void peaks_to(const float *v, int n, float *out, int m)
{
    for (int i = 0; i < m; i++) {
        int a = i * n / m, b = (i + 1) * n / m;
        if (b <= a) b = a + 1;
        float mx = 0;
        for (int k = a; k < b && k < n; k++)
            if (v[k] > mx) mx = v[k];
        out[i] = mx;
    }
}

/* ---- values ---- */

static void lang_name(int idx, char *out, size_t cap)
{
    const char *n = idx >= 0 ? speech_lang_name(idx) : "";
    snprintf(out, cap, "%s", n ? n : "");
    /* "haitian creole" -> "Haitian creole" */
    if (out[0] >= 'a' && out[0] <= 'z') out[0] = (char)(out[0] - 'a' + 'A');
}

void lang_value(const app *a, char *out, size_t cap)
{
    int idx = speech_lang_find(a->set.language);
    if (idx < 0) snprintf(out, cap, "Auto");
    else lang_name(idx, out, cap);
}

const char *quality_value(const app *a)
{
    int q = app_quality(a);
    return q >= 0 ? quality_names[q] : app_has_model(a) ? "Own model" : "none";
}

static const char *short_device(const char *name)
{
    return name && name[0] ? name : "none";
}

void output_value(const app *a, char *out, size_t cap)
{
    if (a->output_sel < 0) snprintf(out, cap, "none");
    else if (a->outputs[a->output_sel].is_default && !a->set.output[0]) snprintf(out, cap, "Speakers");
    else snprintf(out, cap, "%s", short_device(a->output_name));
}

void input_value(const app *a, char *out, size_t cap)
{
    if (a->input_missing[0]) snprintf(out, cap, "%s (not plugged in)", a->input_missing);
    else if (a->input_sel < 0) snprintf(out, cap, "none");
    else snprintf(out, cap, "%s", short_device(a->input_name));
}

/* ---- menus ---- */

/* The short language list: these first, then the one chosen if it is another. */
static const char *const SHORT_LANGS[] = { "ru", "en", "de", "pl" };
#define N_SHORT ((int)(sizeof SHORT_LANGS / sizeof *SHORT_LANGS))

/* Menu arg: 0 the short list, 1 the long one. The rows map to language indexes
 * (-1 auto, -2 "another language"). */
static int lang_rows[UI_MENU_MAX], n_lang_rows;

static int lang_cmp(const void *x, const void *y)
{
    const char *a = speech_lang_name(*(const int *)x), *b = speech_lang_name(*(const int *)y);
    return strcmp(a ? a : "", b ? b : "");
}

static void open_lang(app *a, int full, float x, float y, float w, float h, int up, int right)
{
    ui *u = &a->ui;
    int cur = speech_lang_find(a->set.language);
    char name[64], info[48];
    ui_menu_open(u, MENU_LANG, full, x, y, w, h, up, right);
    n_lang_rows = 0;
    lang_rows[n_lang_rows++] = -1;
    ui_menu_add(u, "Auto", "finds it by itself; can guess wrong on short notes", cur < 0);
    if (!full) {
        int shown_cur = cur < 0;
        for (int i = 0; i < N_SHORT; i++) {
            int idx = speech_lang_find(SHORT_LANGS[i]);
            if (idx < 0) continue;
            lang_name(idx, name, sizeof name);
            lang_rows[n_lang_rows++] = idx;
            ui_menu_add(u, name, "", idx == cur);
            if (idx == cur) shown_cur = 1;
        }
        if (!shown_cur) {
            lang_name(cur, name, sizeof name);
            lang_rows[n_lang_rows++] = cur;
            ui_menu_add(u, name, "", 1);
        }
        snprintf(info, sizeof info, "More languages" ELLIPSIS " (%d)", speech_lang_count() - N_SHORT);
        lang_rows[n_lang_rows++] = -2;
        ui_menu_add(u, info, "", 0);
        return;
    }
    int n = speech_lang_count();
    int *v = malloc((size_t)(n > 0 ? n : 1) * sizeof *v);
    if (!v) return;
    for (int i = 0; i < n; i++) v[i] = i;
    qsort(v, (size_t)n, sizeof *v, lang_cmp);
    for (int i = 0; i < n && n_lang_rows < UI_MENU_MAX; i++) {
        lang_name(v[i], name, sizeof name);
        lang_rows[n_lang_rows++] = v[i];
        ui_menu_add(u, name, speech_lang_code(v[i]), v[i] == cur);
    }
    free(v);
}

/* The language as cells of a panel: Auto, the short list, the language chosen
 * if it is another, and "More languages…" (the full list). */
static int cell_lang[UI_MENU_CELLS];            /* a language index, -1 auto, -2 more */

/* A language's name into a menu cell; one too long is cut between characters and ends in an ellipsis. */
static void cell_name(char cell[UI_MENU_CELL], const char *name)
{
    char t[16];
    size_t n = strlen(name);
    if (n < sizeof t) {
        memcpy(cell, name, n + 1);
        return;
    }
    memcpy(t, name, sizeof t - 1);
    t[sizeof t - 1] = 0;
    utf8_cut(t, (int)(sizeof t - 1 - strlen(ELLIPSIS)));
    n = strlen(t);
    memcpy(cell, t, n);
    memcpy(cell + n, ELLIPSIS, sizeof ELLIPSIS);
}

int lang_cells(const app *a, char cell[][UI_MENU_CELL], int *sel)
{
    int cur = speech_lang_find(a->set.language), n = 0, shown = cur < 0;
    char name[64];
    cell_lang[n] = -1;
    snprintf(cell[n++], UI_MENU_CELL, "Auto");
    *sel = cur < 0 ? 0 : -1;
    for (int i = 0; i < N_SHORT && n < UI_MENU_CELLS - 2; i++) {
        int idx = speech_lang_find(SHORT_LANGS[i]);
        if (idx < 0) continue;
        lang_name(idx, name, sizeof name);
        cell_lang[n] = idx;
        if (idx == cur) *sel = n, shown = 1;
        cell_name(cell[n++], name);
    }
    if (!shown) {
        lang_name(cur, name, sizeof name);
        cell_lang[n] = cur;
        *sel = n;
        cell_name(cell[n++], name);
    }
    cell_lang[n] = -2;
    snprintf(cell[n++], UI_MENU_CELL, "More languages" ELLIPSIS);
    return n;
}

/* A cell of lang_cells chosen: sets the language, or opens the full list where
 * the open menu hangs. */
void lang_pick(app *a, int cell)
{
    if (cell < 0 || cell >= UI_MENU_CELLS) return;
    int idx = cell_lang[cell];
    if (idx == -2) {
        const ui_menu *m = &a->ui.menu;
        float ax = m->ax, ay = m->ay, aw = m->aw, ah = m->ah;
        int up = m->up, right = m->right;
        open_lang(a, 1, ax, ay, aw, ah, up, right);
        return;
    }
    app_set_language(a, idx >= 0 ? speech_lang_code(idx) : "auto");
}

void menu_language(app *a, float x, float y, float w, float h, int up, int right)
{
    open_lang(a, 0, x, y, w, h, up, right);
}

/* "about 6 min a side" from the measured speed, else what to expect. */
static void quality_info(app *a, int q, char *out, size_t cap)
{
    static const char *const typical[Q_COUNT] = { "more mistakes", "", "fewest mistakes" };
    char path[1200];
    if (!app_quality_model(a, q, path, sizeof path)) {
        snprintf(out, cap, "not installed");
        return;
    }
    double v = app_model_speed(a, path);
    if (v > 0) {
        double min = 30.0 / v;      /* a 30 min side */
        if (min < 1.5) snprintf(out, cap, "about 1 min a side%s%s", typical[q][0] ? DOT : "", typical[q]);
        else if (min < 90) snprintf(out, cap, "about %.0f min a side%s%s", min, typical[q][0] ? DOT : "", typical[q]);
        else snprintf(out, cap, "about %.1f h a side%s%s", min / 60, typical[q][0] ? DOT : "", typical[q]);
    } else {
        snprintf(out, cap, "%s", typical[q]);
    }
}

void menu_quality(app *a, float x, float y, float w, float h, int up, int right)
{
    ui *u = &a->ui;
    int cur = app_quality(a);
    ui_menu_open(u, MENU_QUALITY, 0, x, y, w, h, up, right);
    for (int q = 0; q < Q_COUNT; q++) {
        char info[80];
        quality_info(a, q, info, sizeof info);
        ui_menu_add(u, quality_names[q], info, q == cur);
    }
}

void menu_output(app *a, float x, float y, float w, float h, int up, int right)
{
    ui *u = &a->ui;
    app_refresh_outputs(a);
    ui_menu_open(u, MENU_OUTPUT, 0, x, y, w, h, up, right);
    for (int i = 0; i < a->n_outputs && i < UI_MENU_MAX; i++) {
        const app_output *o = &a->outputs[i];
        int on = i == a->output_sel;
        ui_menu_add(u, o->is_default ? "Speakers" : o->name, o->is_default ? o->name : "", on);
    }
    if (!a->n_outputs) ui_menu_add(u, "No output found", "", 0);
}

void menu_input(app *a, float x, float y, float w, float h, int up, int right)
{
    ui *u = &a->ui;
    app_refresh_inputs(a);
    ui_menu_open(u, MENU_INPUT, 0, x, y, w, h, up, right);
    for (int i = 0; i < a->n_inputs && i < UI_MENU_MAX; i++) {
        const app_input *d = &a->inputs[i];
        /* the dock's sound by its own name, whatever the system calls it */
        if (i == a->input_dock) ui_menu_add(u, DOCKNAME, d->is_default ? "dock" DOT "system default" : "dock",
                              i == a->input_sel && !a->input_missing[0]);
        else ui_menu_add(u, d->name, d->is_default ? "system default" : "", i == a->input_sel && !a->input_missing[0]);
    }
    if (!a->n_inputs) ui_menu_add(u, "No input found", "plug in the cable", 0);
}

int menu_choose(app *a, int id, int arg, int index)
{
    ui *u = &a->ui;
    switch (id) {
    case MENU_LANG: {
        if (index < 0 || index >= n_lang_rows) return 1;
        int idx = lang_rows[index];
        if (idx == -2) {
            const ui_menu *m = &u->menu;
            open_lang(a, 1, m->ax, m->ay, m->aw, m->ah, m->up, m->right);
            return 1;
        }
        app_set_language(a, idx >= 0 ? speech_lang_code(idx) : "auto");
        (void)arg;
        return 1;
    }
    case MENU_QUALITY: {
        if (index < 0 || index >= Q_COUNT) return 1;
        char path[1200];
        if (speech_cannot()) {
            app_notice(a, K_ORANGE, 8000, "%s", speech_cannot());
            return 1;
        }
        if (!app_quality_model(a, index, path, sizeof path)) {
            app_notice(a, K_ORANGE, 8000, "%s is not installed: download a %s model in Preferences, Speech to text",
                       quality_names[index], index == Q_QUICK ? "base" : index == Q_BALANCED ? "small" : "large");
            return 1;
        }
        app_set_model(a, path);
        return 1;
    }
    case MENU_OUTPUT:
        if (index >= 0 && index < a->n_outputs) app_choose_output(a, index);
        return 1;
    case MENU_INPUT:
        if (index >= 0 && index < a->n_inputs) app_choose_input(a, index);
        return 1;
    default:
        return 0;
    }
}
