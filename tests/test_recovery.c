/* After an unexpected stop. Each case runs the app in a child process that does the work and is
 * killed (SIGKILL: nothing flushed, nothing closed) at a chosen moment, by itself, by the test, or at
 * a crash point inside the app (TAPES_CRASH_AT, recovery.h); another child then starts the app on
 * the same library and checks what it finds and what it says:
 *   (a) a recording: running (the header 5 s or 30 s behind), paused, waiting for sound (nothing
 *       recorded), in the silence before the auto-stop;
 *   (b) Copy whole tape with the fake dock and auto reverse: side A kept, side B cut off; and cut
 *       off on side A (side B not copied);
 *   (c) the work in Review not saved: titles, a title being typed, Keep / Drop, the clean preset,
 *       the zoom; a normal quit keeps the old behaviour (the side waits, its edits do not);
 *   (d) Save cut off while the notes are made, with the files made and the library not told, and
 *       after its commit with the WAV not removed yet (FLAC): never a duplicate, a note without its
 *       file, a file without its note, or the original gone before the library names the new one;
 *   (e) a title edited (on the disk of tapes.db itself after the background sync, without the WAL)
 *       and a note deleted with its files not removed yet;
 *   (f) speech to text queued: asked again at the next start;
 *   (g) an import cut off halfway, an export cut off before its file got its name, the leftovers
 *       of a backup cut short;
 *   and a second Tapes on the same library while the first records: nothing of the first's is
 *   touched, and the first, killed, is recovered by the next start. Also: with nothing changed, no
 *   writes and no syncs while idle. POSIX (fork, kill). */
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include <SDL3/SDL.h>

#include "app.h"
#include "common.h"
#include "library_screen.h"
#include "record_screen.h"
#include "recovery.h"
#include "review_screen.h"
#include "tcfile.h"
#include "testdir.h"
#include "testutil.h"
#include "wav.h"

#define ROOT "lib"
#define SETTINGS "settings.txt"
#define WAIT_MS 60000
#define SR 16000

static app A;
static int64_t g_tape;
static char g_side_rel[256], g_cwd[900];
static const char *g_model;             /* start_app: --model */
static int g_fake_dock;

/* ---- files ---- */

static SDL_EnumerationResult SDLCALL rm_entry(void *ud, const char *dir, const char *name);

static void rm_tree(const char *path)
{
    SDL_PathInfo info;
    if (!SDL_GetPathInfo(path, &info)) return;
    if (info.type == SDL_PATHTYPE_DIRECTORY) SDL_EnumerateDirectory(path, rm_entry, NULL);
    SDL_RemovePath(path);
}

static SDL_EnumerationResult SDLCALL rm_entry(void *ud, const char *dir, const char *name)
{
    (void)ud;
    char p[1200];
    snprintf(p, sizeof p, "%s%s", dir, name);
    rm_tree(p);
    return SDL_ENUM_CONTINUE;
}

static int exists(const char *path) { return tc_path_kind(path) != TC_PATH_NONE; }

static int64_t file_size(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fclose(f);
    return n;
}

static uint32_t header_data(const char *path)       /* what the WAV header says the data is */
{
    unsigned char h[44] = { 0 };
    FILE *f = fopen(path, "rb");
    if (f) {
        if (fread(h, 1, 44, f) != 44) memset(h, 0, sizeof h);
        fclose(f);
    }
    return (uint32_t)h[40] | (uint32_t)h[41] << 8 | (uint32_t)h[42] << 16 | (uint32_t)h[43] << 24;
}

static int64_t frames_of(const char *path)
{
    wav_reader *r;
    wav_info info;
    if (wav_reader_open(path, &r, &info) != TC_OK) return -1;
    wav_reader_close(r);
    return info.frames;
}

typedef struct { const char *has; int n; char last[300]; } count_walk;

static int count_entry(void *ud, const char *name, int is_dir, long long size, long long mtime)
{
    count_walk *c = ud;
    (void)size;
    (void)mtime;
    if (!is_dir && (!c->has || strstr(name, c->has))) {
        c->n++;
        snprintf(c->last, sizeof c->last, "%s", name);
    }
    return 0;
}

/* Files in dir whose name has `has` (NULL: all). */
static int count_files(const char *dir, const char *has)
{
    count_walk c = { has, 0, "" };
    tc_dir_list(dir, count_entry, &c);
    return c.n;
}

static int markers(void) { return count_files(ROOT, ".tapes-running-"); }

/* A side of three 12 s notes with 6 s of hiss between them, as the pending side of tape g_tape. */
static void add_voice(float *x, int sr, double t0, double t1, double amp)
{
    double t = t0, ph = 0;
    while (t < t1) {
        double syl = 0.15 + 0.15 * (lcg_noise() * 0.5 + 0.5);
        if (t + syl > t1) break;
        int64_t a = (int64_t)(t * sr), b = (int64_t)((t + syl) * sr);
        double f0 = 140 + 30 * lcg_noise();
        for (int64_t i = a; i < b; i++) {
            double e = sin(TPI * (double)(i - a) / (double)(b - a));
            ph += 2 * TPI * f0 / sr;
            double v = 0;
            for (int h = 1; h <= 8; h++) v += sin(h * ph) / h;
            x[i] += (float)(amp * e * v / 2);
        }
        t += syl + 0.05 + 0.1 * (lcg_noise() * 0.5 + 0.5);
    }
}

static void write_side(const char *path)
{
    int64_t n = 52 * SR;
    float *x = calloc((size_t)n, sizeof *x);
    add_noise(x, 0, n, -60);
    for (int k = 0; k < 3; k++) add_voice(x, SR, 2 + 18 * k, 14 + 18 * k, 0.3);
    CHECK(wav_write(path, x, n, SR) == TC_OK);
    free(x);
}

