#include "m4a.h"

#include <aacdecoder_lib.h>
#include <aacenc_lib.h>
#include <stdlib.h>
#include <string.h>

#include "tcfile.h"

#ifdef _WIN32
#define SEEK64(f, off, wh) _fseeki64((f), (off), (wh))
#define TELL64(f) _ftelli64(f)
#else
#define SEEK64(f, off, wh) fseeko((f), (off), (wh))
#define TELL64(f) ((int64_t)ftello(f))
#endif

#define FRAME M4A_FRAME
#define CHUNK_AUS 64                /* access units per chunk (about 1.4 s at 48 kHz) */
#define MAX_AU 8192                 /* bytes in an access unit (AAC: 768 a channel) */
#define MAX_CHANNELS 8
#define MAX_OUT (2 * FRAME * MAX_CHANNELS)
#define MAX_MOOV (64 << 20)         /* bytes; 4 a second of sound make most of it */
#define MAX_AUS (1 << 23)           /* access units: 49 hours at 48 kHz */
#define PREROLL 1                   /* access units decoded before a seek target (the overlap) */
#define NEAR 96                     /* access units: seeks this far ahead just decode on */
#define FTYP_SIZE 28
#define DATA_AT (FTYP_SIZE + 8)     /* the first access unit: after ftyp and mdat's header */

static const int RATES[13] = { 96000, 88200, 64000, 48000, 44100, 32000, 24000,
                               22050, 16000, 12000, 11025, 8000,  7350 };

int m4a_takes(int sample_rate)
{
    for (int i = 0; i < 12; i++)                /* not 7350: the encoder does not take it */
        if (RATES[i] == sample_rate) return 1;
    return 0;
}

static uint32_t rd32(const unsigned char *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}
static uint64_t rd64(const unsigned char *p) { return (uint64_t)rd32(p) << 32 | rd32(p + 4); }
static unsigned rd16(const unsigned char *p) { return (unsigned)p[0] << 8 | p[1]; }

/* ---- writer ---- */

/* A growing buffer of boxes. */
typedef struct {
    unsigned char *p;
    size_t n, cap;
    int err;
} bb;

static void put(bb *b, const void *d, size_t k)
{
    if (b->err) return;
    if (b->n + k > b->cap) {
        size_t cap = b->cap ? b->cap : 4096;
        while (cap < b->n + k) cap *= 2;
        unsigned char *p = realloc(b->p, cap);
        if (!p) {
            b->err = 1;
            return;
        }
        b->p = p;
        b->cap = cap;
    }
    if (k) memcpy(b->p + b->n, d, k);
    b->n += k;
}

static void u8(bb *b, unsigned v)
{
    unsigned char c = (unsigned char)v;
    put(b, &c, 1);
}
static void u16(bb *b, unsigned v)
{
    unsigned char c[2] = { (unsigned char)(v >> 8), (unsigned char)v };
    put(b, c, 2);
}
static void u32(bb *b, uint32_t v)
{
    unsigned char c[4] = { (unsigned char)(v >> 24), (unsigned char)(v >> 16), (unsigned char)(v >> 8),
                           (unsigned char)v };
    put(b, c, 4);
}
static void zeros(bb *b, size_t k)
{
    static const unsigned char z[32];
    while (k > 0) {
        size_t m = k < sizeof z ? k : sizeof z;
        put(b, z, m);
        k -= m;
    }
}

/* A box begins (its size is set by end()). */
static size_t box(bb *b, const char *type)
{
    size_t at = b->n;
    u32(b, 0);
    put(b, type, 4);
    return at;
}
static size_t fullbox(bb *b, const char *type, unsigned version, uint32_t flags)
{
    size_t at = box(b, type);
    u32(b, (uint32_t)version << 24 | flags);
    return at;
}
static void end(bb *b, size_t at)
{
    if (b->err) return;
    uint32_t v = (uint32_t)(b->n - at);
    unsigned char *p = b->p + at;
    p[0] = (unsigned char)(v >> 24);
    p[1] = (unsigned char)(v >> 16);
    p[2] = (unsigned char)(v >> 8);
    p[3] = (unsigned char)v;
}

/* An MPEG-4 descriptor's tag and length (in four bytes, as most writers do). */
static void desc(bb *b, unsigned tag, size_t len)
{
    u8(b, tag);
    u8(b, 0x80);
    u8(b, 0x80);
    u8(b, 0x80);
    u8(b, (unsigned)len & 0x7F);
}

struct m4a_writer {
    FILE *f;
    HANDLE_AACENCODER enc;
    int rate, bitrate, priming;
    unsigned char asc[64];
    int asc_len;
    INT_PCM pcm[FRAME];
    int fill;
    int64_t in;                     /* samples given */
    uint32_t *sizes;                /* of each access unit */
    int64_t n, cap;
    int64_t data;                   /* bytes of audio after mdat's header */
    unsigned char *out;
    int out_cap;
    int err;
};

static void free_writer(m4a_writer *w)
{
    if (w->enc) aacEncClose(&w->enc);
    if (w->f) fclose(w->f);
    free(w->sizes);
    free(w->out);
    free(w);
}

static const uint32_t MATRIX[9] = { 0x10000, 0, 0, 0, 0x10000, 0, 0, 0, 0x40000000 };

/* What comes before the audio: ftyp, and mdat's header (its size set at the end). */
static int put_head(m4a_writer *w)
{
    unsigned char h[DATA_AT] = { 0, 0, 0, FTYP_SIZE, 'f', 't', 'y', 'p', 'M', '4', 'A', ' ', 0, 0, 0, 0,
                                 'M', '4', 'A', ' ', 'm', 'p', '4', '2', 'i', 's', 'o', 'm',
                                 0, 0, 0, 8, 'm', 'd', 'a', 't' };
    return fwrite(h, 1, sizeof h, w->f) == sizeof h ? TC_OK : TC_E_IO;
}

