/* The Dock view, driven headless through the UI with a fake dock (a
 * pseudo-terminal that answers the protocol): greyed keys without a dock and
 * Record as it was, the keys with one (REVIEW held and clicked, REC asking
 * twice), the dock's level asked for only while the view shows, the switches
 * per tape (kept in the library, the same on Record), the recorder's counter
 * (said, typed, forgotten when the tape moves), Copy whole tape from the
 * rewind by it to the auto-stop (never REC), cancelling it from the Dock view
 * and from Record's Stop, a copy going on in another view, and the sizes. */
#include <stdlib.h>
#include <string.h>

#include <SDL3/SDL.h>

#include "app.h"
#include "common.h"
#include "dock_screen.h"
#include "record_screen.h"
#include "testdir.h"
#include "testutil.h"
#include "wav.h"

#define ROOT "test_dock_ui_tmp"
#define SETTINGS ROOT "/settings.txt"

static app A;

static SDL_EnumerationResult SDLCALL rm_entry(void *ud, const char *dir, const char *name);

static void rm_tree(const char *path)
{
    SDL_PathInfo info;
    if (!SDL_GetPathInfo(path, &info)) return;
    if (info.type == SDL_PATHTYPE_DIRECTORY) SDL_EnumerateDirectory(path, rm_entry, NULL);
    SDL_RemovePath(path);
}

static SDL_EnumerationResult SDLCALL rm_entry(void *ud, const char *dir, const char *name)
{
    (void)ud;
    char p[1200];
    snprintf(p, sizeof p, "%s%s", dir, name);
    rm_tree(p);
    return SDL_ENUM_CONTINUE;
}

static void start_app(int w, int h, int fake)
{
    app_options o;
    memset(&o, 0, sizeof o);
    o.library = ROOT;
    o.settings_path = SETTINGS;
    o.headless = 1;
    o.width = w;
    o.height = h;
    o.scale = 1;
    o.save_settings = 1;
    o.virtual_input = 1;
    o.fake_dock = fake;
    if (app_init(&A, &o) != 0) {
        puts("app_init failed");
        exit(1);
    }
}

static void step(void) { app_step(&A, 0); }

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
}

static void text(const char *utf8)
{
    SDL_Event e;
    SDL_zero(e);
    e.type = SDL_EVENT_TEXT_INPUT;
    e.text.text = utf8;
    push(&e);
}

static int has_hit(int id, int arg)
{
    for (int i = 0; i < A.ui.n_hits; i++)
        if (A.ui.hits[i].id == id && A.ui.hits[i].arg == arg) return 1;
    return 0;
}

static float win_px(float v)
{
    float d = A.win ? SDL_GetWindowPixelDensity(A.win) : 1;
    return v * A.scale / (d > 0 ? d : 1);
}

/* A click: down, a frame, up. The events carry their own times (up 40 ms after down, as a hand
 * clicks), so a slow frame in between does not make it a held press. */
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
        e.button.x = win_px(h->x + h->w / 2);
        e.button.y = win_px(h->y + h->h / 2);
        Uint64 down_ns = e.button.timestamp;
        push(&e);
        e.type = SDL_EVENT_MOUSE_BUTTON_UP;
        e.button.timestamp = down_ns + 40 * SDL_NS_PER_MS;
        e.button.down = false;
        e.button.x = win_px(h->x + h->w / 2);
        e.button.y = win_px(h->y + h->h / 2);
        push(&e);
        return 1;
    }
    printf("no hit box %d/%d on screen\n", id, arg);
    g_failures++;
    return 0;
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

/* Waits up to ms (the app running) for cond. A step that took longer than the wait (a slow disk under
 * the library's writes) still gets a few more steps to show what came of it. */
static int wait_for(int (*cond)(void), int ms)
{
    Uint64 end = SDL_GetTicks() + (Uint64)ms;
    for (int after = 0; SDL_GetTicks() < end || after++ < 3;) {
        if (cond()) return 1;
        app_step(&A, 10);
    }
    return cond();
}

/* Record's controls: all of them reachable (drawn with a hit box) with or without a dock; the dock's
 * own controls are not on Record (only the line that leads to the Dock view, with a dock). */
static void check_record(int dock)
{
    CHECK(A.cur == TAB_RECORD);
    for (int i = 0; i < 3; i++) CHECK(has_hit(RH_CASSETTE, i));
    for (int i = 0; i < 2; i++) CHECK(has_hit(RH_SIDE, i) && has_hit(RH_SPEED, i) && has_hit(RH_DOCK_AUTOREV, i));
    CHECK(has_hit(RH_NEWTAPE, 0) && has_hit(RH_NEWTAPE, 1) && has_hit(RH_TAPE, 0));        /* the list and "+ New tape" */
    CHECK(has_hit(RH_OPTION, RO_AUTOSTOP) && has_hit(RH_OPTION, RO_WAIT));
    for (int i = 0; i < 3; i++) CHECK(has_hit(RH_LISTEN, i));
    CHECK(has_hit(RH_DD_INPUT, 0) && has_hit(RH_LIVE, 0) && has_hit(RH_DD_LANG, 0));
    CHECK(has_hit(RH_REC_START, 0) || has_hit(RH_REC_STOP, 0));     /* Record (R) / Stop (S), dock or not */
    CHECK(has_hit(RH_GO_DOCK, 0) == dock && has_hit(RH_AUTOCTL, 0) == dock);
    for (int i = 0; i < A.ui.n_hits; i++) {
        const ui_hitbox *h = &A.ui.hits[i];
        CHECK(h->id < DH_REVIEW || h->id > DH_NONE_TIP);     /* nothing of the Dock view */
        CHECK(h->x >= -0.5f && h->y >= -0.5f && h->x + h->w <= A.lw + 0.5f && h->y + h->h <= A.lh + 0.5f);
    }
}

/* A window too short for the Dock view: its rows are tabs (Dock first; the last "Log · Level · Copy to
 * tape"), and every control is on one of them, inside the window. */
static void check_dock_tabs(void)
{
    CHECK(A.cur == TAB_DOCK && lay_tabbed(&A.set.layout[LAY_DOCK], 0));
    int keys = 0, copy = 0, rew = 0, sw = 0, log = 0;
    for (int t = 0; t < 3; t++) {
        lay_select(&A.lay, &A.set.layout[LAY_DOCK], 0, t);
        A.ui.trace_on = 1;
        step();
        A.ui.trace_on = 0;
        /* the lower part's tab says it holds Copy to tape: there, or a tab of its own beside Log · Level */
        CHECK(A.ui.trace && strstr(A.ui.trace, "Log \xC2\xB7 Level \xC2\xB7 Copy to tape\n"));
        if (t == 2) CHECK(has_hit(DH_TT_GO, 0) || lay_tabbed(&A.set.layout[LAY_DOCK], 3));
        keys |= has_hit(DH_REVIEW, 0) && has_hit(DH_PLAY, 0) && has_hit(DH_STOP, 0) && has_hit(DH_REC, 0);
        copy |= has_hit(DH_COPY, 0);
        rew |= has_hit(DH_CNT_DEC, 0) && has_hit(DH_CNT_INC, 0) && has_hit(DH_CNT_START, 0) && has_hit(DH_COUNTER, 0);
        sw |= has_hit(DH_CASSETTE, 2) && has_hit(DH_SPEED, 1) && has_hit(DH_AUTOREV, 1) && has_hit(DH_REMOTE, 1);
        log |= t == 2;
        for (int i = 0; i < A.ui.n_hits; i++) {
            const ui_hitbox *h = &A.ui.hits[i];
            CHECK(h->x >= -0.5f && h->y >= -0.5f && h->x + h->w <= A.lw + 0.5f && h->y + h->h <= A.lh + 0.5f);
        }
    }
    CHECK(keys && copy && rew && sw && log);
    lay_select(&A.lay, &A.set.layout[LAY_DOCK], 0, 0);
    step();
}

/* The Dock view's controls: the keys and Copy whole tape only with a dock (greyed without), the
 * counter, the switches and Search always; nothing clickable outside the window. */
