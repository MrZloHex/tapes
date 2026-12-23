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

#include "font.h"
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

/* ---- tidying the draft ---- */

static int tidies_to(const char *in, int any_script, const char *want)
{
    char *out = live_tidy(in, any_script);
    int ok = want ? out && !strcmp(out, want) : out == NULL;
    if (!ok) printf("  \"%s\" -> \"%s\"\n", in, out ? out : "(dropped)");
    free(out);
    return ok;
}

static int collapses_to(const char *in, const char *want)
{
    char *out = live_collapse_repeats(in);
    int ok = want ? out && !strcmp(out, want) : out == NULL;
    if (!ok) printf("  \"%s\" -> \"%s\"\n", in, out ? out : "(dropped)");
    free(out);
    return ok;
}

#define ELL "\xE2\x80\xA6"

static void repeats(void)
{
    /* "вторих, вторих, ..." (a loop) and "Nie, nie, nie" */
    CHECK(collapses_to("Hello \xD0\xB2\xD1\x82\xD0\xBE\xD1\x80\xD0\xB8\xD1\x85, \xD0\xB2\xD1\x82\xD0\xBE\xD1\x80\xD0\xB8\xD1\x85, "
                       "\xD0\xB2\xD1\x82\xD0\xBE\xD1\x80\xD0\xB8\xD1\x85, \xD0\xB2\xD1\x82\xD0\xBE\xD1\x80\xD0\xB8\xD1\x85, "
                       "\xD0\xB2\xD1\x82\xD0\xBE\xD1\x80\xD0\xB8\xD1\x85 and more",
                       "Hello \xD0\xB2\xD1\x82\xD0\xBE\xD1\x80\xD0\xB8\xD1\x85" ELL " and more"));
    CHECK(collapses_to("Nie, nie, nie, nie, nie.", NULL));                  /* nothing but the repeat */
    CHECK(collapses_to("Ale Nie, NIE, nie, Nie.", "Ale Nie" ELL));          /* case and punctuation do not matter */
    CHECK(collapses_to("a b a b a b a b c", "a b" ELL " c"));               /* a phrase */
    CHECK(collapses_to("x a b c d a b c d a b c d a b c d y", "x a b c d" ELL " y"));
    CHECK(collapses_to("a b c d e a b c d e a b c d e a b c d e", "a b c d e a b c d e a b c d e a b c d e"));  /* too long a phrase */
    CHECK(collapses_to("no no no yes", "no no no yes"));                    /* three is speech */
    CHECK(collapses_to("It was very, very, very good", "It was very, very, very good"));
    CHECK(collapses_to("1,5,5,5,5,5,5,", "1,5" ELL));                        /* digits run together by commas */
    CHECK(collapses_to("- - - - -", "- - - - -"));                          /* no letters: not a word */
    CHECK(collapses_to("Oh, ha-ha-ha-ha-ha!", "Oh, ha" ELL));
    CHECK(collapses_to("", ""));
    CHECK(collapses_to(NULL, NULL));
    /* long loops are one pass: a 220-token loop of 1 KB */
    char *loop = malloc(20000);
    if (loop) {
        loop[0] = 0;
        for (int i = 0; i < 2000; i++) strcat(loop, "abc, ");
        strcat(loop, "end");
        CHECK(collapses_to(loop, "abc" ELL " end"));
        free(loop);
    }
}

