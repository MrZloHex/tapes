#include "wav.h"

#include "flac.h"
#ifdef TAPES_WITH_AAC
#include "m4a.h"
#endif
#include "mp3.h"
#include "oggopus.h"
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
#define WAV_FLOAT_MAX 1000.0f           /* a float sample beyond this (+60 dBFS) is held there */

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
    flac_reader *fl;                    /* a FLAC, MP3, Opus or M4A file: everything goes there */
    mp3_reader *mp;
    oggopus_reader *op;
#ifdef TAPES_WITH_AAC
    m4a_reader *m4;
#endif
    wav_info info;
    int is_float;
    int bytes_per_frame;
    int64_t data_off;
    int64_t pos;
    uint8_t buf[CHUNK_FRAMES * MAX_CHANNELS * 4];
};

/* 1 if what starts at `at` is RIFF chunks running exactly to the end of the
 * file (a real file's metadata after its data), 0 if not (raw audio left by an
 * interrupted recording). A chunk: four printable bytes, then its size. */
static int chunks_to_end(FILE *f, int64_t at, int64_t file_size)
{
    int n = 0;
    while (at < file_size) {
        uint8_t c[8];
        if (file_size - at < 8 || SEEK64(f, at, SEEK_SET) != 0 || fread(c, 1, 8, f) != 8) return 0;
        for (int i = 0; i < 4; i++)
            if (c[i] < 0x20 || c[i] > 0x7E) return 0;
        uint32_t size = rd32(c + 4);
        at += 8 + (int64_t)size + (size & 1);
        if (++n > 64) return 0;
    }
    /* the last chunk may leave out its pad byte */
    return at == file_size || at == file_size + 1;
}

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
            r->info.format = AF_WAV;
            have_fmt = 1;
        } else if (!memcmp(c, "data", 4)) {
            if (!have_fmt) return TC_E_FORMAT;
            int64_t avail = file_size - body;
            int64_t dsz = size;
            /* oversize, or 0, means a header never patched (an interrupted
             * recording): the data runs to the end. Unless a chunk follows the
             * empty one: then it really is empty. */
            if (dsz == 0 && avail > 0) {
                if (!chunks_to_end(f, body, file_size)) dsz = avail;
            } else if (dsz > avail) {
                dsz = avail;
            } else if (dsz < avail && body == 44) {
                /* a header as this app writes it, patched every 30 s while
                 * recording: after a crash more audio follows than it says.
                 * Unless a chunk comes after the data, that is the rest. */
                int64_t after = body + dsz + (dsz & 1);
                if (avail - dsz - (dsz & 1) >= r->bytes_per_frame && !chunks_to_end(f, after, file_size)) dsz = avail;
            }
            r->data_off = body;
            r->info.frames = dsz / r->bytes_per_frame;
            return SEEK64(f, body, SEEK_SET) == 0 ? TC_OK : TC_E_IO;
        }
        if (SEEK64(f, body + (int64_t)size + (size & 1), SEEK_SET) != 0) return TC_E_IO;
    }
}

/* What the first n (4 to 8) bytes say the file is (AF_WAV: anything else, for
 * parse_header). An MP4 file starts with its ftyp box: a size, then "ftyp". */
static int sniff(const unsigned char *m, size_t n)
{
    if (!memcmp(m, "fLaC", 4)) return AF_FLAC;
    if (!memcmp(m, "OggS", 4)) return AF_OPUS;
    if (!memcmp(m, "ID3", 3) || (m[0] == 0xFF && (m[1] & 0xE0) == 0xE0)) return AF_MP3;
    if (n >= 8 && memcmp(m, "RIFF", 4) && !memcmp(m + 4, "ftyp", 4)) return AF_M4A;
    return AF_WAV;
}

/* sniff for an open file whose first n bytes are m: an ID3v2 tag is put before FLAC too, by
 * some taggers; what follows the tag says which. *flac_at: where "fLaC" is (libFLAC skips
 * the tag itself). The file position is left as it was. */
