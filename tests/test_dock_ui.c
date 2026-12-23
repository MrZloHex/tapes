/* The Dock view, driven headless through the UI with a fake dock (a
 * pseudo-terminal that answers the protocol): greyed keys without a dock and
 * Record as it was, the keys with one (REVIEW held and clicked, REC asking
 * twice), the dock's level asked for only while the view shows, the switches
 * per tape (kept in the library, the same on Record), Copy whole tape from the
 * rewind to the auto-stop (never REC), cancelling it from the Dock view and
 * from Record's Stop, a copy going on in another view, and the sizes. */
#include <stdlib.h>
#include <string.h>

#include <SDL3/SDL.h>

#include "app.h"
#include "common.h"
#include "dock_screen.h"
#include "record_screen.h"
#include "testutil.h"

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

static int click(int id, int arg)
{
    for (int i = A.ui.n_hits - 1; i >= 0; i--) {
        const ui_hitbox *h = &A.ui.hits[i];
        if (h->id != id || h->arg != arg) continue;
        SDL_Event e;
        SDL_zero(e);
        e.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
        e.button.button = SDL_BUTTON_LEFT;
        e.button.down = true;
        e.button.clicks = 1;
        e.button.x = win_px(h->x + h->w / 2);
        e.button.y = win_px(h->y + h->h / 2);
        push(&e);
        e.type = SDL_EVENT_MOUSE_BUTTON_UP;
        e.button.down = false;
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

static int wait_for(int (*cond)(void), int ms)
{
    Uint64 end = SDL_GetTicks() + (Uint64)ms;
    while (SDL_GetTicks() < end) {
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
    CHECK(has_hit(RH_GO_DOCK, 0) == dock);
    for (int i = 0; i < A.ui.n_hits; i++) {
        const ui_hitbox *h = &A.ui.hits[i];
        CHECK(h->id < DH_REVIEW || h->id > DH_NONE_TIP);     /* nothing of the Dock view */
        CHECK(h->x >= -0.5f && h->y >= -0.5f && h->x + h->w <= A.lw + 0.5f && h->y + h->h <= A.lh + 0.5f);
    }
}

/* A window too short for the Dock view: its rows are tabs (Dock first), and every control is on one of
 * them, inside the window. */
static void check_dock_tabs(void)
{
    CHECK(A.cur == TAB_DOCK && lay_tabbed(&A.set.layout[LAY_DOCK], 0));
    int keys = 0, copy = 0, rew = 0, sw = 0, log = 0;
    for (int t = 0; t < 3; t++) {
        lay_select(&A.lay, &A.set.layout[LAY_DOCK], 0, t);
        step();
        keys |= has_hit(DH_REVIEW, 0) && has_hit(DH_PLAY, 0) && has_hit(DH_STOP, 0) && has_hit(DH_REC, 0);
        copy |= has_hit(DH_COPY, 0);
        rew |= has_hit(DH_REW_DEC, 0) && has_hit(DH_REW_INC, 0) && has_hit(DH_REW_AUTO, 0);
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

/* The Dock view's controls: the keys and Copy whole tape only with a dock (greyed without), the rewind
 * time, the switches and Search always; nothing clickable outside the window. */
static void check_dock(int dock)
{
    CHECK(A.cur == TAB_DOCK);
    CHECK(has_hit(DH_REVIEW, 0) == dock && has_hit(DH_PLAY, 0) == dock && has_hit(DH_STOP, 0) == dock);
    CHECK(has_hit(DH_REC, 0) == dock && has_hit(DH_COPY, 0) == dock);
    CHECK(has_hit(DH_REW_DEC, 0) && has_hit(DH_REW_INC, 0) && has_hit(DH_REW_AUTO, 0));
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

static rec_state rstate(void)
{
    rec_status st;
    recorder_status(A.rec, &st);
    return st.state;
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

static void feed_noise(double secs)
{
    int64_t n = (int64_t)(secs * REC_RATE);
    float *x = calloc((size_t)n, sizeof *x);
    add_noise(x, 0, n, -40);
    for (int64_t at = 0; at < n; at += 4800) {
        recorder_feed(A.rec, x + at, n - at < 4800 ? n - at : 4800);
        while (recorder_backlog(A.rec) > 10 * REC_RATE) SDL_Delay(1);
    }
    free(x);
    step();
}

int main(void)
{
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
    CHECK(!st.connected && strstr(st.searched, "Tapes") != NULL);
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
    levels = fakedock_count(A.fake_dock, "LEVEL?");
    pump(1000);
    int more = fakedock_count(A.fake_dock, "LEVEL?") - levels;
    CHECK(more >= 2 && more <= 6);
    dock_get(A.dock, &st);
    CHECK(st.has_level && st.level_db < -5 && st.level_db > -30 && !st.error[0]);

    /* PLAY, STOP and REVIEW reach the dock */
    char name[8];
    int rv;
    click(DH_PLAY, 0);
    pump(300);
    fake_state(name, sizeof name, &rv);
    CHECK(!strcmp(name, "PLAY"));
    click(DH_STOP, 0);
    pump(300);
    fake_state(name, sizeof name, &rv);
    CHECK(!strcmp(name, "STOP"));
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
    click(DH_REVIEW, 0);                                     /* a quick click: REVIEW for the rewind time */
    pump(300);
    fake_state(name, sizeof name, &rv);
    CHECK(rv == 1);
    click(DH_STOP, 0);
    pump(300);
    fake_state(name, sizeof name, &rv);
    CHECK(rv == 0 && !strcmp(name, "STOP"));
    mouse_on(DH_REVIEW, 0, 1);                               /* held down: REVIEW while held */
    pump(500);
    fake_state(name, sizeof name, &rv);
    CHECK(rv == 1);
    mouse_on(DH_REVIEW, 0, 0);                               /* let go after the click time: REVIEW OFF */
    pump(300);
    fake_state(name, sizeof name, &rv);
    CHECK(rv == 0);
    key(SDLK_W);                                             /* w: the quick click */
    pump(300);
    fake_state(name, sizeof name, &rv);
    CHECK(rv == 1);
    key(SDLK_S);                                             /* s: STOP on the recorder */
    pump(300);
    fake_state(name, sizeof name, &rv);
    CHECK(rv == 0 && !strcmp(name, "STOP"));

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
    A.set.dock_rewind_s = 1;                                 /* a test does not wait for a rewind */

    /* ---- Copy whole tape from the Dock view: rewind, STOP, record, PLAY, the auto-stop, STOP ---- */
    click(DH_AUTOREV, 1);                                    /* auto reverse ON: information, not a requirement */
    CHECK(record_dock_checks(&A) == (1 | 2 | 8));
    click(DH_AUTOREV, 1);                                    /* and not said again: still no obstacle */
    CHECK(record_dock_checks(&A) == (1 | 2));
    click(DH_COPY, 0);
    CHECK(rewinding());
    CHECK(wait_for(copying, 6000));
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
    CHECK(wait_for(copy_done, 3000));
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
    A.set.dock_rewind_s = 30;
    pump(100);
    click(DH_COPY, 0);
    CHECK(wait_for(rewinding, 1000));
    pump(300);
    fake_state(name, sizeof name, &rv);
    CHECK(rv == 1);                                          /* REVIEW is held */
    click(DH_COPY, 0);                                       /* it says Cancel copy now */
    CHECK(copy_cancelled());
    pump(300);
    fake_state(name, sizeof name, &rv);
    CHECK(rv == 0 && !strcmp(name, "STOP"));
    CHECK(rstate() != REC_RECORDING);

    /* ---- Record's Stop during the rewind ends the copy too ---- */
    key(SDLK_C);                                             /* c: Copy whole tape */
    CHECK(wait_for(rewinding, 1000));
    key(SDLK_2);
    step();
    CHECK(A.cur == TAB_RECORD && has_hit(RH_REC_STOP, 0) && !has_hit(RH_REC_START, 0));
    click(RH_REC_STOP, 0);
    CHECK(copy_cancelled());
    pump(300);
    fake_state(name, sizeof name, &rv);
    CHECK(rv == 0 && !strcmp(name, "STOP"));
    key(SDLK_4);

    /* ---- Cancel while copying: the side is kept ---- */
    A.set.dock_rewind_s = 1;
    click(DH_COPY, 0);
    CHECK(wait_for(copying, 6000));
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
    click(DH_COPY, 0);
    CHECK(wait_for(copying, 6000));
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
    A.set.dock_rewind_s = 1;
    int stops_before = fakedock_count(A.fake_dock, "STOP");
    click(DH_COPY, 0);
    CHECK(rewinding());
    key(SDLK_1);                                             /* to the Library: nothing waits for the Dock view */
    CHECK(A.cur == TAB_LIBRARY);
    CHECK(wait_for(copying, 8000));                          /* rewind over, recording started, PLAY acknowledged */
    CHECK(A.cur == TAB_LIBRARY && rstate() == REC_RECORDING);
    CHECK(fakedock_count(A.fake_dock, "PLAY") >= 1);
    feed_noise(2);
    record_feed_end(&A);                                     /* the silence ends the side: STOP follows */
    CHECK(wait_for(copy_done, 3000));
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
    click(DH_COPY, 0);
    CHECK(wait_for(copy_failed, 8000));
    pump(300);
    fake_state(name, sizeof name, &rv);
    CHECK(!strcmp(name, "STOP"));
    CHECK(rstate() != REC_RECORDING && !A.has_pending);      /* nothing pretends to be a side */
    CHECK(strstr(app_notice_text(&A) ? app_notice_text(&A) : "", "stopped") != NULL);
    fakedock_set_fail(A.fake_dock, NULL);
    dock_get(A.dock, &st);
    CHECK(st.last_error[0] != 0);                            /* the Dock panel's Last error */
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
            CHECK(lay_tabbed(&A.set.layout[LAY_DOCK], 0) && has_hit(DH_SCAN, 0) && !has_hit(DH_REW_DEC, 0));
            for (int i = 0; i < A.ui.n_hits; i++) {
                const ui_hitbox *h = &A.ui.hits[i];
                CHECK(h->x >= 0 && h->y >= 0 && h->x + h->w <= A.lw + 0.5f && h->y + h->h <= A.lh + 0.5f);
            }
        }
        app_shutdown(&A);
    }

    rm_tree(ROOT);
    TEST_DONE();
}
