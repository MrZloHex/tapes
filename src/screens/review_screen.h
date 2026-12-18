/* Review: the side waiting for review as one waveform with the notes found in
 * it (cut at the line, join, undo my cuts, original or cleaned), the notes with
 * their titles and keep switches, the Split and Clean panels with their
 * starting values, and saving the kept notes into the library. */
#ifndef SCREENS_REVIEW_SCREEN_H
#define SCREENS_REVIEW_SCREEN_H

#include "app.h"

extern const screen review_screen;

enum {  /* hit ids */
    VH_PANEL = 300,     /* panel backgrounds */
    VH_WAVE,            /* the whole-side waveform */
    VH_MARK,            /* a note's label over the waveform, arg = note */
    VH_CUT, VH_JOIN, VH_UNDO,
    VH_VERSION,         /* arg 0 original, 1 cleaned */
    VH_ROW,             /* notes table row, arg = note */
    VH_TITLE,           /* title cell, arg = note */
    VH_KEEP,            /* keep switch, arg = note */
    VH_KNOB,            /* arg = VK_* */
    VH_SPLIT_OPT,       /* arg 0 trim, 1 one note */
    VH_SHORTEST,        /* arg -1 / +1 */
    VH_SPLIT_KEEP,      /* Keep as starting values (split) */
    VH_RESPLIT,         /* arg 1 redo the split, 0 keep the cuts */
    VH_HISS, VH_HUM, VH_HZ, VH_EVEN,
    VH_PLAYED,          /* arg 0 half, 1 right, 2 double */
    VH_FINE,            /* arg -1 / +1 */
    VH_CLEAN_KEEP,      /* Keep as starting values (clean) */
    VH_AFTER,           /* speech to text after saving */
    VH_DD_LANG, VH_DD_QUALITY,
    VH_DISCARD, VH_SAVE,
    VH_GO_RECORD, VH_IMPORT, VH_GO_LIBRARY,
    VH_DD_FORMAT        /* what the original is saved as */
};
enum { VK_PAUSE, VK_QUIET, VK_STRENGTH };

/* One note of the side as it stands in Review. */
typedef struct {
    int64_t a, b;           /* frames of the original */
    char *title;            /* NULL = "Untitled note N" */
    int keep;
    float before_db;        /* hiss between the words of the original, if measured */
    int before_state;       /* 0 not measured, 1 measuring, 2 done */
} rv_note;

/* State for tests and the screenshot mode. */
int review_ready(app *a);                           /* side loaded and split */
int review_note_count(app *a);
const rv_note *review_note(app *a, int i);
int review_selected(app *a);
void review_select(app *a, int i);
void review_set_cleaned(app *a, int on);            /* as the Original | Cleaned switch */
int review_preview_ready(app *a);                   /* cleaned preview of the selected note */
int64_t review_side_frames(app *a);
int review_sample_rate(app *a);
int review_hum(app *a);                             /* detected mains hum: 50, 60 or 0 */
const char *review_message(app *a);                 /* the view's short message, "" if none */
/* What the view asks before going on: 0 nothing, 1 redo the split (hand cuts
 * would go), 2 delete the side (Discard was clicked once). */
int review_confirm(app *a);
int review_working(app *a);     /* loading, splitting, saving, or measuring/cleaning the selected note */
/* The split and clean values equal the starting values in the settings. */
int review_split_is_start(app *a);
int review_clean_is_start(app *a);
/* The starting values changed (Preferences' Reset): a side in Review takes
 * them, as when it was loaded; what they do not cover (shortest note, speed)
 * stays. Hand cuts are asked about as for a knob. */
void review_starting_values(app *a);

/* Screenshot mode: opens a drop-down of the view by name ("language",
 * "quality"). 1 if there is one. */
int review_open_menu(app *a, const char *name);

#endif
