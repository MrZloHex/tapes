/* The dock's firmware updater: see espflash.h. The steps and their numbers follow esptool 4.14
 * (loader.py, reset.py, cmds.py write_flash, targets/esp32s3.py) talking to the ROM loader, not its
 * stub: every timeout, the reset sequences, the 4 bytes of padding, the MD5 over the padded image. */
#include "espflash.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "md5.h"
#include "serial.h"

#if defined(_WIN32)
#include <windows.h>
#else
#include <pthread.h>
#include <time.h>
#endif

/* ---------------------------------------------------------------- time, threads */

#if defined(_WIN32)
static long long mono_ms(void) { return (long long)GetTickCount64(); }
static void sleep_ms(int ms) { Sleep((DWORD)(ms < 0 ? 0 : ms)); }
typedef CRITICAL_SECTION mutex_t;
static void mu_init(mutex_t *m) { InitializeCriticalSection(m); }
static void mu_free(mutex_t *m) { DeleteCriticalSection(m); }
static void mu_lock(mutex_t *m) { EnterCriticalSection(m); }
static void mu_unlock(mutex_t *m) { LeaveCriticalSection(m); }
typedef HANDLE thread_t;
static DWORD WINAPI thread_main(LPVOID p);
static int thread_start(thread_t *t, void *arg)
{
    *t = CreateThread(NULL, 0, thread_main, arg, 0, NULL);
    return *t ? 0 : -1;
}
static void thread_join(thread_t *t) { WaitForSingleObject(*t, INFINITE); CloseHandle(*t); }
#else
static long long mono_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long long)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}
static void sleep_ms(int ms)
{
    if (ms <= 0) return;
    struct timespec t = { ms / 1000, (long)(ms % 1000) * 1000000L };
    nanosleep(&t, NULL);
}
typedef pthread_mutex_t mutex_t;
static void mu_init(mutex_t *m) { pthread_mutex_init(m, NULL); }
static void mu_free(mutex_t *m) { pthread_mutex_destroy(m); }
static void mu_lock(mutex_t *m) { pthread_mutex_lock(m); }
static void mu_unlock(mutex_t *m) { pthread_mutex_unlock(m); }
typedef pthread_t thread_t;
static void *thread_main(void *p);
static int thread_start(thread_t *t, void *arg) { return pthread_create(t, NULL, thread_main, arg) == 0 ? 0 : -1; }
static void thread_join(thread_t *t) { pthread_join(*t, NULL); }
#endif

/* ---------------------------------------------------------------- the firmware file */

#define APP_DESC_MAGIC 0xABCD5432u      /* esp_app_desc_t, 0x20 into an app image */
#define PART_MAGIC0 0xAA
#define PART_MAGIC1 0x50
#define PART_TABLE 0x8000

static uint32_t le32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static unsigned le16(const uint8_t *p) { return (unsigned)p[0] | (unsigned)p[1] << 8; }
static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

/* A C string of at most n bytes at p, printable ASCII only (anything else ends it). */
static void cstr(char *out, size_t cap, const uint8_t *p, size_t n)
{
    size_t k = 0;
    for (size_t i = 0; i < n && k + 1 < cap && p[i] >= 0x20 && p[i] < 0x7F; i++) out[k++] = (char)p[i];
    out[k] = 0;
}

void espf_chip_name(int id, char *out, size_t cap)
{
    static const struct { int id; const char *name; } chips[] = {
        { 0, "ESP32" }, { 2, "ESP32-S2" }, { 5, "ESP32-C3" }, { 9, "ESP32-S3" }, { 12, "ESP32-C2" },
        { 13, "ESP32-C6" }, { 16, "ESP32-H2" }, { 18, "ESP32-P4" }, { 20, "ESP32-C61" }, { 23, "ESP32-C5" },
    };
    for (size_t i = 0; i < sizeof chips / sizeof *chips; i++)
        if (chips[i].id == id) {
            snprintf(out, cap, "%s", chips[i].name);
            return;
        }
    snprintf(out, cap, "chip id %d", id);
}

const char *espf_kind_text(espf_kind k)
{
    return k == ESPF_MERGED ? "whole image (bootloader, partitions, app)" : k == ESPF_APP ? "app only" : "refused";
}

/* The image header at `at`: the magic byte and the chip it is for. */
static int check_header(const uint8_t *d, size_t n, size_t at, espf_image *im, const char *what)
{
    if (n < at + 0x60 || d[at] != 0xE9) {
        snprintf(im->why, sizeof im->why, "%s: no ESP32 image there (it does not start with the image byte 0xE9)", what);
        return -1;
    }
    unsigned chip = le16(d + at + 12);
    if (chip != ESPF_CHIP_S3) {
        char name[32];
        espf_chip_name((int)chip, name, sizeof name);
        snprintf(im->why, sizeof im->why, "%s is made for the %s, not for the dock's ESP32-S3", what, name);
        return -1;
    }
    return 0;
}

/* The app's description (esp_app_desc_t) of the app image at `at`: the dock's project, its version. */
static int check_app(const uint8_t *d, size_t n, size_t at, espf_image *im)
{
    if (n < at + 0x20 + 0x50 || le32(d + at + 0x20) != APP_DESC_MAGIC) {
        snprintf(im->why, sizeof im->why, "the app has no description (esp_app_desc_t): not an ESP-IDF app");
        return -1;
    }
    cstr(im->version, sizeof im->version, d + at + 0x20 + 0x10, 32);
    cstr(im->project, sizeof im->project, d + at + 0x20 + 0x30, 32);
    if (strcmp(im->project, ESPF_PROJECT)) {
        snprintf(im->why, sizeof im->why, "not the dock's firmware: its project is \"%.32s\" (the dock's is " ESPF_PROJECT ")",
                 im->project);
        return -1;
    }
    return 0;
}

