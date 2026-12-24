/* Speech parts that need no model: the 16 kHz converter, the non-speech text
 * filter, languages, model file choice and the transcription queue. */
#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L        /* mkfifo, open */
#endif
#include <math.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include <SDL3/SDL.h>

#include "resample.h"
#include "speech.h"
#include "testutil.h"
#include "transcribe.h"
#include "wav.h"

#define TMP "test_speech_tmp"

/* ---- the converter ---- */

static float *sine(int64_t n, double f, double amp, int sr)
{
    float *x = calloc((size_t)n, sizeof *x);
    add_sine(x, 0, n, f, amp, sr);
    return x;
}

/* Level of a whole number of hertz over exactly one second of the output,
 * away from the edges. */
static double out_tone_db(const float *y, int64_t n, double f)
{
    if (n < 3 * RS_OUT_RATE) return -999;
    return tone_db(y, RS_OUT_RATE, 2 * RS_OUT_RATE, f, RS_OUT_RATE);
}

static double g_pass_worst = 0, g_stop_worst = -999;

static void test_passband(int sr, const double *freqs, int nf)
{
    int64_t n = (int64_t)sr * 3;
    for (int i = 0; i < nf; i++) {
        float *x = sine(n, freqs[i], 0.5, sr), *y = NULL;
        int64_t m = 0;
        CHECK(resample_16k(x, n, sr, &y, &m) == TC_OK);
        double db = out_tone_db(y, m, freqs[i]);
        if (fabs(db - 20 * log10(0.5)) > 0.1)
            printf("  %d Hz in at %d: %.3f dB\n", (int)freqs[i], sr, db - 20 * log10(0.5));
        CHECK_NEAR(db, 20 * log10(0.5), 0.1);
        g_pass_worst = fmax(g_pass_worst, fabs(db - 20 * log10(0.5)));
        free(x);
        free(y);
    }
}

/* Everything that comes out of a tone the converter has to remove, relative to the tone. */
static double rejection_db(int sr, double f)
{
    int64_t n = (int64_t)sr * 3;
    float *x = sine(n, f, 0.5, sr), *y = NULL;
    int64_t m = 0;
    int rc = resample_16k(x, n, sr, &y, &m);
    double db = rc == TC_OK && m >= 3 * RS_OUT_RATE ? rms_db_range(y, RS_OUT_RATE / 2, m - RS_OUT_RATE / 2) : 0;
    free(x);
    free(y);
    return db - 20 * log10(0.5 / sqrt(2.0));
}

static void test_lengths(void)
{
    static const int rates[] = { 8000, 11025, 16000, 22050, 32000, 44100, 48000, 96000 };
    static const int64_t lens[] = { 0, 1, 2, 3, 47, 48000, 48001, 48002, 100003 };
    for (size_t r = 0; r < sizeof rates / sizeof *rates; r++) {
        resampler *rs = resampler_new(rates[r]);
        CHECK(rs != NULL);
        if (!rs) continue;
        for (size_t i = 0; i < sizeof lens / sizeof *lens; i++) {
            int64_t want = lens[i] * RS_OUT_RATE / rates[r];       /* floor */
            CHECK(resampler_out_len(rs, lens[i]) == want);
            float *x = calloc((size_t)lens[i] + 1, sizeof *x), *y = NULL;
            int64_t m = -1;
            CHECK(resample_16k(x, lens[i], rates[r], &y, &m) == TC_OK && m == want);
            free(x);
            free(y);
        }
        resampler_free(rs);
    }
    CHECK(resampler_new(0) == NULL && resampler_new(-8000) == NULL);
}

static int stop_now(void *ud) { return ++*(int *)ud > 1; }

