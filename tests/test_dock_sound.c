/* The dock's sound, driven headless with lists of recording devices of the test's own (none is a
 * device, none is opened: app_set_fake_inputs, SDL's dummy audio): Record takes the dock's sound by
 * itself when it appears and says so; another input chosen while it is there stays (kept in the
 * settings) until the dock's sound goes and comes again; when it goes the input chosen before is the
 * input again; never while recording (after it, then); From shows it as "Tapes Dock" with "dock";
 * old settings files (the dock's sound chosen by its system name, no input_dock line) load; the
 * Dock view's Sound row in its states, with Use it. */
#include <stdlib.h>
#include <string.h>

#include <SDL3/SDL.h>

#include "app.h"
#include "common.h"
#include "dock_screen.h"
#include "dockname.h"
#include "record_screen.h"
#include "testdir.h"
#include "testutil.h"

#define ROOT "test_dock_sound_tmp"
#define SETTINGS ROOT "/settings.txt"

#define BUILTIN "Built-in Audio Analog Stereo"
#define USBMIC "USB PnP Sound Device Mono"
#define DOCK_PW "Tapes Dock Mono"               /* PipeWire's name for it */
#define DOCK_WIN "Line (Tapes Dock)"            /* Windows' */

static app A;

static void start_app(const char *inputs)
{
    app_options o;
    memset(&o, 0, sizeof o);
    o.library = ROOT;
    o.settings_path = SETTINGS;
    o.headless = 1;
    o.width = 1600;
    o.height = 1000;
    o.scale = 1;
    o.save_settings = 1;
    o.virtual_input = 1;
    o.fake_inputs = inputs;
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

/* The system's list changes to these names, as when a device is plugged in or out: SDL says so with
 * an event. */
static void devices(const char *names, int added)
{
    app_set_fake_inputs(&A, names);
    SDL_Event e;
    SDL_zero(e);
    e.type = added ? SDL_EVENT_AUDIO_DEVICE_ADDED : SDL_EVENT_AUDIO_DEVICE_REMOVED;
    e.adevice.recording = true;
    e.adevice.which = 1001;
    push(&e);
    step();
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

/* The strings drawn in one frame. */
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

static int file_has(const char *s)
{
    size_t n = 0;
    char *t = testdir_load(SETTINGS, &n);
    int ok = t && strstr(t, s) != NULL;
    SDL_free(t);
    return ok;
}

static void write_settings(const char *text)
{
    SDL_CreateDirectory(ROOT);
    SDL_IOStream *f = SDL_IOFromFile(SETTINGS, "wb");
    if (!f) {
        puts("cannot write the settings");
        exit(1);
    }
    SDL_WriteIO(f, text, strlen(text));
    SDL_CloseIO(f);
}

/* The menu From opens, its rows; index of the row named name, -1 none. */
static int from_row(const char *name, const char **info, int *checked)
{
    if (!record_open_menu(&A, "input")) return -2;
    step();
    const ui_menu *m = &A.ui.menu;
    int at = -1;
    for (int i = 0; i < m->n; i++)
        if (!strcmp(m->item[i].name, name)) {
            at = i;
            if (info) *info = m->item[i].info;
            if (checked) *checked = m->sel == i;
        }
    return at;
}

/* Chooses row i of the open menu, as a click does. */
static void choose_row(int i)
{
    const ui_menu *m = &A.ui.menu;
    int id = m->id, arg = m->arg;
    ui_menu_close(&A.ui);
    A.screens[A.cur]->choose(&A, A.state[A.cur], id, arg, i);
    step();
}

static void auto_switch(void)
{
    start_app(BUILTIN ";" USBMIC);
    record_select(&A, 0, 'A', 2.4);
    app_set_tab(&A, TAB_RECORD);
    step();
    CHECK(A.input_dock == -1 && !A.input_on_dock && !strcmp(A.input_name, BUILTIN));

    /* the dock is plugged in: its sound is Record's input, said in a notice, shown as "Tapes Dock" */
    devices(BUILTIN ";" USBMIC ";" DOCK_PW, 1);
    CHECK(A.input_dock == 2 && A.input_on_dock && A.input_sel == 2);
    CHECK(!strcmp(A.input_name, DOCKNAME));
    CHECK(strstr(notice(), "Input: Tapes Dock (the dock's sound)") != NULL);
    CHECK(!A.set.input[0] && !A.set.input_dock_skip);  /* nothing chosen by hand */
    CHECK(drawn("Tapes Dock\n"));                      /* From */
    const char *info = NULL;
    int checked = 0;
    CHECK(from_row(DOCKNAME, &info, &checked) == 2 && info && !strcmp(info, "dock") && checked);
    CHECK(from_row(DOCK_PW, NULL, NULL) == -1);         /* not by the system's name */
    CHECK(from_row(BUILTIN, &info, &checked) == 0 && !strcmp(info, "system default") && !checked);

    /* another input by hand while it is there: it stays, also over a device coming and going */
    choose_row(1);
    CHECK(!A.input_on_dock && A.input_sel == 1 && !strcmp(A.input_name, USBMIC));
    CHECK(A.set.input_dock_skip && !strcmp(A.set.input, USBMIC));
    CHECK(file_has("input=" USBMIC "\n") && file_has("input_dock=skip\n"));
    devices(BUILTIN ";" USBMIC ";" DOCK_PW ";Webcam Mono", 1);
    CHECK(!A.input_on_dock && !strcmp(A.input_name, USBMIC));
    devices(BUILTIN ";" USBMIC ";" DOCK_PW, 0);
    CHECK(!A.input_on_dock && !strcmp(A.input_name, USBMIC));
    /* the Dock view: there, Record uses another, Use it */
    app_set_tab(&A, TAB_DOCK);
    step();
    CHECK(drawn("Tapes Dock" DOT "there, Record uses USB") && has_hit(DH_SOUND_USE, 0));   /* the name cut to fit */
    click(DH_SOUND_USE, 0);
    CHECK(A.input_on_dock && !A.set.input_dock_skip && !strcmp(A.input_name, DOCKNAME));
    CHECK(!strcmp(A.set.input, USBMIC) && file_has("input_dock=auto\n"));   /* the one before it stays */
    CHECK(drawn("Tapes Dock" DOT "in use by Record") && !has_hit(DH_SOUND_USE, 0));

    /* it goes: the input chosen before is the input again, and said */
    devices(BUILTIN ";" USBMIC, 0);
    CHECK(A.input_dock == -1 && !A.input_on_dock && !strcmp(A.input_name, USBMIC));
    CHECK(strstr(notice(), "the dock's sound went away") != NULL);
    CHECK(drawn("not found: is the dock's USB socket plugged in?") && !has_hit(DH_SOUND_USE, 0));

    /* chosen by hand, then unplugged and plugged in again: taken again */
    app_set_tab(&A, TAB_RECORD);
    step();
    devices(BUILTIN ";" USBMIC ";" DOCK_WIN, 1);
    CHECK(A.input_on_dock);
    CHECK(from_row(USBMIC, NULL, NULL) == 1);
    choose_row(1);
    CHECK(!A.input_on_dock && A.set.input_dock_skip);
    devices(BUILTIN ";" USBMIC, 0);
    CHECK(!A.set.input_dock_skip && file_has("input_dock=auto\n"));     /* gone: the next time it is taken */
    devices(BUILTIN ";" USBMIC ";" DOCK_WIN, 1);
    CHECK(A.input_on_dock && !strcmp(A.input_name, DOCKNAME));
    /* choosing it in From is the same as Use it: the input chosen before stays the one to go back to */
    CHECK(from_row(USBMIC, NULL, NULL) == 1);
    choose_row(1);
    CHECK(from_row(DOCKNAME, NULL, NULL) == 2);
    choose_row(2);
    CHECK(A.input_on_dock && !A.set.input_dock_skip && !strcmp(A.set.input, USBMIC));

    /* gone while nothing was chosen by hand: the system default */
    A.set.input[0] = 0;
    devices(BUILTIN, 0);
    CHECK(A.input_sel == 0 && !strcmp(A.input_name, BUILTIN) && !A.input_missing[0]);

    /* never while recording: after it */
    CHECK(record_start(&A) == 0);
    record_feed_demo(&A, 2);
    CHECK(app_recording(&A) && record_input_held(&A));
    devices(BUILTIN ";" DOCK_PW, 1);
    CHECK(A.input_dock == 1 && !A.input_on_dock && A.input_dock_wait && !strcmp(A.input_name, BUILTIN));
    app_set_tab(&A, TAB_DOCK);
    step();
    CHECK(drawn("Tapes Dock" DOT "Record takes it after the recording") && !has_hit(DH_SOUND_USE, 0));
    CHECK(app_use_dock_input(&A) != 0 && !A.input_on_dock);   /* Use it is refused too */
    step();
    CHECK(!A.input_on_dock);
    app_set_tab(&A, TAB_RECORD);
    step();
    record_discard(&A);
    step();
    step();
    CHECK(!app_recording(&A) && A.input_on_dock && !A.input_dock_wait && !strcmp(A.input_name, DOCKNAME));
    CHECK(strstr(notice(), "Input: Tapes Dock") != NULL);
    /* nor while the input is heard (Listen: Always) */
    devices(BUILTIN, 0);
    A.set.rec_speakers = 2;
    step();
    CHECK(record_input_held(&A));
    devices(BUILTIN ";" DOCK_PW, 1);
    CHECK(!A.input_on_dock && A.input_dock_wait);
    A.set.rec_speakers = 1;
    step();
    step();
    CHECK(A.input_on_dock && !A.input_dock_wait);

    /* the USB ID database's name (PipeWire with the test ID) only while the dock is plugged in */
    A.fake_in_test_id = 0;
    devices(BUILTIN ";pid.codes Test PID Mono", 1);
    CHECK(A.input_dock == -1 && !A.input_on_dock);
    A.fake_in_test_id = 1;
    devices(BUILTIN ";pid.codes Test PID Mono", 1);
    CHECK(A.input_dock == 1 && A.input_on_dock && !strcmp(A.input_name, DOCKNAME));
    A.fake_in_test_id = 0;
    app_shutdown(&A);
}

/* Settings files from before: the dock's sound chosen by its system name; skip kept over a restart. */
static void old_settings(void)
{
    /* chosen by hand by its system name (Tapes before this): followed by itself now, and when it is
     * not there the default is the input, not "not plugged in" */
    write_settings("# tapes settings\nversion=1\ninput=" DOCK_PW "\noutput=\n");
    start_app(BUILTIN ";" USBMIC);
    CHECK(!A.set.input[0] && !A.input_missing[0] && A.input_sel == 0 && !A.set.input_dock_skip);
    devices(BUILTIN ";" USBMIC ";" DOCK_PW, 1);
    CHECK(A.input_on_dock);
    app_shutdown(&A);

    write_settings("# tapes settings\nversion=1\ninput=" DOCK_PW "\n");
    start_app(BUILTIN ";" DOCK_PW);                     /* there at the start */
    CHECK(A.input_on_dock && !A.set.input[0] && !strcmp(A.input_name, DOCKNAME));
    app_shutdown(&A);

    /* another input chosen while it was there, and Tapes started again with it still there */
    write_settings("# tapes settings\nversion=1\ninput=" USBMIC "\ninput_dock=skip\n");
    start_app(BUILTIN ";" USBMIC ";" DOCK_PW);
    CHECK(!A.input_on_dock && A.set.input_dock_skip && !strcmp(A.input_name, USBMIC));
    app_shutdown(&A);
    /* an unknown value: as auto */
    write_settings("# tapes settings\nversion=1\ninput=" USBMIC "\ninput_dock=sometimes\n");
    start_app(BUILTIN ";" USBMIC ";" DOCK_PW);
    CHECK(A.input_on_dock && !A.set.input_dock_skip);
    app_shutdown(&A);
    /* no dock at all and an old file: as before */
    write_settings("# tapes settings\nversion=1\ninput=" USBMIC "\n");
    start_app(BUILTIN ";" USBMIC);
    CHECK(!A.input_on_dock && A.input_dock == -1 && !strcmp(A.input_name, USBMIC));
    app_shutdown(&A);
    write_settings("# tapes settings\nversion=1\ninput=" USBMIC "\n");
    start_app(BUILTIN);
    CHECK(!strcmp(A.input_missing, USBMIC) && !A.input_on_dock);
    app_shutdown(&A);
}

int main(void)
{
    if (testdir_enter("test_dock_sound") != 0) return 1;
    auto_switch();
    old_settings();
    testdir_leave();
    TEST_DONE();
}
