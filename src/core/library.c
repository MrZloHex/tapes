#include "library.h"

#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "sqlite3.h"
#include "store.h"
#include "tcfile.h"

#define SCHEMA_VERSION 5

/* Statements kept prepared for the next call with the same SQL (stmt_get, stmt_done): the hot
 * paths (a note, its tags, a search, every UPDATE through execf) skip SQLite's parser. */
#define STMT_CACHE 32

struct lib {
    sqlite3 *db;
    char *root;
    struct {
        sqlite3_stmt *st;
        uint32_t hash;          /* of its SQL */
        int busy;               /* handed out, not given back yet */
    } cache[STMT_CACHE];
    unsigned evict;             /* the next entry to make room in when all are taken */
    int wal;                    /* the journal is the WAL (synchronous=NORMAL; FULL for one commit) */
};

/* The cleaning knobs added in version 4 (side's clean_* columns after clean_trim_on), with
 * what an older side gets: every new step off, every value at dsp.h's default. */
#define CLEAN_V4_COLUMNS \
    " clean_level_db REAL NOT NULL DEFAULT -20," \
    " clean_hum_strength INTEGER NOT NULL DEFAULT 100," \
    " clean_lowcut_on INTEGER NOT NULL DEFAULT 0, clean_lowcut_hz INTEGER NOT NULL DEFAULT 80," \
    " clean_highcut_on INTEGER NOT NULL DEFAULT 0, clean_highcut_hz INTEGER NOT NULL DEFAULT 7000," \
    " clean_clarity_on INTEGER NOT NULL DEFAULT 0, clean_clarity_db REAL NOT NULL DEFAULT 3," \
    " clean_click_on INTEGER NOT NULL DEFAULT 0, clean_click_strength INTEGER NOT NULL DEFAULT 50," \
    " clean_gate_on INTEGER NOT NULL DEFAULT 0, clean_gate_db REAL NOT NULL DEFAULT 12"

/* The same columns by name, for the INSERTs: the v4 ones, in order. */
#define CLEAN_V4_NAMES \
    "clean_level_db, clean_hum_strength, clean_lowcut_on, clean_lowcut_hz, clean_highcut_on," \
    " clean_highcut_hz, clean_clarity_on, clean_clarity_db, clean_click_on, clean_click_strength," \
    " clean_gate_on, clean_gate_db"

/* Version 5's columns of note: its word count (-1: not counted) and what was measured of it
 * (meas_at 0: not yet; the levels -200 until then). */
#define NOTE_V5_COLUMNS \
    " words INTEGER NOT NULL DEFAULT -1, meas_at INTEGER NOT NULL DEFAULT 0," \
    " meas_peak REAL NOT NULL DEFAULT -200, meas_rms REAL NOT NULL DEFAULT -200," \
    " meas_lufs REAL NOT NULL DEFAULT -200, meas_floor REAL NOT NULL DEFAULT -200," \
    " meas_snr REAL NOT NULL DEFAULT -200, meas_speech REAL NOT NULL DEFAULT -1," \
    " meas_clipped INTEGER NOT NULL DEFAULT 0, meas_hum INTEGER NOT NULL DEFAULT 0," \
    " meas_hum_orig INTEGER NOT NULL DEFAULT 0, meas_clicks INTEGER NOT NULL DEFAULT -1," \
    " meas_clicks_orig INTEGER NOT NULL DEFAULT -1, meas_cleaned INTEGER NOT NULL DEFAULT 0"

/* The columns of table tape, for a new library and for the version 3 migration. */
#define TAPE_COLUMNS \
    "(id INTEGER PRIMARY KEY," \
    " name TEXT NOT NULL," \
    " cassette TEXT NOT NULL CHECK(cassette IN ('MC-30','MC-60','MC-90'))," \
    " created_at INTEGER NOT NULL);"

static const char *SCHEMA_SQL =
    "CREATE TABLE schema_version(version INTEGER NOT NULL);"
    "CREATE TABLE tape" TAPE_COLUMNS
    "CREATE TABLE side("
    " id INTEGER PRIMARY KEY,"
    " tape_id INTEGER NOT NULL REFERENCES tape(id) ON DELETE CASCADE,"
    " side TEXT NOT NULL CHECK(side IN ('A','B')),"
    " speed_cms REAL NOT NULL,"
    " sample_rate INTEGER NOT NULL,"
    " frames INTEGER NOT NULL,"
    " original_path TEXT NOT NULL,"
    " digitized_at INTEGER NOT NULL,"
    " clean_hiss_on INTEGER NOT NULL, clean_hiss_strength INTEGER NOT NULL,"
    " clean_hum_on INTEGER NOT NULL, clean_hum_f0 INTEGER NOT NULL,"
    " clean_level_on INTEGER NOT NULL,"
    " clean_speed_on INTEGER NOT NULL, clean_speed_coarse REAL NOT NULL,"
    " clean_speed_fine_pct REAL NOT NULL,"
    " clean_trim_on INTEGER NOT NULL,"
    CLEAN_V4_COLUMNS ");"
    "CREATE INDEX side_tape ON side(tape_id);"
    "CREATE TABLE note("
    " id INTEGER PRIMARY KEY,"
    " side_id INTEGER NOT NULL REFERENCES side(id) ON DELETE CASCADE,"
    " idx INTEGER NOT NULL,"
    " title TEXT NOT NULL DEFAULT '',"
    " start_frame INTEGER NOT NULL,"
    " end_frame INTEGER NOT NULL,"
    " cleaned_path TEXT,"
    " recorded_text TEXT NOT NULL DEFAULT '',"
    " notes_text TEXT NOT NULL DEFAULT '',"
    " has_transcript INTEGER NOT NULL DEFAULT 0,"
    " created_at INTEGER NOT NULL,"
    " transcript_model TEXT NOT NULL DEFAULT '',"
    " transcript_lang TEXT NOT NULL DEFAULT '',"
    " transcript_at INTEGER NOT NULL DEFAULT 0,"
    NOTE_V5_COLUMNS ");"
    "CREATE INDEX note_side ON note(side_id, idx);"
    "CREATE TABLE tag(id INTEGER PRIMARY KEY, name TEXT NOT NULL UNIQUE COLLATE NOCASE);"
    "CREATE TABLE note_tag("
    " note_id INTEGER NOT NULL REFERENCES note(id) ON DELETE CASCADE,"
    " tag_id INTEGER NOT NULL REFERENCES tag(id) ON DELETE CASCADE,"
    " PRIMARY KEY(note_id, tag_id));"
    "CREATE INDEX note_tag_tag ON note_tag(tag_id);"
    "CREATE TABLE transcript_segment("
    " note_id INTEGER NOT NULL REFERENCES note(id) ON DELETE CASCADE,"
    " t0_ms INTEGER NOT NULL, t1_ms INTEGER NOT NULL, text TEXT NOT NULL,"
    " unsure TEXT NOT NULL DEFAULT '');"
    "CREATE INDEX transcript_note ON transcript_segment(note_id, t0_ms);"
    "CREATE VIRTUAL TABLE note_fts USING fts5("
    " title, notes_text, tags, transcript, tokenize='unicode61 remove_diacritics 2');";

/* Version 1 -> 2: who made a note's transcript (the model file), in which
 * language, and when (0: not made here, e.g. the demo). */
static const char *MIGRATE_2_SQL =
    "ALTER TABLE note ADD COLUMN transcript_model TEXT NOT NULL DEFAULT '';"
    "ALTER TABLE note ADD COLUMN transcript_lang TEXT NOT NULL DEFAULT '';"
    "ALTER TABLE note ADD COLUMN transcript_at INTEGER NOT NULL DEFAULT 0;"
    "INSERT INTO schema_version VALUES(2);";

/* Version 2 -> 3: the 30-minute cassette (MC-30) in tape's CHECK. SQLite cannot
 * change a CHECK in place, so the table is made again under its own name (the
 * "generalized ALTER TABLE" of the SQLite manual): a copy with every row and
 * id, the old table dropped, the copy renamed. It runs in one transaction with
 * the foreign keys off, so dropping the old table deletes no side; side and
 * pending name the table, not its storage, and refer to the copy afterwards.
 * tape has no index, trigger or view to make again. */
static const char *MIGRATE_3_SQL =
    "CREATE TABLE tape_v3" TAPE_COLUMNS
    "INSERT INTO tape_v3(id, name, cassette, created_at) SELECT id, name, cassette, created_at FROM tape;"
    "DROP TABLE tape;"
    "ALTER TABLE tape_v3 RENAME TO tape;"
    "INSERT INTO schema_version VALUES(3);";

/* Version 3 -> 4: the new cleaning knobs of side (ALTER TABLE ADD COLUMN keeps
 * every row and gives it the defaults). One statement per column. */
#define ADD_COLUMN(def) "ALTER TABLE side ADD COLUMN" def ";"
static const char *MIGRATE_4_SQL =
    ADD_COLUMN(" clean_level_db REAL NOT NULL DEFAULT -20")
    ADD_COLUMN(" clean_hum_strength INTEGER NOT NULL DEFAULT 100")
    ADD_COLUMN(" clean_lowcut_on INTEGER NOT NULL DEFAULT 0")
    ADD_COLUMN(" clean_lowcut_hz INTEGER NOT NULL DEFAULT 80")
    ADD_COLUMN(" clean_highcut_on INTEGER NOT NULL DEFAULT 0")
    ADD_COLUMN(" clean_highcut_hz INTEGER NOT NULL DEFAULT 7000")
    ADD_COLUMN(" clean_clarity_on INTEGER NOT NULL DEFAULT 0")
    ADD_COLUMN(" clean_clarity_db REAL NOT NULL DEFAULT 3")
    ADD_COLUMN(" clean_click_on INTEGER NOT NULL DEFAULT 0")
    ADD_COLUMN(" clean_click_strength INTEGER NOT NULL DEFAULT 50")
    ADD_COLUMN(" clean_gate_on INTEGER NOT NULL DEFAULT 0")
    ADD_COLUMN(" clean_gate_db REAL NOT NULL DEFAULT 12")
    "INSERT INTO schema_version VALUES(4);";

/* Version 4 -> 5: per note its word count and its measurements, per transcript line the words
 * whisper was unsure of. Columns with defaults only: every row stays, and an older program that
 * opens the copy kept beside it (tapes.db.v4.bak) never sees them. The word counts are filled in
 * after (count_all_words), in the same transaction. */
#define NOTE_COLUMN(def) "ALTER TABLE note ADD COLUMN" def ";"
static const char *MIGRATE_5_SQL =
    NOTE_COLUMN(" words INTEGER NOT NULL DEFAULT -1")
    NOTE_COLUMN(" meas_at INTEGER NOT NULL DEFAULT 0")
    NOTE_COLUMN(" meas_peak REAL NOT NULL DEFAULT -200")
    NOTE_COLUMN(" meas_rms REAL NOT NULL DEFAULT -200")
    NOTE_COLUMN(" meas_lufs REAL NOT NULL DEFAULT -200")
    NOTE_COLUMN(" meas_floor REAL NOT NULL DEFAULT -200")
    NOTE_COLUMN(" meas_snr REAL NOT NULL DEFAULT -200")
    NOTE_COLUMN(" meas_speech REAL NOT NULL DEFAULT -1")
    NOTE_COLUMN(" meas_clipped INTEGER NOT NULL DEFAULT 0")
    NOTE_COLUMN(" meas_hum INTEGER NOT NULL DEFAULT 0")
    NOTE_COLUMN(" meas_hum_orig INTEGER NOT NULL DEFAULT 0")
    NOTE_COLUMN(" meas_clicks INTEGER NOT NULL DEFAULT -1")
    NOTE_COLUMN(" meas_clicks_orig INTEGER NOT NULL DEFAULT -1")
    NOTE_COLUMN(" meas_cleaned INTEGER NOT NULL DEFAULT 0")
    "ALTER TABLE transcript_segment ADD COLUMN unsure TEXT NOT NULL DEFAULT '';"
    "INSERT INTO schema_version VALUES(5);";

/* Added after version 1; older programs simply ignore it. */
static const char *PENDING_SQL =
    "CREATE TABLE IF NOT EXISTS pending("
    " id INTEGER PRIMARY KEY CHECK(id=1),"
    " tape_id INTEGER NOT NULL REFERENCES tape(id) ON DELETE CASCADE,"
    " side TEXT NOT NULL CHECK(side IN ('A','B')),"
    " speed_cms REAL NOT NULL,"
    " path TEXT NOT NULL,"
    " sample_rate INTEGER NOT NULL,"
    " created_at INTEGER NOT NULL);"
    /* the side recorded after it (a copy with auto reverse: side B after side A), pending once the
     * pending side is saved or discarded */
    "CREATE TABLE IF NOT EXISTS pending_next("
    " id INTEGER PRIMARY KEY CHECK(id=1),"
    " tape_id INTEGER NOT NULL REFERENCES tape(id) ON DELETE CASCADE,"
    " side TEXT NOT NULL CHECK(side IN ('A','B')),"
    " speed_cms REAL NOT NULL,"
    " path TEXT NOT NULL,"
    " sample_rate INTEGER NOT NULL,"
    " created_at INTEGER NOT NULL);"
    /* after an unexpected stop (lib_sweep, lib_draft_*, lib_tr_*): files on their way into or out of
     * the library (removed unless a row names them), the Review work on the pending side not saved
     * yet, the notes speech to text was asked for and has not done */
    "CREATE TABLE IF NOT EXISTS loose(path TEXT PRIMARY KEY, added_at INTEGER NOT NULL);"
    "CREATE TABLE IF NOT EXISTS review_draft("
    " id INTEGER PRIMARY KEY CHECK(id=1),"
    " path TEXT NOT NULL, frames INTEGER NOT NULL, data TEXT NOT NULL, saved_at INTEGER NOT NULL);"
    /* a saved side open in Review again (lib_side_reopen): the pending side when there is no other. In a
     * table of its own, as an older program would take it in pending for a recording, and Discard its file */
    "CREATE TABLE IF NOT EXISTS reopened("
    " id INTEGER PRIMARY KEY CHECK(id=1),"
    " side_id INTEGER NOT NULL REFERENCES side(id) ON DELETE CASCADE);"
    "CREATE TABLE IF NOT EXISTS tr_wanted(seq INTEGER PRIMARY KEY,"
    " note_id INTEGER NOT NULL UNIQUE REFERENCES note(id) ON DELETE CASCADE, added_at INTEGER NOT NULL);";

/* The pending side is done with: the next one (if any) takes its place; the Review work on it goes. */
static const char *PENDING_DONE_SQL =
    "DELETE FROM review_draft;"
    "DELETE FROM reopened;"
    "DELETE FROM pending;"
    "INSERT INTO pending(id, tape_id, side, speed_cms, path, sample_rate, created_at)"
    " SELECT 1, tape_id, side, speed_cms, path, sample_rate, created_at FROM pending_next;"
    "DELETE FROM pending_next;";

