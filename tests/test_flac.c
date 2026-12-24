/* FLAC originals (src/core/flac.c through wav.h): the same samples as WAV,
 * what a crash or a cut leaves, damaged and malformed files, and (when the
 * flac tool or ffmpeg is installed) the files checked by another decoder. */
#include <stdlib.h>
#include <string.h>

#include "store.h"
#include "testutil.h"
#include "wav.h"

#define SR 48000
#define BLOCK 4096                  /* FLAC_BLOCK (src/core/flac.h) */
#define WPATH "test_flac_tmp.wav"
#define FPATH "test_flac_tmp.flac"
#define CPATH "test_flac_cut.flac"
#define XPATH "test_flac_ext.raw"

#ifdef _WIN32
#define DEVNULL "NUL"
#else
#define DEVNULL "/dev/null"
#endif

static unsigned char *slurp(const char *path, int64_t *len)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    unsigned char *p = malloc((size_t)n + 1);
    if (p && fread(p, 1, (size_t)n, f) != (size_t)n) { free(p); p = NULL; }
    fclose(f);
    *len = n;
    return p;
}

static void spit(const char *path, const unsigned char *p, int64_t len)
{
    FILE *f = fopen(path, "wb");
    if (!f) return;
    if (len > 0) fwrite(p, 1, (size_t)len, f);
    fclose(f);
}

/* What the readers give for x at `bits`: the stored integer over full scale. */
static float stored(float x, int bits)
{
    return (float)(wav_sample(x, bits) / (bits == 16 ? 32768.0 : 8388608.0));
}

/* Writes x[0, n) in pieces of 1, 2, 3, ... frames (uneven, across block ends). */
static int write_file(const char *path, int format, int bits, int rate, const float *x, int64_t n)
{
    wav_writer *w;
    int rc = wav_writer_open_format(path, rate, bits, format, &w);
    if (rc != TC_OK) return rc;
    int64_t piece = 1;
    for (int64_t i = 0; i < n && rc == TC_OK; i += piece, piece = piece * 3 + 1)
        rc = wav_writer_append(w, x + i, i + piece <= n ? piece : n - i);
    if (rc == TC_OK && wav_writer_frames(w) != n) rc = TC_E_IO;
    int rc2 = wav_writer_close(w);
    return rc != TC_OK ? rc : rc2;
}

/* The first audio frame: after the metadata blocks. */
static int64_t audio_start(const unsigned char *p, int64_t len)
{
    int64_t at = 4;
    for (;;) {
        if (at + 4 > len) return -1;
        int last = p[at] & 0x80;
        at += 4 + ((int64_t)p[at + 1] << 16 | (int64_t)p[at + 2] << 8 | p[at + 3]);
        if (last) return at;
    }
}

static uint64_t si_total(const unsigned char *p)
{
    const unsigned char *s = p + 8;
    return (uint64_t)(s[13] & 15) << 32 | (uint64_t)s[14] << 24 | (uint64_t)s[15] << 16 | (uint64_t)s[16] << 8 | s[17];
}

/* ---- the same samples as WAV ---- */

enum { SIG_SILENCE, SIG_FULL, SIG_OVER, SIG_NOISE, SIG_SPEECH, SIG_DC, SIG_COUNT };

static void make_signal(float *x, int64_t n, int kind)
{
    for (int64_t i = 0; i < n; i++) x[i] = 0;
    switch (kind) {
    case SIG_FULL:      /* full scale both ways, and the steps just below it */
        for (int64_t i = 0; i < n; i++) {
            static const float v[6] = { 1.0f, -1.0f, 0.99999994f, -0.99999994f, 0.9999695f, -0.9999999f };
            x[i] = v[i % 6];
        }
        break;
    case SIG_OVER: {    /* beyond full scale: clipped, never wrapped */
        static const float v[8] = { 2.0f, -2.0f, 1.5f, -1e9f, (float)HUGE_VAL, (float)-HUGE_VAL, 1.0000001f, NAN };
        for (int64_t i = 0; i < n; i++) x[i] = (i & 1) ? v[(i / 2) % 8] : (float)(0.5 * sin(0.01 * (double)i));
        break;
    }
    case SIG_NOISE:
        for (int64_t i = 0; i < n; i++) x[i] = 0.9f * lcg_noise();
        break;
    case SIG_SPEECH:    /* a voice-like tone burst over tape hiss */
        add_noise(x, 0, n, -48);
        for (int64_t i = 0; i < n; i++) {
            double env = 0.5 + 0.5 * sin(2 * TPI * 3.0 * (double)i / SR);
            x[i] += (float)(0.3 * env * (sin(2 * TPI * 180.0 * (double)i / SR) + 0.4 * sin(2 * TPI * 720.0 * (double)i / SR)));
        }
        break;
    case SIG_DC:
        for (int64_t i = 0; i < n; i++) x[i] = i < n / 2 ? 0.25f : -0.125f;
        if (n) x[n - 1] = 0.7f;     /* and an impulse */
        break;
    default:
        break;
    }
}

