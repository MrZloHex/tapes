#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <direct.h>
#define MKDIR(p) _mkdir(p)
#else
#include <sys/stat.h>
#include <unistd.h>
#define MKDIR(p) mkdir(p, 0755)
#endif

#include "library.h"
#include "sqlite3.h"
#include "tcfile.h"
#include "testutil.h"

#define ROOT "test_lib_tmp"
#define ROOT_V1 "test_lib_v1_tmp"

/* folders by tc_rmdir: on Windows remove() takes files only */
static void cleanup(void)
{
    remove(ROOT "/tapes.db");
    remove(ROOT "/tapes.db-journal");
    remove(ROOT "/tapes.db-wal");
    remove(ROOT "/tapes.db-shm");
    tc_rmdir(ROOT "/audio");
    tc_rmdir(ROOT);
}

/* lib_search's hits; lib_search_notes must give the same notes in the same order, and each as lib_note_get. */
static size_t search_count(lib *l, const char *q, int64_t *first)
{
    int64_t *ids;
    size_t n;
    int rc = lib_search(l, q, &ids, &n);
    if (rc != TC_OK) { printf("search \"%s\" failed: %s\n", q, tc_strerror(rc)); g_failures++; return 0; }
    if (n && first) *first = ids[0];
    lib_note *v = NULL;
    size_t nv = 0;
    CHECK(lib_search_notes(l, q, &v, &nv) == TC_OK && nv == n);
    for (size_t i = 0; i < nv && i < n; i++) {
        lib_note one = { 0 };
        CHECK(v[i].id == ids[i] && lib_note_get(l, ids[i], &one) == TC_OK);
        CHECK(!strcmp(v[i].title, one.title) && v[i].tape_id == one.tape_id && v[i].side == one.side &&
              v[i].idx == one.idx && !strcmp(v[i].original_path, one.original_path) &&
              !strcmp(v[i].notes_text, one.notes_text) && v[i].words == one.words);
        lib_note_clear(&one);
    }
    lib_notes_free(v, nv);
    free(ids);
    return n;
}

/* lib_notes_tags of every note as lib_note_get_tags of each. */
static void check_all_tags(lib *l)
{
    lib_note *v = NULL;
    size_t n = 0;
    CHECK(lib_notes_all(l, &v, &n) == TC_OK && n > 0);
    char **csv = calloc(n + 1, sizeof *csv);
    CHECK(csv && lib_notes_tags(l, v, n, csv) == TC_OK);
    for (size_t i = 0; csv && i < n; i++) {
        char *one = NULL;
        CHECK(lib_note_get_tags(l, v[i].id, &one) == TC_OK && csv[i] && !strcmp(csv[i], one));
        free(one);
        free(csv[i]);
    }
    free(csv);
    CHECK(lib_notes_tags(l, v, 0, NULL) == TC_OK);
    lib_notes_free(v, n);
}

static int contains(const lib_paths *p, const char *s)
{
    for (size_t i = 0; i < p->n; i++) if (!strcmp(p->v[i], s)) return 1;
    return 0;
}

/* A library as the first version of the program wrote it (schema 1, no pending
 * table yet), with one transcribed note. */
static const char *V1_SQL =
    "CREATE TABLE schema_version(version INTEGER NOT NULL);"
    "CREATE TABLE tape( id INTEGER PRIMARY KEY, name TEXT NOT NULL, cassette TEXT NOT NULL CHECK(cassette IN ('MC-60','MC-90')), created_at INTEGER NOT NULL);"
    "CREATE TABLE side( id INTEGER PRIMARY KEY, tape_id INTEGER NOT NULL REFERENCES tape(id) ON DELETE CASCADE, side TEXT NOT NULL CHECK(side IN ('A','B')), speed_cms REAL NOT NULL, sample_rate INTEGER NOT NULL, frames INTEGER NOT NULL, original_path TEXT NOT NULL, digitized_at INTEGER NOT NULL, clean_hiss_on INTEGER NOT NULL, clean_hiss_strength INTEGER NOT NULL, clean_hum_on INTEGER NOT NULL, clean_hum_f0 INTEGER NOT NULL, clean_level_on INTEGER NOT NULL, clean_speed_on INTEGER NOT NULL, clean_speed_coarse REAL NOT NULL, clean_speed_fine_pct REAL NOT NULL, clean_trim_on INTEGER NOT NULL);"
    "CREATE INDEX side_tape ON side(tape_id);"
    "CREATE TABLE note( id INTEGER PRIMARY KEY, side_id INTEGER NOT NULL REFERENCES side(id) ON DELETE CASCADE, idx INTEGER NOT NULL, title TEXT NOT NULL DEFAULT '', start_frame INTEGER NOT NULL, end_frame INTEGER NOT NULL, cleaned_path TEXT, recorded_text TEXT NOT NULL DEFAULT '', notes_text TEXT NOT NULL DEFAULT '', has_transcript INTEGER NOT NULL DEFAULT 0, created_at INTEGER NOT NULL);"
    "CREATE INDEX note_side ON note(side_id, idx);"
    "CREATE TABLE tag(id INTEGER PRIMARY KEY, name TEXT NOT NULL UNIQUE COLLATE NOCASE);"
    "CREATE TABLE note_tag( note_id INTEGER NOT NULL REFERENCES note(id) ON DELETE CASCADE, tag_id INTEGER NOT NULL REFERENCES tag(id) ON DELETE CASCADE, PRIMARY KEY(note_id, tag_id));"
    "CREATE INDEX note_tag_tag ON note_tag(tag_id);"
    "CREATE TABLE transcript_segment( note_id INTEGER NOT NULL REFERENCES note(id) ON DELETE CASCADE, t0_ms INTEGER NOT NULL, t1_ms INTEGER NOT NULL, text TEXT NOT NULL);"
    "CREATE INDEX transcript_note ON transcript_segment(note_id, t0_ms);"
    "CREATE VIRTUAL TABLE note_fts USING fts5( title, notes_text, tags, transcript, tokenize='unicode61 remove_diacritics 2');"
    "INSERT INTO schema_version VALUES(1);"
    "INSERT INTO tape VALUES(1, 'Old tape', 'MC-60', 1700000000);"
    "INSERT INTO side VALUES(1, 1, 'A', 2.4, 48000, 480000, 'audio/old.wav', 1700000000, 1, 60, 1, 50, 1, 0, 1.0, 0.0, 1);"
    "INSERT INTO note VALUES(1, 1, 0, 'Letter', 0, 240000, NULL, '1995', '', 1, 1700000000);"
    "INSERT INTO note VALUES(2, 1, 1, 'Second', 240000, 480000, NULL, '', '', 0, 1700000000);"
    "INSERT INTO transcript_segment VALUES(1, 0, 2000, 'dear grandmother');"
    "INSERT INTO transcript_segment VALUES(1, 2500, 4000, 'we are well');"
    "INSERT INTO note_fts(rowid, title, notes_text, tags, transcript) VALUES(1, 'Letter', '', '', 'dear grandmother we are well');"
    "INSERT INTO note_fts(rowid, title, notes_text, tags, transcript) VALUES(2, 'Second', '', '', '');";

/* A library as version 2 wrote it (with the pending table), ids with gaps:
 * tapes 3 and 7, sides 5, 6 and 9, notes 11 to 14, tags, text and a pending side. */
static const char *V2_SQL =
    "CREATE TABLE schema_version(version INTEGER NOT NULL);"
    "CREATE TABLE tape( id INTEGER PRIMARY KEY, name TEXT NOT NULL, cassette TEXT NOT NULL CHECK(cassette IN ('MC-60','MC-90')), created_at INTEGER NOT NULL);"
    "CREATE TABLE side( id INTEGER PRIMARY KEY, tape_id INTEGER NOT NULL REFERENCES tape(id) ON DELETE CASCADE, side TEXT NOT NULL CHECK(side IN ('A','B')), speed_cms REAL NOT NULL, sample_rate INTEGER NOT NULL, frames INTEGER NOT NULL, original_path TEXT NOT NULL, digitized_at INTEGER NOT NULL, clean_hiss_on INTEGER NOT NULL, clean_hiss_strength INTEGER NOT NULL, clean_hum_on INTEGER NOT NULL, clean_hum_f0 INTEGER NOT NULL, clean_level_on INTEGER NOT NULL, clean_speed_on INTEGER NOT NULL, clean_speed_coarse REAL NOT NULL, clean_speed_fine_pct REAL NOT NULL, clean_trim_on INTEGER NOT NULL);"
    "CREATE INDEX side_tape ON side(tape_id);"
    "CREATE TABLE note( id INTEGER PRIMARY KEY, side_id INTEGER NOT NULL REFERENCES side(id) ON DELETE CASCADE, idx INTEGER NOT NULL, title TEXT NOT NULL DEFAULT '', start_frame INTEGER NOT NULL, end_frame INTEGER NOT NULL, cleaned_path TEXT, recorded_text TEXT NOT NULL DEFAULT '', notes_text TEXT NOT NULL DEFAULT '', has_transcript INTEGER NOT NULL DEFAULT 0, created_at INTEGER NOT NULL, transcript_model TEXT NOT NULL DEFAULT '', transcript_lang TEXT NOT NULL DEFAULT '', transcript_at INTEGER NOT NULL DEFAULT 0);"
    "CREATE INDEX note_side ON note(side_id, idx);"
    "CREATE TABLE tag(id INTEGER PRIMARY KEY, name TEXT NOT NULL UNIQUE COLLATE NOCASE);"
    "CREATE TABLE note_tag( note_id INTEGER NOT NULL REFERENCES note(id) ON DELETE CASCADE, tag_id INTEGER NOT NULL REFERENCES tag(id) ON DELETE CASCADE, PRIMARY KEY(note_id, tag_id));"
    "CREATE INDEX note_tag_tag ON note_tag(tag_id);"
    "CREATE TABLE transcript_segment( note_id INTEGER NOT NULL REFERENCES note(id) ON DELETE CASCADE, t0_ms INTEGER NOT NULL, t1_ms INTEGER NOT NULL, text TEXT NOT NULL);"
    "CREATE INDEX transcript_note ON transcript_segment(note_id, t0_ms);"
    "CREATE VIRTUAL TABLE note_fts USING fts5( title, notes_text, tags, transcript, tokenize='unicode61 remove_diacritics 2');"
    "CREATE TABLE pending( id INTEGER PRIMARY KEY CHECK(id=1), tape_id INTEGER NOT NULL REFERENCES tape(id) ON DELETE CASCADE, side TEXT NOT NULL CHECK(side IN ('A','B')), speed_cms REAL NOT NULL, path TEXT NOT NULL, sample_rate INTEGER NOT NULL, created_at INTEGER NOT NULL);"
    "INSERT INTO schema_version VALUES(1);"
    "INSERT INTO schema_version VALUES(2);"
    "INSERT INTO tape VALUES(3, 'Kitchen', 'MC-60', 1700000000);"
    "INSERT INTO tape VALUES(7, 'Holiday', 'MC-90', 1700000100);"
    "INSERT INTO side VALUES(5, 3, 'A', 2.4, 48000, 480000, 'audio/k_A.wav', 1700000000, 1, 60, 1, 50, 1, 0, 1.0, 0.0, 1);"
    "INSERT INTO side VALUES(6, 3, 'B', 2.4, 48000, 480000, 'audio/k_B.wav', 1700000000, 1, 60, 1, 50, 1, 0, 1.0, 0.0, 1);"
    "INSERT INTO side VALUES(9, 7, 'A', 1.2, 48000, 960000, 'audio/h_A.wav', 1700000100, 1, 60, 1, 50, 1, 0, 1.0, 0.0, 1);"
    "INSERT INTO note VALUES(11, 5, 1, 'Recipe', 0, 240000, 'audio/n11.wav', '1996', '', 1, 1700000000, 'ggml-base.bin', 'en', 1700000200);"
    "INSERT INTO note VALUES(12, 5, 2, 'Shopping', 240000, 480000, NULL, '', '', 0, 1700000000, '', '', 0);"
    "INSERT INTO note VALUES(13, 6, 1, 'Side B', 0, 480000, NULL, '', '', 0, 1700000000, '', '', 0);"
    "INSERT INTO note VALUES(14, 9, 1, 'Beach', 0, 960000, NULL, '', 'sea', 0, 1700000100, '', '', 0);"
    "INSERT INTO tag VALUES(2, 'family');"
    "INSERT INTO note_tag VALUES(11, 2);"
    "INSERT INTO note_tag VALUES(14, 2);"
    "INSERT INTO transcript_segment VALUES(11, 0, 2000, 'flour and sugar');"
    "INSERT INTO note_fts(rowid, title, notes_text, tags, transcript) VALUES(11, 'Recipe', '', 'family', 'flour and sugar');"
    "INSERT INTO note_fts(rowid, title, notes_text, tags, transcript) VALUES(12, 'Shopping', '', '', '');"
    "INSERT INTO note_fts(rowid, title, notes_text, tags, transcript) VALUES(13, 'Side B', '', '', '');"
    "INSERT INTO note_fts(rowid, title, notes_text, tags, transcript) VALUES(14, 'Beach', 'sea', 'family', '');"
    "INSERT INTO pending VALUES(1, 3, 'A', 2.4, 'audio/tape-3/side-A-1-original.wav', 48000, 1700000300);";

