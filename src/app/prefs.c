#include "prefs.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "care.h"
#include "common.h"
#include "copy_tape.h"
#include "docdlg.h"
#include "dsp.h"
#include "help.h"
#include "record_screen.h"
#include "review_screen.h"
#include "spectro.h"
#include "serial.h"
#include "speech.h"
#include "store.h"
#include "tcfile.h"
#include "textfield.h"
#include "textout.h"

/* ---- sections ---- */

static const char *const SEC_KEY[PS_COUNT] = { "general", "audio", "clean", "speech", "export", "dock", "library",
                                               "display", "safety", "keyboard", "about" };
static const char *const SEC_NAME[PS_COUNT] = { "General", "Audio", "Cleaning & split", "Speech to text", "Export",
                                                "Dock", "Library", "Display", "Safety", "Keyboard", "About" };
static const char *const SEC_NOTE[PS_COUNT] = {
    "How Tapes looks and reads",
    "The sound coming in and going out",
    "What a new side starts with in Review",
    "Turning notes into text, on this computer",
    "What Export in the Library writes, and where",
    "The ESP32 dock on the recorder's REMOTE jack",
    "Where the notes are kept, and keeping them safe",
    "The spectrogram and the views",
    "Questions before things go",
    "Every key, by view (the same as Help)",
    "This program and where its files are",
};

const char *prefs_section_key(int s) { return s >= 0 && s < PS_COUNT ? SEC_KEY[s] : ""; }
const char *prefs_section_name(int s) { return s >= 0 && s < PS_COUNT ? SEC_NAME[s] : ""; }

int prefs_section_find(const char *key)
{
    for (int i = 0; key && i < PS_COUNT; i++)
        if (!strcmp(key, SEC_KEY[i])) return i;
    return -1;
}

static int section(const app *a) { return a->pref_section >= 0 && a->pref_section < PS_COUNT ? a->pref_section : 0; }

static void name_end(app *a, int keep);

static void set_section(app *a, int s)
{
    if (s < 0 || s >= PS_COUNT || s == a->pref_section) return;
    name_end(a, 1);
    a->pref_section = s;
    a->pref_confirm = 0;
    a->dlg_scroll = 0;
    ui_menu_close(&a->ui);
}

void prefs_open_at(app *a, int s)
{
    if (a->dialog != DLG_PREFS) app_dialog(a, DLG_PREFS);
    set_section(a, s);
}

/* ---- the choices ---- */

static const char *const OFF_ON[2] = { "Off", "On" };
static const int AUTOSTOP_S[] = { 10, 20, 30, 60, 120 };
static const int DISK_MIN[] = { 5, 10, 20, 30, 60 };
static const int UNSURE[] = { 30, 40, 50, 60, 70 };
static const int RANGE_DB[] = { 60, 72, 84, 96, 120 };
static const int HEAR_S[] = { 30, 60, 120, 300, 600 };
static const int MARGIN_PCT[] = { 0, 5, 10, 20, 30 };
static const int MARGIN_MIN_S[] = { 0, 60, 120, 300 };
static const int KEEP_N[] = { 3, 5, 10, 20 };
#define COUNT(v) ((int)(sizeof v / sizeof *v))

int prefs_thread_choices(int *v, int max)
{
    static const int cand[] = { 1, 2, 4, 8, 12, 16, 24, 32, 48, 64 };
    int lc = speech_logical_cores(), c[COUNT(cand)], n = 0;
    for (int i = 0; i < COUNT(cand); i++)
        if (cand[i] <= lc || i == 0) c[n++] = cand[i];
    if (n > 6) {                        /* the first two and the last four */
        memmove(c + 2, c + n - 4, 4 * sizeof *c);
        n = 6;
    }
    int k = 0;
    if (k < max) v[k++] = 0;
    for (int i = 0; i < n && k < max; i++) v[k++] = c[i];
    return k;
}

/* The cells of a choice of values: their labels, and the cell of cur (a value not offered gets a
 * cell of its own at the end, chosen). Returns the count. */
static int value_cells(const int *vals, int n, int cur, const char *fmt, char cell[][16], int *sel)
{
    *sel = -1;
    int k = 0;
    for (int i = 0; i < n && k < 8; i++) {
        if (vals[i] >= 120 && !strcmp(fmt, "%d s")) snprintf(cell[k], 16, "%d min", vals[i] / 60);
        else if (vals[i] == 60 && !strcmp(fmt, "%d s")) snprintf(cell[k], 16, "1 min");
        else snprintf(cell[k], 16, fmt, vals[i]);
        if (vals[i] == cur) *sel = k;
        k++;
    }
    if (*sel < 0 && k < 8) {
        snprintf(cell[k], 16, fmt, cur);
        *sel = k++;
    }
    return k;
}

static void saved(app *a)
{
    app_apply_settings(a);
    app_save_settings(a);
}

static void pick(app *a, int ctl, int cell)
{
    settings *s = &a->set;
    switch (ctl) {
    case PC_TIME:
        s->time_fmt = cell == 1 ? SET_TIME_HMS : SET_TIME_MMSS;
        saved(a);
        break;
    case PC_MOTION:
        s->reduce_motion = cell == 1;
        saved(a);
        break;
    case PC_CHANNEL:
        if (record_set_channel(a, cell) != 0) app_recording_refuses(a, "the channel stays");
        break;
    case PC_LISTEN:
        if (cell >= 0 && cell <= 2) {
            s->rec_speakers = cell;
            saved(a);
        }
        break;
    case PC_AUTOSTOP:
    case PC_WAIT:
        if (record_set_option(a, ctl == PC_AUTOSTOP ? 0 : 1, cell == 1) != 0)
            app_recording_refuses(a, "the options stay");
        break;
    case PC_AUTOSTOP_S:
        if (app_recording_refuses(a, "the silence stays")) break;
        if (cell >= 0 && cell < COUNT(AUTOSTOP_S)) record_set_autostop_s(a, AUTOSTOP_S[cell]);
        break;
    case PC_DISKWARN:
        if (cell >= 0 && cell < COUNT(DISK_MIN)) {
            s->disk_warn_min = DISK_MIN[cell];
            saved(a);
        }
        break;
    case PC_PRESET:
        if (cell >= 0 && cell <= CLEAN_PRESET_AUTO) {
            settings_set_clean_preset(&s->clean, cell);
            saved(a);
        }
        break;
    case PC_MAINS:
        s->clean.hum_hz = cell == 1 ? 50 : cell == 2 ? 60 : 0;
        saved(a);
        break;
    case PC_TRIM:
        s->split.trim = cell == 1;
        saved(a);
        break;
    case PC_ONENOTE:
        s->split.one_note = cell == 1;
        saved(a);
        break;
    case PC_LIVE:
        record_set_live_text(a, cell == 1);
        break;
    case PC_AFTER:
        s->tr_after_save = cell == 1;
        saved(a);
        break;
    case PC_THREADS: {
        int v[8], n = prefs_thread_choices(v, 8);
        if (cell >= 0 && cell < n) s->tr_threads = v[cell];
        saved(a);
        break;
    }
    case PC_UNSURE:
        if (cell >= 0 && cell < COUNT(UNSURE)) s->unsure_pct = UNSURE[cell];
        saved(a);
        break;
    case PC_GPU:
        s->gpu_off = cell == 1;
        saved(a);
        break;
    case PC_CMAP:
        if (cell >= 0 && cell < SPEC_CMAPS) s->spec_cmap = cell;
        saved(a);
        break;
    case PC_RANGE:
        if (cell >= 0 && cell < COUNT(RANGE_DB)) s->spec_range_db = RANGE_DB[cell];
        saved(a);
        break;
    case PC_VIEW_REVIEW:
        if (cell >= SET_VIEW_WAVE && cell <= SET_VIEW_BOTH) s->view_review = cell;
        saved(a);
        break;
    case PC_VIEW_LIBRARY:
        if (cell >= SET_VIEW_WAVE && cell <= SET_VIEW_BOTH) s->view_library = cell;
        saved(a);
        break;
    case PC_AUTOSAVE:
        s->rec_autosave = cell == 1;
        saved(a);
        break;
    case PC_NOTIFY:
        s->notify = cell == 1;
        saved(a);
        break;
    case PC_ASK_DELETE:
        s->ask_delete = cell == 1;
        saved(a);
        break;
    case PC_EXPORT_FORMAT:
        if (cell >= 0 && cell < store_count()) s->export_format = store_codec_at(cell)->format;
        saved(a);
        break;
    case PC_EXPORT_VALUE: {
        const store_codec *c = store_codec_of(s->export_format);
        if (c && cell >= 0 && cell < c->n) s->export_value[c->format] = c->values[cell];
        saved(a);
        break;
    }
    case PC_EXPORT_TEXT: {
        int *t = cell == 0 ? &s->export_txt : cell == 1 ? &s->export_srt : cell == 2 ? &s->export_vtt : NULL;
        if (t) *t = !*t;
        saved(a);
        break;
    }
    case PC_EXPORT_DOC:
        if (cell >= 0 && cell < TEXTOUT_DOC_COUNT) s->export_doc = cell;
        saved(a);
        break;
    case PC_EXPORT_PROPOSED:
        s->export_proposed = cell == 1;
        saved(a);
        break;
    case PC_EXPORT_ASK:
        if (cell == 0 && !s->export_dir[0]) {           /* greyed: there is no folder to go to */
            app_notice(a, K_ORANGE, 5000, "choose an export folder first: until then it asks each time");
            break;
        }
        s->export_ask = cell == 1;
        saved(a);
        break;
    case PC_DOCK_AUTO:
        if ((s->dock_auto != 0) == (cell == 1)) break;
        s->dock_auto = cell == 1;
        saved(a);
        if (s->dock_auto) app_dock_search(a);           /* it looks now */
        else if (!a->dock_asked) app_dock_restart(a);   /* and stops looking (one connected stays until restart) */
        break;
    case PC_DOCK_HEAR:
        if (cell >= 0 && cell < COUNT(HEAR_S)) s->dock_hear_s = HEAR_S[cell];
        saved(a);
        break;
    case PC_DOCK_MARGIN:
        if (cell >= 0 && cell < COUNT(MARGIN_PCT)) s->dock_margin_pct = MARGIN_PCT[cell];
        saved(a);
        break;
    case PC_DOCK_MARGIN_MIN:
        if (cell >= 0 && cell < COUNT(MARGIN_MIN_S)) s->dock_margin_min_s = MARGIN_MIN_S[cell];
        saved(a);
        break;
    case PC_BACKUP_AUTO:
        if (cell >= SET_BACKUP_OFF && cell <= SET_BACKUP_DAILY) s->backup_auto = cell;
        a->care.next_auto = 0;                          /* daily: looked at now */
        saved(a);
        break;
    case PC_BACKUP_KEEP:
        if (cell >= 0 && cell < COUNT(KEEP_N)) s->backup_keep = KEEP_N[cell];
        saved(a);
        break;
    case PC_BACKUP_AUDIO:
        s->backup_audio = cell == 1;
        saved(a);
        break;
    case PC_SAVE_FORMAT:
        if (app_recording_refuses(a, "the format stays")) break;     /* greyed while recording */
        if (cell >= 0 && cell < store_count()) app_set_save_format(a, store_codec_at(cell)->format);
        break;
    case PC_SAVE_VALUE: {
        const store_codec *c = store_codec_of(s->save_format);
        if (c && cell >= 0 && cell < c->n) app_set_save_value(a, c->format, c->values[cell]);
        break;
    }
    case PC_SAVE_KEEP:
        app_set_save_keep_full(a, cell == 1);
        break;
    default:
        break;
    }
}

/* the split's starting values on their knobs (as Review's: the same steps) */
static void knob(app *a, int which, float v, int reset)
{
    split_start *st = &a->set.split, d;
    split_start_default(&d);
    if (v < 0) v = 0;
    if (v > 1) v = 1;
    if (which == PK_PAUSE) st->pause_s = reset ? d.pause_s : 0.5 + round(v * 19) * 0.5;
    else if (which == PK_QUIET) st->quiet_db = reset ? d.quiet_db : -(60 - round(v * 25) * 2);
    else if (which == PK_SHORTEST) st->shortest_s = reset ? d.shortest_s : round(v * 30);
    else return;
    app_save_settings(a);
}

/* Change folder, unless the library cannot change now. */
static void change_folder(app *a)
{
    const char *why = app_library_locked(a);
    if (why) app_notice(a, K_ORANGE, 8000, "the library folder stays: %s", why);
    else app_choose_library(a);
}

/* A Reset key asks once ("Reset? Click again"), then resets. */
static void reset_key(app *a, int which)
{
    Uint64 now = SDL_GetTicks();
    if (which != 2 && app_recording_refuses(a, "the settings stay")) {
        a->pref_confirm = 0;
        return;
    }
    if (a->pref_confirm != which + 1 || now >= a->pref_confirm_until) {
        a->pref_confirm = which + 1;
        a->pref_confirm_until = now + 5000;
        app_wake_in(a, 5001);
        return;
    }
    a->pref_confirm = 0;
    if (which == 0) app_reset_split_clean(a);
    else if (which == 1) app_reset_all(a);
    else app_reset_layout(a);
}

static void notices_path(char *out, size_t cap)
{
    const char *base = SDL_GetBasePath();
    tc_resource(base ? base : "", "THIRD-PARTY-NOTICES.txt", 0, out, cap);
}

/* The parts THIRD-PARTY-NOTICES.txt names: the line after each rule of '=', cut at its first ';' into
 * what it is and its licence. Read once. */
#define NOTICES_MAX 24
typedef struct {
    int n;
    char what[NOTICES_MAX][96], lic[NOTICES_MAX][96];
} notice_list;

