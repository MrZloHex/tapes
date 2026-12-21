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
/* Cuts s in place to at most max bytes, never inside a character. */
void utf8_cut(char *s, int max);
/* The first place at or after byte `from` where needle occurs in s[0..n), letters
 * compared without case; -1 if none. *len gets the match's length in bytes of s. */
int utf8_find_ci(const char *s, int n, int from, const char *needle, int *len);
/* <0, 0, >0 as a sorts before, with, after b, letters compared without case. */
int utf8_cmp_ci(const char *a, const char *b);

#endif
