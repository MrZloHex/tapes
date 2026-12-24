#include <stdlib.h>
#include <string.h>

#include "tcfile.h"
#include "testutil.h"
#include "wav.h"

#ifdef _WIN32
#include <direct.h>
#define RMDIR _rmdir
#else
#include <unistd.h>
#define RMDIR rmdir
#endif

#define SR 48000
#define PATH "test_wav_tmp.wav"

/* Builds a WAV file from raw sample bytes. */
static void put32(unsigned char *p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = (v >> (8 * i)) & 255; }
static void put16(unsigned char *p, unsigned v) { p[0] = v & 255; p[1] = v >> 8; }

static void write_raw(const char *path, int tag, int channels, int bits, int sr,
                      const unsigned char *data, uint32_t bytes)
{
    unsigned char h[44];
    memcpy(h, "RIFF", 4); put32(h + 4, 36 + bytes); memcpy(h + 8, "WAVEfmt ", 8);
    put32(h + 16, 16); put16(h + 20, (unsigned)tag); put16(h + 22, (unsigned)channels);
    put32(h + 24, (uint32_t)sr); put32(h + 28, (uint32_t)(sr * channels * bits / 8));
    put16(h + 32, (unsigned)(channels * bits / 8)); put16(h + 34, (unsigned)bits);
    memcpy(h + 36, "data", 4); put32(h + 40, bytes);
    FILE *f = fopen(path, "wb");
    fwrite(h, 1, 44, f);
    fwrite(data, 1, bytes, f);
    fclose(f);
}

static void test_roundtrip(void)
{
    enum { N = 10000 };
    float *x = malloc(N * sizeof *x), *y;
    int64_t n;
    int sr;
    for (int i = 0; i < N; i++) x[i] = (float)(0.8 * sin(2 * TPI * 440.0 * i / SR));
    CHECK(wav_write(PATH, x, N, SR) == TC_OK);
    CHECK(wav_read(PATH, &y, &n, &sr) == TC_OK);
    CHECK(n == N && sr == SR);
    double worst = 0;
    for (int i = 0; i < N && n == N; i++) worst = fmax(worst, fabs(x[i] - y[i]));
    CHECK(worst <= 1.0 / 32768.0);
    free(y);

    /* clipping and out-of-range input must not wrap */
    float big[3] = { 2.0f, -2.0f, 0.0f };
    CHECK(wav_write(PATH, big, 3, SR) == TC_OK);
    CHECK(wav_read(PATH, &y, &n, &sr) == TC_OK && n == 3);
    CHECK(y[0] > 0.999f && y[1] <= -0.999f && y[2] == 0.0f);
    free(y);
    free(x);
}

static void test_streaming_and_range(void)
{
    enum { N = 20000, BLOCK = 777 };
    float *x = malloc(N * sizeof *x), *y;
    int64_t n;
    int sr;
    for (int i = 0; i < N; i++) x[i] = (float)i / N - 0.5f;

    wav_writer *w;
    CHECK(wav_writer_open(PATH, 44100, &w) == TC_OK);
    for (int i = 0; i < N; i += BLOCK) CHECK(wav_writer_append(w, x + i, i + BLOCK <= N ? BLOCK : N - i) == TC_OK);
    CHECK(wav_writer_frames(w) == N);
    CHECK(wav_writer_close(w) == TC_OK);

    wav_reader *r;
    wav_info info;
    CHECK(wav_reader_open(PATH, &r, &info) == TC_OK);
    CHECK(info.frames == N && info.sample_rate == 44100 && info.channels == 1 && info.bits == 16);
    wav_reader_close(r);

    CHECK(wav_read(PATH, &y, &n, &sr) == TC_OK && n == N && sr == 44100);
    for (int i = 0; i < N && n == N; i += 997) CHECK_NEAR(y[i], x[i], 1.0 / 32768);
    free(y);

    CHECK(wav_read_range(PATH, 5000, 5100, &y, &n, &sr) == TC_OK && n == 100);
    for (int i = 0; i < 100 && n == 100; i++) CHECK_NEAR(y[i], x[5000 + i], 1.0 / 32768);
    free(y);
    /* end clamps to the file length */
    CHECK(wav_read_range(PATH, N - 10, N + 500, &y, &n, &sr) == TC_OK && n == 10);
    if (n == 10) CHECK_NEAR(y[9], x[N - 1], 1.0 / 32768);
    free(y);
    CHECK(wav_read_range(PATH, 10, 5, &y, &n, &sr) == TC_E_ARG);
    free(x);
}

