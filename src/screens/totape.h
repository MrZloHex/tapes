/* Copy to tape in the app: what is copied (notes or a tape from the Library, or a sound file), the
 * level to tape, the tape header, and the run itself: the steps of to_tape.h with the dock's keys
 * (REC, STOP) and the program (tapeprog.h) played to the dock's own playback device (tapeout.h),
 * never to the output the rest of Tapes plays to. The Dock view draws it in its Copy to tape panel;
 * the Library hands it notes or a tape ("Copy to tape..."). It runs whatever view shows.
 *
 * Three keys write onto the tape, and each asks every time (REC records over what is there):
 * Copy to tape (the sound, after a header when that is on), Write header only (a tape labelled
 * before use) and Test 10 s (a 1 kHz tone at the level to tape, to copy back and see in Record).
 * The tape and side are the ones chosen on Record (the Dock view's cassette); a new tape is made
 * when a header needs its id. */
#ifndef SCREENS_TOTAPE_H
#define SCREENS_TOTAPE_H

#include "app.h"
#include "tapehdr.h"
#include "to_tape.h"

enum { TTM_COPY, TTM_HEADER, TTM_TONE, TTM_COUNT };
#define TT_RATE 48000                   /* the dock plays 48 kHz only */
#define TT_TONE_S 10.0                  /* Test 10 s */
#define TT_BETWEEN_S 1.5                /* silence between two notes or sides */

/* What the Copy to tape panel shows. */
typedef struct {
    tt_state state;                     /* of the run, or the question (TT_ASK) */
    int mode;                           /* TTM_* asked or running */
    int asking;                         /* a key was pressed once: pressed again within 5 s it writes */
    int running;
    const char *blocked[TTM_COUNT];     /* why each key cannot write now, NULL when it can */
    char source[200];                   /* what is copied ("" none) */
    double source_s;                    /* its length; -1 measuring, 0 none */
    int n_items;
    double program_s;                   /* the whole program of Copy to tape (lead-in to tail); -1 not known */
    double room_s;                      /* what is left of the side (by the counter), the whole side when not said */
    int room_known;                     /* the counter was said */
    char target[96];                    /* "Tape 03 · side A" */
    int level_db;
    int header;                         /* Write a tape header first */
    char header_text[96];               /* what it says: "T03 side A, written 2026-12-27" */
    double leadin_s, tail_s;
    tt_plan plan;                       /* of the run (all 0 before one) */
    int64_t played;
    tt_phase phase;
    char line[240];                     /* the one line about it */
    int line_k;                         /* its K_* colour */
    float frac;                         /* how far, 0..1; < 0 none */
    int output;                         /* the dock's playback device is there */
    char output_name[256];
} totape_view;

void totape_init(app *a);
/* Before the dock goes (quitting): the sound stops; the dock presses STOP as it closes. */
void totape_quit(app *a);
void totape_free(app *a);
/* Every frame, whatever view shows. */
void totape_tick(app *a);
void totape_view_get(app *a, totape_view *v);

/* A key: TTM_COPY, TTM_HEADER or TTM_TONE. The first press asks (0), the second within 5 s writes (1);
 * -1 when it cannot (a notice says why). */
int totape_press(app *a, int mode);
/* Cancel: takes the question back, or stops the sound and presses STOP. */
void totape_cancel(app *a);
int totape_running(app *a);             /* REC sent or the sound playing */
const char *totape_why(app *a);         /* why the last run ended, with what got written ("" none) */
tt_state totape_state(app *a);

/* What is copied: notes (in this order; each as the Library plays it, its cleaned copy when it has one
 * and cleaned copies are preferred), a tape (its sides' whole recordings, A then B), or a file (any
 * format Tapes reads). Measured in the background. 0, or -1 (a notice says why). */
int totape_set_notes(app *a, const int64_t *ids, size_t n);
int totape_set_tape(app *a, int64_t tape_id);
int totape_set_file(app *a, const char *path);
void totape_choose_file(app *a);        /* the file dialog, then totape_set_file (not headless) */
void totape_set_level(app *a, int db);  /* SET_TOTAPE_LEVEL_MIN..MAX, kept in the settings */
void totape_set_header(app *a, int on); /* kept in the settings */

/* The label a tape header gives a tape of this name: "Tape 07" is "T07", any other name its first ASCII
 * characters (out: TH_LABEL + 1 bytes). */
void totape_label_of(const char *name, char *out);

/* Tests: the lead-in and the tail instead of the settings' (< 0 keeps them). */
void totape_set_times(app *a, double leadin_s, double tail_s);
/* Screenshot mode: "idle" (a source chosen, ready) or "copy" (writing, in the sound). 0, or -1 (no dock). */
int totape_demo(app *a, const char *name);

#endif