static const notice_list *notices(const char *path)
{
    static notice_list l;
    static int done;
    if (done) return &l;
    done = 1;
    FILE *f = tc_fopen(path, "rb");
    if (!f) return &l;
    char line[512];
    int state = 0;                      /* 1: after a part's first rule, 2: its title read, its second rule next */
    while (fgets(line, sizeof line, f) && l.n < NOTICES_MAX) {
        size_t n = strlen(line);
        while (n && (line[n - 1] == '\n' || line[n - 1] == '\r')) line[--n] = 0;
        if (n >= 20 && strspn(line, "=") == n) {
            state = state == 2 ? 0 : 1;
            continue;
        }
        if (state != 1 || !n) continue;
        state = 2;
        char *semi = strchr(line, ';');
        if (semi) *semi = 0;
        /* "SDL 3.4.22 (Simple DirectMedia Layer), linked into the program": the name up to the comma */
        char *comma = strstr(line, "), ");
        if (comma) comma[1] = 0;
        else if ((comma = strstr(line, ", ")) != NULL) *comma = 0;
        int open = 0;
        for (const char *c = line; *c; c++) open += *c == '(' ? 1 : *c == ')' ? -1 : 0;
        snprintf(l.what[l.n], sizeof l.what[0], "%s%s", line, open > 0 ? ")" : "");
        if (!strncmp(l.what[l.n], "SDL ", 4) && l.what[l.n][4] >= '0' && l.what[l.n][4] <= '9') {
            /* the SDL the program runs with (a system one may be another than the one in the file) */
            int v = SDL_GetVersion();
            const char *rest = strchr(l.what[l.n] + 4, ' ');
            char was[96];
            snprintf(was, sizeof was, "%s", rest ? rest : "");
            snprintf(l.what[l.n], sizeof l.what[0], "SDL %d.%d.%d%.60s", SDL_VERSIONNUM_MAJOR(v), SDL_VERSIONNUM_MINOR(v),
                     SDL_VERSIONNUM_MICRO(v), was);
        }
        const char *lic = semi ? semi + 1 : "";
        while (*lic == ' ') lic++;
        snprintf(l.lic[l.n], sizeof l.lic[0], "%s", lic);
        l.n++;
    }
    fclose(f);
    return &l;
}

static void act(app *a, int which)
{
    if (which == PA_NOTICES) {
        char p[1200];
        notices_path(p, sizeof p);
        if (!SDL_GetPathInfo(p, NULL)) app_notice(a, K_ORANGE, 6000, "THIRD-PARTY-NOTICES.txt is not beside the program");
        else app_open_path(a, p);
    } else if (which == PA_SETTINGS_FILE) {
        app_open_path(a, a->settings_path);
    } else if (which == PA_EXPORT_DIR) {
        app_choose_export_dir(a);
    } else if (which == PA_EXPORT_DIR_CLEAR) {
        app_set_export_dir(a, "");
    } else if (which == PA_NAME_DEFAULT) {
        name_end(a, 0);
        snprintf(a->set.export_name, sizeof a->set.export_name, "%s", TEXTOUT_PATTERN_DEFAULT);
        app_save_settings(a);
    } else if (which == PA_DOCK_CONNECT) {
        if (app_dock_search(a) == 0) app_notice(a, K_TEXT, 4000, "looking for the dock");
    } else if (which == PA_LIST_PORTS) {
        a->pref_ports_state = 0;                        /* listed again at the next frame */
    } else if (which == PA_BACKUP) {
        if (care_backup(a, a->set.backup_audio) == 0) app_notice(a, K_TEXT, 4000, "backing up the library" ELLIPSIS);
    } else if (which == PA_UPDATE) {
        app_update_key(a);
    } else if (which == PA_UPDATE_PAGE) {
        app_update_page(a);
    } else if (which == PA_CHECK) {
        if (care_check(a) == 0) app_notice(a, K_TEXT, 4000, "checking the library" ELLIPSIS);
    } else if (which == PA_OPEN_BACKUPS) {
        char p[1100];
        snprintf(p, sizeof p, "%s/" LIBCARE_DIR, a->root);
        if (tc_mkdir(p) == 0) app_open_path(a, p);
    }
}

/* ---- the name pattern ---- */

/* the pattern being typed, and the one it had when typing began (Esc, or nothing typed, puts it back) */
typedef struct {
    textfield t;
    char old[sizeof ((settings *)0)->export_name];
} name_edit;

static textfield *name_tf(const app *a) { return a->pref_name ? &((name_edit *)a->pref_name)->t : NULL; }
void prefs_closed(app *a) { name_end(a, 1); }
int prefs_editing(const app *a) { return a->pref_name != NULL; }

static void name_begin(app *a)
{
    if (a->pref_name) return;
    name_edit *n = calloc(1, sizeof *n);
    if (!n) return;
    tf_init(&n->t);
    tf_set(&n->t, a->set.export_name);
    snprintf(n->old, sizeof n->old, "%s", a->set.export_name);
    a->pref_name = n;
    app_text_input(a, 1);
}

static int blank(const char *v)
{
    while (*v == ' ') v++;
    return !*v;
}

/* The pattern typed: kept as it is (keep), or put back as it was before typing (Esc).
 * Typed away to nothing, the one from before stays too. Ends the typing. */
static void name_end(app *a, int keep)
{
    name_edit *n = a->pref_name;
    if (!n) return;
    const char *v = n->t.s ? n->t.s : "";
    if (!keep || blank(v) || strlen(v) >= sizeof a->set.export_name) {
        if (strcmp(a->set.export_name, n->old)) {
            snprintf(a->set.export_name, sizeof a->set.export_name, "%s", n->old);
            app_save_settings(a);
        }
    }
    tf_free(&n->t);
    free(n);
    a->pref_name = NULL;
    app_text_input(a, 0);
}

/* What was typed, kept at once when there is something in it. */
static void name_typed(app *a)
{
    textfield *t = name_tf(a);
    if (!t) return;
    const char *v = t->s ? t->s : "";
    if (blank(v) || strlen(v) >= sizeof a->set.export_name) return;     /* empty: the last good one stays */
    snprintf(a->set.export_name, sizeof a->set.export_name, "%s", v);
    app_save_settings(a);
}

void prefs_name_preview(const app *a, char *out, size_t cap)
{
    const store_codec *c = store_codec_of(a->set.export_format);
    textout_fields f = { 2, 2, "Second: draft", "Tape 01", 'A', 1766563200 /* 24 dec 2025 */, 222 };
    char name[160];
    textout_name(a->set.export_name, &f, name, sizeof name);
    snprintf(out, cap, "%s%s", name, c ? c->ext : ".wav");
}

/* ---- the dock's ports, listed by name in a job (none is opened) ---- */

typedef struct {
    char ports[16][256];
    int n;
} port_job;

static void ports_run(void *d)
{
    port_job *j = d;
    j->n = (int)serial_list_ports(NULL, j->ports, 16);
}

static void ports_done(void *ctx, void *d)
{
    app *a = ctx;
    port_job *j = d;
    if (a) {
        memcpy(a->pref_ports, j->ports, sizeof a->pref_ports);
        a->pref_n_ports = j->n;
        a->pref_ports_state = 2;
    }
    free(j);
}

static void ports_list(app *a)
{
    if (a->pref_ports_state != 0) return;
    port_job *j = calloc(1, sizeof *j);
    if (!j) return;
    a->pref_ports_state = 1;
    if (!jobs_submit(a->jobs, ports_run, ports_done, j)) a->pref_ports_state = 0;
}

/* ---- the graphics card ---- */

/* What speech to text runs on, beside the setting. */
static void gpu_readout(app *a, char *out, size_t cap)
{
    if (speech_cannot()) {
        snprintf(out, cap, "not used: speech to text cannot run here");
        return;
    }
    if (a->set.gpu_off) {
        snprintf(out, cap, "the processor");
        return;
    }
    char name[200];
    app_gpu_find(a);
    int st = speech_gpu_peek(name, sizeof name);
    switch (st) {
    case SPEECH_GPU_FOUND: snprintf(out, cap, "GPU: %.150s", name); break;
    case SPEECH_GPU_NONE: snprintf(out, cap, "none found: the processor"); break;
    case SPEECH_GPU_NOT_BUILT: snprintf(out, cap, "not in this build: the processor"); break;
    case SPEECH_GPU_NOT_LOOKED: snprintf(out, cap, "looked for when Tapes starts again: the processor until then"); break;
    case SPEECH_GPU_FAILED: snprintf(out, cap, "%.100s failed: the processor until Tapes starts again", name); break;
    default: snprintf(out, cap, "looking for it" ELLIPSIS); break;
    }
}

/* ---- layout ---- */

#define SIDE_W 172              /* the side bar */
#define NARROW_W 700            /* a dialog narrower than this has the sections in a drop-down */
#define HEAD_H 44               /* the section's title */
#define FOOT_H 26               /* the last message */
#define PAD 18
#define ROW_GAP 12

typedef struct {
    app *a;
    ui *u;
    float x, w;                 /* the column */
    float y;                    /* the next row's top */
    float lab;                  /* the label column (0: labels above their controls) */
    float cx, cw, cy;           /* the current row's control area */
    float rowh;
    int groups;                 /* groups so far (the first has no room above it) */
} pf;

static ui_font f_note(void) { return ui_f(T_SANS, 11); }
static ui_font f_mono(float px) { return ui_f(T_MONO, px); }

/* A group: its title as a label, a hairline, and (meta) a reading at the right. */
static void pf_group(pf *p, const char *title, const char *meta)
{
    ui *u = p->u;
    if (p->groups++) p->y += 4;
    ui_label(u, p->x, p->y + 7, title, UK(u, K_HEAD));
    if (meta && *meta) {
        float lw = ui_label_w(u, title) + 16;
        ui_font m = f_note();
        char cut[160];
        snprintf(cut, sizeof cut, "%s", meta);
        float mw = p->w - lw;
        if (mw > 30) {
            float tw = ui_str_w(u, m, cut);
            if (tw > mw) ui_str_fit(u, m, p->x + lw, p->y + 7, mw, cut, UK(u, K_DIM));
            else ui_str_r(u, m, p->x + p->w, p->y + 7, cut, UK(u, K_DIM));
        }
    }
    ui_rect(u, p->x, p->y + 17, p->w, 1, UK(u, K_ROWLINE));
    p->y += 17 + 10;
}

/* Starts a row with its label and a note under it (at most three lines) beside (or above) a control
 * h high; the control goes in p->cx, p->cy, p->cw. */
static void pf_row(pf *p, const char *label, const char *note, float h)
{
    ui *u = p->u;
    ui_font b = ui_body(u), nf = f_note();
    float lw = p->lab ? p->lab - 14 : p->w;
    ui_span sp[4];
    int nl = note && *note ? ui_wrap(u, nf, note, lw, sp, 4) : 0;
    if (nl > 3) nl = 3;
    if (p->lab) {
        float lcy = p->y + fminf(h, 30) / 2;
        ui_str_fit(u, b, p->x, lcy, lw, label, UK(u, K_TEXT));
        for (int k = 0; k < nl; k++) {
            float ny = lcy + 15 + k * 14;
            if (k == nl - 1 && nl == 3) ui_str_fit(u, nf, p->x, ny, lw, note + sp[k].start, UK(u, K_DIM));
            else ui_strn(u, nf, p->x, ny, note + sp[k].start, sp[k].len, UK(u, K_DIM));
        }
        p->cx = p->x + p->lab;
        p->cw = p->w - p->lab;
        p->cy = p->y;
        float lh = fminf(h, 30) / 2 + 8 + nl * 14 + (nl ? 2 : 0);
        p->rowh = fmaxf(h, lh);
    } else {
        ui_str_fit(u, b, p->x, p->y + 8, p->w, label, UK(u, K_TEXT));
        for (int k = 0; k < nl; k++) {
            float ny = p->y + 8 + 15 + k * 14;
            if (k == nl - 1 && nl == 3) ui_str_fit(u, nf, p->x, ny, lw, note + sp[k].start, UK(u, K_DIM));
            else ui_strn(u, nf, p->x, ny, note + sp[k].start, sp[k].len, UK(u, K_DIM));
        }
        float top = 16 + nl * 14 + 6;
        p->cx = p->x;
        p->cw = p->w;
        p->cy = p->y + top;
        p->rowh = top + h;
    }
}

static void pf_next(pf *p) { p->y += p->rowh + ROW_GAP; }

/* A choice in the row: a segmented control as wide as its cells need (at least min_w), the room left
 * at its right for a reading. Returns its right edge. */
static float pf_seg(pf *p, const char *const *cells, int n, int sel, int dim, int ctl, float min_w, const char *tip)
{
    ui *u = p->u;
    float w = fmaxf(min_w, ui_seg_w(u, cells, n, 13));
    if (w > p->cw) w = p->cw;
    ui_seg(u, p->cx, p->cy, w, 28, cells, n, sel, dim, HIT_PREF_PICK + ctl);
    if (tip) {
        /* every cell's hit box gets the tooltip */
        for (int i = u->n_hits - 1, k = 0; i >= 0 && k < n; i--)
            if (u->hits[i].id == HIT_PREF_PICK + ctl) {
                u->hits[i].tip = tip;
                k++;
            }
    }
    return p->cx + w;
}

static void pf_seg_row(pf *p, const char *label, const char *note, const char *const *cells, int n, int sel,
                       int dim, int ctl, const char *reading)
{
    pf_row(p, label, note, 28);
    float r = pf_seg(p, cells, n, sel, dim, ctl, 0, NULL);
    if (reading && *reading) {
        ui *u = p->u;
        ui_font b = ui_body(u);
        float room = p->cx + p->cw - r - 12;
        if (ui_str_w(u, b, reading) <= room) {
            ui_str(u, b, r + 12, p->cy + 14, reading, UK(u, K_DIM));
        } else {                        /* under it, on more lines if it needs them */
            ui_font mf = f_mono(10.5f);
            ui_span sp[3];
            int nl = ui_wrap(u, mf, reading, p->cw, sp, 3);
            if (nl < 1) nl = 1;
            for (int k = 0; k < nl; k++) {
                float ly = p->cy + 28 + 10 + k * 14;
                if (k == nl - 1) ui_str_fit(u, mf, p->cx, ly, p->cw, reading + sp[k].start, UK(u, K_DIM));
                else ui_strn(u, mf, p->cx, ly, reading + sp[k].start, sp[k].len, UK(u, K_DIM));
            }
            p->rowh = fmaxf(p->rowh, p->cy - p->y + 28 + 18 + (nl - 1) * 14);
        }
    }
    pf_next(p);
}

/* A folder as a readout: shortened as the Library shows it, the whole path in its tooltip. */
static void folder_readout(app *a, float x, float cy, float w, const char *path, int arg)
{
    ui *u = &a->ui;
    ui_font m = f_mono(11);
    char shown[1100], mid[1100];
    fmt_folder(shown, sizeof shown, path);
    fmt_middle(mid, sizeof mid, shown, (int)(w / fmaxf(1, ui_str_w(u, m, "M"))));
    float tw = ui_str_fit(u, m, x, cy, w, mid, UK(u, K_TEXT));
    ui_hit(u, x, cy - 10, fmaxf(tw, 1), 20, HIT_PREF_INFO, arg);
    ui_tip(u, path);
}

