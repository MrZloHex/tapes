#include "libcare.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "err.h"
#include "sqlite3.h"
#include "tcfile.h"

#define DB_NAME "tapes.db"

static void say(char *err, size_t cap, const char *fmt, const char *a, const char *b)
{
    if (err && cap) snprintf(err, cap, fmt, a ? a : "", b ? b : "");
}

static int stopped(const libcare_progress *pr) { return pr && pr->stop && *pr->stop; }
static void add_done(const libcare_progress *pr, int64_t n) { if (pr && pr->done) *pr->done += n; }
static void set_total(const libcare_progress *pr, int64_t n) { if (pr && pr->total) *pr->total = n; }

/* ---- walking a tree ---- */

typedef struct {
    const char *dir;
    int64_t bytes, files;
} walk;

static int walk_entry(void *ud, const char *name, int is_dir, long long size, long long mtime)
{
    walk *w = ud;
    (void)mtime;
    if (is_dir) {
        size_t n = strlen(w->dir) + strlen(name) + 2;
        char *sub = malloc(n);
        if (!sub) return 0;
        snprintf(sub, n, "%s/%s", w->dir, name);
        walk c = { sub, 0, 0 };
        tc_dir_list(sub, walk_entry, &c);
        w->bytes += c.bytes;
        w->files += c.files;
        free(sub);
    } else {
        w->bytes += size;
        w->files++;
    }
    return 0;
}

static void tree_size(const char *dir, int64_t *bytes, int64_t *files)
{
    walk w = { dir, 0, 0 };
    tc_dir_list(dir, walk_entry, &w);
    *bytes = w.bytes;
    if (files) *files = w.files;
}

/* ---- backups' names ---- */

/* "tapes-20261224-140501.db" (a second one in the same second: "...-140501-2.db"): 1, its time
 * (local) and its number when name is a database backup. */
static int backup_name(const char *name, int64_t *when, int *nth)
{
    int y, mo, d, h, mi, s, k = 1, used = 0;
    size_t base = strlen("tapes-YYYYMMDD-HHMMSS");
    if (strlen(name) < base + 3 || strncmp(name, "tapes-", 6)) return 0;
    for (size_t i = 6; i < base; i++)
        if (i != 14 && (name[i] < '0' || name[i] > '9')) return 0;
    if (name[14] != '-' || sscanf(name, "tapes-%4d%2d%2d-%2d%2d%2d", &y, &mo, &d, &h, &mi, &s) != 6) return 0;
    const char *rest = name + base;
    if (*rest == '-') {
        if (sscanf(rest, "-%d%n", &k, &used) != 1 || k < 2 || k > 99) return 0;
        rest += used;
    }
    if (strcmp(rest, ".db")) return 0;
    if (nth) *nth = k;
    struct tm tm;
    memset(&tm, 0, sizeof tm);
    tm.tm_year = y - 1900;
    tm.tm_mon = mo - 1;
    tm.tm_mday = d;
    tm.tm_hour = h;
    tm.tm_min = mi;
    tm.tm_sec = s;
    tm.tm_isdst = -1;
    time_t tt = mktime(&tm);
    if (when) *when = tt == (time_t)-1 ? 0 : (int64_t)tt;
    return 1;
}

#define MAX_BACKUPS 512
typedef struct {
    int n;
    char name[MAX_BACKUPS][32];
    int64_t when[MAX_BACKUPS];
    int nth[MAX_BACKUPS];
} backup_list;

static int list_entry(void *ud, const char *name, int is_dir, long long size, long long mtime)
{
    backup_list *l = ud;
    (void)size;
    (void)mtime;
    int64_t t;
    int k;
    if (!is_dir && l->n < MAX_BACKUPS && strlen(name) < sizeof l->name[0] && backup_name(name, &t, &k)) {
        snprintf(l->name[l->n], sizeof l->name[0], "%s", name);
        l->nth[l->n] = k;
        l->when[l->n++] = t;
    }
    return 0;
}

