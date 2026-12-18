/* MP3 files, for wav.c and store.c: everything else reads them through the
 * wav_* functions (wav.h).
 *
 * Writer (LAME's libmp3lame): mono, constant bitrate, at the sample rate it is
 * given (32, 44.1 or 48 kHz; anything else is TC_E_FORMAT), with a LAME tag in
 * the first frame that records the encoder delay and padding.
 *
 * Reader (dr_mp3): MPEG audio, mono or stereo (mixed down to mono as the WAV
 * reader does). The LAME tag's delay and padding are taken off, so a file this
 * writer made reads back with as many frames as were written and the sound in
 * the same place. Its length is what the file really holds (at most what the
 * tag says), so a cut file reads up to the cut. */
#ifndef TC_MP3_H
#define TC_MP3_H

#include <stdint.h>
#include <stdio.h>

#include "wav.h"

#define MP3_FRAME 1152              /* samples per MP3 frame (MPEG-1 Layer III) */

typedef struct mp3_writer mp3_writer;
int mp3_writer_open(const char *path, int sample_rate, int kbps, mp3_writer **w);
int mp3_writer_append(mp3_writer *w, const float *x, int64_t n);
/* Flushes the encoder, writes the LAME tag and puts the file on the disk;
 * frees w (also on error). */
int mp3_writer_close(mp3_writer *w);

typedef struct mp3_reader mp3_reader;
/* Takes f (an MPEG audio stream, after an optional ID3v2 tag) and closes it on failure. */
int mp3_reader_open(FILE *f, mp3_reader **r, wav_info *info);
int mp3_reader_seek(mp3_reader *r, int64_t frame);
int64_t mp3_reader_read(mp3_reader *r, float *out, int64_t n);
void mp3_reader_close(mp3_reader *r);

/* The first frame's bitrate in kbps (0: none found; *vbr set when it carries a
 * Xing tag, i.e. the bitrate varies). Leaves f anywhere. */
int mp3_probe_kbps(FILE *f, int *vbr);

#endif
