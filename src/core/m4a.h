/* M4A files: AAC-LC in an MP4 file, for wav.c and store.c: everything else
 * reads them through the wav_* functions (wav.h). Built on the Fraunhofer FDK
 * AAC library, only when the build has it (TAPES_WITH_AAC); the MP4 boxes are
 * written and read here.
 *
 * Writer: mono AAC-LC at a constant bitrate, at the sample rate it is given
 * (one of the AAC rates, m4a_takes; anything else is TC_E_FORMAT). The file:
 * ftyp ("M4A "), the audio (mdat), then moov with one sound track whose time
 * scale is the sample rate. The encoder's delay ("priming") and the length are
 * recorded twice, as players look for either: an edit list (edts/elst) and
 * iTunes' iTunSMPB tag. So the file reads back with as many frames as were
 * written, in the same place.
 *
 * Reader: the first AAC-LC sound track of an MP4/M4A file, mono or more
 * channels (mixed down to mono), with the delay and length from the edit list
 * (else from iTunSMPB). Every offset and size taken from the file is checked
 * against it: a cut file without its moov, or a moov that does not fit, is
 * TC_E_FORMAT; samples the tables place outside the file end the sound there
 * (the readable part); a damaged access unit is silence for its 1024 samples. */
#ifndef TC_M4A_H
#define TC_M4A_H

#include <stdint.h>
#include <stdio.h>

#include "wav.h"

#define M4A_FRAME 1024              /* samples per AAC-LC access unit */

/* 1 if AAC-LC is written at this rate here: 8, 11.025, 12, 16, 22.05, 24, 32,
 * 44.1, 48, 64, 88.2 or 96 kHz. */
int m4a_takes(int sample_rate);

typedef struct m4a_writer m4a_writer;
int m4a_writer_open(const char *path, int sample_rate, int kbps, m4a_writer **w);
int m4a_writer_append(m4a_writer *w, const float *x, int64_t n);
/* Flushes the encoder, writes the moov and puts the file on the disk; frees w
 * (also on error). */
int m4a_writer_close(m4a_writer *w);

typedef struct m4a_reader m4a_reader;
/* Takes f ("ftyp" at byte 4) and closes it on failure. */
int m4a_reader_open(FILE *f, m4a_reader **r, wav_info *info);
int m4a_reader_seek(m4a_reader *r, int64_t frame);
int64_t m4a_reader_read(m4a_reader *r, float *out, int64_t n);
void m4a_reader_close(m4a_reader *r);

/* Rate, channels and kbps (the bitrate recorded in the file, else its average)
 * from the moov alone; frames -1. Leaves f anywhere. */
int m4a_probe(FILE *f, wav_info *info);

#endif
