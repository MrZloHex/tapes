#include "flac.h"

#include <stdlib.h>
#include <string.h>

#include <FLAC/format.h>
#include <FLAC/stream_decoder.h>
#include <FLAC/stream_encoder.h>

#include "tcfile.h"

#ifdef _WIN32
#define SEEK64(f, off, wh) _fseeki64((f), (off), (wh))
#define TELL64(f) _ftelli64(f)
#else
#define SEEK64(f, off, wh) fseeko((f), (off), (wh))
#define TELL64(f) ((int64_t)ftello(f))
#endif

#define FL_LEVEL 5                  /* libFLAC's (and the flac tool's) default */
#define FL_SNAPS 1024               /* MD5 states kept: the last 1024 block ends, ~87 s at 48 kHz */
#define FL_SI 8                     /* STREAMINFO's 34 bytes start after "fLaC" and its block header */
#define FL_AHEAD 65536              /* a frame this far ahead is decoded to, not searched for */
#define FL_SCAN 65536               /* the last whole frame is looked for in the last 64 KB first */

/* ---- MD5 (RFC 1321): STREAMINFO's checksum of the samples ---- */

typedef struct {
    uint32_t h[4];
    uint64_t n;                     /* bytes so far */
    unsigned char buf[64];
} md5_ctx;

static uint32_t rol32(uint32_t x, int c) { return (x << c) | (x >> (32 - c)); }

static void md5_block(uint32_t h[4], const unsigned char *p)
{
    static const uint32_t K[64] = {
        0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee, 0xf57c0faf, 0x4787c62a, 0xa8304613, 0xfd469501,
        0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be, 0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821,
        0xf61e2562, 0xc040b340, 0x265e5a51, 0xe9b6c7aa, 0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8,
        0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed, 0xa9e3e905, 0xfcefa3f8, 0x676f02d9, 0x8d2a4c8a,
        0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c, 0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70,
        0x289b7ec6, 0xeaa127fa, 0xd4ef3085, 0x04881d05, 0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665,
        0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039, 0x655b59c3, 0x8f0ccc92, 0xffeff47d, 0x85845dd1,
        0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1, 0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391,
    };
    static const unsigned char S[4][4] = { { 7, 12, 17, 22 }, { 5, 9, 14, 20 }, { 4, 11, 16, 23 }, { 6, 10, 15, 21 } };
    uint32_t m[16], a = h[0], b = h[1], c = h[2], d = h[3];
    for (int i = 0; i < 16; i++)
        m[i] = (uint32_t)p[4 * i] | ((uint32_t)p[4 * i + 1] << 8) | ((uint32_t)p[4 * i + 2] << 16) |
               ((uint32_t)p[4 * i + 3] << 24);
    for (int i = 0; i < 64; i++) {
        uint32_t f;
        int g;
        if (i < 16) { f = (b & c) | (~b & d); g = i; }
        else if (i < 32) { f = (d & b) | (~d & c); g = (5 * i + 1) & 15; }
        else if (i < 48) { f = b ^ c ^ d; g = (3 * i + 5) & 15; }
        else { f = c ^ (b | ~d); g = (7 * i) & 15; }
        uint32_t t = d;
        d = c;
        c = b;
        b += rol32(a + f + K[i] + m[g], S[i / 16][i & 3]);
        a = t;
    }
    h[0] += a;
    h[1] += b;
    h[2] += c;
    h[3] += d;
}

static void md5_init(md5_ctx *c)
{
    c->h[0] = 0x67452301;
    c->h[1] = 0xefcdab89;
    c->h[2] = 0x98badcfe;
    c->h[3] = 0x10325476;
    c->n = 0;
}

static void md5_update(md5_ctx *c, const unsigned char *p, size_t len)
{
    size_t used = (size_t)(c->n & 63);
    c->n += len;
    if (used) {
        size_t k = 64 - used;
        if (len < k) {
            memcpy(c->buf + used, p, len);
            return;
        }
        memcpy(c->buf + used, p, k);
        md5_block(c->h, c->buf);
        p += k;
        len -= k;
    }
    for (; len >= 64; p += 64, len -= 64) md5_block(c->h, p);
    if (len) memcpy(c->buf, p, len);
}

