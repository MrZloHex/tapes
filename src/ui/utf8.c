#include "utf8.h"

#include <stdlib.h>
#include <string.h>

uint32_t utf8_decode(const char *str, int n, int *i)
{
    const unsigned char *s = (const unsigned char *)str;
    int p = *i;
    unsigned c = s[p];
    int len;
    uint32_t cp;
    if (c < 0x80) { *i = p + 1; return c; }
    if (c >= 0xC2 && c <= 0xDF) { len = 2; cp = c & 0x1F; }
    else if (c >= 0xE0 && c <= 0xEF) { len = 3; cp = c & 0x0F; }
    else if (c >= 0xF0 && c <= 0xF4) { len = 4; cp = c & 0x07; }
    else { *i = p + 1; return 0xFFFD; }
    if (p + len > n) { *i = p + 1; return 0xFFFD; }
    for (int k = 1; k < len; k++) {
        if ((s[p + k] & 0xC0) != 0x80) { *i = p + 1; return 0xFFFD; }
        cp = (cp << 6) | (s[p + k] & 0x3F);
    }
    /* reject overlongs, surrogates and values past U+10FFFF */
    if ((len == 3 && cp < 0x800) || (len == 4 && (cp < 0x10000 || cp > 0x10FFFF)) ||
        (cp >= 0xD800 && cp <= 0xDFFF)) {
        *i = p + 1;
        return 0xFFFD;
    }
    *i = p + len;
    return cp;
}

int utf8_encode(uint32_t cp, char *out)
{
    unsigned char *o = (unsigned char *)out;
    if (cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) cp = 0xFFFD;
    if (cp < 0x80) { o[0] = (unsigned char)cp; return 1; }
    if (cp < 0x800) { o[0] = (unsigned char)(0xC0 | (cp >> 6)); o[1] = (unsigned char)(0x80 | (cp & 0x3F)); return 2; }
    if (cp < 0x10000) {
        o[0] = (unsigned char)(0xE0 | (cp >> 12));
        o[1] = (unsigned char)(0x80 | ((cp >> 6) & 0x3F));
        o[2] = (unsigned char)(0x80 | (cp & 0x3F));
        return 3;
    }
    o[0] = (unsigned char)(0xF0 | (cp >> 18));
    o[1] = (unsigned char)(0x80 | ((cp >> 12) & 0x3F));
    o[2] = (unsigned char)(0x80 | ((cp >> 6) & 0x3F));
    o[3] = (unsigned char)(0x80 | (cp & 0x3F));
    return 4;
}

int utf8_count(const char *s, int n)
{
    int k = 0;
    for (int i = 0; i < n; k++) utf8_decode(s, n, &i);
    return k;
}

int utf8_offset(const char *s, int n, int k)
{
    int i = 0;
    while (k-- > 0 && i < n) utf8_decode(s, n, &i);
    return i;
}

void utf8_cut(char *s, int max)
{
    int n = (int)strlen(s);
    if (n <= max) return;
    int i = max;
    while (i > 0 && ((unsigned char)s[i] & 0xC0) == 0x80) i--;    /* s[i] starts a character */
    s[i] = 0;
}

int utf8_prev(const char *s, int i)
{
    if (i <= 0) return 0;
    int p = i - 1;
    /* step back over at most 3 continuation bytes, then check the decode lands on i */
    while (p > 0 && i - p < 4 && ((unsigned char)s[p] & 0xC0) == 0x80) p--;
    int q = p;
    utf8_decode(s, i, &q);
    return q == i ? p : i - 1;
}

int utf8_next(const char *s, int n, int i)
{
    if (i >= n) return n;
    utf8_decode(s, n, &i);
    return i;
}

static uint32_t upper_cp(uint32_t c)
{
    if (c >= 'a' && c <= 'z') return c - 32;
    if (c >= 0xE0 && c <= 0xFE && c != 0xF7) return c - 32;      /* Latin-1 */
    if (c == 0xFF) return 0x178;
    if (c >= 0x430 && c <= 0x44F) return c - 32;                 /* а..я */
    if (c >= 0x450 && c <= 0x45F) return c - 80;                 /* ѐ..џ */
    return c;
}

char *utf8_upper(const char *s)
{
    int n = (int)strlen(s);
    char *out = malloc((size_t)n * 3 + 1);   /* a bad byte becomes a 3-byte U+FFFD */
    if (!out) return NULL;
    int o = 0;
    for (int i = 0; i < n;) {
        int start = i;
        uint32_t c = utf8_decode(s, n, &i);
        uint32_t u = upper_cp(c);
        if (u == c && c != 0xFFFD) { memcpy(out + o, s + start, (size_t)(i - start)); o += i - start; }
        else o += utf8_encode(u, out + o);
    }
    out[o] = 0;
    return out;
}

int utf8_find_ci(const char *s, int n, int from, const char *needle, int *len)
{
    int nn = (int)strlen(needle);
    if (nn == 0) return -1;
    for (int i = from; i < n; i = utf8_next(s, n, i)) {
        int a = i, b = 0;
        while (a < n && b < nn) {
            uint32_t ca = upper_cp(utf8_decode(s, n, &a)), cb = upper_cp(utf8_decode(needle, nn, &b));
            if (ca != cb) break;
            if (b == nn) {
                if (len) *len = a - i;
                return i;
            }
        }
    }
    return -1;
}

int utf8_cmp_ci(const char *a, const char *b)
{
    int na = (int)strlen(a), nb = (int)strlen(b), i = 0, j = 0;
    while (i < na && j < nb) {
        uint32_t ca = upper_cp(utf8_decode(a, na, &i)), cb = upper_cp(utf8_decode(b, nb, &j));
        if (ca != cb) return ca < cb ? -1 : 1;
    }
    return (i < na) - (j < nb);
}
