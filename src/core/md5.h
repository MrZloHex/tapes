/* MD5 (RFC 1321), small and portable: the ESP32's ROM loader checks what it wrote with it
 * (src/dock/espflash.h). Not for anything that needs to be secure. */
#ifndef TC_MD5_H
#define TC_MD5_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint32_t h[4];
    uint64_t len;               /* bytes so far */
    uint8_t buf[64];
    size_t n;                   /* bytes in buf */
} md5_ctx;

void md5_init(md5_ctx *c);
void md5_update(md5_ctx *c, const void *data, size_t n);
void md5_final(md5_ctx *c, uint8_t out[16]);
/* The digest as 32 lower-case hex digits and a 0. */
void md5_hex(const uint8_t d[16], char out[33]);
/* The hex digest of n bytes at once. */
void md5_of(const void *data, size_t n, char out[33]);

#endif
