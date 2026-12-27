/* Speech with a real whisper model: the path comes from TAPES_TEST_MODEL (the
 * environment, or the CMake cache variable of that name). Without one the test
 * reports itself skipped (exit code 77), it never passes silently.
 *
 * Audio: whisper.cpp's samples/jfk.wav (11 s of speech). Checked: the known
 * words and language, timestamps in order and inside the clip, nothing invented
 * over tape noise around the speech or over noise alone, and how fast a run
 * stops when cancelled. */
#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#include <SDL3/SDL.h>

#include "resample.h"
#include "speech.h"
#include "testutil.h"
#include "wav.h"

#define SKIP 77

static double now_s(void) { return (double)SDL_GetTicksNS() / 1e9; }

/* Lower case ASCII letters and digits, single spaces: punctuation and case of a
 * transcript do not matter for the word checks. */
static char *words_of(const speech_seg *v, size_t n)
{
    size_t cap = 2;
    for (size_t i = 0; i < n; i++) cap += strlen(v[i].text) + 1;
    char *out = malloc(cap);
    size_t o = 0;
    int space = 1;
    for (size_t i = 0; i < n; i++) {
        for (const char *p = v[i].text; *p; p++) {
            unsigned char c = (unsigned char)*p;
            if (isalnum(c) || c >= 0x80) {
                out[o++] = (char)tolower(c);
                space = 0;
            } else if (c == '\'') {
                continue;                       /* "don't" == "dont" */
            } else if (!space) {
                out[o++] = ' ';
                space = 1;
            }
        }
        if (!space) {
            out[o++] = ' ';
            space = 1;
        }
    }
    out[o] = 0;
    return out;
}

/* What a run reports; the cancel is asked from another thread, as the app's
 * main thread does, so the time to stop includes waiting for the next check. */
typedef struct {
    int last_pct, pct_ok;
    SDL_AtomicInt pct, n_seg, stop;
    /* the canceller: asks once progress reaches pct_at (or a segment came, when
     * after_seg), then delay_s later */
    int pct_at, after_seg;
    double delay_s, asked_at;
} watch;

static void on_progress(void *ud, int pct)
{
    watch *w = ud;
    if (pct < w->last_pct || pct < 0 || pct > 100) w->pct_ok = 0;
    w->last_pct = pct;
    SDL_SetAtomicInt(&w->pct, pct);
}

static void on_segment(void *ud, const speech_seg *s)
{
    watch *w = ud;
    (void)s;
    SDL_AddAtomicInt(&w->n_seg, 1);
}

static int on_abort(void *ud)
{
    watch *w = ud;
    return SDL_GetAtomicInt(&w->stop);
}

static void watch_init(watch *w)
{
    memset(w, 0, sizeof *w);
    w->pct_ok = 1;
    w->pct_at = -1;
}

static int SDLCALL canceller(void *ud)
{
    watch *w = ud;
    double give_up = now_s() + 120;
    while (now_s() < give_up) {
        int ready = w->after_seg ? SDL_GetAtomicInt(&w->n_seg) > 0 : SDL_GetAtomicInt(&w->pct) >= w->pct_at;
        if (ready) {
            SDL_DelayNS((Uint64)(w->delay_s * 1e9));
            w->asked_at = now_s();
            SDL_SetAtomicInt(&w->stop, 1);
            return 0;
        }
        SDL_DelayNS(200000);
    }
    return 0;
}

typedef struct {
    int rc;
    speech_seg *segs;
    size_t n;
    char lang[16];
    char err[400];
    double took;
} run_out;

static void run(speech_model *m, const float *pcm, int64_t n, const char *lang, watch *w, run_out *o)
{
    speech_cb cb = { on_progress, on_segment, on_abort, w, 0, NULL, NULL };
    double t0 = now_s();
    o->rc = speech_run(m, pcm, n, lang, TAPES_TEST_VAD, speech_threads(), &cb, &o->segs, &o->n, o->lang,
                       sizeof o->lang, o->err, sizeof o->err);
    o->took = now_s() - t0;
    if (o->rc == SPEECH_FAILED) printf("speech_run failed: %s\n", o->err);
}

/* Timestamps: each segment inside [0, len], starts and ends in order. */
static int times_ok(const run_out *o, int64_t len_ms)
{
    for (size_t i = 0; i < o->n; i++) {
        const speech_seg *s = &o->segs[i];
        if (s->t0_ms < 0 || s->t1_ms < s->t0_ms || s->t1_ms > len_ms) return 0;
        if (i && (s->t0_ms < o->segs[i - 1].t0_ms || s->t1_ms < o->segs[i - 1].t1_ms)) return 0;
    }
    return 1;
}