/* A fresh library with one tape (and, with pending, its side A waiting in Review). */
static void fresh(int pending)
{
    rm_tree(ROOT);
    rm_tree(SETTINGS);
    lib *l;
    CHECK(lib_open(ROOT, &l) == TC_OK);
    CHECK(lib_tape_create(l, "Tape 03", "MC-60", &g_tape) == TC_OK);
    g_side_rel[0] = 0;
    if (pending) {
        char dir[300], abs[600];
        snprintf(dir, sizeof dir, ROOT "/audio/tape-%lld", (long long)g_tape);
        CHECK(tc_mkdir(dir) == 0);
        snprintf(g_side_rel, sizeof g_side_rel, "audio/tape-%lld/side-A-20261224-100000-original.wav", (long long)g_tape);
        snprintf(abs, sizeof abs, ROOT "/%s", g_side_rel);
        write_side(abs);
        lib_pending p = { g_tape, 'A', 2.4, g_side_rel, SR, 0 };
        CHECK(lib_pending_set(l, &p) == TC_OK);
    }
    lib_close(l);
}

/* ---- the app ---- */

static void start_app(void)
{
    app_options o;
    memset(&o, 0, sizeof o);
    o.library = ROOT;
    o.settings_path = SETTINGS;
    o.headless = 1;
    o.width = 1440;
    o.height = 900;
    o.scale = 1;
    o.save_settings = 1;
    o.virtual_input = 1;
    o.model = g_model;
    o.fake_dock = g_fake_dock;
    if (app_init(&A, &o) != 0) {
        puts("app_init failed");
        _exit(100);
    }
}

static void step(void) { app_step(&A, 0); }

static void push(SDL_Event *e)
{
    SDL_PushEvent(e);
    step();
}

static void key(SDL_Keycode k)
{
    SDL_Event e;
    SDL_zero(e);
    e.type = SDL_EVENT_KEY_DOWN;
    e.key.key = k;
    e.key.down = true;
    push(&e);
}

static void text(const char *utf8)
{
    SDL_Event e;
    SDL_zero(e);
    e.type = SDL_EVENT_TEXT_INPUT;
    e.text.text = utf8;
    push(&e);
}

static int click(int id, int arg)
{
    for (int i = A.ui.n_hits - 1; i >= 0; i--) {
        const ui_hitbox *h = &A.ui.hits[i];
        if (h->id != id || h->arg != arg) continue;
        SDL_Event e;
        SDL_zero(e);
        e.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
        e.button.button = SDL_BUTTON_LEFT;
        e.button.down = true;
        e.button.clicks = 1;
        e.button.x = h->x + h->w / 2;
        e.button.y = h->y + h->h / 2;
        push(&e);
        e.type = SDL_EVENT_MOUSE_BUTTON_UP;
        e.button.down = false;
        push(&e);
        return 1;
    }
    printf("no hit box %d/%d on screen\n", id, arg);
    g_failures++;
    return 0;
}

static void pump(int ms)
{
    Uint64 end = SDL_GetTicks() + (Uint64)ms;
    while (SDL_GetTicks() < end) app_step(&A, 10);
}

static int wait_for(int (*cond)(void), int ms)
{
    Uint64 end = SDL_GetTicks() + (Uint64)ms;
    for (int after = 0; SDL_GetTicks() < end || after++ < 3;) {
        if (cond()) return 1;
        app_step(&A, 10);
    }
    return cond();
}

static int ready(void) { return review_ready(&A) && !review_working(&A); }
static int settled(void) { return !review_working(&A) && !app_busy(&A); }
static const char *notice(void) { const char *n = app_notice_text(&A); return n ? n : ""; }

static void feed_db(double secs, double db)
{
    int64_t n = (int64_t)(secs * REC_RATE);
    float *x = calloc((size_t)n, sizeof *x);
    add_noise(x, 0, n, db);
    for (int64_t at = 0; at < n; at += 4800) {
        recorder_feed(A.rec, x + at, n - at < 4800 ? n - at : 4800);
        while (recorder_backlog(A.rec) > REC_BLOCK) SDL_Delay(1);
    }
    free(x);
    step();
}

/* The end of a child: killed as a power cut or a crash would end it (nothing flushed or closed). What
 * it found wrong before is told first (a file the parent reads: it has no exit status to say it). */
static void tell_failures(void)
{
    if (!g_failures) return;
    FILE *f = fopen("killed-failures", "a");
    if (f) { fprintf(f, "%d\n", g_failures); fclose(f); }
    g_failures = 0;
}

static void die(void)
{
    tell_failures();
    fflush(stdout);
    raise(SIGKILL);
}

/* ---- the children ---- */

typedef void (*phase_fn)(void);

/* fn in a child that must end killed (by itself or at crash point crash_at): 1 if it was. */
static int run_killed(phase_fn fn, const char *crash_at)
{
    fflush(stdout);
    pid_t pid = fork();
    if (pid == 0) {
        g_failures = 0;
        if (crash_at) setenv("TAPES_CRASH_AT", crash_at, 1);
        fn();
        printf("the child was not killed (%s)\n", crash_at ? crash_at : "-");
        fflush(stdout);
        _exit(3);
    }
    int st = 0;
    waitpid(pid, &st, 0);
    int ok = WIFSIGNALED(st) && WTERMSIG(st) == SIGKILL;
    if (!ok) printf("child: status %d\n", st);
    FILE *f = fopen("killed-failures", "r");
    int n;
    while (f && fscanf(f, "%d", &n) == 1) g_failures += n;
    if (f) fclose(f);
    remove("killed-failures");
    return ok;
}