static void test_formats(void)
{
    float *y;
    int64_t n;
    int sr;

    /* 24-bit mono: +0.5, -0.5, full-scale negative */
    unsigned char b24[] = { 0x00, 0x00, 0x40, 0x00, 0x00, 0xC0, 0x00, 0x00, 0x80 };
    write_raw(PATH, 1, 1, 24, 32000, b24, sizeof b24);
    CHECK(wav_read(PATH, &y, &n, &sr) == TC_OK && n == 3 && sr == 32000);
    if (n == 3) { CHECK_NEAR(y[0], 0.5, 1e-6); CHECK_NEAR(y[1], -0.5, 1e-6); CHECK_NEAR(y[2], -1.0, 1e-6); }
    free(y);

    /* float32 mono */
    float f32[3] = { 0.25f, -0.75f, 1.0f };
    write_raw(PATH, 3, 1, 32, 48000, (unsigned char *)f32, sizeof f32);
    CHECK(wav_read(PATH, &y, &n, &sr) == TC_OK && n == 3);
    if (n == 3) { CHECK(y[0] == 0.25f && y[1] == -0.75f && y[2] == 1.0f); }
    free(y);

    /* float32 that is no number, or far beyond reason: silence, held; a little over full scale stays */
    float bad[6] = { NAN, INFINITY, -INFINITY, 1e30f, -1e30f, 1.5f };
    write_raw(PATH, 3, 1, 32, 48000, (unsigned char *)bad, sizeof bad);
    CHECK(wav_read(PATH, &y, &n, &sr) == TC_OK && n == 6);
    if (n == 6) {
        for (int i = 0; i < 6; i++) CHECK(isfinite(y[i]));
        CHECK(y[0] == 0 && y[1] == 0 && y[2] == 0 && y[3] == 1000.0f && y[4] == -1000.0f && y[5] == 1.5f);
    }
    free(y);
    float half[4] = { NAN, 0.5f, 0.25f, 0.25f };   /* stereo: a NaN channel does not take the other with it */
    write_raw(PATH, 3, 2, 32, 48000, (unsigned char *)half, sizeof half);
    CHECK(wav_read(PATH, &y, &n, &sr) == TC_OK && n == 2);
    if (n == 2) { CHECK(y[0] == 0.25f && y[1] == 0.25f); }
    free(y);

    /* 16-bit stereo downmix: (L+R)/2 */
    int16_t st[4] = { 16384, -16384, 16384, 8192 };   /* frame0: +.5,-.5; frame1: +.5,+.25 */
    unsigned char sb[8];
    for (int i = 0; i < 4; i++) put16(sb + 2 * i, (unsigned)(uint16_t)st[i]);
    write_raw(PATH, 1, 2, 16, 48000, sb, sizeof sb);
    CHECK(wav_read(PATH, &y, &n, &sr) == TC_OK && n == 2);
    if (n == 2) { CHECK_NEAR(y[0], 0.0, 1e-6); CHECK_NEAR(y[1], 0.375, 1e-6); }
    free(y);

    /* unpatched header (data size 0, as after an interrupted recording) still reads */
    unsigned char s16[8] = { 0, 0x40, 0, 0xC0, 0, 0, 0, 0x20 };
    write_raw(PATH, 1, 1, 16, 48000, s16, sizeof s16);
    FILE *f = fopen(PATH, "r+b");
    fseek(f, 40, SEEK_SET);
    unsigned char zero[4] = { 0 };
    fwrite(zero, 1, 4, f);
    fclose(f);
    CHECK(wav_read(PATH, &y, &n, &sr) == TC_OK && n == 4);
    free(y);

    /* a header patched a while before a crash: the audio after it is read too */
    write_raw(PATH, 1, 1, 16, 48000, s16, sizeof s16);
    f = fopen(PATH, "r+b");
    fseek(f, 40, SEEK_SET);
    unsigned char two[4] = { 2, 0, 0, 0 };          /* says one frame of the four */
    fwrite(two, 1, 4, f);
    fclose(f);
    CHECK(wav_read(PATH, &y, &n, &sr) == TC_OK && n == 4);
    free(y);

    /* but metadata of any name after the data is not audio */
    write_raw(PATH, 1, 1, 16, 48000, s16, sizeof s16);
    f = fopen(PATH, "ab");
    fwrite("ixml\4\0\0\0<a/>", 1, 12, f);
    fclose(f);
    CHECK(wav_read(PATH, &y, &n, &sr) == TC_OK && n == 4);
    free(y);

    /* garbage is rejected */
    f = fopen(PATH, "wb");
    fputs("not a wav file at all, really not", f);
    fclose(f);
    CHECK(wav_read(PATH, &y, &n, &sr) == TC_E_FORMAT);
    CHECK(wav_read("does/not/exist.wav", &y, &n, &sr) == TC_E_IO);
}