static void test_same_as_wav(void)
{
    static const int64_t lengths[] = { 0, 1, 2, BLOCK - 1, BLOCK, BLOCK + 1, 2 * BLOCK, 3 * BLOCK + 123, 50000 };
    enum { NL = sizeof lengths / sizeof lengths[0], MAXN = 50000 };
    float *x = malloc(MAXN * sizeof *x);
    int cases = 0, bad = 0;
    for (int bits = 16; bits <= 24; bits += 8)
        for (int kind = 0; kind < SIG_COUNT; kind++)
            for (int li = 0; li < NL; li++) {
                int64_t n = lengths[li];
                make_signal(x, n, kind);
                CHECK(write_file(WPATH, AF_WAV, bits, SR, x, n) == TC_OK);
                CHECK(write_file(FPATH, AF_FLAC, bits, SR, x, n) == TC_OK);
                wav_reader *r;
                wav_info info = { 0 };
                CHECK(wav_reader_open(FPATH, &r, &info) == TC_OK);
                if (r) wav_reader_close(r);
                CHECK(info.format == AF_FLAC && info.bits == bits && info.channels == 1 && info.sample_rate == SR &&
                      info.frames == n);
                float *a = NULL, *b = NULL;
                int64_t na = -1, nb = -1;
                int sa = 0, sb = 0;
                CHECK(wav_read(WPATH, &a, &na, &sa) == TC_OK);
                CHECK(wav_read(FPATH, &b, &nb, &sb) == TC_OK);
                int same = na == n && nb == n && sa == SR && sb == SR && (n == 0 || !memcmp(a, b, (size_t)n * sizeof *a));
                for (int64_t i = 0; same && i < n; i++) same = b[i] == stored(x[i], bits);
                if (!same) {
                    bad++;
                    printf("differs from WAV: %d bit, signal %d, %lld frames\n", bits, kind, (long long)n);
                }
                cases++;
                free(a);
                free(b);

                /* STREAMINFO: the length and a checksum */
                int64_t len = 0;
                unsigned char *p = slurp(FPATH, &len);
                CHECK(p && len > 42 && !memcmp(p, "fLaC", 4) && si_total(p) == (uint64_t)n);
                if (p && len > 42 && n > 0) {
                    int any = 0;
                    for (int i = 0; i < 16; i++) any |= p[8 + 18 + i];
                    CHECK(any);
                    CHECK(((p[8 + 12] & 1) << 4 | p[8 + 13] >> 4) + 1 == bits);
                }
                free(p);
            }
    CHECK(bad == 0);
    printf("same as WAV: %d of %d files\n", cases - bad, cases);
    free(x);
}

/* ---- another decoder ---- */

static int have(const char *cmd)
{
    char c[256];
    snprintf(c, sizeof c, "%s >" DEVNULL " 2>&1", cmd);
    return system(c) == 0;
}

/* The WAV's data bytes against what the tool decodes the FLAC to. */
static int ext_matches(const char *tool, int bits)
{
    char c[512];
    remove(XPATH);
    if (!strcmp(tool, "flac"))
        snprintf(c, sizeof c, "flac -s -d -f --force-raw-format --endian=little --sign=signed -o %s %s", XPATH, FPATH);
    else
        snprintf(c, sizeof c, "ffmpeg -nostdin -v error -y -i %s -f s%dle -c:a pcm_s%dle %s", FPATH, bits, bits, XPATH);
    if (system(c) != 0) return 0;
    int64_t lw = 0, lx = 0;
    unsigned char *w = slurp(WPATH, &lw), *x = slurp(XPATH, &lx);
    int64_t data = lw - 44 - ((lw - 44) % (bits / 8));          /* without a pad byte */
    int ok = w && x && lx == data && !memcmp(w + 44, x, (size_t)lx);
    free(w);
    free(x);
    return ok;
}