/* fn in a child (the app started anew); its failures count here. */
static void run_check(phase_fn fn)
{
    fflush(stdout);
    pid_t pid = fork();
    if (pid == 0) {
        g_failures = 0;                 /* its own, added here once it ends */
        unsetenv("TAPES_CRASH_AT");
        fn();
        fflush(stdout);
        _exit(g_failures > 200 ? 200 : g_failures);
    }
    int st = 0;
    waitpid(pid, &st, 0);
    if (!WIFEXITED(st)) {
        printf("FAIL: the checking child died (status %d)\n", st);
        g_failures++;
    } else {
        g_failures += WEXITSTATUS(st);
    }
}

/* The pending side's file (and the side behind it), as the library has them. */
static int pending_file(int next, char *abs, size_t cap)
{
    lib *l;
    lib_pending p;
    abs[0] = 0;
    if (lib_open(ROOT, &l) != TC_OK) return 0;
    int ok = (next ? lib_pending_get_next(l, &p) : lib_pending_get(l, &p)) == TC_OK;
    if (ok) {
        snprintf(abs, cap, ROOT "/%s", p.path);
        lib_pending_free(&p);
    }
    lib_close(l);
    return ok;
}

/* ---- (a) recordings ---- */

static void rec_running(void)
{
    start_app();
    record_select(&A, g_tape, 'A', 2.4);
    app_set_tab(&A, TAB_RECORD);
    step();
    CHECK(record_start(&A) == 0);
    record_feed_demo(&A, 35);           /* the header was brought up to date at 30 s */
    pump(100);
    die();
}


static void rec_running_check(void)
{
    char abs[700];
    CHECK(pending_file(0, abs, sizeof abs));
    /* before the start: the header behind the data (it was written at 30 s) */
    int64_t size = file_size(abs);
    CHECK(size > 44 + 34 * REC_RATE * 3 && header_data(abs) < (uint32_t)(size - 44));
    CHECK(markers() == 1);              /* the dead run's */
    start_app();
    CHECK(rcv_unclean(&A));
    printf("notice: %s\n", notice());
    CHECK(strstr(notice(), "Tapes closed unexpectedly while recording") &&
          (strstr(notice(), "Tape 03 side A: 00:35 recovered, waiting in Review") ||
           strstr(notice(), "Tape 03 side A: 00:34 recovered, waiting in Review")));
    int64_t n = frames_of(abs), sz = file_size(abs);
    CHECK(n >= (int64_t)(34.9 * REC_RATE) && n <= 35 * REC_RATE);   /* at most a stdio buffer lost */
    CHECK(header_data(abs) == (uint32_t)(n * 3) && sz == 44 + n * 3 + ((n * 3) & 1));
    CHECK(A.has_pending && markers() == 1);     /* this run's own */
    app_set_tab(&A, TAB_REVIEW);
    CHECK(wait_for(ready, WAIT_MS) && review_side_frames(&A) == n && review_note_count(&A) >= 1);
    app_shutdown(&A);
    CHECK(markers() == 0);              /* a normal quit takes it away */
}

static void rec_paused(void)
{
    start_app();
    record_select(&A, g_tape, 'A', 2.4);
    app_set_tab(&A, TAB_RECORD);
    step();
    CHECK(record_start(&A) == 0);
    record_feed_demo(&A, 6);
    recorder_pause(A.rec, 1);
    feed_db(3, -30);                    /* paused: not recorded */
    pump(100);
    die();
}

static void rec_paused_check(void)
{
    char abs[700];
    CHECK(pending_file(0, abs, sizeof abs));
    CHECK(header_data(abs) == 0);       /* never patched: under 30 s */
    start_app();
    printf("notice: %s\n", notice());
    CHECK(strstr(notice(), "Tape 03 side A: 00:06 recovered"));
    int64_t n = frames_of(abs);
    CHECK(n >= (int64_t)(5.9 * REC_RATE) && n <= 6 * REC_RATE && header_data(abs) == (uint32_t)(n * 3));
    app_shutdown(&A);
}

static void rec_waiting(void)
{
    start_app();
    record_select(&A, 0, 'A', 2.4);     /* a new tape: made for this recording */
    A.set.rec_wait = 1;
    app_set_tab(&A, TAB_RECORD);
    step();
    CHECK(record_start(&A) == 0);
    feed_db(3, -90);                    /* no sound: nothing recorded yet */
    pump(100);
    die();
}

static void rec_waiting_check(void)
{
    char abs[700];
    CHECK(pending_file(0, abs, sizeof abs));
    CHECK(exists(abs) && file_size(abs) == 44);
    start_app();
    printf("notice: %s\n", notice());
    CHECK(strstr(notice(), "side A: nothing had been recorded yet"));
    CHECK(!A.has_pending && !exists(abs));
    lib_tape *t;
    size_t n = 0;
    CHECK(lib_tapes_list(A.lib, &t, &n) == TC_OK);
    CHECK(n == 1);                      /* the tape made for it went; Tape 03 stays */
    lib_tapes_free(t, n);
    app_shutdown(&A);
}

static void rec_autostop(void)
{
    start_app();
    record_select(&A, g_tape, 'B', 2.4);
    app_set_tab(&A, TAB_RECORD);
    step();
    CHECK(record_start(&A) == 0);
    record_feed_demo(&A, 8);
    feed_db(12, -90);                   /* the silence the auto-stop counts (30 s) */
    rec_status rs;
    recorder_status(A.rec, &rs);
    CHECK(rs.state == REC_RECORDING && rs.heard && rs.silent > 10 * REC_RATE);
    pump(100);
    die();
}

static void rec_autostop_check(void)
{
    char abs[700];
    CHECK(pending_file(0, abs, sizeof abs));
    start_app();
    printf("notice: %s\n", notice());
    CHECK(strstr(notice(), "Tape 03 side B: 00:19 recovered") || strstr(notice(), "Tape 03 side B: 00:20 recovered"));
    int64_t n = frames_of(abs);
    CHECK(n >= (int64_t)(19.9 * REC_RATE) && n <= 20 * REC_RATE);
    app_shutdown(&A);
}