int espf_check(const uint8_t *d, size_t n, espf_image *im)
{
    memset(im, 0, sizeof *im);
    im->size = n;
    im->kind = ESPF_BAD;
    if (!d || n < 0x100) {
        snprintf(im->why, sizeof im->why, "too small to be a firmware image (%lu bytes)", (unsigned long)n);
        return -1;
    }
    if (d[0] != 0xE9) {
        snprintf(im->why, sizeof im->why, "not an ESP32 firmware image: it does not start with the image byte 0xE9");
        return -1;
    }
    if (check_header(d, n, 0, im, "the image") != 0) return -1;
    if (le32(d + 0x20) == APP_DESC_MAGIC) {             /* an app alone, for its partition */
        if (check_app(d, n, 0, im) != 0) return -1;
        if (n > ESPF_APP_MAX) {
            snprintf(im->why, sizeof im->why, "too big: the app is %lu KB, the dock's app partition holds %u KB",
                     (unsigned long)((n + 1023) / 1024), ESPF_APP_MAX / 1024);
            return -1;
        }
        im->kind = ESPF_APP;
        im->addr = ESPF_APP_ADDR;
        im->range[0].off = 0;
        im->range[0].addr = ESPF_APP_ADDR;
        im->range[0].size = (uint32_t)n;
        im->n_ranges = 1;
        im->write_size = n;
        snprintf(im->layout, sizeof im->layout, "app at 0x%X; bootloader, partition table and settings kept", ESPF_APP_ADDR);
        return 0;
    }
    /* the whole image: the bootloader at 0, the partition table at 0x8000, the app at 0x10000 */
    if (n < ESPF_APP_ADDR + 0x100) {
        snprintf(im->why, sizeof im->why, "a bootloader alone, without the partition table and the app after it");
        return -1;
    }
    if (d[PART_TABLE] != PART_MAGIC0 || d[PART_TABLE + 1] != PART_MAGIC1) {
        snprintf(im->why, sizeof im->why, "no partition table at 0x8000: not a whole image of an ESP-IDF build");
        return -1;
    }
    if (check_header(d, n, ESPF_APP_ADDR, im, "the app at 0x10000") != 0) return -1;
    if (check_app(d, n, ESPF_APP_ADDR, im) != 0) return -1;
    /* the app partition at 0x10000, as the image's own table has it */
    uint32_t part = 0;
    for (size_t e = PART_TABLE; e + 32 <= PART_TABLE + 0xC00 && e + 32 <= n; e += 32) {
        if (d[e] != PART_MAGIC0 || d[e + 1] != PART_MAGIC1) break;
        if (d[e + 2] == 0 && le32(d + e + 4) == ESPF_APP_ADDR) part = le32(d + e + 8);       /* type app */
    }
    if (!part) {
        snprintf(im->why, sizeof im->why, "its partition table has no app at 0x10000");
        return -1;
    }
    if (n - ESPF_APP_ADDR > part || n > ESPF_FLASH_SIZE) {
        snprintf(im->why, sizeof im->why, "too big: the app is %lu KB, its partition holds %lu KB",
                 (unsigned long)((n - ESPF_APP_ADDR + 1023) / 1024), (unsigned long)(part / 1024));
        return -1;
    }
    /* what is written: the bootloader and the partition table up to the first partition (nvs at 0x9000),
     * then each app partition the file covers. The data partitions in between (nvs: the dock's relay
     * map; phy_init) are 0xFF in the file (esptool merge_bin) and are neither erased nor written. */
    uint32_t table_end = PART_TABLE + 0x1000;
    int nvs = 0;
    for (size_t e = PART_TABLE; e + 32 <= PART_TABLE + 0xC00 && e + 32 <= n; e += 32) {
        if (d[e] != PART_MAGIC0 || d[e + 1] != PART_MAGIC1) break;
        uint32_t off = le32(d + e + 4);
        if (off >= PART_TABLE && off < table_end) table_end = off;
        nvs |= d[e + 2] == 1 && d[e + 3] == 2;                                  /* data, nvs */
    }
    if (table_end < PART_TABLE + 0x20) {
        snprintf(im->why, sizeof im->why, "its partition table overlaps a partition");
        return -1;
    }
    im->range[0].off = im->range[0].addr = 0;
    im->range[0].size = table_end;
    im->n_ranges = 1;
    char apps[96] = "";
    for (size_t e = PART_TABLE; e + 32 <= PART_TABLE + 0xC00 && e + 32 <= n && im->n_ranges < ESPF_RANGES; e += 32) {
        if (d[e] != PART_MAGIC0 || d[e + 1] != PART_MAGIC1) break;
        uint32_t off = le32(d + e + 4), size = le32(d + e + 8);
        if (d[e + 2] != 0 || off < table_end || off >= n) continue;             /* not an app, or not in the file */
        uint32_t end = (uint64_t)off + size < n ? off + size : (uint32_t)n;
        espf_range *r = &im->range[im->n_ranges++];
        r->off = r->addr = off;
        r->size = end - off;
        size_t l = strlen(apps);
        snprintf(apps + l, sizeof apps - l, "%s0x%X", l ? ", " : "", (unsigned)off);
    }
    im->write_size = 0;
    for (int i = 0; i < im->n_ranges; i++) im->write_size += im->range[i].size;
    snprintf(im->layout, sizeof im->layout, "bootloader and partition table at 0x0, app%s at %s; %s kept",
             im->n_ranges > 2 ? "s" : "", apps, nvs ? "settings in NVS" : "data partitions");
    im->kind = ESPF_MERGED;
    im->addr = 0;
    return 0;
}

int espf_load(const char *path, uint8_t **data, espf_image *im)
{
    *data = NULL;
    memset(im, 0, sizeof *im);
    FILE *fp = fopen(path, "rb");
    if (!fp) {
        snprintf(im->why, sizeof im->why, "cannot be read");
        return -1;
    }
    /* read in pieces up to the flash's size and a byte (anything bigger is refused) */
    size_t cap = 1 << 20, n = 0;
    uint8_t *buf = malloc(cap);
    while (buf) {
        if (n == cap) {
            if (cap > ESPF_FLASH_SIZE) break;
            uint8_t *nb = realloc(buf, cap * 2);
            if (!nb) {
                free(buf);
                buf = NULL;
                break;
            }
            buf = nb;
            cap *= 2;
        }
        size_t g = fread(buf + n, 1, cap - n, fp);
        n += g;
        if (g == 0) break;
    }
    int err = ferror(fp);
    fclose(fp);
    if (!buf || err) {
        free(buf);
        snprintf(im->why, sizeof im->why, buf ? "cannot be read" : "out of memory");
        return -1;
    }
    if (n > ESPF_FLASH_SIZE) {
        free(buf);
        snprintf(im->why, sizeof im->why, "too big: more than the dock's 8 MB of flash");
        im->size = n;
        return -1;
    }
    if (espf_check(buf, n, im) != 0) {
        free(buf);
        return -1;
    }
    *data = buf;
    return 0;
}

/* ---------------------------------------------------------------- the protocol */

size_t espf_slip(const uint8_t *in, size_t n, uint8_t *out)
{
    size_t k = 0;
    out[k++] = 0xC0;
    for (size_t i = 0; i < n; i++) {
        if (in[i] == 0xC0) {
            out[k++] = 0xDB;
            out[k++] = 0xDC;
        } else if (in[i] == 0xDB) {
            out[k++] = 0xDB;
            out[k++] = 0xDD;
        } else {
            out[k++] = in[i];
        }
    }
    out[k++] = 0xC0;
    return k;
}