static void scripts(void)
{
    const char *ru = "\xD0\x9F\xD1\x80\xD0\xB8\xD0\xB2\xD0\xB5\xD1\x82";                  /* Привет */
    CHECK(fonts_has_glyph('a') && fonts_has_glyph(0x436) && fonts_has_glyph(0x3B1));      /* Latin, Cyrillic, Greek */
    CHECK(fonts_has_glyph(0x15B) && fonts_has_glyph(0x2026));                                /* ś … */
    CHECK(!fonts_has_glyph(0x4F60) && !fonts_has_glyph(0xAC00) && !fonts_has_glyph(0x0E01)); /* CJK, Hangul, Thai */
    CHECK(tidies_to("\xE9\x9B\x86\xE9\x9B\x86\xE9\x9B\x86", 0, NULL));              /* a line of three CJK characters */
    CHECK(tidies_to("\xE9\x9B\x86\xE9\x9B\x86\xE9\x9B\x86", 1, "\xE9\x9B\x86\xE9\x9B\x86\xE9\x9B\x86"));   /* zh asked for */
    CHECK(tidies_to("\xD0\xBF\xD1\x80\xD0\xBE\xE9\x9B\x86\xD0\xB0\xD1\x80\xD1\x8B", 0, "\xD0\xBF\xD1\x80\xD0\xBE\xD0\xB0\xD1\x80\xD1\x8B"));  /* stray one inside a word */
    CHECK(tidies_to("\xED\x95\x9C\xEA\xB5\xAD ok", 0, "ok"));
    CHECK(tidies_to("ok \xE0\xB8\x81 fine", 0, "ok fine"));
    CHECK(tidies_to(ru, 0, ru));
    CHECK(tidies_to("  caf\xC3\xA9\t\n now  ", 0, "caf\xC3\xA9 now"));
    /* strict UTF-8: overlongs, surrogates and stray bytes are dropped, never shown */
    CHECK(tidies_to("a\xC1\xA1" "b", 0, "ab"));
    CHECK(tidies_to("a\xED\xA0\x80" "b", 1, "ab"));
    CHECK(tidies_to("a\xFF" "b \xEF\xBF\xBD", 1, "ab"));
    CHECK(tidies_to("\xC1\xA1", 1, NULL));
    CHECK(tidies_to("...", 0, NULL));
    CHECK(tidies_to("[Music]", 0, NULL));
    CHECK(tidies_to(NULL, 0, NULL));
    /* the repeat guard is part of it */
    CHECK(tidies_to("ha, ha, ha, ha, ha, ha", 0, NULL));
    CHECK(live_lang_undrawable("zh") && live_lang_undrawable("ko") && live_lang_undrawable("th") &&
          live_lang_undrawable("ja") && live_lang_undrawable("yue"));
    CHECK(!live_lang_undrawable("ru") && !live_lang_undrawable("en") && !live_lang_undrawable("pl") &&
          !live_lang_undrawable("el") && !live_lang_undrawable("auto") && !live_lang_undrawable("") &&
          !live_lang_undrawable(NULL));
    CHECK(fonts_visible("a") && fonts_visible(" \xD0\xB6") && !fonts_visible("") && !fonts_visible(" \t") &&
          !fonts_visible("\xE4\xBD\xA0\xE5\xA5\xBD"));
}

static const char *pick_note(live_lock *k, const char *code, int text)
{
    const char *u = live_lock_pick(k);
    live_lock_note(k, code, text);
    return u;
}

