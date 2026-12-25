/* SHA-256 (FIPS 180-4), small and portable: the checksums of the whisper model files. */
#ifndef TC_SHA256_H
#define TC_SHA256_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint32_t h[8];
    uint64_t len;               /* bytes so far */
    uint8_t buf[64];
    size_t n;                   /* bytes in buf */
} sha256_ctx;

void sha256_init(sha256_ctx *c);
void sha256_update(sha256_ctx *c, const void *data, size_t n);
void sha256_final(sha256_ctx *c, uint8_t out[32]);
/* The digest as 64 lower-case hex digits and a 0. */
void sha256_hex(const uint8_t d[32], char out[65]);
/* The hex digest of n bytes at once. */
void sha256_of(const void *data, size_t n, char out[65]);

#endif
