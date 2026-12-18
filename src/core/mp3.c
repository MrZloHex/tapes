#include "mp3.h"

#include <lame.h>
#include <dr_mp3.h>
#include <math.h>
#include <stdarg.h>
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

#define IN_CHUNK 4096                       /* frames handed to LAME at a time */
#define OUT_CAP (IN_CHUNK * 5 / 4 + 7200)  /* LAME's worst case for that */

/* ---- writer ---- */

struct mp3_writer {
    FILE *f;
    lame_global_flags *gf;
    float in[IN_CHUNK];
    unsigned char out[OUT_CAP];
    int err;
};

static void quiet(const char *format, va_list ap)
{
    (void)format;
    (void)ap;
}

int mp3_writer_open(const char *path, int sample_rate, int kbps, mp3_writer **out)
{
    if (!path || !out || kbps <= 0) return TC_E_ARG;
    *out = NULL;
    if (sample_rate != 32000 && sample_rate != 44100 && sample_rate != 48000) return TC_E_FORMAT;
    mp3_writer *w = calloc(1, sizeof *w);
    if (!w) return TC_E_NOMEM;
    w->gf = lame_init();
    if (!w->gf) {
        free(w);
        return TC_E_NOMEM;
    }
    lame_set_errorf(w->gf, quiet);
    lame_set_debugf(w->gf, quiet);
    lame_set_msgf(w->gf, quiet);
    int ok = lame_set_in_samplerate(w->gf, sample_rate) == 0 && lame_set_out_samplerate(w->gf, sample_rate) == 0 &&
             lame_set_num_channels(w->gf, 1) == 0 && lame_set_mode(w->gf, MONO) == 0 &&
             lame_set_VBR(w->gf, vbr_off) == 0 && lame_set_brate(w->gf, kbps) == 0 &&
             lame_set_bWriteVbrTag(w->gf, 1) == 0 && lame_init_params(w->gf) >= 0 &&
             lame_get_out_samplerate(w->gf) == sample_rate && lame_get_brate(w->gf) == kbps;
    if (!ok) {
        lame_close(w->gf);
        free(w);
        return TC_E_FORMAT;
    }
    w->f = tc_fopen(path, "wb");
    if (!w->f) {
        lame_close(w->gf);
        free(w);
        return TC_E_IO;
    }
    *out = w;
    return TC_OK;
}

static int put(mp3_writer *w, int n)
{
    if (n < 0) return w->err = TC_E_FORMAT;
    if (n > 0 && fwrite(w->out, 1, (size_t)n, w->f) != (size_t)n) return w->err = TC_E_IO;
    return TC_OK;
}

int mp3_writer_append(mp3_writer *w, const float *x, int64_t n)
{
    if (!w || (!x && n > 0) || n < 0) return TC_E_ARG;
    if (w->err) return w->err;
    while (n > 0) {
        int k = n < IN_CHUNK ? (int)n : IN_CHUNK;
        for (int i = 0; i < k; i++) {       /* full scale at most, as the WAV writer clips */
            float v = x[i];
            w->in[i] = v > 1 ? 1 : v >= -1 ? v : v < -1 ? -1 : 0;
        }
        if (put(w, lame_encode_buffer_ieee_float(w->gf, w->in, w->in, k, w->out, OUT_CAP)) != TC_OK) return w->err;
        x += k;
        n -= k;
    }
    return TC_OK;
}

int mp3_writer_close(mp3_writer *w)
{
    if (!w) return TC_E_ARG;
    int rc = w->err;
    if (rc == TC_OK) rc = put(w, lame_encode_flush(w->gf, w->out, OUT_CAP));
    if (rc == TC_OK) {
        /* the LAME tag goes where LAME left room for it: the first frame (no ID3v2 before it) */
        size_t n = lame_get_lametag_frame(w->gf, w->out, OUT_CAP);
        if (n > OUT_CAP) rc = TC_E_FORMAT;
        else if (n > 0 && (SEEK64(w->f, 0, SEEK_SET) != 0 || fwrite(w->out, 1, n, w->f) != n)) rc = TC_E_IO;
    }
    if (rc == TC_OK && tc_fsync(w->f) != 0) rc = TC_E_IO;
    if (fclose(w->f) != 0 && rc == TC_OK) rc = TC_E_IO;
    lame_close(w->gf);
    free(w);
    return rc;
}

