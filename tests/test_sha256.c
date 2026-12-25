/* SHA-256: the standard vectors ("", "abc", the two-block one, a million 'a'), fed at once and in
 * pieces of every awkward size. */
#include <stdlib.h>
#include <string.h>

#include "sha256.h"
#include "testutil.h"

/* The hex digest of data fed in pieces of step bytes. */
static void in_steps(const unsigned char *data, size_t n, size_t step, char out[65])
{
    sha256_ctx c;
    uint8_t d[32];
    sha256_init(&c);
    for (size_t i = 0; i < n; i += step) sha256_update(&c, data + i, n - i < step ? n - i : step);
    sha256_final(&c, d);
    sha256_hex(d, out);
}

int main(void)
{
    char hex[65];
    sha256_of("", 0, hex);
    CHECK(!strcmp(hex, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
    sha256_of("abc", 3, hex);
    CHECK(!strcmp(hex, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
    const char *two = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    sha256_of(two, strlen(two), hex);
    CHECK(!strcmp(hex, "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"));

    size_t n = 1000000;
    unsigned char *a = malloc(n);
    CHECK(a != NULL);
    if (!a) TEST_DONE();
    memset(a, 'a', n);
    static const char *const million = "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0";
    sha256_of(a, n, hex);
    CHECK(!strcmp(hex, million));
    static const size_t steps[] = { 1, 3, 55, 56, 63, 64, 65, 1000, 4097 };
    for (size_t i = 0; i < sizeof steps / sizeof *steps; i++) {
        in_steps(a, steps[i] == 1 ? 100000 : n, steps[i], hex);
        if (steps[i] == 1) {        /* a hundred thousand bytes one at a time, against at once */
            char once[65];
            sha256_of(a, 100000, once);
            CHECK(!strcmp(hex, once));
        } else {
            CHECK(!strcmp(hex, million));
        }
    }
    /* the lengths around the padding's edge, one at a time against at once */
    for (size_t len = 50; len <= 130; len++) {
        char once[65];
        sha256_of(a, len, once);
        in_steps(a, len, 7, hex);
        CHECK(!strcmp(hex, once));
    }
    free(a);
    TEST_DONE();
}