uint8_t espf_checksum(const uint8_t *data, size_t n)
{
    uint8_t c = ESPF_CHECKSUM_SEED;
    for (size_t i = 0; i < n; i++) c ^= data[i];
    return c;
}

size_t espf_packet(uint8_t op, const uint8_t *data, uint16_t n, uint32_t chk, uint8_t *out)
{
    out[0] = 0;
    out[1] = op;
    out[2] = (uint8_t)n;
    out[3] = (uint8_t)(n >> 8);
    put32(out + 4, chk);
    if (n) memcpy(out + 8, data, n);
    return (size_t)n + 8;
}

const char *espf_reason(int status, int reason)
{
    (void)status;
    switch (reason) {                   /* esptool util.py, the ROM's codes (0x1nn) */
    case 0x05: return "the message was not understood";
    case 0x06: return "it went wrong";
    case 0x07: return "checksum error";
    case 0x08: return "flash write error";
    case 0x09: return "flash read error";
    case 0x0A: return "flash read length error";
    case 0x0B: return "deflate error";
    default: return "unknown error";
    }
}

static const char *op_name(uint8_t op)
{
    switch (op) {
    case ESPF_SYNC: return "SYNC";
    case ESPF_FLASH_BEGIN: return "FLASH_BEGIN";
    case ESPF_FLASH_DATA: return "FLASH_DATA";
    case ESPF_FLASH_END: return "FLASH_END";
    case ESPF_SPI_SET_PARAMS: return "SPI_SET_PARAMS";
    case ESPF_SPI_ATTACH: return "SPI_ATTACH";
    case ESPF_CHANGE_BAUDRATE: return "CHANGE_BAUDRATE";
    case ESPF_SPI_FLASH_MD5: return "SPI_FLASH_MD5";
    case ESPF_GET_SECURITY_INFO: return "GET_SECURITY_INFO";
    default: return "?";
    }
}

const char *espf_stage_name(espf_stage s)
{
    static const char *const names[] = { "Idle", "Opening the port", "Resetting", "Connecting", "Erasing", "Writing",
                                         "Checking", "Restarting", "Done", "Failed", "Cancelled" };
    return (int)s >= 0 && (size_t)s < sizeof names / sizeof *names ? names[s] : "?";
}

/* ---------------------------------------------------------------- the flash */

#define DEFAULT_TIMEOUT_MS 3000         /* esptool DEFAULT_TIMEOUT */
#define SYNC_TIMEOUT_MS 100             /* SYNC_TIMEOUT */
#define ERASE_MS_PER_MB 40000           /* ERASE_REGION_TIMEOUT_PER_MB (the ROM erases at FLASH_BEGIN) */
#define MD5_MS_PER_MB 8000              /* MD5_TIMEOUT_PER_MB */
#define WRITE_TIMEOUT_MS 10000          /* DEFAULT_SERIAL_WRITE_TIMEOUT */
#define BLOCK_ATTEMPTS 3                /* WRITE_BLOCK_ATTEMPTS */
#define RESET_DELAY_MS 50               /* DEFAULT_RESET_DELAY, and its longer try */
#define RESET_DELAY_LONG_MS 550
#define FAST_BAUD 460800

/* what a read came to besides a packet */
enum { R_TIMEOUT = -1, R_GONE = -2, R_CANCEL = -3, R_UNSUPPORTED = -4 };

struct espflash {
    char port[SERIAL_PATH];
    uint8_t *img;                       /* padded to 4 bytes with 0xFF, as esptool does */
    size_t n;
    espf_image im;
    espf_options o;
    mutex_t mu;
    thread_t th;
    volatile int cancel;
    int finished;
    espf_status st;
    long long t0;
    int last_fold;                      /* the last log line may be written over by the next folded one */
    /* the flash's thread only */
    serial *s;
    uint8_t frame[2048];                /* the SLIP frame coming in */
    size_t fn;
    int in_frame, esc;
    uint8_t rx[512];                    /* read, not yet looked at */
    size_t rxn, rxi;
    char junk[512];                     /* what came outside frames (the ROM's boot log) */
    size_t jn;
    char err[240];                      /* the last command's problem */
    int baud_unsure;                    /* CHANGE_BAUDRATE got no answer: the ROM may have changed its speed anyway */
    size_t sent;                        /* bytes of the ranges written so far */
    uint8_t pkt[8 + 16 + ESPF_BLOCK + 64];      /* a request, and the same in SLIP */
    uint8_t slip[2 * (8 + 16 + ESPF_BLOCK + 64) + 2];
    uint8_t blk[16 + ESPF_BLOCK];               /* a FLASH_DATA's payload */
};

static void notify(espflash *f)
{
    if (f->o.on_change) f->o.on_change(f->o.ctx);
}

/* A line of the log (under the lock); fold: written over the last one if that was folded too. */
static void put_log(espflash *f, int kind, int fold, const char *fmt, ...)
{
    char text[sizeof f->st.log[0].text];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(text, sizeof text, fmt, ap);
    va_end(ap);
    mu_lock(&f->mu);
    espf_status *st = &f->st;
    if (!(fold && f->last_fold && st->n_log > 0)) {
        if (st->n_log == ESPF_LOG) memmove(st->log, st->log + 1, (ESPF_LOG - 1) * sizeof *st->log);
        else st->n_log++;
        st->log_total++;
    }
    espf_line *l = &st->log[st->n_log - 1];
    l->t_ms = mono_ms() - f->t0;
    l->kind = kind;
    snprintf(l->text, sizeof l->text, "%s", text);
    f->last_fold = fold;
    st->gen++;
    mu_unlock(&f->mu);
    notify(f);
}

static void set_stage(espflash *f, espf_stage stage, const char *fmt, ...)
{
    mu_lock(&f->mu);
    f->st.stage = stage;
    if (fmt) {
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(f->st.message, sizeof f->st.message, fmt, ap);
        va_end(ap);
    }
    f->st.gen++;
    mu_unlock(&f->mu);
    notify(f);
}

static int cancelled(espflash *f) { return f->cancel != 0; }

/* Reads one SLIP frame within timeout_ms: its length, or R_TIMEOUT, R_GONE, R_CANCEL. Bytes outside
 * frames are kept in junk (the boot log says which mode the chip started in). */