/* The file reader converts in pieces; it must give exactly what the whole array gives. */
static void test_file(void)
{
    int sr = 48000;
    int64_t n = (int64_t)sr * 7 + 123;
    float *x = sine(n, 440, 0.3, sr);
    add_noise(x, 0, n, -30);
    CHECK(SDL_CreateDirectory(TMP));
    CHECK(wav_write(TMP "/a.wav", x, n, sr) == TC_OK);
    float *w = NULL;
    int64_t wn;
    int wsr;
    CHECK(wav_read(TMP "/a.wav", &w, &wn, &wsr) == TC_OK && wn == n);   /* as stored (16 bit) */

    int64_t a = 100001, b = 300007;
    float *y1 = NULL, *y2 = NULL;
    int64_t m1 = 0, m2 = 0;
    CHECK(resample_wav_16k(TMP "/a.wav", a, b, &y1, &m1, NULL, NULL) == TC_OK);
    CHECK(w && resample_16k(w + a, b - a, sr, &y2, &m2) == TC_OK);
    CHECK(m1 == m2 && m1 == (b - a) / 3);
    double worst = 0;
    for (int64_t i = 0; y1 && y2 && i < m1 && m1 == m2; i++) worst = fmax(worst, fabs(y1[i] - y2[i]));
    CHECK(worst < 1e-6);
    free(y1);
    free(y2);
    y1 = y2 = NULL;

    CHECK(resample_wav_16k(TMP "/a.wav", 0, -1, &y1, &m1, NULL, NULL) == TC_OK && m1 == n / 3);
    CHECK(resample_16k(w, n, sr, &y2, &m2) == TC_OK && m2 == m1);
    worst = 0;
    for (int64_t i = 0; y1 && y2 && i < m1 && m1 == m2; i++) worst = fmax(worst, fabs(y1[i] - y2[i]));
    CHECK(worst < 1e-6);
    free(y1);
    free(y2);

    int calls = 0;
    float *y3 = NULL;
    int64_t m3 = -1;
    CHECK(resample_wav_16k(TMP "/a.wav", 0, -1, &y3, &m3, stop_now, &calls) == RS_CANCELLED && !y3);
    CHECK(resample_wav_16k(TMP "/missing.wav", 0, -1, &y3, &m3, NULL, NULL) != TC_OK && !y3);
    free(w);
    free(x);
    remove(TMP "/a.wav");
}

static void test_resample(void)
{
    /* 48 kHz, the recorder's rate: flat to 6.8 kHz, nothing from 8 kHz up */
    static const double in48[] = { 50, 440, 1000, 3000, 5000, 6500 };
    test_passband(48000, in48, 6);
    static const double out48[] = { 8000, 8500, 9000, 12000, 15000, 17000, 20000, 23000 };
    for (int i = 0; i < 8; i++) {
        double r = rejection_db(48000, out48[i]);
        if (r > -60) printf("  %.0f Hz at 48 kHz: %.1f dB\n", out48[i], r);
        CHECK(r <= -60);
        g_stop_worst = fmax(g_stop_worst, r);
    }
    printf("48 kHz -> 16 kHz: passband (50 Hz - 6.5 kHz) within %.4f dB, 8 - 23 kHz down by %.1f dB or more\n",
           g_pass_worst, -g_stop_worst);
    /* imported files */
    static const double in44[] = { 100, 1000, 6000 };
    test_passband(44100, in44, 3);
    CHECK(rejection_db(44100, 9000) <= -60 && rejection_db(44100, 20000) <= -60);
    static const double in22[] = { 300, 2000, 4000 };
    test_passband(22050, in22, 3);
    static const double in8[] = { 200, 1000, 3000 };
    test_passband(8000, in8, 3);                     /* up: no image of 3 kHz at 5 kHz */
    float *x = sine(8000 * 3, 3000, 0.5, 8000), *y = NULL;
    int64_t m = 0;
    CHECK(resample_16k(x, 8000 * 3, 8000, &y, &m) == TC_OK);
    CHECK(y && out_tone_db(y, m, 5000) - out_tone_db(y, m, 3000) <= -60);
    free(x);
    free(y);
    /* 16 kHz goes through unchanged */
    x = sine(16000, 1234, 0.4, 16000);
    CHECK(resample_16k(x, 16000, 16000, &y, &m) == TC_OK && m == 16000 && !memcmp(x, y, 16000 * sizeof *x));
    free(x);
    free(y);
    test_lengths();
    test_file();
}

/* ---- non-speech text, languages, threads ---- */

static int cleans_to(const char *in, const char *want)
{
    char *out = speech_clean_text(in);
    int ok = want ? out && !strcmp(out, want) : out == NULL;
    if (!ok) printf("  \"%s\" -> \"%s\"\n", in, out ? out : "(dropped)");
    free(out);
    return ok;
}