static void md5_final(const md5_ctx *in, unsigned char out[16])
{
    static const unsigned char pad[64] = { 0x80 };
    md5_ctx c = *in;
    uint64_t bits = c.n * 8;
    size_t used = (size_t)(c.n & 63);
    md5_update(&c, pad, (used < 56 ? 56 : 120) - used);
    unsigned char len[8];
    for (int i = 0; i < 8; i++) len[i] = (unsigned char)(bits >> (8 * i));
    md5_update(&c, len, 8);
    for (int i = 0; i < 16; i++) out[i] = (unsigned char)(c.h[i / 4] >> (8 * (i % 4)));
}

/* ---- writer ---- */

struct flac_writer {
    FILE *f;
    FLAC__StreamEncoder *enc;       /* NULL after a cut: only the close is left */
    int rate, bits;
    int64_t frames;                 /* samples handed in (after a cut: kept) */
    int64_t synced;                 /* frames when the file was last flushed (with sync: put on the disk) */
    int64_t syncs;                  /* fsyncs before the close */
    int sync;                       /* fsync every ~2 s, not only flush (flac_writer_set_sync) */
    int64_t bytes;                  /* written to f */
    int64_t audio;                  /* where the first frame starts */
    int64_t *ends;                  /* where each frame written ends */
    int64_t n_ends, cap_ends;
    unsigned char si[34];           /* STREAMINFO as libFLAC wrote it at the start */
    int have_si, failed, discard, md5_lost;
    md5_ctx md5;                    /* of the samples handed in */
    md5_ctx *snap;                  /* snap[k % FL_SNAPS]: md5 after k blocks */
    FLAC__int32 ibuf[FLAC_BLOCK];
    unsigned char bbuf[FLAC_BLOCK * 3];
};

static FLAC__StreamEncoderWriteStatus enc_write(const FLAC__StreamEncoder *e, const FLAC__byte buf[], size_t bytes,
                                                uint32_t samples, uint32_t frame, void *ud)
{
    flac_writer *w = ud;
    (void)e;
    (void)frame;
    if (w->discard) return FLAC__STREAM_ENCODER_WRITE_STATUS_OK;
    /* STREAMINFO comes right after "fLaC": kept, to be completed at the close */
    if (!w->have_si && w->bytes == 4 && bytes == 4 + sizeof w->si && (buf[0] & 0x7F) == FLAC__METADATA_TYPE_STREAMINFO) {
        memcpy(w->si, buf + 4, sizeof w->si);
        w->have_si = 1;
    }
    if (samples > 0 && w->n_ends == w->cap_ends) {
        int64_t nc = w->cap_ends ? 2 * w->cap_ends : 4096;
        int64_t *ne = realloc(w->ends, (size_t)nc * sizeof *ne);
        if (!ne) {
            w->failed = 1;
            return FLAC__STREAM_ENCODER_WRITE_STATUS_FATAL_ERROR;
        }
        w->ends = ne;
        w->cap_ends = nc;
    }
    if (fwrite(buf, 1, bytes, w->f) != bytes) {
        w->failed = 1;
        return FLAC__STREAM_ENCODER_WRITE_STATUS_FATAL_ERROR;
    }
    w->bytes += (int64_t)bytes;
    if (samples > 0) w->ends[w->n_ends++] = w->bytes;
    return FLAC__STREAM_ENCODER_WRITE_STATUS_OK;
}

static void writer_free(flac_writer *w)
{
    if (w->enc) {
        w->discard = 1;             /* deleting does not finish the stream; nothing more is wanted */
        FLAC__stream_encoder_delete(w->enc);
    }
    if (w->f) fclose(w->f);
    free(w->ends);
    free(w->snap);
    free(w);
}

int flac_writer_open(const char *path, int sample_rate, int bits, flac_writer **out)
{
    return flac_writer_open_level(path, sample_rate, bits, FL_LEVEL, out);
}