static int read_frame(espflash *f, uint8_t *out, size_t cap, int timeout_ms)
{
    long long end = mono_ms() + timeout_ms;
    for (;;) {
        while (f->rxi < f->rxn) {
            uint8_t b = f->rx[f->rxi++];
            if (!f->in_frame) {
                if (b == 0xC0) {
                    f->in_frame = 1;
                    f->fn = 0;
                    f->esc = 0;
                } else if (f->jn + 1 < sizeof f->junk) {
                    f->junk[f->jn++] = b >= 0x20 && b < 0x7F ? (char)b : ' ';
                    f->junk[f->jn] = 0;
                }
                continue;
            }
            if (f->esc) {
                f->esc = 0;
                if (b == 0xDC) b = 0xC0;
                else if (b == 0xDD) b = 0xDB;
                else {                                  /* a broken escape: the frame is dropped */
                    f->in_frame = 0;
                    continue;
                }
            } else if (b == 0xDB) {
                f->esc = 1;
                continue;
            } else if (b == 0xC0) {
                if (f->fn == 0) continue;               /* the end of nothing: a new start */
                f->in_frame = 0;
                size_t n = f->fn < cap ? f->fn : cap;
                memcpy(out, f->frame, n);
                return (int)n;
            }
            if (f->fn < sizeof f->frame) f->frame[f->fn++] = b;
            else f->in_frame = 0;                       /* far too long: not the ROM's */
        }
        if (cancelled(f)) return R_CANCEL;
        long long left = end - mono_ms();
        if (left <= 0) return R_TIMEOUT;
        int r = serial_read(f->s, f->rx, sizeof f->rx, left < 50 ? (int)left : 50);
        if (r == SERIAL_GONE) return R_GONE;
        f->rxi = 0;
        f->rxn = r > 0 ? (size_t)r : 0;
    }
}

static void drop_input(espflash *f)
{
    serial_flush_input(f->s);
    f->rxn = f->rxi = 0;
    f->in_frame = 0;
}

static int send_packet(espflash *f, uint8_t op, const uint8_t *data, size_t n, uint32_t chk)
{
    if (n > sizeof f->pkt - 8) return R_GONE;
    size_t pn = espf_packet(op, data, (uint16_t)n, chk, f->pkt);
    size_t sn = espf_slip(f->pkt, pn, f->slip);
    return serial_write(f->s, (const char *)f->slip, sn, WRITE_TIMEOUT_MS) == 0 ? 0 : R_GONE;
}

/* Sends a command (op NULL-less: op 0 only reads) and waits for the answer to it: 0 with the value
 * and the data after the header, or R_*. An answer to another command is passed over (the extra
 * answers to SYNC); one that says it did not understand is R_UNSUPPORTED. */
static int command(espflash *f, uint8_t op, const uint8_t *data, size_t n, uint32_t chk, int timeout_ms, uint32_t *val,
                   uint8_t *resp, size_t *resp_n)
{
    if (op && send_packet(f, op, data, n, chk) != 0) return R_GONE;
    long long end = mono_ms() + timeout_ms;
    uint8_t p[sizeof f->frame];
    for (;;) {
        long long left = end - mono_ms();
        if (left <= 0) return R_TIMEOUT;
        int k = read_frame(f, p, sizeof p, (int)left);
        if (k < 0) return k;
        if (k < 8 || p[0] != 1) continue;
        size_t dn = (size_t)k - 8;
        if (!op || p[1] == op) {
            if (val) *val = le32(p + 4);
            if (resp) memcpy(resp, p + 8, dn);
            if (resp_n) *resp_n = dn;
            return 0;
        }
        if (dn >= 2 && p[8] != 0 && p[9] == 0x05) return R_UNSUPPORTED;
    }
}

static int timeout_floor(espflash *f, long long ms)
{
    long long lo = f->o.min_timeout_ms > 0 ? f->o.min_timeout_ms : DEFAULT_TIMEOUT_MS;
    if (ms < lo) ms = lo;
    if (ms > 240000) ms = 240000;               /* MAX_TIMEOUT */
    return (int)ms;
}

/* A command whose answer ends in the status bytes (two after resp_len bytes of data: esptool's
 * check_command): 0 if it went well, with the data in resp; else R_* and why in f->err. */
static int check(espflash *f, const char *what, uint8_t op, const uint8_t *data, size_t n, uint32_t chk, int timeout_ms,
                 size_t resp_len, uint8_t *resp)
{
    uint8_t r[sizeof f->frame];
    size_t rn = 0;
    uint32_t val = 0;
    int rc = command(f, op, data, n, chk, timeout_ms, &val, r, &rn);
    if (rc == R_TIMEOUT) snprintf(f->err, sizeof f->err, "no answer to %s (%s) within %.1f s", op_name(op), what, timeout_ms / 1000.0);
    else if (rc == R_GONE) snprintf(f->err, sizeof f->err, "the port went away during %s (the cable pulled?)", op_name(op));
    else if (rc == R_UNSUPPORTED) snprintf(f->err, sizeof f->err, "the ESP32 does not know %s (%s)", op_name(op), what);
    else if (rc == R_CANCEL) snprintf(f->err, sizeof f->err, "cancelled");
    if (rc != 0) return rc;
    const uint8_t *s = rn >= resp_len + 2 ? r + resp_len : r;
    if (rn < 2 || s[0] != 0) {
        if (rn >= 2 && s[0] != 0)
            snprintf(f->err, sizeof f->err, "the ESP32 refused %s (%s): %s (0x%02X 0x%02X)", op_name(op), what,
                     espf_reason(s[0], s[1]), s[0], s[1]);
        else snprintf(f->err, sizeof f->err, "the ESP32's answer to %s (%s) is too short", op_name(op), what);
        return R_UNSUPPORTED;
    }
    if (rn < resp_len + 2) {
        snprintf(f->err, sizeof f->err, "the ESP32's answer to %s (%s) is too short", op_name(op), what);
        return R_UNSUPPORTED;
    }
    if (resp && resp_len) memcpy(resp, r, resp_len);
    return 0;
}

/* ---- into the loader ---- */

enum { RESET_TIGHT, RESET_CLASSIC };

