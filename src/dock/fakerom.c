#define _XOPEN_SOURCE 700
#include "fakerom.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
fakerom *fakerom_create(const fakerom_options *o) { (void)o; return NULL; }
void fakerom_destroy(fakerom *f) { (void)f; }
const char *fakerom_path(const fakerom *f) { (void)f; return ""; }
int fakerom_read(fakerom *f, uint32_t addr, uint8_t *out, size_t n) { (void)f; (void)addr; (void)out; (void)n; return -1; }
int fakerom_count(fakerom *f, int op) { (void)f; (void)op; return 0; }
void fakerom_baud(fakerom *f, int *baud, int *old) { (void)f; *baud = *old = 0; }
void fakerom_begin(fakerom *f, uint32_t *addr, uint32_t *size, int *words) { (void)f; *addr = *size = 0; *words = 0; }
int fakerom_end(fakerom *f) { (void)f; return -1; }
int fakerom_begins(fakerom *f, uint32_t *addr, uint32_t *size, int max) { (void)f; (void)addr; (void)size; (void)max; return 0; }
#else
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <time.h>
#include <unistd.h>

#include "espflash.h"
#include "md5.h"

#define FLASH_SIZE ESPF_FLASH_SIZE
#define SECTOR 4096

struct fakerom {
    fakerom_options o;
    int master;
    char path[128];
    pthread_t th;
    volatile int quit;
    pthread_mutex_t mu;
    uint8_t *flash;
    int count[256];
    int baud, old_baud;
    uint32_t begin_addr, begin_size, begin_blocksize;
    int begin_words, in_flash;
    uint32_t next_seq;
    int end_word;
    int bad_left;                       /* refusals of bad_block still to come; -1 always */
    uint32_t begins[16][2];             /* the FLASH_BEGINs that erased something */
    int n_begins;
    int gone_deaf;                      /* no_baud 2: after CHANGE_BAUDRATE */
};

static uint32_t le32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static void sleep_ms(int ms)
{
    struct timespec t = { ms / 1000, (long)(ms % 1000) * 1000000L };
    nanosleep(&t, NULL);
}

static void write_all(fakerom *f, const uint8_t *p, size_t n)
{
    while (n) {
        ssize_t w = write(f->master, p, n);
        if (w > 0) {
            p += w;
            n -= (size_t)w;
        } else if (w < 0 && errno != EINTR && errno != EAGAIN) {
            return;
        } else {
            sleep_ms(1);
        }
    }
}

/* An answer as the ESP32-S3's ROM gives it: direction 1, the op, the size, a value, the data and
 * four status bytes (status, reason and two reserved). */
static void reply(fakerom *f, uint8_t op, uint32_t val, const uint8_t *data, size_t n, uint8_t status, uint8_t reason)
{
    uint8_t p[8 + 64 + 4], s[2 * sizeof p + 2];
    if (n > 64) n = 64;
    p[0] = 1;
    p[1] = op;
    p[2] = (uint8_t)(n + 4);
    p[3] = (uint8_t)((n + 4) >> 8);
    put32(p + 4, val);
    if (n) memcpy(p + 8, data, n);
    p[8 + n] = status;
    p[9 + n] = reason;
    p[10 + n] = 0;
    p[11 + n] = 0;
    size_t sn = espf_slip(p, n + 12, s);
    write_all(f, s, sn);
}

