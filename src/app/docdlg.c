/* Export as one document: see docdlg.h. */
#include "docdlg.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common.h"
#include "instr.h"
#include "library_screen.h"
#include "textfield.h"
#include "textout.h"

#define PAD 14
#define LABEL_W 84              /* the column of the section names */
#define ROW_H 28
#define TOG_H 22                /* a row of the Include toggles */
#define HEAD_H 44               /* what is exported, under the title strip */
#define FOOT_H 44               /* the hint and the keys */
#define GAP 16                  /* between sections (a hairline in it) */
#define TWO_COL_W 820           /* a dialog this wide has the preview beside the settings */
#define PREVIEW_NOTES 4
#define LQUO "\xE2\x80\x9C"
#define RQUO "\xE2\x80\x9D"

typedef struct docdlg {
    library_doc_info info;      /* what it is of, as the cache was made */
    char *preview;              /* the start of the document */
    char path[1400];            /* where Save writes ("": it asks for the folder) */
    unsigned key;               /* the settings the cache was made with */
    int fresh;                  /* the cache holds (0: made again at the next frame) */
    char typed[200];            /* the file name typed ("" the pattern's) */
    textfield tf;               /* being typed (editing) */
    int editing;
    char before[200];           /* typed when the typing began (Esc puts it back) */
    int saving;                 /* closed by Save: the Library goes on with it */
} docdlg;

static docdlg *get(app *a)
{
    if (!a->doc) {
        a->doc = calloc(1, sizeof(docdlg));
        if (a->doc) tf_init(&a->doc->tf);
    }
    return a->doc;
}

const char *docdlg_format_about(int format)
{
    static const char *const about[TEXTOUT_DOC_COUNT] = {
        "Plain text: opens anywhere; each note's title underlined, its text under it",
        "Markdown: headings and lists, for notes apps, wikis and GitHub",
        "A document Word, Pages and LibreOffice open: titles in bold, the times grey",
        "Subtitles: every line on one timeline, each note where it sits on its side",
    };
    return format >= 0 && format < TEXTOUT_DOC_COUNT ? about[format] : "";
}

static int format_of(const app *a)
{
    return a->set.export_doc >= 0 && a->set.export_doc < TEXTOUT_DOC_COUNT ? a->set.export_doc : TEXTOUT_DOC_TXT;
}

static int is_srt(const app *a) { return format_of(a) == TEXTOUT_DOC_SRT; }

/* ---- what it shows, made again when a choice changes ---- */

static unsigned hash_str(unsigned h, const char *s)
{
    for (; s && *s; s++) h = (h ^ (unsigned char)*s) * 16777619u;
    return (h ^ 0xFF) * 16777619u;
}

static unsigned settings_key(const app *a, const docdlg *d)
{
    const settings *st = &a->set;
    char v[96];
    snprintf(v, sizeof v, "%d %d %d %d %d %d %d %d %d %d %d", st->export_doc, st->doc_times, st->doc_details, st->doc_tags,
             st->doc_recorded, st->doc_notes, st->doc_empty, st->doc_layout, settings_doc_proposed(st), st->doc_order,
             st->export_ask);
    unsigned h = hash_str(2166136261u, v);
    h = hash_str(h, st->export_name);
    h = hash_str(h, st->export_dir);
    return hash_str(h, d->typed);
}

static void refresh(app *a, docdlg *d)
{
    unsigned k = settings_key(a, d);
    if (d->fresh && k == d->key) return;
    d->key = k;
    d->fresh = 1;
    library_doc_get_info(a, &d->info);
    free(d->preview);
    /* RTF shows as the plain text it holds (its markup is for a word processor, not for reading here) */
    d->preview = library_doc_preview(a, PREVIEW_NOTES, format_of(a) == TEXTOUT_DOC_RTF ? TEXTOUT_DOC_TXT : -1);
    if (library_doc_path(a, d->typed, d->path, sizeof d->path) != 0) d->path[0] = 0;
}

/* ---- the file name typed ---- */

static void name_begin(app *a, docdlg *d)
{
    if (d->editing) return;
    snprintf(d->before, sizeof d->before, "%s", d->typed);
    tf_set(&d->tf, d->typed[0] ? d->typed : d->info.name);
    d->editing = 1;
    app_text_input(a, 1);
}