int flac_writer_open_level(const char *path, int sample_rate, int bits, int level, flac_writer **out)
{
    if (!path || !out || sample_rate <= 0 || (uint32_t)sample_rate > FLAC__MAX_SAMPLE_RATE || (bits != 16 && bits != 24) ||
        level < 0 || level > 8)
        return TC_E_ARG;
    flac_writer *w = calloc(1, sizeof *w);
    if (!w) return TC_E_NOMEM;
    w->snap = malloc(FL_SNAPS * sizeof *w->snap);
    w->enc = FLAC__stream_encoder_new();
    if (!w->snap || !w->enc) {
        writer_free(w);
        return TC_E_NOMEM;
    }
    w->rate = sample_rate;
    w->bits = bits;
    md5_init(&w->md5);
    w->snap[0] = w->md5;
    FLAC__StreamEncoder *e = w->enc;
    int ok = FLAC__stream_encoder_set_verify(e, true) &&
             FLAC__stream_encoder_set_streamable_subset(e, FLAC__format_sample_rate_is_subset((uint32_t)sample_rate)) &&
             FLAC__stream_encoder_set_channels(e, 1) && FLAC__stream_encoder_set_bits_per_sample(e, (uint32_t)bits) &&
             FLAC__stream_encoder_set_sample_rate(e, (uint32_t)sample_rate) &&
             FLAC__stream_encoder_set_compression_level(e, (uint32_t)level) &&
             FLAC__stream_encoder_set_blocksize(e, FLAC_BLOCK);
    if (!ok) {
        writer_free(w);
        return TC_E_ARG;
    }
    w->f = tc_fopen(path, "wb");
    if (!w->f) {
        writer_free(w);
        return TC_E_IO;
    }
    /* no seek callback: the encoder leaves STREAMINFO alone, the close writes it */
    if (FLAC__stream_encoder_init_stream(e, enc_write, NULL, NULL, NULL, w) != FLAC__STREAM_ENCODER_INIT_STATUS_OK ||
        !w->have_si || w->failed) {
        writer_free(w);
        return TC_E_IO;
    }
    w->audio = w->bytes;
    *out = w;
    return TC_OK;
}

int flac_writer_append(flac_writer *w, const float *x, int64_t n)
{
    if (!w || n < 0 || (n > 0 && !x) || !w->enc) return TC_E_ARG;
    if (w->failed) return TC_E_IO;
    if (w->frames + n >= (INT64_C(1) << 36)) return TC_E_ARG;     /* STREAMINFO's length field */
    int bps = w->bits / 8;
    for (int64_t done = 0; done < n;) {
        /* pieces that end on block boundaries, where the MD5 state is kept */
        int64_t k = FLAC_BLOCK - w->frames % FLAC_BLOCK;
        if (k > n - done) k = n - done;
        for (int64_t i = 0; i < k; i++) {
            int32_t v = wav_sample(x[done + i], w->bits);
            uint32_t u = (uint32_t)v;
            unsigned char *p = w->bbuf + bps * i;
            w->ibuf[i] = v;
            p[0] = (unsigned char)(u & 255);
            p[1] = (unsigned char)((u >> 8) & 255);
            if (bps == 3) p[2] = (unsigned char)((u >> 16) & 255);
        }
        md5_update(&w->md5, w->bbuf, (size_t)(k * bps));
        if (!FLAC__stream_encoder_process_interleaved(w->enc, w->ibuf, (uint32_t)k)) {
            w->failed = 1;
            return TC_E_IO;
        }
        w->frames += k;
        done += k;
        if (w->frames % FLAC_BLOCK == 0) w->snap[(w->frames / FLAC_BLOCK) % FL_SNAPS] = w->md5;
    }
    if (w->frames - w->synced >= 2 * (int64_t)w->rate) {
        if ((w->sync ? tc_fsync(w->f) : fflush(w->f)) != 0) {
            w->failed = 1;
            return TC_E_IO;
        }
        if (w->sync) w->syncs++;
        w->synced = w->frames;
    }
    return TC_OK;
}

void flac_writer_set_sync(flac_writer *w, int on)
{
    if (w) w->sync = on != 0;
}

int64_t flac_writer_syncs(const flac_writer *w) { return w ? w->syncs : 0; }

int64_t flac_writer_frames(const flac_writer *w) { return w ? w->frames : 0; }
int64_t flac_writer_bytes(const flac_writer *w) { return w ? w->bytes : 0; }