static int menu_up(app *a, float y, float h) { return y + h + 220 > a->lh && y > a->lh / 2; }

/* ---- the sections ---- */

static void draw_general(pf *p)
{
    app *a = p->a;
    ui *u = p->u;
    pf_group(p, "Look", NULL);
    /* the styles, each with a small picture of it */
    pf_row(p, "Style", "The colours and the shape of the keys; the arrow keys go through them here", STYLE_COUNT * 40);
    ui_font nf = ui_f(T_SEMI, 13);
    float sw = fminf(p->cw, 360);
    for (int i = 0; i < STYLE_COUNT; i++) {
        const ui_theme *t = theme_get(i);
        int on = i == a->set.style;
        float ry = p->cy + i * 40, rx = p->cx;
        int hov = ui_hover(u, rx, ry + 2, sw, 36);
        if (on || hov) ui_rrect(u, rx, ry + 2, sw, 36, u->t->r_field, on ? UK(u, K_KEY) : UK(u, K_WELLHOVER));
        float sx = rx + 8, sy = ry + 7;
        ui_box(u, sx, sy, 46, 26, 3, t->swatch[0], UK(u, K_EDGE));
        ui_rrect(u, sx + 5, sy + 5, 24, 16, 2, t->swatch[1]);
        ui_rrect(u, sx + 33, sy + 7, 8, 12, 2, t->swatch[2]);
        ui_str_fit(u, nf, sx + 58, ry + 20, sw - 58 - 34, t->name, on ? UK(u, K_ACCENT) : UK(u, K_TEXT));
        ui_led(u, rx + sw - 18, ry + 20, on, UK(u, K_ACCENT), 1);
        ui_hit(u, rx, ry + 2, sw, 36, HIT_PREF_STYLE, i);
    }
    pf_next(p);
    static const char *const sizes[3] = { "Normal", "Bigger", "Biggest" };
    int nofit = 0;                      /* a size too big for this screen is shown dimmed */
    for (int i = 0; i < 3; i++)
        if (!app_size_fits(a, i)) nofit |= 1 << i;
    pf_row(p, "Size", "Also " UI_CMD " +, " UI_CMD " " MINUS " and " UI_CMD " 0 anywhere", 28);
    ui_seg(u, p->cx, p->cy, fminf(p->cw, 300), 28, sizes, 3, a->set.size, nofit, HIT_PREF_SIZE);
    pf_next(p);

    pf_group(p, "Time and motion", NULL);
    static const char *const tf[2] = { "62:03", "1:02:03" };
    char ex[64], t1[16];
    fmt_mmss(t1, sizeof t1, 3723);
    snprintf(ex, sizeof ex, "62 min 3 s reads %s", t1);
    pf_seg_row(p, "Lengths past an hour", "Minutes and seconds, or hours as well", tf, 2,
               a->set.time_fmt == SET_TIME_HMS, 0, PC_TIME, ex);
    pf_seg_row(p, "Reduce motion", "The jog wheel does not turn as a note plays, the reels stand still, nothing runs",
               OFF_ON, 2, a->set.reduce_motion != 0, 0, PC_MOTION, NULL);

    pf_group(p, "Notifications", NULL);
    pf_seg_row(p, "Notifications", "From the system, whatever window is in front: a side is done, a copy ended, something needs you",
               OFF_ON, 2, a->set.notify != 0, 0, PC_NOTIFY, NULL);
}

static void draw_audio(pf *p)
{
    app *a = p->a;
    ui *u = p->u;
    int rec = app_recording(a);
    char line[200], sz[32];

    pf_group(p, "Input", a->input_ok ? "" : a->input_missing[0] ? "not plugged in" : "no input");
    pf_row(p, "Recording device", "The same as Input on Record", 30);
    char in[300];
    input_value(a, in, sizeof in);
    ui_dd(u, p->cx, p->cy, fminf(p->cw, 420), 30, "Input", in, rec ? 0 : HIT_PREF_DD, PD_INPUT);
    if (!rec) ui_tip(u, "The sound input the recorder's EAR is plugged into; remembered");
    pf_next(p);
    static const char *const ch[REC_CH_COUNT] = { "Auto", "Left", "Right", "Both" };
    pf_seg_row(p, "Channel", "Of a stereo input: Auto takes the side with the sound; Both mixes them", ch, REC_CH_COUNT,
               a->set.rec_channel, rec ? -1 : 0, PC_CHANNEL, NULL);
    pf_row(p, "Recording quality", "New original recordings", 28);
    static const char *const bits[2] = { "24 bit", "16 bit" };
    float sw = fminf(180, p->cw);
    ui_seg(u, p->cx, p->cy, sw, 28, bits, 2, a->set.rec_bits == 16, rec ? -1 : 0, HIT_PREF_BITS);
    fmt_size(sz, sizeof sz, (int64_t)REC_RATE * (a->set.rec_bits == 16 ? 2 : 3) * 30 * 60);
    snprintf(line, sizeof line, "30 minutes: about %s", sz);
    if (p->cw - sw > 80) ui_str_fit(u, ui_body(u), p->cx + sw + 12, p->cy + 14, p->cw - sw - 12, line, UK(u, K_DIM));
    pf_next(p);

    pf_group(p, "While recording", NULL);
    static const char *const when[3] = { "Off", "Recording", "Always" };
    pf_seg_row(p, "Listen", "Hear the input through the speakers (M on Record goes round)", when, 3,
               a->set.rec_speakers, 0, PC_LISTEN, NULL);
    pf_seg_row(p, "Stop at the end", "Ends the side by itself after the silence below", OFF_ON, 2,
               a->set.rec_autostop != 0, rec ? -1 : 0, PC_AUTOSTOP, NULL);
    char cells[8][16];
    const char *cp[8];
    int sel, n = value_cells(AUTOSTOP_S, COUNT(AUTOSTOP_S), a->set.rec_autostop_s, "%d s", cells, &sel);
    for (int i = 0; i < n; i++) cp[i] = cells[i];
    pf_seg_row(p, "Silence that ends a side", "Quieter than " MINUS "50 dB this long, after the first sound", cp, n, sel,
               rec || !a->set.rec_autostop ? -1 : 0, PC_AUTOSTOP_S, NULL);
    pf_seg_row(p, "Save by itself", "A side that ended by itself is split, cleaned and saved without Review; what looks odd waits there",
               OFF_ON, 2, a->set.rec_autosave != 0, a->set.rec_autostop ? 0 : -1, PC_AUTOSAVE, NULL);
    pf_seg_row(p, "Start with the sound", "Recording begins when the sound does", OFF_ON, 2, a->set.rec_wait != 0,
               rec ? -1 : 0, PC_WAIT, NULL);
    n = value_cells(DISK_MIN, COUNT(DISK_MIN), a->set.disk_warn_min, "%d min", cells, &sel);
    for (int i = 0; i < n; i++) cp[i] = cells[i];
    app_free_text(a, line, sizeof line);
    pf_seg_row(p, "Low disk warning", "Says so when the disk holds less recording than this; at one minute the side ends",
               cp, n, sel, 0, PC_DISKWARN, line);

    pf_group(p, "Playback", NULL);
    pf_row(p, "Play through", "The library, Review and listening while recording", 30);
    char out[256];
    output_value(a, out, sizeof out);
    ui_dd(u, p->cx, p->cy, fminf(p->cw, 420), 30, "Play through", out, HIT_PREF_OUTPUT, 0);
    ui_tip(u, "The speakers or headphones the notes play on; remembered");
    pf_next(p);
}

/* What the Clean starting values do, as a line of readings. */
static void clean_summary(const app *a, char *out, size_t cap)
{
    const clean_start *c = &a->set.clean;
    if (c->auto_on) {
        snprintf(out, cap, "each side measured: hiss, hum, rumble, the top and clicks set from it");
        return;
    }
    size_t o = 0;
    out[0] = 0;
#define ADD(...) do { if (o < cap) o += (size_t)snprintf(out + o, cap - o, __VA_ARGS__); } while (0)
    if (c->hiss) ADD("%shiss %d %%", o ? DOT : "", c->strength);
    if (c->hum) {
        if (c->hum_hz) ADD("%shum %d Hz", o ? DOT : "", c->hum_hz);
        else ADD("%shum as found", o ? DOT : "");
    }
    if (c->lowcut) ADD("%slow cut %d Hz", o ? DOT : "", c->lowcut_hz);
    if (c->highcut) ADD("%shigh cut %.1f kHz", o ? DOT : "", c->highcut_hz / 1000.0);
    if (c->click) ADD("%sclicks %d %%", o ? DOT : "", c->click_strength);
    if (c->clarity) ADD("%sclarity +%.1f dB", o ? DOT : "", c->clarity_db);
    if (c->gate) ADD("%sgate %.0f dB", o ? DOT : "", c->gate_db);
    if (c->even) ADD("%svolume %.0f dB", o ? DOT : "", c->level_db);
#undef ADD
    if (!out[0]) snprintf(out, cap, "nothing: the sound as recorded");
}

static void knob_col(pf *p, float cx, float y, float v, int steps, int which, const char *value, const char *label,
                     const char *tip)
{
    ui *u = p->u;
    float size = 38;
    ui_knob_sized(u, cx - size / 2, y, size, v, steps, HIT_PREF_KNOB, which);
    ui_tip(u, tip);
    ui_str_c(u, f_mono(11.5f), cx, y + size + 10, value, UK(u, K_TEXT));
    ui_str_c(u, (ui_font){ T_SEMI, 1, 10.5f, 0.07f }, cx, y + size + 25, label, UK(u, K_DIM));
}

static void draw_clean(pf *p)
{
    app *a = p->a;
    ui *u = p->u;
    int rec = app_recording(a);
    char line[200];

    pf_group(p, "Clean", "\"Keep as starting values\" in Review sets these too");
    int pr = settings_clean_preset(&a->set.clean);
    const char *pc[5] = { "Off", "Light", "Strong", "Auto", "Custom" };
    pf_row(p, "Starting preset", "Auto measures each side; Custom is what was kept from Review by hand", 28);
    float r = pf_seg(p, pc, pr < 0 ? 5 : 4, pr < 0 ? 4 : pr, pr < 0 ? 1 << 4 : 0, PC_PRESET, 0, NULL);
    (void)r;
    pf_next(p);
    static const char *const mains[3] = { "Auto", "50 Hz", "60 Hz" };
    int mh = a->set.clean.hum_hz == 50 ? 1 : a->set.clean.hum_hz == 60 ? 2 : 0;
    pf_seg_row(p, "Mains hum", "Auto: as each side has it; Europe and most of the world 50, the Americas 60", mains, 3,
               mh, 0, PC_MAINS, NULL);
    clean_summary(a, line, sizeof line);
    pf_row(p, "A new side gets", NULL, 18);
    ui_str_fit(u, f_mono(11), p->cx, p->cy + 9, p->cw, line, UK(u, K_TEXT));
    pf_next(p);

    pf_group(p, "Split", "where a new side is cut into notes");
    const split_start *st = &a->set.split;
    pf_row(p, "Starting knobs", "Drag or turn them as in Review; double-click: the factory value", 72);
    float kw = fminf(p->cw, 330), col = kw / 3;
    char v1[16], v2[16], v3[16];
    snprintf(v1, sizeof v1, "%.1f s", st->pause_s);
    snprintf(v2, sizeof v2, "%.0f dB", -st->quiet_db);
    snprintf(v3, sizeof v3, "%.0f s", st->shortest_s);
    knob_col(p, p->cx + col * 0.5f, p->cy, (float)((st->pause_s - 0.5) / 9.5), 19, PK_PAUSE, v1, "Pause",
             "A pause at least this long starts a new note");
    knob_col(p, p->cx + col * 1.5f, p->cy, (float)((60 + st->quiet_db) / 50), 25, PK_QUIET, v2, "Quiet below",
             "Quieter than the speech by this much counts as a pause");
    knob_col(p, p->cx + col * 2.5f, p->cy, (float)(st->shortest_s / 30), 30, PK_SHORTEST, v3, "Shortest",
             "A note shorter than this joins its neighbour");
    pf_next(p);
    pf_seg_row(p, "Trim silence", "At both ends of each note", OFF_ON, 2, st->trim != 0, 0, PC_TRIM, NULL);
    pf_seg_row(p, "One note", "Do not cut: the side stays one note", OFF_ON, 2, st->one_note != 0, 0, PC_ONENOTE, NULL);

    pf_group(p, "Reset", NULL);
    pf_row(p, "Factory values", "Split and Clean as a fresh install starts them", 30);
    int asking = a->pref_confirm == 1;
    ui_key(u, p->cx, p->cy, fminf(p->cw, 220), 30, asking ? "Reset? Click again" : "Reset split and clean",
           asking ? KEY_REC : KEY_PLAIN, rec, HIT_PREF_RESET, 0);
    pf_next(p);
}

/* ---- the model list ---- */

enum { MW_NONE, MW_LIBRARY, MW_PROGRAM, MW_ELSEWHERE };     /* where a model's file is */
#define PREF_ASK_MODEL 100      /* pref_confirm: Delete clicked once for pref_model_ask */
#define MODEL_ROWS 24

typedef struct {
    const mdl_entry *e;         /* NULL: a file not in the catalog */
    char name[256];
    char path[1200];            /* "" not installed */
    int64_t size;               /* the file's, or the catalog's */
    int where;                  /* MW_* */
} model_row;

static int where_of(int dir) { return dir == 0 ? MW_LIBRARY : dir == 1 ? MW_PROGRAM : MW_ELSEWHERE; }

static void row_from(model_row *r, const tr_model *m)
{
    snprintf(r->path, sizeof r->path, "%s", m->path);
    r->size = m->size;
    r->where = where_of(m->dir);
}

/* One row per model of the catalog (in its order: Quick to Most careful), then every other model
 * found, then a file being added that is not in the list yet. */
