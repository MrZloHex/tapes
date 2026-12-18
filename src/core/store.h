/* Storing a side's original in another format when it is saved: the waiting
 * WAV is encoded to a temporary name and checked, and only then gets its name.
 * The WAV is never touched: the caller removes it once the library points at
 * the new file (or keeps it, with the new file beside it).
 *
 * The check: a lossless file is read back and compared with the WAV sample
 * for sample. A lossy one (MP3, Opus, M4A) is decoded in full and must have no
 * error, the WAV's sample rate, the WAV's length give or take one codec frame
 * (store_codec.slack), no sample that is not a number, and the WAV's level
 * within STORE_LEVEL_DB. The level is the RMS over the whole file of both
 * after the same low-pass at 4 kHz (where speech is), so a codec leaving out
 * the faint hiss above that is not taken for a failure; when the WAV is
 * silent (below -100 dBFS) the copy must be too (below -80 dBFS).
 *
 * Each format is one entry of a table (store.c): what it is called, its file
 * extension, its one setting with the values offered, and its encoder. M4A is
 * in the table only in a build with AAC (TAPES_WITH_AAC). */
#ifndef TC_STORE_H
#define TC_STORE_H

#include <stddef.h>
#include <stdint.h>

#include "wav.h"

#define STORE_MISMATCH 1            /* the copy failed the check */
#define STORE_STOPPED 2             /* stop() said so */
#define STORE_MAX_VALUES 8
#define STORE_LEVEL_DB 1.0

typedef struct {
    int format;                     /* AF_* */
    int value;                      /* the format's setting (FLAC level, kbps); 0: its default */
    int (*stop)(void *ud);          /* optional: non-zero ends the work (STORE_STOPPED) */
    void *ud;
} store_opts;

typedef struct {
    int format;                     /* AF_* */
    const char *id;                 /* in the settings file: "mp3" */
    const char *name;               /* shown: "MP3" */
    const char *ext;                /* ".mp3" */
    const char *info;               /* a few words beside the name in a list */
    int lossless;                   /* read back and compared sample for sample; else checked */
    int slack;                      /* lossy: frames the length may differ by */
    /* its one setting (setting NULL: none) */
    const char *setting;            /* "Compression", "Bitrate" */
    const char *key;                /* in the settings file: "save_mp3_kbps" */
    const char *unit;               /* after a value where it is shown ("kbps"), NULL: none */
    int n, def;                     /* values offered; the default value */
    int values[STORE_MAX_VALUES];
    const char *labels[STORE_MAX_VALUES];
    /* wav (mono 16/24-bit PCM) to out; TC_OK or TC_E_*; NULL: WAV, nothing to make */
    int (*encode)(const char *wav, const char *out, const store_opts *o);
} store_codec;

int store_count(void);
const store_codec *store_codec_at(int i);           /* in the order they are offered */
const store_codec *store_codec_of(int format);      /* NULL: no such format */
const store_codec *store_codec_by_id(const char *id);

/* value if c offers it, else c's default (0 without a setting). */
int store_value(const store_codec *c, int value);
int store_value_index(const store_codec *c, int value);    /* of store_value() */

/* "MP3 · 128 kbps", "FLAC · Normal", "WAV" ("" for an unknown format). */
void store_describe(int format, int value, char *out, size_t cap);

/* 1 if a mono WAV of rate and bits can be stored in the format: 16 or 24 bit,
 * and MP3 at 32, 44.1 or 48 kHz, Opus at 48 kHz, M4A at the AAC rates from 8
 * to 96 kHz (m4a_takes) (WAV: anything; a format not in this build: nothing). */
int store_takes(int format, int rate, int bits);

/* About how many bytes a side of frames at rate, captured at bits, takes in
 * the format at that setting (FLAC: by sizes measured on speech over tape
 * hiss). */
int64_t store_estimate(int format, int value, int64_t frames, int rate, int bits);

/* wav as o->format (with o->value) at dst (dst.part while it is made and
 * checked). TC_OK; STORE_MISMATCH; STORE_STOPPED; TC_E_FORMAT if wav cannot
 * be stored so (not mono 16/24-bit PCM, or a rate the format does not take);
 * TC_E_ARG for WAV or an unknown format; TC_E_* otherwise. On failure nothing
 * is left at dst or dst.part. */
int store_original(const char *wav, const char *dst, const store_opts *o);

/* The check above, of a lossy copy against the WAV it was made from. */
int store_check(const char *wav, const char *copy, const store_opts *o);

/* Where a lossy copy kept beside an original goes (the full-quality copy
 * kept): "x-original.wav" and AF_MP3 give "x-original.mp3". 0 if the format is
 * not lossy, or the name would be the original's own or too long; whether the
 * file is there is for the caller to see. */
int store_beside(const char *original, int format, char *out, size_t cap);

#endif