/* ---- (b) Copy whole tape ---- */

static int connected(void)
{
    dock_status st;
    if (!A.dock) return 0;
    dock_get(A.dock, &st);
    return st.connected && st.pressed_known;
}
static int copying(void) { return record_dock_copy_state(&A) == CT_COPYING; }
static int armed(void) { return recorder_backlog(A.rec) == 0 && lib_pending_has_next(A.lib); }

static void copy_start(void)
{
    g_fake_dock = 1;
    start_app();
    g_fake_dock = 0;
    app_set_tab(&A, TAB_DOCK);
    CHECK(wait_for(connected, 5000));
    record_select(&A, g_tape, 'A', 2.4);
    pump(100);
    record_dock_switch(&A, RSW_REMOTE, 1);
    record_dock_switch(&A, RSW_SPEED, 0);
    record_dock_switch(&A, RSW_AUTOREV, 1);
    record_dock_copy_turn(&A, 2000);
    CHECK(record_dock_set_counter(&A, 2) == 0);         /* a rewind of 1.2 s */
    CHECK(record_dock_action(&A, "copy") == 0);
    CHECK(wait_for(copying, 20000));
}

static void copy_side_b(void)
{
    copy_start();
    feed_db(4, -40);                    /* side A */
    feed_db(5, -90);                    /* the turn */
    pump(300);
    CHECK(wait_for(armed, 5000));
    feed_db(4, -40);                    /* side B, cut off */
    pump(100);
    die();
}

static void copy_side_b_check(void)
{
    char a_abs[700], b_abs[700];
    CHECK(pending_file(0, a_abs, sizeof a_abs) && pending_file(1, b_abs, sizeof b_abs));
    CHECK(strstr(a_abs, "side-A-") && strstr(b_abs, "side-B-"));
    int64_t a_size = file_size(a_abs);
    CHECK(header_data(a_abs) == (uint32_t)(a_size - 44 - ((a_size - 44) & 1)));   /* side A was closed whole */
    CHECK(header_data(b_abs) == 0);
    start_app();
    printf("notice: %s\n", notice());
    CHECK(strstr(notice(), "while copying a tape with the dock") && strstr(notice(), "Tape 03 side B: 00:04 recovered"));
    CHECK(!strstr(notice(), "side A"));                 /* whole: nothing to say about it */
    CHECK(A.has_pending && A.pending.side == 'A' && lib_pending_has_next(A.lib));
    int64_t nb = frames_of(b_abs);
    CHECK(nb >= 4 * REC_RATE && nb <= 5 * REC_RATE && header_data(b_abs) == (uint32_t)(nb * 3));
    app_shutdown(&A);
}

static void copy_side_a(void)
{
    copy_start();
    feed_db(3, -40);                    /* side A, cut off before the turn */
    pump(100);
    die();
}

static void copy_side_a_check(void)
{
    start_app();
    printf("notice: %s\n", notice());
    CHECK(strstr(notice(), "while copying a tape with the dock") && strstr(notice(), "Tape 03 side A: 00:0") &&
          strstr(notice(), "recovered, waiting in Review; side B was not copied yet"));
    CHECK(A.has_pending && A.pending.side == 'A' && !lib_pending_has_next(A.lib));
    CHECK(record_dock_copy_state(&A) == CT_IDLE);
    app_shutdown(&A);
}

/* ---- (c) Review's work not saved ---- */

static void review_edit(void)
{
    start_app();
    app_set_tab(&A, TAB_REVIEW);
    CHECK(wait_for(ready, WAIT_MS) && review_note_count(&A) == 3);
    review_select(&A, 0);
    step();
    key(SDLK_E);
    text("Grandma");
    key(SDLK_RETURN);
    click(VH_KEEP, 1);                  /* the second note dropped */
    click(VH_PRESET, CLEAN_PRESET_STRONG);
    key(SDLK_EQUALS);                   /* zoomed in */
    review_select(&A, 2);
    step();
    key(SDLK_E);
    text("Letter to mum");              /* being typed, not committed */
    CHECK(wait_for(settled, WAIT_MS));
    pump(1800);                         /* the knobs, the view and the title typed: written after 1.5 s */
}

static void review_edit_killed(void)
{
    review_edit();
    die();
}

static void review_edit_check(void)
{
    start_app();
    CHECK(rcv_restore_review(&A));
    printf("notice: %s\n", notice());
    CHECK(strstr(notice(), "your unsaved work in Review is restored"));
    app_set_tab(&A, TAB_REVIEW);
    CHECK(wait_for(ready, WAIT_MS) && review_note_count(&A) == 3);
    const rv_note *n0 = review_note(&A, 0), *n1 = review_note(&A, 1), *n2 = review_note(&A, 2);
    CHECK(n0 && n0->title && !strcmp(n0->title, "Grandma") && n0->keep);
    CHECK(n1 && !n1->keep && !n1->title);
    CHECK(n2 && n2->title && !strcmp(n2->title, "Letter to mum") && n2->keep);
    CHECK(review_clean_preset(&A) == CLEAN_PRESET_STRONG);
    CHECK(review_zoom(&A) == 2 && review_selected(&A) == 2);
    printf("review: %s\n", review_message(&A));
    CHECK(strstr(review_message(&A), "restored after an unexpected stop"));
    app_shutdown(&A);
}

static void review_edit_quit(void)
{
    review_edit();
    app_shutdown(&A);                   /* a normal quit */
    _exit(0);
}

static void review_quit_check(void)
{
    start_app();
    CHECK(!rcv_unclean(&A) && !rcv_restore_review(&A) && !strstr(notice(), "unexpectedly"));
    app_set_tab(&A, TAB_REVIEW);
    CHECK(wait_for(ready, WAIT_MS) && review_note_count(&A) == 3);
    CHECK(!review_note(&A, 0)->title && review_note(&A, 1)->keep);     /* as before: the edits do not wait */
    app_shutdown(&A);
}

