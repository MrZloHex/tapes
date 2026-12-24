/* Looking after a library folder: what it takes on the disk, backups of tapes.db (and, if asked,
 * of the sound files) into <root>/backups, and a check of the database and of the files its notes
 * point to. Each opens tapes.db through a connection of its own (read only), so it can run on a
 * worker thread while the program goes on using the library; nothing here changes the library.
 * No SDL. */
#ifndef TC_LIBCARE_H
#define TC_LIBCARE_H

#include <stddef.h>
#include <stdint.h>

#define LIBCARE_DIR "backups"           /* under the library folder */

/* A worker's progress and its stop: done and total in bytes (or rows); stop non-zero ends it early
 * (TC_E_IO). Any may be NULL. */
typedef struct {
    volatile int64_t *done, *total;
    const volatile int *stop;
} libcare_progress;

typedef struct {
    int64_t audio_bytes, audio_files;   /* <root>/audio, all of it */
    int64_t db_bytes;                   /* tapes.db with its journal */
    int64_t backup_bytes, backups;      /* <root>/backups: bytes, and database backups in it */
    int64_t newest_backup;              /* Unix seconds of the newest backup, 0 none */
} libcare_usage;
int libcare_usage_of(const char *root, libcare_usage *u);

/* A consistent copy of tapes.db as it is now (SQLite's online backup) in <root>/backups/
 * tapes-YYYYMMDD-HHMMSS.db, checked (PRAGMA quick_check) once made; with_audio: the sound files as
 * well, into the folder of the same name (tapes-YYYYMMDD-HHMMSS-audio/, the tree under audio/).
 * now: the time it is named after. made (may be NULL): the database copy's path. 0 (TC_OK) or
 * TC_E_*, with err saying why; on failure nothing half made is left. */
int libcare_backup(const char *root, int with_audio, int64_t now, const libcare_progress *pr, char *made,
                   size_t made_cap, char *err, size_t err_cap);
/* Removes what a backup cut short (the program or the computer stopped) left in <root>/backups: a
 * database copy not finished (tapes-*.db.part and its journal) and an audio folder whose database
 * copy never got its name. Only while nothing makes a backup. Returns how many went (-1: no root). */
int libcare_clean(const char *root);
/* Keeps the newest keep backups (database and audio folder together) and removes the others;
 * returns how many went, or -1. */
int libcare_prune(const char *root, int keep);
/* Whether an automatic backup is due: mode 2 (daily) and the newest is a day old or there is none.
 * (1: on quit is the caller's; 0 off.) */
int libcare_due(const char *root, int mode, int64_t now);

#define LIBCARE_SHOW 6                  /* missing files named in a report */
typedef struct {
    int db_ok;                          /* PRAGMA integrity_check said ok */
    char db_result[200];                /* its first line(s) */
    int64_t notes, sides;
    int64_t missing_originals;          /* sides whose sound file is not there */
    int64_t notes_without_sound;        /* notes on those sides */
    int64_t missing_cleaned;            /* notes whose cleaned copy is not there */
    int n_show;
    char show[LIBCARE_SHOW][160];       /* the first missing files, relative to the root */
} libcare_report;
/* Checks the library: the database's integrity and the sound files every side and cleaned copy
 * names. 0 (TC_OK) once it could look (r says what it found), else TC_E_* and err. */
int libcare_check(const char *root, const libcare_progress *pr, libcare_report *r, char *err, size_t err_cap);

#endif