static int model_rows(app *a, model_row *r, int max)
{
    tr_model *m = NULL;
    int n = 0, k = 0;
    app_model_list(a, &m, &n);
    for (int i = 0; i < mdl_count() && k < max; i++) {
        const mdl_entry *e = mdl_at(i);
        model_row *w = &r[k++];
        memset(w, 0, sizeof *w);
        w->e = e;
        snprintf(w->name, sizeof w->name, "%s", e->file);
        w->size = e->size;
        int best = -1;              /* the library's copy before the program's before one elsewhere */
        for (int j = 0; j < n; j++)
            if (!strcmp(m[j].name, e->file) && (best < 0 || where_of(m[j].dir) < where_of(m[best].dir))) best = j;
        if (best >= 0) row_from(w, &m[best]);
    }
    for (int j = 0; j < n && k < max; j++) {
        int seen = 0;
        for (int i = 0; i < k && !seen; i++) seen = !strcmp(r[i].name, m[j].name);
        if (seen) continue;
        model_row *w = &r[k++];
        memset(w, 0, sizeof *w);
        snprintf(w->name, sizeof w->name, "%s", m[j].name);
        row_from(w, &m[j]);
    }
    free(m);
    mdl_status st;
    models_get_status(a->models, &st);
    if (st.job != MJ_NONE && k < max) {
        int seen = 0;
        for (int i = 0; i < k && !seen; i++) seen = !strcmp(r[i].name, st.file);
        if (!seen) {
            model_row *w = &r[k++];
            memset(w, 0, sizeof *w);
            snprintf(w->name, sizeof w->name, "%s", st.file);
            w->size = st.total;
        }
    }
    return k;
}

static int asking_delete(const app *a, const char *name)
{
    return a->pref_confirm == PREF_ASK_MODEL && !strcmp(a->pref_model_ask, name);
}

/* The list: quality, file (what to know about it under it), size, status, and a key at the right:
 * Download, Cancel, Delete (asking first) or Open download page. */
static void draw_model_list(pf *p)
{
    app *a = p->a;
    ui *u = p->u;
    model_row rows[MODEL_ROWS];
    int n = model_rows(a, rows, MODEL_ROWS);
    mdl_status st;
    models_get_status(a->models, &st);
    char quick_path[1200];              /* the live text's model */
    int quick = app_quality_model(a, Q_QUICK, quick_path, sizeof quick_path);
    float x = p->x, w = p->w;
    int wide = w >= 640;                /* else the quality goes into the line under the file */
    float qw = wide ? 104 : 0, fx = x + qw, fw = wide ? 200 : 176, sw = 62;
    float sx = fx + fw, tx = sx + sw + 16;
    /* the keys' column: as wide as the widest key shown */
    float kw = fmaxf(ui_key_w(u, "Download"), ui_key_w(u, "Delete? Click again"));
    for (int i = 0; i < n; i++) {
        int nc = 0;
        models_last_error(a->models, rows[i].name, &nc);
        if (nc && !rows[i].path[0]) kw = fmaxf(kw, ui_key_w(u, "Open download page"));
    }
    float kx = x + w - kw, tw = kx - 12 - tx;
    ui_font body = ui_body(u), mono = f_mono(11), nf = f_note();
    float y = p->y;
    if (wide) ui_label(u, x, y + 7, "Quality", UK(u, K_DIM));
    ui_label(u, fx, y + 7, "File", UK(u, K_DIM));
    ui_label(u, sx + sw - ui_label_w(u, "Size"), y + 7, "Size", UK(u, K_DIM));
    ui_label(u, tx, y + 7, "Status", UK(u, K_DIM));
    y += 16;
    ui_rect(u, x, y, w, 1, UK(u, K_ROWLINE));
    y += 1;
    for (int i = 0; i < n; i++) {
        const model_row *r = &rows[i];
        const float rh = 38, c1 = y + 13, c2 = y + 28;
        int installed = r->path[0] != 0, in_use = installed && !strcmp(r->path, a->model_path);
        int q = r->e ? r->e->quality : app_quality_of(r->name);
        const char *qn = q >= 0 && q < Q_COUNT ? quality_names[q] : "Other";
        if (in_use) ui_rect(u, x, y, 2, rh, UK(u, K_ACCENT));
        if (wide) {
            ui_led(u, x + 8, c1, installed, UK(u, K_GREEN), 1);
            ui_str_fit(u, body, x + 20, c1, qw - 24, qn, installed ? UK(u, K_TEXT) : UK(u, K_DIM));
        }
        ui_str_fit(u, mono, fx, c1, fw - 8, r->name, installed ? UK(u, K_TEXT) : UK(u, K_DIM));
        /* under the file: what to know about it (and, narrow, its quality first) */
        char note[200];
        const char *about = r->e ? r->e->note : installed ? "not one of the known models" : "";
        snprintf(note, sizeof note, "%s%s%s", wide ? "" : qn, !wide && about[0] ? DOT : "", about);
        int rec = r->e && !strcmp(about, "recommended");
        ui_str_fit(u, nf, fx, c2, tx - fx - 12, note, rec ? UK(u, K_ACCENT) : UK(u, K_DIM));
        char sz[32];
        fmt_size(sz, sizeof sz, r->size > 0 ? r->size : 0);
        ui_str_r(u, mono, sx + sw, c1, r->size > 0 ? sz : "?", UK(u, K_DIM));

        /* the status, a second line under it, and the key */
        char s1[300], s2[120] = "", mbs[64] = "";
        int k1 = K_DIM, kind = KEY_PLAIN, dim = 0;
        const char *key = NULL, *tip = NULL;
        int mine = st.job != MJ_NONE && !strcmp(st.file, r->name), no_curl = 0;
        const char *err = models_last_error(a->models, r->name, &no_curl);
        float frac = -1;
        if (mine) {
            int pct = st.total > 0 ? (int)(st.done * 100 / st.total) : 0;
            frac = st.total > 0 ? (float)((double)st.done / (double)st.total) : 0;
            if (st.job == MJ_DOWNLOAD) {
                /* the megabytes beside the percent, or after the bar where they do not fit there */
                snprintf(mbs, sizeof mbs, "%.0f of %.0f MB", (double)st.done / 1e6, (double)st.total / 1e6);
                snprintf(s1, sizeof s1, "downloading %d %%" DOT "%s", pct, mbs);
                if (ui_str_w(u, nf, s1) <= tw) mbs[0] = 0;
                else snprintf(s1, sizeof s1, "downloading %d %%", pct);
            } else snprintf(s1, sizeof s1, "%s %d %%", st.job == MJ_CHECK ? "checking" ELLIPSIS : "adding" ELLIPSIS, pct);
            k1 = K_ACCENT;
            key = "Cancel";
            tip = "Stops it; what came so far is removed";
        } else if (installed) {
            const char *wh = r->where == MW_PROGRAM ? "comes with Tapes" : r->where == MW_ELSEWHERE ? "chosen file"
                           : "installed";
            int odd = r->e && r->size != r->e->size;
            snprintf(s1, sizeof s1, "%s%s%s", wh, in_use ? DOT "in use" : "", odd ? DOT "not the known size" : "");
            k1 = odd ? K_ORANGE : in_use ? K_ACCENT : K_TEXT;
            double v = app_model_speed(a, r->path);
            if (v > 0) fmt_speed(s2, sizeof s2, v);
            if (quick && !strcmp(r->path, quick_path))
                snprintf(s2 + strlen(s2), sizeof s2 - strlen(s2), "%slive text uses it", s2[0] ? DOT : "");
            if (r->where == MW_LIBRARY) {
                int ask = asking_delete(a, r->name);
                key = ask ? "Delete? Click again" : "Delete";
                kind = ask ? KEY_REC : KEY_PLAIN;
                tip = "Removes the file from the library's models folder";
            }
        } else {
            if (err[0]) {
                snprintf(s1, sizeof s1, "%s", err);
                k1 = K_ORANGE;
            } else {
                int64_t part = models_part_size(a->model_dirs[0], r->name);
                if (part > 0 && r->e)
                    snprintf(s1, sizeof s1, "not installed" DOT "%.0f of %.0f MB here", (double)part / 1e6,
                             (double)r->e->size / 1e6);
                else snprintf(s1, sizeof s1, "not installed");
            }
            if (r->e) {
                key = no_curl ? "Open download page" : "Download";
                dim = speech_cannot() || (!no_curl && st.job != MJ_NONE);   /* of no use; one at a time */
                tip = no_curl ? "Opens the file's page at Hugging Face in the browser; drop the file on the window then"
                              : "From whisper.cpp's models at huggingface.co, checked by its SHA-256: only this and "
                                "Update (About) go online";
            }
        }
        if (tw > 30) {
            ui_str_fit(u, nf, tx, c1, tw, s1, UK(u, k1));
            if (frac >= 0) {
                float mw = mbs[0] ? ui_str_w(u, nf, mbs) + 8 : 0, bw = tw - mw;
                if (bw < 20) {
                    bw = tw;
                    mw = 0;
                }
                ui_rrect(u, tx, c2 - 2, bw, 4, 2, UK(u, K_WELL));
                ui_rrect(u, tx, c2 - 2, fmaxf(4, bw * fminf(frac, 1)), 4, 2, UK(u, K_ACCENT));
                if (mw > 0) ui_str_r(u, nf, tx + tw, c2, mbs, UK(u, K_DIM));
            } else if (s2[0]) {
                ui_str_fit(u, nf, tx, c2, tw, s2, UK(u, K_DIM));
            }
        }
        if (key) {
            ui_key(u, kx, y + 6, kw, 26, key, kind, dim, HIT_PREF_MODEL, i);
            ui_tip(u, tip);
        }
        y += rh;
        ui_rect(u, x, y, w, 1, UK(u, K_ROWLINE));
        y += 1;
    }
    /* what Download does, and the qualities */
    static const char *const say = "Download fetches the file from whisper.cpp's models at Hugging Face and checks "
                                   "its SHA-256: only this and Update (About) go online. Quick has more mistakes, Most "
                                   "careful the fewest; each runs only here.";
    ui_span sp[3];
    int nl = ui_wrap(u, nf, say, w, sp, 3);
    if (nl > 3) nl = 3;
    for (int k = 0; k < nl; k++) ui_strn(u, nf, x, y + 12 + k * 14, say + sp[k].start, sp[k].len, UK(u, K_DIM));
    p->y = y + 12 + nl * 14 + ROW_GAP;
}

static void draw_speech(pf *p)
{
    app *a = p->a;
    ui *u = p->u;
    char line[200];

    pf_group(p, "Models", "whisper.cpp, on this computer");
    if (speech_cannot()) {
        ui_font b = ui_body(u);
        ui_span sp[3];
        snprintf(line, sizeof line, "%s. Everything else in Tapes works.", speech_cannot());
        int nl = ui_wrap(u, b, line, p->w, sp, 3);
        if (nl > 3) nl = 3;
        for (int k = 0; k < nl; k++)
            ui_strn(u, b, p->x, p->y + 8 + k * 16, line + sp[k].start, sp[k].len, UK(u, K_ORANGE));
        p->y += nl * 16 + ROW_GAP;
    }
    draw_model_list(p);
    pf_row(p, "Your own file", "A ggml-*.bin you have already; dropping it on the window does the same", 30);
    ui_key(u, p->cx, p->cy, ui_key_w(u, "Add a model file" ELLIPSIS), 30, "Add a model file" ELLIPSIS, KEY_PLAIN,
           speech_cannot() != NULL,
           HIT_PREF_MODEL_ADD, 0);
    ui_tip(u, "Copied into the models folder; one of the known models is checked by its SHA-256");
    pf_next(p);
    pf_row(p, "Models folder", "Put ggml-*.bin files here", 30);
    float ow = ui_key_w(u, "Open folder"), fw = fminf(p->cw, 460);
    ui_key(u, p->cx + fw - ow, p->cy, ow, 30, "Open folder", KEY_PLAIN, 0, HIT_PREF_MODELS, 0);
    folder_readout(a, p->cx, p->cy + 15, fw - ow - 12, a->model_dirs[0], 1);
    pf_next(p);
    pf_row(p, "Quality", "The model speech to text uses (also beside Text in the Library)", 30);
    ui_dd(u, p->cx, p->cy, fminf(p->cw, 300), 30, "Quality", quality_value(a), HIT_PREF_DD, PD_QUALITY);
    pf_next(p);

    pf_group(p, "Text", NULL);
    pf_row(p, "Language", "What the notes are spoken in; Auto finds out, and can guess wrong on short notes", 30);
    char lang[64];
    lang_value(a, lang, sizeof lang);
    ui_dd(u, p->cx, p->cy, fminf(p->cw, 300), 30, "Language", lang, HIT_PREF_DD, PD_LANG);
    pf_next(p);
    pf_seg_row(p, "Live text while recording", "A draft on Record, with the quick model", OFF_ON, 2,
               a->set.live_text != 0, 0, PC_LIVE, NULL);
    pf_seg_row(p, "Speech to text after saving", "Review: the saved notes get their text", OFF_ON, 2,
               a->set.tr_after_save != 0, 0, PC_AFTER, NULL);
    int tv[8], tn = prefs_thread_choices(tv, 8), tsel = -1;
    char tc[8][16];
    const char *tp[8];
    for (int i = 0; i < tn; i++) {
        if (tv[i] == 0) snprintf(tc[i], 16, "Auto %d", speech_threads());
        else snprintf(tc[i], 16, "%d", tv[i]);
        if (tv[i] == a->set.tr_threads) tsel = i;
        tp[i] = tc[i];
    }
    if (tsel < 0 && tn < 8) {
        snprintf(tc[tn], 16, "%d", a->set.tr_threads);
        tp[tn] = tc[tn];
        tsel = tn++;
    }
    snprintf(line, sizeof line, "%d cores" DOT "%d threads", speech_physical_cores(), speech_logical_cores());
    pf_seg_row(p, "Processor threads", "More is faster up to the cores; fewer leaves room for the rest", tp, tn, tsel,
               0, PC_THREADS, line);
    static const char *const GPU_CELLS[2] = { "Auto", "Off" };
    gpu_readout(a, line, sizeof line);
    pf_seg_row(p, "Use the graphics card (GPU)", "Auto: on the graphics card when one is found; Off: on the processor only",
               GPU_CELLS, 2, a->set.gpu_off != 0, 0, PC_GPU, line);
    char uc[8][16];
    const char *up[8];
    int usel, un = value_cells(UNSURE, COUNT(UNSURE), a->set.unsure_pct, "%d %%", uc, &usel);
    for (int i = 0; i < un; i++) up[i] = uc[i];
    pf_seg_row(p, "Mark words as unsure", "Underlined when whisper was surer than this of none of a word's pieces; for new text",
               up, un, usel, 0, PC_UNSURE, NULL);
}


