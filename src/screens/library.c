#include "library_screen.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "common.h"
#include "record_screen.h"
#include "speech.h"
#include "store.h"
#include "tcfile.h"
#include "utf8.h"
#include "wav.h"

#define TRI "\xE2\x96\xB6"              /* ▶ */
#define LQUOTE "\xE2\x80\x9C"
#define RQUOTE "\xE2\x80\x9D"

#define PLAYER_H 76
#define BROWSE_W 240
#define INSPECT_W 320
#define ROW 24                          /* browser rows */
#define NROW 26                         /* table rows */
#define LANE_H 52
#define LINE_H 16                       /* body text line */

/* browser rows, flattened for the keyboard */
enum { LI_ALL, LI_TAPE, LI_NEW, LI_TAG, LI_UNTAGGED };

static char *dupstr(const char *s)
{
    size_t n = strlen(s) + 1;
    char *p = malloc(n);
    if (p) memcpy(p, s, n);
    return p;
}

static libscreen *self(app *a)
{
    for (int i = 0; i < a->n_screens; i++)
        if (a->screens[i] == &library_screen) return a->state[i];
    return NULL;
}

/* A short message in the status bar (the view's own, under any app notice). */
static void say(app *a, libscreen *s, Uint32 ms, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s->status, sizeof s->status, fmt, ap);
    va_end(ap);
    s->status_until = ms ? SDL_GetTicks() + ms : UINT64_MAX;
    if (ms) app_wake_in(a, ms + 1);
}

/* ---- data ---- */

static const lib_tape *find_tape(const libscreen *s, int64_t id)
{
    for (size_t i = 0; i < s->n_tapes; i++)
        if (s->tapes[i].id == id) return &s->tapes[i];
    return NULL;
}

/* The cassette as its box says it: minutes on both sides together at 2.4 cm/s. */
static const char *cass_label(const lib_tape *t)
{
    if (!t) return "";
    int m = lib_cassette_minutes(t->cassette);
    return m == 15 ? "30 min cassette" : m == 45 ? "90 min cassette" : "60 min cassette";
}

/* Seconds per side: MC-30 15 min, MC-60 30 and MC-90 45 at 2.4 cm/s, twice that at 1.2. */
static double side_capacity(const lib_tape *t, double speed_cms)
{
    double m = t ? lib_cassette_minutes(t->cassette) : 0;
    if (m <= 0) m = 30;
    if (speed_cms > 0 && speed_cms < 1.8) m *= 2;
    return m * 60;
}

static double note_start_s(const lib_note *n)
{
    return n->sample_rate > 0 ? (double)n->start_frame / n->sample_rate : 0;
}

/* Loads the selected note's text and side facts. The same note again (after any
 * library change) keeps the text's place. */
/* What a sound file is, by its content: "WAV 24 bit", "FLAC 16 bit", "MP3 128 kbps". 0 if unreadable. */
static int kind_of(const char *path, char *out, size_t cap)
{
    wav_info info;
    const store_codec *c = wav_probe(path, &info) == TC_OK ? store_codec_of(info.format) : NULL;
    if (!c) return 0;
    if (info.format == AF_WAV && info.bits == 32) snprintf(out, cap, "WAV float");
    else if (c->lossless) snprintf(out, cap, "%s %d bit", c->name, info.bits);
    else snprintf(out, cap, "%s %d kbps", c->name, info.kbps);
    return 1;
}

static void load_detail(app *a, libscreen *s)
{
    int64_t id = s->n_notes ? s->notes[s->cur].id : 0;
    int same = id && id == s->detail_id;
    lib_transcript_free(s->segs, s->n_segs);
    s->segs = NULL;
    s->n_segs = 0;
    s->side_k = s->side_n = 0;
    s->orig_ok = 0;
    s->orig_kind[0] = 0;
    s->detail_id = id;
    s->live_dirty = 1;
    if (!same) {
        s->tr_cur = 0;
        s->tr_scroll = 0;
        s->tr_follow = 1;
        s->tr_follow_seg = -1;
        s->confirm_id = 0;
        if (s->edit == LE_LINE || s->edit == LE_DETAILS) {
            s->edit = LE_NONE;
            app_text_input(a, s->focus == LF_SEARCH);
        }
    }
    if (!s->n_notes) return;
    const lib_note *n = &s->notes[s->cur];
    if (lib_transcript_get(a->lib, n->id, &s->segs, &s->n_segs) != TC_OK) {
        s->segs = NULL;
        s->n_segs = 0;
    }
    if (s->tr_cur >= (int)s->n_segs) s->tr_cur = s->n_segs ? (int)s->n_segs - 1 : 0;
    if (s->edit == LE_LINE && !s->n_segs) {
        s->edit = LE_NONE;
        app_text_input(a, s->focus == LF_SEARCH);
    }
    lib_note *tn;
    size_t tc;
    if (lib_notes_of_tape(a->lib, n->tape_id, &tn, &tc) == TC_OK) {
        for (size_t i = 0; i < tc; i++)
            if (tn[i].side_id == n->side_id) {
                s->side_n++;
                if (tn[i].id == n->id) s->side_k = s->side_n;
            }
        lib_notes_free(tn, tc);
    }
    char path[1100];
    app_path(a, n->original_path, path, sizeof path);
    FILE *f = tc_fopen(path, "rb");
    s->orig_ok = f != NULL;
    if (f) fclose(f);
    if (s->orig_ok) kind_of(path, s->orig_kind, sizeof s->orig_kind);
    /* and a copy kept beside it: "WAV 24 bit + MP3 128 kbps" */
    for (int i = 0; s->orig_ok && i < store_count(); i++) {
        char beside[1100], k[40];
        size_t at = strlen(s->orig_kind);
        if (store_beside(path, store_codec_at(i)->format, beside, sizeof beside) &&
            tc_path_kind(beside) == TC_PATH_FILE && kind_of(beside, k, sizeof k) &&
            at + 3 + strlen(k) < sizeof s->orig_kind)
            snprintf(s->orig_kind + at, sizeof s->orig_kind - at, "%s%s", at ? " + " : "", k);
    }
}

static void select_note(app *a, libscreen *s, int i)
{
    if (!s->n_notes) {
        s->cur = s->top = 0;
        load_detail(a, s);
        return;
    }
    if (i < 0) i = 0;
    if (i >= (int)s->n_notes) i = (int)s->n_notes - 1;
    int changed = i != s->cur;
    s->cur = i;
    int rows = s->rows > 0 ? s->rows : 1;
    if (s->cur < s->top) s->top = s->cur;
    if (s->cur >= s->top + rows) s->top = s->cur - rows + 1;
    if (changed || !s->segs) load_detail(a, s);
}

static void free_view(libscreen *s)
{
    for (size_t i = 0; i < s->n_notes; i++) free(s->note_tags[i]);
    free(s->note_tags);
    lib_notes_free(s->notes, s->n_notes);
    s->note_tags = NULL;
    s->notes = NULL;
    s->n_notes = 0;
}

static int search_notes(app *a, const char *q, lib_note **out, size_t *n)
{
    int64_t *ids;
    size_t k;
    int rc = lib_search(a->lib, q, &ids, &k);
    if (rc != TC_OK) return rc;
    lib_note *v = calloc(k ? k : 1, sizeof *v);
    if (!v) {
        free(ids);
        return TC_E_NOMEM;
    }
    size_t m = 0;
    for (size_t i = 0; i < k; i++)
        if (lib_note_get(a->lib, ids[i], &v[m]) == TC_OK) m++;
    free(ids);
    *out = v;
    *n = m;
    return TC_OK;
}

/* Fetches the listed notes; keeps the selection on keep_id. */
static void reload_view(app *a, libscreen *s, int64_t keep_id)
{
    free_view(s);
    lib_note *v = NULL;
    size_t n = 0;
    int rc;
    switch (s->view) {
    case LV_TAPE: rc = lib_notes_of_tape(a->lib, s->view_tape, &v, &n); break;
    case LV_TAG: rc = lib_notes_with_tag(a->lib, s->view_tag, &v, &n); break;
    case LV_UNTAGGED: rc = lib_notes_with_tag(a->lib, NULL, &v, &n); break;
    case LV_SEARCH: rc = search_notes(a, s->search.s, &v, &n); break;
    default: rc = lib_notes_all(a->lib, &v, &n); break;
    }
    if (rc != TC_OK) {
        say(a, s, 5000, "cannot read the library: %s", tc_strerror(rc));
        v = NULL;
        n = 0;
    }
    s->notes = v;
    s->n_notes = n;
    s->note_tags = calloc(n ? n : 1, sizeof *s->note_tags);
    for (size_t i = 0; s->note_tags && i < n; i++)
        if (lib_note_get_tags(a->lib, v[i].id, &s->note_tags[i]) != TC_OK) s->note_tags[i] = NULL;
    int cur = 0;
    for (size_t i = 0; keep_id && i < n; i++)
        if (v[i].id == keep_id) cur = (int)i;
    if (!keep_id) s->top = 0;
    s->cur = -1;                     /* force a detail load */
    lib_transcript_free(s->segs, s->n_segs);
    s->segs = NULL;
    s->n_segs = 0;
    select_note(a, s, cur);
}

static void reload_all(app *a, libscreen *s, int64_t keep_id)
{
    lib_tapes_free(s->tapes, s->n_tapes);
    s->tapes = NULL;
    s->n_tapes = 0;
    if (lib_tapes_list(a->lib, &s->tapes, &s->n_tapes) != TC_OK) {
        s->tapes = NULL;
        s->n_tapes = 0;
    }
    s->n_all = 0;
    for (size_t i = 0; i < s->n_tapes; i++) s->n_all += s->tapes[i].note_count;
    lib_tags_free(s->tags, s->n_tags);
    s->tags = NULL;
    s->n_tags = 0;
    s->n_untagged = 0;
    if (lib_tags_list(a->lib, &s->tags, &s->n_tags, &s->n_untagged) != TC_OK) {
        s->tags = NULL;
        s->n_tags = 0;
    }
    if (s->edit == LE_RENAME && !find_tape(s, s->rename_id)) {
        s->edit = LE_NONE;
        app_text_input(a, s->focus == LF_SEARCH);
    }
    /* the viewed tape or tag may be gone */
    if (s->view == LV_TAPE && !find_tape(s, s->view_tape)) {
        if (s->n_tapes) s->view_tape = s->tapes[0].id;
        else s->view = LV_ALL;
    }
    if (s->view == LV_TAG) {
        int found = 0;
        for (size_t i = 0; i < s->n_tags; i++)
            if (s->view_tag && !SDL_strcasecmp(s->tags[i].name, s->view_tag)) found = 1;
        if (!found) s->view = LV_ALL;
    }
    reload_view(a, s, keep_id);
}

/* ---- browser rows ---- */

/* Row r of the flattened browser: kind and argument. */
static int item_count(const libscreen *s) { return 1 + (int)s->n_tapes + 1 + (int)s->n_tags + 1; }

static void item_at(const libscreen *s, int r, int *kind, int *arg)
{
    *arg = 0;
    if (r == 0) { *kind = LI_ALL; return; }
    r--;
    if (r < (int)s->n_tapes) { *kind = LI_TAPE; *arg = r; return; }
    r -= (int)s->n_tapes;
    if (r == 0) { *kind = LI_NEW; return; }
    r--;
    if (r < (int)s->n_tags) { *kind = LI_TAG; *arg = r; return; }
    *kind = LI_UNTAGGED;
}

static int item_on(const libscreen *s, int kind, int arg)
{
    switch (kind) {
    case LI_ALL: return s->view == LV_ALL;
    case LI_TAPE: return s->view == LV_TAPE && s->tapes[arg].id == s->view_tape;
    case LI_TAG: return s->view == LV_TAG && s->view_tag && !SDL_strcasecmp(s->tags[arg].name, s->view_tag);
    case LI_UNTAGGED: return s->view == LV_UNTAGGED;
    default: return 0;
    }
}

static int current_item(const libscreen *s)
{
    int n = item_count(s);
    for (int r = 0; r < n; r++) {
        int k, g;
        item_at(s, r, &k, &g);
        if (item_on(s, k, g)) return r;
    }
    return -1;
}

/* ---- actions ---- */

static void set_focus(app *a, libscreen *s, int f)
{
    s->focus = f;
    app_text_input(a, f == LF_SEARCH || s->edit != LE_NONE);
}

static void set_view(app *a, libscreen *s, int view, int64_t tape, const char *tag)
{
    s->view = view;
    s->view_tape = tape;
    char *t = tag ? dupstr(tag) : NULL;
    free(s->view_tag);
    s->view_tag = t;
    if (view != LV_SEARCH && s->search.len) tf_set(&s->search, "");
    reload_view(a, s, 0);
}

static void search_clear(app *a, libscreen *s)
{
    tf_set(&s->search, "");
    if (s->view != LV_SEARCH) return;
    s->view = s->prev_view;
    s->view_tape = s->prev_tape;
    free(s->view_tag);
    s->view_tag = s->prev_tag;
    s->prev_tag = NULL;
    reload_all(a, s, 0);
}

static void apply_search(app *a, libscreen *s)
{
    if (!s->search.len) {
        search_clear(a, s);
        return;
    }
    if (s->view != LV_SEARCH) {
        s->prev_view = s->view;
        s->prev_tape = s->view_tape;
        free(s->prev_tag);
        s->prev_tag = s->view_tag;
        s->view_tag = NULL;
        s->view = LV_SEARCH;
    }
    reload_view(a, s, 0);
}