int flac_writer_truncate(flac_writer *w, int64_t frames)
{
    if (!w || frames < 0) return TC_E_ARG;
    int64_t t = (frames + FLAC_BLOCK - 1) / FLAC_BLOCK, keep = t * FLAC_BLOCK;
    if (keep >= w->frames) return TC_OK;
    /* frame t - 1 is in the file: the encoder writes a block once the first
     * sample after it has come, and frames > keep */
    if (w->failed || t > w->n_ends) return TC_E_IO;
    int64_t newest = w->frames / FLAC_BLOCK;                /* the newest MD5 state kept */
    if (w->enc) {
        w->discard = 1;
        FLAC__stream_encoder_delete(w->enc);
        w->enc = NULL;
        w->discard = 0;
    }
    int64_t cut = t ? w->ends[t - 1] : w->audio;
    if (tc_ftruncate(w->f, cut) != 0 || SEEK64(w->f, 0, SEEK_END) != 0) {
        w->failed = 1;
        return TC_E_IO;
    }
    w->bytes = cut;
    w->n_ends = t;
    if (newest - t < FL_SNAPS) w->md5 = w->snap[t % FL_SNAPS];
    else w->md5_lost = 1;                                   /* written as unknown */
    w->frames = w->synced = keep;
    return TC_OK;
}

static void put24(unsigned char *p, int64_t v)
{
    p[0] = (unsigned char)((v >> 16) & 255);
    p[1] = (unsigned char)((v >> 8) & 255);
    p[2] = (unsigned char)(v & 255);
}

/* STREAMINFO with the length, the smallest and largest frame and the MD5. */
static int write_streaminfo(flac_writer *w)
{
    unsigned char *s = w->si;
    int64_t lo = 0, hi = 0;
    for (int64_t i = 0; i < w->n_ends; i++) {
        int64_t sz = w->ends[i] - (i ? w->ends[i - 1] : w->audio);
        if (!i || sz < lo) lo = sz;
        if (sz > hi) hi = sz;
    }
    put24(s + 4, lo);
    put24(s + 7, hi);
    uint64_t total = (uint64_t)w->frames;
    s[13] = (unsigned char)((s[13] & 0xF0) | ((total >> 32) & 0x0F));
    for (int i = 0; i < 4; i++) s[14 + i] = (unsigned char)((total >> (24 - 8 * i)) & 255);
    if (w->md5_lost) memset(s + 18, 0, 16);
    else md5_final(&w->md5, s + 18);
    if (SEEK64(w->f, FL_SI, SEEK_SET) != 0 || fwrite(s, 1, sizeof w->si, w->f) != sizeof w->si) return TC_E_IO;
    return TC_OK;
}

int flac_writer_close(flac_writer *w)
{
    if (!w) return TC_E_ARG;
    int rc = w->failed ? TC_E_IO : TC_OK;
    if (w->enc) {
        /* the last, shorter block; then the encoder's own check of what it wrote */
        if (!FLAC__stream_encoder_finish(w->enc) || w->failed) rc = TC_E_IO;
        FLAC__stream_encoder_delete(w->enc);
        w->enc = NULL;
    }
    /* after a failure STREAMINFO keeps "length unknown": the reader finds the end */
    if (rc == TC_OK) rc = write_streaminfo(w);
    if (rc == TC_OK && tc_fsync(w->f) != 0) rc = TC_E_IO;      /* on the disk before anything relies on it */
    if (fclose(w->f) != 0) rc = TC_E_IO;
    w->f = NULL;
    writer_free(w);
    return rc;
}

/* ---- reader ---- */

struct flac_reader {
    FILE *f;
    FLAC__StreamDecoder *dec;
    int64_t size, audio;            /* file length, where the first frame starts */
    int64_t total;                  /* frames served */
    int64_t pos;                    /* the frame read() returns next */
    int64_t next;                   /* the frame the decoder delivers next */
    int rate, channels, bits, have_info;
    uint64_t si_total;              /* STREAMINFO's length, 0 = unknown */
    float *buf;                     /* decoded frames [b0, b0 + bn), the newest last */
    int64_t b0;
    int bn, cap;
    int scanning;                   /* the write callback only notes where frames end */
    int64_t scan_end;
    int64_t seen;                   /* frames delivered, to see progress */
    int linear;                     /* a seek by libFLAC failed: from now on decode from the start */
    int nomem;
};

