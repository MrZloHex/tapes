/* Copy to tape through the app, with no hardware: the fake dock (a pseudo-terminal), a list of
 * playback devices of the test's own ("Tapes Dock Mono" among them) played on SDL's dummy audio
 * driver only, and a tap on what is handed to the device. Copy to tape is refused without the dock's
 * output, REMOTE or something to copy; REC goes to the dock only on the second press within 5 s; what
 * is sent is the lead-in, the header and the sound at the level to tape, then the tail and STOP;
 * Cancel, a refused REC and a dock that stops answering end it with STOP (or the dock's own) and say
 * what got written. Then a side that starts with a header is recorded (fed): Review finds the header,
 * measures the speed, starts the first note after it, and files the side and fixes the speed as asked.
 * The Library's Copy to tape... hands notes and tapes over. */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include <SDL3/SDL.h>

#include "app.h"
#include "common.h"
#include "dock_screen.h"
#include "library_screen.h"
#include "record_screen.h"
#include "review_screen.h"
#include "tapehdr.h"
#include "tapeout.h"
#include "testdir.h"
#include "testutil.h"
#include "totape.h"
#include "wav.h"

#define ROOT "test_totape_tmp"
#define SETTINGS ROOT "/settings.txt"
#define OUTPUTS "Built-in Audio Analog Stereo;Tapes Dock Mono"
#define SR 48000

static app A;

static void rm_tree(const char *path) { (void)testdir_rm(NULL, "", path); }

static void start_app(const char *outputs)
{
    app_options o;
    memset(&o, 0, sizeof o);
    o.library = ROOT;
    o.settings_path = SETTINGS;
    o.headless = 1;
    o.width = 1440;
    o.height = 900;
    o.scale = 1;
    o.save_settings = 1;
    o.virtual_input = 1;
    o.fake_dock = 1;
    o.fake_inputs = "Built-in Audio Analog Stereo;Tapes Dock Mono";
    o.fake_outputs = outputs;
    if (app_init(&A, &o) != 0) {
        puts("app_init failed");
        exit(1);
    }
}

static void step(void) { app_step(&A, 0); }

static void pump(int ms)
{
    for (Uint64 end = SDL_GetTicks() + (Uint64)ms; SDL_GetTicks() < end;) app_step(&A, 10);
}

static int wait_for(int (*cond)(void), int ms)
{
    Uint64 end = SDL_GetTicks() + (Uint64)ms;
    for (int after = 0; SDL_GetTicks() < end || after++ < 3;) {
        if (cond()) return 1;
        app_step(&A, 10);
    }
    return cond();
}

static void push(SDL_Event *e)
{
    SDL_PushEvent(e);
    step();
}

static void key(SDL_Keycode k)
{
    SDL_Event e;
    SDL_zero(e);
    e.type = SDL_EVENT_KEY_DOWN;
    e.key.key = k;
    e.key.down = true;
    push(&e);
    e.type = SDL_EVENT_KEY_UP;
    e.key.down = false;
    push(&e);
}

static float win_px(float v)
{
    float d = A.win ? SDL_GetWindowPixelDensity(A.win) : 1;
    return v * A.scale / (d > 0 ? d : 1);
}

static int has_hit(int id, int arg)
{
    for (int i = 0; i < A.ui.n_hits; i++)
        if (A.ui.hits[i].id == id && A.ui.hits[i].arg == arg) return 1;
    return 0;
}

static int click(int id, int arg)
{
    step();
    for (int i = A.ui.n_hits - 1; i >= 0; i--) {
        const ui_hitbox *h = &A.ui.hits[i];
        if (h->id != id || h->arg != arg) continue;
        SDL_Event e;
        SDL_zero(e);
        e.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
        e.button.timestamp = SDL_GetTicksNS();
        e.button.button = SDL_BUTTON_LEFT;
        e.button.down = true;
        e.button.clicks = 1;
        e.button.x = win_px(h->x + h->w / 2);
        e.button.y = win_px(h->y + h->h / 2);
        push(&e);
        e.type = SDL_EVENT_MOUSE_BUTTON_UP;
        e.button.timestamp += 40 * SDL_NS_PER_MS;
        e.button.down = false;
        push(&e);
        return 1;
    }
    printf("no hit box %d/%d on screen\n", id, arg);
    g_failures++;
    return 0;
}

static const char *frame_text(void)
{
    A.ui.trace_on = 1;
    step();
    A.ui.trace_on = 0;
    return A.ui.trace ? A.ui.trace : "";
}