int m4a_writer_open(const char *path, int sample_rate, int kbps, m4a_writer **out)
{
    if (!path || !out || kbps <= 0) return TC_E_ARG;
    *out = NULL;
    if (!m4a_takes(sample_rate)) return TC_E_FORMAT;
    m4a_writer *w = calloc(1, sizeof *w);
    if (!w) return TC_E_NOMEM;
    w->rate = sample_rate;
    AACENC_InfoStruct info;
    memset(&info, 0, sizeof info);
    /* AAC-LC, mono, constant bitrate, raw access units (the MP4 file holds them) */
    int ok = aacEncOpen(&w->enc, 0x01, 1) == AACENC_OK &&
             aacEncoder_SetParam(w->enc, AACENC_AOT, AOT_AAC_LC) == AACENC_OK &&
             aacEncoder_SetParam(w->enc, AACENC_SAMPLERATE, (UINT)sample_rate) == AACENC_OK &&
             aacEncoder_SetParam(w->enc, AACENC_CHANNELMODE, MODE_1) == AACENC_OK &&
             aacEncoder_SetParam(w->enc, AACENC_BITRATEMODE, 0) == AACENC_OK &&
             aacEncoder_SetParam(w->enc, AACENC_BITRATE, (UINT)kbps * 1000) == AACENC_OK &&
             aacEncoder_SetParam(w->enc, AACENC_TRANSMUX, TT_MP4_RAW) == AACENC_OK &&
             aacEncoder_SetParam(w->enc, AACENC_AFTERBURNER, 1) == AACENC_OK &&
             aacEncEncode(w->enc, NULL, NULL, NULL, NULL) == AACENC_OK && aacEncInfo(w->enc, &info) == AACENC_OK &&
             info.frameLength == FRAME && info.confSize >= 2 && info.confSize <= sizeof w->asc &&
             info.maxOutBufBytes > 0 && info.maxOutBufBytes <= MAX_AU && info.nDelay < 16 * FRAME;
    if (!ok) {
        free_writer(w);
        return TC_E_FORMAT;
    }
    w->bitrate = (int)aacEncoder_GetParam(w->enc, AACENC_BITRATE);
    w->priming = (int)info.nDelay;
    memcpy(w->asc, info.confBuf, info.confSize);
    w->asc_len = (int)info.confSize;
    w->out_cap = (int)info.maxOutBufBytes;
    w->out = malloc((size_t)w->out_cap);
    if (!w->out) {
        free_writer(w);
        return TC_E_NOMEM;
    }
    w->f = tc_fopen(path, "wb");
    int rc = w->f ? put_head(w) : TC_E_IO;
    if (rc != TC_OK) {
        free_writer(w);
        return rc;
    }
    *out = w;
    return TC_OK;
}

/* One call of the encoder with k samples of pcm (k < 0: flushing); its access
 * unit, if it made one, goes to the file. 1 when the encoder has no more. */
static int encode(m4a_writer *w, int k)
{
    int done = 0;
    for (int calls = 0; calls < 8; calls++) {
        AACENC_BufDesc ib, ob;
        AACENC_InArgs ia;
        AACENC_OutArgs oa;
        memset(&ib, 0, sizeof ib);
        memset(&ob, 0, sizeof ob);
        memset(&ia, 0, sizeof ia);
        memset(&oa, 0, sizeof oa);
        void *ip = w->pcm + done, *op = w->out;
        INT iid = IN_AUDIO_DATA, isz = (INT)((k > 0 ? k - done : 0) * (int)sizeof(INT_PCM)), iel = sizeof(INT_PCM);
        INT oid = OUT_BITSTREAM_DATA, osz = w->out_cap, oel = 1;
        ib.numBufs = 1;
        ib.bufs = &ip;
        ib.bufferIdentifiers = &iid;
        ib.bufSizes = &isz;
        ib.bufElSizes = &iel;
        ob.numBufs = 1;
        ob.bufs = &op;
        ob.bufferIdentifiers = &oid;
        ob.bufSizes = &osz;
        ob.bufElSizes = &oel;
        ia.numInSamples = k > 0 ? k - done : -1;
        AACENC_ERROR e = aacEncEncode(w->enc, &ib, &ob, &ia, &oa);
        if (e == AACENC_ENCODE_EOF) return 1;
        if (e != AACENC_OK || oa.numOutBytes < 0 || oa.numOutBytes > w->out_cap) return w->err = TC_E_FORMAT;
        if (oa.numOutBytes > 0) {
            if (w->n == w->cap) {
                int64_t cap = w->cap ? 2 * w->cap : 4096;
                uint32_t *s = cap <= MAX_AUS ? realloc(w->sizes, (size_t)cap * sizeof *s) : NULL;
                if (!s) return w->err = cap <= MAX_AUS ? TC_E_NOMEM : TC_E_FORMAT;
                w->sizes = s;
                w->cap = cap;
            }
            if (DATA_AT + w->data + oa.numOutBytes > 0xFFFFFFFFLL) return w->err = TC_E_FORMAT;   /* 32-bit offsets */
            if (fwrite(w->out, 1, (size_t)oa.numOutBytes, w->f) != (size_t)oa.numOutBytes) return w->err = TC_E_IO;
            w->sizes[w->n++] = (uint32_t)oa.numOutBytes;
            w->data += oa.numOutBytes;
        }
        if (k <= 0) return 0;
        if (oa.numInSamples < 0 || oa.numInSamples > k - done) return w->err = TC_E_FORMAT;
        done += oa.numInSamples;
        if (done == k) return 0;
    }
    return w->err = TC_E_FORMAT;            /* it does not take the samples */
}

