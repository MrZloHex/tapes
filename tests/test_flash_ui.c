/* Firmware update, driven headless through the UI with no dock connected: the key is in the Dock
 * view anyway; the dialog lists the ports of a folder of its own (a link to a pseudo-terminal that
 * plays the ESP32-S3's ROM loader, fakerom.h: never /dev); the port from its drop-down; Flash refused
 * without a file; a dropped file that is not a firmware refused, then the firmware taken (the firmware
 * build's own when it is here, else a made-up app); Flash asks twice; the dock thread lets go while it
 * flashes; the dialog stays open meanwhile; done, and the fake flash holds the file. POSIX: a pty. */
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <SDL3/SDL.h>

#include "app.h"
#include "common.h"
#include "dock_screen.h"
#include "espflash.h"
#include "fakerom.h"
#include "flashdlg.h"
#include "fakedock.h"
#include "testdir.h"
#include "testutil.h"

static app A;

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

static void drop(const char *path)
{
    SDL_Event e;
    SDL_zero(e);
    e.type = SDL_EVENT_DROP_FILE;
    e.drop.data = path;
    push(&e);
}

static int drawn(const char *s) { return A.ui.trace && SDL_strcasestr(A.ui.trace, s) != NULL; }

static int wait_for(int (*cond)(void), int ms)
{
    Uint64 end = SDL_GetTicks() + (Uint64)ms;
    while (SDL_GetTicks() < end) {
        if (cond()) return 1;
        app_step(&A, 10);
    }
    return cond();
}

static int not_busy(void) { return !app_busy(&A); }
static int flash_done(void) { return !flashdlg_busy(&A); }
static int dock_connected(void)
{
    dock_status ds;
    dock_get(A.dock, &ds);
    return ds.connected;
}

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static int write_file(const char *path, const void *d, size_t n)
{
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    int ok = fwrite(d, 1, n, f) == n;
    return fclose(f) == 0 && ok ? 0 : -1;
}