static void list_backups(const char *root, backup_list *l)
{
    char dir[1200];
    snprintf(dir, sizeof dir, "%s/" LIBCARE_DIR, root);
    l->n = 0;
    tc_dir_list(dir, list_entry, l);
    /* oldest first: by the time in the name, then its number */
    for (int i = 1; i < l->n; i++)
        for (int j = i; j > 0 && (strncmp(l->name[j - 1], l->name[j], 21) > 0 ||
                                  (!strncmp(l->name[j - 1], l->name[j], 21) && l->nth[j - 1] > l->nth[j])); j--) {
            char t[32];
            memcpy(t, l->name[j], sizeof t);
            memcpy(l->name[j], l->name[j - 1], sizeof t);
            memcpy(l->name[j - 1], t, sizeof t);
            int64_t w = l->when[j];
            l->when[j] = l->when[j - 1];
            l->when[j - 1] = w;
            int k = l->nth[j];
            l->nth[j] = l->nth[j - 1];
            l->nth[j - 1] = k;
        }
}

int libcare_usage_of(const char *root, libcare_usage *u)
{
    memset(u, 0, sizeof u[0]);
    if (!root) return TC_E_ARG;
    char p[1200];
    snprintf(p, sizeof p, "%s/audio", root);
    tree_size(p, &u->audio_bytes, &u->audio_files);
    /* the database: tapes.db and its journal */
    static const char *const names[] = { DB_NAME, DB_NAME "-journal", DB_NAME "-wal", DB_NAME "-shm" };
    for (int i = 0; i < 4; i++) {
        snprintf(p, sizeof p, "%s/%s", root, names[i]);
        FILE *f = tc_fopen(p, "rb");
        if (!f) continue;
        if (fseek(f, 0, SEEK_END) == 0) {
            long long n = ftell(f);
            if (n > 0) u->db_bytes += n;
        }
        fclose(f);
    }
    snprintf(p, sizeof p, "%s/" LIBCARE_DIR, root);
    tree_size(p, &u->backup_bytes, NULL);
    backup_list *l = malloc(sizeof *l);
    if (l) {
        list_backups(root, l);
        u->backups = l->n;
        u->newest_backup = l->n ? l->when[l->n - 1] : 0;
        free(l);
    }
    return TC_OK;
}

/* ---- copying files ---- */

static int copy_file(const char *from, const char *to, const libcare_progress *pr)
{
    FILE *in = tc_fopen(from, "rb");
    if (!in) return TC_E_IO;
    FILE *out = tc_fopen(to, "wb");
    if (!out) {
        fclose(in);
        return TC_E_IO;
    }
    char *b = malloc(1 << 20);
    int rc = b ? TC_OK : TC_E_NOMEM;
    while (rc == TC_OK) {
        if (stopped(pr)) {
            rc = TC_E_IO;
            break;
        }
        size_t n = fread(b, 1, 1 << 20, in);
        if (n && fwrite(b, 1, n, out) != n) rc = TC_E_IO;
        add_done(pr, (int64_t)n);
        if (n < (1 << 20)) {
            if (ferror(in)) rc = TC_E_IO;
            break;
        }
    }
    free(b);
    fclose(in);
    if (fclose(out) != 0) rc = TC_E_IO;
    if (rc != TC_OK) tc_remove(to);
    return rc;
}

typedef struct {
    const char *from, *to;
    const libcare_progress *pr;
    int rc;
} copy_walk;

