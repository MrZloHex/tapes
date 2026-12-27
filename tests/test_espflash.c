/* The dock's firmware updater (espflash.h): the files it takes (a whole image for 0x0, an app alone
 * for 0x10000; the firmware build's own when it is there) and each one it refuses, the SLIP framing,
 * and the flash against a pseudo-terminal that plays the ESP32-S3's ROM loader (fakerom.h; POSIX
 * only, skipped elsewhere): the fake flash holds the file afterwards, the speed goes up, another chip
 * is refused, no answer says how to put the board in its loader, a refused block, an MD5 that does
 * not match, a slow erase, cancelling before and while writing. Never a real serial port. */
#include <stdlib.h>
#include <string.h>

#include <SDL3/SDL.h>

#include "espflash.h"
#include "fakerom.h"
#include "md5.h"
#include "serial.h"
#include "testdir.h"
#include "testutil.h"

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

/* An app image at p: the header for chip, the app's description with its project and version, then
 * bytes that look like code (every value, 0xC0 and 0xDB among them: SLIP escapes them). */
static void make_app(uint8_t *p, size_t n, int chip, const char *project, const char *version)
{
    for (size_t i = 0; i < n; i++) p[i] = (uint8_t)(i * 7 + (i >> 9));
    memset(p, 0, 0x20 + 0x100);
    p[0] = 0xE9;
    p[1] = 3;
    p[12] = (uint8_t)chip;
    p[13] = (uint8_t)(chip >> 8);
    put32(p + 0x20, 0xABCD5432);
    memcpy(p + 0x30, version, strlen(version));
    memcpy(p + 0x50, project, strlen(project));
}

/* A whole image of n bytes: a bootloader at 0 (no app description), the partition table at 0x8000
 * (factory app at 0x10000 of app_part bytes), the app at 0x10000. */
static uint8_t *make_merged(size_t n, int chip, const char *project, const char *version, uint32_t app_part)
{
    uint8_t *p = malloc(n);
    if (!p) return NULL;
    memset(p, 0xFF, n);
    for (size_t i = 0; i < 0x6000; i++) p[i] = (uint8_t)(i * 13);
    memset(p, 0, 0x40);
    p[0] = 0xE9;
    p[12] = 9;
    put32(p + 0x20, 0x50);                      /* the bootloader's description is not an app's */
    static const struct { uint8_t type, sub; uint32_t off, size; const char *name; } parts[3] = {
        { 1, 2, 0x9000, 0x6000, "nvs" }, { 1, 1, 0xF000, 0x1000, "phy_init" }, { 0, 0, 0x10000, 0, "factory" } };
    for (int i = 0; i < 3; i++) {
        uint8_t *e = p + 0x8000 + 32 * i;
        memset(e, 0, 32);
        e[0] = 0xAA;
        e[1] = 0x50;
        e[2] = parts[i].type;
        e[3] = parts[i].sub;
        put32(e + 4, parts[i].off);
        put32(e + 8, i == 2 ? app_part : parts[i].size);
        memcpy(e + 12, parts[i].name, strlen(parts[i].name));
    }
    memset(p + 0x8000 + 96, 0xEB, 2);           /* the table's MD5 entry */
    make_app(p + 0x10000, n - 0x10000, chip, project, version);
    return p;
}

static int write_file(const char *path, const uint8_t *d, size_t n)
{
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    int ok = fwrite(d, 1, n, f) == n;
    return fclose(f) == 0 && ok ? 0 : -1;
}

