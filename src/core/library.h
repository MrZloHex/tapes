/* Note library: SQLite database `tapes.db` in a root directory; audio files live
 * under <root>/audio/. All stored paths are relative to the root. Timestamps are
 * Unix seconds. Strings returned in structs are malloc'd; use the *_free functions. */
#ifndef TC_LIBRARY_H
#define TC_LIBRARY_H

#include <stddef.h>
#include <stdint.h>
#include "dsp.h"
#include "err.h"

typedef struct lib lib;

/* Creates root, root/audio and the database if missing. A library of an older version is
 * copied first (tapes.db.v<N>.bak) and then brought up to date; when the copy cannot be made
 * it is not touched and TC_E_IO comes back. A library of a newer version: TC_E_DB. */
int lib_open(const char *root, lib **out);
/* The same; on a failure with more to it than the code, why (cap_why bytes) gets a sentence
 * saying what (the copy that could not be made: its name and about the room it needs), else "". */
int lib_open_why(const char *root, lib **out, char *why, size_t cap_why);
void lib_close(lib *l);
const char *lib_root(const lib *l);
const char *lib_errmsg(const lib *l);   /* last SQLite message */

/* ---- tapes ---- */
typedef struct {
    int64_t id;
    char *name;
    char cassette[8];       /* "MC-30", "MC-60" or "MC-90" */
    int64_t created_at;
    int64_t note_count;
} lib_tape;

/* Minutes on one side at 2.4 cm/s of a cassette as stored: "MC-30" 15,
 * "MC-60" 30, "MC-90" 45; 0 for anything else. */
int lib_cassette_minutes(const char *cassette);

/* cassette: one lib_cassette_minutes knows, else TC_E_ARG. */
int lib_tape_create(lib *l, const char *name, const char *cassette, int64_t *id);
int lib_tape_rename(lib *l, int64_t id, const char *name);
int lib_tape_set_cassette(lib *l, int64_t id, const char *cassette);
int lib_tapes_list(lib *l, lib_tape **out, size_t *n);
void lib_tapes_free(lib_tape *v, size_t n);

/* ---- sides and notes ---- */
typedef struct {
    int64_t tape_id;
    char side;                      /* 'A' or 'B' */
    double speed_cms;               /* 2.4 or 1.2 */
    int sample_rate;
    int64_t frames;
    const char *original_path;      /* relative to root */
    int64_t digitized_at;           /* 0 = now */
    clean_settings clean;
} lib_side_new;

typedef struct {
    const char *title;              /* NULL = "" */
    int64_t start_frame, end_frame; /* within the side's original audio */
    const char *cleaned_path;       /* NULL = not cleaned yet */
    const char *recorded_text;      /* free text, e.g. "spring 1996 (approx.)" */
    const char *notes_text;
} lib_note_new;

/* Saves a side and its notes (idx 1..n in order) in one transaction.
 * note_ids (optional, n_notes entries) receives the new note ids. */
int lib_side_add(lib *l, const lib_side_new *side, const lib_note_new *notes, size_t n_notes,
                 int64_t *side_id, int64_t *note_ids);

/* ---- the pending side: recorded or imported, not reviewed and saved yet ----
 * At most one exists. It survives restarts, so a recording is never lost. One more side may wait
 * behind it (a copy with auto reverse: side B behind side A): it becomes the pending side when the
 * pending one is cleared (lib_pending_clear, lib_side_add_pending). */
typedef struct {
    int64_t tape_id;
    char side;                      /* 'A' or 'B' */
    double speed_cms;
    char *path;                     /* original audio, relative to root */
    int sample_rate;
    int64_t created_at;
} lib_pending;