static int raw_sql(const char *sql)
{
    sqlite3 *db = NULL;
    int ok = sqlite3_open(ROOT_V1 "/tapes.db", &db) == SQLITE_OK &&
             sqlite3_exec(db, sql, NULL, NULL, NULL) == SQLITE_OK;
    sqlite3_close(db);
    return ok;
}

/* The first column of the first row of sql on the test database as an int (-1: none). */
static int64_t raw_int(const char *sql)
{
    sqlite3 *db = NULL;
    sqlite3_stmt *st = NULL;
    int64_t v = -1;
    if (sqlite3_open(ROOT_V1 "/tapes.db", &db) == SQLITE_OK && sqlite3_prepare_v2(db, sql, -1, &st, NULL) == SQLITE_OK &&
        sqlite3_step(st) == SQLITE_ROW)
        v = sqlite3_column_int64(st, 0);
    sqlite3_finalize(st);
    sqlite3_close(db);
    return v;
}

/* The same on the library the main test works on (ROOT). */
static int64_t db_int(const char *sql)
{
    sqlite3 *db = NULL;
    sqlite3_stmt *st = NULL;
    int64_t v = -1;
    if (sqlite3_open(ROOT "/tapes.db", &db) == SQLITE_OK && sqlite3_prepare_v2(db, sql, -1, &st, NULL) == SQLITE_OK &&
        sqlite3_step(st) == SQLITE_ROW)
        v = sqlite3_column_int64(st, 0);
    sqlite3_finalize(st);
    sqlite3_close(db);
    return v;
}

static int raw_version(void) { return (int)raw_int("SELECT max(version) FROM schema_version"); }

/* The database file's change counter (header bytes 24-27), -1 if unreadable. */
static long file_counter(void)
{
    unsigned char h[28];
    FILE *f = fopen(ROOT_V1 "/tapes.db", "rb");
    size_t got = f ? fread(h, 1, sizeof h, f) : 0;
    if (f) fclose(f);
    return got == sizeof h ? (long)h[24] << 24 | (long)h[25] << 16 | (long)h[26] << 8 | (long)h[27] : -1;
}

/* The whole schema and every table's rows (with their ids) as one text, to
 * compare a database before and after something. */
static char *raw_snapshot(void)
{
    static const char *const sql[] = {
        "SELECT group_concat(type || ' ' || name || ' ' || coalesce(sql, ''), char(10)) FROM"
        " (SELECT * FROM sqlite_master ORDER BY name)",
        "SELECT group_concat(version, ',') FROM schema_version",
        "SELECT group_concat(id || ':' || name || ':' || cassette || ':' || created_at, ',') FROM (SELECT * FROM tape ORDER BY id)",
        "SELECT group_concat(id || ':' || tape_id || ':' || side || ':' || frames || ':' || original_path, ',') FROM"
        " (SELECT * FROM side ORDER BY id)",
        "SELECT group_concat(id || ':' || side_id || ':' || idx || ':' || title || ':' || transcript_model, ',') FROM"
        " (SELECT * FROM note ORDER BY id)",
        "SELECT group_concat(note_id || ':' || tag_id, ',') FROM (SELECT * FROM note_tag ORDER BY note_id, tag_id)",
        "SELECT group_concat(id || ':' || name, ',') FROM (SELECT * FROM tag ORDER BY id)",
        "SELECT group_concat(note_id || ':' || t0_ms || ':' || text, ',') FROM (SELECT * FROM transcript_segment ORDER BY note_id, t0_ms)",
        "SELECT group_concat(rowid || ':' || title || ':' || transcript, ',') FROM (SELECT rowid, * FROM note_fts ORDER BY rowid)",
        "SELECT group_concat(tape_id || ':' || side || ':' || path, ',') FROM pending",
    };
    sqlite3 *db = NULL;
    size_t n = 0, cap = 1;
    char *out = calloc(1, 1);
    if (sqlite3_open(ROOT_V1 "/tapes.db", &db) != SQLITE_OK) { sqlite3_close(db); return out; }
    for (size_t i = 0; out && i < sizeof sql / sizeof *sql; i++) {
        sqlite3_stmt *st = NULL;
        const char *v = NULL;
        if (sqlite3_prepare_v2(db, sql[i], -1, &st, NULL) == SQLITE_OK && sqlite3_step(st) == SQLITE_ROW)
            v = (const char *)sqlite3_column_text(st, 0);
        if (!v) v = "(none)";
        size_t k = strlen(v);
        char *p = realloc(out, cap + k + 1);
        if (p) {
            out = p;
            memcpy(out + n, v, k);
            n += k;
            out[n++] = '\n';
            out[n] = 0;
            cap += k + 1;
        }
        sqlite3_finalize(st);
    }
    sqlite3_close(db);
    return out;
}

static void cleanup_v1(void)
{
    remove(ROOT_V1 "/tapes.db");
    remove(ROOT_V1 "/tapes.db-journal");
    remove(ROOT_V1 "/tapes.db-wal");
    remove(ROOT_V1 "/tapes.db-shm");
    remove(ROOT_V1 "/tapes.db.v1.bak");
    remove(ROOT_V1 "/tapes.db.v2.bak");
    remove(ROOT_V1 "/tapes.db.v3.bak");
    remove(ROOT_V1 "/tapes.db.v4.bak");
    remove(ROOT_V1 "/tapes.db.v4.bak.part/x");
    tc_rmdir(ROOT_V1 "/tapes.db.v4.bak.part");
    tc_rmdir(ROOT_V1 "/audio");
    tc_rmdir(ROOT_V1);
}

static void test_migration(void)
{
    cleanup_v1();
    CHECK(MKDIR(ROOT_V1) == 0);
    CHECK(raw_sql(V1_SQL) && raw_version() == 1);
    lib *l = NULL;
    CHECK(lib_open(ROOT_V1, &l) == TC_OK);
    if (!l) return;
    CHECK(raw_version() == 5);                                  /* through 2, 3 and 4, in one go */
    {   /* a copy of the library as it was, before the migration */
        FILE *bf = fopen(ROOT_V1 "/tapes.db.v1.bak", "rb");
        CHECK(bf != NULL);
        if (bf) fclose(bf);
    }
    CHECK(raw_int("SELECT count(*) FROM schema_version") == 5);
    /* the side that was there has the new cleaning knobs: steps off, values at their defaults */
    CHECK(raw_int("SELECT count(*) FROM side WHERE clean_level_db=-20 AND clean_hum_strength=100 AND clean_lowcut_on=0"
                  " AND clean_lowcut_hz=80 AND clean_highcut_on=0 AND clean_highcut_hz=7000 AND clean_clarity_on=0"
                  " AND clean_clarity_db=3 AND clean_click_on=0 AND clean_click_strength=50 AND clean_gate_on=0"
                  " AND clean_gate_db=12") == raw_int("SELECT count(*) FROM side"));
    CHECK(raw_int("SELECT count(*) FROM side") > 0);
    CHECK(lib_tape_set_cassette(l, 1, "MC-30") == TC_OK && lib_tape_set_cassette(l, 1, "MC-60") == TC_OK);
    lib_note n;
    CHECK(lib_note_get(l, 1, &n) == TC_OK && n.has_transcript && !strcmp(n.title, "Letter") &&
          !strcmp(n.recorded_text, "1995") && !n.transcript_model[0] && !n.transcript_lang[0] && n.transcript_at == 0);
    lib_note_clear(&n);
    lib_segment *got;
    size_t ngot;
    CHECK(lib_transcript_get(l, 1, &got, &ngot) == TC_OK && ngot == 2);
    if (ngot == 2) CHECK(!strcmp(got[0].text, "dear grandmother") && got[1].t0_ms == 2500);
    lib_transcript_free(got, ngot);
    int64_t first = 0;
    CHECK(search_count(l, "grandmother", &first) == 1 && first == 1);
    lib_note *notes;
    size_t nn;
    CHECK(lib_notes_of_tape(l, 1, &notes, &nn) == TC_OK && nn == 2);
    lib_notes_free(notes, nn);
    /* the new columns work, and line edits too */
    lib_segment seg = { 100, 1800, "\xD0\xBF\xD1\x80\xD0\xB8\xD0\xB2\xD0\xB5\xD1\x82", NULL };   /* привет */
    CHECK(lib_transcript_save(l, 2, &seg, 1, "ggml-small-q5_1.bin", "ru") == TC_OK);
    CHECK(lib_transcript_set_text(l, 1, 0, "dear grandfather") == TC_OK);
    CHECK(search_count(l, "grandmother", NULL) == 0 && search_count(l, "grandfather", NULL) == 1);
    lib_pending pd = { 1, 'B', 2.4, "audio/new.wav", 48000, 0 }, pg;
    CHECK(lib_pending_set(l, &pd) == TC_OK);                    /* the table added after version 1 */
    lib_close(l);

    /* opening again does not migrate twice */
    CHECK(lib_open(ROOT_V1, &l) == TC_OK);
    if (!l) return;
    CHECK(raw_version() == 5 && raw_int("SELECT count(*) FROM schema_version") == 5);
    CHECK(lib_note_get(l, 2, &n) == TC_OK && n.has_transcript && !strcmp(n.transcript_model, "ggml-small-q5_1.bin") &&
          !strcmp(n.transcript_lang, "ru") && n.transcript_at > 0);
    lib_note_clear(&n);
    CHECK(lib_pending_get(l, &pg) == TC_OK);
    lib_pending_free(&pg);
    lib_close(l);

    /* a library from a newer program is refused, not damaged */
    CHECK(raw_sql("INSERT INTO schema_version VALUES(6);"));
    l = NULL;
    CHECK(lib_open(ROOT_V1, &l) == TC_E_DB && l == NULL);
    CHECK(raw_version() == 6);
    cleanup_v1();
}

static int64_t tape_count_of(lib *l)
{
    lib_tape *t;
    size_t n = 0;
    if (lib_tapes_list(l, &t, &n) != TC_OK) return -1;
    lib_tapes_free(t, n);
    return (int64_t)n;
}

/* Version 2 to 3: every row and id kept, the links intact and checked, MC-30
 * accepted, a tape's deletion still cascading; reopening changes nothing. A
 * library with a broken link is refused and left exactly as it was. */
