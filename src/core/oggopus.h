/* Ogg Opus files (RFC 7845), for wav.c and store.c: everything else reads
 * them through the wav_* functions (wav.h). Built on libopus and libogg.
 *
 * Writer: mono 48 kHz, 20 ms packets at a target bitrate (variable), pages of
 * at most about a second. The header says how many samples to skip at the
 * start (the encoder's delay, "pre-skip") and the last page's position ends
 * the sound exactly where the input ended, so the file reads back with as many
 * frames as were written, in the same place.
 *
 * Reader: mono or more channels (mixed down to mono), with the pre-skip, the
 * end trimming and the header's output gain applied. Its length comes from the
 * last whole page, so a cut file reads up to the cut. */
#ifndef TC_OGGOPUS_H
#define TC_OGGOPUS_H

#include <stdint.h>
#include <stdio.h>

#include "wav.h"

#define OPUS_RATE 48000             /* Opus always decodes at this rate */

typedef struct oggopus_writer oggopus_writer;
/* sample_rate must be OPUS_RATE (TC_E_FORMAT otherwise). */
int oggopus_writer_open(const char *path, int sample_rate, int kbps, oggopus_writer **w);
int oggopus_writer_append(oggopus_writer *w, const float *x, int64_t n);
/* Ends the stream, puts the file on the disk and frees w (also on error). */
int oggopus_writer_close(oggopus_writer *w);

typedef struct oggopus_reader oggopus_reader;
/* Takes f ("OggS" at its start) and closes it on failure. */
int oggopus_reader_open(FILE *f, oggopus_reader **r, wav_info *info);
int oggopus_reader_seek(oggopus_reader *r, int64_t frame);
int64_t oggopus_reader_read(oggopus_reader *r, float *out, int64_t n);
void oggopus_reader_close(oggopus_reader *r);

/* The bitrate the file was made at, from its OpusTags (0: not recorded there).
 * Reads only the first pages; leaves f anywhere. */
int oggopus_probe_kbps(FILE *f);

#endif
