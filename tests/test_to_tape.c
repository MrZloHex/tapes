/* Copy to tape without hardware: the state machine (src/dock/to_tape.c) on a clock of the test's
 * own (REC only after the second press within 5 s; the timeline lead-in, header, sound, tail; cancel,
 * a dock that refuses or goes away, sound that stops: STOP and what got written), the program
 * (src/core/tapeprog.c: silences, the header, files at another rate, the gain), and the output
 * (src/audio/tapeout.c) on SDL's dummy audio driver only: what was handed to the device is the
 * program, frame for frame. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <SDL3/SDL.h>

#include "tapehdr.h"
#include "tapeout.h"
#include "tapeprog.h"
#include "testdir.h"
#include "testutil.h"
#include "to_tape.h"
#include "wav.h"

#define SR 48000

/* The actions queued, as letters: R REC, P play, s stop the sound, S STOP. */
static void drain(to_tape *m, char *out, size_t cap)
{
    size_t n = 0;
    for (tt_action a; (a = tt_next(m)) != TTA_NONE;) {
        char c = a == TTA_REC ? 'R' : a == TTA_PLAY ? 'P' : a == TTA_STOP_SOUND ? 's' : a == TTA_STOP ? 'S' : '?';
        if (n + 1 < cap) out[n++] = c;
    }
    out[n] = 0;
}

static tt_plan plan_of(double leadin, double header, double gap, double audio, double tail)
{
    tt_plan p = { SR, (int64_t)(leadin * SR), (int64_t)(header * SR), (int64_t)(gap * SR), (int64_t)(audio * SR),
                  (int64_t)(tail * SR) };
    return p;
}

static void test_check(void)
{
    tt_check c = { 1, 1, 1, 'A', 1800, 190, NULL };
    CHECK(tt_blocked(&c) == NULL);
    c.dock = 0;
    CHECK(strstr(tt_blocked(&c), "no dock") != NULL);
    c.dock = 1;
    c.output = 0;
    CHECK(strstr(tt_blocked(&c), "sound output") != NULL);
    c.output = 1;
    c.remote = 0;
    CHECK(strstr(tt_blocked(&c), "REMOTE") != NULL);
    c.remote = 1;
    c.side = 0;
    CHECK(strstr(tt_blocked(&c), "side") != NULL);
    c.side = 'B';
    c.program_s = 2000;
    CHECK(strstr(tt_blocked(&c), "longer than") != NULL);
    c.room_s = -1;                                      /* the room not known: not refused for it */
    CHECK(tt_blocked(&c) == NULL);
    c.program_s = 0;
    CHECK(strstr(tt_blocked(&c), "nothing to write") != NULL);
    c.program_s = -1;
    CHECK(strstr(tt_blocked(&c), "measuring") != NULL);
    c.program_s = 10;
    c.busy = "a recording is running";
    CHECK(!strcmp(tt_blocked(&c), "a recording is running"));
}