static void test_external(void)
{
    int has_flac = have("flac --version"), has_ffmpeg = have("ffmpeg -version");
    if (!has_flac && !has_ffmpeg) {
        printf("external decoder: skipped (neither flac nor ffmpeg found)\n");
        return;
    }
    enum { N = 3 * SR + 777 };
    float *x = malloc(N * sizeof *x);
    int checked = 0;
    static const int64_t lengths[] = { N, 1, 0, BLOCK, BLOCK + 1 };
    for (int bits = 16; bits <= 24; bits += 8)
        for (int kind = SIG_FULL; kind < SIG_COUNT; kind++)
            for (int li = 0; li < 5; li++) {
                if (li > 0 && kind != SIG_SPEECH) continue;
                int64_t n = lengths[li];
                make_signal(x, n, kind);
                CHECK(write_file(WPATH, AF_WAV, bits, SR, x, n) == TC_OK);
                CHECK(write_file(FPATH, AF_FLAC, bits, SR, x, n) == TC_OK);
                if (has_flac) {
                    char c[256];
                    snprintf(c, sizeof c, "flac -s -t %s", FPATH);  /* frames, CRCs and the MD5 */
                    int t = system(c);
                    if (t != 0) printf("flac -t: %d bit, signal %d, %lld frames\n", bits, kind, (long long)n);
                    CHECK(t == 0);
                    CHECK(ext_matches("flac", bits));
                    checked++;
                }
                if (has_ffmpeg) {
                    CHECK(ext_matches("ffmpeg", bits));
                    checked++;
                }
            }

    /* cut by the writer (the auto-stop): the checksum is that of what is kept */
    make_signal(x, N, SIG_SPEECH);
    for (int bits = 16; bits <= 24; bits += 8) {
        wav_writer *w;
        CHECK(wav_writer_open_format(FPATH, SR, bits, AF_FLAC, &w) == TC_OK);
        CHECK(wav_writer_append(w, x, N) == TC_OK);
        CHECK(wav_writer_truncate(w, 2 * SR + 5) == TC_OK);
        int64_t kept = wav_writer_frames(w);
        CHECK(kept == (2 * SR + 5 + BLOCK - 1) / BLOCK * BLOCK);
        CHECK(wav_writer_close(w) == TC_OK);
        CHECK(write_file(WPATH, AF_WAV, bits, SR, x, kept) == TC_OK);
        if (has_flac) {
            CHECK(system("flac -s -t " FPATH) == 0);
            CHECK(ext_matches("flac", bits));
            checked++;
        }
        if (has_ffmpeg) {
            CHECK(ext_matches("ffmpeg", bits));
            checked++;
        }
    }

    /* stereo FLAC made by the tool: mixed down exactly as the same WAV is */
    if (has_flac || has_ffmpeg) {
        for (int bits = 16; bits <= 24; bits += 8) {
            enum { M = 10000 };
            int bps = bits / 8;
            unsigned char *pcm = malloc((size_t)M * 2 * bps + 44);
            unsigned char *h = pcm, *d = pcm + 44;
            for (int i = 0; i < M; i++)
                for (int c = 0; c < 2; c++) {
                    int32_t v = wav_sample(c ? 0.8f * lcg_noise() : (float)(0.5 * sin(0.05 * i)), bits);
                    for (int k = 0; k < bps; k++) d[(2 * i + c) * bps + k] = (unsigned char)(((uint32_t)v >> (8 * k)) & 255);
                }
            uint32_t data = (uint32_t)(M * 2 * bps);
            memcpy(h, "RIFF", 4);
            memcpy(h + 8, "WAVEfmt ", 8);
            memcpy(h + 36, "data", 4);
            uint32_t f[] = { 36 + data, 16, 0, SR, (uint32_t)(SR * 2 * bps), 0, data };
            int at[] = { 4, 16, 0, 24, 28, 0, 40 };
            for (int j = 0; j < 7; j++)
                if (at[j]) for (int k = 0; k < 4; k++) h[at[j] + k] = (unsigned char)(f[j] >> (8 * k));
            h[20] = 1; h[21] = 0; h[22] = 2; h[23] = 0;
            h[32] = (unsigned char)(2 * bps); h[33] = 0; h[34] = (unsigned char)bits; h[35] = 0;
            spit(WPATH, pcm, 44 + data);
            free(pcm);
            char c[256];
            if (has_flac) snprintf(c, sizeof c, "flac -s -f -o %s %s", FPATH, WPATH);
            else snprintf(c, sizeof c, "ffmpeg -nostdin -v error -y -i %s -c:a flac %s", WPATH, FPATH);
            CHECK(system(c) == 0);
            float *a = NULL, *b = NULL;
            int64_t na = -1, nb = -2;
            wav_info info = { 0 };
            wav_reader *r = NULL;
            CHECK(wav_reader_open(FPATH, &r, &info) == TC_OK && info.channels == 2 && info.bits == bits);
            if (r) wav_reader_close(r);
            CHECK(wav_read(WPATH, &a, &na, NULL) == TC_OK && wav_read(FPATH, &b, &nb, NULL) == TC_OK);
            CHECK(na == M && nb == M && !memcmp(a, b, M * sizeof *a));
            free(a);
            free(b);
            checked++;
        }
    }
    printf("external decoder: %s%s%s, %d files compared\n", has_flac ? "flac" : "", has_flac && has_ffmpeg ? " and " : "",
           has_ffmpeg ? "ffmpeg" : "", checked);
    remove(XPATH);
    free(x);
}

