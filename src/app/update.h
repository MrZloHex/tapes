/* Update: looks at Tapes' releases on GitHub and, when there is a newer one, puts it in place of this
 * copy. Only when asked; nothing here goes online by itself, and nothing about the user is sent.
 *
 * One thread does it all: the list of the newest release and its package come with the system's curl
 * (HTTPS only), the package's size and SHA-256 must be what GitHub says, it is unpacked beside this copy
 * (.tapes-update in the program's folder), the new program has to start there (--version), and only then
 * are the files swapped, each old one kept until all are in. Anything that goes wrong puts the old ones
 * back: this copy stays as it was. The running program goes on; the new one is there at the next start.
 *
 * Linux: the unpacked archive (bin/tapes, share/...); Windows: the folder of the ZIP; macOS: the whole
 * Tapes.app. A copy built from the source is left alone. The library and the settings are elsewhere and
 * are not touched. All functions but the thread's own are for the main thread. */
#ifndef APP_UPDATE_H
#define APP_UPDATE_H

#include <stddef.h>
#include <stdint.h>
#include <SDL3/SDL.h>

#define UPDATE_PAGE "https://github.com/MrZloHex/tapes/releases/latest"

enum {
    UP_IDLE,
    UP_LOOKING,                 /* which release is the newest */
    UP_CURRENT,                 /* this one is */
    UP_DOWNLOADING,
    UP_INSTALLING,              /* checked, unpacked, tried, swapped; cannot be cancelled any more */
    UP_DONE,                    /* the new one is in place: restart to use it */
    UP_FAILED                   /* why in msg; nothing was changed */
};
typedef struct {
    int state;                  /* UP_* */
    char version[32];           /* the release it is about, "1.2.5"; "" not known yet */
    int64_t done, total;        /* UP_DOWNLOADING: bytes, of */
    char msg[400];
} update_status;

typedef struct updater updater;

/* version: this copy's. wake_event: an SDL event type pushed when the state changes (0: none).
 * Removes what an update before left behind (Windows: the old program, once it no longer runs). */
updater *updater_create(const char *version, Uint32 wake_event);
/* A download stops (what came is removed); files being swapped are finished first. */
void updater_destroy(updater *u);
/* NULL: this copy can be updated; else why not, for people. */
const char *updater_cannot(const updater *u);
/* Looks, and installs what is newer. 0 if started. */
int updater_start(updater *u);
/* Stops looking or downloading; 1 if there was something to stop. */
int updater_cancel(updater *u);
void updater_get(updater *u, update_status *st);
/* Starts the program in place of this one (after an update: the new one), with args (NULL-terminated,
 * may be NULL). For the very end: this process should have let go of the library. 0 if it started. */
int updater_relaunch(const updater *u, const char *const *args);

/* ---- the parts, for the tests ---- */

/* -1, 0, 1 as a is older than, the same as or newer than b ("1.2.10" is newer than "1.2.9"); a or b
 * not a version: 0. */
int update_version_cmp(const char *a, const char *b);
typedef struct {
    char version[32];           /* "1.2.5", from the tag "v1.2.5" */
    char file[128];             /* the package for this system */
    int64_t size;
    char sha256[65];
} update_release;
/* Reads GitHub's answer about a release: its version and the package whose name ends in tail
 * ("Linux-x86_64.tar.gz"). 0; -1 not such an answer; -2 it has no such package (version is set);
 * -3 the package has no checksum. */
int update_parse(const char *json, const char *tail, update_release *r);
/* The package names' tail on this system, NULL where none is made. */
const char *update_tail(void);
/* Another folder as the program's, and other places to ask (file:// or https://: the answer's address,
 * and the folder the packages are in); NULL keeps what is. */
void updater_test(updater *u, const char *root, const char *api_url, const char *files_url);
/* Screenshots only: shows this state; nothing runs. */
void updater_demo(updater *u, int state, const char *version, int64_t done, int64_t total);

#endif