/* ---- small helpers ---- */

static char *dup_str(const char *s)
{
    size_t n = strlen(s) + 1;
    char *p = malloc(n);
    if (p) memcpy(p, s, n);
    return p;
}

static int run(lib *l, const char *sql)
{
    return sqlite3_exec(l->db, sql, NULL, NULL, NULL) == SQLITE_OK ? TC_OK : TC_E_DB;
}

/* Binds by format: i = int64, d = double, t = text (NULL binds SQL NULL). */
static int bind_args(sqlite3_stmt *st, const char *fmt, va_list ap)
{
    for (int i = 1; *fmt; fmt++, i++) {
        int rc;
        if (*fmt == 'i') rc = sqlite3_bind_int64(st, i, va_arg(ap, int64_t));
        else if (*fmt == 'd') rc = sqlite3_bind_double(st, i, va_arg(ap, double));
        else {
            const char *s = va_arg(ap, const char *);
            rc = s ? sqlite3_bind_text(st, i, s, -1, SQLITE_TRANSIENT) : sqlite3_bind_null(st, i);
        }
        if (rc != SQLITE_OK) return TC_E_DB;
    }
    return TC_OK;
}

static uint32_t sql_hash(const char *s)
{
    uint32_t h = 2166136261u;
    for (; *s; s++) h = (h ^ (unsigned char)*s) * 16777619u;
    return h;
}

/* A statement for sql: the one kept from an earlier call when it is free, else a new one that is kept
 * (or, with every place taken by statements in use, one that stmt_done finalizes). */
static int stmt_get(lib *l, sqlite3_stmt **st, const char *sql)
{
    uint32_t h = sql_hash(sql);
    int room = -1;
    for (int i = 0; i < STMT_CACHE; i++) {
        if (!l->cache[i].st) {
            if (room < 0) room = i;
            continue;
        }
        if (!l->cache[i].busy && l->cache[i].hash == h && !strcmp(sqlite3_sql(l->cache[i].st), sql)) {
            l->cache[i].busy = 1;
            *st = l->cache[i].st;
            return TC_OK;
        }
    }
    for (int k = 0; room < 0 && k < STMT_CACHE; k++) {
        int i = (int)(l->evict++ % STMT_CACHE);
        if (!l->cache[i].busy) {
            sqlite3_finalize(l->cache[i].st);
            l->cache[i].st = NULL;
            room = i;
        }
    }
    if (sqlite3_prepare_v3(l->db, sql, -1, room >= 0 ? SQLITE_PREPARE_PERSISTENT : 0, st, NULL) != SQLITE_OK) {
        sqlite3_finalize(*st);
        *st = NULL;
        return TC_E_DB;
    }
    if (room >= 0) {
        l->cache[room].st = *st;
        l->cache[room].hash = h;
        l->cache[room].busy = 1;
    }
    return TC_OK;
}

/* Gives back a statement from stmt_get: reset (so it holds no read transaction open) and unbound. */
static void stmt_done(lib *l, sqlite3_stmt *st)
{
    if (!st) return;
    for (int i = 0; i < STMT_CACHE; i++)
        if (l->cache[i].st == st) {
            sqlite3_reset(st);
            sqlite3_clear_bindings(st);
            l->cache[i].busy = 0;
            return;
        }
    sqlite3_finalize(st);
}

static void stmt_cache_free(lib *l)
{
    for (int i = 0; i < STMT_CACHE; i++) {
        sqlite3_finalize(l->cache[i].st);
        l->cache[i].st = NULL;
        l->cache[i].busy = 0;
    }
}

/* stmt_get and the arguments bound like prepare(); give it back with stmt_done. */
static int cached(lib *l, sqlite3_stmt **st, const char *sql, const char *fmt, ...)
{
    va_list ap;
    if (stmt_get(l, st, sql) != TC_OK) return TC_E_DB;
    va_start(ap, fmt);
    int rc = bind_args(*st, fmt, ap);
    va_end(ap);
    if (rc != TC_OK) { stmt_done(l, *st); *st = NULL; }
    return rc;
}

static int prepare(lib *l, sqlite3_stmt **st, const char *sql, const char *fmt, ...)
{
    va_list ap;
    if (sqlite3_prepare_v2(l->db, sql, -1, st, NULL) != SQLITE_OK) return TC_E_DB;
    va_start(ap, fmt);
    int rc = bind_args(*st, fmt, ap);
    va_end(ap);
    if (rc != TC_OK) { sqlite3_finalize(*st); *st = NULL; }
    return rc;
}

/* Runs a statement that returns no rows. */
static int execf(lib *l, const char *sql, const char *fmt, ...)
{
    sqlite3_stmt *st;
    va_list ap;
    if (stmt_get(l, &st, sql) != TC_OK) return TC_E_DB;
    va_start(ap, fmt);
    int rc = bind_args(st, fmt, ap);
    va_end(ap);
    if (rc == TC_OK && sqlite3_step(st) != SQLITE_DONE) rc = TC_E_DB;
    stmt_done(l, st);
    return rc;
}

static int tx_begin(lib *l) { return run(l, "BEGIN IMMEDIATE"); }

/* The next commit on the disk before it returns (on), or only in the WAL as usual (off): for the
 * commits that files are removed after (Save, Discard, a delete), so a power cut never leaves a row
 * naming a file that went. One fsync of tapes.db-wal; nothing in the rollback journal's mode, which
 * syncs every commit anyway. */
static void sync_full(lib *l, int on)
{
    if (l->wal) run(l, on ? "PRAGMA synchronous=FULL" : "PRAGMA synchronous=NORMAL");
}

/* Inside a transaction: the files in paths are on their way out (lib_sweep removes any left). */
static int loose_paths(lib *l, const lib_paths *paths);

static int tx_end(lib *l, int rc)
{
    if (rc == TC_OK) rc = run(l, "COMMIT");
    if (rc != TC_OK) sqlite3_exec(l->db, "ROLLBACK", NULL, NULL, NULL);
    return rc;
}

static int note_exists(lib *l, int64_t id)
{
    sqlite3_stmt *st;
    if (cached(l, &st, "SELECT 1 FROM note WHERE id=?1", "i", id) != TC_OK) return TC_E_DB;
    int rc = sqlite3_step(st);
    stmt_done(l, st);
    return rc == SQLITE_ROW ? TC_OK : (rc == SQLITE_DONE ? TC_E_NOTFOUND : TC_E_DB);
}

static const char *nz(const char *s) { return s ? s : ""; }
static char *col_dup(sqlite3_stmt *st, int i);

/* mkdir that accepts an existing directory (UTF-8 path on every platform). */
static int ensure_dir(const char *path)
{
    return tc_mkdir(path) == 0 ? TC_OK : TC_E_IO;
}

/* The first column of the first row of sql as an int (-1: no row). */
static int query_int(lib *l, const char *sql, int *out)
{
    sqlite3_stmt *st;
    int rc = prepare(l, &st, sql, "");
    if (rc != TC_OK) return rc;
    int s = sqlite3_step(st);
    *out = s == SQLITE_ROW ? sqlite3_column_int(st, 0) : -1;
    sqlite3_finalize(st);
    return s == SQLITE_ROW || s == SQLITE_DONE ? TC_OK : TC_E_DB;
}

/* After a migration, inside its transaction: no broken link between the
 * tables (foreign_key_check returns none) and integrity_check says just "ok". */
static int check_database(lib *l)
{
    sqlite3_stmt *st;
    int rc = prepare(l, &st, "PRAGMA foreign_key_check", "");
    if (rc != TC_OK) return rc;
    int s = sqlite3_step(st);
    sqlite3_finalize(st);
    if (s != SQLITE_DONE) return TC_E_DB;
    rc = prepare(l, &st, "PRAGMA integrity_check", "");
    if (rc != TC_OK) return rc;
    const unsigned char *v = sqlite3_step(st) == SQLITE_ROW ? sqlite3_column_text(st, 0) : NULL;
    int ok = v && !strcmp((const char *)v, "ok") && sqlite3_step(st) == SQLITE_DONE;
    sqlite3_finalize(st);
    return ok ? TC_OK : TC_E_DB;
}

int64_t lib_count_words(const char *text)
{
    int64_t n = 0;
    if (!text) return 0;
    for (const unsigned char *p = (const unsigned char *)text; *p;) {
        while (*p && *p <= ' ') p++;
        int word = 0;
        while (*p > ' ') {
            unsigned char c = *p++;
            if (c >= 0x80 || (c >= '0' && c <= '9') || ((c | 0x20) >= 'a' && (c | 0x20) <= 'z')) word = 1;
        }
        n += word;
    }
    return n;
}

/* A note's word count from its transcript lines, stored (inside a transaction). */
static int count_words(lib *l, int64_t note_id)
{
    sqlite3_stmt *st;
    int rc = prepare(l, &st, "SELECT text FROM transcript_segment WHERE note_id=?1", "i", note_id);
    if (rc != TC_OK) return rc;
    int64_t n = 0;
    int s;
    while ((s = sqlite3_step(st)) == SQLITE_ROW) n += lib_count_words((const char *)sqlite3_column_text(st, 0));
    sqlite3_finalize(st);
    if (s != SQLITE_DONE) return TC_E_DB;
    return execf(l, "UPDATE note SET words=?2 WHERE id=?1", "ii", note_id, n);
}

/* Every note's word count (the version 5 migration). */
static int count_all_words(lib *l)
{
    sqlite3_stmt *st;
    int rc = prepare(l, &st, "SELECT id FROM note", "");
    if (rc != TC_OK) return rc;
    int64_t *ids = NULL;
    size_t n = 0, cap = 0;
    int s;
    while ((s = sqlite3_step(st)) == SQLITE_ROW) {
        if (n == cap) {
            size_t nc = cap ? cap * 2 : 64;
            int64_t *nv = realloc(ids, nc * sizeof *nv);
            if (!nv) { rc = TC_E_NOMEM; break; }
            ids = nv;
            cap = nc;
        }
        ids[n++] = sqlite3_column_int64(st, 0);
    }
    sqlite3_finalize(st);
    if (rc == TC_OK && s != SQLITE_DONE) rc = TC_E_DB;
    for (size_t i = 0; rc == TC_OK && i < n; i++) rc = count_words(l, ids[i]);
    free(ids);
    return rc;
}

/* Brings a library of an older version up to SCHEMA_VERSION in one
 * transaction: all of it or, on any failure, nothing (the file stays as it
 * was). The foreign keys are off meanwhile (SQLite ignores that pragma inside
 * a transaction, hence before it) and checked before the commit. */
static int migrate(lib *l, int version)
{
    int fk = -1;
    int rc = run(l, "PRAGMA foreign_keys=OFF");
    if (rc == TC_OK) rc = query_int(l, "PRAGMA foreign_keys", &fk);
    if (rc == TC_OK && fk != 0) rc = TC_E_DB;           /* else dropping tape would delete its sides */
    if (rc == TC_OK) {
        rc = tx_begin(l);
        if (rc == TC_OK) {
            if (version < 2) rc = run(l, MIGRATE_2_SQL);
            if (rc == TC_OK && version < 3) rc = run(l, MIGRATE_3_SQL);
            if (rc == TC_OK && version < 4) rc = run(l, MIGRATE_4_SQL);
            if (rc == TC_OK) rc = run(l, MIGRATE_5_SQL);
            if (rc == TC_OK) rc = count_all_words(l);
            if (rc == TC_OK) rc = check_database(l);
            rc = tx_end(l, rc);
        }
    }
    if (run(l, "PRAGMA foreign_keys=ON") != TC_OK) rc = TC_E_DB;
    return rc;
}

/* Whether path is a whole copy of a library at version: a file SQLite opens, reads that version
 * from and finds sound. */
static int backup_ok(const char *path, int version)
{
    if (tc_path_kind(path) != TC_PATH_FILE) return 0;
    sqlite3 *db = NULL;
    sqlite3_stmt *st = NULL;
    int ok = sqlite3_open_v2(path, &db, SQLITE_OPEN_READONLY, NULL) == SQLITE_OK &&
             sqlite3_prepare_v2(db, "SELECT max(version) FROM schema_version", -1, &st, NULL) == SQLITE_OK &&
             sqlite3_step(st) == SQLITE_ROW && sqlite3_column_int(st, 0) == version;
    sqlite3_finalize(st);
    st = NULL;
    if (ok) {
        const unsigned char *r;
        ok = sqlite3_prepare_v2(db, "PRAGMA quick_check", -1, &st, NULL) == SQLITE_OK && sqlite3_step(st) == SQLITE_ROW &&
             (r = sqlite3_column_text(st, 0)) && !strcmp((const char *)r, "ok");
        sqlite3_finalize(st);
    }
    sqlite3_close(db);
    return ok;
}

/* Why a file step failed, from errno (0: what), into why; whether the disk is full. */
static int file_why(const char *what, char *why, size_t cap)
{
    int e = errno;
    snprintf(why, cap, "%s", e ? strerror(e) : what);
    return e == ENOSPC;
}

/* A copy of the library as it was before it is brought up to SCHEMA_VERSION, once per older
 * version (db_path.v<version>.bak): a migration that went wrong in a way no check sees can be
 * undone, and an older version of the app can still open the copy. A copy already there is kept
 * if it is whole; anything else there (empty, cut short, of another version) is made again. The
 * copy is written beside it (.part) and put in its place only when it is whole. Without it the
 * library is not migrated: TC_E_IO, and why says so (when not NULL): the free space it needs when
 * the disk is full, else the reason. */
