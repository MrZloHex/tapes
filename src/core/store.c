#include "store.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "flac.h"
#include "m4a.h"
#include "mp3.h"
#include "oggopus.h"
#include "tcfile.h"

#define CHUNK 65536

static int stopped(const store_opts *o) { return o && o->stop && o->stop(o->ud); }

/* The WAV as it is to be stored: mono PCM of 16 or 24 bit. */
static int open_wav(const char *wav, wav_reader **r, wav_info *info)
{
    int rc = wav_reader_open(wav, r, info);
    if (rc == TC_OK && (info->format != AF_WAV || info->channels != 1 || (info->bits != 16 && info->bits != 24))) {
        wav_reader_close(*r);
        rc = TC_E_FORMAT;
    }
    return rc;
}

/* ---- encoders: the WAV through a writer ---- */

typedef struct {
    void *w;
    int (*append)(void *w, const float *x, int64_t n);
    int (*close)(void *w);
} sink;

static int flac_append(void *w, const float *x, int64_t n) { return flac_writer_append(w, x, n); }
static int flac_close(void *w) { return flac_writer_close(w); }
static int mp3_append(void *w, const float *x, int64_t n) { return mp3_writer_append(w, x, n); }
static int mp3_close(void *w) { return mp3_writer_close(w); }
static int opus_append(void *w, const float *x, int64_t n) { return oggopus_writer_append(w, x, n); }
static int opus_close(void *w) { return oggopus_writer_close(w); }
#ifdef TAPES_WITH_AAC
static int m4a_append(void *w, const float *x, int64_t n) { return m4a_writer_append(w, x, n); }
static int m4a_close(void *w) { return m4a_writer_close(w); }
#endif

static int encode(const char *wav, const char *out, const store_opts *o)
{
    const store_codec *c = store_codec_of(o->format);
    int value = store_value(c, o->value);
    wav_reader *r;
    wav_info in;
    int rc = open_wav(wav, &r, &in);
    if (rc != TC_OK) return rc;
    sink k = { NULL, NULL, NULL };
    if (o->format == AF_FLAC) {
        flac_writer *w = NULL;
        rc = flac_writer_open_level(out, in.sample_rate, in.bits, value, &w);
        k = (sink){ w, flac_append, flac_close };
    } else if (o->format == AF_MP3) {
        mp3_writer *w = NULL;
        rc = mp3_writer_open(out, in.sample_rate, value, &w);
        k = (sink){ w, mp3_append, mp3_close };
    } else if (o->format == AF_OPUS) {
        oggopus_writer *w = NULL;
        rc = oggopus_writer_open(out, in.sample_rate, value, &w);
        k = (sink){ w, opus_append, opus_close };
#ifdef TAPES_WITH_AAC
    } else if (o->format == AF_M4A) {
        m4a_writer *w = NULL;
        rc = m4a_writer_open(out, in.sample_rate, value, &w);
        k = (sink){ w, m4a_append, m4a_close };
#endif
    } else {
        rc = TC_E_ARG;
    }
    float *x = rc == TC_OK ? malloc(CHUNK * sizeof *x) : NULL;
    if (rc == TC_OK && !x) rc = TC_E_NOMEM;
    int64_t got = 0;
    while (rc == TC_OK && (got = wav_reader_read(r, x, CHUNK)) > 0) {
        rc = k.append(k.w, x, got);
        if (rc == TC_OK && stopped(o)) rc = STORE_STOPPED;
    }
    if (rc == TC_OK && got < 0) rc = (int)got;
    if (k.w) {
        int rc2 = k.close(k.w);
        if (rc == TC_OK) rc = rc2;
    }
    free(x);
    wav_reader_close(r);
    return rc;
}

/* ---- the formats ---- */

