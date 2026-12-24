/* Looking after a library: what it takes on the disk, backups (a consistent copy of tapes.db, and the
 * sound files when asked), keeping the newest few, whether a daily one is due, and the check of the
 * database and of the files the notes point to. */
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "libcare.h"
#include "library.h"
#include "sqlite3.h"
#include "tcfile.h"
#include "testutil.h"

#define ROOT "test_libcare_tmp"

static void put_file(const char *path, size_t bytes)
{
    FILE *f = tc_fopen(path, "wb");
    if (!f) return;
    for (size_t i = 0; i < bytes; i++) fputc((int)(i * 7 & 255), f);
    fclose(f);
}

static int rm_entry(void *ud, const char *name, int is_dir, long long size, long long mtime)
{
    const char *dir = ud;
    (void)size;
    (void)mtime;
    char p[1200];
    snprintf(p, sizeof p, "%s/%s", dir, name);
    if (is_dir) {
        tc_dir_list(p, rm_entry, p);
        tc_rmdir(p);
    } else {
        tc_remove(p);
    }
    return 0;
}

static void rm_tree(const char *dir)
{
    tc_dir_list(dir, rm_entry, (void *)dir);
    tc_rmdir(dir);
}

/* Byte at of a file's start, -1 if it is not there. */
static int file_byte(const char *path, long at)
{
    FILE *f = tc_fopen(path, "rb");
    int c = f && fseek(f, at, SEEK_SET) == 0 ? fgetc(f) : -1;
    if (f) fclose(f);
    return c == EOF ? -1 : c;
}

static int beside(const char *path, const char *ext)
{
    char p[1400];
    snprintf(p, sizeof p, "%s%s", path, ext);
    return tc_path_kind(p) != TC_PATH_NONE;
}

static int64_t count_rows(const char *db_path, const char *sql)
{
    sqlite3 *db = NULL;
    sqlite3_stmt *st = NULL;
    int64_t n = -1;
    if (sqlite3_open_v2(db_path, &db, SQLITE_OPEN_READONLY, NULL) == SQLITE_OK &&
        sqlite3_prepare_v2(db, sql, -1, &st, NULL) == SQLITE_OK && sqlite3_step(st) == SQLITE_ROW)
        n = sqlite3_column_int64(st, 0);
    sqlite3_finalize(st);
    sqlite3_close(db);
    return n;
}