static int sniff_file(FILE *f, const unsigned char *m, size_t n, int64_t *flac_at)
{
    *flac_at = 0;
    int kind = sniff(m, n);
    if (kind != AF_MP3 || memcmp(m, "ID3", 3)) return kind;
    int64_t was = TELL64(f);
    unsigned char h[10], fl[4];
    if (was >= 0 && SEEK64(f, 0, SEEK_SET) == 0 && fread(h, 1, 10, f) == 10 &&
        !((h[6] | h[7] | h[8] | h[9]) & 0x80)) {
        /* the size is syncsafe (7 bits a byte), without the header. A footer (flag 0x10) is not
         * looked past: libFLAC, which skips the tag itself, does not either */
        int64_t end = 10 + ((int64_t)h[6] << 21 | (int64_t)h[7] << 14 | (int64_t)h[8] << 7 | h[9]);
        if (SEEK64(f, end, SEEK_SET) == 0 && fread(fl, 1, 4, f) == 4 && !memcmp(fl, "fLaC", 4)) {
            kind = AF_FLAC;
            *flac_at = end;
        }
    }
    if (was >= 0) SEEK64(f, was, SEEK_SET);
    return kind;
}

int wav_probe(const char *path, wav_info *info)
{
    if (!path || !info) return TC_E_ARG;
    memset(info, 0, sizeof *info);
    FILE *f = tc_fopen(path, "rb");
    if (!f) return TC_E_IO;
    unsigned char m[8];
    size_t got = fread(m, 1, 8, f);
    int64_t flac_at = 0;
    int kind = got >= 4 ? sniff_file(f, m, got, &flac_at) : -1, rc = TC_OK, vbr = 0;
    info->format = kind;
    info->frames = -1;
    if (kind == AF_M4A) {
#ifdef TAPES_WITH_AAC
        rc = m4a_probe(f, info);
#else
        rc = TC_E_NOCODEC;
#endif
    } else if (kind == AF_MP3) {
        info->kbps = mp3_probe_kbps(f, &vbr);
        info->channels = 1;
        if (!info->kbps) rc = TC_E_FORMAT;
    } else if (kind == AF_OPUS) {
        info->kbps = oggopus_probe_kbps(f);
        info->sample_rate = OPUS_RATE;
        info->channels = 1;
    } else if (kind == AF_FLAC) {
        /* STREAMINFO: rate (20 bits), channels - 1 (3), bits - 1 (5) */
        unsigned char si[18];
        if (SEEK64(f, flac_at + 4, SEEK_SET) != 0 || fread(si, 1, sizeof si, f) != sizeof si) rc = TC_E_FORMAT;
        else {
            const unsigned char *b = si + 4;
            info->sample_rate = (int)((uint32_t)b[10] << 12 | (uint32_t)b[11] << 4 | b[12] >> 4);
            info->channels = ((b[12] >> 1) & 7) + 1;
            info->bits = ((b[12] & 1) << 4 | b[13] >> 4) + 1;
        }
    } else if (kind == AF_WAV) {
        wav_reader *r = calloc(1, sizeof *r);
        if (!r) rc = TC_E_NOMEM;
        else {
            r->f = f;
            rc = parse_header(r);
            *info = r->info;
            info->frames = -1;
            free(r);
        }
    } else {
        rc = TC_E_FORMAT;
    }
    fclose(f);
    return rc;
}

int wav_reader_open(const char *path, wav_reader **out, wav_info *info)
{
    if (!path || !out) return TC_E_ARG;
    wav_reader *r = calloc(1, sizeof *r);
    if (!r) return TC_E_NOMEM;
    r->f = tc_fopen(path, "rb");
    if (!r->f) { free(r); return TC_E_IO; }
    unsigned char magic[8];
    size_t got = fread(magic, 1, 8, r->f);
    int64_t flac_at = 0;
    int rc, kind = got >= 4 ? sniff_file(r->f, magic, got, &flac_at) : AF_WAV;
    if (kind != AF_WAV) {
        /* the codec reader takes the file */
        rc = kind == AF_FLAC ? flac_reader_open(r->f, &r->fl, &r->info)
           : kind == AF_MP3  ? mp3_reader_open(r->f, &r->mp, &r->info)
           : kind == AF_OPUS ? oggopus_reader_open(r->f, &r->op, &r->info)
#ifdef TAPES_WITH_AAC
                             : m4a_reader_open(r->f, &r->m4, &r->info);
#else
                             : (fclose(r->f), TC_E_NOCODEC);
#endif
        r->f = NULL;
        if (rc != TC_OK) { free(r); return rc; }
    } else {
        rc = parse_header(r);
        if (rc != TC_OK) { fclose(r->f); free(r); return rc; }
    }
    if (info) *info = r->info;
    *out = r;
    return TC_OK;
}