/* REC is sent only by a second press within TT_CONFIRM_MS of the first. */
static void test_confirm(void)
{
    to_tape m;
    tt_init(&m);
    char q[16];
    tt_plan p = plan_of(2, 4.65, 1, 10, 1.5);
    long long t = 1000;
    CHECK(tt_press(&m, t, &p) == 0 && m.state == TT_ASK && tt_asking(&m, t));
    drain(&m, q, sizeof q);
    CHECK(!strcmp(q, ""));                              /* asking presses nothing */
    tt_tick(&m, t + TT_CONFIRM_MS);                     /* not confirmed in time: back to idle */
    CHECK(m.state == TT_IDLE);
    drain(&m, q, sizeof q);
    CHECK(!strcmp(q, ""));
    /* a press after the question expired is a first press again */
    CHECK(tt_press(&m, t, &p) == 0);
    CHECK(tt_press(&m, t + TT_CONFIRM_MS + 1, &p) == 0 && m.state == TT_ASK);
    drain(&m, q, sizeof q);
    CHECK(!strcmp(q, ""));
    /* cancel takes the question back */
    tt_cancel(&m, t + TT_CONFIRM_MS + 2);
    CHECK(m.state == TT_IDLE);
    CHECK(tt_press(&m, t + 10000, &p) == 0);
    tt_cancel(&m, t + 10001);
    CHECK(tt_press(&m, t + 10002, &p) == 0);            /* again the first */
    drain(&m, q, sizeof q);
    CHECK(!strcmp(q, ""));
    /* the second press in time: REC */
    CHECK(tt_press(&m, t + 10002 + TT_CONFIRM_MS - 1, &p) == 1 && m.state == TT_REC);
    drain(&m, q, sizeof q);
    CHECK(!strcmp(q, "R"));
    CHECK(tt_press(&m, t + 10003 + TT_CONFIRM_MS, &p) == -1);   /* running: the key does nothing */
    /* nothing to write: the second press does not press REC either */
    tt_init(&m);
    tt_plan empty = { SR, 0, 0, 0, 0, 0 };
    CHECK(tt_press(&m, 0, &empty) == 0 && tt_press(&m, 10, &empty) == 0 && m.state == TT_ASK);
    drain(&m, q, sizeof q);
    CHECK(!strcmp(q, ""));
}

/* REC, the dock's answer, the program as it plays, STOP at its end. */
static void test_timeline(void)
{
    to_tape m;
    tt_init(&m);
    char q[16];
    tt_plan p = plan_of(2, 4.65, 1, 10, 1.5);
    CHECK(tt_total(&p) == (int64_t)(2 * SR) + (int64_t)(4.65 * SR) + SR + 10 * SR + (int64_t)(1.5 * SR));
    int64_t into;
    CHECK(tt_phase_at(&p, 0, &into) == TTP_LEADIN && into == 0);
    CHECK(tt_phase_at(&p, 2 * SR - 1, NULL) == TTP_LEADIN);
    CHECK(tt_phase_at(&p, 2 * SR, &into) == TTP_HEADER && into == 0);
    CHECK(tt_phase_at(&p, p.leadin + p.header + p.gap - 1, NULL) == TTP_HEADER);
    CHECK(tt_phase_at(&p, p.leadin + p.header + p.gap, &into) == TTP_AUDIO && into == 0);
    CHECK(tt_phase_at(&p, p.leadin + p.header + p.gap + p.audio, NULL) == TTP_TAIL);
    CHECK(tt_phase_at(&p, tt_total(&p), NULL) == TTP_END);
    tt_press(&m, 0, &p);
    tt_press(&m, 100, &p);
    drain(&m, q, sizeof q);
    CHECK(!strcmp(q, "R"));
    tt_played(&m, 200, SR);                             /* nothing plays before the dock said REC */
    CHECK(m.played == 0);
    tt_rec_acked(&m, 300);
    CHECK(m.state == TT_PLAYING);
    drain(&m, q, sizeof q);
    CHECK(!strcmp(q, "P"));
    long long now = 300;
    for (int64_t f = 0; f < tt_total(&p); f += SR / 10) {
        now += 100;
        tt_played(&m, now, f);
        tt_tick(&m, now);
        CHECK(m.state == TT_PLAYING);
    }
    drain(&m, q, sizeof q);
    CHECK(!strcmp(q, ""));                              /* nothing pressed while it plays */
    tt_played(&m, now + 100, tt_total(&p));
    CHECK(m.state == TT_DONE);
    drain(&m, q, sizeof q);
    CHECK(!strcmp(q, "sS"));
    char w[200];
    tt_written(&m, w, sizeof w);
    CHECK(!strcmp(w, "all of the sound, after the header"));
}

/* Cancel, a dock that refuses or goes away, sound that stops: STOP (but for a dock that is gone),
 * and what got written. */
