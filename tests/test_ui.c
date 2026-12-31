/* Library driven headless (dummy video and audio drivers) with synthetic SDL
 * events: the browser, the notes table, playback, the inspector's fields and
 * text, export, speech to text and its queue, the Language and Quality
 * drop-downs, search, tags, a new tape, scrolling and the Volume knob. The app
 * state and the database are checked afterwards. Then, on an empty library,
 * Record's cassette switch (30, 60, 90 min) and what follows it; last, the
 * right-click menus, renaming, moving and deleting; clicks that save an open
 * edit first. */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include <SDL3/SDL.h>

#include "app.h"
#include "cassette.h"
#include "common.h"
#include "library_screen.h"
#include "record_screen.h"
#include "speech.h"
#include "testdir.h"
#include "testutil.h"
#include "wav.h"

#define ROOT "test_ui_tmp"
#define SETTINGS ROOT "/settings.txt"
/* how long a wait for the app to finish something may take: generous, for a loaded machine (a wait
 * ends as soon as what it waits for holds) */
#define WAIT_MS 60000
#define ROOT_REC "test_ui_rec_tmp"
#define RATE 8000

static app A;

static libscreen *L(void) { return A.state[0]; }

static void cleanup(void)
{
    static const char *files[] = { ROOT "/tapes.db", ROOT "/tapes.db-journal", ROOT "/tapes.db-wal",
                                   ROOT "/tapes.db-shm", SETTINGS,
                                   ROOT "/audio/a.wav", ROOT "/audio/a2-clean.wav", ROOT "/audio/b.wav",
                                   ROOT "/audio/long.wav", ROOT "/audio",
                                   ROOT "/export/01 - \xD0\x9F\xD0\xB8\xD1\x81\xD1\x8C\xD0\xBC\xD0\xBE \xD0\xB4\xD0\xBE\xD0\xBC\xD0\xBE\xD0\xB9.wav",
                                   ROOT "/export/02 - Second_ draft.wav", ROOT "/export/03 - Third.wav",
                                   ROOT "/export/02 - Second_ draft.txt", ROOT "/export",
                                   ROOT "/export1/01 - Second_ draft.wav", ROOT "/export1/01 - Second_ draft.txt",
                                   ROOT "/export1",
                                   ROOT "/models/ggml-tiny.bin", ROOT "/models", ROOT };
    for (size_t i = 0; i < sizeof files / sizeof *files; i++) remove(files[i]);
}

static void step(void) { app_step(&A, 0); }

static void push(SDL_Event *e)
{
    SDL_PushEvent(e);
    step();
}

static void key(SDL_Keycode k, SDL_Keymod mod)
{
    SDL_Event e;
    SDL_zero(e);
    e.type = SDL_EVENT_KEY_DOWN;
    e.key.key = k;
    e.key.mod = mod;
    e.key.down = true;
    push(&e);
}

static void keys(SDL_Keycode k, int n) { while (n-- > 0) key(k, 0); }

static void text(const char *utf8)
{
    SDL_Event e;
    SDL_zero(e);
    e.type = SDL_EVENT_TEXT_INPUT;
    e.text.text = utf8;
    push(&e);
}

/* The search runs after a pause in the typing (SEARCH_PAUSE_MS): the app is woken for it. */
static void search_settle(void)
{
    Uint64 until = SDL_GetTicks() + 200;
    while (SDL_GetTicks() < until) app_step(&A, -1);
}