static void handle(fakerom *f, const uint8_t *p, size_t n)
{
    if (n < 8 || p[0] != 0) return;
    uint8_t op = p[1];
    size_t size = (size_t)p[2] | (size_t)p[3] << 8;
    uint32_t chk = le32(p + 4);
    const uint8_t *d = p + 8;
    if (size > n - 8) size = n - 8;
    pthread_mutex_lock(&f->mu);
    f->count[op]++;
    pthread_mutex_unlock(&f->mu);
    if (f->o.deaf || f->gone_deaf || (f->o.mute_op && op == f->o.mute_op)) return;
    if (f->o.refuse_op && op == f->o.refuse_op) {
        reply(f, op, 0, NULL, 0, 1, 0x05);
        return;
    }
    switch (op) {
    case ESPF_SYNC: {
        static const uint8_t want[4] = { 0x07, 0x07, 0x12, 0x20 };
        if (size != 36 || memcmp(d, want, 4)) return;
        for (int i = 0; i < 8; i++) reply(f, op, 0x20120707, NULL, 0, 0, 0);    /* the ROM answers eight times */
        return;
    }
    case ESPF_GET_SECURITY_INFO: {
        uint8_t r[20] = { 0 };
        put32(r + 12, (uint32_t)(f->o.chip_id ? f->o.chip_id : ESPF_CHIP_S3));
        put32(r + 16, 0);
        reply(f, op, 0, r, sizeof r, 0, 0);
        return;
    }
    case ESPF_SPI_ATTACH: reply(f, op, 0, NULL, 0, size == 8 ? 0 : 1, size == 8 ? 0 : 0x05); return;
    case ESPF_SPI_SET_PARAMS: reply(f, op, 0, NULL, 0, size == 24 ? 0 : 1, size == 24 ? 0 : 0x05); return;
    case ESPF_CHANGE_BAUDRATE:
        if (size != 8) return;
        pthread_mutex_lock(&f->mu);
        f->baud = (int)le32(d);
        f->old_baud = (int)le32(d + 4);
        pthread_mutex_unlock(&f->mu);
        if (!f->o.no_baud) reply(f, op, 0, NULL, 0, 0, 0);
        if (f->o.no_baud == 2) f->gone_deaf = 1;
        return;
    case ESPF_FLASH_BEGIN: {
        if (size != 16 && size != 20) {
            reply(f, op, 0, NULL, 0, 1, 0x05);
            return;
        }
        uint32_t esize = le32(d), bs = le32(d + 8), off = le32(d + 12);
        if (size != 20 || off >= FLASH_SIZE || esize > FLASH_SIZE - off || bs == 0) {
            reply(f, op, 0, NULL, 0, 1, 0x05);              /* the ESP32-S3's ROM wants the fifth word */
            return;
        }
        if (f->o.erase_ms > 0 && esize) sleep_ms(f->o.erase_ms);
        pthread_mutex_lock(&f->mu);
        uint32_t a = off / SECTOR * SECTOR, b = (off + esize + SECTOR - 1) / SECTOR * SECTOR;
        if (b > FLASH_SIZE) b = FLASH_SIZE;
        if (esize) memset(f->flash + a, 0xFF, b - a);
        if (esize && f->n_begins < 16) {
            f->begins[f->n_begins][0] = off;
            f->begins[f->n_begins][1] = esize;
        }
        if (esize) f->n_begins++;
        if (esize) {
            f->begin_addr = off;
            f->begin_size = esize;
            f->begin_words = (int)(size / 4);
        }
        f->begin_blocksize = bs;
        f->in_flash = 1;
        f->next_seq = 0;
        pthread_mutex_unlock(&f->mu);
        reply(f, op, 0, NULL, 0, 0, 0);
        return;
    }
    case ESPF_FLASH_DATA: {
        if (size < 16) {
            reply(f, op, 0, NULL, 0, 1, 0x05);
            return;
        }
        uint32_t len = le32(d), seq = le32(d + 4);
        const uint8_t *blk = d + 16;
        if (f->o.stall_at_block > 0 && seq + 1 >= (uint32_t)f->o.stall_at_block) return;
        if (len != size - 16) {
            reply(f, op, 0, NULL, 0, 1, 0x05);
            return;
        }
        if (espf_checksum(blk, len) != (uint8_t)chk) {
            reply(f, op, 0, NULL, 0, 1, 0x07);
            return;
        }
        pthread_mutex_lock(&f->mu);
        int bad = f->o.bad_block > 0 && seq + 1 == (uint32_t)f->o.bad_block && f->bad_left != 0;
        if (bad && f->bad_left > 0) f->bad_left--;
        int ok = f->in_flash && seq == f->next_seq && !bad;
        uint32_t at = f->begin_addr + seq * f->begin_blocksize;
        if (ok && at < FLASH_SIZE) {
            size_t k = len < FLASH_SIZE - at ? len : FLASH_SIZE - at;
            memcpy(f->flash + at, blk, k);
            f->next_seq++;
        }
        pthread_mutex_unlock(&f->mu);
        reply(f, op, 0, NULL, 0, ok ? 0 : 1, ok ? 0 : bad ? 0x08 : 0x05);
        return;
    }
    case ESPF_FLASH_END:
        pthread_mutex_lock(&f->mu);
        f->end_word = size >= 4 ? (int)le32(d) : 0;
        f->in_flash = 0;
        pthread_mutex_unlock(&f->mu);
        reply(f, op, 0, NULL, 0, 0, 0);
        return;
    case ESPF_SPI_FLASH_MD5: {
        if (size != 16) {
            reply(f, op, 0, NULL, 0, 1, 0x05);
            return;
        }
        uint32_t a = le32(d), n2 = le32(d + 4);
        if (a >= FLASH_SIZE || n2 > FLASH_SIZE - a) {
            reply(f, op, 0, NULL, 0, 1, 0x05);
            return;
        }
        char hex[33];
        pthread_mutex_lock(&f->mu);
        md5_of(f->flash + a, n2, hex);
        pthread_mutex_unlock(&f->mu);
        if (f->o.md5_wrong) hex[5] = hex[5] == '0' ? '1' : '0';
        reply(f, op, 0, (const uint8_t *)hex, 32, 0, 0);
        return;
    }
    default:
        reply(f, op, 0, NULL, 0, 1, 0x05);                 /* the ROM: "invalid message" */
        return;
    }
}