static int copy_entry(void *ud, const char *name, int is_dir, long long size, long long mtime)
{
    copy_walk *c = ud;
    (void)size;
    (void)mtime;
    size_t nf = strlen(c->from) + strlen(name) + 2, nt = strlen(c->to) + strlen(name) + 2;
    char *f = malloc(nf), *t = malloc(nt);
    if (!f || !t) {
        free(f);
        free(t);
        c->rc = TC_E_NOMEM;
        return 1;
    }
    snprintf(f, nf, "%s/%s", c->from, name);
    snprintf(t, nt, "%s/%s", c->to, name);
    if (is_dir) {
        if (tc_mkdir(t) != 0) c->rc = TC_E_IO;
        else {
            copy_walk sub = { f, t, c->pr, TC_OK };
            tc_dir_list(f, copy_entry, &sub);
            c->rc = sub.rc;
        }
    } else if (tc_path_kind(f) == TC_PATH_FILE) {
        c->rc = copy_file(f, t, c->pr);
    }
    free(f);
    free(t);
    return c->rc != TC_OK;
}

/* Removes a tree (the half made audio copy of a backup that failed, or one pruned). */
static int rm_entry(void *ud, const char *name, int is_dir, long long size, long long mtime)
{
    const char *dir = ud;
    (void)size;
    (void)mtime;
    size_t n = strlen(dir) + strlen(name) + 2;
    char *p = malloc(n);
    if (!p) return 0;
    snprintf(p, n, "%s/%s", dir, name);
    if (is_dir) {
        tc_dir_list(p, rm_entry, p);
        tc_rmdir(p);
    } else {
        tc_remove(p);
    }
    free(p);
    return 0;
}

static void rm_tree(const char *dir)
{
    tc_dir_list(dir, rm_entry, (void *)dir);
    tc_rmdir(dir);
}

/* ---- backup ---- */

static int quick_check(const char *path)
{
    sqlite3 *db = NULL;
    int ok = sqlite3_open_v2(path, &db, SQLITE_OPEN_READONLY, NULL) == SQLITE_OK;
    sqlite3_stmt *st = NULL;
    if (ok) ok = sqlite3_prepare_v2(db, "PRAGMA quick_check", -1, &st, NULL) == SQLITE_OK;
    if (ok) ok = sqlite3_step(st) == SQLITE_ROW && !strcmp((const char *)sqlite3_column_text(st, 0), "ok");
    sqlite3_finalize(st);
    sqlite3_close(db);
    return ok;
}

