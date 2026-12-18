/* Library: the Browser (search, tapes, tags, the library folder) on the left;
 * the tape header with its two sides as clip lanes and the Notes table in the
 * centre; the Inspector (details, speech to text and its text) on the right; the
 * player bar at the bottom. The state is public for the UI test. */
#ifndef SCREENS_LIBRARY_SCREEN_H
#define SCREENS_LIBRARY_SCREEN_H

#include "app.h"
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
    LH_CLIP,                  /* side lane clip, arg = note index */
    LH_ROW,                   /* notes table row, arg = note index */
    LH_RECORD_HERE,
    LH_FIELD,                 /* inspector field, arg = FD_* */
    LH_TX,                    /* Speech to text for the note */
    LH_DD_LANG, LH_DD_QUALITY,
    LH_LINE,                  /* text line, arg = index */
    LH_SCRUB, LH_VERSION,     /* arg 0 original, 1 cleaned */
    LH_DD_OUT, LH_VOLUME,
    LH_RENAME                 /* the tape name being edited in the browser */
};

enum { LF_LEFT, LF_CENTRE, LF_RIGHT, LF_SEARCH };            /* focus */
enum { LE_NONE, LE_NEWTAPE, LE_DETAILS, LE_LINE, LE_RENAME };          /* text editing */
enum { LV_TAPE, LV_ALL, LV_TAG, LV_UNTAGGED, LV_SEARCH };    /* what the list shows */
enum { DEL_NONE, DEL_NOTE, DEL_TAPE };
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
    int cur, top;                   /* selected row and first visible row */
    int64_t follow_id;              /* the note in the player at the last tick */
    int rows;                       /* visible rows in the last frame */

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
    textfield line;                 /* text line being edited (LE_LINE) */
    int64_t confirm_id;             /* "Redo" clicked once for this note */
    Uint64 confirm_until;

    /* the right-click menus: what they are for, where they opened, the item asked once */
    int64_t ctx_id;                 /* note or tape */
    float ctx_x, ctx_y;
    int ctx_ask;                    /* item index shown as "Click again", -1: none */
    int64_t rename_id;              /* the tape being renamed (LE_RENAME, in newtape) */
    int del_kind;                   /* Delete pressed once: DEL_NOTE, DEL_TAPE; 0: no */
    int64_t del_id;
    Uint64 del_until;

    /* input */
    int focus;
    int edit, field;
    textfield search, newtape, fields[FD_COUNT];
    int scrubbing;
    lib_rect r_browse, r_list, r_text, r_scrub, r_lang, r_quality, r_out, r_lanes;
    char status[300];
    Uint64 status_until;
    int exporting;
} libscreen;

/* As if the user had chosen them (screenshot mode): tape is 1-based, 0 = All
 * notes, -1 = keep; note is 1-based in the list, 0 = keep; search may be NULL. */
void library_select(app *a, int tape, int note, const char *search);
/* Plays the list from the selected note, as Enter does, starting at start_s. */
void library_play_selected(app *a, double start_s);
/* Shows a tape with one of its notes selected (after Review saved a side). */
void library_show(app *a, int64_t tape_id, int64_t note_id);
/* Screenshot mode: shows the selected note as being turned into text at
 * percent, its stored text standing in for the lines found so far, with the
 * notes after it that have no text queued. No model runs. */
void library_demo_transcribing(app *a, int percent);
/* Screenshot mode: opens a drop-down of the view by name ("language",
 * "quality", "output") or a right-click menu on the selected note ("note",
 * "move") or the viewed tape ("tape"). 1 if there is one. */
int library_open_menu(app *a, const char *name);

#endif