int m4a_writer_append(m4a_writer *w, const float *x, int64_t n)
{
    if (!w || (!x && n > 0) || n < 0) return TC_E_ARG;
    if (w->err) return w->err;
    for (int64_t i = 0; i < n; i++) {
        float v = x[i];
        w->pcm[w->fill++] = (INT_PCM)wav_sample(v > 1 ? 1 : v >= -1 ? v : v < -1 ? -1 : 0, 16);   /* NaN: silence */
        if (w->fill == FRAME) {
            encode(w, FRAME);
            if (w->err) return w->err;
            w->fill = 0;
        }
    }
    w->in += n;
    return TC_OK;
}

static void put_esds(bb *b, const m4a_writer *w)
{
    /* the peak bitrate over any second, and the largest access unit */
    int64_t win = (w->rate + FRAME - 1) / FRAME, sum = 0, peak = 0;
    uint32_t big = 0;
    for (int64_t i = 0; i < w->n; i++) {
        sum += w->sizes[i];
        if (i >= win) sum -= w->sizes[i - win];
        if (sum > peak) peak = sum;
        if (w->sizes[i] > big) big = w->sizes[i];
    }
    int64_t max = peak * 8 * w->rate / (win * FRAME);
    size_t dsi = (size_t)w->asc_len, dcd = 13 + 5 + dsi, es = 3 + 5 + dcd + 5 + 1;
    size_t at = fullbox(b, "esds", 0, 0);
    desc(b, 3, es);                         /* ES_Descriptor */
    u16(b, 1);
    u8(b, 0);
    desc(b, 4, dcd);                        /* DecoderConfigDescriptor: MPEG-4 audio, an audio stream */
    u8(b, 0x40);
    u8(b, 0x15);
    u8(b, big >> 16);
    u16(b, big & 0xFFFF);
    u32(b, (uint32_t)(max > w->bitrate ? max : w->bitrate));
    u32(b, (uint32_t)w->bitrate);           /* constant bitrate: the one asked for */
    desc(b, 5, dsi);                        /* DecoderSpecificInfo: the AudioSpecificConfig */
    put(b, w->asc, dsi);
    desc(b, 6, 1);                          /* SLConfigDescriptor: MP4 */
    u8(b, 2);
    end(b, at);
}

/* moov: one sound track, its time scale the sample rate. */
static void put_moov(bb *b, const m4a_writer *w)
{
    uint32_t frames = (uint32_t)w->in, media = (uint32_t)(w->n * FRAME);
    int64_t chunks = (w->n + CHUNK_AUS - 1) / CHUNK_AUS, last = w->n - (chunks - 1) * CHUNK_AUS;
    size_t moov = box(b, "moov"), at;

    at = fullbox(b, "mvhd", 0, 0);
    zeros(b, 8);                            /* made, changed: not recorded */
    u32(b, (uint32_t)w->rate);
    u32(b, frames);
    u32(b, 0x10000);                        /* rate 1.0, volume 1.0 */
    u16(b, 0x100);
    zeros(b, 10);
    for (int i = 0; i < 9; i++) u32(b, MATRIX[i]);
    zeros(b, 24);
    u32(b, 2);                              /* the next track's ID */
    end(b, at);

    size_t trak = box(b, "trak");
    at = fullbox(b, "tkhd", 0, 3);          /* enabled, in the movie */
    zeros(b, 8);
    u32(b, 1);                              /* track 1 */
    zeros(b, 4);
    u32(b, frames);
    zeros(b, 8);
    u16(b, 0);
    u16(b, 0);
    u16(b, 0x100);                          /* volume 1.0 */
    u16(b, 0);
    for (int i = 0; i < 9; i++) u32(b, MATRIX[i]);
    zeros(b, 8);
    end(b, at);

    /* the edit list: the sound starts after the encoder's delay and lasts as long as the input */
    size_t edts = box(b, "edts");
    at = fullbox(b, "elst", 0, 0);
    u32(b, 1);
    u32(b, frames);
    u32(b, (uint32_t)w->priming);
    u32(b, 0x10000);
    end(b, at);
    end(b, edts);

    size_t mdia = box(b, "mdia");
    at = fullbox(b, "mdhd", 0, 0);
    zeros(b, 8);
    u32(b, (uint32_t)w->rate);
    u32(b, media);
    u16(b, 0x55C4);                         /* language: "und" */
    u16(b, 0);
    end(b, at);
    at = fullbox(b, "hdlr", 0, 0);
    u32(b, 0);
    put(b, "soun", 4);
    zeros(b, 12);
    put(b, "SoundHandler", 13);
    end(b, at);

    size_t minf = box(b, "minf");
    at = fullbox(b, "smhd", 0, 0);
    u32(b, 0);
    end(b, at);
    size_t dinf = box(b, "dinf");
    at = fullbox(b, "dref", 0, 0);
    u32(b, 1);
    end(b, fullbox(b, "url ", 0, 1));       /* the data is in this file */
    end(b, at);
    end(b, dinf);

    size_t stbl = box(b, "stbl");
    at = fullbox(b, "stsd", 0, 0);
    u32(b, 1);
    size_t mp4a = box(b, "mp4a");
    zeros(b, 6);
    u16(b, 1);                              /* data reference 1 */
    zeros(b, 8);
    u16(b, 1);                              /* mono, 16 bit */
    u16(b, 16);
    zeros(b, 4);
    u32(b, w->rate <= 0xFFFF ? (uint32_t)w->rate << 16 : 0);
    put_esds(b, w);
    end(b, mp4a);
    end(b, at);

    at = fullbox(b, "stts", 0, 0);          /* every access unit lasts FRAME */
    u32(b, w->n ? 1 : 0);
    if (w->n) {
        u32(b, (uint32_t)w->n);
        u32(b, FRAME);
    }
    end(b, at);
    at = fullbox(b, "stsc", 0, 0);          /* CHUNK_AUS to a chunk; the last one may have fewer */
    if (!w->n) {
        u32(b, 0);
    } else if (chunks == 1 || last == CHUNK_AUS) {
        u32(b, 1);
        u32(b, 1);
        u32(b, (uint32_t)(chunks == 1 ? w->n : CHUNK_AUS));
        u32(b, 1);
    } else {
        u32(b, 2);
        u32(b, 1);
        u32(b, CHUNK_AUS);
        u32(b, 1);
        u32(b, (uint32_t)chunks);
        u32(b, (uint32_t)last);
        u32(b, 1);
    }
    end(b, at);
    at = fullbox(b, "stsz", 0, 0);
    u32(b, 0);
    u32(b, (uint32_t)w->n);
    for (int64_t i = 0; i < w->n; i++) u32(b, w->sizes[i]);
    end(b, at);
    at = fullbox(b, "stco", 0, 0);
    u32(b, (uint32_t)chunks);
    int64_t off = DATA_AT;
    for (int64_t i = 0; i < w->n; i++) {
        if (i % CHUNK_AUS == 0) u32(b, (uint32_t)off);
        off += w->sizes[i];
    }
    end(b, at);
    end(b, stbl);
    end(b, minf);
    end(b, mdia);
    end(b, trak);

    /* iTunes' gapless tag: the delay, the padding after the sound, the length */
    char smpb[160];
    snprintf(smpb, sizeof smpb,
             " 00000000 %08X %08X %016llX 00000000 00000000 00000000 00000000 00000000 00000000 00000000 00000000",
             (unsigned)w->priming, (unsigned)(w->n * FRAME - w->priming - w->in), (unsigned long long)w->in);
    size_t udta = box(b, "udta");
    size_t meta = fullbox(b, "meta", 0, 0);
    at = fullbox(b, "hdlr", 0, 0);
    u32(b, 0);
    put(b, "mdirappl", 8);
    zeros(b, 9);
    end(b, at);
    size_t ilst = box(b, "ilst"), item = box(b, "----");
    at = fullbox(b, "mean", 0, 0);
    put(b, "com.apple.iTunes", 16);
    end(b, at);
    at = fullbox(b, "name", 0, 0);
    put(b, "iTunSMPB", 8);
    end(b, at);
    at = box(b, "data");
    u32(b, 1);                              /* UTF-8 */
    u32(b, 0);
    put(b, smpb, strlen(smpb));
    end(b, at);
    end(b, item);
    end(b, ilst);
    end(b, meta);
    end(b, udta);
    end(b, moov);
}