int libcare_backup(const char *root, int with_audio, int64_t now, const libcare_progress *pr, char *made,
                   size_t made_cap, char *err, size_t err_cap)
{
    if (made && made_cap) made[0] = 0;
    if (err && err_cap) err[0] = 0;
    if (!root || !*root) return TC_E_ARG;
    char src[1200], dir[1200], dst[1300], part[1310], adir[1300];
    snprintf(src, sizeof src, "%s/" DB_NAME, root);
    snprintf(dir, sizeof dir, "%s/" LIBCARE_DIR, root);
    if (tc_path_kind(src) != TC_PATH_FILE) {
        say(err, err_cap, "there is no %s%s in the library folder", DB_NAME, NULL);
        return TC_E_NOTFOUND;
    }
    if (tc_mkdir(dir) != 0) {
        say(err, err_cap, "cannot make the folder %s%s", dir, NULL);
        return TC_E_IO;
    }
    time_t tt = (time_t)now;
    struct tm tmv, *tm;
#ifdef _WIN32
    tm = localtime_s(&tmv, &tt) == 0 ? &tmv : NULL;
#else
    tm = localtime_r(&tt, &tmv);
#endif
    if (!tm) return TC_E_ARG;
    char stamp[64];
    snprintf(stamp, sizeof stamp, "tapes-%04d%02d%02d-%02d%02d%02d", tm->tm_year + 1900, tm->tm_mon + 1, tm->tm_mday,
             tm->tm_hour, tm->tm_min, tm->tm_sec);
    /* a second backup in the same second gets a number */
    for (int k = 1;; k++) {
        char st2[80];
        if (k == 1) snprintf(st2, sizeof st2, "%s", stamp);
        else snprintf(st2, sizeof st2, "%s-%d", stamp, k);
        snprintf(dst, sizeof dst, "%s/%s.db", dir, st2);
        snprintf(adir, sizeof adir, "%s/%s-audio", dir, st2);
        if (tc_path_kind(dst) == TC_PATH_NONE && tc_path_kind(adir) == TC_PATH_NONE) break;
        if (k >= 99) {
            say(err, err_cap, "%s is there already%s", dst, NULL);
            return TC_E_IO;
        }
    }
    snprintf(part, sizeof part, "%s.part", dst);
    int64_t audio_bytes = 0;
    if (with_audio) {
        char ad[1200];
        snprintf(ad, sizeof ad, "%s/audio", root);
        tree_size(ad, &audio_bytes, NULL);
    }

    /* the database, through SQLite's online backup from a reader of its own: a consistent copy
     * of the library as it is at one moment, whatever the program does meanwhile */
    sqlite3 *from = NULL, *to = NULL;
    int rc = TC_OK;
    if (sqlite3_open_v2(src, &from, SQLITE_OPEN_READONLY, NULL) != SQLITE_OK) rc = TC_E_DB;
    else sqlite3_busy_timeout(from, 5000);
    tc_remove(part);
    if (rc == TC_OK && sqlite3_open_v2(part, &to, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, NULL) != SQLITE_OK)
        rc = TC_E_IO;
    sqlite3_backup *bk = rc == TC_OK ? sqlite3_backup_init(to, "main", from, "main") : NULL;
    if (rc == TC_OK && !bk) rc = TC_E_DB;
    int64_t page_total = 0;
    if (bk) {
        int r;
        int64_t pages_done = 0;
        do {
            r = sqlite3_backup_step(bk, 64);
            int64_t rem = sqlite3_backup_remaining(bk), tot = sqlite3_backup_pagecount(bk);
            if (!page_total && tot > 0) {
                page_total = tot;
                set_total(pr, tot * 4096 + audio_bytes);
            }
            int64_t now_done = tot - rem;
            add_done(pr, (now_done - pages_done) * 4096);
            pages_done = now_done;
            if (r == SQLITE_BUSY || r == SQLITE_LOCKED) sqlite3_sleep(20);
            if (stopped(pr)) break;
        } while (r == SQLITE_OK || r == SQLITE_BUSY || r == SQLITE_LOCKED);
        if (r != SQLITE_DONE) rc = stopped(pr) ? TC_E_IO : TC_E_DB;
        if (sqlite3_backup_finish(bk) != SQLITE_OK && rc == TC_OK) rc = TC_E_DB;
    }
    if (rc == TC_OK && stopped(pr)) rc = TC_E_IO;
    /* the pages came with the library's header, in WAL mode: the copy is one file with the rollback
     * journal, opened (and checked) without a -wal and -shm beside it */
    if (rc == TC_OK && sqlite3_exec(to, "PRAGMA journal_mode=DELETE", NULL, NULL, NULL) != SQLITE_OK) rc = TC_E_DB;
    if (rc == TC_E_DB && from) say(err, err_cap, "the database could not be copied: %s%s", sqlite3_errmsg(to ? to : from), NULL);
    sqlite3_close(to);
    sqlite3_close(from);
    if (rc == TC_OK && !quick_check(part)) {
        rc = TC_E_DB;
        say(err, err_cap, "the copy did not pass its check%s%s", NULL, NULL);
    }
    /* the sound files, under a folder of the same name */
    if (rc == TC_OK && with_audio) {
        char ad[1200];
        snprintf(ad, sizeof ad, "%s/audio", root);
        if (tc_mkdir(adir) != 0) {
            rc = TC_E_IO;
        } else {
            copy_walk c = { ad, adir, pr, TC_OK };
            tc_dir_list(ad, copy_entry, &c);
            rc = c.rc;
        }
        if (rc != TC_OK) {
            say(err, err_cap, stopped(pr) ? "stopped%s%s" : "the sound files could not all be copied (is the disk full?)%s%s",
                NULL, NULL);
            rm_tree(adir);
        }
    }
    if (rc == TC_OK && tc_rename(part, dst) != 0) {
        rc = TC_E_IO;
        say(err, err_cap, "cannot name the copy %s%s", dst, NULL);
        if (with_audio) rm_tree(adir);
    }
    if (rc == TC_OK) tc_fsync_dir(dir);            /* its name on the disk too, before it counts as made */
    if (rc != TC_OK) {
        tc_remove(part);
        if (err && err_cap && !err[0]) snprintf(err, err_cap, "%s", stopped(pr) ? "stopped" : tc_strerror(rc));
        return rc;
    }
    if (made && made_cap) snprintf(made, made_cap, "%s", dst);
    return TC_OK;
}

