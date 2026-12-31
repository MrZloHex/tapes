#include "recovery.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
#include <process.h>
#include <windows.h>
#define getpid _getpid
#else
#include <signal.h>
#include <unistd.h>
#endif

#include <SDL3/SDL.h>

#include "app.h"
#include "libcare.h"
#include "store.h"
#include "tcfile.h"
#include "theme.h"
#include "wav.h"

#define MARKER ".tapes-running-"
#define MAX_STALE 16

struct rcv {
    tc_hold *hold;
    char marker[1100];
    char head[200];                     /* the marker's first line */
    int unclean, alone, restore_review;
    char was_doing[600];                /* a dead run's activity line ("" none) */
    char stale[MAX_STALE][1100];        /* the dead runs' markers, removed once looked after */
    int n_stale;
    char said[700];                     /* what was put right, for the notice */
    char told[300];                     /* the notice as it was given */
    int swept;                          /* files the recovery's sweep removed */
    /* the background sync */
    char root[1100];
    SDL_Thread *th;
    SDL_Semaphore *sem;
    SDL_AtomicInt quit, runs;
    SDL_AtomicInt file_due;             /* file below: to be synced */
    char file[1100];
    uint64_t asked;                     /* lib_changes when the thread was last woken */
};

static struct rcv *R(const app *a) { return a ? a->rcv : NULL; }

void rcv_crash_point(const char *name)
{
    const char *at = SDL_getenv("TAPES_CRASH_AT");
    if (!at || !name || strcmp(at, name)) return;
#ifdef _WIN32
    TerminateProcess(GetCurrentProcess(), 9);
#else
    raise(SIGKILL);
#endif
}

int rcv_unclean(const app *a) { return R(a) && R(a)->unclean; }
int rcv_restore_review(const app *a) { return R(a) && R(a)->restore_review; }
const char *rcv_message(const app *a) { return R(a) ? R(a)->told : ""; }
int rcv_syncs(const app *a) { return R(a) ? SDL_GetAtomicInt(&R(a)->runs) : 0; }

/* ---- the marker ---- */

typedef struct { struct rcv *r; const char *root; int others; } scan_walk;

static int scan_entry(void *ud, const char *name, int is_dir, long long size, long long mtime)
{
    scan_walk *w = ud;
    (void)size;
    (void)mtime;
    if (is_dir || strncmp(name, MARKER, strlen(MARKER))) return 0;
    char p[1100];
    snprintf(p, sizeof p, "%s/%s", w->root, name);
    if (!strcmp(p, w->r->marker)) return 0;
    if (tc_hold_busy(p)) {              /* another Tapes, running */
        w->others++;
        return 0;
    }
    if (!w->r) return 0;
    struct rcv *r = w->r;
    r->unclean = 1;
    if (r->n_stale < MAX_STALE) snprintf(r->stale[r->n_stale++], sizeof r->stale[0], "%s", p);
    FILE *f = tc_fopen(p, "rb");
    if (f) {
        char text[800];
        size_t n = fread(text, 1, sizeof text - 1, f);
        fclose(f);
        text[n] = 0;
        const char *line = strchr(text, '\n');
        if (line && line[1] && !r->was_doing[0]) {
            snprintf(r->was_doing, sizeof r->was_doing, "%s", line + 1);
            char *nl = strchr(r->was_doing, '\n');
            if (nl) *nl = 0;
        }
    }
    return 0;
}

static int others_running(app *a)
{
    struct rcv *r = R(a);
    scan_walk w = { NULL, a->root, 0 };
    struct rcv probe;
    if (!r) return 0;
    memset(&probe, 0, sizeof probe);
    snprintf(probe.marker, sizeof probe.marker, "%s", r->marker);
    w.r = &probe;                       /* dead runs found now are for the next start */
    tc_dir_list(a->root, scan_entry, &w);
    return w.others;
}

int rcv_alone(app *a) { return R(a) && R(a)->hold && !others_running(a); }

