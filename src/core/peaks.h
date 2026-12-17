/* Reduces audio to a fixed number of columns for drawing waveforms. */
#ifndef TC_PEAKS_H
#define TC_PEAKS_H

#include <stdint.h>
#include "err.h"

/* Column c summarizes frames [ceil(c*n/cols), ceil((c+1)*n/cols)). If n < cols,
 * columns without frames repeat the previous column. */
int peaks_minmax(const float *x, int64_t n, int cols, float *mins, float *maxs);
int peaks_abs(const float *x, int64_t n, int cols, float *out);

/* Same for frames [a, b) of a WAV file, streamed (b clamped to the file length). */
int peaks_wav_minmax(const char *path, int64_t a, int64_t b, int cols, float *mins, float *maxs);
int peaks_wav_abs(const char *path, int64_t a, int64_t b, int cols, float *out);

#endif