/* ---- (d) Save cut off ---- */

static int g_flac;

static void save_killed(void)
{
    start_app();
    if (g_flac) app_set_save_format(&A, AF_FLAC);
    app_set_tab(&A, TAB_REVIEW);
    CHECK(wait_for(ready, WAIT_MS) && review_note_count(&A) == 3);
    click(VH_PRESET, CLEAN_PRESET_LIGHT);       /* cleaned copies are made */
    review_select(&A, 0);
    step();
    key(SDLK_E);
    text("First");
    key(SDLK_RETURN);
    CHECK(wait_for(settled, WAIT_MS));
    tell_failures();                    /* killed inside the app from here on */
    click(VH_SAVE, 0);
    pump(WAIT_MS);                      /* killed at the crash point long before */
}

static char g_point[32];

static void save_check(void)
{
    char dir[300];
    snprintf(dir, sizeof dir, ROOT "/audio/tape-%lld", (long long)g_tape);
    printf("after %s: %d files (%d notes, %d FLAC)\n", g_point, count_files(dir, NULL), count_files(dir, "-note-"),
           count_files(dir, ".flac"));
    start_app();
    printf("notice: %s\n", notice());
    lib_note *v = NULL;
    size_t n = 0;
    CHECK(lib_notes_all(A.lib, &v, &n) == TC_OK);
    int committed = !strcmp(g_point, "save-commit");
    if (!committed) {
        /* nothing saved: the side still waits, whole, and nothing it made is left */
        CHECK(n == 0 && A.has_pending);
        CHECK(count_files(dir, NULL) == 1);     /* previews too: no row ever names one */
        CHECK(count_files(dir, "-original.wav") == 1 && count_files(dir, "-note-") == 0 && count_files(dir, ".part") == 0);
        CHECK(strstr(notice(), "unfinished file") || count_files(dir, "-note-") == 0);
        /* saved again now: once, every note with its file */
        app_set_tab(&A, TAB_REVIEW);
        CHECK(wait_for(ready, WAIT_MS) && review_note_count(&A) == 3);
        CHECK(review_note(&A, 0)->title && !strcmp(review_note(&A, 0)->title, "First"));   /* its work came back */
        CHECK(review_clean_preset(&A) == CLEAN_PRESET_LIGHT);
        click(VH_SAVE, 0);
        CHECK(wait_for(settled, WAIT_MS));
        pump(200);
        lib_notes_free(v, n);
        CHECK(lib_notes_all(A.lib, &v, &n) == TC_OK);
    }
    /* saved once: three notes, each file there; the original as the library names it, and no other */
    CHECK(n == 3 && !A.has_pending);
    for (size_t i = 0; i < n; i++) {
        char abs[1300];
        CHECK(v[i].cleaned_path != NULL);
        if (v[i].cleaned_path) {
            app_path(&A, v[i].cleaned_path, abs, sizeof abs);
            CHECK(exists(abs));
        }
        app_path(&A, v[i].original_path, abs, sizeof abs);
        CHECK(exists(abs));
        CHECK(!g_flac || strstr(v[i].original_path, ".flac"));
    }
    if (n) CHECK(v[0].title && !strcmp(v[0].title, "First"));
    CHECK(count_files(dir, "-note-") == 3 && count_files(dir, ".part") == 0);
    CHECK(count_files(dir, "-original.") == 1);         /* the WAV went once the FLAC was named */
    CHECK(count_files(dir, NULL) == 4);
    lib_notes_free(v, n);
    app_shutdown(&A);
}

/* ---- (e) Library edits ---- */

static int64_t g_note[3];

static void library_prepare(void)
{
    fresh(1);
    lib *l;
    CHECK(lib_open(ROOT, &l) == TC_OK);
    lib_note_new nn[3];
    memset(nn, 0, sizeof nn);
    static char rel[3][300];
    for (int i = 0; i < 3; i++) {
        snprintf(rel[i], sizeof rel[i], "audio/tape-%lld/side-A-20261224-100000-note-%02d.wav", (long long)g_tape, i + 1);
        char abs[1200];
        snprintf(abs, sizeof abs, ROOT "/%s", rel[i]);
        float x[1600] = { 0 };
        add_noise(x, 0, 1600, -40);
        CHECK(wav_write(abs, x, 1600, SR) == TC_OK);
        nn[i].start_frame = (int64_t)(2 + 18 * i) * SR;
        nn[i].end_frame = nn[i].start_frame + 12 * SR;
        nn[i].cleaned_path = rel[i];
        nn[i].title = i == 0 ? "One" : i == 1 ? "Two" : "Three";
    }
    lib_side_new side;
    memset(&side, 0, sizeof side);
    side.tape_id = g_tape;
    side.side = 'A';
    side.speed_cms = 2.4;
    side.sample_rate = SR;
    side.frames = 52 * SR;
    side.original_path = g_side_rel;
    clean_settings_default(&side.clean);
    CHECK(lib_side_add_pending(l, &side, nn, 3, NULL, g_note) == TC_OK);
    lib_close(l);
}


/* What tapes.db alone says the note's title is (a copy of the file without its -wal beside it: what
 * the disk keeps of the library if the WAL is lost). */
static int title_in_db(int64_t id, const char *want)
{
    if (system("rm -rf dbcopy && mkdir dbcopy && cp " ROOT "/tapes.db dbcopy/tapes.db") != 0) return 0;
    lib *c;
    lib_note n;
    int ok = 0;
    if (lib_open("dbcopy", &c) != TC_OK) return 0;
    if (lib_note_get(c, id, &n) == TC_OK) {
        ok = !strcmp(n.title, want);
        lib_note_clear(&n);
    }
    lib_close(c);
    return ok;
}