static void marker_write(struct rcv *r, const char *activity)
{
    char text[900];
    snprintf(text, sizeof text, "%s\n%s%s", r->head, activity ? activity : "", activity && *activity ? "\n" : "");
    if (r->hold) tc_hold_write(r->hold, text);
}

void rcv_activity(app *a, const char *line)
{
    struct rcv *r = R(a);
    if (r) marker_write(r, line);
}

/* ---- the background sync ---- */

static int SDLCALL syncer_main(void *ud)
{
    struct rcv *r = ud;
    lib_syncer *sy = NULL;
    for (;;) {
        SDL_WaitSemaphore(r->sem);                  /* nothing to do: no wake-ups at all */
        int quit = SDL_GetAtomicInt(&r->quit);
        while (SDL_TryWaitSemaphore(r->sem)) {}     /* the commits so far, in one go */
        if (SDL_GetAtomicInt(&r->file_due)) {
            SDL_SetAtomicInt(&r->file_due, 0);
            /* not tc_fopen: on Windows that handle would make the next settings save's rename
             * over this file fail (ERROR_ACCESS_DENIED) while the sync runs */
            if (tc_fsync_path(r->file) == 0) tc_fsync_parent(r->file);
        }
        if (quit) break;                            /* the library's close syncs the rest */
        if (!sy) sy = lib_syncer_open(r->root);
        if (sy) lib_syncer_run(sy);
        SDL_AddAtomicInt(&r->runs, 1);
    }
    lib_syncer_close(sy);
    return 0;
}

void rcv_sync_file(app *a, const char *path)
{
    struct rcv *r = R(a);
    if (!r || !r->sem || !path) return;
    if (strcmp(r->file, path)) {                /* the thread reads it only while file_due is set */
        while (SDL_GetAtomicInt(&r->file_due)) SDL_Delay(1);
        snprintf(r->file, sizeof r->file, "%s", path);
    }
    SDL_SetAtomicInt(&r->file_due, 1);
    SDL_SignalSemaphore(r->sem);
}

void rcv_frame(app *a)
{
    struct rcv *r = R(a);
    if (!r || !r->sem || !a->lib) return;
    uint64_t c = lib_changes(a->lib);
    if (c == r->asked) return;
    r->asked = c;
    SDL_SignalSemaphore(r->sem);
}

/* ---- what the last run left ---- */

static void said(struct rcv *r, const char *fmt, ...)
{
    char part[300];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(part, sizeof part, fmt, ap);
    va_end(ap);
    size_t k = strlen(r->said);
    snprintf(r->said + k, sizeof r->said - k, "%s%s", k ? "; " : "", part);
}

/* The number after key= in an activity line, 0 if none. */
static int64_t act_num(const char *line, const char *key)
{
    const char *p = strstr(line, key);
    return p ? strtoll(p + strlen(key), NULL, 10) : 0;
}

static void tape_name(app *a, int64_t id, char *out, size_t cap)
{
    snprintf(out, cap, "the tape");
    lib_tape *t;
    size_t n;
    if (lib_tapes_list(a->lib, &t, &n) != TC_OK) return;
    for (size_t i = 0; i < n; i++)
        if (t[i].id == id) snprintf(out, cap, "%s", t[i].name);
    lib_tapes_free(t, n);
}

/* A tape made for a recording or an import that left nothing: it goes, as it would have then. */
static void drop_made_tape(app *a, int64_t id)
{
    if (!id) return;
    lib_pending p;
    int busy = 0;
    if (lib_pending_get(a->lib, &p) == TC_OK) { busy |= p.tape_id == id; lib_pending_free(&p); }
    if (lib_pending_get_next(a->lib, &p) == TC_OK) { busy |= p.tape_id == id; lib_pending_free(&p); }
    lib_tape *t;
    size_t n;
    int empty = 0;
    if (lib_tapes_list(a->lib, &t, &n) == TC_OK) {
        for (size_t i = 0; i < n; i++)
            if (t[i].id == id) empty = t[i].note_count == 0;
        lib_tapes_free(t, n);
    }
    if (empty && !busy) lib_tape_delete(a->lib, id, NULL);
}

