/* "Copy whole tape": the steps the dock takes for one side, as a state machine
 * with no I/O. It is fed the time and what happened, and says what to do next:
 *
 *   rewind    REVIEW is held (refreshed every 25 s, the dock lets go of it after
 *             60 s) for the time the host gives (from the recorder's counter:
 *             dock_rewind_ms), or until the audio says the rewind is over
 *             (ct_rewind_done: a hook, nothing calls it by default)
 *   stop      REVIEW is released and STOP pressed, then a short wait for the
 *             mechanism to settle
 *   start     Tapes starts recording (the host answers with ct_recording_started)
 *   play      PLAY is pressed; the copy counts as copying only once the dock
 *             acknowledged it (ct_play_acked)
 *   copying   waits for the auto-stop of the recording (30 s of silence)
 *   stop      STOP is pressed; the side waits in Review
 *
 * With auto reverse from side A (ct_set_turn), side B follows side A on the tape without a key: the
 * first silence of CT_TURN_SILENCE_MS once side A has run a plausible share of its length is the turn
 * (ct_silence). The host then ends side A's recording, keeping it, and records side B into a file of
 * its own from its first sound (CTA_TURN); the copy goes on as side B's, with limits of its own. A
 * side B where nothing is heard within hear_ms ends the copy as done: side A is kept.
 *
 * Copying also ends when nothing was heard within hear_ms of the acknowledged PLAY (no cassette, a flat
 * battery, a blank side, a loose cable: the auto-stop needs sound first, and would never come), and
 * when the side's length and a margin went by without the auto-stop (max_ms, from the host: the side,
 * plus 10 %, at least 2 min; for each side of an auto reverse copy). Both press STOP and keep what was
 * recorded.
 *
 * Any command the dock does not acknowledge (ct_dock_failed) ends the copy
 * with STOP and a reason; a recording that never had a confirmed PLAY is
 * thrown away, not kept as if it were a side. Cancel at any time presses STOP. It never asks for REC: there is no such
 * action here at all. */
#ifndef DOCK_COPY_TAPE_H
#define DOCK_COPY_TAPE_H

typedef enum {
    CT_IDLE,
    CT_REWIND,                  /* REVIEW held */
    CT_SETTLE,                  /* stopped after the rewind, a moment before recording starts */
    CT_STARTING,                /* waiting for Tapes to start recording */
    CT_PLAY,                    /* PLAY sent, waiting for the dock to say it pressed it */
    CT_COPYING,                 /* PLAY pressed, the side is being recorded */
    CT_DONE,                    /* auto-stopped, STOP pressed */
    CT_CANCELLED,
    CT_FAILED
} ct_state;

/* What the host has to do. */
typedef enum {
    CTA_NONE,
    CTA_REVIEW_ON,              /* dock: REVIEW ON */
    CTA_REVIEW_OFF,             /* dock: REVIEW OFF */
    CTA_STOP,                   /* dock: STOP */
    CTA_PLAY,                   /* dock: PLAY */
    CTA_START_RECORDING,        /* Tapes: start recording this side, then ct_recording_started */
    CTA_STOP_RECORDING,         /* Tapes: end the recording and keep what it has */
    CTA_DISCARD_RECORDING,      /* Tapes: end the recording and throw it away (PLAY was never confirmed) */
    CTA_TURN                    /* Tapes: auto reverse turned the tape: end side A's recording, keep it, and
                                   record side B into a file of its own from its first sound */
} ct_action;

#define CT_SETTLE_MS 800
#define CT_REFRESH_MS 25000
#define CT_QUEUE 8
#define CT_HEAR_MS 120000           /* copying: nothing heard this long after PLAY ends the copy (blank leader too) */
#define CT_TURN_SILENCE_MS 4000     /* auto reverse: a silence this long, late enough on side A, is the turn */

typedef struct {
    ct_state state;
    long long t_state;          /* when the state began */
    long long t_refresh;        /* last REVIEW ON */
    long long rewind_ms;
    ct_action q[CT_QUEUE];
    int qn;
    char why[160];              /* for CT_FAILED / CT_CANCELLED */
    long long hear_ms;          /* nothing heard this long after PLAY: stop (CT_HEAR_MS) */
    long long max_ms;           /* copying longer than this: stop (0 no limit) */
    int heard;                  /* sound came once PLAY went out (ct_heard) */
    long long turn_ms;          /* auto reverse from side A: side A has to run this long before a silence can
                                   be the turn (0: no turn, one side) */
    int turned;                 /* the turn came: side B is being copied */
} copy_tape;

void ct_init(copy_tape *m);
/* Starts the copy (rewind_ms 0: no rewind, the tape is where it should be).
 * 0 if started, -1 if one is running. */
int ct_start(copy_tape *m, long long now_ms, long long rewind_ms);
/* The longest a copy of total_s seconds of tape may record: the tape and a margin for one longer than it
 * says, margin_pct of it but at least margin_min_s (the usual: 10 %, 2 min). 0 when total_s is not > 0. */
long long ct_copy_max_ms(double total_s, int margin_pct, int margin_min_s);
/* The limits of copying (after ct_start): hear_ms 0 = CT_HEAR_MS, max_ms 0 = none. */
void ct_set_limits(copy_tape *m, long long hear_ms, long long max_ms);
/* Auto reverse from side A (after ct_start): a silence once side A has run turn_ms is the turn. */
void ct_set_turn(copy_tape *m, long long turn_ms);
/* While copying: side A's recording is rec_ms long and has been silent for the last silent_ms. */
void ct_silence(copy_tape *m, long long now_ms, long long rec_ms, long long silent_ms);
/* The input had sound (a block peak above REC_SOUND_DB) once PLAY went out: the tape plays. */
void ct_heard(copy_tape *m);
/* Time passes. */
void ct_tick(copy_tape *m, long long now_ms);
/* The audio says the tape reached its start (the hook; optional). */
void ct_rewind_done(copy_tape *m, long long now_ms);
/* Tapes began recording (ok) or could not (why). */
void ct_recording_started(copy_tape *m, long long now_ms, int ok, const char *why);
/* The dock acknowledged PLAY (answered OK STATE PLAY). */
void ct_play_acked(copy_tape *m, long long now_ms);
/* A command to the dock failed (ERR, no reply, wrong state): the copy ends. */
void ct_dock_failed(copy_tape *m, long long now_ms, const char *why);
/* The recording ended: by_silence = its auto-stop; else something else ended it (why). */
void ct_recording_ended(copy_tape *m, long long now_ms, int by_silence, const char *why);
/* The dock went away or reported an error that ends the copy. */
void ct_dock_lost(copy_tape *m, long long now_ms, const char *why);
void ct_cancel(copy_tape *m, long long now_ms);
/* Next thing to do (CTA_NONE when there is nothing). */
ct_action ct_next(copy_tape *m);

int ct_running(const copy_tape *m);
const char *ct_state_name(ct_state s);

#endif
