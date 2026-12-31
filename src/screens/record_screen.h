/* Record: three columns with draggable borders (src/ui/layout.h, LAY_RECORD).
 * Left: Tape (the tape list with what is digitized per side, Side A / B, and the line about a
 * side that already has audio), On the recorder (cassette, speed switch, auto reverse: what is
 * set on the L400 itself) and Options. Centre: the Deck (the cassette, the state, the counter and
 * what is left, Record / Stop of Tapes' own recording, and with a dock connected a line that leads
 * to the Dock view), Side so far (the track of the recording) and Input (source and channel, the
 * scope, the level verdict, meter and readings). Right: Live text. Recording goes through the
 * app's recorder and the toolbar's transport; a finished side waits in Review.
 *
 * The tape is chosen on purpose: the list starts on the new tape, which is only a choice; the
 * tape becomes a row of the library when a copy (or an import with no tape chosen) starts, and
 * goes again if that fails. Only record_select (the Library's "record this tape") or a click on
 * a tape picks an existing one. When the chosen side already has audio, a line says a new copy
 * is added after it, with the quick choices New tape and Other side.
 *
 * The dock (src/dock, firmware/): Record owns it, though its keys, Copy whole tape and MAN / REMOTE
 * are on the Dock view (dock_screen.h), which acts through the record_dock_* calls below: the dock's
 * state as of the last tick, the copy (it records like any other side, whichever view shows), and
 * what the remote cannot set, said once per tape: MAN / REMOTE, the speed switch and auto reverse
 * (kept per tape in <library>/dock.txt). Copy whole tape needs REMOTE, the speed, and what the
 * recorder's counter shows, said each time: it rewinds by it. With Auto control on (the Deck,
 * settings.dock_autoctl) Record also presses PLAY on the recorder, and STOP when that recording ends
 * (Stop, the auto-stop, a problem) or is paused, PLAY again when it goes on; never REC. REC asks twice. Stop (S) on the Deck
 * during a copy ends it, as Cancel copy does. Level and input problems are said on Input; disk,
 * write, lost-frames and clipping problems as notices and in the status bar. */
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
    RH_REC_START, RH_REC_STOP,        /* Record (R) / Stop (S) on the Deck (Stop also ends a copy of the dock) */
    RH_DOCK_AUTOREV,                  /* arg 0 auto reverse off, 1 on (the recorder's switch, as set) */
    RH_GO_DOCK,                       /* the Deck's "Dock connected" line: to the Dock view */
    RH_AUTOCTL                        /* Auto control, beside Record (R) with a dock: on / off */
};
enum { RO_AUTOSTOP, RO_SPEAKERS, RO_WAIT, RO_AUTOSAVE, RO_COUNT };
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

/* Whether Record's input must stay as it is now: a recording runs (or is armed or paused), a copy runs,
 * or the input is heard (Listen). The dock's sound is taken by itself only when it is not. */
int record_input_held(app *a);

/* The input's level history (whatever view shows): the last m columns of 0.1 s, oldest first, peak
 * and RMS in dB (either may be NULL; -200: none); returns how many are real. */
int record_input_levels(app *a, int m, float *pk, float *rms);

/* ---- the dock, for the Dock view ---- */