/* The pending side (next 0) or the one behind it (1), after a run that did not end: its file made
 * whole, or the row dropped when there is nothing to review. 1 if it was dropped. */
static int check_side(app *a, struct rcv *r, int next, int64_t *frames_out)
{
    lib_pending p;
    if ((next ? lib_pending_get_next(a->lib, &p) : lib_pending_get(a->lib, &p)) != TC_OK) return 0;
    char abs[1400], name[256];
    app_path(a, p.path, abs, sizeof abs);
    tape_name(a, p.tape_id, name, sizeof name);
    int64_t frames = 0;
    int cut = 0, gone = 0;
    int kind = tc_path_kind(abs);
    if (!next && lib_reopened(a->lib)) {        /* a saved side open in Review again: its file was whole, and stays */
        gone = kind != TC_PATH_FILE;
        if (gone) lib_pending_clear(a->lib);
        lib_pending_free(&p);
        if (frames_out) *frames_out = 0;
        return gone;
    }
    int rc = kind == TC_PATH_FILE ? wav_repair(abs, &frames, &cut) : TC_E_IO;
    if (rc == TC_E_FORMAT) {            /* shorter than a header: made, nothing in it yet */
        FILE *f = tc_fopen(abs, "rb");
        long size = -1;
        if (f) { fseek(f, 0, SEEK_END); size = ftell(f); fclose(f); }
        if (size >= 0 && size < 44) { rc = TC_OK; frames = 0; }
    }
    if (kind != TC_PATH_FILE) {
        said(r, "the recording of %s side %c was not found", name, p.side);
        gone = 1;
    } else if (rc == TC_OK && frames == 0) {
        tc_remove(abs);
        char dir[1400];
        snprintf(dir, sizeof dir, "%s", abs);
        char *sl = strrchr(dir, '/');
        if (sl) { *sl = 0; if (tc_dir_empty(dir)) tc_rmdir(dir); }
        said(r, "%s side %c: nothing had been recorded yet", name, p.side);
        gone = 1;
    } else if (rc == TC_OK && cut) {
        char len[32];
        fmt_mmss(len, sizeof len, p.sample_rate > 0 ? (double)frames / p.sample_rate : 0);
        said(r, "%s side %c: %s recovered, waiting in Review", name, p.side, len);
    } else if (rc != TC_OK && rc != TC_E_FORMAT) {
        said(r, "the recording of %s side %c could not be repaired (%s)", name, p.side, tc_strerror(rc));
    }
    if (gone) {
        if (next) lib_pending_clear_next(a->lib);
        else lib_pending_clear(a->lib);
    }
    if (frames_out) *frames_out = gone ? 0 : frames;
    lib_pending_free(&p);
    return gone;
}

static void damaged(app *a, struct rcv *r, const char *msg)
{
    libcare_usage u;
    char when[64] = "";
    int have = libcare_usage_of(a->root, &u) == 0 && u.backups > 0;
    if (have) fmt_date(when, sizeof when, u.newest_backup);
    char text[2400];
    if (have)
        snprintf(text, sizeof text, "The library database tapes.db is damaged (%s). Tapes did not try to repair it. "
                 "Backups of it are in %s/" LIBCARE_DIR ", the newest from %s: quit Tapes, keep a copy of the whole "
                 "folder, then put that backup in place of tapes.db (the user guide: If the computer stops suddenly).",
                 msg, a->root, when);
    else
        snprintf(text, sizeof text, "The library database tapes.db is damaged (%s). Tapes did not try to repair it, "
                 "and there is no backup of it in %s/" LIBCARE_DIR ". Quit Tapes and keep a copy of the whole folder "
                 "before anything else (the user guide: If the computer stops suddenly).", msg, a->root);
    fprintf(stderr, "tapes: %s\n", text);
    if (a->win) SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Tapes: the library is damaged", text, a->win);
    said(r, "THE LIBRARY DATABASE IS DAMAGED, see the backups in %s", LIBCARE_DIR);
}