static void draw_export(pf *p)
{
    app *a = p->a;
    ui *u = p->u;
    const settings *st = &a->set;
    char line[300];
    pf_group(p, "Sound", "what Export (x) in the Library writes for each note");
    const char *fc[8];
    int nf = store_count() < 8 ? store_count() : 8, fsel = 0;
    for (int i = 0; i < nf; i++) {
        fc[i] = store_codec_at(i)->name;
        if (store_codec_at(i)->format == st->export_format) fsel = i;
    }
    const store_codec *c = store_codec_of(st->export_format);
    pf_seg_row(p, "Format", c ? c->info : NULL, fc, nf, fsel, 0, PC_EXPORT_FORMAT, NULL);
    if (c && c->n) {
        const char *vc[STORE_MAX_VALUES];
        int vsel = store_value_index(c, st->export_value[c->format]);
        for (int i = 0; i < c->n; i++) vc[i] = c->labels[i];
        char note[96];
        snprintf(note, sizeof note, "%s%s%s", c->setting, c->unit ? ", " : "", c->unit ? c->unit : "");
        int64_t est = store_estimate(c->format, store_value(c, st->export_value[c->format]), (int64_t)REC_RATE * 60, REC_RATE, 16);
        char sz[32];
        fmt_size(sz, sizeof sz, est);
        snprintf(line, sizeof line, "a minute: about %s", sz);
        pf_seg_row(p, "Quality", note, vc, c->n, vsel, 0, PC_EXPORT_VALUE, line);
    } else {
        char sz[32];
        fmt_size(sz, sizeof sz, (int64_t)REC_RATE * 2 * 60);
        snprintf(line, sizeof line, "16 bit PCM, the note's own rate" DOT "a minute at 48 kHz: about %s", sz);
        pf_row(p, "Quality", NULL, 18);
        ui_str_fit(u, f_mono(11), p->cx, p->cy + 9, p->cw, line, UK(u, K_DIM));
        pf_next(p);
    }

    pf_group(p, "Text", "beside the sound, for notes that have their text");
    pf_row(p, "Files", "Plain text with times; subtitles (SRT, VTT) with each line's start and end", 28);
    {
        static const char *const tl[3] = { "TXT", "SRT", "VTT" };
        static const char *const tn[3] = { "mm:ss  text", "SubRip", "WebVTT" };
        int on[3] = { st->export_txt, st->export_srt, st->export_vtt };
        float x = p->cx;
        for (int i = 0; i < 3; i++) {
            float w = ui_toggle(u, x, p->cy + 14, tl[i], tn[i], on[i], 0, HIT_PREF_PICK + PC_EXPORT_TEXT, i);
            x += w + 22;
            if (x > p->cx + p->cw) break;
        }
    }
    pf_next(p);

    pf_group(p, "Names", NULL);
    pf_row(p, "File name", "{n} number" DOT "{title}" DOT "{tape}" DOT "{side}" DOT "{date}" DOT "{time}" DOT "{length}", 30);
    {
        float dw = ui_key_w(u, "Default"), fw = fminf(p->cw, 460) - dw - 8;
        textfield *t = name_tf(a);
        int focused = t != NULL;
        ui_well(u, p->cx, p->cy, fw, 30, u->t->r_field, focused || ui_hover(u, p->cx, p->cy, fw, 30));
        if (focused) ui_frame(u, p->cx, p->cy, fw, 30, u->t->r_field, UK(u, K_ACCENT));
        if (t) tf_draw(u, t, f_mono(12), p->cx + 8, p->cy + 15, fw - 16, UK(u, K_TEXT), 1);
        else ui_str_fit(u, f_mono(12), p->cx + 8, p->cy + 15, fw - 16, st->export_name, UK(u, K_TEXT));
        ui_hit(u, p->cx, p->cy, fw, 30, HIT_PREF_ACT, PA_NAME_FIELD);
        ui_tip(u, "Click to change it; Enter or a click elsewhere keeps it, Esc puts it back as it was");
        ui_key(u, p->cx + fw + 8, p->cy, dw, 30, "Default", KEY_PLAIN, !strcmp(st->export_name, TEXTOUT_PATTERN_DEFAULT),
               HIT_PREF_ACT, PA_NAME_DEFAULT);
    }
    pf_next(p);
    char pv[220];
    prefs_name_preview(a, pv, sizeof pv);
    pf_row(p, "Example", "The second note, \"Second: draft\" on Tape 01, side A", 18);
    ui_str_fit(u, f_mono(12), p->cx, p->cy + 9, p->cw, pv, UK(u, K_ACCENT));
    {
        /* the texts' names beside it */
        size_t n = strlen(pv);
        const char *dot = strrchr(pv, '.');
        size_t stem = dot ? (size_t)(dot - pv) : n;
        char tx[260] = "";
        size_t o = 0;
        int want[3] = { st->export_txt, st->export_srt, st->export_vtt };
        static const char *const ex[3] = { ".txt", ".srt", ".vtt" };
        for (int i = 0; i < 3; i++)
            if (want[i] && o < sizeof tx) o += (size_t)snprintf(tx + o, sizeof tx - o, "%s%.*s%s", o ? "   " : "", (int)stem, pv, ex[i]);
        if (tx[0]) {
            ui_str_fit(u, f_mono(11), p->cx, p->cy + 26, p->cw, tx, UK(u, K_DIM));
            p->rowh = fmaxf(p->rowh, 34);
        }
    }
    pf_next(p);
    pf_seg_row(p, "Proposed titles", "An untitled note with text: the title its text proposes (greyed in the Library) "
               "in its file names (one document has its own choice, in its dialog)", OFF_ON, 2, st->export_proposed != 0, 0,
               PC_EXPORT_PROPOSED, NULL);

    pf_group(p, "One document", "Export as one document (Shift X, a tape's menu): the rest in its dialog");
    {
        const char *dc[TEXTOUT_DOC_COUNT];
        for (int i = 0; i < TEXTOUT_DOC_COUNT; i++) dc[i] = textout_doc_label(i);
        int dsel = st->export_doc >= 0 && st->export_doc < TEXTOUT_DOC_COUNT ? st->export_doc : 0;
        textout_fields f = { 0, 2, "Tape 01", "Tape 01", 0, 0, 0 };
        char dname[200];
        textout_doc_name(st->export_name, &f, dname, sizeof dname);
        snprintf(line, sizeof line, "a tape: %s%s", dname, textout_doc_ext(dsel));
        pf_seg_row(p, "Format", docdlg_format_about(dsel), dc, TEXTOUT_DOC_COUNT, dsel, 0, PC_EXPORT_DOC, line);
    }

    pf_group(p, "Folder", NULL);
    pf_row(p, "Export folder", st->export_dir[0] ? "Where Export goes" : "None yet: Export asks each time", 30);
    {
        float kw = ui_key_w(u, "Choose folder"), cw2 = ui_key_w(u, "Clear"), fw = fminf(p->cw, 520);
        ui_key(u, p->cx + fw - kw, p->cy, kw, 30, "Choose folder", KEY_PLAIN, 0, HIT_PREF_ACT, PA_EXPORT_DIR);
        ui_key(u, p->cx + fw - kw - 8 - cw2, p->cy, cw2, 30, "Clear", KEY_PLAIN, !st->export_dir[0], HIT_PREF_ACT,
               PA_EXPORT_DIR_CLEAR);
        if (st->export_dir[0]) folder_readout(a, p->cx, p->cy + 15, fw - kw - cw2 - 28, st->export_dir, 30);
        else ui_str(u, f_note(), p->cx, p->cy + 15, DASH, UK(u, K_DIM));
    }
    pf_next(p);
    static const char *const ask[2] = { "Go straight there", "Ask each time" };
    pf_seg_row(p, "Choosing the folder", "Ask each time starts the folder dialog in the export folder", ask, 2,
               st->export_ask != 0, st->export_dir[0] ? 0 : 1, PC_EXPORT_ASK, NULL);
}

static void draw_dock(pf *p)
{
    app *a = p->a;
    ui *u = p->u;
    const settings *st = &a->set;
    char line[300], t1[64];
    dock_status ds;
    memset(&ds, 0, sizeof ds);
    if (a->dock) dock_get(a->dock, &ds);
    ports_list(a);

    pf_group(p, "Link", ds.connected ? "connected" : a->dock_waiting ? "not looking" : "looking");
    pf_row(p, "Status", NULL, 30);
    {
        uint32_t led = ds.connected ? UK(u, K_GREEN) : a->dock_waiting ? UK(u, K_FAINT) : UK(u, K_ORANGE);
        ui_led(u, p->cx + 4, p->cy + 15, 1, led, 1);
        if (ds.connected) snprintf(line, sizeof line, "connected on %s", ds.port);
        else if (a->dock_waiting) snprintf(line, sizeof line, "not looking: Connect automatically is off");
        else snprintf(line, sizeof line, "looking in %s", ds.searched[0] ? ds.searched : "no port");
        float kw = ui_key_w(u, "Connect now"), fw = fminf(p->cw, 520);
        ui_str_fit(u, ui_body(u), p->cx + 18, p->cy + 15, fw - kw - 30, line, UK(u, K_TEXT));
        ui_key(u, p->cx + fw - kw, p->cy, kw, 30, ds.connected ? "Connected" : a->dock_waiting ? "Connect now" : "Search",
               KEY_PLAIN, ds.connected, HIT_PREF_ACT, PA_DOCK_CONNECT);
    }
    pf_next(p);
    /* the readings, read only */
    /* in two columns, or in one where two would cut the values short */
    int cols = fminf(p->cw, 520) >= 2 * 250 ? 2 : 1;
    pf_row(p, "Dock", NULL, (6 / cols) * 18);
    {
        float col = fminf(p->cw, 520) / cols;
        long long ago = ds.connected && ds.connected_ms ? (ds.at_ms - ds.connected_ms) / 1000 : -1;
        if (ago >= 0) snprintf(t1, sizeof t1, "%lld min %lld s", ago / 60, ago % 60);
        else snprintf(t1, sizeof t1, DASH);
        char rv[32], cm[64];
        if (ds.reply_ms >= 0 && ds.connected) snprintf(rv, sizeof rv, "%d ms", ds.reply_ms);
        else snprintf(rv, sizeof rv, DASH);
        /* since the dock was found */
        snprintf(cm, sizeof cm, "%ld sent" DOT "%ld failed", ds.issued_seq - ds.conn_seq, ds.n_failed);
        const char *k[6] = { "Firmware", "Port", "Connected for", "Reply", "Commands", "Last problem" };
        const char *v[6] = { ds.version[0] ? ds.version : DASH, ds.port[0] ? ds.port : DASH, t1, rv, cm,
                             ds.last_error[0] ? ds.last_error : "none" };
        for (int i = 0; i < 6; i++) {
            float x = p->cx + (i % cols) * col, y = p->cy + 9 + (i / cols) * 18;
            float kw = ui_str(u, f_note(), x, y, k[i], UK(u, K_DIM));
            ui_str_fit(u, f_mono(11), x + fmaxf(kw + 8, 92), y, col - fmaxf(kw + 8, 92) - 10, v[i], UK(u, K_TEXT));
        }
    }
    pf_next(p);

    pf_group(p, "Port", NULL);
    pf_row(p, "Serial port", "Auto: the ports that call themselves Tapes; another is tried as well", 30);
    {
        float kw = ui_key_w(u, "List again"), fw = fminf(p->cw, 520);
        char val[300];
        if (a->dock_cli_port[0]) snprintf(val, sizeof val, "%s (--dock-port)", a->dock_cli_port);
        else snprintf(val, sizeof val, "%s", st->dock_port[0] ? st->dock_port : "Auto");
        ui_dd(u, p->cx, p->cy, fw - kw - 8, 30, "Port", val, a->dock_cli_port[0] ? 0 : HIT_PREF_DD, PD_PORT);
        ui_key(u, p->cx + fw - kw, p->cy, kw, 30, "List again", KEY_PLAIN, a->pref_ports_state == 1, HIT_PREF_ACT,
               PA_LIST_PORTS);
    }
    pf_next(p);
    if (a->pref_ports_state == 2)
        snprintf(line, sizeof line, "%d serial port%s here" DOT "listed by name, none opened", a->pref_n_ports,
                 a->pref_n_ports == 1 ? "" : "s");
    else
        snprintf(line, sizeof line, "listing the serial ports" ELLIPSIS);
    pf_row(p, "", NULL, 14);
    ui_str_fit(u, f_note(), p->cx, p->cy + 5, p->cw, line, UK(u, K_DIM));
    p->rowh = 10;
    pf_next(p);
    pf_seg_row(p, "Connect automatically", "Off: only after Search (Dock view) or Connect now", OFF_ON, 2,
               st->dock_auto != 0, 0, PC_DOCK_AUTO, NULL);

    pf_group(p, "Copy whole tape", "when a copy gives up by itself");
    char cells[8][16];
    const char *cp[8];
    int sel, n = value_cells(HEAR_S, COUNT(HEAR_S), st->dock_hear_s, "%d s", cells, &sel);
    for (int i = 0; i < n; i++) cp[i] = cells[i];
    pf_seg_row(p, "No sound after PLAY", "No cassette, a flat battery, a loose cable: the copy stops", cp, n, sel, 0,
               PC_DOCK_HEAR, NULL);
    n = value_cells(MARGIN_PCT, COUNT(MARGIN_PCT), st->dock_margin_pct, "+%d %%", cells, &sel);
    for (int i = 0; i < n; i++) cp[i] = cells[i];
    pf_seg_row(p, "Longer than the side", "A tape a bit longer than it says still fits", cp, n, sel, 0, PC_DOCK_MARGIN,
               NULL);
    n = value_cells(MARGIN_MIN_S, COUNT(MARGIN_MIN_S), st->dock_margin_min_s, "%d s", cells, &sel);
    for (int i = 0; i < n; i++) {
        if (MARGIN_MIN_S[i] == 0 && i < COUNT(MARGIN_MIN_S)) snprintf(cells[i], 16, "none");
        cp[i] = cells[i];
    }
    long long mx = ct_copy_max_ms(30 * 60, st->dock_margin_pct, st->dock_margin_min_s), ms2 = ct_copy_max_ms(15 * 60, st->dock_margin_pct, st->dock_margin_min_s);
    char a1[16], a2[16];
    fmt_mmss(a1, sizeof a1, mx / 1000.0);
    fmt_mmss(a2, sizeof a2, ms2 / 1000.0);
    snprintf(line, sizeof line, "a 30 min side stops by %s at the latest, a 15 min one by %s", a1, a2);
    pf_seg_row(p, "At least", "The margin is never less than this", cp, n, sel, 0, PC_DOCK_MARGIN_MIN, line);
}