int lib_pending_set(lib *l, const lib_pending *p);      /* replaces any other */
int lib_pending_get(lib *l, lib_pending *out);          /* TC_E_NOTFOUND if none */
int lib_pending_get_next(lib *l, lib_pending *out);     /* the side behind it; TC_E_NOTFOUND if none */
int lib_pending_clear(lib *l);                          /* the side behind it, if any, takes its place */
int lib_pending_set_next(lib *l, const lib_pending *p); /* the side behind the pending one (replaces any) */
int lib_pending_clear_next(lib *l);                     /* forgets the side behind it (not its file) */
int lib_pending_has_next(lib *l);                       /* 1 if a side waits behind the pending one */
void lib_pending_free(lib_pending *p);
/* lib_side_add and lib_pending_clear in one transaction. */
int lib_side_add_pending(lib *l, const lib_side_new *side, const lib_note_new *notes, size_t n_notes,
                         int64_t *side_id, int64_t *note_ids);

/* ---- a saved side opened in Review again ----
 * The side becomes the pending one (there must be none: TC_E_ARG), under its own original. Its rows
 * and files stay as they are until lib_side_resave; lib_pending_clear leaves them so. TC_E_FORMAT:
 * notes of it overlap (moved to another tape and back), Review cannot show that. While it is open its
 * notes cannot be deleted or moved, nor its tape deleted: TC_E_INREVIEW. */
int lib_side_reopen(lib *l, int64_t side_id);
/* The side of the library lib_pending_get gives (its file is that side's original: never to be removed
 * with the pending side), or 0: a recording or an import, or none pending. */
int64_t lib_reopened(lib *l);

typedef struct {
    int64_t id;
    int changed;                    /* its range or its cleaned copy: to be measured again */
    int fresh;                      /* of sound no note had: it has no text */
} lib_resaved;

typedef struct {
    int64_t id, side_id, tape_id;
    char side;
    int idx;
    char *title;
    int64_t start_frame, end_frame;
    int sample_rate;
    char *original_path;            /* of the side */
    char *cleaned_path;             /* NULL if none */
    char *recorded_text;
    char *notes_text;
    int has_transcript;
    int64_t created_at;
    double speed_cms;               /* of the side */
    int64_t digitized_at;           /* of the side */
    char transcript_model[96];      /* model file that made the transcript ("" = none / not here) */
    char transcript_lang[16];       /* its language code ("ru"), "" if unknown */
    int64_t transcript_at;          /* when it was made here; 0 = never (has_transcript may
                                       still be set, e.g. by the demo) */
    int64_t words;                  /* words of its text; -1 not counted */
    struct lib_meas {               /* measured (lib_note_set_meas); at 0: not yet */
        int64_t at;                 /* when (Unix seconds) */
        float peak_db, rms_db;      /* dBFS (-200: silence) */
        float lufs;                 /* integrated loudness */
        float floor_db, snr_db;     /* the hiss and how far the speech stands over it */
        float speech_pct;           /* frames of speech (10 dB or more over the hiss), % */
        int64_t clipped;            /* samples at full scale */
        int hum, hum_orig;          /* mains hum found (50, 60, 0 none): as heard, in the original */
        int64_t clicks, clicks_orig;    /* clicks found: as heard, in the original (-1 not looked) */
        int cleaned;                /* "as heard" is the cleaned copy */
    } meas;
} lib_note;
typedef struct lib_meas lib_meas;

int lib_notes_of_tape(lib *l, int64_t tape_id, lib_note **out, size_t *n); /* by side, idx */
int lib_notes_all(lib *l, lib_note **out, size_t *n);
int lib_side_notes(lib *l, int64_t side_id, lib_note **out, size_t *n);     /* by start_frame */
/* Notes carrying a tag (case-insensitive); tag NULL = notes without any tag. */
int lib_notes_with_tag(lib *l, const char *tag, lib_note **out, size_t *n);
void lib_notes_free(lib_note *v, size_t n);
int lib_note_get(lib *l, int64_t id, lib_note *out);   /* release with lib_note_clear */
void lib_note_clear(lib_note *note);

/* NULL arguments leave a field unchanged. */
int lib_note_update(lib *l, int64_t id, const char *title, const char *recorded_text,
                    const char *notes_text);
