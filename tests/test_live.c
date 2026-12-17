/* Live text (the draft while recording): the piece cutter; feeding never waits
 * on the worker, also when the ring is full; no model and a file that is not
 * a model are reported; stop and destroy end at once. With a real whisper
 * model (TAPES_TEST_MODEL) also: jfk.wav fed at the pace of a recording turns
 * into lines stamped with tape time, the real-time factor is measured, and a
 * worker that falls behind skips ahead instead of queueing up. Without a model
 * that part reports SKIPPED; the rest always runs. */
#include <stdlib.h>
#include <string.h>

#include <SDL3/SDL.h>

#include "live.h"
#include "testutil.h"
#include "wav.h"

#define R LIVE_RATE
#define BLOCK 2400                      /* the recorder's 50 ms block */

static double now_s(void) { return (double)SDL_GetTicksNS() / 1e9; }

static float *voice(int64_t n)
{
    float *x = calloc((size_t)n, sizeof *x);
    if (x) add_noise(x, 0, n, -20);
    return x;
}

static void quiet(float *x, int64_t a, int64_t b)
{
    for (int64_t i = a; i < b; i++) x[i] = 0;
}

static void cutter(void)
{
    int64_t n = 11 * R;
    float *x = voice(n);
    if (!x) { CHECK(0); return; }
    /* too short to cut: wait, unless it is the end and at least a second */
    CHECK(live_cut(x, R * 3 / 2, 0) == 0);
    CHECK(live_cut(x, R * 3 / 2, 1) == R * 3 / 2);
    CHECK(live_cut(x, R / 2, 1) == 0);
    /* speech without a pause: wait up to LIVE_PIECE_S, then take that much */
    CHECK(live_cut(x, 5 * R, 0) == 0);
    CHECK(live_cut(x, 5 * R, 1) == 5 * R);
    CHECK(live_cut(x, 10 * R, 0) == (int64_t)(LIVE_PIECE_S * R));
    /* a pause after LIVE_MIN_S: cut 140 ms into it */
    quiet(x, 3 * R, 3 * R + R * 6 / 10);
    CHECK_NEAR((double)live_cut(x, 10 * R, 0) / R, 3.14, 0.021);
    /* a pause before LIVE_MIN_S does not count */
    free(x);
    x = voice(n);
    if (!x) { CHECK(0); return; }
    quiet(x, R, R * 3 / 2);
    CHECK(live_cut(x, 10 * R, 0) == (int64_t)(LIVE_PIECE_S * R));
    free(x);
}

static live_status status(live *l)
{
    live_status st;
    live_get_status(l, &st);
    return st;
}

static int wait_state(live *l, live_state s, double secs)
{
    double end = now_s() + secs;
    while (now_s() < end) {
        if (status(l).state == s) return 1;
        SDL_Delay(10);
    }
    return status(l).state == s;
}

/* Feeds x[0, n) in recorder blocks from file frame `frame`, `pace` seconds per
 * block (0: as fast as possible); returns the longest live_feed call, seconds. */
static double feed(live *l, const float *x, int64_t n, int64_t frame, double pace)
{
    double worst = 0, t = now_s();
    for (int64_t i = 0; i < n; i += BLOCK) {
        int64_t k = n - i < BLOCK ? n - i : BLOCK;
        double t0 = now_s();
        live_feed(l, x + i, k, frame + i);
        double d = now_s() - t0;
        if (d > worst) worst = d;
        if (pace > 0) {
            t += pace;
            double wait = t - now_s();
            if (wait > 0) SDL_DelayNS((Uint64)(wait * 1e9));
        }
    }
    return worst;
}

static void without_model(void)
{
    live *l = live_create(0);
    CHECK(l != NULL);
    if (!l) return;
    CHECK(status(l).state == LIVE_OFF);
    live_feed(l, NULL, 0, 0);                          /* no session: ignored */

    /* no model: said so; 60 s fed at once (more than the ring) never waits */
    live_set_model(l, "");
    live_start(l, 0);
    int64_t n = 60 * R;
    float *x = voice(n);
    if (!x) { CHECK(0); live_destroy(l); return; }
    double worst = feed(l, x, n, 0, 0);
    printf("no model: longest live_feed of a 50 ms block %.3f ms\n", worst * 1000);
    CHECK(worst < 0.005);
    CHECK(wait_state(l, LIVE_NO_MODEL, 3));
    live_status st = status(l);
    CHECK(st.lines == 0 && st.pieces_s == 0);
    live_stop(l);
    CHECK(status(l).state == LIVE_OFF);

    /* a file that is not a model: failed, with the reason */
    SDL_IOStream *io = SDL_IOFromFile("test_live_tmp.bin", "wb");
    CHECK(io && SDL_WriteIO(io, "not a whisper model at all", 26) == 26);
    if (io) SDL_CloseIO(io);
    live_set_model(l, "test_live_tmp.bin");
    live_start(l, 0);
    feed(l, x, 5 * R, 0, 0);
    CHECK(wait_state(l, LIVE_FAILED, 5));
    CHECK(live_error(l)[0] != 0);
    printf("not a model: \"%s\"\n", live_error(l));
    live_stop(l);
    double t0 = now_s();
    live_destroy(l);
    CHECK(now_s() - t0 < 2.0);
    remove("test_live_tmp.bin");
    free(x);
}

