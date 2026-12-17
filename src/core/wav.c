#include "wav.h"

#include "tcfile.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define SEEK64(f, off, wh) _fseeki64((f), (off), (wh))
#define TELL64(f) _ftelli64(f)
#else
#define SEEK64(f, off, wh) fseeko((f), (off), (wh))
#define TELL64(f) ((int64_t)ftello(f))
#endif

#define CHUNK_FRAMES 4096
#define MAX_CHANNELS 8

static unsigned rd16(const uint8_t *p) { return p[0] | (p[1] << 8); }
static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static void wr16(uint8_t *p, unsigned v) { p[0] = v & 255; p[1] = (v >> 8) & 255; }
static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = v & 255; p[1] = (v >> 8) & 255; p[2] = (v >> 16) & 255; p[3] = (v >> 24) & 255;
}

/* ---- reader ---- */

struct wav_reader {
    FILE *f;
    wav_info info;
    int is_float;
    int bytes_per_frame;
    int64_t data_off;
    int64_t pos;
    uint8_t buf[CHUNK_FRAMES * MAX_CHANNELS * 4];
};

/* Parses the RIFF header up to the start of the data chunk. */
static int parse_header(wav_reader *r)
{
    uint8_t h[12], c[8], fmt[40];
    int have_fmt = 0;
    FILE *f = r->f;

    if (SEEK64(f, 0, SEEK_END) != 0) return TC_E_IO;
    int64_t file_size = TELL64(f);
    if (file_size < 0 || SEEK64(f, 0, SEEK_SET) != 0) return TC_E_IO;

    if (fread(h, 1, 12, f) != 12 || memcmp(h, "RIFF", 4) || memcmp(h + 8, "WAVE", 4))
        return TC_E_FORMAT;

    for (;;) {
        if (fread(c, 1, 8, f) != 8) return TC_E_FORMAT;
        uint32_t size = rd32(c + 4);
        int64_t body = TELL64(f);

        if (!memcmp(c, "fmt ", 4)) {
            if (size < 16) return TC_E_FORMAT;
            size_t want = size < sizeof fmt ? size : sizeof fmt;
            memset(fmt, 0, sizeof fmt);
            if (fread(fmt, 1, want, f) != want) return TC_E_FORMAT;
            unsigned tag = rd16(fmt);
            if (tag == 0xFFFE && size >= 40) tag = rd16(fmt + 24);
            r->info.channels = (int)rd16(fmt + 2);
            r->info.sample_rate = (int)rd32(fmt + 4);
            r->info.bits = (int)rd16(fmt + 14);
            r->is_float = (tag == 3);
            int ok = (tag == 1 && (r->info.bits == 16 || r->info.bits == 24)) ||
                     (tag == 3 && r->info.bits == 32);
            if (!ok) return TC_E_FORMAT;
            if (r->info.channels < 1 || r->info.channels > MAX_CHANNELS || r->info.sample_rate <= 0)
                return TC_E_FORMAT;
            r->bytes_per_frame = r->info.channels * (r->info.bits / 8);
            have_fmt = 1;
        } else if (!memcmp(c, "data", 4)) {
            if (!have_fmt) return TC_E_FORMAT;
            int64_t avail = file_size - body;
            int64_t dsz = size;
            /* 0 or oversize means an unpatched header (interrupted recording). */
            if (dsz == 0 || dsz > avail) dsz = avail;
            r->data_off = body;
            r->info.frames = dsz / r->bytes_per_frame;
            return SEEK64(f, body, SEEK_SET) == 0 ? TC_OK : TC_E_IO;
        }
        if (SEEK64(f, body + (int64_t)size + (size & 1), SEEK_SET) != 0) return TC_E_IO;
    }
}

int wav_reader_open(const char *path, wav_reader **out, wav_info *info)
{
    if (!path || !out) return TC_E_ARG;
    wav_reader *r = calloc(1, sizeof *r);
    if (!r) return TC_E_NOMEM;
    r->f = tc_fopen(path, "rb");
    if (!r->f) { free(r); return TC_E_IO; }
    int rc = parse_header(r);
    if (rc != TC_OK) { fclose(r->f); free(r); return rc; }
    if (info) *info = r->info;
    *out = r;
    return TC_OK;
}