/* ---- a crash, a cut, damage ---- */

/* y[0, n) as the frames before a cut: whole blocks of x as stored. */
static int prefix_ok(const float *y, int64_t n, const float *x, int64_t total, int bits)
{
    if (n < 0 || n > total || (n % BLOCK && n != total)) return 0;
    for (int64_t i = 0; i < n; i++)
        if (y[i] != stored(x[i], bits)) return 0;
    return 1;
}

static void test_unfinished(void)
{
    enum { N = 5 * SR };
    float *x = malloc(N * sizeof *x), *y = NULL;
    make_signal(x, N, SIG_SPEECH);
    int64_t n = -1, len = 0;
    int sr = 0;

    /* never closed: after the flush every 2 s of audio, a copy holds the frames up to then */
    wav_writer *w;
    CHECK(wav_writer_open_format(FPATH, SR, 24, AF_FLAC, &w) == TC_OK);
    CHECK(wav_writer_append(w, x, SR) == TC_OK);
    CHECK(wav_writer_append(w, x + SR, SR + 100) == TC_OK);     /* past 2 s: flushed */
    CHECK(wav_writer_syncs(w) == 0);                            /* flushed, not synced (until close) */
    unsigned char *p = slurp(FPATH, &len);
    CHECK(p && len > 0);
    spit(CPATH, p, len);
    CHECK(wav_read(CPATH, &y, &n, &sr) == TC_OK && sr == SR);
    CHECK(n >= 2 * SR - BLOCK && n <= 2 * SR + 100 && prefix_ok(y, n, x, n, 24));
    printf("unfinished file after 2 s: %lld frames readable\n", (long long)n);
    free(y);
    CHECK(p && si_total(p) == 0);                               /* "length unknown" */
    /* ... and cut anywhere, it reads up to the damage */
    int64_t audio = p ? audio_start(p, len) : -1, last = -1;
    CHECK(audio > 42);
    for (int64_t cut = audio; p && cut <= len; cut += 997) {
        spit(CPATH, p, cut);
        y = NULL;
        CHECK(wav_read(CPATH, &y, &n, &sr) == TC_OK && prefix_ok(y, n, x, 2 * SR + 100, 24) && n >= last);
        last = n;
        free(y);
    }
    free(p);

    /* the writer's own cut (auto-stop): whole blocks, then only the close */
    CHECK(wav_writer_append(w, x + 2 * SR + 100, N - 2 * SR - 100) == TC_OK);
    CHECK(wav_writer_bytes(w) > 0);
    CHECK(wav_writer_truncate(w, N + 5) == TC_OK && wav_writer_frames(w) == N);
    CHECK(wav_writer_truncate(w, 3 * SR + 17) == TC_OK);
    int64_t kept = (3 * SR + 17 + BLOCK - 1) / BLOCK * BLOCK;
    CHECK(wav_writer_frames(w) == kept);
    CHECK(wav_writer_truncate(w, 3 * SR + 17) == TC_OK && wav_writer_frames(w) == kept);
    CHECK(wav_writer_append(w, x, 10) != TC_OK);
    CHECK(wav_writer_close(w) == TC_OK);
    y = NULL;
    CHECK(wav_read(FPATH, &y, &n, &sr) == TC_OK && n == kept && prefix_ok(y, n, x, kept, 24));
    free(y);
    p = slurp(FPATH, &len);
    CHECK(p && si_total(p) == (uint64_t)kept);
    free(p);

    /* cut to nothing */
    CHECK(wav_writer_open_format(FPATH, SR, 16, AF_FLAC, &w) == TC_OK);
    CHECK(wav_writer_append(w, x, 2 * BLOCK + 5) == TC_OK);
    CHECK(wav_writer_truncate(w, 0) == TC_OK && wav_writer_frames(w) == 0);
    CHECK(wav_writer_close(w) == TC_OK);
    y = NULL;
    CHECK(wav_read(FPATH, &y, &n, &sr) == TC_OK && n == 0);
    free(y);

    /* asked for (a live recording): on the disk every ~2 s of audio */
    CHECK(wav_writer_open_format(FPATH, SR, 24, AF_FLAC, &w) == TC_OK);
    wav_writer_set_sync(w, 1);
    for (int k = 0; k < 5; k++) CHECK(wav_writer_append(w, x + k * SR, SR) == TC_OK);
    CHECK(wav_writer_syncs(w) == 2);
    CHECK(wav_writer_close(w) == TC_OK);
    free(x);
}