static void test_images(void)
{
    espf_image im;
    /* a whole image */
    size_t mn = 0x10000 + 200000 + 3;
    uint8_t *m = make_merged(mn, 9, ESPF_PROJECT, "0.3.4", 0x100000);
    CHECK(m != NULL);
    if (!m) return;
    CHECK(espf_check(m, mn, &im) == 0 && im.kind == ESPF_MERGED && im.addr == 0 && im.size == mn);
    CHECK(!strcmp(im.version, "0.3.4") && !strcmp(im.project, ESPF_PROJECT));
    CHECK(!strcmp(espf_kind_text(im.kind), "whole image (bootloader, partitions, app)"));
    /* what is written of it: the bootloader with the partition table up to nvs, and the app; never
     * nvs and phy_init between them */
    CHECK(im.n_ranges == 2 && im.range[0].off == 0 && im.range[0].addr == 0 && im.range[0].size == 0x9000);
    CHECK(im.range[1].off == 0x10000 && im.range[1].addr == 0x10000 && im.range[1].size == mn - 0x10000);
    CHECK(im.write_size == 0x9000 + mn - 0x10000);
    CHECK(!strcmp(im.layout, "bootloader and partition table at 0x0, app at 0x10000; settings in NVS kept"));
    /* the app inside it for another chip, another project; no partition table; too big for its partition */
    m[0x10000 + 12] = 5;
    CHECK(espf_check(m, mn, &im) == -1 && im.kind == ESPF_BAD && strstr(im.why, "ESP32-C3") != NULL);
    m[0x10000 + 12] = 9;
    memcpy(m + 0x10050, "other_app", 10);
    CHECK(espf_check(m, mn, &im) == -1 && strstr(im.why, "\"other_app\"") != NULL && strstr(im.why, "not the dock's firmware"));
    memcpy(m + 0x10050, ESPF_PROJECT, sizeof ESPF_PROJECT);
    m[0x8000] = 0xFF;
    CHECK(espf_check(m, mn, &im) == -1 && strstr(im.why, "no partition table at 0x8000") != NULL);
    m[0x8000] = 0xAA;
    CHECK(espf_check(m, mn, &im) == 0);
    free(m);
    size_t big = 0x10000 + 0x100000 + 16;
    m = make_merged(big, 9, ESPF_PROJECT, "0.3.4", 0x100000);
    CHECK(m && espf_check(m, big, &im) == -1 && strstr(im.why, "too big") && strstr(im.why, "1024 KB"));
    free(m);
    m = make_merged(big, 9, ESPF_PROJECT, "0.4.0", 0x180000);   /* its own table has room for it */
    CHECK(m && espf_check(m, big, &im) == 0 && im.kind == ESPF_MERGED && !strcmp(im.version, "0.4.0"));
    free(m);
    /* a bootloader alone */
    m = make_merged(0x10000 + 0x200, 9, ESPF_PROJECT, "0.3.4", 0x100000);
    CHECK(m && espf_check(m, 0x9000, &im) == -1 && strstr(im.why, "bootloader alone") != NULL);
    free(m);

    /* an app alone */
    size_t an = 150001;
    uint8_t *a = malloc(ESPF_APP_MAX + 16);
    CHECK(a != NULL);
    if (!a) return;
    make_app(a, an, 9, ESPF_PROJECT, "0.3.5");
    CHECK(espf_check(a, an, &im) == 0 && im.kind == ESPF_APP && im.addr == ESPF_APP_ADDR && !strcmp(im.version, "0.3.5"));
    CHECK(im.n_ranges == 1 && im.range[0].off == 0 && im.range[0].addr == ESPF_APP_ADDR && im.range[0].size == an &&
          im.write_size == an && !strcmp(im.layout, "app at 0x10000; bootloader, partition table and settings kept"));
    CHECK(!strcmp(espf_kind_text(ESPF_APP), "app only"));
    a[12] = 2;
    CHECK(espf_check(a, an, &im) == -1 && strstr(im.why, "ESP32-S2") && strstr(im.why, "not for the dock's ESP32-S3"));
    a[12] = 9;
    a[0] = 0x7F;
    CHECK(espf_check(a, an, &im) == -1 && strstr(im.why, "not an ESP32 firmware image") != NULL);
    a[0] = 0xE9;
    make_app(a, ESPF_APP_MAX + 16, 9, ESPF_PROJECT, "0.3.5");
    CHECK(espf_check(a, ESPF_APP_MAX + 16, &im) == -1 && strstr(im.why, "too big") && strstr(im.why, "1024 KB"));
    CHECK(espf_check(a, ESPF_APP_MAX, &im) == 0);
    CHECK(espf_check(a, 40, &im) == -1 && strstr(im.why, "too small") != NULL);
    CHECK(espf_check(NULL, 0, &im) == -1);
    /* text is not a firmware */
    char txt[600];
    memset(txt, 0, sizeof txt);
    for (size_t i = 0; i + 1 < sizeof txt; i++) txt[i] = "this is a text file, not a firmware image. "[i % 43];
    CHECK(espf_check((const uint8_t *)txt, strlen(txt), &im) == -1 && strstr(im.why, "0xE9") != NULL);

    /* from files */
    uint8_t *d = NULL;
    make_app(a, an, 9, ESPF_PROJECT, "0.3.5");
    CHECK(write_file("app.bin", a, an) == 0);
    CHECK(espf_load("app.bin", &d, &im) == 0 && d && im.kind == ESPF_APP && im.size == an && !memcmp(d, a, an));
    free(d);
    CHECK(espf_load("missing.bin", &d, &im) == -1 && d == NULL && strstr(im.why, "cannot be read"));
    CHECK(write_file("text.bin", (const uint8_t *)txt, strlen(txt)) == 0);
    CHECK(espf_load("text.bin", &d, &im) == -1 && d == NULL && im.kind == ESPF_BAD);
    free(a);

    char name[32];
    espf_chip_name(9, name, sizeof name);
    CHECK(!strcmp(name, "ESP32-S3"));
    espf_chip_name(99, name, sizeof name);
    CHECK(!strcmp(name, "chip id 99"));
}

