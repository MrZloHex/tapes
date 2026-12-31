/* Review: the side waiting for review as one waveform with the notes found in
 * it (cut at the line, join, undo my cuts, where a note starts and ends, original
 * or cleaned), a deck to listen with (5 s back and on, a jog wheel, the speed,
 * zoom, loop), the notes with their titles and keep switches, the Split
 * panel (one Fewer notes / More notes slider, the single knobs) and
 * the Clean panel (Off / Light / Strong, the single knobs), both with their starting values, and saving the kept notes into the
 * library. */
#ifndef SCREENS_REVIEW_SCREEN_H
#define SCREENS_REVIEW_SCREEN_H

#include "app.h"
#include "dsp.h"
#include "measure.h"
#include "tapehdr.h"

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
    VH_KNOB,            /* arg = KN_* */
    VH_SPLIT_OPT,       /* arg 0 trim, 1 one note */
    VH_SPLIT_KEEP,      /* Keep as starting values (split) */
    VH_RESPLIT,         /* arg 1 redo the split, 0 keep the cuts */
    VH_HISS, VH_HUM, VH_HZ, VH_EVEN,
    VH_LOWCUT, VH_HIGHCUT, VH_CLARITY, VH_CLICK, VH_GATE,     /* the switches of the later steps */
    VH_PLAYED,          /* arg 0 half, 1 right, 2 double */
    VH_CLEAN_KEEP,      /* Keep as starting values (clean) */
    VH_DISCARD, VH_SAVE,
    VH_GO_RECORD, VH_IMPORT, VH_GO_LIBRARY,
    VH_DD_SAVE,         /* the Save options panel */
    VH_VOLUME,          /* playback volume knob */
    VH_SEEK,            /* back / forward 5 s, arg -1 / +1 */
    VH_JOG,             /* the jog wheel */
    VH_ZOOM,            /* waveform zoom, arg -1 out / +1 in */
    VH_LOOP,            /* loop the selected note */
    VH_START_HERE, VH_END_HERE,
    VH_NUDGE,           /* the cut next to the line, arg -1 earlier / +1 later */
    VH_AGAIN,           /* split again, dropping my cuts */
    VH_KEEP_ALL,        /* arg 1 keep all, 0 drop all */
    VH_SCROLL,          /* zoomed: the bar under the waveform, to drag along the side */
    VH_SCALE,           /* Split: the Fewer notes / More notes slider */
    VH_PRESET,          /* Clean: arg CLEAN_PRESET_* (dsp.h) */
    VH_VIEW,            /* the editor's WAVE | SPECTRUM | BOTH, arg 0..2 */
    VH_GRAPH,           /* a graph or readout (for its tooltip), arg: which */
    VH_HDR_FILE,        /* a tape header names another tape or side: file the side under it */
    VH_HDR_SPEED,       /* a tape header measured the speed: the speed fix set to it */
    VH_HDR              /* what the header says (its tooltip) */
};
enum { KN_PAUSE, KN_QUIET, KN_STRENGTH, KN_SHORTEST, KN_FINE, KN_SPEED,
       KN_LEVEL, KN_HUM, KN_LOWCUT, KN_HIGHCUT, KN_CLARITY, KN_CLICK, KN_GATE };   /* the later cleaning steps */

/* One note of the side as it stands in Review. */
typedef struct {
    int64_t a, b;           /* frames of the original */
    char *title;            /* NULL = "Untitled note N" */
    int keep;
    float before_db;        /* hiss between the words of the original, if measured */
    int before_state;       /* 0 not measured, 1 measuring, 2 done */
    int64_t meas_a, meas_b; /* the range m was measured for (meas_b 0: never) */
    meas_range m;           /* peak, RMS, loudness, hiss, SNR, clipped (from the side's frames) */
} rv_note;

/* State for tests and the screenshot mode. */
int review_ready(app *a);                           /* side loaded and split */
int review_note_count(app *a);
const rv_note *review_note(app *a, int i);
int review_selected(app *a);
void review_select(app *a, int i);
void review_set_cleaned(app *a, int on);            /* as the Original | Cleaned switch */
int review_preview_ready(app *a);                   /* cleaned preview of the selected note */
/* The spectrogram in the last frame: the share of the side's frames in view it covered (0..1), -1
 * when it was not shown (Wave); and where the sound was drawn (x, y, w, h). */