/* Review's previews (<side>-preview-N.wav): no row ever names one, and the side waiting makes them
 * again when asked. Left by the stop in a tape's folder, they go. */
typedef struct { char dir[2048]; int n; } prev_walk;

static int prev_entry(void *ud, const char *name, int is_dir, long long size, long long mtime)
{
    prev_walk *w = ud;
    (void)size;
    (void)mtime;
    size_t n = strlen(name);
    char p[2048];
    snprintf(p, sizeof p, "%.1200s/%.800s", w->dir, name);
    if (is_dir && !strncmp(name, "tape-", 5)) {
        prev_walk in;
        snprintf(in.dir, sizeof in.dir, "%s", p);
        in.n = 0;
        tc_dir_list(in.dir, prev_entry, &in);
        w->n += in.n;
    } else if (!is_dir && strstr(name, "-preview-") && n > 4 && !strcmp(name + n - 4, ".wav") && tc_remove(p) == 0) {
        w->n++;
    }
    return 0;
}

/* A recording no row names (its pending row lost to a power cut right after it began): kept, never
 * removed; the newest becomes the side waiting when none waits. Not a WAV left after its side was
 * saved in another format (a side names the same name with another extension). */
typedef struct { app *a; char dir[300], best[900]; long long mtime; int found, others; } orphan_walk;

static int orphan_file(void *ud, const char *name, int is_dir, long long size, long long mtime)
{
    orphan_walk *w = ud;
    size_t n = strlen(name), e = strlen("-original.wav");
    if (is_dir || size <= 44 || n <= e || strcmp(name + n - e, "-original.wav") || strncmp(name, "side-", 5)) return 0;
    char rel[900];
    snprintf(rel, sizeof rel, "%.200s/%.600s", w->dir, name);
    if (lib_named(w->a->lib, rel) != 0) return 0;
    char like[900];
    snprintf(like, sizeof like, "%.*s.flac", (int)(strlen(rel) - 4), rel);
    if (lib_named(w->a->lib, like) != 0) return 0;  /* saved as FLAC, its WAV not removed */
    for (int c = 0; c < store_count(); c++) {
        snprintf(like, sizeof like, "%.*s%s", (int)(strlen(rel) - 4), rel, store_codec_at(c)->ext);
        if (store_codec_at(c)->format != AF_WAV && lib_named(w->a->lib, like) != 0) return 0;
    }
    w->others++;
    if (!w->found || mtime > w->mtime) {
        snprintf(w->best, sizeof w->best, "%s", rel);
        w->mtime = mtime;
        w->found = 1;
    }
    return 0;
}

static int orphan_dir(void *ud, const char *name, int is_dir, long long size, long long mtime)
{
    orphan_walk *w = ud;
    (void)size;
    (void)mtime;
    if (!is_dir || strncmp(name, "tape-", 5)) return 0;
    char abs[1400];
    snprintf(w->dir, sizeof w->dir, "audio/%.200s", name);
    snprintf(abs, sizeof abs, "%.1000s/%s", w->a->root, w->dir);
    tc_dir_list(abs, orphan_file, w);
    return 0;
}