static int backup_before_migrate(lib *l, const char *db_path, int version, char *why, size_t cap_why)
{
    size_t cap = strlen(db_path) + 32;
    char *bak = malloc(cap), *part = malloc(cap);
    int rc = bak && part ? TC_OK : TC_E_NOMEM;
    if (rc == TC_OK) {
        snprintf(bak, cap, "%s.v%d.bak", db_path, version);
        snprintf(part, cap, "%s.part", bak);
    }
    if (rc == TC_OK && !backup_ok(bak, version)) {
        if (tc_path_kind(part) != TC_PATH_DIR) tc_remove(part);    /* a stale one (or a dangling link) */
        char *q = sqlite3_mprintf("VACUUM INTO %Q", part), reason[256] = "";
        int full = 0;
        if (!q) rc = TC_E_NOMEM;
        else if (sqlite3_exec(l->db, q, NULL, NULL, NULL) != SQLITE_OK) {
            rc = TC_E_IO;
            full = (sqlite3_extended_errcode(l->db) & 0xff) == SQLITE_FULL;
            snprintf(reason, sizeof reason, "%s", sqlite3_errmsg(l->db));
        }
        sqlite3_free(q);
        if (rc == TC_OK) {                  /* on the disk before it takes the name */
            errno = 0;
            FILE *f = tc_fopen(part, "r+b");
            if (!f || tc_fsync(f) != 0) {
                rc = TC_E_IO;
                full = file_why("it could not be written to the disk", reason, sizeof reason);
            }
            errno = 0;
            if (f && fclose(f) != 0 && rc == TC_OK) {
                rc = TC_E_IO;
                full = file_why("it could not be written to the disk", reason, sizeof reason);
            }
        }
        if (rc == TC_OK && !backup_ok(part, version)) {
            rc = TC_E_IO;
            snprintf(reason, sizeof reason, "the copy did not read back whole");
        }
        errno = 0;
        if (rc == TC_OK && tc_rename(part, bak) != 0) {
            rc = TC_E_IO;
            full = file_why("it could not be put in its place", reason, sizeof reason);
        }
        if (rc != TC_OK && tc_path_kind(part) == TC_PATH_FILE) tc_remove(part);
        if (rc == TC_E_IO && why && cap_why) {
            const char *name = bak;
            for (const char *c = bak; *c; c++) if (*c == '/' || *c == '\\') name = c + 1;
            /* the copy is the library less its free pages: what it takes on the disk */
            int64_t bytes = 0;
            sqlite3_stmt *st = NULL;
            if (full && sqlite3_prepare_v2(l->db, "SELECT (SELECT page_count FROM pragma_page_count)"
                                           " - (SELECT freelist_count FROM pragma_freelist_count),"
                                           " (SELECT page_size FROM pragma_page_size)", -1, &st, NULL) == SQLITE_OK &&
                sqlite3_step(st) == SQLITE_ROW)
                bytes = sqlite3_column_int64(st, 0) * sqlite3_column_int64(st, 1);
            sqlite3_finalize(st);
            long long mb = (long long)((bytes + (1 << 20) - 1) >> 20);
            if (full)
                snprintf(why, cap_why, "Cannot make the backup %s before upgrading the library (needs about %lld MB free)",
                         name, mb > 0 ? mb : 1);
            else
                snprintf(why, cap_why, "Cannot make the backup %s before upgrading the library: %s", name,
                         reason[0] ? reason : "unknown error");
        }
    }
    free(bak);
    free(part);
    return rc;
}

/* The journal mode a pragma leaves (lower case) in mode; 0 when it fails. */
static int journal_pragma(lib *l, const char *sql, char *mode, size_t cap)
{
    sqlite3_stmt *st;
    mode[0] = 0;
    if (sqlite3_prepare_v2(l->db, sql, -1, &st, NULL) != SQLITE_OK) return 0;
    int ok = sqlite3_step(st) == SQLITE_ROW;
    if (ok) snprintf(mode, cap, "%s", nz((const char *)sqlite3_column_text(st, 0)));
    sqlite3_finalize(st);
    for (char *c = mode; *c; c++) *c = (char)tolower((unsigned char)*c);
    return ok;
}

/* While open, the library writes ahead (WAL) with synchronous=NORMAL: a change is an append to
 * tapes.db-wal without waiting for the disk (the rollback journal with FULL sync took 4 ms an UPDATE
 * on the UI thread, 300 ms while the disk was busy). A crash or a power cut may lose the last changes,
 * never the file. Where WAL cannot be had (a file system without the shared memory it needs, as some
 * network shares) the rollback journal as before; a library left in WAL mode there is opened alone
 * (exclusive locking) once to put it back. The mode stays in tapes.db: opened again, nothing is
 * written. */
static int journal_open(lib *l)
{
    char mode[16];
    if (journal_pragma(l, "PRAGMA journal_mode=WAL", mode, sizeof mode) && !strcmp(mode, "wal")) {
        l->wal = 1;
        return run(l, "PRAGMA synchronous=NORMAL");
    }
    if (journal_pragma(l, "PRAGMA journal_mode=DELETE", mode, sizeof mode) && !strcmp(mode, "delete")) return TC_OK;
    if (run(l, "PRAGMA locking_mode=EXCLUSIVE") == TC_OK &&
        journal_pragma(l, "PRAGMA journal_mode=DELETE", mode, sizeof mode) && !strcmp(mode, "delete"))
        return run(l, "PRAGMA locking_mode=NORMAL");
    return TC_E_DB;
}

int lib_open(const char *root, lib **out) { return lib_open_why(root, out, NULL, 0); }

int lib_open_why(const char *root, lib **out, char *why, size_t cap_why)
{
    if (why && cap_why) why[0] = 0;
    if (!root || !out) return TC_E_ARG;
    lib *l = calloc(1, sizeof *l);
    if (!l) return TC_E_NOMEM;
    size_t rl = strlen(root);
    l->root = malloc(rl + 16);
    char *sub = malloc(rl + 16);
    if (!l->root || !sub) { free(sub); lib_close(l); return TC_E_NOMEM; }
    memcpy(l->root, root, rl + 1);

    int rc = ensure_dir(root);
    if (rc == TC_OK) { snprintf(sub, rl + 16, "%s/audio", root); rc = ensure_dir(sub); }
    if (rc == TC_OK) {
        snprintf(sub, rl + 16, "%s/tapes.db", root);
        if (sqlite3_open(sub, &l->db) != SQLITE_OK) rc = TC_E_DB;
        /* another copy of the app (or a backup tool) holding the file: wait a little, do not fail at once */
        else sqlite3_busy_timeout(l->db, 3000);
    }
    if (rc == TC_OK) rc = run(l, "PRAGMA foreign_keys=ON;");
    if (rc == TC_OK) rc = journal_open(l);

    /* create the schema on first use, refuse databases from the future */
    if (rc == TC_OK) {
        sqlite3_stmt *st;
        rc = prepare(l, &st, "SELECT 1 FROM sqlite_master WHERE name='schema_version'", "");
        if (rc == TC_OK) {
            int found = sqlite3_step(st) == SQLITE_ROW;
            sqlite3_finalize(st);
            if (!found) {
                char ins[64];
                snprintf(ins, sizeof ins, "INSERT INTO schema_version VALUES(%d);", SCHEMA_VERSION);
                rc = tx_begin(l);
                if (rc == TC_OK) rc = run(l, SCHEMA_SQL);
                if (rc == TC_OK) rc = run(l, ins);
                rc = tx_end(l, rc);
            } else {
                int version = 0;
                rc = prepare(l, &st, "SELECT max(version) FROM schema_version", "");
                if (rc == TC_OK) {
                    if (sqlite3_step(st) != SQLITE_ROW) rc = TC_E_DB;
                    else version = sqlite3_column_int(st, 0);
                    sqlite3_finalize(st);
                }
                if (rc == TC_OK && (version < 1 || version > SCHEMA_VERSION)) rc = TC_E_DB;
                if (rc == TC_OK && version < SCHEMA_VERSION) {
                    rc = backup_before_migrate(l, sub, version, why, cap_why);
                    if (rc == TC_OK) rc = migrate(l, version);
                }
            }
        }
    }
    free(sub);
    if (rc == TC_OK) rc = run(l, PENDING_SQL);
    if (rc == TC_E_DB && why && cap_why && !why[0] && l->db) {
        int ec = sqlite3_extended_errcode(l->db) & 0xFF;
        if (ec == SQLITE_CORRUPT || ec == SQLITE_NOTADB)
            snprintf(why, cap_why, "the database tapes.db is damaged (%s)", sqlite3_errmsg(l->db));
    }
    if (rc != TC_OK) { lib_close(l); return rc; }
    *out = l;
    return TC_OK;
}

void lib_close(lib *l)
{
    if (!l) return;
    if (l->db) {
        /* every statement finalized, so the close goes through: the last connection to close puts the
         * WAL into tapes.db and removes tapes.db-wal and -shm, and the folder of a closed library is
         * whole as it is (a copy of it is a backup) */
        stmt_cache_free(l);
        sqlite3_close(l->db);
    }
    free(l->root);
    free(l);
}

const char *lib_root(const lib *l) { return l->root; }
const char *lib_errmsg(const lib *l) { return sqlite3_errmsg(l->db); }

/* ---- index maintenance ---- */

/* Rebuilds the FTS row of a note from the tables. */
static int reindex_note(lib *l, int64_t id)
{
    int rc = execf(l, "DELETE FROM note_fts WHERE rowid=?1", "i", id);
    if (rc != TC_OK) return rc;
    return execf(l,
        "INSERT INTO note_fts(rowid, title, notes_text, tags, transcript) "
        "SELECT n.id, n.title, n.notes_text,"
        " COALESCE((SELECT group_concat(t.name, ' ') FROM note_tag nt JOIN tag t ON t.id=nt.tag_id"
        "           WHERE nt.note_id=n.id), ''),"
        " COALESCE((SELECT group_concat(text, ' ') FROM"
        "           (SELECT text FROM transcript_segment WHERE note_id=n.id ORDER BY t0_ms)), '')"
        " FROM note n WHERE n.id=?1", "i", id);
}

static int drop_orphan_tags(lib *l)
{
    return run(l, "DELETE FROM tag WHERE id NOT IN (SELECT tag_id FROM note_tag)");
}

/* ---- tapes ---- */

int lib_cassette_minutes(const char *cassette)
{
    static const struct { const char *name; int minutes; } known[] = {
        { "MC-30", 15 }, { "MC-60", 30 }, { "MC-90", 45 },
    };
    for (size_t i = 0; cassette && i < sizeof known / sizeof *known; i++)
        if (!strcmp(cassette, known[i].name)) return known[i].minutes;
    return 0;
}

int lib_tape_create(lib *l, const char *name, const char *cassette, int64_t *id)
{
    if (!l || !name || !lib_cassette_minutes(cassette)) return TC_E_ARG;
    int rc = execf(l, "INSERT INTO tape(name, cassette, created_at) VALUES(?1,?2,?3)",
                   "tti", name, cassette, (int64_t)time(NULL));
    if (rc == TC_OK && id) *id = sqlite3_last_insert_rowid(l->db);
    return rc;
}

int lib_tape_rename(lib *l, int64_t id, const char *name)
{
    if (!l || !name) return TC_E_ARG;
    int rc = execf(l, "UPDATE tape SET name=?2 WHERE id=?1", "it", id, name);
    if (rc == TC_OK && sqlite3_changes(l->db) == 0) rc = TC_E_NOTFOUND;
    return rc;
}

int lib_tape_set_cassette(lib *l, int64_t id, const char *cassette)
{
    if (!l || !lib_cassette_minutes(cassette)) return TC_E_ARG;
    int rc = execf(l, "UPDATE tape SET cassette=?2 WHERE id=?1", "it", id, cassette);
    if (rc == TC_OK && sqlite3_changes(l->db) == 0) rc = TC_E_NOTFOUND;
    return rc;
}

int lib_tapes_list(lib *l, lib_tape **out, size_t *n)
{
    sqlite3_stmt *st;
    if (!l || !out || !n) return TC_E_ARG;
    int rc = prepare(l, &st,
        "SELECT t.id, t.name, t.cassette, t.created_at,"
        " (SELECT count(*) FROM note nn JOIN side s ON s.id=nn.side_id WHERE s.tape_id=t.id)"
        " FROM tape t ORDER BY t.id", "");
    if (rc != TC_OK) return rc;
    lib_tape *v = NULL;
    size_t cnt = 0, cap = 0;
    int step;
    while ((step = sqlite3_step(st)) == SQLITE_ROW) {
        if (cnt == cap) {
            size_t nc = cap ? cap * 2 : 16;
            lib_tape *nv = realloc(v, nc * sizeof *v);
            if (!nv) { rc = TC_E_NOMEM; break; }
            v = nv; cap = nc;
        }
        lib_tape *t = &v[cnt];
        t->id = sqlite3_column_int64(st, 0);
        t->name = dup_str(nz((const char *)sqlite3_column_text(st, 1)));
        snprintf(t->cassette, sizeof t->cassette, "%s", nz((const char *)sqlite3_column_text(st, 2)));
        t->created_at = sqlite3_column_int64(st, 3);
        t->note_count = sqlite3_column_int64(st, 4);
        cnt++;
        if (!t->name) { rc = TC_E_NOMEM; break; }
    }
    if (rc == TC_OK && step != SQLITE_DONE) rc = TC_E_DB;
    sqlite3_finalize(st);
    if (rc != TC_OK) { lib_tapes_free(v, cnt); return rc; }
    *out = v;
    *n = cnt;
    return TC_OK;
}

void lib_tapes_free(lib_tape *v, size_t n)
{
    for (size_t i = 0; i < n; i++) free(v[i].name);
    free(v);
}

/* ---- sides and notes ---- */

static int side_add(lib *l, const lib_side_new *s, const lib_note_new *notes, size_t n_notes,
                    int64_t *side_id, int64_t *note_ids, int clear_pending)
{
    if (!l || !s || !s->original_path || (n_notes && !notes)) return TC_E_ARG;
    if ((s->side != 'A' && s->side != 'B') || s->sample_rate <= 0 || s->frames < 0) return TC_E_ARG;

    int64_t now = (int64_t)time(NULL);
    const clean_settings *c = &s->clean;
    sync_full(l, 1);                    /* Save removes files once this is in (the WAV, a format's copy) */
    int rc = tx_begin(l);
    if (rc != TC_OK) { sync_full(l, 0); return rc; }
    if (clear_pending) rc = run(l, PENDING_DONE_SQL);
    char side_str[2] = { s->side, 0 };
    if (rc == TC_OK) rc = execf(l,
        "INSERT INTO side(tape_id, side, speed_cms, sample_rate, frames, original_path, digitized_at,"
        " clean_hiss_on, clean_hiss_strength, clean_hum_on, clean_hum_f0, clean_level_on,"
        " clean_speed_on, clean_speed_coarse, clean_speed_fine_pct, clean_trim_on, "
        CLEAN_V4_NAMES ")"
        " VALUES(?1,?2,?3,?4,?5,?6,?7,?8,?9,?10,?11,?12,?13,?14,?15,?16,"
        "?17,?18,?19,?20,?21,?22,?23,?24,?25,?26,?27,?28)",
        "itdiitiiiiiiiddidiiiiiidiiid", s->tape_id, side_str, s->speed_cms, (int64_t)s->sample_rate, s->frames,
        s->original_path, s->digitized_at ? s->digitized_at : now,
        (int64_t)c->hiss_on, (int64_t)c->hiss_strength, (int64_t)c->hum_on, (int64_t)c->hum_f0,
        (int64_t)c->level_on, (int64_t)c->speed_on, c->speed_coarse, c->speed_fine_pct,
        (int64_t)c->trim_on, c->level_db, (int64_t)c->hum_strength,
        (int64_t)c->lowcut_on, (int64_t)c->lowcut_hz, (int64_t)c->highcut_on, (int64_t)c->highcut_hz,
        (int64_t)c->clarity_on, c->clarity_db, (int64_t)c->click_on, (int64_t)c->click_strength,
        (int64_t)c->gate_on, c->gate_db);
    int64_t sid = rc == TC_OK ? sqlite3_last_insert_rowid(l->db) : 0;

    for (size_t i = 0; rc == TC_OK && i < n_notes; i++) {
        const lib_note_new *nn = &notes[i];
        rc = execf(l,
            "INSERT INTO note(side_id, idx, title, start_frame, end_frame, cleaned_path,"
            " recorded_text, notes_text, created_at) VALUES(?1,?2,?3,?4,?5,?6,?7,?8,?9)",
            "iitiittti", sid, (int64_t)(i + 1), nz(nn->title), nn->start_frame, nn->end_frame,
            nn->cleaned_path, nz(nn->recorded_text), nz(nn->notes_text), now);
        if (rc != TC_OK) break;
        int64_t nid = sqlite3_last_insert_rowid(l->db);
        if (note_ids) note_ids[i] = nid;
        rc = reindex_note(l, nid);
    }
    rc = tx_end(l, rc);
    sync_full(l, 0);
    if (rc == TC_OK && side_id) *side_id = sid;
    return rc;
}