int wav_reader_seek(wav_reader *r, int64_t frame)
{
    if (!r || frame < 0 || frame > r->info.frames) return TC_E_ARG;
    if (SEEK64(r->f, r->data_off + frame * r->bytes_per_frame, SEEK_SET) != 0) return TC_E_IO;
    r->pos = frame;
    return TC_OK;
}

/* Decodes one interleaved frame to a mono float. */
static float decode_frame(const wav_reader *r, const uint8_t *p)
{
    int ch = r->info.channels;
    double sum = 0;
    for (int c = 0; c < ch; c++) {
        if (r->info.bits == 16) {
            sum += (int16_t)rd16(p) / 32768.0;
            p += 2;
        } else if (r->info.bits == 24) {
            int32_t v = (int32_t)(((uint32_t)p[0] << 8) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 24));
            sum += (v >> 8) / 8388608.0;
            p += 3;
        } else {
            uint32_t u = rd32(p);
            float v;
            memcpy(&v, &u, 4);
            sum += v;
            p += 4;
        }
    }
    return (float)(sum / ch);
}

int64_t wav_reader_read(wav_reader *r, float *out, int64_t n)
{
    if (!r || !out || n < 0) return TC_E_ARG;
    if (n > r->info.frames - r->pos) n = r->info.frames - r->pos;
    int64_t done = 0;
    while (done < n) {
        int64_t k = n - done < CHUNK_FRAMES ? n - done : CHUNK_FRAMES;
        if (fread(r->buf, r->bytes_per_frame, (size_t)k, r->f) != (size_t)k) return TC_E_IO;
        for (int64_t i = 0; i < k; i++)
            out[done + i] = decode_frame(r, r->buf + i * r->bytes_per_frame);
        done += k;
    }
    r->pos += done;
    return done;
}

void wav_reader_close(wav_reader *r)
{
    if (!r) return;
    fclose(r->f);
    free(r);
}

int wav_read_range(const char *path, int64_t a, int64_t b,
                   float **data, int64_t *frames, int *sample_rate)
{
    wav_reader *r;
    wav_info info;
    if (!data || !frames || a < 0 || b < a) return TC_E_ARG;
    int rc = wav_reader_open(path, &r, &info);
    if (rc != TC_OK) return rc;
    if (b > info.frames) b = info.frames;
    if (a > b) a = b;
    int64_t n = b - a;
    float *buf = malloc((size_t)(n > 0 ? n : 1) * sizeof(float));
    if (!buf) { wav_reader_close(r); return TC_E_NOMEM; }
    rc = wav_reader_seek(r, a);
    if (rc == TC_OK) {
        int64_t got = wav_reader_read(r, buf, n);
        rc = got < 0 ? (int)got : (got == n ? TC_OK : TC_E_IO);
    }
    wav_reader_close(r);
    if (rc != TC_OK) { free(buf); return rc; }
    *data = buf;
    *frames = n;
    if (sample_rate) *sample_rate = info.sample_rate;
    return TC_OK;
}

int wav_read(const char *path, float **data, int64_t *frames, int *sample_rate)
{
    return wav_read_range(path, 0, INT64_MAX, data, frames, sample_rate);
}

/* ---- writer ---- */

struct wav_writer {
    FILE *f;
    int sample_rate;
    int bytes;            /* per frame (mono): 2 or 3 */
    int64_t frames;
    int64_t synced;       /* frames known to be on the disk */
    int failed;
};

/* RIFF size: the header after "RIFF....", the data and its pad byte. */
static void header_bytes(uint8_t h[44], int sample_rate, int bytes, uint32_t data_bytes)
{
    memcpy(h, "RIFF", 4);
    wr32(h + 4, 36 + data_bytes + (data_bytes & 1));
    memcpy(h + 8, "WAVEfmt ", 8);
    wr32(h + 16, 16);
    wr16(h + 20, 1);                      /* PCM */
    wr16(h + 22, 1);                      /* mono */
    wr32(h + 24, (uint32_t)sample_rate);
    wr32(h + 28, (uint32_t)sample_rate * (uint32_t)bytes);
    wr16(h + 32, (unsigned)bytes);
    wr16(h + 34, 8u * (unsigned)bytes);
    memcpy(h + 36, "data", 4);
    wr32(h + 40, data_bytes);
}