float review_spec_cover(app *a);
void review_wave_rect(app *a, float r[4]);
int64_t review_side_frames(app *a);
int review_sample_rate(app *a);
int review_hum(app *a);                             /* detected mains hum: 50, 60 or 0 */
const char *review_message(app *a);                 /* the view's short message, "" if none */
/* What the view asks before going on: 0 nothing, 1 redo the split (hand cuts
 * would go), 2 delete the side (Discard was clicked once), 3 split again
 * (its button was clicked once). */
int review_confirm(app *a);
/* Save by itself (settings.rec_autosave): the side waiting (and one behind it, after an auto reverse copy)
 * is read, split and cleaned with the starting values and saved, whichever view shows; then the system
 * says so, and Record goes on to the next side. What looks odd is left waiting, and why is said: no note
 * found, a tape header of another tape or side, a file that cannot be read or saved. Opening Review
 * before the save began leaves the side to the user. */
void review_autosave(app *a);
int review_autosaving(app *a);
/* Opens the saved side a note is of in Review again, with its notes as they are in the library and the
 * cleaning it was saved with, that note chosen; Review shows. Save puts the notes back in place of the
 * ones the side had (lib_side_resave); Close leaves the library as it is, and nothing here ever removes
 * the side's file. 0, or -1 and why is said (another side waits, a recording runs, ...). */
int review_open_saved(app *a, int64_t note_id);
void review_autosave_tick(app *a);      /* from the app, every frame */
int review_working(app *a);     /* loading, splitting, saving, or measuring/cleaning the selected note */
/* The deck: the line (frame of the side), zoom factor (1 = the whole side), the
 * first frame shown, loop on, playback speed. */
int64_t review_line(app *a);
double review_zoom(app *a);
int review_max_zoom(app *a);                         /* how far in it zooms for this side and window */
/* Screenshot mode and tests: the line at sec seconds into the side (< 0: where it is), and the view
 * zoomed in zoom times (as far as it goes) around it. */
void review_zoom_at(app *a, double zoom, double sec);
int review_dragging(app *a);                         /* the line is being dragged along the waveform */
/* Zoomed in past the peaks kept for the side: 1 when the view's own were read from it, 0 not (yet),
 * -1 not needed. */
int review_view_peaks(app *a);
int64_t review_view_start(app *a);
int review_loop(app *a);
const clean_settings *review_clean(app *a);          /* the side's cleaning as it stands */
double review_speed(app *a);
float review_jog(app *a);                            /* the jog wheel's turn, 0..1 */
/* Which Clean preset the cleaning is (CLEAN_PRESET_*, Auto too), or -1: Custom. */
int review_clean_preset(app *a);
/* What Auto judges the side by, NULL until the side is read. */
const clean_auto_meas *review_auto_meas(app *a);
/* The Fewer / More notes slider position (0..SPLIT_SCALE_MAX), or -1 when the
 * split was set by hand with the knobs. */
int review_split_scale(app *a);
/* The split and clean values equal the starting values in the settings. */
int review_split_is_start(app *a);
int review_clean_is_start(app *a);
/* The starting values changed (Preferences' Reset): a side in Review takes
 * them, as when it was loaded; what they do not cover (shortest note, speed)
 * stays. Hand cuts are asked about as for a knob. */
void review_starting_values(app *a);

/* The tape header found at the start (or end) of the side (tapehdr.h; its frames are the side's), or
 * NULL: none, or not read yet. The first note starts after it (the last ends before one at the end). */
const th_found *review_header_found(app *a);
/* As the header's keys: file the side under the tape and side it names (0, or -1 when that tape is not in
 * the library or it is already filed there); set the speed fix to the speed it measured (0, or -1). */
int review_header_file(app *a);
int review_header_speed(app *a);

/* Screenshot mode: opens a drop-down of the view by name ("save", or "format"
 * as it was called).
 * 1 if there is one. */
int review_open_menu(app *a, const char *name);

/* What is measured on the side for the graphs (tests): the whole side, the clicks found at
 * the click tool's strength (-1: not yet), the hiss profile's bins (0: none). */
const meas_range *review_side_measure(app *a);
int64_t review_clicks_found(app *a);
int review_hiss_bins(app *a);
/* The click tool's clicks on a whole side at a strength, as Review finds them (window by window,
 * on the pool's threads; jq NULL: on this one): TC_OK and *pos (free it), *n, or TC_E_*. */
int review_side_clicks(jobs *jq, const char *path, int strength, int64_t **pos, int64_t *n);

#endif