int lib_side_add(lib *l, const lib_side_new *s, const lib_note_new *notes, size_t n_notes,
                 int64_t *side_id, int64_t *note_ids)
{
    return side_add(l, s, notes, n_notes, side_id, note_ids, 0);
}

int lib_side_add_pending(lib *l, const lib_side_new *s, const lib_note_new *notes, size_t n_notes,
                         int64_t *side_id, int64_t *note_ids)
{
    return side_add(l, s, notes, n_notes, side_id, note_ids, 1);
}

/* ---- pending side ---- */

int lib_pending_set(lib *l, const lib_pending *p)
{
    if (!l || !p || !p->path || (p->side != 'A' && p->side != 'B') || p->sample_rate <= 0) return TC_E_ARG;
    char side_str[2] = { p->side, 0 };
    return execf(l,
        "INSERT OR REPLACE INTO pending(id, tape_id, side, speed_cms, path, sample_rate, created_at)"
        " VALUES(1,?1,?2,?3,?4,?5,?6)", "itdtii", p->tape_id, side_str, p->speed_cms, p->path,
        (int64_t)p->sample_rate, p->created_at ? p->created_at : (int64_t)time(NULL));
}

static int pending_get(lib *l, lib_pending *out, int next);

int lib_pending_get(lib *l, lib_pending *out) { return pending_get(l, out, 0); }
int lib_pending_get_next(lib *l, lib_pending *out) { return pending_get(l, out, 1); }

static int pending_get(lib *l, lib_pending *out, int next)
{
    sqlite3_stmt *st;
    if (!l || !out) return TC_E_ARG;
    memset(out, 0, sizeof *out);
    int rc = prepare(l, &st, next ? "SELECT tape_id, side, speed_cms, path, sample_rate, created_at"
                                    " FROM pending_next WHERE id=1"
                                  : "SELECT tape_id, side, speed_cms, path, sample_rate, created_at"
                                    " FROM pending WHERE id=1 UNION ALL"
                                    " SELECT s.tape_id, s.side, s.speed_cms, s.original_path, s.sample_rate, s.digitized_at"
                                    " FROM reopened r JOIN side s ON s.id=r.side_id WHERE NOT EXISTS (SELECT 1 FROM pending)", "");
    if (rc != TC_OK) return rc;
    int step = sqlite3_step(st);
    if (step == SQLITE_ROW) {
        const char *side = (const char *)sqlite3_column_text(st, 1);
        out->tape_id = sqlite3_column_int64(st, 0);
        out->side = side ? side[0] : 'A';
        out->speed_cms = sqlite3_column_double(st, 2);
        out->path = col_dup(st, 3);
        out->sample_rate = sqlite3_column_int(st, 4);
        out->created_at = sqlite3_column_int64(st, 5);
        rc = out->path ? TC_OK : TC_E_NOMEM;
    } else {
        rc = step == SQLITE_DONE ? TC_E_NOTFOUND : TC_E_DB;
    }
    sqlite3_finalize(st);
    return rc;
}

int lib_pending_clear(lib *l)
{
    if (!l) return TC_E_ARG;
    sync_full(l, 1);                    /* its file is removed next (Discard) */
    int rc = tx_begin(l);
    if (rc == TC_OK) rc = run(l, PENDING_DONE_SQL);
    rc = tx_end(l, rc);
    sync_full(l, 0);
    return rc;
}

int lib_pending_set_next(lib *l, const lib_pending *p)
{
    if (!l || !p || !p->path || (p->side != 'A' && p->side != 'B') || p->sample_rate <= 0) return TC_E_ARG;
    char side_str[2] = { p->side, 0 };
    return execf(l,
        "INSERT OR REPLACE INTO pending_next(id, tape_id, side, speed_cms, path, sample_rate, created_at)"
        " VALUES(1,?1,?2,?3,?4,?5,?6)", "itdtii", p->tape_id, side_str, p->speed_cms, p->path,
        (int64_t)p->sample_rate, p->created_at ? p->created_at : (int64_t)time(NULL));
}

int lib_pending_clear_next(lib *l)
{
    if (!l) return TC_E_ARG;
    sync_full(l, 1);
    int rc = run(l, "DELETE FROM pending_next");
    sync_full(l, 0);
    return rc;
}

int lib_pending_has_next(lib *l)
{
    sqlite3_stmt *st;
    if (!l || prepare(l, &st, "SELECT 1 FROM pending_next", "") != TC_OK) return 0;
    int found = sqlite3_step(st) == SQLITE_ROW;
    sqlite3_finalize(st);
    return found;
}

void lib_pending_free(lib_pending *p)
{
    if (!p) return;
    free(p->path);
    p->path = NULL;
}

#define NOTE_SELECT \
    "SELECT n.id, n.side_id, s.tape_id, s.side, n.idx, n.title, n.start_frame, n.end_frame," \
    " s.sample_rate, s.original_path, n.cleaned_path, n.recorded_text, n.notes_text," \
    " n.has_transcript, n.created_at, s.speed_cms, s.digitized_at," \
    " n.transcript_model, n.transcript_lang, n.transcript_at," \
    " n.words, n.meas_at, n.meas_peak, n.meas_rms, n.meas_lufs, n.meas_floor, n.meas_snr, n.meas_speech," \
    " n.meas_clipped, n.meas_hum, n.meas_hum_orig, n.meas_clicks, n.meas_clicks_orig, n.meas_cleaned" \
    " FROM note n JOIN side s ON s.id=n.side_id "

static char *col_dup(sqlite3_stmt *st, int i)
{
    const char *t = (const char *)sqlite3_column_text(st, i);
    return t ? dup_str(t) : NULL;
}

/* Fills a note from a NOTE_SELECT row. */
static int note_from_row(sqlite3_stmt *st, lib_note *n)
{
    const char *side = (const char *)sqlite3_column_text(st, 3);
    n->id = sqlite3_column_int64(st, 0);
    n->side_id = sqlite3_column_int64(st, 1);
    n->tape_id = sqlite3_column_int64(st, 2);
    n->side = side ? side[0] : '?';
    n->idx = sqlite3_column_int(st, 4);
    n->title = col_dup(st, 5);
    n->start_frame = sqlite3_column_int64(st, 6);
    n->end_frame = sqlite3_column_int64(st, 7);
    n->sample_rate = sqlite3_column_int(st, 8);
    n->original_path = col_dup(st, 9);
    n->cleaned_path = col_dup(st, 10);
    n->recorded_text = col_dup(st, 11);
    n->notes_text = col_dup(st, 12);
    n->has_transcript = sqlite3_column_int(st, 13);
    n->created_at = sqlite3_column_int64(st, 14);
    n->speed_cms = sqlite3_column_double(st, 15);
    n->digitized_at = sqlite3_column_int64(st, 16);
    snprintf(n->transcript_model, sizeof n->transcript_model, "%s", nz((const char *)sqlite3_column_text(st, 17)));
    snprintf(n->transcript_lang, sizeof n->transcript_lang, "%s", nz((const char *)sqlite3_column_text(st, 18)));
    n->transcript_at = sqlite3_column_int64(st, 19);
    n->words = sqlite3_column_int64(st, 20);
    lib_meas *m = &n->meas;
    m->at = sqlite3_column_int64(st, 21);
    m->peak_db = (float)sqlite3_column_double(st, 22);
    m->rms_db = (float)sqlite3_column_double(st, 23);
    m->lufs = (float)sqlite3_column_double(st, 24);
    m->floor_db = (float)sqlite3_column_double(st, 25);
    m->snr_db = (float)sqlite3_column_double(st, 26);
    m->speech_pct = (float)sqlite3_column_double(st, 27);
    m->clipped = sqlite3_column_int64(st, 28);
    m->hum = sqlite3_column_int(st, 29);
    m->hum_orig = sqlite3_column_int(st, 30);
    m->clicks = sqlite3_column_int64(st, 31);
    m->clicks_orig = sqlite3_column_int64(st, 32);
    m->cleaned = sqlite3_column_int(st, 33);
    int ok = n->title && n->original_path && n->recorded_text && n->notes_text &&
             (n->cleaned_path || sqlite3_column_type(st, 10) == SQLITE_NULL);
    if (!ok) { lib_note_clear(n); return TC_E_NOMEM; }
    return TC_OK;
}

void lib_note_clear(lib_note *n)
{
    if (!n) return;
    free(n->title); free(n->original_path); free(n->cleaned_path);
    free(n->recorded_text); free(n->notes_text);
    n->title = n->original_path = n->cleaned_path = n->recorded_text = n->notes_text = NULL;
}

void lib_notes_free(lib_note *v, size_t n)
{
    for (size_t i = 0; i < n; i++) lib_note_clear(&v[i]);
    free(v);
}

/* Runs NOTE_SELECT + tail into an array; fmt/args bind like prepare(). */
static int notes_query(lib *l, const char *tail, lib_note **out, size_t *n, const char *fmt, ...)
{
    sqlite3_stmt *st;
    char sql[sizeof NOTE_SELECT + 256];
    va_list ap;
    if (!l || !out || !n) return TC_E_ARG;
    snprintf(sql, sizeof sql, "%s%s", NOTE_SELECT, tail);
    if (stmt_get(l, &st, sql) != TC_OK) return TC_E_DB;
    va_start(ap, fmt);
    int rc = bind_args(st, fmt, ap);
    va_end(ap);
    if (rc != TC_OK) { stmt_done(l, st); return rc; }
    lib_note *v = NULL;
    size_t cnt = 0, cap = 0;
    int step;
    while ((step = sqlite3_step(st)) == SQLITE_ROW) {
        if (cnt == cap) {
            size_t nc = cap ? cap * 2 : 32;
            lib_note *nv = realloc(v, nc * sizeof *v);
            if (!nv) { rc = TC_E_NOMEM; break; }
            v = nv; cap = nc;
        }
        rc = note_from_row(st, &v[cnt]);
        if (rc != TC_OK) break;
        cnt++;
    }
    if (rc == TC_OK && step != SQLITE_DONE) rc = TC_E_DB;
    stmt_done(l, st);
    if (rc != TC_OK) { lib_notes_free(v, cnt); return rc; }
    *out = v;
    *n = cnt;
    return TC_OK;
}

int lib_notes_of_tape(lib *l, int64_t tape_id, lib_note **out, size_t *n)
{
    return notes_query(l, "WHERE s.tape_id=?1 ORDER BY s.side, s.id, n.idx", out, n, "i", tape_id);
}

int lib_side_notes(lib *l, int64_t side_id, lib_note **out, size_t *n)
{
    return notes_query(l, "WHERE n.side_id=?1 ORDER BY n.start_frame, n.id", out, n, "i", side_id);
}

int lib_notes_all(lib *l, lib_note **out, size_t *n)
{
    return notes_query(l, "ORDER BY s.tape_id, s.side, s.id, n.idx", out, n, "");
}

int lib_notes_with_tag(lib *l, const char *tag, lib_note **out, size_t *n)
{
    if (!tag)
        return notes_query(l, "WHERE n.id NOT IN (SELECT note_id FROM note_tag)"
                              " ORDER BY s.tape_id, s.side, s.id, n.idx", out, n, "");
    return notes_query(l, "WHERE n.id IN (SELECT nt.note_id FROM note_tag nt JOIN tag t ON t.id=nt.tag_id"
                          " WHERE t.name=?1) ORDER BY s.tape_id, s.side, s.id, n.idx", out, n, "t", tag);
}

int lib_note_get(lib *l, int64_t id, lib_note *out)
{
    sqlite3_stmt *st;
    if (!l || !out) return TC_E_ARG;
    int rc = cached(l, &st, NOTE_SELECT "WHERE n.id=?1", "i", id);
    if (rc != TC_OK) return rc;
    int step = sqlite3_step(st);
    if (step == SQLITE_ROW) rc = note_from_row(st, out);
    else rc = step == SQLITE_DONE ? TC_E_NOTFOUND : TC_E_DB;
    stmt_done(l, st);
    return rc;
}

int lib_note_update(lib *l, int64_t id, const char *title, const char *recorded_text,
                    const char *notes_text)
{
    if (!l) return TC_E_ARG;
    int rc = tx_begin(l);
    if (rc != TC_OK) return rc;
    rc = execf(l,
        "UPDATE note SET title=COALESCE(?2,title), recorded_text=COALESCE(?3,recorded_text),"
        " notes_text=COALESCE(?4,notes_text) WHERE id=?1", "ittt", id, title, recorded_text, notes_text);
    if (rc == TC_OK && sqlite3_changes(l->db) == 0) rc = TC_E_NOTFOUND;
    if (rc == TC_OK) rc = reindex_note(l, id);
    return tx_end(l, rc);
}

int lib_note_set_cleaned(lib *l, int64_t id, const char *path)
{
    if (!l) return TC_E_ARG;
    /* what is heard changed: it is measured again */
    int rc = execf(l, "UPDATE note SET cleaned_path=?2, meas_at=0 WHERE id=?1", "it", id, path);
    if (rc == TC_OK && sqlite3_changes(l->db) == 0) rc = TC_E_NOTFOUND;
    return rc;
}