static int drawn(const char *s) { return strstr(frame_text(), s) != NULL; }

static const char *notice(void)
{
    const char *n = app_notice_text(&A);
    return n ? n : "";
}

static int connected(void)
{
    dock_status st;
    if (!A.dock) return 0;
    dock_get(A.dock, &st);
    return st.connected && st.pressed_known;
}

static char g_fake[8];
static int fake_is(const char *name)
{
    int rv;
    fakedock_state(A.fake_dock, g_fake, sizeof g_fake, &rv);
    return !strcmp(g_fake, name);
}
static int fake_rec(void) { return fake_is("REC"); }
static int fake_stop(void) { return fake_is("STOP"); }

static int measured(void)
{
    totape_view v;
    totape_view_get(&A, &v);
    return v.source_s >= 0;
}

static int playing(void) { return totape_state(&A) == TT_PLAYING; }
static int done(void) { return totape_state(&A) == TT_DONE; }
static int ended(void) { tt_state s = totape_state(&A); return s == TT_DONE || s == TT_FAILED || s == TT_CANCELLED; }
static int in_sound(void)
{
    totape_view v;
    totape_view_get(&A, &v);
    return v.state == TT_PLAYING && v.phase == TTP_AUDIO;
}

/* ---- what is handed to the dock's output ---- */

static float *g_sent;
static int64_t g_nsent, g_cap;
static SDL_Mutex *g_mu;

static void SDLCALL tap(void *ud, const float *x, int64_t n)
{
    (void)ud;
    SDL_LockMutex(g_mu);
    if (g_nsent + n <= g_cap) {
        memcpy(g_sent + g_nsent, x, (size_t)n * sizeof *x);
        g_nsent += n;
    }
    SDL_UnlockMutex(g_mu);
}

static void sent_reset(void)
{
    SDL_LockMutex(g_mu);
    g_nsent = 0;
    SDL_UnlockMutex(g_mu);
}

static void write_sine(const char *path, double secs, double hz)
{
    int64_t n = (int64_t)(secs * SR);
    float *x = calloc((size_t)n, sizeof *x);
    add_sine(x, 0, n, hz, 0.5, SR);
    CHECK(wav_write(path, x, n, SR) == TC_OK);
    free(x);
}

static int64_t tape_named(const char *name)
{
    lib_tape *t;
    size_t n;
    int64_t id = 0;
    if (lib_tapes_list(A.lib, &t, &n) != TC_OK) return 0;
    for (size_t i = 0; i < n; i++)
        if (!strcmp(t[i].name, name)) id = t[i].id;
    lib_tapes_free(t, n);
    return id;
}