int wav_writer_open_bits(const char *path, int sample_rate, int bits, wav_writer **out)
{
    uint8_t h[44];
    if (!path || !out || sample_rate <= 0 || (bits != 16 && bits != 24)) return TC_E_ARG;
    wav_writer *w = calloc(1, sizeof *w);
    if (!w) return TC_E_NOMEM;
    w->f = tc_fopen(path, "wb");
    if (!w->f) { free(w); return TC_E_IO; }
    w->sample_rate = sample_rate;
    w->bytes = bits / 8;
    header_bytes(h, sample_rate, w->bytes, 0);
    if (fwrite(h, 1, 44, w->f) != 44) { fclose(w->f); free(w); return TC_E_IO; }
    *out = w;
    return TC_OK;
}

int wav_writer_open(const char *path, int sample_rate, wav_writer **out)
{
    return wav_writer_open_bits(path, sample_rate, 16, out);
}

/* One sample to little-endian PCM of `bytes` bytes, rounded to the nearest step
 * (ties to even) and clipped to full scale. */
static void put_sample(uint8_t *p, float x, int bytes)
{
    if (bytes == 2) {
        float v = x * 32768.0f;
        if (!(v > -32768.0f)) v = -32768.0f;    /* also catches NaN */
        if (v > 32767.0f) v = 32767.0f;
        wr16(p, (unsigned)(int16_t)lrintf(v) & 0xFFFF);
    } else {
        float v = x * 8388608.0f;               /* exact: a power of two */
        if (!(v > -8388608.0f)) v = -8388608.0f;
        if (v > 8388607.0f) v = 8388607.0f;
        uint32_t u = (uint32_t)(int32_t)lrintf(v);
        p[0] = u & 255; p[1] = (u >> 8) & 255; p[2] = (u >> 16) & 255;
    }
}

int wav_writer_append(wav_writer *w, const float *x, int64_t n)
{
    uint8_t buf[CHUNK_FRAMES * 3];
    if (!w || (n > 0 && !x) || n < 0) return TC_E_ARG;
    int b = w->bytes;
    if ((w->frames + n) * b + 1 > 0xFFFFFFFFLL - 36) return TC_E_ARG; /* RIFF size limit */
    for (int64_t done = 0; done < n;) {
        int64_t k = n - done < CHUNK_FRAMES ? n - done : CHUNK_FRAMES;
        for (int64_t i = 0; i < k; i++) put_sample(buf + b * i, x[done + i], b);
        if (fwrite(buf, (size_t)b, (size_t)k, w->f) != (size_t)k) { w->failed = 1; return TC_E_IO; }
        done += k;
    }
    w->frames += n;
    if (w->frames - w->synced >= 2 * (int64_t)w->sample_rate) {
        if (tc_fsync(w->f) != 0) { w->failed = 1; return TC_E_IO; }
        w->synced = w->frames;
    }
    return TC_OK;
}

int64_t wav_writer_frames(const wav_writer *w) { return w ? w->frames : 0; }

int wav_writer_truncate(wav_writer *w, int64_t frames)
{
    if (!w || frames < 0) return TC_E_ARG;
    if (frames >= w->frames) return TC_OK;
    if (tc_ftruncate(w->f, 44 + frames * w->bytes) != 0 || SEEK64(w->f, 0, SEEK_END) != 0) {
        w->failed = 1;
        return TC_E_IO;
    }
    w->frames = w->synced = frames;
    return TC_OK;
}

int wav_writer_close(wav_writer *w)
{
    uint8_t h[44];
    if (!w) return TC_E_ARG;
    int rc = w->failed ? TC_E_IO : TC_OK;
    uint32_t data = (uint32_t)(w->frames * w->bytes);
    /* RIFF chunks are word-aligned: an odd data chunk (24 bit) gets a pad byte */
    if ((data & 1) && (SEEK64(w->f, 0, SEEK_END) != 0 || fputc(0, w->f) == EOF)) rc = TC_E_IO;
    header_bytes(h, w->sample_rate, w->bytes, data);
    if (SEEK64(w->f, 0, SEEK_SET) != 0 || fwrite(h, 1, 44, w->f) != 44) rc = TC_E_IO;
    if (fclose(w->f) != 0) rc = TC_E_IO;
    free(w);
    return rc;
}

int wav_write(const char *path, const float *x, int64_t n, int sample_rate)
{
    wav_writer *w;
    int rc = wav_writer_open(path, sample_rate, &w);
    if (rc != TC_OK) return rc;
    rc = wav_writer_append(w, x, n);
    int rc2 = wav_writer_close(w);
    return rc != TC_OK ? rc : rc2;
}
