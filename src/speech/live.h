/* Live text: a draft speech to text of the side while it is being recorded.
 *
 * The recorder hands every sample it writes to the file to live_feed, on the
 * audio thread: live_feed only copies them into a ring and never waits. A worker
 * thread of its own, at low priority and with few whisper threads, cuts the
 * audio into short pieces at pauses (at most LIVE_PIECE_S), turns each into
 * text with a quick model and stamps the lines with tape time. Recording always
 * comes first: when whisper falls behind, the worker skips ahead to recent audio
 * (and counts what it skipped) instead of queueing up, and when the ring
 * overflows the oldest untaken audio is lost to the draft, never to the file.
 * The draft is shown only; it is not stored as a note's text. */
#ifndef SPEECH_LIVE_H
#define SPEECH_LIVE_H

#include <stdint.h>
#include <SDL3/SDL.h>

#define LIVE_RATE 48000             /* what live_feed takes: the recorder's rate */
#define LIVE_PIECE_S 8.0            /* longest piece */
#define LIVE_MIN_S 2.0              /* shortest piece cut at a pause */
#define LIVE_BEHIND_S 14.0          /* more than this waiting: skip to the last piece */
#define LIVE_LINES 256
#define LIVE_THREADS_MAX 3

typedef struct live live;

typedef struct {
    double t;                       /* tape time of the line, seconds */
    char text[400];
} live_line;

typedef enum {
    LIVE_OFF,                       /* no session */
    LIVE_LISTENING,                 /* waiting for a piece */
    LIVE_WORKING,                   /* whisper is on a piece */
    LIVE_NO_MODEL,                  /* no quick model found */
    LIVE_FAILED                     /* the model would not load (see live_error) */
} live_state;

typedef struct {
    live_state state;
    int lines;                      /* lines so far */
    int last_empty;                 /* the last piece had no speech */
    double skipped_s;               /* audio left out because whisper was behind */
    double rtf;                     /* wall time / audio time of the pieces, 0 if none yet */
    double pieces_s;                /* audio turned into text so far */
    unsigned gen;                   /* bumps when anything here changes */
} live_status;

/* wake_event: SDL event type pushed when new lines arrive (0 = none). */
live *live_create(Uint32 wake_event);
void live_destroy(live *l);
/* The quick model file ("" or NULL: none), the VAD file and the language. */
void live_set_model(live *l, const char *path);
void live_set_vad(live *l, const char *path);
void live_set_language(live *l, const char *code);
/* whisper threads for the drafts (1..LIVE_THREADS_MAX). */
void live_set_threads(live *l, int n);

/* Starts a session at the file's frame `frame` (lines of an earlier session are
 * cleared). Audio fed after this is the draft's. */
void live_start(live *l, int64_t frame);
/* Ends the session: pending audio is dropped, a running piece stops soon. */
void live_stop(live *l);
/* Turns what is left (at least a second) into text, e.g. after the side ended. */
void live_flush(live *l);
/* Audio thread: n samples at LIVE_RATE written to the file at `frame`. */
void live_feed(live *l, const float *x, int64_t n, int64_t frame);

void live_get_status(live *l, live_status *st);
/* Copies the last up to max lines, oldest first; returns how many. */
int live_get_lines(live *l, live_line *out, int max);
const char *live_error(live *l);

/* Tests: runs the piece cutter on a buffer of LIVE_RATE audio; returns the
 * frames of the first piece to take (0: wait for more). final: no more audio. */
int64_t live_cut(const float *x, int64_t n, int final);

#endif