static void language_lock(void)
{
    live_lock k;
    live_lock_reset(&k);
    CHECK(!strcmp(live_lock_pick(&k), "auto"));
    live_lock_note(&k, "ru", 1);
    CHECK(!k.lock[0]);                                      /* one piece does not decide */
    CHECK(!strcmp(pick_note(&k, "en", 1), "auto"));          /* en, ru, ... */
    CHECK(!k.lock[0]);                                      /* ru en: no two agree */
    CHECK(!strcmp(pick_note(&k, "ru", 1), "auto"));
    CHECK(!strcmp(k.lock, "ru"));                           /* 2 of the last 3 */
    CHECK(!strcmp(live_lock_pick(&k), "ru"));
    live_lock_note(&k, "ru", 1);
    /* empty pieces are ignored when counting, and do not lock */
    live_lock_reset(&k);
    live_lock_pick(&k);
    live_lock_note(&k, "pl", 1);
    for (int i = 0; i < 5; i++) pick_note(&k, "", 0);
    CHECK(!k.lock[0]);
    pick_note(&k, "pl", 1);
    CHECK(!strcmp(k.lock, "pl"));
    /* a language the fonts cannot draw is never locked on */
    live_lock_reset(&k);
    for (int i = 0; i < 4; i++) pick_note(&k, "zh", 1);
    CHECK(!k.lock[0]);
    /* a locked piece is not asked for its language: it only keeps the lock; every
     * LIVE_PROBE_EVERY-th is detected afresh */
    live_lock_reset(&k);
    pick_note(&k, "ru", 1);
    pick_note(&k, "ru", 1);
    int probes = 0;
    for (int i = 0; i < 20; i++) {
        const char *u = live_lock_pick(&k);
        probes += !strcmp(u, "auto");
        live_lock_note(&k, !strcmp(u, "auto") ? "ru" : u, 1);
    }
    CHECK(probes == 4 && !strcmp(k.lock, "ru"));
    /* a wrong lock: two fresh detections in another language move it (2 of the last 3) */
    live_lock_reset(&k);
    pick_note(&k, "en", 1);
    pick_note(&k, "en", 1);
    CHECK(!strcmp(k.lock, "en"));
    int moved_at = 0;
    for (int i = 1; i <= 40 && !moved_at; i++) {
        const char *u = live_lock_pick(&k);
        live_lock_note(&k, !strcmp(u, "auto") ? "ru" : u, 1);
        if (!strcmp(k.lock, "ru")) moved_at = i;
    }
    CHECK(moved_at > 0 && moved_at <= 4 * LIVE_PROBE_EVERY);
    /* pieces without text in a row return to auto */
    live_lock_reset(&k);
    pick_note(&k, "ru", 1);
    pick_note(&k, "ru", 1);
    CHECK(k.lock[0]);
    for (int i = 0; i < LIVE_EMPTY_UNLOCK - 1; i++) pick_note(&k, "", 0);
    CHECK(k.lock[0]);
    pick_note(&k, "ru", 1);                                 /* speech again: the count starts over */
    for (int i = 0; i < LIVE_EMPTY_UNLOCK - 1; i++) pick_note(&k, "", 0);
    CHECK(k.lock[0]);
    pick_note(&k, "", 0);
    CHECK(!k.lock[0] && !strcmp(live_lock_pick(&k), "auto"));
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
    /* not loaded again every second, nor in the next session; a changed file is */
    int loads = live_load_count(l);
    CHECK(loads >= 1);
    feed(l, x, 3 * R, 5 * R, 0.05);
    CHECK(live_load_count(l) == loads);
    live_stop(l);
    live_start(l, 0);
    feed(l, x, 2 * R, 0, 0.05);
    CHECK(wait_state(l, LIVE_FAILED, 5) && live_error(l)[0] != 0);
    CHECK(live_load_count(l) == loads);
    io = SDL_IOFromFile("test_live_tmp.bin", "wb");
    CHECK(io && SDL_WriteIO(io, "still not a whisper model", 25) == 25);
    if (io) SDL_CloseIO(io);
    feed(l, x, 2 * R, 2 * R, 0.05);
    CHECK(wait_state(l, LIVE_FAILED, 5));
    CHECK(live_load_count(l) > loads);                 /* (it may have caught the file half written too) */
    /* nor when nothing changed but a while has gone (here 300 ms, in the app a minute): a load that
     * failed for want of memory comes back */
    CHECK(wait_state(l, LIVE_FAILED, 5));
    live_set_retry_ms(l, 300);
    loads = live_load_count(l);
    feed(l, x, 3 * R, 4 * R, 0.05);
    printf("not a model, retried: %d loads in 3 s\n", live_load_count(l) - loads);
    CHECK(live_load_count(l) > loads && live_load_count(l) - loads <= 12);
    CHECK(status(l).state == LIVE_FAILED);
    live_set_retry_ms(l, 0);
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
    repeats();
    scripts();
    language_lock();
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