static void adopt_orphans(app *a, struct rcv *r)
{
    orphan_walk w;
    memset(&w, 0, sizeof w);
    w.a = a;
    char audio[1200];
    snprintf(audio, sizeof audio, "%s/audio", a->root);
    tc_dir_list(audio, orphan_dir, &w);
    if (!w.found) return;
    const char *rel = w.best, *base = strrchr(rel, '/');
    long long tape = 0;
    char side = 'A';
    if (sscanf(rel, "audio/tape-%lld/", &tape) != 1 || !base || strncmp(base + 1, "side-", 5)) return;
    side = base[6] == 'B' ? 'B' : 'A';
    lib_pending cur;
    int waiting = lib_pending_get(a->lib, &cur) == TC_OK;
    if (waiting) lib_pending_free(&cur);
    char name[256], abs[1400];
    tape_name(a, tape, name, sizeof name);
    app_path(a, rel, abs, sizeof abs);
    int64_t frames = 0;
    int cut = 0;
    wav_info info;
    if (waiting || wav_repair(abs, &frames, &cut) != TC_OK || wav_probe(abs, &info) != TC_OK || !strcmp(name, "the tape")) {
        said(r, "%d recording%s not in the library %s kept in %s/audio (import %s again)", w.others,
             w.others == 1 ? "" : "s", w.others == 1 ? "is" : "are", a->root, w.others == 1 ? "it" : "them");
        return;
    }
    lib_pending p = { tape, side, 2.4, (char *)rel, info.sample_rate, 0 };
    if (lib_pending_set(a->lib, &p) == TC_OK) {
        char len[32];
        fmt_mmss(len, sizeof len, info.sample_rate > 0 ? (double)frames / info.sample_rate : 0);
        said(r, "a recording of %s side %c the library had lost (%s) is found, waiting in Review", name, side, len);
        if (w.others > 1) said(r, "%d more such recordings are kept in %s/audio", w.others - 1, a->root);
    }
}

static void recover(app *a, struct rcv *r)
{
    char msg[300];
    if (lib_quick_check(a->lib, msg, sizeof msg) == 0) damaged(a, r, msg);
    const char *act = r->was_doing;
    int rec = !strncmp(act, "rec ", 4), imp = !strncmp(act, "import ", 7);
    int64_t frames = 0;
    int b_gone = check_side(a, r, 1, NULL);
    int a_gone = check_side(a, r, 0, &frames);
    if (rec && act_num(act, "copy=") && act_num(act, "autorev=") && strstr(act, "side=A") && !a_gone)
        said(r, "side B was not copied yet");
    if ((rec || imp) && (a_gone || b_gone || imp)) drop_made_tape(a, act_num(act, "made="));
    if (imp) said(r, "import the file again (nothing of it was kept)");
    prev_walk pw;
    snprintf(pw.dir, sizeof pw.dir, "%s/audio", a->root);
    pw.n = 0;
    tc_dir_list(pw.dir, prev_entry, &pw);
    int swept = 0;
    lib_sweep(a->lib, &swept);          /* first: what a Save or an import left is not a lost recording */
    r->swept = swept;
    adopt_orphans(a, r);
    /* the Review work on the side now waiting */
    lib_pending p;
    if (lib_pending_get(a->lib, &p) == TC_OK) {
        char *text = NULL;
        if (!frames) {
            char abs[1400];
            app_path(a, p.path, abs, sizeof abs);
            wav_info info;
            wav_reader *rd;
            if (wav_reader_open(abs, &rd, &info) == TC_OK) { frames = info.frames; wav_reader_close(rd); }
        }
        if (lib_draft_get(a->lib, p.path, frames, &text) == TC_OK) {
            r->restore_review = 1;
            said(r, "your unsaved work in Review is restored");
        }
        free(text);
        lib_pending_free(&p);
    }
}

