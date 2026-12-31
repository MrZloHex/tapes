/* Save by itself and the system's notifications, driven headless with a fake dock: a side that ended by
 * itself is said (and waits in Review, as ever); with Save by itself on it is split and saved while
 * Record shows, and Record goes on to the next side; what is not to be saved by itself is not: a side
 * ended with Stop, one opened in Review first, one with no note in it, one with another tape's header; a
 * copy with auto reverse saves both its sides; Auto control says when nothing is heard. */
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <SDL3/SDL.h>

#include "app.h"
#include "common.h"
#include "dock_screen.h"
#include "notify.h"
#include "record_screen.h"
#include "review_screen.h"
#include "tapehdr.h"
#include "testdir.h"
#include "testutil.h"
#include "wav.h"

#define ROOT "test_autosave_tmp"
#define SETTINGS ROOT "/settings.txt"

static app A;

/* Where the test is and when: a run cut off by its time limit says how far it got. */
static void mark(const char *what)
{
    printf("%6.1f s  %s\n", (double)SDL_GetTicksNS() / 1e9, what);
    fflush(stdout);
}

static void start_app(void)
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
    if (app_init(&A, &o) != 0) {
        puts("app_init failed");
        exit(1);
    }
}

static void key(SDL_Keycode k)
{
    SDL_Event e;
    SDL_zero(e);
    e.type = SDL_EVENT_KEY_DOWN;
    e.key.key = k;
    e.key.down = true;
    SDL_PushEvent(&e);
    app_step(&A, 0);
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

static void pump(int ms)
{
    Uint64 end = SDL_GetTicks() + (Uint64)ms;
    while (SDL_GetTicks() < end) app_step(&A, 10);
}

static int connected(void)
{
    dock_status st;
    if (!A.dock) return 0;
    dock_get(A.dock, &st);
    return st.connected && st.pressed_known;
}

static int click(int id, int arg)
{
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
        e.button.x = (h->x + h->w / 2) * A.scale;
        e.button.y = (h->y + h->h / 2) * A.scale;
        SDL_PushEvent(&e);
        app_step(&A, 0);
        return 1;
    }
    printf("no hit box %d/%d on screen\n", id, arg);
    g_failures++;
    return 0;
}

static rec_state rstate(void)
{
    rec_status st;
    recorder_status(A.rec, &st);
    return st.state;
}

static int notes_of(int64_t tape, char side)
{
    lib_note *v;
    size_t n;
    int k = 0;
    if (lib_notes_of_tape(A.lib, tape, &v, &n) != TC_OK) return -1;
    for (size_t i = 0; i < n; i++) k += v[i].side == side;
    lib_notes_free(v, n);
    return k;
}

static int idle(void) { return !A.has_pending && !review_autosaving(&A); }
static int held(void) { return A.has_pending && !review_autosaving(&A); }
static int copying(void) { return record_dock_copy_state(&A) == CT_COPYING; }
static int said_no_sound(void) { return strstr(A.notified, "No sound from the tape") != NULL; }

static record_target_info target(void)
{
    record_target_info t;
    record_target(&A, &t);
    return t;
}

static void feed(double secs, double db)
{
    int64_t n = (int64_t)(secs * REC_RATE);
    float *x = calloc((size_t)n, sizeof *x);
    add_noise(x, 0, n, db);
    for (int64_t at = 0; at < n; at += 4800) {
        recorder_feed(A.rec, x + at, n - at < 4800 ? n - at : 4800);
        while (recorder_backlog(A.rec) > 10 * REC_RATE) SDL_Delay(1);
    }
    free(x);
    app_step(&A, 0);
}

/* Records a side of synthetic speech that ends by itself. */
static void side(double secs)
{
    CHECK(record_start(&A) == 0);
    record_feed_demo(&A, secs);
    record_feed_end(&A);
}

