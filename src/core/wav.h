/* Sound files. In memory: mono float32 in [-1, 1]. Read: WAV (PCM16/24,
 * float32), FLAC (16/24 bit), MP3, Ogg Opus and M4A (AAC-LC), mono or
 * multichannel (mixed down to mono), told apart by their content, not their
 * name. A build without AAC (TAPES_WITH_AAC off) knows an M4A file but does not
 * read it: TC_E_NOCODEC. Written: PCM16 or PCM24 mono WAV, or 16/24-bit mono
 * FLAC (flac.h); MP3, Opus and M4A files are made by store.c (mp3.h,
 * oggopus.h, m4a.h). */
#ifndef TC_WAV_H
#define TC_WAV_H

#include <stdint.h>
#include "err.h"

/* What a file is. */
typedef enum { AF_WAV, AF_FLAC, AF_MP3, AF_OPUS, AF_M4A, AF_COUNT } audio_format;

typedef struct {
    int sample_rate;
    int channels;     /* channels in the file */
    int bits;         /* 16, 24 or 32 (float); 0 for MP3, Opus and M4A */
    int format;       /* AF_* */
    int kbps;         /* MP3, Opus and M4A: the bitrate it was made at; else 0 */
    int64_t frames;   /* wav_probe: -1 (not looked at) */
} wav_info;

/* Streaming reader: frames come out as mono floats. */
typedef struct wav_reader wav_reader;
int wav_reader_open(const char *path, wav_reader **r, wav_info *info);
int wav_reader_seek(wav_reader *r, int64_t frame);
/* Reads up to n frames; returns frames read (0 at end) or a negative TC_E_*. */
int64_t wav_reader_read(wav_reader *r, float *out, int64_t n);
void wav_reader_close(wav_reader *r);

/* What a file is, from its first bytes only (cheap; M4A: its moov): format,
 * channels, rate, bits and kbps; frames is -1. TC_E_FORMAT if it is none of
 * the above (TC_E_NOCODEC: M4A in a build without AAC, format set). */
int wav_probe(const char *path, wav_info *info);

/* Whole file; *data is malloc'd, free() it. */
int wav_read(const char *path, float **data, int64_t *frames, int *sample_rate);
/* Frames [a, b) (b clamped to the file length); *data is malloc'd. */
int wav_read_range(const char *path, int64_t a, int64_t b,
                   float **data, int64_t *frames, int *sample_rate);

/* Streaming mono writer. WAV: header sizes stay 0 until close patches them
 * (the reader then takes the real file size); FLAC: see flac.h. Either way,
 * every ~2 s of audio the data is handed to the file (readable by others) and,
 * with wav_writer_set_sync, put on the disk, so a crash loses at most that
 * much. Close always puts the whole file on the disk. Samples are rounded to
 * the nearest step and clipped to full scale (wav_sample). */
typedef struct wav_writer wav_writer;
int wav_writer_open(const char *path, int sample_rate, wav_writer **w);         /* WAV, 16 bit */
int wav_writer_open_bits(const char *path, int sample_rate, int bits, wav_writer **w);   /* WAV, 16 or 24 */
/* AF_WAV or AF_FLAC, 16 or 24 bit. */
int wav_writer_open_format(const char *path, int sample_rate, int bits, int format, wav_writer **w);
/* on: every ~2 s of audio goes to the disk (fsync), for a live recording that a crash must
 * not take. Off (the default) for files made from others (import, save, export, conversion):
 * they are synced once, at close. */
void wav_writer_set_sync(wav_writer *w, int on);
/* How many times the writer has put the file on the disk before its close. */
int64_t wav_writer_syncs(const wav_writer *w);
int wav_writer_append(wav_writer *w, const float *x, int64_t n);
int64_t wav_writer_frames(const wav_writer *w);
/* Bytes handed to the file so far (WAV: before close adds a pad byte). */
int64_t wav_writer_bytes(const wav_writer *w);
/* WAV: the frames the header says so far (it gets the length every 30 s, so a file cut
 * short by a crash still opens); FLAC: the frames written (its blocks say their length). */
int64_t wav_writer_patched(const wav_writer *w);
/* WAV: the frames known to be on the disk (with sync, the last fsync; 0 before the first). */
int64_t wav_writer_synced(const wav_writer *w);
/* Drops everything after the first `frames` frames (no-op if not shorter).
 * FLAC keeps whole blocks: the length is rounded up to FLAC_BLOCK frames,
 * and after a cut the file can only be closed. */
int wav_writer_truncate(wav_writer *w, int64_t frames);
/* Patches the header (WAV: and pads an odd-sized data chunk) and frees w
 * (also on error). */
int wav_writer_close(wav_writer *w);

/* A WAV whose writer did not close it (the program or the computer stopped while recording): the
 * header is made to say the audio that is there, and a frame cut short is dropped (fsynced).
 * *frames: the frames in it; *cut: 1 if it had to be repaired, 0 if it was whole. Only a header as
 * this program writes it (44 bytes, PCM 16/24 bit) is touched: anything else TC_E_FORMAT. */
int wav_repair(const char *path, int64_t *frames, int *cut);

/* One-shot PCM16 mono WAV write. */
int wav_write(const char *path, const float *x, int64_t n, int sample_rate);

/* The integer a sample is stored as at 16 or 24 bits: x at full scale,
 * rounded to the nearest step (ties to even) and clipped (NaN: the lowest). */
int32_t wav_sample(float x, int bits);

#endif
