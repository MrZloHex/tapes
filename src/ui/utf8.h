/* Small UTF-8 helpers. Invalid bytes decode as U+FFFD, one byte each. */
#ifndef UI_UTF8_H
#define UI_UTF8_H

#include <stdint.h>

/* Decodes the codepoint at s[*i] (i < n) and advances *i. */
uint32_t utf8_decode(const char *s, int n, int *i);
/* Writes cp as UTF-8 into out (4 bytes room); returns the length. */
int utf8_encode(uint32_t cp, char *out);
/* Number of codepoints in s[0, n). */
int utf8_count(const char *s, int n);
/* Byte offset after skipping k codepoints from 0 (clamped to n). */
int utf8_offset(const char *s, int n, int k);
/* Start of the codepoint before byte offset i (0 stays 0). */
int utf8_prev(const char *s, int i);
/* Start of the codepoint after byte offset i (n stays n). */
int utf8_next(const char *s, int n, int i);
/* Uppercase copy (ASCII, Latin-1, Cyrillic); malloc'd, NULL on failure. */
char *utf8_upper(const char *s);

#endif