static void test_cut_anywhere(void)
{
    enum { N = 12 * BLOCK + 777 };
    float *x = malloc(N * sizeof *x), *y = NULL;
    make_signal(x, N, SIG_SPEECH);
    add_noise(x, 0, N, -30);
    for (int bits = 16; bits <= 24; bits += 8) {
        CHECK(write_file(FPATH, AF_FLAC, bits, SR, x, N) == TC_OK);
        int64_t len = 0, n = -1;
        int sr = 0;
        unsigned char *p = slurp(FPATH, &len);
        int64_t audio = p ? audio_start(p, len) : -1;
        CHECK(audio > 42 && audio < len);
        int64_t last = 0, cuts = 0, errors = 0;
        int seen[N / BLOCK + 2] = { 0 };
        for (int64_t cut = 0; p && cut <= len; cut += cut < audio + 64 || cut + 89 > len - 64 ? 1 : 89) {
            spit(CPATH, p, cut);
            y = NULL;
            int rc = wav_read(CPATH, &y, &n, &sr);
            cuts++;
            if (cut < audio) {          /* the header is not whole: not a sound file */
                errors += rc != TC_OK;
                CHECK(rc != TC_OK);
                continue;
            }
            int ok = rc == TC_OK && prefix_ok(y, n, x, N, bits) && n >= last && (cut < len || n == N);
            if (!ok) printf("cut at %lld of %lld: rc %d, %lld frames\n", (long long)cut, (long long)len, rc, (long long)n);
            CHECK(ok);
            if (rc == TC_OK) {
                last = n;
                seen[n / BLOCK + (n == N)] = 1;
            }
            free(y);
        }
        int all = 1;
        for (int k = 0; k <= N / BLOCK + 1; k++) {
            if (!seen[k]) printf("%d bit: never %d blocks\n", bits, k);
            all &= seen[k];
        }
        CHECK(all);                     /* every block count showed up on the way */
        printf("%d bit FLAC cut at %lld places, %lld in the header\n", bits, (long long)cuts, (long long)errors);
        free(p);
    }
    free(x);
}