/* Clicks the centre of the hit box (id, arg) drawn in the last frame. */
static int click(int id, int arg, int clicks)
{
    for (int i = A.ui.n_hits - 1; i >= 0; i--) {
        const ui_hitbox *h = &A.ui.hits[i];
        if (h->id != id || h->arg != arg) continue;
        SDL_Event e;
        SDL_zero(e);
        e.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
        e.button.button = SDL_BUTTON_LEFT;
        e.button.down = true;
        e.button.clicks = (Uint8)clicks;
        e.button.x = h->x + h->w / 2;
        e.button.y = h->y + h->h / 2;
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

static char *read_file(const char *path)
{
    size_t n = 0;
    return SDL_LoadFile(path, &n);
}

static int tr_idle(void) { return !tr_busy(A.tr, NULL, NULL, NULL); }

static void wheel(float x, float y, int dy)
{
    SDL_Event e;
    SDL_zero(e);
    e.type = SDL_EVENT_MOUSE_WHEEL;
    e.wheel.y = (float)dy;
    e.wheel.integer_y = dy;
    e.wheel.mouse_x = x;
    e.wheel.mouse_y = y;
    push(&e);
}

/* The wheel turned dy at x, y with mod held: a touchpad sends parts of a notch (0.1). */
static void wheel_f(float x, float y, float dy, SDL_Keymod mod)
{
    SDL_Event e;
    SDL_zero(e);
    e.type = SDL_EVENT_MOUSE_WHEEL;
    e.wheel.y = dy;
    e.wheel.mouse_x = x;
    e.wheel.mouse_y = y;
    SDL_SetModState(mod);
    push(&e);
    SDL_SetModState(SDL_KMOD_NONE);
}

static int tag_index(const char *name)
{
    for (size_t i = 0; i < L()->n_tags; i++)
        if (!strcmp(L()->tags[i].name, name)) return (int)i;
    return -1;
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

/* Wakes a wait for events (a test of a wait that must not go on). */
static Uint32 SDLCALL wake_guard(void *ud, SDL_TimerID id, Uint32 interval)
{
    (void)ud;
    (void)id;
    (void)interval;
    SDL_Event e;
    SDL_zero(e);
    e.type = A.ev_wake;
    SDL_PushEvent(&e);
    return 0;
}

static int is_playing(void) { return player_state(A.pl) == PL_PLAYING; }
static int not_playing(void) { return player_state(A.pl) != PL_PLAYING; }
static int export_done(void) { return !L()->exporting; }

static int64_t wav_frames(const char *path)
{
    float *x;
    int64_t n;
    int sr;
    if (wav_read(path, &x, &n, &sr) != TC_OK) return -1;
    free(x);
    return n;
}
static int pos_moving(void) { return is_playing() && app_now_pos(&A) > 0.15; }
static int on_third(void) { return A.queue_i == 2 && is_playing(); }
static int list_done(void) { return player_state(A.pl) == PL_ENDED; }

static void tone(float *x, int64_t n, double f)
{
    for (int64_t i = 0; i < n; i++) x[i] = (float)(0.3 * sin(2 * TPI * f * (double)i / RATE));
}

/* Tape "Alpha": three 8 s notes, the second cleaned and transcribed;
 * tape "Beta": one note; tape "Long": 40 one-second notes. */
static void make_library(int64_t *ids)
{
    lib *l;
    CHECK(lib_open(ROOT, &l) == TC_OK);
    int64_t ta, tb, tl;
    CHECK(lib_tape_create(l, "Alpha", "MC-60", &ta) == TC_OK);
    CHECK(lib_tape_create(l, "Beta", "MC-90", &tb) == TC_OK);
    CHECK(lib_tape_create(l, "Long", "MC-60", &tl) == TC_OK);

    int64_t n = 24 * RATE;
    float *x = malloc((size_t)(40 * RATE) * sizeof *x);   /* the longest file */
    tone(x, 40 * RATE, 440);
    CHECK(wav_write(ROOT "/audio/a.wav", x, n, RATE) == TC_OK);
    CHECK(wav_write(ROOT "/audio/a2-clean.wav", x, 6 * RATE, RATE) == TC_OK);   /* cleaned: shorter */
    CHECK(wav_write(ROOT "/audio/b.wav", x, 8 * RATE, RATE) == TC_OK);
    CHECK(wav_write(ROOT "/audio/long.wav", x, 40 * RATE, RATE) == TC_OK);
    free(x);

    lib_side_new s = { ta, 'A', 2.4, RATE, n, "audio/a.wav", 0, { 0 } };
    clean_settings_default(&s.clean);
    lib_note_new an[3] = {
        { "First", 0, 8 * RATE, NULL, "", "" },
        { "Second: draft", 8 * RATE, 16 * RATE, "audio/a2-clean.wav", "", "" },
        { "Third", 16 * RATE, 24 * RATE, NULL, "", "" },
    };
    CHECK(lib_side_add(l, &s, an, 3, NULL, ids) == TC_OK);
    CHECK(lib_note_set_tags(l, ids[1], "errands") == TC_OK);
    lib_segment segs[2] = { { 0, 3000, "one", NULL }, { 4000, 8000, "two", NULL } };
    CHECK(lib_transcript_replace(l, ids[1], segs, 2) == TC_OK);

    lib_side_new sb = { tb, 'B', 1.2, RATE, 8 * RATE, "audio/b.wav", 0, { 0 } };
    lib_note_new bn = { "Beta note", 0, 8 * RATE, NULL, "", "" };
    CHECK(lib_side_add(l, &sb, &bn, 1, NULL, &ids[3]) == TC_OK);

    lib_side_new sl = { tl, 'A', 2.4, RATE, 40 * RATE, "audio/long.wav", 0, { 0 } };
    lib_note_new ln[40];
    char titles[40][16];
    for (int i = 0; i < 40; i++) {
        snprintf(titles[i], sizeof titles[i], "Long %02d", i + 1);
        ln[i] = (lib_note_new){ titles[i], i * RATE, (i + 1) * RATE, NULL, "", "" };
    }
    CHECK(lib_side_add(l, &sl, ln, 40, NULL, NULL) == TC_OK);
    lib_close(l);
}

/* The centre of menu row i of the open drop-down (after a frame drew it). */
static void menu_row(int i, float *x, float *y)
{
    const ui_menu *m = &A.ui.menu;
    *x = m->x + m->w / 2;
    *y = m->y + 4 + (float)(i - m->top) * 24 + 12;
}

static void click_at(float x, float y, int clicks)
{
    SDL_Event e;
    SDL_zero(e);
    e.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
    e.button.button = SDL_BUTTON_LEFT;
    e.button.down = true;
    e.button.clicks = (Uint8)clicks;
    e.button.x = x;
    e.button.y = y;
    push(&e);
    e.type = SDL_EVENT_MOUSE_BUTTON_UP;
    e.button.down = false;
    push(&e);
}

static const ui_hitbox *hit(int id, int arg)
{
    for (int i = A.ui.n_hits - 1; i >= 0; i--)
        if (A.ui.hits[i].id == id && A.ui.hits[i].arg == arg) return &A.ui.hits[i];
    return NULL;
}

static SDL_EnumerationResult SDLCALL rm_entry(void *ud, const char *dir, const char *name)
{
    (void)ud;
    char p[1200];
    snprintf(p, sizeof p, "%s%s", dir, name);
    SDL_PathInfo info;
    if (SDL_GetPathInfo(p, &info) && info.type == SDL_PATHTYPE_DIRECTORY) SDL_EnumerateDirectory(p, rm_entry, NULL);
    SDL_RemovePath(p);
    return SDL_ENUM_CONTINUE;
}

static void rm_tree(const char *path)
{
    SDL_EnumerateDirectory(path, rm_entry, NULL);
    SDL_RemovePath(path);
}

/* Whether the frame just drawn (A.ui.trace_on) has this text, any case. */
static int drawn(const char *s)
{
    step();
    int ok = A.ui.trace && SDL_strcasestr(A.ui.trace, s) != NULL;
    if (!ok) printf("not drawn: \"%s\"\n", s);
    return ok;
}

/* Whether the frame just drawn has this text (for what must not be there). */
static int shows(const char *s)
{
    step();
    return A.ui.trace && SDL_strcasestr(A.ui.trace, s) != NULL;
}

/* The library holds one tape, of this cassette. */
static int one_tape(const char *cassette)
{
    lib_tape *t;
    size_t n = 0;
    if (lib_tapes_list(A.lib, &t, &n) != TC_OK) return 0;
    int ok = n == 1 && !strcmp(t[0].cassette, cassette);
    lib_tapes_free(t, n);
    return ok;
}

/* Record's cassette switch on an empty library: the choice sets the counter,
 * the time left, the track ruler and the toolbar's time left, and is kept for
 * the tape the first recording makes; then each cell sets that tape. */
static void test_cassette(void)
{
    rm_tree(ROOT_REC);
    app_options o;
    memset(&o, 0, sizeof o);
    o.library = ROOT_REC;
    o.settings_path = ROOT_REC "/settings.txt";
    o.headless = 1;
    o.width = 1440;
    o.height = 900;
    o.scale = 1;
    o.virtual_input = 1;
    if (app_init(&A, &o) != 0) {
        puts("app_init failed");
        g_failures++;
        return;
    }
    A.ui.trace_on = 1;
    key(SDLK_2, 0);
    CHECK(A.cur == TAB_RECORD);
    CHECK(drawn("\n30\n") && drawn("\n60\n") && drawn("\n90 min\n") && drawn("\nCassette\n") && drawn("\nSpeed switch\n"));
    CHECK(drawn("of about 30:00 \xC2\xB7 48 kHz"));         /* the default */

    /* 30 min before there is a tape: a 15-minute side, 30 at 1.2 cm/s */
    click(RH_CASSETTE, 0, 1);
    CHECK(drawn("of about 15:00 \xC2\xB7 48 kHz") && drawn("left 15:00\n") &&
          drawn("of about 15:00 \xC2\xB7"));
    step();
    CHECK(A.ui.trace && strstr(A.ui.trace, "\n10:00\n") && !strstr(A.ui.trace, "\n20:00\n"));   /* the ruler ends at 15 */
    click(RH_SPEED, 1, 1);
    CHECK(drawn("of about 30:00 \xC2\xB7 48 kHz") && drawn("left 30:00\n"));
    click(RH_SPEED, 0, 1);
    lib_tape *t;
    size_t n = 9;
    CHECK(lib_tapes_list(A.lib, &t, &n) == TC_OK && n == 0);                  /* nothing written yet */
    lib_tapes_free(t, n);

    /* the first recording makes Tape 01 with it; the switch is locked meanwhile */
    key(SDLK_R, 0);
    CHECK(app_recording(&A) && one_tape("MC-30"));
    step();
    CHECK(!hit(RH_CASSETTE, 0) && !hit(RH_CASSETTE, 2));
    {
        float *x = calloc(3 * REC_RATE, sizeof *x);
        add_noise(x, 0, 3 * REC_RATE, -20);
        recorder_feed(A.rec, x, 3 * REC_RATE);
        free(x);
        Uint64 end = SDL_GetTicks() + WAIT_MS;
        while (recorder_backlog(A.rec) > 0 && SDL_GetTicks() < end) SDL_Delay(1);
    }
    CHECK(drawn("left 14:57\n") && drawn("of about 15:00 \xC2\xB7"));
    record_discard(&A);
    CHECK(!app_recording(&A) && !A.has_pending);
    n = 9;
    CHECK(lib_tapes_list(A.lib, &t, &n) == TC_OK && n == 0);                  /* the tape made for it went too */
    lib_tapes_free(t, n);
    {
        int64_t id;                                                             /* a tape to go on with */
        CHECK(lib_tape_create(A.lib, "Tape 01", "MC-30", &id) == TC_OK);
        app_library_changed(&A);
        record_select(&A, id, 'A', 2.4);
    }
    CHECK(one_tape("MC-30"));

    /* each cell sets the tape and the side's length */
    step();
    click(RH_CASSETTE, 1, 1);
    CHECK(one_tape("MC-60") && drawn("of about 30:00 \xC2\xB7 48 kHz") && drawn("\n20:00\n"));
    click(RH_CASSETTE, 2, 1);
    CHECK(one_tape("MC-90") && drawn("of about 45:00 \xC2\xB7 48 kHz") && drawn("of about 45:00 \xC2\xB7"));
    click(RH_SPEED, 1, 1);
    CHECK(drawn("of about 90:00 \xC2\xB7 48 kHz"));
    click(RH_CASSETTE, 1, 1);
    CHECK(one_tape("MC-60") && drawn("of about 60:00 \xC2\xB7 48 kHz"));
    click(RH_SPEED, 0, 1);
    click(RH_CASSETTE, 0, 1);
    CHECK(one_tape("MC-30") && drawn("of about 15:00 \xC2\xB7 48 kHz"));
    click(RH_CASSETTE, 0, 1);                                                   /* the same again: no change */
    CHECK(one_tape("MC-30"));

    /* the Library says it */
    key(SDLK_1, 0);
    step();
    click(LH_TAPE, 0, 1);
    CHECK(A.cur == TAB_LIBRARY && drawn("30 min cassette \xC2\xB7 nothing saved from this tape yet"));
    app_shutdown(&A);
    rm_tree(ROOT_REC);
}

/* Feeds the recorder `secs` seconds of a steady tone at `amp` (full scale = 1),
 * waits for the file to catch up and lets the screen follow. */
static void feed_tone(double secs, double amp)
{
    int64_t n = (int64_t)(secs * REC_RATE);
    float *x = calloc((size_t)n, sizeof *x);
    add_sine(x, 0, n, 300, amp, REC_RATE);
    for (int64_t at = 0; at < n; at += 4800) recorder_feed(A.rec, x + at, n - at < 4800 ? n - at : 4800);
    free(x);
    Uint64 end = SDL_GetTicks() + WAIT_MS;
    while (recorder_backlog(A.rec) > 0 && SDL_GetTicks() < end) SDL_Delay(1);
    step();
}

static int tape_count(void)
{
    lib_tape *t;
    size_t n = 0;
    if (lib_tapes_list(A.lib, &t, &n) != TC_OK) return -1;
    lib_tapes_free(t, n);
    return (int)n;
}

/* Record on a library with tapes: no tape is chosen behind the user's back (a
 * new one is the choice, made only when the copy starts); a side that already
 * has audio says so, with the quick choices; the steps tick as the copy goes. */
static void test_record_steps(void)
{
    rm_tree(ROOT_REC);
    lib *l;
    int64_t ta, tb;
    CHECK(lib_open(ROOT_REC, &l) == TC_OK);
    CHECK(lib_tape_create(l, "Alpha", "MC-60", &ta) == TC_OK);
    CHECK(lib_tape_create(l, "Beta", "MC-60", &tb) == TC_OK);       /* the last: used to be picked */
    lib_side_new s = { ta, 'A', 2.4, RATE, 81 * RATE, "audio/old.wav", 0, { 0 } };
    clean_settings_default(&s.clean);
    lib_note_new n1 = { "Old", 0, 81 * RATE, NULL, "", "" };
    CHECK(lib_side_add(l, &s, &n1, 1, NULL, NULL) == TC_OK);
    lib_close(l);

    app_options o;
    memset(&o, 0, sizeof o);
    o.library = ROOT_REC;
    o.settings_path = ROOT_REC "/settings.txt";
    o.headless = 1;
    o.width = 1440;
    o.height = 900;
    o.scale = 1;
    o.virtual_input = 1;
    if (app_init(&A, &o) != 0) {
        puts("app_init failed");
        g_failures++;
        return;
    }
    A.ui.trace_on = 1;
    key(SDLK_2, 0);
    CHECK(A.cur == TAB_RECORD);

    /* a new tape is the choice; no Steps panel, no file, log or R/M */
    CHECK(drawn("Tape 03 (new)") && drawn("nothing copied from side") && !shows("already has"));
    CHECK(!shows("Check the level") && !shows("Rewind the tape") && !shows("Start the copy") && !shows("It stops by itself"));
    CHECK(!shows("Steps"));
    CHECK(!shows("\nLog\n") && !shows("Import a file") && !shows("\nR\n"));
    /* the Recording file panel (its File row is the file being written, nothing to click) and the Input's
     * instruments */
    CHECK(drawn("Recording file"));
    CHECK(drawn("Level \xC2\xB7 last 60 s") && drawn("Spectrum \xC2\xB7 now") && drawn("2048-point FFT"));
    CHECK(drawn("LUFS-S") && drawn("Floor") && drawn("SNR") && drawn("Hum") && drawn("DC offset") && drawn("Silence"));
    CHECK(drawn("Data rate") && drawn("144 kB/s") && drawn("Length saved") && drawn("Room for"));
    CHECK(drawn("One side") && drawn("Tape length") && drawn("43.2 m") && drawn("Tape passed"));
    CHECK(tape_count() == 2);

    /* Library's choice is explicit; a side with audio says so, with the quick choices */
    record_select(&A, ta, 'A', 2.4);
    CHECK(drawn("already has 1:21") && drawn("added after it"));
    CHECK(hit(RH_WARN_NEW, 0) && hit(RH_WARN_OTHER, 0));
    click(RH_WARN_OTHER, 0, 1);
    CHECK(drawn("nothing copied from side") && !shows("already has"));
    click(RH_SIDE, 0, 1);
    CHECK(drawn("already has 1:21"));
    click(RH_WARN_NEW, 0, 1);
    CHECK(drawn("Tape 03 (new)") && !shows("already has") && tape_count() == 2);
    click(RH_TAPE, 1, 1);                                           /* a click on Beta picks Beta */
    CHECK(drawn("nothing copied from side") && !shows("(new)"));
    click(RH_NEWTAPE, 1, 1);
    CHECK(drawn("Tape 03 (new)"));

    /* the level panel says GOOD once the sound is there */
    feed_tone(2, 0.25);
    CHECK(drawn("GOOD"));

    /* the copy makes the tape: Tape 03, side A */
    key(SDLK_R, 0);
    CHECK(app_recording(&A) && tape_count() == 3 && A.pending.side == 'A');
    {
        lib_tape *t;
        size_t n;
        CHECK(lib_tapes_list(A.lib, &t, &n) == TC_OK && n == 3 && !strcmp(t[2].name, "Tape 03") && A.pending.tape_id == t[2].id);
        lib_tapes_free(t, n);
    }
    feed_tone(2, 0.25);
    CHECK(!hit(RH_OPEN_REVIEW, 0));

    /* 30 s of silence: it stops by itself and Open in Review is offered */
    {
        int64_t n = 31 * REC_RATE;
        float *x = calloc((size_t)n, sizeof *x);
        add_noise(x, 0, n, -70);
        for (int64_t at = 0; at < n; at += 4800) {
            recorder_feed(A.rec, x + at, n - at < 4800 ? n - at : 4800);
            while (recorder_backlog(A.rec) > 10 * REC_RATE) SDL_Delay(1);
        }
        free(x);
        step();
    }
    CHECK(!app_recording(&A) && A.has_pending);
    CHECK(drawn("SIDE FINISHED") && hit(RH_OPEN_REVIEW, 0));
    lib_pending_clear(A.lib);                                       /* thrown away as Review does: the tape stays */
    app_pending_reload(&A);
    step();
    CHECK(!A.has_pending && tape_count() == 3);

    /* a copy that ends with nothing in it takes its new tape away again */
    step();
    click(RH_NEWTAPE, 1, 1);
    CHECK(drawn("Tape 04 (new)"));
    key(SDLK_R, 0);
    CHECK(app_recording(&A) && tape_count() == 4);
    key(SDLK_S, 0);
    CHECK(!app_recording(&A) && !A.has_pending && tape_count() == 3);

    /* a file brought in with no tape chosen goes onto a new tape; one that
     * cannot be read leaves no tape behind */
    {
        float *x = calloc((size_t)(2 * RATE), sizeof *x);
        add_sine(x, 0, 2 * RATE, 300, 0.2, RATE);
        CHECK(wav_write(ROOT_REC "/in.wav", x, 2 * RATE, RATE) == TC_OK);
        free(x);
    }
    click(RH_NEWTAPE, 1, 1);
    record_import(&A, ROOT_REC "/nothing-here.wav");
    {
        Uint64 end = SDL_GetTicks() + WAIT_MS;
        while (app_busy(&A) && SDL_GetTicks() < end) app_step(&A, 10);
    }
    CHECK(!A.has_pending && tape_count() == 3 && A.cur == TAB_RECORD);
    record_import(&A, ROOT_REC "/in.wav");
    {
        Uint64 end = SDL_GetTicks() + WAIT_MS;
        while (!A.has_pending && SDL_GetTicks() < end) app_step(&A, 10);
    }
    CHECK(A.has_pending && A.cur == TAB_REVIEW && tape_count() == 4);
    {
        lib_tape *t;
        size_t n;
        CHECK(lib_tapes_list(A.lib, &t, &n) == TC_OK && n == 4 && A.pending.tape_id == t[3].id);
        lib_tapes_free(t, n);
    }
    lib_pending_clear(A.lib);
    app_pending_reload(&A);
    remove(ROOT_REC "/in.wav");

    /* a side stopped by hand waits in Review; back on Record, held keys act once, and the next tape's
     * counter starts at nothing (not at the last recording's length) */
    key(SDLK_2, 0);
    click(RH_NEWTAPE, 1, 1);
    key(SDLK_R, 0);
    CHECK(app_recording(&A));
    feed_tone(3, 0.25);
    {
        SDL_Event e;
        SDL_zero(e);
        e.type = SDL_EVENT_KEY_DOWN;
        e.key.key = SDLK_SPACE;
        e.key.down = true;
        push(&e);                                                   /* pause */
        e.key.repeat = true;
        push(&e);                                                   /* held: the repeats do nothing */
        push(&e);
        rec_status rs;
        recorder_status(A.rec, &rs);
        CHECK(rs.state == REC_PAUSED);
        e.key.repeat = false;
        push(&e);
        recorder_status(A.rec, &rs);
        CHECK(rs.state == REC_RECORDING);
    }
    key(SDLK_S, 0);
    CHECK(A.has_pending && A.cur == TAB_REVIEW);
    key(SDLK_2, 0);
    {
        record_dock_view v;
        record_dock_view_get(&A, &v);
        CHECK(v.secs == 0 && drawn("left 30:00\n") && !shows("left 29:57"));
    }

    /* the tape list scrolls with the wheel: a tape lower than the rows that fit can be reached */
    for (int i = 0; i < 14; i++) {
        char nm[32];
        int64_t id;
        snprintf(nm, sizeof nm, "More %02d", i);
        CHECK(lib_tape_create(A.lib, nm, "MC-60", &id) == TC_OK);
    }
    app_library_changed(&A);
    step();
    int last = tape_count() - 1;
    {                                                               /* it shows the chosen tape: up to the top first */
        const ui_hitbox *h = NULL;
        for (int i = 0; i <= last && !h; i++) h = hit(RH_TAPE, i);
        CHECK(h != NULL);
        float wx = h ? h->x + 20 : 0, wy = h ? h->y + 5 : 0;
        for (int i = 0; i < 20; i++) wheel(wx, wy, 1);
    }
    step();
    CHECK(hit(RH_TAPE, 0) && !hit(RH_TAPE, last));
    {
        const ui_hitbox *h0 = hit(RH_TAPE, 0);
        float wx = h0 ? h0->x + 20 : 0, wy = h0 ? h0->y + 5 : 0;
        for (int i = 0; i < 20; i++) wheel(wx, wy, -1);
    }
    step();
    CHECK(hit(RH_TAPE, last) != NULL);
    lib_pending_clear(A.lib);
    app_pending_reload(&A);
    app_shutdown(&A);
    rm_tree(ROOT_REC);
}

/* The reels hold tape in proportion to the cassette: a longer cassette has a
 * fuller pack, the speed changes only the time, the supply reel ends on the hub. */
static void test_cassette_tape(void)
{
    const int mins[3] = { 15, 30, 45 };      /* a side of an MC-30, 60, 90 */
    double full[3];
    for (int i = 0; i < 3; i++) {
        double total = cass_side_seconds(mins[i], 2.4);
        cass_pose p0, p1, pe, ps;
        cass_pose_at(0, total, 2.4, mins[i], &p0);
        cass_pose_at(total, total, 2.4, mins[i], &pe);
        CHECK_NEAR(p0.r_left, CASS_HUB_MM, 1e-9);
        CHECK_NEAR(pe.r_right, CASS_HUB_MM, 1e-9);        /* the supply reel is empty */
        full[i] = pe.r_left;
        CHECK_NEAR(p0.r_right, full[i], 1e-9);
        /* half way the same tape is on each reel, whatever the speed */
        cass_pose_at(total / 2, total, 2.4, mins[i], &p1);
        double half = cass_side_seconds(mins[i], 1.2);
        cass_pose_at(half / 2, half, 1.2, mins[i], &ps);
        CHECK_NEAR(p1.r_left, ps.r_left, 1e-9);
        CHECK_NEAR(p1.r_right, ps.r_right, 1e-9);
        CHECK_NEAR(p1.r_left, p1.r_right, 1e-9);
    }
    CHECK(full[0] < full[1] && full[1] < full[2]);
    CHECK_NEAR(full[2], CASS_FULL_MM, 1e-9);
    CHECK_NEAR(full[1], sqrt(25 + (CASS_FULL_MM * CASS_FULL_MM - 25) * 30 / 45.0), 1e-9);
}

/* Right click on a tape or a note. */
static void rclick_at(float x, float y)
{
    SDL_Event e;
    SDL_zero(e);
    e.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
    e.button.button = SDL_BUTTON_RIGHT;
    e.button.down = true;
    e.button.clicks = 1;
    e.button.x = x;
    e.button.y = y;
    push(&e);
    e.type = SDL_EVENT_MOUSE_BUTTON_UP;
    e.button.down = false;
    push(&e);
}

static int rclick(int id, int arg)
{
    const ui_hitbox *h = hit(id, arg);
    if (!h) {
        printf("no hit box %d/%d on screen\n", id, arg);
        g_failures++;
        return 0;
    }
    rclick_at((h->x + h->w / 2) * A.scale, (h->y + h->h / 2) * A.scale);      /* events are in pixels */
    return 1;
}

/* Chooses row i of the open menu with the mouse. */
static void pick(int i)
{
    float x, y;
    menu_row(i, &x, &y);
    click_at(x, y, 1);
}

static int menu_is(int id, int rows)
{
    const ui_menu *m = &A.ui.menu;
    int ok = m->open && m->id == id && m->n == rows && m->x >= 0 && m->y >= 0 && m->x + m->w <= A.lw &&
             m->y + m->h <= A.lh;
    if (!ok) printf("menu %d: open %d id %d rows %d at %g,%g %gx%g in %gx%g\n", id, m->open, m->id, m->n, m->x, m->y,
                    m->w, m->h, A.lw, A.lh);
    return ok;
}

static int exists(const char *path) { return SDL_GetPathInfo(path, NULL); }

static int tape_named(const char *name)
{
    lib_tape *t;
    size_t n;
    int found = 0;
    if (lib_tapes_list(A.lib, &t, &n) != TC_OK) return 0;
    for (size_t i = 0; i < n; i++) found += !strcmp(t[i].name, name);
    lib_tapes_free(t, n);
    return found;
}

static int64_t tape_id_of(const char *name)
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

static int note_there(int64_t id)
{
    lib_note n;
    if (lib_note_get(A.lib, id, &n) != TC_OK) return 0;
    lib_note_clear(&n);
    return 1;
}

static void click_mod(int id, int arg, SDL_Keymod mod)
{
    SDL_SetModState(mod);
    click(id, arg, 1);
    SDL_SetModState(SDL_KMOD_NONE);
}

/* The notes table: sorting by a column, the filters, picking several notes and
 * what is done to them together, tags offered while typing. */
static void test_list(void)
{
    cleanup();
    rm_tree(ROOT);
    int64_t ids[4] = { 0 };
    make_library(ids);
    app_options o;
    memset(&o, 0, sizeof o);
    o.library = ROOT;
    o.settings_path = SETTINGS;
    o.headless = 1;
    o.width = 1440;
    o.height = 900;
    o.scale = 1;
    if (app_init(&A, &o) != 0) {
        puts("app_init failed");
        g_failures++;
        return;
    }
    libscreen *s = L();
    step();
    CHECK(s->view == LV_TAPE && s->n_notes == 3 && s->text_centre);

    /* the notes are measured in the background, once, and kept: Words, LUFS and Floor in the table, the
     * Inspector's Measured grid, the tape's place; the browser's maps and what the library holds */
    {
        Uint64 until = SDL_GetTicks() + WAIT_MS;
        while (SDL_GetTicks() < until && (app_busy(&A) || A.meas_run || A.meas_qn)) app_step(&A, 10);
        step();
        int measured = 0;
        for (size_t i = 0; i < s->n_notes; i++) measured += s->notes[i].meas.at > 0;
        CHECK(measured == 3);
        lib_note got;
        CHECK(lib_note_get(A.lib, s->notes[0].id, &got) == TC_OK && got.meas.at > 0 && got.meas.lufs > -199 &&
              got.meas.lufs < 0 && got.meas.peak_db <= 0.01f);
        lib_note_clear(&got);
        A.ui.trace_on = 1;
        CHECK(drawn("\nWords\n") && drawn("\nLUFS\n") && drawn("\nFloor\n"));
        CHECK(drawn("Measured") && drawn("Loudness") && drawn(" LUFS") && drawn("On the tape") && drawn("Starts at"));
        CHECK(drawn("In the library") && drawn("With text") && drawn("On disk"));
        CHECK(drawn("Note \xC2\xB7 First"));                           /* the Note panel of the chosen note */
        int asked = A.meas_ntried > 0;
        app_library_changed(&A);                                      /* measured once: not asked again */
        step();
        CHECK(asked && !A.meas_run && !A.meas_qn);
        A.ui.trace_on = 0;
    }

    /* the title's head: A to Z, Z to A, then as on the tape */
    click(LH_HEAD, SORT_TITLE, 1);
    CHECK(s->sort == SORT_TITLE && !strcmp(s->notes[0].title, "First") && !strcmp(s->notes[2].title, "Third"));
    click(LH_HEAD, SORT_TITLE, 1);
    CHECK(s->sort_desc && !strcmp(s->notes[0].title, "Third") && s->nat[0] == 2);
    click(LH_HEAD, SORT_TITLE, 1);
    CHECK(s->sort == SORT_NONE && !s->sort_desc && !strcmp(s->notes[0].title, "First") && s->nat[0] == 0);
    click(LH_HEAD, SORT_TEXT, 1);                                       /* with text first */
    CHECK(!strcmp(s->notes[0].title, "Second: draft"));
    click(LH_HEAD, SORT_NONE, 1);
    CHECK(s->sort == SORT_NONE && !strcmp(s->notes[0].title, "First"));

    /* the filters */
    click(LH_FILTER, FL_TEXT, 1);
    CHECK(s->n_notes == 1 && !strcmp(s->notes[0].title, "Second: draft") && s->nat[0] == 1);
    click(LH_FILTER, FL_NOTEXT, 1);
    CHECK(s->n_notes == 2);
    click(LH_FILTER, FL_ALL, 1);
    CHECK(s->n_notes == 3);

    /* the tag of a note as a chip: a click shows that tag's notes */
    key(SDLK_DOWN, 0);
    step();
    click(LH_CHIP, 0, 1);
    CHECK(s->view == LV_TAG && s->view_tag && !strcmp(s->view_tag, "errands") && s->n_notes == 1);

    /* picking: Shift-click a range, Ctrl/Cmd-click one out */
    click(LH_TAPE, 2, 1);
    CHECK(s->n_notes == 40);
    click(LH_ROW, 0, 1);                                                /* the chosen row: it plays too */
    app_stop(&A);           /* else the list of 1 s notes plays on, the selection follows it (a slow machine) */
    click_mod(LH_ROW, 3, SDL_KMOD_SHIFT);
    CHECK(s->n_picks == 4 && s->cur == 3);
    click_mod(LH_ROW, 1, UI_KMOD_CMD);
    CHECK(s->n_picks == 3);
    key(SDLK_DOWN, SDL_KMOD_SHIFT);                                     /* from the last Ctrl click */
    CHECK(s->n_picks == 2 && s->cur == 2);
    key(SDLK_ESCAPE, 0);
    CHECK(s->n_picks == 0);
    key(SDLK_A, UI_KMOD_CMD);
    CHECK(s->n_picks == 40);
    click(LH_ROW, 5, 1);                                                /* a plain click: one again */
    CHECK(s->n_picks == 0 && s->cur == 5);

    /* a tag to all, offered as it is typed, and off again */
    click(LH_ROW, 0, 1);
    click_mod(LH_ROW, 2, SDL_KMOD_SHIFT);
    CHECK(s->n_picks == 3);
    click(LH_FIELD, FD_COUNT, 1);
    CHECK(s->edit == LE_GROUPTAG);
    text("er");
    step();
    CHECK(s->n_sugg == 1 && !strcmp(s->sugg[0], "errands"));
    key(SDLK_TAB, 0);
    CHECK(!strcmp(s->grouptag.s, "errands, "));
    key(SDLK_RETURN, 0);
    step();
    CHECK(s->edit == LE_NONE && s->n_picks == 3);
    for (int i = 0; i < 3; i++) CHECK(s->note_tags[i] && !strcmp(s->note_tags[i], "errands"));
    CHECK(!s->note_tags[3] || !*s->note_tags[3]);
    click(LH_UNTAG, 0, 1);
    for (int i = 0; i < 3; i++) CHECK(!s->note_tags[i] || !*s->note_tags[i]);

    /* moved together to another tape */
    click(LH_GROUP, GA_MOVE, 1);
    CHECK(menu_is(MENU_LIB_MOVE, 2));
    pick(0);                                                            /* Alpha */
    CHECK(s->n_notes == 37 && s->n_picks == 0 && s->tapes[0].note_count == 6);

    /* deleted together, asked once */
    click(LH_ROW, 0, 1);
    click_mod(LH_ROW, 1, SDL_KMOD_SHIFT);
    key(SDLK_DELETE, 0);
    CHECK(s->del_kind == DEL_GROUP && s->n_notes == 37);
    key(SDLK_DELETE, 0);
    CHECK(s->n_notes == 35 && s->n_picks == 0);

    app_shutdown(&A);
    rm_tree(ROOT);
}

/* A click that saves an open edit first: saving reads the lists again, and what was clicked is
 * found there by what it is (the hit's index is from the frame before). */
static void test_stale_clicks(void)
{
    cleanup();
    rm_tree(ROOT);
    int64_t ids[4] = { 0 };
    make_library(ids);
    app_options o;
    memset(&o, 0, sizeof o);
    o.library = ROOT;
    o.settings_path = SETTINGS;
    o.headless = 1;
    o.width = 1440;
    o.height = 900;
    o.scale = 1;
    if (app_init(&A, &o) != 0) {
        puts("app_init failed");
        g_failures++;
        return;
    }
    libscreen *s = L();
    step();
    CHECK(s->view == LV_TAPE && s->n_notes == 3 && s->notes[s->cur].id == ids[0]);

    /* the first note alone has "solo"; its tags are emptied in the field, then the "solo" row is
     * clicked: saving takes the tag away, so the click finds nothing (it used to read past the list) */
    CHECK(lib_note_set_tags(A.lib, ids[0], "solo") == TC_OK);
    app_library_changed(&A);
    step();
    CHECK(s->n_tags == 2 && tag_index("solo") == 1);
    click(LH_FIELD, FD_TAGS, 1);
    CHECK(s->edit == LE_DETAILS && s->field == FD_TAGS);
    key(SDLK_END, 0);
    keys(SDLK_BACKSPACE, 10);
    CHECK(s->fields[FD_TAGS].len == 0);
    click(LH_TAG, 1, 1);
    CHECK(s->edit == LE_NONE && s->n_tags == 1 && tag_index("solo") < 0);
    CHECK(s->view == LV_TAPE && !s->view_tag);
    char *csv = NULL;
    CHECK(lib_note_get_tags(A.lib, ids[0], &csv) == TC_OK && (!csv || !*csv));
    free(csv);

    /* the same with a tag after it: its row moves up, the click still opens it */
    CHECK(lib_note_set_tags(A.lib, ids[0], "solo") == TC_OK);
    CHECK(lib_note_set_tags(A.lib, ids[3], "zeta") == TC_OK);
    app_library_changed(&A);
    step();
    CHECK(s->n_tags == 3 && tag_index("zeta") == 2);
    click(LH_FIELD, FD_TAGS, 1);
    key(SDLK_END, 0);
    keys(SDLK_BACKSPACE, 10);
    click(LH_TAG, 2, 1);
    CHECK(s->edit == LE_NONE && s->n_tags == 2);
    CHECK(s->view == LV_TAG && s->view_tag && !strcmp(s->view_tag, "zeta"));
    CHECK(s->n_notes == 1 && s->notes[0].id == ids[3]);

    /* sorted by title, a renamed note moves down the list: the row clicked is the note that was
     * there when it was clicked */
    click(LH_TAPE, 0, 1);
    CHECK(s->view == LV_TAPE && s->n_notes == 3);
    click(LH_HEAD, SORT_TITLE, 1);
    CHECK(!strcmp(s->notes[0].title, "First") && !strcmp(s->notes[1].title, "Second: draft"));
    click(LH_ROW, 0, 1);
    click(LH_FIELD, FD_TITLE, 1);
    CHECK(s->edit == LE_DETAILS && s->field == FD_TITLE);
    key(SDLK_END, 0);
    keys(SDLK_BACKSPACE, 10);
    text("Zulu");
    click(LH_ROW, 1, 1);
    CHECK(s->edit == LE_NONE && !strcmp(s->notes[2].title, "Zulu"));
    CHECK(s->notes[s->cur].id == ids[1]);

    /* in a tag's view, the chosen note's tag is taken away in the field, then a line of its text
     * (or the player's bar) is clicked: saving takes the note out of the view and another is
     * chosen; the line's click is not for that one, so nothing plays; the bar's moves in the note
     * the player holds (stopped: it does not play) */
    lib_segment segs[2] = { { 0, 3000, "uno", NULL }, { 4000, 8000, "dos", NULL } };
    CHECK(lib_transcript_replace(A.lib, ids[0], segs, 2) == TC_OK);
    for (int round = 0; round < 2; round++) {
        app_stop(&A);                       /* the click on the chosen row above plays it */
        CHECK(lib_note_set_tags(A.lib, ids[0], "pair") == TC_OK);
        CHECK(lib_note_set_tags(A.lib, ids[1], "pair") == TC_OK);
        app_library_changed(&A);
        step();
        click(LH_TAG, tag_index("pair"), 1);
        CHECK(s->view == LV_TAG && s->n_notes == 2);
        int r1 = s->notes[0].id == ids[1] ? 0 : 1;
        CHECK(s->notes[r1].id == ids[1]);
        if (s->cur == r1) click(LH_ROW, 1 - r1, 1);
        click(LH_ROW, r1, 1);
        step();
        CHECK(s->notes[s->cur].id == ids[1] && !is_playing());
        click(LH_FIELD, FD_TAGS, 1);
        CHECK(s->edit == LE_DETAILS && s->field == FD_TAGS);
        key(SDLK_END, 0);
        keys(SDLK_BACKSPACE, 10);
        if (round == 0) click(LH_LINE, 1, 1);
        else click(LH_SCRUB, 0, 1);
        for (int k = 0; k < 5; k++) app_step(&A, 10);
        CHECK(s->edit == LE_NONE && s->view == LV_TAG && s->n_notes == 1 && s->notes[s->cur].id == ids[0]);
        CHECK(!is_playing() && (round == 1 || !A.has_now || app_now_pos(&A) < 0.01));
    }

    /* the chosen note plays and is the only one found: saving its new title empties the list, and
     * a click on the player's bar still moves the note that plays (to the middle, where it is) */
    app_stop(&A);
    key(SDLK_SLASH, 0);
    text("Second");
    search_settle();
    CHECK(s->view == LV_SEARCH && s->n_notes == 1 && s->notes[s->cur].id == ids[1]);
    click(LH_ROW, 0, 1);                    /* the chosen row: it plays */
    CHECK(wait_for(is_playing, WAIT_MS) && app_now_id(&A) == ids[1]);
    app_play_pause(&A);                     /* held where it is: only the click moves it */
    CHECK(wait_for(not_playing, WAIT_MS) && app_now_pos(&A) < 0.3 * app_now_len(&A));
    click(LH_FIELD, FD_TITLE, 1);
    CHECK(s->edit == LE_DETAILS && s->field == FD_TITLE);
    key(SDLK_END, 0);
    keys(SDLK_BACKSPACE, 20);
    text("Zweite");
    click(LH_SCRUB, 0, 1);
    step();
    printf("scrub after the list emptied: %zu notes, at %.2f of %.2f s\n", s->n_notes, app_now_pos(&A),
           app_now_len(&A));
    CHECK(s->edit == LE_NONE && s->view == LV_SEARCH && s->n_notes == 0 && A.has_now && app_now_id(&A) == ids[1]);
    CHECK(app_now_pos(&A) > 0.4 * app_now_len(&A) && app_now_pos(&A) < 0.6 * app_now_len(&A));
    app_stop(&A);

    app_shutdown(&A);
    rm_tree(ROOT);
}

/* The Library's right-click menus: what they offer where, that they close, and
 * that every item does what its key does; moving, renaming and the two-step
 * delete, of a note that plays and of tapes, with their files. */
static void test_context(void)
{
    cleanup();
    rm_tree(ROOT);
    int64_t ids[4] = { 0 };
    make_library(ids);
    app_options o;
    memset(&o, 0, sizeof o);
    o.library = ROOT;
    o.settings_path = SETTINGS;
    o.headless = 1;
    o.width = 1440;
    o.height = 900;
    o.scale = 1;
    if (app_init(&A, &o) != 0) {
        puts("app_init failed");
        g_failures++;
        return;
    }
    libscreen *s = L();
    step();
    CHECK(s->view == LV_TAPE && s->n_notes == 3);

    /* a note: the menu opens at the mouse, selects the row, closes with Esc or a click outside */
    CHECK(rclick(LH_ROW, 2));
    CHECK(menu_is(MENU_LIB_NOTE, 10) && s->cur == 2 && s->focus == LF_CENTRE);
    const ui_menu *m = &A.ui.menu;
    CHECK(!strcmp(m->item[0].name, "Play") && !strcmp(m->item[1].name, "Rename") &&
          !strcmp(m->item[2].name, "Speech to text") && !strcmp(m->item[9].name, "Delete note") &&
          !strcmp(m->item[2].info, "t") && !strcmp(m->item[9].info, "del") &&
          !strcmp(m->item[7].name, "Copy to tape\xE2\x80\xA6") && !strcmp(m->item[8].name, "Open side A in Review"));
    /* a note with no cleaned copy: the row says so, and choosing it changes nothing */
    CHECK(!s->notes[2].cleaned_path && !strcmp(m->item[5].name, "Hear the cleaned") &&
          !strcmp(m->item[5].info, "not cleaned"));
    CHECK(m->ax == hit(LH_ROW, 2)->x + hit(LH_ROW, 2)->w / 2 && m->x == m->ax);
    key(SDLK_ESCAPE, 0);
    CHECK(!m->open && s->cur == 2);
    CHECK(rclick(LH_ROW, 2) && m->open);
    click_at(3, 3, 1);
    CHECK(!m->open && s->n_notes == 3);

    /* a note's clip on the side lane too */
    CHECK(rclick(LH_CLIP, 0));
    CHECK(menu_is(MENU_LIB_NOTE, 10) && s->cur == 0);
    key(SDLK_ESCAPE, 0);

    /* the text row says what it will do */
    CHECK(rclick(LH_ROW, 1));
    CHECK(s->cur == 1 && !strcmp(m->item[2].name, "Redo speech to text"));
    key(SDLK_ESCAPE, 0);

    /* Rename: the title field of the inspector, as with E */
    CHECK(rclick(LH_ROW, 1));
    pick(1);
    CHECK(!m->open && s->edit == LE_DETAILS && s->field == FD_TITLE);
    key(SDLK_ESCAPE, 0);
    CHECK(s->edit == LE_NONE);

    /* Play, then Pause for the note that plays */
    CHECK(rclick(LH_ROW, 1));
    pick(0);
    CHECK(wait_for(pos_moving, WAIT_MS) && app_now_id(&A) == ids[1]);
    CHECK(rclick(LH_ROW, 1));
    CHECK(!strcmp(m->item[0].name, "Pause"));
    pick(0);
    CHECK(player_state(A.pl) == PL_PAUSED);

    /* Copy text, and Hear the original */
    CHECK(rclick(LH_ROW, 1));
    pick(3);
    char *clip = SDL_GetClipboardText();
    CHECK(clip && !strcmp(clip, "one\ntwo\n"));
    SDL_free(clip);
    CHECK(A.now_cleaned == 1 && rclick(LH_ROW, 1) && !strcmp(m->item[5].name, "Hear the original"));
    pick(5);
    Uint64 end = SDL_GetTicks() + WAIT_MS;
    while (player_state(A.pl) == PL_LOADING && SDL_GetTicks() < end) app_step(&A, 10);
    CHECK(A.now_cleaned == 0);

    /* Move to tape: a second menu with the other tapes; the note leaves this one, its place is kept */
    CHECK(rclick(LH_ROW, 2));
    pick(6);
    CHECK(menu_is(MENU_LIB_MOVE, 2) && !strcmp(m->item[0].name, "Beta") && !strcmp(m->item[1].name, "Long"));
    CHECK(!strcmp(m->item[0].info, "1") && !strcmp(m->item[1].info, "40"));
    key(SDLK_ESCAPE, 0);
    CHECK(note_there(ids[2]) && s->n_notes == 3);
    CHECK(rclick(LH_ROW, 2));
    pick(6);
    pick(0);
    CHECK(!m->open && s->n_notes == 2 && s->cur == 1 && !strcmp(s->status, "moved to Beta"));
    {
        lib_note n;
        CHECK(lib_note_get(A.lib, ids[2], &n) == TC_OK && n.tape_id == tape_id_of("Beta") &&
              !strcmp(n.original_path, "audio/a.wav"));
        lib_note_clear(&n);
    }

    /* Delete asks twice; Esc takes it back; the note that plays stops first */
    CHECK(rclick(LH_ROW, 0));
    pick(9);
    CHECK(menu_is(MENU_LIB_NOTE, 10) && !strcmp(m->item[9].name, "Click again to delete") && note_there(ids[0]));
    key(SDLK_ESCAPE, 0);
    CHECK(!m->open && note_there(ids[0]) && s->n_notes == 2);
    CHECK(rclick(LH_ROW, 0));
    CHECK(!strcmp(m->item[9].name, "Delete note"));                    /* asking starts over */
    pick(9);
    pick(9);
    CHECK(!m->open && !note_there(ids[0]) && s->n_notes == 1 && s->notes[0].id == ids[1]);
    CHECK(exists(ROOT "/audio/a.wav"));                                 /* the other notes of the side play from it */
    CHECK(rclick(LH_ROW, 0) && app_now_id(&A) == ids[1]);
    pick(9);
    pick(9);
    CHECK(!note_there(ids[1]) && s->n_notes == 0 && app_now_id(&A) == 0 && player_state(A.pl) == PL_IDLE);
    CHECK(!exists(ROOT "/audio/a2-clean.wav"));                         /* its cleaned copy went with it */
    CHECK(exists(ROOT "/audio/a.wav"));                                 /* the moved note still plays from it */
    CHECK(!A.has_now);

    /* a tape: Rename in the browser's row (Enter keeps it, Esc and an empty name do not change it) */
    CHECK(rclick(LH_TAPE, 1));
    CHECK(menu_is(MENU_LIB_TAPE, 4) && s->view_tape == s->tapes[1].id && s->focus == LF_LEFT &&
          !strcmp(m->item[0].name, "Rename") && !strcmp(m->item[1].name, "Export as one document\xE2\x80\xA6") &&
          !strcmp(m->item[2].name, "Copy to tape\xE2\x80\xA6") &&
          !strcmp(m->item[3].name, "Delete tape"));     /* no "Use proposed titles": none of its notes has one */
    pick(0);
    CHECK(s->edit == LE_RENAME && !strcmp(s->newtape.s, "Beta") && A.text_input);
    step();
    CHECK(hit(LH_RENAME, 0) != NULL);
    keys(SDLK_BACKSPACE, 4);
    text("Delta");
    key(SDLK_ESCAPE, 0);
    CHECK(s->edit == LE_NONE && tape_named("Beta") && !tape_named("Delta"));
    CHECK(rclick(LH_TAPE, 1));
    pick(0);
    keys(SDLK_BACKSPACE, 4);
    key(SDLK_RETURN, 0);
    CHECK(s->edit == LE_NONE && tape_named("Beta"));
    CHECK(rclick(LH_TAPE, 1));
    pick(0);
    keys(SDLK_BACKSPACE, 4);
    text("Delta ");
    click(LH_LIST, 0, 1);                                               /* a click elsewhere saves */
    CHECK(s->edit == LE_NONE && tape_named("Delta") && !tape_named("Beta") && s->n_notes == 2);

    /* Delete key: asks once, anything else takes it back; the browser's tape or the list's note */
    click(LH_TAPE, 1, 1);
    CHECK(s->focus == LF_LEFT);
    key(SDLK_DELETE, 0);
    CHECK(s->del_kind == DEL_TAPE && tape_named("Delta") && strstr(s->status, "press Delete again"));
    key(SDLK_F5, 0);
    CHECK(s->del_kind == DEL_NONE && !s->status[0]);
    key(SDLK_DELETE, 0);
    click(LH_TAPE, 1, 1);                                               /* a click takes it back too */
    CHECK(s->del_kind == DEL_NONE && tape_named("Delta"));
    key(SDLK_DELETE, 0);
    key(SDLK_DELETE, 0);
    CHECK(!tape_named("Delta") && s->n_tapes == 2 && !exists(ROOT "/audio/b.wav") && !exists(ROOT "/audio/a.wav"));
    CHECK(s->view == LV_TAPE && s->view_tape == s->tapes[0].id);

    /* Delete in the text boxes is for the text: no delete while editing */
    click(LH_TAPE, 1, 1);                                               /* Long, 40 notes */
    CHECK(s->n_notes == 40);
    key(SDLK_TAB, 0);
    CHECK(s->focus == LF_CENTRE);
    key(SDLK_E, 0);
    CHECK(s->edit == LE_DETAILS);
    key(SDLK_DELETE, 0);
    key(SDLK_DELETE, 0);
    CHECK(s->n_notes == 40 && s->del_kind == DEL_NONE);
    key(SDLK_ESCAPE, 0);
    key(SDLK_SLASH, 0);
    CHECK(s->focus == LF_SEARCH);
    key(SDLK_DELETE, 0);
    key(SDLK_DELETE, 0);
    CHECK(s->n_notes == 40 && s->del_kind == DEL_NONE);
    key(SDLK_ESCAPE, 0);

    /* the list's note by the key: Delete twice */
    CHECK(s->focus == LF_CENTRE);
    key(SDLK_DOWN, 0);
    int64_t gone = s->notes[1].id;
    key(SDLK_DELETE, 0);
    CHECK(note_there(gone) && s->del_kind == DEL_NOTE);
    key(SDLK_DELETE, 0);
    CHECK(!note_there(gone) && s->n_notes == 39 && s->cur == 1);

    /* a menu stays on the screen where the mouse is near the edge, at the biggest interface size too */
    key(SDLK_END, 0);
    step();
    CHECK(rclick(LH_ROW, s->cur) && menu_is(MENU_LIB_NOTE, 10));
    key(SDLK_ESCAPE, 0);
    app_set_size(&A, 2);
    step();
    key(SDLK_END, 0);
    step();
    CHECK(rclick(LH_ROW, s->cur) && menu_is(MENU_LIB_NOTE, 10));
    key(SDLK_ESCAPE, 0);
    CHECK(rclick(LH_TAPE, 1) && menu_is(MENU_LIB_TAPE, 4));
    key(SDLK_ESCAPE, 0);
    app_set_size(&A, 0);
    step();

    /* Preferences, Safety: with "Ask before deleting" off, one press of Delete deletes, and so does the
     * menu's first click */
    A.set.ask_delete = 0;
    click(LH_TAPE, 1, 1);
    key(SDLK_TAB, 0);
    step();
    {
        size_t had = s->n_notes;
        CHECK(s->focus == LF_CENTRE && had >= 2);
        int64_t first = s->notes[s->cur].id;
        key(SDLK_DELETE, 0);
        CHECK(!note_there(first) && s->n_notes == had - 1 && s->del_kind == DEL_NONE);
        step();
        int64_t next = s->notes[s->cur].id;
        CHECK(rclick(LH_ROW, s->cur) && menu_is(MENU_LIB_NOTE, 10));
        pick(9);
        CHECK(!note_there(next) && s->n_notes == had - 2);
    }
    A.set.ask_delete = 1;

    /* a tape whose recording waits in Review is not deleted */
    A.has_pending = 1;
    A.pending.tape_id = s->tapes[1].id;
    CHECK(rclick(LH_TAPE, 1));
    pick(3);
    pick(3);
    CHECK(tape_named("Long") && exists(ROOT "/audio/long.wav"));
    A.has_pending = 0;

    /* the tape by its menu: asked twice, its notes and sound file go, the view moves to the one left */
    CHECK(rclick(LH_TAPE, 1));
    pick(3);
    CHECK(menu_is(MENU_LIB_TAPE, 4) && !strcmp(m->item[3].name, "Click again to delete") && tape_named("Long"));
    pick(3);
    CHECK(!tape_named("Long") && s->n_tapes == 1 && !exists(ROOT "/audio/long.wav") && s->view == LV_TAPE &&
          s->view_tape == s->tapes[0].id);

    /* Preferences, Safety: with "Ask before deleting" off, the menu deletes a tape at the first click */
    A.set.ask_delete = 0;
    CHECK(s->n_tapes == 1 && rclick(LH_TAPE, 0));
    pick(3);
    CHECK(s->n_tapes == 0);
    A.set.ask_delete = 1;

    app_shutdown(&A);
    rm_tree(ROOT);
}

/* What plays and what is chosen apart: Space and the toolbar pause the note that plays, the player
 * bar's waveform moves in it and the Note panel's in the chosen one; a held key acts once; E and
 * Delete from the Inspector; E with notes picked; the browser's Home and End; an emptied line. */
static void test_play_apart(void)
{
    cleanup();
    rm_tree(ROOT);
    int64_t ids[4] = { 0 };
    make_library(ids);
    app_options o;
    memset(&o, 0, sizeof o);
    o.library = ROOT;
    o.settings_path = SETTINGS;
    o.headless = 1;
    o.width = 1440;
    o.height = 900;
    o.scale = 1;
    if (app_init(&A, &o) != 0) {
        puts("app_init failed");
        g_failures++;
        return;
    }
    libscreen *s = L();
    step();
    CHECK(s->view == LV_TAPE && s->n_notes == 3 && s->cur == 0);

    /* the first note plays, the second is chosen: Space pauses the first, the toolbar resumes... */
    key(SDLK_RETURN, 0);
    CHECK(wait_for(is_playing, WAIT_MS) && app_now_id(&A) == ids[0]);
    key(SDLK_DOWN, 0);
    CHECK(s->cur == 1 && app_now_id(&A) == ids[0] && is_playing());
    key(SDLK_SPACE, 0);
    CHECK(app_now_id(&A) == ids[0] && player_state(A.pl) == PL_PAUSED);
    /* ...a held Space (its repeats) does nothing more */
    SDL_Event e;
    SDL_zero(e);
    e.type = SDL_EVENT_KEY_DOWN;
    e.key.key = SDLK_SPACE;
    e.key.down = true;
    e.key.repeat = true;
    push(&e);
    CHECK(app_now_id(&A) == ids[0] && player_state(A.pl) == PL_PAUSED);
    app_play_pause(&A);
    CHECK(wait_for(is_playing, WAIT_MS));
    click(HIT_TP, TP_PLAY, 1);
    CHECK(app_now_id(&A) == ids[0] && player_state(A.pl) == PL_PAUSED);

    /* the player bar shows the first note: a click in its middle moves in it, not in the chosen one */
    step();
    click(LH_SCRUB, 0, 1);
    step();
    CHECK(app_now_id(&A) == ids[0] && app_now_pos(&A) > 0.4 * app_now_len(&A) && app_now_pos(&A) < 0.6 * app_now_len(&A));
    s->scrubbing = 0;

    /* the Note panel shows the chosen one: a click in its middle plays it from there */
    step();
    CHECK(click(LH_SCRUB, 1, 1));
    s->scrubbing = 0;
    CHECK(app_now_id(&A) == ids[1]);
    CHECK(wait_for(is_playing, WAIT_MS) && app_now_pos(&A) > 0.4 * app_now_len(&A));
    app_stop(&A);

    /* the Inspector clicked: E edits the title (not a line of the text), Delete asks for the note */
    step();
    click(LH_INSPECT, 0, 1);
    CHECK(s->focus == LF_RIGHT);
    key(SDLK_E, 0);
    CHECK(s->edit == LE_DETAILS && s->field == FD_TITLE);
    key(SDLK_ESCAPE, 0);
    CHECK(s->edit == LE_NONE);
    A.set.ask_delete = 1;
    key(SDLK_DELETE, 0);
    CHECK(s->del_kind == DEL_NOTE && s->del_id == ids[1]);
    e.key.key = SDLK_DELETE;                /* held: its repeats do not answer the question */
    push(&e);
    CHECK(note_there(ids[1]) && s->del_kind == DEL_NOTE);
    key(SDLK_ESCAPE, 0);
    CHECK(s->del_kind == DEL_NONE && note_there(ids[1]));
    /* a line of the text clicked: E corrects it */
    step();
    click(LH_LINE, 1, 1);
    app_stop(&A);
    key(SDLK_E, 0);
    CHECK(s->edit == LE_LINE && s->tr_cur == 1);
    /* emptied, the line is drawn empty (nothing else is drawn for it) */
    keys(SDLK_BACKSPACE, 5);
    key(SDLK_RETURN, 0);
    CHECK(s->edit == LE_NONE && s->n_segs == 2 && !s->segs[1].text[0]);
    step();

    /* several notes picked: E edits nothing it does not show */
    click(LH_ROW, 0, 1);
    click_mod(LH_ROW, 2, SDL_KMOD_SHIFT);
    CHECK(s->n_picks == 3);
    key(SDLK_E, 0);
    CHECK(s->edit == LE_NONE);
    text("ZZZ");
    key(SDLK_ESCAPE, 0);
    CHECK(s->n_picks == 0 && !strstr(s->notes[s->cur].title, "ZZZ"));

    /* the browser: End goes to its last row, Home to its first */
    step();
    click(LH_BROWSE, 0, 1);
    CHECK(s->focus == LF_LEFT);
    key(SDLK_END, 0);
    CHECK(s->view == LV_UNTAGGED);
    key(SDLK_HOME, 0);
    CHECK(s->view == LV_ALL);
    key(SDLK_PAGEDOWN, 0);
    CHECK(s->view != LV_ALL);

    app_stop(&A);
    app_shutdown(&A);
    rm_tree(ROOT);
}

int main(void)
{
    if (testdir_enter("test_ui") != 0) return 1;
    cleanup();
    int64_t ids[4] = { 0 };
    make_library(ids);

    /* in the environment as well: app_shutdown's SDL_Quit forgets the hints, and the tests after the
     * first one would open the desktop's display and sound when run without ctest */
    SDL_setenv_unsafe("SDL_VIDEO_DRIVER", "dummy", 1);
    SDL_setenv_unsafe("SDL_AUDIO_DRIVER", "dummy", 1);
    SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy");
    SDL_SetHint(SDL_HINT_AUDIO_DRIVER, "dummy");
    app_options o;
    memset(&o, 0, sizeof o);
    o.library = ROOT;
    o.settings_path = SETTINGS;
    o.headless = 1;
    o.width = 1440;
    o.height = 900;
    o.scale = 1;
    o.save_settings = 1;
    if (app_init(&A, &o) != 0) { puts("app_init failed"); app_shutdown(&A); return 1; }
    libscreen *s = L();
    step();

    /* starts on the first tape, focus in the centre */
    CHECK(s->view == LV_TAPE && s->n_notes == 3 && s->focus == LF_CENTRE);
    CHECK(s->n_tapes == 3 && !strcmp(s->tapes[0].name, "Alpha"));

    /* select another tape with the mouse, then back with the keys */
    click(LH_TAPE, 1, 1);
    CHECK(s->view == LV_TAPE && s->view_tape == s->tapes[1].id && s->n_notes == 1);
    CHECK(s->focus == LF_LEFT);
    key(SDLK_UP, 0);                                     /* the cursor walks the browser */
    CHECK(s->view_tape == s->tapes[0].id && s->n_notes == 3);
    key(SDLK_TAB, 0);
    CHECK(s->focus == LF_CENTRE);

    /* move the cursor */
    keys(SDLK_DOWN, 2);
    CHECK(s->cur == 2);
    key(SDLK_UP, 0);
    CHECK(s->cur == 1 && !strcmp(s->notes[1].title, "Second: draft"));
    CHECK(s->n_segs == 2 && s->side_k == 2 && s->side_n == 3);

    /* Enter plays the list from the cursor; the position comes from consumed audio */
    key(SDLK_RETURN, 0);
    CHECK(wait_for(pos_moving, WAIT_MS));
    CHECK(app_now_id(&A) == ids[1] && A.queue_n == 3 && A.queue_i == 1);
    CHECK(A.now_cleaned == 1);                          /* cleaned version preferred */
    CHECK_NEAR(player_len(A.pl), 6.0, 0.01);             /* the cleaned file is 6 s */

    /* space pauses: the position stops */
    key(SDLK_SPACE, 0);
    CHECK(player_state(A.pl) == PL_PAUSED);
    CHECK(player_rms_db(A.pl) <= -199 && player_level_db(A.pl) <= -199);   /* paused: no reading */
    double p0 = app_now_pos(&A);
    SDL_Delay(200);
    step();
    CHECK_NEAR(app_now_pos(&A), p0, 0.001);

    /* o switches to the original keeping the relative position */
    key(SDLK_O, 0);
    Uint64 end = SDL_GetTicks() + WAIT_MS;
    while (player_state(A.pl) == PL_LOADING && SDL_GetTicks() < end) app_step(&A, 10);
    CHECK(A.now_cleaned == 0 && player_state(A.pl) == PL_PAUSED);
    CHECK_NEAR(player_len(A.pl), 8.0, 0.01);
    CHECK_NEAR(app_now_pos(&A), p0 / 6.0 * 8.0, 0.05);

    /* the right arrow seeks 5 s; the toolbar's play key resumes */
    key(SDLK_RIGHT, 0);
    CHECK(app_now_pos(&A) > p0 / 6.0 * 8.0 + 4.9);
    click(HIT_TP, TP_PLAY, 1);
    CHECK(is_playing());

    /* at the end of a note the next one in the list plays, at the end of the list it stops */
    CHECK(wait_for(on_third, WAIT_MS));
    CHECK(app_now_id(&A) == ids[2]);
    app_seek(&A, 7.5);
    CHECK(wait_for(list_done, WAIT_MS));
    CHECK(A.queue_i == 2 && app_now_id(&A) == ids[2]);

    /* the toolbar's previous key goes back a note (not playing: it only picks
     * it), play plays it, stop goes back to its start */
    CHECK(s->cur == 2);
    click(HIT_TP, TP_PREV, 1);
    CHECK(s->cur == 1 && !is_playing());
    click(HIT_TP, TP_PLAY, 1);
    CHECK(wait_for(pos_moving, WAIT_MS) && app_now_id(&A) == ids[1]);
    click(HIT_TP, TP_STOP, 1);
    CHECK(!is_playing() && app_now_pos(&A) < 0.01);

    /* text: focus the inspector, pick the second line, Enter seeks there */
    key(SDLK_TAB, 0);
    CHECK(s->focus == LF_RIGHT);
    key(SDLK_DOWN, 0);
    CHECK(s->tr_cur == 1);
    key(SDLK_RETURN, 0);
    CHECK(wait_for(is_playing, WAIT_MS));
    CHECK(app_now_id(&A) == ids[1] && app_now_pos(&A) >= 3.99);
    click(HIT_TP, TP_STOP, 1);              /* else the list plays on and the selection follows it */
    CHECK(!is_playing() && s->cur == 1);

    /* c copies the text */
    key(SDLK_C, 0);
    char *clip = SDL_GetClipboardText();
    CHECK(clip && !strcmp(clip, "one\ntwo\n"));                  /* plain text */
    SDL_free(clip);
    CHECK(!strcmp(s->status, "copied 2 lines of text"));

    /* edit the title (Cyrillic), the tags and the recorded text in place */
    key(SDLK_TAB, 0);
    key(SDLK_TAB, 0);
    CHECK(s->focus == LF_CENTRE);
    key(SDLK_HOME, 0);
    CHECK(s->cur == 0);
    key(SDLK_E, 0);
    CHECK(s->edit == LE_DETAILS && s->field == FD_TITLE && A.text_input);
    keys(SDLK_BACKSPACE, 10);
    CHECK(s->fields[FD_TITLE].len == 0);
    text("\xD0\x9F\xD0\xB8\xD1\x81\xD1\x8C\xD0\xBC\xD0\xBE");         /* Письмо */
    text(" \xD0\xB4\xD0\xBE\xD0\xBC\xD0\xBE\xD0\xB9");                 /* " домой" */
    key(SDLK_LEFT, 0);
    key(SDLK_BACKSPACE, 0);                                             /* drop "о" before "й" */
    text("\xD0\xBE");                                                  /* and put it back */
    key(SDLK_TAB, 0);
    CHECK(s->field == FD_TAGS);
    text("\xD1\x81\xD0\xB5\xD0\xBC\xD1\x8C\xD1\x8F, letters");          /* семья, letters */
    key(SDLK_TAB, 0);
    CHECK(s->field == FD_RECORDED);
    text("1997");
    key(SDLK_RETURN, 0);
    CHECK(s->edit == LE_NONE && !A.text_input);
    lib_note n;
    CHECK(lib_note_get(A.lib, ids[0], &n) == TC_OK);
    CHECK(!strcmp(n.title, "\xD0\x9F\xD0\xB8\xD1\x81\xD1\x8C\xD0\xBC\xD0\xBE \xD0\xB4\xD0\xBE\xD0\xBC\xD0\xBE\xD0\xB9"));
    CHECK(!strcmp(n.recorded_text, "1997"));
    lib_note_clear(&n);
    char *csv = NULL;
    CHECK(lib_note_get_tags(A.lib, ids[0], &csv) == TC_OK && csv &&
          !strcmp(csv, "letters, \xD1\x81\xD0\xB5\xD0\xBC\xD1\x8C\xD1\x8F"));
    free(csv);
    CHECK(s->cur == 0 && !strcmp(s->notes[0].title, "\xD0\x9F\xD0\xB8\xD1\x81\xD1\x8C\xD0\xBC\xD0\xBE \xD0\xB4\xD0\xBE\xD0\xBC\xD0\xBE\xD0\xB9"));
    CHECK(s->n_tags == 3 && tag_index("\xD1\x81\xD0\xB5\xD0\xBC\xD1\x8C\xD1\x8F") >= 0);

    /* export: the folder the dialog would return arrives as an event; files are
     * "NN - title.wav", the cleaned version when there is one, names made safe */
    CHECK(SDL_CreateDirectory(ROOT "/export"));
    SDL_Event fe;
    SDL_zero(fe);
    fe.type = A.ev_folder;
    fe.user.data1 = SDL_strdup(ROOT "/export");
    push(&fe);
    CHECK(wait_for(export_done, WAIT_MS));
    CHECK(wav_frames(ROOT "/export/01 - \xD0\x9F\xD0\xB8\xD1\x81\xD1\x8C\xD0\xBC\xD0\xBE \xD0\xB4\xD0\xBE\xD0\xBC\xD0\xBE\xD0\xB9.wav") == 8 * RATE);
    CHECK(wav_frames(ROOT "/export/02 - Second_ draft.wav") == 6 * RATE);
    CHECK(wav_frames(ROOT "/export/03 - Third.wav") == 8 * RATE);
    char *txt = read_file(ROOT "/export/02 - Second_ draft.txt");    /* the text beside it */
    CHECK(txt && !strcmp(txt, "00:00  one\n00:04  two\n"));
    SDL_free(txt);
    txt = read_file(ROOT "/export/01 - \xD0\x9F\xD0\xB8\xD1\x81\xD1\x8C\xD0\xBC\xD0\xBE \xD0\xB4\xD0\xBE\xD0\xBC\xD0\xBE\xD0\xB9.txt");
    CHECK(txt == NULL);                                               /* none without text */
    SDL_free(txt);
    CHECK(!strcmp(s->status, "exported 3 notes to " ROOT "/export"));
    /* one that cannot be queued: Export does not stay "exporting", it says why */
    jobs *jq = A.jobs;
    A.jobs = NULL;                          /* jobs_submit refuses: done(NULL, data) */
    SDL_zero(fe);
    fe.type = A.ev_folder;
    fe.user.data1 = SDL_strdup(ROOT "/export");
    push(&fe);
    A.jobs = jq;
    CHECK(!s->exporting && !strcmp(s->status, "cannot export: out of memory"));
    /* a note's menu: Export this note exports that note alone, not the list */
    CHECK(rclick(LH_ROW, 1) && menu_is(MENU_LIB_NOTE, 10) && !strcmp(A.ui.menu.item[4].name, "Export this note"));
    pick(4);
    CHECK(!A.ui.menu.open && s->export_one == s->notes[1].id);
    CHECK(SDL_CreateDirectory(ROOT "/export1"));
    SDL_zero(fe);
    fe.type = A.ev_folder;
    fe.user.data1 = SDL_strdup(ROOT "/export1");
    push(&fe);
    CHECK(wait_for(export_done, WAIT_MS));
    CHECK(wav_frames(ROOT "/export1/01 - Second_ draft.wav") == 6 * RATE);
    CHECK(wav_frames(ROOT "/export1/02 - Third.wav") < 0 && wav_frames(ROOT "/export1/01 - Third.wav") < 0 &&
          wav_frames(ROOT "/export1/02 - Second_ draft.wav") < 0);
    CHECK(!strcmp(s->status, "exported 1 note to " ROOT "/export1") && s->export_one == 0);
    key(SDLK_HOME, 0);                                                  /* back on the first note */
    CHECK(s->cur == 0 && s->focus == LF_CENTRE);

    /* Preferences, Export: FLAC, subtitles (SRT, VTT) instead of the plain text, the names from a pattern,
     * straight into the export folder without a dialog */
    A.set.export_format = AF_FLAC;
    A.set.export_txt = 0;
    A.set.export_srt = 1;
    A.set.export_vtt = 1;
    A.set.export_ask = 0;
    snprintf(A.set.export_name, sizeof A.set.export_name, "{tape} {side}{n} {title}");
    CHECK(app_set_export_dir(&A, ROOT "/export2") == 0);
    key(SDLK_X, 0);
    CHECK(wait_for(export_done, WAIT_MS));
    CHECK(!strcmp(s->status, "exported 3 notes to " ROOT "/export2"));
    CHECK(wav_frames(ROOT "/export2/Alpha A02 Second_ draft.flac") == 6 * RATE);
    CHECK(wav_frames(ROOT "/export2/Alpha A03 Third.flac") == 8 * RATE);
    CHECK(!exists(ROOT "/export2/Alpha A02 Second_ draft.txt") && !exists(ROOT "/export2/Alpha A02 Second_ draft.flac.tmp.wav"));
    txt = read_file(ROOT "/export2/Alpha A02 Second_ draft.srt");
    CHECK(txt && !strcmp(txt, "1\n00:00:00,000 --> 00:00:03,000\none\n\n2\n00:00:04,000 --> 00:00:08,000\ntwo\n\n"));
    SDL_free(txt);
    txt = read_file(ROOT "/export2/Alpha A02 Second_ draft.vtt");
    CHECK(txt && !strcmp(txt, "WEBVTT\n\n00:00:00.000 --> 00:00:03.000\none\n\n00:00:04.000 --> 00:00:08.000\ntwo\n\n"));
    SDL_free(txt);
    /* MP3 does not take 8 kHz: those go as WAV, and it says so; a name without {n} is made unique */
    A.set.export_format = AF_MP3;
    A.set.export_srt = A.set.export_vtt = 0;
    snprintf(A.set.export_name, sizeof A.set.export_name, "{tape}");
    CHECK(app_set_export_dir(&A, ROOT "/export3") == 0);
    key(SDLK_X, 0);
    CHECK(wait_for(export_done, WAIT_MS));
    CHECK(strstr(s->status, "exported 3 notes to " ROOT "/export3") && strstr(s->status, "3 as WAV"));
    CHECK(wav_frames(ROOT "/export3/Alpha.wav") > 0 && wav_frames(ROOT "/export3/Alpha (2).wav") > 0 &&
          wav_frames(ROOT "/export3/Alpha (3).wav") > 0);
    {
        settings d;
        settings_default(&d);
        A.set.export_format = d.export_format;
        A.set.export_txt = d.export_txt;
        A.set.export_ask = d.export_ask;
        snprintf(A.set.export_name, sizeof A.set.export_name, "%s", d.export_name);
        app_set_export_dir(&A, "");
    }

    /* Esc cancels an edit */
    key(SDLK_E, 0);
    text("zzz");
    key(SDLK_ESCAPE, 0);
    CHECK(s->edit == LE_NONE && lib_note_get(A.lib, ids[0], &n) == TC_OK && strstr(n.title, "zzz") == NULL);
    lib_note_clear(&n);

    /* no speech model: the button says so; nothing is queued */
    CHECK(!app_has_model(&A));
    click(LH_LIST, 0, 1);
    CHECK(s->focus == LF_CENTRE && s->cur == 0);
    click(LH_TX, 0, 1);
    CHECK(strstr(A.notice, "no speech model installed") && tr_note_state(A.tr, ids[0], NULL) == TR_NONE);

    /* a text line edited in place (Cyrillic): saved, and search follows it */
    key(SDLK_DOWN, 0);
    CHECK(s->cur == 1 && s->n_segs == 2);
    click(LH_INSPECT, 0, 1);
    key(SDLK_DOWN, 0);
    CHECK(s->focus == LF_RIGHT && s->tr_cur == 1);
    key(SDLK_E, 0);
    CHECK(s->edit == LE_LINE && A.text_input && !strcmp(s->line.s, "two"));
    keys(SDLK_BACKSPACE, 3);
    text("\xD0\xB4\xD0\xB2\xD0\xB0\xD0\xB6\xD0\xB4\xD1\x8B");          /* дважды */
    key(SDLK_RETURN, 0);
    CHECK(s->edit == LE_NONE && !A.text_input);
    lib_segment *sg = NULL;
    size_t nsg = 0;
    CHECK(lib_transcript_get(A.lib, ids[1], &sg, &nsg) == TC_OK && nsg == 2);
    if (nsg == 2) CHECK(!strcmp(sg[0].text, "one") && !strcmp(sg[1].text, "\xD0\xB4\xD0\xB2\xD0\xB0\xD0\xB6\xD0\xB4\xD1\x8B"));
    lib_transcript_free(sg, nsg);
    CHECK(s->cur == 1 && s->tr_cur == 1 && s->n_segs == 2);          /* the cursor stays on the line */
    int64_t *found = NULL;
    size_t nfound = 0;
    CHECK(lib_search(A.lib, "\xD0\xB4\xD0\xB2\xD0\xB0\xD0\xB6", &found, &nfound) == TC_OK && nfound == 1 &&
          found[0] == ids[1]);
    free(found);
    CHECK(lib_search(A.lib, "two", &found, &nfound) == TC_OK && nfound == 0);
    free(found);
    key(SDLK_E, 0);
    text("x");
    key(SDLK_ESCAPE, 0);                                                /* Esc keeps the line */
    CHECK(s->edit == LE_NONE && s->n_segs == 2 &&
          !strcmp(s->segs[1].text, "\xD0\xB4\xD0\xB2\xD0\xB0\xD0\xB6\xD0\xB4\xD1\x8B"));

    /* the text's layout (its lines' rows are kept from frame to frame) follows an edited line at
     * once: a long one takes more rows, and back */
    {
        float h0 = s->tr_content_h;
        CHECK(h0 > 0 && s->r_text.w > 100);
        const char *longline = "a much longer line now, which goes on and on past the width of the text pane so that "
                               "it has to wrap onto a second row and very likely a third one as well, and then some";
        key(SDLK_E, 0);
        keys(SDLK_BACKSPACE, 6);
        text(longline);
        key(SDLK_RETURN, 0);
        step();
        CHECK(s->edit == LE_NONE && s->n_segs == 2 && !strcmp(s->segs[1].text, longline));
        /* every line wrapped afresh, as the pane does it */
        float lw = s->r_text.w - 46 - (s->r_text.w > 420 ? 70 : 0), want = 0;
        for (size_t i = 0; i < s->n_segs; i++) {
            int rows = ui_wrap(&A.ui, ui_body(&A.ui), s->segs[i].text, lw, NULL, 0);
            want += (float)(rows < 1 ? 1 : rows) * 16 + (i ? 6 : 0);
        }
        CHECK(ui_wrap(&A.ui, ui_body(&A.ui), longline, lw, NULL, 0) >= 2);
        CHECK(s->tr_content_h > h0 + 15 && fabsf(s->tr_content_h - want) < 0.01f);
        key(SDLK_E, 0);
        keys(SDLK_BACKSPACE, (int)strlen(longline));
        text("\xD0\xB4\xD0\xB2\xD0\xB0\xD0\xB6\xD0\xB4\xD1\x8B");
        key(SDLK_RETURN, 0);
        step();
        CHECK(s->edit == LE_NONE && !strcmp(s->segs[1].text, "\xD0\xB4\xD0\xB2\xD0\xB0\xD0\xB6\xD0\xB4\xD1\x8B"));
        CHECK(fabsf(s->tr_content_h - h0) < 0.01f);
    }

    /* Quality drop-down: a "model" file that is not one is the Quick one; the
     * runs fail with a readable message and leave the text alone */
    CHECK(SDL_CreateDirectory(ROOT "/models"));
    SDL_IOStream *io = SDL_IOFromFile(ROOT "/models/ggml-tiny.bin", "wb");
    CHECK(io && SDL_WriteIO(io, "not a whisper model at all", 26) == 26);
    if (io) SDL_CloseIO(io);
    click(LH_DD_QUALITY, 0, 1);
    CHECK(A.ui.menu.open && A.ui.menu.id == MENU_QUALITY && A.ui.menu.n == Q_COUNT);
    float mx, my;
    menu_row(Q_QUICK, &mx, &my);
    click_at(mx, my, 1);
    CHECK(!A.ui.menu.open);
    CHECK(app_has_model(&A) && strstr(A.model_path, "ggml-tiny.bin") && strstr(A.set.model_path, "ggml-tiny.bin"));
    CHECK(app_quality(&A) == Q_QUICK);
    tr_hold(A.tr, 1);
    click(LH_LIST, 0, 1);
    key(SDLK_HOME, 0);
    key(SDLK_T, 0);
    CHECK(tr_note_state(A.tr, ids[0], NULL) == TR_QUEUED);
    click(LH_TX, 0, 1);                                                 /* again: cancelled */
    CHECK(tr_note_state(A.tr, ids[0], NULL) == TR_NONE);
    key(SDLK_T, SDL_KMOD_LSHIFT);                                       /* every note without text */
    CHECK(tr_note_state(A.tr, ids[0], NULL) == TR_QUEUED && tr_note_state(A.tr, ids[1], NULL) == TR_NONE &&
          tr_note_state(A.tr, ids[2], NULL) == TR_QUEUED);
    int tk = 0, tn = 0;
    CHECK(tr_busy(A.tr, &tk, &tn, NULL) && tk == 1 && tn == 2);
    key(SDLK_DOWN, 0);
    key(SDLK_T, 0);                                                     /* it has text: asks */
    CHECK(s->confirm_id == ids[1] && tr_note_state(A.tr, ids[1], NULL) == TR_NONE);
    key(SDLK_DOWN, 0);
    key(SDLK_UP, 0);
    click(LH_LIST, 0, 1);                                               /* a click elsewhere forgets it */
    CHECK(s->confirm_id == 0 && tr_note_state(A.tr, ids[1], NULL) == TR_NONE);
    key(SDLK_T, 0);
    key(SDLK_T, 0);                                                     /* asked and confirmed */
    CHECK(s->confirm_id == 0 && tr_note_state(A.tr, ids[1], NULL) == TR_QUEUED);
    tr_hold(A.tr, 0);
    CHECK(wait_for(tr_idle, WAIT_MS));
    step();
    CHECK(strstr(A.notice, "ggml-tiny.bin is not a whisper model") != NULL);
    CHECK(lib_transcript_get(A.lib, ids[1], &sg, &nsg) == TC_OK && nsg == 2);
    lib_transcript_free(sg, nsg);
    CHECK(lib_note_get(A.lib, ids[0], &n) == TC_OK && !n.has_transcript && !n.transcript_at);
    lib_note_clear(&n);

    /* Language drop-down: Esc closes it, a click outside closes it, a choice
     * closes it; "More languages…" opens the whole list at the same place */
    click(LH_DD_LANG, 0, 1);
    CHECK(A.ui.menu.open && A.ui.menu.id == MENU_LANG && A.ui.menu.n == 6);
    CHECK(!strcmp(A.ui.menu.item[0].name, "Auto") && !strncmp(A.ui.menu.item[5].name, "More languages\xE2\x80\xA6 (", 19));
    key(SDLK_ESCAPE, 0);
    CHECK(!A.ui.menu.open && s->view == LV_TAPE);
    click(LH_DD_LANG, 0, 1);
    CHECK(A.ui.menu.open);
    click_at(5, A.lh - 5, 1);                                           /* outside: only closes */
    CHECK(!A.ui.menu.open && s->cur == 1);
    click(LH_DD_LANG, 0, 1);
    menu_row(1, &mx, &my);                                              /* Russian */
    click_at(mx, my, 1);
    CHECK(!A.ui.menu.open && !strcmp(A.set.language, "ru"));
    click(LH_DD_LANG, 0, 1);
    float ax = A.ui.menu.ax, ay = A.ui.menu.ay;
    menu_row(5, &mx, &my);                                              /* More languages… */
    click_at(mx, my, 1);
    CHECK(A.ui.menu.open && A.ui.menu.id == MENU_LANG && A.ui.menu.n > 50);
    step();
    /* from the same drop-down; the longer list may shift left to stay in the window */
    CHECK_NEAR(A.ui.menu.ax, ax, 0.5);
    CHECK_NEAR(A.ui.menu.ay, ay, 0.5);
    CHECK(A.ui.menu.x >= 0 && A.ui.menu.x + A.ui.menu.w <= A.lw);
    /* the keys move in the whole list; Enter chooses */
    key(SDLK_DOWN, 0);
    key(SDLK_RETURN, 0);
    CHECK(!A.ui.menu.open && strcmp(A.set.language, "ru") != 0);
    click(LH_DD_LANG, 0, 1);
    menu_row(0, &mx, &my);                                              /* Auto */
    click_at(mx, my, 1);
    CHECK(!strcmp(A.set.language, "auto"));
    click(LH_DD_LANG, 0, 1);
    menu_row(1, &mx, &my);
    click_at(mx, my, 1);
    CHECK(!strcmp(A.set.language, "ru"));

    /* the Play through drop-down near the bottom opens upwards */
    click(LH_DD_OUT, 0, 1);
    CHECK(A.ui.menu.open && A.ui.menu.id == MENU_OUTPUT);
    step();
    CHECK(A.ui.menu.y + A.ui.menu.h <= A.ui.menu.ay + 1);
    key(SDLK_ESCAPE, 0);
    CHECK(!A.ui.menu.open);

    /* live search over all tapes, Russian prefix; Esc clears and restores the tape */
    key(SDLK_SLASH, 0);
    CHECK(s->focus == LF_SEARCH && A.text_input);
    text("\xD0\xB4\xD0\xBE\xD0\xBC");                                   /* дом */
    CHECK(s->view != LV_SEARCH);                                        /* not while typing */
    search_settle();
    CHECK(s->view == LV_SEARCH && s->n_notes == 1 && s->notes[0].id == ids[0]);
    key(SDLK_BACKSPACE, 0);
    key(SDLK_BACKSPACE, 0);
    key(SDLK_BACKSPACE, 0);
    CHECK(s->view != LV_SEARCH && s->n_notes == 3);                     /* empty query: back */
    text("beta");
    key(SDLK_RETURN, 0);                                                /* Enter: at once, to the list */
    CHECK(s->view == LV_SEARCH && s->n_notes == 1 && s->notes[0].id == ids[3] && s->focus == LF_CENTRE);
    key(SDLK_SLASH, 0);
    key(SDLK_ESCAPE, 0);
    CHECK(s->view == LV_TAPE && s->view_tape == s->tapes[0].id && s->n_notes == 3 && s->search.len == 0);
    CHECK(s->focus == LF_CENTRE && !A.text_input);

    /* tag filter across tapes */
    click(LH_TAG, tag_index("letters"), 1);
    CHECK(s->view == LV_TAG && s->n_notes == 1 && s->notes[0].id == ids[0]);
    /* its tape as lanes: the other notes there are on it too, and clicking one opens the tape at it */
    step();
    CHECK(s->map_tape == s->notes[0].tape_id && s->n_map == 3 && hit(LH_CLIP, 1));
    {
        int64_t other = s->map[1].id, tape = s->map_tape;
        CHECK(other != ids[0]);
        click(LH_CLIP, 1, 1);
        CHECK(s->view == LV_TAPE && s->view_tape == tape && s->notes[s->cur].id == other);
    }
    click(LH_TAG, tag_index("letters"), 1);
    CHECK(s->view == LV_TAG && s->n_notes == 1);
    click(LH_UNTAGGED, 0, 1);
    CHECK(s->view == LV_UNTAGGED && s->n_notes == (size_t)s->n_untagged && s->n_untagged == 42);
    click(LH_ALL, 0, 1);
    CHECK(s->view == LV_ALL && s->n_notes == 44);

    /* new tape: Esc cancels, Enter creates an MC-60 tape and shows it */
    click(LH_NEWTAPE, 0, 1);
    CHECK(s->edit == LE_NEWTAPE && !strcmp(s->newtape.s, "Tape 04"));
    text("x");
    key(SDLK_ESCAPE, 0);
    CHECK(s->edit == LE_NONE && s->n_tapes == 3);
    click(LH_NEWTAPE, 0, 1);
    keys(SDLK_BACKSPACE, 7);
    text("\xD0\x93\xD0\xB0\xD0\xBC\xD0\xBC\xD0\xB0");                   /* Гамма */
    key(SDLK_RETURN, 0);
    CHECK(s->edit == LE_NONE && s->n_tapes == 4);
    lib_tape *tapes;
    size_t nt;
    CHECK(lib_tapes_list(A.lib, &tapes, &nt) == TC_OK && nt == 4);
    if (nt == 4) {
        CHECK(!strcmp(tapes[3].name, "\xD0\x93\xD0\xB0\xD0\xBC\xD0\xBC\xD0\xB0") && !strcmp(tapes[3].cassette, "MC-60"));
        CHECK(s->view == LV_TAPE && s->view_tape == tapes[3].id && s->n_notes == 0);
    }
    lib_tapes_free(tapes, nt);

    /* a long list scrolls to keep the cursor visible; the wheel scrolls */
    click(LH_TAPE, 2, 1);
    CHECK(s->n_notes == 40);
    key(SDLK_TAB, 0);
    CHECK(s->focus == LF_CENTRE);
    key(SDLK_END, 0);
    step();
    CHECK(s->cur == 39 && s->top > 0 && s->cur >= s->top && s->cur < s->top + s->rows);
    int top = s->top;
    wheel(s->r_list.x + 100, s->r_list.y + s->r_list.h / 2, 1);
    step();
    CHECK(s->top == top - 3);
    /* a touchpad's small turns (a tenth of a notch) add up: none is lost, and it stops at the ends */
    {
        float lx = s->r_list.x + 100, ly = s->r_list.y + s->r_list.h / 2;
        top = s->top;
        for (int k = 0; k < 3; k++) wheel_f(lx, ly, 0.1f, 0);
        CHECK(s->top == top);                                 /* 0.9 of a row so far */
        wheel_f(lx, ly, 0.1f, 0);
        CHECK(s->top == top - 1);
        for (int k = 0; k < 6; k++) wheel_f(lx, ly, 0.1f, 0);
        CHECK(s->top == top - 3);                             /* ten of them: a notch, 3 rows */
        wheel_f(lx, ly, 1, SDL_KMOD_LCTRL);                   /* Ctrl+wheel: zooms, and there is nothing to zoom */
        CHECK(s->top == top - 3);
        for (int k = 0; k < 400; k++) wheel_f(lx, ly, 0.1f, 0);
        CHECK(s->top == 0);
        for (int k = 0; k < 600; k++) wheel_f(lx, ly, -0.1f, 0);
        step();
        CHECK(s->top == (int)s->n_notes - s->rows);
        key(SDLK_END, 0);
        step();
    }
    key(SDLK_PAGEUP, 0);
    CHECK(s->cur == 39 - (s->rows - 1) && s->cur >= s->top);
    /* double click plays from that row */
    step();
    click(LH_ROW, s->top, 2);
    CHECK(wait_for(is_playing, WAIT_MS) && A.queue_n == 40 && A.queue_i == (size_t)s->top);

    /* the Volume knob: the wheel turns it a step, a drag sideways or upwards
     * turns it, a double click goes back to the starting value */
    const ui_hitbox *kh = hit(LH_VOLUME, 0);
    CHECK(kh != NULL);
    if (kh) {
        int v0 = A.set.volume;
        float kx = kh->x + kh->w / 2, ky = kh->y + kh->h / 2;
        wheel(kx, ky, -1);
        CHECK(A.set.volume == v0 - 5);
        SDL_Event e;
        SDL_zero(e);
        e.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
        e.button.button = SDL_BUTTON_LEFT;
        e.button.down = true;
        e.button.clicks = 1;
        e.button.x = kx;
        e.button.y = ky;
        push(&e);
        SDL_zero(e);
        e.type = SDL_EVENT_MOUSE_MOTION;
        e.motion.x = kx + 32;                                           /* 32 px right: +20 % */
        e.motion.y = ky;
        push(&e);
        CHECK(A.set.volume == v0 - 5 + 20);
        e.motion.x = kx + 32;
        e.motion.y = ky - 16;                                           /* and 16 px up: +10 % */
        push(&e);
        CHECK(A.set.volume == v0 - 5 + 30);
        SDL_zero(e);
        e.type = SDL_EVENT_MOUSE_BUTTON_UP;
        e.button.button = SDL_BUTTON_LEFT;
        e.button.x = kx + 32;
        e.button.y = ky - 16;
        push(&e);
        CHECK(!A.ui.drag);
        click_at(kx, ky, 2);
        CHECK(A.set.volume == 67);
        click_at(kx, ky, 1);                                            /* a click alone keeps it */
        CHECK(A.set.volume == 67);
        wheel(kx, ky, -1);
        wheel(kx, ky, -1);
        CHECK(A.set.volume == 57);
        /* a touchpad's small turns: a step for each notch's worth, none for less, in one batch of
         * events as well (no runaway, nothing lost); two notches before it is drawn again: two steps */
        for (int k = 0; k < 9; k++) wheel_f(kx, ky, 0.1f, 0);
        CHECK(A.set.volume == 57);
        wheel_f(kx, ky, 0.1f, 0);
        CHECK(A.set.volume == 62);
        SDL_Event we;
        SDL_zero(we);
        we.type = SDL_EVENT_MOUSE_WHEEL;
        we.wheel.mouse_x = kx;
        we.wheel.mouse_y = ky;
        we.wheel.y = -0.1f;
        for (int k = 0; k < 25; k++) SDL_PushEvent(&we);
        step();
        CHECK(A.set.volume == 52);
        we.wheel.y = 1;
        SDL_PushEvent(&we);
        SDL_PushEvent(&we);
        step();
        CHECK(A.set.volume == 62);
        wheel_f(kx, ky, -0.5f, 0);                            /* the other way: starts afresh */
        wheel_f(kx, ky, -0.5f, 0);
        CHECK(A.set.volume == 57);
        wheel_f(kx, ky, 1, SDL_KMOD_LCTRL);                   /* Ctrl+wheel does not turn it */
        CHECK(A.set.volume == 57);
    }

    /* a tooltip that came due while the last frame was drawn (slow drawing, a busy computer): the
     * wait for the next one is short, not some 49 days, which was a wait for events alone (the
     * timer below ends that one) */
    {
        Uint64 t = SDL_GetTicks();
        if (t < 2000) {
            SDL_Delay((Uint32)(2000 - t));
            t = SDL_GetTicks();
        }
        A.wake_at = 0;
        A.ui.tip_id = LH_ROW;
        A.ui.tip_show = 0;
        A.ui.now = t - 2000;                /* the last frame began then, the pointer came in then */
        A.ui.tip_since = A.ui.now;          /* due a moment after (the delay is under 2 s) */
        SDL_TimerID guard = SDL_AddTimer(5000, wake_guard, NULL);
        CHECK(app_step(&A, -1) == 1);
        Uint64 took = SDL_GetTicks() - t;
        SDL_RemoveTimer(guard);
        printf("a tooltip due before the wait: the step took %llu ms\n", (unsigned long long)took);
        CHECK(took < 4000);
        CHECK(A.wake_at == 0 || A.wake_at < SDL_GetTicks() + 24 * 3600 * 1000ull);
    }

    /* Ctrl+Q quits */
    SDL_Event q;
    SDL_zero(q);
    q.type = SDL_EVENT_KEY_DOWN;
    q.key.key = SDLK_Q;
    q.key.mod = T_KMOD_CMD;
    q.key.down = true;
    SDL_PushEvent(&q);
    CHECK(app_step(&A, 0) == 0 && A.quit);
    app_shutdown(&A);

    /* settings were written: volume, language, model */
    settings st;
    CHECK(settings_load(&st, SETTINGS) == 0);
    CHECK(st.volume == 57 && st.win_w == 1440 && st.win_h == 900);
    CHECK(!strcmp(st.language, "ru") && strstr(st.model_path, "ggml-tiny.bin") && st.tr_after_save == 1);
    CHECK(strstr(st.root, ROOT) != NULL);

    cleanup();
    test_cassette();
    test_record_steps();
    test_cassette_tape();
    test_context();
    test_list();
    test_stale_clicks();
    test_play_apart();
    testdir_leave();
    TEST_DONE();
}