/* A side whose header names tape `id` side B. */
static void write_header_side(const char *path, uint32_t id, const char *label)
{
    th_info h;
    memset(&h, 0, sizeof h);
    h.tape_id = id;
    h.side = 'B';
    snprintf(h.label, sizeof h.label, "%s", label);
    time_t now = time(NULL);
    struct tm *tm = localtime(&now);
    h.year = tm->tm_year + 1900;
    h.month = tm->tm_mon + 1;
    h.day = tm->tm_mday;
    h.speed10 = 24;
    float *hd;
    int64_t hn;
    CHECK(th_encode(&h, REC_RATE, &hd, &hn) == 0);
    int64_t n = REC_RATE + hn + 11 * REC_RATE;
    float *x = calloc((size_t)n, sizeof *x);
    add_noise(x, 0, n, -65);
    for (int64_t i = 0; i < hn; i++) x[REC_RATE + i] += hd[i] * 1.6f;
    add_noise(x, 2 * REC_RATE + hn, n, -20);
    CHECK(wav_write(path, x, n, REC_RATE) == TC_OK);
    free(x);
    free(hd);
}

int main(void)
{
    if (testdir_enter("autosave_ui") != 0) return 1;
    SDL_CreateDirectory(ROOT);

    /* the notification's markup: escaped, cut to fit, never inside an escape or a letter */
    char e[64];
    notify_escape("a & b <c>", e, sizeof e);
    CHECK(!strcmp(e, "a &amp; b &lt;c&gt;"));
    notify_escape("ab&", e, 6);
    CHECK(!strcmp(e, "ab"));
    notify_escape("\xD0\x9A\xD0\xB0", e, 4);
    CHECK(!strcmp(e, "\xD0\x9A"));
    notify_escape("", e, sizeof e);
    CHECK(!e[0]);

    lib *l;
    int64_t t1, t2;
    CHECK(lib_open(ROOT, &l) == TC_OK);
    CHECK(lib_tape_create(l, "Alpha", "MC-60", &t1) == TC_OK && lib_tape_create(l, "Beta", "MC-60", &t2) == TC_OK);
    lib_close(l);
    start_app();
    key(SDLK_2);
    CHECK(wait_for(connected, 5000));
    pump(100);

    /* ---- off, as it starts: the side waits in Review, and the system says so ---- */
    mark("off, as it starts");
    CHECK(!A.set.rec_autosave && A.set.notify);
    record_select(&A, t1, 'A', 2.4);
    side(20);
    pump(300);
    CHECK(A.n_notified == 1 && strstr(A.notified, "Alpha") && strstr(A.notified, "side A is recorded and waits in Review"));
    CHECK(held() && notes_of(t1, 'A') == 0 && A.cur == TAB_RECORD);
    record_discard(&A);
    pump(100);

    /* notifications off: nothing goes out */
    A.set.notify = 0;
    side(8);
    pump(200);
    CHECK(A.n_notified == 1 && A.has_pending);
    record_discard(&A);
    A.set.notify = 1;
    pump(100);

    /* ---- on: saved while Record shows; Record goes on to side B, then to a new tape ---- */
    mark("on");
    click(RH_OPTION, RO_AUTOSAVE);
    CHECK(A.set.rec_autosave);
    record_select(&A, t1, 'A', 2.4);
    side(20);
    CHECK(review_autosaving(&A) && record_start(&A) == -1);          /* not over the side being saved */
    CHECK(strstr(app_notice_text(&A) ? app_notice_text(&A) : "", "being saved"));
    CHECK(wait_for(idle, 60000));
    CHECK(notes_of(t1, 'A') >= 1 && A.cur == TAB_RECORD);
    CHECK(A.n_notified == 2 && strstr(A.notified, "Alpha") && strstr(A.notified, "side A is saved"));
    CHECK(strstr(A.notified, "side B") != NULL);                      /* what is next */
    CHECK(target().tape_id == t1 && target().side == 'B');
    pump(200);
    CHECK(rstate() == REC_MONITORING);                              /* ready for it */
    A.set.clean.auto_on = 1;                                        /* cleaning on Auto: measured first */
    side(20);
    CHECK(wait_for(idle, 60000));
    A.set.clean.auto_on = 0;
    CHECK(notes_of(t1, 'B') >= 1 && A.n_notified == 3);
    CHECK(target().tape_id == 0 && target().side == 'A');           /* both sides done: a new tape */

    /* ---- ended with Stop: Review opens, as ever ---- */
    mark("ended with Stop");
    record_select(&A, t2, 'A', 2.4);
    CHECK(record_start(&A) == 0);
    record_feed_demo(&A, 8);
    key(SDLK_S);
    pump(1500);
    CHECK(held() && A.cur == TAB_REVIEW && notes_of(t2, 'A') == 0 && A.n_notified == 3);
    record_discard(&A);
    lib_pending_clear(A.lib);
    app_pending_reload(&A);

    /* ---- Review opened before the save began: the side is the user's ---- */
    mark("Review opened before the save began");
    key(SDLK_2);
    pump(100);
    record_select(&A, t2, 'A', 2.4);
    side(8);
    CHECK(review_autosaving(&A));
    key(SDLK_3);
    CHECK(wait_for(held, 10000));
    pump(1500);
    CHECK(A.has_pending && A.cur == TAB_REVIEW && notes_of(t2, 'A') == 0);
    lib_pending_clear(A.lib);
    app_pending_reload(&A);

    /* ---- a header of another tape: held, and why is said ---- */
    mark("a header of another tape");
    key(SDLK_2);
    pump(100);
    write_header_side("hdr.wav", (uint32_t)t1, "Alpha");
    record_select(&A, t2, 'A', 2.4);
    int said = A.n_notified;
    CHECK(record_start(&A) == 0);
    CHECK(record_feed_wav(&A, "hdr.wav", 0) == 0);
    record_feed_end(&A);
    CHECK(wait_for(held, 30000));
    CHECK(A.has_pending && notes_of(t2, 'A') == 0 && A.cur == TAB_RECORD);
    CHECK(A.n_notified == said + 1 && strstr(A.notified, "its header names another tape or side"));
    lib_pending_clear(A.lib);
    app_pending_reload(&A);
    pump(200);

    /* ---- Copy whole tape with auto reverse: both sides are saved, said once ---- */
    mark("Copy whole tape with auto reverse");
    record_select(&A, t2, 'A', 2.4);
    key(SDLK_4);
    pump(100);
    record_dock_switch(&A, RSW_REMOTE, 1);
    record_dock_switch(&A, RSW_SPEED, 0);
    record_dock_switch(&A, RSW_AUTOREV, 1);
    record_dock_copy_turn(&A, 2000);
    CHECK(record_dock_set_counter(&A, 0) == 0);
    said = A.n_notified;
    CHECK(record_dock_action(&A, "copy") == 0);
    CHECK(wait_for(copying, 20000));
    feed(4, -20);
    feed(5, -90);
    pump(300);
    feed(4, -20);
    pump(100);
    record_feed_end(&A);
    CHECK(wait_for(idle, 60000));
    CHECK(notes_of(t2, 'A') >= 1 && notes_of(t2, 'B') >= 1 && A.cur == TAB_DOCK);
    CHECK(A.n_notified == said + 1 && strstr(A.notified, "Sides A and B are saved"));

    /* ---- Auto control: nothing heard after PLAY is said once; a tape that plays is not ---- */
    mark("Auto control");
    key(SDLK_2);
    pump(100);
    A.set.dock_autoctl = 1;
    record_dock_auto_hear(&A, 1500);
    said = A.n_notified;
    CHECK(record_start(&A) == 0);
    CHECK(wait_for(said_no_sound, 5000) && A.n_notified == said + 1);
    CHECK(rstate() == REC_RECORDING);                               /* it goes on */
    pump(1800);
    CHECK(A.n_notified == said + 1);
    key(SDLK_S);
    pump(300);
    lib_pending_clear(A.lib);
    app_pending_reload(&A);
    key(SDLK_2);
    pump(100);
    said = A.n_notified;
    CHECK(record_start(&A) == 0);
    for (int i = 0; i < 25; i++) {
        feed(0.1, -20);
        pump(100);
    }
    CHECK(A.n_notified == said);
    key(SDLK_S);
    pump(300);

    /* both are kept */
    app_shutdown(&A);
    settings s;
    CHECK(settings_load(&s, SETTINGS) == 0 && s.rec_autosave == 1 && s.notify == 1);
    testdir_leave();
    TEST_DONE();
}