int lib_note_set_meas(lib *l, int64_t id, const lib_meas *m)
{
    if (!l || !m) return TC_E_ARG;
    int rc = execf(l,
        "UPDATE note SET meas_at=?2, meas_peak=?3, meas_rms=?4, meas_lufs=?5, meas_floor=?6, meas_snr=?7,"
        " meas_speech=?8, meas_clipped=?9, meas_hum=?10, meas_hum_orig=?11, meas_clicks=?12, meas_clicks_orig=?13,"
        " meas_cleaned=?14 WHERE id=?1",
        "iiddddddiiiiii", id, m->at ? m->at : (int64_t)time(NULL), (double)m->peak_db,
        (double)m->rms_db, (double)m->lufs, (double)m->floor_db, (double)m->snr_db, (double)m->speech_pct, m->clipped,
        (int64_t)m->hum, (int64_t)m->hum_orig, m->clicks, m->clicks_orig, (int64_t)m->cleaned);
    if (rc == TC_OK && sqlite3_changes(l->db) == 0) rc = TC_E_NOTFOUND;
    return rc;
}

int lib_side_clean(lib *l, int64_t side_id, clean_settings *c)
{
    sqlite3_stmt *st;
    if (!l || !c) return TC_E_ARG;
    int rc = cached(l, &st,
        "SELECT clean_hiss_on, clean_hiss_strength, clean_hum_on, clean_hum_f0, clean_level_on,"
        " clean_speed_on, clean_speed_coarse, clean_speed_fine_pct, clean_trim_on, " CLEAN_V4_NAMES
        " FROM side WHERE id=?1", "i", side_id);
    if (rc != TC_OK) return rc;
    int s = sqlite3_step(st);
    if (s == SQLITE_ROW) {
        clean_defaults(c);
        c->hiss_on = sqlite3_column_int(st, 0);
        c->hiss_strength = sqlite3_column_int(st, 1);
        c->hum_on = sqlite3_column_int(st, 2);
        c->hum_f0 = sqlite3_column_int(st, 3);
        c->level_on = sqlite3_column_int(st, 4);
        c->speed_on = sqlite3_column_int(st, 5);
        c->speed_coarse = sqlite3_column_double(st, 6);
        c->speed_fine_pct = sqlite3_column_double(st, 7);
        c->trim_on = sqlite3_column_int(st, 8);
        c->level_db = sqlite3_column_double(st, 9);
        c->hum_strength = sqlite3_column_int(st, 10);
        c->lowcut_on = sqlite3_column_int(st, 11);
        c->lowcut_hz = sqlite3_column_int(st, 12);
        c->highcut_on = sqlite3_column_int(st, 13);
        c->highcut_hz = sqlite3_column_int(st, 14);
        c->clarity_on = sqlite3_column_int(st, 15);
        c->clarity_db = sqlite3_column_double(st, 16);
        c->click_on = sqlite3_column_int(st, 17);
        c->click_strength = sqlite3_column_int(st, 18);
        c->gate_on = sqlite3_column_int(st, 19);
        c->gate_db = sqlite3_column_double(st, 20);
    }
    stmt_done(l, st);
    return s == SQLITE_ROW ? TC_OK : s == SQLITE_DONE ? TC_E_NOTFOUND : TC_E_DB;
}

/* ---- tags ---- */

int lib_note_set_tags(lib *l, int64_t id, const char *csv)
{
    if (!l || !csv) return TC_E_ARG;
    int rc = tx_begin(l);
    if (rc != TC_OK) return rc;
    rc = note_exists(l, id);
    if (rc == TC_OK) rc = execf(l, "DELETE FROM note_tag WHERE note_id=?1", "i", id);
    for (const char *p = csv; rc == TC_OK && *p;) {
        const char *e = strchr(p, ',');
        const char *end = e ? e : p + strlen(p);
        const char *a = p;
        const char *b = end;
        while (a < b && isspace((unsigned char)*a)) a++;
        while (b > a && isspace((unsigned char)b[-1])) b--;
        if (b > a) {
            char *name = malloc((size_t)(b - a) + 1);
            if (!name) { rc = TC_E_NOMEM; break; }
            memcpy(name, a, (size_t)(b - a));
            name[b - a] = 0;
            rc = execf(l, "INSERT OR IGNORE INTO tag(name) VALUES(?1)", "t", name);
            if (rc == TC_OK)
                rc = execf(l, "INSERT OR IGNORE INTO note_tag(note_id, tag_id)"
                              " SELECT ?1, id FROM tag WHERE name=?2", "it", id, name);
            free(name);
        }
        p = e ? e + 1 : end;
    }
    if (rc == TC_OK) rc = drop_orphan_tags(l);
    if (rc == TC_OK) rc = reindex_note(l, id);
    return tx_end(l, rc);
}

int lib_note_get_tags(lib *l, int64_t id, char **csv)
{
    sqlite3_stmt *st;
    if (!l || !csv) return TC_E_ARG;
    int rc = cached(l, &st,
        "SELECT COALESCE(group_concat(name, ', '), '') FROM"
        " (SELECT t.name FROM note_tag nt JOIN tag t ON t.id=nt.tag_id"
        "  WHERE nt.note_id=?1 ORDER BY t.name COLLATE NOCASE)", "i", id);
    if (rc != TC_OK) return rc;
    if (sqlite3_step(st) == SQLITE_ROW) {
        *csv = col_dup(st, 0);
        if (!*csv) rc = TC_E_NOMEM;
    } else {
        rc = TC_E_DB;
    }
    stmt_done(l, st);
    return rc;
}

typedef struct { int64_t id; size_t at; } id_at;

static int id_at_cmp(const void *a, const void *b)
{
    const id_at *x = a, *y = b;
    return x->id < y->id ? -1 : x->id > y->id;
}

/* Appends ", name" (name alone first) to *s, of *len bytes so far. */
static int csv_add(char **s, size_t *len, const char *name)
{
    size_t k = strlen(name), o = *len;
    char *n = realloc(*s, o + (o ? 2 : 0) + k + 1);
    if (!n) return TC_E_NOMEM;
    if (o) { n[o++] = ','; n[o++] = ' '; }
    memcpy(n + o, name, k + 1);
    *s = n;
    *len = o + k;
    return TC_OK;
}

int lib_notes_tags(lib *l, const lib_note *v, size_t n, char **csv)
{
    if (!l || (n && (!v || !csv))) return TC_E_ARG;
    for (size_t i = 0; i < n; i++) csv[i] = NULL;
    if (!n) return TC_OK;
    /* the ids as a JSON array for json_each, and sorted, to find each row's notes */
    id_at *ix = malloc(n * sizeof *ix);
    char *ids = malloc(n * 22 + 3);
    size_t *len = calloc(n, sizeof *len);
    int rc = ix && ids && len ? TC_OK : TC_E_NOMEM;
    if (rc == TC_OK) {
        size_t o = 0;
        ids[o++] = '[';
        for (size_t i = 0; i < n; i++) {
            ix[i] = (id_at){ v[i].id, i };
            o += (size_t)snprintf(ids + o, 23, "%s%lld", i ? "," : "", (long long)v[i].id);
        }
        ids[o++] = ']';
        ids[o] = 0;
        qsort(ix, n, sizeof *ix, id_at_cmp);
    }
    sqlite3_stmt *st = NULL;
    if (rc == TC_OK)
        rc = cached(l, &st, "SELECT nt.note_id, t.name FROM note_tag nt JOIN tag t ON t.id=nt.tag_id"
                            " WHERE nt.note_id IN (SELECT value FROM json_each(?1))"
                            " ORDER BY nt.note_id, t.name COLLATE NOCASE", "t", ids);
    if (rc == TC_OK) {
        int step;
        size_t p = 0;
        while ((step = sqlite3_step(st)) == SQLITE_ROW) {
            int64_t id = sqlite3_column_int64(st, 0);
            const char *name = nz((const char *)sqlite3_column_text(st, 1));
            while (p < n && ix[p].id < id) p++;
            for (size_t q = p; rc == TC_OK && q < n && ix[q].id == id; q++)
                rc = csv_add(&csv[ix[q].at], &len[ix[q].at], name);
            if (rc != TC_OK) break;
        }
        if (rc == TC_OK && step != SQLITE_DONE) rc = TC_E_DB;
        stmt_done(l, st);
    }
    for (size_t i = 0; rc == TC_OK && i < n; i++)
        if (!csv[i] && !(csv[i] = dup_str(""))) rc = TC_E_NOMEM;
    if (rc != TC_OK)
        for (size_t i = 0; i < n; i++) {
            free(csv[i]);
            csv[i] = NULL;
        }
    free(ix);
    free(ids);
    free(len);
    return rc;
}

int lib_notes_lead(lib *l, const lib_note *v, size_t n, size_t max, char **text)
{
    if (!l || (n && (!v || !text))) return TC_E_ARG;
    for (size_t i = 0; i < n; i++) text[i] = NULL;
    if (!n) return TC_OK;
    id_at *ix = malloc(n * sizeof *ix);
    char *ids = malloc(n * 22 + 3);
    size_t *len = calloc(n, sizeof *len);
    int rc = ix && ids && len ? TC_OK : TC_E_NOMEM;
    if (rc == TC_OK) {
        size_t o = 0;
        ids[o++] = '[';
        for (size_t i = 0; i < n; i++) {
            ix[i] = (id_at){ v[i].id, i };
            o += (size_t)snprintf(ids + o, 23, "%s%lld", i ? "," : "", (long long)v[i].id);
        }
        ids[o++] = ']';
        ids[o] = 0;
        qsort(ix, n, sizeof *ix, id_at_cmp);
    }
    sqlite3_stmt *st = NULL;
    /* each note's first segments only (a whole library's text is not read for its first words) */
    if (rc == TC_OK)
        rc = cached(l, &st, "SELECT note_id, text FROM (SELECT note_id, text, row_number() OVER"
                            " (PARTITION BY note_id ORDER BY t0_ms, rowid) AS k FROM transcript_segment"
                            " WHERE note_id IN (SELECT value FROM json_each(?1))) WHERE k <= 8"
                            " ORDER BY note_id, k", "t", ids);
    if (rc == TC_OK) {
        int step;
        size_t p = 0;
        while ((step = sqlite3_step(st)) == SQLITE_ROW) {
            int64_t id = sqlite3_column_int64(st, 0);
            const char *t = nz((const char *)sqlite3_column_text(st, 1));
            while (*t == ' ' || *t == '\t' || *t == '\n' || *t == '\r') t++;
            if (!*t) continue;
            while (p < n && ix[p].id < id) p++;
            for (size_t q = p; q < n && ix[q].id == id; q++) {
                size_t at = ix[q].at, o = len[at];
                if (o > max) continue;
                size_t k = strlen(t);
                char *nt = realloc(text[at], o + 1 + k + 1);
                if (!nt) {
                    rc = TC_E_NOMEM;
                    break;
                }
                if (o) nt[o++] = ' ';
                memcpy(nt + o, t, k + 1);
                text[at] = nt;
                len[at] = o + k;
            }
            if (rc != TC_OK) break;
        }
        if (rc == TC_OK && step != SQLITE_DONE) rc = TC_E_DB;
        stmt_done(l, st);
    }
    /* cut at a word: a long one at a character */
    for (size_t i = 0; rc == TC_OK && i < n; i++) {
        char *t = text[i];
        if (!t || len[i] <= max) continue;
        size_t c = max;
        while (c > 0 && t[c] != ' ') c--;
        if (!c) {
            c = max;
            while (c > 0 && ((unsigned char)t[c] & 0xC0) == 0x80) c--;
        }
        t[c] = 0;
    }
    if (rc != TC_OK)
        for (size_t i = 0; i < n; i++) {
            free(text[i]);
            text[i] = NULL;
        }
    free(ix);
    free(ids);
    free(len);
    return rc;
}

int lib_tags_list(lib *l, lib_tag_count **out, size_t *n, int64_t *untagged)
{
    sqlite3_stmt *st;
    if (!l || !out || !n) return TC_E_ARG;
    int rc = prepare(l, &st,
        "SELECT t.name, count(*) AS c FROM tag t JOIN note_tag nt ON nt.tag_id=t.id"
        " GROUP BY t.id ORDER BY c DESC, t.name COLLATE NOCASE", "");
    if (rc != TC_OK) return rc;
    lib_tag_count *v = NULL;
    size_t cnt = 0, cap = 0;
    int step;
    while ((step = sqlite3_step(st)) == SQLITE_ROW) {
        if (cnt == cap) {
            size_t nc = cap ? cap * 2 : 16;
            lib_tag_count *nv = realloc(v, nc * sizeof *v);
            if (!nv) { rc = TC_E_NOMEM; break; }
            v = nv; cap = nc;
        }
        v[cnt].name = col_dup(st, 0);
        v[cnt].count = sqlite3_column_int64(st, 1);
        cnt++;
        if (!v[cnt - 1].name) { rc = TC_E_NOMEM; break; }
    }
    if (rc == TC_OK && step != SQLITE_DONE) rc = TC_E_DB;
    sqlite3_finalize(st);
    if (rc == TC_OK && untagged) {
        rc = prepare(l, &st, "SELECT count(*) FROM note WHERE id NOT IN (SELECT note_id FROM note_tag)", "");
        if (rc == TC_OK) {
            if (sqlite3_step(st) == SQLITE_ROW) *untagged = sqlite3_column_int64(st, 0);
            else rc = TC_E_DB;
            sqlite3_finalize(st);
        }
    }
    if (rc != TC_OK) { lib_tags_free(v, cnt); return rc; }
    *out = v;
    *n = cnt;
    return TC_OK;
}

void lib_tags_free(lib_tag_count *v, size_t n)
{
    for (size_t i = 0; i < n; i++) free(v[i].name);
    free(v);
}

/* ---- transcript ---- */

static int transcript_store(lib *l, int64_t note_id, const lib_segment *segs, size_t n,
                            const char *model, const char *lang, int64_t at)
{
    if (!l || (n && !segs)) return TC_E_ARG;
    int rc = tx_begin(l);
    if (rc != TC_OK) return rc;
    rc = note_exists(l, note_id);
    if (rc == TC_OK) rc = execf(l, "DELETE FROM transcript_segment WHERE note_id=?1", "i", note_id);
    for (size_t i = 0; rc == TC_OK && i < n; i++)
        rc = execf(l, "INSERT INTO transcript_segment(note_id, t0_ms, t1_ms, text, unsure) VALUES(?1,?2,?3,?4,?5)",
                   "iiitt", note_id, segs[i].t0_ms, segs[i].t1_ms, nz(segs[i].text), nz(segs[i].unsure));
    if (rc == TC_OK)
        rc = execf(l, "UPDATE note SET has_transcript=?2, transcript_model=?3, transcript_lang=?4,"
                      " transcript_at=?5 WHERE id=?1", "iitti",
                   note_id, (int64_t)(n > 0), nz(model), nz(lang), at);
    if (rc == TC_OK) rc = count_words(l, note_id);
    if (rc == TC_OK) rc = reindex_note(l, note_id);
    return tx_end(l, rc);
}