int main(void)
{
    if (testdir_enter("test_flash_ui_tmp") != 0) return 1;
    fakerom_options ro;
    memset(&ro, 0, sizeof ro);
    ro.erase_ms = 2000;                                 /* long enough to look at it while it flashes */
    ro.settings = 1;                                    /* the dock's settings in nvs: kept */
    fakerom *rom = fakerom_create(&ro);
    if (!rom) {
        puts("no pseudo-terminals here: skipped");
        testdir_leave();
        return 0;
    }
    /* the ports the dialog lists: a folder of the test's own, with a link to the fake ROM loader
     * under the names Linux and macOS give a USB-to-serial bridge */
    CHECK(SDL_CreateDirectory("dev"));
    CHECK(symlink(fakerom_path(rom), "dev/ttyUSB7") == 0);
    CHECK(symlink(fakerom_path(rom), "dev/cu.usbserial-7") == 0);

    /* the firmware: the firmware build's own when it is here, else an app made up for it */
    size_t n = 0;
    const char *fwp = SDL_getenv("TAPES_TEST_DOCK_FW");     /* another one ("" none) instead of the build's */
    if (!fwp) fwp = TAPES_TEST_DOCK_FW;
    uint8_t *fw = fwp[0] ? SDL_LoadFile(fwp, &n) : NULL;
    uint8_t *own = NULL;
    if (!fw) {
        n = 120001;
        own = malloc(n);
        for (size_t i = 0; i < n; i++) own[i] = (uint8_t)(i * 7 + (i >> 9));
        memset(own, 0, 0x100);
        own[0] = 0xE9;
        own[12] = ESPF_CHIP_S3;
        put32(own + 0x20, 0xABCD5432);
        memcpy(own + 0x30, "0.9.9", 5);
        memcpy(own + 0x50, ESPF_PROJECT, sizeof ESPF_PROJECT - 1);
    }
    const uint8_t *img = fw ? fw : own;
    espf_image im;
    CHECK(espf_check(img, n, &im) == 0);
    CHECK(write_file("tapes-dock-test.bin", img, n) == 0);
    CHECK(write_file("notes.txt", "not a firmware at all, only some text in a file that is long enough to be looked at "
                                  "by the firmware check, which wants more than two hundred and fifty six bytes before "
                                  "it says anything else about it; so here is a little more text to make it long enough.",
                     250) == 0);
    printf("firmware: %s %s, %lu bytes\n", espf_kind_text(im.kind), im.version, (unsigned long)n);

    app_options o;
    memset(&o, 0, sizeof o);
    o.library = "lib";
    o.settings_path = "lib/settings.txt";
    o.headless = 1;
    o.width = 1400;
    o.height = 900;
    o.scale = 1;
    o.virtual_input = 1;
    o.serial_dev_dir = "dev";
    if (app_init(&A, &o) != 0) {
        puts("app_init failed");
        return 1;
    }
    A.ui.trace_on = 1;
    CHECK(app_set_tab(&A, TAB_DOCK) == 0);
    step();

    /* no dock, and the key is there all the same */
    dock_status ds;
    dock_get(A.dock, &ds);
    CHECK(!ds.connected && has_hit(DH_FIRMWARE, 0));
    click(DH_FIRMWARE, 0);
    CHECK(A.dialog == DLG_FLASH);
    CHECK(wait_for(not_busy, 5000));
    step();
    CHECK(drawn("1 serial port here"));
    CHECK(drawn("The board's COM socket (USB-to-serial), not the USB socket the dock uses for sound"));
    CHECK(drawn("No dock connected: a blank or broken board can be flashed as well"));

    /* the port from the drop-down (the one bridge was chosen by itself; chosen again) */
    click(HIT_FLASH_PORT, 0);
    CHECK(A.ui.menu.open && A.ui.menu.id == MENU_FLASH_PORT && A.ui.menu.n == 1);
    const char *port = A.ui.menu.item[0].name;
    CHECK(strstr(port, "dev/ttyUSB7") || strstr(port, "dev/cu.usbserial-7"));
    CHECK(!strcmp(A.ui.menu.item[0].info, "USB to serial"));
    A.ui.menu.hover = 0;
    key(SDLK_RETURN);
    CHECK(!A.ui.menu.open && A.dialog == DLG_FLASH);
    step();
    CHECK(drawn("ttyUSB7") || drawn("cu.usbserial-7"));

    /* Flash without a file: says what is missing */
    click(HIT_FLASH_GO, 0);
    step();
    CHECK(drawn("Choose the firmware file first"));
    CHECK(fakerom_count(rom, ESPF_SYNC) == 0);

    /* a dropped file that is not a firmware: refused; the firmware: taken */
    drop("notes.txt");
    step();
    CHECK(drawn("Refused: "));
    CHECK(A.dialog == DLG_FLASH);
    click(HIT_FLASH_GO, 0);
    step();
    CHECK(drawn("This file is refused"));
    drop("tapes-dock-test.bin");
    step();
    char what[160];
    snprintf(what, sizeof what, "Tapes dock firmware %s", im.version);
    CHECK(drawn(what) && drawn(espf_kind_text(im.kind)));
    CHECK(drawn("tapes-dock-test.bin"));

    /* Flash asks twice */
    click(HIT_FLASH_GO, 0);
    step();
    CHECK(drawn("press Flash again") && drawn("Flash? Press again"));
    CHECK(!flashdlg_busy(&A) && fakerom_count(rom, ESPF_SYNC) == 0);
    key(SDLK_ESCAPE);                                   /* Esc takes the question back, the dialog stays */
    CHECK(A.dialog == DLG_FLASH);
    step();
    CHECK(!drawn("Flash? Press again"));
    click(HIT_FLASH_GO, 0);
    click(HIT_FLASH_GO, 0);
    CHECK(flashdlg_busy(&A));
    /* while it flashes: the dock thread has let go, the dialog stays open, Cancel instead of Flash */
    step();
    dock_get(A.dock, &ds);
    CHECK(ds.paused && !strcmp(ds.paused_why, "the dock's firmware is being updated"));
    if (flashdlg_busy(&A)) {
        key(SDLK_ESCAPE);
        CHECK(A.dialog == DLG_FLASH);
        CHECK(!has_hit(HIT_DIALOG_CLOSE, 0) || !flashdlg_busy(&A));
    }
    CHECK(wait_for(flash_done, 60000));
    step();
    char done[160];
    snprintf(done, sizeof done, "Done: firmware %s written and checked; the dock restarts", im.version);
    CHECK(drawn(done));
    CHECK(drawn("ESP32-S3") && (drawn("460800 baud") || drawn("115200 baud")));
    dock_get(A.dock, &ds);
    CHECK(!ds.paused);
    /* the fake flash holds what is written of the file where it goes, and the settings as they were */
    uint8_t *got = malloc(n);
    for (int i = 0; i < im.n_ranges; i++) {
        const espf_range *r = &im.range[i];
        CHECK(got && fakerom_read(rom, r->addr, got, r->size) == 0 && !memcmp(got, img + r->off, r->size));
    }
    free(got);
    CHECK(fakerom_count(rom, ESPF_SPI_FLASH_MD5) == im.n_ranges);
    if (im.kind == ESPF_MERGED) {
        uint8_t nvs[64];
        CHECK(fakerom_read(rom, FAKEROM_SETTINGS_AT, nvs, sizeof nvs) == 0);
        for (uint32_t i = 0; i < sizeof nvs; i++) CHECK(nvs[i] == fakerom_settings_byte(i));
    }
    /* idle again: Esc closes */
    key(SDLK_ESCAPE);
    CHECK(A.dialog == DLG_NONE);

    /* the screenshot's flash: nothing opened */
    int syncs = fakerom_count(rom, ESPF_SYNC);
    flashdlg_demo(&A, 41);
    step();
    CHECK(A.dialog == DLG_FLASH && drawn("Writing 4") && fakerom_count(rom, ESPF_SYNC) == syncs);

    app_shutdown(&A);

    /* with a dock connected (the fake dock): its own USB socket, by another name, is refused; the COM
     * socket is flashed once the dock thread has let go of its port, and the dock comes back after */
    o.fake_dock = 1;
    if (app_init(&A, &o) != 0) {
        puts("app_init failed");
        return 1;
    }
    A.ui.trace_on = 1;
    CHECK(app_set_tab(&A, TAB_DOCK) == 0);
    CHECK(A.fake_dock != NULL);
    if (A.fake_dock) {
        CHECK(wait_for(dock_connected, 5000));
        CHECK(symlink(fakedock_path(A.fake_dock), "dev/ttyACM5") == 0);
        CHECK(symlink(fakedock_path(A.fake_dock), "dev/cu.usbmodem5") == 0);
        flashdlg_open(&A);
        step();                                         /* drawn: the ports are listed (a job) */
        CHECK(wait_for(not_busy, 5000));
        step();
        CHECK(drawn("The dock has 0.1.0"));
        CHECK(flashdlg_set_file(&A, "tapes-dock-test.bin") == 0);
        step();
        int acm = -1, usb = -1;
        click(HIT_FLASH_PORT, 0);
        CHECK(A.ui.menu.open && A.ui.menu.n == 2);
        for (int i = 0; i < A.ui.menu.n; i++) {
            if (strstr(A.ui.menu.item[i].name, "ACM5") || strstr(A.ui.menu.item[i].name, "usbmodem5")) acm = i;
            if (strstr(A.ui.menu.item[i].name, "USB7") || strstr(A.ui.menu.item[i].name, "usbserial-7")) usb = i;
        }
        CHECK(acm >= 0 && usb >= 0);
        if (acm >= 0) CHECK(!strcmp(A.ui.menu.item[acm].info, "the dock's USB socket: not this one"));
        A.ui.menu.hover = acm;
        key(SDLK_RETURN);
        click(HIT_FLASH_GO, 0);
        step();
        CHECK(drawn("This is the dock's USB socket (sound and commands); flashing goes through the board's COM socket."));
        CHECK(!flashdlg_busy(&A));
        int syncs0 = fakerom_count(rom, ESPF_SYNC);
        click(HIT_FLASH_PORT, 0);
        A.ui.menu.hover = usb;
        key(SDLK_RETURN);
        click(HIT_FLASH_GO, 0);
        click(HIT_FLASH_GO, 0);
        CHECK(flashdlg_busy(&A));
        if (!flashdlg_busy(&A)) printf("%s\n", A.ui.trace);
        CHECK(wait_for(flash_done, 60000));
        step();
        CHECK(drawn(done));
        CHECK(fakerom_count(rom, ESPF_SYNC) > syncs0 && fakedock_count(A.fake_dock, "STOP") >= 1);
        CHECK(wait_for(dock_connected, 5000));         /* looked for again at once */
        dock_get(A.dock, &ds);
        CHECK(!ds.paused);
    }
    app_shutdown(&A);
    fakerom_destroy(rom);
    SDL_free(fw);
    free(own);
    testdir_leave();
    TEST_DONE();
}