/* What is typed is this export's name; the pattern's own (or nothing) is the pattern again. */
static void name_take(docdlg *d)
{
    const char *v = d->tf.s ? d->tf.s : "";
    while (*v == ' ') v++;
    if (!*v || !strcmp(v, d->info.name)) d->typed[0] = 0;
    else snprintf(d->typed, sizeof d->typed, "%s", v);
}

static void name_end(app *a, docdlg *d, int keep)
{
    if (!d->editing) return;
    if (keep) name_take(d);
    else snprintf(d->typed, sizeof d->typed, "%s", d->before);
    d->editing = 0;
    app_text_input(a, 0);
}

int docdlg_editing(const app *a) { return a->doc && a->doc->editing; }

/* ---- opening and closing ---- */

void docdlg_open(app *a)
{
    docdlg *d = get(a);
    if (!d) return;
    d->typed[0] = 0;
    d->editing = 0;
    d->saving = 0;
    d->fresh = 0;
    if (a->dialog != DLG_DOC) app_dialog(a, DLG_DOC);
}

void docdlg_closed(app *a)
{
    docdlg *d = a->doc;
    if (!d) return;
    name_end(a, d, 1);
    if (!d->saving) library_doc_cancel(a);
    d->saving = 0;
    d->fresh = 0;
    free(d->preview);
    d->preview = NULL;
}

void docdlg_free(app *a)
{
    docdlg *d = a->doc;
    if (!d) return;
    tf_free(&d->tf);
    free(d->preview);
    free(d);
    a->doc = NULL;
}

static void close_dlg(app *a)
{
    if (a->dialog == DLG_DOC) app_dialog(a, DLG_DOC);
}

static void save(app *a, docdlg *d)
{
    name_end(a, d, 1);
    char typed[200];
    snprintf(typed, sizeof typed, "%s", d->typed);
    d->saving = 1;
    close_dlg(a);
    library_doc_save(a, typed);
}

/* ---- drawing ---- */

static ui_font f_note(void) { return ui_f(T_SANS, 11); }

/* A section's name in the left column, and a hairline over it (but for the first). */
static void section(ui *u, float x, float y, float w, const char *name, int rule)
{
    if (rule) ui_rect(u, x, y - GAP / 2, w, 1, UK(u, K_ROWLINE));
    ui_label(u, x, y + ROW_H / 2, name, UK(u, K_HEAD));
}

/* A segmented choice as wide as its cells need, every cell with the tooltip; returns its right edge. */
static float seg(ui *u, float x, float y, float maxw, const char *const *cells, int n, int sel, int dim, int ctl,
                 const char *tip)
{
    float w = fminf(maxw, ui_seg_w(u, cells, n, 14));
    ui_seg(u, x, y, w, ROW_H, cells, n, sel, dim, HIT_DOC_PICK + ctl);
    for (int i = u->n_hits - 1, k = 0; tip && i >= 0 && k < n; i--)
        if (u->hits[i].id == HIT_DOC_PICK + ctl) {
            u->hits[i].tip = tip;
            k++;
        }
    return x + w;
}

/* A dim reading right of a choice, where it fits. */
static void reading(ui *u, float x, float right, float cy, const char *s, uint32_t c)
{
    if (right - x > 40) ui_str_fit(u, f_note(), x, cy, right - x, s, c);
}