static void *serve(void *arg)
{
    fakerom *f = arg;
    static uint8_t frame[8192];
    size_t fn = 0;
    int in = 0, esc = 0;
    uint8_t buf[4096];
    while (!f->quit) {
        struct pollfd p = { f->master, POLLIN, 0 };
        int r = poll(&p, 1, 20);
        if (r <= 0) continue;
        if (!(p.revents & POLLIN)) {           /* nobody has the slave open (yet) */
            sleep_ms(10);
            continue;
        }
        ssize_t g = read(f->master, buf, sizeof buf);
        if (g <= 0) {
            sleep_ms(10);
            continue;
        }
        for (ssize_t i = 0; i < g; i++) {
            uint8_t b = buf[i];
            if (!in) {
                if (b == 0xC0) {
                    in = 1;
                    fn = 0;
                    esc = 0;
                }
                continue;
            }
            if (esc) {
                esc = 0;
                b = b == 0xDC ? 0xC0 : b == 0xDD ? 0xDB : 0;
            } else if (b == 0xDB) {
                esc = 1;
                continue;
            } else if (b == 0xC0) {
                if (fn == 0) continue;
                in = 0;
                handle(f, frame, fn);
                continue;
            }
            if (fn < sizeof frame) frame[fn++] = b;
        }
    }
    return NULL;
}

fakerom *fakerom_create(const fakerom_options *o)
{
    fakerom *f = calloc(1, sizeof *f);
    if (!f) return NULL;
    if (o) f->o = *o;
    f->flash = malloc(FLASH_SIZE);
    if (!f->flash) {
        free(f);
        return NULL;
    }
    memset(f->flash, f->o.fill ? f->o.fill : 0x5A, FLASH_SIZE);
    if (f->o.settings)
        for (uint32_t i = 0; i < FAKEROM_SETTINGS_SIZE; i++) f->flash[FAKEROM_SETTINGS_AT + i] = fakerom_settings_byte(i);
    f->bad_left = f->o.bad_block_times > 0 ? f->o.bad_block_times : -1;
    f->end_word = -1;
    pthread_mutex_init(&f->mu, NULL);
    f->master = posix_openpt(O_RDWR | O_NOCTTY);
    char *name;
    if (f->master < 0 || grantpt(f->master) != 0 || unlockpt(f->master) != 0 || !(name = ptsname(f->master))) {
        if (f->master >= 0) close(f->master);
        free(f->flash);
        free(f);
        return NULL;
    }
    snprintf(f->path, sizeof f->path, "%s", name);
    if (pthread_create(&f->th, NULL, serve, f) != 0) {
        close(f->master);
        free(f->flash);
        free(f);
        return NULL;
    }
    return f;
}

void fakerom_destroy(fakerom *f)
{
    if (!f) return;
    f->quit = 1;
    pthread_join(f->th, NULL);
    close(f->master);
    pthread_mutex_destroy(&f->mu);
    free(f->flash);
    free(f);
}

const char *fakerom_path(const fakerom *f) { return f->path; }

int fakerom_read(fakerom *f, uint32_t addr, uint8_t *out, size_t n)
{
    if (addr >= FLASH_SIZE || n > FLASH_SIZE - addr) return -1;
    pthread_mutex_lock(&f->mu);
    memcpy(out, f->flash + addr, n);
    pthread_mutex_unlock(&f->mu);
    return 0;
}

int fakerom_count(fakerom *f, int op)
{
    pthread_mutex_lock(&f->mu);
    int c = op >= 0 && op < 256 ? f->count[op] : 0;
    pthread_mutex_unlock(&f->mu);
    return c;
}

void fakerom_baud(fakerom *f, int *baud, int *old)
{
    pthread_mutex_lock(&f->mu);
    *baud = f->baud;
    *old = f->old_baud;
    pthread_mutex_unlock(&f->mu);
}

void fakerom_begin(fakerom *f, uint32_t *addr, uint32_t *size, int *words)
{
    pthread_mutex_lock(&f->mu);
    *addr = f->begin_addr;
    *size = f->begin_size;
    *words = f->begin_words;
    pthread_mutex_unlock(&f->mu);
}

int fakerom_begins(fakerom *f, uint32_t *addr, uint32_t *size, int max)
{
    pthread_mutex_lock(&f->mu);
    int n = f->n_begins;
    for (int i = 0; i < n && i < max && i < 16; i++) {
        addr[i] = f->begins[i][0];
        size[i] = f->begins[i][1];
    }
    pthread_mutex_unlock(&f->mu);
    return n;
}

int fakerom_end(fakerom *f)
{
    pthread_mutex_lock(&f->mu);
    int r = f->end_word;
    pthread_mutex_unlock(&f->mu);
    return r;
}
#endif