/* One reset into the loader (reset.py): 0, or -1 when the port cannot set the lines. */
static int reset_into_loader(espflash *f, int kind, int delay_ms)
{
    serial *s = f->s;
    if (kind == RESET_TIGHT) {                  /* UnixTightReset: both lines in one call */
        if (serial_set_dtr_rts(s, 0, 0) != 0) return -1;
        serial_set_dtr_rts(s, 1, 1);
        serial_set_dtr_rts(s, 0, 1);            /* IO0 high, EN low: in reset */
        sleep_ms(100);
        serial_set_dtr_rts(s, 1, 0);            /* IO0 low, EN high: out of reset, into the loader */
        sleep_ms(delay_ms);
        serial_set_dtr_rts(s, 0, 0);            /* IO0 high: done */
        serial_set_dtr(s, 0);
        return 0;
    }
    if (serial_set_dtr(s, 0) != 0) return -1;   /* ClassicReset: IO0 high */
    serial_set_rts(s, 1);                       /* EN low: in reset */
    sleep_ms(100);
    serial_set_dtr(s, 1);                       /* IO0 low */
    serial_set_rts(s, 0);                       /* EN high: out of reset, into the loader */
    sleep_ms(delay_ms);
    serial_set_dtr(s, 0);                       /* IO0 high: done */
    return 0;
}

/* HardReset: an RTS pulse, the chip starts what is in its flash. -1 when RTS cannot be set. */
static int hard_reset(espflash *f)
{
    if (serial_set_rts(f->s, 1) != 0) return -1;
    sleep_ms(100);
    serial_set_rts(f->s, 0);
    return 0;
}

/* One SYNC (loader.py sync): the first answer within 100 ms, then the others it sends are read. */
static int sync_once(espflash *f)
{
    uint8_t d[36] = { 0x07, 0x07, 0x12, 0x20 };
    memset(d + 4, 0x55, 32);
    uint32_t val = 0;
    int rc = command(f, ESPF_SYNC, d, sizeof d, 0, SYNC_TIMEOUT_MS, &val, NULL, NULL);
    if (rc != 0) return rc;
    for (int i = 0; i < 7; i++)
        if (command(f, 0, NULL, 0, 0, SYNC_TIMEOUT_MS, NULL, NULL, NULL) != 0) break;
    return val == 0 ? 1 : 0;                    /* 0 from a stub, not the ROM (never here: no stub runs) */
}

/* Up to five SYNC (_connect_attempt). 0 when the loader answered. */
static int sync_round(espflash *f)
{
    for (int k = 0; k < 5; k++) {
        if (cancelled(f)) return R_CANCEL;
        drop_input(f);
        int rc = sync_once(f);
        if (rc >= 0) return 0;
        if (rc == R_GONE || rc == R_CANCEL) return rc;
        sleep_ms(50);
    }
    return R_TIMEOUT;
}

/* What the ROM's boot log says ("boot:0x8 (SPI_FAST_FLASH_BOOT)"): 1 it waits for a download, 0 it
 * started from its flash, -1 nothing came. */
static int boot_mode(espflash *f, char *out, size_t cap)
{
    const char *b = strstr(f->junk, "boot:0x");
    if (!b) return -1;
    size_t k = 0;
    while (b[k] && b[k] != ' ' && k + 1 < cap) {
        out[k] = b[k];
        k++;
    }
    out[k] = 0;
    return strstr(b, "waiting for download") || strstr(b, "DOWNLOAD") ? 1 : 0;
}

#define NO_ANSWER "No answer from the ESP32. Is the cable in the COM socket (not USB)? Or hold BOOT, tap RST, let go " \
                  "of BOOT, and press Flash again."

/* Resets the chip into its loader and SYNCs (loader.py connect). 0 connected; else R_* and the
 * message set. */
static int connect_loader(espflash *f)
{
    int attempts = f->o.connect_attempts > 0 ? f->o.connect_attempts : 7;
#if defined(_WIN32)
    static const int seq[][2] = { { RESET_CLASSIC, RESET_DELAY_MS }, { RESET_CLASSIC, RESET_DELAY_LONG_MS } };
#else
    static const int seq[][2] = { { RESET_TIGHT, RESET_DELAY_MS }, { RESET_TIGHT, RESET_DELAY_LONG_MS },
                                  { RESET_CLASSIC, RESET_DELAY_MS }, { RESET_CLASSIC, RESET_DELAY_LONG_MS } };
#endif
    int nseq = (int)(sizeof seq / sizeof *seq), lines = -1, rc = R_TIMEOUT;
    for (int i = 0; i < attempts; i++) {
        if (cancelled(f)) return R_CANCEL;
        set_stage(f, ESPF_RESETTING, "Resetting the ESP32 into its loader (DTR, RTS)");
        drop_input(f);
        f->jn = 0;
        f->junk[0] = 0;
        const int *s = seq[i % nseq];
        if (reset_into_loader(f, s[0], s[1]) != 0) {
            lines = 0;
            mu_lock(&f->mu);
            f->st.lines_ok = 0;
            mu_unlock(&f->mu);
            put_log(f, ESPF_L_ERROR, 0, "this port cannot set DTR and RTS: the ESP32 is not reset, only asked");
            break;
        }
        if (lines < 0) {
            lines = 1;
            mu_lock(&f->mu);
            f->st.lines_ok = 1;
            mu_unlock(&f->mu);
        }
        put_log(f, ESPF_L_INFO, 0, "reset into the loader (%s, %d ms)", s[0] == RESET_TIGHT ? "both lines at once" : "DTR, then RTS",
                s[1]);
        set_stage(f, ESPF_CONNECTING, "Connecting to the ESP32's loader (SYNC)");
        /* the boot log: in which mode it started */
        uint8_t tmp[8];
        read_frame(f, tmp, 0, 20);
        char bm[48];
        int mode = boot_mode(f, bm, sizeof bm);
        if (mode >= 0) put_log(f, ESPF_L_ANSWER, 0, "boot log: %s%s", bm, mode ? " (waiting for download)" : "");
        rc = sync_round(f);
        if (rc == 0 || rc == R_GONE || rc == R_CANCEL) break;
        put_log(f, ESPF_L_ERROR, 0, "no answer to SYNC (try %d of %d)", i + 1, attempts);
    }
    if (rc != 0 && rc != R_GONE && rc != R_CANCEL) {
        /* the board may be in its loader already (BOOT held, RST tapped; or its native USB port) */
        set_stage(f, ESPF_CONNECTING, "Connecting to the ESP32's loader without a reset (SYNC)");
        put_log(f, ESPF_L_INFO, 0, "asking without a reset (a board held in its loader)");
        rc = sync_round(f);
    }
    if (rc == R_GONE) snprintf(f->err, sizeof f->err, "The port went away while connecting (the cable pulled?).");
    else if (rc == R_CANCEL) snprintf(f->err, sizeof f->err, "cancelled");
    else if (rc != 0) {
        char bm[48];
        if (boot_mode(f, bm, sizeof bm) == 0)
            snprintf(f->err, sizeof f->err, "The ESP32 started its firmware (%s), not its loader. Hold BOOT, tap RST, let go of BOOT, "
                     "and press Flash again.", bm);
        else snprintf(f->err, sizeof f->err, "%s", NO_ANSWER);
    }
    if (rc == 0) put_log(f, ESPF_L_ANSWER, 0, "SYNC: the ROM loader answers");
    return rc;
}