static void play_from(app *a, libscreen *s, int i, double start)
{
    if (!s->n_notes || i < 0 || i >= (int)s->n_notes) return;
    int64_t *ids = malloc(s->n_notes * sizeof *ids);
    if (!ids) return;
    for (size_t k = 0; k < s->n_notes; k++) ids[k] = s->notes[k].id;
    app_play(a, ids, s->n_notes, (size_t)i, start);
    free(ids);
}

/* The selected note plays or pauses; another note starts from its beginning. */
static void toggle_play(app *a, libscreen *s)
{
    if (!s->n_notes) return;
    if (a->has_now && app_now_id(a) == s->notes[s->cur].id) app_play_pause(a);
    else play_from(a, s, s->cur, 0);
}

static void step_note(app *a, libscreen *s, int dir)
{
    if (!s->n_notes) return;
    int playing = a->has_now && player_state(a->pl) == PL_PLAYING;
    select_note(a, s, s->cur + dir);
    if (playing) play_from(a, s, s->cur, 0);
}

static void edit_start(app *a, libscreen *s, int field)
{
    if (!s->n_notes) return;
    if (s->edit != LE_DETAILS) {
        const lib_note *n = &s->notes[s->cur];
        tf_set(&s->fields[FD_TITLE], n->title);
        tf_set(&s->fields[FD_TAGS], s->note_tags[s->cur] ? s->note_tags[s->cur] : "");
        tf_set(&s->fields[FD_RECORDED], n->recorded_text);
        tf_set(&s->fields[FD_NOTES], n->notes_text);
    }
    s->edit = LE_DETAILS;
    s->field = field;
    set_focus(a, s, LF_RIGHT);
}

static void edit_cancel(app *a, libscreen *s)
{
    s->edit = LE_NONE;
    set_focus(a, s, s->focus);
}

static void edit_commit(app *a, libscreen *s)
{
    s->edit = LE_NONE;
    set_focus(a, s, s->focus);
    if (!s->n_notes) return;
    int64_t id = s->notes[s->cur].id;
    int rc = lib_note_update(a->lib, id, s->fields[FD_TITLE].s, s->fields[FD_RECORDED].s, s->fields[FD_NOTES].s);
    if (rc == TC_OK) rc = lib_note_set_tags(a->lib, id, s->fields[FD_TAGS].s);
    if (rc != TC_OK) say(a, s, 5000, "not saved: %s", tc_strerror(rc));
    app_library_changed(a);
}

static void newtape_suggest(const libscreen *s, char *out, size_t cap)
{
    snprintf(out, cap, "Tape %02u", (unsigned)(s->n_tapes + 1));
}

static void newtape_start(app *a, libscreen *s)
{
    char name[32];
    newtape_suggest(s, name, sizeof name);
    tf_set(&s->newtape, name);
    s->edit = LE_NEWTAPE;
    set_focus(a, s, LF_LEFT);
}

static void newtape_cancel(app *a, libscreen *s)
{
    s->edit = LE_NONE;
    set_focus(a, s, s->focus);
}

static void newtape_commit(app *a, libscreen *s)
{
    char *name = s->newtape.s;
    while (*name == ' ') name++;
    size_t n = strlen(name);
    while (n && name[n - 1] == ' ') name[--n] = 0;
    char fallback[32];
    if (!n) {
        newtape_suggest(s, fallback, sizeof fallback);
        name = fallback;
    }
    int64_t id = 0;
    int rc = lib_tape_create(a->lib, name, "MC-60", &id);
    s->edit = LE_NONE;
    set_focus(a, s, LF_LEFT);
    if (rc != TC_OK) {
        say(a, s, 5000, "cannot make the tape: %s", tc_strerror(rc));
        return;
    }
    if (s->search.len) tf_set(&s->search, "");
    s->view = LV_TAPE;
    s->view_tape = id;
    app_library_changed(a);
}

static void activate_item(app *a, libscreen *s, int r)
{
    int kind, arg;
    if (r < 0 || r >= item_count(s)) return;
    item_at(s, r, &kind, &arg);
    if (item_on(s, kind, arg)) return;
    switch (kind) {
    case LI_ALL: set_view(a, s, LV_ALL, 0, NULL); break;
    case LI_TAPE: set_view(a, s, LV_TAPE, s->tapes[arg].id, NULL); break;
    case LI_TAG: set_view(a, s, LV_TAG, 0, s->tags[arg].name); break;
    case LI_UNTAGGED: set_view(a, s, LV_UNTAGGED, 0, NULL); break;
    case LI_NEW: newtape_start(a, s); break;
    default: break;
    }
}

static void browse_move(app *a, libscreen *s, int d)
{
    int n = item_count(s), r = current_item(s);
    for (int tries = 0; tries < n; tries++) {
        r += d;
        if (r < 0 || r >= n) return;
        int kind, arg;
        item_at(s, r, &kind, &arg);
        if (kind != LI_NEW) break;
    }
    activate_item(a, s, r);
}

/* The text shown: the lines so far while speech to text runs, else the stored ones. */
static const lib_segment *shown_segs(const libscreen *s, size_t *n)
{
    if (s->live_id && s->n_notes && s->live_id == s->notes[s->cur].id) {
        *n = s->n_live;
        return s->live;
    }
    *n = s->n_segs;
    return s->segs;
}

/* Text width of the lines in the inspector. */
static float line_w(const libscreen *s) { return s->r_text.w > 100 ? s->r_text.w - 46 : 250; }

/* Top of line k and its height, laid out at the inspector's width. */
static float seg_layout(app *a, const libscreen *s, size_t k, float *h)
{
    ui *u = &a->ui;
    ui_font b = ui_body(u);
    float y = 0;
    size_t n;
    const lib_segment *v = shown_segs(s, &n);
    for (size_t i = 0; i < n; i++) {
        int lines = s->edit == LE_LINE && (int)i == s->tr_cur ? 1 : ui_wrap(u, b, v[i].text, line_w(s), NULL, 0);
        if (lines < 1) lines = 1;
        float sh = (float)lines * LINE_H;
        if (i == k) {
            if (h) *h = sh;
            return y;
        }
        y += sh + 6;
    }
    if (h) *h = 0;
    return y - (n ? 6 : 0);
}

static void seg_move(app *a, libscreen *s, int i)
{
    size_t n;
    shown_segs(s, &n);
    if (!n) return;
    if (i < 0) i = 0;
    if (i >= (int)n) i = (int)n - 1;
    s->tr_cur = i;
    float h, y = seg_layout(a, s, (size_t)i, &h);
    if (y < s->tr_scroll) s->tr_scroll = y;
    if (s->tr_view_h > 0 && y + h > s->tr_scroll + s->tr_view_h) s->tr_scroll = y + h - s->tr_view_h;
}

static void seek_segment(app *a, libscreen *s, int k)
{
    size_t n;
    const lib_segment *v = shown_segs(s, &n);
    if (!s->n_notes || k < 0 || k >= (int)n) return;
    double t = (double)v[k].t0_ms / 1000.0;
    s->tr_follow = 1;                   /* read along from here */
    s->tr_follow_seg = k;
    if (app_now_id(a) == s->notes[s->cur].id) {
        app_seek(a, t);
        if (player_state(a->pl) != PL_PLAYING) app_play_pause(a);
    } else {
        play_from(a, s, s->cur, t);
    }
}

/* The whole text, one line per piece, no times. */
static void copy_text(app *a, libscreen *s)
{
    size_t n;
    const lib_segment *v = shown_segs(s, &n);
    if (!n) {
        say(a, s, 3000, "no text to copy");
        return;
    }
    size_t cap = 1;
    for (size_t i = 0; i < n; i++) cap += strlen(v[i].text) + 1;
    char *buf = malloc(cap);
    if (!buf) return;
    size_t o = 0;
    for (size_t i = 0; i < n; i++) o += (size_t)snprintf(buf + o, cap - o, "%s\n", v[i].text);
    int ok = SDL_SetClipboardText(buf);
    free(buf);
    if (ok) say(a, s, 3000, "copied %u lines of text", (unsigned)n);
    else say(a, s, 3000, "cannot copy: %s", SDL_GetError());
}

/* ---- speech to text ---- */

static int need_text(app *a, const lib_note *n)
{
    return !n->has_transcript && !n->transcript_at && tr_note_state(a->tr, n->id, NULL) == TR_NONE;
}

static int count_need(app *a, const libscreen *s)
{
    int k = 0;
    for (size_t i = 0; i < s->n_notes; i++) k += need_text(a, &s->notes[i]);
    return k;
}

static int model_or_say(app *a)
{
    if (app_has_model(a)) return 1;
    app_notice(a, K_ORANGE, 6000, "no speech model installed: choose Quality");
    return 0;
}

/* The button by the text: start, stop, or (clicked twice) do it again. */
static void text_button(app *a, libscreen *s)
{
    if (!s->n_notes) return;
    const lib_note *n = &s->notes[s->cur];
    if (tr_note_state(a->tr, n->id, NULL) != TR_NONE) {
        app_transcribe_cancel(a, n->id);
        say(a, s, 3000, "speech to text stopped");
        return;
    }
    if (!model_or_say(a)) return;
    if ((n->has_transcript || n->transcript_at) && s->confirm_id != n->id) {
        s->confirm_id = n->id;              /* ask once: the text is replaced */
        s->confirm_until = SDL_GetTicks() + 5000;
        app_wake_in(a, 5001);
        return;
    }
    s->confirm_id = 0;
    if (app_transcribe(a, n->id) != 0) say(a, s, 4000, "cannot start speech to text for this note");
}

static void text_all(app *a, libscreen *s)
{
    if (!model_or_say(a)) return;
    int queued = 0;
    for (size_t i = 0; i < s->n_notes; i++)
        if (need_text(a, &s->notes[i]) && app_transcribe(a, s->notes[i].id) == 0) queued++;
    if (queued) say(a, s, 4000, "speech to text for %d note%s", queued, queued == 1 ? "" : "s");
    else say(a, s, 4000, "every note here has its text");
}

static void line_edit_start(app *a, libscreen *s, int k)
{
    size_t n;
    shown_segs(s, &n);
    if (!s->n_notes || !s->n_segs || n != s->n_segs || tr_note_state(a->tr, s->notes[s->cur].id, NULL) != TR_NONE)
        return;
    if (k < 0 || k >= (int)s->n_segs) return;
    s->tr_cur = k;
    tf_set(&s->line, s->segs[k].text);
    s->edit = LE_LINE;
    s->tr_follow = 0;
    set_focus(a, s, LF_RIGHT);
    seg_move(a, s, k);
}

static void line_edit_end(app *a, libscreen *s, int save)
{
    s->edit = LE_NONE;
    set_focus(a, s, s->focus);
    if (!save || !s->n_notes) return;
    int rc = lib_transcript_set_text(a->lib, s->notes[s->cur].id, (size_t)s->tr_cur, s->line.s);
    if (rc != TC_OK) say(a, s, 5000, "not saved: %s", tc_strerror(rc));
    app_library_changed(a);             /* search results may change */
}

/* ---- export ---- */

typedef struct {
    char src[1100];
    int64_t a, b;              /* b < 0: whole file (the cleaned version) */
    char dst[1400];
    char *txt;                 /* the text ("mm:ss  text" lines), NULL if none */
    char dst_txt[1400];
} export_item;

typedef struct {
    export_item *items;
    size_t n, ok;
    char folder[1024];
} export_job;

/* Title as a file name: no path or reserved characters, no trailing dots or spaces. */
static void safe_name(const char *title, char *out, size_t cap)
{
    int n = (int)strlen(title), i = 0;
    size_t o = 0;
    while (i < n) {
        int st = i;
        uint32_t cp = utf8_decode(title, n, &i);
        int len = i - st;
        if (o + (size_t)len + 1 > cap) break;
        int bad = cp < 0x20 || cp == 0x7F || (cp == 0xFFFD && len == 1) ||
                  (cp < 0x80 && strchr("/\\:*?\"<>|", (int)cp));
        if (bad) {
            out[o++] = '_';
        } else {
            memcpy(out + o, title + st, (size_t)len);
            o += (size_t)len;
        }
    }
    out[o] = 0;
    while (o && (out[o - 1] == ' ' || out[o - 1] == '.')) out[--o] = 0;
    size_t lead = 0;
    while (out[lead] == ' ' || out[lead] == '.') lead++;
    if (lead) memmove(out, out + lead, o - lead + 1);
    if (!out[0]) snprintf(out, cap, "untitled");
}

static int write_text(const char *path, const char *text)
{
    FILE *f = tc_fopen(path, "wb");
    if (!f) return TC_E_IO;
    size_t n = strlen(text);
    int rc = fwrite(text, 1, n, f) == n ? TC_OK : TC_E_IO;
    if (fclose(f) != 0) rc = TC_E_IO;
    return rc;
}

static void export_run(void *d)
{
    export_job *j = d;
    for (size_t i = 0; i < j->n; i++) {
        const export_item *it = &j->items[i];
        float *x = NULL;
        int64_t m;
        int sr;
        int rc = it->b < 0 ? wav_read(it->src, &x, &m, &sr) : wav_read_range(it->src, it->a, it->b, &x, &m, &sr);
        if (rc == TC_OK) rc = wav_write(it->dst, x, m, sr);
        if (rc == TC_OK && it->txt) rc = write_text(it->dst_txt, it->txt);
        if (rc == TC_OK) j->ok++;
        free(x);
    }
}