/* The settings, from y down the column x..x+w; returns where they end. */
static float draw_settings(app *a, docdlg *d, float x, float y, float w)
{
    ui *u = &a->ui;
    const settings *st = &a->set;
    int fmt = format_of(a), srt = is_srt(a);
    float cx = x + LABEL_W, cw = w - LABEL_W, cy = y;
    ui_font nf = f_note();
    char line[300];

    /* Format */
    section(u, x, cy, w, "Format", 0);
    {
        const char *cells[TEXTOUT_DOC_COUNT];
        for (int i = 0; i < TEXTOUT_DOC_COUNT; i++) cells[i] = textout_doc_label(i);
        float r = seg(u, cx, cy, cw, cells, TEXTOUT_DOC_COUNT, fmt, 0, DC_FORMAT, NULL);
        snprintf(line, sizeof line, "%s", textout_doc_ext(fmt));
        reading(u, r + 12, cx + cw, cy + ROW_H / 2, line, UK(u, K_DIM));
    }
    cy += ROW_H + 6;
    ui_str_fit(u, nf, cx, cy + 7, cw, docdlg_format_about(fmt), UK(u, K_TEXT));
    cy += 14 + GAP;

    /* Include */
    section(u, x, cy, w, "Include", 1);
    {
        static const char *const lab[DI_COUNT] = { "Times", "Details line", "Tags", "Recorded", "Notes field",
                                                   "Notes without text" };
        static const char *const tip[DI_COUNT] = {
            "When each line starts in its note, [01:05] (paragraphs: at each one's start)",
            "Under each title: its tape, side, date and length",
            "Each note's tags",
            "When it was said, as written in its Recorded field",
            "What you wrote in its Notes field (the Inspector)",
            "On: its heading and \"(no text)\"; off: left out",
        };
        int on[DI_COUNT] = { st->doc_times, st->doc_details, st->doc_tags, st->doc_recorded, st->doc_notes, st->doc_empty };
        char note[DI_COUNT][48];
        memset(note, 0, sizeof note);
        snprintf(note[DI_TIMES], sizeof note[0], "[mm:ss]");
        if (d->info.n_notes_field) snprintf(note[DI_NOTES], sizeof note[0], "%u", (unsigned)d->info.n_notes_field);
        else snprintf(note[DI_NOTES], sizeof note[0], "none here");
        if (d->info.n_empty) snprintf(note[DI_EMPTY], sizeof note[0], "%u", (unsigned)d->info.n_empty);
        else snprintf(note[DI_EMPTY], sizeof note[0], "none here");
        int cols = cw >= 480 ? 3 : 2;
        float colw = cw / cols;
        for (int i = 0; i < DI_COUNT; i++) {
            float tx = cx + (i % cols) * colw, ty = cy + (i / cols) * TOG_H + ROW_H / 2 - (cols == 3 ? 0 : 3);
            /* SRT: greyed and unlit (it has none of them); the choice stays for the other formats */
            ui_toggle(u, tx, ty, lab[i], note[i][0] ? note[i] : NULL, on[i] != 0 && !srt, srt, HIT_DOC_PICK + DC_INCLUDE, i);
            ui_tip(u, srt ? "Subtitles have none of these" : tip[i]);
        }
        cy += ((DI_COUNT + cols - 1) / cols - 1) * TOG_H + ROW_H - (cols == 3 ? 0 : 6);
    }
    cy += GAP;

    /* Text */
    section(u, x, cy, w, "Text", 1);
    {
        static const char *const cells[2] = { "One line per segment", "Paragraphs" };
        float r = seg(u, cx, cy, cw, cells, 2, st->doc_layout == TEXTOUT_PARAS, srt ? -1 : 0, DC_LAYOUT,
                      "Paragraphs: a note's lines run on, a new paragraph after a pause (with times: at each one's start)");
        const char *rd = srt ? "subtitles: a cue for each line"
                       : st->doc_layout == TEXTOUT_PARAS ? "a new one after a pause of 3 s" : "as the Library shows them";
        reading(u, r + 12, cx + cw, cy + ROW_H / 2, rd, UK(u, K_DIM));
    }
    cy += ROW_H + GAP;

    /* Titles */
    section(u, x, cy, w, "Titles", 1);
    {
        static const char *const cells[2] = { "As kept", "With proposed titles" };
        float r = seg(u, cx, cy, cw, cells, 2, settings_doc_proposed(st), srt ? -1 : 0, DC_TITLES,
                      "An untitled note with text: the title its text proposes (greyed in the Library), in this document "
                      "only; the file names follow Preferences, Export");
        if (srt) snprintf(line, sizeof line, "subtitles have no titles");
        else if (d->info.n_proposed)
            snprintf(line, sizeof line, "%u untitled note%s with one", (unsigned)d->info.n_proposed, d->info.n_proposed == 1 ? "" : "s");
        else snprintf(line, sizeof line, "no note here has one");
        reading(u, r + 12, cx + cw, cy + ROW_H / 2, line, UK(u, K_DIM));
    }
    cy += ROW_H + GAP;

    /* Order */
    section(u, x, cy, w, "Order", 1);
    {
        static const char *const cells[2] = { "As listed", "As on the tape" };
        int sel = srt || st->doc_order == TEXTOUT_TAPE_ORDER;
        float r = seg(u, cx, cy, cw, cells, 2, sel, srt ? -1 : 0, DC_ORDER,
                      "As listed: the list's order, as sorted; as on the tape: by tape, side and place on the side");
        reading(u, r + 12, cx + cw, cy + ROW_H / 2, srt ? "SRT: always as on the tape" : sel ? "by tape, side and place"
                                                                                             : "the list's order and sorting",
                UK(u, K_DIM));
    }
    cy += ROW_H + GAP;

    /* Where: the name, the folder, asking */
    section(u, x, cy, w, "Where", 1);
    {
        const char *ext = textout_doc_ext(fmt);
        float ew = ui_str_w(u, ui_f(T_MONO, 12), ext) + 8;
        float rw = d->typed[0] && !d->editing ? ui_key_w(u, "Pattern") + 8 : 0;
        float fw = cw - ew - rw;
        int hover = ui_hover(u, cx, cy, fw, ROW_H);
        ui_well(u, cx, cy, fw, ROW_H, u->t->r_field, d->editing || hover);
        if (d->editing) {
            ui_frame(u, cx, cy, fw, ROW_H, u->t->r_field, UK(u, K_ACCENT));
            tf_draw(u, &d->tf, ui_f(T_MONO, 12), cx + 8, cy + ROW_H / 2, fw - 16, UK(u, K_TEXT), 1);
        } else {
            ui_str_fit(u, ui_f(T_MONO, 12), cx + 8, cy + ROW_H / 2, fw - 16, d->typed[0] ? d->typed : d->info.name,
                       UK(u, K_TEXT));
        }
        ui_hit(u, cx, cy, fw, ROW_H, HIT_DOC_ACT, DA_NAME);
        ui_tip(u, "The file's name: click to type another for this export (Enter keeps it, Esc puts it back)");
        ui_str(u, ui_f(T_MONO, 12), cx + fw + 6, cy + ROW_H / 2, ext, UK(u, K_DIM));
        if (rw > 0) {
            ui_key(u, cx + cw - rw + 8, cy, rw - 8, ROW_H, "Pattern", KEY_PLAIN, 0, HIT_DOC_ACT, DA_NAME_RESET);
            ui_tip(u, "The name from the export's pattern again");
        }
        cy += ROW_H + 4;
        if (d->typed[0] || d->editing) snprintf(line, sizeof line, "Typed for this export");
        else snprintf(line, sizeof line, "From the name pattern %s (Preferences, Export)", st->export_name);
        ui_str_fit(u, nf, cx, cy + 7, cw, line, UK(u, K_DIM));
        cy += 14 + 8;

        /* the folder */
        float kw = ui_key_w(u, "Choose folder" ELLIPSIS);
        ui_well(u, cx, cy, cw - kw - 8, ROW_H, 3, 0);
        if (st->export_dir[0]) {
            char shown[1100], mid[1100];
            ui_font m = ui_f(T_MONO, 11);
            fmt_folder(shown, sizeof shown, st->export_dir);
            fmt_middle(mid, sizeof mid, shown, (int)((cw - kw - 24) / fmaxf(1, ui_str_w(u, m, "M"))));
            ui_str_fit(u, m, cx + 8, cy + ROW_H / 2, cw - kw - 24, mid, UK(u, K_TEXT));
            ui_hit(u, cx, cy, cw - kw - 8, ROW_H, HIT_DOC_INFO, 1);
            ui_tip(u, st->export_dir);
        } else {
            ui_str_fit(u, ui_body(u), cx + 8, cy + ROW_H / 2, cw - kw - 24, "No export folder yet: Save asks for one",
                       UK(u, K_PLACEHOLDER));
        }
        ui_key(u, cx + cw - kw, cy, kw, ROW_H, "Choose folder" ELLIPSIS, KEY_PLAIN, 0, HIT_DOC_ACT, DA_FOLDER);
        ui_tip(u, "The export folder (the same as Preferences, Export)");
        cy += ROW_H + 8;

        /* asking */
        static const char *const ask[2] = { "Go straight there", "Ask each time" };
        int sel = st->export_ask != 0 || !st->export_dir[0];
        seg(u, cx, cy, cw, ask, 2, sel, st->export_dir[0] ? 0 : 1, DC_ASK,
            "Ask each time: Save opens the folder dialog, in the export folder (the same as Preferences, Export)");
        cy += ROW_H + 4;
        uint32_t pc = UK(u, K_DIM);
        if (d->path[0]) {
            snprintf(line, sizeof line, "Saves as %s", path_name(d->path));
            pc = UK(u, K_ACCENT);
        } else {
            snprintf(line, sizeof line, "Save opens the folder dialog%s", st->export_dir[0] ? ", in the export folder" : "");
        }
        ui_str_fit(u, ui_f(T_MONO, 11), cx, cy + 7, cw, line, pc);
        if (d->path[0]) {
            ui_hit(u, cx, cy, cw, 14, HIT_DOC_INFO, 2);
            ui_tip(u, d->path);
        }
        cy += 14;
    }
    return cy;
}

