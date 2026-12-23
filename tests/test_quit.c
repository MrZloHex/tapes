/* Quitting while whisper is stuck in a long step: the app closes the library and
 * the settings, waits at most 2 s for the speech thread and ends the process.
 * The step is a "model" that is a FIFO nobody writes to, so opening it blocks
 * for as long as the test likes. The same for the live text loading its model
 * while a side is recorded: the side is kept, whole, before the wait.
 * POSIX only (fork, mkfifo). */
#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef _WIN32
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#endif

#include <SDL3/SDL.h>

#include "app.h"
#include "library.h"
#include "live.h"
#include "recorder.h"
#include "wav.h"
#include "testdir.h"
#include "testutil.h"

#define ROOT "test_quit_tmp"
#define FIFO ROOT "/models/ggml-stuck.bin"
#define SETTINGS ROOT "/settings.txt"

#ifdef _WIN32
int main(void)
{
    puts("SKIPPED: needs fork and mkfifo");
    return 77;
}
#else

static double now_s(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + ts.tv_nsec / 1e9;
}

/* The app, in the child: queue a note, wait until the worker is inside the
 * blocked open, then quit. Exit code 0 only through the app's own ending. */
static int child(void)
{
    SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy");
    SDL_SetHint(SDL_HINT_AUDIO_DRIVER, "dummy");
    app a;
    app_options o;
    memset(&o, 0, sizeof o);
    o.library = ROOT;
    o.settings_path = SETTINGS;
    o.headless = 1;
    o.width = 1100;
    o.height = 700;
    o.scale = 1;
    o.save_settings = 1;
    o.virtual_input = 1;
    o.model = FIFO;
    if (app_init(&a, &o) != 0) return 3;
    snprintf(a.set.language, sizeof a.set.language, "de");      /* something to find in the file */
    tr_item it;
    memset(&it, 0, sizeof it);
    it.note_id = 1;
    snprintf(it.path, sizeof it.path, ROOT "/none.wav");
    it.b = -1;
    if (tr_queue(a.tr, &it) != 0) return 4;
    Uint64 end = SDL_GetTicks() + 5000;
    while (tr_note_state(a.tr, 1, NULL) != TR_RUNNING && SDL_GetTicks() < end) SDL_Delay(5);
    if (tr_note_state(a.tr, 1, NULL) != TR_RUNNING) return 5;
    SDL_Delay(100);
    printf("quitting\n");
    fflush(stdout);
    app_shutdown(&a);
    return 6;                           /* returned: it waited for the thread after all */
}

static void press(app *a, SDL_Keycode k)
{
    SDL_Event e;
    SDL_zero(e);
    e.type = SDL_EVENT_KEY_DOWN;
    e.key.key = k;
    e.key.down = true;
    SDL_PushEvent(&e);
    app_step(a, 0);
}

/* The app, in the child: record a second of sound with the live text on, its model the FIFO;
 * once the live text is inside the blocked load, quit. */
static int child_live(void)
{
    SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy");
    SDL_SetHint(SDL_HINT_AUDIO_DRIVER, "dummy");
    app a;
    app_options o;
    memset(&o, 0, sizeof o);
    o.library = ROOT;
    o.settings_path = SETTINGS;
    o.headless = 1;
    o.width = 1100;
    o.height = 700;
    o.scale = 1;
    o.save_settings = 1;
    o.virtual_input = 1;
    if (app_init(&a, &o) != 0) return 3;
    a.set.live_text = 1;
    live_set_model(a.live, FIFO);
    press(&a, SDLK_2);
    press(&a, SDLK_R);
    rec_status rs;
    recorder_status(a.rec, &rs);
    if (rs.state != REC_RECORDING) return 4;
    float *x = calloc(REC_RATE, sizeof *x);
    if (!x) return 4;
    add_noise(x, 0, REC_RATE, -20);
    recorder_feed(a.rec, x, REC_RATE);
    free(x);
    Uint64 end = SDL_GetTicks() + 15000;
    while ((recorder_backlog(a.rec) > 0 || live_load_count(a.live) < 1) && SDL_GetTicks() < end) app_step(&a, 10);
    if (live_load_count(a.live) < 1) return 5;
    SDL_Delay(100);
    printf("quitting while recording\n");
    fflush(stdout);
    app_shutdown(&a);
    return 6;                           /* returned: it waited for the thread after all */
}

/* Runs fn in a child process; its exit code (-1: it did not exit) and how long it took. */
static int run_child(int (*fn)(void), double *took)
{
    fflush(stdout);                     /* else the child prints it again */
    double t0 = now_s();
    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) _exit(fn());
    int st = 0;
    waitpid(pid, &st, 0);
    *took = now_s() - t0;
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

int main(void)
{
    if (testdir_enter("test_quit") != 0) return 1;
    remove(FIFO);
    remove(SETTINGS);
    mkdir(ROOT, 0777);
    mkdir(ROOT "/models", 0777);
    if (mkfifo(FIFO, 0600) != 0) {
        puts("mkfifo failed");
        return 1;
    }
    double took = 0;
    int code = run_child(child, &took);
    printf("app ended with %d after %.2f s (start, queue, 2 s wait, end)\n", code, took);
    CHECK(code == 0);
    CHECK(took >= 2.0 && took < 15.0);

    /* the settings and the library were closed properly before that */
    char *txt = SDL_LoadFile(SETTINGS, NULL);
    CHECK(txt && strstr(txt, "language=de\n"));
    SDL_free(txt);
    lib *l = NULL;
    CHECK(lib_open(ROOT, &l) == TC_OK);
    lib_close(l);

    /* the live text stuck loading its model while a side is recorded */
    code = run_child(child_live, &took);
    printf("app ended with %d after %.2f s (start, record, 2 s wait, end)\n", code, took);
    CHECK(code == 0);
    CHECK(took >= 2.0 && took < 30.0);
    /* the side was stopped and kept, its file whole, and the library closed before the wait */
    l = NULL;
    CHECK(lib_open(ROOT, &l) == TC_OK);
    lib_pending pg;
    int has = l && lib_pending_get(l, &pg) == TC_OK;
    CHECK(has);
    if (has) {
        char path[1200];
        snprintf(path, sizeof path, ROOT "/%s", pg.path);
        float *x = NULL;
        int64_t n = 0;
        int sr = 0;
        CHECK(wav_read(path, &x, &n, &sr) == TC_OK && sr == REC_RATE && n == REC_RATE);
        printf("the side kept: %s, %lld frames\n", pg.path, (long long)n);
        free(x);
        lib_pending_free(&pg);
    }
    lib_close(l);

    testdir_leave();                    /* with the library, the side and the FIFO in it */
    TEST_DONE();
}
#endif