/* A whole Copy to tape of a 2 s sine at -9 dB: refusals first, then the question, then what is sent. */
static void test_copy(void)
{
    key(SDLK_4);
    CHECK(A.cur == TAB_DOCK);
    CHECK(wait_for(connected, 5000));
    step();
    CHECK(has_hit(DH_TT_GO, 0) && has_hit(DH_TT_HEADER_ONLY, 0) && has_hit(DH_TT_TEST, 0) && has_hit(DH_TT_HEADER, 1));
    CHECK(has_hit(DH_TT_LEVEL_DEC, 0) && has_hit(DH_TT_LEVEL_INC, 0) && has_hit(DH_TT_LIBRARY, 0) && has_hit(DH_TT_FILE, 0));
    CHECK(drawn("COPY TO TAPE") && drawn("LEVEL TO TAPE"));
    /* nothing chosen and MAN on: refused, and nothing goes to the dock */
    CHECK(totape_press(&A, TTM_COPY) == -1 && strstr(notice(), "REMOTE"));
    record_dock_switch(&A, RSW_REMOTE, 1);
    CHECK(totape_press(&A, TTM_COPY) == -1 && strstr(notice(), "nothing to write"));
    write_sine("sine.wav", 2.0, 440);
    CHECK(totape_set_file(&A, "sine.wav") == 0);
    CHECK(wait_for(measured, 5000));
    totape_view v;
    totape_view_get(&A, &v);
    CHECK_NEAR(v.source_s, 2.0, 0.001);
    CHECK(!strcmp(v.source, "sine.wav") && v.blocked[TTM_COPY] == NULL && v.output);
    CHECK(drawn("sine.wav"));
    /* the level: 3 dB quieter with the key, kept in the settings */
    totape_set_level(&A, -6);
    click(DH_TT_LEVEL_DEC, 0);
    click(DH_TT_LEVEL_DEC, 0);
    click(DH_TT_LEVEL_DEC, 0);
    CHECK(A.set.totape_level_db == -9);
    totape_set_times(&A, 0.3, 0.4);
    /* the first press asks; nothing is pressed, and after 5 s the question is gone */
    int recs = fakedock_count(A.fake_dock, "REC");
    click(DH_TT_GO, 0);
    totape_view_get(&A, &v);
    CHECK(v.asking && v.state == TT_ASK && v.mode == TTM_COPY);
    CHECK(drawn("again within 5 s"));
    pump(300);
    CHECK(fakedock_count(A.fake_dock, "REC") == recs && fake_stop());
    pump(TT_CONFIRM_MS + 200);
    CHECK(totape_state(&A) == TT_IDLE && fakedock_count(A.fake_dock, "REC") == recs);
    /* a press of another key does not confirm this one */
    click(DH_TT_GO, 0);
    click(DH_TT_TEST, 0);
    pump(300);
    CHECK(fakedock_count(A.fake_dock, "REC") == recs);
    totape_view_get(&A, &v);
    CHECK(v.asking && v.mode == TTM_TONE);
    totape_cancel(&A);
    CHECK(totape_state(&A) == TT_IDLE);
    /* asked and confirmed: REC, the program, STOP */
    sent_reset();
    click(DH_TT_GO, 0);
    click(DH_TT_GO, 0);
    CHECK(wait_for(fake_rec, 3000));
    CHECK(fakedock_count(A.fake_dock, "REC") == recs + 1);
    int64_t tape = tape_named("Tape 03");
    CHECK(tape > 0);                                    /* the new tape is made: the header names it by its id */
    CHECK(wait_for(playing, 3000));
    CHECK(wait_for(done, 20000));
    CHECK(wait_for(fake_stop, 3000));
    CHECK(strstr(notice(), "done"));
    totape_view_get(&A, &v);
    int64_t lead = (int64_t)(0.3 * SR), hn = th_length(SR), gap = (int64_t)(TT_HEADER_GAP_S * SR), tail = (int64_t)(0.4 * SR);
    CHECK(v.plan.leadin == lead && v.plan.header == hn && v.plan.gap == gap && v.plan.audio == 2 * SR && v.plan.tail == tail);
    SDL_LockMutex(g_mu);
    int64_t n = g_nsent;
    SDL_UnlockMutex(g_mu);
    CHECK(n == lead + hn + gap + 2 * SR + tail);
    double g = pow(10, -9 / 20.0);
    int zeros = 1;
    for (int64_t i = 0; i < lead; i++) zeros &= g_sent[i] == 0;
    for (int64_t i = n - tail; i < n; i++) zeros &= g_sent[i] == 0;
    for (int64_t i = lead + hn; i < lead + hn + gap; i++) zeros &= g_sent[i] == 0;
    CHECK(zeros);
    /* the header: it reads, it names the tape and side, and it is the one Tapes makes for that, at the gain */
    th_found f;
    CHECK(th_find(g_sent, n, SR, &f) == 1);
    CHECK(f.info.tape_id == (uint32_t)tape && f.info.side == 'A' && !strcmp(f.info.label, "T03") && f.info.speed10 == 24);
    CHECK_NEAR(f.speed, 1.0, 1e-4);
    float *hd;
    int64_t hn2;
    CHECK(th_encode(&f.info, SR, &hd, &hn2) == 0 && hn2 == hn);
    int same = 1;
    for (int64_t i = 0; i < hn; i++)
        if (fabsf(g_sent[lead + i] - hd[i] * (float)g) > 1e-6f) same = 0;
    CHECK(same);
    free(hd);
    /* the sound: the file at -9 dB, frame for frame */
    float *x;
    int64_t xn;
    int sr;
    CHECK(wav_read("sine.wav", &x, &xn, &sr) == TC_OK && xn == 2 * SR);
    same = 1;
    for (int64_t i = 0; i < xn; i++)
        if (fabsf(g_sent[lead + hn + gap + i] - x[i] * (float)g) > 1e-6f) same = 0;
    CHECK(same);
    free(x);
    /* the dock's log has it */
    dock_status st;
    dock_get(A.dock, &st);
    int logged = 0;
    for (int i = 0; i < dock_log_count(&st.log); i++) logged |= strstr(dock_log_at(&st.log, i)->what, "copy to tape") != NULL;
    CHECK(logged);
}

