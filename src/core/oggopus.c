#include "oggopus.h"

#include <ogg/ogg.h>
#include <opus.h>
#include <opus_multistream.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "tcfile.h"

#ifdef _WIN32
#define SEEK64(f, off, wh) _fseeki64((f), (off), (wh))
#define TELL64(f) _ftelli64(f)
#else
#define SEEK64(f, off, wh) fseeko((f), (off), (wh))
#define TELL64(f) ((int64_t)ftello(f))
#endif

#define FRAME 960                   /* 20 ms packets */
#define MAX_PACKET 4000
#define MAX_DECODE 5760             /* 120 ms: the longest packet */
#define MAX_CHANNELS 8
#define PREROLL 3840                /* decoded before a seek target (80 ms, RFC 7845) */
#define PAGE_SPAN OPUS_RATE         /* a page ends after at most about a second */
#define NEAR (2 * OPUS_RATE)        /* seeks this far ahead just decode on */
#define HEADER_PAGES 64             /* the headers must be within these */

static void le16(unsigned char *p, unsigned v) { p[0] = v & 255; p[1] = (v >> 8) & 255; }
static void le32(unsigned char *p, uint32_t v)
{
    p[0] = v & 255; p[1] = (v >> 8) & 255; p[2] = (v >> 16) & 255; p[3] = (v >> 24) & 255;
}
static unsigned rd16(const unsigned char *p) { return p[0] | (p[1] << 8); }
static uint32_t rd32(const unsigned char *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* ---- writer ---- */

struct oggopus_writer {
    FILE *f;
    OpusEncoder *enc;
    ogg_stream_state os;
    int os_init;
    int preskip;
    float frame[FRAME];
    int fill;
    int64_t in;                     /* samples given */
    int64_t coded;                  /* samples in the packets made */
    int64_t paged;                  /* position at the end of the last page written */
    int64_t packetno;
    unsigned char pkt[2][MAX_PACKET];
    int held, held_len;             /* a packet waits (the last one ends the stream) */
    int err;
};

static int write_pages(oggopus_writer *w, int flush)
{
    ogg_page og;
    for (;;) {
        int got = flush || w->coded - w->paged >= PAGE_SPAN ? ogg_stream_flush(&w->os, &og)
                                                            : ogg_stream_pageout(&w->os, &og);
        if (!got) return TC_OK;
        if (fwrite(og.header, 1, (size_t)og.header_len, w->f) != (size_t)og.header_len ||
            fwrite(og.body, 1, (size_t)og.body_len, w->f) != (size_t)og.body_len)
            return w->err = TC_E_IO;
        if (ogg_page_granulepos(&og) >= 0) w->paged = ogg_page_granulepos(&og);
    }
}

static int put_packet(oggopus_writer *w, unsigned char *data, int len, int64_t granule, int bos, int eos, int flush)
{
    ogg_packet op;
    memset(&op, 0, sizeof op);
    op.packet = data;
    op.bytes = len;
    op.b_o_s = bos;
    op.e_o_s = eos;
    op.granulepos = granule;
    op.packetno = w->packetno++;
    if (ogg_stream_packetin(&w->os, &op) != 0) return w->err = TC_E_NOMEM;
    return write_pages(w, flush);
}

/* Encodes the full frame; the packet before it goes into the stream. */
static int encode_frame(oggopus_writer *w)
{
    int next = !w->held;
    int len = opus_encode_float(w->enc, w->frame, FRAME, w->pkt[next], MAX_PACKET);
    if (len < 0) return w->err = TC_E_FORMAT;
    w->coded += FRAME;
    if (w->held_len > 0 && put_packet(w, w->pkt[w->held], w->held_len, w->coded - FRAME, 0, 0, 0) != TC_OK)
        return w->err;
    w->held = next;
    w->held_len = len;
    w->fill = 0;
    return TC_OK;
}

static void free_writer(oggopus_writer *w)
{
    if (w->enc) opus_encoder_destroy(w->enc);
    if (w->os_init) ogg_stream_clear(&w->os);
    if (w->f) fclose(w->f);
    free(w);
}

int oggopus_writer_open(const char *path, int sample_rate, int kbps, oggopus_writer **out)
{
    if (!path || !out || kbps <= 0) return TC_E_ARG;
    *out = NULL;
    if (sample_rate != OPUS_RATE) return TC_E_FORMAT;
    oggopus_writer *w = calloc(1, sizeof *w);
    if (!w) return TC_E_NOMEM;
    int e = 0;
    w->enc = opus_encoder_create(OPUS_RATE, 1, OPUS_APPLICATION_AUDIO, &e);
    if (!w->enc || e != OPUS_OK || opus_encoder_ctl(w->enc, OPUS_SET_BITRATE(kbps * 1000)) != OPUS_OK ||
        opus_encoder_ctl(w->enc, OPUS_SET_VBR(1)) != OPUS_OK ||
        opus_encoder_ctl(w->enc, OPUS_GET_LOOKAHEAD(&w->preskip)) != OPUS_OK) {
        free_writer(w);
        return TC_E_FORMAT;
    }
    if (ogg_stream_init(&w->os, (int)((uint32_t)time(NULL) ^ (uint32_t)(uintptr_t)w)) != 0) {
        free_writer(w);
        return TC_E_NOMEM;
    }
    w->os_init = 1;
    w->f = tc_fopen(path, "wb");
    if (!w->f) {
        free_writer(w);
        return TC_E_IO;
    }
    /* OpusHead: version 1, mono, the pre-skip, 48 kHz input, no gain, channel mapping 0 */
    unsigned char head[19];
    memcpy(head, "OpusHead", 8);
    head[8] = 1;
    head[9] = 1;
    le16(head + 10, (unsigned)w->preskip);
    le32(head + 12, OPUS_RATE);
    le16(head + 16, 0);
    head[18] = 0;
    /* OpusTags: the library's version and the bitrate asked for */
    const char *vendor = opus_get_version_string();
    char opt[64];
    snprintf(opt, sizeof opt, "ENCODER_OPTIONS=--bitrate %d", kbps);
    size_t vl = strlen(vendor), ol = strlen(opt), tl = 8 + 4 + vl + 4 + 4 + ol;
    unsigned char *tags = malloc(tl);
    int rc = tags ? TC_OK : TC_E_NOMEM;
    if (tags) {
        memcpy(tags, "OpusTags", 8);
        le32(tags + 8, (uint32_t)vl);
        memcpy(tags + 12, vendor, vl);
        le32(tags + 12 + vl, 1);
        le32(tags + 16 + vl, (uint32_t)ol);
        memcpy(tags + 20 + vl, opt, ol);
        rc = put_packet(w, head, sizeof head, 0, 1, 0, 1);
        if (rc == TC_OK) rc = put_packet(w, tags, (int)tl, 0, 0, 0, 1);
        free(tags);
    }
    if (rc != TC_OK) {
        free_writer(w);
        return rc;
    }
    *out = w;
    return TC_OK;
}

int oggopus_writer_append(oggopus_writer *w, const float *x, int64_t n)
{
    if (!w || (!x && n > 0) || n < 0) return TC_E_ARG;
    if (w->err) return w->err;
    for (int64_t i = 0; i < n; i++) {
        float v = x[i];
        w->frame[w->fill++] = v > 1 ? 1 : v >= -1 ? v : v < -1 ? -1 : 0;     /* NaN: silence */
        if (w->fill == FRAME && encode_frame(w) != TC_OK) return w->err;
    }
    w->in += n;
    return TC_OK;
}

int oggopus_writer_close(oggopus_writer *w)
{
    if (!w) return TC_E_ARG;
    int rc = w->err;
    /* every input sample must come out after the pre-skip: pad with silence that far */
    while (rc == TC_OK && (w->coded < w->in + w->preskip || !w->held_len)) {
        memset(w->frame + w->fill, 0, (size_t)(FRAME - w->fill) * sizeof *w->frame);
        w->fill = FRAME;
        rc = encode_frame(w);
    }
    /* the last packet: its position ends the sound where the input ended */
    if (rc == TC_OK) rc = put_packet(w, w->pkt[w->held], w->held_len, w->in + w->preskip, 0, 1, 1);
    if (rc == TC_OK && tc_fsync(w->f) != 0) rc = TC_E_IO;
    if (fclose(w->f) != 0 && rc == TC_OK) rc = TC_E_IO;
    w->f = NULL;
    free_writer(w);
    return rc;
}

/* ---- pages from a file ---- */

typedef struct {
    FILE *f;
    ogg_sync_state oy;
    int64_t off;                    /* file offset of the first byte not yet made into a page */
} pager;

static void pager_at(pager *p, int64_t off)
{
    ogg_sync_reset(&p->oy);
    p->off = off;
    SEEK64(p->f, off, SEEK_SET);
}

/* The next whole page (CRC checked) and where it starts; 0 at the end of the file. */
static int pager_next(pager *p, ogg_page *og, int64_t *at)
{
    for (;;) {
        long n = ogg_sync_pageseek(&p->oy, og);
        if (n > 0) {
            if (at) *at = p->off;
            p->off += n;
            return 1;
        }
        if (n < 0) {
            p->off += -n;                   /* not a page: skipped */
            continue;
        }
        char *buf = ogg_sync_buffer(&p->oy, 16384);
        if (!buf) return 0;
        size_t got = fread(buf, 1, 16384, p->f);
        if (got == 0) return 0;
        ogg_sync_wrote(&p->oy, (long)got);
    }
}

typedef struct {
    int channels, preskip, gain, streams, coupled;
    unsigned char map[MAX_CHANNELS];
    int kbps;                       /* from OpusTags; 0: not there */
} opus_head;

static int parse_head(const ogg_packet *op, opus_head *h)
{
    const unsigned char *p = op->packet;
    if (op->bytes < 19 || memcmp(p, "OpusHead", 8) || (p[8] & 0xF0)) return TC_E_FORMAT;
    h->channels = p[9];
    h->preskip = (int)rd16(p + 10);
    h->gain = (int16_t)rd16(p + 16);
    if (h->channels < 1 || h->channels > MAX_CHANNELS) return TC_E_FORMAT;
    if (p[18] == 0) {
        if (h->channels > 2) return TC_E_FORMAT;
        h->streams = 1;
        h->coupled = h->channels - 1;
        h->map[0] = 0;
        h->map[1] = 1;
    } else if (p[18] == 1) {
        if (op->bytes < 21 + h->channels) return TC_E_FORMAT;
        h->streams = p[19];
        h->coupled = p[20];
        if (h->streams < 1 || h->coupled > h->streams || h->streams + h->coupled > 255) return TC_E_FORMAT;
        for (int c = 0; c < h->channels; c++) {
            h->map[c] = p[21 + c];
            if (h->map[c] != 255 && h->map[c] >= h->streams + h->coupled) return TC_E_FORMAT;
        }
    } else {
        return TC_E_FORMAT;
    }
    return TC_OK;
}

/* "ENCODER_OPTIONS=--bitrate N" among the comments: N. */
static int parse_tags(const ogg_packet *op)
{
    const unsigned char *p = op->packet, *end = p + op->bytes;
    if (op->bytes < 16 || memcmp(p, "OpusTags", 8)) return -1;
    uint32_t vl = rd32(p + 8);
    if (vl > (uint32_t)(end - p) - 16) return -1;
    p += 12 + vl;
    uint32_t n = rd32(p);
    p += 4;
    for (uint32_t i = 0; i < n && end - p >= 4; i++) {
        uint32_t l = rd32(p);
        p += 4;
        if (l > (uint32_t)(end - p)) return 0;
        const char *key = "ENCODER_OPTIONS=";
        size_t kl = strlen(key);
        if (l > kl && l < 200 && !memcmp(p, key, kl)) {
            char v[200];
            memcpy(v, p + kl, l - kl);
            v[l - kl] = 0;
            const char *b = strstr(v, "--bitrate ");
            if (b) return atoi(b + 10) > 0 ? atoi(b + 10) : 0;
        }
        p += l;
    }
    return 0;
}

/* OpusHead and OpusTags from the start of the file. On success os is set up
 * for the stream and *audio is where its audio pages begin. */
static int read_headers(pager *p, ogg_stream_state *os, int *os_init, opus_head *h, int64_t *audio)
{
    ogg_page og;
    ogg_packet op;
    if (!pager_next(p, &og, NULL) || !ogg_page_bos(&og)) return TC_E_FORMAT;
    if (ogg_stream_init(os, ogg_page_serialno(&og)) != 0) return TC_E_NOMEM;
    *os_init = 1;
    if (ogg_stream_pagein(os, &og) != 0 || ogg_stream_packetout(os, &op) != 1) return TC_E_FORMAT;
    int rc = parse_head(&op, h);
    if (rc != TC_OK) return rc;
    for (int pages = 0; pages < HEADER_PAGES; pages++) {
        if (!pager_next(p, &og, NULL)) return TC_E_FORMAT;
        if (ogg_page_serialno(&og) != os->serialno) continue;
        if (ogg_stream_pagein(os, &og) != 0) return TC_E_FORMAT;
        int got = ogg_stream_packetout(os, &op);
        if (got < 0) return TC_E_FORMAT;
        if (got == 1) {
            int k = parse_tags(&op);
            if (k < 0) return TC_E_FORMAT;
            h->kbps = k;
            *audio = p->off;                /* audio starts on a page of its own */
            return TC_OK;
        }
    }
    return TC_E_FORMAT;
}

int oggopus_probe_kbps(FILE *f)
{
    pager p = { f, { 0 }, 0 };
    ogg_stream_state os;
    int os_init = 0, kbps = 0;
    opus_head h;
    int64_t audio;
    memset(&h, 0, sizeof h);
    if (!f || ogg_sync_init(&p.oy) != 0) return 0;
    pager_at(&p, 0);
    if (read_headers(&p, &os, &os_init, &h, &audio) == TC_OK) kbps = h.kbps;
    if (os_init) ogg_stream_clear(&os);
    ogg_sync_clear(&p.oy);
    return kbps;
}

/* ---- reader ---- */

struct oggopus_reader {
    pager pg;
    ogg_stream_state os;
    int os_init;
    OpusMSDecoder *dec;
    opus_head h;
    int64_t audio;                  /* first audio page */
    int64_t *pg_off, *pg_end;       /* pages where a packet ends: start, position at their end */
    int npg;
    int64_t start;                  /* stream position of the first sample decoded (RFC 7845 4.5: 0 but
                                       for a stream cut out of a longer one) */
    int64_t total;                  /* frames out (after the pre-skip and the end trimming) */
    int64_t pos;                    /* the frame the next read gives */
    int64_t gpos;                   /* stream position of pcm[pcm_at] (pre-skip and start included) */
    int pcm_n, pcm_at;
    float pcm[MAX_DECODE * MAX_CHANNELS];
};

/* Decoding starts again at the start of the audio (idx < 0) or after index page idx. */
static void restart(oggopus_reader *r, int idx)
{
    ogg_stream_reset(&r->os);
    opus_multistream_decoder_ctl(r->dec, OPUS_RESET_STATE);
    r->pcm_n = r->pcm_at = 0;
    if (idx < 0) {
        pager_at(&r->pg, r->audio);
        r->gpos = r->start;
        return;
    }
    pager_at(&r->pg, r->pg_off[idx]);
    ogg_page og;
    ogg_packet op;
    if (pager_next(&r->pg, &og, NULL) && ogg_stream_pagein(&r->os, &og) == 0)
        while (ogg_stream_packetout(&r->os, &op) != 0) {}    /* they end before the position below */
    r->gpos = r->pg_end[idx];
}

/* The next packet decoded into pcm; 0 at the end. */
static int decode_next(oggopus_reader *r)
{
    ogg_packet op;
    for (;;) {
        int got = ogg_stream_packetout(&r->os, &op);
        if (got == 1) break;
        if (got < 0) continue;              /* a gap: go on with what follows */
        ogg_page og;
        if (!pager_next(&r->pg, &og, NULL)) return 0;
        if (ogg_page_serialno(&og) == r->os.serialno) ogg_stream_pagein(&r->os, &og);
    }
    int n = opus_multistream_decode_float(r->dec, op.packet, (opus_int32)op.bytes, r->pcm, MAX_DECODE, 0);
    if (n < 0) {
        /* a damaged packet: concealed for as long as it says it lasts */
        n = op.bytes > 0 ? opus_packet_get_nb_samples(op.packet, (opus_int32)op.bytes, OPUS_RATE) : 0;
        if (n <= 0 || n > MAX_DECODE) n = FRAME;
        if (opus_multistream_decode_float(r->dec, NULL, 0, r->pcm, n, 0) != n)
            memset(r->pcm, 0, (size_t)n * (size_t)r->h.channels * sizeof *r->pcm);
    }
    r->pcm_n = n;
    r->pcm_at = 0;
    return 1;
}

/* Where the stream starts (RFC 7845 4.5): the granule position of the first page where a packet
 * ends, less the samples of the packets that end by then. More than 0 for a stream cut out of a
 * longer one (no gap of silence before it, the positions are counted from there); never less
 * than 0 (that page trims its end instead). first_g: that page's granule position. */
static int64_t start_of(oggopus_reader *r, int64_t first_g)
{
    ogg_stream_state os;
    if (ogg_stream_init(&os, r->os.serialno) != 0) return 0;
    pager_at(&r->pg, r->audio);
    int64_t samples = 0, g = -1;
    ogg_page og;
    ogg_packet op;
    while (g < 0 && pager_next(&r->pg, &og, NULL)) {
        if (ogg_page_serialno(&og) != os.serialno || ogg_stream_pagein(&os, &og) != 0) continue;
        int got;
        while ((got = ogg_stream_packetout(&os, &op)) != 0) {
            if (got < 0 || op.bytes <= 0) continue;
            int n = opus_packet_get_nb_samples(op.packet, (opus_int32)op.bytes, OPUS_RATE);
            if (n > 0) samples += n;
        }
        g = ogg_page_granulepos(&og);
    }
    ogg_stream_clear(&os);
    if (g != first_g) return 0;             /* not the page the index starts with: as before */
    return g - samples > 0 ? g - samples : 0;
}

void oggopus_reader_close(oggopus_reader *r)
{
    if (!r) return;
    if (r->dec) opus_multistream_decoder_destroy(r->dec);
    if (r->os_init) ogg_stream_clear(&r->os);
    ogg_sync_clear(&r->pg.oy);
    if (r->pg.f) fclose(r->pg.f);
    free(r->pg_off);
    free(r->pg_end);
    free(r);
}

int oggopus_reader_open(FILE *f, oggopus_reader **out, wav_info *info)
{
    if (!f || !out || !info) {
        if (f) fclose(f);
        return TC_E_ARG;
    }
    *out = NULL;
    oggopus_reader *r = calloc(1, sizeof *r);
    if (!r) {
        fclose(f);
        return TC_E_NOMEM;
    }
    r->pg.f = f;
    ogg_sync_init(&r->pg.oy);
    pager_at(&r->pg, 0);
    int rc = read_headers(&r->pg, &r->os, &r->os_init, &r->h, &r->audio);
    /* the index: every page of the stream where a packet ends, in order */
    int cap = 0;
    ogg_page og;
    int64_t at, last = 0, size = 0;
    while (rc == TC_OK && pager_next(&r->pg, &og, &at)) {
        int64_t g = ogg_page_granulepos(&og);
        if (ogg_page_serialno(&og) != r->os.serialno || g < 0 || g < last) continue;
        if (r->npg == cap) {
            cap = cap ? 2 * cap : 256;
            int64_t *a = realloc(r->pg_off, (size_t)cap * sizeof *a);
            int64_t *b = a ? realloc(r->pg_end, (size_t)cap * sizeof *b) : NULL;
            if (a) r->pg_off = a;
            if (b) r->pg_end = b;
            if (!a || !b) {
                rc = TC_E_NOMEM;
                break;
            }
        }
        r->pg_off[r->npg] = at;
        r->pg_end[r->npg++] = last = g;
        size = at + og.header_len + og.body_len;
    }
    if (rc == TC_OK) {
        int e = 0;
        r->dec = opus_multistream_decoder_create(OPUS_RATE, r->h.channels, r->h.streams, r->h.coupled, r->h.map, &e);
        if (!r->dec || e != OPUS_OK) rc = TC_E_FORMAT;
        else if (r->h.gain) opus_multistream_decoder_ctl(r->dec, OPUS_SET_GAIN(r->h.gain));
    }
    if (rc != TC_OK) {
        oggopus_reader_close(r);
        return rc;
    }
    r->start = r->npg > 0 ? start_of(r, r->pg_end[0]) : 0;
    r->total = last > r->start + r->h.preskip ? last - r->start - r->h.preskip : 0;
    restart(r, -1);
    memset(info, 0, sizeof *info);
    info->sample_rate = OPUS_RATE;
    info->channels = r->h.channels;
    info->bits = 0;
    info->format = AF_OPUS;
    info->frames = r->total;
    info->kbps = r->h.kbps;
    if (!info->kbps && r->total > 0)        /* not recorded: what it averages */
        info->kbps = (int)((double)(size - r->audio) * 8 * OPUS_RATE / (double)r->total / 1000 + 0.5);
    *out = r;
    return TC_OK;
}

int oggopus_reader_seek(oggopus_reader *r, int64_t frame)
{
    if (!r || frame < 0 || frame > r->total) return TC_E_ARG;
    int64_t g = frame + r->h.preskip + r->start;
    r->pos = frame;
    if (g >= r->gpos && g - r->gpos <= NEAR) return TC_OK;     /* decoding on gets there */
    /* the last page ending at least PREROLL before it: from there the decoder has settled */
    int lo = 0, hi = r->npg - 1, idx = -1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (r->pg_end[mid] <= g - PREROLL) {
            idx = mid;
            lo = mid + 1;
        } else {
            hi = mid - 1;
        }
    }
    restart(r, idx);
    return TC_OK;
}