static void print_run(const char *what, const run_out *o, double audio_s)
{
    printf("%s: %.1f s of audio in %.2f s (%.1f s of audio per second), language \"%s\"\n", what, audio_s,
           o->took, audio_s / (o->took > 0 ? o->took : 1e-9), o->lang);
    for (size_t i = 0; i < o->n; i++)
        printf("  %6.2f - %6.2f  %s\n", (double)o->segs[i].t0_ms / 1000, (double)o->segs[i].t1_ms / 1000,
               o->segs[i].text);
}

/* Cassette-like background: hiss, mains hum with harmonics, slow rumble and a few clicks. */
static void tape_noise(float *x, int64_t n)
{
    add_noise(x, 0, n, -42);
    add_sine(x, 0, n, 50, 0.004, SPEECH_RATE);
    add_sine(x, 0, n, 150, 0.0015, SPEECH_RATE);
    add_sine(x, 0, n, 7, 0.01, SPEECH_RATE);
    for (int64_t i = SPEECH_RATE / 3; i + 8 < n; i += (int64_t)SPEECH_RATE * 3 + 977)
        for (int k = 0; k < 8; k++) x[i + k] += (k & 1 ? -0.2f : 0.25f) * (float)(8 - k) / 8;
}

int main(void)
{
    const char *model = getenv("TAPES_TEST_MODEL");
    if (!model || !*model) {
        printf("SKIPPED: no whisper model; set TAPES_TEST_MODEL=/path/ggml-base.bin "
               "(environment or CMake cache) to run this test\n");
        return SKIP;
    }
    if (!SDL_Init(0)) return 1;

    /* the fixture, as 16 kHz mono */
    float *x = NULL, *pcm = NULL;
    int64_t nx = 0, n = 0;
    int sr = 0;
    if (wav_read(TAPES_TEST_JFK, &x, &nx, &sr) != TC_OK) {
        printf("cannot read %s\n", TAPES_TEST_JFK);
        return 1;
    }
    CHECK(resample_16k(x, nx, sr, &pcm, &n) == TC_OK);
    free(x);
    int64_t len_ms = n * 1000 / SPEECH_RATE;

    char err[400];
    double t0 = now_s();
    speech_model *m = speech_load(model, err, sizeof err);
    if (!m) {
        printf("cannot load %s: %s\n", model, err);
        return 1;
    }
    printf("model %s loaded in %.2f s, %d threads\n", speech_model_file(m), now_s() - t0, speech_threads());

    /* 1. the known words, the language found, times in order */
    watch w;
    run_out o;
    watch_init(&w);
    memset(&o, 0, sizeof o);
    run(m, pcm, n, "auto", &w, &o);
    print_run("jfk.wav", &o, (double)n / SPEECH_RATE);
    double jfk_s = o.took;          /* two encoder passes (language, text) and the decoding */
    CHECK(o.rc == SPEECH_OK && o.n >= 1 && !strcmp(o.lang, "en"));
    char *t = words_of(o.segs, o.n);
    CHECK(strstr(t, "ask not what your country can do for you") != NULL);
    CHECK(strstr(t, "what you can do for your country") != NULL);
    CHECK(strstr(t, "americans") != NULL);
    free(t);
    CHECK(times_ok(&o, len_ms));
    CHECK(o.n && o.segs[0].t0_ms < 2000 && o.segs[o.n - 1].t1_ms > len_ms - 3000);   /* covers the speech */
    CHECK(w.pct_ok && w.last_pct == 100 && SDL_GetAtomicInt(&w.n_seg) == (int)o.n);
    speech_segs_free(o.segs, o.n);

    /* 2. a language given is used as is */
    watch_init(&w);
    memset(&o, 0, sizeof o);
    run(m, pcm, n, "en", &w, &o);
    CHECK(o.rc == SPEECH_OK && o.n >= 1 && !strcmp(o.lang, "en"));
    speech_segs_free(o.segs, o.n);

    /* 3. 20 s of tape noise, the speech, 20 s of noise: no segment lies in the noise alone */
    int64_t pad = 20 * SPEECH_RATE, ns = pad + n + pad;
    float *s3 = calloc((size_t)ns, sizeof *s3);
    tape_noise(s3, ns);
    for (int64_t i = 0; i < n; i++) s3[pad + i] += pcm[i];
    watch_init(&w);
    memset(&o, 0, sizeof o);
    run(m, s3, ns, "auto", &w, &o);
    print_run("noise + jfk + noise", &o, (double)ns / SPEECH_RATE);
    CHECK(o.rc == SPEECH_OK && o.n >= 1 && times_ok(&o, ns * 1000 / SPEECH_RATE));
    int64_t sp0 = 20000, sp1 = 20000 + len_ms;
    for (size_t i = 0; i < o.n; i++) {
        int in_noise = o.segs[i].t1_ms <= sp0 + 300 || o.segs[i].t0_ms >= sp1 - 300;
        if (in_noise) printf("  invented over noise: %.2f - %.2f %s\n", (double)o.segs[i].t0_ms / 1000,
                             (double)o.segs[i].t1_ms / 1000, o.segs[i].text);
        CHECK(!in_noise);
    }
    t = words_of(o.segs, o.n);
    CHECK(strstr(t, "your country") != NULL);
    free(t);
    speech_segs_free(o.segs, o.n);

    /* 4. noise alone: nothing at all, no language */
    int64_t nn = 30 * SPEECH_RATE;
    float *s4 = calloc((size_t)nn, sizeof *s4);
    tape_noise(s4, nn);
    watch_init(&w);
    memset(&o, 0, sizeof o);
    run(m, s4, nn, "auto", &w, &o);
    print_run("30 s of tape noise", &o, (double)nn / SPEECH_RATE);
    CHECK(o.rc == SPEECH_OK && o.n == 0 && o.segs == NULL && o.lang[0] == 0);
    speech_segs_free(o.segs, o.n);
    free(s4);

    /* 5. cancel, asked from another thread: while finding speech, in the encoder
     * of the first window, and while decoding later windows of a longer
     * recording; each run stops within about a second and keeps nothing */
    int64_t nl = 24 * (n + SPEECH_RATE);                 /* 4.8 minutes */
    float *s5 = calloc((size_t)nl, sizeof *s5);
    tape_noise(s5, nl);
    for (int r = 0; r < 24; r++)
        for (int64_t i = 0; i < n; i++) s5[r * (n + SPEECH_RATE) + i] += pcm[i];
    static const struct { const char *when; int pct_at, after_seg; double delay_s; } cases[] = {
        { "while finding speech", 1, 0, 0.0 },
        { "in the first window", 10, 0, 0.05 },
        { "while decoding", 0, 1, 0.3 },
    };
    for (size_t c = 0; c < sizeof cases / sizeof *cases; c++) {
        watch_init(&w);
        w.pct_at = cases[c].pct_at;
        w.after_seg = cases[c].after_seg;
        w.delay_s = cases[c].delay_s;
        SDL_Thread *th = SDL_CreateThread(canceller, "cancel", &w);
        memset(&o, 0, sizeof o);
        run(m, s5, nl, "auto", &w, &o);
        double end = now_s();
        SDL_SetAtomicInt(&w.stop, 1);
        SDL_WaitThread(th, NULL);
        double lag = w.asked_at > 0 ? end - w.asked_at : -1;
        printf("cancelled %s (at %d%%, %d segments): stopped %.3f s after asked\n", cases[c].when,
               SDL_GetAtomicInt(&w.pct), SDL_GetAtomicInt(&w.n_seg), lag);
        CHECK(o.rc == SPEECH_CANCELLED && o.n == 0 && o.segs == NULL);
        /* whisper.cpp checks between encoder and decoder steps, not inside one,
         * so this is at most one step; the bound (the whole 11 s run above, two
         * encoder passes, at least 1.5 s) leaves room for a loaded machine. The
         * app does not wait for it: a cancelled note is gone from the screen at once. */
        CHECK(lag >= 0 && lag < (jfk_s > 1.5 ? jfk_s : 1.5));
        speech_segs_free(o.segs, o.n);
    }
    free(s5);

    /* 6. not a model: a readable reason */
    CHECK(speech_load(TAPES_TEST_JFK, err, sizeof err) == NULL && strstr(err, "not a whisper model"));
    CHECK(speech_load("/nonexistent/ggml-base.bin", err, sizeof err) == NULL && err[0]);

    free(s3);
    free(pcm);
    speech_free(m);
    SDL_Quit();
    TEST_DONE();
}