/* Write header only and Test 10 s: what each sends. */
static void test_header_and_tone(void)
{
    sent_reset();
    totape_press(&A, TTM_HEADER);
    CHECK(totape_press(&A, TTM_HEADER) == 1);
    CHECK(wait_for(done, 20000));
    SDL_LockMutex(g_mu);
    int64_t n = g_nsent;
    SDL_UnlockMutex(g_mu);
    int64_t lead = (int64_t)(0.3 * SR), hn = th_length(SR), tail = (int64_t)(0.4 * SR);
    CHECK(n == lead + hn + tail);
    th_found f;
    CHECK(th_find(g_sent, n, SR, &f) == 1 && f.info.side == 'A');
    CHECK(wait_for(fake_stop, 3000));
    /* the test tone: 10 s of 1 kHz at the level, no header */
    sent_reset();
    totape_set_level(&A, -6);
    totape_press(&A, TTM_TONE);
    CHECK(totape_press(&A, TTM_TONE) == 1);
    CHECK(wait_for(playing, 3000));
    totape_view v;
    totape_view_get(&A, &v);
    CHECK(v.plan.header == 0 && v.plan.audio == (int64_t)(TT_TONE_S * SR));
    totape_cancel(&A);                                  /* no need to wait 10 s */
    CHECK(totape_state(&A) == TT_CANCELLED && strstr(totape_why(&A), "on the tape:"));
    CHECK(wait_for(fake_stop, 3000));
    pump(200);
    SDL_LockMutex(g_mu);
    n = g_nsent;
    SDL_UnlockMutex(g_mu);
    if (n > lead + SR / 2) CHECK(tone_db(g_sent, lead + 100, lead + SR / 2, 1000, SR) > -12.5 - 1);   /* -6 dB of -6 dBFS */
}

/* Cancel in the sound, the dock refusing REC, the dock that stops answering. */
static void test_endings(void)
{
    write_sine("long.wav", 14.0, 300);
    CHECK(totape_set_file(&A, "long.wav") == 0);
    CHECK(wait_for(measured, 5000));
    /* Cancel (the key) in the sound: the sound stops at once, STOP */
    click(DH_TT_GO, 0);
    click(DH_TT_GO, 0);
    CHECK(wait_for(in_sound, 15000));
    click(DH_TT_GO, 0);                                 /* it is Cancel now */
    CHECK(totape_state(&A) == TT_CANCELLED && !totape_running(&A));
    CHECK(wait_for(fake_stop, 3000));
    CHECK(strstr(totape_why(&A), "cancelled") && strstr(totape_why(&A), "of the 0:14 of sound"));
    CHECK(drawn("Cancelled"));
    /* STOP on the Dock panel's keys (or s) ends it too */
    click(DH_TT_GO, 0);
    click(DH_TT_GO, 0);
    CHECK(wait_for(playing, 3000));
    CHECK(record_dock_action(&A, "play") == -1);        /* the other keys do nothing meanwhile */
    key(SDLK_S);
    CHECK(totape_state(&A) == TT_CANCELLED);
    CHECK(wait_for(fake_stop, 3000));
    /* the dock refuses REC: STOP, nothing played */
    fakedock_set_fail(A.fake_dock, "REC");
    sent_reset();
    click(DH_TT_GO, 0);
    click(DH_TT_GO, 0);
    CHECK(wait_for(ended, 5000));
    CHECK(totape_state(&A) == TT_FAILED && strstr(totape_why(&A), "relay fault"));
    CHECK(strstr(notice(), "stopped"));
    SDL_LockMutex(g_mu);
    CHECK(g_nsent == 0);
    SDL_UnlockMutex(g_mu);
    fakedock_set_fail(A.fake_dock, NULL);
    CHECK(wait_for(fake_stop, 3000));
    /* the dock stops answering in the middle: it is lost, the sound stops, what got written is said */
    click(DH_TT_GO, 0);
    click(DH_TT_GO, 0);
    CHECK(wait_for(in_sound, 15000));
    dock_pause(A.dock, "the dock's cable came out (test)");    /* the link is gone, as when it is unplugged */
    CHECK(wait_for(ended, 5000));
    CHECK(totape_state(&A) == TT_FAILED && !totape_running(&A));
    CHECK(strstr(totape_why(&A), "lost") && strstr(totape_why(&A), "the header and 0:"));
    printf("the dock went away: %s\n", totape_why(&A));
    dock_pause(A.dock, NULL);
    CHECK(wait_for(connected, 10000));
}