static const store_codec CODECS[] = {
    { AF_WAV, "wav", "WAV", ".wav", "as recorded", 1, 0, NULL, NULL, NULL, 0, 0, { 0 }, { NULL }, NULL },
    { AF_FLAC, "flac", "FLAC", ".flac", "smaller, the same sound", 1, 0, "Compression", "save_flac_level", NULL,
      3, 5, { 1, 5, 8 }, { "Fast", "Normal", "Smallest" }, encode },
    { AF_MP3, "mp3", "MP3", ".mp3", "small, plays anywhere", 0, MP3_FRAME, "Bitrate", "save_mp3_kbps", "kbps",
      4, 128, { 64, 96, 128, 192 }, { "64", "96", "128", "192" }, encode },
    { AF_OPUS, "opus", "Opus", ".opus", "smallest", 0, 960, "Bitrate", "save_opus_kbps", "kbps",
      5, 48, { 24, 32, 48, 64, 96 }, { "24", "32", "48", "64", "96" }, encode },
#ifdef TAPES_WITH_AAC
    { AF_M4A, "m4a", "M4A", ".m4a", "small, for Apple devices", 0, M4A_FRAME, "Bitrate", "save_m4a_kbps", "kbps",
      4, 96, { 48, 64, 96, 128 }, { "48", "64", "96", "128" }, encode },
#endif
};
#define N_CODECS ((int)(sizeof CODECS / sizeof *CODECS))

int store_count(void) { return N_CODECS; }

const store_codec *store_codec_at(int i) { return i >= 0 && i < N_CODECS ? &CODECS[i] : NULL; }

const store_codec *store_codec_of(int format)
{
    for (int i = 0; i < N_CODECS; i++)
        if (CODECS[i].format == format) return &CODECS[i];
    return NULL;
}

const store_codec *store_codec_by_id(const char *id)
{
    for (int i = 0; id && i < N_CODECS; i++)
        if (!strcmp(CODECS[i].id, id)) return &CODECS[i];
    return NULL;
}

int store_takes(int format, int rate, int bits)
{
    const store_codec *c = store_codec_of(format);
    if (!c) return 0;
    if (!c->encode) return 1;
    if (bits != 16 && bits != 24) return 0;
    switch (format) {
    case AF_MP3: return rate == 32000 || rate == 44100 || rate == 48000;
    case AF_OPUS: return rate == OPUS_RATE;
#ifdef TAPES_WITH_AAC
    case AF_M4A: return m4a_takes(rate);
#endif
    default: return rate > 0;
    }
}

int store_beside(const char *original, int format, char *out, size_t cap)
{
    const store_codec *c = store_codec_of(format);
    if (!original || !out || !cap || !c || c->lossless) return 0;
    const char *dot = strrchr(original, '.'), *sep = strrchr(original, '/');
    const char *bs = strrchr(original, '\\');
    if (bs && (!sep || bs > sep)) sep = bs;
    size_t stem = dot && (!sep || dot > sep) ? (size_t)(dot - original) : strlen(original);
#if defined(_WIN32) || defined(__APPLE__)
    /* the same extension in other letters is the same file where names ignore case */
    const char *e1 = original + stem, *e2 = c->ext;
    while (*e1 && *e2 && tolower((unsigned char)*e1) == tolower((unsigned char)*e2)) e1++, e2++;
    if (!*e1 && !*e2) return 0;
#else
    if (!strcmp(original + stem, c->ext)) return 0;
#endif
    int k = snprintf(out, cap, "%.*s%s", (int)stem, original, c->ext);
    return k > 0 && (size_t)k < cap;
}

int store_value_index(const store_codec *c, int value)
{
    if (!c || !c->n) return -1;
    int d = 0;
    for (int i = 0; i < c->n; i++) {
        if (c->values[i] == value) return i;
        if (c->values[i] == c->def) d = i;
    }
    return d;
}

int store_value(const store_codec *c, int value)
{
    int i = store_value_index(c, value);
    return i < 0 ? 0 : c->values[i];
}