int64_t oggopus_reader_read(oggopus_reader *r, float *out, int64_t n)
{
    if (!r || !out || n < 0) return TC_E_ARG;
    if (n > r->total - r->pos) n = r->total - r->pos;
    int64_t done = 0;
    int nc = r->h.channels;
    while (done < n) {
        if (r->pcm_at == r->pcm_n && !decode_next(r)) break;
        int64_t want = r->pos + done + r->h.preskip + r->start, left = r->pcm_n - r->pcm_at;
        if (r->gpos < want) {               /* before the position asked for: dropped */
            int64_t d = want - r->gpos < left ? want - r->gpos : left;
            r->pcm_at += (int)d;
            r->gpos += d;
            continue;
        }
        int64_t k = left < n - done ? left : n - done;
        const float *p = r->pcm + (size_t)r->pcm_at * nc;
        if (nc == 1) {
            memcpy(out + done, p, (size_t)k * sizeof *out);
        } else {
            for (int64_t i = 0; i < k; i++) {
                double s = 0;
                for (int c = 0; c < nc; c++) s += p[i * nc + c];
                out[done + i] = (float)(s / nc);
            }
        }
        r->pcm_at += (int)k;
        r->gpos += k;
        done += k;
    }
    /* the stream ended early (damage): silence up to its length */
    if (done < n) memset(out + done, 0, (size_t)(n - done) * sizeof *out);
    r->pos += n;
    return n;
}
