/* Record: the tape in the recorder, the options and what is digitized on the
 * left; the small moving cassette, the counter, the track of this side, the
 * input scope and the input level (with the input and its channel) in the
 * middle; the live text draft and the Steps of copying a side on the right.
 * Recording goes through the app's recorder and the toolbar's transport; a
 * finished side waits in Review.
 *
 * The tape is chosen on purpose: the list starts on "+ New tape", which is only
 * a choice; the tape becomes a row of the library when a copy (or an import
 * with no tape chosen) starts, and goes again if that fails. Only
 * record_select (the Library's "record this tape") or a click on a tape picks
 * an existing one. When the chosen side already has audio, a line says a new
 * copy is added after it, with the quick choices New tape and Other side.
 *
 * Steps: 1 check the level (ticks when it was GOOD for a second while
 * monitoring), 2 rewind (words only), 3 start the copy then PLAY on the
 * recorder (ticks when sound has arrived), 4 the auto-stop (progress; ticks when
 * it ends the side, then Open in Review). What went wrong shows as one line on
 * the step it belongs to. */
#ifndef SCREENS_RECORD_SCREEN_H
#define SCREENS_RECORD_SCREEN_H

#include "app.h"

extern const screen record_screen;

enum {  /* hit ids */
    RH_TAPEPANEL = 200, RH_TAPE,      /* arg = tape index */
    RH_NEWTAPE,                       /* "+ New tape": the tape is made when the copy starts */
    RH_SIDE,                          /* arg 0 = A, 1 = B */
    RH_CASSETTE,                      /* arg 0 = 30 min (MC-30), 1 = 60 min, 2 = 90 min */
    RH_SPEED,                         /* arg 0 = 2.4, 1 = 1.2 */
    RH_OPTION,                        /* arg = RO_* */
    RH_OPEN_REVIEW,
    RH_DD_INPUT,
    RH_LIVE,                          /* Live text on / off */
    RH_DD_LANG,
    RH_WARN_NEW, RH_WARN_OTHER,       /* the quick choices when the side already has audio */
    RH_START,                         /* Start, on the third step */
    RH_DD_CHANNEL,                    /* which side of a stereo input */
    RH_LISTEN,                        /* arg = 0 off, 1 while recording, 2 always */
    RH_NONE_TIP                       /* only carries a tooltip; a click does nothing */
};
enum { RO_AUTOSTOP, RO_SPEAKERS, RO_WAIT, RO_COUNT };
enum { MENU_CHANNEL = 100 };          /* rows in REC_CH_* order */

/* Chooses the tape (and side/speed) to record onto; tape_id 0 keeps the choice
 * (a new tape, unless a tape was chosen before). */
void record_select(app *a, int64_t tape_id, char side, double speed_cms);
/* Starts recording now (as the record key). 0 on success. */
int record_start(app *a);
/* Ends a recording and keeps it as the side waiting for review (quit, device lost). */
void record_stop_keep(app *a);
/* Ends a recording, or the side it left waiting, and deletes it (screenshot
 * mode cleans up after itself). */
void record_discard(app *a);
/* Copies a WAV file into the library as the side waiting for review for the
 * chosen tape/side/speed (on the worker), then opens Review. With no tape
 * chosen it goes onto a new one, which goes again if the import fails. */
void record_import(app *a, const char *path);
/* The file dialog for record_import. */
void record_choose_import(app *a);
/* While a file is being imported: 1, how far (0..1, or -1 when its length is
 * not known) and the file's name; else 0. */
int record_import_progress(app *a, float *frac, const char **name);
/* Feeds `seconds` of synthetic speech through recorder_feed (screenshot mode). */
void record_feed_demo(app *a, double seconds);
/* Feeds a WAV file (any rate) through recorder_feed as if it came from the
 * input, repeated with a second of pause until `seconds` (0: once), letting the
 * live text keep up (screenshot mode, live text checks). 0 on success. */
int record_feed_wav(app *a, const char *path, double seconds);
/* Feeds the silence after the end of a side: the auto-stop ends it. */
void record_feed_end(app *a);
/* Which Steps are ticked: bit 0 is step 1 (tests). */
unsigned record_steps_done(app *a);
/* Screenshot mode: opens a drop-down of the view by name ("input", "channel",
 * "language"). 1 if there is one. */
int record_open_menu(app *a, const char *name);

#endif