static void check_dock(int dock)
{
    CHECK(A.cur == TAB_DOCK);
    CHECK(has_hit(DH_REVIEW, 0) == dock && has_hit(DH_PLAY, 0) == dock && has_hit(DH_STOP, 0) == dock);
    CHECK(has_hit(DH_REC, 0) == dock && has_hit(DH_COPY, 0) == dock);
    CHECK(has_hit(DH_CNT_DEC, 0) && has_hit(DH_CNT_INC, 0) && has_hit(DH_CNT_START, 0) && has_hit(DH_COUNTER, 0));
    for (int i = 0; i < 3; i++) CHECK(has_hit(DH_CASSETTE, i));
    for (int i = 0; i < 2; i++) CHECK(has_hit(DH_SPEED, i) && has_hit(DH_AUTOREV, i) && has_hit(DH_REMOTE, i));
    CHECK(has_hit(DH_SCAN, 0) == !dock);                     /* Search while there is none */
    for (int i = 0; i < A.ui.n_hits; i++) {
        const ui_hitbox *h = &A.ui.hits[i];
        CHECK(h->x >= -0.5f && h->y >= -0.5f && h->x + h->w <= A.lw + 0.5f && h->y + h->h <= A.lh + 0.5f);
    }
}

/* Presses (down) or lets go of (up) the mouse on hit (id, arg) of the last frame. */
static int mouse_on(int id, int arg, int down)
{
    for (int i = A.ui.n_hits - 1; i >= 0; i--) {
        const ui_hitbox *h = &A.ui.hits[i];
        if (h->id != id || h->arg != arg) continue;
        SDL_Event e;
        SDL_zero(e);
        e.type = down ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
        e.button.button = SDL_BUTTON_LEFT;
        e.button.down = down;
        e.button.clicks = 1;
        e.button.x = win_px(h->x + h->w / 2);
        e.button.y = win_px(h->y + h->h / 2);
        push(&e);
        return 1;
    }
    printf("no hit box %d/%d on screen\n", id, arg);
    g_failures++;
    return 0;
}

static int has_level(void)
{
    dock_status st;
    dock_get(A.dock, &st);
    return st.has_level;
}

static int copying(void) { return record_dock_copy_state(&A) == CT_COPYING; }
static int rewinding(void) { return record_dock_copy_state(&A) == CT_REWIND; }

/* What the recorder's counter is said to show before a copy of the test: 2 is a rewind of 1.2 s (a
 * test does not wait for one), 9 of 3.8 s, 80 of 30 s. Each copy forgets it, so it is said each time. */
static int g_counter = 2;
static void say_counter(void) { CHECK(record_dock_set_counter(&A, g_counter) == 0); }
static void copy_click(void)
{
    say_counter();
    click(DH_COPY, 0);
}

static int counter_said(void)
{
    record_dock_view v;
    record_dock_view_get(&A, &v);
    return v.counter;
}

static const char *notice(void) { return app_notice_text(&A) ? app_notice_text(&A) : ""; }
static int copy_done(void) { return record_dock_copy_state(&A) == CT_DONE; }
/* a side waiting in Review is thrown away so the next copy can start */
static void drop_pending(void)
{
    lib_pending_clear(A.lib);
    app_pending_reload(&A);
    key(SDLK_1);                                             /* a new frame, with the side gone */
    key(SDLK_2);
    pump(100);
}
static int copy_failed(void) { return record_dock_copy_state(&A) == CT_FAILED; }
static int copy_cancelled(void) { return record_dock_copy_state(&A) == CT_CANCELLED; }

static int tape_count(void)
{
    lib_tape *t;
    size_t n = 0;
    if (lib_tapes_list(A.lib, &t, &n) != TC_OK) return -1;
    lib_tapes_free(t, n);
    return (int)n;
}

static rec_state rstate(void)
{
    rec_status st;
    recorder_status(A.rec, &st);
    return st.state;
}

static int is_paused(void) { return rstate() == REC_PAUSED; }

static int wait_fake(const char *name, int review);

/* Cancels the running copy and throws away the side it kept; back on the Dock view. */
static void copy_cancel_now(void)
{
    record_dock_action(&A, "cancel");
    CHECK(copy_cancelled());
    CHECK(wait_fake("STOP", 0));
    pump(100);
    if (A.has_pending) drop_pending();
    key(SDLK_4);
}

/* The position of a command in the fake dock's log (the nth match after `from`), -1 if none. */
static int log_index(const char *cmd, int from)
{
    static char log[256][48];
    int n = fakedock_commands(A.fake_dock, log, 256);
    if (n > 256) n = 256;
    for (int i = from < 0 ? 0 : from; i < n; i++)
        if (!strcmp(log[i], cmd)) return i;
    return -1;
}

static void fake_state(char *name, int cap, int *review) { fakedock_state(A.fake_dock, name, cap, review); }

/* Waits (up to 5 s, the app running) until the fake dock holds name (NULL any) with REVIEW review (-1 any). */
static int wait_fake(const char *name, int review)
{
    Uint64 end = SDL_GetTicks() + 5000;
    for (int after = 0;;) {
        char nm[8];
        int rv;
        fake_state(nm, sizeof nm, &rv);
        if ((!name || !strcmp(nm, name)) && (review < 0 || rv == review)) return 1;
        if (SDL_GetTicks() >= end && after++ >= 3) return 0;
        app_step(&A, 10);
    }
}

/* Every string drawn in the last frame is whole UTF-8: nothing cut inside a character. */
static int trace_utf8_ok(const char *t)
{
    const unsigned char *p = (const unsigned char *)t;
    while (*p) {
        int n = *p < 0x80 ? 1 : (*p & 0xE0) == 0xC0 ? 2 : (*p & 0xF0) == 0xE0 ? 3 : (*p & 0xF8) == 0xF0 ? 4 : 0;
        if (!n) return 0;
        for (int i = 1; i < n; i++)
            if ((p[i] & 0xC0) != 0x80) return 0;
        p += n;
    }
    return 1;
}

static void feed_noise_db(double secs, double db)
{
    int64_t n = (int64_t)(secs * REC_RATE);
    float *x = calloc((size_t)n, sizeof *x);
    add_noise(x, 0, n, db);
    for (int64_t at = 0; at < n; at += 4800) {
        recorder_feed(A.rec, x + at, n - at < 4800 ? n - at : 4800);
        while (recorder_backlog(A.rec) > 10 * REC_RATE) SDL_Delay(1);
    }
    free(x);
    step();
}

static void feed_noise(double secs) { feed_noise_db(secs, -40); }