/* The first lines of the document, as many as fit. */
static void draw_preview(app *a, docdlg *d, float x, float y, float w, float h)
{
    ui *u = &a->ui;
    int fmt = format_of(a);
    ui_label(u, x, y + 7, "Preview", UK(u, K_HEAD));
    const char *what = fmt == TEXTOUT_DOC_RTF ? "its first notes, as the text it holds" : "its first notes";
    ui_str_r(u, in_cap(), x + w, y + 7, what, UK(u, K_DIM));
    y += 18;
    h -= 18;
    ui_box(u, x, y, w, h, 3, UK(u, K_ROOT), UK(u, K_EDGE));
    ui_clip(u, x + 1, y + 1, w - 2, h - 2);
    ui_font mf = ui_f(T_MONO, 11);
    float lh = 15, ly = y + 8 + lh / 2;
    const char *p = d->preview;
    if (!p || !*p) {
        ui_str_fit(u, f_note(), x + 10, ly, w - 20, d->info.n ? "nothing in it with these choices" : "no notes", UK(u, K_DIM));
    }
    while (p && *p && ly < y + h - 4) {
        const char *e = strchr(p, '\n');
        int len = e ? (int)(e - p) : (int)strlen(p);
        char ln[400];
        snprintf(ln, sizeof ln, "%.*s", len < 399 ? len : 399, p);
        uint32_t c = UK(u, K_TEXT);
        /* headings brighter, their underlines and the tags and notes dimmer */
        if (ln[0] == '#') c = UK(u, K_HEAD);
        else if (ln[0] && strspn(ln, "=-") == strlen(ln)) c = UK(u, K_FAINT);
        else if (!strncmp(ln, "Tags: ", 6) || !strncmp(ln, "Notes: ", 7)) c = UK(u, K_DIM);
        ui_str_fit(u, mf, x + 10, ly, w - 20, ln, c);
        ly += lh;
        p = e ? e + 1 : NULL;
    }
    ui_unclip(u);
    ui_hit(u, x, y, w, h, HIT_DOC_INFO, 3);
    ui_tip(u, "The start of the document as these choices make it");
}

