/* FLAC files through the reference libFLAC, for wav.c: everything else reads
 * and writes them through the wav_* functions (wav.h).
 *
 * Writer: mono, 16 or 24 bit, compression level 5 (or one of libFLAC's 0..8),
 * blocks of FLAC_BLOCK frames, every frame checked by decoding it again as it
 * is made (libFLAC's verify).
 * Like the WAV writer it puts what it has on the disk every ~2 s of audio; a
 * file that was never closed holds every finished frame and its STREAMINFO
 * says "length unknown" (0), which the reader handles. Close writes the
 * STREAMINFO: length, smallest and largest frame and the MD5 of the samples.
 *
 * Reader: 16 or 24 bit, 1 to 8 channels (mixed down to mono as the WAV reader
 * does). Its length is where the last whole frame in the file ends (at most
 * what STREAMINFO says), so an unfinished or cut file reads up to the damage. */
#ifndef TC_FLAC_H
#define TC_FLAC_H

#include <stdint.h>
#include <stdio.h>

#include "wav.h"

#define FLAC_BLOCK 4096             /* frames per FLAC frame: 85 ms at 48 kHz */

typedef struct flac_writer flac_writer;
int flac_writer_open(const char *path, int sample_rate, int bits, flac_writer **w);
int flac_writer_open_level(const char *path, int sample_rate, int bits, int level, flac_writer **w);
/* Samples become integers exactly as the WAV writer makes them (wav_sample). */
int flac_writer_append(flac_writer *w, const float *x, int64_t n);
/* As wav_writer_set_sync: off by default, the file is flushed every ~2 s and synced at close. */
void flac_writer_set_sync(flac_writer *w, int on);
int64_t flac_writer_syncs(const flac_writer *w);
int64_t flac_writer_frames(const flac_writer *w);
int64_t flac_writer_bytes(const flac_writer *w);   /* handed to the file so far */
/* Keeps the first `frames` frames rounded up to whole blocks (at most all);
 * after a cut that keeps less, nothing more can be appended, only closed. */
int flac_writer_truncate(flac_writer *w, int64_t frames);
int flac_writer_close(flac_writer *w);              /* frees w, also on error */

typedef struct flac_reader flac_reader;
/* Takes f (positioned anywhere; "fLaC" at its start) and closes it on failure. */
int flac_reader_open(FILE *f, flac_reader **r, wav_info *info);
int flac_reader_seek(flac_reader *r, int64_t frame);
int64_t flac_reader_read(flac_reader *r, float *out, int64_t n);
void flac_reader_close(flac_reader *r);

#endif