int m4a_writer_close(m4a_writer *w)
{
    if (!w) return TC_E_ARG;
    int rc = w->err;
    if (rc == TC_OK && w->fill > 0) {
        encode(w, w->fill);
        rc = w->err;
    }
    for (int i = 0; rc == TC_OK && i < 64; i++) {
        if (encode(w, -1)) break;
        rc = w->err;
    }
    /* every sample given is in the access units, after the delay; durations fit in 32 bits */
    if (rc == TC_OK && (w->n * FRAME < w->priming + w->in || w->n * FRAME > 0xFFFFFFFFLL)) rc = TC_E_FORMAT;
    bb b = { NULL, 0, 0, 0 };
    if (rc == TC_OK) {
        put_moov(&b, w);
        if (b.err) rc = TC_E_NOMEM;
    }
    if (rc == TC_OK) {
        unsigned char sz[4];
        uint32_t v = (uint32_t)(8 + w->data);
        sz[0] = (unsigned char)(v >> 24);
        sz[1] = (unsigned char)(v >> 16);
        sz[2] = (unsigned char)(v >> 8);
        sz[3] = (unsigned char)v;
        if (SEEK64(w->f, FTYP_SIZE, SEEK_SET) != 0 || fwrite(sz, 1, 4, w->f) != 4 ||
            SEEK64(w->f, 0, SEEK_END) != 0 || fwrite(b.p, 1, b.n, w->f) != b.n)
            rc = TC_E_IO;
    }
    free(b.p);
    if (rc == TC_OK && tc_fsync(w->f) != 0) rc = TC_E_IO;
    if (fclose(w->f) != 0 && rc == TC_OK) rc = TC_E_IO;
    w->f = NULL;
    free_writer(w);
    return rc;
}

/* ---- boxes from a file ---- */

typedef struct {
    const unsigned char *p;
    size_t n;
} span;

/* The box at *at in s: its type and contents; *at moves past it. 0 at the end
 * of s or at a box that does not fit in it. */
static int next_box(span s, size_t *at, char type[4], span *body)
{
    if (*at > s.n || s.n - *at < 8) return 0;
    const unsigned char *h = s.p + *at;
    uint64_t size = rd32(h), head = 8;
    if (size == 1) {
        if (s.n - *at < 16) return 0;
        size = rd64(h + 8);
        head = 16;
    } else if (size == 0) {
        size = s.n - *at;                   /* to the end */
    }
    if (size < head || size > s.n - *at) return 0;
    memcpy(type, h + 4, 4);
    body->p = h + head;
    body->n = (size_t)(size - head);
    *at += (size_t)size;
    return 1;
}

/* The first box of a type in s. */
static int find(span s, const char *type, span *out)
{
    size_t at = 0;
    char t[4];
    span b;
    while (next_box(s, &at, t, &b))
        if (!memcmp(t, type, 4)) {
            *out = b;
            return 1;
        }
    return 0;
}

/* The file's size and its moov, read whole (malloc'd). TC_E_FORMAT if the
 * file does not start with ftyp or has no whole moov (cut before its end). */