int lib_transcript_replace(lib *l, int64_t note_id, const lib_segment *segs, size_t n)
{
    return transcript_store(l, note_id, segs, n, "", "", 0);
}

int lib_transcript_save(lib *l, int64_t note_id, const lib_segment *segs, size_t n,
                        const char *model, const char *lang)
{
    return transcript_store(l, note_id, segs, n, model, lang, (int64_t)time(NULL));
}

int lib_transcript_set_text(lib *l, int64_t note_id, size_t idx, const char *text)
{
    if (!l || !text) return TC_E_ARG;
    int rc = tx_begin(l);
    if (rc != TC_OK) return rc;
    rc = execf(l, "UPDATE transcript_segment SET text=?3, unsure='' WHERE rowid=(SELECT rowid FROM transcript_segment"
                  " WHERE note_id=?1 ORDER BY t0_ms, rowid LIMIT 1 OFFSET ?2)",
               "iit", note_id, (int64_t)idx, text);
    if (rc == TC_OK && sqlite3_changes(l->db) == 0) rc = TC_E_NOTFOUND;
    if (rc == TC_OK) rc = count_words(l, note_id);
    if (rc == TC_OK) rc = reindex_note(l, note_id);
    return tx_end(l, rc);
}

int lib_transcript_get(lib *l, int64_t note_id, lib_segment **out, size_t *n)
{
    sqlite3_stmt *st;
    if (!l || !out || !n) return TC_E_ARG;
    *out = NULL;
    *n = 0;
    int rc = cached(l, &st, "SELECT t0_ms, t1_ms, text, unsure FROM transcript_segment WHERE note_id=?1"
                            " ORDER BY t0_ms, rowid", "i", note_id);
    if (rc != TC_OK) return rc;
    lib_segment *v = NULL;
    size_t cnt = 0, cap = 0;
    int step;
    while ((step = sqlite3_step(st)) == SQLITE_ROW) {
        if (cnt == cap) {
            size_t nc = cap ? cap * 2 : 16;
            lib_segment *nv = realloc(v, nc * sizeof *v);
            if (!nv) { rc = TC_E_NOMEM; break; }
            v = nv; cap = nc;
        }
        v[cnt].t0_ms = sqlite3_column_int64(st, 0);
        v[cnt].t1_ms = sqlite3_column_int64(st, 1);
        v[cnt].text = dup_str(nz((const char *)sqlite3_column_text(st, 2)));
        const char *un = (const char *)sqlite3_column_text(st, 3);
        v[cnt].unsure = un && *un ? dup_str(un) : NULL;
        if (!v[cnt].text) { free((char *)v[cnt].unsure); rc = TC_E_NOMEM; break; }
        cnt++;
    }
    if (rc == TC_OK && step != SQLITE_DONE) rc = TC_E_DB;
    stmt_done(l, st);
    if (rc != TC_OK) { lib_transcript_free(v, cnt); return rc; }
    *out = v;
    *n = cnt;
    return TC_OK;
}

void lib_transcript_free(lib_segment *v, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        free((char *)v[i].text);
        free((char *)v[i].unsure);
    }
    free(v);
}

/* ---- search ---- */

/* Turns arbitrary text into a safe FTS5 query: each word quoted, last word a prefix. */
static char *fts_query(const char *text)
{
    size_t len = strlen(text);
    char *q = malloc(len * 4 + 8);
    if (!q) return NULL;
    size_t o = 0;
    for (const char *p = text; *p;) {
        while (*p && !(isalnum((unsigned char)*p) || (unsigned char)*p >= 0x80)) p++;
        const char *a = p;
        while (*p && (isalnum((unsigned char)*p) || (unsigned char)*p >= 0x80)) p++;
        if (p == a) break;
        if (o) q[o++] = ' ';
        q[o++] = '"';
        memcpy(q + o, a, (size_t)(p - a));
        o += (size_t)(p - a);
        q[o++] = '"';
    }
    if (o) q[o++] = '*';
    q[o] = 0;
    return q;
}

/* The match, ranked: title before tags before notes before transcript, then by id. */
#define SEARCH_SQL(head) head "WHERE note_fts MATCH ?1 ORDER BY bm25(note_fts, 10.0, 2.0, 5.0, 1.0), note_fts.rowid"

int lib_search(lib *l, const char *query, int64_t **ids, size_t *n)
{
    if (!l || !query || !ids || !n) return TC_E_ARG;
    *ids = NULL;
    *n = 0;
    char *q = fts_query(query);
    if (!q) return TC_E_NOMEM;
    if (!*q) { free(q); return TC_OK; }

    sqlite3_stmt *st;
    int rc = cached(l, &st, SEARCH_SQL("SELECT rowid FROM note_fts "), "t", q);
    free(q);
    if (rc != TC_OK) return rc;
    int64_t *v = NULL;
    size_t cnt = 0, cap = 0;
    int step;
    while ((step = sqlite3_step(st)) == SQLITE_ROW) {
        if (cnt == cap) {
            size_t nc = cap ? cap * 2 : 32;
            int64_t *nv = realloc(v, nc * sizeof *v);
            if (!nv) { rc = TC_E_NOMEM; break; }
            v = nv; cap = nc;
        }
        v[cnt++] = sqlite3_column_int64(st, 0);
    }
    if (rc == TC_OK && step != SQLITE_DONE) rc = TC_E_DB;
    stmt_done(l, st);
    if (rc != TC_OK) { free(v); return rc; }
    *ids = v;
    *n = cnt;
    return TC_OK;
}

int lib_search_notes(lib *l, const char *query, lib_note **out, size_t *n)
{
    if (!l || !query || !out || !n) return TC_E_ARG;
    *out = NULL;
    *n = 0;
    char *q = fts_query(query);
    if (!q) return TC_E_NOMEM;
    if (!*q) { free(q); return TC_OK; }
    /* notes_query with the match and its ranking: one query for the whole list */
    int rc = notes_query(l, SEARCH_SQL("JOIN note_fts ON note_fts.rowid=n.id "), out, n, "t", q);
    free(q);
    return rc;
}

/* ---- delete ---- */

void lib_paths_free(lib_paths *p)
{
    if (!p) return;
    for (size_t i = 0; i < p->n; i++) free(p->v[i]);
    free(p->v);
    p->v = NULL;
    p->n = 0;
}

/* Appends every text in column 0 of the query (one int64 argument) to paths. */
static int collect_paths(lib *l, const char *sql, int64_t id, lib_paths *paths)
{
    sqlite3_stmt *st;
    int rc = prepare(l, &st, sql, "i", id);
    if (rc != TC_OK) return rc;
    int step;
    while ((step = sqlite3_step(st)) == SQLITE_ROW) {
        char **nv = realloc(paths->v, (paths->n + 1) * sizeof *nv);
        if (!nv) { rc = TC_E_NOMEM; break; }
        paths->v = nv;
        char *s = col_dup(st, 0);
        if (!s) { rc = TC_E_NOMEM; break; }
        paths->v[paths->n++] = s;
    }
    if (rc == TC_OK && step != SQLITE_DONE) rc = TC_E_DB;
    sqlite3_finalize(st);
    return rc;
}

/* The copies kept beside the originals in paths (store.h), those that are there. */
static int add_beside(lib *l, lib_paths *paths)
{
    size_t originals = paths->n;
    for (size_t i = 0; i < originals; i++)
        for (int k = 0; k < store_count(); k++) {
            char rel[1100], abs[1400];
            if (!store_beside(paths->v[i], store_codec_at(k)->format, rel, sizeof rel)) continue;
            snprintf(abs, sizeof abs, "%s/%s", l->root, rel);
            if (tc_path_kind(abs) != TC_PATH_FILE) continue;
            char **nv = realloc(paths->v, (paths->n + 1) * sizeof *nv);
            if (!nv) return TC_E_NOMEM;
            paths->v = nv;
            size_t len = strlen(rel) + 1;
            if (!(paths->v[paths->n] = malloc(len))) return TC_E_NOMEM;
            memcpy(paths->v[paths->n++], rel, len);
        }
    return TC_OK;
}

/* The one number a query with one int64 argument returns (0 if it has no row). */
static int query_i64(lib *l, const char *sql, int64_t arg, int64_t *out)
{
    sqlite3_stmt *st;
    int rc = prepare(l, &st, sql, "i", arg);
    if (rc != TC_OK) return rc;
    int step = sqlite3_step(st);
    *out = step == SQLITE_ROW ? sqlite3_column_int64(st, 0) : 0;
    sqlite3_finalize(st);
    return step == SQLITE_ROW || step == SQLITE_DONE ? TC_OK : TC_E_DB;
}

/* A side with no note left is of no use: its row goes, and its original (with
 * the copies beside it) is added to paths, unless a side of another tape still
 * names that file (lib_note_move). */
static int drop_empty_side(lib *l, int64_t side_id, lib_paths *paths)
{
    int64_t left;
    int rc = query_i64(l, "SELECT count(*) FROM note WHERE side_id=?1", side_id, &left);
    if (rc != TC_OK || left > 0) return rc;
    lib_paths orig = { NULL, 0 };
    rc = collect_paths(l, "SELECT original_path FROM side WHERE id=?1 AND original_path NOT IN"
                          " (SELECT original_path FROM side WHERE id<>?1)", side_id, &orig);
    if (rc == TC_OK) rc = add_beside(l, &orig);
    if (rc == TC_OK) rc = execf(l, "DELETE FROM side WHERE id=?1", "i", side_id);
    for (size_t i = 0; rc == TC_OK && i < orig.n; i++) {
        char **nv = realloc(paths->v, (paths->n + 1) * sizeof *nv);
        if (!nv) { rc = TC_E_NOMEM; break; }
        paths->v = nv;
        paths->v[paths->n++] = orig.v[i];
        orig.v[i] = NULL;
    }
    lib_paths_free(&orig);
    return rc;
}

int lib_note_delete(lib *l, int64_t id, lib_paths *paths)
{
    lib_paths got = { NULL, 0 };
    if (!l) return TC_E_ARG;
    sync_full(l, 1);                    /* the caller removes the files next */
    int rc = tx_begin(l);
    if (rc != TC_OK) { sync_full(l, 0); return rc; }
    int64_t side = 0;
    rc = note_exists(l, id);
    if (rc == TC_OK) rc = query_i64(l, "SELECT side_id FROM note WHERE id=?1", id, &side);
    if (rc == TC_OK && side == lib_reopened(l)) rc = TC_E_INREVIEW;
    if (rc == TC_OK)
        rc = collect_paths(l, "SELECT cleaned_path FROM note WHERE id=?1 AND cleaned_path IS NOT NULL", id, &got);
    if (rc == TC_OK) rc = execf(l, "DELETE FROM note_fts WHERE rowid=?1", "i", id);
    if (rc == TC_OK) rc = execf(l, "DELETE FROM note WHERE id=?1", "i", id);
    if (rc == TC_OK) rc = drop_empty_side(l, side, &got);
    if (rc == TC_OK) rc = drop_orphan_tags(l);
    if (rc == TC_OK) rc = loose_paths(l, &got);
    rc = tx_end(l, rc);
    sync_full(l, 0);
    if (rc == TC_OK && paths) *paths = got; else lib_paths_free(&got);
    return rc;
}

int lib_tape_delete(lib *l, int64_t id, lib_paths *paths)
{
    lib_paths got = { NULL, 0 };
    if (!l) return TC_E_ARG;
    sync_full(l, 1);                    /* the caller removes the files next */
    int rc = tx_begin(l);
    if (rc != TC_OK) { sync_full(l, 0); return rc; }
    int64_t in_review = 0;
    rc = query_i64(l, "SELECT tape_id FROM side WHERE id=?1", lib_reopened(l), &in_review);
    if (rc == TC_OK && in_review && in_review == id) rc = TC_E_INREVIEW;
    /* a file that a note moved to another tape plays from stays */
    if (rc == TC_OK) rc = collect_paths(l, "SELECT original_path FROM side WHERE tape_id=?1 AND original_path NOT IN"
                          " (SELECT original_path FROM side WHERE tape_id<>?1)", id, &got);
    if (rc == TC_OK) rc = add_beside(l, &got);
    if (rc == TC_OK)
        rc = collect_paths(l, "SELECT n.cleaned_path FROM note n JOIN side s ON s.id=n.side_id"
                              " WHERE s.tape_id=?1 AND n.cleaned_path IS NOT NULL", id, &got);
    if (rc == TC_OK)
        rc = execf(l, "DELETE FROM note_fts WHERE rowid IN"
                      " (SELECT n.id FROM note n JOIN side s ON s.id=n.side_id WHERE s.tape_id=?1)", "i", id);
    if (rc == TC_OK) rc = execf(l, "DELETE FROM tape WHERE id=?1", "i", id);
    if (rc == TC_OK && sqlite3_changes(l->db) == 0) rc = TC_E_NOTFOUND;
    if (rc == TC_OK) rc = drop_orphan_tags(l);
    if (rc == TC_OK) rc = loose_paths(l, &got);
    rc = tx_end(l, rc);
    sync_full(l, 0);
    if (rc == TC_OK && paths) *paths = got; else lib_paths_free(&got);
    return rc;
}

