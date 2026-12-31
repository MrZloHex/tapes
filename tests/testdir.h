/* A folder of the test's own: the UI tests make and remove their libraries in folders named
 * relative to the current one, so two runs started from the same folder (ctest and one by hand,
 * say) removed each other's files. testdir_enter makes name.<pid> and works in it;
 * testdir_leave goes back and removes it. (POSIX: built with _POSIX_C_SOURCE.) */
#ifndef TESTDIR_H
#define TESTDIR_H

#include <stdio.h>

#include <SDL3/SDL.h>

#ifdef _WIN32
#include <direct.h>
#include <process.h>
#define testdir_pid() ((long)_getpid())
#define testdir_cd(p) _chdir(p)
#else
#include <unistd.h>
#define testdir_pid() ((long)getpid())
#define testdir_cd(p) chdir(p)
#endif

static char g_testdir[128];

/* SDL_LoadFile for a file the app may just have saved. Windows: the app's background sync has it open
 * for a moment, and SDL's reading then refuses it (it shares with readers only): tried again for 2 s. */
static inline void *testdir_load(const char *path, size_t *n)
{
    void *t = SDL_LoadFile(path, n);
    for (int i = 0; !t && i < 100 && SDL_GetPathInfo(path, NULL); i++) {
        SDL_Delay(20);
        t = SDL_LoadFile(path, n);
    }
    return t;
}

/* Makes name.<pid> in the current folder and goes into it; 0 on success. */
static inline int testdir_enter(const char *name)
{
    /* no window and no sound device, whatever the test does: as environment variables, which
     * (unlike SDL's hints) outlive an SDL_Quit between two apps of one test. TAPES_TEST_REAL_AUDIO=1
     * leaves the sound to the system (to look into a fault with a real device) */
    SDL_setenv_unsafe("SDL_VIDEO_DRIVER", "dummy", 1);
    if (!SDL_getenv_unsafe("TAPES_TEST_REAL_AUDIO")) SDL_setenv_unsafe("SDL_AUDIO_DRIVER", "dummy", 1);
    snprintf(g_testdir, sizeof g_testdir, "%s.%ld", name, testdir_pid());
    if (!SDL_CreateDirectory(g_testdir) || testdir_cd(g_testdir) != 0) {
        printf("cannot work in the folder %s\n", g_testdir);
        g_testdir[0] = 0;
        return -1;
    }
    return 0;
}

static inline SDL_EnumerationResult SDLCALL testdir_rm(void *ud, const char *dir, const char *name)
{
    (void)ud;
    char p[1200];
    snprintf(p, sizeof p, "%s%s", dir, name);
    SDL_PathInfo info;
    if (SDL_GetPathInfo(p, &info) && info.type == SDL_PATHTYPE_DIRECTORY) SDL_EnumerateDirectory(p, testdir_rm, NULL);
    SDL_RemovePath(p);
    return SDL_ENUM_CONTINUE;
}

/* Goes back to the folder the test started in and removes its own, with whatever is left there. */
static inline void testdir_leave(void)
{
    if (!g_testdir[0] || testdir_cd("..") != 0) return;
    SDL_EnumerateDirectory(g_testdir, testdir_rm, NULL);
    SDL_RemovePath(g_testdir);
    g_testdir[0] = 0;
}

/* The app's shortcut key as a test presses it (one key of UI_KMOD_CMD): Cmd on macOS, Ctrl elsewhere. */
#ifdef __APPLE__
#define T_KMOD_CMD SDL_KMOD_LGUI
#else
#define T_KMOD_CMD SDL_KMOD_LCTRL
#endif

#endif
