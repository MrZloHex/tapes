/* Level history: what the meters of Record and Dock draw over the last minutes, kept
 * as it comes in, never worked out again from the audio.
 *
 * lvh: a ring of columns, each the peak and the mean square of `per` consecutive meter
 * blocks (the recorder's 50 ms blocks, or the dock's LEVEL? replies). The newest
 * columns are read back oldest first, along with the low and high percentiles of
 * their RMS (the hiss floor and the speech level).
 *
 * pause_track: the pauses of a recording as its blocks arrive: a run of quiet blocks
 * at least `min_blocks` long is a pause; its start (in file frames) is kept.
 *
 * No SDL, no threads: the caller feeds and reads on one thread. */
#ifndef TC_LEVELHIST_H
#define TC_LEVELHIST_H

#include <stdint.h>

#define LVH_NONE (-200.0f)              /* no level: nothing there yet, or silence */

typedef struct {
    int cap, per;                       /* columns kept, blocks per column */
    float *pk;                          /* per column: the peak (dB) ... */
    double *ms;                         /* ... and the mean square (linear) */
    int64_t n;                          /* columns completed so far */
    /* the column in progress */
    float c_pk;
    double c_ms;
    int c_n;
} lvh;

int lvh_init(lvh *h, int cap, int per);     /* 0, or -1 without memory */
void lvh_free(lvh *h);
void lvh_reset(lvh *h);
/* One block: its peak and RMS in dB (<= LVH_NONE: silence). */
void lvh_add(lvh *h, float peak_db, float rms_db);
/* The last m columns, oldest first: their peak and RMS in dB; columns that do not exist yet
 * are LVH_NONE (they come first). Either array may be NULL. Returns how many are real. */
int lvh_get(const lvh *h, int m, float *pk_db, float *rms_db);
/* The RMS level (dB) under which the fraction q (0..1) of the last m columns lie, leaving
 * out columns of silence; LVH_NONE when there are none. q 0.1: the hiss floor. */
float lvh_rms_pct(const lvh *h, int m, double q);
/* The highest peak of the last m columns (LVH_NONE: none). */
float lvh_peak(const lvh *h, int m);

typedef struct {
    int64_t min_blocks;                 /* quiet blocks that make a pause */
    int64_t run;                        /* quiet blocks so far in this run */
    int64_t run_at;                     /* the file frame where it began */
    int counted;                        /* this run was counted already */
    int64_t *at;                        /* where each pause began (file frames) */
    int n, cap;
} pause_track;

void pause_init(pause_track *p, int64_t min_blocks);
void pause_free(pause_track *p);
void pause_reset(pause_track *p);
/* A block that ends at file frame `end` (it is `len` frames long): quiet or not. Returns 1 when
 * it made a new pause. */
int pause_feed(pause_track *p, int quiet, int64_t end, int64_t len);

#endif