int lib_note_move(lib *l, int64_t note_id, int64_t tape_id)
{
    if (!l) return TC_E_ARG;
    int rc = tx_begin(l);
    if (rc != TC_OK) return rc;
    int64_t side = 0, from = 0, have = 0, to = 0, idx = 0;
    rc = note_exists(l, note_id);
    if (rc == TC_OK) rc = query_i64(l, "SELECT count(*) FROM tape WHERE id=?1", tape_id, &have);
    if (rc == TC_OK && !have) rc = TC_E_NOTFOUND;
    if (rc == TC_OK) rc = query_i64(l, "SELECT side_id FROM note WHERE id=?1", note_id, &side);
    if (rc == TC_OK) rc = query_i64(l, "SELECT tape_id FROM side WHERE id=?1", side, &from);
    if (rc == TC_OK && from == tape_id) return tx_end(l, TC_OK);        /* already there */
    /* No file is copied or renamed (a stored path is only a name): the note
     * gets a side of the other tape that names the same original, the one an
     * earlier note of its side got if there is one. */
    if (rc == TC_OK) {
        sqlite3_stmt *st;
        rc = prepare(l, &st, "SELECT t.id FROM side t JOIN side f ON f.id=?1 WHERE t.tape_id=?2"
                             " AND t.side=f.side AND t.original_path=f.original_path ORDER BY t.id LIMIT 1",
                     "ii", side, tape_id);
        if (rc == TC_OK) {
            int step = sqlite3_step(st);
            if (step == SQLITE_ROW) to = sqlite3_column_int64(st, 0);
            else if (step != SQLITE_DONE) rc = TC_E_DB;
            sqlite3_finalize(st);
        }
    }
    /* Review has the notes of the side open in it: none may leave it or join it */
    int64_t in_review = lib_reopened(l);
    if (rc == TC_OK && in_review && (side == in_review || to == in_review)) rc = TC_E_INREVIEW;
    if (rc == TC_OK && !to) {
        rc = execf(l,
            "INSERT INTO side(tape_id, side, speed_cms, sample_rate, frames, original_path, digitized_at,"
            " clean_hiss_on, clean_hiss_strength, clean_hum_on, clean_hum_f0, clean_level_on,"
            " clean_speed_on, clean_speed_coarse, clean_speed_fine_pct, clean_trim_on, " CLEAN_V4_NAMES ")"
            " SELECT ?2, side, speed_cms, sample_rate, frames, original_path, digitized_at,"
            " clean_hiss_on, clean_hiss_strength, clean_hum_on, clean_hum_f0, clean_level_on,"
            " clean_speed_on, clean_speed_coarse, clean_speed_fine_pct, clean_trim_on, " CLEAN_V4_NAMES
            " FROM side WHERE id=?1", "ii", side, tape_id);
        to = rc == TC_OK ? sqlite3_last_insert_rowid(l->db) : 0;
    }
    if (rc == TC_OK) rc = query_i64(l, "SELECT COALESCE(MAX(idx), 0) + 1 FROM note WHERE side_id=?1", to, &idx);
    if (rc == TC_OK) rc = execf(l, "UPDATE note SET side_id=?1, idx=?2 WHERE id=?3", "iii", to, idx, note_id);
    if (rc == TC_OK) {
        lib_paths none = { NULL, 0 };           /* the file is still named by the new side */
        rc = drop_empty_side(l, side, &none);
        lib_paths_free(&none);
    }
    return tx_end(l, rc);
}

/* ---- a saved side in Review again ---- */

int64_t lib_reopened(lib *l)
{
    int64_t id = 0;
    if (!l || query_i64(l, "SELECT r.side_id FROM reopened r JOIN side s ON s.id=r.side_id"
                           " WHERE ?1=0 AND NOT EXISTS (SELECT 1 FROM pending)", 0, &id) != TC_OK)
        return 0;
    return id;
}

int lib_side_reopen(lib *l, int64_t side_id)
{
    if (!l) return TC_E_ARG;
    lib_note *v = NULL;
    size_t n = 0;
    int rc = lib_side_notes(l, side_id, &v, &n);
    if (rc != TC_OK) return rc;
    if (!n) rc = TC_E_NOTFOUND;
    for (size_t i = 0; rc == TC_OK && i < n; i++)
        if (v[i].end_frame <= v[i].start_frame || (i && v[i].start_frame < v[i - 1].end_frame)) rc = TC_E_FORMAT;
    lib_notes_free(v, n);
    if (rc != TC_OK) return rc;
    rc = tx_begin(l);
    if (rc != TC_OK) return rc;
    int64_t have = 0;
    rc = query_i64(l, "SELECT (SELECT count(*) FROM pending) + (SELECT count(*) FROM reopened) WHERE ?1=0", 0, &have);
    if (rc == TC_OK && have) rc = TC_E_ARG;
    if (rc == TC_OK) rc = run(l, "DELETE FROM review_draft");
    if (rc == TC_OK) rc = execf(l, "INSERT INTO reopened(id, side_id) VALUES(1,?1)", "i", side_id);
    return tx_end(l, rc);
}

/* A note the side has, and what becomes of it: the note that keeps its row, or (-1) the one most of
 * its sound is in now (-1: in none). */
typedef struct {
    double speed;                       /* its text's times run this many times as fast as the side's */
    int owner, heir;
} rs_old;
typedef struct { double t0, t1; char *text, *unsure; int from, to; } rs_line;      /* ms of the side */

static int64_t rs_overlap(const lib_note *o, const lib_note_new *w)
{
    int64_t a = o->start_frame > w->start_frame ? o->start_frame : w->start_frame;
    int64_t b = o->end_frame < w->end_frame ? o->end_frame : w->end_frame;
    return b > a ? b - a : 0;
}

/* The old note most of w's sound was in (text: of those with a text), or -1. */
static int rs_source(const lib_note *old, size_t no, const lib_note_new *w, int text)
{
    int best = -1;
    int64_t most = 0;
    for (size_t i = 0; i < no; i++) {
        int64_t v = rs_overlap(&old[i], w);
        if (v > most && (!text || old[i].has_transcript || old[i].transcript_at)) { most = v; best = (int)i; }
    }
    return best;
}

static double rs_speed(const char *cleaned, const clean_settings *c)
{
    double f = cleaned && c->speed_on ? c->speed_coarse * (1 + c->speed_fine_pct / 100) : 1;
    return f > 0 ? f : 1;
}

/* a and b on lines of their own, malloc'd; just one of them when the other is empty. */
static char *rs_join(const char *a, const char *b)
{
    size_t la = strlen(nz(a)), lb = strlen(nz(b));
    char *s = malloc(la + lb + 2);
    if (s) snprintf(s, la + lb + 2, "%s%s%s", nz(a), la && lb ? "\n" : "", nz(b));
    return s;
}

static int rs_lines(lib *l, const lib_note *old, const rs_old *o, size_t no, const lib_note_new *notes, size_t n,
                    double fr_ms, rs_line **out, size_t *nout)
{
    rs_line *v = NULL;
    size_t k = 0;
    int rc = TC_OK;
    for (size_t i = 0; rc == TC_OK && i < no; i++) {
        lib_segment *sg = NULL;
        size_t ns = 0;
        rc = lib_transcript_get(l, old[i].id, &sg, &ns);
        rs_line *nv = rc == TC_OK && ns ? realloc(v, (k + ns) * sizeof *nv) : v;
        if (rc == TC_OK && ns && !nv) rc = TC_E_NOMEM;
        if (rc == TC_OK && ns) {
            v = nv;
            memset(v + k, 0, ns * sizeof *v);
        }
        for (size_t s = 0; rc == TC_OK && s < ns; s++, k++) {
            double base = (double)old[i].start_frame * fr_ms;
            v[k].t0 = base + (double)sg[s].t0_ms * o[i].speed;
            v[k].t1 = base + (double)sg[s].t1_ms * o[i].speed;
            v[k].from = (int)i;
            v[k].to = -1;
            /* where its middle is; whisper's times may run a little past the note's end */
            int64_t mid = (int64_t)((v[k].t0 + v[k].t1) / 2 / fr_ms);
            if (mid >= old[i].end_frame) mid = old[i].end_frame - 1;
            for (size_t j = 0; j < n; j++)
                if (mid >= notes[j].start_frame && mid < notes[j].end_frame) v[k].to = (int)j;
            v[k].text = dup_str(nz(sg[s].text));
            v[k].unsure = dup_str(nz(sg[s].unsure));
            if (!v[k].text || !v[k].unsure) rc = TC_E_NOMEM;
        }
        lib_transcript_free(sg, ns);
    }
    *out = v;
    *nout = k;
    return rc;
}

int lib_side_resave(lib *l, int64_t side_id, const clean_settings *c, const lib_note_new *notes, size_t n,
                    lib_resaved *out, lib_paths *gone)
{
    if (!l || !c || !notes || !n) return TC_E_ARG;
    for (size_t j = 0; j < n; j++)
        if (notes[j].end_frame <= notes[j].start_frame || (j && notes[j].start_frame < notes[j - 1].end_frame))
            return TC_E_ARG;
    lib_note *old = NULL;
    size_t no = 0, nl = 0;
    lib_paths went = { NULL, 0 };
    clean_settings was;
    rs_old *o = NULL;
    rs_line *ln = NULL;
    int *own = NULL;                    /* per new note: the old one whose row it takes, or -1 */
    lib_resaved *res = NULL;
    sync_full(l, 1);                    /* the caller removes files next */
    int rc = tx_begin(l);
    if (rc != TC_OK) { sync_full(l, 0); return rc; }
    rc = lib_side_clean(l, side_id, &was);
    if (rc == TC_OK) rc = lib_side_notes(l, side_id, &old, &no);
    if (rc == TC_OK && !no) rc = TC_E_NOTFOUND;
    if (rc == TC_OK) {
        o = calloc(no, sizeof *o);
        own = malloc(n * sizeof *own);
        res = calloc(n, sizeof *res);
        if (!o || !own || !res) rc = TC_E_NOMEM;
    }
    int64_t now = (int64_t)time(NULL);
    double fr_ms = rc == TC_OK && old[0].sample_rate > 0 ? 1000.0 / old[0].sample_rate : 1;
    if (rc == TC_OK) {
        for (size_t i = 0; i < no; i++) {
            o[i].speed = rs_speed(old[i].cleaned_path, &was);
            o[i].owner = o[i].heir = -1;
        }
        for (size_t j = 0; j < n; j++) own[j] = -1;
        for (;;) {                      /* the rows go to where most of their sound is, the longest first */
            int64_t most = 0;
            size_t bi = 0, bj = 0;
            for (size_t i = 0; i < no; i++)
                for (size_t j = 0; o[i].owner < 0 && j < n; j++) {
                    int64_t v = own[j] < 0 ? rs_overlap(&old[i], &notes[j]) : 0;
                    if (v > most) { most = v; bi = i; bj = j; }
                }
            if (!most) break;
            o[bi].owner = (int)bj;
            own[bj] = (int)bi;
        }
        for (size_t i = 0; i < no; i++) {
            int64_t most = 0;
            for (size_t j = 0; o[i].owner < 0 && j < n; j++)
                if (rs_overlap(&old[i], &notes[j]) > most) { most = rs_overlap(&old[i], &notes[j]); o[i].heir = (int)j; }
        }
        rc = rs_lines(l, old, o, no, notes, n, fr_ms, &ln, &nl);
    }
    for (size_t j = 0; rc == TC_OK && j < n; j++) {
        const lib_note_new *w = &notes[j];
        const lib_note *was_n = own[j] >= 0 ? &old[own[j]] : NULL;
        int src = own[j] >= 0 ? own[j] : rs_source(old, no, w, 0);
        double speed = rs_speed(w->cleaned_path, c);
        int still = was_n && was_n->start_frame == w->start_frame && was_n->end_frame == w->end_frame;
        int timed = still && fabs(o[own[j]].speed - speed) < 1e-12;     /* its text's times hold */
        int filed = !strcmp(nz(w->cleaned_path), was_n ? nz(was_n->cleaned_path) : "");
        if (!was_n) {
            rc = execf(l, "INSERT INTO note(side_id, idx, title, start_frame, end_frame, recorded_text, created_at)"
                          " VALUES(?1,?2,'',?3,?4,?5,?6)", "iiiiti", side_id, (int64_t)(j + 1), w->start_frame,
                       w->end_frame, src >= 0 ? nz(old[src].recorded_text) : "", src >= 0 ? old[src].created_at : now);
            res[j].id = rc == TC_OK ? sqlite3_last_insert_rowid(l->db) : 0;
            if (rc == TC_OK && src >= 0)
                rc = execf(l, "INSERT OR IGNORE INTO note_tag(note_id, tag_id) SELECT ?1, tag_id FROM note_tag"
                              " WHERE note_id=?2", "ii", res[j].id, old[src].id);
        } else {
            res[j].id = was_n->id;
        }
        res[j].fresh = src < 0;
        res[j].changed = !still || !filed;
        if (rc == TC_OK)
            rc = execf(l, "UPDATE note SET idx=?2, start_frame=?3, end_frame=?4, cleaned_path=?5 WHERE id=?1", "iiiit",
                       res[j].id, (int64_t)(j + 1), w->start_frame, w->end_frame, w->cleaned_path);
        if (rc == TC_OK && w->title) rc = execf(l, "UPDATE note SET title=?2 WHERE id=?1", "it", res[j].id, w->title);
        if (rc == TC_OK && res[j].changed)
            rc = execf(l, "UPDATE note SET meas_at=0 WHERE id=?1", "i", res[j].id);
        /* what was joined into it, in the order of the side */
        char *text = dup_str(was_n ? nz(was_n->notes_text) : ""), *when = dup_str(was_n ? nz(was_n->recorded_text) : "");
        if (!text || !when) rc = TC_E_NOMEM;
        int joined = 0;
        for (size_t i = 0; rc == TC_OK && i < no; i++) {
            if (o[i].heir != (int)j) continue;
            joined = 1;
            int before = was_n && old[i].start_frame < was_n->start_frame;
            char *t = before ? rs_join(old[i].notes_text, text) : rs_join(text, old[i].notes_text);
            char *d = when[0] ? NULL : dup_str(nz(old[i].recorded_text));
            if (!t) rc = TC_E_NOMEM;
            else { free(text); text = t; }
            if (d) { free(when); when = d; }
            if (rc == TC_OK)
                rc = execf(l, "INSERT OR IGNORE INTO note_tag(note_id, tag_id) SELECT ?1, tag_id FROM note_tag"
                              " WHERE note_id=?2", "ii", res[j].id, old[i].id);
        }
        if (rc == TC_OK && joined)
            rc = execf(l, "UPDATE note SET notes_text=?2, recorded_text=?3 WHERE id=?1", "itt", res[j].id, text, when);
        free(text);
        free(when);
        if (rc == TC_OK && !timed) {    /* the text, at its new times */
            int ts = was_n && (was_n->has_transcript || was_n->transcript_at) ? own[j] : rs_source(old, no, w, 1);
            int64_t lines = 0;
            rc = execf(l, "DELETE FROM transcript_segment WHERE note_id=?1", "i", res[j].id);
            for (size_t k = 0; rc == TC_OK && k < nl; k++) {
                if (ln[k].to != (int)j) continue;
                double base = (double)w->start_frame * fr_ms, end = (double)(w->end_frame - w->start_frame) * fr_ms;
                double t0 = fmin(fmax(ln[k].t0 - base, 0), end), t1 = fmin(fmax(ln[k].t1 - base, t0), end);
                rc = execf(l, "INSERT INTO transcript_segment(note_id, t0_ms, t1_ms, text, unsure) VALUES(?1,?2,?3,?4,?5)",
                           "iiitt", res[j].id, (int64_t)llround(t0 / speed), (int64_t)llround(t1 / speed), ln[k].text,
                           ln[k].unsure);
                lines++;
            }
            if (rc == TC_OK)
                rc = execf(l, "UPDATE note SET has_transcript=?2, transcript_model=?3, transcript_lang=?4, transcript_at=?5"
                              " WHERE id=?1", "iitti", res[j].id, (int64_t)(lines > 0), ts >= 0 ? old[ts].transcript_model : "",
                           ts >= 0 ? old[ts].transcript_lang : "", ts >= 0 ? old[ts].transcript_at : (int64_t)0);
            if (rc == TC_OK && ts >= 0) rc = count_words(l, res[j].id);
        }
    }
    for (size_t i = 0; rc == TC_OK && i < no; i++) {
        const char *p = old[i].cleaned_path;
        int used = !p;
        for (size_t j = 0; !used && j < n; j++) used = notes[j].cleaned_path && !strcmp(notes[j].cleaned_path, p);
        if (!used) {
            char **nv = realloc(went.v, (went.n + 1) * sizeof *nv), *d = dup_str(p);
            if (nv) went.v = nv;
            if (!nv || !d) { free(d); rc = TC_E_NOMEM; break; }
            went.v[went.n++] = d;
        }
        if (o[i].owner >= 0) continue;
        rc = execf(l, "DELETE FROM note_fts WHERE rowid=?1", "i", old[i].id);
        if (rc == TC_OK) rc = execf(l, "DELETE FROM note WHERE id=?1", "i", old[i].id);
    }
    for (size_t j = 0; rc == TC_OK && j < n; j++) rc = reindex_note(l, res[j].id);
    if (rc == TC_OK)
        rc = execf(l, "UPDATE side SET clean_hiss_on=?2, clean_hiss_strength=?3, clean_hum_on=?4, clean_hum_f0=?5,"
                      " clean_level_on=?6, clean_speed_on=?7, clean_speed_coarse=?8, clean_speed_fine_pct=?9, clean_trim_on=?10,"
                      " clean_level_db=?11, clean_hum_strength=?12, clean_lowcut_on=?13, clean_lowcut_hz=?14, clean_highcut_on=?15,"
                      " clean_highcut_hz=?16, clean_clarity_on=?17, clean_clarity_db=?18, clean_click_on=?19, clean_click_strength=?20,"
                      " clean_gate_on=?21, clean_gate_db=?22 WHERE id=?1", "iiiiiiiddidiiiiiidiiid", side_id,
                   (int64_t)c->hiss_on, (int64_t)c->hiss_strength, (int64_t)c->hum_on, (int64_t)c->hum_f0,
                   (int64_t)c->level_on, (int64_t)c->speed_on, c->speed_coarse, c->speed_fine_pct, (int64_t)c->trim_on,
                   c->level_db, (int64_t)c->hum_strength, (int64_t)c->lowcut_on, (int64_t)c->lowcut_hz,
                   (int64_t)c->highcut_on, (int64_t)c->highcut_hz, (int64_t)c->clarity_on, c->clarity_db,
                   (int64_t)c->click_on, (int64_t)c->click_strength, (int64_t)c->gate_on, c->gate_db);
    if (rc == TC_OK) rc = drop_orphan_tags(l);
    if (rc == TC_OK && lib_reopened(l) == side_id) rc = run(l, PENDING_DONE_SQL);
    if (rc == TC_OK) rc = loose_paths(l, &went);
    rc = tx_end(l, rc);
    sync_full(l, 0);
    if (rc == TC_OK && out) memcpy(out, res, n * sizeof *out);
    if (rc == TC_OK && gone) *gone = went; else lib_paths_free(&went);
    for (size_t k = 0; k < nl; k++) {
        free(ln[k].text);
        free(ln[k].unsure);
    }
    free(ln);
    free(res);
    free(own);
    free(o);
    lib_notes_free(old, no);
    return rc;
}