static void test_migration_v2(void)
{
    cleanup_v1();
    CHECK(MKDIR(ROOT_V1) == 0);
    CHECK(raw_sql(V2_SQL) && raw_version() == 2);
    char *before = raw_snapshot();
    lib *l = NULL;
    CHECK(lib_open(ROOT_V1, &l) == TC_OK);
    if (!l) { free(before); return; }
    CHECK(raw_version() == 5);
    CHECK(raw_int("SELECT count(*) FROM pragma_foreign_key_check") == 0);
    CHECK(raw_int("SELECT count(*) FROM sqlite_master WHERE name='tape_v3'") == 0);
    /* the same rows with the same ids: the snapshots differ only in tape's
     * CHECK (the schema lines) and the version line */
    char *after = raw_snapshot();
    CHECK(before && after && strstr(before, "'MC-60','MC-90'") && strstr(after, "'MC-30','MC-60','MC-90'"));
    {
        const char *db = before ? strstr(before, "\n1,2\n") : NULL, *da = after ? strstr(after, "\n1,2,3,4,5\n") : NULL;
        CHECK(db && da && !strcmp(db + 5, da + 11));
        CHECK(after && strstr(after, "\n3:Kitchen:MC-60:1700000000,7:Holiday:MC-90:1700000100\n"));
    }
    CHECK(raw_int("SELECT count(*) FROM tape") == 2 && raw_int("SELECT count(*) FROM side") == 3 &&
          raw_int("SELECT count(*) FROM note") == 4 && raw_int("SELECT count(*) FROM pending") == 1);
    /* side and pending still refer to tape */
    CHECK(raw_int("SELECT count(*) FROM pragma_foreign_key_list('side') WHERE \"table\"='tape'") == 1);
    CHECK(raw_int("SELECT count(*) FROM pragma_foreign_key_list('pending') WHERE \"table\"='tape'") == 1);
    free(before);
    free(after);

    /* the library works as before */
    lib_note *notes;
    size_t nn;
    CHECK(lib_notes_of_tape(l, 3, &notes, &nn) == TC_OK && nn == 3);
    if (nn == 3) CHECK(notes[0].id == 11 && notes[2].id == 13 && notes[2].side == 'B' && !strcmp(notes[0].transcript_model, "ggml-base.bin"));
    lib_notes_free(notes, nn);
    int64_t first = 0;
    CHECK(search_count(l, "flour", &first) == 1 && first == 11);
    CHECK(lib_notes_with_tag(l, "family", &notes, &nn) == TC_OK && nn == 2);
    lib_notes_free(notes, nn);
    lib_pending pg;
    CHECK(lib_pending_get(l, &pg) == TC_OK && pg.tape_id == 3 && pg.side == 'A');
    lib_pending_free(&pg);

    /* the 30-minute cassette now; still nothing else */
    CHECK(lib_tape_set_cassette(l, 7, "MC-30") == TC_OK);
    int64_t t30 = 0;
    CHECK(lib_tape_create(l, "Short", "MC-30", &t30) == TC_OK && t30 == 8);
    CHECK(lib_tape_create(l, "Bad", "MC-120", NULL) == TC_E_ARG && lib_tape_set_cassette(l, 3, "MC-120") == TC_E_ARG);
    lib_tape *tapes;
    size_t nt;
    CHECK(lib_tapes_list(l, &tapes, &nt) == TC_OK && nt == 3);
    if (nt == 3) CHECK(tapes[0].id == 3 && !strcmp(tapes[0].cassette, "MC-60") && tapes[1].id == 7 &&
                       !strcmp(tapes[1].cassette, "MC-30") && tapes[1].note_count == 1 && !strcmp(tapes[2].cassette, "MC-30"));
    lib_tapes_free(tapes, nt);
    /* the links hold: no side for a tape that is not there */
    lib_side_new bad = { 4242, 'A', 2.4, 48000, 1000, "audio/x.wav", 0, { 0 } };
    clean_settings_default(&bad.clean);
    CHECK(lib_side_add(l, &bad, NULL, 0, NULL, NULL) == TC_E_DB);

    /* deleting a tape takes its sides, notes, tags, text and the pending side with it */
    lib_paths paths = { 0 };
    CHECK(lib_tape_delete(l, 3, &paths) == TC_OK);
    CHECK(paths.n == 3 && contains(&paths, "audio/k_A.wav") && contains(&paths, "audio/k_B.wav") &&
          contains(&paths, "audio/n11.wav"));
    lib_paths_free(&paths);
    CHECK(raw_int("SELECT count(*) FROM side") == 1 && raw_int("SELECT count(*) FROM note") == 1 &&
          raw_int("SELECT count(*) FROM transcript_segment") == 0 && raw_int("SELECT count(*) FROM note_tag") == 1 &&
          raw_int("SELECT count(*) FROM pending") == 0);
    CHECK(search_count(l, "flour", NULL) == 0 && search_count(l, "beach", NULL) == 1);
    lib_close(l);

    /* opened again at version 3: nothing changes, not even the file's change counter */
    before = raw_snapshot();
    long counter = file_counter();
    CHECK(lib_open(ROOT_V1, &l) == TC_OK);
    CHECK(l && tape_count_of(l) == 2);
    lib_close(l);
    after = raw_snapshot();
    CHECK(before && after && !strcmp(before, after));
    CHECK(counter >= 0 && file_counter() == counter);
    CHECK(raw_version() == 5 && raw_int("SELECT count(*) FROM schema_version") == 5);
    free(before);
    free(after);

    /* a version 2 library with a side whose tape is gone (written with the
     * foreign keys off): refused, and left as it was */
    cleanup_v1();
    CHECK(MKDIR(ROOT_V1) == 0);
    CHECK(raw_sql(V2_SQL) && raw_sql("INSERT INTO side VALUES(20, 99, 'A', 2.4, 48000, 1, 'audio/lost.wav', 0, 1, 60, 1, 50, 1, 0, 1.0, 0.0, 1);"));
    before = raw_snapshot();
    l = NULL;
    CHECK(lib_open(ROOT_V1, &l) == TC_E_DB && l == NULL);
    after = raw_snapshot();
    CHECK(before && after && !strcmp(before, after) && raw_version() == 2);
    free(before);
    free(after);
    cleanup_v1();
}

/* Version 4 to 5 on the schema of a real version 4 library (tapes.db as Tapes 1.0 wrote it, Russian
 * text and all): every row kept, the word counts filled in from the text, the measurements empty
 * until made, the unsure words empty; then both work, an edit of a line forgets its unsure words,
 * and a new cleaned copy forgets the measurements. */
static const char *V4_REAL_SQL =
    "CREATE TABLE schema_version(version INTEGER NOT NULL);"
    "CREATE TABLE side( id INTEGER PRIMARY KEY, tape_id INTEGER NOT NULL REFERENCES tape(id) ON DELETE CASCADE, side TEXT NOT NULL CHECK(side IN ('A','B')), speed_cms REAL NOT NULL, sample_rate INTEGER NOT NULL, frames INTEGER NOT NULL, original_path TEXT NOT NULL, digitized_at INTEGER NOT NULL, clean_hiss_on INTEGER NOT NULL, clean_hiss_strength INTEGER NOT NULL, clean_hum_on INTEGER NOT NULL, clean_hum_f0 INTEGER NOT NULL, clean_level_on INTEGER NOT NULL, clean_speed_on INTEGER NOT NULL, clean_speed_coarse REAL NOT NULL, clean_speed_fine_pct REAL NOT NULL, clean_trim_on INTEGER NOT NULL, clean_level_db REAL NOT NULL DEFAULT -20, clean_hum_strength INTEGER NOT NULL DEFAULT 100, clean_lowcut_on INTEGER NOT NULL DEFAULT 0, clean_lowcut_hz INTEGER NOT NULL DEFAULT 80, clean_highcut_on INTEGER NOT NULL DEFAULT 0, clean_highcut_hz INTEGER NOT NULL DEFAULT 7000, clean_clarity_on INTEGER NOT NULL DEFAULT 0, clean_clarity_db REAL NOT NULL DEFAULT 3, clean_click_on INTEGER NOT NULL DEFAULT 0, clean_click_strength INTEGER NOT NULL DEFAULT 50, clean_gate_on INTEGER NOT NULL DEFAULT 0, clean_gate_db REAL NOT NULL DEFAULT 12);"
    "CREATE INDEX side_tape ON side(tape_id);"
    "CREATE TABLE note( id INTEGER PRIMARY KEY, side_id INTEGER NOT NULL REFERENCES side(id) ON DELETE CASCADE, idx INTEGER NOT NULL, title TEXT NOT NULL DEFAULT '', start_frame INTEGER NOT NULL, end_frame INTEGER NOT NULL, cleaned_path TEXT, recorded_text TEXT NOT NULL DEFAULT '', notes_text TEXT NOT NULL DEFAULT '', has_transcript INTEGER NOT NULL DEFAULT 0, created_at INTEGER NOT NULL, transcript_model TEXT NOT NULL DEFAULT '', transcript_lang TEXT NOT NULL DEFAULT '', transcript_at INTEGER NOT NULL DEFAULT 0);"
    "CREATE INDEX note_side ON note(side_id, idx);"
    "CREATE TABLE tag(id INTEGER PRIMARY KEY, name TEXT NOT NULL UNIQUE COLLATE NOCASE);"
    "CREATE TABLE note_tag( note_id INTEGER NOT NULL REFERENCES note(id) ON DELETE CASCADE, tag_id INTEGER NOT NULL REFERENCES tag(id) ON DELETE CASCADE, PRIMARY KEY(note_id, tag_id));"
    "CREATE INDEX note_tag_tag ON note_tag(tag_id);"
    "CREATE TABLE transcript_segment( note_id INTEGER NOT NULL REFERENCES note(id) ON DELETE CASCADE, t0_ms INTEGER NOT NULL, t1_ms INTEGER NOT NULL, text TEXT NOT NULL);"
    "CREATE INDEX transcript_note ON transcript_segment(note_id, t0_ms);"
    "CREATE VIRTUAL TABLE note_fts USING fts5( title, notes_text, tags, transcript, tokenize='unicode61 remove_diacritics 2');"
    "CREATE TABLE pending( id INTEGER PRIMARY KEY CHECK(id=1), tape_id INTEGER NOT NULL REFERENCES tape(id) ON DELETE CASCADE, side TEXT NOT NULL CHECK(side IN ('A','B')), speed_cms REAL NOT NULL, path TEXT NOT NULL, sample_rate INTEGER NOT NULL, created_at INTEGER NOT NULL);"
    "CREATE TABLE \"tape\"(id INTEGER PRIMARY KEY, name TEXT NOT NULL, cassette TEXT NOT NULL CHECK(cassette IN ('MC-30','MC-60','MC-90')), created_at INTEGER NOT NULL);"
    "INSERT INTO schema_version VALUES(2);INSERT INTO schema_version VALUES(3);INSERT INTO schema_version VALUES(4);"
    "INSERT INTO tape VALUES(1, 'Tape 01', 'MC-30', 1797700000);"
    "INSERT INTO tape VALUES(2, 'Tape 02', 'MC-30', 1797800000);"
    "INSERT INTO side VALUES(1, 1, 'A', 2.4, 48000, 3904672, 'audio/tape-1/side-A-20261218-020640-original.wav', 1797700000,"
    " 1, 30, 0, 50, 1, 0, 1.0, 0.0, 1, -20, 100, 0, 80, 0, 7000, 0, 3, 0, 50, 0, 12);"
    "INSERT INTO side VALUES(2, 1, 'A', 2.4, 48000, 4350976, 'audio/tape-1/side-A-20261221-024859-original.flac', 1797800000,"
    " 1, 30, 1, 50, 1, 0, 1.0, 0.0, 1, -20, 100, 0, 80, 0, 7000, 0, 3, 0, 50, 0, 12);"
    "INSERT INTO note VALUES(1, 1, 1, 'Untitled note 1', 0, 3904672, 'audio/tape-1/side-A-20261218-020640-note-01.wav', '', '', 1, 1797700000, 'ggml-large-v3-turbo-q5_0.bin', 'ru', 1797700100);"
    "INSERT INTO note VALUES(2, 2, 1, 'Untitled note 1', 0, 4260000, NULL, '', '', 0, 1797800000, '', '', 0);"
    "INSERT INTO transcript_segment VALUES(1, 994, 30505, '\xD0\x91\xD0\xB5\xD1\x80\xD0\xB5\xD0\xB3\xD0\xB8, \xD0\xBB\xD1\x8E\xD0\xB1\xD0\xB8, \xD0\xBB\xD1\x8E\xD0\xB1\xD0\xB8.');"
    "INSERT INTO transcript_segment VALUES(1, 30505, 34486, '\xD0\x9D\xD1\x83, 20.');"
    "INSERT INTO transcript_segment VALUES(1, 34486, 35486, '...');"
    "INSERT INTO note_fts(rowid, title, notes_text, tags, transcript) VALUES(1, 'Untitled note 1', '', '', 'x');"
    "INSERT INTO note_fts(rowid, title, notes_text, tags, transcript) VALUES(2, 'Untitled note 1', '', '', '');"
    "INSERT INTO pending VALUES(1, 2, 'A', 2.4, 'audio/tape-2/side-A-20261221-151724-original.wav', 48000, 1797855444);";