/* The text as exported: "mm:ss  text" lines, UTF-8. NULL if none. */
static char *transcript_text(app *a, int64_t note_id)
{
    lib_segment *v;
    size_t n;
    if (lib_transcript_get(a->lib, note_id, &v, &n) != TC_OK || !n) return NULL;
    size_t cap = 1;
    for (size_t i = 0; i < n; i++) cap += strlen(v[i].text) + 16;
    char *buf = malloc(cap);
    if (buf) {
        size_t o = 0;
        for (size_t i = 0; i < n; i++) {
            char t[16];
            fmt_mmss(t, sizeof t, (double)v[i].t0_ms / 1000.0);
            o += (size_t)snprintf(buf + o, cap - o, "%s  %s\n", t, v[i].text);
        }
    }
    lib_transcript_free(v, n);
    return buf;
}

static void export_done(void *ctx, void *d)
{
    app *a = ctx;
    export_job *j = d;
    libscreen *s = a ? self(a) : NULL;
    if (s) {
        s->exporting = 0;
        if (j->ok == j->n) say(a, s, 6000, "exported %u notes to %s", (unsigned)j->n, j->folder);
        else say(a, s, 6000, "exported %u of %u notes to %s", (unsigned)j->ok, (unsigned)j->n, j->folder);
    }
    for (size_t i = 0; i < j->n; i++) free(j->items[i].txt);
    free(j->items);
    free(j);
}

static void start_export(app *a, libscreen *s, const char *folder)
{
    if (!s->n_notes || s->exporting || !folder) return;
    export_job *j = calloc(1, sizeof *j);
    if (j) j->items = calloc(s->n_notes, sizeof *j->items);
    if (!j || !j->items) {
        free(j);
        return;
    }
    snprintf(j->folder, sizeof j->folder, "%s", folder);
    size_t fl = strlen(folder);
    const char *sep = fl && (folder[fl - 1] == '/' || folder[fl - 1] == '\\') ? "" : "/";
    int digits = s->n_notes >= 100 ? 3 : 2;
    for (size_t i = 0; i < s->n_notes; i++) {
        const lib_note *n = &s->notes[i];
        export_item *it = &j->items[i];
        if (n->cleaned_path) {
            app_path(a, n->cleaned_path, it->src, sizeof it->src);
            it->a = 0;
            it->b = -1;
        } else {
            app_path(a, n->original_path, it->src, sizeof it->src);
            it->a = n->start_frame;
            it->b = n->end_frame;
        }
        char name[128];
        safe_name(n->title, name, sizeof name);
        snprintf(it->dst, sizeof it->dst, "%s%s%0*u - %s.wav", folder, sep, digits, (unsigned)(i + 1), name);
        if (n->has_transcript && (it->txt = transcript_text(a, n->id)) != NULL)
            snprintf(it->dst_txt, sizeof it->dst_txt, "%s%s%0*u - %s.txt", folder, sep, digits, (unsigned)(i + 1),
                     name);
    }
    j->n = s->n_notes;
    s->exporting = 1;
    say(a, s, 0, "exporting %u notes" ELLIPSIS, (unsigned)j->n);
    jobs_submit(a->jobs, export_run, export_done, j);
}

static void SDLCALL folder_chosen(void *ud, const char *const *list, int filter)
{
    app *a = ud;
    (void)filter;
    if (!list || !list[0]) return;      /* cancelled or failed */
    SDL_Event ev;
    SDL_zero(ev);
    ev.type = a->ev_folder;
    ev.user.data1 = SDL_strdup(list[0]);
    if (!SDL_PushEvent(&ev)) SDL_free(ev.user.data1);
}

static void export_ask(app *a, libscreen *s)
{
    if (!s->n_notes || s->exporting) return;
    if (a->win) SDL_ShowOpenFolderDialog(folder_chosen, a, a->win, NULL, false);
}

/* ---- renaming and deleting, the right-click menus ---- */

static int note_index(const libscreen *s, int64_t id)
{
    for (size_t i = 0; i < s->n_notes; i++)
        if (s->notes[i].id == id) return (int)i;
    return -1;
}

static char *trimmed(char *name)
{
    while (*name == ' ') name++;
    size_t n = strlen(name);
    while (n && name[n - 1] == ' ') name[--n] = 0;
    return name;
}

/* The tape's name is edited in its row of the browser, in the new tape's field. */
static void rename_start(app *a, libscreen *s, int64_t tape_id)
{
    const lib_tape *t = find_tape(s, tape_id);
    if (!t) return;
    tf_set(&s->newtape, t->name);
    s->rename_id = tape_id;
    s->edit = LE_RENAME;
    set_focus(a, s, LF_LEFT);
}

static void rename_end(app *a, libscreen *s, int save)
{
    s->edit = LE_NONE;
    set_focus(a, s, s->focus);
    char *name = trimmed(s->newtape.s);
    const lib_tape *t = find_tape(s, s->rename_id);
    if (!save || !t || !*name || !strcmp(name, t->name)) return;     /* an empty name keeps the old one */
    int rc = lib_tape_rename(a->lib, s->rename_id, name);
    if (rc != TC_OK) say(a, s, 5000, "not renamed: %s", tc_strerror(rc));
    app_library_changed(a);
}

/* A stored path that stays inside the library folder: relative, no ".." step. */
static int path_ok(const char *p)
{
    if (!p || !*p || p[0] == '/' || p[0] == '\\' || p[1] == ':') return 0;
    while (*p) {
        const char *e = p;
        while (*e && *e != '/' && *e != '\\') e++;
        if (e - p == 2 && p[0] == '.' && p[1] == '.') return 0;
        p = *e ? e + 1 : e;
    }
    return 1;
}

/* Removes the files a delete handed back (the rows are gone already, so one that
 * cannot go only stays on the disk), and a tape's folder under audio/ if that
 * leaves it empty. */
static void remove_files(app *a, const lib_paths *p)
{
    for (size_t i = 0; i < p->n; i++) {
        if (!path_ok(p->v[i])) continue;
        char abs[1400];
        app_path(a, p->v[i], abs, sizeof abs);
        tc_remove(abs);
        const char *first = strchr(p->v[i], '/'), *last = strrchr(p->v[i], '/');
        if (first && last > first) {
            snprintf(abs, sizeof abs, "%s/%.*s", a->root, (int)(last - p->v[i]), p->v[i]);
            SDL_RemovePath(abs);                /* only an empty folder goes */
        }
    }
}

static void delete_note(app *a, libscreen *s, int64_t id)
{
    int at = s->cur;
    app_transcribe_cancel(a, id);               /* its audio is about to go */
    app_play_drop(a, id, 0);
    lib_paths paths = { NULL, 0 };
    int rc = lib_note_delete(a->lib, id, &paths);
    if (rc != TC_OK) {
        say(a, s, 5000, "not deleted: %s", tc_strerror(rc));
        return;
    }
    remove_files(a, &paths);
    lib_paths_free(&paths);
    app_library_changed(a);
    select_note(a, s, at);
    say(a, s, 4000, "note deleted");
}

static void delete_tape(app *a, libscreen *s, int64_t id)
{
    if (app_recording(a)) {
        app_notice(a, K_ORANGE, 5000, "recording: stop it first (S)");
        return;
    }
    if (a->has_pending && a->pending.tape_id == id) {      /* its row would take the waiting side with it */
        app_notice(a, K_ORANGE, 6000, "a recording of this tape waits in Review: save or discard it first");
        return;
    }
    lib_note *v = NULL;
    size_t n = 0;
    if (lib_notes_of_tape(a->lib, id, &v, &n) == TC_OK) {
        for (size_t i = 0; i < n; i++) app_transcribe_cancel(a, v[i].id);
        lib_notes_free(v, n);
    }
    app_play_drop(a, 0, id);
    lib_paths paths = { NULL, 0 };
    int rc = lib_tape_delete(a->lib, id, &paths);
    if (rc != TC_OK) {
        say(a, s, 5000, "not deleted: %s", tc_strerror(rc));
        return;
    }
    remove_files(a, &paths);
    lib_paths_free(&paths);
    app_library_changed(a);
    say(a, s, 4000, "tape deleted");
}

/* Whether the note is the last of its side: deleting it takes the original too. */
static int last_of_side(app *a, const lib_note *n)
{
    lib_note *v = NULL;
    size_t cnt = 0, same = 0;
    if (lib_notes_of_tape(a->lib, n->tape_id, &v, &cnt) != TC_OK) return 0;
    for (size_t i = 0; i < cnt; i++) same += v[i].side_id == n->side_id;
    lib_notes_free(v, cnt);
    return same == 1;
}

/* The Delete key asks once ("press Delete again"), as the menus do. */
static void del_clear(libscreen *s)
{
    if (!s->del_kind) return;
    s->del_kind = DEL_NONE;
    s->status[0] = 0;
    s->status_until = 0;
}

static void delete_key(app *a, libscreen *s)
{
    int kind = DEL_NONE, last = 0;
    int64_t id = 0;
    const char *name = "";
    if (s->focus == LF_LEFT && s->view == LV_TAPE && find_tape(s, s->view_tape)) {
        kind = DEL_TAPE;
        id = s->view_tape;
        name = find_tape(s, id)->name;
    } else if (s->focus == LF_CENTRE && s->n_notes) {
        kind = DEL_NOTE;
        id = s->notes[s->cur].id;
        name = *s->notes[s->cur].title ? s->notes[s->cur].title : "Untitled";
        last = last_of_side(a, &s->notes[s->cur]);
    }
    if (!kind) return;
    if (s->del_kind == kind && s->del_id == id && SDL_GetTicks() < s->del_until) {
        del_clear(s);
        if (kind == DEL_TAPE) delete_tape(a, s, id);
        else delete_note(a, s, id);
        return;
    }
    s->del_kind = kind;
    s->del_id = id;
    s->del_until = SDL_GetTicks() + 5000;
    say(a, s, 5000, "press Delete again to delete " LQUOTE "%s" RQUOTE "%s", name,
        last ? " and the recording of its side" : "");
}

/* The menus: a row's index is what it does. A row asked once (ctx_ask) is shown
 * as "Click again", so the menu is opened anew at the same place. */
enum { CT_RENAME, CT_DELETE };
enum { CN_PLAY, CN_RENAME, CN_TEXT, CN_COPY, CN_EXPORT, CN_VERSION, CN_MOVE, CN_DELETE };

static void tape_menu(app *a, libscreen *s)
{
    ui *u = &a->ui;
    if (!find_tape(s, s->ctx_id)) return;
    ui_menu_open(u, MENU_LIB_TAPE, 0, s->ctx_x, s->ctx_y, 0, 0, 0, 0);
    ui_menu_add(u, "Rename", "", 0);
    ui_menu_add(u, s->ctx_ask == CT_DELETE ? "Click again to delete" : "Delete tape", "del", s->ctx_ask == CT_DELETE);
}

static void note_menu(app *a, libscreen *s)
{
    ui *u = &a->ui;
    int i = note_index(s, s->ctx_id);
    if (i < 0) return;
    const lib_note *n = &s->notes[i];
    int playing = a->has_now && app_now_id(a) == n->id && player_state(a->pl) == PL_PLAYING;
    int has_text = n->has_transcript || n->transcript_at;
    int cleaned = a->has_now ? a->now_cleaned : a->prefer_cleaned;
    const char *text = tr_note_state(a->tr, n->id, NULL) != TR_NONE ? "Stop speech to text"
                     : s->ctx_ask == CN_TEXT ? "Click again to redo the text"
                     : has_text ? "Redo speech to text" : "Speech to text";
    ui_menu_open(u, MENU_LIB_NOTE, 0, s->ctx_x, s->ctx_y, 0, 0, 0, 0);
    ui_menu_add(u, playing ? "Pause" : "Play", "space", 0);
    ui_menu_add(u, "Rename", "e", 0);
    ui_menu_add(u, text, "t", s->ctx_ask == CN_TEXT);
    ui_menu_add(u, "Copy text", "c", 0);
    ui_menu_add(u, "Export these notes", "x", 0);
    ui_menu_add(u, cleaned ? "Hear the original" : "Hear the cleaned", "o", 0);
    ui_menu_add(u, "Move to tape" ELLIPSIS, "", 0);
    ui_menu_add(u, s->ctx_ask == CN_DELETE ? (last_of_side(a, n) ? "Click again: deletes the side's recording too"
                                                                  : "Click again to delete")
                                           : "Delete note", "del", s->ctx_ask == CN_DELETE);
}

/* The other tapes, in the browser's order. */
static void move_menu(app *a, libscreen *s)
{
    ui *u = &a->ui;
    int i = note_index(s, s->ctx_id);
    if (i < 0) return;
    ui_menu_open(u, MENU_LIB_MOVE, 0, s->ctx_x, s->ctx_y, 0, 0, 0, 0);
    int k = 0;
    for (size_t t = 0; t < s->n_tapes; t++) {
        if (s->tapes[t].id == s->notes[i].tape_id) continue;
        char count[24];
        snprintf(count, sizeof count, "%lld", (long long)s->tapes[t].note_count);
        ui_menu_add(u, s->tapes[t].name, count, 0);
        k++;
    }
    if (!k) ui_menu_add(u, "No other tape", "", 0);
}

static void ctx_open(app *a, libscreen *s, int menu, int64_t id, float x, float y)
{
    s->ctx_id = id;
    s->ctx_x = x;
    s->ctx_y = y;
    s->ctx_ask = -1;
    if (menu == MENU_LIB_TAPE) tape_menu(a, s);
    else if (menu == MENU_LIB_MOVE) move_menu(a, s);
    else note_menu(a, s);
}