/* A damaged frame reads as silence; everything else is there, also by seeking. */
static void test_damage_and_seek(void)
{
    enum { N = 40 * BLOCK + 1234 };
    float *x = malloc(N * sizeof *x), *ref = NULL, *y = malloc(N * sizeof *y);
    make_signal(x, N, SIG_SPEECH);
    CHECK(write_file(FPATH, AF_FLAC, 24, SR, x, N) == TC_OK);
    int64_t len = 0, n = -1;
    int sr = 0;
    unsigned char *p = slurp(FPATH, &len);
    int64_t audio = p ? audio_start(p, len) : -1;

    /* seeking: in any order, small steps back, the end */
    wav_reader *r = NULL;
    wav_info info;
    CHECK(wav_reader_open(FPATH, &r, &info) == TC_OK && info.frames == N);
    uint32_t seed = 7;
    int good = 1;
    for (int i = 0; r && i < 300; i++) {
        seed = seed * 1103515245u + 12345u;
        int64_t a = (int64_t)(seed >> 4) % N, k = (int64_t)(seed >> 9) % 9000;
        if (i % 3 == 1) a = a > 3000 ? a - 3000 : 0;
        if (i == 7) a = N - 1;
        if (i == 8) a = N;
        int64_t want = a + k > N ? N - a : k;
        if (wav_reader_seek(r, a) != TC_OK || wav_reader_read(r, y, k) != want) { good = 0; break; }
        for (int64_t j = 0; j < want; j++) good &= y[j] == stored(x[a + j], 24);
    }
    CHECK(good);
    CHECK(r && wav_reader_seek(r, N + 1) == TC_E_ARG);
    if (r) wav_reader_close(r);
    /* ranges, as the player and the review read them */
    CHECK(wav_read_range(FPATH, 5 * BLOCK + 3, 9 * BLOCK, &ref, &n, &sr) == TC_OK && n == 4 * BLOCK - 3);
    for (int64_t j = 0; ref && j < n; j++) good &= ref[j] == stored(x[5 * BLOCK + 3 + j], 24);
    CHECK(good);
    free(ref);

    /* one byte changed in the middle of the 4th frame */
    CHECK(p && audio > 0);
    if (p && audio > 0) {
        int64_t mid = audio + (len - audio) * 7 / 2 / 40;   /* about 3.5 frames in */
        p[mid] ^= 0x5A;
        spit(CPATH, p, len);
        ref = NULL;
        CHECK(wav_read(CPATH, &ref, &n, &sr) == TC_OK && n == N);
        int64_t zeros = 0, wrong = 0;
        for (int64_t j = 0; ref && n == N && j < N; j++) {
            if (ref[j] == stored(x[j], 24)) continue;
            if (ref[j] == 0) zeros++;
            else wrong++;
        }
        printf("damaged frame: %lld frames silent, %lld wrong\n", (long long)zeros, (long long)wrong);
        CHECK(wrong == 0 && zeros > 0 && zeros <= BLOCK);
        /* seeking in the damaged file gives what reading it through does */
        CHECK(wav_reader_open(CPATH, &r, &info) == TC_OK && info.frames == N);
        good = 1;
        for (int i = 0; r && ref && i < 200; i++) {
            seed = seed * 1103515245u + 12345u;
            int64_t a = (int64_t)(seed >> 4) % N, k = (int64_t)(seed >> 9) % 9000;
            if (i % 4 == 0) a = 2 * BLOCK + (a % (3 * BLOCK));       /* around the damage */
            int64_t want = a + k > N ? N - a : k;
            if (wav_reader_seek(r, a) != TC_OK || wav_reader_read(r, y, k) != want) { good = 0; break; }
            good &= !memcmp(y, ref + a, (size_t)want * sizeof *y);
        }
        CHECK(good);
        if (r) wav_reader_close(r);
        free(ref);
        p[mid] ^= 0x5A;
    }

    /* many bytes changed at random: whatever it reads, it does not crash */
    int opened = 0;
    for (int round = 0; p && round < 150; round++) {
        unsigned char *q = malloc((size_t)len);
        memcpy(q, p, (size_t)len);
        for (int k = 0; k < 1 + round % 20; k++) {
            seed = seed * 1103515245u + 12345u;
            int64_t at = round < 100 ? audio + (int64_t)(seed >> 3) % (len - audio) : (int64_t)(seed >> 3) % len;
            q[at] = (unsigned char)(seed >> 24);
        }
        spit(CPATH, q, len);
        free(q);
        ref = NULL;
        n = -1;
        if (wav_read(CPATH, &ref, &n, &sr) == TC_OK) {
            opened++;
            CHECK(n >= 0 && n <= ((int64_t)1 << 36));
        }
        free(ref);
    }
    printf("randomly damaged files: %d of 150 read\n", opened);
    free(p);
    free(y);
    free(x);
}