/* What survives a crash while recording: the header sizes were never patched. */
static void test_crash_safety(void)
{
    enum { R = 8000 };
    float *x = malloc(5 * R * sizeof *x), *y = NULL;
    int64_t n = 0;
    int sr = 0;
    for (int i = 0; i < 5 * R; i++) x[i] = (float)(0.5 * sin(2 * TPI * 300.0 * i / R));

    /* while the writer is still open, everything up to the last flush (~2 s) is readable */
    wav_writer *w;
    CHECK(wav_writer_open(PATH, R, &w) == TC_OK);
    CHECK(wav_writer_append(w, x, 3 * R) == TC_OK);
    CHECK(wav_read(PATH, &y, &n, &sr) == TC_OK && sr == R);
    CHECK(n >= 2 * R && n <= 3 * R);
    if (n >= 2 * R) { CHECK_NEAR(y[R], x[R], 1e-4); CHECK_NEAR(y[2 * R - 1], x[2 * R - 1], 1e-4); }
    free(y);
    /* flushed, not synced: a file made from others (import, save) goes to the disk at close */
    CHECK(wav_writer_syncs(w) == 0);

    /* truncation drops the tail (used to cut auto-stop silence) and close patches sizes */
    CHECK(wav_writer_append(w, x + 3 * R, 2 * R) == TC_OK);
    CHECK(wav_writer_truncate(w, 4 * R + 17) == TC_OK && wav_writer_frames(w) == 4 * R + 17);
    CHECK(wav_writer_truncate(w, 5 * R) == TC_OK && wav_writer_frames(w) == 4 * R + 17);
    CHECK(wav_writer_append(w, x, 10) == TC_OK);
    CHECK(wav_writer_close(w) == TC_OK);
    CHECK(wav_read(PATH, &y, &n, &sr) == TC_OK && n == 4 * R + 27);
    if (n == 4 * R + 27) { CHECK_NEAR(y[4 * R + 16], x[4 * R + 16], 1e-4); CHECK_NEAR(y[4 * R + 20], x[3], 1e-4); }
    free(y);
    FILE *f = fopen(PATH, "rb");
    fseek(f, 0, SEEK_END);
    CHECK(ftell(f) == 44 + 2 * (4 * R + 27));
    fclose(f);

    /* a live recording asks for the sync: on the disk every ~2 s of audio */
    CHECK(wav_writer_open_bits(PATH, R, 24, &w) == TC_OK);
    wav_writer_set_sync(w, 1);
    CHECK(wav_writer_append(w, x, R) == TC_OK && wav_writer_syncs(w) == 0);
    for (int k = 1; k < 5; k++) CHECK(wav_writer_append(w, x + k * R, R) == TC_OK);
    CHECK(wav_writer_syncs(w) == 2);
    CHECK(wav_read(PATH, &y, &n, &sr) == TC_OK && n >= 4 * R && n <= 5 * R);
    free(y);
    CHECK(wav_writer_close(w) == TC_OK);

    /* sizes past the end of the file (garbage after a crash), plus a torn last frame */
    CHECK(wav_write(PATH, x, R, R) == TC_OK);
    f = fopen(PATH, "r+b");
    unsigned char big[4];
    put32(big, 0xFFFFFFF0u);
    fseek(f, 4, SEEK_SET);
    fwrite(big, 1, 4, f);
    fseek(f, 40, SEEK_SET);
    fwrite(big, 1, 4, f);
    fseek(f, 0, SEEK_END);
    fputc(0x12, f);
    fclose(f);
    CHECK(wav_read(PATH, &y, &n, &sr) == TC_OK && n == R && sr == R);
    if (n == R) CHECK_NEAR(y[R - 1], x[R - 1], 1e-4);
    free(y);
    free(x);
}

/* The 24-bit writer (recorded originals): rounding, clipping, the header, the
 * pad byte of an odd data chunk, and what a crash leaves. */