static void move_note(app *a, libscreen *s, int64_t id, int64_t tape_id)
{
    int at = s->cur;
    const lib_tape *t = find_tape(s, tape_id);
    char name[96];
    snprintf(name, sizeof name, "%s", t ? t->name : "");
    int rc = lib_note_move(a->lib, id, tape_id);
    if (rc != TC_OK) {
        say(a, s, 5000, "not moved: %s", tc_strerror(rc));
        return;
    }
    app_library_changed(a);
    if (note_index(s, id) < 0) select_note(a, s, at);      /* it left this list */
    say(a, s, 4000, "moved to %s", name);
}

static void ctx_choose(app *a, libscreen *s, int menu, int index)
{
    if (menu == MENU_LIB_TAPE) {
        if (!find_tape(s, s->ctx_id)) return;
        if (index == CT_RENAME) {
            rename_start(a, s, s->ctx_id);
        } else if (index == CT_DELETE) {
            if (s->ctx_ask != CT_DELETE) {
                s->ctx_ask = CT_DELETE;
                tape_menu(a, s);
            } else {
                delete_tape(a, s, s->ctx_id);
            }
        }
        return;
    }
    int i = note_index(s, s->ctx_id);
    if (i < 0) return;
    if (menu == MENU_LIB_MOVE) {
        int k = 0;
        for (size_t t = 0; t < s->n_tapes; t++) {
            if (s->tapes[t].id == s->notes[i].tape_id) continue;
            if (k++ == index) {
                move_note(a, s, s->ctx_id, s->tapes[t].id);
                return;
            }
        }
        return;
    }
    set_focus(a, s, LF_CENTRE);
    select_note(a, s, i);                       /* the actions work on the chosen note */
    const lib_note *n = &s->notes[i];
    switch (index) {
    case CN_PLAY: toggle_play(a, s); break;
    case CN_RENAME: edit_start(a, s, FD_TITLE); break;
    case CN_TEXT: {
        int running = tr_note_state(a->tr, n->id, NULL) != TR_NONE;
        if (!running && (n->has_transcript || n->transcript_at) && app_has_model(a)) {
            if (s->ctx_ask != CN_TEXT) {        /* the text is replaced: ask once */
                s->ctx_ask = CN_TEXT;
                note_menu(a, s);
                break;
            }
            s->confirm_id = n->id;
        }
        text_button(a, s);
        break;
    }
    case CN_COPY: copy_text(a, s); break;
    case CN_EXPORT: export_ask(a, s); break;
    case CN_VERSION: app_set_cleaned(a, !(a->has_now ? a->now_cleaned : a->prefer_cleaned)); break;
    case CN_MOVE: move_menu(a, s); break;
    case CN_DELETE:
        if (s->ctx_ask != CN_DELETE) {
            s->ctx_ask = CN_DELETE;
            note_menu(a, s);
        } else {
            delete_note(a, s, n->id);
        }
        break;
    default: break;
    }
}

/* ---- drawing ---- */

static int in_rect(const lib_rect *r, float x, float y)
{
    return x >= r->x && x < r->x + r->w && y >= r->y && y < r->y + r->h;
}

/* A hit rectangle limited to the visible band [y0, y1). */
static void hit_band(ui *u, float x, float y, float w, float h, float y0, float y1, int id, int arg)
{
    float a = fmaxf(y, y0), b = fminf(y + h, y1);
    if (b > a) ui_hit(u, x, a, w, b - a, id, arg);
}

/* A browser row: name on the left, count on the right. */
static void browse_row(ui *u, float x, float y, float w, const char *name, const char *count, int on, int dim,
                       int id, int arg, float y0, float y1)
{
    if (y + ROW <= y0 || y >= y1) return;
    if (on) ui_rect(u, x, y, w, ROW, UK(u, K_KEY));
    ui_font b = ui_body(u), m = ui_f(T_MONO, 12);
    float cw = count && count[0] ? ui_str_w(u, m, count) : 0;
    ui_str_fit(u, b, x + 10, y + ROW / 2, w - 20 - (cw > 0 ? cw + 8 : 0), name,
               on ? UK(u, K_ACCENT) : dim ? UK(u, K_DIM) : UK(u, K_TEXT));
    if (cw > 0) ui_str(u, m, x + w - 10 - cw, y + ROW / 2, count, UK(u, K_DIM));
    hit_band(u, x, y, w, ROW, y0, y1, id, arg);
}

static void draw_browser(app *a, libscreen *s, float x, float y, float w, float h)
{
    ui *u = &a->ui;
    const ui_theme *t = u->t;
    s->r_browse = (lib_rect){ x, y, w, h };
    char meta[64], buf[96];
    snprintf(meta, sizeof meta, "%lld notes" DOT "%u tape%s", (long long)s->n_all, (unsigned)s->n_tapes,
             s->n_tapes == 1 ? "" : "s");
    float top = ui_panel(u, x, y, w, h, "Browser", meta);
    ui_hit(u, x, y, w, h, LH_BROWSE, 0);

    /* search */
    float fx = x + 8, fy = top + 8, fw = w - 16;
    int foc = s->focus == LF_SEARCH;
    ui_well(u, fx, fy, fw, 26, t->r_field, ui_hover(u, fx, fy, fw, 26));
    if (foc) ui_frame(u, fx, fy, fw, 26, t->r_field, UK(u, K_ACCENT));
    ui_icon(u, ICON_SEARCH, fx + 14, fy + 13, UK(u, K_DIM));
    ui_font b = ui_body(u);
    if (!s->search.len && !foc)
        ui_str_fit(u, b, fx + 28, fy + 13, fw - 36, "Search titles, tags and text", UK(u, K_PLACEHOLDER));
    else
        tf_draw(u, &s->search, b, fx + 28, fy + 13, fw - 36, UK(u, K_TEXT), foc);
    ui_hit(u, fx, fy, fw, 26, LH_SEARCH, 0);
    ui_tip(u, "Search \xC2\xB7 /");

    /* the bottom: library folder and Record a side */
    float bh = 10 + 14 + 3 + 18 + 16 + 10 + 30 + 10;
    float by = y + h - bh;
    float ly0 = fy + 26 + 6, ly1 = by;

    /* tapes and tags, scrolled if they do not fit */
    float content = ROW + ROW * (1 + (float)s->n_tapes + 1) + 10 + ROW + ROW * ((float)s->n_tags + 1);
    s->browse_h = ly1 - ly0;
    float maxs = fmaxf(0, content - s->browse_h);
    if (s->browse_scroll > maxs) s->browse_scroll = maxs;
    if (s->browse_scroll < 0) s->browse_scroll = 0;
    ui_clip(u, x + 1, ly0, w - 2, ly1 - ly0);
    float ry = ly0 - s->browse_scroll, rx = x + 1, rw = w - 2;
    ui_label(u, rx + 10, ry + ROW / 2, "Tapes", UK(u, K_DIM));
    ry += ROW;
    snprintf(buf, sizeof buf, "%lld", (long long)s->n_all);
    browse_row(u, rx, ry, rw, "All notes", buf, s->view == LV_ALL, 0, LH_ALL, 0, ly0, ly1);
    ry += ROW;
    for (size_t i = 0; i < s->n_tapes; i++) {
        const lib_tape *tp = &s->tapes[i];
        if (tp->note_count) snprintf(buf, sizeof buf, "%lld", (long long)tp->note_count);
        else snprintf(buf, sizeof buf, "empty");
        if (s->edit == LE_RENAME && tp->id == s->rename_id) {
            ui_rect(u, rx, ry, rw, ROW, UK(u, K_KEY));
            tf_draw(u, &s->newtape, b, rx + 10, ry + ROW / 2, rw - 20, UK(u, K_TEXT), 1);
            hit_band(u, rx, ry, rw, ROW, ly0, ly1, LH_RENAME, 0);
        } else {
            browse_row(u, rx, ry, rw, tp->name, buf, item_on(s, LI_TAPE, (int)i), 0, LH_TAPE, (int)i, ly0, ly1);
            ui_tip(u, "Right click: rename or delete the tape");
        }
        ry += ROW;
    }
    if (s->edit == LE_NEWTAPE) {
        ui_rect(u, rx, ry, rw, ROW, UK(u, K_KEY));
        ui_str(u, b, rx + 10, ry + ROW / 2, "+", UK(u, K_DIM));
        tf_draw(u, &s->newtape, b, rx + 22, ry + ROW / 2, rw - 32, UK(u, K_TEXT), 1);
        hit_band(u, rx, ry, rw, ROW, ly0, ly1, LH_NEWTAPE, 0);
    } else {
        browse_row(u, rx, ry, rw, "+ New tape", "", 0, 1, LH_NEWTAPE, 0, ly0, ly1);
    }
    ry += ROW + 10;
    ui_label(u, rx + 10, ry + ROW / 2, "Tags", UK(u, K_DIM));
    ry += ROW;
    for (size_t i = 0; i < s->n_tags; i++) {
        snprintf(buf, sizeof buf, "%lld", (long long)s->tags[i].count);
        browse_row(u, rx, ry, rw, s->tags[i].name, buf, item_on(s, LI_TAG, (int)i), 0, LH_TAG, (int)i, ly0, ly1);
        ry += ROW;
    }
    snprintf(buf, sizeof buf, "%lld", (long long)s->n_untagged);
    browse_row(u, rx, ry, rw, "untagged", buf, s->view == LV_UNTAGGED, 0, LH_UNTAGGED, 0, ly0, ly1);
    ui_unclip(u);

    /* library folder (changed in Preferences) */
    float cx = x + 10, cw = w - 20, cy = by + 10;
    ui_label(u, cx, cy + 7, "Library folder", UK(u, K_DIM));
    cy += 14 + 3;
    char where[1100];
    fmt_folder(where, sizeof where, a->root);
    ui_font m11 = ui_f(T_MONO, 11);
    char mid[1100];
    int cols = (int)(cw / fmaxf(1, ui_str_w(u, m11, "M")));
    fmt_middle(mid, sizeof mid, where, cols);
    ui_str_fit(u, m11, cx, cy + 9, cw, mid, UK(u, K_TEXT));
    cy += 18;
    app_free_text(a, buf, sizeof buf);
    ui_str_fit(u, ui_f(T_SANS, 11), cx, cy + 8, cw, buf, UK(u, K_DIM));
    cy += 16 + 10;
    ui_key_face(u, cx, cy, cw, 30, KEY_PLAIN, ui_hover(u, cx, cy, cw, 30));
    ui_font kf = { T_SEMI, (uint8_t)t->key_upper, (float)t->base_px, t->key_ls };
    float lw = 9 + 8 + ui_str_w(u, kf, "Record a side"), lx = cx + (cw - lw) / 2;
    ui_led(u, lx, cy + 15, 1, UK(u, K_RED), 1);
    ui_str(u, kf, lx + 17, cy + 15, "Record a side", UK(u, K_TEXT));
    ui_hit(u, cx, cy, cw, 30, LH_RECORD, 0);
}

static void view_names(const libscreen *s, char *strip, size_t scap, char *big, size_t bcap)
{
    const lib_tape *t = find_tape(s, s->view_tape);
    switch (s->view) {
    case LV_TAPE:
        snprintf(strip, scap, "Tape" DOT "%s", t ? t->name : "");
        snprintf(big, bcap, "%s", t ? t->name : "");
        break;
    case LV_TAG:
        snprintf(strip, scap, "Tag" DOT "%s", s->view_tag ? s->view_tag : "");
        snprintf(big, bcap, "%s", s->view_tag ? s->view_tag : "");
        break;
    case LV_UNTAGGED:
        snprintf(strip, scap, "Untagged");
        snprintf(big, bcap, "Untagged");
        break;
    case LV_SEARCH:
        snprintf(strip, scap, "Search");
        snprintf(big, bcap, LQUOTE "%s" RQUOTE, s->search.s);
        break;
    default:
        snprintf(strip, scap, "All notes");
        snprintf(big, bcap, "All notes");
        break;
    }
}

static void meta_line(const libscreen *s, char *out, size_t cap)
{
    double total = 0;
    int64_t digitized = 0;
    int64_t seen[64];
    int nt = 0, more = 0;
    for (size_t i = 0; i < s->n_notes; i++) {
        const lib_note *n = &s->notes[i];
        total += note_seconds(n);
        if (n->digitized_at > digitized) digitized = n->digitized_at;
        int found = 0;
        for (int k = 0; k < nt; k++)
            if (seen[k] == n->tape_id) found = 1;
        if (!found) {
            if (nt < 64) seen[nt++] = n->tape_id;
            else more = 1;
        }
    }
    char len[24];       /* under a minute in seconds: a first short test is not "0 min" */
    if (total > 0 && total < 59.5) snprintf(len, sizeof len, "%d s", (int)floor(total + 0.5));
    else snprintf(len, sizeof len, "%d min", (int)floor(total / 60 + 0.5));
    if (s->view == LV_TAPE) {
        const lib_tape *t = find_tape(s, s->view_tape);
        if (s->n_notes) {
            char date[32];
            fmt_date(date, sizeof date, digitized);
            snprintf(out, cap, "%u note%s" DOT "%s" DOT "%s" DOT "digitized %s", (unsigned)s->n_notes,
                     s->n_notes == 1 ? "" : "s", len, cass_label(t), date);
        } else {
            snprintf(out, cap, "%s" DOT "nothing saved from this tape yet", cass_label(t));
        }
    } else if (s->view == LV_SEARCH) {
        snprintf(out, cap, "%u found on %s%d tape%s", (unsigned)s->n_notes, more ? "over " : "", nt, nt == 1 ? "" : "s");
    } else {
        snprintf(out, cap, "%u note%s" DOT "%s on %s%d tape%s", (unsigned)s->n_notes, s->n_notes == 1 ? "" : "s",
                 len, more ? "over " : "", nt, nt == 1 ? "" : "s");
    }
}

