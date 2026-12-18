/* Finds notes (stretches separated by pauses) in a long side recording. */
#ifndef TC_SPLIT_H
#define TC_SPLIT_H

#include <stdint.h>
#include "err.h"

typedef struct {
    double quieter_than_db;     /* silent = this far below speech level (on a hissy side:
                                   a place between hiss and speech); 10..60, default 30 */
    double pause_longer_than_s; /* pause length that splits notes; 0.5..10, default 2 */
    double shortest_note_s;     /* shorter notes are dropped; >= 0, default 5 */
    int trim_ends;              /* trim silence around each note, keeping 150 ms; default 1 */
    int no_split;               /* one note for the whole side */
} split_params;

typedef struct { int64_t start_frame, end_frame; } split_note;  /* [start, end) */

void split_params_default(split_params *p);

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
