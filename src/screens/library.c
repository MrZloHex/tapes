#include "library_screen.h"
#include "dock_screen.h"
#include "totape.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "cassette.h"
#include "common.h"
#include "docdlg.h"
#include "instr.h"
#include "peaks.h"
#include "prefs.h"
#include "record_screen.h"
#include "review_screen.h"
#include "recovery.h"
#include "speech.h"
#include "store.h"
#include "tcfile.h"
#include "textout.h"
#include "utf8.h"
#include "wav.h"

#define TRI "\xE2\x96\xB6"              /* ▶ */
#define LQUOTE "\xE2\x80\x9C"
#define RQUOTE "\xE2\x80\x9D"

#define INSP_TEXT_MIN 110               /* the inspector's text: its least height, below which the panel scrolls */
#define PLAYER_H 76
#define PLAYER_FULL_W 960               /* a narrower player bar has two rows */
/* The columns' default shares (the widths they had at 1440 px) and the least each needs; the
 * middle column's Notes and Text share what its head leaves. */
#define BROWSE_W 240
#define INSPECT_W 320
#define MIDDLE_W 784
/* the tabs of the three columns, when the window is too narrow for them side by side */
enum { LTAB_TAPES, LTAB_NOTES, LTAB_DETAILS };
#define BROWSE_MIN 220
#define INSPECT_MIN 290
#define MIDDLE_MIN 460
#define ROW 24                          /* browser rows */
#define NROW 26                         /* table rows */
#define LANE_H 52
#define MAP_H 22                        /* a tape's two sides under it in the browser */
#define LINE_H 16                       /* body text line */
#define TEXT_MIN 150                    /* the least height of the text under the notes */
#define OV_COLS 1024                    /* the Note panel's waveform: columns worked out */

/* browser rows, flattened for the keyboard */
enum { LI_ALL, LI_TAPE, LI_NEW, LI_TAG, LI_UNTAGGED };

static char *dupstr(const char *s)
{
    size_t n = strlen(s) + 1;
    char *p = malloc(n);
    if (p) memcpy(p, s, n);
    return p;
}