static void test_malformed(void)
{
    float *y = NULL;
    int64_t n = 0;
    int sr = 0;
    unsigned char g[1000];
    memcpy(g, "fLaC", 4);
    for (int i = 4; i < 1000; i++) g[i] = (unsigned char)(i * 37 + (i >> 3));
    spit(CPATH, g, sizeof g);
    CHECK(wav_read(CPATH, &y, &n, &sr) != TC_OK);
    spit(CPATH, g, 4);
    CHECK(wav_read(CPATH, &y, &n, &sr) != TC_OK);
    spit(CPATH, g, 0);
    CHECK(wav_read(CPATH, &y, &n, &sr) == TC_E_FORMAT);

    /* a STREAMINFO of a kind not read: 8 bit */
    float x[100];
    make_signal(x, 100, SIG_SPEECH);
    CHECK(write_file(FPATH, AF_FLAC, 16, SR, x, 100) == TC_OK);
    int64_t len = 0;
    unsigned char *p = slurp(FPATH, &len);
    if (p && len > 42) {
        p[8 + 12] = (unsigned char)(p[8 + 12] & 0xFE);
        p[8 + 13] = (unsigned char)((p[8 + 13] & 0x0F) | (7 << 4));
        spit(CPATH, p, len);
        CHECK(wav_read(CPATH, &y, &n, &sr) == TC_E_FORMAT);
        /* a length far beyond what is there: what is there */
        p[8 + 13] = 0xFF;           /* 16 bit again, and the top of the length */
        for (int i = 14; i < 18; i++) p[8 + i] = 0xFF;
        spit(CPATH, p, len);
        y = NULL;
        CHECK(wav_read(CPATH, &y, &n, &sr) == TC_OK && n == 100 && y && y[99] == stored(x[99], 16));
        free(y);
    }
    free(p);

    wav_writer *w = NULL;
    CHECK(wav_writer_open_format(FPATH, SR, 20, AF_FLAC, &w) == TC_E_ARG);
    CHECK(wav_writer_open_format(FPATH, SR, 24, 7, &w) == TC_E_ARG);
    CHECK(wav_writer_open_format("does/not/exist.flac", SR, 24, AF_FLAC, &w) == TC_E_IO);
}

/* Save's conversion (store.h): a checked FLAC beside the WAV, which stays;
 * what cannot be stored leaves nothing behind. */
static void test_store(void)
{
    enum { N = 3 * BLOCK + 99 };
    float x[N];
    make_signal(x, N, SIG_SPEECH);
    store_opts o = { AF_FLAC, 0, NULL, NULL };
    const store_codec *fc = store_codec_of(AF_FLAC);
    CHECK(store_codec_of(AF_WAV) && !store_codec_of(AF_WAV)->encode && fc && !strcmp(fc->ext, ".flac") &&
          fc->lossless && fc->n == 3 && fc->def == 5);
    /* every compression offered (Fast, Normal, Smallest) gives back the same samples */
    int64_t sizes[3] = { 0 };
    for (int bits = 16; bits <= 24; bits += 8)
        for (int v = 0; fc && v < fc->n; v++) {
            remove(FPATH);
            o.value = fc->values[v];
            CHECK(write_file(WPATH, AF_WAV, bits, SR, x, N) == TC_OK);
            CHECK(store_original(WPATH, FPATH, &o) == TC_OK);
            float *a = NULL, *b = NULL;
            int64_t na = 0, nb = 0;
            wav_reader *r = NULL;
            wav_info info = { 0 };
            CHECK(wav_reader_open(FPATH, &r, &info) == TC_OK && info.format == AF_FLAC && info.bits == bits);
            if (r) wav_reader_close(r);
            wav_info pr = { 0 };                    /* what the Library says it is, from the first bytes */
            CHECK(wav_probe(FPATH, &pr) == TC_OK && pr.format == AF_FLAC && pr.bits == bits && pr.sample_rate == SR &&
                  pr.channels == 1);
            CHECK(wav_read(WPATH, &a, &na, NULL) == TC_OK && wav_read(FPATH, &b, &nb, NULL) == TC_OK);
            CHECK(na == N && nb == N && a && b && !memcmp(a, b, N * sizeof *a));
            free(a);
            free(b);
            if (bits == 24) {
                unsigned char *p = slurp(FPATH, &sizes[v]);
                free(p);
            }
            if (bits == 24 && have("flac --version")) CHECK(system("flac -s -t " FPATH) == 0);
        }
    printf("FLAC levels %d/%d/%d bit-exact; 24 bit sizes %lld/%lld/%lld bytes\n", fc->values[0], fc->values[1],
           fc->values[2], (long long)sizes[0], (long long)sizes[1], (long long)sizes[2]);
    CHECK(sizes[0] >= sizes[2]);                    /* Fast is not smaller than Smallest */
    o.value = 0;
    FILE *f = fopen(FPATH ".part", "rb");
    CHECK(f == NULL);
    if (f) fclose(f);
    /* a WAV it does not take (float) and a place it cannot write */
    float f32[3] = { 0.25f, -0.5f, 1.0f };
    unsigned char h[44] = { 'R', 'I', 'F', 'F', 48, 0, 0, 0, 'W', 'A', 'V', 'E', 'f', 'm', 't', ' ', 16, 0, 0, 0, 3, 0, 1, 0,
                            0x80, 0xBB, 0, 0, 0, 0xEE, 2, 0, 4, 0, 32, 0, 'd', 'a', 't', 'a', 12, 0, 0, 0 };
    unsigned char raw[44 + 12];
    memcpy(raw, h, 44);
    memcpy(raw + 44, f32, 12);
    spit(CPATH, raw, sizeof raw);
    remove(FPATH);
    CHECK(store_original(CPATH, FPATH, &o) == TC_E_FORMAT);
    f = fopen(FPATH, "rb");
    CHECK(f == NULL);
    if (f) fclose(f);
    CHECK(store_original(WPATH, "does/not/exist.flac", &o) == TC_E_IO);
    store_opts wav = { AF_WAV, 0, NULL, NULL };
    CHECK(store_original(WPATH, FPATH, &wav) == TC_E_ARG);
}