void docdlg_draw(app *a)
{
    ui *u = &a->ui;
    docdlg *d = get(a);
    if (!d) return;
    refresh(a, d);
    float w = fminf(a->lw - 24, 1040);
    int two = w >= TWO_COL_W;
    float sw = two ? fminf(600, fmaxf(480, w * 0.56f)) : w - 2 * PAD;      /* the settings' column */

    /* the height: the settings measured (drawn where nothing shows, their hit boxes and text dropped) */
    float content;
    {
        int tr = u->trace_on, nh = u->n_hits;
        u->trace_on = 0;
        ui_clip(u, 0, 0, 0, 0);
        content = draw_settings(a, d, 0, 0, sw) + 8;
        ui_unclip(u);
        u->n_hits = nh;
        u->trace_on = tr;
    }
    float fixed = UI_STRIP + HEAD_H + 12 + FOOT_H + 12;
    float h = fminf(a->lh - 24, fixed + content);
    float x = roundf((a->lw - w) / 2), y = roundf((a->lh - h) / 2);
    float vh = h - fixed;
    a->dlg_max = content > vh ? content - vh : 0;
    if (a->dlg_scroll > a->dlg_max) a->dlg_scroll = a->dlg_max;
    if (a->dlg_scroll < 0) a->dlg_scroll = 0;

    ui_shade sh = { 16, 48, 0.6f, 0x000000 };
    ui_shadow(u, x, y, w, h, u->t->r_panel, &sh);
    float top = ui_panel(u, x, y, w, h, "Export as one document", NULL);
    ui_hit(u, x, y, w, h, HIT_DIALOG, 0);
    ui_hb(u, x + w - 8, y + UI_STRIP / 2, "Close", UK(u, K_ACCENT), HIT_DIALOG_CLOSE, 0);

    /* what is exported */
    float lx = x + PAD;
    {
        char what[320];
        snprintf(what, sizeof what, "%s", d->info.what[0] ? d->info.what : "nothing to export");
        ui_font big = ui_f(T_SEMI, 16);
        ui_str_fit(u, big, lx, top + 15, w - 2 * PAD, what, UK(u, K_TEXT));
        char sub[500], more[96] = "";
        if (is_srt(a)) snprintf(more, sizeof more, DOT "one timeline, as on the tape");
        else if (d->info.n_empty && !a->set.doc_empty)
            snprintf(more, sizeof more, DOT "%u without text left out", (unsigned)d->info.n_empty);
        if (is_srt(a)) snprintf(sub, sizeof sub, "SRT%s", more);
        else snprintf(sub, sizeof sub, "%s titled " LQUO "%s" RQUO "%s", textout_doc_label(format_of(a)), d->info.title, more);
        ui_str_fit(u, f_note(), lx, top + 33, w - 2 * PAD, sub, UK(u, K_DIM));
        ui_rect(u, x + 1, top + HEAD_H, w - 2, 1, UK(u, K_ROWLINE));
    }

    /* the settings, scrolled where they do not fit; the preview beside them */
    float vy = top + HEAD_H + 1, cy0 = vy + 12;
    int first = u->n_hits;
    ui_clip(u, x + 1, vy, w - 2, vh + 11);
    draw_settings(a, d, lx, cy0 - a->dlg_scroll, sw);
    ui_unclip(u);
    ui_hits_clip(u, first, x + 1, vy, w - 2, vh + 11);
    if (a->dlg_max > 0) {
        float th = vh * vh / (vh + a->dlg_max);
        ui_rrect_a(u, x + w - 7, vy + (vh - th) * a->dlg_scroll / a->dlg_max, 3, th, 1.5f, UK(u, K_DIM), 0.6f);
    }
    if (two) {
        float px = lx + sw + 24, pw = x + w - PAD - px;
        ui_rect(u, px - 12, vy + 8, 1, vh - 4, UK(u, K_ROWLINE));
        draw_preview(a, d, px, cy0, pw, vh - 8);
    }

    /* the footer: the hint, Cancel and Save */
    float fy = y + h - 1 - FOOT_H;
    ui_rect(u, x + 1, fy, w - 2, FOOT_H, UK(u, K_BAR));
    ui_rect(u, x + 1, fy, w - 2, 1, UK(u, K_EDGE));
    float bw = fmaxf(96, ui_key_w(u, "Save")), cw = fmaxf(96, ui_key_w(u, "Cancel"));
    float bx = x + w - PAD - bw, ky = fy + (FOOT_H - 30) / 2;
    int none = !d->info.n;
    ui_key(u, bx, ky, bw, 30, "Save", KEY_GO, none, HIT_DOC_ACT, DA_SAVE);
    ui_tip(u, d->path[0] ? "Writes the document into the export folder \xC2\xB7 Enter" : "Asks for the folder, then writes it \xC2\xB7 Enter");
    ui_key(u, bx - 8 - cw, ky, cw, 30, "Cancel", KEY_PLAIN, 0, HIT_DOC_ACT, DA_CANCEL);
    ui_tip(u, "Exports nothing \xC2\xB7 Esc");
    const char *n = a->notice_gen != a->dialog_notice_gen ? app_notice_text(a) : NULL;
    float hw = bx - 8 - cw - 12 - (x + 14);
    if (n) {
        ui_led(u, x + 14, fy + FOOT_H / 2, 1, UK(u, a->notice_k), 1);
        ui_str_fit(u, ui_body(u), x + 26, fy + FOOT_H / 2, hw - 12, n, UK(u, a->notice_k));
    } else {
        ui_str_fit(u, f_note(), x + 14, fy + FOOT_H / 2, hw,
                   "Enter saves" DOT "Esc cancels" DOT "every choice is kept for the next time", UK(u, K_DIM));
    }
}