static void test_migration_v4(void)
{
    cleanup_v1();
    CHECK(MKDIR(ROOT_V1) == 0);
    CHECK(raw_sql(V4_REAL_SQL) && raw_version() == 4);
    char *before = raw_snapshot();
    lib *l = NULL;
    CHECK(lib_open(ROOT_V1, &l) == TC_OK);
    if (!l) { free(before); return; }
    CHECK(raw_version() == 5 && raw_int("SELECT count(*) FROM schema_version") == 4);
    {
        FILE *bf = fopen(ROOT_V1 "/tapes.db.v4.bak", "rb");
        CHECK(bf != NULL);
        if (bf) fclose(bf);
    }
    CHECK(raw_int("SELECT count(*) FROM pragma_foreign_key_check") == 0);
    /* every row as it was: the snapshots differ in the schema lines and the version line only */
    char *after = raw_snapshot();
    {
        const char *db = before ? strstr(before, "\n2,3,4\n") : NULL, *da = after ? strstr(after, "\n2,3,4,5\n") : NULL;
        CHECK(db && da && !strcmp(db + 7, da + 9));
    }
    free(before);
    free(after);
    /* the word counts from the text: 3 + 2 words, none in "..."; a note without text has none */
    lib_note n;
    CHECK(lib_note_get(l, 1, &n) == TC_OK && n.words == 5 && n.meas.at == 0 && n.meas.lufs == -200 && n.meas.clicks == -1);
    lib_note_clear(&n);
    CHECK(lib_note_get(l, 2, &n) == TC_OK && n.words == 0 && n.meas.at == 0);
    lib_note_clear(&n);
    lib_segment *got;
    size_t ng;
    CHECK(lib_transcript_get(l, 1, &got, &ng) == TC_OK && ng == 3);
    for (size_t i = 0; i < ng; i++) CHECK(got[i].unsure == NULL);
    lib_transcript_free(got, ng);
    lib_pending pg;
    CHECK(lib_pending_get(l, &pg) == TC_OK && pg.tape_id == 2);
    lib_pending_free(&pg);
    clean_settings cs;
    CHECK(lib_side_clean(l, 2, &cs) == TC_OK && cs.hiss_on && cs.hiss_strength == 30 && cs.hum_on && cs.level_on &&
          !cs.gate_on);
    CHECK(lib_side_clean(l, 99, &cs) == TC_E_NOTFOUND);

    /* measurements kept and read back; a new cleaned copy needs them again */
    lib_meas m = { 0, -3.1f, -24.0f, -22.8f, -63.5f, 36, 38, 0, 50, 50, 3, 3, 1 };
    CHECK(lib_note_set_meas(l, 1, &m) == TC_OK && lib_note_set_meas(l, 77, &m) == TC_E_NOTFOUND);
    CHECK(lib_note_get(l, 1, &n) == TC_OK && n.meas.at > 0 && fabs(n.meas.lufs - -22.8) < 1e-4 && n.meas.hum == 50 &&
          n.meas.clicks == 3 && n.meas.cleaned == 1 && fabs(n.meas.speech_pct - 38) < 1e-4);
    lib_note_clear(&n);
    CHECK(lib_note_set_cleaned(l, 1, "audio/tape-1/other.wav") == TC_OK);
    CHECK(lib_note_get(l, 1, &n) == TC_OK && n.meas.at == 0);
    lib_note_clear(&n);

    /* the unsure words go in with a new text and out with an edit; the count follows the text */
    lib_segment seg[2] = { { 0, 1000, "one two three", "4:3" }, { 1000, 2000, "four", NULL } };
    CHECK(lib_transcript_save(l, 2, seg, 2, "ggml-base.bin", "en") == TC_OK);
    CHECK(lib_transcript_get(l, 2, &got, &ng) == TC_OK && ng == 2);
    if (ng == 2) CHECK(got[0].unsure && !strcmp(got[0].unsure, "4:3") && got[1].unsure == NULL);
    lib_transcript_free(got, ng);
    CHECK(lib_note_get(l, 2, &n) == TC_OK && n.words == 4);
    lib_note_clear(&n);
    CHECK(lib_transcript_set_text(l, 2, 0, "one 2 three and more") == TC_OK);
    CHECK(lib_transcript_get(l, 2, &got, &ng) == TC_OK && ng == 2);
    if (ng == 2) CHECK(got[0].unsure == NULL);
    lib_transcript_free(got, ng);
    CHECK(lib_note_get(l, 2, &n) == TC_OK && n.words == 6);
    lib_note_clear(&n);
    lib_close(l);

    /* opening again changes nothing */
    CHECK(lib_open(ROOT_V1, &l) == TC_OK);
    CHECK(raw_version() == 5 && raw_int("SELECT count(*) FROM schema_version") == 4);
    lib_close(l);
    /* a new library has the same columns */
    CHECK(lib_count_words("  ab, cd\t-- 12 ") == 3 && lib_count_words("") == 0 && lib_count_words("\xD0\x94\xD0\xB0.") == 1);
    cleanup_v1();
}

/* The version of the copy kept before a migration, -1 if it is not a library; has_marker: it has
 * table marker (made by the test, not by the app). */
static int64_t bak_version(const char *path, int *has_marker)
{
    sqlite3 *db = NULL;
    sqlite3_stmt *st = NULL;
    int64_t v = -1;
    if (sqlite3_open_v2(path, &db, SQLITE_OPEN_READONLY, NULL) == SQLITE_OK &&
        sqlite3_prepare_v2(db, "SELECT max(version) FROM schema_version", -1, &st, NULL) == SQLITE_OK &&
        sqlite3_step(st) == SQLITE_ROW)
        v = sqlite3_column_int64(st, 0);
    sqlite3_finalize(st);
    st = NULL;
    if (has_marker) {
        *has_marker = sqlite3_prepare_v2(db, "SELECT 1 FROM sqlite_master WHERE name='marker'", -1, &st, NULL) ==
                          SQLITE_OK && sqlite3_step(st) == SQLITE_ROW;
        sqlite3_finalize(st);
    }
    sqlite3_close(db);
    return v;
}

/* The copy before a migration: an empty file left where it goes is made again; one that cannot
 * be made stops the migration (the library stays as it was, the error says so); a whole one
 * already there is kept. */
static void test_backup(void)
{
    const char *bak = ROOT_V1 "/tapes.db.v4.bak";
    lib *l = NULL;
    int marker = 0;

    /* a stale empty file */
    cleanup_v1();
    CHECK(MKDIR(ROOT_V1) == 0);
    CHECK(raw_sql(V4_REAL_SQL) && raw_version() == 4);
    FILE *f = fopen(bak, "wb");
    CHECK(f != NULL);
    if (f) fclose(f);
    CHECK(lib_open(ROOT_V1, &l) == TC_OK && l);
    lib_close(l);
    l = NULL;
    CHECK(raw_version() == 5 && bak_version(bak, &marker) == 4 && !marker);
    CHECK(tc_path_kind(ROOT_V1 "/tapes.db.v4.bak.part") == TC_PATH_NONE);

    /* no copy possible: the place it is written to is taken by a folder */
    cleanup_v1();
    CHECK(MKDIR(ROOT_V1) == 0);
    CHECK(raw_sql(V4_REAL_SQL) && raw_version() == 4);
    CHECK(MKDIR(ROOT_V1 "/tapes.db.v4.bak.part") == 0);
    f = fopen(ROOT_V1 "/tapes.db.v4.bak.part/x", "wb");
    if (f) fclose(f);
    CHECK(lib_open(ROOT_V1, &l) == TC_E_IO && l == NULL);
    CHECK(raw_version() == 4 && tc_path_kind(bak) == TC_PATH_NONE);
    char why[256] = "x";                    /* and it says why */
    CHECK(lib_open_why(ROOT_V1, &l, why, sizeof why) == TC_E_IO && l == NULL);
    printf("refused upgrade: %s\n", why);
    CHECK(strstr(why, "Cannot make the backup tapes.db.v4.bak before upgrading the library: ") == why);
    CHECK(strlen(why) > strlen("Cannot make the backup tapes.db.v4.bak before upgrading the library: "));
    CHECK(strstr(why, "MB free") == NULL);  /* the disk is not full: it does not say it is */
    CHECK(raw_version() == 4);
    /* and once it is free, it goes on */
    remove(ROOT_V1 "/tapes.db.v4.bak.part/x");
    tc_rmdir(ROOT_V1 "/tapes.db.v4.bak.part");
    CHECK(lib_open_why(ROOT_V1, &l, why, sizeof why) == TC_OK && l && why[0] == 0);
    lib_close(l);
    l = NULL;
    CHECK(raw_version() == 5 && bak_version(bak, NULL) == 4);

    /* a whole copy already there stays as it is */
    cleanup_v1();
    CHECK(MKDIR(ROOT_V1) == 0);
    CHECK(raw_sql(V4_REAL_SQL) && raw_sql("CREATE TABLE marker(x); VACUUM INTO 'test_lib_v1_tmp/tapes.db.v4.bak';"
                                          "DROP TABLE marker;"));
    CHECK(bak_version(bak, &marker) == 4 && marker);
    CHECK(lib_open(ROOT_V1, &l) == TC_OK && l);
    lib_close(l);
    CHECK(raw_version() == 5 && bak_version(bak, &marker) == 4 && marker);
    cleanup_v1();
}

/* Header byte 18 of tapes.db: 2 in WAL mode, 1 with the rollback journal; -1 no file. */
static int db_mode_byte(const char *root)
{
    char p[300];
    snprintf(p, sizeof p, "%s/tapes.db", root);
    FILE *f = fopen(p, "rb");
    int c = f && fseek(f, 18, SEEK_SET) == 0 ? fgetc(f) : EOF;
    if (f) fclose(f);
    return c == EOF ? -1 : c;
}

static int db_file_there(const char *root, const char *ext)
{
    char p[300];
    snprintf(p, sizeof p, "%s/tapes.db%s", root, ext);
    return tc_path_kind(p) != TC_PATH_NONE;
}

static int64_t add_one_tape(lib *l)
{
    int64_t t = 0;
    CHECK(lib_tape_create(l, "Journal", "MC-60", &t) == TC_OK);
    return t;
}

/* The journal: WAL while open, nothing beside tapes.db once closed; where WAL cannot be had (here
 * SQLite's dot-file VFS, without the shared memory WAL needs) the rollback journal, also for a
 * library left in WAL mode. */
static void test_journal(void)
{
    cleanup();
    lib *l = NULL;
    CHECK(lib_open(ROOT, &l) == TC_OK && l);
    if (!l) return;
    add_one_tape(l);
    CHECK(db_mode_byte(ROOT) == 2 && db_file_there(ROOT, "-wal") && db_file_there(ROOT, "-shm"));
    lib_close(l);
    CHECK(db_mode_byte(ROOT) == 2 && !db_file_there(ROOT, "-wal") && !db_file_there(ROOT, "-shm") &&
          !db_file_there(ROOT, "-journal"));
    CHECK(db_int("SELECT count(*) FROM tape") == 1);         /* all in tapes.db, read by another */
#ifndef _WIN32
    sqlite3_vfs *def = sqlite3_vfs_find(NULL), *dot = sqlite3_vfs_find("unix-dotfile");
    CHECK(def && dot);
    if (def && dot) {
        sqlite3_vfs_register(dot, 1);
        /* left in WAL mode: opened alone once, it goes back to the rollback journal */
        l = NULL;
        CHECK(lib_open(ROOT, &l) == TC_OK && l);
        if (l) {
            add_one_tape(l);
            CHECK(tape_count_of(l) == 2);
            lib_close(l);
        }
        CHECK(db_mode_byte(ROOT) == 1 && !db_file_there(ROOT, "-wal"));
        /* and a new library there */
        cleanup();
        l = NULL;
        CHECK(lib_open(ROOT, &l) == TC_OK && l);
        if (l) {
            add_one_tape(l);
            CHECK(db_mode_byte(ROOT) == 1 && !db_file_there(ROOT, "-wal") && tape_count_of(l) == 1);
            lib_close(l);
        }
        sqlite3_vfs_register(def, 1);
        /* back where WAL works: it is used again */
        l = NULL;
        CHECK(lib_open(ROOT, &l) == TC_OK && l);
        if (l) {
            CHECK(db_mode_byte(ROOT) == 2 && tape_count_of(l) == 1);
            lib_close(l);
        }
    }
#endif
    cleanup();
}


/* After an unexpected stop: loose files swept unless named, Review's draft, speech to text asked
 * for, the quick check, and the sync that puts the WAL into tapes.db. */
static void touch(const char *path)
{
    FILE *f = fopen(path, "wb");
    if (f) { fputs("x", f); fclose(f); }
}