/* What a backup cut short leaves in <root>/backups: its database copy still being made (.part,
 * with SQLite's journal beside it) and the audio folder of a copy that never got its name. */
typedef struct { char dir[1200]; int n; } clean_walk;

static int clean_entry(void *ud, const char *name, int is_dir, long long size, long long mtime)
{
    clean_walk *c = ud;
    (void)size;
    (void)mtime;
    char p[1500];
    size_t n = strlen(name);
    static const char *const ends[] = { ".db.part", ".db.part-journal", ".db.part-wal", ".db.part-shm" };
    if (!is_dir && !strncmp(name, "tapes-", 6)) {
        for (size_t i = 0; i < sizeof ends / sizeof *ends; i++) {
            size_t e = strlen(ends[i]);
            if (n > e && !strcmp(name + n - e, ends[i])) {
                snprintf(p, sizeof p, "%s/%s", c->dir, name);
                if (tc_remove(p) == 0) c->n++;
                return 0;
            }
        }
    }
    if (is_dir && n > 12 && !strncmp(name, "tapes-", 6) && !strcmp(name + n - 6, "-audio")) {
        snprintf(p, sizeof p, "%s/%.*s.db", c->dir, (int)(n - 6), name);
        if (tc_path_kind(p) == TC_PATH_NONE) {
            snprintf(p, sizeof p, "%s/%s", c->dir, name);
            rm_tree(p);
            c->n++;
        }
    }
    return 0;
}

int libcare_clean(const char *root)
{
    if (!root) return -1;
    clean_walk c;
    c.n = 0;
    snprintf(c.dir, sizeof c.dir, "%s/" LIBCARE_DIR, root);
    if (tc_dir_list(c.dir, clean_entry, &c) < 0) return 0;
    return c.n;
}

int libcare_prune(const char *root, int keep)
{
    if (!root || keep < 1) return -1;
    backup_list *l = malloc(sizeof *l);
    if (!l) return -1;
    list_backups(root, l);
    int gone = 0;
    for (int i = 0; i < l->n - keep; i++) {
        char p[1300], a[1300];
        snprintf(p, sizeof p, "%s/" LIBCARE_DIR "/%s", root, l->name[i]);
        snprintf(a, sizeof a, "%.*s-audio", (int)(strlen(p) - 3), p);
        if (tc_remove(p) == 0) gone++;
        if (tc_path_kind(a) == TC_PATH_DIR) rm_tree(a);
    }
    free(l);
    return gone;
}

int libcare_due(const char *root, int mode, int64_t now)
{
    if (mode != 2 || !root) return 0;
    backup_list *l = malloc(sizeof *l);
    if (!l) return 0;
    list_backups(root, l);
    int64_t newest = l->n ? l->when[l->n - 1] : 0;
    free(l);
    return !newest || now - newest >= 24 * 3600 || newest > now + 3600;   /* a clock put back: one now */
}

/* ---- the check ---- */

static void show(libcare_report *r, const char *path)
{
    if (r->n_show < LIBCARE_SHOW) snprintf(r->show[r->n_show++], sizeof r->show[0], "%s", path);
}

static int file_there(const char *root, const char *rel)
{
    char p[2400];
    snprintf(p, sizeof p, "%s/%s", root, rel);
    return tc_path_kind(p) == TC_PATH_FILE;
}