int main(void)
{
    rm_tree(ROOT);
    lib *l = NULL;
    CHECK(lib_open(ROOT, &l) == TC_OK);
    int64_t tape, side_id, ids[2];
    CHECK(lib_tape_create(l, "Care", "MC-60", &tape) == TC_OK);
    tc_mkdir(ROOT "/audio");
    tc_mkdir(ROOT "/audio/sub");
    put_file(ROOT "/audio/side.wav", 50000);
    put_file(ROOT "/audio/sub/clean1.wav", 20000);
    lib_side_new side = { tape, 'A', 2.4, 48000, 480000, "audio/side.wav", 1700000000, { 0 } };
    clean_settings_default(&side.clean);
    lib_note_new nn[2] = { { "One", 0, 1000, "audio/sub/clean1.wav", NULL, NULL }, { "Two", 2000, 3000, NULL, NULL, NULL } };
    CHECK(lib_side_add(l, &side, nn, 2, &side_id, ids) == TC_OK);

    /* what it takes */
    libcare_usage u;
    CHECK(libcare_usage_of(ROOT, &u) == TC_OK);
    CHECK(u.audio_bytes == 70000 && u.audio_files == 2 && u.db_bytes > 0 && u.backups == 0 && u.newest_backup == 0);

    /* the check: all there */
    libcare_report r;
    char err[300];
    volatile int64_t done = 0, total = 0;
    libcare_progress pr = { &done, &total, NULL };
    CHECK(libcare_check(ROOT, &pr, &r, err, sizeof err) == TC_OK);
    CHECK(r.db_ok && !strcmp(r.db_result, "ok") && r.sides == 1 && r.notes == 2 && !r.missing_originals &&
          !r.missing_cleaned && r.n_show == 0 && total == 3 && done == 3);

    /* a backup, the library open meanwhile: a checked copy with every note; with the sound files */
    time_t now = time(NULL);
    char made[1300];
    done = total = 0;
    CHECK(libcare_backup(ROOT, 1, (int64_t)now, &pr, made, sizeof made, err, sizeof err) == TC_OK);
    CHECK(strstr(made, ROOT "/" LIBCARE_DIR "/tapes-") && tc_path_kind(made) == TC_PATH_FILE && done > 0 && done <= total);
    CHECK(count_rows(made, "SELECT count(*) FROM note") == 2 && count_rows(made, "SELECT count(*) FROM tape") == 1);
    /* the library writes ahead (WAL) while open, the notes still in tapes.db-wal: the copy has them, and
     * is one file in the rollback journal's mode (header byte 18 is 1), read without a -wal beside it */
    CHECK(beside(ROOT "/tapes.db", "-wal") && file_byte(ROOT "/tapes.db", 18) == 2);
    CHECK(file_byte(made, 18) == 1 && !beside(made, "-wal") && !beside(made, "-shm") && !beside(made, "-journal"));
    char first[1300], first_audio[1300];
    snprintf(first, sizeof first, "%s", made);
    snprintf(first_audio, sizeof first_audio, "%.*s-audio", (int)(strlen(made) - 3), made);
    {
        char a[1300];
        snprintf(a, sizeof a, "%.*s-audio/sub/clean1.wav", (int)(strlen(made) - 3), made);
        CHECK(tc_path_kind(a) == TC_PATH_FILE);
        snprintf(a, sizeof a, "%.*s-audio/side.wav", (int)(strlen(made) - 3), made);
        CHECK(tc_path_kind(a) == TC_PATH_FILE);
    }
    CHECK(libcare_usage_of(ROOT, &u) == TC_OK && u.backups == 1 && u.backup_bytes >= 70000);
    CHECK(u.newest_backup > 0 && llabs((long long)(u.newest_backup - now)) <= 1);
    /* due: daily, a day after the newest; never for off or on quit */
    CHECK(!libcare_due(ROOT, 2, (int64_t)now + 3600) && libcare_due(ROOT, 2, (int64_t)now + 25 * 3600));
    CHECK(!libcare_due(ROOT, 0, (int64_t)now + 25 * 3600) && !libcare_due(ROOT, 1, (int64_t)now + 25 * 3600));
    /* more, database only, two in the same second (the second numbered, and the newer); keep the
     * newest 2: the oldest goes with its sound files */
    char m2[1300];
    CHECK(libcare_backup(ROOT, 0, (int64_t)now + 10, NULL, NULL, 0, err, sizeof err) == TC_OK);
    CHECK(libcare_backup(ROOT, 0, (int64_t)now + 10, NULL, m2, sizeof m2, err, sizeof err) == TC_OK);
    CHECK(strlen(m2) > 5 && !strcmp(m2 + strlen(m2) - 5, "-2.db"));
    CHECK(libcare_usage_of(ROOT, &u) == TC_OK && u.backups == 3);
    CHECK(libcare_prune(ROOT, 2) == 1 && tc_path_kind(m2) == TC_PATH_FILE);
    CHECK(libcare_prune(ROOT, 1) == 1 && tc_path_kind(m2) == TC_PATH_FILE);           /* the numbered one is newest */
    CHECK(libcare_backup(ROOT, 0, (int64_t)now + 20, NULL, made, sizeof made, err, sizeof err) == TC_OK);
    CHECK(libcare_usage_of(ROOT, &u) == TC_OK && u.backups == 2);
    CHECK(tc_path_kind(first) == TC_PATH_NONE && tc_path_kind(first_audio) == TC_PATH_NONE);   /* with its sound */
    CHECK(libcare_prune(ROOT, 5) == 0 && libcare_prune(ROOT, 0) == -1);

    /* files gone: the check names them; the database itself still fine */
    tc_remove(ROOT "/audio/side.wav");
    tc_remove(ROOT "/audio/sub/clean1.wav");
    CHECK(libcare_check(ROOT, NULL, &r, err, sizeof err) == TC_OK);
    CHECK(r.db_ok && r.missing_originals == 1 && r.notes_without_sound == 2 && r.missing_cleaned == 1 && r.n_show == 2);
    CHECK(!strcmp(r.show[0], "audio/side.wav") && !strcmp(r.show[1], "audio/sub/clean1.wav"));
    /* a stop asked for ends it */
    volatile int stop = 1;
    libcare_progress ps = { NULL, NULL, &stop };
    CHECK(libcare_check(ROOT, &ps, &r, err, sizeof err) != TC_OK);
    CHECK(libcare_backup(ROOT, 1, (int64_t)now + 30, &ps, NULL, 0, err, sizeof err) != TC_OK);
    CHECK(libcare_usage_of(ROOT, &u) == TC_OK && u.backups == 2);       /* nothing half made is left */
    lib_close(l);
    /* closed: the WAL went into tapes.db, the folder is whole as it is */
    CHECK(!beside(ROOT "/tapes.db", "-wal") && !beside(ROOT "/tapes.db", "-shm"));
    {
        lib_note n = { 0 };
        CHECK(lib_open(ROOT, &l) == TC_OK && l && lib_note_get(l, ids[1], &n) == TC_OK && !strcmp(n.title, "Two"));
        lib_note_clear(&n);
        lib_close(l);
        CHECK(!beside(ROOT "/tapes.db", "-wal") && !beside(ROOT "/tapes.db", "-shm"));
    }

    /* a damaged database: the check says so; no library at all: an error */
    {
        FILE *f = tc_fopen(ROOT "/tapes.db", "r+b");
        if (f) {
            for (long pg = 1; pg < 8; pg++) {                 /* the headers of the pages after the first */
                fseek(f, pg * 4096, SEEK_SET);
                for (int i = 0; i < 12; i++) fputc(0x0B, f);
            }
            fclose(f);
        }
        int rc = libcare_check(ROOT, NULL, &r, err, sizeof err);
        CHECK(rc != TC_OK || !r.db_ok);
    }
    CHECK(libcare_check("test_libcare_none_tmp", NULL, &r, err, sizeof err) == TC_E_NOTFOUND && err[0]);
    CHECK(libcare_backup("test_libcare_none_tmp", 0, (int64_t)now, NULL, NULL, 0, err, sizeof err) == TC_E_NOTFOUND);
    rm_tree(ROOT);
    TEST_DONE();
}
