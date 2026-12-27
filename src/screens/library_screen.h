/* Library: the Browser (search, tapes, tags, the library folder) on the left;
 * the tape header with its two sides as clip lanes and the Notes table in the
 * centre; the Inspector (details, speech to text and its text) on the right; the
 * player bar at the bottom. The state is public for the UI test. */
#ifndef SCREENS_LIBRARY_SCREEN_H
#define SCREENS_LIBRARY_SCREEN_H

#include "app.h"
#include "specgram.h"
#include "textfield.h"

extern const screen library_screen;

enum {  /* hit ids */
    LH_BROWSE = 100, LH_LIST, LH_INSPECT, LH_PLAYER,   /* panel grounds */
    LH_SEARCH,
    LH_ALL, LH_TAPE,          /* arg = tape index */
    LH_NEWTAPE,
    LH_TAG,                   /* arg = tag index */
    LH_UNTAGGED,
    LH_RECORD,
    LH_TXALL, LH_EXPORT,
    LH_CLIP,                  /* side lane clip, arg = index in map */
    LH_ROW,                   /* notes table row, arg = note index */
    LH_RECORD_HERE,
    LH_FIELD,                 /* inspector field, arg = FD_* */
    LH_TX,                    /* Speech to text for the note */
    LH_DD_LANG, LH_DD_QUALITY,
    LH_LINE,                  /* text line, arg = index */
    LH_SCRUB, LH_VERSION,     /* arg 0 original, 1 cleaned */
    LH_DD_OUT, LH_VOLUME,
    LH_RENAME,                /* the tape name being edited in the browser */
    LH_HEAD,                  /* a column head of the notes: arg = SORT_* */
    LH_FILTER,                /* arg = FL_* */
    LH_CHIP,                  /* a tag of the note (arg = index): shows that tag's notes */
    LH_SUGGEST,               /* a tag suggested while typing tags, arg = index */
    LH_GROUP,                 /* an action on the picked notes, arg = GA_* */
    LH_UNTAG,                 /* takes a tag off the picked notes, arg = index */
    LH_TEXTPANE,              /* the text panel under the notes */
    LH_VIEW,                  /* the Note panel's WAVE | SPECTRUM | BOTH, arg 0..2 */
    LH_GET_MODEL,             /* no speech model: Preferences at Speech to text */
    LH_PROPOSE,               /* the Inspector's Use: the chosen note takes its proposed title */
    LH_DOC                    /* Export as one document: the notes listed (or the picked ones) */
};

enum { LF_LEFT, LF_CENTRE, LF_RIGHT, LF_SEARCH };            /* focus */
enum { LE_NONE, LE_NEWTAPE, LE_DETAILS, LE_LINE, LE_RENAME, LE_GROUPTAG };   /* text editing */
enum { SORT_NONE, SORT_TITLE, SORT_WHERE, SORT_DATE, SORT_TEXT, SORT_TIME };  /* the notes' order */
enum { FL_ALL, FL_NOTEXT, FL_TEXT, FL_UNTITLED, FL_COUNT };                    /* which notes show */
enum { GA_TEXT, GA_EXPORT, GA_MOVE, GA_DELETE, GA_CLEAR, GA_DOC, GA_PROPOSED };  /* on the picked notes */
enum { LV_TAPE, LV_ALL, LV_TAG, LV_UNTAGGED, LV_SEARCH };    /* what the list shows */
enum { DEL_NONE, DEL_NOTE, DEL_TAPE, DEL_GROUP };
enum { FD_TITLE, FD_TAGS, FD_RECORDED, FD_NOTES, FD_COUNT };

typedef struct {
    float x, y, w, h;
} lib_rect;