int wav_reader_seek(wav_reader *r, int64_t frame)
{
    if (!r || frame < 0 || frame > r->info.frames) return TC_E_ARG;
    if (r->fl) return flac_reader_seek(r->fl, frame);
    if (r->mp) return mp3_reader_seek(r->mp, frame);
    if (r->op) return oggopus_reader_seek(r->op, frame);
#ifdef TAPES_WITH_AAC
    if (r->m4) return m4a_reader_seek(r->m4, frame);
#endif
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
            /* NaN or infinity would poison every filter and meter after it: silence. A float
             * file may go over full scale, but not beyond reason (60 dB over) */
            if (!isfinite(v)) v = 0;
            else if (v > WAV_FLOAT_MAX) v = WAV_FLOAT_MAX;
            else if (v < -WAV_FLOAT_MAX) v = -WAV_FLOAT_MAX;
            sum += v;
            p += 4;
        }
    }
    return (float)(sum / ch);
}

int64_t wav_reader_read(wav_reader *r, float *out, int64_t n)
{
    if (!r || !out || n < 0) return TC_E_ARG;
    if (r->fl) return flac_reader_read(r->fl, out, n);
    if (r->mp) return mp3_reader_read(r->mp, out, n);
    if (r->op) return oggopus_reader_read(r->op, out, n);
#ifdef TAPES_WITH_AAC
    if (r->m4) return m4a_reader_read(r->m4, out, n);
#endif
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
    if (r->fl) flac_reader_close(r->fl);
    else if (r->mp) mp3_reader_close(r->mp);
    else if (r->op) oggopus_reader_close(r->op);
#ifdef TAPES_WITH_AAC
    else if (r->m4) m4a_reader_close(r->m4);
#endif
    else fclose(r->f);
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
    flac_writer *fl;      /* a FLAC file: everything goes there */
    int sample_rate;
    int bytes;            /* per frame (mono): 2 or 3 */
    int64_t frames;
    int64_t synced;       /* frames handed to the file (with sync: known to be on the disk) */
    int64_t patched;      /* frames the header says (it is brought up to date now and then) */
    int64_t syncs;        /* fsyncs before the close */
    int sync;             /* fsync every ~2 s (a live recording), not only flush */
    int dir_synced;       /* with sync: the folders it is in were put on the disk (its first sync) */
    char *path;           /* with sync: the file's, for those folders */
    int failed;
};

void wav_writer_set_sync(wav_writer *w, int on)
{
    if (!w) return;
    if (w->fl) flac_writer_set_sync(w->fl, on);
    else w->sync = on != 0;
}

static void header_bytes(uint8_t h[44], int sample_rate, int bytes, uint32_t data_bytes);

/* The folder a live recording is in, and the one above it (a tape's folder may be new): on the disk
 * once, with its first sync, so the file is still found after a power cut. Off the UI thread. */
static void sync_dirs(wav_writer *w)
{
    if (w->dir_synced || !w->path) return;
    w->dir_synced = 1;
    tc_fsync_parent(w->path);
    char *sl = strrchr(w->path, '/');
    if (sl && sl != w->path) {
        *sl = 0;
        tc_fsync_parent(w->path);
        *sl = '/';
    }
}

int64_t wav_writer_synced(const wav_writer *w)
{
    if (!w || w->fl) return 0;
    return w->synced > 0 ? w->synced : 0;
}

