/* MD5: the test suite of RFC 1321 (A.5), fed at once and in pieces of every awkward size, and the
 * lengths around the padding's edge. */
#include <stdlib.h>
#include <string.h>

#include "md5.h"
#include "testutil.h"

/* The hex digest of data fed in pieces of step bytes. */
static void in_steps(const unsigned char *data, size_t n, size_t step, char out[33])
{
    md5_ctx c;
    uint8_t d[16];
    md5_init(&c);
    for (size_t i = 0; i < n; i += step) md5_update(&c, data + i, n - i < step ? n - i : step);
    md5_final(&c, d);
    md5_hex(d, out);
}

int main(void)
{
    static const char *const v[7][2] = {
        { "", "d41d8cd98f00b204e9800998ecf8427e" },
        { "a", "0cc175b9c0f1b6a831c399e269772661" },
        { "abc", "900150983cd24fb0d6963f7d28e17f72" },
        { "message digest", "f96b697d7cb7938d525a2f31aaf161d0" },
        { "abcdefghijklmnopqrstuvwxyz", "c3fcd3d76192e4007dfb496cca67e13b" },
        { "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789", "d174ab98d277d9f5a5611c2c9f419d9f" },
        { "12345678901234567890123456789012345678901234567890123456789012345678901234567890",
          "57edf4a22be3c955ac49da2e2107b67a" },
    };
    char hex[33];
    for (int i = 0; i < 7; i++) {
        md5_of(v[i][0], strlen(v[i][0]), hex);
        CHECK(!strcmp(hex, v[i][1]));
        for (size_t step = 1; step <= 13; step += 3) {
            in_steps((const unsigned char *)v[i][0], strlen(v[i][0]), step, hex);
            CHECK(!strcmp(hex, v[i][1]));
        }
    }
    /* a million 'a' (a well known digest), fed in steps across the block edges */
    size_t n = 1000000;
    unsigned char *a = malloc(n);
    CHECK(a != NULL);
    if (!a) TEST_DONE();
    memset(a, 'a', n);
    static const char *const million = "7707d6ae4e027c70eea2a935c2296f21";
    md5_of(a, n, hex);
    CHECK(!strcmp(hex, million));
    static const size_t steps[] = { 3, 55, 56, 63, 64, 65, 1000, 4097 };
    for (size_t i = 0; i < sizeof steps / sizeof *steps; i++) {
        in_steps(a, n, steps[i], hex);
        CHECK(!strcmp(hex, million));
    }
    /* 1 KB of 0xFF (an erased block of the flash) */
    memset(a, 0xFF, 1024);
    md5_of(a, 1024, hex);
    char once[33];
    in_steps(a, 1024, 1, once);
    CHECK(!strcmp(hex, once));
    for (size_t len = 50; len <= 130; len++) {
        md5_of(a, len, once);
        in_steps(a, len, 7, hex);
        CHECK(!strcmp(hex, once));
    }
    free(a);
    TEST_DONE();
}