static int read_moov(FILE *f, int64_t *file_size, unsigned char **moov, size_t *len)
{
    *moov = NULL;
    *len = 0;
    if (SEEK64(f, 0, SEEK_END) != 0) return TC_E_IO;
    int64_t size = TELL64(f);
    if (size < 0) return TC_E_IO;
    *file_size = size;
    int64_t at = 0;
    for (int k = 0; size - at >= 8; k++) {
        unsigned char h[16];
        if (SEEK64(f, at, SEEK_SET) != 0 || fread(h, 1, 8, f) != 8) return TC_E_IO;
        uint64_t bs = rd32(h), head = 8;
        if (bs == 1) {
            if (size - at < 16 || fread(h + 8, 1, 8, f) != 8) return TC_E_FORMAT;
            bs = rd64(h + 8);
            head = 16;
        } else if (bs == 0) {
            bs = (uint64_t)(size - at);
        }
        if (bs < head || (k == 0 && memcmp(h + 4, "ftyp", 4))) return TC_E_FORMAT;
        if (bs > (uint64_t)(size - at)) return TC_E_FORMAT;    /* runs past the end: cut there */
        if (!memcmp(h + 4, "moov", 4)) {
            if (bs - head > MAX_MOOV) return TC_E_FORMAT;
            size_t n = (size_t)(bs - head);
            unsigned char *p = malloc(n ? n : 1);
            if (!p) return TC_E_NOMEM;
            if (fread(p, 1, n, f) != n) {
                free(p);
                return TC_E_IO;
            }
            *moov = p;
            *len = n;
            return TC_OK;
        }
        at += (int64_t)bs;
    }
    return TC_E_FORMAT;
}

/* What the moov says about the sound track. */
typedef struct {
    int rate, channels, kbps;               /* from the AudioSpecificConfig; kbps: its avgBitrate */
    unsigned char asc[64];
    unsigned asc_len;
    uint32_t media_scale, movie_scale;
    int64_t edit_start, edit_len;           /* -1: no edit list (media, movie time scale) */
    int64_t smpb_start, smpb_len;           /* -1: no iTunSMPB */
    span stsz, stsc, stco;
    int co64;
} track;

/* The version-dependent field after a full box's version and flags: mvhd and mdhd's time scale. */
static uint32_t time_scale(span b)
{
    if (b.n < 4) return 0;
    size_t o = b.p[0] == 1 ? 20 : 12;
    return b.n >= o + 4 ? rd32(b.p + o) : 0;
}

/* An MPEG-4 descriptor at *p (before end): its tag and length; *p moves to its contents. */
static int read_desc(const unsigned char **p, const unsigned char *end, unsigned *tag, size_t *len)
{
    if (end - *p < 2) return 0;
    *tag = *(*p)++;
    size_t l = 0;
    for (int i = 0;; i++) {
        if (*p >= end || i == 4) return 0;
        unsigned c = *(*p)++;
        l = l << 7 | (c & 0x7F);
        if (!(c & 0x80)) break;
    }
    if (l > (size_t)(end - *p)) return 0;
    *len = l;
    return 1;
}

typedef struct {
    const unsigned char *p;
    size_t n, bit;
    int bad;
} bits;

static unsigned get_bits(bits *b, int k)
{
    unsigned v = 0;
    while (k-- > 0) {
        if (b->bit >= 8 * b->n) {
            b->bad = 1;
            return 0;
        }
        v = v << 1 | ((b->p[b->bit >> 3] >> (7 - (b->bit & 7))) & 1);
        b->bit++;
    }
    return v;
}

/* esds: the AudioSpecificConfig of AAC-LC (TC_E_FORMAT for anything else). */
static int parse_esds(span esds, track *t)
{
    if (esds.n < 4) return TC_E_FORMAT;
    const unsigned char *p = esds.p + 4, *end = esds.p + esds.n;
    unsigned tag;
    size_t len;
    if (!read_desc(&p, end, &tag, &len)) return TC_E_FORMAT;
    if (tag == 3) {                         /* ES_Descriptor: ID, flags, what they add; then the next */
        if (len < 3) return TC_E_FORMAT;
        unsigned flags = p[2];
        size_t o = 3;
        if (flags & 0x80) o += 2;
        if ((flags & 0x40) && o < len) o += 1 + (size_t)p[o];
        if (flags & 0x20) o += 2;
        if (o > len) return TC_E_FORMAT;
        end = p + len;
        p += o;
        if (!read_desc(&p, end, &tag, &len)) return TC_E_FORMAT;
    }
    if (tag != 4 || len < 13) return TC_E_FORMAT;
    unsigned oti = p[0];                    /* MPEG-4 audio, or MPEG-2 AAC LC */
    if (oti != 0x40 && oti != 0x67) return TC_E_FORMAT;
    uint32_t avg = rd32(p + 9);
    end = p + len;
    p += 13;
    if (!read_desc(&p, end, &tag, &len) || tag != 5 || len < 2 || len > sizeof t->asc) return TC_E_FORMAT;
    memcpy(t->asc, p, len);
    t->asc_len = (unsigned)len;
    bits b = { t->asc, len, 0, 0 };
    unsigned aot = get_bits(&b, 5);
    if (aot == 31) aot = 32 + get_bits(&b, 6);
    unsigned sfi = get_bits(&b, 4);
    int rate = sfi == 15 ? (int)get_bits(&b, 24) : sfi < 13 ? RATES[sfi] : 0;
    unsigned ch = get_bits(&b, 4);
    if (b.bad || aot != 2 || rate < 1000 || rate > 192000) return TC_E_FORMAT;
    t->rate = rate;
    t->channels = ch >= 1 && ch <= 6 ? (int)ch : ch == 7 ? 8 : 0;    /* 0: the decoder says */
    t->kbps = (int)((avg + 500) / 1000);
    return TC_OK;
}