void store_describe(int format, int value, char *out, size_t cap)
{
    const store_codec *c = store_codec_of(format);
    if (!out || !cap) return;
    if (!c) {
        out[0] = 0;
        return;
    }
    int i = store_value_index(c, value);
    if (i < 0) snprintf(out, cap, "%s", c->name);
    else snprintf(out, cap, "%s \xC2\xB7 %s%s%s", c->name, c->labels[i], c->unit ? " " : "", c->unit ? c->unit : "");
}

/* FLAC's size as a share of the WAV's, at levels 1, 5 and 8, 16 and 24 bit:
 * measured on speech at -6 dBFS peak over tape hiss at -45 dBFS (the hiss
 * decides most of it, so the level changes little; 24 bit keeps more hiss). */
static double flac_share(int level, int bits)
{
    static const int lv[3] = { 1, 5, 8 };
    static const double share[3][2] = { { 0.609, 0.739 }, { 0.601, 0.734 }, { 0.601, 0.734 } };
    int i = 1;
    for (int k = 0; k < 3; k++)
        if (lv[k] == level) i = k;
    return share[i][bits == 16 ? 0 : 1];
}

int64_t store_estimate(int format, int value, int64_t frames, int rate, int bits)
{
    const store_codec *c = store_codec_of(format);
    if (!c || frames < 0 || rate <= 0) return 0;
    int v = store_value(c, value), bytes = bits == 16 ? 2 : bits == 32 ? 4 : 3;
    double secs = (double)frames / rate;
    switch (format) {
    case AF_WAV: return 44 + frames * bytes;
    case AF_FLAC: return (int64_t)(frames * bytes * flac_share(v, bits)) + 8192;
    case AF_MP3: return (int64_t)(secs * v * 125) + 4 * MP3_FRAME;
    case AF_OPUS: return (int64_t)(secs * v * 125 * 1.01) + 4096;     /* Ogg pages: about 1 % */
    case AF_M4A: return (int64_t)(secs * v * 125) + frames / M4A_FRAME * 4 + 4096;  /* + 4 bytes an access unit */
    default: return 0;
    }
}

/* ---- the checks ---- */

/* A lossless copy against the WAV: the same rate, depth, length and samples. */
static int same_as(const char *wav, const char *copy, const store_opts *o)
{
    wav_reader *r = NULL, *c = NULL;
    wav_info in, out;
    int rc = open_wav(wav, &r, &in);
    if (rc != TC_OK) return rc;
    rc = wav_reader_open(copy, &c, &out);
    if (rc == TC_OK && (out.format != o->format || out.bits != in.bits || out.channels != 1 ||
                        out.sample_rate != in.sample_rate || out.frames != in.frames))
        rc = STORE_MISMATCH;
    float *x = rc == TC_OK ? malloc(2 * CHUNK * sizeof *x) : NULL, *y = x ? x + CHUNK : NULL;
    if (rc == TC_OK && !x) rc = TC_E_NOMEM;
    for (int64_t at = 0; rc == TC_OK && at < in.frames; at += CHUNK) {
        int64_t k = in.frames - at < CHUNK ? in.frames - at : CHUNK;
        if (wav_reader_read(r, x, k) != k) rc = TC_E_IO;
        else if (wav_reader_read(c, y, k) != k || memcmp(x, y, (size_t)k * sizeof *x)) rc = STORE_MISMATCH;
        else if (stopped(o)) rc = STORE_STOPPED;
    }
    free(x);
    wav_reader_close(c);
    wav_reader_close(r);
    return rc;
}

/* 2nd-order Butterworth low-pass (RBJ cookbook), for the level check. */
typedef struct { double b0, b1, b2, a1, a2, z1, z2; } lowpass;

static void lowpass_init(lowpass *f, double hz, int rate)
{
    double w = 2 * 3.14159265358979323846 * hz / rate, cw = cos(w), al = sin(w) / (2 * 0.7071067811865476);
    double a0 = 1 + al;
    f->b0 = f->b2 = (1 - cw) / 2 / a0;
    f->b1 = (1 - cw) / a0;
    f->a1 = -2 * cw / a0;
    f->a2 = (1 - al) / a0;
    f->z1 = f->z2 = 0;
}

