/* The dock's firmware updater: writes a firmware file into the ESP32-S3 through the board's COM
 * socket (the USB-to-serial bridge on UART0, with the usual auto-reset circuit: DTR to IO0, RTS to
 * EN), talking to the chip's ROM serial loader as esptool does (esptool 4.14 loader.py, reset.py,
 * targets/esp32s3.py), without its stub: SLIP packets, SYNC, the chip's id, SPI_ATTACH,
 * SPI_SET_PARAMS, a faster speed, FLASH_BEGIN (the erase), FLASH_DATA in 1 KB blocks, SPI_FLASH_MD5
 * against the file's own, and a reset into the new firmware. Nothing else is needed: no ESP-IDF, no
 * Python. No SDL: the flash runs on a thread of its own, and the calls here only start it, copy its
 * status or ask it to stop.
 *
 * Only the port it is given is opened (serial.h: never one that is not ours). Line control (DTR,
 * RTS) that fails, as on a pseudo-terminal, is said in the log and the loader is asked for all the
 * same: a board already held in its loader (BOOT held, RST tapped) answers anyway. */
#ifndef DOCK_ESPFLASH_H
#define DOCK_ESPFLASH_H

#include <stddef.h>
#include <stdint.h>

/* ---- the firmware file ---- */

#define ESPF_CHIP_S3 9                  /* the image's and the ROM's chip id of the ESP32-S3 */
#define ESPF_APP_ADDR 0x10000           /* the app partition (factory, 1 MB: the dock's partitions.csv) */
#define ESPF_APP_MAX 0x100000
#define ESPF_FLASH_SIZE (8u << 20)      /* ESP32-S3-DevKitC-1 N8R2 */
#define ESPF_PROJECT "tapes_dock"

typedef enum {
    ESPF_BAD,                           /* refused: see why */
    ESPF_MERGED,                        /* the whole image for 0x0: bootloader, partition table, app (tapes-dock-<v>.bin) */
    ESPF_APP                            /* the app alone, for 0x10000 (tapes_dock.bin) */
} espf_kind;

/* A part of the file that is written: from the file's offset off, size bytes, to the flash at addr. */
#define ESPF_RANGES 8
typedef struct {
    uint32_t off, addr, size;
} espf_range;

typedef struct {
    espf_kind kind;
    uint32_t addr;                      /* where the file begins in the flash */
    size_t size;                        /* of the file */
    /* what is written of it: a whole image only the bootloader with the partition table, and the app
     * partitions it covers; never a data partition (nvs, phy_init: the dock's settings stay), so the
     * same as `idf.py flash` and not a write of the whole merged file */
    espf_range range[ESPF_RANGES];
    int n_ranges;
    size_t write_size;                  /* the bytes of all ranges */
    char layout[160];                   /* "bootloader and partition table at 0x0, app at 0x10000; settings in NVS kept" */
    char version[33];                   /* the app's ("0.3.4") */
    char project[33];                   /* "tapes_dock" */
    char why[200];                      /* ESPF_BAD: why it is refused, in a sentence */
} espf_image;

/* Looks at a firmware image: 0 if it is one for the dock (kind, addr, version), -1 if not (why). */
int espf_check(const uint8_t *data, size_t n, espf_image *im);
/* Reads a file and looks at it. 0 and the bytes in *data (free()) if it is one for the dock; -1 if
 * not, or if it cannot be read (why says so; *data NULL). */
int espf_load(const char *path, uint8_t **data, espf_image *im);
/* "whole image (bootloader, partitions, app)" or "app only". */
const char *espf_kind_text(espf_kind k);
/* The chip's name for an image or ROM chip id ("ESP32-C3"), "chip id N" when not known. */
void espf_chip_name(int id, char *out, size_t cap);

/* ---- the protocol (pure) ---- */

#define ESPF_SYNC 0x08
#define ESPF_FLASH_BEGIN 0x02
#define ESPF_FLASH_DATA 0x03
#define ESPF_FLASH_END 0x04
#define ESPF_SPI_SET_PARAMS 0x0B
#define ESPF_SPI_ATTACH 0x0D
#define ESPF_CHANGE_BAUDRATE 0x0F
#define ESPF_SPI_FLASH_MD5 0x13
#define ESPF_GET_SECURITY_INFO 0x14
#define ESPF_BLOCK 0x400                /* the ROM's FLASH_WRITE_SIZE */
#define ESPF_CHECKSUM_SEED 0xEF