/* A FLAC file with an ID3v2 tag before it (some taggers put one there) is FLAC, not MP3: a small
 * tag and one whose size takes three of the four syncsafe bytes. */
static void test_id3(void)
{
    enum { N = 20000 };
    float *x = malloc(N * sizeof *x);
    make_signal(x, N, SIG_NOISE);
    CHECK(write_file(FPATH, AF_FLAC, 24, 44100, x, N) == TC_OK);
    int64_t len = 0;
    unsigned char *p = slurp(FPATH, &len);
    CHECK(p != NULL);
    for (int big = 0; p && big <= 1; big++) {
        int64_t body = big ? 70000 : 300;
        int64_t head = 10 + body;
        unsigned char *t = calloc(1, (size_t)(head + len));
        memcpy(t, "ID3\3\0", 5);
        t[7] = (unsigned char)(body >> 14 & 127);
        t[8] = (unsigned char)(body >> 7 & 127);
        t[9] = (unsigned char)(body & 127);
        memcpy(t + 10, "TIT2", 4);
        memcpy(t + head, p, (size_t)len);
        spit(CPATH, t, head + len);
        free(t);
        wav_info info;
        CHECK(wav_probe(CPATH, &info) == TC_OK && info.format == AF_FLAC && info.sample_rate == 44100 &&
              info.bits == 24 && info.channels == 1);
        float *y = NULL;
        int64_t n = 0;
        int sr = 0;
        CHECK(wav_read(CPATH, &y, &n, &sr) == TC_OK && n == N && sr == 44100);
        int same = n == N;
        for (int64_t i = 0; same && i < n; i++) same = y[i] == stored(x[i], 24);
        CHECK(same);
        free(y);
    }
    free(p);
    free(x);
}

/* A full disk: reported as WAV reports it, by the append or the close. */
static void test_disk_full(void)
{
#ifdef __linux__
    FILE *f = fopen("/dev/full", "wb");
    if (!f) {
        printf("disk full: skipped (no /dev/full)\n");
        return;
    }
    fclose(f);
    enum { N = 3 * SR };
    float *x = malloc(N * sizeof *x);
    make_signal(x, N, SIG_NOISE);
    for (int format = AF_WAV; format <= AF_FLAC; format++) {
        wav_writer *w;
        CHECK(wav_writer_open_format("/dev/full", SR, 24, format, &w) == TC_OK);
        int rc = TC_OK;
        for (int64_t i = 0; i < N && rc == TC_OK; i += 4800) rc = wav_writer_append(w, x + i, 4800);
        CHECK(rc == TC_E_IO);
        CHECK(wav_writer_append(w, x, 10) == TC_E_IO);        /* and again after: no write past a hole */
        CHECK(wav_writer_close(w) == TC_E_IO);
    }
    free(x);
#endif
}

int main(void)
{
    test_same_as_wav();
    test_external();
    test_unfinished();
    test_cut_anywhere();
    test_damage_and_seek();
    test_malformed();
    test_store();
    test_id3();
    test_disk_full();
    remove(WPATH);
    remove(FPATH);
    remove(CPATH);
    TEST_DONE();
}