typedef struct libscreen {
    /* browser */
    lib_tape *tapes;
    size_t n_tapes;
    int64_t n_all;
    lib_tag_count *tags;
    size_t n_tags;
    int64_t n_untagged;
    float browse_scroll, browse_h;
    float insp_scroll, insp_max;    /* the inspector, when its content is taller than the panel (short windows) */
    lib_rect r_insp;

    /* the listed notes */
    int view;
    int64_t view_tape;
    char *view_tag;
    int prev_view;                  /* restored when the search is cleared */
    int64_t prev_tape;
    char *prev_tag;
    lib_note *notes;
    size_t n_notes;
    char **note_tags;               /* csv per note */
    int *nat;                       /* per row: its place in the view before sorting and filtering */
    int sort, sort_desc;            /* SORT_*; SORT_NONE: as on the tapes */
    int filter;                     /* FL_* */
    int64_t *picks;                 /* notes picked with Ctrl/Cmd or Shift: two or more act together */
    size_t n_picks, cap_picks;
    int anchor;                     /* where a Shift range starts */
    int cur, top;                   /* selected row and first visible row */
    float top_wheel;                /* a touchpad's turn over the notes not yet worth a row */
    float seek_wheel;               /* the player bar under the wheel: seconds not yet sought */
    int64_t follow_id;              /* the note in the player at the last tick */
    int rows;                       /* visible rows in the last frame */

    /* the tape drawn as side lanes: the viewed tape, or else the selected note's */
    lib_note *map;                  /* all its notes, by side and place */
    size_t n_map;
    int64_t map_tape;               /* 0: none; -1: read it again */

    /* the selected note */
    lib_segment *segs;
    size_t n_segs;
    int side_k, side_n;             /* "note k of n" within its side */
    int orig_ok;                    /* original side file present */
    char orig_kind[64];             /* what it is: "FLAC 24 bit", "WAV 24 bit + MP3 128 kbps"; "" unreadable */
    int64_t detail_id;
    int tr_cur;
    float tr_scroll, tr_view_h, tr_content_h;
    int tr_follow;                  /* the text follows the playing line until scrolled */
    int tr_follow_seg;
    lib_segment *live;              /* its lines so far while speech to text runs */
    size_t n_live;
    int64_t live_id;
    unsigned live_gen;
    int live_dirty;
    unsigned tr_ver;                /* bumped whenever segs or live are read again */
    /* the shown lines wrapped at the text's width (seg_rows): the rows each takes, and what they
     * were wrapped for (the lines, their version, the width, the font) */
    int *tr_rows;
    size_t tr_rows_n, tr_rows_cap;
    const lib_segment *tr_rows_of;
    unsigned tr_rows_ver;
    float tr_rows_w;
    ui_text_key tr_rows_key;
    textfield line;                 /* text line being edited (LE_LINE) */
    int64_t confirm_id;             /* "Redo" clicked once for this note */
    Uint64 confirm_until;

    /* the right-click menus: what they are for, where they opened, the item asked once */
    int64_t ctx_id;                 /* note or tape */
    float ctx_x, ctx_y;
    int ctx_ask;                    /* item index shown as "Click again", -1: none */
    int ctx_group;                  /* the menu is for the picked notes */
    int ctx_noprop;                 /* it was opened without its row "Use proposed title(s)": there are none */
    int64_t rename_id;              /* the tape being renamed (LE_RENAME, in newtape) */
    int del_kind;                   /* Delete pressed once: DEL_NOTE, DEL_TAPE; 0: no */
    int64_t del_id;
    Uint64 del_until;

    /* input */
    int focus;
    int text_keys;                  /* focus LF_RIGHT on the text's lines (a line or the Text panel
                                     * clicked, Tab, the arrows): E corrects the chosen line, Enter
                                     * plays from it; else (the Inspector clicked) E edits the title */
    int edit, field;
    textfield search, newtape, fields[FD_COUNT], grouptag;
    Uint64 search_due;              /* typed into the search: it runs then (a pause in the typing); 0 none */
    const char *sugg[6];                  /* tags offered for what is being typed (point into tags) */
    int n_sugg;
    int text_centre;                /* the text shows under the notes, not in the inspector */
    int scrubbing;
    lib_rect r_browse, r_list, r_text, r_scrub, r_lang, r_quality, r_out, r_lanes, r_move;
    char status[300];
    Uint64 status_until;
    int exporting;
    int64_t export_one;             /* the next export is this note alone (its menu's Export this note), 0 the list */
    int export_doc;                 /* the next export is one document: of the tape export_tape, or (0) of the
                                     * notes listed or picked */
    int64_t export_tape;
    char doc_name[200];             /* the document's file name as typed in its dialog ("" the pattern's) */
    /* the titles the texts of the untitled notes propose (textout_propose_title), by note id: shown
     * greyed until taken; not stored as their titles until then */
    int64_t *prop_id;
    char **prop;
    size_t n_prop;

    /* the whole library at a glance (reload_all): every note, for the tapes' maps and the totals */
    lib_note *every;
    size_t n_every;
    int64_t tot_text, tot_words, tot_cleaned, tot_bytes;
    int sizes_ok;                   /* tot_bytes is up to date: the files are looked at again after a change */
    double tot_secs;
    char tot_langs[64];
    /* the selected note's extras: its side's Clean settings, its files' sizes */
    clean_settings det_clean;
    int det_clean_ok;
    int64_t det_orig_bytes, det_clean_bytes;
    /* the Note panel: the waveform of the selected note as heard, worked out in the background */
    float *ov;                      /* OV_COLS peaks, 0..1 */
    int64_t ov_id;
    int ov_cleaned, ov_state;       /* the version; 0 none, 1 working, 2 ready, -1 failed */
    sg_source ov_sg;                /* its spectrogram (ready with the peaks) */
    float ov_cover;                 /* the share of it drawn in the last frame, -1 not shown */
    lib_rect r_ov;                  /* the graph's place in the last frame */
} libscreen;