static void test_recovery(void)
{
    cleanup();
    lib *l = NULL;
    CHECK(lib_open(ROOT, &l) == TC_OK && l);
    if (!l) return;
    int64_t t;
    CHECK(lib_tape_create(l, "T", "MC-60", &t) == TC_OK);
    MKDIR(ROOT "/audio/tape-1");
    touch(ROOT "/audio/tape-1/s-original.wav");
    touch(ROOT "/audio/tape-1/s-original.mp3");         /* kept beside the WAV */
    touch(ROOT "/audio/tape-1/s-note-01.wav");
    touch(ROOT "/audio/tape-1/s-note-02.wav");          /* a Save cut off: no row names it */
    touch(ROOT "/audio/tape-1/s-original.flac.part");
    touch(ROOT "/outside.part");
    char abs_part[1200], abs_other[1200], cwd[900];
#ifdef _WIN32
    /* absolute (C:\...): "." would make a path inside the library, which the sweep looks for there */
    if (!_getcwd(cwd, sizeof cwd)) snprintf(cwd, sizeof cwd, ".");
#else
    if (!getcwd(cwd, sizeof cwd)) snprintf(cwd, sizeof cwd, ".");
#endif
    snprintf(abs_part, sizeof abs_part, "%s/" ROOT "/outside.part", cwd);
    snprintf(abs_other, sizeof abs_other, "%s/" ROOT "/audio/tape-1/s-original.wav", cwd);
    const char *loose[] = { "audio/tape-1/s-original.wav", "audio/tape-1/s-original.mp3", "audio/tape-1/s-note-01.wav",
                            "audio/tape-1/s-note-02.wav", "audio/tape-1/s-original.flac.part", abs_part, abs_other,
                            "audio/tape-9/gone.wav" };
    CHECK(lib_loose_add(l, loose, sizeof loose / sizeof *loose) == TC_OK);
    lib_note_new nn = { "n1", 0, 100, "audio/tape-1/s-note-01.wav", "", "" };
    lib_side_new sd;
    memset(&sd, 0, sizeof sd);
    sd.tape_id = t;
    sd.side = 'A';
    sd.speed_cms = 2.4;
    sd.sample_rate = 8000;
    sd.frames = 100;
    sd.original_path = "audio/tape-1/s-original.wav";
    int64_t ids[1];
    CHECK(lib_side_add(l, &sd, &nn, 1, NULL, ids) == TC_OK);
    int removed = -1;
    CHECK(lib_sweep(l, &removed) == TC_OK && removed == 3);
    CHECK(tc_path_kind(ROOT "/audio/tape-1/s-original.wav") == TC_PATH_FILE);
    CHECK(tc_path_kind(ROOT "/audio/tape-1/s-original.mp3") == TC_PATH_FILE);   /* beside a named one */
    CHECK(tc_path_kind(ROOT "/audio/tape-1/s-note-01.wav") == TC_PATH_FILE);
    CHECK(tc_path_kind(ROOT "/audio/tape-1/s-note-02.wav") == TC_PATH_NONE);
    CHECK(tc_path_kind(ROOT "/audio/tape-1/s-original.flac.part") == TC_PATH_NONE);
    CHECK(tc_path_kind(ROOT "/outside.part") == TC_PATH_NONE);
    CHECK(tc_path_kind(ROOT "/audio/tape-1/s-original.wav") == TC_PATH_FILE);   /* absolute, not .part: stays */
    CHECK(lib_sweep(l, &removed) == TC_OK && removed == 0);                    /* all forgotten */
    /* a delete leaves its files loose until removed: the next sweep finishes it */
    lib_paths p = { NULL, 0 };
    CHECK(lib_note_delete(l, ids[0], &p) == TC_OK && p.n == 3);
    lib_paths_free(&p);
    CHECK(lib_sweep(l, &removed) == TC_OK && removed == 3);
    CHECK(tc_path_kind(ROOT "/audio/tape-1") == TC_PATH_NONE);                 /* the empty folder too */

    /* Review's draft: for the same file and length only; saving or discarding the side forgets it */
    char *text = NULL;
    lib_pending pd = { t, 'A', 2.4, "audio/tape-1/x.wav", 8000, 0 };
    CHECK(lib_pending_set(l, &pd) == TC_OK);
    CHECK(lib_draft_put(l, "audio/tape-1/x.wav", 800, "hello") == TC_OK);
    CHECK(lib_draft_get(l, "audio/tape-1/x.wav", 801, &text) == TC_E_NOTFOUND && !text);
    CHECK(lib_draft_get(l, "audio/tape-1/y.wav", 800, &text) == TC_E_NOTFOUND);
    CHECK(lib_draft_get(l, "audio/tape-1/x.wav", 800, &text) == TC_OK && text && !strcmp(text, "hello"));
    free(text);
    CHECK(lib_pending_clear(l) == TC_OK);
    CHECK(lib_draft_get(l, "audio/tape-1/x.wav", 800, &text) == TC_E_NOTFOUND);

    /* speech to text asked for: in order, a note deleted drops out */
    int64_t nid[2];
    lib_note_new two[2] = { { "a", 0, 10, NULL, "", "" }, { "b", 10, 20, NULL, "", "" } };
    sd.original_path = "audio/tape-1/z.wav";
    CHECK(lib_side_add(l, &sd, two, 2, NULL, nid) == TC_OK);
    CHECK(lib_tr_want(l, nid[1], 1) == TC_OK && lib_tr_want(l, nid[0], 1) == TC_OK && lib_tr_want(l, 999, 1) == TC_OK);
    int64_t *w = NULL;
    size_t nw = 0;
    CHECK(lib_tr_wanted(l, &w, &nw) == TC_OK && nw == 2 && w && w[0] == nid[1] && w[1] == nid[0]);
    free(w);
    CHECK(lib_note_delete(l, nid[1], NULL) == TC_OK);
    CHECK(lib_tr_wanted(l, &w, &nw) == TC_OK && nw == 1 && w && w[0] == nid[0]);
    free(w);
    CHECK(lib_tr_want(l, nid[0], 0) == TC_OK && lib_tr_wanted(l, &w, &nw) == TC_OK && nw == 0);
    free(w);

    char msg[200];
    CHECK(lib_quick_check(l, msg, sizeof msg) == 1 && !strcmp(msg, "ok"));

    /* the sync: a commit only in the WAL is in tapes.db itself after it (a copy of the file alone,
     * without its -wal, as the disk would have it if the WAL were lost), from another connection */
    CHECK(lib_tape_rename(l, t, "Renamed") == TC_OK);
    lib_syncer *sy = lib_syncer_open(ROOT);
    CHECK(sy != NULL);
    uint64_t c0 = lib_changes(l);
    CHECK(lib_syncer_run(sy) == TC_OK);
    lib_syncer_close(sy);
    CHECK(lib_changes(l) == c0);
    CHECK(db_int("SELECT count(*) FROM tape WHERE name='Renamed'") == 1);
    {
        FILE *a = fopen(ROOT "/tapes.db", "rb"), *b = fopen(ROOT "_copy.db", "wb");
        char buf[4096];
        size_t k;
        while (a && b && (k = fread(buf, 1, sizeof buf, a)) > 0) fwrite(buf, 1, k, b);
        if (a) fclose(a);
        if (b) fclose(b);
        sqlite3 *db = NULL;
        sqlite3_stmt *st = NULL;
        int found = 0;
        if (sqlite3_open_v2(ROOT "_copy.db", &db, SQLITE_OPEN_READONLY, NULL) == SQLITE_OK &&
            sqlite3_prepare_v2(db, "SELECT count(*) FROM tape WHERE name='Renamed'", -1, &st, NULL) == SQLITE_OK &&
            sqlite3_step(st) == SQLITE_ROW)
            found = sqlite3_column_int(st, 0);
        sqlite3_finalize(st);
        sqlite3_close(db);
        CHECK(found == 1);
        remove(ROOT "_copy.db");
        remove(ROOT "_copy.db-wal");
        remove(ROOT "_copy.db-shm");
    }
    lib_close(l);

    /* damaged: lib_open says so */
    FILE *f = fopen(ROOT "/tapes.db", "r+b");
    if (f) {
        fseek(f, 0, SEEK_SET);
        fputs("this is not a database at all, the header is gone................", f);
        fclose(f);
    }
    char why[300];
    l = NULL;
    CHECK(lib_open_why(ROOT, &l, why, sizeof why) == TC_E_DB && strstr(why, "damaged"));
    lib_close(l);
    remove(ROOT "/audio/tape-1/z.wav");
    remove(ROOT "/audio/tape-1/x.wav");
    tc_rmdir(ROOT "/audio/tape-1");
    cleanup();
}

/* ---- a saved side opened in Review again ---- */

static int tags_are(lib *l, int64_t id, const char *want)
{
    char *csv = NULL;
    int ok = lib_note_get_tags(l, id, &csv) == TC_OK && !strcmp(csv ? csv : "", want);
    if (!ok) printf("tags of %lld: \"%s\", not \"%s\"\n", (long long)id, csv ? csv : "", want);
    free(csv);
    return ok;
}

/* The text as "t0-t1:text|...". */
static int text_is(lib *l, int64_t id, const char *want)
{
    lib_segment *v;
    size_t n;
    char got[600] = "";
    if (lib_transcript_get(l, id, &v, &n) != TC_OK) return 0;
    for (size_t i = 0; i < n; i++)
        snprintf(got + strlen(got), sizeof got - strlen(got), "%lld-%lld:%s|", (long long)v[i].t0_ms,
                 (long long)v[i].t1_ms, v[i].text);
    lib_transcript_free(v, n);
    if (strcmp(got, want)) printf("text of %lld: \"%s\", not \"%s\"\n", (long long)id, got, want);
    return !strcmp(got, want);
}