/* ---- events ---- */

static void pick(app *a, int ctl, int cell)
{
    settings *st = &a->set;
    int srt = is_srt(a);
    switch (ctl) {
    case DC_FORMAT:
        if (cell >= 0 && cell < TEXTOUT_DOC_COUNT) st->export_doc = cell;
        break;
    case DC_INCLUDE: {
        if (srt) return;
        int *t = cell == DI_TIMES ? &st->doc_times : cell == DI_DETAILS ? &st->doc_details : cell == DI_TAGS ? &st->doc_tags
               : cell == DI_RECORDED ? &st->doc_recorded : cell == DI_NOTES ? &st->doc_notes
               : cell == DI_EMPTY ? &st->doc_empty : NULL;
        if (!t) return;
        *t = !*t;
        break;
    }
    case DC_LAYOUT:
        if (srt) return;
        st->doc_layout = cell == 1 ? TEXTOUT_PARAS : TEXTOUT_LINES;
        break;
    case DC_TITLES:
        if (srt) return;
        st->doc_proposed = cell == 1;
        break;
    case DC_ORDER:
        if (srt) return;
        st->doc_order = cell == 1 ? TEXTOUT_TAPE_ORDER : TEXTOUT_AS_LISTED;
        break;
    case DC_ASK:
        if (cell == 0 && !st->export_dir[0]) {          /* greyed: there is no folder to go to */
            app_notice(a, K_ORANGE, 5000, "choose an export folder first: until then Save asks each time");
            return;
        }
        st->export_ask = cell == 1;
        break;
    default: return;
    }
    app_save_settings(a);
}