/* The firmware build's own image, copied into the test's folder, as Tapes would be given it. */
static uint8_t *g_real;
static size_t g_real_n;

static void test_real_image(void)
{
    const char *src = SDL_getenv("TAPES_TEST_DOCK_FW");    /* another one ("" none) instead of the build's */
    if (!src) src = TAPES_TEST_DOCK_FW;
    size_t n = 0;
    void *d = src[0] ? SDL_LoadFile(src, &n) : NULL;
    if (!d) {
        printf("no firmware build here (%s): its image is not looked at\n", src[0] ? src : "none");
        return;
    }
    CHECK(write_file("tapes-dock-copy.bin", d, n) == 0);
    SDL_free(d);
    espf_image im;
    uint8_t *data = NULL;
    CHECK(espf_load("tapes-dock-copy.bin", &data, &im) == 0 && data);
    CHECK(im.kind == ESPF_MERGED && im.addr == 0 && im.size == n && !strcmp(im.project, ESPF_PROJECT) && im.version[0]);
    CHECK(im.n_ranges == 2 && im.range[0].size == 0x9000 && im.range[1].addr == 0x10000 && im.range[1].size == n - 0x10000);
    printf("written of it: %s\n", im.layout);
    printf("the firmware build's image: %s, %lu bytes, firmware %s\n", espf_kind_text(im.kind), (unsigned long)n, im.version);
    g_real = data;
    g_real_n = n;
}

static void test_protocol(void)
{
    const uint8_t in[5] = { 0xC0, 0x01, 0xDB, 0x02, 0xC0 };
    uint8_t out[12];
    size_t k = espf_slip(in, 5, out);
    static const uint8_t want[10] = { 0xC0, 0xDB, 0xDC, 0x01, 0xDB, 0xDD, 0x02, 0xDB, 0xDC, 0xC0 };
    CHECK(k == 10 && !memcmp(out, want, 10));
    CHECK(espf_checksum(NULL, 0) == 0xEF);
    const uint8_t b[3] = { 0x01, 0x02, 0x04 };
    CHECK(espf_checksum(b, 3) == (0xEF ^ 0x07));
    uint8_t pkt[16];
    CHECK(espf_packet(ESPF_SYNC, b, 3, 0x11223344, pkt) == 11);
    CHECK(pkt[0] == 0 && pkt[1] == 0x08 && pkt[2] == 3 && pkt[3] == 0 && pkt[4] == 0x44 && pkt[7] == 0x11 && pkt[10] == 0x04);
    CHECK(!strcmp(espf_reason(1, 0x07), "checksum error"));
}

/* ---- against the fake ROM loader ---- */