/* ---- the steps ---- */

/* The chip's id (GET_SECURITY_INFO, 20 bytes on the ESP32-S3: flags, crypt count, key purposes, chip
 * id, API version). 0 if it is the dock's ESP32-S3. */
static int check_chip(espflash *f)
{
    uint8_t r[24];
    put_log(f, ESPF_L_SENT, 0, "GET_SECURITY_INFO");
    int rc = check(f, "the chip's id", ESPF_GET_SECURITY_INFO, NULL, 0, 0, timeout_floor(f, 0), 20, r);
    if (rc == R_GONE || rc == R_CANCEL) return rc;
    if (rc == R_TIMEOUT) {                      /* it answered SYNC: a loader is there, this answer got lost */
        snprintf(f->err, sizeof f->err, "The ESP32 answered SYNC but not GET_SECURITY_INFO (the chip's id). Nothing was "
                 "written: press Flash again.");
        return rc;
    }
    if (rc != 0) {                              /* refused or not known: a chip without it */
        char why[sizeof f->err];
        snprintf(why, sizeof why, "%s", f->err);
        snprintf(f->err, sizeof f->err, "The chip does not say its id (%.100s): it is an older ESP32 or an ESP32-S2, not the "
                 "dock's ESP32-S3. Nothing was written.", why);
        return rc;
    }
    uint32_t flags = le32(r);
    int id = (int)le32(r + 12);
    char name[32];
    espf_chip_name(id, name, sizeof name);
    mu_lock(&f->mu);
    f->st.chip_id = id;
    f->st.gen++;
    mu_unlock(&f->mu);
    put_log(f, ESPF_L_ANSWER, 0, "chip: %s (id %d)%s", name, id, flags & 4 ? ", secure download mode" : "");
    if (id != ESPF_CHIP_S3) {
        snprintf(f->err, sizeof f->err, "This is an %s, not the dock's ESP32-S3. Nothing was written.", name);
        return R_UNSUPPORTED;
    }
    if (flags & 4) {
        snprintf(f->err, sizeof f->err, "The ESP32-S3 is in secure download mode: what is written cannot be checked. "
                 "Nothing was written.");
        return R_UNSUPPORTED;
    }
    return 0;
}

/* The faster speed (change_baud; the ROM takes the new speed and 0). It stays at 115200 when the
 * port cannot, or the ROM does not answer. */
static int faster(espflash *f)
{
    int baud = f->o.baud > 0 ? f->o.baud : FAST_BAUD;
    if (baud == 115200) return 0;
    if (serial_set_baud(f->s, baud) != 0 || serial_set_baud(f->s, 115200) != 0) {
        serial_set_baud(f->s, 115200);
        put_log(f, ESPF_L_ERROR, 0, "this port cannot run at %d baud: it stays at 115200", baud);
        return 0;
    }
    uint8_t d[8];
    put32(d, (uint32_t)baud);
    put32(d + 4, 0);
    put_log(f, ESPF_L_SENT, 0, "CHANGE_BAUDRATE %d", baud);
    int rc = command(f, ESPF_CHANGE_BAUDRATE, d, sizeof d, 0, timeout_floor(f, 0), NULL, NULL, NULL);
    if (rc == R_GONE || rc == R_CANCEL) return rc;
    if (rc != 0) {
        /* the ROM may have changed all the same (its answer lost): the next command tells */
        f->baud_unsure = 1;
        put_log(f, ESPF_L_ERROR, 0, "no answer to CHANGE_BAUDRATE: going on at 115200 (it may have changed anyway)");
        return 0;
    }
    if (serial_set_baud(f->s, baud) != 0) {
        put_log(f, ESPF_L_ERROR, 0, "the port did not take %d baud", baud);
        snprintf(f->err, sizeof f->err, "The ESP32 changed to %d baud, but this port could not follow. Press RST on the board "
                 "and Flash again.", baud);
        return R_UNSUPPORTED;
    }
    sleep_ms(50);                               /* what is sent while the speed changes is noise */
    drop_input(f);
    mu_lock(&f->mu);
    f->st.baud = baud;
    f->st.gen++;
    mu_unlock(&f->mu);
    put_log(f, ESPF_L_ANSWER, 0, "now at %d baud", baud);
    return 0;
}

static int spi_setup(espflash *f)
{
    uint8_t d[24];
    memset(d, 0, 8);                            /* hspi_arg 0 (the default SPI pins), is_legacy 0, reserved */
    put_log(f, ESPF_L_SENT, 0, "SPI_ATTACH");
    int rc = check(f, "the flash's pins", ESPF_SPI_ATTACH, d, 8, 0, timeout_floor(f, 0), 0, NULL);
    if (rc == R_TIMEOUT && f->baud_unsure) {
        snprintf(f->err, sizeof f->err, "No answer after the speed change: the ESP32 may have changed its speed while "
                 "Tapes did not. Nothing was written. Press RST on the board (or plug it in again) and press Flash again.");
        return rc;
    }
    if (rc != 0) return rc;
    put32(d, 0);                                /* fl_id */
    put32(d + 4, ESPF_FLASH_SIZE);              /* total size */
    put32(d + 8, 64 * 1024);                    /* block */
    put32(d + 12, 4 * 1024);                    /* sector */
    put32(d + 16, 256);                         /* page */
    put32(d + 20, 0xFFFF);                      /* status mask */
    put_log(f, ESPF_L_SENT, 0, "SPI_SET_PARAMS 8 MB");
    return check(f, "the flash's size", ESPF_SPI_SET_PARAMS, d, 24, 0, timeout_floor(f, 0), 0, NULL);
}

/* One range of the file: FLASH_BEGIN (the ROM erases it), FLASH_DATA in 1 KB blocks (the last padded
 * with 0xFF), each block tried up to three times. */