static void test_endings(void)
{
    to_tape m;
    char q[16];
    tt_plan p = plan_of(2, 4.65, 1, 190, 1.5);
    /* cancel 42 s into the sound */
    tt_init(&m);
    tt_press(&m, 0, &p);
    tt_press(&m, 1, &p);
    tt_rec_acked(&m, 10);
    drain(&m, q, sizeof q);
    tt_played(&m, 20, p.leadin + p.header + p.gap + 42 * SR);
    tt_cancel(&m, 30);
    CHECK(m.state == TT_CANCELLED);
    drain(&m, q, sizeof q);
    CHECK(!strcmp(q, "sS"));
    CHECK(strstr(m.why, "cancelled") && strstr(m.why, "the header and 0:42 of the 3:10 of sound"));
    /* the dock goes away during the lead-in: the sound stops, nothing can be pressed */
    tt_init(&m);
    tt_press(&m, 0, &p);
    tt_press(&m, 1, &p);
    tt_rec_acked(&m, 10);
    drain(&m, q, sizeof q);
    tt_played(&m, 20, SR);
    tt_dock_lost(&m, 30, "the dock was lost");
    CHECK(m.state == TT_FAILED);
    drain(&m, q, sizeof q);
    CHECK(!strcmp(q, "s"));
    CHECK(strstr(m.why, "the dock was lost") && strstr(m.why, "silence before the sound only"));
    /* in the header */
    tt_init(&m);
    tt_press(&m, 0, &p);
    tt_press(&m, 1, &p);
    tt_rec_acked(&m, 10);
    drain(&m, q, sizeof q);
    tt_played(&m, 20, p.leadin + SR);
    tt_sound_failed(&m, 30, "the dock's sound output went away");
    drain(&m, q, sizeof q);
    CHECK(m.state == TT_FAILED && !strcmp(q, "sS") && strstr(m.why, "part of the header"));
    /* REC that the dock never confirms: STOP, nothing played */
    tt_init(&m);
    tt_press(&m, 0, &p);
    tt_press(&m, 1, &p);
    drain(&m, q, sizeof q);
    tt_tick(&m, 1 + TT_REC_WAIT_MS - 1);
    CHECK(m.state == TT_REC);
    tt_tick(&m, 1 + TT_REC_WAIT_MS);
    drain(&m, q, sizeof q);
    CHECK(m.state == TT_FAILED && !strcmp(q, "S") && strstr(m.why, "REC"));
    /* REC refused */
    tt_init(&m);
    tt_press(&m, 0, &p);
    tt_press(&m, 1, &p);
    drain(&m, q, sizeof q);
    tt_dock_failed(&m, 5, "ERR relay fault");
    drain(&m, q, sizeof q);
    CHECK(m.state == TT_FAILED && !strcmp(q, "S") && strstr(m.why, "relay fault"));
    /* the sound stops coming: nothing more played for TT_STALL_MS */
    tt_init(&m);
    tt_press(&m, 0, &p);
    tt_press(&m, 1, &p);
    tt_rec_acked(&m, 10);
    drain(&m, q, sizeof q);
    tt_played(&m, 1000, 5 * SR);
    tt_tick(&m, 1000 + TT_STALL_MS - 1);
    CHECK(m.state == TT_PLAYING);
    tt_tick(&m, 1000 + TT_STALL_MS);
    drain(&m, q, sizeof q);
    CHECK(m.state == TT_FAILED && !strcmp(q, "sS") && strstr(m.why, "stopped going"));
    /* after any ending, the key asks again from the start */
    CHECK(tt_press(&m, 20000, &p) == 0 && m.state == TT_ASK);
    drain(&m, q, sizeof q);
    CHECK(!strcmp(q, ""));
}

/* A WAV file of a sine (16 bit). */
static void write_sine(const char *path, int sr, double secs, double hz, double amp)
{
    int64_t n = (int64_t)(secs * sr);
    float *x = calloc((size_t)n, sizeof *x);
    add_sine(x, 0, n, hz, amp, sr);
    CHECK(wav_write(path, x, n, sr) == TC_OK);
    free(x);
}