/* Waveform bars of a note at count bars (NULL until computed). */
static int note_bars(app *a, const lib_note *n, float *out, int count)
{
    const float *pk = app_peaks(a, n, 1);
    if (!pk) return 0;
    peaks_to(pk, PLAYER_PEAKS, out, count);
    return 1;
}

static void draw_lanes(app *a, libscreen *s, float x, float y, float w)
{
    ui *u = &a->ui;
    const ui_theme *t = u->t;
    const lib_tape *tp = find_tape(s, s->view_tape);
    float lx = x + 92 + 8, lw = w - 100;
    s->r_lanes = (lib_rect){ lx, y, lw, 2 * LANE_H + 4 };
    double full = 0;
    for (int side = 0; side < 2; side++) {
        char c = side ? 'B' : 'A';
        float ry = y + side * (LANE_H + 4);
        double speed = 2.4, used = 0;
        int count = 0;
        for (size_t i = 0; i < s->n_notes; i++)
            if (s->notes[i].side == c) {
                speed = s->notes[i].speed_cms;
                used += note_seconds(&s->notes[i]);
                count++;
            }
        full = side_capacity(tp, speed);
        /* the side cell */
        ui_box(u, x, ry, 92, LANE_H, t->r_lane, UK(u, K_STRIP), UK(u, K_EDGE));
        char name[16], info[48], u1[16], u2[16];
        snprintf(name, sizeof name, "Side %c", c);
        int waiting = a->has_pending && a->pending.tape_id == s->view_tape && a->pending.side == c;
        if (count) {
            fmt_mmss(u1, sizeof u1, used);
            fmt_mmss(u2, sizeof u2, full);
            snprintf(info, sizeof info, "%s / %s", u1, u2);
        } else {
            snprintf(info, sizeof info, "%s", waiting ? "in review" : "empty");
        }
        ui_str(u, ui_f(T_SEMI, 12), x + 8, ry + LANE_H / 2 - 7, name, UK(u, K_TEXT));
        ui_str_fit(u, ui_f(T_MONO, 10), x + 8, ry + LANE_H / 2 + 8, 92 - 12, info, UK(u, K_DIM));
        /* the lane: a grid of sixths, the notes where they are on the side */
        ui_box(u, lx, ry, lw, LANE_H, t->r_lane, UK(u, K_WELL), UK(u, K_EDGE));
        float ix = lx + 1, iw = lw - 2;
        for (int k = 1; k < 6; k++) ui_rect(u, floorf(ix + iw * k / 6), ry + 1, 1, LANE_H - 2, UK(u, K_GRID));
        ui_clip(u, lx + 1, ry + 1, lw - 2, LANE_H - 2);
        float px0 = lx + 3, pw = lw - 6, last = px0 - 2;
        for (size_t i = 0; i < s->n_notes; i++) {
            const lib_note *n = &s->notes[i];
            if (n->side != c) continue;
            double st = note_start_s(n), len = note_seconds(n);
            float cx = px0 + (float)(st / full) * pw, cw = (float)(len / full) * pw;
            if (cx < last + 2) cx = last + 2;           /* never on top of the one before */
            if (cw < 3) cw = 3;
            if (cx >= px0 + pw) break;
            last = cx + cw;
            int on = (int)i == s->cur;
            float cy = ry + 3, ch = LANE_H - 6;
            ui_rrect(u, cx, cy, cw, ch, 2, on ? UK(u, K_ACCENTDIM) : UK(u, K_CLIPBODY));
            ui_clip(u, cx, cy, cw, ch);
            ui_rrect(u, cx, cy, cw, 15 + 2, 2, on ? UK(u, K_ACCENT) : UK(u, K_CLIPHEAD));
            ui_rect(u, cx, cy + 15, cw, 2, on ? UK(u, K_ACCENTDIM) : UK(u, K_CLIPBODY));
            ui_font hf = ui_f(T_SEMI, 10);
            if (cw > 12)
                ui_str_fit(u, hf, cx + 5, cy + 7.5f, cw - 7, *n->title ? n->title : "Untitled",
                           on ? UK(u, K_ONACCENT) : UK(u, K_TEXT));
            int nb = (int)lround(len / 9);
            if (nb < 6) nb = 6;
            int maxb = (int)((cw - 6 + 1) / 2);
            if (nb > maxb) nb = maxb;
            float bars[256];
            if (nb > 256) nb = 256;
            if (nb > 0 && note_bars(a, n, bars, nb))
                ui_bars(u, cx + 3, cy + 15 + 2, cw - 6, ch - 15 - 4, bars, nb, 1, 0, 0,
                        on ? UK(u, K_ACCENT) : UK(u, K_WAVE));
            ui_unclip(u);
            ui_hit(u, cx, cy, cw, ch, LH_CLIP, (int)i);
            ui_tip(u, *n->title ? n->title : "Untitled note");
        }
        ui_unclip(u);
    }
    /* the time axis under the lanes */
    float ay = y + 2 * LANE_H + 4 + 8;
    ui_font af = ui_f(T_MONO, 10);
    for (int k = 0; k <= 6; k++) {
        char lb[16];
        int sec = (int)lround(full * k / 6);
        snprintf(lb, sizeof lb, "%d:%02d", sec / 60, sec % 60);
        float fx = lx + lw * k / 6;
        if (k == 0) ui_str(u, af, fx, ay, lb, UK(u, K_DIM));
        else if (k == 6) ui_str_r(u, af, fx, ay, lb, UK(u, K_DIM));
        else ui_str_c(u, af, fx, ay, lb, UK(u, K_DIM));
    }
}

/* The table's columns at width w: #, Title, Where, Wave, Tags, Text, Time; the
 * wave and tags give way on narrow windows (0 width). */
static void table_cols(float x, float w, cols *c)
{
    float spec[7] = { 26, 0, 92, 104, 130, 40, 48 };
    cols_layout(c, x, w, spec, 7, 10, 12);
    if (c->w[1] < 170) {             /* without the tags */
        float s2[6] = { 26, 0, 92, 104, 40, 48 };
        cols_layout(c, x, w, s2, 6, 10, 12);
        if (c->w[1] < 150) {         /* and without the wave */
            float s3[5] = { 26, 0, 92, 40, 48 };
            cols_layout(c, x, w, s3, 5, 10, 12);
        }
    }
}

static void draw_table(app *a, libscreen *s, float x, float y, float w, float h)
{
    ui *u = &a->ui;
    cols c;
    table_cols(x, w, &c);
    int has_wave = c.n >= 6, has_tags = c.n == 7;
    const char *heads7[7] = { "#", "Title", "Where", "Wave", "Tags", "Text", "Time" };
    const char *heads6[6] = { "#", "Title", "Where", "Wave", "Text", "Time" };
    const char *heads5[5] = { "#", "Title", "Where", "Text", "Time" };
    table_head(u, x, y, w, &c, c.n == 7 ? heads7 : c.n == 6 ? heads6 : heads5, 1);
    float ry0 = y + 24, avail = h - 24;
    s->rows = avail >= NROW ? (int)(avail / NROW) : 1;
    int maxtop = (int)s->n_notes - s->rows;
    if (s->top > maxtop) s->top = maxtop;
    if (s->top < 0) s->top = 0;
    s->r_list = (lib_rect){ x, ry0, w, avail };
    ui_font b = ui_body(u), m = ui_f(T_MONO, 12), bs = ui_f(T_SEMI, (float)u->t->base_px);
    (void)bs;
    if (!s->n_notes) {
        const char *msg = s->view == LV_SEARCH ? "Nothing found"
                        : s->view == LV_TAPE ? "No notes on this tape" : "No notes here";
        ui_str(u, b, x + 14, ry0 + 14 + 8, msg, UK(u, K_DIM));
        if (s->view == LV_TAPE)
            ui_key(u, x + 14, ry0 + 14 + 16 + 10, 0, 30, "Record a side of this tape", KEY_PLAIN, 0, LH_RECORD_HERE, 0);
        return;
    }
    int64_t now_id = app_now_id(a);
    int running = a->has_now && player_state(a->pl) == PL_PLAYING;
    ui_clip(u, x, ry0, w, avail);
    for (int r = 0; r < s->rows + 1 && s->top + r < (int)s->n_notes; r++) {
        int i = s->top + r;
        const lib_note *n = &s->notes[i];
        float ry = ry0 + (float)r * NROW, cy = ry + NROW / 2 - 0.5f;
        int on = i == s->cur, playing = n->id == now_id && running;
        if (on) ui_rect(u, x, ry, w, NROW, UK(u, K_KEY));
        ui_rect(u, x, ry + NROW - 1, w, 1, UK(u, K_ROWLINE));
        uint32_t c1 = on ? UK(u, K_ACCENT) : UK(u, K_DIM), c2 = on ? UK(u, K_ACCENT) : UK(u, K_TEXT),
                 c3 = on ? UK(u, K_KEYTEXT) : UK(u, K_DIM);
        char buf[64];
        if (playing) snprintf(buf, sizeof buf, TRI);
        else snprintf(buf, sizeof buf, "%02d", i + 1);
        ui_str(u, m, c.x[0], cy, buf, c1);
        ui_str_fit(u, b, c.x[1], cy, c.w[1], *n->title ? n->title : "Untitled", c2);
        if (s->view == LV_TAPE) {
            snprintf(buf, sizeof buf, "side %c", n->side);
        } else {
            const lib_tape *tp = find_tape(s, n->tape_id);
            const char *tn = tp ? tp->name : "";
            if (!strncmp(tn, "Tape ", 5)) snprintf(buf, sizeof buf, "T%s" DOT "side %c", tn + 5, n->side);
            else snprintf(buf, sizeof buf, "%s" DOT "side %c", tn, n->side);
        }
        ui_str_fit(u, b, c.x[2], cy, c.w[2], buf, c3);
        int k = 3;
        if (has_wave) {
            const float *pk = app_peaks(a, n, 0);
            if (pk) ui_bars(u, c.x[k], cy - 8, fminf(95, c.w[k]), 16, pk, 24, 1, 0, 0, on ? UK(u, K_ACCENT) : UK(u, K_DIM));
            k++;
        }
        if (has_tags) {
            const char *tags = s->note_tags[i] && *s->note_tags[i] ? s->note_tags[i] : DASH;
            ui_str_fit(u, b, c.x[k], cy, c.w[k], tags, c3);
            k++;
        }
        int pct = 0;
        tr_state ts = tr_note_state(a->tr, n->id, &pct);
        if (ts == TR_RUNNING) ui_str(u, b, c.x[k], cy, "...", UK(u, K_ACCENT));
        else if (ts == TR_QUEUED) ui_str(u, b, c.x[k], cy, "...", UK(u, K_DIM));
        else ui_str(u, b, c.x[k], cy, n->has_transcript ? "yes" : DASH, n->has_transcript ? UK(u, K_GREEN) : UK(u, K_DIM));
        k++;
        fmt_mmss(buf, sizeof buf, note_seconds(n));
        ui_str_r(u, m, c.x[k] + c.w[k], cy, buf, c2);
        hit_band(u, x, ry, w, NROW, ry0, ry0 + avail, LH_ROW, i);
        ui_tip(u, "Right click: play, rename, move, delete" ELLIPSIS);
    }
    ui_unclip(u);
}

static void draw_centre(app *a, libscreen *s, float x, float y, float w, float h)
{
    ui *u = &a->ui;
    char strip[300], big[300], meta[300];
    view_names(s, strip, sizeof strip, big, sizeof big);
    meta_line(s, meta, sizeof meta);
    int maps = s->view == LV_TAPE && s->n_tapes;
    float hh = UI_STRIP + 1 + 12 + 30 + 10 + (maps ? 2 * LANE_H + 4 + 16 + 10 : 0);
    float top = ui_panel(u, x, y, w, hh, strip, meta);
    ui_hit(u, x, y, w, hh, LH_LIST, 0);

    /* name and the buttons for the whole list */
    float bx = x + w - 14, cy = top + 12 + 15;
    char lb[64];
    if (s->n_notes) {
        const char *ex = s->exporting ? "Exporting" ELLIPSIS : "Export";
        float ew = ui_key_w(u, ex);
        bx -= ew;
        ui_key(u, bx, cy - 15, ew, 30, ex, KEY_PLAIN, s->exporting, LH_EXPORT, 0);
        ui_tip(u, "Sound files with their text into a folder \xC2\xB7 X");
        int need = count_need(a, s), ti = 0, tn = 0, tpct = 0;
        int busy = a->tr && tr_busy(a->tr, &ti, &tn, &tpct);
        if (need) snprintf(lb, sizeof lb, "Speech to text" DOT "%d note%s", need, need == 1 ? "" : "s");
        else snprintf(lb, sizeof lb, "Speech to text" DOT "%s", busy ? "working" : "done");
        float tw = ui_key_w(u, lb);
        bx -= 6 + tw;
        ui_key(u, bx, cy - 15, tw, 30, lb, KEY_PLAIN, !need, LH_TXALL, 0);
        ui_tip(u, "Turn the speech of every note here into text \xC2\xB7 Shift+T");
    }
    ui_font bf = { T_SEMI, 1, 24, 0.02f };
    ui_str_fit(u, bf, x + 14, cy, bx - 16 - (x + 14), big, UK(u, K_TEXT));
    if (maps) draw_lanes(a, s, x + 14, top + 12 + 30 + 10, w - 28);

    /* the notes */
    float ny = y + hh + 8, nh = h - hh - 8;
    char hint[64] = "";
    if (s->n_notes) snprintf(hint, sizeof hint, "%d of %u", s->cur + 1, (unsigned)s->n_notes);
    float ntop = ui_panel(u, x, ny, w, nh, "Notes", hint);
    ui_hit(u, x, ny, w, nh, LH_LIST, 1);
    draw_table(a, s, x + 1, ntop, w - 2, ny + nh - 1 - ntop);
}

