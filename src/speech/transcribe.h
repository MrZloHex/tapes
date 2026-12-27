/* The app's transcription queue: one worker thread of its own (separate from
 * the app's jobs pool, at low priority) takes note ids first in, first out, reads each note's
 * audio, converts it to 16 kHz and runs whisper.cpp on it (speech.h).
 *
 * The model is loaded on the first job and freed after TR_IDLE_MS with nothing
 * to do, and at the end. Results come back to the main thread through tr_poll;
 * the caller stores them (a cancelled or failed run leaves nothing to store, so
 * an older transcript stays as it was). All functions are for the main thread. */
#ifndef SPEECH_TRANSCRIBE_H
#define SPEECH_TRANSCRIBE_H

#include <stddef.h>
#include <stdint.h>
#include <SDL3/SDL.h>

#include "library.h"

#define TR_IDLE_MS 60000

typedef struct transcriber transcriber;

typedef struct {
    int64_t note_id;
    char path[1100];            /* absolute: the cleaned file, or the side's original */
    int64_t a, b;               /* frames of path; b < 0 = to the end */
    double audio_s;             /* its length, for the time-left estimate */
} tr_item;

typedef enum { TR_NONE, TR_QUEUED, TR_RUNNING } tr_state;

typedef struct {
    int64_t note_id;
    int status;                 /* SPEECH_OK, SPEECH_CANCELLED or SPEECH_FAILED */
    char msg[400];              /* why it failed */
    lib_segment *segs;          /* on SPEECH_OK (texts malloc'd) */
    size_t n;
    char lang[16];              /* language used ("" if nothing was said) */
    char model[96];             /* model file name */
    char device[160];           /* what it ran on: "CPU" or the GPU's name (speech_model_device) */
    double audio_s, took_s;     /* note length and wall time of the run */
    int worked;                 /* whisper went through its audio (speech_cb.working): on a graphics card,
                                   the model's shaders are built there */
} tr_result;

/* wake_event: SDL event type pushed when something changed (0 = none). */
transcriber *tr_create(Uint32 wake_event);
/* Cancels the running note, drops the queue, waits for the worker. */
void tr_destroy(transcriber *t);
/* The same, waiting at most ms (< 0: no limit) for whisper to end the step it
 * is in. Returns 0 if it has not: the thread is left running and the
 * transcriber is not freed (call this only when the process ends next). */
int tr_destroy_wait(transcriber *t, int ms);

void tr_set_model(transcriber *t, const char *path);    /* "" or NULL: none */
void tr_set_language(transcriber *t, const char *code); /* "auto" or a code */
void tr_set_vad(transcriber *t, const char *path);      /* the Silero VAD file */
int tr_threads(transcriber *t);
/* whisper's threads for the next note: n, or (n <= 0) speech_threads(). */
void tr_set_threads(transcriber *t, int n);
/* A word is marked unsure under this probability (0..1; anything else: SPEECH_UNSURE_P), from the next note on. */
void tr_set_unsure(transcriber *t, float p);
float tr_unsure(transcriber *t);

/* 0 if queued; -1 if the note is already queued or running. */
int tr_queue(transcriber *t, const tr_item *it);
/* Drops a queued note or stops the running one (within about a second).
 * Returns 1 if there was something to cancel. */
int tr_cancel(transcriber *t, int64_t note_id);
void tr_cancel_all(transcriber *t);

tr_state tr_note_state(transcriber *t, int64_t note_id, int *percent);
/* Whether anything is queued or running; the running note is number *index of
 * *total since the queue was last empty, at *percent. */
int tr_busy(transcriber *t, int *index, int *total, int *percent);
/* Audio seconds still to transcribe: the rest of the running note and the queue. */
double tr_remaining_s(transcriber *t);
/* Bumps whenever states, percentages or live segments change. */
unsigned tr_gen(transcriber *t);
/* The segments of the running note so far; *out is NULL if none. Release with
 * lib_transcript_free. Returns 0 if note_id is not running. */
int tr_live(transcriber *t, int64_t note_id, lib_segment **out, size_t *n);

/* The running note: its model and device, and whether whisper has been through the first piece of it
 * yet (speech_cb.working; a model's first run on a graphics card builds its shaders before that). */
typedef struct {
    int64_t note_id;
    char model[96];             /* the model's file name */
    char device[160];           /* where it runs: "CPU" or the GPU's name; while the model loads, where it
                                   will ("CPU" until the GPU has been looked for) */
    int worked;
    Uint64 since;               /* SDL ticks when it started (its model loading included) */
} tr_run_info;
/* 1 and *out filled while a note runs; 0 when none does. */
int tr_run(transcriber *t, tr_run_info *out);

/* Next finished note; 0 if none. Release with tr_result_free. */
int tr_poll(transcriber *t, tr_result *out);
void tr_result_free(tr_result *r);

/* Finds a model file: explicit (used even if it cannot be opened, to report
 * why), else preferred (used if it exists), else the best ggml-*.bin in dirs
 * (NULL-terminated): small, medium, large-v3-turbo, other large, base, tiny;
 * equal ones from the earlier directory. Returns 1 with the path in out, 0 if
 * there is none. */
int tr_find_model(const char *explicit_path, const char *preferred, const char *const *dirs,
                  char *out, size_t cap);
/* Rank of a model file name for that choice (higher is preferred, -1: not a
 * whisper model name). */
int tr_model_rank(const char *file_name);
/* Whether a model is small or smaller (tiny, base, small): these guess the
 * language less reliably. */
int tr_model_small(const char *file_name);

/* The whisper models in dirs, best first (the order tr_find_model uses). */
typedef struct {
    char path[1200];
    char name[256];             /* file name */
    int64_t size;               /* bytes */
    int rank, dir;              /* tr_model_rank, index in dirs */
} tr_model;
int tr_list_models(const char *const *dirs, tr_model **out, int *n);   /* free(*out) */

/* Tests: while held the worker starts nothing new (the queue just waits). */
void tr_hold(transcriber *t, int on);

/* Screenshots only: shows note_id as running at percent with live segments and
 * the queued notes after it, without a model or a worker doing anything. */
void tr_demo_state(transcriber *t, int64_t note_id, int percent, const lib_segment *live, size_t n_live,
                   const int64_t *queued, size_t n_queued, int done_before);
/* Tests and screenshots, after tr_demo_state: the demo's note runs model on device, worked or not yet. */
void tr_demo_device(transcriber *t, const char *model, const char *device, int worked);

#endif