static int write_range(espflash *f, const espf_range *r)
{
    size_t len = (r->size + 3) & ~(size_t)3;    /* padded to 4 bytes as esptool does (img has the padding) */
    const uint8_t *src = f->img + r->off;
    uint32_t blocks = (uint32_t)((len + ESPF_BLOCK - 1) / ESPF_BLOCK);
    uint8_t d[20];
    put32(d, (uint32_t)len);                    /* erase size: the ESP32-S3's ROM erases just that */
    put32(d + 4, blocks);
    put32(d + 8, ESPF_BLOCK);
    put32(d + 12, r->addr);
    put32(d + 16, 0);                           /* not encrypted (the ESP32-S3's ROM takes this fifth word) */
    mu_lock(&f->mu);
    f->st.writing_began = 1;                    /* the erase takes the old firmware */
    mu_unlock(&f->mu);
    set_stage(f, ESPF_ERASING, "Erasing %lu KB at 0x%05X", (unsigned long)((len + 1023) / 1024), (unsigned)r->addr);
    put_log(f, ESPF_L_SENT, 0, "FLASH_BEGIN 0x%05X, %lu bytes, %u blocks", (unsigned)r->addr, (unsigned long)len,
            (unsigned)blocks);
    long long t = mono_ms();
    int rc = check(f, "erasing", ESPF_FLASH_BEGIN, d, sizeof d, 0, timeout_floor(f, (long long)ERASE_MS_PER_MB * (long long)len / 1000000),
                   0, NULL);
    if (rc != 0) return rc;
    put_log(f, ESPF_L_ANSWER, 0, "erased in %.1f s", (double)(mono_ms() - t) / 1000);
    uint8_t *blk = f->blk;
    t = mono_ms();
    for (uint32_t seq = 0; seq < blocks; seq++) {
        if (cancelled(f)) return R_CANCEL;
        size_t off = (size_t)seq * ESPF_BLOCK, n = len - off < ESPF_BLOCK ? len - off : ESPF_BLOCK;
        put32(blk, ESPF_BLOCK);
        put32(blk + 4, seq);
        put32(blk + 8, 0);
        put32(blk + 12, 0);
        memcpy(blk + 16, src + off, n);
        memset(blk + 16 + n, 0xFF, ESPF_BLOCK - n);             /* the last one padded */
        uint8_t chk = espf_checksum(blk + 16, ESPF_BLOCK);
        put_log(f, ESPF_L_SENT, 1, "FLASH_DATA %u of %u at 0x%05X", (unsigned)(seq + 1), (unsigned)blocks,
                (unsigned)(r->addr + off));
        for (int att = 0;; att++) {
            char what[48];
            snprintf(what, sizeof what, "block %u of %u", (unsigned)(seq + 1), (unsigned)blocks);
            rc = check(f, what, ESPF_FLASH_DATA, blk, 16 + ESPF_BLOCK, chk, timeout_floor(f, 0), 0, NULL);
            if (rc == 0 || rc == R_GONE || rc == R_CANCEL || att + 1 >= BLOCK_ATTEMPTS) break;
            put_log(f, ESPF_L_ERROR, 0, "%s: sent again", f->err);
        }
        if (rc != 0) return rc;
        size_t in_range = off + n > r->size ? r->size : off + n;
        mu_lock(&f->mu);
        f->st.done = f->sent + in_range;
        int pct = (int)(100 * f->st.done / (f->st.total ? f->st.total : 1));
        snprintf(f->st.message, sizeof f->st.message, "Writing %d %%" " \xC2\xB7 " "%lu of %lu KB at %d baud", pct,
                 (unsigned long)(f->st.done / 1024), (unsigned long)((f->st.total + 512) / 1024), f->st.baud);
        f->st.stage = ESPF_WRITING;
        f->st.gen++;
        mu_unlock(&f->mu);
        notify(f);
    }
    f->sent += r->size;
    double secs = (double)(mono_ms() - t) / 1000;
    put_log(f, ESPF_L_ANSWER, 0, "wrote %lu bytes at 0x%05X in %.1f s (%.0f kbit/s)", (unsigned long)len, (unsigned)r->addr,
            secs, secs > 0 ? (double)len * 8 / secs / 1000 : 0.0);
    return 0;
}

/* SPI_FLASH_MD5 over a range written (the ROM answers 32 hex digits), against the file's own. */
static int verify_range(espflash *f, const espf_range *r)
{
    size_t len = (r->size + 3) & ~(size_t)3;
    set_stage(f, ESPF_CHECKING, "Checking what was written at 0x%05X (MD5)", (unsigned)r->addr);
    char want[33], got[33];
    md5_of(f->img + r->off, len, want);
    uint8_t d[16], rb[32];
    put32(d, r->addr);
    put32(d + 4, (uint32_t)len);
    put32(d + 8, 0);
    put32(d + 12, 0);
    put_log(f, ESPF_L_SENT, 0, "SPI_FLASH_MD5 0x%05X, %lu bytes", (unsigned)r->addr, (unsigned long)len);
    int rc = check(f, "the check", ESPF_SPI_FLASH_MD5, d, sizeof d, 0, timeout_floor(f, (long long)MD5_MS_PER_MB * (long long)len / 1000000),
                   32, rb);
    if (rc != 0) return rc;
    for (int i = 0; i < 32; i++) got[i] = (char)(rb[i] >= 'A' && rb[i] <= 'F' ? rb[i] - 'A' + 'a' : rb[i]);
    got[32] = 0;
    if (strcmp(got, want)) {
        put_log(f, ESPF_L_ERROR, 0, "MD5 of the flash %.32s, of the file %.32s", got, want);
        snprintf(f->err, sizeof f->err, "What the ESP32 read back at 0x%05X is not what was sent (MD5 %.8s" "\xE2\x80\xA6"
                 ", the file's %.8s" "\xE2\x80\xA6" ").", (unsigned)r->addr, got, want);
        return R_UNSUPPORTED;
    }
    put_log(f, ESPF_L_ANSWER, 0, "MD5 %.32s: the same as the file's", got);
    return 0;
}

/* Each range in turn: written, then checked (as esptool write_flash does per file). */
static int write_image(espflash *f)
{
    put_log(f, ESPF_L_INFO, 0, "writes %s", f->im.layout);
    for (int i = 0; i < f->im.n_ranges; i++) {
        int rc = write_range(f, &f->im.range[i]);
        if (rc == 0) rc = verify_range(f, &f->im.range[i]);
        if (rc != 0) return rc;
    }
    return 0;
}

/* Starts the new firmware: an RTS pulse; on a port without the lines, the ROM is told to run it
 * (esptool's soft reset: FLASH_BEGIN of nothing, FLASH_END "run the user code"). */