/* jfk.wav at 48 kHz (linear interpolation; the worker low-passes it again),
 * after a second of silence. */
static float *jfk48(int64_t *n)
{
    float *x = NULL;
    int64_t nx = 0;
    int sr = 0;
    if (wav_read(TAPES_TEST_JFK, &x, &nx, &sr) != TC_OK || sr <= 0) return NULL;
    int64_t pre = R, m = nx * R / sr;
    float *y = calloc((size_t)(pre + m), sizeof *y);
    if (y)
        for (int64_t i = 0; i < m; i++) {
            double p = (double)i * sr / R;
            int64_t a = (int64_t)p;
            double f = p - (double)a;
            float va = x[a < nx ? a : nx - 1], vb = x[a + 1 < nx ? a + 1 : nx - 1];
            y[pre + i] = (float)(va + (vb - va) * f);
        }
    free(x);
    *n = pre + m;
    return y;
}

static int with_model(const char *model)
{
    int64_t n = 0;
    float *x = jfk48(&n);
    if (!x) {
        printf("cannot read %s\n", TAPES_TEST_JFK);
        return 0;
    }
    live *l = live_create(0);
    CHECK(l != NULL);
    if (!l) { free(x); return 1; }
    live_set_model(l, model);
    live_set_vad(l, TAPES_TEST_VAD);
    live_set_language(l, "en");
    live_set_threads(l, 2);

    /* at the pace of a recording, from 5 s into the side */
    const int64_t start = 5 * R;
    live_start(l, start);
    double worst = feed(l, x, n, start, (double)BLOCK / R);
    live_flush(l);
    double audio = (double)n / R, end = now_s() + 120;
    live_status st = status(l);
    while (now_s() < end) {
        st = status(l);
        if (st.state == LIVE_FAILED) break;
        if (st.state != LIVE_WORKING && st.pieces_s + st.skipped_s >= audio - 1.0) break;
        SDL_Delay(20);
    }
    live_line lines[32];
    int k = live_get_lines(l, lines, 32);
    int heard = 0;
    for (int i = 0; i < k; i++) {
        printf("  %6.2f s  %s\n", lines[i].t, lines[i].text);
        if (strstr(lines[i].text, "country")) heard = 1;
        CHECK(lines[i].t >= 5.0 && lines[i].t < 5.0 + audio);
        if (i) CHECK(lines[i].t >= lines[i - 1].t);
    }
    printf("live text: %.1f s of audio in %d lines, real-time factor %.2f (2 whisper threads), "
           "%.1f s left out, longest live_feed %.3f ms\n",
           st.pieces_s, st.lines, st.rtf, st.skipped_s, worst * 1000);
    CHECK(st.state != LIVE_FAILED && k >= 1 && heard && st.lines == k);
    CHECK(st.rtf > 0 && st.pieces_s >= audio - 1.5);
    CHECK(worst < 0.005);

    /* 40 s at once: the worker leaves the older audio out instead of queueing */
    live_start(l, 0);
    CHECK(status(l).lines == 0);
    int64_t m = 40 * R;
    float *big = malloc((size_t)m * sizeof *big);
    if (big) {
        for (int64_t i = 0; i < m; i++) big[i] = x[i % n];
        worst = feed(l, big, m, 0, 0);
        CHECK(worst < 0.005);
        double until = now_s() + 60;
        while (now_s() < until && status(l).skipped_s <= 0) SDL_Delay(20);
        st = status(l);
        printf("behind: %.1f s of 40 s left out\n", st.skipped_s);
        CHECK(st.skipped_s >= 20);
    }
    free(big);
    /* stop and destroy while whisper may be on a piece */
    live_stop(l);
    CHECK(status(l).state == LIVE_OFF);
    double t0 = now_s();
    live_destroy(l);
    printf("destroyed in %.2f s\n", now_s() - t0);
    CHECK(now_s() - t0 < 5.0);
    free(x);
    return 1;
}

int main(void)
{
    if (!SDL_Init(0)) return 1;
    cutter();
    without_model();
    const char *model = getenv("TAPES_TEST_MODEL");
    if (model && *model) {
        if (!with_model(model)) g_failures++;
    } else {
        printf("SKIPPED (model part): no whisper model; set TAPES_TEST_MODEL=/path/ggml-base.bin to run it\n");
    }
    SDL_Quit();
    TEST_DONE();
}