/* mp4a: its esds (QuickTime's sound descriptions 1 and 2 are longer; esds may be in a wave box). */
static int parse_mp4a(span e, track *t)
{
    if (e.n < 28) return TC_E_FORMAT;
    unsigned v = rd16(e.p + 8);
    size_t skip = v == 0 ? 28 : v == 1 ? 44 : v == 2 ? 64 : 0;
    if (!skip || e.n < skip) return TC_E_FORMAT;
    span kids = { e.p + skip, e.n - skip }, esds, wave;
    if (!find(kids, "esds", &esds) && !(find(kids, "wave", &wave) && find(wave, "esds", &esds))) return TC_E_FORMAT;
    return parse_esds(esds, t);
}

/* The first edit that is not a pause: where the sound starts and how long it lasts. */
static void parse_elst(span el, track *t)
{
    if (el.n < 8) return;
    int v = el.p[0];
    size_t w = v == 1 ? 20 : 12;
    uint32_t n = rd32(el.p + 4);
    for (uint32_t i = 0; i < n && (el.n - 8) / w > i; i++) {
        const unsigned char *p = el.p + 8 + (size_t)i * w;
        uint64_t dur = v == 1 ? rd64(p) : rd32(p);
        int64_t start = v == 1 ? (int64_t)rd64(p + 8) : (int64_t)(int32_t)rd32(p + 4);
        if (start < 0) continue;
        t->edit_start = start;
        t->edit_len = dur > INT64_MAX ? INT64_MAX : (int64_t)dur;
        return;
    }
}

/* A sound track with AAC-LC: its tables and the rest. */
static int parse_trak(span trak, track *t)
{
    span mdia, hdlr, mdhd, minf, stbl, stsd, edts, elst;
    if (!find(trak, "mdia", &mdia) || !find(mdia, "hdlr", &hdlr) || hdlr.n < 12 || memcmp(hdlr.p + 8, "soun", 4) ||
        !find(mdia, "mdhd", &mdhd))
        return TC_E_FORMAT;
    t->media_scale = time_scale(mdhd);
    if (!t->media_scale || !find(mdia, "minf", &minf) || !find(minf, "stbl", &stbl) || !find(stbl, "stsd", &stsd) ||
        stsd.n < 8 || rd32(stsd.p + 4) < 1)
        return TC_E_FORMAT;
    span entries = { stsd.p + 8, stsd.n - 8 }, e;
    size_t at = 0;
    char type[4];
    if (!next_box(entries, &at, type, &e) || memcmp(type, "mp4a", 4)) return TC_E_FORMAT;
    int rc = parse_mp4a(e, t);
    if (rc != TC_OK) return rc;
    t->co64 = !find(stbl, "stco", &t->stco);
    if (!find(stbl, "stsz", &t->stsz) || !find(stbl, "stsc", &t->stsc) || (t->co64 && !find(stbl, "co64", &t->stco)))
        return TC_E_FORMAT;
    t->edit_start = t->edit_len = -1;
    if (find(trak, "edts", &edts) && find(edts, "elst", &elst)) parse_elst(elst, t);
    return TC_OK;
}

/* iTunSMPB in moov/udta/meta/ilst: the delay and the length. */
static void parse_smpb(span moov, track *t)
{
    span udta, meta, ilst, item;
    if (!find(moov, "udta", &udta) || !find(udta, "meta", &meta) || meta.n < 12) return;
    if (memcmp(meta.p + 4, "hdlr", 4)) {    /* a full box (ISO); QuickTime's has no version and flags */
        meta.p += 4;
        meta.n -= 4;
    }
    if (!find(meta, "ilst", &ilst)) return;
    size_t at = 0;
    char type[4];
    while (next_box(ilst, &at, type, &item)) {
        span name, data;
        if (memcmp(type, "----", 4) || !find(item, "name", &name) || name.n != 12 || memcmp(name.p + 4, "iTunSMPB", 8) ||
            !find(item, "data", &data) || data.n < 8)
            continue;
        char s[200];
        size_t k = data.n - 8 < sizeof s - 1 ? data.n - 8 : sizeof s - 1;
        memcpy(s, data.p + 8, k);
        s[k] = 0;
        unsigned zero, start, pad;
        unsigned long long len;
        if (sscanf(s, "%x %x %x %llx", &zero, &start, &pad, &len) == 4 && len <= (unsigned long long)INT64_MAX) {
            t->smpb_start = start;
            t->smpb_len = (int64_t)len;
        }
        return;
    }
}

/* The moov's first AAC-LC sound track. */
static int parse_moov(span moov, track *t)
{
    memset(t, 0, sizeof *t);
    t->edit_start = t->edit_len = t->smpb_start = t->smpb_len = -1;
    span mvhd, trak;
    if (find(moov, "mvhd", &mvhd)) t->movie_scale = time_scale(mvhd);
    size_t at = 0;
    char type[4];
    int rc = TC_E_FORMAT;
    while (rc != TC_OK && next_box(moov, &at, type, &trak))
        if (!memcmp(type, "trak", 4)) rc = parse_trak(trak, t);
    if (rc == TC_OK) parse_smpb(moov, t);
    return rc;
}

/* x in units of from, in units of to (x >= 0). */
static int64_t rescale(int64_t x, int64_t to, int64_t from)
{
    if (to == from) return x;
    double v = (double)x * (double)to / (double)from;
    return v >= 9e18 ? INT64_MAX : (int64_t)(v + 0.5);
}