static void test_text(void)
{
    CHECK(cleans_to("[BLANK_AUDIO]", NULL));
    CHECK(cleans_to(" [Music]  ", NULL));
    CHECK(cleans_to("(music)", NULL));
    CHECK(cleans_to("(\xD0\xBC\xD1\x83\xD0\xB7\xD1\x8B\xD0\xBA\xD0\xB0)", NULL));         /* (музыка) */
    CHECK(cleans_to("*laughs*", NULL));
    CHECK(cleans_to("\xE2\x99\xAA \xE2\x99\xAA", NULL));                                  /* ♪ ♪ */
    CHECK(cleans_to("...", NULL));
    CHECK(cleans_to(" - ", NULL));
    CHECK(cleans_to("[ Silence ] (wind)", NULL));
    CHECK(cleans_to("", NULL));
    CHECK(cleans_to(NULL, NULL));
    CHECK(cleans_to("  Hello there.  ", "Hello there."));
    CHECK(cleans_to("[Music] Hello", "[Music] Hello"));            /* words stay as said */
    CHECK(cleans_to(" \xD0\x9F\xD1\x80\xD0\xB8\xD0\xB2\xD0\xB5\xD1\x82.", "\xD0\x9F\xD1\x80\xD0\xB8\xD0\xB2\xD0\xB5\xD1\x82."));
    CHECK(cleans_to("42", "42"));
    CHECK(cleans_to("\xE4\xBD\xA0\xE5\xA5\xBD\xE3\x80\x82", "\xE4\xBD\xA0\xE5\xA5\xBD\xE3\x80\x82"));   /* 你好。 */

    /* strict UTF-8: overlong forms, surrogates, truncated and stray bytes are not letters */
    CHECK(cleans_to("\xC1\xA1", NULL));                    /* an overlong "a" */
    CHECK(cleans_to("\xE0\x81\xA1", NULL));               /* a longer one */
    CHECK(cleans_to("\xED\xA0\x80", NULL));               /* a surrogate */
    CHECK(cleans_to("\xF4\x90\x80\x80", NULL));          /* past U+10FFFF */
    CHECK(cleans_to("\xE4\xBD", NULL));                    /* cut short */
    CHECK(cleans_to("\xFF\xFE", NULL));
    CHECK(cleans_to("\xC1\xA1 ok", "\xC1\xA1 ok"));       /* the text is not rewritten */
    CHECK(speech_word_char('a') && speech_word_char(0x436) && !speech_word_char(','));

    int n = speech_lang_count();
    CHECK(n > 90);
    int en = speech_lang_find("en"), ru = speech_lang_find("ru");
    CHECK(en >= 0 && ru >= 0 && !strcmp(speech_lang_name(en), "english") && !strcmp(speech_lang_name(ru), "russian"));
    CHECK(!strcmp(speech_lang_code(ru), "ru"));
    CHECK(speech_lang_find("auto") == -1 && speech_lang_find("") == -1 && speech_lang_find(NULL) == -1);

    int th = speech_threads(), phys = speech_physical_cores(), logical = speech_logical_cores();
    printf("cores: %d physical, %d logical; whisper threads: %d\n", phys, logical, th);
    CHECK(phys >= 1 && phys <= logical && th >= 1 && th <= 8 && th == (phys < 8 ? phys : 8));
}

/* ---- which model ---- */

static void touch_size(const char *path, int64_t size)
{
    SDL_IOStream *io = SDL_IOFromFile(path, "wb");
    CHECK(io != NULL);
    if (!io) return;
    static char block[4096];
    for (int64_t left = size; left > 0; left -= (int64_t)sizeof block)
        SDL_WriteIO(io, block, left < (int64_t)sizeof block ? (size_t)left : sizeof block);
    SDL_CloseIO(io);
}