/* Adds the squares of x low-passed; 0 if a sample is not a number. */
static int add_level(lowpass *f, const float *x, int64_t n, double *sum)
{
    for (int64_t i = 0; i < n; i++) {
        if (!isfinite(x[i])) return 0;
        double y = f->b0 * x[i] + f->z1;
        f->z1 = f->b1 * x[i] - f->a1 * y + f->z2;
        f->z2 = f->b2 * x[i] - f->a2 * y;
        *sum += y * y;
    }
    return 1;
}

int store_check(const char *wav, const char *copy, const store_opts *o)
{
    const store_codec *k = o ? store_codec_of(o->format) : NULL;
    if (!wav || !copy || !k) return TC_E_ARG;
    wav_reader *r = NULL, *c = NULL;
    wav_info in, out;
    int rc = open_wav(wav, &r, &in);
    if (rc != TC_OK) return rc;
    rc = wav_reader_open(copy, &c, &out);
    if (rc != TC_OK) rc = STORE_MISMATCH;                   /* it does not even open */
    else if (out.format != o->format || out.sample_rate != in.sample_rate ||
             llabs(out.frames - in.frames) > k->slack)
        rc = STORE_MISMATCH;
    float *x = rc == TC_OK ? malloc(CHUNK * sizeof *x) : NULL;
    if (rc == TC_OK && !x) rc = TC_E_NOMEM;
    double sw = 0, sc = 0;
    lowpass fw, fc;
    lowpass_init(&fw, 4000, in.sample_rate);
    fc = fw;
    for (int64_t at = 0; rc == TC_OK && at < in.frames; at += CHUNK) {
        int64_t n = in.frames - at < CHUNK ? in.frames - at : CHUNK;
        if (wav_reader_read(r, x, n) != n) rc = TC_E_IO;
        else add_level(&fw, x, n, &sw);
        if (stopped(o)) rc = STORE_STOPPED;
    }
    for (int64_t at = 0; rc == TC_OK && at < out.frames; at += CHUNK) {
        int64_t n = out.frames - at < CHUNK ? out.frames - at : CHUNK;
        if (wav_reader_read(c, x, n) != n || !add_level(&fc, x, n, &sc)) rc = STORE_MISMATCH;
        if (rc == TC_OK && stopped(o)) rc = STORE_STOPPED;
    }
    if (rc == TC_OK) {
        double lw = in.frames ? sqrt(sw / (double)in.frames) : 0, lc = out.frames ? sqrt(sc / (double)out.frames) : 0;
        if (lw < 1e-5) rc = lc < 1e-4 ? TC_OK : STORE_MISMATCH;
        else if (lc <= 0 || fabs(20 * log10(lc / lw)) > STORE_LEVEL_DB) rc = STORE_MISMATCH;
    }
    free(x);
    if (c) wav_reader_close(c);
    wav_reader_close(r);
    return rc;
}

int store_original(const char *wav, const char *dst, const store_opts *o)
{
    const store_codec *c = o ? store_codec_of(o->format) : NULL;
    if (!wav || !dst || !c || !c->encode) return TC_E_ARG;
    size_t n = strlen(dst) + 6;
    char *tmp = malloc(n);
    if (!tmp) return TC_E_NOMEM;
    snprintf(tmp, n, "%s.part", dst);
    int rc = c->encode(wav, tmp, o);
    if (rc == TC_OK) rc = c->lossless ? same_as(wav, tmp, o) : store_check(wav, tmp, o);
    if (rc == TC_OK && tc_rename(tmp, dst) != 0) rc = TC_E_IO;
    if (rc == TC_OK) tc_fsync_parent(dst);         /* its name on the disk before the library names it */
    if (rc != TC_OK && tc_path_kind(tmp) == TC_PATH_FILE) tc_remove(tmp);   /* only what was made here */
    free(tmp);
    return rc;
}