/* A stacked bar of what the library takes (audio, database, backups) against the disk, with its key. */
static float storage_bar(pf *p, float x, float y, float w)
{
    app *a = p->a;
    ui *u = p->u;
    const libcare_usage *us = &a->care.use;
    int64_t fb = app_disk_free(a), tb = app_disk_total(a);
    double total = tb > 0 ? (double)tb : (double)(us->audio_bytes + us->db_bytes + us->backup_bytes + (fb > 0 ? fb : 0));
    ui_box(u, x, y, w, 10, 2, UK(u, K_WELL), UK(u, K_EDGE));
    uint32_t col[3] = { UK(u, K_ACCENT), UK(u, K_GREEN), UK(u, K_CURSOR) };
    int64_t part[3] = { us->audio_bytes, us->db_bytes, us->backup_bytes };
    float bx = x + 1;
    if (total > 0) {
        /* the rest of the disk that is used (by other things) in grey, first */
        double other = tb > 0 && fb >= 0 ? (double)(tb - fb - part[0] - part[1] - part[2]) : 0;
        if (other > 0) {
            float ow = (float)((w - 2) * other / total);
            ui_rect(u, bx, y + 1, ow, 8, UK(u, K_FAINT));
            bx += ow;
        }
        for (int i = 0; i < 3; i++) {
            float pw = (float)((w - 2) * part[i] / total);
            if (part[i] > 0 && pw < 2) pw = 2;
            ui_rect(u, bx, y + 1, pw, 8, col[i]);
            bx += pw;
        }
    }
    /* the key: an item that does not fit after the others goes on a line of its own below */
    static const char *const key[4] = { "Sound", "Database", "Backups", "Free" };
    float kx = x, ky = y + 20;
    for (int i = 0; i < 4; i++) {
        char v[48], sz[32];
        int64_t b = i < 3 ? part[i] : fb;
        if (b >= 0) fmt_size(sz, sizeof sz, b);
        else snprintf(sz, sizeof sz, DASH);
        snprintf(v, sizeof v, "%s %s", key[i], sz);
        float tw = ui_str_w(u, f_note(), v);
        if (kx > x && kx + 12 + tw > x + w) {
            kx = x;
            ky += 15;
        }
        if (i < 3) ui_rect(u, kx, ky, 8, 8, col[i]);
        else ui_box(u, kx, ky, 8, 8, 1, UK(u, K_WELL), UK(u, K_EDGE));
        ui_str_fit(u, f_note(), kx + 12, ky + 4, x + w - kx - 12, v, UK(u, K_DIM));
        kx += 12 + tw + 18;
    }
    return ky + 8 - y;
}

static void draw_library(pf *p)
{
    app *a = p->a;
    ui *u = p->u;
    int rec = app_recording(a);
    const settings *st = &a->set;
    app_care *c = &a->care;
    char line[300];
    if (!c->busy && (!c->have_use || SDL_GetTicks() - c->use_at > 30000)) care_usage(a);

    pf_group(p, "Folder", NULL);
    pf_row(p, "Library folder", "The notes, their sound and tapes.db; moving to another starts or opens a library there", 30);
    float kw = ui_key_w(u, "Change folder"), fw = fminf(p->cw, 520);
    ui_key(u, p->cx + fw - kw, p->cy, kw, 30, "Change folder", KEY_PLAIN, rec, HIT_PREF_LIBRARY, 0);
    folder_readout(a, p->cx, p->cy + 15, fw - kw - 12, a->root, 0);
    pf_next(p);
    app_free_text(a, line, sizeof line);
    char meta[96] = "";
    if (c->have_use)
        snprintf(meta, sizeof meta, "%lld sound files" DOT "%lld backups", (long long)c->use.audio_files,
                 (long long)c->use.backups);
    pf_row(p, "Storage", c->have_use ? meta : "measuring" ELLIPSIS, 34);
    p->rowh = fmaxf(p->rowh, p->cy - p->y + 2 + storage_bar(p, p->cx, p->cy + 2, fw) + 4);
    pf_next(p);
    pf_row(p, "", NULL, 14);
    ui_str_fit(u, f_mono(10.5f), p->cx, p->cy + 5, fw, line, UK(u, K_DIM));
    p->rowh = 10;
    pf_next(p);

    pf_group(p, "Backups", "copies of tapes.db in the library's backups folder");
    pf_row(p, "Back up now", "A consistent copy of the database as it is, checked once made", 30);
    {
        int busy = c->busy == CARE_BACKUP;
        float bw = fminf(p->cw, 180);
        ui_key(u, p->cx, p->cy, bw, 30, busy ? "Backing up" ELLIPSIS : "Back up now", KEY_PLAIN, busy || rec, HIT_PREF_ACT,
               PA_BACKUP);
        float ow = ui_key_w(u, "Open folder");
        if (p->cw - bw > ow + 20) ui_key(u, p->cx + fw - ow, p->cy, ow, 30, "Open folder", KEY_PLAIN, 0, HIT_PREF_ACT, PA_OPEN_BACKUPS);
        if (busy) {
            float px = p->cx + bw + 12, pw = fw - bw - ow - 36;
            if (pw > 40) {
                double fr = c->total > 0 ? (double)c->done / (double)c->total : 0;
                if (fr > 1) fr = 1;
                ui_rrect(u, px, p->cy + 12, pw, 6, 3, UK(u, K_WELL));
                ui_rrect(u, px, p->cy + 12, fmaxf(6, (float)(pw * fr)), 6, 3, UK(u, K_ACCENT));
            }
        }
    }
    pf_next(p);
    if (c->last == CARE_BACKUP && c->msg[0]) {
        pf_row(p, "", NULL, 14);
        ui_str_fit(u, f_note(), p->cx, p->cy + 5, p->cw, c->msg, UK(u, c->msg_k));
        p->rowh = 10;
        pf_next(p);
    }
    pf_seg_row(p, "With the sound files", "Back up now and the daily backup copy the audio folder too: as much again",
               OFF_ON, 2, st->backup_audio != 0, 0, PC_BACKUP_AUDIO, NULL);
    static const char *const ba[3] = { "Off", "On quit", "Daily" };
    char newest[96] = "no backup yet";
    if (c->have_use && c->use.newest_backup > 0) {
        char d[32];
        fmt_date(d, sizeof d, c->use.newest_backup);
        snprintf(newest, sizeof newest, "the newest: %s", d);
    }
    pf_seg_row(p, "Automatic backup", "On quit: the database as Tapes closes; daily: once a day while it runs", ba, 3,
               st->backup_auto, 0, PC_BACKUP_AUTO, newest);
    char kc[8][16];
    const char *kp[8];
    int ksel, kn = value_cells(KEEP_N, COUNT(KEEP_N), st->backup_keep, "%d", kc, &ksel);
    for (int i = 0; i < kn; i++) kp[i] = kc[i];
    pf_seg_row(p, "Keep the last", "Older backups go once a new one is made", kp, kn, ksel, 0, PC_BACKUP_KEEP, NULL);

    pf_group(p, "Check", NULL);
    pf_row(p, "Check the library", "The database's own check, and whether every note's sound file is there", 30);
    {
        int busy = c->busy == CARE_CHECK;
        float bw = fminf(p->cw, 180);
        ui_key(u, p->cx, p->cy, bw, 30, busy ? "Checking" ELLIPSIS : "Check library", KEY_PLAIN, busy, HIT_PREF_ACT, PA_CHECK);
    }
    pf_next(p);
    if (c->have_rep) {
        const libcare_report *r = &c->rep;
        int nrows = 3 + r->n_show;
        pf_row(p, "Result", NULL, nrows * 17);
        float y = p->cy + 8;
        char v[220];
        ui_led(u, p->cx + 4, y, 1, r->db_ok ? UK(u, K_GREEN) : UK(u, K_RED), 1);
        snprintf(v, sizeof v, "database: %s", r->db_result);
        ui_str_fit(u, f_note(), p->cx + 16, y, p->cw - 16, v, UK(u, K_TEXT));
        y += 17;
        ui_led(u, p->cx + 4, y, 1, r->missing_originals ? UK(u, K_ORANGE) : UK(u, K_GREEN), 1);
        snprintf(v, sizeof v, "%lld sides: %lld recording%s missing (%lld notes without sound)", (long long)r->sides,
                 (long long)r->missing_originals, r->missing_originals == 1 ? "" : "s", (long long)r->notes_without_sound);
        ui_str_fit(u, f_note(), p->cx + 16, y, p->cw - 16, v, UK(u, K_TEXT));
        y += 17;
        ui_led(u, p->cx + 4, y, 1, r->missing_cleaned ? UK(u, K_ORANGE) : UK(u, K_GREEN), 1);
        snprintf(v, sizeof v, "%lld notes: %lld cleaned cop%s missing", (long long)r->notes, (long long)r->missing_cleaned,
                 r->missing_cleaned == 1 ? "y" : "ies");
        ui_str_fit(u, f_note(), p->cx + 16, y, p->cw - 16, v, UK(u, K_TEXT));
        y += 17;
        for (int i = 0; i < r->n_show; i++, y += 17)
            ui_str_fit(u, f_mono(10.5f), p->cx + 16, y, p->cw - 16, r->show[i], UK(u, K_DIM));
        pf_next(p);
    }

    pf_group(p, "Originals", "the recording of each side, which its notes play from");
    const char *fc[8];
    int nf = store_count() < 8 ? store_count() : 8, fsel = 0;
    for (int i = 0; i < nf; i++) {
        fc[i] = store_codec_at(i)->name;
        if (store_codec_at(i)->format == st->save_format) fsel = i;
    }
    pf_seg_row(p, "Store originals as", "Review's Format; a side's recording stays as long as it has notes",
               fc, nf, fsel, rec ? -1 : 0, PC_SAVE_FORMAT, NULL);
    const store_codec *sc = store_codec_of(st->save_format);
    if (sc && sc->n) {
        const char *vc[STORE_MAX_VALUES];
        for (int i = 0; i < sc->n; i++) vc[i] = sc->labels[i];
        pf_seg_row(p, sc->setting, sc->unit, vc, sc->n, store_value_index(sc, st->save_value[sc->format]), 0, PC_SAVE_VALUE,
                   NULL);
    }
    if (sc && !sc->lossless)
        pf_seg_row(p, "Keep the full-quality copy", "Off: the WAV goes once the smaller copy passed its check", OFF_ON, 2,
                   st->save_keep_full != 0, 0, PC_SAVE_KEEP, NULL);
    else if (sc && sc->format != AF_WAV) {
        pf_row(p, "Keep the full-quality copy", "FLAC is the same sound sample for sample: the WAV goes once that is checked", 18);
        ui_str(u, f_note(), p->cx, p->cy + 9, "not needed", UK(u, K_DIM));
        pf_next(p);
    }
}

/* The spectrogram's colour map as a bar with its dB scale. */
static void cmap_bar(pf *p, float x, float y, float w, float h)
{
    ui *u = p->u;
    const app *a = p->a;
    ui_box(u, x - 1, y - 1, w + 2, h + 2, 0, UK(u, K_EDGE), UK(u, K_EDGE));
    int n = (int)w;
    for (int i = 0; i < n; i++) ui_rect(u, x + i, y, 1.5f, h, spectro_cmap_of(a->set.spec_cmap, (float)i / (n - 1)));
    /* the scale: from the top down the range, in 12 dB steps */
    int range = a->set.spec_range_db;
    ui_font m = f_mono(9.5f);
    for (int d = 0; d <= range; d += 12) {
        float tx = x + w - w * d / range;
        ui_rect(u, tx, y + h + 1, 1, 4, UK(u, K_DIM));
        char t[16];
        if (d == 0) snprintf(t, sizeof t, "top");
        else snprintf(t, sizeof t, MINUS "%d", d);
        if (tx - x > 14 || d == range) ui_str_c(u, m, fminf(fmaxf(tx, x + 10), x + w - 10), y + h + 12, t, UK(u, K_DIM));
    }
}

static void draw_display(pf *p)
{
    app *a = p->a;
    const char *cm[SPEC_CMAPS];
    for (int i = 0; i < SPEC_CMAPS; i++) cm[i] = spectro_cmap_name(i);
    pf_group(p, "Spectrogram", "Review's editor and the Library's Note panel");
    pf_seg_row(p, "Colours", "From the quietest to the loudest", cm, SPEC_CMAPS, a->set.spec_cmap, 0, PC_CMAP, NULL);
    char rc[8][16];
    const char *rp[8];
    int sel, n = value_cells(RANGE_DB, COUNT(RANGE_DB), a->set.spec_range_db, "%d dB", rc, &sel);
    for (int i = 0; i < n; i++) rp[i] = rc[i];
    pf_seg_row(p, "Range", "How far under the loudest the colours reach: less shows less hiss", rp, n, sel, 0, PC_RANGE,
               NULL);
    pf_row(p, "Scale", NULL, 34);
    cmap_bar(p, p->cx, p->cy + 4, fminf(p->cw, 420), 14);
    pf_next(p);

    pf_group(p, "Views", "also the Wave / Spectrum / Both switch on each");
    static const char *const vw[3] = { "Wave", "Spectrum", "Both" };
    pf_seg_row(p, "Review editor", "The side as its sound, its spectrogram or both", vw, 3, a->set.view_review, 0,
               PC_VIEW_REVIEW, NULL);
    pf_seg_row(p, "Library Note panel", "The chosen note the same way", vw, 3, a->set.view_library, 0,
               PC_VIEW_LIBRARY, NULL);
}