static void test_reopen(void)
{
    lib *l;
    CHECK(lib_open(ROOT, &l) == TC_OK);
    int64_t t1, t2, side, id[4];
    CHECK(lib_tape_create(l, "One", "MC-60", &t1) == TC_OK && lib_tape_create(l, "Two", "MC-60", &t2) == TC_OK);
    /* 1000 frames a second: a frame is a millisecond of the side */
    lib_side_new sn = { t1, 'A', 2.4, 1000, 100000, "audio/s-original.flac", 1766577600, { 0 } };
    clean_settings_default(&sn.clean);
    sn.clean.speed_on = 0;
    lib_note_new nn[4] = {
        { "First", 0, 10000, "audio/n1.wav", "spring 1996", "one" }, { "Second", 12000, 20000, "audio/n2.wav", "", "two" },
        { "Third", 30000, 50000, "audio/n3.wav", "autumn", "three" }, { "Fourth", 60000, 70000, "audio/n4.wav", "", "" } };
    CHECK(lib_side_add(l, &sn, nn, 4, &side, id) == TC_OK);
    CHECK(lib_note_set_tags(l, id[0], "mama") == TC_OK && lib_note_set_tags(l, id[1], "papa, mama") == TC_OK &&
          lib_note_set_tags(l, id[2], "sea") == TC_OK && lib_note_set_tags(l, id[3], "last") == TC_OK);
    lib_segment s1[] = { { 0, 2000, "hello", NULL }, { 8000, 9500, "there", "0:5" } }, s2[] = { { 1000, 3000, "my dear", NULL } },
                s3[] = { { 0, 4000, "the sea", NULL }, { 9000, 12000, "was", NULL }, { 15000, 19000, "warm", NULL } };
    CHECK(lib_transcript_save(l, id[0], s1, 2, "ggml-base.bin", "en") == TC_OK &&
          lib_transcript_save(l, id[1], s2, 1, "ggml-base.bin", "en") == TC_OK &&
          lib_transcript_save(l, id[2], s3, 3, "ggml-small.bin", "ru") == TC_OK);

    /* opened: the pending side, told from a recording by its file; closed: nothing of it changed */
    lib_pending p;
    CHECK(lib_reopened(l) == 0 && lib_side_reopen(l, 999) == TC_E_NOTFOUND && lib_pending_get(l, &p) == TC_E_NOTFOUND);
    CHECK(lib_side_reopen(l, side) == TC_OK && lib_reopened(l) == side && lib_pending_get(l, &p) == TC_OK);
    CHECK(p.tape_id == t1 && p.side == 'A' && !strcmp(p.path, "audio/s-original.flac") && p.sample_rate == 1000);
    lib_pending_free(&p);
    CHECK(lib_side_reopen(l, side) == TC_E_ARG);                /* one at a time */
    {   /* an older program, which knows table pending only, sees none: its Discard would remove the original */
        sqlite3 *db;
        sqlite3_stmt *st;
        CHECK(sqlite3_open(ROOT "/tapes.db", &db) == SQLITE_OK &&
              sqlite3_prepare_v2(db, "SELECT count(*) FROM pending", -1, &st, NULL) == SQLITE_OK);
        CHECK(sqlite3_step(st) == SQLITE_ROW && sqlite3_column_int(st, 0) == 0);
        sqlite3_finalize(st);
        sqlite3_close(db);
    }
    CHECK(lib_note_delete(l, id[0], NULL) == TC_E_INREVIEW && lib_note_move(l, id[0], t2) == TC_E_INREVIEW &&
          lib_tape_delete(l, t1, NULL) == TC_E_INREVIEW);
    CHECK(lib_named(l, "audio/s-original.flac") == 1);
    CHECK(lib_pending_clear(l) == TC_OK && lib_reopened(l) == 0 && lib_named(l, "audio/s-original.flac") == 1);
    CHECK(text_is(l, id[0], "0-2000:hello|8000-9500:there|") && tags_are(l, id[1], "mama, papa"));

    /* saved as it was: every row, file and text stays, nothing to measure or remove */
    clean_settings c = sn.clean;
    lib_note_new same[4] = { { NULL, 0, 10000, "audio/n1.wav", NULL, NULL }, { NULL, 12000, 20000, "audio/n2.wav", NULL, NULL },
                             { NULL, 30000, 50000, "audio/n3.wav", NULL, NULL }, { NULL, 60000, 70000, "audio/n4.wav", NULL, NULL } };
    lib_resaved r[5];
    lib_paths gone;
    CHECK(lib_side_reopen(l, side) == TC_OK && lib_side_resave(l, side, &c, same, 4, r, &gone) == TC_OK);
    CHECK(gone.n == 0 && lib_reopened(l) == 0 && lib_pending_get(l, &p) == TC_E_NOTFOUND);
    lib_paths_free(&gone);
    for (int i = 0; i < 4; i++) CHECK(r[i].id == id[i] && !r[i].changed && !r[i].fresh);
    CHECK(text_is(l, id[2], "0-4000:the sea|9000-12000:was|15000-19000:warm|") && tags_are(l, id[2], "sea"));

    /* First and Second joined; Third cut at 40 s, its first half beginning 1 s later; Fourth dropped; a new
     * note of sound none had. A failure on the way changes nothing. */
    lib_note_new bad[2] = { { NULL, 0, 10000, NULL, NULL, NULL }, { NULL, 9000, 20000, NULL, NULL, NULL } };
    CHECK(lib_side_reopen(l, side) == TC_OK && lib_side_resave(l, side, &c, bad, 2, r, &gone) == TC_E_ARG && lib_reopened(l) == side);
    lib_note_new ed[4] = { { NULL, 0, 20000, "audio/n1-2.wav", NULL, NULL }, { "The sea", 31000, 40000, "audio/n2-2.wav", NULL, NULL },
                           { "Warm", 40000, 50000, "audio/n3-2.wav", NULL, NULL }, { "New", 80000, 90000, "audio/n4-2.wav", NULL, NULL } };
    CHECK(lib_side_resave(l, side, &c, ed, 4, r, &gone) == TC_OK);
    CHECK(gone.n == 4 && !strcmp(gone.v[0], "audio/n1.wav") && !strcmp(gone.v[3], "audio/n4.wav"));
    lib_paths_free(&gone);
    CHECK(r[0].id == id[0] && r[2].id == id[2] && r[1].id != id[2] && r[3].fresh && !r[1].fresh && r[1].changed);
    lib_note *v;
    size_t n;
    CHECK(lib_side_notes(l, side, &v, &n) == TC_OK && n == 4);
    if (n == 4) {
        CHECK(!strcmp(v[0].title, "First") && !strcmp(v[0].notes_text, "one\ntwo") && !strcmp(v[0].recorded_text, "spring 1996") &&
              v[0].end_frame == 20000 && !strcmp(v[0].cleaned_path, "audio/n1-2.wav") && v[0].idx == 1 && v[0].words == 4);
        CHECK(!strcmp(v[1].title, "The sea") && !strcmp(v[1].recorded_text, "autumn") && !v[1].notes_text[0] &&
              !strcmp(v[1].transcript_lang, "ru") && v[1].has_transcript && v[1].transcript_at > 0);
        CHECK(!strcmp(v[2].title, "Warm") && !strcmp(v[2].notes_text, "three") && v[2].idx == 3);
        CHECK(!v[3].has_transcript && !v[3].transcript_at && !v[3].recorded_text[0]);
    }
    lib_notes_free(v, n);
    CHECK(tags_are(l, r[0].id, "mama, papa") && tags_are(l, r[1].id, "sea") && tags_are(l, r[2].id, "sea") && tags_are(l, r[3].id, ""));
    CHECK(text_is(l, r[0].id, "0-2000:hello|8000-9500:there|13000-15000:my dear|"));
    CHECK(text_is(l, r[1].id, "0-3000:the sea|") && text_is(l, r[2].id, "0-2000:was|5000-9000:warm|"));
    lib_segment *sg;
    size_t ns;
    CHECK(lib_transcript_get(l, r[0].id, &sg, &ns) == TC_OK && ns == 3 && sg[1].unsure && !strcmp(sg[1].unsure, "0:5"));
    lib_transcript_free(sg, ns);
    int64_t *hits;
    CHECK(lib_note_get(l, id[3], &(lib_note){ 0 }) == TC_E_NOTFOUND && lib_note_get(l, id[1], &(lib_note){ 0 }) == TC_E_NOTFOUND);
    CHECK(lib_search(l, "dear", &hits, &n) == TC_OK && n == 1 && hits[0] == r[0].id);
    free(hits);
    lib_tag_count *tc;
    CHECK(lib_tags_list(l, &tc, &n, NULL) == TC_OK && n == 3);  /* "last" went with its note */
    lib_tags_free(tc, n);

    /* played at double speed: the cleaned copies are half as long, the text's times with them, and back */
    c.speed_on = 1;
    c.speed_coarse = 2;
    c.speed_fine_pct = 0;
    int64_t warm = r[2].id;
    lib_note_new fast[1] = { { NULL, 40000, 50000, "audio/n3-3.wav", NULL, NULL } };
    CHECK(lib_side_reopen(l, side) == TC_OK && lib_side_resave(l, side, &c, fast, 1, r, NULL) == TC_OK && r[0].id == warm);
    CHECK(text_is(l, warm, "0-1000:was|2500-4500:warm|"));
    clean_settings back;
    CHECK(lib_side_clean(l, side, &back) == TC_OK && back.speed_on && back.speed_coarse == 2 && back.level_db == c.level_db);
    c.speed_on = 0;
    fast[0].cleaned_path = NULL;
    CHECK(lib_side_reopen(l, side) == TC_OK && lib_side_resave(l, side, &c, fast, 1, r, NULL) == TC_OK);
    CHECK(text_is(l, warm, "0-2000:was|5000-9000:warm|"));

    /* a note moved to another tape makes a side of its own of the same original: each opens by itself */
    lib_note_new two[2] = { { "A", 0, 5000, NULL, NULL, NULL }, { NULL, 40000, 50000, NULL, NULL, NULL } };
    CHECK(lib_side_reopen(l, side) == TC_OK && lib_side_resave(l, side, &c, two, 2, r, NULL) == TC_OK);
    CHECK(lib_note_move(l, r[0].id, t2) == TC_OK);
    lib_note m;
    CHECK(lib_note_get(l, r[0].id, &m) == TC_OK && m.side_id != side);
    CHECK(lib_side_reopen(l, m.side_id) == TC_OK && lib_reopened(l) == m.side_id);
    CHECK(lib_note_move(l, r[1].id, t2) == TC_E_INREVIEW);      /* Review would not know of it */
    CHECK(lib_pending_clear(l) == TC_OK && lib_side_reopen(l, side) == TC_OK && lib_reopened(l) == side && lib_pending_clear(l) == TC_OK);
    lib_note_clear(&m);

    /* a recording is none */
    lib_pending rec = { t1, 'B', 2.4, "audio/b-original.wav", 48000, 0 };
    CHECK(lib_pending_set(l, &rec) == TC_OK && lib_reopened(l) == 0 && lib_side_reopen(l, side) == TC_E_ARG);
    lib_close(l);
    cleanup();
}