static void library_edit(void)
{
    start_app();
    app_set_tab(&A, TAB_LIBRARY);
    pump(300);
    CHECK(lib_note_update(A.lib, g_note[0], "Grandma's birthday", NULL, NULL) == TC_OK);
    CHECK(!title_in_db(g_note[0], "Grandma's birthday"));     /* only in the WAL so far */
    step();                             /* the frame hands it to the background sync */
    Uint64 t0 = SDL_GetTicks();
    int in = 0;
    while (!in && SDL_GetTicks() - t0 < 5000) {
        app_step(&A, 20);
        in = title_in_db(g_note[0], "Grandma's birthday");
    }
    printf("in tapes.db itself after %llu ms\n", (unsigned long long)(SDL_GetTicks() - t0));
    CHECK(in && rcv_syncs(&A) > 0);
    /* a note deleted: the library forgets it at once; its file is removed after (killed before) */
    lib_paths paths = { NULL, 0 };
    CHECK(lib_note_delete(A.lib, g_note[1], &paths) == TC_OK && paths.n == 1);
    lib_paths_free(&paths);
    die();
}

static void library_edit_check(void)
{
    char abs[400];
    snprintf(abs, sizeof abs, ROOT "/audio/tape-%lld/side-A-20261224-100000-note-02.wav", (long long)g_tape);
    CHECK(exists(abs));                 /* left by the kill */
    start_app();
    lib_note n;
    CHECK(lib_note_get(A.lib, g_note[0], &n) == TC_OK && !strcmp(n.title, "Grandma's birthday"));
    lib_note_clear(&n);
    CHECK(lib_note_get(A.lib, g_note[1], &n) == TC_E_NOTFOUND);
    CHECK(!exists(abs));                /* gone with its row */
    snprintf(abs, sizeof abs, ROOT "/audio/tape-%lld/side-A-20261224-100000-note-03.wav", (long long)g_tape);
    CHECK(exists(abs));
    printf("notice: %s\n", notice());
    CHECK(strstr(notice(), "1 unfinished file removed"));
    app_shutdown(&A);
}

/* ---- (f) speech to text ---- */

static void speech_queued(void)
{
    g_model = "fake-ggml-base.bin";
    start_app();
    tr_hold(A.tr, 1);                   /* nothing runs: both wait in the queue */
    CHECK(app_transcribe(&A, g_note[0]) == 0 && app_transcribe(&A, g_note[2]) == 0);
    step();
    die();
}

static void speech_check(void)
{
    g_model = "fake-ggml-base.bin";
    start_app();
    printf("said: %s\n", rcv_message(&A));      /* the notice itself may be the fake model's failure by now */
    CHECK(strstr(rcv_message(&A), "speech to text started again for 2 notes"));
    /* they really run: the fake model fails each. On a busy machine both may be done before this
     * line with their results not yet taken in by a frame (the notice still "started again"):
     * frames until both are done and a failure is told. */
    Uint64 t0 = SDL_GetTicks();
    while ((!strstr(notice(), "speech to text failed") || tr_note_state(A.tr, g_note[0], NULL) != TR_NONE ||
            tr_note_state(A.tr, g_note[2], NULL) != TR_NONE) && SDL_GetTicks() - t0 < 30000)
        app_step(&A, 20);
    printf("notice after %llu ms: %s\n", (unsigned long long)(SDL_GetTicks() - t0), notice());
    CHECK(strstr(notice(), "speech to text failed"));
    CHECK(tr_note_state(A.tr, g_note[0], NULL) == TR_NONE && tr_note_state(A.tr, g_note[2], NULL) == TR_NONE);
    app_shutdown(&A);
    g_model = NULL;
}

static void speech_check_no_model(void)
{
    g_model = NULL;
    start_app();
    if (app_has_model(&A)) {            /* a model next to the program: the other check covers it */
        app_shutdown(&A);
        return;
    }
    printf("notice: %s\n", notice());
    CHECK(strstr(notice(), "2 notes still without text"));
    app_shutdown(&A);
}

/* ---- (g) import, export, backup ---- */

static void import_killed(void)
{
    start_app();
    record_select(&A, 0, 'A', 2.4);     /* onto a new tape */
    app_set_tab(&A, TAB_RECORD);
    step();
    tell_failures();
    record_import(&A, "in.wav");
    pump(WAIT_MS);
}

static void import_check(void)
{
    char dir[300];
    snprintf(dir, sizeof dir, ROOT "/audio/tape-%lld", (long long)(g_tape + 1));
    CHECK(count_files(dir, "-original.wav") == 1);      /* half a copy, left by the kill */
    start_app();
    printf("notice: %s\n", notice());
    CHECK(strstr(notice(), "while importing") && strstr(notice(), "while importing: import the file again (nothing of it was kept)"));
    CHECK(!A.has_pending && !exists(dir));
    lib_tape *t;
    size_t n = 0;
    CHECK(lib_tapes_list(A.lib, &t, &n) == TC_OK && n == 1);   /* the tape made for it went */
    lib_tapes_free(t, n);
    app_shutdown(&A);
}

static void export_killed(void)
{
    start_app();
    app_set_tab(&A, TAB_LIBRARY);
    step();
    char out[1000];
    snprintf(out, sizeof out, "%s/export", g_cwd);
    CHECK(tc_mkdir(out) == 0);
    SDL_Event fe;
    SDL_zero(fe);
    fe.type = A.ev_folder;
    fe.user.data1 = SDL_strdup(out);
    tell_failures();
    push(&fe);
    pump(WAIT_MS);
}

static void export_check(void)
{
    CHECK(count_files("export", ".wav.part") == 1 && count_files("export", NULL) == 1);
    start_app();
    CHECK(count_files("export", NULL) == 0);            /* the .part went, nothing looks exported */
    app_shutdown(&A);
}