int libcare_check(const char *root, const libcare_progress *pr, libcare_report *r, char *err, size_t err_cap)
{
    memset(r, 0, sizeof *r);
    if (err && err_cap) err[0] = 0;
    char src[1200];
    snprintf(src, sizeof src, "%s/" DB_NAME, root ? root : "");
    if (!root || tc_path_kind(src) != TC_PATH_FILE) {
        say(err, err_cap, "there is no %s%s in the library folder", DB_NAME, NULL);
        return TC_E_NOTFOUND;
    }
    sqlite3 *db = NULL;
    if (sqlite3_open_v2(src, &db, SQLITE_OPEN_READONLY, NULL) != SQLITE_OK) {
        say(err, err_cap, "cannot open the database: %s%s", db ? sqlite3_errmsg(db) : "", NULL);
        sqlite3_close(db);
        return TC_E_DB;
    }
    sqlite3_busy_timeout(db, 5000);
    sqlite3_stmt *st = NULL;
    /* the database itself: the first lines of integrity_check ("ok" when all is well) */
    if (sqlite3_prepare_v2(db, "PRAGMA integrity_check(20)", -1, &st, NULL) == SQLITE_OK) {
        size_t o = 0;
        int rows = 0;
        while (sqlite3_step(st) == SQLITE_ROW) {
            const char *t = (const char *)sqlite3_column_text(st, 0);
            if (!t) continue;
            if (!rows && !strcmp(t, "ok")) r->db_ok = 1;
            if (o < sizeof r->db_result - 1)
                o += (size_t)snprintf(r->db_result + o, sizeof r->db_result - o, "%s%s", rows ? "; " : "", t);
            rows++;
        }
        if (!rows) snprintf(r->db_result, sizeof r->db_result, "no answer");
    } else {
        snprintf(r->db_result, sizeof r->db_result, "%s", sqlite3_errmsg(db));
    }
    sqlite3_finalize(st);
    st = NULL;
    /* the files: every side's sound file (and the notes on it), every cleaned copy */
    int64_t total = 0;
    if (sqlite3_prepare_v2(db, "SELECT (SELECT count(*) FROM side) + (SELECT count(*) FROM note)", -1, &st, NULL) ==
            SQLITE_OK && sqlite3_step(st) == SQLITE_ROW)
        total = sqlite3_column_int64(st, 0);
    sqlite3_finalize(st);
    set_total(pr, total);
    int rc = TC_OK;
    if (sqlite3_prepare_v2(db, "SELECT s.original_path, (SELECT count(*) FROM note n WHERE n.side_id = s.id) FROM side s",
                           -1, &st, NULL) == SQLITE_OK) {
        while (sqlite3_step(st) == SQLITE_ROW && !stopped(pr)) {
            const char *p = (const char *)sqlite3_column_text(st, 0);
            r->sides++;
            add_done(pr, 1);
            if (p && *p && !file_there(root, p)) {
                r->missing_originals++;
                r->notes_without_sound += sqlite3_column_int64(st, 1);
                show(r, p);
            }
        }
    } else {
        rc = TC_E_DB;
    }
    sqlite3_finalize(st);
    st = NULL;
    if (rc == TC_OK && sqlite3_prepare_v2(db, "SELECT cleaned_path FROM note", -1, &st, NULL) == SQLITE_OK) {
        while (sqlite3_step(st) == SQLITE_ROW && !stopped(pr)) {
            const char *p = (const char *)sqlite3_column_text(st, 0);
            r->notes++;
            add_done(pr, 1);
            if (p && *p && !file_there(root, p)) {
                r->missing_cleaned++;
                show(r, p);
            }
        }
    } else if (rc == TC_OK) {
        rc = TC_E_DB;
    }
    sqlite3_finalize(st);
    if (rc != TC_OK) say(err, err_cap, "cannot read the library: %s%s", sqlite3_errmsg(db), NULL);
    sqlite3_close(db);
    if (stopped(pr)) {
        say(err, err_cap, "stopped%s%s", NULL, NULL);
        return TC_E_IO;
    }
    return rc;
}