/* The program: lead-in, header, gap, a file at 48 kHz and one at 44.1 kHz, tail, at -6 dB. */
static float *expected_program(const char *f48, const float *hd, int64_t hn, int64_t *n_out, int64_t *lens)
{
    float *a;
    int64_t an;
    int sr;
    CHECK(wav_read(f48, &a, &an, &sr) == TC_OK && sr == SR);
    double g = pow(10, -6.0 / 20);
    int64_t n = lens[0] + hn + lens[1] + an;
    float *x = calloc((size_t)n, sizeof *x);
    for (int64_t i = 0; i < hn; i++) x[lens[0] + i] = (float)(hd[i] * (float)g);
    for (int64_t i = 0; i < an; i++) x[lens[0] + hn + lens[1] + i] = (float)(a[i] * (float)g);
    free(a);
    *n_out = n;
    return x;
}

static tprog *make_program(const char *f48, const char *f44, const float *hd, int64_t hn, int64_t *lens)
{
    tprog *p = tprog_new(SR);
    tprog_set_gain(p, -6);
    int64_t n48, n44;
    CHECK(tprog_measure(f48, 0, -1, SR, &n48) == TC_OK && n48 == SR / 2);
    CHECK(tprog_measure(f44, 0, -1, SR, &n44) == TC_OK && n44 == SR / 2);
    CHECK(tprog_silence(p, lens[0]) == TC_OK);
    CHECK(tprog_samples(p, hd, hn) == TC_OK);
    CHECK(tprog_silence(p, lens[1]) == TC_OK);
    CHECK(tprog_file(p, f48, 0, -1, n48) == TC_OK);
    CHECK(tprog_file(p, f44, 0, -1, n44) == TC_OK);
    CHECK(tprog_silence(p, lens[2]) == TC_OK);
    return p;
}

