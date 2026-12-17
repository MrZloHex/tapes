/* Quitting while whisper is stuck in a long step: the app closes the library and
 * the settings, waits at most 2 s for the speech thread and ends the process.
 * The step is a "model" that is a FIFO nobody writes to, so opening it blocks
 * for as long as the test likes. POSIX only (fork, mkfifo). */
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

int main(void)
{
    remove(FIFO);
    remove(SETTINGS);
    mkdir(ROOT, 0777);
    mkdir(ROOT "/models", 0777);
    if (mkfifo(FIFO, 0600) != 0) {
        puts("mkfifo failed");
        return 1;
    }
    double t0 = now_s();
    pid_t pid = fork();
    if (pid < 0) return 1;
    if (pid == 0) _exit(child());
    int st = 0;
    waitpid(pid, &st, 0);
    double took = now_s() - t0;
    int code = WIFEXITED(st) ? WEXITSTATUS(st) : -1;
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

    remove(FIFO);
    remove(SETTINGS);
    remove(ROOT "/tapes.db");
    remove(ROOT "/tapes.db-journal");
    remove(ROOT "/tapes.db-wal");
    remove(ROOT "/tapes.db-shm");
    remove(ROOT "/models");
    remove(ROOT "/audio");
    remove(ROOT);
    TEST_DONE();
}
#endif