static int32_t raw24(const unsigned char *p)
{
    return (int32_t)(((uint32_t)p[0] << 8) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 24)) >> 8;
}

static void test_24bit(void)
{
    const double lsb = 1.0 / 8388608.0;
    enum { N = 20000, R = 8000 };
    float *x = malloc((N > 5 * R ? N : 5 * R) * sizeof *x), *y = NULL;
    int64_t n = 0;
    int sr = 0;
    for (int i = 0; i < N; i++) x[i] = (float)(0.9 * sin(2 * TPI * 441.0 * i / SR) + 1e-4 * sin(i * 0.37));

    /* round trip within half a step (the nearest one), streamed in uneven pieces */
    wav_writer *w;
    CHECK(wav_writer_open_bits(PATH, SR, 24, &w) == TC_OK);
    for (int i = 0; i < N; i += 777) CHECK(wav_writer_append(w, x + i, i + 777 <= N ? 777 : N - i) == TC_OK);
    CHECK(wav_writer_close(w) == TC_OK);
    wav_reader *r;
    wav_info info;
    CHECK(wav_reader_open(PATH, &r, &info) == TC_OK);
    CHECK(info.bits == 24 && info.channels == 1 && info.sample_rate == SR && info.frames == N);
    wav_reader_close(r);
    CHECK(wav_read(PATH, &y, &n, &sr) == TC_OK && n == N && sr == SR);
    double worst = 0;
    for (int i = 0; i < N && n == N; i++) worst = fmax(worst, fabs((double)x[i] - y[i]));
    CHECK(worst <= 0.5 * lsb + 1e-12);
    free(y);
    /* the header: PCM, 3 bytes a frame; an even data chunk, no pad */
    FILE *f = fopen(PATH, "rb");
    unsigned char h[44];
    CHECK(f && fread(h, 1, 44, f) == 44);
    CHECK(h[20] == 1 && h[22] == 1 && h[32] == 3 && h[34] == 24);
    CHECK(h[28] + 256 * h[29] + 65536 * h[30] == SR * 3);
    fseek(f, 0, SEEK_END);
    CHECK(ftell(f) == 44 + 3 * N);
    fclose(f);

    /* steps, ties to even, full scale and beyond: no wrapping */
    float v[12] = { 0.0f, (float)(1.5 * lsb), (float)(2.5 * lsb), (float)(-1.5 * lsb), (float)(0.49 * lsb),
                    1.0f, -1.0f, 2.0f, -2.0f, 0.99999994f, (float)HUGE_VAL, (float)-HUGE_VAL };
    int32_t want[12] = { 0, 2, 2, -2, 0, 8388607, -8388608, 8388607, -8388608, 8388607, 8388607, -8388608 };
    CHECK(wav_writer_open_bits(PATH, SR, 24, &w) == TC_OK);
    CHECK(wav_writer_append(w, v, 12) == TC_OK);
    CHECK(wav_writer_append(w, v, 1) == TC_OK);             /* 13 frames: 39 bytes, odd */
    CHECK(wav_writer_close(w) == TC_OK);
    unsigned char d[44 + 40];
    f = fopen(PATH, "rb");
    CHECK(f && fread(d, 1, sizeof d, f) == sizeof d);       /* the data and its pad byte */
    CHECK(fgetc(f) == EOF);
    fclose(f);
    for (int i = 0; i < 12; i++) {
        if (raw24(d + 44 + 3 * i) != want[i]) printf("sample %d: %d, expected %d\n", i, raw24(d + 44 + 3 * i), want[i]);
        CHECK(raw24(d + 44 + 3 * i) == want[i]);
    }
    CHECK(d[44 + 39] == 0);
    CHECK(d[40] + 256 * d[41] == 39 && d[4] + 256 * d[5] == 36 + 40);   /* data 39, RIFF with the pad */
    CHECK(wav_read(PATH, &y, &n, &sr) == TC_OK && n == 13);
    if (n == 13) { CHECK(y[5] == (float)(8388607 * lsb) && y[6] == -1.0f && y[12] == 0.0f); }
    free(y);

    /* not closed (a crash): what was flushed reads, up to a torn last frame */
    for (int i = 0; i < 5 * R; i++) x[i] = (float)(0.5 * sin(2 * TPI * 300.0 * i / R));
    CHECK(wav_writer_open_bits(PATH, R, 24, &w) == TC_OK);
    CHECK(wav_writer_append(w, x, 3 * R) == TC_OK);
    CHECK(wav_read(PATH, &y, &n, &sr) == TC_OK && sr == R);
    CHECK(n >= 2 * R && n <= 3 * R);
    if (n >= 2 * R) { CHECK_NEAR(y[R], x[R], lsb); CHECK_NEAR(y[2 * R - 1], x[2 * R - 1], lsb); }
    free(y);
    /* truncation (the auto-stop's silence) counts 3 bytes a frame */
    CHECK(wav_writer_truncate(w, R + 1) == TC_OK && wav_writer_frames(w) == R + 1);
    CHECK(wav_writer_close(w) == TC_OK);
    CHECK(wav_read(PATH, &y, &n, &sr) == TC_OK && n == R + 1);
    if (n == R + 1) CHECK_NEAR(y[R], x[R], lsb);
    free(y);
    f = fopen(PATH, "rb");
    fseek(f, 0, SEEK_END);
    CHECK(ftell(f) == 44 + 3 * (R + 1) + 1);
    fclose(f);
    /* a closed file cut mid-frame and its header zeroed, as if never patched */
    f = fopen(PATH, "r+b");
    unsigned char zero[4] = { 0 };
    fseek(f, 4, SEEK_SET);
    fwrite(zero, 1, 4, f);
    fseek(f, 40, SEEK_SET);
    fwrite(zero, 1, 4, f);
    fflush(f);
    CHECK(tc_ftruncate(f, 44 + 3 * R + 2) == 0);
    fclose(f);
    CHECK(wav_read(PATH, &y, &n, &sr) == TC_OK && n == R);
    if (n == R) CHECK_NEAR(y[R - 1], x[R - 1], lsb);
    free(y);

    CHECK(wav_writer_open_bits(PATH, SR, 20, &w) == TC_E_ARG);
    free(x);
}