/* Without the dock's output: refused, never played anywhere else. */
static void test_no_output(void)
{
    app_set_fake_outputs(&A, "Built-in Audio Analog Stereo");
    step();
    totape_view v;
    totape_view_get(&A, &v);
    CHECK(!v.output && v.blocked[TTM_COPY] && strstr(v.blocked[TTM_COPY], "sound output"));
    int recs = fakedock_count(A.fake_dock, "REC");
    CHECK(totape_press(&A, TTM_COPY) == -1 && strstr(notice(), "sound output"));
    CHECK(totape_press(&A, TTM_COPY) == -1);
    pump(200);
    CHECK(fakedock_count(A.fake_dock, "REC") == recs);
    CHECK(drawn("the dock's sound output is not there"));
    app_set_fake_outputs(&A, OUTPUTS);
    step();
}

/* The Library's Copy to tape...: a note, the picked notes, a tape. */
static void test_library(void)
{
    key(SDLK_1);
    library_select(&A, 0, 1, NULL);
    step();
    CHECK(library_copy_to_tape(&A, 0) == 0 && A.cur == TAB_DOCK);
    CHECK(wait_for(measured, 5000));
    totape_view v;
    totape_view_get(&A, &v);
    CHECK(v.n_items == 1 && v.source_s > 0);
    key(SDLK_1);
    int64_t beta = tape_named("Beta");
    CHECK(library_copy_to_tape(&A, beta) == 0 && A.cur == TAB_DOCK);
    CHECK(wait_for(measured, 5000));
    totape_view_get(&A, &v);
    CHECK(v.n_items == 1 && strstr(v.source, "Beta") && strstr(v.source, "whole"));
}

/* ---- a recorded side that starts with a header ---- */

/* A side as it comes off a tape that plays 3 % fast: the header of tape `id` side B, then speech-like
 * sound, as a WAV whose rate says 3 % more (the app's feed resamples it to 48 kHz: 3 % faster). */
static void write_side(const char *path, uint32_t id, const char *label)
{
    th_info h;
    memset(&h, 0, sizeof h);
    h.tape_id = id;
    h.side = 'B';
    snprintf(h.label, sizeof h.label, "%s", label);
    h.year = 2026;
    h.month = 12;
    h.day = 27;
    h.speed10 = 24;
    float *hd;
    int64_t hn;
    CHECK(th_encode(&h, SR, &hd, &hn) == 0);
    int64_t lead = SR, speech = 20 * SR, n = lead + hn + SR + speech;
    float *x = calloc((size_t)n, sizeof *x);
    add_noise(x, 0, n, -60);
    for (int64_t i = 0; i < hn; i++) x[lead + i] += hd[i] * 1.6f;
    double ph = 0;
    for (int64_t i = lead + hn + SR; i < n; i++) {
        double t = (double)(i - lead - hn - SR) / SR;
        ph += 2 * TPI * (130 + 30 * sin(t * 1.7)) / SR;
        double env = fmax(0, sin(t * 2 * TPI / 0.5)) * (t < 9 || t > 11 ? 1 : 0);
        double v = 0;
        for (int k = 1; k <= 6; k++) v += sin(k * ph) / k;
        x[i] += (float)(0.35 * v * env);
    }
    CHECK(wav_write(path, x, n, (int)lround(SR * 1.03)) == TC_OK);
    free(x);
    free(hd);
}

static int review_is_ready(void) { return A.cur == TAB_REVIEW && review_ready(&A); }

