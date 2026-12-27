/* "Copy to tape": writing sound from the computer onto a cassette through the dock, as a state
 * machine with no I/O (like copy_tape.h). It is fed the time and what happened, and says what to do
 * next. What is written is one program, played to the dock's output (its USB OUT, the DAC, the
 * recorder's MIC jack) from its first frame to its last:
 *
 *   lead-in   silence (TT_LEADIN_S, from the settings), while the recorder's mechanism gets going
 *   header    the tape header (tapehdr.h), and a second of silence after it; none when not asked for
 *   audio     the sound (notes, a side, a file, or the test tone), at the level to tape
 *   tail      silence (TT_TAIL_S): what the output still holds is played out before STOP
 *
 * The steps:
 *
 *   ask       Copy to tape was pressed once: REC records over the tape, so it asks every time, as
 *             the REC key does. A second press within TT_CONFIRM_MS confirms; anything else (time,
 *             Cancel) takes it back. REC is never pressed without that second press
 *   rec       REC is sent; the dock has to say it pressed it (tt_rec_acked), within TT_REC_WAIT_MS
 *   playing   the program plays; the host says how far (tt_played) every tick. When all of it has
 *             played, STOP: done
 *
 * Cancel stops the sound and presses STOP. A dock that refuses a command or goes away, or sound
 * that fails or stops coming (nothing played for TT_STALL_MS), ends it the same way (a dock that is
 * gone stops the recorder by itself), and tt_written says what part of the tape got written. */
#ifndef DOCK_TO_TAPE_H
#define DOCK_TO_TAPE_H

#include <stddef.h>
#include <stdint.h>

typedef enum {
    TT_IDLE,
    TT_ASK,                     /* pressed once: the second press within TT_CONFIRM_MS presses REC */
    TT_REC,                     /* REC sent, waiting for the dock to say it pressed it */
    TT_PLAYING,                 /* the program plays */
    TT_DONE,                    /* all of it played, STOP pressed */
    TT_CANCELLED,
    TT_FAILED
} tt_state;

typedef enum { TTP_LEADIN, TTP_HEADER, TTP_AUDIO, TTP_TAIL, TTP_END } tt_phase;

/* What the host has to do. */
typedef enum {
    TTA_NONE,
    TTA_REC,                    /* dock: REC */
    TTA_PLAY,                   /* Tapes: start the program on the dock's output, then tt_played as it goes */
    TTA_STOP_SOUND,             /* Tapes: stop the program (what was not played is not) */
    TTA_STOP                    /* dock: STOP */
} tt_action;

#define TT_CONFIRM_MS 5000      /* as the REC key (DOCK_REC_CONFIRM_MS) */
#define TT_REC_WAIT_MS 3000     /* the dock says it pressed REC within this */
#define TT_STALL_MS 3000        /* playing, but nothing more played for this long: the sound failed */
#define TT_LEADIN_S 2.0         /* the usual lead-in (totape_leadin_s= in the settings file changes it) */
#define TT_TAIL_S 1.5
#define TT_HEADER_GAP_S 1.0     /* silence after the header, before the sound */
#define TT_QUEUE 8

/* The parts of the program, in frames at rate. */
typedef struct {
    int rate;
    int64_t leadin, header, gap, audio, tail;   /* gap: the silence after the header (0 with no header) */
} tt_plan;

typedef struct {
    tt_state state;
    long long t_state;          /* when the state began */
    long long ask_until;        /* TT_ASK: the second press counts until then */
    tt_plan plan;
    int64_t played;             /* frames of the program played (tt_played) */
    long long t_played;         /* when that last moved */
    int rec_sent;               /* REC went to the dock: from then on the tape may record */
    tt_action q[TT_QUEUE];
    int qn;
    char why[220];              /* TT_FAILED / TT_CANCELLED: why, and what was written */
} to_tape;

/* What Copy to tape needs before it can be pressed (the host fills it in). */
typedef struct {
    int dock;                   /* a dock is connected */
    int output;                 /* the dock's playback device is there */
    int remote;                 /* the recorder's MAN / REMOTE was said to be on REMOTE */
    char side;                  /* the side the cassette is on: 'A' or 'B' (0: none chosen) */
    double room_s;              /* how much of the side is left (< 0: not known) */
    double program_s;           /* the program's length; < 0 still measured; 0 nothing to write */
    const char *busy;           /* something else uses the dock or the sound ("a recording is running"), or NULL */
} tt_check;

/* Why Copy to tape cannot be pressed now (a short phrase), or NULL. */
const char *tt_blocked(const tt_check *c);

void tt_init(to_tape *m);
int64_t tt_total(const tt_plan *p);
/* Which part of the program frame f is in (TTP_END past it); *into: how far into that part. */
tt_phase tt_phase_at(const tt_plan *p, int64_t f, int64_t *into);
const char *tt_phase_name(tt_phase ph);

/* The Copy to tape key, with the program it would write. Not running: it asks (TT_ASK), returns 0.
 * Asked, and pressed again within TT_CONFIRM_MS: REC is sent (TTA_REC), returns 1. Running: -1. */
int tt_press(to_tape *m, long long now_ms, const tt_plan *plan);
/* Time passes: the question expires, REC that is not confirmed, sound that stopped coming. */
void tt_tick(to_tape *m, long long now_ms);
/* The dock said it pressed REC. */
void tt_rec_acked(to_tape *m, long long now_ms);
/* frames of the program have played (the output took them). All of it: STOP, done. */
void tt_played(to_tape *m, long long now_ms, int64_t frames);
/* The sound could not be played, or stopped (the output went away). */
void tt_sound_failed(to_tape *m, long long now_ms, const char *why);
/* A command to the dock failed (ERR, no reply, wrong state). */
void tt_dock_failed(to_tape *m, long long now_ms, const char *why);
/* The dock went away: it stops the recorder by itself. */
void tt_dock_lost(to_tape *m, long long now_ms, const char *why);
/* Cancel: takes a question back, or stops the sound and presses STOP. */
void tt_cancel(to_tape *m, long long now_ms);
tt_action tt_next(to_tape *m);

int tt_running(const to_tape *m);               /* REC or playing */
int tt_asking(const to_tape *m, long long now_ms);
/* What part of the tape got written, from what played: "nothing", "the lead-in only", "the lead-in,
 * the header and 0:42 of the 3:10 of sound", "all of it". */
void tt_written(const to_tape *m, char *out, size_t cap);
const char *tt_state_name(tt_state s);

#endif