static void click(app *a, docdlg *d, const ui_hitbox *h, float mx)
{
    ui *u = &a->ui;
    if (h && h->id == HIT_DOC_ACT && h->arg == DA_NAME) {
        if (!d->editing) name_begin(a, d);
        else {
            d->tf.cur = tf_hit(u, &d->tf, ui_f(T_MONO, 12), mx - (h->x + 8));
        }
        return;
    }
    name_end(a, d, 1);                                  /* a click elsewhere keeps what was typed */
    if (!h) {
        close_dlg(a);                                   /* outside: nothing exported */
        return;
    }
    if (h->id >= HIT_DOC_PICK && h->id < HIT_DOC_PICK + DC_COUNT) {
        pick(a, h->id - HIT_DOC_PICK, h->arg);
        return;
    }
    switch (h->id) {
    case HIT_DOC_ACT:
        switch (h->arg) {
        case DA_SAVE: if (d->info.n) save(a, d); break;
        case DA_CANCEL: close_dlg(a); break;
        case DA_FOLDER: app_choose_export_dir(a); break;
        case DA_NAME_RESET: d->typed[0] = 0; break;
        default: break;
        }
        break;
    case HIT_DIALOG_CLOSE: close_dlg(a); break;
    case HIT_DIALOG: case HIT_DOC_INFO: break;
    default: close_dlg(a); break;
    }
}

int docdlg_event(app *a, SDL_Event *e)
{
    ui *u = &a->ui;
    docdlg *d = get(a);
    if (!d) return 0;
    if (d->editing && (e->type == SDL_EVENT_TEXT_INPUT || e->type == SDL_EVENT_KEY_DOWN)) {
        int r = tf_event(&d->tf, e);
        if (r == TF_ENTER || r == TF_TAB || r == TF_BACKTAB) name_end(a, d, 1);
        else if (r == TF_ESCAPE) name_end(a, d, 0);
        if (r != TF_IGNORED) return 1;
        if (e->type == SDL_EVENT_KEY_DOWN) {
            app_cmd_key(a, e);                          /* Ctrl+Q, Ctrl +/-/0 as anywhere */
            return 1;
        }
    }
    switch (e->type) {
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
        if (e->button.button == SDL_BUTTON_LEFT) click(a, d, ui_hit_at(u, e->button.x, e->button.y), e->button.x);
        return 1;
    case SDL_EVENT_MOUSE_WHEEL: {
        float dx, dy;
        ui_wheel_d(&e->wheel, 0, &dx, &dy);
        a->dlg_scroll -= dy * 48;
        return 1;
    }
    case SDL_EVENT_MOUSE_BUTTON_UP: case SDL_EVENT_TEXT_INPUT:
        return 1;
    case SDL_EVENT_KEY_DOWN: {
        SDL_Keycode k = e->key.key;
        if (app_cmd_key(a, e)) return 1;
        if (k == SDLK_ESCAPE) close_dlg(a);
        else if (k == SDLK_RETURN || k == SDLK_KP_ENTER) {
            if (d->info.n) save(a, d);
        } else if (k == SDLK_PAGEDOWN || k == SDLK_DOWN) a->dlg_scroll += k == SDLK_DOWN ? 48 : a->lh * 0.6f;
        else if (k == SDLK_PAGEUP || k == SDLK_UP) a->dlg_scroll -= k == SDLK_UP ? 48 : a->lh * 0.6f;
        return 1;
    }
    default:
        return 0;
    }
}