/* One editable line of the inspector's details. */
static void detail_field(app *a, libscreen *s, int fd, float x, float y, float w, const char *value,
                         const char *placeholder)
{
    ui *u = &a->ui;
    ui_font b = ui_body(u);
    int editing = s->edit == LE_DETAILS && s->field == fd;
    ui_well(u, x, y, w, 24, u->t->r_field, ui_hover(u, x, y, w, 24));
    if (editing) {
        ui_frame(u, x, y, w, 24, u->t->r_field, UK(u, K_ACCENT));
        tf_draw(u, &s->fields[fd], b, x + 8, y + 12, w - 16, UK(u, K_TEXT), 1);
    } else if (s->edit == LE_DETAILS) {
        ui_str_fit(u, b, x + 8, y + 12, w - 16, s->fields[fd].s, UK(u, K_TEXT));
    } else if (value && value[0]) {
        ui_str_fit(u, b, x + 8, y + 12, w - 16, value, UK(u, K_TEXT));
    } else {
        ui_str_fit(u, b, x + 8, y + 12, w - 16, placeholder, UK(u, K_PLACEHOLDER));
    }
    ui_hit(u, x, y, w, 24, LH_FIELD, fd);
}

static void draw_inspector(app *a, libscreen *s, float x, float y, float w, float h)
{
    ui *u = &a->ui;
    const ui_theme *t = u->t;
    const lib_note *n = s->n_notes ? &s->notes[s->cur] : NULL;
    char meta[96] = "", buf[300], b2[32];
    if (n) {
        fmt_mmss(b2, sizeof b2, note_seconds(n));
        snprintf(meta, sizeof meta, "%s" DOT "%.1f cm/s", b2, n->speed_cms);
    }
    float top = ui_panel(u, x, y, w, h, "Inspector", meta);
    ui_hit(u, x, y, w, h, LH_INSPECT, 0);
    ui_font b = ui_body(u);
    float cx = x + 12, cw = w - 24, cy = top + 12, bottom = y + h - 12;
    if (!n) {
        ui_str(u, b, cx, cy + 8, "No note selected", UK(u, K_DIM));
        s->r_text = (lib_rect){ 0, 0, 0, 0 };
        return;
    }
    const lib_tape *tp = find_tape(s, n->tape_id);

    /* title, editable in place */
    ui_font tf = ui_f(T_SEMI, 16);
    if (s->edit == LE_DETAILS && s->field == FD_TITLE) {
        ui_rrect(u, cx - 4, cy, cw + 8, 22, t->r_field, UK(u, K_WELL));
        tf_draw(u, &s->fields[FD_TITLE], tf, cx, cy + 11, cw, UK(u, K_ACCENT), 1);
    } else {
        const char *title = s->edit == LE_DETAILS ? s->fields[FD_TITLE].s : n->title;
        ui_str_fit(u, tf, cx, cy + 11, cw, *title ? title : "Untitled note", *title ? UK(u, K_ACCENT) : UK(u, K_PLACEHOLDER));
    }
    ui_hit(u, cx - 4, cy, cw + 8, 22, LH_FIELD, FD_TITLE);
    ui_tip(u, "Click to rename \xC2\xB7 E");
    cy += 22 + 4;
    snprintf(buf, sizeof buf, "%s" DOT "side %c" DOT "note %d of %d", tp ? tp->name : "", n->side, s->side_k, s->side_n);
    ui_str_fit(u, b, cx, cy + 8, cw, buf, UK(u, K_DIM));
    cy += 16 + 10 + 4;

    /* details */
    ui_label(u, cx, cy + 7, "Details", UK(u, K_DIM));
    cy += 14 + 10;
    float vx = cx + 76, vw = cw - 76;
    ui_str(u, b, cx, cy + 12, "Tags", UK(u, K_DIM));
    detail_field(a, s, FD_TAGS, vx, cy, vw, s->note_tags[s->cur], "Add tags, with commas");
    cy += 24 + 6;
    ui_str(u, b, cx, cy + 12, "Recorded", UK(u, K_DIM));
    detail_field(a, s, FD_RECORDED, vx, cy, vw, n->recorded_text, "When it was said");
    cy += 24 + 6;
    ui_str(u, b, cx, cy + 12, "Notes", UK(u, K_DIM));
    detail_field(a, s, FD_NOTES, vx, cy, vw, n->notes_text, "Your own notes");
    cy += 24 + 6;
    ui_str(u, b, cx, cy + 8, "Digitized", UK(u, K_DIM));
    fmt_date(b2, sizeof b2, n->digitized_at);
    if (s->orig_kind[0]) snprintf(buf, sizeof buf, "%s" DOT "%s", b2, s->orig_kind);   /* and the original's file */
    else snprintf(buf, sizeof buf, "%s", b2);
    if (s->orig_kind[0] && ui_str_w(u, b, buf) > vw) {      /* too long for one line: the files under the date */
        ui_str_fit(u, b, vx, cy + 8, vw, b2, UK(u, K_TEXT));
        cy += 16;
        ui_str_fit(u, b, vx, cy + 8, vw, s->orig_kind, UK(u, K_TEXT));
    } else {
        ui_str_fit(u, b, vx, cy + 8, vw, buf, UK(u, K_TEXT));
    }
    cy += 16 + 6;
    ui_str(u, b, cx, cy + 8, "Sound", UK(u, K_DIM));
    if (!s->orig_ok) snprintf(buf, sizeof buf, "%s", n->cleaned_path ? "cleaned copy" DOT "original missing" : "original missing");
    else snprintf(buf, sizeof buf, "%s", n->cleaned_path ? "cleaned copy" DOT "original kept" : "original, as on the tape");
    ui_str_fit(u, b, vx, cy + 8, vw, buf, s->orig_ok ? UK(u, K_TEXT) : UK(u, K_ORANGE));
    cy += 16 + 10 + 4;

    /* text: the button, language and quality */
    int pct = 0;
    tr_state ts = tr_note_state(a->tr, n->id, &pct);
    ui_label(u, cx, cy + 15, "Text", UK(u, K_DIM));
    const char *lb;
    int kind = KEY_PLAIN, dim = 0;
    if (ts == TR_RUNNING) {
        snprintf(buf, sizeof buf, "Working" ELLIPSIS " %d %%", pct);
        lb = buf;
    } else if (ts == TR_QUEUED) {
        lb = "Waiting" ELLIPSIS;
    } else if (s->confirm_id == n->id) {
        lb = "Replace the text? Click again";
        kind = KEY_GO;
    } else if (n->has_transcript || n->transcript_at) {
        lb = "Redo speech to text";
    } else {
        lb = "Speech to text";
        kind = app_has_model(a) ? KEY_GO : KEY_PLAIN;
        dim = !app_has_model(a);
    }
    float kw = ui_key_w(u, lb);
    ui_key(u, cx + cw - kw, cy, kw, 30, lb, kind, dim, LH_TX, 0);
    ui_tip(u, ts != TR_NONE ? "Click to stop" : "Turn the speech of this note into text \xC2\xB7 T");
    cy += 30 + 10;
    char lang[64];
    lang_value(a, lang, sizeof lang);
    s->r_lang = (lib_rect){ cx, cy, cw, 26 };
    ui_dd(u, cx, cy, cw, 26, "Language", lang, LH_DD_LANG, 0);
    cy += 26 + 10;
    s->r_quality = (lib_rect){ cx, cy, cw, 26 };
    ui_dd(u, cx, cy, cw, 26, "Quality", quality_value(a), LH_DD_QUALITY, 0);
    cy += 26 + 10;
    ui_rect(u, cx, cy, cw, 1, UK(u, K_ROWLINE));
    cy += 1 + 10;

    /* the text, line by line with its time on the note */
    float vh = bottom - cy;
    s->r_text = (lib_rect){ cx, cy, cw, vh };
    s->tr_view_h = vh;
    size_t ns;
    const lib_segment *segs = shown_segs(s, &ns);
    if (!ns) {
        const char *msg = ts != TR_NONE ? "Speech to text is working" ELLIPSIS
                        : !app_has_model(a) ? "No speech model installed: choose Quality"
                        : n->transcript_at ? "No speech found" : "No text";
        ui_str_fit(u, b, cx, cy + 8, cw, msg, UK(u, K_DIM));
        return;
    }
    int playing_seg = -1;
    if (app_now_id(a) == n->id) {
        double ms = app_now_pos(a) * 1000;
        for (size_t k = 0; k < ns; k++)
            if ((double)segs[k].t0_ms <= ms) playing_seg = (int)k;
    }
    /* read along: the text follows the playing line until the user scrolls */
    if (s->tr_follow && playing_seg >= 0 && playing_seg != s->tr_follow_seg && s->edit != LE_LINE) {
        s->tr_follow_seg = playing_seg;
        seg_move(a, s, playing_seg);
    }
    s->tr_content_h = seg_layout(a, s, ns, NULL);
    float maxs = fmaxf(0, s->tr_content_h - vh);
    if (s->tr_scroll > maxs) s->tr_scroll = maxs;
    if (s->tr_scroll < 0) s->tr_scroll = 0;
    ui_clip(u, x + 1, cy, w - 2, vh);
    float sy = cy - s->tr_scroll, tw = line_w(s);
    ui_font m = ui_f(T_MONO, 12);
    for (size_t k = 0; k < ns; k++) {
        ui_span lines[64];
        int editing = s->edit == LE_LINE && (int)k == s->tr_cur;
        int nl = editing ? 1 : ui_wrap(u, b, segs[k].text, tw, lines, 64);
        if (nl < 1) nl = 1;
        if (nl > 64) nl = 64;
        float sh = (float)nl * LINE_H;
        if (sy + sh >= cy && sy < bottom) {
            int lit = (int)k == playing_seg;
            if (s->focus == LF_RIGHT && (int)k == s->tr_cur && s->edit == LE_NONE)
                ui_rect(u, x + 1, sy - 3, w - 2, sh + 6, UK(u, K_KEY));
            fmt_mmss(b2, sizeof b2, (double)segs[k].t0_ms / 1000.0);
            ui_str(u, m, cx, sy + LINE_H / 2, b2, lit ? UK(u, K_ACCENT) : UK(u, K_DIM));
            if (editing) {
                ui_rrect(u, cx + 44, sy - 3, cw - 44, LINE_H + 6, t->r_field, UK(u, K_WELL));
                tf_draw(u, &s->line, b, cx + 46, sy + LINE_H / 2, cw - 48, UK(u, K_TEXT), 1);
            } else {
                for (int l = 0; l < nl; l++)
                    ui_strn(u, b, cx + 46, sy + LINE_H / 2 + (float)l * LINE_H, segs[k].text + lines[l].start,
                            lines[l].len, lit ? UK(u, K_ACCENT) : UK(u, K_TEXT));
            }
            hit_band(u, x + 1, sy - 3, w - 2, sh + 6, cy, bottom, LH_LINE, (int)k);
            ui_tip(u, "Click to hear from here, double click to correct");
        }
        sy += sh + 6;
    }
    ui_unclip(u);
}