int main(void)
{
    if (testdir_enter("test_dock_ui") != 0) return 1;
    rm_tree(ROOT);
    lib *l;
    int64_t t1, t2;
    CHECK(lib_open(ROOT, &l) == TC_OK);
    CHECK(lib_tape_create(l, "Alpha", "MC-60", &t1) == TC_OK);
    CHECK(lib_tape_create(l, "Beta", "MC-60", &t2) == TC_OK);
    lib_close(l);
    SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy");
    SDL_SetHint(SDL_HINT_AUDIO_DRIVER, "dummy");

    /* ---- no dock: Record is as it always was; the Dock view greys its keys and says how to connect ---- */
    start_app(1440, 900, 0);
    key(SDLK_2);
    step();
    check_record(0);
    CHECK(has_hit(RH_REC_START, 0) && !has_hit(RH_REC_STOP, 0));
    key(SDLK_4);
    step();
    check_dock(0);
    dock_status st;
    dock_get(A.dock, &st);
#ifdef __APPLE__
    CHECK(!st.connected && strstr(st.searched, "port you name") != NULL);    /* macOS: no search */
#else
    CHECK(!st.connected && strstr(st.searched, "Tapes") != NULL);
#endif
    CHECK(record_dock_action(&A, "copy") == -1 && record_dock_action(&A, "play") == -1);
    key(SDLK_C);                                             /* no dock: the key does nothing */
    CHECK(record_dock_copy_state(&A) == CT_IDLE);
    click(DH_CASSETTE, 2);                                   /* the switches work without a dock */
    click(DH_REMOTE, 1);
    CHECK((record_dock_checks(&A) & 1) == 1);
    key(SDLK_2);
    click(RH_REC_START, 0);                                  /* Record (R) on the Deck records; it becomes Stop (S) */
    CHECK(rstate() == REC_RECORDING);
    step();
    CHECK(has_hit(RH_REC_STOP, 0) && !has_hit(RH_REC_START, 0));
    key(SDLK_4);                                             /* recording: Record and Dock, nothing else */
    CHECK(A.cur == TAB_DOCK);
    key(SDLK_1);
    CHECK(A.cur == TAB_DOCK);
    key(SDLK_2);
    CHECK(A.cur == TAB_RECORD);
    click(RH_REC_STOP, 0);
    CHECK(rstate() != REC_RECORDING);
    app_shutdown(&A);

    /* ---- a dock: Record leads to the Dock view, which has the keys ---- */
    rm_tree(ROOT "/settings.txt");
    start_app(1440, 900, 1);
    CHECK(A.dock && A.fake_dock);
    key(SDLK_2);
    CHECK(wait_for(connected, 5000));
    pump(100);
    check_record(1);
    CHECK(has_hit(RH_REC_START, 0));                         /* Tapes' own recording stays */
    int levels = fakedock_count(A.fake_dock, "LEVEL?");
    pump(600);
    CHECK(fakedock_count(A.fake_dock, "LEVEL?") == levels);   /* the level is asked for only on the Dock view */
    click(RH_GO_DOCK, 0);
    CHECK(A.cur == TAB_DOCK);
    pump(100);
    check_dock(1);
    dock_get(A.dock, &st);
    CHECK(!strcmp(st.version, "0.1.0") && st.pressed == DOCK_POS_STOP);
    CHECK(wait_for(has_level, 2000));                        /* LEVEL?, four times a second */
    {   /* over a second in which none went unanswered (a loaded machine may miss one, and three pause it) */
        int more = 0;
        Uint64 took = 0;
        for (int tries = 0; tries < 5; tries++) {
            CHECK(wait_for(has_level, 4000));
            dock_status s0, s1;
            dock_get(A.dock, &s0);
            levels = fakedock_count(A.fake_dock, "LEVEL?");
            Uint64 t0 = SDL_GetTicks();
            pump(1000);
            took = SDL_GetTicks() - t0;
            more = fakedock_count(A.fake_dock, "LEVEL?") - levels;
            dock_get(A.dock, &s1);
            if (s1.level_missed == s0.level_missed) break;
        }
        CHECK(more >= 2 && more <= (int)(took / DOCK_LEVEL_EVERY_MS) + 2);
    }
    CHECK(wait_for(has_level, 4000));
    dock_get(A.dock, &st);
    CHECK(st.has_level && st.level_db < -5 && st.level_db > -30 && !st.error[0]);

    /* PLAY, STOP and REVIEW reach the dock */
    char name[8];
    int rv;
    click(DH_PLAY, 0);
    CHECK(wait_fake("PLAY", -1));
    click(DH_STOP, 0);
    CHECK(wait_fake("STOP", -1));
    {   /* the link as measured, in the snapshot: reply times, the log with the keys and their replies, the
         * polls folded; the level kept by time */
        dock_get(A.dock, &st);
        float mean = 0, mx = 0;
        CHECK(dock_tring_stats(&st.rt, st.at_ms, DOCK_RT_SECS, &mean, &mx) > 0 && mx >= mean && st.reply_ms >= 0);
        CHECK(st.connected_ms > 0 && st.last_key_ms > 0 && st.last_reply_ms > 0 && st.keepalive_ms > 0);
        int found = 0, play = 0, stop = 0;
        for (int i = 0; i < dock_log_count(&st.log); i++) {
            const dock_log_line *e = dock_log_at(&st.log, i);
            found |= e->kind == DL_EVENT && !strcmp(e->what, "found the dock");
            play |= e->kind == DL_CMD && !strcmp(e->what, "PLAY") && e->ok && strstr(e->text, "OK STATE PLAY") && e->ms >= 0;
            stop |= e->kind == DL_CMD && !strcmp(e->what, "STOP") && e->ok;
            CHECK(strcmp(e->what, "LEVEL?") && strcmp(e->what, "PING"));          /* folded, never a line each */
        }
        CHECK(found && play && stop);
        CHECK(st.f_level.count > 0 && st.f_level.answered > 0 && st.level_asked >= st.level_answered && st.level_answered > 0);
        float lv[DOCK_LV_N];
        CHECK(dock_tring_get(&st.lv, st.at_ms, 0, lv, DOCK_LV_N) > 0);
        /* and on the screen */
        A.ui.trace_on = 1;
        step();
        CHECK(A.ui.trace && strstr(A.ui.trace, "found the dock") && strstr(A.ui.trace, "Keepalive") &&
              strstr(A.ui.trace, "measured by Tapes") && strstr(A.ui.trace, "LEVEL? \xC3\x97") &&
              strstr(A.ui.trace, "last 2 min") && strstr(A.ui.trace, "recorded input (peak)"));
        A.ui.trace_on = 0;
    }
    /* ---- the counter: not said at first; a quick click on REVIEW (and w) then presses nothing ---- */
    CHECK(counter_said() == -1);
    int rv_on = fakedock_count(A.fake_dock, "REVIEW ON");
    click(DH_REVIEW, 0);
    pump(500);
    CHECK(fakedock_count(A.fake_dock, "REVIEW ON") == rv_on && strstr(notice(), "type the recorder's counter first"));
    fake_state(name, sizeof name, &rv);
    CHECK(!strcmp(name, "STOP") && rv == 0);
    key(SDLK_W);
    pump(500);
    CHECK(fakedock_count(A.fake_dock, "REVIEW ON") == rv_on);
    /* its keys: At start says 000, + and - step by one and stop at 000 */
    click(DH_CNT_START, 0);
    CHECK(counter_said() == 0);
    click(DH_CNT_DEC, 0);
    CHECK(counter_said() == 0);
    click(DH_CNT_INC, 0);
    click(DH_CNT_INC, 0);
    CHECK(counter_said() == 2);
    click(DH_CNT_DEC, 0);
    CHECK(counter_said() == 1);
    /* at the start (000 or 001) there is nothing to rewind: REVIEW is not pressed, the counter stays */
    click(DH_REVIEW, 0);
    pump(500);
    CHECK(fakedock_count(A.fake_dock, "REVIEW ON") == rv_on && strstr(notice(), "at its start") && counter_said() == 1);
    /* typed: digits only, three places, kept at once; Esc puts back the one from before */
    click(DH_COUNTER, 0);
    text("2x9");
    text("37");
    CHECK(counter_said() == 293);
    int stops = fakedock_count(A.fake_dock, "STOP");
    key(SDLK_S);                                             /* a key is the field's: no STOP, no other view */
    key(SDLK_1);
    key(SDLK_RETURN);
    pump(100);
    CHECK(counter_said() == 293 && A.cur == TAB_DOCK && fakedock_count(A.fake_dock, "STOP") == stops);
    {
        record_dock_view v;
        record_dock_view_get(&A, &v);
        CHECK(v.rewind_ms == 108988 && !v.counter_big && !v.counter_fixed);
        A.ui.trace_on = 1;
        step();
        CHECK(A.ui.trace && strstr(A.ui.trace, "293") && strstr(A.ui.trace, "rewind 01:49"));
        A.ui.trace_on = 0;
    }
    click(DH_COUNTER, 0);
    text("5");
    CHECK(counter_said() == 5);
    key(SDLK_ESCAPE);
    CHECK(counter_said() == 293);
    click(DH_COUNTER, 0);
    text("761");
    click(DH_NONE_TIP, 0);                                   /* a click elsewhere keeps it */
    CHECK(counter_said() == 761);
    {   /* more than a side of this cassette (60 min) can show: no rewind by it */
        record_dock_view v;
        record_dock_view_get(&A, &v);
        CHECK(v.counter_big && v.rewind_ms == -1);
        click(DH_REVIEW, 0);
        pump(500);
        CHECK(fakedock_count(A.fake_dock, "REVIEW ON") == rv_on && strstr(notice(), "more than this cassette"));
        CHECK(counter_said() == 761);
        CHECK(record_dock_set_counter(&A, 760) == 0);
        record_dock_view_get(&A, &v);
        CHECK(!v.counter_big && v.rewind_ms == dock_rewind_ms(760));
        click(DH_CASSETTE, 0);                               /* 30 min: a side of 15 */
        record_dock_view_get(&A, &v);
        CHECK(v.counter_big);
        CHECK(record_dock_set_counter(&A, 400) == 0);
        record_dock_view_get(&A, &v);
        CHECK(!v.counter_big);
        click(DH_CASSETTE, 1);
        CHECK(record_dock_set_counter(&A, 1000) == -1 && counter_said() == 400);
        CHECK(record_dock_set_counter(&A, -1) == 0 && counter_said() == -1);
    }

    /* said: a quick click rewinds by it, once, and ends by itself */
    CHECK(record_dock_set_counter(&A, 3) == 0);              /* 1.6 s */
    int rv_off = fakedock_count(A.fake_dock, "REVIEW OFF");
    click(DH_REVIEW, 0);
    CHECK(wait_fake(NULL, 1));
    CHECK(counter_said() == -1);                             /* the tape moves: forgotten */
    CHECK(record_dock_set_counter(&A, 5) == -1);             /* and not said while it does */
    CHECK(wait_fake(NULL, 0));
    CHECK(fakedock_count(A.fake_dock, "REVIEW ON") == rv_on + 1 && fakedock_count(A.fake_dock, "REVIEW OFF") == rv_off + 1);
    CHECK(fakedock_count(A.fake_dock, "STOP") == stops);      /* no STOP: REVIEW let go */
    CHECK(record_dock_set_counter(&A, 80) == 0);             /* 30 s: STOP ends it */
    key(SDLK_W);                                             /* w: the quick click */
    CHECK(wait_fake(NULL, 1));
    CHECK(counter_said() == -1);
    click(DH_REVIEW, 0);                                     /* again while it rewinds: nothing */
    key(SDLK_S);                                             /* s: STOP on the recorder */
    CHECK(wait_fake("STOP", 0));
    CHECK(fakedock_count(A.fake_dock, "REVIEW ON") == rv_on + 2);
    /* held down: REVIEW while held, whatever the counter; it is forgotten */
    CHECK(record_dock_set_counter(&A, 80) == 0);
    mouse_on(DH_REVIEW, 0, 1);
    pump(500);                                               /* longer than a click */
    CHECK(wait_fake(NULL, 1));
    CHECK(counter_said() == -1);
    mouse_on(DH_REVIEW, 0, 0);                               /* let go: REVIEW OFF */
    CHECK(wait_fake(NULL, 0));
    /* PLAY from Tapes moves the tape too */
    CHECK(record_dock_set_counter(&A, 80) == 0);
    click(DH_PLAY, 0);
    CHECK(wait_fake("PLAY", -1));
    CHECK(counter_said() == -1);
    click(DH_STOP, 0);
    CHECK(wait_fake("STOP", 0));
    CHECK(record_dock_set_counter(&A, 80) == 0);             /* STOP does not: it stays */
    click(DH_STOP, 0);
    CHECK(counter_said() == 80);
    CHECK(record_dock_set_counter(&A, -1) == 0);

    /* REC: the first press only asks; nothing is sent */
    click(DH_REC, 0);
    pump(300);
    CHECK(!fakedock_saw_rec(A.fake_dock));
    fake_state(name, sizeof name, &rv);
    CHECK(!strcmp(name, "STOP"));
    step();
    CHECK(has_hit(DH_REC, 0));                               /* it asks beside the keys and stays a key */
    click(DH_STOP, 0);                                       /* anything else takes the question back */
    click(DH_REC, 0);
    pump(300);
    CHECK(!fakedock_saw_rec(A.fake_dock));                   /* asks again every time */
    click(DH_REC, 0);                                        /* the second press confirms */
    pump(300);
    CHECK(fakedock_saw_rec(A.fake_dock));
    fake_state(name, sizeof name, &rv);
    CHECK(!strcmp(name, "REC"));
    click(DH_REC, 0);                                        /* and once sent it asks again */
    pump(200);
    CHECK(fakedock_count(A.fake_dock, "REC") == 1);
    click(DH_STOP, 0);
    pump(300);

    /* the ticks: remembered per tape in the library; Record and Dock say the same */
    key(SDLK_2);
    click(RH_TAPE, 0);                                       /* Alpha */
    pump(50);
    CHECK(A.cur == TAB_RECORD);
    key(SDLK_4);
    click(DH_REMOTE, 1);
    click(DH_SPEED, 0);
    click(DH_AUTOREV, 0);
    FILE *f = fopen(ROOT "/dock.txt", "r");
    CHECK(f != NULL);
    char line[200] = "";
    if (f) {
        while (fgets(line, sizeof line, f) && line[0] == '#') {}
        fclose(f);
    }
    char want[64];
    snprintf(want, sizeof want, "tape %lld 1 24 1", (long long)t1);
    CHECK(!strncmp(line, want, strlen(want)));
    CHECK(record_dock_checks(&A) == 7);
    click(DH_SPEED, 1);                                      /* choosing the speed says what the switch is at: 1.2 now */
    CHECK(record_dock_checks(&A) == 7 && A.set.rec_slow == 1);
    key(SDLK_2);
    click(RH_SPEED, 0);                                      /* the same switch on Record */
    CHECK(record_dock_checks(&A) == 7 && A.set.rec_slow == 0);
    key(SDLK_4);
    record_dock_action(&A, "check1");                        /* the speed not said */
    CHECK(record_dock_checks(&A) == 5);
    CHECK(record_dock_action(&A, "copy") == -1);             /* not all set: no copy */
    click(DH_SPEED, 0);
    CHECK(record_dock_checks(&A) == 7);
    click(DH_REMOTE, 0);                                     /* MAN: the keys of the dock do not work */
    CHECK(record_dock_checks(&A) == 6);
    CHECK(record_dock_action(&A, "copy") == -1);
    click(DH_REMOTE, 0);                                     /* it is MAN already: nothing changes */
    CHECK(record_dock_checks(&A) == 6);
    click(DH_REMOTE, 1);
    CHECK(record_dock_checks(&A) == 7);
    click(DH_CASSETTE, 2);                                   /* the cassette is the tape's, as on Record */
    pump(50);
    key(SDLK_2);
    step();
    CHECK(A.cur == TAB_RECORD);
    click(RH_CASSETTE, 1);
    click(RH_TAPE, 1);                                       /* Beta: nothing ticked there */
    step();
    CHECK(record_dock_checks(&A) == 0);
    CHECK(record_dock_action(&A, "copy") == -1);
    CHECK(record_dock_copy_state(&A) == CT_IDLE);
    click(RH_TAPE, 0);
    app_shutdown(&A);

    /* a new run keeps them */
    start_app(1440, 900, 1);
    key(SDLK_4);
    CHECK(wait_for(connected, 5000));
    record_select(&A, t1, 'A', 2.4);
    pump(100);
    CHECK(A.cur == TAB_DOCK && record_dock_checks(&A) == 7); /* kept in <library>/dock.txt */
    CHECK(A.set.rec_autostop);

    /* ---- Copy whole tape needs the recorder's counter: said, and no more than the cassette can have ---- */
    {
        record_dock_view v;
        record_dock_view_get(&A, &v);
        CHECK(v.counter == -1 && v.blocked && strstr(v.blocked, "say what the recorder's counter shows"));
        CHECK(record_dock_action(&A, "copy") == -1);
        key(SDLK_C);
        CHECK(record_dock_copy_state(&A) == CT_IDLE && strstr(notice(), "counter"));
        CHECK(record_dock_set_counter(&A, 761) == 0);        /* a side of 30 minutes ends at about 708 */
        record_dock_view_get(&A, &v);
        CHECK(v.blocked && strstr(v.blocked, "open and close"));
        CHECK(record_dock_action(&A, "copy") == -1 && record_dock_copy_state(&A) == CT_IDLE);
        CHECK(record_dock_set_counter(&A, 293) == 0);
        record_dock_view_get(&A, &v);
        CHECK(!v.blocked);
        /* another side or another tape in the recorder: the counter said is not theirs */
        record_select(&A, t1, 'A', 2.4);                     /* the same: it stays */
        CHECK(counter_said() == 293);
        record_select(&A, t1, 'B', 2.4);
        CHECK(counter_said() == -1);
        CHECK(record_dock_set_counter(&A, 293) == 0);
        key(SDLK_2);
        click(RH_SIDE, 0);
        CHECK(counter_said() == -1);
        CHECK(record_dock_set_counter(&A, 293) == 0);
        click(RH_SIDE, 0);                                   /* side A as it is: it stays */
        CHECK(counter_said() == 293);
        click(RH_TAPE, 1);                                   /* Beta */
        CHECK(counter_said() == -1);
        CHECK(record_dock_set_counter(&A, 293) == 0);
        click(RH_NEWTAPE, 0);
        CHECK(counter_said() == -1);
        key(SDLK_4);
        record_select(&A, t1, 'A', 2.4);
        pump(100);
        CHECK(record_dock_checks(&A) == 7);

        /* the copy rewinds by it and forgets it at once; the dock log says both */
        CHECK(record_dock_set_counter(&A, 80) == 0);
        click(DH_COPY, 0);
        CHECK(rewinding() && counter_said() == -1);
        CHECK(record_dock_set_counter(&A, 5) == -1 && counter_said() == -1);    /* not while the copy runs */
        CHECK(!has_hit(DH_CNT_DEC, 0) && !has_hit(DH_CNT_INC, 0) && !has_hit(DH_CNT_START, 0) && !has_hit(DH_COUNTER, 0));
        int said = 0;
        dock_get(A.dock, &st);
        for (int i = 0; i < dock_log_count(&st.log); i++) {
            const dock_log_line *e = dock_log_at(&st.log, i);
            said |= e->kind == DL_EVENT && !strcmp(e->what, "copy whole tape") && strstr(e->text, "counter 080, rewind 00:30");
        }
        CHECK(said);
        copy_cancel_now();
        CHECK(counter_said() == -1);
        record_dock_view_get(&A, &v);
        CHECK(v.blocked && strstr(v.blocked, "counter"));    /* a second copy does not rewind by it again */
        CHECK(record_dock_action(&A, "copy") == -1);

        /* at the start of the tape (000): no rewind, REVIEW is not pressed */
        int rv_on = fakedock_count(A.fake_dock, "REVIEW ON");
        click(DH_CNT_START, 0);
        CHECK(counter_said() == 0);
        click(DH_COPY, 0);
        CHECK(!rewinding() && counter_said() == -1);
        CHECK(wait_for(copying, 20000));
        CHECK(fakedock_count(A.fake_dock, "REVIEW ON") == rv_on);
        said = 0;
        dock_get(A.dock, &st);
        for (int i = 0; i < dock_log_count(&st.log); i++) {
            const dock_log_line *e = dock_log_at(&st.log, i);
            said |= e->kind == DL_EVENT && !strcmp(e->what, "copy whole tape") && strstr(e->text, "counter 000, no rewind");
        }
        CHECK(said);
        copy_cancel_now();
    }

    /* ---- Copy whole tape from the Dock view: rewind, STOP, record, PLAY, the auto-stop, STOP ---- */
    click(DH_AUTOREV, 1);                                    /* auto reverse ON: information, not a requirement */
    CHECK(record_dock_checks(&A) == (1 | 2 | 8));
    click(DH_AUTOREV, 1);                                    /* and not said again: still no obstacle */
    CHECK(record_dock_checks(&A) == (1 | 2));
    g_counter = 9;                                           /* 3.8 s: seen rewinding, however slow a frame */
    copy_click();
    CHECK(rewinding());
    CHECK(wait_for(copying, 20000));
    CHECK(A.cur == TAB_DOCK);                                /* the copy records without Record showing */
    CHECK(rstate() == REC_RECORDING || rstate() == REC_ARMED);
    feed_noise(3);
    pump(100);
    int on = log_index("REVIEW ON", 0);
    int stop1 = log_index("STOP", on);
    int play = log_index("PLAY", stop1);
    CHECK(on >= 0 && stop1 > on && play > stop1);            /* in that order */
    fake_state(name, sizeof name, &rv);
    CHECK(!strcmp(name, "PLAY") && rv == 0);
    CHECK(!fakedock_saw_rec(A.fake_dock));                   /* the copy never presses REC */
    step();
    CHECK(!has_hit(DH_REVIEW, 0) && !has_hit(DH_PLAY, 0) && !has_hit(DH_REC, 0) && has_hit(DH_STOP, 0));
    record_feed_end(&A);                                     /* 30 s of silence: Tapes stops by itself */
    CHECK(wait_for(copy_done, 10000));
    pump(300);
    int stop2 = log_index("STOP", play);
    CHECK(stop2 > play);
    fake_state(name, sizeof name, &rv);
    CHECK(!strcmp(name, "STOP"));
    CHECK(rstate() != REC_RECORDING && A.has_pending);       /* the side waits in Review */
    CHECK(!fakedock_saw_rec(A.fake_dock));                   /* not at the end either */

    /* save nothing: discard the side so the next copy can start */
    record_discard(&A);
    pump(100);
    CHECK(!A.has_pending);

    /* ---- Cancel during the rewind ---- */
    g_counter = 80;                                          /* 30 s */
    pump(100);
    copy_click();
    CHECK(wait_for(rewinding, 1000));
    CHECK(wait_fake(NULL, 1));                               /* REVIEW is held */
    click(DH_COPY, 0);                                       /* it says Cancel copy now */
    CHECK(copy_cancelled());
    CHECK(wait_fake("STOP", 0));
    CHECK(rstate() != REC_RECORDING);

    /* ---- Record's Stop during the rewind ends the copy too ---- */
    say_counter();
    key(SDLK_C);                                             /* c: Copy whole tape */
    CHECK(wait_for(rewinding, 1000));
    key(SDLK_2);
    step();
    CHECK(A.cur == TAB_RECORD && has_hit(RH_REC_STOP, 0) && !has_hit(RH_REC_START, 0));
    click(RH_REC_STOP, 0);
    CHECK(copy_cancelled());
    CHECK(wait_fake("STOP", 0));
    key(SDLK_4);

    /* ---- Cancel while copying: the side is kept ---- */
    g_counter = 2;
    copy_click();
    CHECK(wait_for(copying, 20000));
    feed_noise(2);
    click(DH_STOP, 0);                                       /* STOP on the keys is the cancel */
    pump(300);
    CHECK(record_dock_copy_state(&A) == CT_CANCELLED);
    fake_state(name, sizeof name, &rv);
    CHECK(!strcmp(name, "STOP"));
    CHECK(rstate() != REC_RECORDING && A.has_pending);
    CHECK(!fakedock_saw_rec(A.fake_dock));
    drop_pending();
    key(SDLK_4);

    /* ---- Record's Stop (S) while copying: the recorder stops, the side is kept ---- */
    copy_click();
    CHECK(wait_for(copying, 20000));
    feed_noise(2);
    key(SDLK_2);                                             /* while recording: from Dock to Record */
    CHECK(A.cur == TAB_RECORD);
    key(SDLK_S);
    pump(300);
    CHECK(record_dock_copy_state(&A) == CT_CANCELLED);
    fake_state(name, sizeof name, &rv);
    CHECK(!strcmp(name, "STOP"));
    CHECK(rstate() != REC_RECORDING && A.has_pending);
    drop_pending();
    key(SDLK_4);

    /* ---- the copy goes on in another view ---- */
    g_counter = 9;                                           /* still rewinding (not recording) when the view changes */
    int stops_before = fakedock_count(A.fake_dock, "STOP");
    copy_click();
    CHECK(rewinding());
    key(SDLK_1);                                             /* to the Library: nothing waits for the Dock view */
    CHECK(A.cur == TAB_LIBRARY);
    CHECK(wait_for(copying, 20000));                          /* rewind over, recording started, PLAY acknowledged */
    CHECK(A.cur == TAB_LIBRARY && rstate() == REC_RECORDING);
    CHECK(fakedock_count(A.fake_dock, "PLAY") >= 1);
    feed_noise(2);
    record_feed_end(&A);                                     /* the silence ends the side: STOP follows */
    CHECK(wait_for(copy_done, 10000));
    pump(300);
    fake_state(name, sizeof name, &rv);
    CHECK(!strcmp(name, "STOP") && fakedock_count(A.fake_dock, "STOP") > stops_before + 1);
    CHECK(A.has_pending && rstate() != REC_RECORDING);
    CHECK(!fakedock_saw_rec(A.fake_dock));
    drop_pending();
    key(SDLK_4);

    /* ---- a PLAY the dock refuses ends the copy; the silent recording is not kept ---- */
    pump(100);
    fakedock_set_fail(A.fake_dock, "PLAY");
    copy_click();
    CHECK(wait_for(copy_failed, 20000));
    CHECK(wait_fake("STOP", -1));
    CHECK(rstate() != REC_RECORDING && !A.has_pending);      /* nothing pretends to be a side */
    CHECK(strstr(app_notice_text(&A) ? app_notice_text(&A) : "", "stopped") != NULL);
    dock_get(A.dock, &st);
    CHECK(st.last_error[0] != 0);                            /* the Dock panel's Last error */
    /* the copy's STOP was obeyed: a later command that fails is not said to be STOP's */
    click(DH_PLAY, 0);                                       /* PLAY still refused */
    long play_t = st.issued_seq + 1;
    for (Uint64 end = SDL_GetTicks() + 5000; SDL_GetTicks() < end;) {
        dock_get(A.dock, &st);
        if (st.done_seq >= play_t) break;
        app_step(&A, 10);
    }
    pump(200);
    dock_get(A.dock, &st);
    CHECK(st.failed_seq >= play_t && st.stop_failed_seq < play_t);
    CHECK(!strstr(app_notice_text(&A) ? app_notice_text(&A) : "", "did not confirm STOP"));
    fakedock_set_fail(A.fake_dock, NULL);

    /* ---- on a new tape: a refused PLAY takes the tape back, and what was set on the switches stays
     * for the next copy; cancelled before anything was recorded, it says so ---- */
    {
        key(SDLK_2);
        step();
        click(RH_NEWTAPE, 0);
        key(SDLK_4);
        step();
        click(DH_REMOTE, 1);
        click(DH_SPEED, 0);
        CHECK(record_dock_checks(&A) == 3);
        int nt = tape_count();
        fakedock_set_fail(A.fake_dock, "PLAY");
        copy_click();
        CHECK(wait_for(copy_failed, 20000));
        CHECK(wait_fake("STOP", -1));
        pump(100);
        CHECK(tape_count() == nt && !A.has_pending);         /* the tape made for it went again */
        CHECK(record_dock_checks(&A) == 3);                  /* the switches did not */
        fakedock_set_fail(A.fake_dock, NULL);
        g_counter = 80;
        copy_click();
        CHECK(wait_for(rewinding, 1000));
        click(DH_COPY, 0);                                   /* Cancel copy */
        CHECK(copy_cancelled());
        record_dock_view v;
        record_dock_view_get(&A, &v);
        CHECK(strstr(v.line, "nothing was copied") && !strstr(v.line, "kept"));
        CHECK(record_dock_checks(&A) == 3 && tape_count() == nt);
        CHECK(wait_fake("STOP", 0));
        record_select(&A, t1, 'A', 2.4);
        pump(100);
    }

    /* ---- nothing heard after PLAY (no cassette, a flat battery, a loose cable): the copy stops ---- */
    g_counter = 2;
    record_dock_copy_limits(&A, 2000, 0);                    /* 2 s instead of 30 s */
    int stops0 = fakedock_count(A.fake_dock, "STOP");
    copy_click();
    CHECK(wait_for(copying, 20000));
    feed_noise_db(1, -60);                                   /* hiss only, under the sound threshold */
    CHECK(wait_for(copy_failed, 10000));
    CHECK(strstr(record_dock_copy_why(&A), "nothing was heard for 2 s after PLAY") &&
          strstr(record_dock_copy_why(&A), "battery"));
    CHECK(strstr(app_notice_text(&A) ? app_notice_text(&A) : "", "Copy whole tape stopped: nothing was heard") != NULL);
    CHECK(wait_fake("STOP", 0) && fakedock_count(A.fake_dock, "STOP") > stops0);
    CHECK(rstate() != REC_RECORDING && rstate() != REC_ARMED);
    if (A.has_pending) drop_pending();                       /* what was recorded (hiss) went to Review */
    key(SDLK_4);

    /* sound in time: it goes on */
    copy_click();
    CHECK(wait_for(copying, 20000));
    feed_noise(1);
    pump(2500);
    CHECK(copying());
    /* a copy is not paused (the recorder would play on, unrecorded): Space says so, on Dock and on Record */
    key(SDLK_SPACE);
    CHECK(rstate() == REC_RECORDING && copying());
    CHECK(strstr(app_notice_text(&A) ? app_notice_text(&A) : "", "cannot pause") != NULL);
    key(SDLK_2);
    key(SDLK_SPACE);
    CHECK(rstate() == REC_RECORDING && copying());
    key(SDLK_4);

    /* ---- the side's length and a margin went by without the auto-stop: the copy stops, the side is kept ---- */
    copy_cancel_now();
    record_dock_copy_limits(&A, 0, 3000);                    /* 3 s instead of the side and a margin */
    copy_click();
    CHECK(wait_for(copying, 20000));
    feed_noise(1);                                           /* sound, and no silence after it */
    CHECK(wait_for(copy_failed, 10000));
    CHECK(strstr(record_dock_copy_why(&A), "0:03 went by") && strstr(record_dock_copy_why(&A), "kept"));
    CHECK(wait_fake("STOP", 0));
    CHECK(rstate() != REC_RECORDING && A.has_pending);       /* kept for Review */
    CHECK(!fakedock_saw_rec(A.fake_dock));
    drop_pending();
    record_dock_copy_limits(&A, 0, 0);

    /* ---- auto reverse: side A, the silence of the turn, then side B in a file of its own, with no key
     * pressed; both wait in Review, A first, each filed as its side ---- */
    key(SDLK_4);
    record_select(&A, t1, 'A', 2.4);
    pump(100);
    record_dock_switch(&A, RSW_AUTOREV, 1);                  /* on */
    CHECK(record_dock_checks(&A) == (1 | 2 | 8));
    record_dock_copy_turn(&A, 2000);                         /* side A counts as long enough after 2 s */
    g_counter = 2;
    {
        int plays = fakedock_count(A.fake_dock, "PLAY"), stops = fakedock_count(A.fake_dock, "STOP");
        copy_click();
        CHECK(wait_for(copying, 20000));
        feed_noise(3);                                       /* side A */
        feed_noise_db(1, -90);                               /* a short pause on side A is not the turn */
        pump(100);
        CHECK(copying() && rstate() == REC_RECORDING && !lib_pending_has_next(A.lib));
        feed_noise(1);
        feed_noise_db(5, -90);                               /* the turn: the end of side A, the start of B */
        pump(300);
        CHECK(copying() && A.has_pending && A.pending.side == 'A' && A.pending.tape_id == t1);
        CHECK(lib_pending_has_next(A.lib) && rstate() == REC_ARMED);    /* side B waits for its sound */
        CHECK(strstr(app_notice_text(&A) ? app_notice_text(&A) : "", "side B follows") != NULL);
        char path_a[600];
        snprintf(path_a, sizeof path_a, "%s", A.pending.path ? A.pending.path : "");
        CHECK(strstr(path_a, "side-A-") != NULL);
        fake_state(name, sizeof name, &rv);
        CHECK(!strcmp(name, "PLAY") && fakedock_count(A.fake_dock, "PLAY") == plays + 1 &&
              fakedock_count(A.fake_dock, "STOP") == stops + 1);    /* no key at the turn: STOP only before PLAY */
        feed_noise(3);                                       /* side B */
        pump(100);
        CHECK(rstate() == REC_RECORDING && copying());
        record_feed_end(&A);                                 /* 30 s of silence: the end of side B */
        CHECK(wait_for(copy_done, 10000));
        CHECK(wait_fake("STOP", 0));
        pump(100);
        CHECK(strstr(app_notice_text(&A) ? app_notice_text(&A) : "", "sides A and B are done") != NULL);
        CHECK(A.has_pending && A.pending.side == 'A' && !strcmp(A.pending.path, path_a) && lib_pending_has_next(A.lib));
        char abs_a[1200], abs_b[1200];
        float *x;
        int64_t fa = -1, fb = -1;
        int sr;
        app_path(&A, path_a, abs_a, sizeof abs_a);
        if (wav_read(abs_a, &x, &fa, &sr) == TC_OK) free(x);
        CHECK(fa >= 7 * REC_RATE && fa <= 10 * REC_RATE);   /* 3 + 1 + 1 s and the silence up to the turn */
        /* side A saved or discarded: side B is next in Review, filed as side B of the same tape */
        lib_pending_clear(A.lib);
        app_pending_reload(&A);
        CHECK(A.has_pending && A.pending.side == 'B' && A.pending.tape_id == t1 && !lib_pending_has_next(A.lib));
        CHECK(A.pending.path && strstr(A.pending.path, "side-B-") && strcmp(A.pending.path, path_a) != 0);
        app_path(&A, A.pending.path ? A.pending.path : "", abs_b, sizeof abs_b);
        if (wav_read(abs_b, &x, &fb, &sr) == TC_OK) free(x);
        CHECK(fb >= 5 * REC_RATE && fb <= 6 * REC_RATE);    /* half a second before the sound, 3 s, the 2 s kept */
        SDL_RemovePath(abs_a);
        drop_pending();
        CHECK(!A.has_pending);
    }

    /* stopped before the turn: only side A */
    key(SDLK_4);
    CHECK(record_dock_copy_state(&A) == CT_DONE);
    record_select(&A, t1, 'A', 2.4);                         /* Record was left on side B */
    pump(100);
    record_dock_copy_turn(&A, 60000);
    copy_click();
    CHECK(wait_for(copying, 20000));
    feed_noise(2);
    feed_noise_db(5, -90);                                   /* too early on side A to be the turn */
    pump(100);
    CHECK(copying() && rstate() == REC_RECORDING && !lib_pending_has_next(A.lib));
    record_dock_action(&A, "cancel");
    CHECK(copy_cancelled() && wait_fake("STOP", 0));
    pump(100);
    CHECK(A.has_pending && A.pending.side == 'A' && !lib_pending_has_next(A.lib));
    drop_pending();

    /* nothing on side B after the turn: the copy is done, side A is kept, no empty side B */
    key(SDLK_4);
    record_select(&A, t1, 'A', 2.4);
    pump(100);
    record_dock_copy_turn(&A, 2000);
    record_dock_copy_limits(&A, 3000, 0);                    /* 3 s instead of 2 min */
    copy_click();
    CHECK(wait_for(copying, 20000));
    feed_noise(3);
    feed_noise_db(5, -90);
    pump(100);
    CHECK(copying() && lib_pending_has_next(A.lib) && rstate() == REC_ARMED);
    CHECK(wait_for(copy_done, 10000));
    CHECK(wait_fake("STOP", 0));
    pump(100);
    CHECK(strstr(record_dock_copy_why(&A), "nothing was heard on side B") != NULL);
    CHECK(strstr(app_notice_text(&A) ? app_notice_text(&A) : "", "side A is done and waits in Review") != NULL);
    CHECK(A.has_pending && A.pending.side == 'A' && !lib_pending_has_next(A.lib));
    CHECK(rstate() != REC_ARMED && rstate() != REC_RECORDING);
    drop_pending();
    record_dock_copy_limits(&A, 0, 0);
    record_dock_copy_turn(&A, 0);
    record_dock_switch(&A, RSW_AUTOREV, 1);                  /* on again: not said */
    CHECK(record_dock_checks(&A) == (1 | 2));

    /* ---- the length limit: a cassette that was not said counts as an MC-90, auto reverse not said as on ---- */
    key(SDLK_4);
    record_select(&A, t1, 'A', 2.4);                         /* stored MC-60, never picked on the switch */
    pump(100);
    g_counter = 80;                                          /* still rewinding when it is cancelled */
    CHECK(record_dock_checks(&A) == (1 | 2));
    copy_click();
    CHECK(rewinding());
    CHECK(record_dock_copy_max_ms(&A) == (2700 + 270) * 1000LL);    /* a side of 45 min, and 10 % (B: the same, anew) */
    copy_cancel_now();
    record_dock_switch(&A, RSW_AUTOREV, 0);                  /* said to be off: one side */
    CHECK(record_dock_checks(&A) == (1 | 2 | 4));
    copy_click();
    CHECK(rewinding());
    CHECK(record_dock_copy_max_ms(&A) == (2700 + 270) * 1000LL);
    copy_cancel_now();
    record_dock_switch(&A, RSW_CASSETTE, 1);                 /* MC-60 picked: its own length */
    copy_click();
    CHECK(rewinding());
    CHECK(record_dock_copy_max_ms(&A) == (1800 + 180) * 1000LL);
    copy_cancel_now();
    record_dock_switch(&A, RSW_AUTOREV, 0);                  /* off again: not said, both sides */
    CHECK(record_dock_checks(&A) == (1 | 2));
    copy_click();
    CHECK(rewinding());
    CHECK(record_dock_copy_max_ms(&A) == (1800 + 180) * 1000LL);       /* each side its own */
    copy_cancel_now();
    /* Preferences, Dock: the margin as set (20 %, at least 5 min), and the time without sound */
    A.set.dock_margin_pct = 20;
    A.set.dock_margin_min_s = 300;
    A.set.dock_hear_s = 30;
    copy_click();
    CHECK(rewinding());
    CHECK(record_dock_copy_max_ms(&A) == (1800 + 360) * 1000LL);      /* one side and 20 % */
    copy_cancel_now();
    A.set.dock_margin_pct = 0;                               /* none: the 5 min still */
    copy_click();
    CHECK(rewinding());
    CHECK(record_dock_copy_max_ms(&A) == (1800 + 300) * 1000LL);
    copy_cancel_now();
    A.set.dock_margin_pct = 10;
    A.set.dock_margin_min_s = 120;
    A.set.dock_hear_s = 120;

    /* ---- a noise before PLAY (the rewind, a key) is not the tape playing ---- */
    record_dock_copy_limits(&A, 4000, 0);
    g_counter = 7;                                           /* 3.1 s */
    copy_click();
    CHECK(rewinding());
    key(SDLK_2);                                             /* Record shows: the input is open while it rewinds */
    CHECK(A.cur == TAB_RECORD && rewinding());
    feed_noise_db(1, -20);                                   /* loud, while it rewinds */
    feed_noise_db(0.5, -70);                                 /* then quiet: the peak hold still has the noise */
    {
        rec_status rst;
        recorder_status(A.rec, &rst);
        CHECK(rewinding() && rst.hold_db > REC_SOUND_DB && rst.level_db < REC_SOUND_DB);
    }
    CHECK(wait_for(copying, 20000));
    feed_noise_db(2.5, -70);                                 /* nothing but hiss after PLAY */
    CHECK(wait_for(copy_failed, 10000));
    CHECK(strstr(record_dock_copy_why(&A), "nothing was heard for 4 s after PLAY") != NULL);
    CHECK(wait_fake("STOP", 0));
    pump(100);
    if (A.has_pending) drop_pending();
    record_dock_copy_limits(&A, 0, 0);
    key(SDLK_4);

    /* ---- a STOP clicked by hand that the dock does not obey is said, in red ---- */
    click(DH_PLAY, 0);
    CHECK(wait_fake("PLAY", -1));
    fakedock_set_fail(A.fake_dock, "STOP");
    dock_get(A.dock, &st);
    long stop_t = st.issued_seq + 1;
    click(DH_STOP, 0);
    for (Uint64 end = SDL_GetTicks() + 6000; SDL_GetTicks() < end;) {
        dock_get(A.dock, &st);
        if (st.done_seq >= stop_t) break;
        app_step(&A, 10);
    }
    pump(200);
    dock_get(A.dock, &st);
    CHECK(st.stop_failed_seq == stop_t);
    CHECK(strstr(app_notice_text(&A) ? app_notice_text(&A) : "", "did not confirm STOP") != NULL);
    fakedock_set_fail(A.fake_dock, NULL);
    click(DH_STOP, 0);
    CHECK(wait_fake("STOP", 0));

    /* ---- Auto control: Record presses PLAY on the recorder, the end of the recording STOP ---- */
    {
        if (A.has_pending) drop_pending();
        key(SDLK_2);
        pump(100);
        int plays = fakedock_count(A.fake_dock, "PLAY"), stops = fakedock_count(A.fake_dock, "STOP");
        int recs = fakedock_count(A.fake_dock, "REC");
        /* off (as it starts): no key is pressed */
        CHECK(!A.set.dock_autoctl && has_hit(RH_AUTOCTL, 0));
        click(RH_REC_START, 0);
        CHECK(rstate() == REC_RECORDING || rstate() == REC_ARMED);
        feed_noise(1);
        pump(300);
        click(RH_REC_STOP, 0);
        pump(300);
        CHECK(fakedock_count(A.fake_dock, "PLAY") == plays && fakedock_count(A.fake_dock, "STOP") == stops);
        CHECK(A.has_pending);
        drop_pending();
        /* on: PLAY once the recording runs, STOP with Stop (S) */
        click(RH_AUTOCTL, 0);
        CHECK(A.set.dock_autoctl == 1);
        click(RH_REC_START, 0);
        CHECK(rstate() == REC_RECORDING || rstate() == REC_ARMED);
        CHECK(wait_fake("PLAY", 0) && fakedock_count(A.fake_dock, "PLAY") == plays + 1);
        feed_noise(1);
        pump(200);
        CHECK(!strstr(notice(), "did not confirm PLAY"));
        click(RH_REC_STOP, 0);
        CHECK(wait_fake("STOP", 0) && fakedock_count(A.fake_dock, "STOP") == stops + 1);
        CHECK(rstate() != REC_RECORDING && A.has_pending && A.cur == TAB_REVIEW);
        drop_pending();
        /* a pause stops the tape, and pauses once it stands still; going on presses PLAY again */
        key(SDLK_R);
        CHECK(wait_fake("PLAY", 0));
        feed_noise(1);
        plays = fakedock_count(A.fake_dock, "PLAY");
        stops = fakedock_count(A.fake_dock, "STOP");
        key(SDLK_SPACE);
        CHECK(wait_for(is_paused, 3000) && wait_fake("STOP", 0));
        CHECK(fakedock_count(A.fake_dock, "STOP") == stops + 1 && fakedock_count(A.fake_dock, "PLAY") == plays);
        pump(500);
        CHECK(rstate() == REC_PAUSED);
        key(SDLK_SPACE);
        CHECK(rstate() == REC_RECORDING);
        CHECK(wait_fake("PLAY", 0) && fakedock_count(A.fake_dock, "PLAY") == plays + 1);
        feed_noise(1);
        pump(500);
        CHECK(rstate() == REC_RECORDING);
        /* Stop while the pause is still on its way: it ends, and nothing pauses later */
        key(SDLK_SPACE);
        key(SDLK_S);
        CHECK(wait_fake("STOP", 0) && rstate() != REC_RECORDING && A.has_pending);
        pump(500);
        CHECK(rstate() != REC_PAUSED);
        drop_pending();
        /* the auto-stop at the end of the side presses STOP too */
        key(SDLK_R);
        CHECK(wait_fake("PLAY", 0));
        feed_noise(2);
        record_feed_end(&A);
        CHECK(wait_fake("STOP", 0));
        CHECK(rstate() != REC_RECORDING && A.has_pending);
        drop_pending();
        /* Stop straight after Record: the recorder ends on STOP, and nothing is said to have failed */
        key(SDLK_R);
        key(SDLK_S);
        pump(500);
        CHECK(wait_fake("STOP", 0) && !strstr(notice(), "did not confirm PLAY"));
        CHECK(rstate() != REC_RECORDING && rstate() != REC_ARMED);
        if (A.has_pending) drop_pending();
        /* a PLAY the dock does not press: said, and the recording goes on */
        key(SDLK_2);
        pump(100);
        fakedock_set_fail(A.fake_dock, "PLAY");
        key(SDLK_R);
        for (Uint64 end = SDL_GetTicks() + 6000; SDL_GetTicks() < end && !strstr(notice(), "did not confirm PLAY");)
            app_step(&A, 10);
        CHECK(strstr(notice(), "did not confirm PLAY") != NULL);
        CHECK(rstate() == REC_RECORDING || rstate() == REC_ARMED);
        fakedock_set_fail(A.fake_dock, NULL);
        feed_noise(1);
        key(SDLK_S);
        pump(300);
        if (A.has_pending) drop_pending();
        /* Copy whole tape presses its own keys: PLAY once */
        record_select(&A, t1, 'B', 2.4);
        key(SDLK_4);
        pump(100);
        g_counter = 2;
        plays = fakedock_count(A.fake_dock, "PLAY");
        copy_click();
        CHECK(wait_for(copying, 20000));
        pump(300);
        CHECK(fakedock_count(A.fake_dock, "PLAY") == plays + 1);
        copy_cancel_now();
        CHECK(fakedock_count(A.fake_dock, "REC") == recs);   /* never REC */
        key(SDLK_2);
        pump(100);
        click(RH_AUTOCTL, 0);
        CHECK(!A.set.dock_autoctl);
    }
    app_shutdown(&A);

    /* ---- sizes: everything lays out at 1100 x 700, 800 x 940 and 640 x 480 ---- */
    int sizes[3][2] = { { 1100, 700 }, { 800, 940 }, { 640, 480 } };
    for (int k = 0; k < 3; k++) {
        rm_tree(ROOT "/settings.txt");
        start_app(sizes[k][0], sizes[k][1], 1);
        key(SDLK_4);
        CHECK(wait_for(connected, 5000));
        pump(100);
        if (sizes[k][1] >= 700) {
            check_dock(1);                                   /* with a dock all of it fits */
            CHECK(!lay_tabbed(&A.set.layout[LAY_DOCK], 0));
            /* and Copy to tape: over the log, alone where the log gives way, or a tab beside it */
            if (!has_hit(DH_TT_GO, 0) && lay_tabbed(&A.set.layout[LAY_DOCK], 3)) {
                lay_select(&A.lay, &A.set.layout[LAY_DOCK], 3, 0);
                step();
                check_dock(1);
            }
            CHECK(has_hit(DH_TT_GO, 0) && has_hit(DH_TT_LIBRARY, 0) && has_hit(DH_TT_LEVEL_INC, 0));
        } else {
            check_dock_tabs();                               /* 640 x 480: tabs, every control on one of them */
        }
        key(SDLK_2);
        step();
        if (sizes[k][0] >= 1100) check_record(1);
        app_shutdown(&A);
        start_app(sizes[k][0], sizes[k][1], 0);              /* and without a dock */
        key(SDLK_4);
        step();
        if (sizes[k][1] >= 700) {
            check_dock(0);
        } else {                                             /* too short without one: Dock first, with its keys */
            CHECK(lay_tabbed(&A.set.layout[LAY_DOCK], 0) && has_hit(DH_SCAN, 0) && !has_hit(DH_CNT_DEC, 0));
            for (int i = 0; i < A.ui.n_hits; i++) {
                const ui_hitbox *h = &A.ui.hits[i];
                CHECK(h->x >= 0 && h->y >= 0 && h->x + h->w <= A.lw + 0.5f && h->y + h->h <= A.lh + 0.5f);
            }
        }
        app_shutdown(&A);
    }

    /* ---- a long name in Cyrillic: shortened with an ellipsis where it does not fit, never cut inside a letter ---- */
    {
        lib *l2;
        int64_t t3;
        CHECK(lib_open(ROOT, &l2) == TC_OK);
        CHECK(lib_tape_create(l2, "\xD0\x9A\xD0\xB0\xD1\x81\xD1\x81\xD0\xB5\xD1\x82\xD0\xB0 \xD0\xB1\xD0\xB0\xD0\xB1\xD1\x83\xD1\x88"
                                  "\xD0\xBA\xD0\xB8: \xD0\xBB\xD0\xB5\xD1\x82\xD0\xBE \xD0\xB4\xD0\xB5\xD0\xB2\xD1\x8F\xD0\xBD"
                                  "\xD0\xBE\xD1\x81\xD1\x82\xD0\xBE \xD1\x87\xD0\xB5\xD1\x82\xD0\xB2\xD1\x91\xD1\x80\xD1\x82"
                                  "\xD0\xBE\xD0\xB3\xD0\xBE", "MC-60", &t3) == TC_OK);    /* "Кассета бабушки: лето девяносто четвёртого" */
        lib_close(l2);
        for (int k = 0; k < 2; k++) {
            start_app(k ? 1100 : 1440, k ? 700 : 900, 1);
            key(SDLK_4);
            CHECK(wait_for(connected, 5000));
            record_select(&A, t3, 'A', 2.4);
            key(SDLK_2);
            pump(100);
            for (int view = 0; view < 2; view++) {
                key(view ? SDLK_4 : SDLK_2);
                pump(50);
                A.ui.trace_on = 1;
                step();
                CHECK(A.ui.trace && trace_utf8_ok(A.ui.trace));
                CHECK(A.ui.trace && strstr(A.ui.trace, "\xD0\x9A\xD0\xB0\xD1\x81\xD1\x81\xD0\xB5\xD1\x82\xD0\xB0") != NULL);
                A.ui.trace_on = 0;
            }
            dock_status ds;                                  /* and in the dock log */
            dock_get(A.dock, &ds);
            for (int i = 0; i < dock_log_count(&ds.log); i++) CHECK(trace_utf8_ok(dock_log_at(&ds.log, i)->text));
            app_shutdown(&A);
        }
    }

    rm_tree(ROOT);
    testdir_leave();
    TEST_DONE();
}