static espflash *start(fakerom *r, const uint8_t *img, size_t n, const espf_options *o)
{
    char err[200] = "";
    espflash *f = espflash_start(fakerom_path(r), img, n, o, err, sizeof err);
    if (!f) printf("cannot start: %s\n", err);
    return f;
}

/* Waits until it has ended (at most ms); its last status in st. */
static int wait_end(espflash *f, int ms, espf_status *st)
{
    Uint64 end = SDL_GetTicks() + (Uint64)ms;
    while (!espflash_finished(f) && SDL_GetTicks() < end) SDL_Delay(5);
    espflash_get(f, st);
    return espflash_finished(f);
}

static int log_has(const espf_status *st, const char *text)
{
    for (int i = 0; i < st->n_log; i++)
        if (strstr(st->log[i].text, text)) return 1;
    return 0;
}

/* The fake flash at addr holds img, and 0xFF after it up to the next 4 bytes. */
static int flash_holds(fakerom *r, uint32_t addr, const uint8_t *img, size_t n)
{
    size_t padded = (n + 3) & ~(size_t)3;
    uint8_t *got = malloc(padded);
    if (!got) return 0;
    int ok = fakerom_read(r, addr, got, padded) == 0 && !memcmp(got, img, n);
    for (size_t i = n; i < padded; i++) ok &= got[i] == 0xFF;
    free(got);
    return ok;
}

/* The settings area (nvs, phy_init) still holds what the fake ROM started with. */
static int settings_kept(fakerom *r)
{
    static uint8_t got[FAKEROM_SETTINGS_SIZE];
    if (fakerom_read(r, FAKEROM_SETTINGS_AT, got, sizeof got) != 0) return 0;
    for (uint32_t i = 0; i < sizeof got; i++)
        if (got[i] != fakerom_settings_byte(i)) return 0;
    return 1;
}

/* No erase touched [a, b). */
static int not_erased(fakerom *r, uint32_t a, uint32_t b)
{
    uint32_t ad[16], sz[16];
    int n = fakerom_begins(r, ad, sz, 16);
    for (int i = 0; i < n && i < 16; i++)
        if (ad[i] < b && ad[i] + ((sz[i] + 4095) / 4096 * 4096) > a) return 0;
    return 1;
}