static FLAC__StreamDecoderReadStatus dec_read(const FLAC__StreamDecoder *d, FLAC__byte buf[], size_t *bytes, void *ud)
{
    flac_reader *r = ud;
    (void)d;
    if (*bytes == 0) return FLAC__STREAM_DECODER_READ_STATUS_ABORT;
    *bytes = fread(buf, 1, *bytes, r->f);
    if (*bytes > 0) return FLAC__STREAM_DECODER_READ_STATUS_CONTINUE;
    return ferror(r->f) ? FLAC__STREAM_DECODER_READ_STATUS_ABORT : FLAC__STREAM_DECODER_READ_STATUS_END_OF_STREAM;
}

static FLAC__StreamDecoderSeekStatus dec_seek(const FLAC__StreamDecoder *d, FLAC__uint64 off, void *ud)
{
    flac_reader *r = ud;
    (void)d;
    if (off > (FLAC__uint64)r->size || SEEK64(r->f, (int64_t)off, SEEK_SET) != 0)
        return FLAC__STREAM_DECODER_SEEK_STATUS_ERROR;
    return FLAC__STREAM_DECODER_SEEK_STATUS_OK;
}

static FLAC__StreamDecoderTellStatus dec_tell(const FLAC__StreamDecoder *d, FLAC__uint64 *off, void *ud)
{
    flac_reader *r = ud;
    (void)d;
    int64_t p = TELL64(r->f);
    if (p < 0) return FLAC__STREAM_DECODER_TELL_STATUS_ERROR;
    *off = (FLAC__uint64)p;
    return FLAC__STREAM_DECODER_TELL_STATUS_OK;
}

static FLAC__StreamDecoderLengthStatus dec_length(const FLAC__StreamDecoder *d, FLAC__uint64 *len, void *ud)
{
    flac_reader *r = ud;
    (void)d;
    *len = (FLAC__uint64)r->size;
    return FLAC__STREAM_DECODER_LENGTH_STATUS_OK;
}

static FLAC__bool dec_eof(const FLAC__StreamDecoder *d, void *ud)
{
    flac_reader *r = ud;
    (void)d;
    int64_t p = TELL64(r->f);
    return p < 0 || p >= r->size;
}

/* A frame in: mixed down to mono floats as the WAV reader does, after what is held. */
static FLAC__StreamDecoderWriteStatus dec_write(const FLAC__StreamDecoder *d, const FLAC__Frame *fr,
                                               const FLAC__int32 *const ch[], void *ud)
{
    flac_reader *r = ud;
    (void)d;
    int64_t s = (int64_t)fr->header.number.sample_number;
    int n = (int)fr->header.blocksize, nc = (int)fr->header.channels, bps = (int)fr->header.bits_per_sample;
    r->seen++;
    if (r->scanning) {
        if (s + n > r->scan_end) r->scan_end = s + n;
        return FLAC__STREAM_DECODER_WRITE_STATUS_CONTINUE;
    }
    if (n <= 0 || nc < 1 || bps < 1 || bps > 32) return FLAC__STREAM_DECODER_WRITE_STATUS_ABORT;
    if (r->cap < 2 * n) {
        float *nb = realloc(r->buf, (size_t)(2 * n) * sizeof *nb);
        if (!nb) {
            r->nomem = 1;
            return FLAC__STREAM_DECODER_WRITE_STATUS_ABORT;
        }
        r->buf = nb;
        r->cap = 2 * n;
    }
    if (s != r->b0 + r->bn) {                       /* not where the last one ended */
        r->b0 = s;
        r->bn = 0;
    } else if (r->bn + n > r->cap) {                /* the newest stay: a small step back is served */
        int keep = r->cap - n;
        memmove(r->buf, r->buf + (r->bn - keep), (size_t)keep * sizeof *r->buf);
        r->b0 += r->bn - keep;
        r->bn = keep;
    }
    double scale = (double)(UINT32_C(1) << (bps - 1));
    float *y = r->buf + r->bn;
    if (nc == 1) {
        for (int i = 0; i < n; i++) y[i] = (float)(ch[0][i] / scale);
    } else {
        for (int i = 0; i < n; i++) {
            double sum = 0;
            for (int c = 0; c < nc; c++) sum += ch[c][i] / scale;
            y[i] = (float)(sum / nc);
        }
    }
    r->bn += n;
    r->next = s + n;
    return FLAC__STREAM_DECODER_WRITE_STATUS_CONTINUE;
}