/* src into out, cut (never inside a character) when it does not fit. */
static void copy_cut(char *out, size_t cap, const char *src)
{
    size_t n = strlen(src);
    if (n >= cap) {
        n = cap - 1;
        while (n > 0 && ((unsigned char)src[n] & 0xC0) == 0x80) n--;     /* src[n] starts a character */
    }
    memcpy(out, src, n);
    out[n] = 0;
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

/* Where a note sits on its tape's side, in seconds. Each recording of a side counts its notes from
 * its own start; when a side was recorded more than once, a later recording goes after the
 * earlier ones (as the side lanes show them), not over them from 0:00. every is in the order
 * lib_notes_all gives: by tape, side, recording, place. */
static double note_place_s(const lib_note *every, size_t n_every, const lib_note *n)
{
    double base = 0, end = 0;
    int64_t side_id = -1;
    for (size_t i = 0; i < n_every; i++) {
        const lib_note *o = &every[i];
        if (o->tape_id != n->tape_id || o->side != n->side) continue;
        if (o->side_id != side_id) {
            side_id = o->side_id;
            base = end;
        }
        double st = base + note_start_s(o);
        if (o->id == n->id) return st;
        end = fmax(end, st + note_seconds(o));
    }
    return note_start_s(n);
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

static int64_t file_bytes(const char *path);

static void load_detail(app *a, libscreen *s)
{
    int64_t id = s->n_notes ? s->notes[s->cur].id : 0;
    int same = id && id == s->detail_id;
    lib_transcript_free(s->segs, s->n_segs);
    s->segs = NULL;
    s->n_segs = 0;
    s->tr_ver++;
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
    s->det_clean_ok = lib_side_clean(a->lib, n->side_id, &s->det_clean) == TC_OK;
    if (n->cleaned_path) {
        app_path(a, n->cleaned_path, path, sizeof path);
        s->det_clean_bytes = file_bytes(path);
    } else s->det_clean_bytes = 0;
    app_path(a, n->original_path, path, sizeof path);
    s->det_orig_bytes = file_bytes(path);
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

/* The tape the lanes show: the viewed one, or the selected note's. */
static void map_sync(app *a, libscreen *s)
{
    int64_t want = s->view == LV_TAPE ? s->view_tape : s->n_notes ? s->notes[s->cur].tape_id : 0;
    if (want == s->map_tape) return;
    lib_notes_free(s->map, s->n_map);
    s->map = NULL;
    s->n_map = 0;
    s->map_tape = want;
    if (want && lib_notes_of_tape(a->lib, want, &s->map, &s->n_map) != TC_OK) {
        s->map = NULL;
        s->n_map = 0;
    }
}

static void select_note(app *a, libscreen *s, int i)
{
    if (!s->n_notes) {
        s->cur = s->top = 0;
        load_detail(a, s);
        map_sync(a, s);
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
    map_sync(a, s);
}

static void free_view(libscreen *s)
{
    for (size_t i = 0; i < s->n_notes; i++) free(s->note_tags[i]);
    free(s->note_tags);
    free(s->nat);
    s->nat = NULL;
    lib_notes_free(s->notes, s->n_notes);
    s->note_tags = NULL;
    s->notes = NULL;
    s->n_notes = 0;
}

/* ---- picked notes: two or more act together ---- */

static int picked(const libscreen *s, int64_t id)
{
    for (size_t i = 0; i < s->n_picks; i++)
        if (s->picks[i] == id) return 1;
    return 0;
}

static void pick(libscreen *s, int64_t id, int on)
{
    for (size_t i = 0; i < s->n_picks; i++)
        if (s->picks[i] == id) {
            if (!on) s->picks[i] = s->picks[--s->n_picks];
            return;
        }
    if (!on) return;
    if (s->n_picks == s->cap_picks) {
        size_t cap = s->cap_picks ? s->cap_picks * 2 : 32;
        int64_t *v = realloc(s->picks, cap * sizeof *v);
        if (!v) return;
        s->picks = v;
        s->cap_picks = cap;
    }
    s->picks[s->n_picks++] = id;
}

static void picks_clear(libscreen *s) { s->n_picks = 0; }

/* Two or more notes picked: the inspector and the keys act on them all. */
static int group(const libscreen *s) { return s->n_picks >= 2; }

/* The rows from..to (either order) become the picked notes. */
static void pick_range(libscreen *s, int from, int to)
{
    picks_clear(s);
    if (from > to) {
        int t = from;
        from = to;
        to = t;
    }
    for (int i = from; i <= to && i < (int)s->n_notes; i++)
        if (i >= 0) pick(s, s->notes[i].id, 1);
}

/* ---- the list's order and filter ---- */

static int untitled(const lib_note *n) { return !n->title[0] || !strncmp(n->title, "Untitled", 8); }

static int keep_note(const libscreen *s, const lib_note *n)
{
    switch (s->filter) {
    case FL_NOTEXT: return !n->has_transcript;
    case FL_TEXT: return n->has_transcript;
    case FL_UNTITLED: return untitled(n);
    default: return 1;
    }
}

/* When it was said, as far as the note tells: a year in its Recorded field
 * ("summer 1994"), else the day its side was digitized. */
static double date_key(const lib_note *n)
{
    const char *p = n->recorded_text;
    for (; p && *p; p++) {
        if ((p[0] == '1' || p[0] == '2') && p[1] >= '0' && p[1] <= '9' && p[2] >= '0' && p[2] <= '9' &&
            p[3] >= '0' && p[3] <= '9' && (p[4] < '0' || p[4] > '9') &&
            (p == n->recorded_text || p[-1] < '0' || p[-1] > '9')) {
            int y = (p[0] - '0') * 1000 + (p[1] - '0') * 100 + (p[2] - '0') * 10 + (p[3] - '0');
            if (y >= 1900 && y <= 2100) return (y - 1970) * 31556952.0;
        }
    }
    return (double)n->digitized_at;
}

typedef struct { lib_note n; int nat; } sort_row;
static int sort_col, sort_dir;
static const libscreen *sort_s;

static int tape_place(const libscreen *s, int64_t id)
{
    for (size_t i = 0; i < s->n_tapes; i++)
        if (s->tapes[i].id == id) return (int)i;
    return (int)s->n_tapes;
}

static int sort_cmp(const void *pa, const void *pb)
{
    const sort_row *a = pa, *b = pb;
    int c = 0;
    switch (sort_col) {
    case SORT_TITLE:
        c = untitled(&a->n) - untitled(&b->n);           /* untitled last either way */
        if (c) return c;
        c = utf8_cmp_ci(a->n.title, b->n.title);
        break;
    case SORT_DATE: {
        double x = date_key(&a->n), y = date_key(&b->n);
        c = x < y ? -1 : x > y;
        break;
    }
    case SORT_WHERE:
        c = tape_place(sort_s, a->n.tape_id) - tape_place(sort_s, b->n.tape_id);
        if (!c) c = a->n.side - b->n.side;
        if (!c) c = a->n.start_frame < b->n.start_frame ? -1 : a->n.start_frame > b->n.start_frame;
        break;
    case SORT_TEXT: c = b->n.has_transcript - a->n.has_transcript; break;
    case SORT_TIME: {
        double x = note_seconds(&a->n), y = note_seconds(&b->n);
        c = x < y ? -1 : x > y;
        break;
    }
    default: break;
    }
    if (!c) c = a->nat - b->nat;
    return c * sort_dir;
}

/* Filters v[*n] in place (the rest freed) and sorts it; nat[] gets each row's
 * place before. */
static void order_view(const libscreen *s, lib_note *v, size_t *n, int *nat)
{
    size_t m = 0;
    for (size_t i = 0; i < *n; i++) {
        if (keep_note(s, &v[i])) {
            v[m] = v[i];
            nat[m++] = (int)i;
        } else {
            lib_note_clear(&v[i]);
        }
    }
    *n = m;
    if (s->sort == SORT_NONE && !s->sort_desc) return;
    sort_row *r = malloc((m ? m : 1) * sizeof *r);
    if (!r) return;
    for (size_t i = 0; i < m; i++) r[i] = (sort_row){ v[i], nat[i] };
    sort_col = s->sort;
    sort_s = s;
    sort_dir = s->sort_desc ? -1 : 1;
    qsort(r, m, sizeof *r, sort_cmp);
    for (size_t i = 0; i < m; i++) {
        v[i] = r[i].n;
        nat[i] = r[i].nat;
    }
    free(r);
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
    case LV_SEARCH: rc = lib_search_notes(a->lib, s->search.s, &v, &n); break;
    default: rc = lib_notes_all(a->lib, &v, &n); break;
    }
    if (rc != TC_OK) {
        say(a, s, 5000, "cannot read the library: %s", tc_strerror(rc));
        v = NULL;
        n = 0;
    }
    s->nat = calloc(n ? n : 1, sizeof *s->nat);
    if (s->nat) order_view(s, v, &n, s->nat);
    s->notes = v;
    s->n_notes = n;
    /* the picks that are still listed */
    size_t kept = 0;
    for (size_t k = 0; k < s->n_picks; k++)
        for (size_t i = 0; i < n; i++)
            if (v[i].id == s->picks[k]) {
                s->picks[kept++] = s->picks[k];
                break;
            }
    s->n_picks = kept;
    s->note_tags = calloc(n ? n : 1, sizeof *s->note_tags);
    if (s->note_tags) lib_notes_tags(a->lib, v, n, s->note_tags);      /* all NULL when it fails */
    int cur = 0;
    for (size_t i = 0; keep_id && i < n; i++)
        if (v[i].id == keep_id) cur = (int)i;
    if (!keep_id) s->top = 0;
    s->cur = -1;                     /* force a detail load */
    s->map_tape = -1;                /* and the lanes */
    lib_transcript_free(s->segs, s->n_segs);
    s->segs = NULL;
    s->n_segs = 0;
    s->tr_ver++;
    select_note(a, s, cur);
}

static void load_every(app *a, libscreen *s);
static void load_proposals(app *a, libscreen *s);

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
    load_every(a, s);
    load_proposals(a, s);
    reload_view(a, s, keep_id);
}

/* Bytes of a file, 0 if it is not there. */
static int64_t file_bytes(const char *path)
{
    SDL_PathInfo pi;
    return SDL_GetPathInfo(path, &pi) && pi.type == SDL_PATHTYPE_FILE ? (int64_t)pi.size : 0;
}

/* Every note of the library, for the tapes' maps, and what the library holds: notes and their time,
 * those with text and their words, the languages, the cleaned copies, the files' size on the disk
 * (each file once: the originals, the copies kept beside them, the cleaned copies). */
static void load_every(app *a, libscreen *s)
{
    lib_notes_free(s->every, s->n_every);
    s->every = NULL;
    s->n_every = 0;
    s->tot_text = s->tot_words = s->tot_cleaned = 0;
    s->tot_secs = 0;
    s->tot_langs[0] = 0;
    if (lib_notes_all(a->lib, &s->every, &s->n_every) != TC_OK) {
        s->every = NULL;
        s->n_every = 0;
        s->tot_bytes = 0;
        s->sizes_ok = 0;
        return;
    }
    /* the files' sizes only after a change (lib_changed), not on every reload (clearing the search) */
    int sizes = !s->sizes_ok;
    if (sizes) s->tot_bytes = 0;
    s->sizes_ok = 1;
    /* the sides' originals seen so far (a hash set: a side's notes come together, but sides of other
     * tapes may name the same file) */
    size_t cap = 16;
    while (sizes && cap < 2 * s->n_every) cap *= 2;
    const char **seen_v = sizes ? calloc(cap, sizeof *seen_v) : NULL;
    if (sizes && !seen_v) s->sizes_ok = 0;
    for (size_t i = 0; i < s->n_every; i++) {
        const lib_note *n = &s->every[i];
        s->tot_secs += note_seconds(n);
        if (n->has_transcript) {
            s->tot_text++;
            if (n->words > 0) s->tot_words += n->words;
        }
        if (n->transcript_lang[0] && !strstr(s->tot_langs, n->transcript_lang) &&
            strlen(s->tot_langs) + strlen(n->transcript_lang) + 3 < sizeof s->tot_langs)
            snprintf(s->tot_langs + strlen(s->tot_langs), sizeof s->tot_langs - strlen(s->tot_langs), "%s%s",
                     s->tot_langs[0] ? ", " : "", n->transcript_lang);
        char path[1100];
        if (n->cleaned_path) s->tot_cleaned++;
        if (!seen_v) continue;
        if (n->cleaned_path) {
            app_path(a, n->cleaned_path, path, sizeof path);
            s->tot_bytes += file_bytes(path);
        }
        uint32_t h = 2166136261u;                       /* the side's files once */
        for (const char *c = n->original_path; *c; c++) h = (h ^ (unsigned char)*c) * 16777619u;
        size_t k = h & (cap - 1);
        while (seen_v[k] && strcmp(seen_v[k], n->original_path)) k = (k + 1) & (cap - 1);
        if (seen_v[k]) continue;
        seen_v[k] = n->original_path;
        app_path(a, n->original_path, path, sizeof path);
        s->tot_bytes += file_bytes(path);
        for (int c = 0; c < store_count(); c++) {
            char beside[1100];
            if (store_beside(path, store_codec_at(c)->format, beside, sizeof beside)) s->tot_bytes += file_bytes(beside);
        }
    }
    free(seen_v);
}

/* ---- proposed titles ---- */

static void proposals_free(libscreen *s)
{
    for (size_t i = 0; i < s->n_prop; i++) free(s->prop[i]);
    free(s->prop);
    free(s->prop_id);
    s->prop = NULL;
    s->prop_id = NULL;
    s->n_prop = 0;
}

typedef struct { int64_t id; char *t; } prop_row;

static int prop_cmp(const void *pa, const void *pb)
{
    const prop_row *x = pa, *y = pb;
    return x->id < y->id ? -1 : x->id > y->id;
}

/* The titles proposed for every untitled note with text in the library (from the start of its
 * text, read in one query), by id. */
/* No title of the note's own: empty, or exactly the one a save gives it ("Untitled note 3"). A title
 * typed by hand ("Untitled demo") is its own and gets no proposal; the Untitled filter is wider. */
static int default_title(const char *t)
{
    static const char pre[] = "Untitled note ";
    if (!t || !*t) return 1;
    if (strncmp(t, pre, sizeof pre - 1)) return 0;
    const char *d = t + sizeof pre - 1;
    if (!*d) return 0;
    for (; *d; d++)
        if (*d < '0' || *d > '9') return 0;
    return 1;
}

static void load_proposals(app *a, libscreen *s)
{
    proposals_free(s);
    size_t n = 0;
    for (size_t i = 0; i < s->n_every; i++) n += default_title(s->every[i].title) && s->every[i].has_transcript;
    if (!n) return;
    lib_note *v = malloc(n * sizeof *v);            /* shallow copies: only their ids are read */
    char **lead = calloc(n, sizeof *lead);
    prop_row *r = calloc(n, sizeof *r);
    size_t k = 0;
    if (v && lead && r) {
        for (size_t i = 0; i < s->n_every; i++)
            if (default_title(s->every[i].title) && s->every[i].has_transcript) v[k++] = s->every[i];
        if (lib_notes_lead(a->lib, v, n, 400, lead) != TC_OK) k = 0;
    }
    size_t m = 0;
    for (size_t i = 0; i < k; i++) {
        char t[200];
        if (lead[i] && textout_propose_title(lead[i], t, sizeof t) && (r[m].t = dupstr(t))) r[m++].id = v[i].id;
        free(lead[i]);
    }
    if (m) qsort(r, m, sizeof *r, prop_cmp);
    s->prop_id = malloc((m ? m : 1) * sizeof *s->prop_id);
    s->prop = malloc((m ? m : 1) * sizeof *s->prop);
    if (s->prop_id && s->prop) {
        for (size_t i = 0; i < m; i++) {
            s->prop_id[i] = r[i].id;
            s->prop[i] = r[i].t;
        }
        s->n_prop = m;
    } else {
        for (size_t i = 0; i < m; i++) free(r[i].t);
        free(s->prop_id);
        free(s->prop);
        s->prop_id = NULL;
        s->prop = NULL;
    }
    free(r);
    free(lead);
    free(v);
}

/* The proposal kept for a note id (made only for notes without a title of their own), NULL none. */
static const char *proposal_of(const libscreen *s, int64_t id)
{
    size_t lo = 0, hi = s->n_prop;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        if (s->prop_id[mid] < id) lo = mid + 1;
        else hi = mid;
    }
    return lo < s->n_prop && s->prop_id[lo] == id ? s->prop[lo] : NULL;
}

/* The title the text of an untitled note proposes; NULL when it has a title of its own or no text. */
static const char *proposed(const libscreen *s, const lib_note *n)
{
    if (!n || !s->n_prop || !default_title(n->title)) return NULL;
    return proposal_of(s, n->id);
}

/* A note's name as the views show it: its title, else the one its text proposes (*greyed set),
 * else none. */
static const char *shown_title(const libscreen *s, const lib_note *n, const char *none, int *greyed)
{
    const char *p = proposed(s, n);
    if (greyed) *greyed = p != NULL;
    return p ? p : *n->title ? n->title : none;
}

/* A note's title in what an export writes: its own, or the proposed one when Preferences says so. */
static const char *export_title(const app *a, const libscreen *s, const lib_note *n)
{
    const char *p = a->set.export_proposed ? proposed(s, n) : NULL;
    return p ? p : n->title;
}

/* The notes ids[n] take the titles their texts propose (those that have one); returns how many. */
static int take_proposed(app *a, libscreen *s, const int64_t *ids, size_t n)
{
    int took = 0, rc = TC_OK;
    for (size_t i = 0; i < n && rc == TC_OK; i++) {
        const char *p = proposal_of(s, ids[i]);         /* the proposals are read again with every change */
        if (!p) continue;
        rc = lib_note_update(a->lib, ids[i], p, NULL, NULL);
        if (rc == TC_OK) took++;
    }
    if (rc != TC_OK) say(a, s, 5000, "not saved: %s", tc_strerror(rc));
    if (took) app_library_changed(a);
    return took;
}

void library_note_measured(app *a, int64_t id, const lib_meas *m)
{
    libscreen *s = self(a);
    if (!s) return;
    for (size_t i = 0; i < s->n_notes; i++)
        if (s->notes[i].id == id) s->notes[i].meas = *m;
    for (size_t i = 0; i < s->n_map; i++)
        if (s->map[i].id == id) s->map[i].meas = *m;
    for (size_t i = 0; i < s->n_every; i++)
        if (s->every[i].id == id) s->every[i].meas = *m;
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

static void apply_search(app *a, libscreen *s);

static void set_focus(app *a, libscreen *s, int f)
{
    if (s->focus == LF_SEARCH && f != LF_SEARCH && s->search_due) apply_search(a, s);   /* what was typed, now */
    s->focus = f;
    app_text_input(a, f == LF_SEARCH || s->edit != LE_NONE);
}

/* Brings a column up when the window shows them as tabs (item: LTAB_TAPES, LTAB_NOTES, LTAB_DETAILS). */
static void show_tab(app *a, int item)
{
    lay_show(&a->lay, &a->set.layout[LAY_LIBRARY], 0, item);
}

/* The tab where the keyboard's focus is. */
static void show_focus(app *a, const libscreen *s)
{
    show_tab(a, s->focus == LF_LEFT || s->focus == LF_SEARCH ? LTAB_TAPES
              : s->focus == LF_RIGHT && !s->text_centre ? LTAB_DETAILS : LTAB_NOTES);
}

static void set_view(app *a, libscreen *s, int view, int64_t tape, const char *tag)
{
    s->view = view;
    s->view_tape = tape;
    char *t = tag ? dupstr(tag) : NULL;
    free(s->view_tag);
    s->view_tag = t;
    s->search_due = 0;
    if (view != LV_SEARCH && s->search.len) tf_set(&s->search, "");
    picks_clear(s);
    reload_view(a, s, 0);
}

static void search_clear(app *a, libscreen *s)
{
    s->search_due = 0;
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
    s->search_due = 0;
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

/* What was typed into the search runs after a pause in the typing (each search reads the whole
 * list again); emptied, the view goes back at once. Enter (leaving the field) runs it at once. */
#define SEARCH_PAUSE_MS 100

static void search_soon(app *a, libscreen *s)
{
    if (!s->search.len) {
        apply_search(a, s);
        return;
    }
    s->search_due = SDL_GetTicks() + SEARCH_PAUSE_MS;
    app_wake_in(a, SEARCH_PAUSE_MS);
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

/* Space and the toolbar's Play/Pause: what plays pauses, whichever note is selected; else as
 * toggle_play. */
static void transport_play(app *a, libscreen *s)
{
    if (a->has_now && (player_state(a->pl) == PL_PLAYING || !s->n_notes)) app_play_pause(a);
    else toggle_play(a, s);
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
    s->text_keys = 0;
    set_focus(a, s, LF_RIGHT);
    show_tab(a, LTAB_DETAILS);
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
    char title[401];                        /* a title as long as Review lets it be */
    snprintf(title, sizeof title, "%s", s->fields[FD_TITLE].s);
    utf8_cut(title, 400);
    int rc = lib_note_update(a->lib, id, title, s->fields[FD_RECORDED].s, s->fields[FD_NOTES].s);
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
    utf8_cut(name, 200);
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

/* The browser's tapes and tags: their height, and the gap above Tags (10, less when that is all
 * that stands between the last row and the list's bottom, so that it is not cut by a few pixels). */
static float browse_content(const libscreen *s, float *gap)
{
    float c = ROW + ROW * (1 + (float)s->n_tapes + 1) + (float)s->n_tapes * MAP_H + 10 + ROW + ROW * ((float)s->n_tags + 1);
    float over = c - s->browse_h, g = over > 0 && over <= 8 ? 10 - over : 10;
    if (gap) *gap = g;
    return c - (10 - g);
}

/* Where browser row r is in the scrolled list (as draw_browser lays it out): its top and height,
 * a tape with its map under it; the first row takes the Tapes heading above it along. */
static float item_y(const libscreen *s, int r, float *h)
{
    int nt = (int)s->n_tapes;
    float gap, y, tags;
    browse_content(s, &gap);
    tags = 2 * ROW + (float)nt * (ROW + MAP_H) + ROW + gap + ROW;
    *h = ROW;
    if (r <= 0) {
        *h = 2 * ROW;
        y = 0;
    } else if (r <= nt) {
        *h = ROW + MAP_H;
        y = 2 * ROW + (float)(r - 1) * (ROW + MAP_H);
    } else if (r == nt + 1) {
        y = 2 * ROW + (float)nt * (ROW + MAP_H);
    } else {
        y = tags + (float)(r - nt - 2) * ROW;
    }
    return y;
}

/* The browser's keys: d rows on (±1, a page), or with to_end the first or the last one. The New
 * tape row is stepped over; the row reached is shown, the list scrolled to it. */
static void browse_move(app *a, libscreen *s, int d, int to_end)
{
    int n = item_count(s), r = current_item(s), kind, arg;
    if (to_end) {
        r = to_end < 0 ? 0 : n - 1;
    } else {
        if (r < 0) r = d > 0 ? -1 : n;          /* none lit (a search): from the top or the end */
        r += d;
        if (r < 0) r = 0;
        if (r >= n) r = n - 1;
        item_at(s, r, &kind, &arg);
        if (kind == LI_NEW) r += d > 0 ? 1 : -1;   /* never first or last */
    }
    activate_item(a, s, r);
    float h, y = item_y(s, r, &h);
    if (y < s->browse_scroll) s->browse_scroll = y;
    if (s->browse_h > 0 && y + h > s->browse_scroll + s->browse_h) s->browse_scroll = y + h - s->browse_h;
}

/* A page of the browser's rows: as many tapes as it shows. */
static int browse_page(const libscreen *s)
{
    int p = (int)(s->browse_h / (ROW + MAP_H));
    return p > 1 ? p : 1;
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
/* the words of each line stand at its right where the text is wide */
#define WORDS_COL 70
static int words_col(const libscreen *s) { return s->r_text.w > 420; }
static float line_w(const libscreen *s)
{
    return s->r_text.w > 100 ? s->r_text.w - 46 - (words_col(s) ? WORDS_COL : 0) : 250;
}

/* The rows each shown line wraps to at the text's width, kept from frame to frame and wrapped again
 * only when the lines, their version (tr_ver), the width or the font change. NULL: no memory (the
 * caller wraps them itself). */
static const int *seg_rows(app *a, libscreen *s, const lib_segment *v, size_t n)
{
    ui *u = &a->ui;
    ui_font b = ui_body(u);
    float lw = line_w(s);
    ui_text_key key = ui_text_key_of(u, b);
    if (s->tr_rows && s->tr_rows_of == v && s->tr_rows_n == n && s->tr_rows_ver == s->tr_ver &&
        s->tr_rows_w == lw && ui_text_key_eq(s->tr_rows_key, key))
        return s->tr_rows;
    if (n > s->tr_rows_cap || !s->tr_rows) {
        size_t cap = n > 16 ? n : 16;
        int *r = realloc(s->tr_rows, cap * sizeof *r);
        if (!r) {
            s->tr_rows_of = NULL;
            return NULL;
        }
        s->tr_rows = r;
        s->tr_rows_cap = cap;
    }
    for (size_t i = 0; i < n; i++) s->tr_rows[i] = ui_wrap(u, b, v[i].text, lw, NULL, 0);
    s->tr_rows_of = v;
    s->tr_rows_n = n;
    s->tr_rows_ver = s->tr_ver;
    s->tr_rows_w = lw;
    s->tr_rows_key = key;
    return s->tr_rows;
}

/* The rows of shown line i (rows: seg_rows, or NULL), the one being edited taking one. */
static int seg_nrows(app *a, const libscreen *s, const int *rows, const lib_segment *v, size_t i)
{
    int lines = s->edit == LE_LINE && (int)i == s->tr_cur ? 1
              : rows ? rows[i] : ui_wrap(&a->ui, ui_body(&a->ui), v[i].text, line_w(s), NULL, 0);
    return lines < 1 ? 1 : lines;
}

/* Top of line k and its height, laid out at the inspector's width. */
static float seg_layout(app *a, libscreen *s, size_t k, float *h)
{
    float y = 0;
    size_t n;
    const lib_segment *v = shown_segs(s, &n);
    const int *rows = seg_rows(a, s, v, n);
    for (size_t i = 0; i < n; i++) {
        float sh = (float)seg_nrows(a, s, rows, v, i) * LINE_H;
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
    app_notice(a, K_ORANGE, 6000, "%s", speech_cannot() ? speech_cannot() : "no speech model installed: choose Quality");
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
    s->text_keys = 1;
    set_focus(a, s, LF_RIGHT);
    show_focus(a, s);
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
    int sr;                    /* of the note */
    int format, value;         /* the sound as (AF_*): WAV, or a format store.h makes from a WAV */
    char dst[1400];            /* the sound file */
    char *txt[3];              /* the texts (plain, SRT, VTT), NULL: not written */
    char dst_txt[3][1400];
} export_item;

typedef struct {
    export_item *items;
    size_t n, ok;
    int as_wav;                /* notes written as WAV, the format not taking their sound */
    char folder[1024];
    const volatile int *stop;
} export_job;

/* Every exported file is made as <name>.part and gets its name once whole: a stop halfway never
 * leaves a short file that looks done (the .part is loose, lib_sweep removes it at the next start). */
static int write_text(const char *path, const char *text)
{
    char part[1420];
    snprintf(part, sizeof part, "%s.part", path);
    FILE *f = tc_fopen(part, "wb");
    if (!f) return TC_E_IO;
    size_t n = strlen(text);
    int rc = fwrite(text, 1, n, f) == n ? TC_OK : TC_E_IO;
    if (fclose(f) != 0) rc = TC_E_IO;
    if (rc == TC_OK && tc_rename(part, path) != 0) rc = TC_E_IO;
    if (rc != TC_OK) tc_remove(part);
    return rc;
}

static int stop_export(void *ud)
{
    const volatile int *stop = ud;
    return stop && *stop;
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
        if (rc == TC_OK && it->format == AF_WAV) {
            char part[1420];
            snprintf(part, sizeof part, "%s.part", it->dst);
            rc = wav_write(part, x, m, sr);
            rcv_crash_point("export-part");     /* tests: killed before it gets its name */
            if (rc == TC_OK && tc_rename(part, it->dst) != 0) rc = TC_E_IO;
            if (rc != TC_OK) tc_remove(part);
        } else if (rc == TC_OK) {
            /* the other formats are made from a WAV beside it, checked, and the WAV goes */
            char tmp[1420];
            snprintf(tmp, sizeof tmp, "%s.tmp.wav", it->dst);
            rc = wav_write(tmp, x, m, sr);
            if (rc == TC_OK) {
                store_opts o = { it->format, it->value, stop_export, (void *)j->stop };
                rc = store_original(tmp, it->dst, &o);
            }
            tc_remove(tmp);
        }
        for (int k = 0; k < 3 && rc == TC_OK; k++)
            if (it->txt[k]) rc = write_text(it->dst_txt[k], it->txt[k]);
        if (rc == TC_OK) j->ok++;
        free(x);
        if (j->stop && *j->stop) break;
    }
}

static void export_done(void *ctx, void *d)
{
    app *a = ctx;
    export_job *j = d;
    libscreen *s = a ? self(a) : NULL;
    if (s) {
        s->exporting = 0;
        char wav[96] = "";
        if (j->as_wav) snprintf(wav, sizeof wav, DOT "%d as WAV: the format does not take their sound", j->as_wav);
        if (j->ok == j->n)
            say(a, s, 6000, "exported %u note%s to %s%s", (unsigned)j->n, j->n == 1 ? "" : "s", j->folder, wav);
        else say(a, s, 6000, "exported %u of %u notes to %s%s", (unsigned)j->ok, (unsigned)j->n, j->folder, wav);
    }
    for (size_t i = 0; i < j->n; i++)
        for (int k = 0; k < 3; k++) free(j->items[i].txt[k]);
    free(j->items);
    free(j);
}

/* name was used by an earlier note of the export: "name (2)", "name (3)"... */
static void unique_name(char (*used)[160], size_t n_used, char *name, size_t cap)
{
    char base[160];
    snprintf(base, sizeof base, "%s", name);
    for (int k = 2;; k++) {
        int dup = 0;
        for (size_t i = 0; i < n_used && !dup; i++) dup = !strcmp(used[i], name);
        if (!dup || k > 9999) return;
        snprintf(name, cap, "%.140s (%d)", base, k);
    }
}

static void start_export(app *a, libscreen *s, const char *folder)
{
    if (!s->n_notes || s->exporting || !folder) return;
    export_job *j = calloc(1, sizeof *j);
    if (j) j->items = calloc(s->n_notes, sizeof *j->items);
    char (*used)[160] = calloc(s->n_notes, sizeof *used);
    if (!j || !j->items || !used) {
        if (j) free(j->items);
        free(j);
        free(used);
        return;
    }
    j->stop = &a->care.stop;                /* the app ending ends an export too */
    const settings *st = &a->set;
    const store_codec *codec = store_codec_of(st->export_format);
    int format = codec ? codec->format : AF_WAV;
    int value = codec ? store_value(codec, st->export_value[format]) : 0;
    const char *ext = codec ? codec->ext : ".wav";
    int grp = group(s);                 /* the picked notes only, in the list's order */
    int64_t one = s->export_one;        /* or the one note its menu was opened on */
    s->export_one = 0;
    size_t count = 0;
    for (size_t i = 0; i < s->n_notes; i++) count += one ? s->notes[i].id == one : !grp || picked(s, s->notes[i].id);
    if (!count) {                       /* that note left the list while the folder was chosen */
        free(j->items);
        free(j);
        say(a, s, 5000, "nothing exported: the note is not in the list any more");
        return;
    }
    snprintf(j->folder, sizeof j->folder, "%s", folder);
    size_t fl = strlen(folder);
    const char *sep = fl && (folder[fl - 1] == '/' || folder[fl - 1] == '\\') ? "" : "/";
    int digits = count >= 100 ? 3 : 2;
    size_t o = 0;
    static const char *const text_ext[3] = { ".txt", ".srt", ".vtt" };
    int want[3] = { st->export_txt, st->export_srt, st->export_vtt };
    for (size_t i = 0; i < s->n_notes; i++) {
        const lib_note *n = &s->notes[i];
        if (one ? n->id != one : grp && !picked(s, n->id)) continue;
        export_item *it = &j->items[o++];
        if (n->cleaned_path) {
            app_path(a, n->cleaned_path, it->src, sizeof it->src);
            it->a = 0;
            it->b = -1;
        } else {
            app_path(a, n->original_path, it->src, sizeof it->src);
            it->a = n->start_frame;
            it->b = n->end_frame;
        }
        it->sr = n->sample_rate;
        it->format = format;
        it->value = value;
        const char *e = ext;
        if (format != AF_WAV && !store_takes(format, it->sr, 16)) {   /* an imported rate the format cannot take */
            it->format = AF_WAV;
            e = ".wav";
            j->as_wav++;
        }
        /* the name from the pattern (Preferences, Export), each once */
        const lib_tape *t = find_tape(s, n->tape_id);
        textout_fields f = { (int)o, digits, export_title(a, s, n), t ? t->name : "", n->side, n->digitized_at ? n->digitized_at
                                                                                            : n->created_at,
                             note_seconds(n) };
        char name[160];
        textout_name(st->export_name, &f, name, sizeof name);
        unique_name(used, o - 1, name, sizeof name);
        snprintf(used[o - 1], sizeof used[0], "%s", name);
        snprintf(it->dst, sizeof it->dst, "%s%s%s%s", folder, sep, name, e);
        if (n->has_transcript && (want[0] || want[1] || want[2])) {
            lib_segment *v = NULL;
            size_t nv = 0;
            if (lib_transcript_get(a->lib, n->id, &v, &nv) == TC_OK && nv) {
                for (int k = 0; k < 3; k++) {
                    if (!want[k]) continue;
                    it->txt[k] = k == 0 ? textout_txt(v, nv) : k == 1 ? textout_srt(v, nv) : textout_vtt(v, nv);
                    snprintf(it->dst_txt[k], sizeof it->dst_txt[k], "%s%s%s%s", folder, sep, name, text_ext[k]);
                }
            }
            lib_transcript_free(v, nv);
        }
    }
    free(used);
    j->n = o;
    /* the files it makes on the way (.part, the WAV a format is made from) are loose until named */
    char (*lp)[1420] = calloc(o * 5 + 1, sizeof *lp);
    const char **lv = calloc(o * 5 + 1, sizeof *lv);
    size_t nl = 0;
    /* (the folder named as the dialog gives it, from the root of the disk: a name relative to the
     * library would mean a file in it) */
    int rooted = folder[0] == '/' || folder[0] == '\\' || (folder[0] && folder[1] == ':');
    for (size_t i = 0; rooted && lp && lv && i < o; i++) {
        const export_item *it = &j->items[i];
        snprintf(lp[nl++], sizeof lp[0], "%s.part", it->dst);
        snprintf(lp[nl++], sizeof lp[0], "%s.tmp.wav", it->dst);
        for (int k = 0; k < 3; k++)
            if (it->txt[k]) snprintf(lp[nl++], sizeof lp[0], "%s.part", it->dst_txt[k]);
    }
    for (size_t i = 0; lv && i < nl; i++) lv[i] = lp[i];
    if (lv) lib_loose_add(a->lib, lv, nl);
    free(lv);
    free(lp);
    s->exporting = 1;
    say(a, s, 0, "exporting %u note%s" ELLIPSIS, (unsigned)j->n, j->n == 1 ? "" : "s");
    /* in the library's lane: one at a time with saves (the MP3 encoder's setup tables are shared) */
    if (!jobs_submit_lane(a->jobs, JOB_LANE_LIBRARY, export_run, export_done, j)) {   /* j is freed: export_done(NULL, j) ran */
        s->exporting = 0;
        say(a, s, 5000, "cannot export: %s", tc_strerror(TC_E_NOMEM));
    }
}

/* ---- Export as one document ---- */

typedef struct {
    char path[1400];
    char *text;
    size_t n;                  /* notes in it */
    int rc;
} doc_job;

static void doc_run(void *d)
{
    doc_job *j = d;
    j->rc = write_text(j->path, j->text);
}

static void doc_done(void *ctx, void *d)
{
    app *a = ctx;
    doc_job *j = d;
    libscreen *s = a ? self(a) : NULL;
    if (s) {
        s->exporting = 0;
        if (j->rc == TC_OK)
            say(a, s, 6000, "exported %u note%s as one document: %s", (unsigned)j->n, j->n == 1 ? "" : "s", j->path);
        else say(a, s, 6000, "cannot export: %s (%s)", tc_strerror(j->rc), j->path);
    }
    free(j->text);
    free(j);
}

/* The document's options, as its dialog left them in the settings (SRT always by tape). */
static void doc_opts(const settings *st, textout_doc_opts *o)
{
    int format = st->export_doc >= 0 && st->export_doc < TEXTOUT_DOC_COUNT ? st->export_doc : TEXTOUT_DOC_TXT;
    textout_doc_opts_default(o, format);
    o->times = st->doc_times != 0;
    o->details = st->doc_details != 0;
    o->tags = st->doc_tags != 0;
    o->recorded = st->doc_recorded != 0;
    o->notes = st->doc_notes != 0;
    o->empty = st->doc_empty != 0;
    o->layout = st->doc_layout == TEXTOUT_PARAS ? TEXTOUT_PARAS : TEXTOUT_LINES;
    o->proposed = settings_doc_proposed(st);
    o->order = format == TEXTOUT_DOC_SRT || st->doc_order == TEXTOUT_TAPE_ORDER ? TEXTOUT_TAPE_ORDER : TEXTOUT_AS_LISTED;
}

static const libscreen *srt_s;

/* By tape (as the browser lists them), side and place on the side. */
static int srt_cmp(const void *pa, const void *pb)
{
    const lib_note *a = pa, *b = pb;
    int c = tape_place(srt_s, a->tape_id) - tape_place(srt_s, b->tape_id);
    if (!c) c = a->side - b->side;
    if (!c) {
        double x = note_place_s(srt_s->every, srt_s->n_every, a), y = note_place_s(srt_s->every, srt_s->n_every, b);
        c = x < y ? -1 : x > y;
    }
    return c;
}

/* What a document is of: its notes (shallow copies of the list's, or of the tape's own read for it) in
 * its order, its title and what its name is made of. */
typedef struct {
    lib_note *v;
    size_t n;
    lib_note *own;              /* a tape's notes, read for it */
    size_t n_own;
    int picks;                  /* the picked notes */
    char title[300], tape_name[256];
    int64_t first_date;
    double total;
} doc_src;

static void doc_src_free(doc_src *d)
{
    free(d->v);
    lib_notes_free(d->own, d->n_own);
    memset(d, 0, sizeof *d);
}

/* The notes of a tape (its menu), or the ones listed (the picked ones when two or more are). */
static int doc_src_get(app *a, libscreen *s, int64_t tape, int order, doc_src *d)
{
    memset(d, 0, sizeof *d);
    const lib_note *from = s->notes;
    size_t n_from = s->n_notes;
    if (tape) {
        if (lib_notes_of_tape(a->lib, tape, &d->own, &d->n_own) != TC_OK) {
            d->own = NULL;
            d->n_own = 0;
        }
        from = d->own;
        n_from = d->n_own;
    } else {
        d->picks = group(s);
    }
    d->v = malloc((n_from ? n_from : 1) * sizeof *d->v);
    if (!d->v) {
        doc_src_free(d);
        return TC_E_NOMEM;
    }
    for (size_t i = 0; i < n_from; i++)
        if (!d->picks || picked(s, from[i].id)) d->v[d->n++] = from[i];
    if (!d->n) return TC_OK;
    /* by tape, side and place on the side, whatever order the list has */
    if (order == TEXTOUT_TAPE_ORDER) {
        srt_s = s;
        qsort(d->v, d->n, sizeof *d->v, srt_cmp);
    }
    int one_tape = 1;
    for (size_t i = 0; i < d->n; i++) {
        const lib_note *nt = &d->v[i];
        int64_t date = nt->digitized_at ? nt->digitized_at : nt->created_at;
        if (date > 0 && (!d->first_date || date < d->first_date)) d->first_date = date;   /* {date}: the first one */
        d->total += note_seconds(nt);
        one_tape &= nt->tape_id == d->v[0].tape_id;
    }
    /* its title: the tape's name; "Alpha, 3 notes" for some of a tape's; "5 notes" from more tapes */
    const lib_tape *t = one_tape ? find_tape(s, d->v[0].tape_id) : NULL;
    if (t) copy_cut(d->tape_name, sizeof d->tape_name, t->name);
    if (t && (tape || (int64_t)d->n == t->note_count)) snprintf(d->title, sizeof d->title, "%s", d->tape_name);
    else if (t) snprintf(d->title, sizeof d->title, "%s, %u note%s", d->tape_name, (unsigned)d->n, d->n == 1 ? "" : "s");
    else snprintf(d->title, sizeof d->title, "%u notes", (unsigned)d->n);
    return TC_OK;
}

/* Its file name from the export's pattern, without the fields of one note (no extension). */
static void doc_src_name(const app *a, const doc_src *d, char *out, size_t cap)
{
    textout_fields f = { 0, 2, d->title, d->tape_name, 0, d->first_date, d->total };
    textout_doc_name(a->set.export_name, &f, out, cap);
}

/* The document of the notes v[n] (in that order), malloc'd: their tags, texts, Notes fields, proposed
 * titles and places read now. NULL: no memory. */
static char *doc_text(app *a, libscreen *s, const lib_note *v, size_t n, const textout_doc_opts *o, const char *title)
{
    char **tags = calloc(n ? n : 1, sizeof *tags);
    textout_doc_note *dv = calloc(n ? n : 1, sizeof *dv);
    lib_segment **segs = calloc(n ? n : 1, sizeof *segs);
    size_t *nsegs = calloc(n ? n : 1, sizeof *nsegs);
    char *text = NULL;
    if (tags && dv && segs && nsegs) {
        if (n && lib_notes_tags(a->lib, v, n, tags) != TC_OK) memset(tags, 0, n * sizeof *tags);
        for (size_t i = 0; i < n; i++) {
            const lib_note *nt = &v[i];
            if (nt->has_transcript && lib_transcript_get(a->lib, nt->id, &segs[i], &nsegs[i]) != TC_OK) {
                segs[i] = NULL;
                nsegs[i] = 0;
            }
            const lib_tape *t = find_tape(s, nt->tape_id);
            int64_t date = nt->digitized_at ? nt->digitized_at : nt->created_at;
            dv[i] = (textout_doc_note){ nt->title, t ? t->name : "", nt->side, date, nt->recorded_text, tags[i],
                                        note_seconds(nt), note_place_s(s->every, s->n_every, nt), segs[i], nsegs[i],
                                        nt->notes_text, proposed(s, nt), tape_place(s, nt->tape_id) };
        }
        text = textout_doc_with(o, title, dv, n);
    }
    for (size_t i = 0; segs && nsegs && i < n; i++) lib_transcript_free(segs[i], nsegs[i]);
    for (size_t i = 0; tags && i < n; i++) free(tags[i]);
    free(tags);
    free(dv);
    free(segs);
    free(nsegs);
    return text;
}

/* A name typed in the dialog as a file name: made safe, the format's extension not twice. */
static void typed_name(const char *typed, int format, char *out, size_t cap)
{
    char t[200];
    snprintf(t, sizeof t, "%s", typed);
    const char *ext = textout_doc_ext(format);
    size_t tl = strlen(t), el = strlen(ext);
    if (el && tl > el && !SDL_strcasecmp(t + tl - el, ext)) t[tl - el] = 0;
    textout_safe_name(t, out, cap);
}

/* folder/name.ext, or "name (2).ext" and so on beside a file that is there: never over another one. */
static void doc_path(const char *folder, const char *name, const char *ext, char *out, size_t cap)
{
    size_t fl = strlen(folder);
    const char *sep = fl && (folder[fl - 1] == '/' || folder[fl - 1] == '\\') ? "" : "/";
    snprintf(out, cap, "%s%s%s%s", folder, sep, name, ext);
    for (int k = 2; tc_path_kind(out) != TC_PATH_NONE && k < 10000; k++)
        snprintf(out, cap, "%s%s%s (%d)%s", folder, sep, name, k, ext);
}

/* The document set up in its dialog, of the format and with the options the settings have, named by
 * the export's pattern (or as typed in the dialog), into folder. */
static void start_doc(app *a, libscreen *s, const char *folder)
{
    int64_t tape = s->export_tape;
    char typed[200];
    snprintf(typed, sizeof typed, "%s", s->doc_name);
    s->doc_name[0] = 0;
    s->export_doc = 0;
    s->export_tape = 0;
    if (s->exporting || !folder) return;
    textout_doc_opts o;
    doc_opts(&a->set, &o);
    doc_src d;
    if (doc_src_get(a, s, tape, o.order, &d) != TC_OK || !d.n) {
        if (!d.v) say(a, s, 5000, "cannot export: %s", tc_strerror(TC_E_NOMEM));
        else say(a, s, 5000, "nothing exported: there are no notes");
        doc_src_free(&d);
        return;
    }
    char *text = doc_text(a, s, d.v, d.n, &o, d.title);
    doc_job *j = text ? calloc(1, sizeof *j) : NULL;
    if (!j) {
        free(text);
        doc_src_free(&d);
        say(a, s, 5000, "cannot export: %s", tc_strerror(TC_E_NOMEM));
        return;
    }
    j->text = text;
    j->n = d.n;
    char name[200];
    if (typed[0]) typed_name(typed, o.format, name, sizeof name);
    else doc_src_name(a, &d, name, sizeof name);
    doc_src_free(&d);
    doc_path(folder, name, textout_doc_ext(o.format), j->path, sizeof j->path);
    int rooted = folder[0] == '/' || folder[0] == '\\' || (folder[0] && folder[1] == ':');
    if (rooted) {                       /* its .part is loose until named */
        char part[1420];
        snprintf(part, sizeof part, "%s.part", j->path);
        const char *lv[1] = { part };
        lib_loose_add(a->lib, lv, 1);
    }
    s->exporting = 1;
    say(a, s, 0, "exporting %u note%s as one document" ELLIPSIS, (unsigned)j->n, j->n == 1 ? "" : "s");
    if (!jobs_submit_lane(a->jobs, JOB_LANE_LIBRARY, doc_run, doc_done, j)) {     /* j is freed: doc_done(NULL, j) ran */
        s->exporting = 0;
        say(a, s, 5000, "cannot export: %s", tc_strerror(TC_E_NOMEM));
    }
}

int library_doc_get_info(app *a, library_doc_info *out)
{
    memset(out, 0, sizeof *out);
    libscreen *s = self(a);
    if (!s || !s->export_doc) return -1;
    textout_doc_opts o;
    doc_opts(&a->set, &o);
    doc_src d;
    if (doc_src_get(a, s, s->export_tape, TEXTOUT_AS_LISTED, &d) != TC_OK) return -1;
    out->n = d.n;
    for (size_t i = 0; i < d.n; i++) {
        out->n_proposed += proposed(s, &d.v[i]) != NULL;
        out->n_empty += !d.v[i].has_transcript;
        out->n_notes_field += d.v[i].notes_text && d.v[i].notes_text[strspn(d.v[i].notes_text, " \t\r\n")];
    }
    char nn[32];
    snprintf(nn, sizeof nn, "%u note%s", (unsigned)d.n, d.n == 1 ? "" : "s");
    if (d.picks) snprintf(out->what, sizeof out->what, "%u picked note%s", (unsigned)d.n, d.n == 1 ? "" : "s");
    else if (d.tape_name[0] && (s->export_tape || s->view == LV_TAPE))
        snprintf(out->what, sizeof out->what, "%s" DOT "%s", d.tape_name, nn);
    else snprintf(out->what, sizeof out->what, "%s listed", nn);
    snprintf(out->title, sizeof out->title, "%s", d.title);
    doc_src_name(a, &d, out->name, sizeof out->name);
    doc_src_free(&d);
    return 0;
}

char *library_doc_preview(app *a, int max_notes, int format)
{
    libscreen *s = self(a);
    if (!s || !s->export_doc) return NULL;
    textout_doc_opts o;
    doc_opts(&a->set, &o);
    if (format >= 0 && format < TEXTOUT_DOC_COUNT && format != TEXTOUT_DOC_SRT && o.format != TEXTOUT_DOC_SRT)
        o.format = format;
    doc_src d;
    if (doc_src_get(a, s, s->export_tape, o.order, &d) != TC_OK) return NULL;
    /* its first notes (those it would leave out not counted) */
    size_t k = 0;
    for (size_t i = 0; i < d.n && (int)k < max_notes; i++)
        if (o.empty || d.v[i].has_transcript || o.format == TEXTOUT_DOC_SRT) d.v[k++] = d.v[i];
    char *text = doc_text(a, s, d.v, k, &o, d.title);
    doc_src_free(&d);
    return text;
}

int library_doc_path(app *a, const char *typed, char *out, size_t cap)
{
    out[0] = 0;
    libscreen *s = self(a);
    if (!s || !s->export_doc || a->set.export_ask || !a->set.export_dir[0]) return -1;
    int format = a->set.export_doc >= 0 && a->set.export_doc < TEXTOUT_DOC_COUNT ? a->set.export_doc : 0;
    char name[200];
    if (typed && typed[0]) {
        typed_name(typed, format, name, sizeof name);
    } else {
        library_doc_info di;
        if (library_doc_get_info(a, &di) != 0) return -1;
        snprintf(name, sizeof name, "%s", di.name);
    }
    doc_path(a->set.export_dir, name, textout_doc_ext(format), out, cap);
    return 0;
}

/* Into the folder the dialog gave (or the export folder): the notes, or one document of them. */
static void export_to(app *a, libscreen *s, const char *folder)
{
    if (s->export_doc) start_doc(a, s, folder);
    else start_export(a, s, folder);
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

/* The folder for an export: the folder dialog (starting in the export folder), or straight into the
 * export folder when Preferences says not to ask. */
static void export_pick(app *a, libscreen *s)
{
    const char *dir = a->set.export_dir;
    if (!a->set.export_ask && dir[0]) {
        if (tc_mkdir(dir) != 0) {
            say(a, s, 6000, "cannot export: the folder %s cannot be made", dir);
            return;
        }
        export_to(a, s, dir);
        return;
    }
    if (a->win) SDL_ShowOpenFolderDialog(folder_chosen, a, a->win, dir[0] ? dir : NULL, false);
}

/* Export: the folder dialog (starting in the export folder), or straight into the export folder when
 * Preferences says not to ask. */
static void export_ask(app *a, libscreen *s)
{
    if (!s->n_notes || s->exporting) return;
    s->export_one = 0;
    s->export_doc = 0;
    export_pick(a, s);
}

/* Export this note: the one note alone, into the folder chosen next (or the export folder). */
static void export_ask_one(app *a, libscreen *s, int64_t id)
{
    if (!s->n_notes || s->exporting) return;
    s->export_one = id;
    s->export_doc = 0;
    export_pick(a, s);
}

/* Export as one document: its dialog (docdlg.h), for the notes of tape_id (its menu), or with 0 the
 * notes listed (the picked ones when two or more are). */
static void doc_ask(app *a, libscreen *s, int64_t tape_id)
{
    if (s->exporting || (!tape_id && !s->n_notes)) return;
    const lib_tape *t = tape_id ? find_tape(s, tape_id) : NULL;
    if (tape_id && (!t || !t->note_count)) {
        say(a, s, 4000, "nothing to export: the tape has no notes");
        return;
    }
    s->export_one = 0;
    s->export_doc = 1;
    s->export_tape = tape_id;
    s->doc_name[0] = 0;
    docdlg_open(a);
}

void library_doc_dialog(app *a, int64_t tape_id)
{
    libscreen *s = self(a);
    if (s) doc_ask(a, s, tape_id);
}

void library_doc_save(app *a, const char *name)
{
    libscreen *s = self(a);
    if (!s || !s->export_doc || s->exporting) return;
    snprintf(s->doc_name, sizeof s->doc_name, "%s", name ? name : "");
    export_pick(a, s);
}

void library_doc_cancel(app *a)
{
    libscreen *s = self(a);
    if (!s) return;
    s->export_doc = 0;
    s->export_tape = 0;
    s->doc_name[0] = 0;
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
    utf8_cut(name, 200);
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

/* A note of the side open in Review again (review_open_saved) stays where it is until that is done. */
static int held_by_review(app *a, libscreen *s, int64_t id)
{
    int i = note_index(s, id);
    if (i < 0 || !a->pending_saved || s->notes[i].side_id != a->pending_saved) return 0;
    say(a, s, 6000, "%s", tc_strerror(TC_E_INREVIEW));
    return 1;
}

static void delete_note(app *a, libscreen *s, int64_t id)
{
    if (held_by_review(a, s, id)) return;
    int at = s->cur;
    app_transcribe_cancel(a, id);               /* its audio is about to go */
    app_play_drop(a, id, 0);
    lib_paths paths = { NULL, 0 };
    int rc = lib_note_delete(a->lib, id, &paths);
    if (rc != TC_OK) {
        say(a, s, 5000, "not deleted: %s", tc_strerror(rc));
        return;
    }
    rcv_crash_point("delete-commit");           /* tests: killed before its files went (lib_sweep removes them) */
    app_note_forgotten(a, id);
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
        app_notice(a, K_ORANGE, 6000, a->pending_saved ? "a side of this tape is open in Review: save or close it first"
                                                       : "a recording of this tape waits in Review: save or discard it first");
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
    int rc = app_tape_delete(a, id, &paths);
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
    } else if ((s->focus == LF_CENTRE || s->focus == LF_RIGHT) && s->n_notes) {   /* the list's or the inspector's note */
        kind = DEL_NOTE;
        id = s->notes[s->cur].id;
        name = shown_title(s, &s->notes[s->cur], "Untitled", NULL);
        last = last_of_side(a, &s->notes[s->cur]);
    }
    if (!kind) return;
    /* Preferences, Safety: "Ask before deleting" off deletes at the first press */
    if (!a->set.ask_delete || (s->del_kind == kind && s->del_id == id && SDL_GetTicks() < s->del_until)) {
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

/* ---- the picked notes, together ---- */

/* How many sides lose their last note, and with it their recording, if the
 * picked notes go. */
static int sides_emptied(app *a, const libscreen *s)
{
    int lost = 0;
    for (size_t k = 0; k < s->n_picks; k++) {
        int i = note_index(s, s->picks[k]);
        if (i < 0) continue;
        const lib_note *n = &s->notes[i];
        int first = 1;                          /* each side counted once */
        for (size_t j = 0; j < k && first; j++) {
            int o = note_index(s, s->picks[j]);
            if (o >= 0 && s->notes[o].side_id == n->side_id) first = 0;
        }
        if (!first) continue;
        size_t mine = 0;
        for (size_t j = 0; j < s->n_picks; j++) {
            int o = note_index(s, s->picks[j]);
            if (o >= 0 && s->notes[o].side_id == n->side_id) mine++;
        }
        lib_note *v = NULL;
        size_t cnt = 0, same = 0;
        if (lib_notes_of_tape(a->lib, n->tape_id, &v, &cnt) != TC_OK) continue;
        for (size_t j = 0; j < cnt; j++) same += v[j].side_id == n->side_id;
        lib_notes_free(v, cnt);
        lost += same == mine;
    }
    return lost;
}

static int group_need(app *a, const libscreen *s)
{
    int k = 0;
    for (size_t i = 0; i < s->n_notes; i++) k += picked(s, s->notes[i].id) && need_text(a, &s->notes[i]);
    return k;
}

static void group_text(app *a, libscreen *s)
{
    if (!model_or_say(a)) return;
    int queued = 0;
    for (size_t i = 0; i < s->n_notes; i++)
        if (picked(s, s->notes[i].id) && need_text(a, &s->notes[i]) && app_transcribe(a, s->notes[i].id) == 0)
            queued++;
    if (queued) say(a, s, 4000, "speech to text for %d note%s", queued, queued == 1 ? "" : "s");
    else say(a, s, 4000, "every picked note has its text");
}

static void group_delete_ask(app *a, libscreen *s)
{
    if (!a->set.ask_delete || (s->del_kind == DEL_GROUP && SDL_GetTicks() < s->del_until)) {
        del_clear(s);
        size_t n = s->n_picks, done = 0;
        int64_t *ids = malloc((n ? n : 1) * sizeof *ids);
        if (!ids) return;
        memcpy(ids, s->picks, n * sizeof *ids);
        for (size_t k = 0; k < n; k++)
            if (held_by_review(a, s, ids[k])) { free(ids); return; }
        int at = s->cur;
        for (size_t k = 0; k < n; k++) {
            app_transcribe_cancel(a, ids[k]);
            app_play_drop(a, ids[k], 0);
            lib_paths paths = { NULL, 0 };
            if (lib_note_delete(a->lib, ids[k], &paths) != TC_OK) continue;
            app_note_forgotten(a, ids[k]);
            remove_files(a, &paths);
            lib_paths_free(&paths);
            done++;
        }
        free(ids);
        picks_clear(s);
        app_library_changed(a);
        select_note(a, s, at);
        if (done == n) say(a, s, 4000, "%u notes deleted", (unsigned)done);
        else say(a, s, 6000, "%u of %u notes deleted", (unsigned)done, (unsigned)n);
        return;
    }
    int lost = sides_emptied(a, s);
    s->del_kind = DEL_GROUP;
    s->del_id = 0;
    s->del_until = SDL_GetTicks() + 5000;
    app_wake_in(a, 5001);
    if (lost)
        say(a, s, 5000, "press Delete again to delete %u notes and the recording of %d side%s",
            (unsigned)s->n_picks, lost, lost == 1 ? "" : "s");
    else
        say(a, s, 5000, "press Delete again to delete %u notes", (unsigned)s->n_picks);
}

/* The tapes the picked notes can move to: all but one they are all on already. */
static int64_t group_home(const libscreen *s)
{
    int64_t home = 0;
    for (size_t k = 0; k < s->n_picks; k++) {
        int i = note_index(s, s->picks[k]);
        if (i < 0) continue;
        if (!home) home = s->notes[i].tape_id;
        else if (home != s->notes[i].tape_id) return 0;
    }
    return home;
}

static void group_move(app *a, libscreen *s, int64_t tape_id)
{
    const lib_tape *t = find_tape(s, tape_id);
    char name[256];                         /* a tape's name: up to 200 bytes */
    copy_cut(name, sizeof name, t ? t->name : "");
    int moved = 0, rc = TC_OK;
    for (size_t k = 0; k < s->n_picks; k++) {
        int r = lib_note_move(a->lib, s->picks[k], tape_id);
        if (r == TC_OK) moved++;
        else rc = r;
    }
    app_library_changed(a);
    if (rc != TC_OK) say(a, s, 5000, "moved %d, the rest not: %s", moved, tc_strerror(rc));
    else say(a, s, 4000, "moved %d notes to %s", moved, name);
}

/* ---- tags ---- */

/* The i-th tag of a "a, b" list into out; 0 past the end. */
static int tag_at(const char *csv, int i, char *out, size_t cap)
{
    for (const char *p = csv ? csv : ""; *p;) {
        const char *e = strchr(p, ','), *end = e ? e : p + strlen(p), *b = p, *c = end;
        while (b < c && *b == ' ') b++;
        while (c > b && c[-1] == ' ') c--;
        if (c > b && i-- == 0) {
            snprintf(out, cap, "%.*s", (int)(c - b), b);
            return 1;
        }
        p = e ? e + 1 : end;
    }
    return 0;
}

static int has_tag(const char *csv, const char *tag)
{
    char t[128];
    for (int i = 0; tag_at(csv, i, t, sizeof t); i++)
        if (!utf8_cmp_ci(t, tag)) return 1;
    return 0;
}

/* The tags on any of the picked notes, the i-th into out. */
static int group_tag_at(const libscreen *s, int i, char *out, size_t cap)
{
    char t[128];
    for (size_t r = 0; r < s->n_notes; r++) {
        if (!picked(s, s->notes[r].id)) continue;
        for (int k = 0; tag_at(s->note_tags[r], k, t, sizeof t); k++) {
            int seen = 0;                        /* on an earlier picked note already */
            for (size_t q = 0; q < r && !seen; q++)
                seen = picked(s, s->notes[q].id) && has_tag(s->note_tags[q], t);
            for (int j = 0; j < k && !seen; j++) {
                char o[128];
                seen = tag_at(s->note_tags[r], j, o, sizeof o) && !utf8_cmp_ci(o, t);
            }
            if (!seen && i-- == 0) {
                snprintf(out, cap, "%s", t);
                return 1;
            }
        }
    }
    return 0;
}

/* Adds tag to (on) or takes it off every picked note. */
static void group_tag(app *a, libscreen *s, const char *tag, int on)
{
    int rc = TC_OK, changed = 0;
    for (size_t r = 0; r < s->n_notes; r++) {
        if (!picked(s, s->notes[r].id)) continue;
        const char *csv = s->note_tags[r] ? s->note_tags[r] : "";
        if (on == has_tag(csv, tag)) continue;
        char next[2048] = "", t[128];
        if (on) {
            snprintf(next, sizeof next, "%s%s%s", csv, *csv ? ", " : "", tag);
        } else {
            for (int k = 0; tag_at(csv, k, t, sizeof t); k++) {
                if (!utf8_cmp_ci(t, tag)) continue;
                size_t l = strlen(next);
                snprintf(next + l, sizeof next - l, "%s%s", l ? ", " : "", t);
            }
        }
        int r2 = lib_note_set_tags(a->lib, s->notes[r].id, next);
        if (r2 == TC_OK) changed++;
        else rc = r2;
    }
    app_library_changed(a);
    if (rc != TC_OK) say(a, s, 5000, "tags not saved: %s", tc_strerror(rc));
    else if (changed && on) say(a, s, 3000, "tagged %d note%s " LQUOTE "%s" RQUOTE, changed, changed == 1 ? "" : "s", tag);
    else if (changed) say(a, s, 3000, "took " LQUOTE "%s" RQUOTE " off %d note%s", tag, changed, changed == 1 ? "" : "s");
}

/* What is being typed in a tags field: the part after its last comma. */
static const char *tag_typed(const char *field)
{
    const char *c = strrchr(field, ',');
    const char *p = c ? c + 1 : field;
    while (*p == ' ') p++;
    return p;
}

/* The tags in use that start with what is typed and are not in the field yet,
 * most used first. */
static void suggest(libscreen *s, const char *field)
{
    const char *typed = tag_typed(field);
    int tl = (int)strlen(typed), ml = 0;
    s->n_sugg = 0;
    for (size_t i = 0; i < s->n_tags && s->n_sugg < 6; i++) {
        const char *name = s->tags[i].name;
        if (tl && utf8_find_ci(name, (int)strlen(name), 0, typed, &ml) != 0) continue;
        if (tl && ml == (int)strlen(name)) continue;           /* typed in full already */
        if (has_tag(field, name)) continue;
        s->sugg[s->n_sugg++] = name;
    }
}

/* Puts suggestion i in place of what is typed. */
static void suggest_take(libscreen *s, textfield *f, int i)
{
    if (i < 0 || i >= s->n_sugg) return;
    const char *typed = tag_typed(f->s);
    char next[2048];
    snprintf(next, sizeof next, "%.*s%s, ", (int)(typed - f->s), f->s, s->sugg[i]);
    tf_set(f, next);
}

static void grouptag_start(app *a, libscreen *s)
{
    tf_set(&s->grouptag, "");
    s->edit = LE_GROUPTAG;
    s->text_keys = 0;
    set_focus(a, s, LF_RIGHT);
    show_tab(a, LTAB_DETAILS);
}

static void grouptag_end(app *a, libscreen *s, int save)
{
    s->edit = LE_NONE;
    set_focus(a, s, s->focus);
    if (!save) return;
    char t[128];
    for (int k = 0; tag_at(s->grouptag.s, k, t, sizeof t); k++) group_tag(a, s, t, 1);
}

/* The menus: a row's index is what it does. A row asked once (ctx_ask) is shown
 * as "Click again", so the menu is opened anew at the same place. */
enum { CT_RENAME, CT_DOC, CT_PROPOSED, CT_TOTAPE, CT_DELETE };
enum { CN_PLAY, CN_RENAME, CN_PROPOSED, CN_TEXT, CN_COPY, CN_EXPORT, CN_VERSION, CN_MOVE, CN_TOTAPE, CN_REVIEW, CN_DELETE };

/* The notes of a tape (0: the picked ones) that have a proposed title: their ids (malloc'd, *n of them).
 * The picked ones by their ids: no walk over the whole library for each. */
static int64_t *with_proposed(const libscreen *s, int64_t tape_id, size_t *n)
{
    *n = 0;
    size_t cap = tape_id ? s->n_every : s->n_picks;
    int64_t *ids = malloc((cap ? cap : 1) * sizeof *ids);
    if (!ids) return NULL;
    if (!tape_id) {
        for (size_t i = 0; i < s->n_picks; i++)
            if (proposal_of(s, s->picks[i])) ids[(*n)++] = s->picks[i];
        return ids;
    }
    for (size_t i = 0; i < s->n_every; i++)
        if (s->every[i].tape_id == tape_id && proposed(s, &s->every[i])) ids[(*n)++] = s->every[i].id;
    return ids;
}

/* How many of the picked notes have a proposed title (drawn every frame: no memory taken). */
static size_t picked_proposed(const libscreen *s)
{
    size_t n = 0;
    for (size_t i = 0; s->n_prop && i < s->n_picks; i++) n += proposal_of(s, s->picks[i]) != NULL;
    return n;
}

static void tape_menu(app *a, libscreen *s)
{
    ui *u = &a->ui;
    if (!find_tape(s, s->ctx_id)) return;
    size_t np;
    free(with_proposed(s, s->ctx_id, &np));
    char pc[24];
    snprintf(pc, sizeof pc, "%u", (unsigned)np);
    s->ctx_noprop = !np;                /* the row only where there are some */
    ui_menu_open(u, MENU_LIB_TAPE, 0, s->ctx_x, s->ctx_y, 0, 0, 0, 0);
    ui_menu_add(u, "Rename", "", 0);
    ui_menu_add(u, "Export as one document" ELLIPSIS, textout_doc_label(a->set.export_doc), 0);
    if (np) ui_menu_add(u, "Use proposed titles", pc, 0);
    ui_menu_add(u, "Copy to tape" ELLIPSIS, "", 0);
    ui_menu_add(u, s->ctx_ask == CT_DELETE ? "Click again to delete" : "Delete tape", "del", s->ctx_ask == CT_DELETE);
}

/* The proposed titles of a tape's notes (0: of the picked ones) become their titles. */
static void take_all(app *a, libscreen *s, int64_t tape_id)
{
    size_t n;
    int64_t *ids = with_proposed(s, tape_id, &n);
    if (!ids) return;
    int took = n ? take_proposed(a, s, ids, n) : 0;
    free(ids);
    if (took) say(a, s, 4000, "%d note%s took the title%s proposed", took, took == 1 ? "" : "s", took == 1 ? "" : "s");
    else if (!n) say(a, s, 4000, "no proposed titles: the notes have titles of their own, or no text");
}

/* The chosen note takes its proposed title. */
static void take_one(app *a, libscreen *s)
{
    if (!s->n_notes) return;
    const lib_note *n = &s->notes[s->cur];
    int64_t id = n->id;
    if (!proposed(s, n)) {
        say(a, s, 4000, !default_title(n->title) ? "this note has a title of its own" : "no title to propose: the note has no text");
        return;
    }
    if (take_proposed(a, s, &id, 1)) say(a, s, 4000, "the proposed title is the note's title now");
}

/* Whether the note plays (or would play) its cleaned copy: as it is in the player, else as the
 * preference has it, when it has one. */
static int note_cleaned(const app *a, const lib_note *n)
{
    if (a->has_now && a->now.id == n->id) return a->now_cleaned;
    return a->prefer_cleaned && n->cleaned_path;
}

static void note_menu(app *a, libscreen *s)
{
    ui *u = &a->ui;
    int i = note_index(s, s->ctx_id);
    if (i < 0) return;
    const lib_note *n = &s->notes[i];
    int playing = a->has_now && app_now_id(a) == n->id && player_state(a->pl) == PL_PLAYING;
    int has_text = n->has_transcript || n->transcript_at;
    int cleaned = note_cleaned(a, n);
    const char *text = tr_note_state(a->tr, n->id, NULL) != TR_NONE ? "Stop speech to text"
                     : s->ctx_ask == CN_TEXT ? "Click again to redo the text"
                     : has_text ? "Redo speech to text" : "Speech to text";
    ui_menu_open(u, MENU_LIB_NOTE, 0, s->ctx_x, s->ctx_y, 0, 0, 0, 0);
    ui_menu_add(u, playing ? "Pause" : "Play", "space", 0);
    ui_menu_add(u, "Rename", "e", 0);
    s->ctx_noprop = !proposed(s, n);      /* the row only where there is one */
    if (!s->ctx_noprop) ui_menu_add(u, "Use proposed title", "p", 0);
    ui_menu_add(u, text, "t", s->ctx_ask == CN_TEXT);
    ui_menu_add(u, "Copy text", "c", 0);
    ui_menu_add(u, "Export this note", "", 0);     /* x and the Export button: the whole list */
    ui_menu_add(u, cleaned ? "Hear the original" : "Hear the cleaned", n->cleaned_path ? "o" : "not cleaned", 0);
    ui_menu_add(u, "Move to tape" ELLIPSIS, "", 0);
    ui_menu_add(u, "Copy to tape" ELLIPSIS, "", 0);
    char again[48];
    snprintf(again, sizeof again, "Open side %c in Review", n->side);
    ui_menu_add(u, again, "", 0);
    ui_menu_add(u, s->ctx_ask == CN_DELETE ? (last_of_side(a, n) ? "Click again: deletes the side's recording too"
                                                                  : "Click again to delete")
                                           : "Delete note", "del", s->ctx_ask == CN_DELETE);
}

enum { CG_TEXT, CG_EXPORT, CG_DOC, CG_PROPOSED, CG_MOVE, CG_TOTAPE, CG_DELETE, CG_CLEAR };

/* The menu for the picked notes. */
static void group_menu(app *a, libscreen *s)
{
    ui *u = &a->ui;
    char t[64], e[64], m[64], c[64], d[96];
    int need = group_need(a, s);
    snprintf(t, sizeof t, "Speech to text" DOT "%d note%s", need, need == 1 ? "" : "s");
    snprintf(e, sizeof e, "Export %u notes", (unsigned)s->n_picks);
    snprintf(m, sizeof m, "Move %u notes to tape" ELLIPSIS, (unsigned)s->n_picks);
    snprintf(c, sizeof c, "Copy %u notes to tape" ELLIPSIS, (unsigned)s->n_picks);
    if (s->ctx_ask == CG_DELETE) snprintf(d, sizeof d, "Click again to delete %u notes", (unsigned)s->n_picks);
    else snprintf(d, sizeof d, "Delete %u notes", (unsigned)s->n_picks);
    ui_menu_open(u, MENU_LIB_NOTE, 0, s->ctx_x, s->ctx_y, 0, 0, 0, 0);
    ui_menu_add(u, t, "t", 0);
    ui_menu_add(u, e, "x", 0);
    ui_menu_add(u, "Export as one document" ELLIPSIS, "shift x", 0);
    size_t np = picked_proposed(s);
    char pt[64];
    snprintf(pt, sizeof pt, "Use proposed titles" DOT "%u", (unsigned)np);
    ui_menu_add(u, pt, "p", 0);
    if (!np) ui_menu_dim_last(u);       /* greyed, as the Inspector's key */
    ui_menu_add(u, m, "", 0);
    ui_menu_add(u, c, "", 0);
    ui_menu_add(u, d, "del", s->ctx_ask == CG_DELETE);
    ui_menu_add(u, "Unpick", "esc", 0);
}

/* The tape a move menu row stands for: all tapes but the one the note (or all
 * the picked notes) is on, in the browser's order. */
static int64_t move_home(const libscreen *s)
{
    if (s->ctx_group) return group_home(s);
    int i = note_index(s, s->ctx_id);
    return i < 0 ? 0 : s->notes[i].tape_id;
}

static int64_t move_target(const libscreen *s, int index)
{
    int64_t home = move_home(s);
    int k = 0;
    for (size_t t = 0; t < s->n_tapes; t++) {
        if (s->tapes[t].id == home) continue;
        if (k++ == index) return s->tapes[t].id;
    }
    return 0;
}

/* The other tapes, in the browser's order. */
static void move_menu(app *a, libscreen *s)
{
    ui *u = &a->ui;
    if (!s->ctx_group && note_index(s, s->ctx_id) < 0) return;
    ui_menu_open(u, MENU_LIB_MOVE, 0, s->ctx_x, s->ctx_y, 0, 0, 0, 0);
    int64_t home = move_home(s);
    int k = 0;
    for (size_t t = 0; t < s->n_tapes; t++) {
        if (s->tapes[t].id == home) continue;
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
    s->ctx_group = menu != MENU_LIB_TAPE && !id && group(s);     /* id 0: the picked notes */
    if (menu == MENU_LIB_TAPE) tape_menu(a, s);
    else if (menu == MENU_LIB_MOVE) move_menu(a, s);
    else if (s->ctx_group) group_menu(a, s);
    else note_menu(a, s);
}

static void move_note(app *a, libscreen *s, int64_t id, int64_t tape_id)
{
    int at = s->cur;
    const lib_tape *t = find_tape(s, tape_id);
    char name[256];                         /* a tape's name: up to 200 bytes */
    copy_cut(name, sizeof name, t ? t->name : "");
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
        if (s->ctx_noprop && index >= CT_PROPOSED) index++;
        if (index == CT_RENAME) {
            rename_start(a, s, s->ctx_id);
        } else if (index == CT_DOC) {
            doc_ask(a, s, s->ctx_id);
        } else if (index == CT_PROPOSED) {
            take_all(a, s, s->ctx_id);
        } else if (index == CT_TOTAPE) {
            library_copy_to_tape(a, s->ctx_id);
        } else if (index == CT_DELETE) {
            if (s->ctx_ask != CT_DELETE && a->set.ask_delete) {
                s->ctx_ask = CT_DELETE;
                tape_menu(a, s);
            } else {
                delete_tape(a, s, s->ctx_id);
            }
        }
        return;
    }
    if (menu == MENU_LIB_MOVE) {
        int64_t to = move_target(s, index);
        if (to && s->ctx_group && group(s)) group_move(a, s, to);
        else if (to && !s->ctx_group) move_note(a, s, s->ctx_id, to);
        return;
    }
    if (s->ctx_group) {
        if (!group(s)) return;
        switch (index) {
        case CG_TEXT: group_text(a, s); break;
        case CG_EXPORT: export_ask(a, s); break;
        case CG_DOC: doc_ask(a, s, 0); break;
        case CG_PROPOSED: take_all(a, s, 0); break;
        case CG_MOVE: move_menu(a, s); break;
        case CG_TOTAPE: library_copy_to_tape(a, 0); break;
        case CG_DELETE:
            if (s->ctx_ask != CG_DELETE && a->set.ask_delete) {
                s->ctx_ask = CG_DELETE;
                group_menu(a, s);
            } else {
                s->del_kind = DEL_GROUP;            /* asked once already, in the menu */
                s->del_until = SDL_GetTicks() + 5000;
                group_delete_ask(a, s);
            }
            break;
        case CG_CLEAR: picks_clear(s); break;
        default: break;
        }
        return;
    }
    int i = note_index(s, s->ctx_id);
    if (i < 0) return;
    set_focus(a, s, LF_CENTRE);
    select_note(a, s, i);                       /* the actions work on the chosen note */
    if (s->ctx_noprop && index >= CN_PROPOSED) index++;
    const lib_note *n = &s->notes[i];
    switch (index) {
    case CN_PLAY: toggle_play(a, s); break;
    case CN_RENAME: edit_start(a, s, FD_TITLE); break;
    case CN_PROPOSED: take_one(a, s); break;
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
    case CN_EXPORT: export_ask_one(a, s, n->id); break;
    case CN_VERSION:
        if (!n->cleaned_path) say(a, s, 4000, "this note has no cleaned copy: it plays as on the tape");
        else app_set_cleaned(a, !note_cleaned(a, n));
        break;
    case CN_MOVE: move_menu(a, s); break;
    case CN_TOTAPE:
        if (totape_set_notes(a, &n->id, 1) == 0) {
            app_set_tab(a, TAB_DOCK);
            dock_show_totape(a);
        }
        break;
    case CN_REVIEW: review_open_saved(a, n->id); break;
    case CN_DELETE:
        if (s->ctx_ask != CN_DELETE && a->set.ask_delete) {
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

/* s (a buffer of cap bytes) cut in place to maxw with a trailing "…" when it does not fit, as
 * ui_str_fit would draw it: for a title handed to a panel's strip. */
static void cut_to_cap(ui *u, ui_font f, char *s, size_t cap, float maxw)
{
    int n = (int)strlen(s);
    if (ui_strn_w(u, f, s, n) <= maxw) return;
    const char *ell = "\xE2\x80\xA6";
    float ew = ui_str_w(u, f, ell), acc = 0;
    int lo = 0;
    while (lo < n) {
        int nx = utf8_next(s, n, lo);
        acc += ui_strn_w(u, f, s + lo, nx - lo);
        if (acc + ew > maxw) break;
        lo = nx;
    }
    while (lo > 0 && s[lo - 1] == ' ') lo--;
    while (lo > 0 && (size_t)lo + 4 > cap) lo = utf8_prev(s, lo);
    memcpy(s + lo, ell, 4);                 /* with its 0 */
}
#define cut_to(u, f, buf, maxw) cut_to_cap(u, f, buf, sizeof(buf), maxw)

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

/* Under a tape of the browser: its two sides as thin lanes with its notes where they are. */
static void tape_map(app *a, libscreen *s, const lib_tape *tp, float x, float y, float w, int on, float y0, float y1)
{
    ui *u = &a->ui;
    if (y + MAP_H <= y0 || y >= y1) return;
    ui_font f = ui_f(T_MONO, 8);
    for (int sd = 0; sd < 2; sd++) {
        float ly = y + 3 + sd * 9, lx = x + 10, lw = w - 10;
        ui_str(u, f, x, ly + 2, sd ? "B" : "A", UK(u, K_FAINT));
        ui_rect(u, lx, ly, lw, 4, UK(u, K_WELL));
        double base = 0, end = 0;       /* a later recording of the side goes after the earlier (note_place_s) */
        int64_t side_id = -1;
        for (size_t i = 0; i < s->n_every; i++) {
            const lib_note *n = &s->every[i];
            if (n->tape_id != tp->id || n->side != (sd ? 'B' : 'A')) continue;
            if (n->side_id != side_id) {
                side_id = n->side_id;
                base = end;
            }
            double st = base + note_start_s(n);
            end = fmax(end, st + note_seconds(n));
            double cap = side_capacity(tp, n->speed_cms > 0 ? n->speed_cms : 2.4);
            if (cap <= 0) continue;
            double a0 = st / cap, a1 = (st + note_seconds(n)) / cap;
            if (a0 > 1) continue;
            if (a1 > 1) a1 = 1;
            float nx = lx + lw * (float)a0, nw = fmaxf(1.5f, lw * (float)(a1 - a0) - 1);
            int sel = s->n_notes && s->notes[s->cur].id == n->id;
            ui_rect(u, nx, ly, nw, 4, sel ? in_lit(u) : on ? ui_mix(UK(u, K_ACCENT), UK(u, K_WELL), 0.35f) : UK(u, K_CLIPHEAD));
        }
    }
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

    /* the bottom: what is in the library (where there is room), the library folder and Record a side */
    float bh = 10 + 14 + 3 + 18 + 6 + 16 + 10 + 30 + 10;
    float gap = 10, content = ROW + ROW * (1 + (float)s->n_tapes + 1) + (float)s->n_tapes * MAP_H + 10 + ROW + ROW * ((float)s->n_tags + 1);
    float tot_h = 10 + 14 + 6 + 5 * 17 + 4;
    int show_tot = h - (fy + 26 + 6 - y) - bh - tot_h >= fminf(content, 4 * ROW + 2 * MAP_H);
    if (show_tot) bh += tot_h;
    float by = y + h - bh;
    float ly0 = fy + 26 + 6, ly1 = by;

    /* tapes and tags, scrolled if they do not fit */
    s->browse_h = ly1 - ly0;
    content = browse_content(s, &gap);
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
        tape_map(a, s, tp, rx + 10, ry, rw - 20, item_on(s, LI_TAPE, (int)i), ly0, ly1);
        ry += MAP_H;
    }
    if (s->edit == LE_NEWTAPE) {
        ui_rect(u, rx, ry, rw, ROW, UK(u, K_KEY));
        ui_str(u, b, rx + 10, ry + ROW / 2, "+", UK(u, K_DIM));
        tf_draw(u, &s->newtape, b, rx + 22, ry + ROW / 2, rw - 32, UK(u, K_TEXT), 1);
        hit_band(u, rx, ry, rw, ROW, ly0, ly1, LH_NEWTAPE, 0);
    } else {
        browse_row(u, rx, ry, rw, "+ New tape", "", 0, 1, LH_NEWTAPE, 0, ly0, ly1);
    }
    ry += ROW + gap;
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
    if (maxs > 0) {                     /* more than it shows: a thin bar at the edge, as the inspector's */
        float vh = ly1 - ly0 - 4, th = fmaxf(12, vh * vh / (vh + maxs));
        ui_rrect_a(u, x + w - 6, ly0 + 2 + (vh - th) * s->browse_scroll / maxs, 3, th, 1.5f, UK(u, K_DIM), 0.6f);
        /* and where rows go on out of view, a line along the cut edge */
        if (s->browse_scroll > 0.5f) ui_rect_a(u, x + 1, ly0, w - 2, 1, UK(u, K_ROWLINE), 1);
        if (s->browse_scroll < maxs - 0.5f) ui_rect_a(u, x + 1, ly1 - 1, w - 2, 1, UK(u, K_ROWLINE), 1);
    }

    float cx = x + 10, cw = w - 20, cy = by + 10;
    if (show_tot) {
        /* what is in the library: notes and their time, text and words, languages, cleaned copies, the disk */
        ui_label(u, cx, cy + 7, "In the library", UK(u, K_DIM));
        cy += 14 + 6 + 8;
        char v[96], t[16];
        int64_t nn = (int64_t)s->n_every;
        fmt_mmss(t, sizeof t, s->tot_secs);
        snprintf(v, sizeof v, "%lld" DOT "%s", (long long)nn, t);
        in_row(u, cx, cy, cw, "Notes", v, 0);
        cy += 17;
        snprintf(v, sizeof v, "%lld of %lld" DOT "%lld words", (long long)s->tot_text, (long long)nn, (long long)s->tot_words);
        in_row(u, cx, cy, cw, "With text", v, 0);
        cy += 17;
        in_row(u, cx, cy, cw, "Languages", s->tot_langs[0] ? s->tot_langs : DASH, 0);
        cy += 17;
        snprintf(v, sizeof v, "%lld", (long long)s->tot_cleaned);
        in_row(u, cx, cy, cw, "Cleaned copies", v, 0);
        cy += 17;
        fmt_size(v, sizeof v, s->tot_bytes);
        in_row(u, cx, cy, cw, "On disk", v, 0);
        ui_hit(u, cx, cy - 8, cw, 16, LH_BROWSE, 0);
        ui_tip(u, "The library's sound files: the originals, the copies kept beside them, the cleaned copies");
        cy += 9 + 4 + 10;
        ui_rect(u, x + 1, cy - 10, w - 2, 1, UK(u, K_ROWLINE));
    }
    /* library folder (changed in Preferences) */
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
    {   /* how full its disk is */
        int64_t fb = app_disk_free(a), tb = app_disk_total(a);
        in_bar(u, cx, cy, cw, 3, fb >= 0 && tb > 0 ? (float)(1.0 - (double)fb / (double)tb) : -1, UK(u, K_DIM));
        ui_hit(u, cx, cy - 3, cw, 9, LH_BROWSE, 0);
        ui_tip(u, "How full the disk of the library folder is");
        cy += 6;
    }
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

/* The tape as its two sides, each note a clip where it is on the side. Outside a
 * tape's own view it is the selected note's tape: its notes not in the list are
 * dimmed, and clicking one opens the tape. */
static void draw_lanes(app *a, libscreen *s, float x, float y, float w)
{
    ui *u = &a->ui;
    const ui_theme *t = u->t;
    const lib_tape *tp = find_tape(s, s->map_tape);
    int64_t cur_id = s->n_notes ? s->notes[s->cur].id : 0, now_id = app_now_id(a);
    float lx = x + 92 + 8, lw = w - 100;
    s->r_lanes = (lib_rect){ lx, y, lw, 2 * LANE_H + 4 };
    double full = 0;
    for (int side = 0; side < 2; side++) {
        char c = side ? 'B' : 'A';
        float ry = y + side * (LANE_H + 4);
        double speed = 2.4, used = 0;
        int count = 0;
        for (size_t i = 0; i < s->n_map; i++)
            if (s->map[i].side == c) {
                speed = s->map[i].speed_cms;
                used += note_seconds(&s->map[i]);
                count++;
            }
        full = side_capacity(tp, speed);
        /* the side cell */
        ui_box(u, x, ry, 92, LANE_H, t->r_lane, UK(u, K_STRIP), UK(u, K_EDGE));
        char name[16], info[48], u1[16], u2[16];
        snprintf(name, sizeof name, "Side %c", c);
        int waiting = a->has_pending && a->pending.tape_id == s->map_tape && a->pending.side == c;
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
        for (size_t i = 0; i < s->n_map; i++) {
            const lib_note *n = &s->map[i];
            if (n->side != c) continue;
            double st = note_start_s(n), len = note_seconds(n);
            float cx = px0 + (float)(st / full) * pw, cw = (float)(len / full) * pw;
            if (cx < last + 2) cx = last + 2;           /* never on top of the one before */
            if (cw < 3) cw = 3;
            if (cx >= px0 + pw) break;
            last = cx + cw;
            int on = n->id == cur_id || picked(s, n->id), out = note_index(s, n->id) < 0;
            uint32_t well = UK(u, K_WELL);
            uint32_t body = on ? UK(u, K_ACCENTDIM) : UK(u, K_CLIPBODY);
            uint32_t head = on ? UK(u, K_ACCENT) : UK(u, K_CLIPHEAD);
            uint32_t ink = on ? UK(u, K_ONACCENT) : out ? UK(u, K_DIM) : UK(u, K_TEXT);
            uint32_t wave = on ? UK(u, K_ACCENT) : UK(u, K_WAVE);
            if (out && !on) {                           /* on the tape, not in this list */
                body = ui_mix(body, well, 0.55f);
                head = ui_mix(head, well, 0.55f);
                wave = ui_mix(wave, well, 0.6f);
            }
            float cy = ry + 3, ch = LANE_H - 6;
            ui_rrect(u, cx, cy, cw, ch, 2, body);
            ui_clip(u, cx, cy, cw, ch);
            ui_rrect(u, cx, cy, cw, 15 + 2, 2, head);
            ui_rect(u, cx, cy + 15, cw, 2, body);
            ui_font hf = ui_f(T_SEMI, 10);
            int grey;
            const char *nm = shown_title(s, n, "Untitled", &grey);
            if (cw > 12) ui_str_fit(u, hf, cx + 5, cy + 7.5f, cw - 7, nm, grey ? ui_mix(ink, head, 0.45f) : ink);
            int nb = (int)lround(len / 9);
            if (nb < 6) nb = 6;
            int maxb = (int)((cw - 6 + 1) / 2);
            if (nb > maxb) nb = maxb;
            float bars[256];
            if (nb > 256) nb = 256;
            if (nb > 0 && note_bars(a, n, bars, nb))
                ui_bars(u, cx + 3, cy + 15 + 2, cw - 6, ch - 15 - 4, bars, nb, 1, 0, 0, wave);
            ui_unclip(u);
            if (n->id == now_id && len > 0) {           /* where the player is */
                double f = app_now_pos(a) / len;
                if (f < 0) f = 0;
                if (f > 1) f = 1;
                ui_rect(u, floorf(cx + (float)f * (cw - 2)), ry + 1, 2, LANE_H - 2, UK(u, K_TEXT));
            }
            ui_hit(u, cx, cy, cw, ch, LH_CLIP, (int)i);
            ui_tip(u, shown_title(s, n, "Untitled note", NULL));
        }
        ui_unclip(u);
    }
    /* the time axis under the lanes; elsewhere than its own view, the tape's name */
    float ay = y + 2 * LANE_H + 4 + 8;
    ui_font af = ui_f(T_MONO, 10);
    if (s->view != LV_TAPE && tp) {
        ui_str_fit(u, ui_f(T_SEMI, 11), x, ay, 92, tp->name, UK(u, K_TEXT));
        for (size_t i = 0; i < s->n_tapes; i++)
            if (s->tapes[i].id == tp->id) {
                ui_hit(u, x, ay - 8, 92, 16, LH_TAPE, (int)i);
                ui_tip(u, "The selected note's tape \xC2\xB7 click to open it");
            }
    }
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

/* The table's columns: what each shows, its width (0: takes the rest), its head
 * and the order clicking the head gives. */
enum { CK_NUM, CK_TITLE, CK_WHERE, CK_DATE, CK_WAVE, CK_TAGS, CK_TEXT, CK_WORDS, CK_LUFS, CK_FLOOR, CK_TIME, CK_COUNT };
static const struct { float w; const char *head; int sort; const char *tip; } COLS[CK_COUNT] = {
    [CK_NUM] = { 26, "#", SORT_NONE, "As on the tapes" },
    [CK_TITLE] = { 0, "Title", SORT_TITLE, "Sort by title: click again to reverse" },
    [CK_WHERE] = { 92, "Where", SORT_WHERE, "Sort by tape and side: click again to reverse" },
    [CK_DATE] = { 92, "Date", SORT_DATE,
                  "When it was said (a year in Recorded), else when it was digitized: click to sort" },
    [CK_WAVE] = { 104, "Wave", -1, NULL },
    [CK_TAGS] = { 130, "Tags", -1, NULL },
    [CK_TEXT] = { 40, "Text", SORT_TEXT, "Notes with text first: click again to reverse" },
    [CK_WORDS] = { 46, "Words", -1, NULL },
    [CK_LUFS] = { 48, "LUFS", -1, NULL },
    [CK_FLOOR] = { 48, "Floor", -1, NULL },
    [CK_TIME] = { 48, "Time", SORT_TIME, "Sort by length: click again to reverse" },
};

/* The columns at width w: inside one tape the Date stands where the Where
 * would say the same tape; on narrow windows the tags, then the wave, then the
 * date give way. */
static void table_cols(const libscreen *s, float x, float w, cols *c, int *kind)
{
    int all[CK_COUNT], n = 0;
    for (int k = 0; k < CK_COUNT; k++)
        if (k != CK_WHERE || s->view != LV_TAPE) all[n++] = k;
    static const int drop[6] = { CK_TAGS, CK_FLOOR, CK_WAVE, CK_LUFS, CK_WORDS, CK_DATE };
    for (int d = 0; d <= 6; d++) {
        float spec[CK_COUNT];
        int m = 0;
        for (int i = 0; i < n; i++) {
            int gone = 0;
            for (int j = 0; j < d; j++) gone |= all[i] == drop[j];
            if (gone) continue;
            kind[m] = all[i];
            spec[m++] = COLS[all[i]].w;
        }
        cols_layout(c, x, w, spec, m, 10, 12);
        if (c->w[1] >= (d == 0 ? 170 : 150)) return;
    }
}

static const char *const FILTER_NAMES[FL_COUNT] = { "All", "No text", "With text", "Untitled" };
static const char *const FILTER_TIPS[FL_COUNT] = {
    "Every note of this list", "Only the notes without text yet", "Only the notes with text",
    "Only the notes still without a name" };

/* The filters, right of the Notes strip, ending at x1. */
static void draw_filters(app *a, libscreen *s, float x1, float y)
{
    ui *u = &a->ui;
    float cy = y + UI_STRIP / 2 + 0.5f;
    for (int f = FL_COUNT - 1; f >= 0; f--) {
        float lw = ui_label_w(u, FILTER_NAMES[f]), cw = lw + 14, cx = x1 - cw;
        int on = s->filter == f, hov = ui_hover(u, cx, cy - 9, cw, 18);
        if (on) ui_rrect(u, cx, cy - 9, cw, 18, 4, UK(u, K_KEY));
        else if (hov) ui_rrect_a(u, cx, cy - 9, cw, 18, 4, UK(u, K_KEY), 0.5f);
        ui_label(u, cx + 7, cy, FILTER_NAMES[f], on ? UK(u, K_ACCENT) : UK(u, K_DIM));
        ui_hit(u, cx, cy - 9, cw, 18, LH_FILTER, f);
        ui_tip(u, FILTER_TIPS[f]);
        x1 = cx - 2;
    }
}

static void draw_table(app *a, libscreen *s, float x, float y, float w, float h)
{
    ui *u = &a->ui;
    cols c;
    int kind[CK_COUNT];
    table_cols(s, x, w, &c, kind);

    /* the heads: click to sort, the sorted one lit with its direction */
    ui_rect(u, x, y, w, 24, UK(u, K_BAR));
    ui_rect(u, x, y + 23, w, 1, u->t->strip_edge ? u->t->strip_edge : UK(u, K_ROWLINE));
    for (int i = 0; i < c.n; i++) {
        int k = kind[i], srt = COLS[k].sort;
        int lit = srt >= 0 && srt == s->sort && (srt != SORT_NONE || s->sort_desc);
        const char *arrow = !lit ? "" : s->sort_desc ? " \xE2\x96\xBC" : " \xE2\x96\xB2";
        char lb[32];
        snprintf(lb, sizeof lb, "%s%s", COLS[k].head, arrow);
        ui_font hf = table_head_font(u);
        float lw = ui_str_w(u, hf, lb);
        int right = i == c.n - 1 || k == CK_WORDS || k == CK_LUFS || k == CK_FLOOR;
        float lx = right ? c.x[i] + c.w[i] - lw : c.x[i];
        int hov = srt >= 0 && ui_hover(u, c.x[i] - 4, y, c.w[i] + 8, 24);
        ui_str(u, hf, lx, y + 12, lb, lit ? UK(u, K_ACCENT) : hov ? UK(u, K_TEXT) : UK(u, K_DIM));
        if (srt >= 0) {
            ui_hit(u, c.x[i] - 4, y, c.w[i] + 8, 24, LH_HEAD, srt);
            ui_tip(u, COLS[k].tip);
        }
    }

    float ry0 = y + 24, avail = h - 24;
    s->rows = avail >= NROW ? (int)(avail / NROW) : 1;
    int maxtop = (int)s->n_notes - s->rows;
    if (s->top > maxtop) s->top = maxtop;
    if (s->top < 0) s->top = 0;
    s->r_list = (lib_rect){ x, ry0, w, avail };
    ui_font b = ui_body(u), m = ui_f(T_MONO, 12);
    if (!s->n_notes) {
        const char *msg = s->filter != FL_ALL ? "No note here matches the filter"
                        : s->view == LV_SEARCH ? "Nothing found"
                        : s->view == LV_TAPE ? "No notes on this tape" : "No notes here";
        ui_str(u, b, x + 14, ry0 + 14 + 8, msg, UK(u, K_DIM));
        if (s->filter != FL_ALL)
            ui_key(u, x + 14, ry0 + 14 + 16 + 10, 0, 30, "Show all", KEY_PLAIN, 0, LH_FILTER, FL_ALL);
        else if (s->view == LV_TAPE)
            ui_key(u, x + 14, ry0 + 14 + 16 + 10, 0, 30, "Record a side of this tape", KEY_PLAIN, 0, LH_RECORD_HERE, 0);
        return;
    }
    int64_t now_id = app_now_id(a);
    int running = a->has_now && player_state(a->pl) == PL_PLAYING, grp = group(s);
    ui_clip(u, x, ry0, w, avail);
    for (int r = 0; r < s->rows && s->top + r < (int)s->n_notes; r++) {      /* whole rows only: no sliver under them */
        int i = s->top + r;
        const lib_note *n = &s->notes[i];
        float ry = ry0 + (float)r * NROW, cy = ry + NROW / 2 - 0.5f;
        int pk = grp && picked(s, n->id), on = i == s->cur || pk, playing = n->id == now_id && running;
        if (on) ui_row_sel(u, x, ry, w, NROW);
        if (grp && i == s->cur) ui_rect(u, x, ry, 2, NROW, UK(u, K_ACCENT));
        ui_rect(u, x, ry + NROW - 1, w, 1, UK(u, K_ROWLINE));
        uint32_t c1 = on ? in_lit(u) : UK(u, K_DIM), c2 = UK(u, K_TEXT), c3 = on ? UK(u, K_KEYTEXT) : UK(u, K_DIM);
        if (n->meas.at == 0) app_measure(a, n->id);         /* its LUFS and Floor, worked out once */
        char buf[64];
        for (int ci = 0; ci < c.n; ci++) {
            float cx = c.x[ci], cw = c.w[ci];
            switch (kind[ci]) {
            case CK_NUM:
                if (playing) snprintf(buf, sizeof buf, TRI);
                else snprintf(buf, sizeof buf, "%02d", (s->nat ? s->nat[i] : i) + 1);
                ui_str(u, m, cx, cy, buf, c1);
                break;
            case CK_TITLE: {
                /* a proposed title greyed: not the note's own until taken */
                int grey;
                const char *nm = shown_title(s, n, "Untitled", &grey);
                ui_str_fit(u, on ? ui_f(T_SEMI, (float)u->t->base_px) : b, cx, cy, cw, nm, grey ? UK(u, K_PLACEHOLDER) : c2);
                break;
            }
            case CK_WORDS:
                if (n->has_transcript && n->words >= 0) snprintf(buf, sizeof buf, "%lld", (long long)n->words);
                else snprintf(buf, sizeof buf, DASH);
                ui_str_r(u, m, cx + cw, cy, buf, n->has_transcript ? c2 : UK(u, K_DIM));
                break;
            case CK_LUFS: case CK_FLOOR:
                in_db(buf, sizeof buf, !n->meas.at ? -200 : kind[ci] == CK_LUFS ? n->meas.lufs : n->meas.floor_db, 1);
                ui_str_r(u, m, cx + cw, cy, buf, n->meas.at ? c2 : UK(u, K_DIM));
                break;
            case CK_WHERE: {
                const lib_tape *tp = find_tape(s, n->tape_id);
                const char *tn = tp ? tp->name : "";
                if (!strncmp(tn, "Tape ", 5)) snprintf(buf, sizeof buf, "T%s" DOT "side %c", tn + 5, n->side);
                else snprintf(buf, sizeof buf, "%s" DOT "side %c", tn, n->side);
                ui_str_fit(u, b, cx, cy, cw, buf, c3);
                break;
            }
            case CK_DATE:
                if (n->recorded_text && n->recorded_text[0]) {
                    ui_str_fit(u, b, cx, cy, cw, n->recorded_text, on ? UK(u, K_KEYTEXT) : UK(u, K_TEXT));
                } else {
                    fmt_date(buf, sizeof buf, n->digitized_at);
                    ui_str_fit(u, b, cx, cy, cw, buf, c3);
                }
                break;
            case CK_WAVE: {
                const float *pk2 = app_peaks(a, n, 0);
                if (pk2) ui_bars(u, cx, cy - 8, fminf(95, cw), 16, pk2, 24, 1, 0, 0, on ? in_lit(u) : UK(u, K_WAVE));
                break;
            }
            case CK_TAGS: {
                const char *tags = s->note_tags[i] && *s->note_tags[i] ? s->note_tags[i] : DASH;
                ui_str_fit(u, b, cx, cy, cw, tags, c3);
                break;
            }
            case CK_TEXT: {
                tr_state ts = tr_note_state(a->tr, n->id, NULL);
                if (ts == TR_RUNNING) ui_str(u, b, cx, cy, "...", UK(u, K_ACCENT));
                else if (ts == TR_QUEUED) ui_str(u, b, cx, cy, "...", UK(u, K_DIM));
                else ui_str(u, b, cx, cy, n->has_transcript ? "yes" : DASH, n->has_transcript ? UK(u, K_GREEN) : UK(u, K_DIM));
                break;
            }
            case CK_TIME:
                fmt_mmss(buf, sizeof buf, note_seconds(n));
                ui_str_r(u, m, cx + cw, cy, buf, c2);
                break;
            default: break;
            }
        }
        hit_band(u, x, ry, w, NROW, ry0, ry0 + avail, LH_ROW, i);
        ui_tip(u, grp ? "Right click: act on the picked notes" ELLIPSIS
                 : proposed(s, n) ? "The title greyed is proposed from its text: P takes it \xC2\xB7 E names it \xC2\xB7 "
                                    "right click for more" ELLIPSIS
                 : UI_CMD " or Shift click to pick several \xC2\xB7 right click: play, rename, move, delete" ELLIPSIS);
    }
    ui_unclip(u);
}

static void draw_text(app *a, libscreen *s, const lib_note *n, float x, float w, float cx, float cy, float cw,
                      float bottom);

/* The Note panel: the chosen note as heard, its waveform against full scale and (Spectrum, Both)
 * its spectrogram with the Hz scale on the right, its text's lines marked over their times, the
 * playhead while it plays, and the time under it. */
#define OV_MIN 120
#define OV_MAX 340
#define OV_HZ 30                        /* the Hz scale right of the spectrogram */
static void draw_overview(app *a, libscreen *s, const lib_note *n, float x, float y, float w, float h)
{
    ui *u = &a->ui;
    const ui_theme *t = u->t;
    char title[420], meta[160], len[16];     /* a title is up to 400 bytes */
    double secs = note_seconds(n);
    snprintf(title, sizeof title, "Note" DOT "%s", shown_title(s, n, "Untitled note", NULL));
    snprintf(len, sizeof len, "%02d:%04.1f", (int)(secs / 60), fmod(secs, 60));
    snprintf(meta, sizeof meta, "%s" DOT "%d kHz" DOT "%s", len, n->sample_rate / 1000, s->ov_cleaned ? "cleaned" : "original");
    static const char *const vm[3] = { "Wave", "Spectrum", "Both" };
    ui_font tf = { (uint8_t)(t->strip_semi ? T_SEMI : T_SANS), 1, t->strip_px, t->strip_ls };
    float sw = ui_seg_w(u, vm, 3, 9), sx = x + w - 6 - sw;
    cut_to(u, tf, title, sx - 10 - (x + 10));      /* a long title stops short of the View switch */
    float top = ui_panel(u, x, y, w, h, title, NULL);
    ui_hit(u, x, y, w, h, LH_LIST, 2);
    /* in the strip: the words after the title, and View WAVE | SPECTRUM | BOTH at the right */
    int vmode = a->set.view_library, spec = vmode != SET_VIEW_WAVE;
    {
        ui_font mf = t->meta_sans ? ui_f(T_SANS, t->meta_px) : ui_f(T_MONO, 11);
        float cy = y + UI_STRIP / 2.0f;
        float mx = x + 10 + ui_str_w(u, tf, title) + 10, vw = ui_str_w(u, ui_f(T_SANS, 11.5f), "View");
        ui_seg(u, sx, cy - 11, sw, 22, vm, 3, vmode, 0, LH_VIEW);
        ui_tip(u, "Wave: the sound \xC2\xB7 Spectrum: its frequencies over time, low at the bottom, loud ones bright "
                  "\xC2\xB7 Both: the sound over its spectrogram");
        float room = sx - 8 - mx;
        if (room > vw + 8 + ui_str_w(u, mf, meta) + 8) {
            ui_str(u, ui_f(T_SANS, 11.5f), sx - 8 - vw, cy + 0.5f, "View", UK(u, K_DIM));
            room -= vw + 8;
        }
        if (room > 24) ui_str_fit(u, mf, mx, cy + 0.5f, room - 8, meta, UK(u, K_DIM));
    }
    float px = x + 10, pw = w - 20 - (spec ? OV_HZ : 0), ly = top + 6, lh = 18;   /* the lines' marks */
    float gy = ly + lh + 2, gh = y + h - 1 - 8 - IN_AX_H - gy;
    if (gh < 30) gh = 30;
    ui_rect(u, px, gy, pw, gh, UK(u, K_ROOT));
    s->r_ov = (lib_rect){ px, gy, pw, gh };
    int ready = s->ov_state == 2 && s->ov && s->ov_id == n->id;
    /* the spectrogram */
    float cover = 0;
    if (spec && ready && a->spec && s->ov_sg.key) {
        ui_clip(u, px, gy, pw, gh);
        cover = sg_draw(a->spec, u, &s->ov_sg, 0, (double)sg_source_len(&s->ov_sg), px, gy, pw, gh);
        ui_unclip(u);
    }
    if (spec) {
        ui_str(u, (ui_font){ T_SEMI, 0, 10.5f, 0.06f }, px + pw + 4, ly + lh / 2, "Hz", UK(u, K_FAINT));
        sg_hz_axis(u, n->sample_rate, px + pw + 4, gy, gh, in_ax(), UK(u, K_FAINT));
    }
    s->ov_cover = spec ? cover : -1;
    int over = spec && cover > 0;
    if (!over) ui_rect_a(u, px, roundf(gy + gh / 2), pw, 1, 0xFFFFFF, 0.06f);
    /* the waveform: alone, or pale over the spectrogram (Both, and Spectrum while it is made) */
    if (ready && (!spec || vmode == SET_VIEW_BOTH || cover < 0.999f)) {
        enum { NB = 1024 };
        static float v[NB], tops[NB], bots[NB];
        static uint32_t cc[NB];
        int nb = (int)pw;
        if (nb > NB) nb = NB;
        if (nb < 1) nb = 1;
        peaks_to(s->ov, OV_COLS, v, nb);
        double pos = app_now_id(a) == n->id ? app_now_pos(a) : -1;
        int played = pos >= 0 && secs > 0 ? (int)(pos / secs * nb) : -1;
        float mid = gy + gh / 2;
        for (int i = 0; i < nb; i++) {
            float hh = (gh - 8) * 0.5f * fminf(1, v[i]);
            if (hh < 0.5f) hh = 0.5f;
            tops[i] = mid - hh;
            bots[i] = mid + hh;
            cc[i] = over ? 0xD9D0FF : i < played ? in_lit(u) : UK(u, K_WAVE);
        }
        ui_columns(u, px, pw / nb, nb, tops, bots, cc, over ? 0.34f : 0.9f);
    } else if (!ready) {
        ui_str_c(u, in_cap(), px + pw / 2, gy + gh / 2, s->ov_state == -1 ? "the sound file cannot be read" : ELLIPSIS,
                 UK(u, K_DIM));
    }
    if (spec && ready && cover < 0.999f) {
        const char *cm = "making the spectrogram" ELLIPSIS;
        float cw = ui_str_w(u, in_cap(), cm) + 12;
        ui_rrect_a(u, px + 6, gy + 6, cw, 18, 2, UK(u, K_PANEL), 0.85f);
        ui_str(u, in_cap(), px + 12, gy + 15, cm, UK(u, K_DIM));
    }
    ui_hit(u, px, gy, pw, gh, LH_SCRUB, 1);         /* as the player bar's: click or drag to move in it */
    ui_tip(u, "Click or drag to move in the note");
    /* the text's lines over their times: every line keeps its mark; where they crowd, the labels
     * thin out (the time goes first, then the number), and the mark's tooltip still has the line */
    size_t ns;
    const lib_segment *segs = n->id == s->detail_id ? shown_segs(s, &ns) : NULL;
    if (!segs) ns = 0;
    ui_font mf = ui_f(T_MONO, 11);
    float last = -1e9f;
    for (size_t k = 0; k < ns && secs > 0; k++) {
        float mx = px + pw * (float)fmin(1, (double)segs[k].t0_ms / 1000.0 / secs);
        if (mx > px + pw - 2) mx = px + pw - 2;
        ui_rect_a(u, mx, gy, 1, gh, in_cyan(u), 0.35f);
        char t[32], ts[16];
        fmt_mmss(ts, sizeof ts, (double)segs[k].t0_ms / 1000.0);
        snprintf(t, sizeof t, "%u" DOT "%s", (unsigned)(k + 1), ts);
        float tw = ui_str_w(u, mf, t) + 10;
        /* room up to the next line's mark (or the end) */
        float room = px + pw - mx;
        if (k + 1 < ns) room = fminf(room, px + pw * (float)((double)segs[k + 1].t0_ms / 1000.0 / secs) - mx - 2);
        if (tw > room) {
            snprintf(t, sizeof t, "%u", (unsigned)(k + 1));
            tw = ui_str_w(u, mf, t) + 10;
        }
        int label = mx >= last + 2 && (tw <= room + 2 || k + 1 == ns);
        if (label) {
            ui_rect(u, mx, ly, tw, lh, UK(u, K_STRIP));
            ui_str(u, mf, mx + 6, ly + lh / 2, t, UK(u, K_TEXT));
            last = mx + tw;
        }
        ui_rect(u, mx, ly + (label ? 0 : 5), 2, label ? lh : lh - 5, in_cyan(u));
        float hx = label ? mx : mx - 2, hw = label ? tw : 6;
        ui_hit(u, hx, ly, hw, lh, LH_LINE, (int)k);
        ui_tip(u, segs[k].text);
    }
    /* the playhead */
    if (app_now_id(a) == n->id && secs > 0) {
        float hx = px + pw * (float)fmin(1, app_now_pos(a) / secs);
        ui_rect(u, hx - 1, gy, 2, gh, UK(u, K_CURSOR));
    }
    /* the time under it */
    ui_font ax = in_ax();
    static const double st[] = { 1, 2, 5, 10, 15, 30, 60, 120, 300, 600, 900, 1800 };
    double step = 1800;
    for (int k = 0; k < 12; k++)
        if (secs / st[k] * 60 <= pw) { step = st[k]; break; }
    for (double t = 0; t <= secs + 0.01; t += step) {
        float tx = px + pw * (float)(t / secs);
        char lb[16];
        fmt_mmss(lb, sizeof lb, t);
        ui_rect(u, floorf(tx), gy + gh, 1, 3, UK(u, K_LEDOFF));
        if (t == 0) ui_str(u, ax, tx, gy + gh + 9, lb, UK(u, K_FAINT));
        else if (t + step > secs + 0.01 && tx + ui_str_w(u, ax, lb) / 2 > px + pw) ui_str_r(u, ax, tx, gy + gh + 9, lb, UK(u, K_FAINT));
        else ui_str_c(u, ax, tx, gy + gh + 9, lb, UK(u, K_FAINT));
    }
}

static void draw_centre(app *a, libscreen *s, float x, float y, float w, float h)
{
    ui *u = &a->ui;
    char strip[300], big[300], meta[300];
    view_names(s, strip, sizeof strip, big, sizeof big);
    meta_line(s, meta, sizeof meta);
    float lanes_h = 2 * LANE_H + 4 + 16 + 10, head_h = UI_STRIP + 1 + 12 + 30 + 10;
    float least_list = UI_STRIP + 1 + 24 + 5 * NROW + 2;
    int room = h - head_h - lanes_h - 8 >= least_list;      /* the lanes only where the notes keep their rows */
    int maps = s->n_tapes && room && (s->view == LV_TAPE || s->map_tape > 0);
    float hh = head_h + (maps ? lanes_h : 0);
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
        const char *dl = "One document";       /* where the name keeps room */
        float dw = ui_key_w(u, dl);
        if (bx - 6 - dw - (x + 14) >= 180) {
            bx -= 6 + dw;
            ui_key(u, bx, cy - 15, dw, 30, dl, KEY_PLAIN, s->exporting, LH_DOC, 0);
            ui_tip(u, "Export the notes here as one document: titles, dates, tags and their text with times, set up "
                      "in its dialog \xC2\xB7 Shift+X");
        }
    }
    ui_font bf = { T_SEMI, 1, 24, 0.02f };
    ui_str_fit(u, bf, x + 14, cy, bx - 16 - (x + 14), big, UK(u, K_TEXT));
    if (maps) draw_lanes(a, s, x + 14, top + 12 + 30 + 10, w - 28);

    /* the chosen note's overview, the notes, and under them the chosen note's text, where there is room */
    float least = least_list, need = UI_STRIP + 1 + 24 + (float)s->n_notes * NROW + 2;
    s->text_centre = s->n_notes && h - hh - 8 >= least + 8 + TEXT_MIN;
    int ov = s->n_notes && h - hh - 8 - (s->text_centre ? 8 + TEXT_MIN : 0) >= least + 8 + OV_MIN;
    /* the head is as tall as its content; the Note, Notes and Text share the rest (Notes never need
     * more than their rows), and the borders between them can be dragged */
    lay_spec col = { LAY_COL, APP_GAP, 4, {
        { .fixed = hh },
        { .weight = 40, .min = OV_MIN, .max = OV_MAX, .hidden = !ov },
        { .weight = 60, .min = least, .max = s->text_centre ? need : 0 },
        { .weight = 45, .min = TEXT_MIN, .hidden = !s->text_centre },
    }, .tabs = 0 };
    lay_rect cr[4];
    lay_resolve(&a->lay, &a->set.layout[LAY_LIBRARY], 1, &col, x, y, w, h, cr);
    if (ov && cr[1].h > 0) draw_overview(a, s, &s->notes[s->cur], cr[1].x, cr[1].y, cr[1].w, cr[1].h);
    cr[1] = cr[2];
    cr[2] = cr[3];
    float ny = cr[1].y, nh = cr[1].h, th = cr[2].h;
    char hint[64] = "";
    if (group(s)) snprintf(hint, sizeof hint, "%u picked", (unsigned)s->n_picks);
    else if (s->n_notes) snprintf(hint, sizeof hint, "%d of %u", s->cur + 1, (unsigned)s->n_notes);
    float ntop = ui_panel(u, x, ny, w, nh, "Notes", hint);
    ui_hit(u, x, ny, w, nh, LH_LIST, 1);
    ui_font mf = ui_f(T_MONO, 11);
    float hx = x + w - 10 - ui_str_w(u, mf, hint) - 12;
    if (hx - x > 300) draw_filters(a, s, hx, ny);
    draw_table(a, s, x + 1, ntop, w - 2, ny + nh - 1 - ntop);
    if (!s->text_centre) return;

    const lib_note *n = &s->notes[s->cur];
    float ty = cr[2].y;
    size_t ns;
    shown_segs(s, &ns);
    char tmeta[512];                        /* a title (up to 400 bytes) and more */
    if (ns) snprintf(tmeta, sizeof tmeta, "%s" DOT "%u line%s" DOT "click a line to hear from there",
                     shown_title(s, n, "Untitled", NULL), (unsigned)ns, ns == 1 ? "" : "s");
    else snprintf(tmeta, sizeof tmeta, "%s", shown_title(s, n, "Untitled", NULL));
    {
        const lib_segment *sg = shown_segs(s, &ns);
        int unsure = 0;
        for (size_t k = 0; k < ns; k++)
            if (sg[k].unsure && *sg[k].unsure) unsure = 1;
        size_t at = strlen(tmeta);
        if (n->transcript_lang[0]) snprintf(tmeta + at, sizeof tmeta - at, DOT "%s", n->transcript_lang);
        at = strlen(tmeta);
        if (unsure) snprintf(tmeta + at, sizeof tmeta - at, DOT "dotted: words whisper was unsure of");
    }
    float ttop = ui_panel(u, x, ty, w, th, "Text", tmeta);
    ui_hit(u, x, ty, w, th, LH_TEXTPANE, 0);
    draw_text(a, s, n, x + 1, w - 2, x + 14, ttop + 10, w - 28, ty + th - 10);
}

/* The search's words in a line of text, lit behind it. */
static void mark_search(app *a, libscreen *s, ui_font f, float x, float cy, const char *t, int len)
{
    if (s->view != LV_SEARCH || !s->search.len) return;
    ui *u = &a->ui;
    const char *q = s->search.s;
    while (*q) {
        while (*q == ' ' || *q == ',' || *q == '.') q++;
        int wl = 0;
        while (q[wl] && q[wl] != ' ' && q[wl] != ',' && q[wl] != '.') wl++;
        if (wl < 2) {
            q += wl;
            continue;
        }
        char word[128];
        snprintf(word, sizeof word, "%.*s", wl < 127 ? wl : 127, q);
        q += wl;
        for (int at = 0, ml = 0; (at = utf8_find_ci(t, len, at, word, &ml)) >= 0; at += ml) {
            float x0 = ui_strn_w(u, f, t, at), x1 = ui_strn_w(u, f, t, at + ml);
            ui_rrect_a(u, x + x0 - 1, cy - 8, x1 - x0 + 2, 16, 3, UK(u, K_ACCENT), 0.28f);
        }
    }
}

/* The note's text, line by line with its time on the note, from cy down to
 * bottom; x, w: the panel, cx, cw: inside it. */
/* Dotted under the words whisper was unsure of (seg->unsure: "start:len,..."), on the wrapped line
 * [start, start + len) of its text drawn from x. */
static void underline_unsure(ui *u, ui_font f, float x, float y, const lib_segment *seg, int start, int len)
{
    if (!seg->unsure || !*seg->unsure) return;
    int tl = (int)strlen(seg->text);
    for (const char *p = seg->unsure; *p;) {
        char *e;
        long a0 = strtol(p, &e, 10);
        if (e == p || *e != ':') break;
        long n = strtol(e + 1, &e, 10);
        int w0 = (int)(a0 > start ? a0 : start), w1 = (int)(a0 + n < start + len ? a0 + n : start + len);
        if (a0 >= 0 && a0 + n <= tl && w1 > w0) {
            float x0 = x + ui_strn_w(u, f, seg->text + start, w0 - start), x1 = x + ui_strn_w(u, f, seg->text + start, w1 - start);
            ui_dashed(u, x0, y, x1, y, 1, 1.5f, 1.5f, ui_mix(UK(u, K_TEXT), UK(u, K_ORANGE), 0.5f), 0.8f);
        }
        p = *e == ',' ? e + 1 : e;
        if (!*e) break;
    }
}

static void draw_text(app *a, libscreen *s, const lib_note *n, float x, float w, float cx, float cy, float cw,
                      float bottom)
{
    ui *u = &a->ui;
    const ui_theme *t = u->t;
    ui_font b = ui_body(u);
    char b2[32];
    tr_state ts = tr_note_state(a->tr, n->id, NULL);
    float vh = bottom - cy;
    s->r_text = (lib_rect){ cx, cy, cw, vh };
    s->tr_view_h = vh;
    size_t ns;
    const lib_segment *segs = shown_segs(s, &ns);
    if (!ns && ts == TR_NONE && !n->transcript_at && speech_cannot()) {
        const char *why = speech_cannot();
        ui_span sp[3];
        int nl = ui_wrap(u, b, why, cw, sp, 3);
        if (nl > 3) nl = 3;
        for (int k = 0; k < nl && cy + 8 + k * 16 <= bottom; k++)
            ui_strn(u, b, cx, cy + 8 + k * 16, why + sp[k].start, sp[k].len, UK(u, K_DIM));
        return;
    }
    if (!ns) {
        /* a model's first run on the graphics card builds its shaders first: up to a minute without progress */
        int prep = ts == TR_RUNNING && app_tr_preparing(a, n->id);
        const char *msg = prep ? APP_GPU_PREPARING ELLIPSIS
                        : ts != TR_NONE ? "Speech to text is working" ELLIPSIS
                        : !app_has_model(a) ? "No speech model installed: choose Quality"
                        : n->transcript_at ? "No speech found" : "No text";
        ui_str_fit(u, b, cx, cy + 8, cw, msg, prep ? UK(u, K_ACCENT) : UK(u, K_DIM));
        if (prep && bottom - cy >= 40)
            ui_str_fit(u, ui_f(T_SANS, 11), cx, cy + 26, cw, "Its first run there builds what it needs; the next ones "
                       "start at once", UK(u, K_DIM));
        if (ts == TR_NONE && !app_has_model(a) && bottom - cy >= 56) {
            /* the way to the model list (Preferences, Speech to text) */
            ui_key(u, cx, cy + 22, 0, 26, "Get a model" ELLIPSIS, KEY_PLAIN, 0, LH_GET_MODEL, 0);
            ui_tip(u, "Preferences, Speech to text: download one, or add a file you have");
        }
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
    const int *rows = seg_rows(a, s, segs, ns);
    for (size_t k = 0; k < ns; k++) {
        ui_span lines[64];
        int editing = s->edit == LE_LINE && (int)k == s->tr_cur;
        int nl = seg_nrows(a, s, rows, segs, k);
        if (nl > 64) nl = 64;
        float sh = (float)nl * LINE_H;
        if (sy >= bottom) break;                /* the rest are under the panel */
        if (sy + sh >= cy) {
            /* only the lines in view are wrapped here (to the same rows as seg_rows) */
            if (!editing) {
                int got = ui_wrap(u, b, segs[k].text, tw, lines, 64);
                if (got < 1) lines[0] = (ui_span){ 0, 0 };      /* an emptied line: no rows, one drawn empty */
                if (got < nl) nl = got < 1 ? 1 : got;
            }
            int lit = (int)k == playing_seg;
            if (s->focus == LF_RIGHT && s->text_keys && (int)k == s->tr_cur && s->edit == LE_NONE)
                ui_rect(u, x + 1, sy - 3, w - 2, sh + 6, UK(u, K_KEY));
            fmt_mmss(b2, sizeof b2, (double)segs[k].t0_ms / 1000.0);
            ui_str(u, m, cx, sy + LINE_H / 2, b2, lit ? UK(u, K_ACCENT) : UK(u, K_DIM));
            if (editing) {
                ui_rrect(u, cx + 44, sy - 3, cw - 44, LINE_H + 6, t->r_field, UK(u, K_WELL));
                tf_draw(u, &s->line, b, cx + 46, sy + LINE_H / 2, cw - 48, UK(u, K_TEXT), 1);
            } else {
                for (int l = 0; l < nl; l++) {
                    float ly = sy + LINE_H / 2 + (float)l * LINE_H;
                    mark_search(a, s, b, cx + 46, ly, segs[k].text + lines[l].start, lines[l].len);
                    ui_strn(u, b, cx + 46, ly, segs[k].text + lines[l].start, lines[l].len,
                            lit ? UK(u, K_ACCENT) : UK(u, K_TEXT));
                    underline_unsure(u, b, cx + 46, ly + 7, &segs[k], lines[l].start, lines[l].len);
                }
                if (words_col(s)) {
                    int64_t nw = lib_count_words(segs[k].text);
                    snprintf(b2, sizeof b2, "%lld word%s", (long long)nw, nw == 1 ? "" : "s");
                    ui_str_r(u, ui_f(T_MONO, 11), cx + cw, sy + LINE_H / 2, b2, UK(u, K_FAINT));
                }
            }
            hit_band(u, x + 1, sy - 3, w - 2, sh + 6, cy, bottom, LH_LINE, (int)k);
            ui_tip(u, "Click to hear from here, double click to correct");
        }
        sy += sh + 6;
    }
    ui_unclip(u);
}


/* In the inspector while the text is under the notes: what the text is. */
static float draw_text_about(app *a, libscreen *s, const lib_note *n, float cx, float cy, float cw, float bottom)
{
    ui *u = &a->ui;
    ui_font b = ui_body(u);
    size_t ns;
    const lib_segment *segs = shown_segs(s, &ns);
    char buf[160], d[32];
    if (bottom - cy < 40 || !ns) return cy;         /* the panel under the notes says why */
    int words = 0;
    for (size_t k = 0; k < ns; k++) words += (int)lib_count_words(segs[k].text);
    /* two columns: the text (length, made) and the speech (pace, its share of the note) */
    float half = cw * 0.6f, vx = cx + 62, vw = half - 66, rx = cx + half + 6, rw = cw - half - 6;
    snprintf(buf, sizeof buf, "%u line%s" DOT "%d word%s", (unsigned)ns, ns == 1 ? "" : "s", words,
             words == 1 ? "" : "s");
    ui_str(u, b, cx, cy + 8, "Length", UK(u, K_DIM));
    ui_str_fit(u, b, vx, cy + 8, vw, buf, UK(u, K_TEXT));
    double mins = note_seconds(n) / 60;
    if (mins > 0) snprintf(buf, sizeof buf, "%.0f words/min", words / mins);
    else snprintf(buf, sizeof buf, DASH);
    in_row(u, rx, cy + 8, rw, "Pace", buf, 0);
    cy += 22;
    if (n->transcript_at) {
        fmt_date(d, sizeof d, n->transcript_at);
        snprintf(buf, sizeof buf, "%s%s%s", d, n->transcript_lang[0] ? DOT : "", n->transcript_lang);
        ui_str(u, b, cx, cy + 8, "Made", UK(u, K_DIM));
        ui_str_fit(u, b, vx, cy + 8, vw, buf, UK(u, K_TEXT));
    }
    if (n->meas.at && n->meas.speech_pct >= 0) snprintf(buf, sizeof buf, "%.0f %%", n->meas.speech_pct);
    else snprintf(buf, sizeof buf, DASH);
    in_row(u, rx, cy + 8, rw, "Speech", buf, 0);
    ui_hit(u, rx, cy, rw, 16, LH_INSPECT, 0);
    ui_tip(u, "The share of the note that is speech: its 20 ms frames 10 dB or more over the hiss");
    cy += 22;
    ui_str_fit(u, b, cx, cy + 14, cw, "The text is under the notes" DOT "C copies it", UK(u, K_DIM));
    return cy + 28;
}

/* The cassette wound to where the note is on its side: at its start, or where the player is while it
 * plays, the reels turning with it; beside it where the note starts and ends, the side, how much of
 * it is used and the metres of tape; a bar of the side with the note on it. */
static void draw_on_tape(app *a, libscreen *s, const lib_note *n, float cx, float cy, float cw, float bottom)
{
    ui *u = &a->ui;
    const lib_tape *t = find_tape(s, n->tape_id);
    float dw = fminf(cw * 0.42f, 170), dh = dw * 362 / 516;
    if (dw < 100 || bottom - cy < 12 + 30 + dh + 16 + 8 + 5 + 20) return;
    cy += 12;
    ui_rect(u, cx, cy, cw, 1, UK(u, K_ROWLINE));
    cy += 1;
    int mins = t ? lib_cassette_minutes(t->cassette) : 0;
    double speed = n->speed_cms > 0 ? n->speed_cms : 2.4, full = cass_side_seconds(mins, speed);
    double st = note_place_s(s->every, s->n_every, n), len = note_seconds(n), at = st;
    if (app_now_id(a) == n->id) at += app_now_pos(a);
    if (at > full) at = full;
    /* how far the side is used: up to the end of its last note */
    double used = 0, base = 0;
    int64_t side_id = -1;
    for (size_t i = 0; i < s->n_every; i++) {           /* as note_place_s places them */
        const lib_note *o = &s->every[i];
        if (o->tape_id != n->tape_id || o->side != n->side) continue;
        if (o->side_id != side_id) {
            side_id = o->side_id;
            base = used;
        }
        used = fmax(used, base + note_start_s(o) + note_seconds(o));
    }
    char meta[64];
    snprintf(meta, sizeof meta, "Side %c" DOT "%d %% in", n->side, full > 0 ? (int)floor(at / full * 100 + 0.5) : 0);
    ui_label(u, cx, cy + 15, "On the tape", UK(u, K_DIM));
    ui_str_r(u, ui_f(T_MONO, 11), cx + cw, cy + 15, meta, UK(u, K_DIM));
    cy += 30;
    cass_pose p;
    cass_pose_at(at, full, speed, mins, &p);
    ui_box(u, cx, cy, dw + 16, dh + 16, u->t->r_lane, UK(u, K_APP), UK(u, K_EDGE));
    ui_cassette(u, cx + 8, cy + 8, dw, dh, &p, 0);
    char name[220];
    snprintf(name, sizeof name, "%s" DOT "%c", t ? t->name : "", n->side);
    ui_cassette_label(u, cx + 8, cy + 8, dw, dh, name);
    ui_hit(u, cx, cy, dw + 16, dh + 16, LH_INSPECT, 0);
    ui_tip(u, "Where this note is on its side \xC2\xB7 the reels turn as it plays");
    /* beside it */
    float rx = cx + dw + 16 + 14, rw = cx + cw - rx, ry = cy + 9;
    char v[64], t1[16], t2[16];
    fmt_mmss(v, sizeof v, st);
    in_row(u, rx, ry, rw, "Starts at", v, 0);
    ry += 18;
    fmt_mmss(v, sizeof v, st + len);
    in_row(u, rx, ry, rw, "Ends at", v, 0);
    ry += 18;
    fmt_mmss(v, sizeof v, full);
    in_row(u, rx, ry, rw, "Side", v, 0);
    ry += 18;
    fmt_mmss(t1, sizeof t1, used);
    snprintf(v, sizeof v, "%s" DOT "%.0f %%", t1, full > 0 ? fmin(100, used / full * 100) : 0);
    in_row(u, rx, ry, rw, "Used", v, 0);
    ry += 18;
    snprintf(v, sizeof v, "%.1f m of %.1f m", (st + len) * speed / 100, full * speed / 100);
    in_row(u, rx, ry, rw, "Tape", v, 0);
    ui_hit(u, rx, ry - 8, rw, 16, LH_INSPECT, 0);
    ui_tip(u, "Where the note ends, in metres of tape from the side's start, at this speed");
    cy += dh + 16 + 8;
    /* the side as a bar, the note on it */
    ui_rect(u, cx, cy, cw, 5, UK(u, K_WELL));
    if (full > 0) {
        float x0 = cx + cw * (float)fmin(1, st / full), x1 = cx + cw * (float)fmin(1, (st + len) / full);
        ui_rect(u, x0, cy, fmaxf(1.5f, x1 - x0), 5, UK(u, K_ACCENT));
        ui_rect(u, cx + cw * (float)fmin(1, at / full) - 0.5f, cy - 2, 1.5f, 9, UK(u, K_CURSOR));
    }
    cy += 5;
    char buf[200];
    fmt_mmss(t1, sizeof t1, st);
    fmt_mmss(t2, sizeof t2, st + len);
    fmt_mmss(v, sizeof v, full);
    snprintf(buf, sizeof buf, "%s \xE2\x86\x92 %s of %s" DOT "%s", t1, t2, v, t ? cass_label(t) : "");
    ui_str_fit(u, ui_f(T_MONO, 11), cx, cy + 14, cw, buf, UK(u, K_DIM));
}

/* A tag as a chip, its middle at cy, at most maxw wide; out: the + of a
 * suggestion, x: a cross to take it off. Returns its width. */
static float chip(ui *u, float x, float cy, const char *name, float maxw, int kind)
{
    ui_font f = ui_f(T_SANS, 12);
    float extra = kind ? 12 : 0, w = ceilf(ui_str_w(u, f, name)) + 18 + extra;
    if (w > maxw) w = maxw;
    int hov = ui_hover(u, x, cy - 9, w, 18);
    if (kind == '+') ui_frame(u, x, cy - 9, w, 18, 9, hov ? UK(u, K_ACCENT) : UK(u, K_EDGE));
    else ui_rrect(u, x, cy - 9, w, 18, 9, hov ? UK(u, K_WELLHOVER) : UK(u, K_KEY));
    float tx = x + 8;
    if (kind == '+') {
        ui_str(u, f, tx, cy, "+", UK(u, K_ACCENT));
        tx += 12;
    }
    ui_str_fit(u, f, tx, cy, w - 14 - extra, name, kind == '+' ? UK(u, K_DIM) : UK(u, K_TEXT));
    if (kind == 'x') ui_str(u, f, x + w - 8 - 7, cy, "\xC3\x97", hov ? UK(u, K_ORANGE) : UK(u, K_DIM));
    return w;
}

/* The tags offered while typing tags, in rows from (x, y) w wide; returns the
 * height they took. */
static float draw_suggestions(app *a, libscreen *s, const char *field, float x, float y, float w)
{
    ui *u = &a->ui;
    suggest(s, field);
    if (!s->n_sugg) return 0;
    float cx = x;
    for (int i = 0; i < s->n_sugg; i++) {
        float cw = ui_str_w(u, ui_f(T_SANS, 12), s->sugg[i]) + 28;
        if (cx > x && cx + cw > x + w) break;               /* one row */
        cw = chip(u, cx, y + 9, s->sugg[i], x + w - cx, '+');
        ui_hit(u, cx, y, cw, 18, LH_SUGGEST, i);
        ui_tip(u, i == 0 ? "Add this tag \xC2\xB7 Tab" : "Add this tag");
        cx += cw + 6;
    }
    return 18 + 8;
}

/* The inspector for two or more picked notes: what they are and what can be
 * done to all of them. */
static void draw_group(app *a, libscreen *s, float x, float y, float w, float h)
{
    ui *u = &a->ui;
    ui_font b = ui_body(u);
    double secs = 0;
    int tapes = 0;
    int64_t seen[64];
    for (size_t i = 0; i < s->n_notes; i++) {
        if (!picked(s, s->notes[i].id)) continue;
        secs += note_seconds(&s->notes[i]);
        int known = 0;
        for (int t = 0; t < tapes && t < 64; t++) known |= seen[t] == s->notes[i].tape_id;
        if (!known && tapes < 64) seen[tapes++] = s->notes[i].tape_id;
    }
    char meta[64], buf[160], d[32];
    fmt_mmss(d, sizeof d, secs);
    snprintf(meta, sizeof meta, "%u notes" DOT "%s", (unsigned)s->n_picks, d);
    float top = ui_panel(u, x, y, w, h, "Inspector", meta);
    ui_hit(u, x, y, w, h, LH_INSPECT, 0);
    float cx = x + 12, cw = w - 24, cy = top + 12;
    /* too tall for the panel (a short window): the content scrolls under the title strip, as the
     * one note's does */
    s->r_insp = (lib_rect){ x, y, w, h };
    int first_hit = u->n_hits;
    ui_clip(u, x + 1, top, w - 2, y + h - 1 - top);
    if (s->insp_scroll > s->insp_max) s->insp_scroll = s->insp_max;
    if (s->insp_scroll < 0) s->insp_scroll = 0;
    cy -= s->insp_scroll;
    snprintf(buf, sizeof buf, "%u notes picked", (unsigned)s->n_picks);
    ui_str_fit(u, ui_f(T_SEMI, 16), cx, cy + 11, cw, buf, UK(u, K_ACCENT));
    cy += 22 + 4;
    snprintf(buf, sizeof buf, "%s in all" DOT "on %d tape%s", d, tapes, tapes == 1 ? "" : "s");
    ui_str_fit(u, b, cx, cy + 8, cw, buf, UK(u, K_DIM));
    cy += 16 + 10 + 4;

    /* tags: those on any of them, a click takes one off all; a field adds one */
    ui_label(u, cx, cy + 7, "Tags", UK(u, K_DIM));
    cy += 14 + 10;
    char t[128];
    float tx = cx;
    int rows = 0, k = 0;
    for (; group_tag_at(s, k, t, sizeof t); k++) {
        float tw = ui_str_w(u, ui_f(T_SANS, 12), t) + 28;
        if (tx > cx && tx + tw > cx + cw) {
            if (++rows == 3) break;
            tx = cx;
            cy += 24;
        }
        float used = chip(u, tx, cy + 9, t, cx + cw - tx, 'x');
        ui_hit(u, tx, cy, used, 18, LH_UNTAG, k);
        ui_tip(u, "Take this tag off the picked notes");
        tx += used + 6;
    }
    if (k) cy += 18 + 10;
    int editing = s->edit == LE_GROUPTAG;
    ui_well(u, cx, cy, cw, 24, u->t->r_field, ui_hover(u, cx, cy, cw, 24));
    if (editing) {
        ui_frame(u, cx, cy, cw, 24, u->t->r_field, UK(u, K_ACCENT));
        tf_draw(u, &s->grouptag, b, cx + 8, cy + 12, cw - 16, UK(u, K_TEXT), 1);
    } else {
        ui_str_fit(u, b, cx + 8, cy + 12, cw - 16, "Add a tag to all of them", UK(u, K_PLACEHOLDER));
    }
    ui_hit(u, cx, cy, cw, 24, LH_FIELD, FD_COUNT);
    cy += 24 + 8;
    if (editing) cy += draw_suggestions(a, s, s->grouptag.s, cx, cy, cw);
    cy += 6;

    /* together */
    ui_label(u, cx, cy + 7, "Together", UK(u, K_DIM));
    cy += 14 + 10;
    int need = group_need(a, s);
    snprintf(buf, sizeof buf, "Speech to text" DOT "%d note%s", need, need == 1 ? "" : "s");
    ui_key(u, cx, cy, cw, 30, buf, KEY_PLAIN, !need, LH_GROUP, GA_TEXT);
    ui_tip(u, "Turn the speech of the picked notes without text into text \xC2\xB7 T");
    cy += 30 + 8;
    snprintf(buf, sizeof buf, s->exporting ? "Exporting" ELLIPSIS : "Export %u notes", (unsigned)s->n_picks);
    ui_key(u, cx, cy, cw, 30, buf, KEY_PLAIN, s->exporting, LH_GROUP, GA_EXPORT);
    ui_tip(u, "Their sound files with their text into a folder \xC2\xB7 X");
    cy += 30 + 8;
    ui_key(u, cx, cy, cw, 30, "Export as one document" ELLIPSIS, KEY_PLAIN, s->exporting, LH_GROUP, GA_DOC);
    ui_tip(u, "Their titles, dates, tags and text with times in one document, set up in its dialog \xC2\xB7 Shift+X");
    cy += 30 + 8;
    {
        size_t np = picked_proposed(s);
        snprintf(buf, sizeof buf, "Use proposed titles" DOT "%u", (unsigned)np);
        ui_key(u, cx, cy, cw, 30, buf, KEY_PLAIN, !np, LH_GROUP, GA_PROPOSED);
        ui_tip(u, "The untitled ones take the titles their texts propose (greyed in the list) \xC2\xB7 P");
        cy += 30 + 8;
    }
    s->r_move = (lib_rect){ cx, cy, cw, 30 };
    ui_key(u, cx, cy, cw, 30, "Move to tape" ELLIPSIS, KEY_PLAIN, s->n_tapes < 2, LH_GROUP, GA_MOVE);
    cy += 30 + 8;
    int asking = s->del_kind == DEL_GROUP && SDL_GetTicks() < s->del_until;
    if (asking) snprintf(buf, sizeof buf, "Click again to delete %u notes", (unsigned)s->n_picks);
    else snprintf(buf, sizeof buf, "Delete %u notes", (unsigned)s->n_picks);
    ui_key(u, cx, cy, cw, 30, buf, asking ? KEY_REC : KEY_PLAIN, 0, LH_GROUP, GA_DELETE);
    ui_tip(u, "Asks once \xC2\xB7 Delete");
    cy += 30 + 8;
    ui_key(u, cx, cy, cw, 30, "Unpick", KEY_PLAIN, 0, LH_GROUP, GA_CLEAR);
    ui_tip(u, "Back to one note \xC2\xB7 Esc");
    cy += 30;
    ui_unclip(u);
    ui_hits_clip(u, first_hit, x, top, w, y + h - top);
    s->insp_max = fmaxf(0, cy + 12 + s->insp_scroll - (y + h - 1));
    if (s->insp_max > 0) {              /* a thin bar at the edge: there is more below */
        float vh = y + h - 6 - top, th = vh * vh / (vh + s->insp_max);
        if (s->insp_scroll > s->insp_max) s->insp_scroll = s->insp_max;
        ui_rrect_a(u, x + w - 6, top + 2 + (vh - th) * s->insp_scroll / s->insp_max, 3, th, 1.5f, UK(u, K_DIM), 0.6f);
    }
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

/* The Clean the side was saved with: its preset (or Custom) and how many of the 8 tools are on. */
static void clean_name(const clean_settings *c, char *out, size_t cap)
{
    int on = c->hiss_on + c->hum_on + c->click_on + c->gate_on + c->lowcut_on + c->highcut_on + c->clarity_on + c->level_on;
    const char *name = "Custom";
    if (!on) name = "Off";
    for (int p = CLEAN_PRESET_LIGHT; p <= CLEAN_PRESET_STRONG && on; p++) {
        clean_settings t = *c;
        clean_preset(&t, p, c->hum_on ? c->hum_f0 : 0);
        if (t.hiss_on == c->hiss_on && t.hiss_strength == c->hiss_strength && t.hum_on == c->hum_on &&
            t.click_on == c->click_on && t.gate_on == c->gate_on && t.lowcut_on == c->lowcut_on &&
            t.highcut_on == c->highcut_on && t.clarity_on == c->clarity_on && t.level_on == c->level_on &&
            (!t.click_on || t.click_strength == c->click_strength) && (!t.lowcut_on || t.lowcut_hz == c->lowcut_hz) &&
            (!t.highcut_on || t.highcut_hz == c->highcut_hz))
            name = p == CLEAN_PRESET_LIGHT ? "Light" : "Strong";
    }
    snprintf(out, cap, "%s" DOT "%d of 8", name, on);
}

/* The Inspector's Measured grid: the note as heard (measured once, in the background; a dash until
 * then), its files, its Clean. Returns the y under it. */
static float draw_measured(app *a, libscreen *s, const lib_note *n, float cx, float cy, float cw)
{
    ui *u = &a->ui;
    const lib_meas *m = &n->meas;
    int have = m->at != 0;
    ui_label(u, cx, cy + 7, "Measured", UK(u, K_DIM));
    if (!have) ui_str_r(u, in_cap(), cx + cw, cy + 7, a->meas_run == n->id ? "measuring" ELLIPSIS : DASH, UK(u, K_DIM));
    else ui_str_r(u, in_cap(), cx + cw, cy + 7, m->cleaned ? "the cleaned copy" : "the original", UK(u, K_DIM));
    cy += 14 + 8 + 8;
    char v[12][64];
    const char *lb[12] = { "Length", "Rate", "Original", "Cleaned", "Peak", "RMS", "Loudness", "Floor", "SNR", "Hum",
                           "Clicks", "Clean" };
    uint32_t col[12] = { 0 };
    double secs = note_seconds(n);
    snprintf(v[0], sizeof v[0], "%02d:%04.1f", (int)(secs / 60), fmod(secs, 60));
    snprintf(v[1], sizeof v[1], "%d kHz" DOT "mono", n->sample_rate / 1000);
    if (s->det_orig_bytes > 0) fmt_size(v[2], sizeof v[2], s->det_orig_bytes);
    else snprintf(v[2], sizeof v[2], DASH);
    if (s->det_clean_bytes > 0) fmt_size(v[3], sizeof v[3], s->det_clean_bytes);
    else snprintf(v[3], sizeof v[3], DASH);
    char t[24];
    in_db(t, sizeof t, have ? m->peak_db : -200, 1);
    snprintf(v[4], sizeof v[4], "%s%s", t, have && m->peak_db > -199 ? " dBFS" : "");
    in_db(t, sizeof t, have ? m->rms_db : -200, 1);
    snprintf(v[5], sizeof v[5], "%s%s", t, have && m->rms_db > -199 ? " dBFS" : "");
    in_db(t, sizeof t, have ? m->lufs : -200, 1);
    snprintf(v[6], sizeof v[6], "%s%s", t, have && m->lufs > -199 ? " LUFS" : "");
    in_db(t, sizeof t, have ? m->floor_db : -200, 1);
    snprintf(v[7], sizeof v[7], "%s%s", t, have && m->floor_db > -199 ? " dB" : "");
    if (have && m->snr_db > -199) snprintf(v[8], sizeof v[8], "%.0f dB", m->snr_db);
    else snprintf(v[8], sizeof v[8], DASH);
    if (!have) snprintf(v[9], sizeof v[9], DASH);
    else if (m->hum) {
        snprintf(v[9], sizeof v[9], "%d Hz" DOT "left", m->hum);
        col[9] = UK(u, K_YELLOW);
    } else if (m->hum_orig && m->cleaned) snprintf(v[9], sizeof v[9], "%d Hz" DOT "removed", m->hum_orig);
    else snprintf(v[9], sizeof v[9], "none");
    if (!have || m->clicks < 0) snprintf(v[10], sizeof v[10], DASH);
    else if (m->cleaned && m->clicks_orig > m->clicks)
        snprintf(v[10], sizeof v[10], "%lld" DOT "%lld mended", (long long)m->clicks, (long long)(m->clicks_orig - m->clicks));
    else snprintf(v[10], sizeof v[10], "%lld", (long long)m->clicks);
    if (s->det_clean_ok && n->cleaned_path) clean_name(&s->det_clean, v[11], sizeof v[11]);
    else snprintf(v[11], sizeof v[11], n->cleaned_path ? DASH : "not cleaned");
    /* two columns: label and value */
    float colw = (cw - 12) / 2, lw = 56;
    ui_font lf = ui_f(T_SANS, 11.5f), vf = ui_f(T_MONO, 11.5f);
    {   /* "Custom · 2 of 8" in a narrow column: "Custom · 2/8" */
        char *of = strstr(v[11], " of 8");
        if (of && ui_str_w(u, vf, v[11]) > colw - lw) memmove(of, "/8", 3);
    }
    for (int i = 0; i < 12; i++) {
        float x0 = cx + (i % 2) * (colw + 12), y0 = cy + (float)(i / 2) * 18;
        ui_str(u, lf, x0, y0, lb[i], UK(u, K_DIM));
        ui_str_fit(u, vf, x0 + lw, y0, colw - lw, v[i], col[i] ? col[i] : have || i < 4 || i == 11 ? UK(u, K_TEXT) : UK(u, K_DIM));
    }
    ui_hit(u, cx, cy - 9, cw, 6 * 18, LH_INSPECT, 0);
    ui_tip(u, "Measured from the note as it plays (the cleaned copy when there is one), once, and kept with the note. "
              "Original is the side's file");
    return cy + 6 * 18 + 8;
}

static void draw_inspector(app *a, libscreen *s, float x, float y, float w, float h)
{
    ui *u = &a->ui;
    const ui_theme *t = u->t;
    if (group(s)) {
        s->r_text = s->text_centre ? s->r_text : (lib_rect){ 0, 0, 0, 0 };
        draw_group(a, s, x, y, w, h);
        return;
    }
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
        s->insp_max = 0;
        return;
    }
    const lib_tape *tp = find_tape(s, n->tape_id);
    /* too tall for the panel (a short window): the content scrolls under the title strip */
    s->r_insp = (lib_rect){ x, y, w, h };
    int first_hit = u->n_hits;
    ui_clip(u, x + 1, top, w - 2, y + h - 1 - top);
    if (s->insp_scroll > s->insp_max) s->insp_scroll = s->insp_max;
    if (s->insp_scroll < 0) s->insp_scroll = 0;
    cy -= s->insp_scroll;

    /* title, editable in place; an untitled note's proposed one greyed, with Use beside it */
    ui_font tf = ui_f(T_SEMI, 16);
    const char *pr = s->edit != LE_DETAILS ? proposed(s, n) : NULL;
    float uw = pr ? ui_key_w(u, "Use") : 0;
    if (s->edit == LE_DETAILS && s->field == FD_TITLE) {
        ui_rrect(u, cx - 4, cy, cw + 8, 22, t->r_field, UK(u, K_WELL));
        tf_draw(u, &s->fields[FD_TITLE], tf, cx, cy + 11, cw, UK(u, K_ACCENT), 1);
    } else if (pr) {
        ui_str_fit(u, tf, cx, cy + 11, cw - uw - 8, pr, UK(u, K_PLACEHOLDER));
    } else {
        const char *title = s->edit == LE_DETAILS ? s->fields[FD_TITLE].s : n->title;
        ui_str_fit(u, tf, cx, cy + 11, cw, *title ? title : "Untitled note", *title ? UK(u, K_ACCENT) : UK(u, K_PLACEHOLDER));
    }
    ui_hit(u, cx - 4, cy, cw + 8, 22, LH_FIELD, FD_TITLE);
    ui_tip(u, pr ? "Proposed from its text, not its title yet: Use takes it \xC2\xB7 P; click to name it yourself \xC2\xB7 E"
                 : "Click to rename \xC2\xB7 E");
    if (pr) {
        ui_key(u, cx + cw - uw, cy, uw, 22, "Use", KEY_PLAIN, 0, LH_PROPOSE, 0);
        ui_tip(u, "The proposed title becomes the note's title \xC2\xB7 P");
        ui_str_fit(u, ui_f(T_SANS, 11), cx, cy + 22 + 8, cw, "proposed from its text" DOT "greyed until taken", UK(u, K_DIM));
        cy += 16;
    }
    cy += 22 + 4;
    snprintf(buf, sizeof buf, "%s" DOT "side %c" DOT "note %d of %d", tp ? tp->name : "", n->side, s->side_k, s->side_n);
    ui_str_fit(u, b, cx, cy + 8, cw, buf, UK(u, K_DIM));
    cy += 16 + 10 + 4;

    /* details */
    ui_label(u, cx, cy + 7, "Details", UK(u, K_DIM));
    cy += 14 + 10;
    float vx = cx + 76, vw = cw - 76;
    ui_str(u, b, cx, cy + 12, "Tags", UK(u, K_DIM));
    const char *tags = s->note_tags[s->cur] ? s->note_tags[s->cur] : "";
    if (s->edit == LE_DETAILS || !*tags) {
        detail_field(a, s, FD_TAGS, vx, cy, vw, tags, "Add tags, with commas");
        cy += 24 + 6;
        if (s->edit == LE_DETAILS && s->field == FD_TAGS)
            cy += draw_suggestions(a, s, s->fields[FD_TAGS].s, vx, cy, vw);
    } else {
        /* the tags as chips: one shows its notes, beside them edits */
        detail_field(a, s, FD_TAGS, vx, cy, vw, " ", "");
        ui_tip(u, "Click to edit the tags");
        char t[128];
        float tx = vx + 4;
        for (int k = 0; tag_at(tags, k, t, sizeof t); k++) {
            float tw = ceilf(ui_str_w(u, ui_f(T_SANS, 12), t)) + 18;     /* as chip() makes it */
            int more = tag_at(tags, k + 1, buf, sizeof buf);
            if (tx > vx + 4 && tx + tw > vx + vw - 4 - (more ? 30 : 0)) {
                int left = 0;
                while (tag_at(tags, k + left, buf, sizeof buf)) left++;
                snprintf(buf, sizeof buf, "+%d", left);
                ui_str(u, ui_f(T_SANS, 12), tx + 2, cy + 12, buf, UK(u, K_DIM));
                break;
            }
            /* a first chip too long for the field is cut, leaving the room for the "+N" after it */
            float used = chip(u, tx, cy + 12, t, vx + vw - 4 - tx - (more ? 30 : 0), 0);
            ui_hit(u, tx, cy + 3, used, 18, LH_CHIP, k);
            ui_tip(u, "Show the notes with this tag");
            tx += used + 4;
        }
        cy += 24 + 6;
    }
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
    cy = draw_measured(a, s, n, cx, cy, cw);

    /* text: the button, language and quality */
    int pct = 0;
    tr_state ts = tr_note_state(a->tr, n->id, &pct);
    ui_label(u, cx, cy + 15, "Text", UK(u, K_DIM));
    const char *lb;
    int kind = KEY_PLAIN, dim = 0;
    int prep = ts == TR_RUNNING && app_tr_preparing(a, n->id);
    if (prep) {
        lb = "Preparing the graphics card" ELLIPSIS;        /* its first run there: no progress for a while */
    } else if (ts == TR_RUNNING) {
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
    ui_tip(u, prep ? APP_GPU_PREPARING " \xC2\xB7 click to stop" : ts != TR_NONE ? "Click to stop"
                                                                  : "Turn the speech of this note into text \xC2\xB7 T");
    cy += 30 + 10;
    char lang[64];
    lang_value(a, lang, sizeof lang);
    /* the text is in this panel (the window is not tall enough for it under the
     * notes): Language and Quality share a row, to leave it all the room there is */
    size_t nseg;
    shown_segs(s, &nseg);
    int shared = !s->text_centre && nseg > 0;
    float dw = shared ? (cw - 8) / 2 : cw;
    s->r_lang = (lib_rect){ cx, cy, cw, 26 };
    ui_dd(u, cx, cy, dw, 26, "Language", lang, LH_DD_LANG, 0);
    if (!shared) cy += 26 + 10;
    s->r_quality = (lib_rect){ cx, cy, cw, 26 };
    ui_dd(u, shared ? cx + dw + 8 : cx, cy, dw, 26, "Quality", quality_value(a), LH_DD_QUALITY, 0);
    cy += 26 + 10;
    ui_rect(u, cx, cy, cw, 1, UK(u, K_ROWLINE));
    cy += 1 + 10;
    if (shared) {
        ui_str_fit(u, ui_f(T_SANS, 11), cx, cy + 3, cw, "Click a line to hear from there \xC2\xB7 double-click to correct it", UK(u, K_DIM));
        cy += 16;
    }

    /* the text keeps a height of its own however short the panel: what does not fit scrolls */
    int over = bottom - (cy + s->insp_scroll) < INSP_TEXT_MIN;
    if (over) bottom = cy + INSP_TEXT_MIN;
    s->insp_max = over ? fmaxf(0, bottom + 12 + s->insp_scroll - (y + h - 1)) : 0;
    if (s->text_centre) draw_on_tape(a, s, n, cx, draw_text_about(a, s, n, cx, cy, cw, bottom), cw, bottom);
    else draw_text(a, s, n, x, w, cx, cy, cw, bottom);
    ui_unclip(u);
    ui_hits_clip(u, first_hit, x, top, w, y + h - top);
    if (s->insp_max > 0) {              /* a thin bar at the edge: there is more below */
        float vh = y + h - 6 - top, th = vh * vh / (vh + s->insp_max);
        ui_rrect_a(u, x + w - 6, top + 2 + (vh - th) * s->insp_scroll / s->insp_max, 3, th, 1.5f, UK(u, K_DIM), 0.6f);
    }
}

/* The player bar in two rows, for a bar too narrow for everything in one: the note and its
 * waveform above; the version, Play through and the volume below. */
/* What plays, as two bars with their numbers: OUT (the peak, the RMS inside it) and LUFS (the
 * loudness of the last 3 s), w wide around cy (rows: 1 for one line, 2 for one under the other). */
#define OUT_W 230
static void out_bars(app *a, float x, float cy, float w, int rows)
{
    ui *u = &a->ui;
    int on = a->has_now && player_state(a->pl) == PL_PLAYING;
    float db = on ? player_level_db(a->pl) : -200, rms = on ? player_rms_db(a->pl) : -200,
          lufs = on ? player_lufs_short(a->pl) : -200;
    ui_font lf = in_ax(), m = ui_f(T_MONO, 12);
    float vw = ui_str_w(u, m, MINUS "00.0"), lw = 34, bw = w - lw - 10 - vw;
    float y0 = rows == 2 ? cy - 9 : cy, y1 = rows == 2 ? cy + 9 : cy;
    char v[16];
    ui_str(u, lf, x, y0, "OUT", UK(u, K_DIM));
    float pk = db > -200 ? (db + 48) / 48 : 0, rm = rms > -200 ? (rms + 48) / 48 : -1;
    ui_meter_h(u, x + lw, y0 - 5, bw, 10, pk < 0 ? 0 : pk, rm, -1);
    in_db(v, sizeof v, db, 1);
    ui_str_r(u, m, x + w, y0, v, UK(u, K_TEXT));
    ui_hit(u, x, y0 - 8, w, 16, LH_PLAYER, 0);
    ui_tip(u, "What you hear: the peak (and the average inside the bar), dBFS");
    if (rows == 2) {
        ui_str(u, lf, x, y1, "LUFS", UK(u, K_DIM));
        float lv = lufs > -200 ? (lufs + 48) / 48 : 0;
        ui_meter_h(u, x + lw, y1 - 4, bw, 8, lv < 0 ? 0 : lv, -1, -1);
        in_db(v, sizeof v, lufs, 1);
        ui_str_r(u, m, x + w, y1, v, UK(u, K_TEXT));
        ui_hit(u, x, y1 - 8, w, 16, LH_PLAYER, 0);
        ui_tip(u, "How loud it sounds: the loudness of the last 3 s (LUFS, EBU R 128)");
    }
    if (on) app_wake_in(a, 50);
}

static void draw_player_compact(app *a, libscreen *s, float x, float y, float w, float h, int loaded,
                                const lib_note *n, const char *tape)
{
    ui *u = &a->ui;
    ui_font b = ui_body(u), bs = ui_f(T_SEMI, (float)u->t->base_px), m = ui_f(T_MONO, 12);
    float cx = x + 14, right = x + w - 14, cy1 = y + 24, cy2 = y + h - 19;
    char buf[300];

    /* the second row, right to left: volume, then the version and Play through */
    float ks = 30, kx = right - ks;
    ui_knob_sized(u, kx, cy2 - ks / 2, ks, a->set.volume / 100.0f, 20, LH_VOLUME, 0);
    ui_tip(u, "Volume \xC2\xB7 drag or turn; double click: 67 %");
    snprintf(buf, sizeof buf, "%d %%", a->set.volume);
    float pw = ui_str_w(u, m, "100 %");
    ui_str_r(u, m, kx - 8, cy2, buf, UK(u, K_TEXT));
    const char *ver[2] = { "Original", "Cleaned" };
    float sw = ui_seg_w(u, ver, 2, 10);
    int has_clean = n && n->cleaned_path;
    int on_clean = loaded ? a->now_cleaned : (a->prefer_cleaned && has_clean);
    ui_seg(u, cx, cy2 - 12, sw, 24, ver, 2, on_clean, has_clean ? 0 : 2, LH_VERSION);
    ui_tip(u, "Original or cleaned \xC2\xB7 O");
    float dx = cx + sw + 10, dw = kx - 8 - pw - 12 - dx;
    if (dw - 150 - 12 > 60 + 40) {           /* the level beside the volume, where there is room */
        out_bars(a, kx - 8 - pw - 12 - 150, cy2, 150, 1);
        dw -= 150 + 12;
    }
    char out[256];
    output_value(a, out, sizeof out);
    if (dw > 60) {
        s->r_out = (lib_rect){ dx, cy2 - 13, dw, 26 };
        ui_dd(u, dx, cy2 - 13, dw, 26, dw >= 190 ? "Play through" : "", out, LH_DD_OUT, 0);
        ui_tip(u, "Play through: the speakers or headphones the notes play on");
    }

    /* the first row: what plays, the position, the waveform, the length */
    double pos = loaded ? app_now_pos(a) : 0, len = loaded ? app_now_len(a) : 0;
    if (len <= 0 && n) len = note_seconds(n);
    float tw = fminf(190, (w - 28) * 0.34f);
    if (n) {
        int grey;
        const char *nm = shown_title(s, n, "Untitled note", &grey);
        ui_str_fit(u, bs, cx, cy1 - 8, tw, nm, grey ? UK(u, K_PLACEHOLDER) : UK(u, K_TEXT));
        snprintf(buf, sizeof buf, "%s" DOT "side %c", tape, n->side);
        ui_str_fit(u, b, cx, cy1 + 8, tw, buf, UK(u, K_DIM));
    } else {
        ui_str(u, b, cx, cy1, "Nothing picked", UK(u, K_DIM));
    }
    fmt_mmss(buf, sizeof buf, pos);
    float px = cx + tw + 14;
    float pw1 = ui_str(u, m, px, cy1, buf, UK(u, K_TEXT));
    fmt_mmss(buf, sizeof buf, len);
    float lw_ = ui_str_w(u, m, buf), lx = right - lw_;
    ui_str(u, m, lx, cy1, buf, UK(u, K_DIM));
    float wx = px + pw1 + 12, ww = lx - 12 - wx;
    if (ww > 20) {
        ui_box(u, wx, cy1 - 16, ww, 32, u->t->r_lane, UK(u, K_WELL), UK(u, K_EDGE));
        s->r_scrub = (lib_rect){ wx, cy1 - 16, ww, 32 };
        const float *pk = loaded ? player_peaks(a->pl) : NULL;
        if (!pk && n) pk = app_peaks(a, n, 1);
        if (pk) {
            int played = len > 0 ? (int)lround(pos / len * PLAYER_PEAKS) : 0;
            ui_bars(u, wx + 5, cy1 - 12, ww - 10, 24, pk, PLAYER_PEAKS, 1, played, UK(u, K_ACCENT), UK(u, K_DIM));
        }
        if (n) {
            ui_hit(u, wx, cy1 - 16, ww, 32, LH_SCRUB, 0);
            ui_tip(u, "Click or drag to move in the note");
        }
    } else {
        s->r_scrub = (lib_rect){ 0, 0, 0, 0 };
    }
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
    s->r_out = s->r_scrub = (lib_rect){ 0, 0, 0, 0 };
    if (w < PLAYER_FULL_W) {
        draw_player_compact(a, s, x, y, w, h, loaded, n, tape);
        return;
    }
    ui_font b = ui_body(u), bs = ui_f(T_SEMI, (float)u->t->base_px), m = ui_f(T_MONO, 12);
    float cy = y + h / 2, cx = x + 14, right = x + w - 14;
    char buf[300];

    /* right to left: the level, volume, play through, version */
    ui_rect(u, right - OUT_W - 12, y + 8, 1, h - 16, UK(u, K_ROWLINE));
    out_bars(a, right - OUT_W, cy, OUT_W, 2);
    right -= OUT_W + 12 + 18;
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
        int grey;
        const char *nm = shown_title(s, n, "Untitled note", &grey);
        ui_str_fit(u, bs, cx, cy - 8, 220, nm, grey ? UK(u, K_PLACEHOLDER) : UK(u, K_TEXT));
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
    float mh = h - PLAYER_H - 8;
    /* browser | middle | inspector, borders draggable; the player bar under them is a fixed height */
    lay_spec row = { LAY_ROW, APP_GAP, 3, {
        { .weight = BROWSE_W, .min = BROWSE_MIN },
        { .weight = MIDDLE_W, .min = MIDDLE_MIN },
        { .weight = INSPECT_W, .min = INSPECT_MIN },
    }, .tabs = 1, .tab_def = LTAB_NOTES, .label = { "Tapes", "Notes", "Details" } };
    lay_rect r[3];
    /* what a panel that is not on screen (behind another tab) had drawn is forgotten */
    s->r_browse = s->r_list = s->r_text = s->r_lang = s->r_quality = s->r_lanes = s->r_move = s->r_insp =
        (lib_rect){ 0, 0, 0, 0 };
    lay_resolve(&a->lay, &a->set.layout[LAY_LIBRARY], 0, &row, x, y, w, mh, r);
    if (r[1].w <= 0) s->text_centre = 0;          /* no Notes panel to show the text under: the Details have it */
    if (r[0].w > 0) draw_browser(a, s, r[0].x, r[0].y, r[0].w, r[0].h);
    if (r[1].w > 0) draw_centre(a, s, r[1].x, r[1].y, r[1].w, r[1].h);
    if (r[2].w > 0) draw_inspector(a, s, r[2].x, r[2].y, r[2].w, r[2].h);
    draw_player(a, s, x, y + mh + 8, w, PLAYER_H);
}

/* ---- input ---- */

/* A click or drag on a waveform: the player bar's (s->scrubbing 1) moves in the note it shows, the
 * one in the player (or, with none, plays the selected one from there); the Note panel's
 * (s->scrubbing 2) moves in the selected note, starting it there when another one is in the player. */
static void scrub_to(app *a, libscreen *s, float mx)
{
    int note_panel = s->scrubbing == 2;
    lib_rect r = note_panel ? s->r_ov : s->r_scrub;
    float pad = note_panel ? 0 : 5;
    if (r.w <= 2 * pad) return;
    double f = (mx - r.x - pad) / (r.w - 2 * pad);
    f = f < 0 ? 0 : f > 1 ? 1 : f;
    int64_t sel = s->n_notes ? s->notes[s->cur].id : 0;
    if (a->has_now && (!note_panel || app_now_id(a) == sel)) {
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
    if (s->edit == LE_GROUPTAG) {
        int r = tf_event(&s->grouptag, e);
        if (r == TF_ENTER) grouptag_end(a, s, 1);
        else if (r == TF_ESCAPE) grouptag_end(a, s, 0);
        else if (r == TF_TAB && *tag_typed(s->grouptag.s)) {
            suggest(s, s->grouptag.s);
            suggest_take(s, &s->grouptag, 0);
        }
        return 1;
    }
    if (s->edit == LE_DETAILS) {
        int r = tf_event(&s->fields[s->field], e);
        if (r == TF_ENTER) edit_commit(a, s);
        else if (r == TF_ESCAPE) edit_cancel(a, s);
        else if (r == TF_TAB && s->field == FD_TAGS && *tag_typed(s->fields[FD_TAGS].s) &&
                 (suggest(s, s->fields[FD_TAGS].s), s->n_sugg))
            suggest_take(s, &s->fields[FD_TAGS], 0);           /* Tab takes the first offered tag */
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
            show_focus(a, s);
            return 1;
        }
        int r = tf_event(&s->search, e);
        if (r == TF_ESCAPE) {
            search_clear(a, s);
            set_focus(a, s, LF_CENTRE);
            show_focus(a, s);
        } else if (r == TF_CHANGED) {
            search_soon(a, s);
        }
        return 1;
    }
    /* a key held down acts once (a held Delete would answer its own question); the keys that move
     * (arrows, pages, Home, End) go on repeating */
    if (e->key.repeat && !(mod & (SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_GUI)) &&
        (k == SDLK_DELETE || k == SDLK_TAB || k == SDLK_SLASH || k == SDLK_E || k == SDLK_T || k == SDLK_X ||
         k == SDLK_O || k == SDLK_C || k == SDLK_SPACE || k == SDLK_S || k == SDLK_ESCAPE || k == SDLK_RETURN || k == SDLK_P ||
         k == SDLK_KP_ENTER))
        return 1;
    if (k != SDLK_DELETE && !(k >= SDLK_LCTRL && k <= SDLK_RGUI)) del_clear(s);
    if ((mod & UI_KMOD_CMD) && k == SDLK_A && s->focus == LF_CENTRE && s->n_notes > 1) {
        pick_range(s, 0, (int)s->n_notes - 1);            /* Ctrl/Cmd A: every note listed */
        s->anchor = 0;
        return 1;
    }
    if (mod & (SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_GUI)) return 0;
    int grp = group(s) && s->focus != LF_LEFT;
    switch (k) {
    case SDLK_DELETE:
        if (grp) group_delete_ask(a, s);
        else delete_key(a, s);
        break;
    case SDLK_TAB: {
        int back = (mod & SDL_KMOD_SHIFT) != 0;
        set_focus(a, s, (s->focus + (back ? 2 : 1)) % 3);
        s->text_keys = 1;                   /* on the right: the keys move in the text */
        show_focus(a, s);
        break;
    }
    case SDLK_SLASH: set_focus(a, s, LF_SEARCH); show_focus(a, s); break;
    case SDLK_E:
        if (group(s)) say(a, s, 4000, "%u notes are picked: Esc goes back to one to edit it", (unsigned)s->n_picks);
        else if (s->focus == LF_RIGHT && s->text_keys && s->n_segs) line_edit_start(a, s, s->tr_cur);
        else edit_start(a, s, FD_TITLE);
        break;
    case SDLK_T:
        if (mod & SDL_KMOD_SHIFT) text_all(a, s);
        else if (grp) group_text(a, s);
        else text_button(a, s);
        break;
    case SDLK_X:
        if (mod & SDL_KMOD_SHIFT) doc_ask(a, s, 0);
        else export_ask(a, s);
        break;
    case SDLK_P:
        if (grp) take_all(a, s, 0);
        else take_one(a, s);
        break;
    case SDLK_O: app_set_cleaned(a, !(a->has_now ? a->now_cleaned : a->prefer_cleaned)); break;
    case SDLK_C: copy_text(a, s); break;
    case SDLK_SPACE: transport_play(a, s); break;
    case SDLK_S: app_stop(a); break;
    case SDLK_LEFT: case SDLK_RIGHT:
        if (a->has_now) app_seek(a, app_now_pos(a) + (k == SDLK_LEFT ? -5 : 5));
        break;
    case SDLK_ESCAPE:
        if (group(s)) picks_clear(s);
        else if (s->view == LV_SEARCH) search_clear(a, s);
        break;
    case SDLK_UP: case SDLK_DOWN: case SDLK_PAGEUP: case SDLK_PAGEDOWN: case SDLK_HOME: case SDLK_END: {
        int page = s->rows > 1 ? s->rows - 1 : 1;
        int d = k == SDLK_UP ? -1 : k == SDLK_DOWN ? 1 : k == SDLK_PAGEUP ? -page : k == SDLK_PAGEDOWN ? page : 0;
        int to_end = k == SDLK_HOME ? -1 : k == SDLK_END ? 1 : 0;
        if (s->focus == LF_LEFT) {
            int bp = browse_page(s);
            browse_move(a, s, k == SDLK_PAGEUP ? -bp : k == SDLK_PAGEDOWN ? bp : d, to_end);
        } else if (s->focus == LF_RIGHT) {
            size_t n;
            shown_segs(s, &n);
            s->tr_follow = 0;
            s->text_keys = 1;
            seg_move(a, s, to_end < 0 ? 0 : to_end > 0 ? (int)n - 1 : s->tr_cur + d);
        } else if ((mod & SDL_KMOD_SHIFT) && s->n_notes) {
            /* Shift and the arrows: pick from where it started to here */
            if (!group(s)) s->anchor = s->cur;
            int to = to_end < 0 ? 0 : to_end > 0 ? (int)s->n_notes - 1 : s->cur + d;
            if (to < 0) to = 0;
            if (to >= (int)s->n_notes) to = (int)s->n_notes - 1;
            pick_range(s, s->anchor, to);
            if (s->n_picks < 2) picks_clear(s);
            select_note(a, s, to);
        } else {
            picks_clear(s);
            select_note(a, s, to_end < 0 ? 0 : to_end > 0 ? (int)s->n_notes - 1 : s->cur + d);
            s->anchor = s->cur;
        }
        break;
    }
    case SDLK_RETURN: case SDLK_KP_ENTER:
        if (s->focus == LF_RIGHT && s->text_keys) seek_segment(a, s, s->tr_cur);
        else play_from(a, s, s->cur, 0);
        break;
    default: return 0;
    }
    return 1;
}

static int on_text(app *a, libscreen *s, const SDL_Event *e)
{
    if (s->edit == LE_LINE) tf_event(&s->line, e);
    else if (s->edit == LE_GROUPTAG) tf_event(&s->grouptag, e);
    else if (s->edit == LE_DETAILS) tf_event(&s->fields[s->field], e);
    else if (s->edit == LE_NEWTAPE || s->edit == LE_RENAME) tf_event(&s->newtape, e);
    else if (s->focus == LF_SEARCH) {
        if (tf_event(&s->search, e) == TF_CHANGED) search_soon(a, s);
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

static int on_click_item(app *a, libscreen *s, const SDL_MouseButtonEvent *bt, int id, int arg, const char *tag);

/* What a click is on by what it is (a tape's or a note's id, a tag's name), not by where it was in
 * the last frame's lists: saving an open edit first reloads them, and the same index may then be
 * another item, or past the end. */
typedef struct {
    int64_t id;
    char *tag;                          /* malloc'd; NULL: none */
} click_ref;

static click_ref click_take(const libscreen *s, int id, int arg)
{
    click_ref r = { 0, NULL };
    char t[128];
    switch (id) {
    case LH_TAPE: if (arg >= 0 && arg < (int)s->n_tapes) r.id = s->tapes[arg].id; break;
    case LH_TAG: if (arg >= 0 && arg < (int)s->n_tags) r.tag = dupstr(s->tags[arg].name); break;
    case LH_ROW: if (arg >= 0 && arg < (int)s->n_notes) r.id = s->notes[arg].id; break;
    case LH_CLIP: if (arg >= 0 && arg < (int)s->n_map) r.id = s->map[arg].id; break;
    case LH_CHIP:
        if (s->n_notes && tag_at(s->note_tags[s->cur], arg, t, sizeof t)) r.tag = dupstr(t);
        break;
    case LH_UNTAG: if (group(s) && group_tag_at(s, arg, t, sizeof t)) r.tag = dupstr(t); break;
    default: break;
    }
    return r;
}

/* The index of what was clicked in the lists as they are now; -1: it is gone. */
static int click_find(const libscreen *s, int id, const click_ref *r)
{
    switch (id) {
    case LH_TAPE:
        for (size_t i = 0; r->id && i < s->n_tapes; i++)
            if (s->tapes[i].id == r->id) return (int)i;
        return -1;
    case LH_TAG:
        for (size_t i = 0; r->tag && i < s->n_tags; i++)
            if (!strcmp(s->tags[i].name, r->tag)) return (int)i;
        return -1;
    case LH_ROW: return r->id ? note_index(s, r->id) : -1;
    case LH_CLIP:
        for (size_t i = 0; r->id && i < s->n_map; i++)
            if (s->map[i].id == r->id) return (int)i;
        return -1;
    default: return -1;
    }
}

static int on_click(app *a, libscreen *s, const SDL_MouseButtonEvent *bt)
{
    if (bt->button != SDL_BUTTON_LEFT) return 0;
    const ui_hitbox *h = ui_hit_at(&a->ui, bt->x, bt->y);
    int id = h ? h->id : 0, arg = h ? h->arg : 0;
    click_ref ref = click_take(s, id, arg);
    int64_t cur_id = s->n_notes ? s->notes[s->cur].id : 0;
    if (s->edit == LE_LINE) {
        line_edit_end(a, s, 1);             /* a click elsewhere saves */
        if (id == LH_LINE) {
            free(ref.tag);
            return 1;
        }
    }
    if (s->edit == LE_DETAILS && id != LH_FIELD && id != LH_SUGGEST) edit_commit(a, s);
    if (s->edit == LE_GROUPTAG && !(id == LH_FIELD && arg == FD_COUNT) && id != LH_SUGGEST) grouptag_end(a, s, 1);
    if (s->edit == LE_NEWTAPE && id != LH_NEWTAPE) newtape_cancel(a, s);
    if (s->edit == LE_RENAME && id != LH_RENAME) rename_end(a, s, 1);
    /* the lists may have been read again: the index of what was clicked, as they are now */
    if (id == LH_TAPE || id == LH_TAG || id == LH_ROW || id == LH_CLIP) {
        arg = click_find(s, id, &ref);
        if (arg < 0) {
            free(ref.tag);
            return 1;                       /* it is gone */
        }
    }
    /* these act on the chosen note: if saving took it out of the list, another one is chosen now;
     * but the player bar's waveform moves in the note in the player, whichever is chosen (scrub_to) */
    int scrub_now = id == LH_SCRUB && arg == 0 && a->has_now;
    if ((id == LH_LINE || id == LH_TX || id == LH_SCRUB || id == LH_VERSION || id == LH_FIELD) && !scrub_now
        && (s->n_notes ? s->notes[s->cur].id : 0) != cur_id) {
        free(ref.tag);
        return 1;
    }
    int r = on_click_item(a, s, bt, id, arg, ref.tag);
    free(ref.tag);
    return r;
}

/* on_click with any open edit saved; tag: the name of the clicked tag (LH_CHIP, LH_UNTAG), or NULL. */
static int on_click_item(app *a, libscreen *s, const SDL_MouseButtonEvent *bt, int id, int arg, const char *tag)
{
    if (!(id == LH_GROUP && arg == GA_DELETE)) del_clear(s);
    if (id != LH_TX) s->confirm_id = 0;
    switch (id) {
    case LH_BROWSE: set_focus(a, s, LF_LEFT); break;
    case LH_SEARCH: set_focus(a, s, LF_SEARCH); break;
    case LH_ALL: set_focus(a, s, LF_LEFT); set_view(a, s, LV_ALL, 0, NULL); show_tab(a, LTAB_NOTES); break;
    case LH_TAPE:
        set_focus(a, s, LF_LEFT);
        if (!item_on(s, LI_TAPE, arg)) set_view(a, s, LV_TAPE, s->tapes[arg].id, NULL);
        show_tab(a, LTAB_NOTES);
        break;
    case LH_NEWTAPE:
        if (s->edit != LE_NEWTAPE) newtape_start(a, s);
        break;
    case LH_TAG:
        set_focus(a, s, LF_LEFT);
        if (!item_on(s, LI_TAG, arg)) set_view(a, s, LV_TAG, 0, s->tags[arg].name);
        show_tab(a, LTAB_NOTES);
        break;
    case LH_UNTAGGED: set_focus(a, s, LF_LEFT); set_view(a, s, LV_UNTAGGED, 0, NULL); show_tab(a, LTAB_NOTES); break;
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
    case LH_DOC: doc_ask(a, s, 0); break;
    case LH_PROPOSE: take_one(a, s); break;
    case LH_ROW: {
        set_focus(a, s, LF_CENTRE);
        if (arg < 0 || arg >= (int)s->n_notes) break;
        SDL_Keymod mod = SDL_GetModState();
        if (mod & UI_KMOD_CMD) {                /* one more, or one less */
            if (!group(s)) {
                picks_clear(s);
                pick(s, s->notes[s->cur].id, 1);
            }
            int64_t nid = s->notes[arg].id;
            int on = !picked(s, nid);
            pick(s, nid, on);
            s->anchor = arg;
            if (s->n_picks == 1) select_note(a, s, note_index(s, s->picks[0]));   /* one left: that one */
            else select_note(a, s, arg);
            if (s->n_picks < 2) picks_clear(s);
        } else if (mod & SDL_KMOD_SHIFT) {      /* all from the last click to here */
            if (!group(s)) s->anchor = s->cur;
            pick_range(s, s->anchor, arg);
            if (s->n_picks < 2) picks_clear(s);
            select_note(a, s, arg);
        } else {
            int was = group(s);
            picks_clear(s);
            s->anchor = arg;
            if (was && arg == s->cur) select_note(a, s, arg);   /* back to one: no play yet */
            else row_click(a, s, arg, bt->clicks);
        }
        break;
    }
    case LH_CLIP: {
        if (arg < 0 || arg >= (int)s->n_map) break;
        int64_t id = s->map[arg].id;
        int i = note_index(s, id);
        set_focus(a, s, LF_CENTRE);
        picks_clear(s);
        if (i < 0) {                            /* not in this list: open its tape with it */
            s->filter = FL_ALL;
            set_view(a, s, LV_TAPE, s->map_tape, NULL);
            if ((i = note_index(s, id)) < 0) break;
        }
        s->anchor = i;
        row_click(a, s, i, bt->clicks);
        break;
    }
    case LH_HEAD: {
        int64_t keep = s->n_notes ? s->notes[s->cur].id : 0;
        if (arg == SORT_NONE || (s->sort == arg && s->sort_desc)) {
            s->sort = SORT_NONE;                /* third click: as on the tapes again */
            s->sort_desc = 0;
        } else if (s->sort == arg) {
            s->sort_desc = 1;
        } else {
            s->sort = arg;
            s->sort_desc = 0;
        }
        reload_view(a, s, keep);
        break;
    }
    case LH_FILTER: {
        if (s->filter == arg) break;
        s->filter = arg;
        reload_view(a, s, s->n_notes ? s->notes[s->cur].id : 0);
        break;
    }
    case LH_TEXTPANE: set_focus(a, s, LF_RIGHT); s->text_keys = 1; break;
    case LH_VIEW:
        if (arg >= SET_VIEW_WAVE && arg <= SET_VIEW_BOTH && arg != a->set.view_library) {
            a->set.view_library = arg;
            app_save_settings(a);
        }
        break;
    case LH_CHIP: {
        if (tag) {
            for (size_t i = 0; i < s->n_tags; i++)
                if (!utf8_cmp_ci(s->tags[i].name, tag)) {
                    set_focus(a, s, LF_LEFT);
                    set_view(a, s, LV_TAG, 0, s->tags[i].name);
                    show_tab(a, LTAB_NOTES);
                    break;
                }
        }
        break;
    }
    case LH_SUGGEST:
        if (s->edit == LE_GROUPTAG) {
            suggest(s, s->grouptag.s);
            suggest_take(s, &s->grouptag, arg);
        } else if (s->edit == LE_DETAILS) {
            suggest(s, s->fields[FD_TAGS].s);
            suggest_take(s, &s->fields[FD_TAGS], arg);
            s->field = FD_TAGS;
        }
        break;
    case LH_UNTAG:
        if (group(s) && tag) group_tag(a, s, tag, 0);
        break;
    case LH_GROUP:
        if (!group(s)) break;
        switch (arg) {
        case GA_TEXT: group_text(a, s); break;
        case GA_EXPORT: export_ask(a, s); break;
        case GA_MOVE:
            if (s->n_tapes < 2) break;
            ctx_open(a, s, MENU_LIB_MOVE, 0, s->r_move.x, s->r_move.y + s->r_move.h + 2);
            break;
        case GA_DELETE: group_delete_ask(a, s); break;
        case GA_CLEAR: picks_clear(s); break;
        case GA_DOC: doc_ask(a, s, 0); break;
        case GA_PROPOSED: take_all(a, s, 0); break;
        default: break;
        }
        break;
    case LH_INSPECT: set_focus(a, s, LF_RIGHT); s->text_keys = 0; break;   /* E: the title, as Help says */
    case LH_RENAME: break;
    case LH_FIELD:
        if (arg == FD_COUNT) {
            if (s->edit != LE_GROUPTAG && group(s)) grouptag_start(a, s);
        } else if (s->edit == LE_DETAILS) {
            s->field = arg;
        } else {
            edit_start(a, s, arg);
        }
        break;
    case LH_TX: text_button(a, s); break;
    case LH_GET_MODEL: prefs_open_at(a, PS_SPEECH); break;
    case LH_DD_LANG: open_dd(a, LH_DD_LANG, &s->r_lang, 0, 0); break;
    case LH_DD_QUALITY: open_dd(a, LH_DD_QUALITY, &s->r_quality, 0, 0); break;
    case LH_DD_OUT: open_dd(a, LH_DD_OUT, &s->r_out, 1, 1); break;
    case LH_LINE:
        set_focus(a, s, LF_RIGHT);
        s->text_keys = 1;
        if (bt->clicks >= 2) {
            line_edit_start(a, s, arg);
        } else {
            s->tr_cur = arg;
            seek_segment(a, s, arg);
        }
        break;
    case LH_SCRUB:
        s->scrubbing = arg == 1 ? 2 : 1;          /* arg 1: the Note panel's waveform */
        scrub_to(a, s, bt->x);
        break;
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
    click_ref ref = click_take(s, id, arg);
    if (s->edit == LE_LINE) line_edit_end(a, s, 1);
    if (s->edit == LE_DETAILS) edit_commit(a, s);
    if (s->edit == LE_NEWTAPE) newtape_cancel(a, s);
    if (s->edit == LE_RENAME && id != LH_RENAME) rename_end(a, s, 1);
    del_clear(s);
    s->confirm_id = 0;
    if (s->edit == LE_GROUPTAG) grouptag_end(a, s, 0);
    free(ref.tag);
    if (id == LH_CLIP) {    /* a clip is its note's row; one that is not in this list has no menu */
        id = LH_ROW;                                /* ref: the clip's note */
    }
    if (id == LH_ROW || id == LH_TAPE) {          /* as the lists are now (saving reads them again) */
        arg = click_find(s, id, &ref);
        if (arg < 0) return 1;
    }
    if (id == LH_ROW && group(s) && arg >= 0 && arg < (int)s->n_notes && picked(s, s->notes[arg].id)) {
        set_focus(a, s, LF_CENTRE);
        select_note(a, s, arg);
        ctx_open(a, s, MENU_LIB_NOTE, 0, bt->x, bt->y);        /* for all of the picked */
    } else if (id == LH_ROW && arg >= 0 && arg < (int)s->n_notes) {
        set_focus(a, s, LF_CENTRE);
        picks_clear(s);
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
    float dx, dy, hx, hy;
    ui_wheel_d(w, 0, &dx, &dy);                 /* in proportion: a touchpad scrolls by pixels, a notch by 3 rows */
    ui_wheel_d(w, 1, &hx, &hy);
    float mx = w->mouse_x, my = w->mouse_y;
    if (SDL_GetModState() & SDL_KMOD_CTRL) return 1;    /* Ctrl+wheel zooms; nothing here zooms */
    if (dy == 0) return 1;
    if (in_rect(&s->r_browse, mx, my)) {
        s->browse_scroll -= dy * 3 * ROW;
    } else if (in_rect(&s->r_list, mx, my)) {
        s->top -= ui_wheel_take(&s->top_wheel, dy * 3);         /* whole rows: a touchpad's add up */
    } else if (in_rect(&s->r_text, mx, my)) {
        s->tr_scroll -= dy * 3 * LINE_H;
        s->tr_follow = 0;
    } else if (in_rect(&s->r_insp, mx, my) && s->insp_max > 0) {
        s->insp_scroll -= dy * 3 * ROW;
    } else if (in_rect(&s->r_scrub, mx, my) && a->has_now) {
        int d = ui_wheel_take(&s->seek_wheel, hy * 5);          /* 5 s a notch, the hand's way; whole seconds */
        if (d) app_seek(a, app_now_pos(a) - d);
    }
    (void)dx;
    return 1;
}

static int lib_event(app *a, void *st, const SDL_Event *e)
{
    libscreen *s = st;
    if (e->type == a->ev_folder) {
        export_to(a, s, e->user.data1);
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
    s->tr_ver++;
    if (!s->n_notes) return;
    int64_t id = s->notes[s->cur].id;
    if (tr_live(a->tr, id, &s->live, &s->n_live)) s->live_id = id;
    if (s->live_id && s->n_live && s->tr_cur >= (int)s->n_live) s->tr_cur = (int)s->n_live - 1;
}

/* ---- the Note panel's waveform ---- */

typedef struct {
    int64_t id;
    int cleaned;
    char path[1100];
    int64_t a, b;
    int rc;
    float pk[OV_COLS];
    int sr;                             /* the file's rate and length, for the spectrogram */
    int64_t len;
    float peak_db;
} ov_job;

static void ov_run(void *d)
{
    ov_job *j = d;
    j->rc = peaks_wav_abs(j->path, j->a, j->b, OV_COLS, j->pk);
    if (j->rc != TC_OK) return;
    wav_reader *r;
    wav_info info;
    if (wav_reader_open(j->path, &r, &info) == TC_OK) {
        j->sr = info.sample_rate;
        j->len = info.frames;
        wav_reader_close(r);
    }
    float mx = 0;
    for (int i = 0; i < OV_COLS; i++) mx = fmaxf(mx, j->pk[i]);
    j->peak_db = mx > 0 ? 20 * log10f(mx) : -200.0f;
}

static void ov_done(void *ctx, void *d)
{
    app *a = ctx;
    ov_job *j = d;
    libscreen *s = a ? self(a) : NULL;
    if (s && s->ov_id == j->id && s->ov_cleaned == j->cleaned && s->ov_state == 1) {
        if (j->rc == TC_OK && (s->ov || (s->ov = malloc(OV_COLS * sizeof *s->ov)))) {
            memcpy(s->ov, j->pk, sizeof j->pk);          /* against full scale: the quiet stays quiet */
            s->ov_state = 2;
            int64_t b = j->b < j->len ? j->b : j->len;
            if (j->sr > 0 && b > j->a) sg_source_set(&s->ov_sg, j->path, j->a, b, j->sr, spectro_top_db(j->peak_db));
            else memset(&s->ov_sg, 0, sizeof s->ov_sg);
        } else s->ov_state = -1;
    }
    free(j);
}

/* The selected note's waveform as heard (its cleaned copy when it is played so), asked for when it
 * changes; the note's measurements too when it has none yet. */
static void ov_follow(app *a, libscreen *s)
{
    if (!s->n_notes) return;
    const lib_note *n = &s->notes[s->cur];
    if (n->meas.at == 0) app_measure(a, n->id);
    int cleaned = n->cleaned_path && a->prefer_cleaned;
    if (n->id == s->ov_id && cleaned == s->ov_cleaned && s->ov_state) return;
    s->ov_id = n->id;
    s->ov_cleaned = cleaned;
    s->ov_state = 1;
    memset(&s->ov_sg, 0, sizeof s->ov_sg);
    ov_job *j = calloc(1, sizeof *j);
    if (!j) {
        s->ov_state = -1;
        return;
    }
    j->id = n->id;
    j->cleaned = cleaned;
    if (cleaned) {
        app_path(a, n->cleaned_path, j->path, sizeof j->path);
        j->a = 0;
        j->b = INT64_MAX;
    } else {
        app_path(a, n->original_path, j->path, sizeof j->path);
        j->a = n->start_frame;
        j->b = n->end_frame;
    }
    if (!jobs_submit(a->jobs, ov_run, ov_done, j)) s->ov_state = -1;
}

static void lib_tick(app *a, void *st)
{
    libscreen *s = st;
    refresh_live(a, s);
    ov_follow(a, s);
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
    if (s->search_due && now >= s->search_due) apply_search(a, s);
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
    s->sizes_ok = 0;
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
    case TP_PLAY: transport_play(a, s); break;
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
    tf_init(&s->grouptag);
    s->tr_follow = 1;
    s->tr_follow_seg = -1;
    s->live_dirty = 1;
    s->ov_cover = -1;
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
    lib_notes_free(s->map, s->n_map);
    lib_tapes_free(s->tapes, s->n_tapes);
    lib_tags_free(s->tags, s->n_tags);
    free(s->view_tag);
    free(s->prev_tag);
    lib_transcript_free(s->segs, s->n_segs);
    lib_transcript_free(s->live, s->n_live);
    free(s->tr_rows);
    tf_free(&s->line);
    tf_free(&s->search);
    tf_free(&s->newtape);
    for (int i = 0; i < FD_COUNT; i++) tf_free(&s->fields[i]);
    tf_free(&s->grouptag);
    free(s->picks);
    lib_notes_free(s->every, s->n_every);
    proposals_free(s);
    free(s->ov);
    free(s);
}

static const help_row lib_help[] = {
    { "click", "pick a note; click it again to play or pause" },
    { "text line", "click to hear from there; double click to correct it" },
    { "note", "the Note panel: the chosen note as its sound, its spectrogram or both (View), with its text's lines over their times; click or drag in it to move in the note" },
    { "readings", "the tape maps under each tape, In the library, Measured in the Inspector, and the OUT and LUFS bars by the player" },
    { "/", "search titles, tags and text; esc clears it" },
    { "tab", "the next panel: browser, notes, inspector and text; shift tab: back" },
    { "\xE2\x86\x91 \xE2\x86\x93", "move in the list; with shift, pick the notes on the way" },
    { "home end", "the first or the last note (in the browser: row; in the text: line)" },
    { "pgup pgdn", "a page up or down, the same way" },
    { "wheel", "scroll the browser, the notes, the inspector and the text (a touchpad smoothly); over the player bar: 5 s back or on" },
    { UI_CMD " click", "pick one more note, or one less; shift click: all from the last one" },
    { UI_CMD " a", "pick every note listed; esc: back to one" },
    { "column head", "sort by it; again: the other way; a third time: as on the tapes" },
    { "enter", "play; on a chosen line of the text: play from it" },
    { "space s", "play or pause, stop" },
    { "\xE2\x86\x90 \xE2\x86\x92", "5 seconds back or forward" },
    { "e", "edit the title and details; on a chosen line of the text: correct it" },
    { "t", "speech to text for the note (or the picked ones); shift t: for every note here" },
    { "o", "original or cleaned sound" },
    { "c", "copy the text" },
    { "x", "export the notes as sound files with their text" },
    { "shift x", "export the notes (or the picked ones) as one document: titles, dates, tags and text with times" },
    { "p", "the greyed title its text proposes becomes the note's title (or the picked notes')" },
    { "right click", "a menu for the note (rename, move to another tape, copy to tape, delete) or the tape (rename, export as one document, proposed titles, copy to tape, delete)" },
    { "del", "delete the note, or the tape when the browser has the keys; press it twice" },
};

/* Leaving the Library: an edit in progress is kept (as Enter would), and the
 * keys go back to the views (1 2 3, ?) instead of a text field left behind. */
static void lib_shown(app *a, void *st, int on)
{
    libscreen *s = st;
    if (on) return;
    switch (s->edit) {
    case LE_DETAILS: edit_commit(a, s); break;
    case LE_LINE: line_edit_end(a, s, 1); break;
    case LE_RENAME: rename_end(a, s, 1); break;
    case LE_NEWTAPE: newtape_cancel(a, s); break;
    case LE_GROUPTAG: grouptag_end(a, s, 0); break;
    default: break;
    }
    if (s->focus == LF_SEARCH) set_focus(a, s, LF_CENTRE);
    app_text_input(a, 0);
}

const screen library_screen = {
    "Library", lib_create, lib_destroy, lib_draw, lib_event, lib_tick, lib_changed, lib_shown, lib_info,
    lib_transport, lib_choose, lib_knob, lib_help, (int)(sizeof lib_help / sizeof *lib_help)
};

/* ---- scripted selection (screenshot mode) ---- */

int library_copy_to_tape(app *a, int64_t tape_id)
{
    libscreen *s = a->n_screens > TAB_LIBRARY ? a->state[TAB_LIBRARY] : NULL;
    if (!s) return -1;
    int rc = -1;
    if (tape_id > 0) {
        rc = totape_set_tape(a, tape_id);
    } else if (group(s)) {
        /* the picked notes, in the list's order */
        int64_t *ids = malloc(s->n_picks * sizeof *ids);
        size_t k = 0;
        for (size_t i = 0; ids && i < s->n_notes && k < s->n_picks; i++)
            if (picked(s, s->notes[i].id)) ids[k++] = s->notes[i].id;
        if (ids && k) rc = totape_set_notes(a, ids, k);
        free(ids);
    } else if (s->n_notes && s->cur >= 0 && (size_t)s->cur < s->n_notes) {
        rc = totape_set_notes(a, &s->notes[s->cur].id, 1);
    } else if (s->view == LV_TAPE && s->view_tape) {
        rc = totape_set_tape(a, s->view_tape);
    } else {
        app_notice(a, K_ORANGE, 6000, "Copy to tape: choose a note or a tape in the Library first");
    }
    if (rc == 0 && a->cur != TAB_DOCK) app_set_tab(a, TAB_DOCK);
    if (rc == 0) dock_show_totape(a);
    return rc;
}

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

void library_pick(app *a, int first, int last)
{
    libscreen *s = self(a);
    if (!s || first < 1 || last < 1) return;
    pick_range(s, first - 1, last - 1);
    if (s->n_picks < 2) picks_clear(s);
    s->anchor = first - 1;
    select_note(a, s, last - 1);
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

float library_spec_cover(app *a) { libscreen *s = self(a); return s ? s->ov_cover : -1; }
void library_note_rect(app *a, float r[4])
{
    libscreen *s = self(a);
    r[0] = s ? s->r_ov.x : 0;
    r[1] = s ? s->r_ov.y : 0;
    r[2] = s ? s->r_ov.w : 0;
    r[3] = s ? s->r_ov.h : 0;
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