int m4a_probe(FILE *f, wav_info *info)
{
    if (!f || !info) return TC_E_ARG;
    unsigned char *moov = NULL;
    size_t len = 0;
    int64_t size = 0;
    track t;
    int rc = read_moov(f, &size, &moov, &len);
    if (rc == TC_OK) rc = parse_moov((span){ moov, len }, &t);
    free(moov);
    if (rc != TC_OK) return rc;
    memset(info, 0, sizeof *info);
    info->format = AF_M4A;
    info->sample_rate = t.rate;
    info->channels = t.channels;
    info->kbps = t.kbps;
    info->frames = -1;
    return TC_OK;
}

/* ---- reader ---- */

struct m4a_reader {
    FILE *f;
    HANDLE_AACDECODER dec;
    int rate, channels;
    int64_t *off;                   /* access units: where they are, their sizes */
    uint16_t *size;
    int64_t n;
    int64_t priming;                /* frames before the sound (the encoder's delay) */
    int64_t total;                  /* frames out */
    int64_t pos;                    /* the frame the next read gives */
    int64_t next;                   /* the access unit decoded next */
    int64_t gpos;                   /* stream position of pcm[pcm_at] (priming included) */
    int pcm_n, pcm_at, nch, odd;
    unsigned char asc[64];          /* the AudioSpecificConfig, for a new decoder */
    unsigned asc_len;
    unsigned char au[MAX_AU];
    INT_PCM pcm[MAX_OUT];
};

/* The access units the tables place inside the file, in order; the first one
 * outside it (or of no or an impossible size) ends them. */
static int build_table(m4a_reader *r, const track *t, int64_t file_size)
{
    span sz = t->stsz, sc = t->stsc, co = t->stco;
    if (sz.n < 12 || sc.n < 8 || co.n < 8) return TC_E_FORMAT;
    uint32_t fixed = rd32(sz.p + 4);
    uint64_t count = rd32(sz.p + 8), w = t->co64 ? 8 : 4;
    if (!fixed && count > (sz.n - 12) / 4) count = (sz.n - 12) / 4;   /* the table is cut short */
    uint64_t chunks = rd32(co.p + 4), nsc = rd32(sc.p + 4);
    if (chunks > (co.n - 8) / w) chunks = (co.n - 8) / w;
    if (nsc > (sc.n - 8) / 12) nsc = (sc.n - 8) / 12;
    if (count > MAX_AUS) return TC_E_FORMAT;
    if (count) {
        r->off = malloc((size_t)count * sizeof *r->off);
        r->size = malloc((size_t)count * sizeof *r->size);
        if (!r->off || !r->size) return TC_E_NOMEM;
    }
    uint64_t k = 0, e = 0;
    int stop = 0;
    for (uint64_t c = 0; c < chunks && k < count && nsc && !stop; c++) {
        while (e + 1 < nsc && rd32(sc.p + 8 + 12 * (e + 1)) <= c + 1) e++;
        uint32_t first = rd32(sc.p + 8 + 12 * e);
        if (first == 0 || first > c + 1) break;                        /* a table out of order */
        uint64_t spc = rd32(sc.p + 8 + 12 * e + 4);
        uint64_t o = t->co64 ? rd64(co.p + 8 + 8 * c) : rd32(co.p + 8 + 4 * c);
        for (uint64_t s = 0; s < spc && k < count; s++) {
            uint64_t size = fixed ? fixed : rd32(sz.p + 12 + 4 * k);
            if (size == 0 || size > MAX_AU || o > (uint64_t)file_size || size > (uint64_t)file_size - o) {
                stop = 1;
                break;
            }
            r->off[k] = (int64_t)o;
            r->size[k] = (uint16_t)size;
            k++;
            o += size;
        }
    }
    r->n = (int64_t)k;
    return count > 0 && k == 0 ? TC_E_FORMAT : TC_OK;   /* sound listed, none of it readable */
}

/* A new decoder for the track. No limiter (it delays the sound and changes its
 * level), no loudness leveling; a damaged access unit is muted, not
 * interpolated (which would delay everything by one). */
static int open_decoder(m4a_reader *r)
{
    if (r->dec) aacDecoder_Close(r->dec);
    UCHAR *conf = r->asc;
    UINT len = r->asc_len;
    r->dec = aacDecoder_Open(TT_MP4_RAW, 1);
    if (!r->dec || aacDecoder_ConfigRaw(r->dec, &conf, &len) != AAC_DEC_OK ||
        aacDecoder_SetParam(r->dec, AAC_PCM_LIMITER_ENABLE, 0) != AAC_DEC_OK ||
        aacDecoder_SetParam(r->dec, AAC_CONCEAL_METHOD, 0) != AAC_DEC_OK) {
        if (r->dec) aacDecoder_Close(r->dec);
        r->dec = NULL;
        return TC_E_FORMAT;
    }
    aacDecoder_SetParam(r->dec, AAC_DRC_REFERENCE_LEVEL, -1);
    return TC_OK;
}

/* Decoding starts again at access unit au, with a new decoder: the same
 * access units then give the same sound wherever a read came from (at low
 * bitrates AAC fills some bands with noise, drawn afresh from there). */
static void restart(m4a_reader *r, int64_t au)
{
    open_decoder(r);                        /* none: silence */
    r->next = au;
    r->gpos = au * FRAME;
    r->pcm_n = r->pcm_at = 0;
}

/* The next access unit decoded into pcm (FRAME frames of nch channels; a
 * damaged one is silence); 0 at the end. */