static void draw_safety(pf *p)
{
    app *a = p->a;
    ui *u = p->u;
    int rec = app_recording(a);
    pf_group(p, "Deleting", NULL);
    pf_seg_row(p, "Ask before deleting", "Notes and tapes: Delete twice, or Click again in the menu. Off: at once, and it cannot be undone",
               OFF_ON, 2, a->set.ask_delete != 0, 0, PC_ASK_DELETE, NULL);
    pf_group(p, "Reset", "each key asks once");
    pf_row(p, "All settings", "As a fresh install; the library folder and its recent notes stay", 30);
    int asking = a->pref_confirm == 2;
    ui_key(u, p->cx, p->cy, fminf(p->cw, 220), 30, asking ? "Reset? Click again" : "Reset all settings",
           asking ? KEY_REC : KEY_PLAIN, rec, HIT_PREF_RESET, 1);
    pf_next(p);
    pf_row(p, "Panels", "Every view's panels back to their first sizes", 30);
    asking = a->pref_confirm == 3;
    ui_key(u, p->cx, p->cy, fminf(p->cw, 220), 30, asking ? "Reset? Click again" : "Reset layout",
           asking ? KEY_REC : KEY_PLAIN, 0, HIT_PREF_RESET, 2);
    pf_next(p);
}

/* A help row is a key (or a click) rather than a step or a word about a panel. */
static int is_key(const char *k)
{
    static const char *const names[] = { "enter", "space", "del", "esc", "tab", "click", "right", "shift", "ctrl", "cmd",
                                          "wheel", "pinch" };
    int digits = 1;
    for (const char *c = k; *c; c++) digits &= *c >= '0' && *c <= '9';
    if (digits) return 0;               /* a numbered step */
    const char *t = k;
    while (*t) {
        const char *e = strchr(t, ' ');
        size_t n = e ? (size_t)(e - t) : strlen(t);
        int keyish = n <= 2;
        for (size_t i = 0; i < n && !keyish; i++) keyish = !(t[i] >= 'a' && t[i] <= 'z');
        for (int i = 0; i < COUNT(names) && !keyish; i++) keyish = strlen(names[i]) == n && !strncmp(t, names[i], n);
        if (!keyish) return 0;
        t += n;
        while (*t == ' ') t++;
    }
    return 1;
}

/* The rows of one view in a column; returns the height. */
static float key_rows(pf *p, const help_row *r, int n, float x, float y, float w, int draw)
{
    ui *u = p->u;
    ui_font b = f_note(), m = f_mono(11);
    float kw = 74, cy = y;
    for (int i = 0; i < n; i++) {
        if (!is_key(r[i].key)) continue;
        ui_span sp[4];
        int nl = ui_wrap(u, b, r[i].what, w - kw - 8, sp, 4);
        if (nl > 4) nl = 4;
        if (draw) {
            ui_str_fit(u, m, x, cy + 8, kw - 4, r[i].key, UK(u, K_ACCENT));
            for (int k = 0; k < nl; k++)
                ui_strn(u, b, x + kw, cy + 8 + k * 14, r[i].what + sp[k].start, sp[k].len, UK(u, K_TEXT));
        }
        cy += nl * 14 + 5;
    }
    return cy - y;
}

static void draw_keys(pf *p)
{
    app *a = p->a;
    int two = p->w >= 560;
    float cw = two ? (p->w - 24) / 2 : p->w;
    float colx[2] = { p->x, p->x + cw + 24 }, coly[2] = { p->y, p->y };
    /* each view in the shorter column, the keys every view shares last */
    for (int v = 0; v <= a->n_screens; v++) {
        const help_row *r = v < a->n_screens ? a->screens[v]->help : help_common;
        int n = v < a->n_screens ? a->screens[v]->n_help : help_common_n;
        const char *name = v < a->n_screens ? a->screens[v]->name : "Every view";
        int c = two && coly[1] < coly[0] ? 1 : 0;
        pf q = *p;
        q.groups = coly[c] > p->y;
        q.x = colx[c];
        q.w = cw;
        q.y = coly[c];
        pf_group(&q, name, NULL);
        q.y += key_rows(&q, r, n, q.x, q.y, cw, 1) + 6;
        coly[c] = q.y;
    }
    p->y = fmaxf(coly[0], coly[1]);
}

/* The Update key, at the right of the version: Update, Cancel, Restart; with it the way to the download
 * page where an update cannot be done here or did not work. */
static void draw_update_keys(pf *p)
{
    app *a = p->a;
    ui *u = p->u;
    update_status st;
    updater_get(a->up, &st);
    int cannot = updater_cannot(a->up) != NULL;
    float x = p->x + p->w, y = p->y - 5;
    if (!cannot) {
        int busy = st.state == UP_LOOKING || st.state == UP_DOWNLOADING;
        const char *key = st.state == UP_DONE ? "Restart Tapes" : busy ? "Cancel" : st.state == UP_INSTALLING
                        ? "Installing" ELLIPSIS : st.state == UP_FAILED ? "Try again" : "Update";
        float w = ui_key_w(u, key);
        x -= w;
        ui_key(u, x, y, w, 30, key, st.state == UP_DONE ? KEY_GO : KEY_PLAIN, st.state == UP_INSTALLING, HIT_PREF_ACT,
               PA_UPDATE);
        ui_tip(u, st.state == UP_DONE ? "Closes Tapes and opens the new one" : busy ? "Stops it; nothing was changed"
                  : "Looks on GitHub for a newer Tapes; if there is one, downloads, checks and installs it");
        x -= 8;
    }
    if (cannot || st.state == UP_FAILED) {
        float w = ui_key_w(u, "Download page");
        ui_key(u, x - w, y, w, 30, "Download page", KEY_PLAIN, 0, HIT_PREF_ACT, PA_UPDATE_PAGE);
        ui_tip(u, "Opens Tapes' page at GitHub in the browser");
    }
}

/* What it came to, or how far it is, under the version. */
static void draw_update_line(pf *p)
{
    app *a = p->a;
    ui *u = p->u;
    update_status st;
    char s[500];
    int k = K_DIM;
    updater_get(a->up, &st);
    const char *cannot = updater_cannot(a->up);
    if (cannot) snprintf(s, sizeof s, "%s", cannot);
    else switch (st.state) {
    case UP_LOOKING: snprintf(s, sizeof s, "Looking for a newer Tapes" ELLIPSIS); k = K_TEXT; break;
    case UP_CURRENT: snprintf(s, sizeof s, "This is the newest version."); k = K_GREEN; break;
    case UP_DOWNLOADING:
        snprintf(s, sizeof s, "Downloading Tapes %s" DOT "%.0f of %.0f MB", st.version, (double)st.done / 1e6,
                 (double)st.total / 1e6);
        k = K_ACCENT;
        break;
    case UP_INSTALLING: snprintf(s, sizeof s, "Installing Tapes %s" ELLIPSIS, st.version); k = K_ACCENT; break;
    case UP_DONE:
        snprintf(s, sizeof s, "Tapes %s is installed. Restart Tapes to use it.", st.version);
        k = K_GREEN;
        break;
    case UP_FAILED: snprintf(s, sizeof s, "%s", st.msg); k = K_RED; break;
    default:
        snprintf(s, sizeof s, "Update looks on GitHub for a newer Tapes and installs it. Your tapes and settings stay as they are.");
    }
    ui_font f = ui_body(u);
    ui_span sp[3];
    int n = ui_wrap(u, f, s, p->w, sp, 3);
    if (n > 3) n = 3;
    for (int i = 0; i < n; i++) ui_strn(u, f, p->x, p->y + 8 + i * 16, s + sp[i].start, sp[i].len, UK(u, k));
    p->y += n * 16 + 4;
    if (st.state == UP_DOWNLOADING) {
        float w = fminf(p->w, 460), frac = st.total > 0 ? (float)((double)st.done / (double)st.total) : 0;
        ui_rrect(u, p->x, p->y + 2, w, 4, 2, UK(u, K_WELL));
        ui_rrect(u, p->x, p->y + 2, fmaxf(4, w * fminf(frac, 1)), 4, 2, UK(u, K_ACCENT));
        p->y += 8;
    }
    p->y += 8;
}

static void draw_about(pf *p)
{
    app *a = p->a;
    ui *u = p->u;
    char line[300];
    pf_group(p, "Tapes", NULL);
    ui_str(u, ui_f(T_SEMI, 18), p->x, p->y + 10, "Tapes " TAPES_VERSION, UK(u, K_TEXT));
    if (a->up) draw_update_keys(p);
    snprintf(line, sizeof line, "Olympus L400 microcassettes to notes" DOT "speech to text by whisper.cpp %s, %d languages",
             speech_engine_version(), speech_lang_count());
    ui_str_fit(u, f_note(), p->x, p->y + 32, p->w, line, UK(u, K_DIM));
    p->y += 48;
    if (a->up) draw_update_line(p);

    pf_group(p, "On this computer only", NULL);
    ui_led(u, p->x + 4, p->y + 8, 1, UK(u, K_GREEN), 1);
    ui_span sp[4];
    const char *priv = "Everything runs on this computer. Nothing is sent anywhere: no account, no cloud. Recordings, "
                       "text and settings stay in the folders below. Tapes goes online only when you press Download "
                       "(a speech model) or Update.";
    ui_font b = ui_body(u);
    int nl = ui_wrap(u, b, priv, p->w - 20, sp, 4);
    if (nl > 4) nl = 4;
    for (int k = 0; k < nl; k++) ui_strn(u, b, p->x + 18, p->y + 8 + k * 16, priv + sp[k].start, sp[k].len, UK(u, K_TEXT));
    p->y += nl * 16 + 12;

    pf_group(p, "Where things are", NULL);
    struct { const char *k; const char *path; } rows[4];
    char prog[1100];
    const char *base = SDL_GetBasePath();
    snprintf(prog, sizeof prog, "%s", base ? base : "");
    rows[0].k = "Settings file";
    rows[0].path = a->settings_path;
    rows[1].k = "Library";
    rows[1].path = a->root;
    rows[2].k = "Speech models";
    rows[2].path = a->model_dirs[0];
    rows[3].k = "Program";
    rows[3].path = prog;
    float kx = fminf(130, p->w * 0.3f);
    for (int i = 0; i < 4; i++) {
        ui_str(u, f_note(), p->x, p->y + 9, rows[i].k, UK(u, K_DIM));
        folder_readout(a, p->x + kx, p->y + 9, p->w - kx, rows[i].path, 10 + i);
        p->y += 22;
    }
    p->y += 6;
    char np[1200];
    notices_path(np, sizeof np);
    const notice_list *nl2 = notices(np);
    char meta[48];
    snprintf(meta, sizeof meta, "%d parts", nl2->n);
    pf_group(p, "Third-party notices", nl2->n ? meta : "");
    float ow = ui_key_w(u, "Open");
    ui_key(u, p->x + p->w - ow, p->y, ow, 28, "Open", KEY_PLAIN, 0, HIT_PREF_ACT, PA_NOTICES);
    folder_readout(a, p->x, p->y + 14, p->w - ow - 12, np, 20);
    p->y += 36;
    if (!nl2->n) {
        ui_str_fit(u, f_note(), p->x, p->y + 8, p->w, "THIRD-PARTY-NOTICES.txt is not beside the program", UK(u, K_ORANGE));
        p->y += 22;
    }
    /* each part on a line: what it is, and its licence (from the file itself) */
    float nw = p->w * 0.62f;
    for (int i = 0; i < nl2->n; i++) {
        ui_str_fit(u, f_note(), p->x, p->y + 8, nw - 10, nl2->what[i], UK(u, K_TEXT));
        ui_str_fit(u, f_note(), p->x + nw, p->y + 8, p->w - nw, nl2->lic[i], UK(u, K_DIM));
        p->y += 18;
    }
}

/* ---- the dialog ---- */

static void draw_side(app *a, float x, float y, float w, float h)
{
    ui *u = &a->ui;
    ui_rect(u, x, y, w, h, UK(u, K_STRIP));
    ui_rect(u, x + w - 1, y, 1, h, UK(u, K_EDGE));
    float cy = y + 8;
    ui_font f = ui_f(T_SEMI, 12.5f);
    for (int i = 0; i < PS_COUNT; i++) {
        int on = i == section(a), hov = ui_hover(u, x, cy, w - 1, 30);
        if (on) {
            ui_row_sel(u, x, cy, w - 1, 30);
            ui_rect(u, x, cy, 3, 30, UK(u, K_ACCENT));
        } else if (hov) {
            ui_rect(u, x, cy, w - 1, 30, UK(u, K_WELLHOVER));
        }
        ui_str_fit(u, f, x + 16, cy + 15, w - 28, SEC_NAME[i], on ? UK(u, K_ACCENT) : UK(u, K_TEXT));
        ui_hit(u, x, cy, w - 1, 30, HIT_PREF_SECTION, i);
        cy += 30;
    }
    /* under the list: where the settings are kept */
    ui_font m = f_mono(10);
    if (y + h - cy > 60) {
        ui_label(u, x + 16, y + h - 34, "Kept in", UK(u, K_DIM));
        ui_str_fit(u, m, x + 16, y + h - 18, w - 28, path_name(a->settings_path), UK(u, K_DIM));
    }
}

static void draw_section(pf *p, int sec)
{
    switch (sec) {
    case PS_GENERAL: draw_general(p); break;
    case PS_AUDIO: draw_audio(p); break;
    case PS_CLEAN: draw_clean(p); break;
    case PS_SPEECH: draw_speech(p); break;
    case PS_EXPORT: draw_export(p); break;
    case PS_DOCK: draw_dock(p); break;
    case PS_LIBRARY: draw_library(p); break;
    case PS_DISPLAY: draw_display(p); break;
    case PS_SAFETY: draw_safety(p); break;
    case PS_KEYS: draw_keys(p); break;
    case PS_ABOUT: draw_about(p); break;
    default: break;
    }
}