static void test_program(const char *f48, const char *f44)
{
    th_info h;
    memset(&h, 0, sizeof h);
    h.tape_id = 3;
    h.side = 'B';
    float *hd;
    int64_t hn;
    CHECK(th_encode(&h, SR, &hd, &hn) == 0);
    int64_t lens[3] = { SR / 5, SR / 10, SR / 4 };
    tprog *p = make_program(f48, f44, hd, hn, lens);
    int64_t total = tprog_length(p);
    CHECK(total == lens[0] + hn + lens[1] + SR / 2 + SR / 2 + lens[2]);
    float *got = malloc((size_t)total * sizeof *got);
    int64_t at = 0, k;
    while ((k = tprog_read(p, got + at, 1000 < total - at ? 1000 : total - at)) > 0) at += k;
    CHECK(at == total && tprog_read(p, got, 10) == 0 && tprog_pos(p) == total);
    int64_t en;
    float *ex = expected_program(f48, hd, hn, &en, lens);
    int same = 1;
    for (int64_t i = 0; i < en; i++)
        if (fabsf(got[i] - ex[i]) > 1e-6f) same = 0;
    CHECK(same);                                        /* lead-in, header, gap and the 48 kHz file exact */
    int64_t a44 = en;
    CHECK(tone_db(got, a44 + 100, a44 + SR / 2 - 100, 700, SR) > -6 - 6 - 1.0);   /* 0.5 at -6 dB: -12 dB */
    double pk = 0;
    for (int64_t i = a44 + SR / 2; i < total; i++) pk = fmax(pk, fabs(got[i]));
    CHECK(pk == 0);                                     /* the tail */
    /* the header in the program reads back */
    th_found f;
    CHECK(th_find(got, total, SR, &f) == 1 && f.info.tape_id == 3 && f.info.side == 'B');
    free(ex);
    free(got);
    tprog_free(p);
    /* another rate goes through a low-pass: from 96 kHz a 30 kHz tone does not come back as 18 kHz, a 1 kHz
     * one passes as it is; and 44.1 kHz up to 48 kHz keeps a 10 kHz tone clean of images at 34.1 kHz */
    {
        int64_t n96 = 96000;
        float *x = calloc((size_t)n96, sizeof *x);
        add_sine(x, 0, n96, 30000, 0.5, 96000);
        add_sine(x, 0, n96, 1000, 0.25, 96000);
        CHECK(wav_write("tones96.wav", x, n96, 96000) == TC_OK);
        free(x);
        int64_t m;
        CHECK(tprog_measure("tones96.wav", 0, -1, SR, &m) == TC_OK && m == SR);
        tprog *q = tprog_new(SR);
        tprog_file(q, "tones96.wav", 0, -1, m);
        float *y = malloc((size_t)m * sizeof *y);
        CHECK(tprog_read(q, y, m) == m);
        double alias = tone_db(y, SR / 10, m - SR / 10, 18000, SR), pass = tone_db(y, SR / 10, m - SR / 10, 1000, SR);
        printf("96 kHz to 48 kHz: 1 kHz at %.1f dB (in: -12.0), its 30 kHz as 18 kHz at %.1f dB\n", pass, alias);
        CHECK(alias < -60 && fabs(pass - -12.04) < 0.3);
        free(y);
        tprog_free(q);
        int64_t n44 = 44100;
        x = calloc((size_t)n44, sizeof *x);
        add_sine(x, 0, n44, 10000, 0.5, 44100);
        CHECK(wav_write("tone44.wav", x, n44, 44100) == TC_OK);
        free(x);
        CHECK(tprog_measure("tone44.wav", 0, -1, SR, &m) == TC_OK && m == SR);
        q = tprog_new(SR);
        tprog_file(q, "tone44.wav", 0, -1, m);
        y = malloc((size_t)m * sizeof *y);
        CHECK(tprog_read(q, y, m) == m);
        double img = tone_db(y, SR / 10, m - SR / 10, 48000 - 34100, SR);    /* 44.1 - 10 kHz, folded at 48 */
        double sig = tone_db(y, SR / 10, m - SR / 10, 10000, SR);
        printf("44.1 kHz to 48 kHz: 10 kHz at %.1f dB, its image at 13.9 kHz %.1f dB\n", sig, img);
        CHECK(img < -60 && fabs(sig - -6.02) < 0.3);
        free(y);
        tprog_free(q);
    }
    /* a file that is not there: the read fails when its part comes */
    p = tprog_new(SR);
    tprog_silence(p, 10);
    tprog_file(p, "no-such-file.wav", 0, -1, 100);
    float buf[200];
    CHECK(tprog_read(p, buf, 10) == 10 && tprog_read(p, buf, 100) < 0);
    tprog_free(p);
    free(hd);
}

/* ---- the output, on SDL's dummy driver ---- */

static float *g_sent;
static int64_t g_nsent, g_cap;
static void SDLCALL tap(void *ud, const float *x, int64_t n)
{
    (void)ud;
    if (g_nsent + n > g_cap) return;
    memcpy(g_sent + g_nsent, x, (size_t)n * sizeof *x);
    g_nsent += n;
}

static SDL_AtomicInt g_ended;
static void on_end(void *ud)
{
    (void)ud;
    SDL_AddAtomicInt(&g_ended, 1);
}