/* What the Dock view shows. */
typedef struct {
    dock_status st;             /* the dock as of the last tick (all 0 when none is looked for) */
    int searching;              /* a dock is looked for: Search works */
    int looking;                /* and it is being looked for now: not while "Connect automatically" is off and no
                                   Search was asked for (a->dock_waiting); what was looked in and "it is found by
                                   itself" are true only then */
    int rec_armed;              /* REC was pressed once: a second press within 5 s sends it */
    int review_held;            /* the REVIEW key is held down */
    int running;                /* Copy whole tape runs: only STOP and Cancel copy act */
    ct_state copy;              /* where the last copy is (CT_IDLE: none yet) */
    const char *blocked;        /* why Copy whole tape cannot start now, NULL if it can */
    char line[200];             /* the one line about the copy */
    int line_k;                 /* its K_* colour */
    float frac;                 /* the bar: the rewind, then the side (0..1); < 0 empty */
    int frac_k;                 /* the bar's K_* colour */
    int counter;                /* the recorder's counter as said, 0..999; -1 not said */
    int counter_big;            /* it is more than a side of the cassette can show */
    int counter_fixed;          /* it cannot be said now: a copy or REVIEW is moving the tape */
    int rewind_ms;              /* the rewind from it to the start of the tape; 0 none (it is there), -1 not
                                   known (not said, or too large) */
    char target[96];            /* what a copy records onto: "Tape 01 (new) · side A" */
    /* the recorder's switches as said (the same values as Record's On the recorder) */
    int cassette;               /* 0 30 min, 1 60, 2 90 */
    int speed;                  /* 0 2.4 cm/s, 1 1.2 */
    int speed_said;             /* the speed switch was said for this tape (Copy whole tape needs it) */
    int autorev;                /* 0 not said, 1 off, 2 on */
    int remote;                 /* MAN / REMOTE said to be on REMOTE */
    int locked;                 /* a recording runs: the cassette and the speed stay as they are */
    /* the copy as it goes: Copy whole tape's lane and tiles */
    char line_more[96];         /* what follows the line while copying: " of about 30:00 · ends after 30 s of silence" */
    double secs, total;         /* recorded so far; the side's length (both sides with auto reverse from A) */
    const float *track;         /* peaks (dBFS) per 0.5 s of the recording, as Record's lane (valid until the next tick) */
    int n_track;
    int recorded;               /* a recording runs or the copy's has ended: the lane shows it */
    double silent_s;            /* the silence so far towards Stop at the end; < 0 none */
    double written_mb;          /* the file so far; < 0 none */
    double rewound_s;           /* of the copy's rewind; < 0 not begun */
    int cass_minutes;           /* a side of the cassette at 2.4 cm/s */
    double speed_cms;
    int auto_rewind_s;          /* the rewind of a whole side of this cassette, from its end */
} record_dock_view;
void record_dock_view_get(app *a, record_dock_view *v);

/* The dock's actions, as the Dock view's keys do them: "review" (a held press), "review-click" (a
 * quick press: rewinds to the start by the counter as said, or presses nothing and says why), "play",
 * "stop" (also ends a copy), "rec" (twice to send it), "copy", "cancel", "counter-" / "counter+" (1
 * less / more; not said: 000), "counter-start" (000), "scan" (Search), "check0" (REMOTE), "check1"
 * (speed), "check2" / "check3" (auto reverse off / on). 0 if done (or asked), -1 if there is no such
 * action, no dock, or the counter cannot be said now. */
int record_dock_action(app *a, const char *name);
/* What the recorder's counter shows, as the user says it: 0..999, < 0 not said. It counts from the
 * start of the tape only if the lid was closed with the tape there (000). Copy whole tape needs it and
 * rewinds by it (dock_rewind_ms), as a click on REVIEW does; it is forgotten as soon as the tape moves
 * or may have: when a copy or a recording begins, when PLAY, REC or REVIEW goes to the dock, when the
 * dock is lost, when another tape or side is chosen. Not kept in the settings. -1 if it is more than
 * 999, or while a copy or REVIEW is moving the tape. */
int record_dock_set_counter(app *a, int counter);
/* The REVIEW key: 1 pressed (held until released: REVIEW goes to the dock once it has been down for
 * longer than a click), 0 released (a quick click: as "review-click"), -1 the window lost the mouse
 * (lets go at once). at_ms: when it happened (SDL ticks, the event's own timestamp, so that a slow
 * frame does not turn a click into a hold); 0 now. */
void record_dock_review(app *a, int down, Uint64 at_ms);
/* A switch said on the Dock view's On the recorder: RSW_CASSETTE 0..2 (30, 60, 90 min),
 * RSW_SPEED 0 / 1 (2.4, 1.2; it counts as said for the tape), RSW_AUTOREV 0 / 1 (off, on; the one
 * already said again: not said), RSW_REMOTE 0 / 1 (MAN, REMOTE). The cassette and the speed do not
 * change while recording. */