static void test_flash(void)
{
    fakerom_options ro;
    memset(&ro, 0, sizeof ro);
    ro.settings = 1;
    fakerom *r = fakerom_create(&ro);
    if (!r) {
        puts("no pseudo-terminals here: the flash against the fake ROM loader is skipped");
        return;
    }
    espf_options o;
    memset(&o, 0, sizeof o);
    espf_status st;

    /* a whole image: the bootloader and partition table at 0x0 and the app at 0x10000 written and checked
     * (nvs and phy_init between them kept), the speed up to 460800, restarted */
    size_t mn = 0x10000 + 180000 + 3;
    uint8_t *m = make_merged(mn, 9, ESPF_PROJECT, "0.3.4", 0x100000);
    espflash *f = start(r, m, mn, &o);
    CHECK(f != NULL);
    if (f) {
        CHECK(wait_end(f, 60000, &st) && st.stage == ESPF_DONE);
        printf("whole image: %s\n", st.message);
        CHECK(!strcmp(st.message, "Done: firmware 0.3.4 written and checked; the dock restarts"));
        size_t wn = 0x9000 + mn - 0x10000;
        CHECK(st.done == wn && st.total == wn && st.chip_id == 9 && st.writing_began);
        CHECK(flash_holds(r, 0, m, 0x9000) && flash_holds(r, 0x10000, m + 0x10000, mn - 0x10000));
        CHECK(settings_kept(r) && not_erased(r, 0x9000, 0x10000));
        CHECK(log_has(&st, "writes bootloader and partition table at 0x0, app at 0x10000; settings in NVS kept"));
        /* up to 460800 (a pseudo-terminal that cannot take that speed, as on macOS: said, and it stays) */
        int baud, old, fast = !log_has(&st, "this port cannot run at 460800 baud: it stays at 115200");
        fakerom_baud(r, &baud, &old);
        if (fast) CHECK(st.baud == 460800 && baud == 460800 && old == 0 && log_has(&st, "now at 460800 baud"));
        else CHECK(st.baud == 115200 && fakerom_count(r, ESPF_CHANGE_BAUDRATE) == 0);
        if (!fast) puts("this system's pseudo-terminals stay at 115200");
        uint32_t ba, bs, bad[16], bsz[16];
        int words;
        fakerom_begin(r, &ba, &bs, &words);
        size_t app_len = (mn - 0x10000 + 3) & ~(size_t)3;
        CHECK(ba == 0x10000 && bs == app_len && words == 5);
        CHECK(fakerom_begins(r, bad, bsz, 16) == 2 && bad[0] == 0 && bsz[0] == 0x9000 && bad[1] == 0x10000);
        int blocks = (int)((app_len + 1023) / 1024);
        CHECK(fakerom_count(r, ESPF_FLASH_DATA) == 0x9000 / 1024 + blocks);
        CHECK(fakerom_count(r, ESPF_SPI_FLASH_MD5) == 2 && fakerom_count(r, ESPF_SPI_ATTACH) == 1 &&
              fakerom_count(r, ESPF_SPI_SET_PARAMS) == 1 && fakerom_count(r, ESPF_GET_SECURITY_INFO) == 1);
        /* a pseudo-terminal has no DTR and RTS: said, asked all the same, and the ROM told to run the firmware */
        if (st.lines_ok == 0) {
            CHECK(log_has(&st, "cannot set DTR and RTS"));
            CHECK(fakerom_end(r) == 1);
        } else {
            CHECK(log_has(&st, "hard reset (RTS)"));
        }
        CHECK(log_has(&st, "SYNC: the ROM loader answers") && log_has(&st, "chip: ESP32-S3 (id 9)") &&
              log_has(&st, "the same as the file's"));
        /* the FLASH_DATA lines are folded into one a range */
        int nd = 0;
        for (int i = 0; i < st.n_log; i++) nd += strstr(st.log[i].text, "FLASH_DATA") != NULL;
        char last[48];
        snprintf(last, sizeof last, "FLASH_DATA %d of %d", blocks, blocks);
        CHECK(nd == 2 && log_has(&st, last) && log_has(&st, "FLASH_DATA 36 of 36 at 0x08C00"));
        espflash_destroy(f);
    }
    fakerom_destroy(r);

    /* an app alone: at 0x10000, the bootloader and the partitions before it left as they were */
    memset(&ro, 0, sizeof ro);
    r = fakerom_create(&ro);
    size_t an = 99999;
    uint8_t *a = malloc(an);
    make_app(a, an, 9, ESPF_PROJECT, "0.3.5");
    o.baud = 0;
    f = r ? start(r, a, an, &o) : NULL;
    CHECK(f != NULL);
    if (f) {
        CHECK(wait_end(f, 60000, &st) && st.stage == ESPF_DONE && strstr(st.message, "firmware 0.3.5 written and checked"));
        CHECK(flash_holds(r, ESPF_APP_ADDR, a, an) && st.total == an && st.done == an);
        uint32_t bad[16], bsz[16];
        CHECK(fakerom_begins(r, bad, bsz, 16) == 1 && bad[0] == ESPF_APP_ADDR);
        uint8_t before[16];
        CHECK(fakerom_read(r, ESPF_APP_ADDR - 16, before, 16) == 0 && before[0] == 0x5A && before[15] == 0x5A);
        espflash_destroy(f);
    }
    fakerom_destroy(r);

    /* the firmware build's own image, when it is here */
    if (g_real) {
        memset(&ro, 0, sizeof ro);
        ro.settings = 1;
        r = fakerom_create(&ro);
        f = r ? start(r, g_real, g_real_n, &o) : NULL;
        CHECK(f != NULL);
        if (f) {
            CHECK(wait_end(f, 120000, &st) && st.stage == ESPF_DONE && flash_holds(r, 0, g_real, 0x9000) &&
                  flash_holds(r, 0x10000, g_real + 0x10000, g_real_n - 0x10000));
            CHECK(settings_kept(r) && not_erased(r, 0x9000, 0x10000));
            printf("the firmware build's image: %s\n", st.message);
            espflash_destroy(f);
        }
        fakerom_destroy(r);
    }

    /* no answer to CHANGE_BAUDRATE: it stays at 115200 and goes on */
    memset(&ro, 0, sizeof ro);
    ro.no_baud = 1;
    r = fakerom_create(&ro);
    o.min_timeout_ms = 400;
    f = r ? start(r, a, an, &o) : NULL;
    if (f) {
        CHECK(wait_end(f, 60000, &st) && st.stage == ESPF_DONE && st.baud == 115200);
        CHECK((log_has(&st, "no answer to CHANGE_BAUDRATE: going on at 115200 (it may have changed anyway)") ||
               log_has(&st, "cannot run at 460800")) &&
              flash_holds(r, ESPF_APP_ADDR, a, an));
        espflash_destroy(f);
    }
    fakerom_destroy(r);
    o.min_timeout_ms = 0;

    /* no answer to CHANGE_BAUDRATE because it did change: nothing answers after it; said so */
    memset(&ro, 0, sizeof ro);
    ro.no_baud = 2;
    r = fakerom_create(&ro);
    o.min_timeout_ms = 300;
    f = r ? start(r, a, an, &o) : NULL;
    if (f) {
        int ended = wait_end(f, 30000, &st);
        printf("half a speed change: %s\n", st.message);
        if (log_has(&st, "cannot run at 460800")) {
            /* this system's pseudo-terminals stay at 115200 (macOS): the speed change is never asked, so
             * the fake's silence after it never comes and the flash simply ends */
            puts("(this system's pseudo-terminals stay at 115200: not asked)");
            CHECK(ended && st.stage == ESPF_DONE);
        } else
            CHECK(ended && st.stage == ESPF_FAILED && !st.writing_began &&
                  strstr(st.message, "No answer after the speed change: the ESP32 may have changed its speed") == st.message &&
                  strstr(st.message, "Nothing was written."));
        espflash_destroy(f);
    }
    fakerom_destroy(r);
    o.min_timeout_ms = 0;

    /* the chip's id: no answer is not a wrong chip; refused is an older chip */
    memset(&ro, 0, sizeof ro);
    ro.mute_op = ESPF_GET_SECURITY_INFO;
    r = fakerom_create(&ro);
    o.min_timeout_ms = 300;
    f = r ? start(r, a, an, &o) : NULL;
    if (f) {
        CHECK(wait_end(f, 30000, &st) && st.stage == ESPF_FAILED);
        CHECK(!strcmp(st.message, "The ESP32 answered SYNC but not GET_SECURITY_INFO (the chip's id). Nothing was written: "
                                  "press Flash again."));
        espflash_destroy(f);
    }
    fakerom_destroy(r);
    memset(&ro, 0, sizeof ro);
    ro.refuse_op = ESPF_GET_SECURITY_INFO;
    r = fakerom_create(&ro);
    f = r ? start(r, a, an, &o) : NULL;
    if (f) {
        CHECK(wait_end(f, 30000, &st) && st.stage == ESPF_FAILED);
        CHECK(strstr(st.message, "The chip does not say its id (") == st.message &&
              strstr(st.message, "an older ESP32 or an ESP32-S2"));
        espflash_destroy(f);
    }
    fakerom_destroy(r);
    o.min_timeout_ms = 0;

    /* a port another holds (the dock thread letting go of it): tried again until it is free */
    memset(&ro, 0, sizeof ro);
    r = fakerom_create(&ro);
    serial *held = r ? serial_open(fakerom_path(r), NULL, 0) : NULL;      /* exclusively, as the dock thread does */
    f = held ? start(r, a, an, &o) : NULL;
    if (f) {
        SDL_Delay(600);
        serial_close(held);
        CHECK(wait_end(f, 30000, &st) && st.stage == ESPF_DONE && flash_holds(r, ESPF_APP_ADDR, a, an));
        if (log_has(&st, "the port is busy: waiting for it")) puts("a busy port: waited for, then flashed");
        else puts("(this system lets a second program open a port held exclusively: nothing to wait for)");
        espflash_destroy(f);
    } else if (held) {
        serial_close(held);
    }
    fakerom_destroy(r);

    /* staying at the ROM's speed when asked to */
    memset(&ro, 0, sizeof ro);
    r = fakerom_create(&ro);
    o.baud = 115200;
    f = r ? start(r, a, an, &o) : NULL;
    if (f) {
        CHECK(wait_end(f, 60000, &st) && st.stage == ESPF_DONE && st.baud == 115200 && fakerom_count(r, ESPF_CHANGE_BAUDRATE) == 0);
        espflash_destroy(f);
    }
    fakerom_destroy(r);
    o.baud = 0;

    /* another chip: refused before anything is written */
    memset(&ro, 0, sizeof ro);
    ro.chip_id = 5;
    r = fakerom_create(&ro);
    f = r ? start(r, a, an, &o) : NULL;
    if (f) {
        CHECK(wait_end(f, 30000, &st) && st.stage == ESPF_FAILED && st.chip_id == 5 && !st.writing_began);
        printf("another chip: %s\n", st.message);
        CHECK(!strcmp(st.message, "This is an ESP32-C3, not the dock's ESP32-S3. Nothing was written."));
        CHECK(fakerom_count(r, ESPF_FLASH_BEGIN) == 0 && fakerom_count(r, ESPF_FLASH_DATA) == 0);
        espflash_destroy(f);
    }
    fakerom_destroy(r);

    /* no answer at all: how to put the board into its loader */
    memset(&ro, 0, sizeof ro);
    ro.deaf = 1;
    r = fakerom_create(&ro);
    o.connect_attempts = 1;
    f = r ? start(r, a, an, &o) : NULL;
    if (f) {
        CHECK(wait_end(f, 30000, &st) && st.stage == ESPF_FAILED && !st.writing_began && st.chip_id == -1);
        printf("no answer: %s\n", st.message);
        CHECK(!strcmp(st.message, "No answer from the ESP32. Is the cable in the COM socket (not USB)? Or hold BOOT, tap RST, "
                                  "let go of BOOT, and press Flash again."));
        CHECK(fakerom_count(r, ESPF_SYNC) >= 5 && fakerom_count(r, ESPF_FLASH_BEGIN) == 0);
        CHECK(log_has(&st, "asking without a reset"));
        espflash_destroy(f);
    }
    /* cancelled while it asks: cleanly, nothing written */
    f = r ? start(r, a, an, &o) : NULL;
    if (f) {
        SDL_Delay(200);
        espflash_get(f, &st);
        CHECK(!espflash_finished(f) && (st.stage == ESPF_CONNECTING || st.stage == ESPF_RESETTING));
        espflash_cancel(f);
        CHECK(wait_end(f, 5000, &st) && st.stage == ESPF_CANCELLED && !st.writing_began);
        printf("cancelled while connecting: %s\n", st.message);
        CHECK(strstr(st.message, "Cancelled: nothing was written, the dock keeps its firmware") == st.message);
        espflash_destroy(f);
    }
    fakerom_destroy(r);
    o.connect_attempts = 0;

    /* a block refused every time: failed, and saying which; refused once: sent again and done */
    memset(&ro, 0, sizeof ro);
    ro.bad_block = 3;
    r = fakerom_create(&ro);
    f = r ? start(r, a, an, &o) : NULL;
    if (f) {
        CHECK(wait_end(f, 30000, &st) && st.stage == ESPF_FAILED && st.writing_began);
        printf("a bad block: %s\n", st.message);
        CHECK(strstr(st.message, "The ESP32 refused FLASH_DATA (block 3 of 98): flash write error (0x01 0x08)") == st.message);
        CHECK(strstr(st.message, "The dock has no working firmware until it is flashed again: press Flash again.") != NULL);
        CHECK(fakerom_count(r, ESPF_FLASH_DATA) == 2 + 3 && st.done == 2 * 1024);
        espflash_destroy(f);
    }
    fakerom_destroy(r);
    ro.bad_block_times = 1;
    r = fakerom_create(&ro);
    f = r ? start(r, a, an, &o) : NULL;
    if (f) {
        CHECK(wait_end(f, 30000, &st) && st.stage == ESPF_DONE && flash_holds(r, ESPF_APP_ADDR, a, an));
        CHECK(log_has(&st, "sent again") && fakerom_count(r, ESPF_FLASH_DATA) == 98 + 1);
        espflash_destroy(f);
    }
    fakerom_destroy(r);

    /* what the ROM reads back is not what was sent */
    memset(&ro, 0, sizeof ro);
    ro.md5_wrong = 1;
    r = fakerom_create(&ro);
    f = r ? start(r, a, an, &o) : NULL;
    if (f) {
        CHECK(wait_end(f, 30000, &st) && st.stage == ESPF_FAILED);
        printf("MD5 wrong: %s\n", st.message);
        CHECK(strstr(st.message, "What the ESP32 read back at 0x10000 is not what was sent (MD5 ") == st.message);
        CHECK(strstr(st.message, "flashed again") != NULL && fakerom_end(r) == -1);
        espflash_destroy(f);
    }
    fakerom_destroy(r);

    /* a slow erase: seen as erasing, then written */
    memset(&ro, 0, sizeof ro);
    ro.erase_ms = 900;
    r = fakerom_create(&ro);
    f = r ? start(r, a, an, &o) : NULL;
    if (f) {
        int saw = 0;
        Uint64 end = SDL_GetTicks() + 20000;
        while (!espflash_finished(f) && SDL_GetTicks() < end) {
            espflash_get(f, &st);
            saw |= st.stage == ESPF_ERASING;
            SDL_Delay(10);
        }
        CHECK(wait_end(f, 1000, &st) && st.stage == ESPF_DONE && saw && log_has(&st, "erased in "));
        espflash_destroy(f);
    }
    fakerom_destroy(r);

    /* cancelled while writing: it stops, and says the dock needs a whole flash again */
    memset(&ro, 0, sizeof ro);
    ro.stall_at_block = 20;
    r = fakerom_create(&ro);
    f = r ? start(r, a, an, &o) : NULL;
    if (f) {
        Uint64 end = SDL_GetTicks() + 20000;
        do {
            SDL_Delay(5);
            espflash_get(f, &st);
        } while (st.done < 19 * 1024 && SDL_GetTicks() < end);
        CHECK(st.stage == ESPF_WRITING && strstr(st.message, "Writing 19 %") == st.message);
        espflash_cancel(f);
        CHECK(wait_end(f, 3000, &st) && st.stage == ESPF_CANCELLED && st.writing_began);
        CHECK(!strcmp(st.message, "Stopped while writing: the dock has no working firmware until it is flashed again"));
        espflash_destroy(f);
    }
    /* no answer while writing: given up after the block was sent three times */
    o.min_timeout_ms = 200;
    f = r ? start(r, a, an, &o) : NULL;
    if (f) {
        CHECK(wait_end(f, 20000, &st) && st.stage == ESPF_FAILED);
        printf("no answer while writing: %s\n", st.message);
        CHECK(strstr(st.message, "No answer to FLASH_DATA (block 20 of 98)") == st.message);
        espflash_destroy(f);
    }
    fakerom_destroy(r);

    /* refused at the start: a file that is not the dock's, no port */
    char err[200];
    a[12] = 5;
    CHECK(espflash_start("/nonexistent", a, an, &o, err, sizeof err) == NULL && strstr(err, "ESP32-C3"));
    a[12] = 9;
    CHECK(espflash_start("", a, an, &o, err, sizeof err) == NULL && !strcmp(err, "no port chosen"));
    /* a port that is not there */
    f = espflash_start("/nonexistent/ttyNONE", a, an, &o, err, sizeof err);
    CHECK(f != NULL);
    if (f) {
        CHECK(wait_end(f, 5000, &st) && st.stage == ESPF_FAILED && strstr(st.message, "Cannot open the port") == st.message &&
              strstr(st.message, "Nothing was written."));
        espflash_destroy(f);
    }
    free(a);
    free(m);
}

int main(void)
{
    if (testdir_enter("test_espflash_tmp") != 0) return 1;
    test_protocol();
    test_images();
    test_real_image();
    test_flash();
    free(g_real);
    testdir_leave();
    TEST_DONE();
}