int wav_repair(const char *path, int64_t *frames, int *cut)
{
    if (frames) *frames = 0;
    if (cut) *cut = 0;
    if (!path) return TC_E_ARG;
    FILE *f = tc_fopen(path, "r+b");
    if (!f) return TC_E_IO;
    uint8_t h[44];
    int rc = TC_OK;
    int64_t size = -1;
    if (SEEK64(f, 0, SEEK_END) != 0 || (size = TELL64(f)) < 0 || SEEK64(f, 0, SEEK_SET) != 0) rc = TC_E_IO;
    else if (size < 44 || fread(h, 1, 44, f) != 44) rc = TC_E_FORMAT;
    else if (memcmp(h, "RIFF", 4) || memcmp(h + 8, "WAVEfmt ", 8) || rd32(h + 16) != 16 || rd16(h + 20) != 1 ||
             memcmp(h + 36, "data", 4))
        rc = TC_E_FORMAT;                       /* not a header as this program writes it: left alone */
    int ch = rc == TC_OK ? (int)rd16(h + 22) : 0, bits = rc == TC_OK ? (int)rd16(h + 34) : 0;
    if (rc == TC_OK && (ch < 1 || ch > MAX_CHANNELS || (bits != 16 && bits != 24))) rc = TC_E_FORMAT;
    if (rc != TC_OK) { fclose(f); return rc; }
    int64_t bpf = (int64_t)ch * (bits / 8), avail = size - 44, said = rd32(h + 40);
    int64_t n = avail / bpf, data = n * bpf;
    /* whole as it is: the header says the data there is (a pad byte after an odd one), or a chunk of
     * its own follows the data (a file another program wrote) */
    int whole = said == data && rd32(h + 4) == (uint32_t)(36 + data + (data & 1)) && avail == data + (data & 1);
    if (!whole && said > 0 && said < avail && chunks_to_end(f, 44 + said + (said & 1), size)) {
        whole = 1;
        n = said / bpf;
    }
    if (!whole) {
        /* cut off (a crash while recording): the frames there are, a part of one dropped, the
         * header made to say so */
        if (data > 0xFFFFFFFFLL - 37) { n = (0xFFFFFFFFLL - 37) / bpf; data = n * bpf; }
        header_bytes(h, (int)rd32(h + 24), (int)(bpf / ch), (uint32_t)data);
        wr16(h + 22, (unsigned)ch);
        wr32(h + 28, rd32(h + 24) * (uint32_t)bpf);
        wr16(h + 32, (unsigned)bpf);
        if (tc_ftruncate(f, 44 + data) != 0) rc = TC_E_IO;
        if (rc == TC_OK && (data & 1) && (SEEK64(f, 0, SEEK_END) != 0 || fputc(0, f) == EOF)) rc = TC_E_IO;
        if (rc == TC_OK && (SEEK64(f, 0, SEEK_SET) != 0 || fwrite(h, 1, 44, f) != 44)) rc = TC_E_IO;
        if (rc == TC_OK && tc_fsync(f) != 0) rc = TC_E_IO;
        if (cut) *cut = 1;
    }
    if (fclose(f) != 0 && rc == TC_OK) rc = TC_E_IO;
    if (frames) *frames = n;
    return rc;
}

int64_t wav_writer_syncs(const wav_writer *w)
{
    if (w && w->fl) return flac_writer_syncs(w->fl);
    return w ? w->syncs : 0;
}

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
    size_t pl = strlen(path) + 1;
    if ((w->path = malloc(pl))) memcpy(w->path, path, pl);
    header_bytes(h, sample_rate, w->bytes, 0);
    if (fwrite(h, 1, 44, w->f) != 44) { fclose(w->f); free(w->path); free(w); return TC_E_IO; }
    /* in the file at once: a recording stopped before its first flush is a WAV with nothing in it,
     * not an empty file (a write that fails here fails again at the first flush, as before) */
    fflush(w->f);
    *out = w;
    return TC_OK;
}

int wav_writer_open(const char *path, int sample_rate, wav_writer **out)
{
    return wav_writer_open_bits(path, sample_rate, 16, out);
}

int wav_writer_open_format(const char *path, int sample_rate, int bits, int format, wav_writer **out)
{
    if (format == AF_WAV) return wav_writer_open_bits(path, sample_rate, bits, out);
    if (format != AF_FLAC || !out) return TC_E_ARG;
    wav_writer *w = calloc(1, sizeof *w);
    if (!w) return TC_E_NOMEM;
    int rc = flac_writer_open(path, sample_rate, bits, &w->fl);
    if (rc != TC_OK) { free(w); return rc; }
    w->sample_rate = sample_rate;
    w->bytes = bits / 8;
    *out = w;
    return TC_OK;
}

int32_t wav_sample(float x, int bits)
{
    if (bits == 16) {
        float v = x * 32768.0f;
        if (!(v > -32768.0f)) v = -32768.0f;    /* also catches NaN */
        if (v > 32767.0f) v = 32767.0f;
        return (int32_t)lrintf(v);
    }
    float v = x * 8388608.0f;                   /* exact: a power of two */
    if (!(v > -8388608.0f)) v = -8388608.0f;
    if (v > 8388607.0f) v = 8388607.0f;
    return (int32_t)lrintf(v);
}

/* One sample to little-endian PCM of `bytes` bytes (wav_sample). */
static void put_sample(uint8_t *p, float x, int bytes)
{
    uint32_t u = (uint32_t)wav_sample(x, 8 * bytes);
    p[0] = u & 255; p[1] = (u >> 8) & 255;
    if (bytes == 3) p[2] = (u >> 16) & 255;
}