static void restart(espflash *f)
{
    set_stage(f, ESPF_RESTARTING, "Restarting the ESP32 into the new firmware");
    if (f->st.lines_ok != 0 && hard_reset(f) == 0) {
        put_log(f, ESPF_L_INFO, 0, "hard reset (RTS)");
        return;
    }
    uint8_t d[20] = { 0 };
    put32(d + 8, ESPF_BLOCK);
    put_log(f, ESPF_L_SENT, 0, "FLASH_BEGIN 0, FLASH_END: run the new firmware");
    if (check(f, "starting the firmware", ESPF_FLASH_BEGIN, d, sizeof d, 0, timeout_floor(f, 0), 0, NULL) == 0) {
        uint8_t e[4];
        put32(e, 1);                            /* 1: run the user code (0 would reboot into the loader again) */
        if (check(f, "starting the firmware", ESPF_FLASH_END, e, sizeof e, 0, timeout_floor(f, 0), 0, NULL) != 0)
            put_log(f, ESPF_L_INFO, 0, "no answer to FLASH_END: press RST on the board if the dock does not start");
    } else {
        put_log(f, ESPF_L_INFO, 0, "%s: press RST on the board", f->err);
    }
}

static void finish(espflash *f, espf_stage stage, const char *fmt, ...)
{
    mu_lock(&f->mu);
    f->st.stage = stage;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(f->st.message, sizeof f->st.message, fmt, ap);
    va_end(ap);
    f->finished = 1;
    f->st.gen++;
    mu_unlock(&f->mu);
    put_log(f, stage == ESPF_DONE ? ESPF_L_ANSWER : ESPF_L_ERROR, 0, "%s", stage == ESPF_DONE ? "done" : stage == ESPF_CANCELLED ? "cancelled" : "failed");
}

static void run(espflash *f)
{
    char err[200];
    set_stage(f, ESPF_OPENING, "Opening %s", f->port);
    put_log(f, ESPF_L_INFO, 0, "%s: firmware %s, %s, %lu bytes at 0x%05X", f->port, f->im.version[0] ? f->im.version : "?",
            f->im.kind == ESPF_MERGED ? "whole image" : "app only", (unsigned long)f->im.size, (unsigned)f->im.addr);
    /* a port held open by someone else (the dock thread letting go of it) is tried again for 2 s */
    long long until = mono_ms() + 2000;
    int busy = 0, said = 0;
    while (!(f->s = serial_open_raw(f->port, 115200, &busy, err, sizeof err)) && busy && mono_ms() < until && !cancelled(f)) {
        if (!said++) put_log(f, ESPF_L_INFO, 0, "the port is busy: waiting for it");
        sleep_ms(100);
    }
    if (!f->s) {
        finish(f, ESPF_FAILED, "Cannot open the port: %s. Nothing was written.", err);
        return;
    }
    int rc = connect_loader(f);
    if (rc == 0) rc = check_chip(f);
    if (rc == 0) rc = faster(f);
    if (rc == 0) rc = spi_setup(f);
    int began = 0;
    if (rc == 0 && cancelled(f)) rc = R_CANCEL;
    if (rc == 0) {
        rc = write_image(f);
        began = 1;
    }
    if (rc != 0 && !f->err[0]) snprintf(f->err, sizeof f->err, "It went wrong (no reason given).");
    if (rc != 0 && f->err[0] >= 'a' && f->err[0] <= 'z') f->err[0] = (char)(f->err[0] - 'a' + 'A');    /* a sentence */
    if (rc == 0) {
        restart(f);
        finish(f, ESPF_DONE, "Done: firmware %s written and checked; the dock restarts", f->im.version);
    } else if (!began) {
        /* nothing written: back into the firmware it has (when it was reset into the loader) */
        int connected = f->st.chip_id >= 0;
        if (f->st.lines_ok == 1 && rc != R_GONE) hard_reset(f);
        if (rc == R_CANCEL)
            finish(f, ESPF_CANCELLED, "Cancelled: nothing was written, the dock keeps its firmware%s",
                   f->st.lines_ok == 1 || !connected ? "" : " (press RST on the board to start it)");
        else
            finish(f, ESPF_FAILED, "%s", f->err);
    } else if (rc == R_CANCEL) {
        finish(f, ESPF_CANCELLED, "Stopped while writing: the dock has no working firmware until it is flashed again");
    } else {
        finish(f, ESPF_FAILED, "%s%s The dock has no working firmware until it is flashed again: press Flash again.", f->err,
               f->err[0] && f->err[strlen(f->err) - 1] == '.' ? "" : ".");
    }
    serial_close(f->s);
    f->s = NULL;
}

#if defined(_WIN32)
static DWORD WINAPI thread_main(LPVOID p)
{
    run(p);
    return 0;
}
#else
static void *thread_main(void *p)
{
    run(p);
    return NULL;
}
#endif

espflash *espflash_start(const char *port, const uint8_t *image, size_t n, const espf_options *o, char *err, size_t errcap)
{
    espf_image im;
    if (espf_check(image, n, &im) != 0) {
        if (err) snprintf(err, errcap, "%s", im.why);
        return NULL;
    }
    if (!port || !port[0]) {
        if (err) snprintf(err, errcap, "no port chosen");
        return NULL;
    }
    espflash *f = calloc(1, sizeof *f);
    size_t padded = (n + 3) & ~(size_t)3;
    uint8_t *img = f ? malloc(padded) : NULL;
    if (!f || !img) {
        free(f);
        if (err) snprintf(err, errcap, "out of memory");
        return NULL;
    }
    memcpy(img, image, n);
    memset(img + n, 0xFF, padded - n);
    snprintf(f->port, sizeof f->port, "%s", port);
    f->img = img;
    f->n = padded;
    f->im = im;
    if (o) f->o = *o;
    f->t0 = mono_ms();
    f->st.stage = ESPF_OPENING;
    f->st.total = im.write_size;
    f->st.baud = 115200;
    f->st.chip_id = -1;
    f->st.lines_ok = -1;
    snprintf(f->st.message, sizeof f->st.message, "Opening %s", port);
    mu_init(&f->mu);
    if (thread_start(&f->th, f) != 0) {
        mu_free(&f->mu);
        free(img);
        free(f);
        if (err) snprintf(err, errcap, "cannot start a thread");
        return NULL;
    }
    return f;
}

void espflash_get(espflash *f, espf_status *out)
{
    mu_lock(&f->mu);
    *out = f->st;
    mu_unlock(&f->mu);
}

void espflash_cancel(espflash *f)
{
    if (f) f->cancel = 1;
}

int espflash_finished(espflash *f)
{
    mu_lock(&f->mu);
    int r = f->finished;
    mu_unlock(&f->mu);
    return r;
}

void espflash_destroy(espflash *f)
{
    if (!f) return;
    f->cancel = 1;
    thread_join(&f->th);
    mu_free(&f->mu);
    free(f->img);
    free(f);
}