enum { RSW_CASSETTE, RSW_SPEED, RSW_AUTOREV, RSW_REMOTE };
void record_dock_switch(app *a, int which, int value);
/* Which ticks of the checklist are on for the chosen tape: bit 0 switch on REMOTE,
 * bit 1 speed switch (at the chosen speed), bit 2 auto reverse said to be off,
 * bit 3 said to be on. */
unsigned record_dock_checks(app *a);
/* Why the last copy ended (cancelled / failed), "" if it did not. */
const char *record_dock_copy_why(app *a);
/* Preferences, Audio: the same settings as Record's. Live text on or off (starts or stops the drafts
 * of a recording that runs); Stop at the end (which 0) or Start with the sound (1), and the input's
 * channel (REC_CH_*), refused while a side records (-1); the auto-stop's silence in seconds. */
void record_set_live_text(app *a, int on);
int record_set_option(app *a, int which, int on);
int record_set_channel(app *a, int mode);
void record_set_autostop_s(app *a, int seconds);
/* The tooltip of the Auto reverse switch, with the auto-stop's silence (static text). */
const char *record_autorev_tip(const app *a);
/* The copy-a-tape machine's state (CT_IDLE if none). */
ct_state record_dock_copy_state(app *a);
/* Tests: the copy's limits instead of the usual (0 keeps it): nothing heard for hear_ms after PLAY,
 * copying for longer than max_ms (normally the side's length and a margin). */
void record_dock_copy_limits(app *a, int hear_ms, int max_ms);
/* Tests: with auto reverse from side A, side A runs turn_ms (instead of 90 % of the side) before a
 * silence can be the turn to side B (0 keeps the usual). */
void record_dock_copy_turn(app *a, int turn_ms);
/* The longest the running (or last) copy records, in ms (0 no limit). */
long long record_dock_copy_max_ms(app *a);
/* Auto control says so when nothing is heard this long after its PLAY; tests: instead of 30 s (0). */
void record_dock_auto_hear(app *a, int ms);
/* A side of this tape saved itself (review_autosave): Record goes on to what is likely next, the tape's
 * other side, or a new tape when both sides have sound. Its name into out: "Tape 01 \xC2\xB7 side B". */
void record_next_side(app *a, int64_t tape, char *out, size_t cap);
/* Screenshot mode: waits for the (fake) dock and puts the Dock view in a state:
 * "idle" (some checks ticked), "copy" (Copy whole tape running, recording),
 * "rec" (REC asked once). Returns 1 if a recording was started (record_discard
 * ends it), 0 otherwise, -1 if no dock came. */
int record_dock_demo(app *a, const char *name);
/* Copy to tape (totape.h): the cassette in the recorder as Record has it chosen. */
typedef struct {
    int64_t tape_id;            /* 0: the new tape, not made yet */
    char side;                  /* 'A' or 'B' */
    double speed;               /* the speed switch, cm/s: 2.4 or 1.2 */
    char label[96];             /* "Tape 03", or "Tape 04 (new)" */
    char name[256];             /* the tape's name as it is (the new tape's as it will be) */
    int cass_minutes;           /* a side at 2.4 cm/s */
    double side_s;              /* a side at the speed */
    int counter;                /* the recorder's counter as said, -1 not */
    int counter_max;            /* the counter at the end of a side of this cassette (about) */
    int remote;                 /* MAN / REMOTE said to be on REMOTE */
    const char *busy;           /* why the dock and the sound are not free now (a recording, Copy whole tape,
                                   REVIEW, an import), or NULL */
} record_target_info;
void record_target(app *a, record_target_info *t);
/* Makes the new tape (when the chosen one is new: a header needs its id) and chooses it. 0, or -1. */
int record_target_make(app *a);
/* Copy to tape: quiet 1 turns the input's play-through off now (it could reach the tape); either way
 * Record sets it again as its switch says at its next tick. */
void record_sound_follow(app *a, int quiet);
/* The tape moved under the dock's keys (Copy to tape's REC): the counter as said is forgotten. */
void record_tape_moved(app *a);

/* Screenshot mode: opens a drop-down of the view by name ("input", "channel",
 * "language"). 1 if there is one. */
int record_open_menu(app *a, const char *name);

#endif