int lib_note_set_cleaned(lib *l, int64_t id, const char *cleaned_path_or_null);
/* Stores what was measured of a note (its at is set now when 0). A note that is not there: TC_E_NOTFOUND. */
int lib_note_set_meas(lib *l, int64_t id, const lib_meas *m);
/* The Clean settings its side was saved with. */
int lib_side_clean(lib *l, int64_t side_id, clean_settings *out);
/* Words in a text: runs between spaces with a letter or digit in them. */
int64_t lib_count_words(const char *text);

/* ---- tags ---- */
int lib_note_set_tags(lib *l, int64_t id, const char *csv);   /* replaces all tags */
int lib_note_get_tags(lib *l, int64_t id, char **csv);        /* "a, b"; free() */
/* lib_note_get_tags of each of v[n] in one query: csv[i] for v[i] (free() each). */
int lib_notes_tags(lib *l, const lib_note *v, size_t n, char **csv);

typedef struct { char *name; int64_t count; } lib_tag_count;
/* Tags in use, most used first; *untagged = notes without any tag (may be NULL). */
int lib_tags_list(lib *l, lib_tag_count **out, size_t *n, int64_t *untagged);
void lib_tags_free(lib_tag_count *v, size_t n);

/* ---- transcript ---- */
/* unsure: the words whisper was unsure of, "start:len,..." byte ranges of text (speech_unsure); NULL or ""
 * none. It goes when the text is edited. lib_transcript_get and lib_transcript_free own both strings. */
typedef struct { int64_t t0_ms, t1_ms; const char *text; const char *unsure; } lib_segment;
/* has_transcript = (n > 0). replace clears the model and language; save records
 * the result of a transcription made here (n may be 0: no speech in the note). */
int lib_transcript_replace(lib *l, int64_t note_id, const lib_segment *segs, size_t n);
int lib_transcript_save(lib *l, int64_t note_id, const lib_segment *segs, size_t n,
                        const char *model, const char *lang);
/* New text for segment idx (lib_transcript_get order); search follows it. */
int lib_transcript_set_text(lib *l, int64_t note_id, size_t idx, const char *text);
/* Segments ordered by t0_ms (*out NULL if none); release with lib_transcript_free. */
int lib_transcript_get(lib *l, int64_t note_id, lib_segment **out, size_t *n);
void lib_transcript_free(lib_segment *v, size_t n);
/* The start of the text of each of v[n] in one query (its first segments, joined by spaces, cut
 * at a word once longer than max bytes): text[i] for v[i], malloc'd, NULL when it has none. */
int lib_notes_lead(lib *l, const lib_note *v, size_t n, size_t max, char **text);

/* ---- search ---- */
/* Note ids ranked by relevance over title, notes, tags and transcript. The last
 * word matches as a prefix. Any text is accepted. *ids is malloc'd (NULL if none). */
int lib_search(lib *l, const char *query, int64_t **ids, size_t *n);
/* The notes of lib_search, in its order, in one query (release with lib_notes_free). */
int lib_search_notes(lib *l, const char *query, lib_note **out, size_t *n);

/* ---- delete: rows only; returned relative paths are for the caller to remove ----
 * A tape's paths are its sides' originals, the copies kept beside them (store.h,
 * those that are there) and its notes' cleaned copies. */
typedef struct { char **v; size_t n; } lib_paths;
void lib_paths_free(lib_paths *p);
/* A note's paths are its cleaned copy and, when it was the last note of its
 * side, that side's original and the copies beside it (not one that a side of
 * another tape still names, see lib_note_move). */
int lib_note_delete(lib *l, int64_t id, lib_paths *paths);    /* paths may be NULL */
int lib_tape_delete(lib *l, int64_t id, lib_paths *paths);