static void dec_meta(const FLAC__StreamDecoder *d, const FLAC__StreamMetadata *m, void *ud)
{
    flac_reader *r = ud;
    (void)d;
    if (m->type != FLAC__METADATA_TYPE_STREAMINFO) return;
    r->rate = (int)m->data.stream_info.sample_rate;
    r->channels = (int)m->data.stream_info.channels;
    r->bits = (int)m->data.stream_info.bits_per_sample;
    r->si_total = m->data.stream_info.total_samples;
    r->have_info = 1;
}

static void dec_error(const FLAC__StreamDecoder *d, FLAC__StreamDecoderErrorStatus st, void *ud)
{
    /* lost sync, a bad header or checksum: libFLAC goes on with the next good frame */
    (void)d;
    (void)st;
    (void)ud;
}

static int fatal(const flac_reader *r)
{
    return r->nomem ? TC_E_NOMEM : TC_E_IO;
}

/* Puts the decoder at file offset `at`, looking for the next frame. */
static int restart_at(flac_reader *r, int64_t at)
{
    if (SEEK64(r->f, at, SEEK_SET) != 0 || !FLAC__stream_decoder_flush(r->dec)) return TC_E_IO;
    return TC_OK;
}

/* Decodes until one more frame arrives: 1 it did, 0 the stream ended, or TC_E_*. */
static int decode_one(flac_reader *r)
{
    int64_t seen = r->seen;
    while (r->seen == seen) {
        int ok = FLAC__stream_decoder_process_single(r->dec);
        /* a file that ends inside a frame also ends here */
        if (FLAC__stream_decoder_get_state(r->dec) == FLAC__STREAM_DECODER_END_OF_STREAM) return r->seen != seen;
        if (!ok) return fatal(r);
    }
    return 1;
}

/* Where the last whole frame from file offset `at` on ends (frames), -1 if
 * none is there, or TC_E_*. */
static int64_t scan_from(flac_reader *r, int64_t at)
{
    if (restart_at(r, at) != TC_OK) return TC_E_IO;
    r->scanning = 1;
    r->scan_end = -1;
    int rc = 1;
    while (rc == 1) rc = decode_one(r);
    r->scanning = 0;
    return rc < 0 ? rc : r->scan_end;
}

/* The length: the end of the last whole frame, looked for at the end of the
 * file first, then further back (a crash can leave unwritten blocks behind it). */
static int find_total(flac_reader *r)
{
    int64_t end = -1;
    for (int64_t win = FL_SCAN;; win *= 8) {
        int64_t at = r->size - win > r->audio ? r->size - win : r->audio;
        end = scan_from(r, at);
        if (end < -1) return (int)end;
        if (end >= 0 || at == r->audio) break;
    }
    /* never finished (length unknown) or cut short: as far as it got */
    if (end < 0) end = 0;
    r->total = r->si_total > 0 && (uint64_t)end > r->si_total ? (int64_t)r->si_total : end;
    return TC_OK;
}

static void reader_free(flac_reader *r)
{
    if (r->dec) FLAC__stream_decoder_delete(r->dec);
    if (r->f) fclose(r->f);
    free(r->buf);
    free(r);
}