/* ---- reader ---- */

struct mp3_reader {
    FILE *f;
    drmp3 mp3;
    drmp3_seek_point *pts;
    int channels;
    int64_t frames, pos;
    int64_t at;                         /* where dr_mp3 is (it may be short of pos at the end) */
    float buf[MP3_FRAME * 2];
};

static size_t on_read(void *ud, void *out, size_t n)
{
    mp3_reader *r = ud;
    return fread(out, 1, n, r->f);
}

static drmp3_bool32 on_seek(void *ud, int offset, drmp3_seek_origin origin)
{
    mp3_reader *r = ud;
    int wh = origin == DRMP3_SEEK_SET ? SEEK_SET : origin == DRMP3_SEEK_CUR ? SEEK_CUR : SEEK_END;
    return SEEK64(r->f, (int64_t)offset, wh) == 0;
}

static drmp3_bool32 on_tell(void *ud, drmp3_int64 *cursor)
{
    mp3_reader *r = ud;
    int64_t p = TELL64(r->f);
    if (p < 0) return DRMP3_FALSE;
    *cursor = p;
    return DRMP3_TRUE;
}

static const int KBPS1[16] = { 0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 0 };
static const int KBPS2[16] = { 0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160, 0 };

int mp3_probe_kbps(FILE *f, int *vbr)
{
    unsigned char b[4096];
    int64_t start = 0;
    if (vbr) *vbr = 0;
    if (!f || SEEK64(f, 0, SEEK_SET) != 0) return 0;
    size_t n = fread(b, 1, 10, f);
    if (n == 10 && !memcmp(b, "ID3", 3) && !((b[6] | b[7] | b[8] | b[9]) & 0x80)) {
        start = 10 + ((int64_t)b[6] << 21 | b[7] << 14 | b[8] << 7 | b[9]) + (b[5] & 0x10 ? 10 : 0);
    }
    if (SEEK64(f, start, SEEK_SET) != 0) return 0;
    n = fread(b, 1, sizeof b, f);
    for (size_t i = 0; i + 4 <= n; i++) {
        const unsigned char *h = b + i;
        int ver = (h[1] >> 3) & 3, layer = (h[1] >> 1) & 3, bi = h[2] >> 4, si = (h[2] >> 2) & 3;
        if (h[0] != 0xFF || (h[1] & 0xE0) != 0xE0 || ver == 1 || layer != 1 || bi == 0 || bi == 15 || si == 3)
            continue;
        if (vbr) {
            for (size_t k = i + 13; k + 4 <= n && k < i + 40; k++)
                if (!memcmp(b + k, "Xing", 4)) *vbr = 1;
        }
        return ver == 3 ? KBPS1[bi] : KBPS2[bi];
    }
    return 0;
}