static void test_models(void)
{
    /* small > medium > large-v3-turbo > other large > base > tiny */
    CHECK(tr_model_rank("ggml-small-q5_1.bin") > tr_model_rank("ggml-medium.bin"));
    CHECK(tr_model_rank("ggml-medium.bin") > tr_model_rank("ggml-large-v3-turbo-q5_0.bin"));
    CHECK(tr_model_rank("ggml-large-v3-turbo.bin") > tr_model_rank("ggml-large-v3.bin"));
    CHECK(tr_model_rank("ggml-large-v2.bin") > tr_model_rank("ggml-base.bin"));
    CHECK(tr_model_rank("ggml-base.bin") > tr_model_rank("ggml-tiny.bin"));
    CHECK(tr_model_rank("ggml-small.bin") > tr_model_rank("ggml-small.en.bin"));   /* English only: after */
    CHECK(tr_model_rank("ggml-silero-v6.2.0.bin") < 0 && tr_model_rank("for-tests-ggml-base.bin") < 0);
    CHECK(tr_model_rank("base.bin") < 0 && tr_model_rank("ggml-base.gguf") < 0);
    CHECK(tr_model_small("ggml-tiny.bin") && tr_model_small("ggml-base.en.bin") && tr_model_small("ggml-small-q5_1.bin"));
    CHECK(!tr_model_small("ggml-medium.bin") && !tr_model_small("ggml-large-v3-turbo-q5_0.bin") && !tr_model_small(NULL));

    const char *d1 = TMP "/m1", *d2 = TMP "/m2";
    CHECK(SDL_CreateDirectory(d1) && SDL_CreateDirectory(d2));
    touch_size(TMP "/m1/ggml-tiny.bin", 1000);
    touch_size(TMP "/m1/ggml-silero-v6.2.0.bin", 10);
    touch_size(TMP "/m2/ggml-small-q5_1.bin", 3000);
    touch_size(TMP "/m2/ggml-large-v3-turbo-q5_0.bin", 5000);
    touch_size(TMP "/m2/ggml-base.bin", 2000);
    touch_size(TMP "/m1/ggml-small.bin", 4000);
    char out[1200];
    const char *dirs[] = { d1, d2, NULL };
    /* the best across all directories; equal rank: the earlier directory, then
     * the shorter (unquantized) name */
    CHECK(tr_find_model(NULL, NULL, dirs, out, sizeof out) && strstr(out, "m1/ggml-small.bin"));
    const char *dirs2[] = { d2, d1, NULL };
    CHECK(tr_find_model(NULL, "", dirs2, out, sizeof out) && strstr(out, "m2/ggml-small-q5_1.bin"));
    remove(TMP "/m1/ggml-small.bin");
    CHECK(tr_find_model(NULL, "", dirs2, out, sizeof out) && strstr(out, "m2/ggml-small-q5_1.bin"));
    CHECK(tr_find_model(NULL, TMP "/m2/ggml-base.bin", dirs2, out, sizeof out) && strstr(out, "m2/ggml-base.bin"));
    CHECK(tr_find_model(NULL, TMP "/gone.bin", dirs2, out, sizeof out) && strstr(out, "small-q5_1"));
    CHECK(tr_find_model(TMP "/as-given.bin", TMP "/m2/ggml-base.bin", dirs2, out, sizeof out) &&
          !strcmp(out, TMP "/as-given.bin"));
    const char *none[] = { TMP "/nowhere", NULL };
    CHECK(!tr_find_model(NULL, NULL, none, out, sizeof out) && out[0] == 0);

    /* the list the [m] picker shows: best first, with sizes; the VAD is not a model */
    tr_model *v = NULL;
    int n = 0;
    const char *dirs3[] = { d1, d2, d1, NULL };                   /* a directory twice counts once */
    CHECK(tr_list_models(dirs3, &v, &n) == 4 && n == 4 && v);
    if (n == 4 && v) {
        CHECK(!strcmp(v[0].name, "ggml-small-q5_1.bin") && v[0].size == 3000 && v[0].dir == 1);
        CHECK(!strcmp(v[1].name, "ggml-large-v3-turbo-q5_0.bin") && v[1].size == 5000);
        CHECK(!strcmp(v[2].name, "ggml-base.bin") && !strcmp(v[3].name, "ggml-tiny.bin") && v[3].size == 1000);
        CHECK(strstr(v[3].path, "m1/ggml-tiny.bin") != NULL);
    }
    free(v);
    CHECK(tr_list_models(none, &v, &n) == 0 && n == 0 && v == NULL);

    remove(TMP "/m1/ggml-silero-v6.2.0.bin");
    remove(TMP "/m1/ggml-tiny.bin");
    remove(TMP "/m2/ggml-small-q5_1.bin");
    remove(TMP "/m2/ggml-large-v3-turbo-q5_0.bin");
    remove(TMP "/m2/ggml-base.bin");
#ifdef _WIN32
    _rmdir(d1);
    _rmdir(d2);
#else
    remove(d1);
    remove(d2);
#endif
}

/* ---- the queue: first in, first out; no duplicates; cancel ---- */

static tr_item item(int64_t id)
{
    tr_item it;
    memset(&it, 0, sizeof it);
    it.note_id = id;
    snprintf(it.path, sizeof it.path, TMP "/note%d.wav", (int)id);   /* never read: no model */
    it.b = -1;
    it.audio_s = 10.0 * (double)id;
    return it;
}

