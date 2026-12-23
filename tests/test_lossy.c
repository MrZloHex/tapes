/* MP3, Opus and M4A originals (src/core/mp3.c, oggopus.c and m4a.c, through
 * wav.h and store.h): every bitrate offered written and read back (length,
 * alignment, level, a 1 kHz tone), the same through ffmpeg when it is
 * installed, seeking, the check that guards replacing a WAV, and cut, damaged
 * and malformed files. M4A only in a build with AAC (TAPES_WITH_AAC); without
 * it an M4A file is TC_E_NOCODEC. */
#include <lame.h>
#include <stdlib.h>
#include <string.h>

#include "store.h"
#include "testutil.h"
#include "wav.h"

#define SR 48000
#define N (6 * SR + 777)
#define WPATH "test_lossy_src.wav"
#define CPATH "test_lossy_cut.bin"
#define XPATH "test_lossy_ext.raw"
#ifndef FUZZ
#define FUZZ 3000                   /* randomly damaged M4A files read */
#endif

#ifdef _WIN32
#define DEVNULL "NUL"
#define popen _popen
#define pclose _pclose
#else
#define DEVNULL "/dev/null"
#endif

static unsigned char *slurp(const char *path, int64_t *len)
{
    FILE *f = fopen(path, "rb");
    *len = 0;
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

/* The lossy formats this build has: MP3, Opus and (with AAC) M4A. */
static int lossy_formats(int out[3])
{
    int n = 0;
    out[n++] = AF_MP3;
    out[n++] = AF_OPUS;
    if (store_codec_of(AF_M4A)) out[n++] = AF_M4A;
    return n;
}

static const char *ffmpeg_name(int format)
{
    return format == AF_MP3 ? "mp3" : format == AF_OPUS ? "opus" : "aac";
}

static int have(const char *cmd)
{
    char c[256];
    snprintf(c, sizeof c, "%s >" DEVNULL " 2>&1", cmd);
    return system(c) == 0;
}

/* 0-1 s hiss, 1-2 s a 1 kHz tone at -6 dBFS, then speech-like bursts over hiss. */
static void make_source(float *x, int64_t n, double gain)
{
    double lp = 0, lp2 = 0;
    g_lcg = 777;
    for (int64_t i = 0; i < n; i++) {
        double t = (double)i / SR, v;
        lp += 0.25 * (lcg_noise() - lp);
        lp2 += 0.25 * (lp - lp2);
        if (t >= 1 && t < 2) v = 0.5 * sin(2 * TPI * 1000 * t);
        else if (t >= 2) v = (fmod(t, 1.1) < 0.7 ? 0.9 * (0.6 + 0.4 * sin(2 * TPI * 4 * t)) : 0) * lp2 * 4;
        else v = 0;
        x[i] = (float)(gain * (v + 0.003 * lcg_noise()));
    }
}

static double rms(const float *x, int64_t a, int64_t b)
{
    double s = 0;
    for (int64_t i = a; i < b; i++) s += (double)x[i] * x[i];
    return b > a ? sqrt(s / (double)(b - a)) : 0;
}

/* The tone's frequency from the zero crossings in 1.1-1.9 s (interpolated). */
static double tone_hz(const float *x)
{
    int64_t a = SR * 11 / 10, b = SR * 19 / 10;
    double first = -1, last = -1;
    int count = 0;
    for (int64_t i = a + 1; i < b; i++)
        if (x[i - 1] < 0 && x[i] >= 0) {
            double at = (double)(i - 1) + x[i - 1] / (double)(x[i - 1] - x[i]);
            if (first < 0) first = at;
            last = at;
            count++;
        }
    return count > 1 ? (count - 1) * (double)SR / (last - first) : 0;
}

/* Where y lines up with x best (frames y lags x by), in the bursts at 2.5-3.5 s. */
static int lag_of(const float *x, const float *y, int64_t n)
{
    int best = 0;
    double bv = -1e300;
    for (int lag = -1500; lag <= 1500; lag++) {
        double s = 0;
        for (int64_t i = SR * 5 / 2; i < SR * 7 / 2 && i + lag < n; i++) s += (double)x[i] * y[i + lag];
        if (s > bv) {
            bv = s;
            best = lag;
        }
    }
    return best;
}

/* The same measurements on someone else's decode (ffmpeg, mono float). */
static void check_ffmpeg(const char *path, const char *codec, const float *src, int64_t slack)
{
    char c[512];
    snprintf(c, sizeof c, "ffprobe -v error -show_entries stream=codec_name,sample_rate,channels -of csv=p=0 %s > %s",
             path, XPATH);
    CHECK(system(c) == 0);
    int64_t len = 0;
    unsigned char *p = slurp(XPATH, &len);
    char want[64];
    snprintf(want, sizeof want, "%s,48000,1", codec);
    CHECK(p && len >= (int64_t)strlen(want) && !memcmp(p, want, strlen(want)));
    free(p);
    snprintf(c, sizeof c, "ffmpeg -nostdin -v error -y -i %s -f f32le %s", path, XPATH);
    CHECK(system(c) == 0);
    p = slurp(XPATH, &len);
    int64_t n = len / 4;
    float *y = (float *)p;
    CHECK(p && llabs(n - N) <= slack);
    if (!p || n < 2 * SR) {
        free(p);
        return;
    }
    CHECK_NEAR(20 * log10(rms(y, SR * 11 / 10, SR * 19 / 10) / rms(src, SR * 11 / 10, SR * 19 / 10)), 0, 1.0);
    CHECK_NEAR(tone_hz(y), 1000, 2);
    CHECK(n < SR * 7 / 2 || abs(lag_of(src, y, n)) <= 2);
    printf("  ffmpeg: %s, %lld frames (%+lld), lag %d\n", want, (long long)n, (long long)(n - N),
           n >= SR * 7 / 2 ? lag_of(src, y, n) : 0);
    free(p);
}

/* Every bitrate offered: what comes back, and the check that guards replacing the WAV. */
static void test_round_trip(const float *src, int ffmpeg)
{
    int fmts[3], nf = lossy_formats(fmts);
    for (int f = 0; f < nf; f++) {
        const store_codec *c = store_codec_of(fmts[f]);
        CHECK(c && !c->lossless && c->encode && c->n > 0);
        for (int v = 0; c && v < c->n; v++) {
            char path[64];
            snprintf(path, sizeof path, "test_lossy_%d%s", c->values[v], c->ext);
            store_opts o = { c->format, c->values[v], NULL, NULL };
            remove(path);
            CHECK(store_original(WPATH, path, &o) == TC_OK);
            wav_reader *r = NULL;
            wav_info info = { 0 }, pr = { 0 };
            CHECK(wav_reader_open(path, &r, &info) == TC_OK);
            if (r) wav_reader_close(r);
            CHECK(info.format == c->format && info.channels == 1 && info.sample_rate == SR && info.frames == N &&
                  info.kbps == c->values[v] && info.bits == 0);
            CHECK(wav_probe(path, &pr) == TC_OK && pr.format == c->format && pr.kbps == c->values[v]);
            float *y = NULL;
            int64_t n = 0;
            CHECK(wav_read(path, &y, &n, NULL) == TC_OK && n == N);
            if (!y || n != N) {
                free(y);
                continue;
            }
            double db = 20 * log10(rms(y, SR * 11 / 10, SR * 19 / 10) / rms(src, SR * 11 / 10, SR * 19 / 10));
            double hz = tone_hz(y);
            int lag = lag_of(src, y, n);
            int64_t len = 0;
            unsigned char *bytes = slurp(path, &len);
            free(bytes);
            printf("%s %d kbps: %lld frames (source %d), residual offset %d samples, tone %.2f Hz, level %+.2f dB, "
                   "%.1f kbps on the disk\n", c->name, c->values[v], (long long)n, N, lag, hz, db,
                   len * 8.0 / ((double)N / SR) / 1000);
            CHECK_NEAR(db, 0, 1.0);
            CHECK_NEAR(hz, 1000, 2);
            /* MP3 and M4A: in place to the sample; Opus: within 2 samples (libopus' speech
             * modes at the lower bitrates come out 2 samples early) */
            CHECK(c->format != AF_OPUS ? lag == 0 : abs(lag) <= 2);
            int finite = 1;
            for (int64_t i = 0; i < n; i++) finite &= isfinite(y[i]) != 0;
            CHECK(finite);
            if (ffmpeg) check_ffmpeg(path, ffmpeg_name(c->format), src, c->slack);
            free(y);
        }
    }
}

/* Seeks land where a read from the start would be. */
static void test_seek(void)
{
    static const char *const files[] = { "test_lossy_128.mp3", "test_lossy_64.mp3", "test_lossy_48.opus",
                                         "test_lossy_24.opus", "test_lossy_96.m4a", "test_lossy_48.m4a" };
    for (int f = 0; f < (store_codec_of(AF_M4A) ? 6 : 4); f++) {
        float *full = NULL;
        int64_t n = 0;
        CHECK(wav_read(files[f], &full, &n, NULL) == TC_OK && n == N);
        wav_reader *r = NULL;
        wav_info info;
        CHECK(wav_reader_open(files[f], &r, &info) == TC_OK);
        if (!r || !full) {
            free(full);
            continue;
        }
        float buf[3000];
        double worst = 0, worst_db = 0;
        int bad = 0;
        g_lcg = 99 + f;
        for (int k = 0; k < 60; k++) {
            int64_t at = k == 0 ? 0 : k == 1 ? N - 10 : (int64_t)((lcg_noise() + 1) / 2 * (N - 1));
            int64_t want = at + 3000 <= N ? 3000 : N - at;
            CHECK(wav_reader_seek(r, at) == TC_OK);
            int64_t got = wav_reader_read(r, buf, 3000);
            if (got != want) bad++;
            for (int64_t i = 0; i < got && i < want; i++) worst = fmax(worst, fabs(buf[i] - full[at + i]));
            /* the level of what came, against a read from the start, where there is sound */
            double a = rms(buf, 0, got), b = rms(full, at, at + got);
            if (got == want && got >= 1000 && b > 0.01) worst_db = fmax(worst_db, fabs(20 * log10(a / b)));
        }
        CHECK(wav_reader_seek(r, N + 1) == TC_E_ARG && wav_reader_seek(r, N) == TC_OK &&
              wav_reader_read(r, buf, 10) == 0);
        printf("%s: 60 seeks, largest difference from a read from the start %.2g (level within %.2f dB)\n", files[f],
               worst, worst_db);
        CHECK(bad == 0);
        /* MP3 seeks decode the frames before them as a read from the start would; Opus
         * starts its decoder 80 ms early and settles to within a small difference; M4A
         * starts a new decoder one access unit early (the overlap): the same samples,
         * except at 48 kbps, where AAC fills some bands with noise (perceptual noise
         * substitution), drawn afresh from where the decoder started: the same level */
        if (strstr(files[f], "_48.m4a")) {
            CHECK(worst_db <= 1.0);
            /* a part read twice (as speech to text and the cleaned copies read): the same samples */
            float *a = NULL, *b = NULL;
            int64_t na = 0, nb = 0;
            CHECK(wav_read_range(files[f], SR * 3, SR * 4, &a, &na, NULL) == TC_OK &&
                  wav_read_range(files[f], SR * 3, SR * 4, &b, &nb, NULL) == TC_OK && na == SR && nb == SR &&
                  !memcmp(a, b, SR * sizeof *a));
            free(a);
            free(b);
        } else {
            CHECK(worst <= (strstr(files[f], ".opus") ? 0.02 : 1e-6));
        }
        wav_reader_close(r);
        free(full);
    }
}

/* The check: a short, quiet, silent or wrong file is caught; a good one passes. */
static void test_check(const float *src)
{
    store_opts mp3 = { AF_MP3, 128, NULL, NULL }, opus = { AF_OPUS, 48, NULL, NULL }, m4a = { AF_M4A, 96, NULL, NULL };
    CHECK(store_check(WPATH, "test_lossy_128.mp3", &mp3) == TC_OK);
    CHECK(store_check(WPATH, "test_lossy_48.opus", &opus) == TC_OK);
    CHECK(store_check(WPATH, "test_lossy_48.opus", &mp3) == STORE_MISMATCH);         /* not what was asked for */
    if (store_codec_of(AF_M4A)) {
        CHECK(store_check(WPATH, "test_lossy_96.m4a", &m4a) == TC_OK);
        CHECK(store_check(WPATH, "test_lossy_96.m4a", &mp3) == STORE_MISMATCH);
        CHECK(store_check(WPATH, "test_lossy_128.mp3", &m4a) == STORE_MISMATCH);
    } else {
        CHECK(store_check(WPATH, "test_lossy_128.mp3", &m4a) == TC_E_ARG);         /* no such format here */
    }
    CHECK(store_check(WPATH, "missing.mp3", &mp3) == STORE_MISMATCH);
    /* cut to half */
    int64_t len = 0;
    unsigned char *p = slurp("test_lossy_128.mp3", &len);
    spit(CPATH, p, len / 2);
    free(p);
    CHECK(store_check(WPATH, CPATH, &mp3) == STORE_MISMATCH);
    /* made from the sound 3 dB quieter, or from silence */
    float *x = malloc(N * sizeof *x);
    wav_writer *w;
    for (int k = 0; k < 2 && x; k++) {
        if (k == 0) {
            for (int64_t i = 0; i < N; i++) x[i] = src[i] * 0.7071f;
        } else {
            memset(x, 0, N * sizeof *x);
        }
        CHECK(wav_writer_open_bits("test_lossy_other.wav", SR, 24, &w) == TC_OK && wav_writer_append(w, x, N) == TC_OK &&
              wav_writer_close(w) == TC_OK);
        CHECK(store_original("test_lossy_other.wav", CPATH, &mp3) == TC_OK);
        CHECK(store_check(WPATH, CPATH, &mp3) == STORE_MISMATCH);
        if (k == 1) CHECK(store_check("test_lossy_other.wav", CPATH, &mp3) == TC_OK);     /* silence for silence */
        if (store_codec_of(AF_M4A)) {
            CHECK(store_original("test_lossy_other.wav", CPATH, &m4a) == TC_OK);
            CHECK(store_check(WPATH, CPATH, &m4a) == STORE_MISMATCH);
            if (k == 1) CHECK(store_check("test_lossy_other.wav", CPATH, &m4a) == TC_OK);
        }
    }
    free(x);
    remove("test_lossy_other.wav");
    remove(CPATH);
}

/* Rates a format does not take, places it cannot write, and stopping: nothing is left. */
static int stop_now(void *ud)
{
    (void)ud;
    return 1;
}

static void test_refusals(const float *src)
{
    /* what each format takes, and where a kept copy goes */
    CHECK(store_takes(AF_MP3, 48000, 24) && store_takes(AF_MP3, 44100, 16) && store_takes(AF_MP3, 32000, 24) &&
          !store_takes(AF_MP3, 16000, 16) && !store_takes(AF_MP3, 48000, 32) && store_takes(AF_OPUS, 48000, 16) &&
          !store_takes(AF_OPUS, 44100, 16) && store_takes(AF_FLAC, 16000, 16) && !store_takes(AF_FLAC, 48000, 32) &&
          store_takes(AF_WAV, 16000, 32) && !store_takes(AF_COUNT, 48000, 16));
    if (store_codec_of(AF_M4A))
        CHECK(store_takes(AF_M4A, 48000, 24) && store_takes(AF_M4A, 44100, 16) && store_takes(AF_M4A, 8000, 16) &&
              store_takes(AF_M4A, 96000, 24) && store_takes(AF_M4A, 22050, 24) && !store_takes(AF_M4A, 7350, 16) &&
              !store_takes(AF_M4A, 50000, 16) && !store_takes(AF_M4A, 192000, 24) && !store_takes(AF_M4A, 48000, 32));
    else
        CHECK(!store_takes(AF_M4A, 48000, 24) && !store_codec_by_id("m4a"));
    char b[64];
    CHECK(store_beside("audio/t-1/x-original.wav", AF_MP3, b, sizeof b) && !strcmp(b, "audio/t-1/x-original.mp3"));
    CHECK(store_beside("a.b/x", AF_OPUS, b, sizeof b) && !strcmp(b, "a.b/x.opus"));
    CHECK(!store_beside("x-original.wav", AF_FLAC, b, sizeof b) && !store_beside("x-original.wav", AF_WAV, b, sizeof b));
    CHECK(!store_beside("x-original.mp3", AF_MP3, b, sizeof b) && !store_beside("x-original.wav", AF_MP3, b, 8));
    if (store_codec_of(AF_M4A))
        CHECK(store_beside("audio/t-1/x-original.wav", AF_M4A, b, sizeof b) && !strcmp(b, "audio/t-1/x-original.m4a"));

    wav_writer *w;
    CHECK(wav_writer_open_bits("test_lossy_44k.wav", 44100, 16, &w) == TC_OK && wav_writer_append(w, src, N) == TC_OK &&
          wav_writer_close(w) == TC_OK);
    store_opts opus = { AF_OPUS, 0, NULL, NULL }, mp3 = { AF_MP3, 0, NULL, NULL };
    remove(CPATH);
    CHECK(store_original("test_lossy_44k.wav", CPATH, &opus) == TC_E_FORMAT);
    FILE *f = fopen(CPATH, "rb");
    CHECK(!f);
    if (f) fclose(f);
    f = fopen(CPATH ".part", "rb");
    CHECK(!f);
    if (f) fclose(f);
    /* MP3 keeps 44.1 kHz, at its default bitrate */
    wav_info info = { 0 };
    wav_reader *r = NULL;
    CHECK(store_original("test_lossy_44k.wav", CPATH, &mp3) == TC_OK && wav_reader_open(CPATH, &r, &info) == TC_OK &&
          info.sample_rate == 44100 && info.frames == N && info.kbps == store_codec_of(AF_MP3)->def);
    if (r) wav_reader_close(r);
    CHECK(wav_writer_open_bits("test_lossy_96k.wav", 96000, 24, &w) == TC_OK && wav_writer_append(w, src, N) == TC_OK &&
          wav_writer_close(w) == TC_OK);
    CHECK(store_original("test_lossy_96k.wav", CPATH, &mp3) == TC_E_FORMAT);
    CHECK(store_original(WPATH, "no/such/dir/x.mp3", &mp3) == TC_E_IO);
    CHECK(store_original(WPATH, "no/such/dir/x.opus", &opus) == TC_E_IO);
    store_opts m4a = { AF_M4A, 0, NULL, NULL };
    if (store_codec_of(AF_M4A)) {
        /* M4A keeps 44.1 and 96 kHz, at its default bitrate; not 50 kHz */
        for (int k = 0; k < 2; k++) {
            r = NULL;
            remove(CPATH);
            CHECK(store_original(k ? "test_lossy_96k.wav" : "test_lossy_44k.wav", CPATH, &m4a) == TC_OK &&
                  wav_reader_open(CPATH, &r, &info) == TC_OK && info.sample_rate == (k ? 96000 : 44100) &&
                  info.frames == N && info.kbps == store_codec_of(AF_M4A)->def && info.format == AF_M4A);
            if (r) wav_reader_close(r);
        }
        CHECK(wav_writer_open_bits("test_lossy_50k.wav", 50000, 16, &w) == TC_OK && wav_writer_append(w, src, N) == TC_OK &&
              wav_writer_close(w) == TC_OK);
        remove(CPATH);
        CHECK(store_original("test_lossy_50k.wav", CPATH, &m4a) == TC_E_FORMAT);
        f = fopen(CPATH ".part", "rb");
        CHECK(!f);
        if (f) fclose(f);
        remove("test_lossy_50k.wav");
        CHECK(store_original(WPATH, "no/such/dir/x.m4a", &m4a) == TC_E_IO);
        store_opts stop4 = { AF_M4A, 0, stop_now, NULL };
        remove(CPATH);
        CHECK(store_original(WPATH, CPATH, &stop4) == STORE_STOPPED);
        f = fopen(CPATH ".part", "rb");
        CHECK(!f);
        if (f) fclose(f);
    } else {
        CHECK(store_original(WPATH, CPATH, &m4a) == TC_E_ARG);
    }
    store_opts stop = { AF_OPUS, 0, stop_now, NULL };
    remove(CPATH);
    CHECK(store_original(WPATH, CPATH, &stop) == STORE_STOPPED);
    f = fopen(CPATH ".part", "rb");
    CHECK(!f);
    if (f) fclose(f);
    remove("test_lossy_44k.wav");
    remove("test_lossy_96k.wav");
    remove(CPATH);
}

/* Reads every frame it says it has; all finite. 0 if it did not open. */
static int read_all(const char *path, int64_t *frames, float **out)
{
    float *y = NULL;
    int64_t n = 0;
    *frames = -1;
    if (out) *out = NULL;
    if (wav_read(path, &y, &n, NULL) != TC_OK) return 0;
    int ok = 1;
    for (int64_t i = 0; i < n; i++) ok &= isfinite(y[i]) != 0;
    CHECK(ok);
    *frames = n;
    if (out) *out = y;
    else free(y);
    return 1;
}

/* A file cut anywhere reads up to the cut: as much as it holds (MP3: give or
 * take the last frame), the same as before. An M4A file has its tables (moov)
 * at the end: cut, it does not open at all. */
static void test_cuts(void)
{
    static const char *const files[] = { "test_lossy_128.mp3", "test_lossy_48.opus" };
    for (int f = 0; f < 2; f++) {
        int64_t len = 0, n = 0;
        unsigned char *p = slurp(files[f], &len);
        float *full = NULL;
        CHECK(p && read_all(files[f], &n, &full) && n == N);
        if (!p || !full) {
            free(p);
            free(full);
            continue;
        }
        int places = 0, opened = 0, prefix = 0;
        int64_t prev = 0;
        int monotonic = 1;
        for (int64_t cut = 0; cut <= len; cut += cut < 300 || cut + 433 > len - 300 ? 1 : 433) {
            spit(CPATH, p, cut);
            float *y = NULL;
            int64_t got = 0;
            places++;
            if (!read_all(CPATH, &got, &y)) continue;
            opened++;
            CHECK(got <= N);
            /* more file, at least as much sound; the MP3 decoder leaves out the last whole
             * frame when 1 to 3 bytes of the next one follow it */
            if (got < prev - (f == 0 ? 1152 : 0)) monotonic = 0;
            prev = got;
            /* what a cut file gives is the start of the whole file's sound, sample for sample */
            int same = got <= N && !memcmp(y, full, (size_t)got * sizeof *y);
            prefix += same;
            free(y);
        }
        printf("%s cut at %d places: %d opened, %d gave the start of the whole sound exactly\n", files[f], places, opened,
               prefix);
        CHECK(opened > places / 2 && prefix == opened && monotonic && prev == N);
        free(p);
        free(full);
    }
    remove(CPATH);
}

/* Damaged bytes and files that only look like MP3 or Ogg: an error or sound, never a crash. */
static void test_damage(void)
{
    static const char *const files[] = { "test_lossy_96.mp3", "test_lossy_32.opus" };
    for (int f = 0; f < 2; f++) {
        int64_t len = 0, n = 0;
        unsigned char *p = slurp(files[f], &len);
        int read = 0;
        g_lcg = 4242 + f;
        for (int k = 0; p && k < 120; k++) {
            unsigned char *q = malloc((size_t)len);
            memcpy(q, p, (size_t)len);
            int hits = 1 + k % 8;
            for (int h = 0; h < hits; h++) {
                int64_t at = (int64_t)((lcg_noise() + 1) / 2 * (len - 1));
                q[at] ^= (unsigned char)(1 + (k * 37 + h) % 255);
            }
            spit(CPATH, q, len);
            free(q);
            read += read_all(CPATH, &n, NULL);
        }
        printf("%s with damaged bytes: %d of 120 opened and read\n", files[f], read);
        free(p);
    }
    /* garbage behind each kind of start, and starts alone */
    static const unsigned char *const starts[] = { (const unsigned char *)"ID3\x03\x00\x00\x00\x00\x00\x10",
                                                   (const unsigned char *)"\xFF\xFB\x90\x64",
                                                   (const unsigned char *)"OggS\x00\x02" };
    static const int start_len[] = { 10, 4, 6 };
    int refused = 0, total = 0;
    for (int s = 0; s < 3; s++)
        for (int k = 0; k < 40; k++) {
            unsigned char q[5000];
            int len = start_len[s] + (k * 131) % (int)(sizeof q - 10);
            memcpy(q, starts[s], (size_t)start_len[s]);
            for (int i = start_len[s]; i < len; i++) q[i] = (unsigned char)(lcg_noise() * 128 + 128);
            spit(CPATH, q, k == 0 ? start_len[s] : len);
            int64_t n = 0;
            refused += !read_all(CPATH, &n, NULL);
            total++;
        }
    /* an Ogg stream that is not Opus; a valid Opus header and nothing else */
    int64_t len = 0, n = 0;
    unsigned char *p = slurp("test_lossy_48.opus", &len);
    if (p && len > 200) {
        unsigned char q[400];
        memcpy(q, p, 200);
        memcpy(q + 28, "OpusHeat", 8);
        spit(CPATH, q, 200);
        CHECK(!read_all(CPATH, &n, NULL));
        int64_t head = 28 + 19;                 /* the first page: header and OpusHead */
        spit(CPATH, p, head);
        CHECK(!read_all(CPATH, &n, NULL));
    }
    free(p);
    spit(CPATH, (const unsigned char *)"", 0);
    CHECK(!read_all(CPATH, &n, NULL));
    printf("files that only start like MP3 or Ogg: %d of %d refused, none crashed\n", refused, total);
    remove(CPATH);
}

/* The Ogg page checksum (CRC-32, polynomial 0x04C11DB7, not reflected, over the page with the
 * checksum field zero). */
static uint32_t ogg_crc(const unsigned char *p, int64_t n)
{
    uint32_t c = 0;
    for (int64_t i = 0; i < n; i++) {
        c ^= (uint32_t)p[i] << 24;
        for (int k = 0; k < 8; k++) c = c & 0x80000000u ? c << 1 ^ 0x04C11DB7u : c << 1;
    }
    return c;
}

/* An Opus stream cut out of a longer one (RFC 7845 4.5): every audio page's granule position
 * 10 minutes on. The same sound and length, and seeks land on the same samples: no 10 minutes
 * of silence before it. */
static void test_opus_start(void)
{
    int64_t len = 0, n = 0, ns = 0;
    unsigned char *p = slurp("test_lossy_48.opus", &len);
    float *a = NULL, *b = NULL;
    CHECK(p && read_all("test_lossy_48.opus", &n, &a) && n == N);
    int pages = 0, shifted = 0;
    for (int64_t at = 0; p && at + 27 <= len && !memcmp(p + at, "OggS", 4); pages++) {
        int segs = p[at + 26];
        int64_t body = 0;
        for (int i = 0; i < segs && at + 27 + i < len; i++) body += p[at + 27 + i];
        int64_t size = 27 + segs + body;
        if (at + size > len) break;
        uint64_t g = 0;
        for (int i = 0; i < 8; i++) g |= (uint64_t)p[at + 6 + i] << (8 * i);
        if (pages >= 2 && g != UINT64_MAX) {       /* the audio pages; -1: no packet ends there */
            g += 600ull * SR;
            for (int i = 0; i < 8; i++) p[at + 6 + i] = (unsigned char)(g >> (8 * i));
            memset(p + at + 22, 0, 4);
            uint32_t c = ogg_crc(p + at, size);
            for (int i = 0; i < 4; i++) p[at + 22 + i] = (unsigned char)(c >> (8 * i));
            shifted++;
        }
        at += size;
    }
    CHECK(shifted >= 5);
    spit(CPATH, p, len);
    CHECK(read_all(CPATH, &ns, &b) && ns == N);
    CHECK(a && b && ns == n && !memcmp(a, b, (size_t)n * sizeof *a));
    wav_reader *r = NULL;
    wav_info info;
    float y[1000];
    CHECK(wav_reader_open(CPATH, &r, &info) == TC_OK && info.frames == N);
    static const int64_t at[] = { 3 * SR + 17, 1000, 5 * SR, 0 };
    for (int k = 0; r && a && k < 4; k++) {
        CHECK(wav_reader_seek(r, at[k]) == TC_OK && wav_reader_read(r, y, 1000) == 1000);
        double worst = 0;
        for (int i = 0; i < 1000; i++) worst = fmax(worst, fabs(y[i] - a[at[k] + i]));
        CHECK(worst <= 0.02);                   /* as test_seek: the decoder settles after a seek */
    }
    wav_reader_close(r);
    printf("opus starting 10 minutes on: %d pages moved, %lld frames read (%d expected)\n", shifted, (long long)ns, N);
    free(a);
    free(b);
    free(p);
    remove(CPATH);
}

/* ---- M4A: cut, damaged and made-up files ---- */

static uint32_t be32(const unsigned char *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}
static void put32(unsigned char *p, uint32_t v)
{
    p[0] = (unsigned char)(v >> 24); p[1] = (unsigned char)(v >> 16); p[2] = (unsigned char)(v >> 8); p[3] = (unsigned char)v;
}

/* Where a box is in an MP4 file, by its path ("moov/trak/mdia"): the offset of its
 * header; -1 if it is not there. The children of stsd and mp4a are not walked. */
static int64_t box_at(const unsigned char *p, int64_t len, const char *path)
{
    int64_t a = 0, b = len;
    for (;;) {
        int64_t found = -1;
        for (int64_t at = a; at + 8 <= b;) {
            uint32_t sz = be32(p + at);
            if (sz < 8 || sz > b - at) break;
            if (!memcmp(p + at + 4, path, 4)) {
                found = at;
                break;
            }
            at += sz;
        }
        if (found < 0 || !path[4]) return found;
        a = found + 8 + (!memcmp(path, "meta", 4) ? 4 : 0);
        b = found + be32(p + found);
        path += 5;
    }
}

/* The first place four bytes appear from a on; -1 if they do not. */
static int64_t find4(const unsigned char *p, int64_t len, int64_t a, const char *what)
{
    for (int64_t i = a; i + 4 <= len; i++)
        if (!memcmp(p + i, what, 4)) return i;
    return -1;
}

/* Opens and reads a file in full and probes it: 1 if it opened (its frames in *n). */
static int try_m4a(const unsigned char *q, int64_t len, int64_t *n)
{
    spit(CPATH, q, len);
    wav_info pr;
    wav_probe(CPATH, &pr);
    return read_all(CPATH, n, NULL);
}

#define STBL "moov/trak/mdia/minf/stbl/"

/* What a damaged M4A file gives: refused, or this many frames (-1: any). */
typedef struct {
    const char *what;
    const char *box;                /* the box changed ("" or NULL: by offset below) */
    int64_t field;                  /* the 32-bit word this far into it */
    uint32_t value;
    int64_t frames;                 /* -2: refused; -1: anything but a crash */
} m4a_case;

static void test_m4a_made_up(void)
{
    const char *base = "test_lossy_64.m4a";
    int64_t len = 0, n = 0, full = 0;
    unsigned char *p = slurp(base, &len);
    CHECK(p && read_all(base, &full, NULL) && full == N);
    if (!p) return;
    int64_t moov = box_at(p, len, "moov"), mdat = box_at(p, len, "mdat");
    CHECK(moov > 0 && mdat > 0 && moov > mdat && box_at(p, len, STBL "stco") > moov);
    unsigned char *q = malloc((size_t)len + 64);
    /* cut anywhere before its end: no moov, refused */
    int refused = 0, cuts = 0;
    for (int64_t cut = 0; cut < len; cut += cut < 64 || cut > moov - 64 ? 1 : 997) {
        int64_t got = 0;
        cuts++;
        refused += !try_m4a(p, cut, &got);
    }
    printf("test_lossy_64.m4a cut at %d places before its end: %d refused\n", cuts, refused);
    CHECK(refused == cuts);

    /* the encoder's delay, from the edit list; the sound in 64 access units (the first chunk) and in 100 */
    int64_t elst = box_at(p, len, "moov/trak/edts/elst"), prim = elst > 0 ? be32(p + elst + 20) : 0;
    int64_t chunk1 = 64 * 1024 - prim, au100 = 100 * 1024 - prim;
    CHECK(prim > 0 && prim < 4096);
    const m4a_case cases[] = {
        { "moov far too big", "moov", 0, 0xFFFFFFF0u, -2 },
        { "moov of 64-bit size", "moov", 0, 1, -2 },
        { "moov smaller than its header", "moov", 0, 4, -2 },
        { "mdat far too big", "mdat", 0, 0xFFFFFFFFu, -2 },
        { "mdat to the end of the file", "mdat", 0, 0, -2 },
        { "trak far too big", "moov/trak", 0, 0x7FFFFFFFu, -2 },
        { "no sound track", "moov/trak/mdia/hdlr", 16, 0x76696465u /* vide */, -2 },
        { "time scale 0", "moov/trak/mdia/mdhd", 20, 0, -2 },
        { "movie time scale 0 (iTunSMPB has the length)", "moov/mvhd", 20, 0, N },
        { "stsd lists none", STBL "stsd", 12, 0, -2 },
        { "not mp4a", STBL "stsd", 20, 0x616C6163u /* alac */, -2 },
        { "mp4a sound description 2", STBL "stsd", 32, 0x00020000u, -2 },
        { "stsz counts 2^32 - 1", STBL "stsz", 16, 0xFFFFFFFFu, N },
        { "stsz: one size 2^32 - 1", STBL "stsz", 20 + 4 * 100, 0xFFFFFFFFu, au100 },
        { "stsz: one size 0", STBL "stsz", 20 + 4 * 100, 0, au100 },
        { "stsz: all of size 2^31 - 1", STBL "stsz", 12, 0x7FFFFFFFu, -2 },
        { "stsz: all of size 1", STBL "stsz", 12, 1, -1 },
        { "stco counts 2^32 - 1", STBL "stco", 12, 0xFFFFFFFFu, N },
        { "stco: chunk 2 outside the file", STBL "stco", 20, 0xFFFFFF00u, chunk1 },
        { "stco: chunk 1 outside the file", STBL "stco", 16, 0x7FFFFFFFu, -2 },
        { "stco: chunk 2 in the moov", STBL "stco", 20, 0, -1 },
        { "stsc: first chunk 0", STBL "stsc", 16, 0, -2 },
        { "stsc: 2^32 - 1 in a chunk", STBL "stsc", 20, 0xFFFFFFFFu, N },
        { "stsc: none in the first chunks", STBL "stsc", 20, 0, -1 },
        { "stsc counts 2^32 - 1", STBL "stsc", 12, 0xFFFFFFFFu, -1 },
        { "elst: starts after the end", "moov/trak/edts/elst", 20, 0x7FFFFFFFu, 0 },
        { "elst: lasts 2^32 - 1", "moov/trak/edts/elst", 16, 0xFFFFFFFFu, -1 },
        { "elst counts 2^32 - 1", "moov/trak/edts/elst", 12, 0xFFFFFFFFu, N },
        { "elst: a pause only", "moov/trak/edts/elst", 20, 0xFFFFFFFFu, N },
        { "udta far too big", "moov/udta", 0, 0x7FFFFFF0u, N },
    };
    int nc = (int)(sizeof cases / sizeof *cases);
    for (int k = 0; k < nc; k++) {
        const m4a_case *c = &cases[k];
        memcpy(q, p, (size_t)len);
        int64_t at = box_at(p, len, c->box);
        CHECK(at >= 0);
        if (at < 0) continue;
        put32(q + at + c->field, c->value);
        int64_t got = -1;
        int ok = try_m4a(q, len, &got);
        printf("  %s: %s", c->what, ok ? "" : "refused\n");
        if (ok) printf("%lld frames\n", (long long)got);
        if (c->frames == -2) CHECK(!ok);
        else if (c->frames >= 0) CHECK(ok && got == c->frames);
        CHECK(!ok || got <= N || c->frames == -1);
    }
    /* the esds: descriptor lengths that never end, an AudioSpecificConfig that is not AAC-LC */
    int64_t esds = find4(p, len, moov, "esds");
    CHECK(esds > moov);
    if (esds > moov) {
        static const unsigned char endless[] = { 0x03, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
        memcpy(q, p, (size_t)len);
        memcpy(q + esds + 8, endless, sizeof endless);
        CHECK(!try_m4a(q, len, &n));
        int64_t asc = find4(p, len, esds, "\x05\x80\x80\x80");
        CHECK(asc > esds);
        static const unsigned char not_lc[][2] = { { 0x29, 0x88 }, { 0x17, 0x88 }, { 0xF8, 0x00 }, { 0x16, 0x88 } };
        for (int k = 0; asc > esds && k < 4; k++) {
            memcpy(q, p, (size_t)len);
            memcpy(q + asc + 5, not_lc[k], 2);    /* HE-AAC; an explicit rate cut off; AOT escape; rate 13 */
            CHECK(!try_m4a(q, len, &n));
        }
    }
    /* iTunSMPB alone (no edit list): the same sound */
    int64_t edts = box_at(p, len, "moov/trak/edts");
    if (edts > 0) {
        memcpy(q, p, (size_t)len);
        memcpy(q + edts + 4, "free", 4);
        float *a = NULL, *b = NULL;
        int64_t na = 0, nb = 0;
        spit(CPATH, q, len);
        CHECK(read_all(base, &na, &a) && read_all(CPATH, &nb, &b) && na == nb && na == N &&
              !memcmp(a, b, (size_t)na * sizeof *a));
        free(a);
        free(b);
        /* and with neither: every access unit, the delay included */
        int64_t smpb = find4(q, len, moov, "SMPB");    /* in the name: iTunSMPB */
        CHECK(smpb > 0);
        if (smpb > 0) q[smpb] = 'x';
        CHECK(try_m4a(q, len, &n) && n > N && n % 1024 == 0);
    }
    /* starts that look like MP4 and nothing else */
    static const unsigned char head[] = { 0, 0, 0, 0x14, 'f', 't', 'y', 'p', 'M', '4', 'A', ' ', 0, 0, 0, 0, 'M', '4', 'A', ' ' };
    for (int k = 0; k < 40; k++) {
        unsigned char g[3000];
        int gl = 8 + (k * 211) % (int)(sizeof g - 8);
        memcpy(g, head, sizeof head < (size_t)gl ? sizeof head : (size_t)gl);
        for (int i = (int)sizeof head; i < gl; i++) g[i] = (unsigned char)(lcg_noise() * 128 + 128);
        if (k % 3 == 1 && gl > 40) memcpy(g + 20, "\0\0\x0b\xb8moov", 8);   /* a moov running past the end */
        CHECK(!try_m4a(g, gl, &n));
    }
    free(q);
    free(p);
    remove(CPATH);
}

/* Thousands of randomly damaged M4A files (a second long): refused or read,
 * never a crash (the sanitizer build sees every read). */
static void test_m4a_fuzz(const float *src)
{
    wav_writer *w;
    CHECK(wav_writer_open_bits("test_lossy_1s.wav", SR, 16, &w) == TC_OK && wav_writer_append(w, src + SR, SR) == TC_OK &&
          wav_writer_close(w) == TC_OK);
    store_opts o = { AF_M4A, 64, NULL, NULL };
    CHECK(store_original("test_lossy_1s.wav", "test_lossy_1s.m4a", &o) == TC_OK);
    int64_t len = 0;
    unsigned char *p = slurp("test_lossy_1s.m4a", &len);
    remove("test_lossy_1s.wav");
    remove("test_lossy_1s.m4a");
    if (!p) return;
    int64_t moov = box_at(p, len, "moov");
    CHECK(moov > 0);
    unsigned char *q = malloc((size_t)len);
    static const uint32_t odd[] = { 0, 1, 7, 8, 9, 16, 0x7FFFFFFFu, 0x80000000u, 0xFFFFFFFFu, 0xFFFFFFF8u, 1024, 65536 };
    int opened = 0, kinds[4] = { 0 }, ok[4] = { 0 };
    g_lcg = 31337;
    for (int k = 0; k < FUZZ && q && moov > 0; k++) {
        memcpy(q, p, (size_t)len);
        int kind = k % 4;
        int64_t qlen = len, from = kind == 1 ? 0 : moov;
        uint32_t r = g_lcg;
        int hits = 1 + (int)(r >> 3) % 8;
        for (int h = 0; h < hits; h++) {
            int64_t at = from + (int64_t)((lcg_noise() + 1) / 2 * (double)(len - from - 1));
            if (kind == 2 && at + 4 <= len) {
                at &= ~(int64_t)3;
                if (at < from) at = from;
                uint32_t v = odd[(g_lcg >> 4) % (sizeof odd / sizeof *odd)];
                if ((g_lcg >> 12) % 4 == 0) v = (uint32_t)len + (uint32_t)((g_lcg >> 16) % 64) - 32;
                put32(q + at, v);
            } else {
                q[at] ^= (unsigned char)(1u << ((g_lcg >> 8) % 8)) | (unsigned char)((g_lcg >> 16) & 0xFF);
            }
        }
        if (kind == 3) qlen = moov + 8 + (int64_t)((lcg_noise() + 1) / 2 * (double)(len - moov - 8));
        int64_t n = 0;
        int got = try_m4a(q, qlen, &n);
        opened += got;
        kinds[kind]++;
        ok[kind] += got;
    }
    printf("%d randomly damaged M4A files (bytes in the moov, anywhere, words in the moov set to odd values, "
           "cut in the moov): %d/%d, %d/%d, %d/%d, %d/%d opened and read; none crashed\n",
           FUZZ, ok[0], kinds[0], ok[1], kinds[1], ok[2], kinds[2], ok[3], kinds[3]);
    CHECK(opened > 0);
    free(q);
    free(p);
    remove(CPATH);
}

/* Made with moov at the front (ffmpeg's +faststart), cut anywhere after it: the
 * sound up to the cut, as the whole file gives it. */
static void test_m4a_front(void)
{
    char c[512];
    snprintf(c, sizeof c, "ffmpeg -nostdin -v error -y -i test_lossy_96.m4a -c copy -movflags +faststart -f mp4 %s",
             "test_lossy_front.m4a");
    if (system(c) != 0) {
        printf("M4A with moov at the front: skipped (ffmpeg did not remux)\n");
        return;
    }
    int64_t len = 0, n = 0;
    unsigned char *p = slurp("test_lossy_front.m4a", &len);
    float *full = NULL, *mine = NULL;
    int64_t nm = 0;
    CHECK(p && read_all("test_lossy_front.m4a", &n, &full) && read_all("test_lossy_96.m4a", &nm, &mine));
    int64_t moov = p ? box_at(p, len, "moov") : -1, mdat = p ? box_at(p, len, "mdat") : -1;
    CHECK(moov >= 0 && mdat > moov);
    /* ffmpeg kept the delay (its edit list): the same sound, in the same place */
    printf("test_lossy_front.m4a: %lld frames (ours %lld)\n", (long long)n, (long long)nm);
    CHECK(n >= N && n < N + 2048 && nm == N && full && mine && !memcmp(full, mine, (size_t)N * sizeof *full));
    int places = 0, opened = 0, prefix = 0;
    int64_t prev = 0;
    int monotonic = 1;
    for (int64_t cut = mdat + 2000; p && full && mdat > 0 && cut <= len; cut += cut + 1500 > len ? 1 : 1499) {
        spit(CPATH, p, cut);
        float *y = NULL;
        int64_t got = 0;
        places++;
        if (!read_all(CPATH, &got, &y)) continue;
        opened++;
        if (got < prev) monotonic = 0;
        prev = got;
        prefix += got <= n && !memcmp(y, full, (size_t)got * sizeof *y);
        free(y);
    }
    printf("test_lossy_front.m4a (moov first) cut at %d places in its audio: %d opened, %d gave the start of the whole "
           "sound exactly\n", places, opened, prefix);
    CHECK(opened == places && prefix == opened && monotonic && prev == n);
    free(full);
    free(mine);
    free(p);
    remove("test_lossy_front.m4a");
    remove(CPATH);
}

/* A build without AAC: an M4A file is known and refused as such. */
static void test_m4a_absent(void)
{
    static const unsigned char head[] = { 0, 0, 0, 0x14, 'f', 't', 'y', 'p', 'M', '4', 'A', ' ', 0, 0, 0, 0, 'M', '4', 'A', ' ',
                                          0, 0, 0, 8, 'm', 'o', 'o', 'v' };
    spit(CPATH, head, sizeof head);
    wav_reader *r = NULL;
    wav_info info;
    int want = store_codec_of(AF_M4A) ? TC_E_FORMAT : TC_E_NOCODEC;
    CHECK(wav_reader_open(CPATH, &r, &info) == want && !r);
    CHECK(wav_probe(CPATH, &info) == want && info.format == AF_M4A);
    if (want == TC_E_NOCODEC) {
        CHECK(!strcmp(tc_strerror(TC_E_NOCODEC), "cannot read this format in this build"));
        printf("M4A in a build without AAC: \"%s\"\n", tc_strerror(want));
    }
    remove(CPATH);
}

static int have_encoder(const char *name)
{
    char c[256];
    snprintf(c, sizeof c, "ffmpeg -hide_banner -h encoder=%s", name);
    FILE *p = popen(c, "r");
    if (!p) return 0;
    char line[256];
    int found = 0;
    while (fgets(line, sizeof line, p))
        if (strstr(line, "Encoder ") && strstr(line, name)) found = 1;
    pclose(p);
    return found;
}

/* A joint-stereo MP3 with the sound in both channels, made with LAME here
 * (the app's writer only makes mono). */
static int stereo_mp3(const char *path, const float *x, int64_t n)
{
    lame_global_flags *gf = lame_init();
    if (!gf) return 0;
    lame_set_in_samplerate(gf, SR);
    lame_set_out_samplerate(gf, SR);
    lame_set_num_channels(gf, 2);
    lame_set_mode(gf, JOINT_STEREO);
    lame_set_brate(gf, 128);
    lame_set_bWriteVbrTag(gf, 1);
    int ok = lame_init_params(gf) >= 0;
    FILE *f = ok ? fopen(path, "wb") : NULL;
    unsigned char *buf = malloc(1 << 20);
    ok = f && buf;
    for (int64_t i = 0; ok && i < n; i += 4096) {
        int k = n - i < 4096 ? (int)(n - i) : 4096;
        int m = lame_encode_buffer_ieee_float(gf, x + i, x + i, k, buf, 1 << 20);
        ok = m >= 0 && fwrite(buf, 1, (size_t)m, f) == (size_t)m;
    }
    int m = ok ? lame_encode_flush(gf, buf, 1 << 20) : -1;
    ok = ok && m >= 0 && fwrite(buf, 1, (size_t)m, f) == (size_t)m;
    size_t t = ok ? lame_get_lametag_frame(gf, buf, 1 << 20) : 0;
    ok = ok && t > 0 && fseek(f, 0, SEEK_SET) == 0 && fwrite(buf, 1, t, f) == t;
    if (f) fclose(f);
    free(buf);
    lame_close(gf);
    return ok;
}

/* Stereo files made elsewhere are mixed down to the mono sound. */
static void test_stereo(const float *src)
{
    static const char *const enc[] = { "libmp3lame", "libopus", "aac" }, *const ext[] = { "mp3", "opus", "m4a" };
    for (int f = 0; f < (store_codec_of(AF_M4A) ? 3 : 2); f++) {
        char c[512], out[64];
        snprintf(out, sizeof out, "test_lossy_stereo.%s", ext[f]);
        if (f == 0) {
            CHECK(stereo_mp3(out, src, N));
        } else {
            snprintf(c, sizeof c, "ffmpeg -nostdin -v error -y -i %s -af \"pan=stereo|c0=c0|c1=c0\" -c:a %s -b:a 128k %s",
                     WPATH, enc[f], out);
            if (!have_encoder(enc[f]) || system(c) != 0) {
                printf("stereo %s from ffmpeg: skipped (ffmpeg has no %s)\n", ext[f], enc[f]);
                continue;
            }
        }
        wav_reader *r = NULL;
        wav_info info = { 0 };
        CHECK(wav_reader_open(out, &r, &info) == TC_OK && info.channels == 2 && info.sample_rate == SR);
        if (r) wav_reader_close(r);
        float *y = NULL;
        int64_t n = 0;
        CHECK(wav_read(out, &y, &n, NULL) == TC_OK && llabs(n - N) <= 2 * 1152);
        if (y && n > 2 * SR) {
            CHECK_NEAR(20 * log10(rms(y, SR * 11 / 10, SR * 19 / 10) / rms(src, SR * 11 / 10, SR * 19 / 10)), 0, 1.0);
            CHECK_NEAR(tone_hz(y), 1000, 2);
            int lag = n >= SR * 7 / 2 ? lag_of(src, y, n) : 0;
            printf("stereo %s (%s): %lld frames, lag %d, mixed down to mono\n", ext[f], f ? "ffmpeg" : "LAME",
                   (long long)n, lag);
            /* ffmpeg's edit list honoured: the delay, and the length to the millisecond (its time scale) */
            if (f == 2) CHECK(llabs(n - N) < SR / 1000 && lag == 0);
        }
        free(y);
        remove(out);
    }
}

int main(void)
{
    float *src = malloc(N * sizeof *src);
    make_source(src, N, 1.0);
    wav_writer *w;
    CHECK(wav_writer_open_bits(WPATH, SR, 24, &w) == TC_OK && wav_writer_append(w, src, N) == TC_OK &&
          wav_writer_close(w) == TC_OK);
    float *stored = NULL;
    int64_t n = 0;
    CHECK(wav_read(WPATH, &stored, &n, NULL) == TC_OK && n == N);       /* what the 24-bit WAV holds */
    int ffmpeg = have("ffmpeg -version") && have("ffprobe -version");
    if (!ffmpeg) printf("ffmpeg: not installed, its checks skipped\n");
    printf("ffmpeg's decode must give the same length give or take one codec frame (1152 MP3, 960 Opus, 1024 M4A)\n");
    test_round_trip(stored, ffmpeg);
    test_seek();
    test_check(stored);
    test_refusals(stored);
    test_cuts();
    test_damage();
    test_opus_start();
    test_m4a_absent();
    if (store_codec_of(AF_M4A)) {
        test_m4a_made_up();
        test_m4a_fuzz(stored);
        if (ffmpeg) test_m4a_front();
    }
    test_stereo(stored);
    const store_codec *k[3] = { store_codec_of(AF_MP3), store_codec_of(AF_OPUS), store_codec_of(AF_M4A) };
    for (int f = 0; f < 3; f++)
        for (int v = 0; k[f] && v < k[f]->n; v++) {
            char path[64];
            snprintf(path, sizeof path, "test_lossy_%d%s", k[f]->values[v], k[f]->ext);
            remove(path);
        }
    remove(WPATH);
    remove(XPATH);
    free(stored);
    free(src);
    TEST_DONE();
}