static void backup_left(void)
{
    start_app();
    CHECK(tc_mkdir(ROOT "/backups") == 0 && tc_mkdir(ROOT "/backups/tapes-20261224-100000-audio") == 0);
    FILE *f = fopen(ROOT "/backups/tapes-20261224-100000.db.part", "wb");
    if (f) { fputs("half", f); fclose(f); }
    f = fopen(ROOT "/backups/tapes-20261223-100000.db", "wb");   /* a backup made before: it stays */
    if (f) { fputs("whole", f); fclose(f); }
    die();
}

static void backup_check(void)
{
    start_app();
    CHECK(!exists(ROOT "/backups/tapes-20261224-100000.db.part") && !exists(ROOT "/backups/tapes-20261224-100000-audio"));
    CHECK(exists(ROOT "/backups/tapes-20261223-100000.db"));
    app_shutdown(&A);
}

/* ---- two Tapes on one library ---- */

static int g_pipe[2];

static void first_records(void)
{
    start_app();
    record_select(&A, g_tape, 'A', 2.4);
    app_set_tab(&A, TAB_RECORD);
    step();
    CHECK(record_start(&A) == 0);
    record_feed_demo(&A, 4);
    pump(100);
    /* all of it handed to the file before the kill, also on a busy machine */
    rec_status rs;
    for (Uint64 end = SDL_GetTicks() + 10000; recorder_status(A.rec, &rs), rs.backlog && SDL_GetTicks() < end;)
        app_step(&A, 10);
    char c = g_failures ? 'f' : 'r';
    if (write(g_pipe[1], &c, 1) != 1) _exit(4);
    for (;;) app_step(&A, 100);         /* recording on until the test kills it */
}

static void second_starts(void)
{
    char abs[700];
    CHECK(pending_file(0, abs, sizeof abs));
    int64_t size = file_size(abs);
    CHECK(markers() == 1);
    start_app();
    CHECK(!rcv_unclean(&A) && !strstr(notice(), "unexpectedly") && !rcv_alone(&A));
    CHECK(file_size(abs) == size && header_data(abs) == 0);     /* the first one's recording: untouched */
    CHECK(markers() == 2);
    app_shutdown(&A);
    CHECK(markers() == 1);              /* the first one's stays */
}

static void two_check(void)
{
    start_app();
    printf("notice: %s\n", notice());
    /* at most a stdio buffer lost (the file is flushed every 2 s of sound, when exactly depends on
     * how the writer thread took the 4 s in): 3.99 s shows as 00:03 */
    CHECK(rcv_unclean(&A) && (strstr(notice(), "Tape 03 side A: 00:04 recovered") ||
                              strstr(notice(), "Tape 03 side A: 00:03 recovered")));
    CHECK(markers() == 1);
    app_shutdown(&A);
}

/* ---- a recording whose pending row a power cut took ---- */

static void orphan_check(void)
{
    start_app();
    printf("notice: %s\n", notice());
    CHECK(strstr(notice(), "a recording of Tape 03 side A the library had lost (00:52) is found, waiting in Review"));
    CHECK(A.has_pending && A.pending.tape_id == g_tape && A.pending.side == 'A' && A.pending.sample_rate == SR);
    CHECK(markers() == 1);
    app_shutdown(&A);
}

/* ---- idle ---- */

static void idle_check(void)
{
    start_app();
    app_set_tab(&A, TAB_REVIEW);
    CHECK(wait_for(ready, WAIT_MS));
    CHECK(wait_for(settled, WAIT_MS));
    pump(300);
    uint64_t c = lib_changes(A.lib);
    int syncs = rcv_syncs(&A);
    for (int i = 0; i < 6; i++) app_step(&A, 500);     /* idle: the usual wake-ups only */
    CHECK(lib_changes(A.lib) == c && rcv_syncs(&A) == syncs);   /* nothing written, nothing synced */
    key(SDLK_DOWN);                     /* a change by hand: written once, a moment later */
    pump(2000);
    uint64_t c2 = lib_changes(A.lib);
    CHECK(c2 > c);
    for (int i = 0; i < 6; i++) app_step(&A, 500);
    CHECK(lib_changes(A.lib) == c2);
    app_shutdown(&A);
}

/* ---- (d) a saved side open in Review again, its Save cut off ---- */

static void resave_killed(void)
{
    start_app();
    CHECK(review_open_saved(&A, g_note[0]) == 0);
    CHECK(wait_for(ready, WAIT_MS) && review_note_count(&A) == 3);
    click(VH_PRESET, CLEAN_PRESET_LIGHT);       /* every cleaned copy is made anew */
    review_zoom_at(&A, 1, 44);
    key(SDLK_BACKSLASH);
    CHECK(review_note_count(&A) == 4 && wait_for(settled, WAIT_MS));
    tell_failures();                    /* killed inside the app from here on */
    click(VH_SAVE, 0);
    pump(WAIT_MS);
}