int wav_writer_append(wav_writer *w, const float *x, int64_t n)
{
    uint8_t buf[CHUNK_FRAMES * 3];
    if (!w || (n > 0 && !x) || n < 0) return TC_E_ARG;
    if (w->fl) return flac_writer_append(w->fl, x, n);
    if (w->failed) return TC_E_IO;      /* after a failed write the file has a hole: nothing more */
    int b = w->bytes;
    if ((w->frames + n) * b + 1 > 0xFFFFFFFFLL - 36) return TC_E_ARG; /* RIFF size limit */
    for (int64_t done = 0; done < n;) {
        int64_t k = n - done < CHUNK_FRAMES ? n - done : CHUNK_FRAMES;
        for (int64_t i = 0; i < k; i++) put_sample(buf + b * i, x[done + i], b);
        if (fwrite(buf, (size_t)b, (size_t)k, w->f) != (size_t)k) { w->failed = 1; return TC_E_IO; }
        done += k;
    }
    w->frames += n;
    /* every 30 s the header gets the length so far: after a crash the file is a
     * whole WAV that any program opens, not only this one */
    if (w->frames - w->patched >= 30 * (int64_t)w->sample_rate) {
        uint8_t h[44];
        header_bytes(h, w->sample_rate, w->bytes, (uint32_t)(w->frames * b));
        if (SEEK64(w->f, 0, SEEK_SET) != 0 || fwrite(h, 1, 44, w->f) != 44 || SEEK64(w->f, 0, SEEK_END) != 0) {
            w->failed = 1;
            return TC_E_IO;
        }
        w->patched = w->frames;
        w->synced = -1;                 /* the header goes to the disk with the next sync, now */
    }
    if (w->frames - w->synced >= 2 * (int64_t)w->sample_rate) {
        /* a file made from others is synced once, at close: an fsync every 2 s made an import 50x slower */
        if ((w->sync ? tc_fsync(w->f) : fflush(w->f)) != 0) { w->failed = 1; return TC_E_IO; }
        if (w->sync) {
            w->syncs++;
            sync_dirs(w);
        }
        w->synced = w->frames;
    }
    return TC_OK;
}

int64_t wav_writer_frames(const wav_writer *w)
{
    if (w && w->fl) return flac_writer_frames(w->fl);
    return w ? w->frames : 0;
}

int64_t wav_writer_bytes(const wav_writer *w)
{
    if (w && w->fl) return flac_writer_bytes(w->fl);
    return w ? 44 + w->frames * w->bytes : 0;
}

int64_t wav_writer_patched(const wav_writer *w)
{
    if (w && w->fl) return flac_writer_frames(w->fl);
    return w ? w->patched : 0;
}

int wav_writer_truncate(wav_writer *w, int64_t frames)
{
    if (!w || frames < 0) return TC_E_ARG;
    if (w->fl) return flac_writer_truncate(w->fl, frames);
    if (frames >= w->frames) return TC_OK;
    if (tc_ftruncate(w->f, 44 + frames * w->bytes) != 0 || SEEK64(w->f, 0, SEEK_END) != 0) {
        w->failed = 1;
        return TC_E_IO;
    }
    w->frames = w->synced = frames;
    if (w->patched > frames) w->patched = 0;      /* the header is patched again soon (and at close) */
    return TC_OK;
}

int wav_writer_close(wav_writer *w)
{
    uint8_t h[44];
    if (!w) return TC_E_ARG;
    if (w->fl) {
        int frc = flac_writer_close(w->fl);
        free(w);
        return frc;
    }
    int rc = w->failed ? TC_E_IO : TC_OK;
    uint32_t data = (uint32_t)(w->frames * w->bytes);
    /* RIFF chunks are word-aligned: an odd data chunk (24 bit) gets a pad byte */
    if ((data & 1) && (SEEK64(w->f, 0, SEEK_END) != 0 || fputc(0, w->f) == EOF)) rc = TC_E_IO;
    header_bytes(h, w->sample_rate, w->bytes, data);
    if (SEEK64(w->f, 0, SEEK_SET) != 0 || fwrite(h, 1, 44, w->f) != 44) rc = TC_E_IO;
    if (tc_fsync(w->f) != 0) rc = TC_E_IO;              /* the sizes are on disk before we say done */
    if (fclose(w->f) != 0) rc = TC_E_IO;
    if (w->sync) sync_dirs(w);          /* a short recording, never synced before: its folders now */
    free(w->path);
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