static void test_queue(void)
{
    transcriber *t = tr_create(0);
    CHECK(t != NULL);
    if (!t) return;
    CHECK(!tr_busy(t, NULL, NULL, NULL));
    tr_set_model(t, TMP "/no-such-model.bin");
    tr_hold(t, 1);
    for (int64_t id = 1; id <= 4; id++) {
        tr_item it = item(id);
        CHECK(tr_queue(t, &it) == 0);
    }
    tr_item dup = item(3);
    CHECK(tr_queue(t, &dup) == -1);                             /* already waiting */
    CHECK(tr_note_state(t, 2, NULL) == TR_QUEUED && tr_note_state(t, 9, NULL) == TR_NONE);
    int k = 0, total = 0;
    CHECK(tr_busy(t, &k, &total, NULL) && k == 1 && total == 4);
    CHECK(tr_cancel(t, 2) == 1 && tr_note_state(t, 2, NULL) == TR_NONE);
    CHECK(tr_cancel(t, 2) == 0);
    CHECK(tr_busy(t, &k, &total, NULL) && total == 3);
    CHECK_NEAR(tr_remaining_s(t), 10 + 30 + 40, 1e-9);           /* what is left to transcribe */
    tr_item again = item(2);
    CHECK(tr_queue(t, &again) == 0);                             /* back in, at the end */
    tr_hold(t, 0);

    int64_t order[8];
    int n = 0;
    Uint64 end = SDL_GetTicks() + 10000;
    while (n < 4 && SDL_GetTicks() < end) {
        tr_result r;
        if (tr_poll(t, &r)) {
            if (n < 8) order[n] = r.note_id;
            n++;
            CHECK(r.status == SPEECH_FAILED && strstr(r.msg, "no-such-model.bin") && !r.segs);
            tr_result_free(&r);
        } else {
            SDL_Delay(5);
        }
    }
    CHECK(n == 4);
    if (n == 4) CHECK(order[0] == 1 && order[1] == 3 && order[2] == 4 && order[3] == 2);
    CHECK(!tr_busy(t, NULL, NULL, NULL));

    /* a new batch counts from 1 again; cancel_all empties it */
    tr_hold(t, 1);
    for (int64_t id = 10; id < 13; id++) {
        tr_item it = item(id);
        CHECK(tr_queue(t, &it) == 0);
    }
    CHECK(tr_busy(t, &k, &total, NULL) && k == 1 && total == 3);
    tr_cancel_all(t);
    CHECK(!tr_busy(t, NULL, NULL, NULL) && tr_note_state(t, 11, NULL) == TR_NONE);
    tr_hold(t, 0);

    /* no model at all */
    tr_set_model(t, "");
    tr_item it = item(20);
    CHECK(tr_queue(t, &it) == 0);
    tr_result r;
    end = SDL_GetTicks() + 5000;
    int got = 0;
    while (!(got = tr_poll(t, &r)) && SDL_GetTicks() < end) SDL_Delay(5);
    CHECK(got && r.note_id == 20 && r.status == SPEECH_FAILED && !strcmp(r.msg, "no speech model installed"));
    if (got) tr_result_free(&r);
    CHECK(tr_remaining_s(t) == 0);
    tr_destroy(t);
}

#ifndef _WIN32
/* Quitting waits a bounded time for whisper: a worker stuck inside a step (here:
 * opening a "model" that is a FIFO nobody writes to yet) is left behind. */
static transcriber *g_stuck;                    /* still reachable: not a leak */

static void test_bounded_quit(void)
{
    const char *fifo = TMP "/ggml-stuck.bin";
    remove(fifo);
    if (mkfifo(fifo, 0600) != 0) {
        printf("mkfifo failed: no bounded-quit check\n");
        g_failures++;
        return;
    }
    g_stuck = tr_create(0);
    CHECK(g_stuck != NULL);
    if (!g_stuck) return;
    tr_set_model(g_stuck, fifo);
    tr_item it = item(7);
    CHECK(tr_queue(g_stuck, &it) == 0);
    Uint64 end = SDL_GetTicks() + 5000;
    while (tr_note_state(g_stuck, 7, NULL) != TR_RUNNING && SDL_GetTicks() < end) SDL_Delay(5);
    CHECK(tr_note_state(g_stuck, 7, NULL) == TR_RUNNING);
    SDL_Delay(50);                               /* inside the open */
    Uint64 t0 = SDL_GetTicks();
    int done = tr_destroy_wait(g_stuck, 300);
    Uint64 took = SDL_GetTicks() - t0;
    printf("bounded quit: gave up after %llu ms\n", (unsigned long long)took);
    CHECK(done == 0 && took >= 290 && took < 3000);
    /* let it go: the open returns, the load fails, the thread ends on its own */
    int fd = open(fifo, O_WRONLY);
    CHECK(fd >= 0);
    if (fd >= 0) {
        CHECK(write(fd, "nope", 4) == 4);
        close(fd);
    }
    SDL_Delay(200);
    remove(fifo);
}
#endif