int mp3_reader_open(FILE *f, mp3_reader **out, wav_info *info)
{
    if (!f || !out || !info) {
        if (f) fclose(f);
        return TC_E_ARG;
    }
    *out = NULL;
    mp3_reader *r = calloc(1, sizeof *r);
    if (!r) {
        fclose(f);
        return TC_E_NOMEM;
    }
    r->f = f;
    int vbr = 0, kbps = mp3_probe_kbps(f, &vbr);
    if (SEEK64(f, 0, SEEK_SET) != 0 || !kbps || !drmp3_init(&r->mp3, on_read, on_seek, on_tell, NULL, r, NULL)) {
        fclose(f);
        free(r);
        return TC_E_FORMAT;
    }
    int rc = TC_OK;
    drmp3_uint64 mp3_frames = 0, raw = 0;
    if (r->mp3.channels < 1 || r->mp3.channels > 2 || r->mp3.sampleRate == 0) rc = TC_E_FORMAT;
    /* what the file really holds; the LAME tag may promise more if it was cut */
    else if (!drmp3_get_mp3_and_pcm_frame_count(&r->mp3, &mp3_frames, &raw)) rc = TC_E_IO;
    else if (mp3_frames == 0) rc = TC_E_FORMAT;
    if (rc == TC_OK) {
        int64_t have = (int64_t)raw - r->mp3.delayInPCMFrames;
        if (r->mp3.totalPCMFrameCount != DRMP3_UINT64_MAX) {
            int64_t said = (int64_t)drmp3_get_pcm_frame_count(&r->mp3);
            if (said < have) have = said;
        }
        r->frames = have > 0 ? have : 0;
        /* a seek point about every second, so a seek decodes little */
        drmp3_uint32 n = (drmp3_uint32)(mp3_frames / 40 + 1);
        r->pts = malloc(n * sizeof *r->pts);
        if (!r->pts) rc = TC_E_NOMEM;
        else if (!drmp3_calculate_seek_points(&r->mp3, &n, r->pts) || !drmp3_bind_seek_table(&r->mp3, n, r->pts))
            rc = TC_E_IO;
    }
    if (rc == TC_OK && !drmp3_seek_to_pcm_frame(&r->mp3, 0)) rc = TC_E_IO;
    if (rc != TC_OK) {
        mp3_reader_close(r);
        return rc;
    }
    r->channels = (int)r->mp3.channels;
    memset(info, 0, sizeof *info);
    info->sample_rate = (int)r->mp3.sampleRate;
    info->channels = r->channels;
    info->bits = 0;
    info->format = AF_MP3;
    info->frames = r->frames;
    info->kbps = vbr && r->frames > 0 ? 0 : kbps;
    if (vbr && r->frames > 0 && SEEK64(f, 0, SEEK_END) == 0) {
        int64_t size = TELL64(f);
        info->kbps = (int)llround((double)size * 8 * info->sample_rate / r->frames / 1000);
        drmp3_seek_to_pcm_frame(&r->mp3, 0);
    }
    *out = r;
    return TC_OK;
}

int mp3_reader_seek(mp3_reader *r, int64_t frame)
{
    if (!r || frame < 0 || frame > r->frames) return TC_E_ARG;
    if (!drmp3_seek_to_pcm_frame(&r->mp3, (drmp3_uint64)frame)) return TC_E_IO;
    r->pos = r->at = frame;
    return TC_OK;
}

int64_t mp3_reader_read(mp3_reader *r, float *out, int64_t n)
{
    if (!r || !out || n < 0) return TC_E_ARG;
    if (n > r->frames - r->pos) n = r->frames - r->pos;
    int64_t done = 0;
    while (done < n) {
        int64_t k = n - done < MP3_FRAME ? n - done : MP3_FRAME, got = 0;
        if (r->at == r->pos) got = (int64_t)drmp3_read_pcm_frames_f32(&r->mp3, (drmp3_uint64)k, r->buf);
        if (got <= 0) {
            /* the decoder has no more (damaged frames were skipped): silence up to the length */
            memset(out + done, 0, (size_t)(n - done) * sizeof *out);
            r->pos += n - done;
            return n;
        }
        if (r->channels == 1) memcpy(out + done, r->buf, (size_t)got * sizeof *out);
        else
            for (int64_t i = 0; i < got; i++) out[done + i] = (float)(((double)r->buf[2 * i] + r->buf[2 * i + 1]) / 2);
        done += got;
        r->pos += got;
        r->at += got;
    }
    return done;
}

void mp3_reader_close(mp3_reader *r)
{
    if (!r) return;
    drmp3_uninit(&r->mp3);
    free(r->pts);
    if (r->f) fclose(r->f);
    free(r);
}