static void test_output(const char *f48, const char *f44)
{
    SDL_SetHint(SDL_HINT_AUDIO_DRIVER, "dummy");
    if (!SDL_Init(SDL_INIT_AUDIO)) {
        printf("no SDL audio (%s): the output is not tried\n", SDL_GetError());
        return;
    }
    const char *drv = SDL_GetCurrentAudioDriver();
    if (!drv || strcmp(drv, "dummy")) {                 /* never a real device */
        printf("the audio driver is %s, not dummy: the output is not tried\n", drv ? drv : "none");
        SDL_Quit();
        return;
    }
    th_info h;
    memset(&h, 0, sizeof h);
    h.tape_id = 3;
    h.side = 'B';
    float *hd;
    int64_t hn;
    CHECK(th_encode(&h, SR, &hd, &hn) == 0);
    int64_t lens[3] = { SR / 5, SR / 10, SR / 4 };
    tprog *p = make_program(f48, f44, hd, hn, lens);
    int64_t total = tprog_length(p);
    g_cap = total + SR;
    g_sent = calloc((size_t)g_cap, sizeof *g_sent);
    g_nsent = 0;
    tapeout_set_tap(tap, NULL);
    char err[200];
    tapeout *t = tapeout_start(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, p, SR, on_end, NULL, err, sizeof err);
    CHECK(t != NULL);
    if (!t) printf("tapeout: %s\n", err);
    Uint64 start = SDL_GetTicks(), end = start + 30000;
    int64_t last = 0, monotonic = 1;
    while (t && tapeout_state(t) == 0 && SDL_GetTicks() < end) {
        int64_t pl = tapeout_played(t);
        if (pl < last) monotonic = 0;
        last = pl;
        SDL_Delay(20);
    }
    Uint64 took = SDL_GetTicks() - start;
    CHECK(t && tapeout_state(t) == 1);
    SDL_Delay(50);
    CHECK(SDL_GetAtomicInt(&g_ended) == 1);             /* the end, said once from tapeout's own thread */
    CHECK(monotonic && tapeout_played(t) == total);
    /* it plays in real time on the dummy device, not faster */
    CHECK(took + 300 >= (Uint64)(total * 1000 / SR));
    printf("output: %lld frames handed to the dummy device in %llu ms (%.2f s of program)\n", (long long)g_nsent,
           (unsigned long long)took, (double)total / SR);
    /* what was sent is the program: lead-in, header and the 48 kHz file at -6 dB, frame for frame */
    CHECK(g_nsent == total);
    int64_t en;
    float *ex = expected_program(f48, hd, hn, &en, lens);
    int same = g_nsent >= en;
    for (int64_t i = 0; same && i < en; i++)
        if (fabsf(g_sent[i] - ex[i]) > 1e-6f) same = 0;
    CHECK(same);
    free(ex);
    tapeout_stop(t);
    /* stopped halfway: what played is less than all of it, and it stops at once */
    g_nsent = 0;
    p = make_program(f48, f44, hd, hn, lens);
    t = tapeout_start(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, p, SR, on_end, NULL, err, sizeof err);
    SDL_Delay(300);
    int64_t half = tapeout_played(t);
    CHECK(half > 0 && half < total && tapeout_state(t) == 0);
    SDL_SetAtomicInt(&g_ended, 0);
    Uint64 t0 = SDL_GetTicks();
    tapeout_stop(t);
    CHECK(SDL_GetTicks() - t0 < 500);
    CHECK(SDL_GetAtomicInt(&g_ended) == 0);             /* stopped before its end: no end said */
    /* no device: refused with a reason */
    p = make_program(f48, f44, hd, hn, lens);
    t = tapeout_start(0, p, SR, NULL, NULL, err, sizeof err);
    CHECK(t == NULL && strstr(err, "could not be opened"));
    tapeout_set_tap(NULL, NULL);
    free(g_sent);
    free(hd);
    SDL_Quit();
}

int main(void)
{
    test_check();
    test_confirm();
    test_timeline();
    test_endings();
    if (testdir_enter("test_to_tape") != 0) return 1;
    const char *f48 = "sine48.wav", *f44 = "sine44.wav";
    write_sine(f48, SR, 0.5, 440, 0.5);
    write_sine(f44, 44100, 0.5, 700, 0.5);
    test_program(f48, f44);
    test_output(f48, f44);
    testdir_leave();
    TEST_DONE();
}