static int decode_next(m4a_reader *r)
{
    if (r->next >= r->n) return 0;
    int64_t k = r->next++;
    int ok = 0, clean = 0;
    UINT len = r->size[k], valid = len;
    if (r->dec && SEEK64(r->f, r->off[k], SEEK_SET) == 0 && fread(r->au, 1, len, r->f) == len) {
        UCHAR *p = r->au;
        if (aacDecoder_Fill(r->dec, &p, &len, &valid) == AAC_DEC_OK && valid == 0) {
            AAC_DECODER_ERROR e = aacDecoder_DecodeFrame(r->dec, r->pcm, MAX_OUT, 0);
            const CStreamInfo *si = aacDecoder_GetStreamInfo(r->dec);
            if (IS_OUTPUT_VALID(e) && si && si->numChannels >= 1 && si->numChannels <= MAX_CHANNELS) {
                ok = si->frameSize == FRAME && si->sampleRate == r->rate;
                r->odd |= !ok;              /* sound, but not at this rate (SBR, say): not this reader's */
                r->nch = si->numChannels;
            }
            clean = e == AAC_DEC_OK;
        }
    }
    if (!clean && r->dec) aacDecoder_SetParam(r->dec, AAC_TPDEC_CLEAR_BUFFER, 1);   /* nothing of it stays */
    if (!ok) {
        memset(r->pcm, 0, FRAME * sizeof *r->pcm);
        r->nch = 1;
    }
    r->pcm_n = FRAME;
    r->pcm_at = 0;
    return 1;
}

void m4a_reader_close(m4a_reader *r)
{
    if (!r) return;
    if (r->dec) aacDecoder_Close(r->dec);
    if (r->f) fclose(r->f);
    free(r->off);
    free(r->size);
    free(r);
}

int m4a_reader_open(FILE *f, m4a_reader **out, wav_info *info)
{
    if (!f || !out || !info) {
        if (f) fclose(f);
        return TC_E_ARG;
    }
    *out = NULL;
    m4a_reader *r = calloc(1, sizeof *r);
    if (!r) {
        fclose(f);
        return TC_E_NOMEM;
    }
    r->f = f;
    unsigned char *moov = NULL;
    size_t len = 0;
    int64_t size = 0;
    track t;
    int rc = read_moov(f, &size, &moov, &len);
    if (rc == TC_OK) rc = parse_moov((span){ moov, len }, &t);
    if (rc == TC_OK) rc = build_table(r, &t, size);
    free(moov);                             /* the tables were in it: t's spans go with it */
    if (rc == TC_OK) {
        memcpy(r->asc, t.asc, t.asc_len);
        r->asc_len = t.asc_len;
        r->rate = t.rate;
        r->channels = t.channels;
        rc = open_decoder(r);
    }
    if (rc == TC_OK && r->n > 0) {
        /* the first access unit tells the channels when the config does not, and
         * whether the sound comes out at the rate it says */
        decode_next(r);
        if (r->odd) rc = TC_E_FORMAT;
        else if (!r->channels) r->channels = r->nch;
    }
    if (rc == TC_OK) {
        restart(r, 0);
        if (!r->dec) rc = TC_E_NOMEM;
    }
    if (rc != TC_OK) {
        m4a_reader_close(r);
        return rc;
    }
    /* the sound: where the edit list says, else iTunSMPB, else all of it; never past what there is */
    int64_t avail = r->n * FRAME, start = 0, length = -1;
    if (t.edit_start >= 0) start = rescale(t.edit_start, r->rate, t.media_scale);
    else if (t.smpb_start >= 0) start = t.smpb_start;
    if (t.edit_start >= 0 && t.edit_len > 0 && t.movie_scale) length = rescale(t.edit_len, r->rate, t.movie_scale);
    else if (t.smpb_len >= 0) length = t.smpb_len;
    if (start > avail) start = avail;
    if (length < 0 || length > avail - start) length = avail - start;
    r->priming = start;
    r->total = length;
    memset(info, 0, sizeof *info);
    info->sample_rate = r->rate;
    info->channels = r->channels;
    info->bits = 0;
    info->format = AF_M4A;
    info->frames = r->total;
    info->kbps = t.kbps;
    if (!info->kbps && r->n > 0) {          /* not recorded: what it averages */
        double bytes = 0;
        for (int64_t i = 0; i < r->n; i++) bytes += r->size[i];
        info->kbps = (int)(bytes * 8 * r->rate / ((double)r->n * FRAME) / 1000 + 0.5);
    }
    *out = r;
    return TC_OK;
}

int m4a_reader_seek(m4a_reader *r, int64_t frame)
{
    if (!r || frame < 0 || frame > r->total) return TC_E_ARG;
    int64_t g = frame + r->priming;
    r->pos = frame;
    if (g >= r->gpos && g - r->gpos <= NEAR * FRAME) return TC_OK;     /* decoding on gets there */
    int64_t au = g / FRAME - PREROLL;
    restart(r, au > 0 ? au : 0);
    return TC_OK;
}

int64_t m4a_reader_read(m4a_reader *r, float *out, int64_t n)
{
    if (!r || !out || n < 0) return TC_E_ARG;
    if (n > r->total - r->pos) n = r->total - r->pos;
    int64_t done = 0;
    while (done < n) {
        if (r->pcm_at == r->pcm_n && !decode_next(r)) break;
        int64_t want = r->pos + done + r->priming, left = r->pcm_n - r->pcm_at;
        if (r->gpos < want) {               /* before the position asked for: dropped */
            int64_t d = want - r->gpos < left ? want - r->gpos : left;
            r->pcm_at += (int)d;
            r->gpos += d;
            continue;
        }
        int64_t k = left < n - done ? left : n - done;
        int nc = r->nch;
        const INT_PCM *p = r->pcm + (size_t)r->pcm_at * (size_t)nc;
        for (int64_t i = 0; i < k; i++) {
            int s = 0;
            for (int c = 0; c < nc; c++) s += p[i * nc + c];
            out[done + i] = (float)s / (32768.0f * (float)nc);
        }
        r->pcm_at += (int)k;
        r->gpos += k;
        done += k;
    }
    /* the access units ended early: silence up to the length */
    if (done < n) memset(out + done, 0, (size_t)(n - done) * sizeof *out);
    r->pos += n;
    return n;
}