static void resave_check(void)
{
    char dir[300];
    snprintf(dir, sizeof dir, ROOT "/audio/tape-%lld", (long long)g_tape);
    start_app();
    printf("notice: %s\n", notice());
    lib_note *v = NULL;
    size_t n = 0;
    CHECK(lib_notes_all(A.lib, &v, &n) == TC_OK);
    if (strcmp(g_point, "save-commit") != 0) {
        /* the side is as it was saved, its files too, nothing of the Save is left; the work on it came back */
        CHECK(n == 3 && A.has_pending && A.pending_saved == v[0].side_id);
        for (size_t i = 0; i < n; i++) {
            char abs[1300];
            app_path(&A, v[i].cleaned_path, abs, sizeof abs);
            CHECK(v[i].id == g_note[i] && exists(abs));
        }
        CHECK(count_files(dir, "-note-") == 3 && count_files(dir, NULL) == 4);
        app_set_tab(&A, TAB_REVIEW);
        CHECK(wait_for(ready, WAIT_MS) && review_note_count(&A) == 4 && review_clean_preset(&A) == CLEAN_PRESET_LIGHT);
        click(VH_SAVE, 0);
        CHECK(wait_for(settled, WAIT_MS));
        pump(200);
        lib_notes_free(v, n);
        CHECK(lib_notes_all(A.lib, &v, &n) == TC_OK);
    }
    CHECK(n == 4 && !A.has_pending && !A.pending_saved);
    for (size_t i = 0; i < n; i++) {
        char abs[1300];
        CHECK(v[i].cleaned_path != NULL);
        if (v[i].cleaned_path) {
            app_path(&A, v[i].cleaned_path, abs, sizeof abs);
            CHECK(exists(abs));
        }
    }
    CHECK(count_files(dir, "-original.wav") == 1 && count_files(dir, "-note-") == 4 && count_files(dir, NULL) == 5);
    lib_notes_free(v, n);
    app_shutdown(&A);
}

int main(void)
{
    if (testdir_enter("test_recovery") != 0) return 1;
    if (!getcwd(g_cwd, sizeof g_cwd)) return 1;

    puts("(a) a recording running, the header 5 s behind");
    fresh(0);
    CHECK(run_killed(rec_running, NULL));
    run_check(rec_running_check);

    puts("(a) paused");
    fresh(0);
    CHECK(run_killed(rec_paused, NULL));
    run_check(rec_paused_check);

    puts("(a) waiting for sound, on a new tape");
    fresh(0);
    CHECK(run_killed(rec_waiting, NULL));
    run_check(rec_waiting_check);

    puts("(a) in the silence before the auto-stop");
    fresh(0);
    CHECK(run_killed(rec_autostop, NULL));
    run_check(rec_autostop_check);

    puts("(b) Copy whole tape, auto reverse: cut off on side B");
    fresh(0);
    CHECK(run_killed(copy_side_b, NULL));
    run_check(copy_side_b_check);

    puts("(b) cut off on side A");
    fresh(0);
    CHECK(run_killed(copy_side_a, NULL));
    run_check(copy_side_a_check);

    puts("(c) Review's work not saved");
    fresh(1);
    CHECK(run_killed(review_edit_killed, NULL));
    run_check(review_edit_check);
    fresh(1);
    run_check(review_edit_quit);
    run_check(review_quit_check);

    static const char *const points[] = { "save-part", "save-files", "save-commit" };
    for (int f = 0; f < 2; f++)
        for (int i = 0; i < 3; i++) {
            if (!f && i == 2) continue;         /* WAV: nothing is removed after the commit */
            printf("(d) Save (%s) cut off at %s\n", f ? "FLAC" : "WAV", points[i]);
            fresh(1);
            g_flac = f;
            snprintf(g_point, sizeof g_point, "%s", points[i]);
            CHECK(run_killed(save_killed, points[i]));
            run_check(save_check);
        }
    g_flac = 0;
    for (int i = 0; i < 3; i++) {
        printf("(d) a saved side saved again, cut off at %s\n", points[i]);
        library_prepare();
        snprintf(g_point, sizeof g_point, "%s", points[i]);
        CHECK(run_killed(resave_killed, points[i]));
        run_check(resave_check);
    }

    puts("(e) a title edited, a note deleted");
    library_prepare();
    CHECK(run_killed(library_edit, NULL));
    run_check(library_edit_check);

    puts("(f) speech to text queued");
    library_prepare();
    { FILE *f = fopen("fake-ggml-base.bin", "wb"); if (f) { fputs("not a model", f); fclose(f); } }
    CHECK(run_killed(speech_queued, NULL));
    run_check(speech_check);
    library_prepare();
    CHECK(run_killed(speech_queued, NULL));
    run_check(speech_check_no_model);

    puts("(g) an import cut off");
    fresh(0);
    write_side("in.wav");
    CHECK(run_killed(import_killed, "import-copy"));
    run_check(import_check);

    puts("(g) an export cut off");
    library_prepare();
    rm_tree("export");
    CHECK(run_killed(export_killed, "export-part"));
    run_check(export_check);

    puts("(g) a backup cut off");
    fresh(0);
    CHECK(run_killed(backup_left, NULL));
    run_check(backup_check);

    puts("two Tapes on one library");
    fresh(0);
    CHECK(pipe(g_pipe) == 0);
    fflush(stdout);
    pid_t first = fork();
    if (first == 0) {
        g_failures = 0;
        first_records();
        _exit(5);
    }
    char c = 0;
    CHECK(read(g_pipe[0], &c, 1) == 1 && c == 'r');
    run_check(second_starts);
    kill(first, SIGKILL);               /* the one this test started, by its pid */
    int st = 0;
    waitpid(first, &st, 0);
    CHECK(WIFSIGNALED(st));
    close(g_pipe[0]);
    close(g_pipe[1]);
    run_check(two_check);               /* now alone: the first one's recording is looked after */

    puts("a recording the library lost (its row not on the disk)");
    fresh(1);
    {
        lib *l;
        CHECK(lib_open(ROOT, &l) == TC_OK);
        CHECK(lib_pending_clear(l) == TC_OK);           /* as if the commit never reached the disk */
        lib_close(l);
        FILE *f = fopen(ROOT "/.tapes-running-999999", "wb");    /* a run that did not end */
        if (f) { fputs("Tapes\nrec tape=1 side=A made=0 copy=0 autorev=0 path=x\n", f); fclose(f); }
    }
    run_check(orphan_check);

    puts("idle: nothing written");
    fresh(1);
    run_check(idle_check);

    testdir_leave();
    TEST_DONE();
}