/* Files beside the program in the installed layouts: bin/ next to share/tapes/. */
static void test_resource(void)
{
    char out[256];
    CHECK(tc_mkdir("tres") == 0); CHECK(tc_mkdir("tres/bin") == 0); CHECK(tc_mkdir("tres/share") == 0);
    CHECK(tc_mkdir("tres/share/tapes") == 0); CHECK(tc_mkdir("tres/share/tapes/models") == 0);
    FILE *f = fopen("tres/share/tapes/vad.bin", "wb");
    CHECK(f != NULL);
    if (f) fclose(f);

    CHECK(tc_resource("tres/bin/", "vad.bin", 0, out, sizeof out) == 1);
    CHECK(strcmp(out, "tres/share/tapes/vad.bin") == 0);       /* not tres/bin/../share */
    CHECK(tc_resource("tres/bin/", "models", 1, out, sizeof out) == 1);
    CHECK(strcmp(out, "tres/share/tapes/models") == 0);
    CHECK(tc_resource("tres/bin/", "models", 0, out, sizeof out) == 0);   /* a folder, not a file */
    CHECK(strcmp(out, "tres/bin/models") == 0);
    CHECK(tc_resource("tres/share/tapes/", "vad.bin", 0, out, sizeof out) == 1);
    CHECK(strcmp(out, "tres/share/tapes/vad.bin") == 0);
    CHECK(tc_resource("", "tres/share/tapes/vad.bin", 0, out, sizeof out) == 1);
    CHECK(tc_resource("tres/bin/", "missing.bin", 0, out, sizeof out) == 0);

    remove("tres/share/tapes/vad.bin");
    RMDIR("tres/share/tapes/models"); RMDIR("tres/share/tapes"); RMDIR("tres/share");
    RMDIR("tres/bin"); RMDIR("tres");
    CHECK(tc_path_kind("tres") == TC_PATH_NONE);
}


/* A copy of the first `bytes` bytes of from at to: what is on the disk after a power cut when only
 * that much had been synced. */
static void copy_head(const char *from, const char *to, long bytes)
{
    FILE *a = fopen(from, "rb"), *b = fopen(to, "wb");
    char buf[4096];
    long left = bytes;
    while (a && b && left > 0) {
        size_t k = fread(buf, 1, left < (long)sizeof buf ? (size_t)left : sizeof buf, a);
        if (!k) break;
        fwrite(buf, 1, k, b);
        left -= (long)k;
    }
    if (a) fclose(a);
    if (b) fclose(b);
}