static void draw_player(app *a, libscreen *s, float x, float y, float w, float h)
{
    ui *u = &a->ui;
    ui_panel(u, x, y, w, h, NULL, NULL);
    ui_hit(u, x, y, w, h, LH_PLAYER, 0);
    int loaded = a->has_now;
    const lib_note *n = loaded ? &a->now : s->n_notes ? &s->notes[s->cur] : NULL;
    const char *tape = loaded ? a->now_tape : "";
    if (!loaded && n) {
        const lib_tape *t = find_tape(s, n->tape_id);
        tape = t ? t->name : "";
    }
    ui_font b = ui_body(u), bs = ui_f(T_SEMI, (float)u->t->base_px), m = ui_f(T_MONO, 12);
    float cy = y + h / 2, cx = x + 14, right = x + w - 14;
    char buf[300];

    /* right to left: volume, play through, version */
    ui_font lb = ui_label_font(u);
    float vw = fmaxf(ui_str_w(u, lb, "Volume"), ui_str_w(u, m, "100 %"));
    float kx = right - vw - 8 - 44;
    ui_knob(u, kx, cy - 22, a->set.volume / 100.0f, 20, LH_VOLUME, 0);
    ui_tip(u, "Volume \xC2\xB7 drag or turn; double click: 67 %");
    ui_label(u, kx + 52, cy - 8, "Volume", UK(u, K_DIM));
    snprintf(buf, sizeof buf, "%d %%", a->set.volume);
    ui_str(u, m, kx + 52, cy + 8, buf, UK(u, K_TEXT));
    float dx = kx - 18 - 196;
    char out[256];
    output_value(a, out, sizeof out);
    s->r_out = (lib_rect){ dx, cy - 13, 196, 26 };
    ui_dd(u, dx, cy - 13, 196, 26, "Play through", out, LH_DD_OUT, 0);
    const char *ver[2] = { "Original", "Cleaned" };
    float sw = ui_seg_w(u, ver, 2, 10), sx = dx - 18 - sw;
    int has_clean = n && n->cleaned_path;
    int on_clean = loaded ? a->now_cleaned : (a->prefer_cleaned && has_clean);
    ui_seg(u, sx, cy - 12, sw, 24, ver, 2, on_clean, has_clean ? 0 : 2, LH_VERSION);
    ui_tip(u, "Original or cleaned \xC2\xB7 O");

    /* left: what plays */
    if (n) {
        ui_str_fit(u, bs, cx, cy - 8, 220, *n->title ? n->title : "Untitled note", UK(u, K_TEXT));
        snprintf(buf, sizeof buf, "%s" DOT "side %c", tape, n->side);
        ui_str_fit(u, b, cx, cy + 8, 220, buf, UK(u, K_DIM));
    } else {
        ui_str(u, b, cx, cy, "Nothing picked", UK(u, K_DIM));
    }

    /* the waveform in between */
    double pos = loaded ? app_now_pos(a) : 0, len = loaded ? app_now_len(a) : 0;
    if (len <= 0 && n) len = note_seconds(n);
    fmt_mmss(buf, sizeof buf, pos);
    float px = cx + 220 + 18;
    float pw = ui_str(u, m, px, cy, buf, UK(u, K_TEXT));
    fmt_mmss(buf, sizeof buf, len);
    float lw_ = ui_str_w(u, m, buf), lx = sx - 18 - lw_;
    ui_str(u, m, lx, cy, buf, UK(u, K_DIM));
    float wx = px + pw + 18, ww = lx - 18 - wx;
    if (ww > 20) {
        ui_box(u, wx, cy - 22, ww, 44, u->t->r_lane, UK(u, K_WELL), UK(u, K_EDGE));
        s->r_scrub = (lib_rect){ wx, cy - 22, ww, 44 };
        const float *pk = loaded ? player_peaks(a->pl) : NULL;
        if (!pk && n) pk = app_peaks(a, n, 1);
        if (pk) {
            int played = len > 0 ? (int)lround(pos / len * PLAYER_PEAKS) : 0;
            ui_bars(u, wx + 5, cy - 18, ww - 10, 36, pk, PLAYER_PEAKS, 1, played, UK(u, K_ACCENT), UK(u, K_DIM));
        }
        if (n) {
            ui_hit(u, wx, cy - 22, ww, 44, LH_SCRUB, 0);
            ui_tip(u, "Click or drag to move in the note");
        }
    } else {
        s->r_scrub = (lib_rect){ 0, 0, 0, 0 };
    }
}

static void lib_draw(app *a, void *st, float x, float y, float w, float h)
{
    libscreen *s = st;
    float mh = h - PLAYER_H - 8, cw = w - BROWSE_W - INSPECT_W - 16;
    draw_browser(a, s, x, y, BROWSE_W, mh);
    draw_centre(a, s, x + BROWSE_W + 8, y, cw, mh);
    draw_inspector(a, s, x + w - INSPECT_W, y, INSPECT_W, mh);
    draw_player(a, s, x, y + mh + 8, w, PLAYER_H);
}

/* ---- input ---- */

static void scrub_to(app *a, libscreen *s, float mx)
{
    lib_rect r = s->r_scrub;
    if (r.w <= 0) return;
    double f = (mx - r.x - 5) / (r.w - 10);
    f = f < 0 ? 0 : f > 1 ? 1 : f;
    if (a->has_now && s->n_notes && app_now_id(a) == s->notes[s->cur].id) {
        double len = app_now_len(a);
        if (len > 0) app_seek(a, f * len);
    } else if (a->has_now && !s->n_notes) {
        double len = app_now_len(a);
        if (len > 0) app_seek(a, f * len);
    } else if (s->n_notes) {
        play_from(a, s, s->cur, f * note_seconds(&s->notes[s->cur]));
    }
}

static void row_click(app *a, libscreen *s, int i, int clicks)
{
    if (i == s->cur && clicks == 1) {
        toggle_play(a, s);              /* click the chosen note again: play or pause */
        return;
    }
    select_note(a, s, i);
    if (clicks >= 2) play_from(a, s, i, 0);
}

static int on_key(app *a, libscreen *s, const SDL_Event *e)
{
    SDL_Keycode k = e->key.key;
    SDL_Keymod mod = e->key.mod;
    if (s->edit == LE_LINE) {
        int r = tf_event(&s->line, e);
        if (r == TF_ENTER) line_edit_end(a, s, 1);
        else if (r == TF_ESCAPE) line_edit_end(a, s, 0);
        return 1;
    }
    if (s->edit == LE_DETAILS) {
        int r = tf_event(&s->fields[s->field], e);
        if (r == TF_ENTER) edit_commit(a, s);
        else if (r == TF_ESCAPE) edit_cancel(a, s);
        else if (r == TF_TAB) s->field = (s->field + 1) % FD_COUNT;
        else if (r == TF_BACKTAB) s->field = (s->field + FD_COUNT - 1) % FD_COUNT;
        return 1;
    }
    if (s->edit == LE_RENAME) {
        int r = tf_event(&s->newtape, e);
        if (r == TF_ENTER) rename_end(a, s, 1);
        else if (r == TF_ESCAPE) rename_end(a, s, 0);
        return 1;
    }
    if (s->edit == LE_NEWTAPE) {
        int r = tf_event(&s->newtape, e);
        if (r == TF_ENTER) newtape_commit(a, s);
        else if (r == TF_ESCAPE) newtape_cancel(a, s);
        return 1;
    }
    if (s->focus == LF_SEARCH) {
        if (k == SDLK_DOWN || k == SDLK_RETURN || k == SDLK_KP_ENTER || k == SDLK_TAB) {
            set_focus(a, s, LF_CENTRE);
            return 1;
        }
        int r = tf_event(&s->search, e);
        if (r == TF_ESCAPE) {
            search_clear(a, s);
            set_focus(a, s, LF_CENTRE);
        } else if (r == TF_CHANGED) {
            apply_search(a, s);
        }
        return 1;
    }
    if (k != SDLK_DELETE && !(k >= SDLK_LCTRL && k <= SDLK_RGUI)) del_clear(s);
    if (mod & (SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_GUI)) return 0;
    switch (k) {
    case SDLK_DELETE: delete_key(a, s); break;
    case SDLK_TAB: {
        int back = (mod & SDL_KMOD_SHIFT) != 0;
        set_focus(a, s, (s->focus + (back ? 2 : 1)) % 3);
        break;
    }
    case SDLK_SLASH: set_focus(a, s, LF_SEARCH); break;
    case SDLK_E:
        if (s->focus == LF_RIGHT && s->n_segs) line_edit_start(a, s, s->tr_cur);
        else edit_start(a, s, FD_TITLE);
        break;
    case SDLK_T:
        if (mod & SDL_KMOD_SHIFT) text_all(a, s);
        else text_button(a, s);
        break;
    case SDLK_X: export_ask(a, s); break;
    case SDLK_O: app_set_cleaned(a, !(a->has_now ? a->now_cleaned : a->prefer_cleaned)); break;
    case SDLK_C: copy_text(a, s); break;
    case SDLK_SPACE: toggle_play(a, s); break;
    case SDLK_S: app_stop(a); break;
    case SDLK_LEFT: case SDLK_RIGHT:
        if (a->has_now) app_seek(a, app_now_pos(a) + (k == SDLK_LEFT ? -5 : 5));
        break;
    case SDLK_ESCAPE:
        if (s->view == LV_SEARCH) search_clear(a, s);
        break;
    case SDLK_UP: case SDLK_DOWN: case SDLK_PAGEUP: case SDLK_PAGEDOWN: case SDLK_HOME: case SDLK_END: {
        int page = s->rows > 1 ? s->rows - 1 : 1;
        int d = k == SDLK_UP ? -1 : k == SDLK_DOWN ? 1 : k == SDLK_PAGEUP ? -page : k == SDLK_PAGEDOWN ? page : 0;
        int to_end = k == SDLK_HOME ? -1 : k == SDLK_END ? 1 : 0;
        if (s->focus == LF_LEFT) {
            browse_move(a, s, d ? (d < 0 ? -1 : 1) : to_end);
        } else if (s->focus == LF_RIGHT) {
            size_t n;
            shown_segs(s, &n);
            s->tr_follow = 0;
            seg_move(a, s, to_end < 0 ? 0 : to_end > 0 ? (int)n - 1 : s->tr_cur + d);
        } else {
            select_note(a, s, to_end < 0 ? 0 : to_end > 0 ? (int)s->n_notes - 1 : s->cur + d);
        }
        break;
    }
    case SDLK_RETURN: case SDLK_KP_ENTER:
        if (s->focus == LF_RIGHT) seek_segment(a, s, s->tr_cur);
        else play_from(a, s, s->cur, 0);
        break;
    default: return 0;
    }
    return 1;
}

static int on_text(app *a, libscreen *s, const SDL_Event *e)
{
    if (s->edit == LE_LINE) tf_event(&s->line, e);
    else if (s->edit == LE_DETAILS) tf_event(&s->fields[s->field], e);
    else if (s->edit == LE_NEWTAPE || s->edit == LE_RENAME) tf_event(&s->newtape, e);
    else if (s->focus == LF_SEARCH) {
        if (tf_event(&s->search, e) == TF_CHANGED) apply_search(a, s);
    } else return 0;
    return 1;
}

static void open_dd(app *a, int id, const lib_rect *r, int up, int right)
{
    int menu = id == LH_DD_LANG ? MENU_LANG : id == LH_DD_QUALITY ? MENU_QUALITY : MENU_OUTPUT;
    if (ui_menu_is_open(&a->ui, menu)) {
        ui_menu_close(&a->ui);
        return;
    }
    if (id == LH_DD_LANG) menu_language(a, r->x, r->y, r->w, r->h, up, right);
    else if (id == LH_DD_QUALITY) menu_quality(a, r->x, r->y, r->w, r->h, up, right);
    else menu_output(a, r->x, r->y, r->w, r->h, up, right);
}

static int on_click(app *a, libscreen *s, const SDL_MouseButtonEvent *bt)
{
    if (bt->button != SDL_BUTTON_LEFT) return 0;
    const ui_hitbox *h = ui_hit_at(&a->ui, bt->x, bt->y);
    int id = h ? h->id : 0, arg = h ? h->arg : 0;
    if (s->edit == LE_LINE) {
        line_edit_end(a, s, 1);             /* a click elsewhere saves */
        if (id == LH_LINE) return 1;
    }
    if (s->edit == LE_DETAILS && id != LH_FIELD) edit_commit(a, s);
    if (s->edit == LE_NEWTAPE && id != LH_NEWTAPE) newtape_cancel(a, s);
    if (s->edit == LE_RENAME && id != LH_RENAME) rename_end(a, s, 1);
    del_clear(s);
    if (id != LH_TX) s->confirm_id = 0;
    switch (id) {
    case LH_BROWSE: set_focus(a, s, LF_LEFT); break;
    case LH_SEARCH: set_focus(a, s, LF_SEARCH); break;
    case LH_ALL: set_focus(a, s, LF_LEFT); set_view(a, s, LV_ALL, 0, NULL); break;
    case LH_TAPE:
        set_focus(a, s, LF_LEFT);
        if (!item_on(s, LI_TAPE, arg)) set_view(a, s, LV_TAPE, s->tapes[arg].id, NULL);
        break;
    case LH_NEWTAPE:
        if (s->edit != LE_NEWTAPE) newtape_start(a, s);
        break;
    case LH_TAG:
        set_focus(a, s, LF_LEFT);
        if (!item_on(s, LI_TAG, arg)) set_view(a, s, LV_TAG, 0, s->tags[arg].name);
        break;
    case LH_UNTAGGED: set_focus(a, s, LF_LEFT); set_view(a, s, LV_UNTAGGED, 0, NULL); break;
    case LH_RECORD:
        if (s->view == LV_TAPE) record_select(a, s->view_tape, 0, 0);
        app_set_tab(a, TAB_RECORD);
        break;
    case LH_RECORD_HERE:
        record_select(a, s->view_tape, 0, 0);
        app_set_tab(a, TAB_RECORD);
        break;
    case LH_LIST: set_focus(a, s, LF_CENTRE); break;
    case LH_TXALL: text_all(a, s); break;
    case LH_EXPORT: export_ask(a, s); break;
    case LH_CLIP: case LH_ROW:
        set_focus(a, s, LF_CENTRE);
        row_click(a, s, arg, bt->clicks);
        break;
    case LH_INSPECT: set_focus(a, s, LF_RIGHT); break;
    case LH_RENAME: break;
    case LH_FIELD:
        if (s->edit == LE_DETAILS) s->field = arg;
        else edit_start(a, s, arg);
        break;
    case LH_TX: text_button(a, s); break;
    case LH_DD_LANG: open_dd(a, LH_DD_LANG, &s->r_lang, 0, 0); break;
    case LH_DD_QUALITY: open_dd(a, LH_DD_QUALITY, &s->r_quality, 0, 0); break;
    case LH_DD_OUT: open_dd(a, LH_DD_OUT, &s->r_out, 1, 1); break;
    case LH_LINE:
        set_focus(a, s, LF_RIGHT);
        if (bt->clicks >= 2) {
            line_edit_start(a, s, arg);
        } else {
            s->tr_cur = arg;
            seek_segment(a, s, arg);
        }
        break;
    case LH_SCRUB: s->scrubbing = 1; scrub_to(a, s, bt->x); break;
    case LH_VERSION:
        if (arg == 0) {
            app_set_cleaned(a, 0);
        } else {
            const lib_note *n = a->has_now ? &a->now : s->n_notes ? &s->notes[s->cur] : NULL;
            if (n && n->cleaned_path) app_set_cleaned(a, 1);
        }
        break;
    default: break;
    }
    return 1;
}