int main(void)
{
    cleanup();
    lib *l;
    CHECK(lib_open(ROOT, &l) == TC_OK);
    if (!l) return 1;

    /* tapes */
    int64_t t1, t2;
    CHECK(lib_tape_create(l, "Family tape", "MC-60", &t1) == TC_OK);
    CHECK(lib_tape_create(l, "Holiday", "MC-90", &t2) == TC_OK);
    CHECK(lib_tape_create(l, "Bad", "MC-45", NULL) == TC_E_ARG);
    /* the three cassettes, and nothing else */
    {
        int64_t t3;
        CHECK(lib_cassette_minutes("MC-30") == 15 && lib_cassette_minutes("MC-60") == 30 &&
              lib_cassette_minutes("MC-90") == 45 && lib_cassette_minutes("MC-120") == 0 &&
              lib_cassette_minutes("") == 0 && lib_cassette_minutes(NULL) == 0 && lib_cassette_minutes("mc-30") == 0);
        CHECK(lib_tape_create(l, "Short", "MC-30", &t3) == TC_OK);
        CHECK(lib_tape_create(l, "Bad", "MC-120", NULL) == TC_E_ARG && lib_tape_create(l, "Bad", "", NULL) == TC_E_ARG &&
              lib_tape_create(l, "Bad", NULL, NULL) == TC_E_ARG);
        CHECK(lib_tape_set_cassette(l, t3, "MC-60") == TC_OK && lib_tape_set_cassette(l, t3, "MC-90") == TC_OK &&
              lib_tape_set_cassette(l, t3, "MC-30") == TC_OK);
        CHECK(lib_tape_set_cassette(l, t3, "MC-120") == TC_E_ARG && lib_tape_set_cassette(l, t3, "") == TC_E_ARG);
        lib_tape *tt;
        size_t ntt;
        CHECK(lib_tapes_list(l, &tt, &ntt) == TC_OK && ntt == 3 && !strcmp(tt[2].cassette, "MC-30"));
        lib_tapes_free(tt, ntt);
        CHECK(lib_tape_delete(l, t3, NULL) == TC_OK);
    }
    CHECK(lib_tape_rename(l, t2, "Holiday 1996") == TC_OK);
    CHECK(lib_tape_rename(l, 9999, "x") == TC_E_NOTFOUND);

    /* one call saves a side with its notes */
    lib_side_new sa = { t1, 'A', 2.4, 48000, 480000, "audio/t1_A.wav", 1700000000, { 0 } };
    clean_settings_default(&sa.clean);
    sa.clean.hiss_on = 1; sa.clean.hiss_strength = 55;
    sa.clean.click_on = 1; sa.clean.click_strength = 35; sa.clean.clarity_on = 1; sa.clean.clarity_db = 4.5;
    sa.clean.level_on = 1; sa.clean.level_db = -26; sa.clean.hum_strength = 70; sa.clean.lowcut_on = 1;
    sa.clean.lowcut_hz = 120; sa.clean.highcut_on = 1; sa.clean.highcut_hz = 6500; sa.clean.gate_on = 1;
    sa.clean.gate_db = 17.5;
    lib_note_new na[3] = {
        { "Grandmother's recipe", 1000, 100000, "audio/n1.wav", "spring 1996 (approx.)", "apple pie" },
        { "Birthday song", 120000, 200000, NULL, NULL, NULL },
        { "Garden", 220000, 300000, NULL, "summer", "roses and tomatoes" },
    };
    int64_t side_a, ids[3];
    CHECK(lib_side_add(l, &sa, na, 3, &side_a, ids) == TC_OK);
    lib_side_new sb = sa;
    sb.side = 'B'; sb.original_path = "audio/t1_B.wav";
    lib_note_new nb[1] = { { "Side B talk", 0, 5000, "audio/n4.wav", NULL, NULL } };
    int64_t side_b, id_b;
    CHECK(lib_side_add(l, &sb, nb, 1, &side_b, &id_b) == TC_OK);
    CHECK(side_a != side_b && ids[0] != ids[1]);
    {   /* the cleaning knobs of the side are stored */
        char q[400];
        snprintf(q, sizeof q,
                 "SELECT count(*) FROM side WHERE id=%lld AND clean_click_on=1 AND clean_click_strength=35 AND"
                 " clean_clarity_on=1 AND clean_clarity_db=4.5 AND clean_level_db=-26 AND clean_hum_strength=70 AND"
                 " clean_lowcut_on=1 AND clean_lowcut_hz=120 AND clean_highcut_on=1 AND clean_highcut_hz=6500 AND"
                 " clean_gate_on=1 AND clean_gate_db=17.5", (long long)side_a);
        CHECK(db_int(q) == 1);
    }

    /* a failing save leaves nothing behind (frames < 0 is rejected, bad side letter too) */
    lib_side_new bad = sa;
    bad.side = 'C';
    CHECK(lib_side_add(l, &bad, na, 3, NULL, NULL) == TC_E_ARG);
    bad = sa;
    bad.tape_id = 4242;                       /* foreign key violation after the side insert */
    CHECK(lib_side_add(l, &bad, na, 3, NULL, NULL) == TC_E_DB);

    lib_tape *tapes;
    size_t nt;
    CHECK(lib_tapes_list(l, &tapes, &nt) == TC_OK && nt == 2);
    if (nt == 2) {
        CHECK(!strcmp(tapes[0].name, "Family tape") && tapes[0].note_count == 4);
        CHECK(!strcmp(tapes[1].name, "Holiday 1996") && tapes[1].note_count == 0);
        CHECK(!strcmp(tapes[1].cassette, "MC-90"));
    }
    lib_tapes_free(tapes, nt);

    lib_note *notes;
    size_t nn;
    CHECK(lib_notes_of_tape(l, t1, &notes, &nn) == TC_OK && nn == 4);
    if (nn == 4) {
        CHECK(notes[0].side == 'A' && notes[0].idx == 1 && notes[2].idx == 3);
        CHECK(notes[3].side == 'B' && notes[3].idx == 1);
        CHECK(!strcmp(notes[0].title, "Grandmother's recipe"));
        CHECK(notes[0].start_frame == 1000 && notes[0].end_frame == 100000);
        CHECK(notes[0].sample_rate == 48000 && !strcmp(notes[0].original_path, "audio/t1_A.wav"));
        CHECK(notes[0].cleaned_path && !strcmp(notes[0].cleaned_path, "audio/n1.wav"));
        CHECK(notes[1].cleaned_path == NULL && !strcmp(notes[1].recorded_text, ""));
        CHECK(!strcmp(notes[0].recorded_text, "spring 1996 (approx.)"));
        CHECK(notes[0].speed_cms == 2.4 && notes[0].digitized_at == 1700000000);   /* side fields */
    }
    lib_notes_free(notes, nn);
    CHECK(lib_notes_all(l, &notes, &nn) == TC_OK && nn == 4);
    lib_notes_free(notes, nn);

    /* update */
    CHECK(lib_note_update(l, ids[1], "Happy birthday song", NULL, "sung by the kids") == TC_OK);
    lib_note n;
    CHECK(lib_note_get(l, ids[1], &n) == TC_OK);
    CHECK(!strcmp(n.title, "Happy birthday song") && !strcmp(n.notes_text, "sung by the kids"));
    CHECK(n.has_transcript == 0);
    lib_note_clear(&n);
    CHECK(lib_note_set_cleaned(l, ids[1], "audio/n2.wav") == TC_OK);
    CHECK(lib_note_get(l, ids[1], &n) == TC_OK && n.cleaned_path && !strcmp(n.cleaned_path, "audio/n2.wav"));
    lib_note_clear(&n);
    CHECK(lib_note_get(l, 99999, &n) == TC_E_NOTFOUND);
    CHECK(lib_note_update(l, 99999, "x", NULL, NULL) == TC_E_NOTFOUND);

    /* tags with counts and the untagged count */
    CHECK(lib_note_set_tags(l, ids[0], "family, recipes ,  Food,, ") == TC_OK);
    CHECK(lib_note_set_tags(l, ids[1], "family,music") == TC_OK);
    CHECK(lib_note_set_tags(l, ids[2], "FAMILY") == TC_OK);          /* same tag, other case */
    lib_tag_count *tags;
    size_t ntag;
    int64_t untagged = -1;
    CHECK(lib_tags_list(l, &tags, &ntag, &untagged) == TC_OK);
    CHECK(ntag == 4 && untagged == 1);
    if (ntag == 4) {
        CHECK(!strcmp(tags[0].name, "family") && tags[0].count == 3);
    }
    lib_tags_free(tags, ntag);
    CHECK(lib_notes_with_tag(l, "Family", &notes, &nn) == TC_OK && nn == 3);       /* any case */
    if (nn == 3) CHECK(notes[0].id == ids[0] && notes[1].id == ids[1] && notes[2].id == ids[2]);
    lib_notes_free(notes, nn);
    CHECK(lib_notes_with_tag(l, "music", &notes, &nn) == TC_OK && nn == 1 && notes[0].id == ids[1]);
    lib_notes_free(notes, nn);
    CHECK(lib_notes_with_tag(l, NULL, &notes, &nn) == TC_OK && nn == 1 && notes[0].id == id_b);
    lib_notes_free(notes, nn);
    CHECK(lib_notes_with_tag(l, "nosuchtag", &notes, &nn) == TC_OK && nn == 0);
    lib_notes_free(notes, nn);
    char *csv;
    CHECK(lib_note_get_tags(l, ids[0], &csv) == TC_OK && !strcmp(csv, "family, Food, recipes"));
    free(csv);
    check_all_tags(l);
    CHECK(lib_note_set_tags(l, ids[0], "") == TC_OK);               /* replace with nothing */
    CHECK(lib_tags_list(l, &tags, &ntag, &untagged) == TC_OK && ntag == 2 && untagged == 2);
    lib_tags_free(tags, ntag);                                       /* orphan tags are gone */
    CHECK(lib_note_set_tags(l, 99999, "x") == TC_E_NOTFOUND);

    /* transcript */
    lib_segment segs[2] = { { 0, 2500, "first take the flour", NULL }, { 2500, 5000, "then sugar and cinnamon", NULL } };
    CHECK(lib_transcript_replace(l, ids[0], segs, 2) == TC_OK);
    CHECK(lib_note_get(l, ids[0], &n) == TC_OK && n.has_transcript == 1);
    lib_note_clear(&n);
    lib_segment *got;
    size_t ngot;
    CHECK(lib_transcript_get(l, ids[0], &got, &ngot) == TC_OK && ngot == 2);
    if (ngot == 2) {
        CHECK(got[0].t0_ms == 0 && got[0].t1_ms == 2500 && !strcmp(got[0].text, "first take the flour"));
        CHECK(got[1].t0_ms == 2500 && !strcmp(got[1].text, "then sugar and cinnamon"));
    }
    lib_transcript_free(got, ngot);
    /* out of order input comes back sorted; UTF-8 survives */
    lib_segment ru[2] = { { 4000, 6000, "\xD0\xBF\xD1\x80\xD0\xB8\xD0\xB2\xD0\xB5\xD1\x82", NULL }, { 0, 4000, "first", NULL } };
    CHECK(lib_transcript_replace(l, ids[2], ru, 2) == TC_OK);
    CHECK(lib_transcript_get(l, ids[2], &got, &ngot) == TC_OK && ngot == 2);
    if (ngot == 2) CHECK(got[0].t0_ms == 0 && !strcmp(got[1].text, ru[0].text));
    lib_transcript_free(got, ngot);
    {   /* the start of each note's text in one query: in order, joined, cut at a word; none: NULL */
        lib_note nv[4];
        memset(nv, 0, sizeof nv);
        nv[0].id = ids[2];
        nv[1].id = ids[1];                                          /* no text */
        nv[2].id = ids[0];
        nv[3].id = ids[2];                                          /* the same note twice */
        char *lead[4];
        CHECK(lib_notes_lead(l, nv, 4, 200, lead) == TC_OK);
        CHECK(lead[0] && !strcmp(lead[0], "first \xD0\xBF\xD1\x80\xD0\xB8\xD0\xB2\xD0\xB5\xD1\x82") && lead[1] == NULL &&
              lead[2] && !strcmp(lead[2], "first take the flour then sugar and cinnamon") && lead[3] &&
              !strcmp(lead[3], lead[0]));
        for (int i = 0; i < 4; i++) free(lead[i]);
        CHECK(lib_notes_lead(l, nv + 2, 1, 24, lead) == TC_OK && lead[0] && !strcmp(lead[0], "first take the flour"));
        free(lead[0]);
        CHECK(lib_notes_lead(l, nv, 1, 7, lead) == TC_OK && lead[0] && !strcmp(lead[0], "first"));
        free(lead[0]);
        CHECK(lib_notes_lead(l, nv, 0, 10, NULL) == TC_OK);
    }
    CHECK(lib_transcript_replace(l, ids[2], NULL, 0) == TC_OK);
    CHECK(lib_transcript_get(l, ids[2], &got, &ngot) == TC_OK && ngot == 0 && got == NULL);
    CHECK(lib_transcript_get(l, 99999, &got, &ngot) == TC_OK && ngot == 0);   /* unknown note: empty */

    /* a transcript made here: model and language kept with it */
    lib_segment made[2] = { { 500, 2000, "the garden in may", NULL }, { 2500, 4000, "roses again", NULL } };
    CHECK(lib_transcript_save(l, ids[2], made, 2, "ggml-base.bin", "en") == TC_OK);
    CHECK(lib_note_get(l, ids[2], &n) == TC_OK && n.has_transcript && !strcmp(n.transcript_model, "ggml-base.bin") &&
          !strcmp(n.transcript_lang, "en") && n.transcript_at > 1700000000);
    lib_note_clear(&n);
    /* one line edited: search finds the new word, not the old one */
    CHECK(search_count(l, "roses", NULL) == 1 && search_count(l, "again", NULL) == 1);
    CHECK(lib_transcript_set_text(l, ids[2], 1, "\xD0\xBF\xD0\xB8\xD0\xBE\xD0\xBD\xD1\x8B") == TC_OK);   /* пионы */
    CHECK(search_count(l, "again", NULL) == 0);
    int64_t hit = 0;
    CHECK(search_count(l, "\xD0\xBF\xD0\xB8\xD0\xBE\xD0\xBD", &hit) == 1 && hit == ids[2]);
    CHECK(search_count(l, "roses", NULL) == 1);                              /* still in notes_text */
    CHECK(lib_transcript_get(l, ids[2], &got, &ngot) == TC_OK && ngot == 2);
    if (ngot == 2) CHECK(!strcmp(got[0].text, "the garden in may") && got[1].t0_ms == 2500 && got[1].t1_ms == 4000 &&
                         !strcmp(got[1].text, "\xD0\xBF\xD0\xB8\xD0\xBE\xD0\xBD\xD1\x8B"));
    lib_transcript_free(got, ngot);
    CHECK(lib_transcript_set_text(l, ids[2], 2, "x") == TC_E_NOTFOUND);
    CHECK(lib_transcript_set_text(l, 99999, 0, "x") == TC_E_NOTFOUND);
    CHECK(lib_note_get(l, ids[2], &n) == TC_OK && !strcmp(n.transcript_model, "ggml-base.bin"));   /* kept */
    lib_note_clear(&n);
    /* nothing said: the run is remembered, there is no transcript */
    CHECK(lib_transcript_save(l, ids[2], NULL, 0, "ggml-base.bin", "") == TC_OK);
    CHECK(lib_note_get(l, ids[2], &n) == TC_OK && !n.has_transcript && n.transcript_at > 0 && !n.transcript_lang[0]);
    lib_note_clear(&n);
    CHECK(search_count(l, "\xD0\xBF\xD0\xB8\xD0\xBE\xD0\xBD", NULL) == 0);
    /* replaced by other means (tests, imports): no model or language claimed */
    CHECK(lib_transcript_replace(l, ids[2], made, 1) == TC_OK);
    CHECK(lib_note_get(l, ids[2], &n) == TC_OK && n.has_transcript && !n.transcript_model[0] && !n.transcript_at);
    lib_note_clear(&n);
    CHECK(lib_transcript_replace(l, ids[2], NULL, 0) == TC_OK);

    /* search */
    int64_t first = 0;
    CHECK(search_count(l, "recipe", &first) == 1 && first == ids[0]);        /* title word */
    CHECK(search_count(l, "music", &first) == 1 && first == ids[1]);         /* tag */
    CHECK(search_count(l, "cinnamon", &first) == 1 && first == ids[0]);      /* transcript */
    CHECK(search_count(l, "tomat", &first) == 1 && first == ids[2]);         /* prefix, notes_text */
    CHECK(search_count(l, "flour sug", &first) == 1 && first == ids[0]);     /* AND + prefix on last */
    CHECK(search_count(l, "FAMILY", NULL) == 2);
    CHECK(search_count(l, "nothingmatchesthis", NULL) == 0);
    CHECK(lib_transcript_replace(l, ids[0], NULL, 0) == TC_OK);
    CHECK(search_count(l, "cinnamon", NULL) == 0);                           /* old segments gone */
    CHECK(lib_note_get(l, ids[0], &n) == TC_OK && n.has_transcript == 0);
    lib_note_clear(&n);
    CHECK(lib_note_update(l, ids[2], "Vegetable patch", NULL, NULL) == TC_OK);
    CHECK(search_count(l, "garden", NULL) == 0 && search_count(l, "vegetable", NULL) == 1);

    /* arbitrary text never breaks the query */
    const char *weird[] = { "\"", "\"unbalanced", "*", "tom*", "AND", "recipe AND", "OR NOT NEAR", "(", "((a)",
                            "a) b(", "title:foo", "-x", "^y", "'; DROP TABLE note; --", "", "   ", "\xF0\x9F\x98\x80",
                            "caf\xC3\xA9", "a\"b\"c", "{ }", "NEAR(a b)", "col:" };
    for (size_t i = 0; i < sizeof weird / sizeof *weird; i++) {
        int64_t *r;
        size_t rn;
        CHECK(lib_search(l, weird[i], &r, &rn) == TC_OK);
        free(r);
        CHECK(search_count(l, weird[i], NULL) == rn);
    }
    CHECK(search_count(l, "roses AND", NULL) == 1);                         /* AND is just a word here */

    /* delete a note: returns its file path, drops tags/fts */
    lib_paths paths = { 0 };
    CHECK(lib_note_delete(l, ids[1], &paths) == TC_OK);
    CHECK(paths.n == 1 && contains(&paths, "audio/n2.wav"));
    lib_paths_free(&paths);
    CHECK(search_count(l, "music", NULL) == 0);
    CHECK(lib_note_delete(l, ids[1], NULL) == TC_E_NOTFOUND);

    /* delete a tape: cascades, returns originals and cleaned files, and the
     * MP3 or Opus copies kept beside the originals (those that are there) */
    {
        static const char *const there[] = { ROOT "/audio/t1_A.mp3", ROOT "/audio/t1_B.opus" };
        for (int i = 0; i < 2; i++) {
            FILE *f = fopen(there[i], "wb");
            CHECK(f != NULL);
            if (f) fclose(f);
        }
    }
    CHECK(lib_tape_delete(l, t1, &paths) == TC_OK);
    CHECK(paths.n == 6 && contains(&paths, "audio/n1.wav") && contains(&paths, "audio/t1_A.wav") &&
          contains(&paths, "audio/t1_B.wav") && contains(&paths, "audio/n4.wav") && contains(&paths, "audio/t1_A.mp3") &&
          contains(&paths, "audio/t1_B.opus"));
    lib_paths_free(&paths);
    remove(ROOT "/audio/t1_A.mp3");
    remove(ROOT "/audio/t1_B.opus");
    CHECK(lib_notes_all(l, &notes, &nn) == TC_OK && nn == 0);
    lib_notes_free(notes, nn);
    CHECK(lib_tags_list(l, &tags, &ntag, &untagged) == TC_OK && ntag == 0 && untagged == 0);
    lib_tags_free(tags, ntag);
    CHECK(search_count(l, "family", NULL) == 0 && search_count(l, "side", NULL) == 0);
    CHECK(lib_tapes_list(l, &tapes, &nt) == TC_OK && nt == 1);
    lib_tapes_free(tapes, nt);
    CHECK(lib_tape_delete(l, t1, NULL) == TC_E_NOTFOUND);

    /* move a note to another tape: no file is touched, the other tape gets a side that names the
     * same original; what a note still plays from is never handed back for removal */
    {
        int64_t ta, tb, tc, sa, ms[3], solo_side, solo_note;
        CHECK(lib_tape_create(l, "From", "MC-60", &ta) == TC_OK && lib_tape_create(l, "To", "MC-60", &tb) == TC_OK &&
              lib_tape_create(l, "Solo", "MC-60", &tc) == TC_OK);
        lib_side_new side = { ta, 'A', 2.4, 48000, 480000, "audio/mv_A.wav", 1700000000, { 0 } };
        clean_settings_default(&side.clean);
        side.clean.lowcut_on = 1; side.clean.lowcut_hz = 120; side.clean.gate_on = 1; side.clean.gate_db = 17.5;
        lib_note_new mn[3] = {
            { "One", 0, 1000, "audio/mv1.wav", "1996", "first" },
            { "Two", 2000, 3000, NULL, NULL, NULL },
            { "Three", 4000, 5000, NULL, NULL, NULL },
        };
        CHECK(lib_side_add(l, &side, mn, 3, &sa, ms) == TC_OK);
        CHECK(lib_note_set_tags(l, ms[0], "mover") == TC_OK);
        lib_segment seg = { 0, 900, "moving words", NULL };
        CHECK(lib_transcript_replace(l, ms[0], &seg, 1) == TC_OK);
        char q[160];

        CHECK(lib_note_move(l, ms[0], tb) == TC_OK);
        snprintf(q, sizeof q, "SELECT count(*) FROM side WHERE tape_id=%lld AND clean_lowcut_on=1 AND clean_lowcut_hz=120"
                              " AND clean_gate_on=1 AND clean_gate_db=17.5 AND clean_level_db=-20", (long long)tb);
        CHECK(db_int(q) == 1);                                           /* the copied side keeps the knobs */
        lib_note n;
        CHECK(lib_note_get(l, ms[0], &n) == TC_OK && n.tape_id == tb && n.side == 'A' && n.idx == 1 &&
              n.start_frame == 0 && n.end_frame == 1000 && !strcmp(n.title, "One") && !strcmp(n.recorded_text, "1996") &&
              !strcmp(n.original_path, "audio/mv_A.wav") && n.cleaned_path && !strcmp(n.cleaned_path, "audio/mv1.wav") &&
              n.has_transcript && n.speed_cms == 2.4 && n.sample_rate == 48000);
        lib_note_clear(&n);
        int64_t at = 0;
        CHECK(search_count(l, "mover", &at) == 1 && at == ms[0] && search_count(l, "moving", NULL) == 1 &&
              search_count(l, "first", NULL) == 1);
        lib_note *list;
        size_t nl;
        CHECK(lib_notes_of_tape(l, ta, &list, &nl) == TC_OK && nl == 2 && list[0].id == ms[1] && list[1].id == ms[2]);
        lib_notes_free(list, nl);

        /* the next note of that side joins the side made for the first */
        CHECK(lib_note_move(l, ms[1], tb) == TC_OK);
        snprintf(q, sizeof q, "SELECT count(*) FROM side WHERE tape_id=%lld", (long long)tb);
        CHECK(db_int(q) == 1);
        CHECK(lib_notes_of_tape(l, tb, &list, &nl) == TC_OK && nl == 2 && list[0].id == ms[0] && list[1].id == ms[1] &&
              list[0].side_id == list[1].side_id && list[1].idx == 2);
        lib_notes_free(list, nl);
        CHECK(lib_note_move(l, ms[1], tb) == TC_OK);                     /* already there */
        CHECK(db_int(q) == 1);

        /* nothing changes when it cannot be done */
        CHECK(lib_note_move(l, 99999, tb) == TC_E_NOTFOUND && lib_note_move(l, ms[2], 99999) == TC_E_NOTFOUND);
        CHECK(lib_note_get(l, ms[2], &n) == TC_OK && n.tape_id == ta);
        lib_note_clear(&n);

        /* deleting the tape it came from leaves the file the moved notes play from */
        CHECK(lib_tape_delete(l, ta, &paths) == TC_OK && paths.n == 0);
        lib_paths_free(&paths);
        CHECK(lib_note_get(l, ms[0], &n) == TC_OK && !strcmp(n.original_path, "audio/mv_A.wav"));
        lib_note_clear(&n);
        CHECK(lib_note_get(l, ms[2], &n) == TC_E_NOTFOUND);

        /* a note that is not the last of its side hands back only its cleaned copy ... */
        CHECK(lib_note_delete(l, ms[0], &paths) == TC_OK && paths.n == 1 && contains(&paths, "audio/mv1.wav"));
        lib_paths_free(&paths);
        /* ... the last one also its side's original and the copy beside it */
        {
            FILE *f = fopen(ROOT "/audio/mv_A.mp3", "wb");
            CHECK(f != NULL);
            if (f) fclose(f);
        }
        CHECK(lib_note_delete(l, ms[1], &paths) == TC_OK && paths.n == 2 && contains(&paths, "audio/mv_A.wav") &&
              contains(&paths, "audio/mv_A.mp3"));
        lib_paths_free(&paths);
        remove(ROOT "/audio/mv_A.mp3");
        snprintf(q, sizeof q, "SELECT count(*) FROM side WHERE tape_id=%lld", (long long)tb);
        CHECK(db_int(q) == 0);

        /* moving the only note of a side takes the side along: none is left behind */
        lib_side_new one = { tc, 'B', 1.2, 44100, 100000, "audio/solo_B.wav", 1700000000, { 0 } };
        clean_settings_default(&one.clean);
        lib_note_new sn = { "Solo", 0, 50000, NULL, NULL, NULL };
        CHECK(lib_side_add(l, &one, &sn, 1, &solo_side, &solo_note) == TC_OK);
        CHECK(lib_note_move(l, solo_note, tb) == TC_OK);
        snprintf(q, sizeof q, "SELECT count(*) FROM side WHERE tape_id=%lld", (long long)tc);
        CHECK(db_int(q) == 0);
        CHECK(lib_note_get(l, solo_note, &n) == TC_OK && n.tape_id == tb && n.side == 'B' && n.speed_cms == 1.2 &&
              n.sample_rate == 44100 && !strcmp(n.original_path, "audio/solo_B.wav"));
        lib_note_clear(&n);
        CHECK(lib_tape_delete(l, tc, &paths) == TC_OK && paths.n == 0);     /* nothing of it is left to remove */
        lib_paths_free(&paths);
        CHECK(lib_tape_delete(l, tb, &paths) == TC_OK && paths.n == 1 && contains(&paths, "audio/solo_B.wav"));
        lib_paths_free(&paths);
    }

    /* cassette length of a tape */
    CHECK(lib_tape_set_cassette(l, t2, "MC-60") == TC_OK);
    CHECK(lib_tape_set_cassette(l, t2, "MC-45") == TC_E_ARG);
    CHECK(lib_tape_set_cassette(l, 9999, "MC-90") == TC_E_NOTFOUND);
    CHECK(lib_tapes_list(l, &tapes, &nt) == TC_OK && nt == 1 && !strcmp(tapes[0].cassette, "MC-60"));
    lib_tapes_free(tapes, nt);

    /* the pending side: one at a time, replaced by a newer one */
    lib_pending pd, pgot;
    CHECK(lib_pending_get(l, &pgot) == TC_E_NOTFOUND);
    pd = (lib_pending){ t2, 'B', 1.2, "audio/tape-2/side-B-1-original.wav", 44100, 1700000123 };
    CHECK(lib_pending_set(l, &pd) == TC_OK);
    pd.side = 'A';
    pd.path = "audio/tape-2/side-A-2-original.wav";
    pd.created_at = 0;
    CHECK(lib_pending_set(l, &pd) == TC_OK);
    CHECK(lib_pending_get(l, &pgot) == TC_OK);
    CHECK(pgot.tape_id == t2 && pgot.side == 'A' && pgot.speed_cms == 1.2 && pgot.sample_rate == 44100 &&
          pgot.path && !strcmp(pgot.path, pd.path) && pgot.created_at > 1700000123);
    lib_pending_free(&pgot);
    pd.side = 'X';
    CHECK(lib_pending_set(l, &pd) == TC_E_ARG);

    /* saving it: a failing save keeps the pending side, a good one clears it atomically */
    lib_side_new sp = { t2, 'A', 1.2, 44100, 441000, "audio/tape-2/side-A-2-original.wav", 0, { 0 } };
    clean_settings_default(&sp.clean);
    lib_note_new np[2] = { { "One", 0, 1000, NULL, "", "" }, { "Two", 2000, 3000, "audio/c.wav", "", "" } };
    lib_side_new spbad = sp;
    spbad.tape_id = 4242;
    CHECK(lib_side_add_pending(l, &spbad, np, 2, NULL, NULL) == TC_E_DB);
    CHECK(lib_pending_get(l, &pgot) == TC_OK);
    lib_pending_free(&pgot);
    int64_t pids[2];
    CHECK(lib_side_add_pending(l, &sp, np, 2, NULL, pids) == TC_OK);
    CHECK(lib_pending_get(l, &pgot) == TC_E_NOTFOUND);
    CHECK(lib_notes_of_tape(l, t2, &notes, &nn) == TC_OK && nn == 2);
    if (nn == 2) CHECK(notes[1].id == pids[1] && !strcmp(notes[1].cleaned_path, "audio/c.wav"));
    lib_notes_free(notes, nn);
    pd.side = 'B';
    CHECK(lib_pending_set(l, &pd) == TC_OK);

    /* data persists across reopen */
    lib_close(l);
    CHECK(lib_open(ROOT, &l) == TC_OK);
    CHECK(lib_tapes_list(l, &tapes, &nt) == TC_OK && nt == 1 && !strcmp(tapes[0].name, "Holiday 1996"));
    lib_tapes_free(tapes, nt);
    CHECK(lib_pending_get(l, &pgot) == TC_OK && pgot.side == 'B');
    lib_pending_free(&pgot);
    CHECK(lib_pending_clear(l) == TC_OK && lib_pending_get(l, &pgot) == TC_E_NOTFOUND);
    lib_close(l);
    cleanup();
    test_migration();
    test_migration_v2();
    test_migration_v4();
    test_backup();
    test_journal();
    test_recovery();
    test_reopen();
    TEST_DONE();
}