static uint32_t rd32f(const char *path, long at)
{
    unsigned char p[4] = { 0 };
    FILE *f = fopen(path, "rb");
    if (f) {
        fseek(f, at, SEEK_SET);
        if (fread(p, 1, 4, f) != 4) memset(p, 0, 4);
        fclose(f);
    }
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

/* A recording cut off: the power gone with what was not synced (the file as of the last fsync), or
 * the program killed with a frame half written; wav_repair makes the header say what is there. */
static void test_repair(void)
{
    enum { R = 8000 };
    const char *cut = "test_wav_cut.wav";
    float *x = malloc(40 * R * sizeof *x);
    for (int i = 0; i < 40 * R; i++) x[i] = (float)(0.5 * sin(2 * TPI * 300.0 * i / R));
    wav_writer *w;
    CHECK(wav_writer_open_bits(PATH, R, 24, &w) == TC_OK);
    wav_writer_set_sync(w, 1);
    CHECK(wav_writer_append(w, x, 5 * R + R / 3) == TC_OK);
    int64_t synced = wav_writer_synced(w);
    CHECK(synced >= 4 * R && synced <= 5 * R + R / 3);
    /* the power cut: the file as the disk has it, the header never patched (under 30 s) */
    copy_head(PATH, cut, 44 + (long)synced * 3);
    CHECK(rd32f(cut, 40) == 0);
    int64_t n = -1;
    int was_cut = 0;
    CHECK(wav_repair(cut, &n, &was_cut) == TC_OK && was_cut && n == synced);
    CHECK(rd32f(cut, 40) == (uint32_t)(n * 3) && rd32f(cut, 4) == (uint32_t)(36 + n * 3 + ((n * 3) & 1)));
    float *y = NULL;
    int64_t m = 0;
    int sr = 0;
    CHECK(wav_read(cut, &y, &m, &sr) == TC_OK && m == n && sr == R);
    if (m == n && n > R) CHECK_NEAR(y[n - 1], x[n - 1], 1e-4);
    free(y);
    /* whole now: nothing more to do */
    CHECK(wav_repair(cut, &m, &was_cut) == TC_OK && !was_cut && m == n);
    /* past 30 s the header said 30 s; killed with a frame torn in half */
    CHECK(wav_writer_append(w, x, 30 * R) == TC_OK);
    int64_t all = wav_writer_frames(w);
    FILE *f = fopen(PATH, "rb");
    fseek(f, 0, SEEK_END);
    long have = ftell(f);               /* what the program had handed to the system when killed */
    fclose(f);
    CHECK(have >= 44 + (all - R) * 3 && have <= 44 + all * 3);
    copy_head(PATH, cut, have);
    CHECK(rd32f(cut, 40) == (uint32_t)(all * 3));     /* patched once 30 s more had come */
    f = fopen(cut, "ab");
    fputc(1, f);
    fputc(2, f);                        /* and a frame half written */
    fclose(f);
    int64_t want = (have + 2 - 44) / 3;
    CHECK(wav_repair(cut, &n, &was_cut) == TC_OK && was_cut && n == want);
    long size = 0;
    f = fopen(cut, "rb");
    fseek(f, 0, SEEK_END);
    size = ftell(f);
    fclose(f);
    CHECK(size == 44 + want * 3 + ((want * 3) & 1) && rd32f(cut, 40) == (uint32_t)(want * 3));
    CHECK(wav_writer_close(w) == TC_OK);
    /* a file of another program (a chunk after the data) and one that is not this header: left alone */
    CHECK(wav_repair(PATH, &n, &was_cut) == TC_OK && !was_cut && n == all);
    f = fopen(cut, "wb");
    fputs("RIFF\x10\0\0\0WAVEjunk", f);
    fclose(f);
    CHECK(wav_repair(cut, &n, &was_cut) == TC_E_FORMAT && !was_cut);
    /* nothing recorded: the header alone */
    CHECK(wav_writer_open_bits(PATH, R, 16, &w) == TC_OK);
    wav_writer_set_sync(w, 1);
    copy_head(PATH, cut, 1000);         /* the header is in the file at once */
    CHECK(wav_writer_close(w) == TC_OK);
    CHECK(wav_repair(cut, &n, &was_cut) == TC_OK && n == 0);
    remove(cut);
    free(x);
}

int main(void)
{
    test_resource();
    test_repair();
    test_roundtrip();
    test_streaming_and_range();
    test_formats();
    test_crash_safety();
    test_24bit();
    remove(PATH);
    TEST_DONE();
}