/* The words whisper was unsure of, from its tokens: the least sure token of a word decides, a token
 * may span two words, punctuation is no word, and tokens that do not spell the text say nothing. */
static void test_unsure(void)
{
    const char *raw = " Hello wor ld, again.";
    const char *text = "Hello wor ld, again.";
    const char *tok[] = { " Hel", "lo", " wor", " ld", ",", " again", "." };
    float p[] = { 0.9f, 0.2f, 0.95f, 0.3f, 0.1f, 0.99f, 0.05f };
    char *u = speech_unsure(raw, text, 1, tok, p, 7);
    CHECK(u && !strcmp(u, "0:5,10:3"));                         /* "Hello" (0.2) and "ld," (0.3); "." alone is no word */
    free(u);
    float sure[] = { 0.9f, 0.9f, 0.9f, 0.9f, 0.9f, 0.9f, 0.9f };
    CHECK(speech_unsure(raw, text, 1, tok, sure, 7) == NULL);
    const char *wrong[] = { " Hel", "p" };
    CHECK(speech_unsure(raw, text, 1, wrong, p, 2) == NULL);
    /* UTF-8 split across tokens */
    const char *ru = " \xD0\x94\xD0\xB0 \xD0\xBD\xD0\xB5\xD1\x82";       /* " Да нет" */
    const char *rtok[] = { " \xD0\x94\xD0", "\xB0", " \xD0\xBD\xD0\xB5\xD1\x82" };
    float rp[] = { 0.4f, 0.9f, 0.8f };
    u = speech_unsure(ru, ru + 1, 1, rtok, rp, 3);
    CHECK(u && !strcmp(u, "0:4"));
    free(u);
    /* the threshold (Preferences, Speech to text): stricter marks fewer words, looser more; 0 or 1 or a
     * NaN is the usual 0.5 */
    u = speech_unsure_at(raw, text, 1, tok, p, 7, 0.25f);
    CHECK(u && !strcmp(u, "0:5"));                              /* only "Hello" (0.2) is under 0.25 */
    free(u);
    u = speech_unsure_at(raw, text, 1, tok, p, 7, 0.96f);
    CHECK(u && !strcmp(u, "0:5,6:3,10:3"));                     /* "wor" (0.95) too, not "again" (0.99) */
    free(u);
    CHECK(speech_unsure_at(raw, text, 1, tok, p, 7, 0.15f) == NULL);
    float bad[] = { 0, 1.0f, NAN };
    for (int i = 0; i < 3; i++) {
        u = speech_unsure_at(raw, text, 1, tok, p, 7, bad[i]);
        CHECK(u && !strcmp(u, "0:5,10:3"));
        free(u);
    }
    /* the transcriber takes it for the next note (and threads the same way) */
    transcriber *t = tr_create(0);
    CHECK(t != NULL);
    if (t) {
        CHECK(tr_unsure(t) == SPEECH_UNSURE_P && tr_threads(t) == speech_threads());
        tr_set_unsure(t, 0.3f);
        tr_set_threads(t, 3);
        CHECK(tr_unsure(t) == 0.3f && tr_threads(t) == 3);
        tr_set_unsure(t, 7);
        tr_set_threads(t, 0);
        CHECK(tr_unsure(t) == SPEECH_UNSURE_P && tr_threads(t) == speech_threads());
        tr_destroy(t);
    }
}

int main(void)
{
    test_resample();
    test_unsure();
    test_text();
    if (!SDL_Init(0)) {
        printf("SDL_Init: %s\n", SDL_GetError());
        return 1;
    }
    test_models();
    test_queue();
#ifndef _WIN32
    test_bounded_quit();
#endif
    remove(TMP);
    SDL_Quit();
    TEST_DONE();
}