static void test_reading(void)
{
    int64_t alpha = tape_named("Alpha"), beta = tape_named("Beta");
    write_side("side.wav", (uint32_t)beta, "T02");
    key(SDLK_2);
    record_select(&A, alpha, 'A', 2.4);
    CHECK(record_start(&A) == 0);
    CHECK(record_feed_wav(&A, "side.wav", 0) == 0);
    record_feed_end(&A);
    CHECK(A.has_pending);
    key(SDLK_3);                                        /* the side waits: open Review */
    CHECK(wait_for(review_is_ready, 30000));
    pump(200);
    const th_found *f = review_header_found(&A);
    CHECK(f != NULL);
    if (!f) return;
    printf("header read in Review: tape %lu side %c, speed %.4f (+%.2f %%), at %.2f .. %.2f s\n",
           (unsigned long)f->info.tape_id, f->info.side, f->speed, th_speed_pct(f->speed), (double)f->start / SR,
           (double)f->end / SR);
    CHECK(f->info.tape_id == (uint32_t)beta && f->info.side == 'B' && !strcmp(f->info.label, "T02"));
    CHECK_NEAR(f->speed, 1.03, 0.003);
    CHECK_NEAR((double)f->start / SR, 1.0 / 1.03, 0.03);
    /* no note of it: the first note starts after it */
    CHECK(review_note_count(&A) >= 1);
    CHECK(review_note(&A, 0)->a >= f->end);
    CHECK(drawn("Header T02 side B") && drawn("speed +3.0 %"));
    step();
    CHECK(has_hit(VH_HDR_FILE, 0) && has_hit(VH_HDR_SPEED, 0));
    /* filed under the tape and side it names */
    click(VH_HDR_FILE, 0);
    CHECK(A.has_pending && A.pending.tape_id == beta && A.pending.side == 'B');
    CHECK(review_ready(&A) && review_header_found(&A) != NULL);       /* the same side, not read again */
    step();
    CHECK(!has_hit(VH_HDR_FILE, 0));
    /* the speed fix as measured */
    click(VH_HDR_SPEED, 0);
    const clean_settings *c = review_clean(&A);
    CHECK(c->speed_on && c->speed_coarse == 1.0);
    CHECK_NEAR(c->speed_fine_pct, th_speed_pct(f->speed), 0.006);
    step();
    CHECK(!has_hit(VH_HDR_SPEED, 0));
    record_discard(&A);
}

int main(void)
{
    if (testdir_enter("test_totape_ui") != 0) return 1;
    rm_tree(ROOT);
    lib *l;
    int64_t t1, t2;
    CHECK(lib_open(ROOT, &l) == TC_OK);
    CHECK(lib_tape_create(l, "Alpha", "MC-60", &t1) == TC_OK);
    CHECK(lib_tape_create(l, "Beta", "MC-60", &t2) == TC_OK);
    {   /* a side of Beta with two notes, for the Library's Copy to tape... */
        int64_t n = 6 * SR;
        float *x = calloc((size_t)n, sizeof *x);
        add_sine(x, 0, 2 * SR, 220, 0.3, SR);
        add_sine(x, 4 * SR, 6 * SR, 330, 0.3, SR);
        CHECK(wav_write(ROOT "/audio/beta-a.wav", x, n, SR) == TC_OK);
        free(x);
        lib_side_new sd;
        memset(&sd, 0, sizeof sd);
        sd.tape_id = t2;
        sd.side = 'A';
        sd.speed_cms = 2.4;
        sd.sample_rate = SR;
        sd.frames = n;
        sd.original_path = "audio/beta-a.wav";
        clean_settings_default(&sd.clean);
        lib_note_new nn[2];
        memset(nn, 0, sizeof nn);
        nn[0].title = "first";
        nn[0].start_frame = 0;
        nn[0].end_frame = 2 * SR;
        nn[1].title = "second";
        nn[1].start_frame = 4 * SR;
        nn[1].end_frame = 6 * SR;
        CHECK(lib_side_add(l, &sd, nn, 2, NULL, NULL) == TC_OK);
    }
    lib_close(l);
    SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy");
    SDL_SetHint(SDL_HINT_AUDIO_DRIVER, "dummy");
    g_mu = SDL_CreateMutex();
    g_cap = 60 * SR;
    g_sent = calloc((size_t)g_cap, sizeof *g_sent);
    tapeout_set_tap(tap, NULL);
    start_app(OUTPUTS);
    const char *drv = SDL_GetCurrentAudioDriver();
    if (!drv || strcmp(drv, "dummy")) {
        printf("the audio driver is not dummy: nothing is tried\n");
        app_shutdown(&A);
        testdir_leave();
        return 77;
    }
    CHECK(A.output_dock == 1 && !strcmp(A.output_dock_raw, "Tapes Dock Mono"));
    if (!getenv("TT_DEBUG")) {
        test_copy();
        test_header_and_tone();
        test_endings();
        test_no_output();
    }
    test_reading();
    test_library();
    app_shutdown(&A);
    tapeout_set_tap(NULL, NULL);
    free(g_sent);
    rm_tree(ROOT);
    testdir_leave();
    TEST_DONE();
}