/* A note was measured (app_measure): its readings show at once. */
void library_note_measured(app *a, int64_t id, const lib_meas *m);

/* As if the user had chosen them (screenshot mode): tape is 1-based, 0 = All
 * notes, -1 = keep; note is 1-based in the list, 0 = keep; search may be NULL. */
void library_select(app *a, int tape, int note, const char *search);
/* Screenshot mode: picks the notes first..last (1-based in the list), as
 * Shift-clicking them would. */
void library_pick(app *a, int first, int last);
/* Plays the list from the selected note, as Enter does, starting at start_s. */
void library_play_selected(app *a, double start_s);
/* Shows a tape with one of its notes selected (after Review saved a side). */
void library_show(app *a, int64_t tape_id, int64_t note_id);
/* Screenshot mode: shows the selected note as being turned into text at
 * percent, its stored text standing in for the lines found so far, with the
 * notes after it that have no text queued. No model runs. */
void library_demo_transcribing(app *a, int percent);
/* The Note panel's spectrogram in the last frame: the share of the note it covered (0..1), -1 when it
 * was not shown; and the graph's place (x, y, w, h). */
float library_spec_cover(app *a);
void library_note_rect(app *a, float r[4]);
/* Screenshot mode: opens a drop-down of the view by name ("language",
 * "quality", "output") or a right-click menu on the selected note ("note",
 * "move") or the viewed tape ("tape"). 1 if there is one. */
int library_open_menu(app *a, const char *name);

/* Export as one document: what its dialog (docdlg.h) shows and does. -1 / NULL when it is not asked. */
typedef struct {
    char what[300];                 /* "Alpha \xC2\xB7 3 notes", "4 picked notes", "12 notes listed" */
    char title[300];                /* the document's title */
    char name[200];                 /* its file name from the export's pattern, without the extension */
    size_t n;                       /* notes in it */
    size_t n_proposed;              /* of them, untitled with a proposed title */
    size_t n_empty;                 /* of them, without text */
    size_t n_notes_field;           /* of them, with something in their Notes field */
} library_doc_info;
int library_doc_get_info(app *a, library_doc_info *out);
/* The document as the settings make it now, of its first max_notes notes (malloc'd); format >= 0: in
 * that format instead (TXT, Markdown, RTF for one another; -1 the settings'). */
char *library_doc_preview(app *a, int max_notes, int format);
/* Where Save writes it (typed: the name typed, "" the pattern's): the export folder, beside any file
 * there. -1 when Save asks for the folder (Ask each time, or no export folder). */
int library_doc_path(app *a, const char *typed, char *out, size_t cap);
/* Opens the dialog as its key does: for the tape tape_id, or (0) the notes listed or picked. */
void library_doc_dialog(app *a, int64_t tape_id);
/* Save: the folder dialog when Preferences says to ask each time (or there is no export folder), else
 * straight into the export folder; name as typed ("" the pattern's). */
void library_doc_save(app *a, const char *name);
/* Cancel: nothing is exported. */
void library_doc_cancel(app *a);

/* Copy to tape (totape.h) takes what the Library has: the tape (tape_id > 0), else the picked notes in
 * the list's order, else the chosen note, else the tape shown; then the Dock view shows it. 0, or -1. */
int library_copy_to_tape(app *a, int64_t tape_id);

#endif