int flac_reader_open(FILE *f, flac_reader **out, wav_info *info)
{
    if (!f || !out) {
        if (f) fclose(f);
        return TC_E_ARG;
    }
    flac_reader *r = calloc(1, sizeof *r);
    if (!r) {
        fclose(f);
        return TC_E_NOMEM;
    }
    r->f = f;
    if (SEEK64(f, 0, SEEK_END) != 0 || (r->size = TELL64(f)) < 0 || SEEK64(f, 0, SEEK_SET) != 0) {
        reader_free(r);
        return TC_E_IO;
    }
    r->dec = FLAC__stream_decoder_new();
    if (!r->dec) {
        reader_free(r);
        return TC_E_NOMEM;
    }
    FLAC__StreamDecoderInitStatus is = FLAC__stream_decoder_init_stream(r->dec, dec_read, dec_seek, dec_tell, dec_length,
                                                                        dec_eof, dec_write, dec_meta, dec_error, r);
    if (is != FLAC__STREAM_DECODER_INIT_STATUS_OK) {
        reader_free(r);
        return is == FLAC__STREAM_DECODER_INIT_STATUS_MEMORY_ALLOCATION_ERROR ? TC_E_NOMEM : TC_E_IO;
    }
    FLAC__uint64 audio = 0;
    int ok = FLAC__stream_decoder_process_until_end_of_metadata(r->dec) && r->have_info &&
             (r->bits == 16 || r->bits == 24) && r->channels >= 1 && r->channels <= 8 && r->rate > 0 &&
             FLAC__stream_decoder_get_decode_position(r->dec, &audio) && audio <= (FLAC__uint64)r->size;
    if (!ok) {
        int rc = r->nomem ? TC_E_NOMEM : TC_E_FORMAT;
        reader_free(r);
        return rc;
    }
    r->audio = (int64_t)audio;
    int rc = find_total(r);
    /* from the first frame on */
    if (rc == TC_OK) rc = restart_at(r, r->audio);
    if (rc != TC_OK) {
        reader_free(r);
        return rc;
    }
    r->next = r->b0 = r->pos = 0;
    r->bn = 0;
    if (info) {
        info->sample_rate = r->rate;
        info->channels = r->channels;
        info->bits = r->bits;
        info->format = AF_FLAC;
        info->frames = r->total;
    }
    *out = r;
    return TC_OK;
}

int flac_reader_seek(flac_reader *r, int64_t frame)
{
    if (!r || frame < 0 || frame > r->total) return TC_E_ARG;
    r->pos = frame;
    return TC_OK;
}

/* Gets the decoder to deliver frame pos next (or a frame that holds it). */
static int seek_to(flac_reader *r)
{
    if (!r->linear) {
        r->b0 = r->pos;
        r->bn = 0;
        if (FLAC__stream_decoder_seek_absolute(r->dec, (FLAC__uint64)r->pos) && r->b0 == r->pos && r->bn > 0)
            return TC_OK;
        if (r->nomem) return TC_E_NOMEM;
        r->linear = 1;                              /* a damaged file: the slow, sure way */
    }
    int rc = restart_at(r, r->audio);
    r->next = r->b0 = 0;
    r->bn = 0;
    return rc;
}

int64_t flac_reader_read(flac_reader *r, float *out, int64_t n)
{
    if (!r || !out || n < 0) return TC_E_ARG;
    if (n > r->total - r->pos) n = r->total - r->pos;
    int64_t done = 0;
    while (done < n) {
        if (r->pos >= r->b0 && r->pos < r->b0 + r->bn) {
            int64_t k = r->b0 + r->bn - r->pos;
            if (k > n - done) k = n - done;
            memcpy(out + done, r->buf + (r->pos - r->b0), (size_t)k * sizeof *out);
            r->pos += k;
            done += k;
            continue;
        }
        int rc;
        if (r->pos >= r->next && (r->pos - r->next <= FL_AHEAD || r->linear)) {
            rc = decode_one(r);
            if (rc == 0) break;                     /* ended early: what there was */
            if (rc == 1 && r->b0 > r->pos) {        /* frames missing from the file: silence */
                int64_t k = r->b0 - r->pos;
                if (k > n - done) k = n - done;
                memset(out + done, 0, (size_t)k * sizeof *out);
                r->pos += k;
                done += k;
            }
        } else {
            rc = seek_to(r);
        }
        if (rc < 0) return done ? done : rc;
    }
    return done;
}

void flac_reader_close(flac_reader *r)
{
    if (r) reader_free(r);
}