/* ---- move ---- */
/* Puts the note on another tape, at the end of the same side's notes there. Its
 * text, tags and cleaned copy go with it and no file is touched: the other
 * tape gets a side that names the same original. A note already on that tape:
 * TC_OK, nothing done; no such note or tape: TC_E_NOTFOUND. All or nothing. */
int lib_note_move(lib *l, int64_t note_id, int64_t tape_id);

/* The notes of a side as Review left them (in order, at least one, none overlapping), in place of the
 * ones it has, and its Clean settings; the pending side goes with it, all in one transaction. A note
 * keeps its row where most of it stays: its tags, notes, date and, unless title is not NULL, its title.
 * What was joined into it adds its tags and notes; a part cut off gets the tags and the date. The text
 * moves with the sound: each line to the note its middle is in now, at its new time (a line whose sound
 * is in no note goes). Notes whose sound is in none are deleted. recorded_text and notes_text of notes
 * are not looked at. out (n entries, may be NULL); gone: the cleaned copies no note names now, for the
 * caller to remove. TC_E_NOTFOUND: no such side. */
int lib_side_resave(lib *l, int64_t side_id, const clean_settings *clean, const lib_note_new *notes, size_t n,
                    lib_resaved *out, lib_paths *gone);

/* ---- after an unexpected stop (a crash, a power cut) ----
 * Durability: most commits are only appended to tapes.db-wal (synchronous=NORMAL, a fraction of a
 * millisecond on the UI thread) and reach the disk with the next lib_syncer_run, which the app runs
 * on a thread of its own as soon as something was written. The commits that files are removed after
 * (lib_side_add_pending, lib_pending_clear and _clear_next, lib_note_delete, lib_tape_delete) are on
 * the disk before they return (one fsync), so a power cut never leaves a row naming a removed file.
 * lib_changes counts the rows written through l so far (to see that a sync is due). */
uint64_t lib_changes(lib *l);
typedef struct lib_syncer lib_syncer;
lib_syncer *lib_syncer_open(const char *root);  /* a connection of its own to <root>/tapes.db; NULL: none */
int lib_syncer_run(lib_syncer *s);              /* every commit made before it, by anyone, on the disk */
void lib_syncer_close(lib_syncer *s);
int lib_sync(lib *l);                           /* the same through l (tests) */
/* PRAGMA quick_check: 1 the database is whole, 0 damaged (msg says SQLite's first finding),
 * -1 it could not look. */
int lib_quick_check(lib *l, char *msg, size_t cap);

/* Loose files: files on their way into or out of the library (a Save's notes before the commit that
 * names them, an import's copy, an export's .part, what a delete left to remove). Relative paths
 * are under the root; absolute ones (an export's) are only ever removed when they end in .part or
 * .tmp.wav. lib_sweep removes every loose file that no row names (a side's original, a cleaned
 * copy, the pending sides, a copy kept beside one of those) and forgets them all; *removed: how many
 * files went. Only while no other program uses the library: its files on their way would go too. */
int lib_loose_add(lib *l, const char *const *paths, size_t n);
int lib_sweep(lib *l, int *removed);
/* 1 if a row names the file at rel (as lib_sweep sees it), 0 if none, -1 could not look. */
int lib_named(lib *l, const char *rel);

/* The Review work on the pending side not saved yet (text, the Review view's own format), kept with
 * the file it is about and that file's frames: lib_draft_get finds it only for the same file and
 * length (TC_E_NOTFOUND otherwise; free(*text)). Saving or discarding the side forgets it. */
int lib_draft_put(lib *l, const char *path, int64_t frames, const char *text);
int lib_draft_get(lib *l, const char *path, int64_t frames, char **text);
int lib_draft_clear(lib *l);

/* Notes speech to text was asked for and has not done yet (on: asked, off: done or cancelled); a
 * deleted note drops out. lib_tr_wanted: in the order asked (free(*ids)). */
int lib_tr_want(lib *l, int64_t note_id, int on);
int lib_tr_wanted(lib *l, int64_t **ids, size_t *n);
int lib_tr_clear(lib *l);

#endif
