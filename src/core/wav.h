/* WAV I/O. In memory: mono float32 in [-1, 1]. On disk: PCM16 or PCM24 mono
 * (write); PCM16/24, float32, mono or multichannel (read, downmixed to mono). */
#ifndef TC_WAV_H
#define TC_WAV_H

#include <stdint.h>
#include "err.h"

typedef struct {
    int sample_rate;
    int channels;     /* channels in the file */
    int bits;         /* 16, 24 or 32 (float) */
    int64_t frames;
} wav_info;

/* Streaming reader: frames come out as mono floats. */
typedef struct wav_reader wav_reader;
int wav_reader_open(const char *path, wav_reader **r, wav_info *info);
int wav_reader_seek(wav_reader *r, int64_t frame);
/* Reads up to n frames; returns frames read (0 at end) or a negative TC_E_*. */
int64_t wav_reader_read(wav_reader *r, float *out, int64_t n);
void wav_reader_close(wav_reader *r);

/* Whole file; *data is malloc'd, free() it. */
int wav_read(const char *path, float **data, int64_t *frames, int *sample_rate);
/* Frames [a, b) (b clamped to the file length); *data is malloc'd. */
int wav_read_range(const char *path, int64_t a, int64_t b,
                   float **data, int64_t *frames, int *sample_rate);

/* Streaming PCM mono writer. Header sizes stay 0 until close patches them (the
 * reader then takes the real file size), and every ~2 s of audio the data is
 * flushed to the disk, so a crash loses at most that much. Samples are rounded
 * to the nearest step and clipped to full scale. */
typedef struct wav_writer wav_writer;
int wav_writer_open(const char *path, int sample_rate, wav_writer **w);         /* 16 bit */
int wav_writer_open_bits(const char *path, int sample_rate, int bits, wav_writer **w);   /* 16 or 24 */
int wav_writer_append(wav_writer *w, const float *x, int64_t n);
int64_t wav_writer_frames(const wav_writer *w);
/* Drops everything after the first `frames` frames (no-op if not shorter). */
int wav_writer_truncate(wav_writer *w, int64_t frames);
/* Patches the header (and pads an odd-sized data chunk) and frees w (also on
 * error). */
int wav_writer_close(wav_writer *w);

/* One-shot PCM16 mono write. */
int wav_write(const char *path, const float *x, int64_t n, int sample_rate);

#endif
