/* An ESP32-S3 that is not there: a pseudo-terminal that answers as the chip's ROM serial loader
 * does (SLIP; SYNC, GET_SECURITY_INFO, SPI_ATTACH, SPI_SET_PARAMS, CHANGE_BAUDRATE, FLASH_BEGIN,
 * FLASH_DATA, FLASH_END, SPI_FLASH_MD5) from 8 MB of flash in memory, for the tests of the firmware
 * updater (espflash.h). It has no DTR or RTS: it is in its loader from the start. POSIX only:
 * elsewhere fakerom_create returns NULL. */
#ifndef DOCK_FAKEROM_H
#define DOCK_FAKEROM_H

#include <stddef.h>
#include <stdint.h>

typedef struct fakerom fakerom;

typedef struct {
    int deaf;                   /* reads and never answers (no ESP32 in its loader there) */
    int chip_id;                /* 0 = 9, the ESP32-S3 */
    int no_baud;                /* CHANGE_BAUDRATE gets no answer */
    int bad_block;              /* FLASH_DATA of this block (1 = the first) is refused ("flash write error") ... */
    int bad_block_times;        /* ... this many times (0 = always) */
    int md5_wrong;              /* SPI_FLASH_MD5 answers a digest that is not the flash's */
    int erase_ms;               /* FLASH_BEGIN answers after this long (a slow erase) */
    int stall_at_block;         /* from this block (1 = the first) on, FLASH_DATA is never answered */
    unsigned char fill;         /* the flash at the start (the firmware there before): 0 = 0x5A */
} fakerom_options;

fakerom *fakerom_create(const fakerom_options *o);
void fakerom_destroy(fakerom *f);
/* The port to open (the slave side of the pseudo-terminal). */
const char *fakerom_path(const fakerom *f);
/* n bytes of its flash from addr (copied under its lock). 0, or -1 out of range. */
int fakerom_read(fakerom *f, uint32_t addr, uint8_t *out, size_t n);
/* How many times a command (op) came. */
int fakerom_count(fakerom *f, int op);
/* The last CHANGE_BAUDRATE: the new speed and the old one it was given (0, 0: none). */
void fakerom_baud(fakerom *f, int *baud, int *old);
/* The last FLASH_BEGIN with something to erase: its address and size, and the words it had (5 from
 * the ESP32-S3's ROM loader). */
void fakerom_begin(fakerom *f, uint32_t *addr, uint32_t *size, int *words);
/* The last FLASH_END's word (1: run the user code), -1 none. */
int fakerom_end(fakerom *f);

#endif
