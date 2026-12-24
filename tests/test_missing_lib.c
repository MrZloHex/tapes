/* The library folder kept in the settings is missing (moved, renamed, a drive not connected):
 * Tapes does not make a new empty one there without asking. Each answer of the question, given
 * to app_init as the tests do (headless, nothing waits): Quit leaves everything as it was, Choose
 * folder opens the folder chosen and keeps it, Make a new empty library makes one in the old
 * place. Without an answer, headless, it quits rather than waiting. A folder given with --library
 * is not asked about (made as before). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <SDL3/SDL.h>

#include "app.h"
#include "settings.h"
#include "testdir.h"
#include "testutil.h"

#define GONE "gone_lib"
#define MOVED "moved_lib"
#define SETTINGS "settings.txt"

static app A;

static int exists(const char *p) { return SDL_GetPathInfo(p, NULL); }

/* Settings that keep the library folder root (absolute: as Tapes writes it). */
static void keep_root(const char *rel)
{
    char *cwd = SDL_GetCurrentDirectory();
    FILE *f = fopen(SETTINGS, "w");
    if (f) {
        fprintf(f, "root=%s%s\n", cwd ? cwd : "", rel);
        fclose(f);
    }
    SDL_free(cwd);
}

static int start(int answer, const char *dir)
{
    app_options o;
    memset(&o, 0, sizeof o);
    o.settings_path = SETTINGS;
    o.headless = 1;
    o.width = 1100;
    o.height = 700;
    o.scale = 1;
    o.save_settings = 1;
    o.virtual_input = 1;
    o.missing_library = answer;
    o.missing_library_dir = dir;
    return app_init(&A, &o);
}

static int ends_with(const char *s, const char *tail)
{
    size_t a = strlen(s), b = strlen(tail);
    return a >= b && !strcmp(s + a - b, tail);
}

int main(void)
{
    if (testdir_enter("test_missing_lib") != 0) return 1;
    SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy");
    SDL_SetHint(SDL_HINT_AUDIO_DRIVER, "dummy");
    settings st;

    /* ---- no answer, headless: it quits (1), makes nothing, and the settings stay ---- */
    keep_root(GONE);
    CHECK(start(APP_MISSING_ASK, NULL) == 1);
    app_shutdown(&A);
    CHECK(!exists(GONE));
    CHECK(settings_load(&st, SETTINGS) == 0 && ends_with(st.root, GONE));

    /* ---- Quit: the same ---- */
    CHECK(start(APP_MISSING_QUIT, NULL) == 1);
    app_shutdown(&A);
    CHECK(!exists(GONE));
    CHECK(settings_load(&st, SETTINGS) == 0 && ends_with(st.root, GONE));

    /* ---- Choose folder: the library where it is now is opened, and kept ---- */
    CHECK(SDL_CreateDirectory(MOVED));
    {
        char *cwd = SDL_GetCurrentDirectory();
        char moved[1100];
        snprintf(moved, sizeof moved, "%s" MOVED "/", cwd ? cwd : "");    /* a slash at the end is left off */
        SDL_free(cwd);
        CHECK(start(APP_MISSING_CHOOSE, moved) == 0);
        CHECK(ends_with(A.root, MOVED) && A.lib != NULL);
        app_shutdown(&A);
    }
    CHECK(!exists(GONE) && exists(MOVED "/tapes.db"));
    CHECK(settings_load(&st, SETTINGS) == 0 && ends_with(st.root, MOVED));
    /* and next time it simply opens, nothing asked (an answer of Quit is not used) */
    CHECK(start(APP_MISSING_QUIT, NULL) == 0 && ends_with(A.root, MOVED));
    app_shutdown(&A);

    /* ---- Choose folder, and the folder chosen is not there either: nothing is made ---- */
    keep_root(GONE);
    CHECK(start(APP_MISSING_CHOOSE, "no_such_folder") == 1);
    app_shutdown(&A);
    CHECK(!exists(GONE) && !exists("no_such_folder"));

    /* ---- Make a new empty library there: made in the old place ---- */
    CHECK(start(APP_MISSING_CREATE, NULL) == 0);
    CHECK(ends_with(A.root, GONE) && A.lib != NULL);
    app_shutdown(&A);
    CHECK(exists(GONE "/tapes.db"));

    /* ---- a folder given with --library is not asked about ---- */
    remove(SETTINGS);
    {
        app_options o;
        memset(&o, 0, sizeof o);
        o.library = "given_lib";
        o.settings_path = SETTINGS;
        o.headless = 1;
        o.width = 1100;
        o.height = 700;
        o.scale = 1;
        o.virtual_input = 1;
        o.missing_library = APP_MISSING_QUIT;
        CHECK(app_init(&A, &o) == 0 && exists("given_lib/tapes.db"));
        app_shutdown(&A);
    }

    testdir_leave();
    TEST_DONE();
}