/* Right click: picks what it is on and opens that thing's menu there. */
static int on_context(app *a, libscreen *s, const SDL_MouseButtonEvent *bt)
{
    const ui_hitbox *h = ui_hit_at(&a->ui, bt->x, bt->y);
    int id = h ? h->id : 0, arg = h ? h->arg : 0;
    if (s->edit == LE_LINE) line_edit_end(a, s, 1);
    if (s->edit == LE_DETAILS) edit_commit(a, s);
    if (s->edit == LE_NEWTAPE) newtape_cancel(a, s);
    if (s->edit == LE_RENAME && id != LH_RENAME) rename_end(a, s, 1);
    del_clear(s);
    s->confirm_id = 0;
    if ((id == LH_ROW || id == LH_CLIP) && arg >= 0 && arg < (int)s->n_notes) {
        set_focus(a, s, LF_CENTRE);
        select_note(a, s, arg);
        ctx_open(a, s, MENU_LIB_NOTE, s->notes[s->cur].id, bt->x, bt->y);
    } else if (id == LH_TAPE && arg >= 0 && arg < (int)s->n_tapes) {
        set_focus(a, s, LF_LEFT);
        if (!item_on(s, LI_TAPE, arg)) set_view(a, s, LV_TAPE, s->tapes[arg].id, NULL);
        ctx_open(a, s, MENU_LIB_TAPE, s->tapes[arg].id, bt->x, bt->y);
    }
    return 1;
}

static int on_wheel(app *a, libscreen *s, const SDL_MouseWheelEvent *w)
{
    float dy = w->y;
    if (w->direction == SDL_MOUSEWHEEL_FLIPPED) dy = -dy;
    if (dy == 0) return 1;
    int steps = dy > 0 ? 1 : -1;
    float mx = w->mouse_x, my = w->mouse_y;
    if (in_rect(&s->r_browse, mx, my)) {
        s->browse_scroll -= (float)(steps * 3 * ROW);
    } else if (in_rect(&s->r_list, mx, my)) {
        s->top -= steps * 3;
    } else if (in_rect(&s->r_text, mx, my)) {
        s->tr_scroll -= (float)(steps * 3 * LINE_H);
        s->tr_follow = 0;
    } else if (in_rect(&s->r_scrub, mx, my) && a->has_now) {
        app_seek(a, app_now_pos(a) - steps * 5);
    }
    (void)a;
    return 1;
}

static int lib_event(app *a, void *st, const SDL_Event *e)
{
    libscreen *s = st;
    if (e->type == a->ev_folder) {
        start_export(a, s, e->user.data1);
        SDL_free(e->user.data1);
        return 1;
    }
    switch (e->type) {
    case SDL_EVENT_TEXT_INPUT: return on_text(a, s, e);
    case SDL_EVENT_KEY_DOWN: return on_key(a, s, e);
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
        return e->button.button == SDL_BUTTON_RIGHT ? on_context(a, s, &e->button) : on_click(a, s, &e->button);
    case SDL_EVENT_MOUSE_BUTTON_UP: s->scrubbing = 0; return 1;
    case SDL_EVENT_MOUSE_MOTION:
        if (s->scrubbing) scrub_to(a, s, e->motion.x);
        return 1;
    case SDL_EVENT_MOUSE_WHEEL: return on_wheel(a, s, &e->wheel);
    default: return 0;
    }
}

/* Picks up the running note's lines when the transcriber has news. */
static void refresh_live(app *a, libscreen *s)
{
    unsigned g = tr_gen(a->tr);
    if (g == s->live_gen && !s->live_dirty) return;
    s->live_gen = g;
    s->live_dirty = 0;
    lib_transcript_free(s->live, s->n_live);
    s->live = NULL;
    s->n_live = 0;
    s->live_id = 0;
    if (!s->n_notes) return;
    int64_t id = s->notes[s->cur].id;
    if (tr_live(a->tr, id, &s->live, &s->n_live)) s->live_id = id;
    if (s->live_id && s->n_live && s->tr_cur >= (int)s->n_live) s->tr_cur = (int)s->n_live - 1;
}

static void lib_tick(app *a, void *st)
{
    libscreen *s = st;
    refresh_live(a, s);
    /* the selection follows the player to the next note of the list, when it
     * was on the note that just played (else the user is looking elsewhere) */
    int64_t now_id = app_now_id(a);
    if (now_id != s->follow_id) {
        int64_t was = s->follow_id;
        s->follow_id = now_id;
        if (now_id && was && s->edit == LE_NONE && s->n_notes && s->notes[s->cur].id == was)
            for (size_t i = 0; i < s->n_notes; i++)
                if (s->notes[i].id == now_id) {
                    select_note(a, s, (int)i);
                    break;
                }
    }
    Uint64 now = SDL_GetTicks();
    if (s->confirm_id && (now >= s->confirm_until || !s->n_notes || s->notes[s->cur].id != s->confirm_id))
        s->confirm_id = 0;
    if (s->del_kind && now >= s->del_until) del_clear(s);
    if (s->status_until && now >= s->status_until) {
        s->status[0] = 0;
        s->status_until = 0;
    }
}

static void lib_changed(app *a, void *st)
{
    libscreen *s = st;
    reload_all(a, s, s->n_notes ? s->notes[s->cur].id : 0);
}

static void lib_info(app *a, void *st, view_info *vi)
{
    libscreen *s = st;
    const lib_note *n = s->n_notes ? &s->notes[s->cur] : NULL;
    int loaded = a->has_now && n && app_now_id(a) == n->id;
    if (a->has_now && !n) loaded = 1;
    double pos = loaded ? app_now_pos(a) : 0, len = loaded ? app_now_len(a) : n ? note_seconds(n) : 0;
    vi->nav_ok = s->n_notes > 1;
    vi->play_ok = s->n_notes > 0;
    vi->playing = a->has_now && player_state(a->pl) == PL_PLAYING;
    snprintf(vi->tc_label, sizeof vi->tc_label, "Note");
    fmt_mmss(vi->tc, sizeof vi->tc, pos);
    char l[16];
    fmt_mmss(l, sizeof l, len);
    snprintf(vi->tc_sub, sizeof vi->tc_sub, "/ %s", l);
    vi->chip_k = K_ACCENT;
    if (s->status[0]) snprintf(vi->status, sizeof vi->status, "%.190s", s->status);
    else snprintf(vi->status, sizeof vi->status, "%lld notes" DOT "%u tape%s", (long long)s->n_all,
                  (unsigned)s->n_tapes, s->n_tapes == 1 ? "" : "s");
}

static void lib_transport(app *a, void *st, int action)
{
    libscreen *s = st;
    switch (action) {
    case TP_PREV: step_note(a, s, -1); break;
    case TP_NEXT: step_note(a, s, 1); break;
    case TP_PLAY: toggle_play(a, s); break;
    case TP_STOP: app_stop(a); break;
    default: break;
    }
}

static void lib_choose(app *a, void *st, int id, int arg, int index)
{
    if (id == MENU_LIB_TAPE || id == MENU_LIB_NOTE || id == MENU_LIB_MOVE) ctx_choose(a, st, id, index);
    else menu_choose(a, id, arg, index);
}

static void lib_knob(app *a, void *st, int id, int arg, float v, int reset)
{
    (void)st;
    (void)arg;
    if (id != LH_VOLUME) return;
    app_set_volume(a, reset ? 67 : (int)lroundf(v * 100));
}

static void *lib_create(app *a)
{
    libscreen *s = calloc(1, sizeof *s);
    if (!s) return NULL;
    tf_init(&s->search);
    tf_init(&s->newtape);
    for (int i = 0; i < FD_COUNT; i++) tf_init(&s->fields[i]);
    tf_init(&s->line);
    s->tr_follow = 1;
    s->tr_follow_seg = -1;
    s->live_dirty = 1;
    s->focus = LF_CENTRE;
    s->view = LV_TAPE;
    s->rows = 10;
    reload_all(a, s, 0);
    return s;
}

static void lib_destroy(app *a, void *st)
{
    libscreen *s = st;
    (void)a;
    free_view(s);
    lib_tapes_free(s->tapes, s->n_tapes);
    lib_tags_free(s->tags, s->n_tags);
    free(s->view_tag);
    free(s->prev_tag);
    lib_transcript_free(s->segs, s->n_segs);
    lib_transcript_free(s->live, s->n_live);
    tf_free(&s->line);
    tf_free(&s->search);
    tf_free(&s->newtape);
    for (int i = 0; i < FD_COUNT; i++) tf_free(&s->fields[i]);
    free(s);
}

static const help_row lib_help[] = {
    { "click", "pick a note; click it again to play or pause" },
    { "text line", "click to hear from there; double click to correct it" },
    { "/", "search titles, tags and text; esc clears it" },
    { "\xE2\x86\x91 \xE2\x86\x93", "move in the list" },
    { "enter", "play" },
    { "space s", "play or pause, stop" },
    { "\xE2\x86\x90 \xE2\x86\x92", "5 seconds back or forward" },
    { "e", "edit the title and details" },
    { "t", "speech to text for the note; shift t: for every note here" },
    { "o", "original or cleaned sound" },
    { "c", "copy the text" },
    { "x", "export the notes as sound files with their text" },
    { "right click", "a menu for the note (move it to another tape, delete it) or the tape (rename, delete it)" },
    { "del", "delete the note, or the tape when the browser has the keys; press it twice" },
};

const screen library_screen = {
    "Library", lib_create, lib_destroy, lib_draw, lib_event, lib_tick, lib_changed, NULL, lib_info,
    lib_transport, lib_choose, lib_knob, lib_help, (int)(sizeof lib_help / sizeof *lib_help)
};

/* ---- scripted selection (screenshot mode) ---- */

void library_select(app *a, int tape, int note, const char *search)
{
    libscreen *s = self(a);
    if (!s) return;
    if (tape == 0) set_view(a, s, LV_ALL, 0, NULL);
    else if (tape > 0 && (size_t)tape <= s->n_tapes) set_view(a, s, LV_TAPE, s->tapes[tape - 1].id, NULL);
    if (search && *search) {
        tf_set(&s->search, search);
        apply_search(a, s);
    }
    if (note > 0) select_note(a, s, note - 1);
}

void library_show(app *a, int64_t tape_id, int64_t note_id)
{
    libscreen *s = self(a);
    if (!s) return;
    if (s->edit == LE_DETAILS) edit_cancel(a, s);
    set_view(a, s, LV_TAPE, tape_id, NULL);
    for (size_t i = 0; i < s->n_notes; i++)
        if (s->notes[i].id == note_id) select_note(a, s, (int)i);
    set_focus(a, s, LF_CENTRE);
}

void library_play_selected(app *a, double start_s)
{
    libscreen *s = self(a);
    if (s) play_from(a, s, s->cur, start_s);
}

void library_demo_transcribing(app *a, int percent)
{
    libscreen *s = self(a);
    if (!s || !s->n_notes) return;
    const lib_note *n = &s->notes[s->cur];
    size_t shown = (s->n_segs * (size_t)percent + 99) / 100;
    if (shown > s->n_segs) shown = s->n_segs;
    int64_t q[3];
    size_t nq = 0;
    for (size_t i = (size_t)s->cur + 1; i < s->n_notes && nq < 3; i++)
        if (!s->notes[i].has_transcript) q[nq++] = s->notes[i].id;
    tr_demo_state(a->tr, n->id, percent, s->segs, shown, q, nq, 1);
    s->live_dirty = 1;
    s->tr_follow = 0;
    if (shown) seg_move(a, s, (int)shown - 1);
}

int library_open_menu(app *a, const char *name)
{
    libscreen *s = self(a);
    if (!s || !name) return 0;
    if (!strcmp(name, "language") && s->r_lang.w > 0) open_dd(a, LH_DD_LANG, &s->r_lang, 0, 0);
    else if (!strcmp(name, "quality") && s->r_quality.w > 0) open_dd(a, LH_DD_QUALITY, &s->r_quality, 0, 0);
    else if (!strcmp(name, "output") && s->r_out.w > 0) open_dd(a, LH_DD_OUT, &s->r_out, 1, 1);
    else if (!strcmp(name, "tape") || !strcmp(name, "note") || !strcmp(name, "move")) {
        /* as if right clicked on the viewed tape's row, or a little in from the left of the note's */
        int tape = !strcmp(name, "tape");
        int id = tape ? LH_TAPE : LH_ROW, arg = tape ? -1 : s->cur;
        for (size_t i = 0; tape && i < s->n_tapes; i++)
            if (item_on(s, LI_TAPE, (int)i)) arg = (int)i;
        const ui_hitbox *h = NULL;
        for (int i = a->ui.n_hits - 1; i >= 0 && !h; i--)
            if (a->ui.hits[i].id == id && a->ui.hits[i].arg == arg) h = &a->ui.hits[i];
        if (!h || (!tape && !s->n_notes)) return 0;
        float x = h->x + (tape ? 60 : 170), y = h->y + h->h / 2;
        if (tape) ctx_open(a, s, MENU_LIB_TAPE, s->tapes[arg].id, x, y);
        else ctx_open(a, s, !strcmp(name, "move") ? MENU_LIB_MOVE : MENU_LIB_NOTE, s->notes[s->cur].id, x, y);
    } else return 0;
    return 1;
}