int rcv_open(app *a)
{
    struct rcv *r = calloc(1, sizeof *r);
    if (!r) return -1;
    a->rcv = r;
    snprintf(r->root, sizeof r->root, "%s", a->root);
    snprintf(r->marker, sizeof r->marker, "%s/" MARKER "%ld", a->root, (long)getpid());
    char prev[800];
    r->hold = tc_hold_take(r->marker, prev, sizeof prev);
    if (!r->hold) {                     /* the name is held (another system's process sharing the folder) */
        snprintf(r->marker, sizeof r->marker, "%s/" MARKER "%ld-%llu", a->root, (long)getpid(),
                 (unsigned long long)SDL_GetTicksNS());
        r->hold = tc_hold_take(r->marker, prev, sizeof prev);
    }
    if (r->hold && prev[0]) {           /* a dead run of the same number (after a restart of the computer) */
        r->unclean = 1;
        const char *line = strchr(prev, '\n');
        if (line && line[1]) {
            snprintf(r->was_doing, sizeof r->was_doing, "%s", line + 1);
            char *nl = strchr(r->was_doing, '\n');
            if (nl) *nl = 0;
        }
    }
    snprintf(r->head, sizeof r->head, "Tapes %s is using this library (process %ld, since %lld). It removes this "
             "file when it quits.", TAPES_VERSION, (long)getpid(), (long long)time(NULL));
    marker_write(r, NULL);
    tc_fsync_parent(r->marker);         /* after a power cut it must still be there to be found */

    scan_walk w = { r, a->root, 0 };
    tc_dir_list(a->root, scan_entry, &w);
    r->alone = r->hold && w.others == 0;
    if (r->alone) {
        if (r->unclean) recover(a, r);
        else {
            lib_draft_clear(a->lib);    /* a run that ended normally left nothing to restore */
            lib_tr_clear(a->lib);
        }
        int n = 0;
        lib_sweep(a->lib, &n);
        n += r->swept;
        int b = libcare_clean(a->root);
        if (r->unclean && n + (b > 0 ? b : 0) > 0)
            said(r, "%d unfinished file%s removed", n + (b > 0 ? b : 0), n + b == 1 ? "" : "s");
        for (int i = 0; i < r->n_stale; i++) tc_remove(r->stale[i]);
    } else {
        r->unclean = 0;                 /* another Tapes has it: nothing of its is touched */
    }

    r->sem = SDL_CreateSemaphore(0);
    r->th = r->sem ? SDL_CreateThread(syncer_main, "libsync", r) : NULL;
    r->asked = lib_changes(a->lib);
    if (!r->th) {
        SDL_DestroySemaphore(r->sem);
        r->sem = NULL;
    } else if (r->unclean) {
        SDL_SignalSemaphore(r->sem);    /* what was put right, on the disk now */
    }
    return 0;
}

void rcv_ready(app *a)
{
    struct rcv *r = R(a);
    if (!r || !r->unclean) return;
    int64_t *ids = NULL;
    size_t n = 0;
    if (lib_tr_wanted(a->lib, &ids, &n) == TC_OK && n) {
        size_t queued = 0;
        for (size_t i = 0; i < n; i++) queued += app_transcribe(a, ids[i]) == 0;
        if (queued) said(r, "speech to text started again for %zu note%s", queued, queued == 1 ? "" : "s");
        if (queued < n)
            said(r, "%zu note%s still without text (Transcribe in the Library)", n - queued, n - queued == 1 ? "" : "s");
        if (!queued) lib_tr_clear(a->lib);
    }
    free(ids);
    const char *act = r->was_doing;
    const char *while_ = !strncmp(act, "rec ", 4) ? (strstr(act, "copy=1") ? " while copying a tape with the dock"
                                                                          : " while recording")
                       : !strncmp(act, "import ", 7) ? " while importing" : "";
    char text[sizeof a->notice];
    snprintf(text, sizeof text, "Tapes closed unexpectedly%s%s%s", while_, r->said[0] ? ": " : "",
             r->said[0] ? r->said : "");
    fprintf(stderr, "tapes: %s\n", text);
    snprintf(r->told, sizeof r->told, "%s", text);
    app_notice(a, strstr(r->said, "DAMAGED") ? K_RED : K_ORANGE, 60000, "%s", text);
}

void rcv_close(app *a, int clean)
{
    struct rcv *r = R(a);
    if (!r) return;
    if (r->th) {
        SDL_SetAtomicInt(&r->quit, 1);
        SDL_SignalSemaphore(r->sem);
        SDL_WaitThread(r->th, NULL);
    }
    SDL_DestroySemaphore(r->sem);
    if (clean && a->lib && r->hold && !others_running(a)) {
        lib_draft_clear(a->lib);        /* a normal quit: as before, the side waits, its edits do not */
        lib_tr_clear(a->lib);           /* and speech to text was cancelled */
        lib_sweep(a->lib, NULL);
    }
    tc_hold_release(r->hold, clean);
    free(r);
    a->rcv = NULL;
}