/* A SLIP frame of n bytes (0xC0 at both ends, 0xC0 and 0xDB escaped) into out (2 n + 2 bytes at
 * most); returns its length. */
size_t espf_slip(const uint8_t *in, size_t n, uint8_t *out);
/* The checksum of a data command's payload: XOR of its bytes, seeded 0xEF. */
uint8_t espf_checksum(const uint8_t *data, size_t n);
/* A request packet (before SLIP): direction 0, op, u16 size, u32 checksum, data. Returns its length. */
size_t espf_packet(uint8_t op, const uint8_t *data, uint16_t n, uint32_t chk, uint8_t *out);
/* What the ROM says to a status byte's reason ("checksum error"). */
const char *espf_reason(int status, int reason);

/* ---- the flash ---- */

typedef enum {
    ESPF_IDLE,
    ESPF_OPENING,                       /* the port */
    ESPF_RESETTING,                     /* DTR, RTS: into the loader */
    ESPF_CONNECTING,                    /* SYNC, the chip's id, the speed, SPI */
    ESPF_ERASING,                       /* FLASH_BEGIN: the ROM erases first */
    ESPF_WRITING,                       /* FLASH_DATA */
    ESPF_CHECKING,                      /* SPI_FLASH_MD5 */
    ESPF_RESTARTING,                    /* RTS: the new firmware starts */
    ESPF_DONE,
    ESPF_FAILED,
    ESPF_CANCELLED
} espf_stage;

#define ESPF_LOG 64
typedef struct {
    long long t_ms;                     /* since the flash began */
    int kind;                           /* ESPF_L_* */
    char text[120];
} espf_line;
enum { ESPF_L_INFO, ESPF_L_SENT, ESPF_L_ANSWER, ESPF_L_ERROR };

typedef struct {
    espf_stage stage;
    size_t done, total;                 /* bytes written, of all to be written (the ranges, not the whole file) */
    int baud;                           /* the speed in use */
    int chip_id;                        /* the ROM's, -1 not known yet */
    int writing_began;                  /* the old firmware is (partly) gone: the board needs a whole flash */
    int lines_ok;                       /* DTR and RTS could be set (-1 not tried yet) */
    char message[300];                  /* what it came to, or what it is doing */
    espf_line log[ESPF_LOG];            /* the last ESPF_LOG lines, oldest first */
    int n_log;
    long log_total;                     /* lines ever written */
    unsigned long gen;                  /* changes whenever anything above does */
} espf_status;

typedef struct {
    int baud;                           /* the speed to write at: 0 = 460800; 115200 = stay at the ROM's */
    int connect_attempts;               /* resets (each followed by up to 5 SYNC): 0 = 7, as esptool */
    int min_timeout_ms;                 /* the floor of every wait for an answer: 0 = 3000, as esptool */
    void (*on_change)(void *ctx);       /* the status changed (called on the flash's thread) */
    void *ctx;
} espf_options;

typedef struct espflash espflash;

/* Starts flashing image (n bytes, a copy is kept; checked with espf_check first: NULL if refused,
 * with why in err) to port, on a thread of its own. */
espflash *espflash_start(const char *port, const uint8_t *image, size_t n, const espf_options *o, char *err,
                         size_t errcap);
void espflash_get(espflash *f, espf_status *out);
/* Asks it to stop. Before writing begins it stops cleanly (the board is reset into its old
 * firmware); while writing, it stops after the block on its way, and the board has no working
 * firmware until it is flashed again. */
void espflash_cancel(espflash *f);
/* It has ended: done, failed or cancelled. */
int espflash_finished(espflash *f);
/* Stops it if it runs (as espflash_cancel), waits for its thread and frees it. */
void espflash_destroy(espflash *f);

/* "Writing 41 %", "Checking", "Done" ... */
const char *espf_stage_name(espf_stage s);

#endif
