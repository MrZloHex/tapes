/* Finds notes (stretches separated by pauses) in a long side recording. */
#ifndef TC_SPLIT_H
#define TC_SPLIT_H

#include <stdint.h>
#include "err.h"

typedef struct {
    double quieter_than_db;     /* silent = this far below speech level (on a hissy side:
                                   a place between hiss and speech); 10..60, default 30 */
    double pause_longer_than_s; /* pause length that splits notes; 0.5..10, default 4 */
    double shortest_note_s;     /* a stretch of sound shorter than this joins the neighbour
                                   across the shorter pause; >= 0, default 5 */
    int trim_ends;              /* trim silence around each note, keeping 150 ms; default 1 */
    int no_split;               /* one note for the whole side */
} split_params;

typedef struct { int64_t start_frame, end_frame; } split_note;  /* [start, end) */

void split_params_default(split_params *p);

/* The "Fewer notes <-> More notes" scale of the Review view: positions 0..SPLIT_SCALE_MAX
 * map onto the pause length and "quieter than" of split_params, so that a higher
 * position never gives fewer notes (shorter pauses split, and a pause counts
 * already at a level closer to the speech). Position 0 cuts only at pauses of
 * 10 s, SPLIT_SCALE_DEFAULT is split_params_default, the top one cuts at 0.8 s. */
#define SPLIT_SCALE_MAX 10
#define SPLIT_SCALE_DEFAULT 4
void split_scale(int pos, double *pause_s, double *quieter_db);
/* The position that has exactly these two values, or -1 (they were set by hand). */
int split_scale_of(double pause_s, double quieter_db);

/* A pause is quiet frames for at least pause_longer_than_s; a noise of up to 120 ms
 * inside it (a click of the REC button) does not end it, and is no part of the notes
 * on either side. The default pause is longer than the dips and breaths of
 * continuous speech, so those are not cut; notes are cut at the real pauses.
 * No sound is ever dropped: a stretch shorter than shortest_note_s is merged into
 * the neighbouring note across the shorter pause (the only neighbour at the side's
 * ends), pause included. A side whose whole sound is shorter than that is one short
 * note; there are no notes only when there is no sound. */

/* Allocates *notes (free() it); *count may be 0 with *notes NULL. */
int split_notes(const float *x, int64_t n, int sample_rate, const split_params *p,
                split_note **notes, int64_t *count);

/* split_notes in two stages, for long sides: the first measures the speech band
 * level of every 20 ms frame while the audio streams through in pieces of any
 * size; the second finds the notes from those levels alone, so it can be re-run
 * with other parameters without the audio. Same result as split_notes. */
typedef struct split_levels split_levels;
split_levels *split_levels_begin(int sample_rate);           /* NULL: bad rate or no memory */
int split_levels_feed(split_levels *s, const float *x, int64_t n);
/* Frees s. *db (malloc'd, NULL if nothing was fed) has *nf frames; *frames = samples fed. */
int split_levels_end(split_levels *s, double **db, int64_t *nf, int64_t *frames);
/* The hiss (low percentile) and speech (95th percentile) level of the frames, in dB. */
int split_measure(const double *db, int64_t nf, double *hiss, double *speech);
/* Where quiet starts for a side whose hiss and speech sit at those levels (dB):
 * quieter_than_db under the speech, or on a hissy side a place between the two. */
double split_threshold_db(double hiss_db, double speech_db, double quieter_than_db);
int split_notes_levels(const double *db, int64_t nf, int64_t n, int sample_rate,
                       const split_params *p, split_note **notes, int64_t *count);

#endif
