/* Record: three columns with draggable borders (src/ui/layout.h, LAY_RECORD).
 * Left: Tape (the tape list with what is digitized per side, Side A / B, and the line about a
 * side that already has audio), On the recorder (cassette, speed switch, auto reverse, and with
 * a dock MAN / REMOTE: what is set on the L400 itself) and Options. Centre: the Deck (the
 * cassette, the state, the counter and what is left; the dock's four keys REVIEW / PLAY / STOP /
 * REC, the rewind time and Copy whole tape, or without a dock Record / Stop of Tapes' own
 * recording; the dock's state in its header), Side so far (the track of the recording) and Input
 * (source and channel, the scope, the level verdict, meter and readings). Right: Live text.
 * Recording goes through the app's recorder and the toolbar's transport; a finished side waits
 * in Review.
 *
 * The tape is chosen on purpose: the list starts on the new tape, which is only a choice; the
 * tape becomes a row of the library when a copy (or an import with no tape chosen) starts, and
 * goes again if that fails. Only record_select (the Library's "record this tape") or a click on
 * a tape picks an existing one. When the chosen side already has audio, a line says a new copy
 * is added after it, with the quick choices New tape and Other side.
 *
 * The dock (src/dock, firmware/): when the ESP32 dock on the recorder's REMOTE jack is
 * connected, what the remote cannot set is said here instead: MAN / REMOTE and the speed switch
 * (chosen once per tape), and auto reverse (kept per tape in <library>/dock.txt). Copy whole
 * tape needs REMOTE and the speed. REC asks twice. Level and input problems are said on Input;
 * disk, write, lost-frames and clipping problems as notices and in the status bar. */
#ifndef SCREENS_RECORD_SCREEN_H
#define SCREENS_RECORD_SCREEN_H

#include "app.h"
#include "copy_tape.h"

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
    RH_DD_CHANNEL,                    /* which side of a stereo input */
    RH_LISTEN,                        /* arg = 0 off, 1 while recording, 2 always */
    RH_NONE_TIP,                      /* only carries a tooltip; a click does nothing */
    RH_DOCK_REVIEW,                   /* REVIEW: held while pressed; a quick click rewinds for the Rewind time */
    RH_DOCK_PLAY, RH_DOCK_STOP, RH_DOCK_REC,
    RH_DOCK_COPY,                     /* Copy whole tape / Cancel */
    RH_REMOTE,                        /* On the recorder: arg 0 MAN, 1 REMOTE (the recorder's MAN / HOLD-REMOTE switch) */
    RH_REC_START, RH_REC_STOP,        /* without a dock: Record (R) / Stop (S) on the Deck */
    RH_DOCK_AUTOREV,                  /* arg 0 auto reverse off, 1 on (the recorder's switch, as set) */
    RH_DOCK_REW_DEC, RH_DOCK_REW_INC, RH_DOCK_REW_AUTO,
    RH_DOCK_SCAN                      /* "Search again" while no dock is there */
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
/* The dock and the copy-a-tape steps go on whichever view is showing: the app
 * calls this every step. */
void record_background_tick(app *a);
/* The dock panel's actions, as the keys do them: "review" (a quick press),
 * "play", "stop", "rec" (twice to send it), "copy", "cancel", "check0" (REMOTE), "check1" (speed), "check2" / "check3" (auto reverse off / on),
 * "scan". 0 if done (or asked), -1 if there is no such action or no dock. */
int record_dock_action(app *a, const char *name);
/* Which ticks of the checklist are on for the chosen tape: bit 0 switch on REMOTE,
 * bit 1 speed switch (at the chosen speed), bit 2 auto reverse said to be off,
 * bit 3 said to be on. */
unsigned record_dock_checks(app *a);
/* Why the last copy ended (cancelled / failed), "" if it did not. */
const char *record_dock_copy_why(app *a);
/* The copy-a-tape machine's state (CT_IDLE if none). */
ct_state record_dock_copy_state(app *a);
/* The dock panel was drawn in the last frame. */
int record_dock_shown(app *a);
/* Screenshot mode: waits for the (fake) dock and puts the view in a state:
 * "idle" (some checks ticked), "copy" (Copy whole tape running, recording),
 * "rec" (REC asked once). Returns 1 if a recording was started (record_discard
 * ends it), 0 otherwise, -1 if no dock came. */
int record_dock_demo(app *a, const char *name);
/* Screenshot mode: opens a drop-down of the view by name ("input", "channel",
 * "language"). 1 if there is one. */
int record_open_menu(app *a, const char *name);

#endif