/* ---- after an unexpected stop ---- */

static int loose_paths(lib *l, const lib_paths *paths)
{
    int rc = TC_OK;
    int64_t now = (int64_t)time(NULL);
    for (size_t i = 0; rc == TC_OK && paths && i < paths->n; i++)
        rc = execf(l, "INSERT OR IGNORE INTO loose(path, added_at) VALUES(?1,?2)", "ti", paths->v[i], now);
    return rc;
}

uint64_t lib_changes(lib *l) { return l && l->db ? (uint64_t)sqlite3_total_changes64(l->db) : 0; }

/* Every commit so far on the disk, from connection db: a passive checkpoint syncs the WAL before it
 * copies its pages into tapes.db (and tapes.db after). It does not wait for a writer, and copies no
 * further than a reader's snapshot: asked again until every frame is in. */
static int checkpoint(sqlite3 *db)
{
    for (int i = 0; i < 50; i++) {
        int log = -1, done = -1;
        int r = sqlite3_wal_checkpoint_v2(db, NULL, SQLITE_CHECKPOINT_PASSIVE, &log, &done);
        if (r == SQLITE_OK && (log <= 0 || done >= log)) return TC_OK;
        if (r != SQLITE_OK && r != SQLITE_BUSY && r != SQLITE_LOCKED) return TC_E_DB;
        sqlite3_sleep(i < 10 ? 2 : 20);
    }
    return TC_E_DB;
}

int lib_sync(lib *l) { return l ? checkpoint(l->db) : TC_E_ARG; }

struct lib_syncer { sqlite3 *db; };

lib_syncer *lib_syncer_open(const char *root)
{
    if (!root) return NULL;
    size_t n = strlen(root) + 16;
    char *path = malloc(n);
    lib_syncer *s = calloc(1, sizeof *s);
    if (!path || !s) { free(path); free(s); return NULL; }
    snprintf(path, n, "%s/tapes.db", root);
    int ok = sqlite3_open_v2(path, &s->db, SQLITE_OPEN_READWRITE, NULL) == SQLITE_OK;
    free(path);
    if (!ok) { sqlite3_close(s->db); free(s); return NULL; }
    return s;
}

int lib_syncer_run(lib_syncer *s)
{
    if (!s) return TC_E_ARG;
    /* a read first: a connection knows the database is in WAL mode only once it has looked */
    if (sqlite3_exec(s->db, "PRAGMA schema_version", NULL, NULL, NULL) != SQLITE_OK) return TC_E_DB;
    return checkpoint(s->db);
}

void lib_syncer_close(lib_syncer *s)
{
    if (!s) return;
    sqlite3_close(s->db);
    free(s);
}

int lib_quick_check(lib *l, char *msg, size_t cap)
{
    if (msg && cap) msg[0] = 0;
    sqlite3_stmt *st;
    if (!l || prepare(l, &st, "PRAGMA quick_check", "") != TC_OK) {
        if (l && msg && cap) snprintf(msg, cap, "%s", sqlite3_errmsg(l->db));
        return l && (sqlite3_extended_errcode(l->db) & 0xFF) == SQLITE_CORRUPT ? 0 : -1;
    }
    int s = sqlite3_step(st), ok = -1;
    if (s == SQLITE_ROW) {
        const char *v = nz((const char *)sqlite3_column_text(st, 0));
        ok = !strcmp(v, "ok");
        if (msg && cap) snprintf(msg, cap, "%s", v);
    } else {
        int ec = sqlite3_extended_errcode(l->db) & 0xFF;
        if (msg && cap) snprintf(msg, cap, "%s", sqlite3_errmsg(l->db));
        ok = ec == SQLITE_CORRUPT || ec == SQLITE_NOTADB ? 0 : -1;
    }
    sqlite3_finalize(st);
    return ok;
}

int lib_loose_add(lib *l, const char *const *paths, size_t n)
{
    if (!l || (n && !paths)) return TC_E_ARG;
    int rc = tx_begin(l);
    int64_t now = (int64_t)time(NULL);
    for (size_t i = 0; rc == TC_OK && i < n; i++)
        if (paths[i] && paths[i][0])
            rc = execf(l, "INSERT OR IGNORE INTO loose(path, added_at) VALUES(?1,?2)", "ti", paths[i], now);
    return tx_end(l, rc);
}

static int is_abs(const char *p)
{
    return p[0] == '/' || p[0] == '\\' || (p[0] && p[1] == ':');
}

/* 1 if a row of the library names the file at rel: a side's original, a note's cleaned copy, the
 * pending side or the one behind it, or a copy kept beside one of those (store.h). -1: could not
 * look. */
static int named(lib *l, const char *rel)
{
    static const char *const direct[] = {
        "SELECT 1 FROM side WHERE original_path=?1", "SELECT 1 FROM note WHERE cleaned_path=?1",
        "SELECT 1 FROM pending WHERE path=?1", "SELECT 1 FROM pending_next WHERE path=?1",
    };
    for (size_t i = 0; i < sizeof direct / sizeof *direct; i++) {
        sqlite3_stmt *st;
        if (prepare(l, &st, direct[i], "t", rel) != TC_OK) return -1;
        int r = sqlite3_step(st);
        sqlite3_finalize(st);
        if (r == SQLITE_ROW) return 1;
        if (r != SQLITE_DONE) return -1;
    }
    /* a copy beside an original: the same name with a lossy format's extension */
    const char *dot = strrchr(rel, '.'), *sl = strrchr(rel, '/');
    if (!dot || (sl && dot < sl)) return 0;
    size_t stem = (size_t)(dot - rel);
    char like[1300];
    size_t k = 0;
    for (size_t i = 0; i < stem && k + 3 < sizeof like; i++) {
        if (rel[i] == '%' || rel[i] == '_' || rel[i] == '\\') like[k++] = '\\';
        like[k++] = rel[i];
    }
    if (k + 3 >= sizeof like) return -1;
    like[k++] = '.';
    like[k++] = '%';
    like[k] = 0;
    sqlite3_stmt *st;
    if (prepare(l, &st, "SELECT original_path FROM side WHERE original_path LIKE ?1 ESCAPE '\\'"
                        " UNION SELECT path FROM pending WHERE path LIKE ?1 ESCAPE '\\'"
                        " UNION SELECT path FROM pending_next WHERE path LIKE ?1 ESCAPE '\\'", "t", like) != TC_OK)
        return -1;
    int found = 0, r;
    while (!found && (r = sqlite3_step(st)) == SQLITE_ROW) {
        const char *o = nz((const char *)sqlite3_column_text(st, 0));
        for (int c = 0; !found && c < store_count(); c++) {
            char b[1100];
            if (store_beside(o, store_codec_at(c)->format, b, sizeof b) && !strcmp(b, rel)) found = 1;
        }
    }
    sqlite3_finalize(st);
    return found;
}

int lib_named(lib *l, const char *rel) { return l && rel ? named(l, rel) : -1; }

int lib_sweep(lib *l, int *removed)
{
    if (removed) *removed = 0;
    if (!l) return TC_E_ARG;
    lib_paths all = { NULL, 0 };
    int rc = collect_paths(l, "SELECT path FROM loose WHERE ?1=?1 ORDER BY path", 0, &all);
    for (size_t i = 0; rc == TC_OK && i < all.n; i++) {
        const char *p = all.v[i];
        int abs = is_abs(p), nm = abs ? 0 : named(l, p);
        if (nm < 0) { rc = TC_E_DB; break; }
        if (!nm && !strstr(p, "..")) {
            char full[1400];
            size_t L = strlen(p);
            /* outside the library only what was made to be renamed: an export's .part and .tmp.wav */
            int may = !abs || (L > 5 && !strcmp(p + L - 5, ".part")) || (L > 8 && !strcmp(p + L - 8, ".tmp.wav"));
            if (abs) snprintf(full, sizeof full, "%s", p);
            else snprintf(full, sizeof full, "%s/%s", l->root, p);
            if (may && tc_path_kind(full) == TC_PATH_FILE && tc_remove(full) == 0 && removed) (*removed)++;
            const char *sl = strrchr(p, '/');
            if (!abs && sl && !strncmp(p, "audio/", 6) && sl > p + 5) {   /* the tape's folder, if now empty */
                snprintf(full, sizeof full, "%s/%.*s", l->root, (int)(sl - p), p);
                if (tc_dir_empty(full)) tc_rmdir(full);
            }
        }
        if (rc == TC_OK) rc = execf(l, "DELETE FROM loose WHERE path=?1", "t", p);
    }
    lib_paths_free(&all);
    return rc;
}

int lib_draft_put(lib *l, const char *path, int64_t frames, const char *text)
{
    if (!l || !path || !text) return TC_E_ARG;
    return execf(l, "INSERT OR REPLACE INTO review_draft(id, path, frames, data, saved_at) VALUES(1,?1,?2,?3,?4)",
                 "titi", path, frames, text, (int64_t)time(NULL));
}

int lib_draft_get(lib *l, const char *path, int64_t frames, char **text)
{
    if (!l || !path || !text) return TC_E_ARG;
    *text = NULL;
    sqlite3_stmt *st;
    int rc = prepare(l, &st, "SELECT data FROM review_draft WHERE id=1 AND path=?1 AND frames=?2", "ti", path, frames);
    if (rc != TC_OK) return rc;
    int r = sqlite3_step(st);
    if (r == SQLITE_ROW) rc = (*text = col_dup(st, 0)) ? TC_OK : TC_E_NOMEM;
    else rc = r == SQLITE_DONE ? TC_E_NOTFOUND : TC_E_DB;
    sqlite3_finalize(st);
    return rc;
}

int lib_draft_clear(lib *l) { return l ? run(l, "DELETE FROM review_draft") : TC_E_ARG; }

int lib_tr_want(lib *l, int64_t note_id, int on)
{
    if (!l) return TC_E_ARG;
    if (on) return execf(l, "INSERT OR IGNORE INTO tr_wanted(note_id, added_at) SELECT id, ?2 FROM note WHERE id=?1",
                         "ii", note_id, (int64_t)time(NULL));
    return execf(l, "DELETE FROM tr_wanted WHERE note_id=?1", "i", note_id);
}

int lib_tr_wanted(lib *l, int64_t **ids, size_t *n)
{
    if (!l || !ids || !n) return TC_E_ARG;
    *ids = NULL;
    *n = 0;
    sqlite3_stmt *st;
    int rc = prepare(l, &st, "SELECT note_id FROM tr_wanted ORDER BY seq", "");
    if (rc != TC_OK) return rc;
    size_t cap = 0;
    int r;
    while ((r = sqlite3_step(st)) == SQLITE_ROW) {
        if (*n == cap) {
            size_t nc = cap ? cap * 2 : 16;
            int64_t *nv = realloc(*ids, nc * sizeof *nv);
            if (!nv) { rc = TC_E_NOMEM; break; }
            *ids = nv;
            cap = nc;
        }
        (*ids)[(*n)++] = sqlite3_column_int64(st, 0);
    }
    if (rc == TC_OK && r != SQLITE_DONE) rc = TC_E_DB;
    sqlite3_finalize(st);
    if (rc != TC_OK) { free(*ids); *ids = NULL; *n = 0; }
    return rc;
}

int lib_tr_clear(lib *l) { return l ? run(l, "DELETE FROM tr_wanted") : TC_E_ARG; }