void prefs_draw(app *a)
{
    ui *u = &a->ui;
    if (a->pref_confirm && SDL_GetTicks() >= a->pref_confirm_until) a->pref_confirm = 0;
    float w = fminf(a->lw - 24, 1000), h = fminf(a->lh - 40, 780);
    float x = roundf((a->lw - w) / 2), y = roundf((a->lh - h) / 2);
    int narrow = w < NARROW_W;
    ui_shade sh = { 16, 48, 0.6f, 0x000000 };
    ui_shadow(u, x, y, w, h, u->t->r_panel, &sh);
    float top = ui_panel(u, x, y, w, h, "Preferences", NULL);
    ui_hit(u, x, y, w, h, HIT_DIALOG, 0);
    ui_hb(u, x + w - 8, y + UI_STRIP / 2, "Close", UK(u, K_ACCENT), HIT_DIALOG_CLOSE, 0);
    int sec = section(a);

    /* the sections: a side bar, or a drop-down over the content */
    float bx = x + 1, bw = w - 2, by = top, bh = y + h - 1 - top - FOOT_H;
    float rx = bx, rw = bw;
    if (!narrow) {
        draw_side(a, bx, by, SIDE_W, bh);
        rx = bx + SIDE_W;
        rw = bw - SIDE_W;
    }
    float hx = rx + PAD, hw = rw - 2 * PAD, hy = by;
    if (narrow) {
        ui_dd(u, hx, hy + 10, hw, 30, "Section", SEC_NAME[sec], HIT_PREF_DD, PD_SECTION);
        hy += 40;
        ui_str_fit(u, f_note(), hx, hy + 12, hw, SEC_NOTE[sec], UK(u, K_DIM));
        hy += 22;
    } else {
        ui_str(u, ui_f(T_SEMI, 16), hx, hy + 18, SEC_NAME[sec], UK(u, K_TEXT));
        ui_str_fit(u, f_note(), hx, hy + 35, hw, SEC_NOTE[sec], UK(u, K_DIM));
        hy += HEAD_H;
    }
    ui_rect(u, rx, hy, rw, 1, UK(u, K_ROWLINE));
    hy += 1;

    /* the section's settings, scrolled where they do not fit: measured first (drawn where nothing shows,
     * its hit boxes and text dropped), so the scroll is clamped before the frame is drawn */
    float vy = hy, vh = by + bh - hy;
    pf p;
    memset(&p, 0, sizeof p);
    p.a = a;
    p.u = u;
    p.x = hx;
    p.w = hw - 8;
    p.lab = p.w >= 460 ? fminf(250, fmaxf(170, p.w * 0.36f)) : 0;
    {
        pf m = p;
        m.y = 0;
        int tr = u->trace_on, nh = u->n_hits;
        u->trace_on = 0;
        ui_clip(u, 0, 0, 0, 0);
        draw_section(&m, sec);
        ui_unclip(u);
        u->n_hits = nh;
        u->trace_on = tr;
        float content = m.y + 24;
        a->dlg_max = content > vh ? content - vh : 0;
        if (a->dlg_scroll > a->dlg_max) a->dlg_scroll = a->dlg_max;
        if (a->dlg_scroll < 0) a->dlg_scroll = 0;
    }
    int first = u->n_hits;
    ui_clip(u, rx, vy, rw, vh);
    p.y = vy + 12 - a->dlg_scroll;
    draw_section(&p, sec);
    ui_unclip(u);
    ui_hits_clip(u, first, rx, vy, rw, vh);
    if (a->dlg_max > 0) {
        float th = vh * vh / (vh + a->dlg_max);
        ui_rrect_a(u, rx + rw - 6, vy + (vh - th) * a->dlg_scroll / a->dlg_max, 3, th, 1.5f, UK(u, K_DIM), 0.6f);
    }

    /* the footer: what the last action here did (or why it did not) */
    float fy = y + h - 1 - FOOT_H;
    ui_rect(u, x + 1, fy, w - 2, FOOT_H, UK(u, K_BAR));
    ui_rect(u, x + 1, fy, w - 2, 1, UK(u, K_EDGE));
    const char *n = a->notice_gen != a->dialog_notice_gen ? app_notice_text(a) : NULL;
    ui_font b = ui_body(u);
    if (n) {
        ui_led(u, x + 14, fy + FOOT_H / 2, 1, UK(u, a->notice_k), 1);
        ui_str_fit(u, b, x + 26, fy + FOOT_H / 2, w - 40, n, UK(u, a->notice_k));
    } else {
        ui_str_fit(u, f_note(), x + 14, fy + FOOT_H / 2, w - 28,
                   "Every change is kept at once" DOT "Tab: the next section" DOT "Esc closes", UK(u, K_DIM));
    }
}

/* ---- events ---- */

static void open_dd(app *a, const ui_hitbox *h)
{
    ui *u = &a->ui;
    int menu = h->arg == PD_SECTION ? MENU_PREF_SECTION : h->arg == PD_INPUT ? MENU_INPUT
             : h->arg == PD_LANG ? MENU_LANG : h->arg == PD_PORT ? MENU_PREF_PORT : MENU_QUALITY;
    if (ui_menu_is_open(u, menu)) {
        ui_menu_close(u);
        return;
    }
    int up = menu_up(a, h->y, h->h);
    switch (h->arg) {
    case PD_SECTION:
        ui_menu_open(u, MENU_PREF_SECTION, 0, h->x, h->y, h->w, h->h, 0, 0);
        for (int i = 0; i < PS_COUNT; i++) ui_menu_add(u, SEC_NAME[i], "", i == section(a));
        break;
    case PD_INPUT:
        if (app_recording_refuses(a, "the input stays")) return;
        menu_input(a, h->x, h->y, h->w, h->h, up, 0);
        break;
    case PD_LANG: menu_language(a, h->x, h->y, h->w, h->h, up, 0); break;
    case PD_PORT: {
        ui_menu_open(u, MENU_PREF_PORT, 0, h->x, h->y, h->w, h->h, up, 0);
        ui_menu_add(u, "Auto", "the ports that call themselves Tapes", !a->set.dock_port[0]);
        int listed = 0;
        for (int i = 0; i < a->pref_n_ports && i < 15; i++) {
            ui_menu_add(u, a->pref_ports[i], "", !strcmp(a->pref_ports[i], a->set.dock_port));
            listed |= !strcmp(a->pref_ports[i], a->set.dock_port);
        }
        if (a->set.dock_port[0] && !listed) ui_menu_add(u, a->set.dock_port, "not here now", 1);
        break;
    }
    case PD_QUALITY: menu_quality(a, h->x, h->y, h->w, h->h, up, 0); break;
    default: break;
    }
}

/* The key of a row of the model list: Cancel, Delete (asking first), Download or the page. */
static void model_key(app *a, int row)
{
    model_row rows[MODEL_ROWS];
    int n = model_rows(a, rows, MODEL_ROWS);
    if (row < 0 || row >= n) return;
    const model_row *r = &rows[row];
    mdl_status st;
    models_get_status(a->models, &st);
    Uint64 now = SDL_GetTicks();
    int asked = asking_delete(a, r->name) && now < a->pref_confirm_until;
    a->pref_confirm = 0;
    if (st.job != MJ_NONE && !strcmp(st.file, r->name)) {
        app_model_cancel(a);
    } else if (r->path[0]) {
        if (r->where != MW_LIBRARY) return;
        if (asked) {
            app_model_delete(a, r->name);
            return;
        }
        a->pref_confirm = PREF_ASK_MODEL;
        snprintf(a->pref_model_ask, sizeof a->pref_model_ask, "%s", r->name);
        a->pref_confirm_until = now + 5000;
        app_wake_in(a, 5001);
    } else if (r->e) {
        int no_curl = 0;
        models_last_error(a->models, r->name, &no_curl);
        if (no_curl) app_model_page(a, r->name);
        else app_model_download(a, r->name);
    }
}

static void click(app *a, const ui_hitbox *h)
{
    ui *u = &a->ui;
    if (h && h->id == HIT_PREF_ACT && h->arg == PA_NAME_FIELD) {
        name_begin(a);
        return;
    }
    name_end(a, 1);                                     /* a click elsewhere keeps what was typed */
    if (a->pref_confirm && !(h && (h->id == HIT_PREF_RESET || h->id == HIT_PREF_MODEL))) {
        /* a click anywhere else takes the question back; outside, that is all it does */
        a->pref_confirm = 0;
        if (!h || !h->id) return;
    }
    if (!h) {
        app_dialog(a, DLG_PREFS);
        return;
    }
    if (h->id >= HIT_PREF_PICK && h->id < HIT_PREF_PICK + PC_COUNT) {
        pick(a, h->id - HIT_PREF_PICK, h->arg);
        return;
    }
    switch (h->id) {
    case HIT_DIALOG_CLOSE: app_dialog(a, DLG_PREFS); break;
    case HIT_PREF_STYLE: app_set_style(a, h->arg); break;
    case HIT_PREF_SIZE: app_set_size(a, h->arg); break;
    case HIT_PREF_LIBRARY: change_folder(a); break;
    case HIT_PREF_BITS: app_set_rec_bits(a, h->arg ? 16 : 24); break;
    case HIT_PREF_MODELS: app_open_models_folder(a); break;
    case HIT_PREF_MODEL: model_key(a, h->arg); break;
    case HIT_PREF_MODEL_ADD: app_model_choose_file(a); break;
    case HIT_PREF_RESET: reset_key(a, h->arg); break;
    case HIT_PREF_OUTPUT:
        if (ui_menu_is_open(u, MENU_OUTPUT)) ui_menu_close(u);
        else menu_output(a, h->x, h->y, h->w, h->h, menu_up(a, h->y, h->h), 0);
        break;
    case HIT_PREF_SECTION: set_section(a, h->arg); break;
    case HIT_PREF_DD: open_dd(a, h); break;
    case HIT_PREF_ACT: act(a, h->arg); break;
    case HIT_DIALOG: case HIT_PREF_INFO: case HIT_PREF_KNOB: break;
    default: app_dialog(a, DLG_PREFS); break;           /* outside: closes */
    }
}

static void menu_choice(app *a, int id, int arg, int index)
{
    if (id == MENU_PREF_SECTION) {
        set_section(a, index);
        return;
    }
    if (id == MENU_PREF_PORT) {
        char port[256] = "";
        if (index >= 1 && index <= a->pref_n_ports && index <= 15) snprintf(port, sizeof port, "%s", a->pref_ports[index - 1]);
        else if (index > a->pref_n_ports) snprintf(port, sizeof port, "%s", a->set.dock_port);   /* the one not here */
        if (!strcmp(port, a->set.dock_port)) return;
        char old[256];
        snprintf(old, sizeof old, "%s", a->set.dock_port);
        snprintf(a->set.dock_port, sizeof a->set.dock_port, "%s", port);
        if (app_dock_restart(a) != 0) {
            snprintf(a->set.dock_port, sizeof a->set.dock_port, "%s", old);   /* refused: as it was */
            return;
        }
        app_save_settings(a);
        app_notice(a, K_TEXT, 5000, "the dock's port: %s", port[0] ? port : "Auto");
        return;
    }
    menu_choose(a, id, arg, index);
}

int prefs_event(app *a, SDL_Event *e)
{
    ui *u = &a->ui;
    if (u->menu.open) {
        int id, arg, idx;
        int m = ui_menu_event(u, e, &id, &arg, &idx);
        if (m == 2) {
            menu_choice(a, id, arg, idx);
            return 1;
        }
        if (m) return 1;
    }
    {
        int id, arg;
        float kv;
        int k = ui_knob_event(u, e, &id, &arg, &kv);
        if (k) {
            if (k >= 2 && id == HIT_PREF_KNOB) knob(a, arg, kv, k == 3);
            return 1;
        }
    }
    if (a->pref_name && (e->type == SDL_EVENT_TEXT_INPUT || e->type == SDL_EVENT_KEY_DOWN)) {
        if (e->type == SDL_EVENT_KEY_DOWN && e->key.key == SDLK_F1) {     /* F1 types nothing: Help */
            app_dialog(a, DLG_HELP);
            return 1;
        }
        int r = tf_event(name_tf(a), e);
        if (r == TF_CHANGED) name_typed(a);
        else if (r == TF_ENTER || r == TF_TAB || r == TF_BACKTAB) name_end(a, 1);
        else if (r == TF_ESCAPE) name_end(a, 0);
        if (r != TF_IGNORED) return 1;
        if (e->type == SDL_EVENT_KEY_DOWN) {
            /* keys are for the text, but for Ctrl+Q, Ctrl +/-/0 and Ctrl+, */
            app_cmd_key(a, e);
            return 1;
        }
    }
    switch (e->type) {
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
        if (e->button.button != SDL_BUTTON_LEFT) return 1;
        click(a, ui_hit_at(u, e->button.x, e->button.y));
        return 1;
    case SDL_EVENT_MOUSE_WHEEL: {
        float dx, dy;
        ui_wheel_d(&e->wheel, 0, &dx, &dy);
        a->dlg_scroll -= dy * 48;                   /* in proportion: a touchpad scrolls by pixels */
        return 1;
    }
    case SDL_EVENT_MOUSE_BUTTON_UP: case SDL_EVENT_TEXT_INPUT:
        return 1;
    case SDL_EVENT_KEY_DOWN: {
        SDL_Keycode k = e->key.key;
        SDL_Keymod mod = e->key.mod;
        int sec = section(a);
        if (app_cmd_key(a, e)) return 1;               /* Ctrl+Q, Ctrl +/-/0, Ctrl+, as anywhere */
        if (k == SDLK_ESCAPE && a->pref_confirm) a->pref_confirm = 0;     /* takes the question back */
        else if (k == SDLK_ESCAPE || k == SDLK_RETURN) app_dialog(a, DLG_PREFS);
        else if (k == SDLK_TAB) set_section(a, (sec + ((mod & SDL_KMOD_SHIFT) ? PS_COUNT - 1 : 1)) % PS_COUNT);
        else if (k == SDLK_PAGEDOWN) a->dlg_scroll += a->lh * 0.6f;
        else if (k == SDLK_PAGEUP) a->dlg_scroll -= a->lh * 0.6f;
        else if (k == SDLK_HOME) a->dlg_scroll = 0;
        else if (k == SDLK_END) a->dlg_scroll = 1e6f;
        else if (sec == PS_GENERAL && (k == SDLK_UP || k == SDLK_LEFT))
            app_set_style(a, (a->set.style + STYLE_COUNT - 1) % STYLE_COUNT);
        else if (sec == PS_GENERAL && (k == SDLK_DOWN || k == SDLK_RIGHT))
            app_set_style(a, (a->set.style + 1) % STYLE_COUNT);
        else if (k == SDLK_DOWN) a->dlg_scroll += 48;
        else if (k == SDLK_UP) a->dlg_scroll -= 48;
        else if (k == SDLK_F1 || k == SDLK_QUESTION || (k == SDLK_SLASH && (mod & SDL_KMOD_SHIFT)))
            app_dialog(a, DLG_HELP);
        return 1;
    }
    default:
        return 0;
    }
}
