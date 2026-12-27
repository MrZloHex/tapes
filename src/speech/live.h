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
 * The draft is shown only; it is not stored as a note's text, and it is tidied
 * before it is shown: characters of scripts the fonts cannot draw are dropped,
 * a word repeated over and over is cut short, and with the language on Auto the
 * language the first pieces agree on is kept for the following ones. */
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
    int flushing;                   /* live_flush asked, audio still to write out */
    double rtf;                     /* wall time / audio time of the pieces, 0 if none yet */
    double pieces_s;                /* audio turned into text so far */
    char lang[16];                  /* language kept for the pieces (Auto only), "" if none yet */
    char device[160];               /* where the quick model runs: "CPU" or the GPU's name ("" none loaded;
                                       while it loads, where it will) */
    int loading;                    /* the quick model is being loaded */
    int worked;                     /* whisper has been through a piece with the model loaded (speech_cb.working:
                                       on a graphics card its shaders are built by then) */
    unsigned gen;                   /* bumps when anything here changes */
    /* live_get_status fills these in */
    char model[96];                 /* the model file set ("ggml-base.bin"), "" none */
    double behind_s;                /* audio taken in and not turned into text yet */
} live_status;

/* wake_event: SDL event type pushed when new lines arrive (0 = none). */
live *live_create(Uint32 wake_event);
void live_destroy(live *l);
/* The same, waiting at most ms (< 0: no limit) for the worker to end the model load or whisper
 * step it is in. Returns 0 if it has not: the thread is left running and l is not freed (call
 * this only when the process ends next). */
int live_destroy_wait(live *l, int ms);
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
/* Model loads tried since live_create (a file that failed is not tried again until it or the
 * choice changes, or a minute has gone; for the tests). */
int live_load_count(live *l);
/* How long a file that failed is left before it is tried again (ms, <= 0: the minute; for the tests). */
void live_set_retry_ms(live *l, int ms);

/* ---- tidying the draft (public for the tests) ---- */

/* Collapses a word or short phrase (up to 4 words) repeated 4 or more times in
 * a row, ignoring case and punctuation, to one occurrence and "...". Returns
 * the new text (malloc'd), or NULL when the text is nothing but the repeat. */
char *live_collapse_repeats(const char *text);
/* A draft segment ready to show: invalid UTF-8 and characters the UI fonts
 * cannot draw are dropped (any_script: only the invalid ones), repeats are
 * collapsed. malloc'd; NULL if nothing is left to say. */
char *live_tidy(const char *text, int any_script);
/* Whether the fonts cannot draw the script of a language ("zh", "ko", "th", ...):
 * a draft in it keeps its characters, and it is never locked on by itself. */
int live_lang_undrawable(const char *code);

/* The language kept for the pieces while the setting is Auto: once 2 of the last
 * 3 pieces with text agree, that code is passed to the following ones; every
 * LIVE_PROBE_EVERY-th piece is detected afresh to see whether it still holds, and
 * a few pieces without text in a row end it. */
#define LIVE_PROBE_EVERY 5
#define LIVE_EMPTY_UNLOCK 6
typedef struct {
    char lock[16];                  /* "" = detect */
    char hist[3][16];               /* codes of the last pieces with text, oldest first */
    int nh;
    int empties;                    /* pieces without text in a row */
    int since;                      /* pieces since the last fresh detection */
    int probing;                    /* the piece in work is detected afresh */
} live_lock;
void live_lock_reset(live_lock *k);
/* The language to give the next piece: "auto" or the locked code. */
const char *live_lock_pick(live_lock *k);
/* The outcome of that piece: the code whisper used ("" if none) and whether it
 * had any text. */
void live_lock_note(live_lock *k, const char *code, int had_text);

/* Tests: runs the piece cutter on a buffer of LIVE_RATE audio; returns the
 * frames of the first piece to take (0: wait for more). final: no more audio. */
int64_t live_cut(const float *x, int64_t n, int final);

#endif
