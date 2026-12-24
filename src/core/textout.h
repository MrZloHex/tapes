/* What an export writes beside each sound file: the transcript as plain text ("mm:ss  text"
 * lines), as SubRip (.srt) and as WebVTT (.vtt) subtitles with the segments' own times; and the
 * file names, from a pattern the user sets ("{n} - {title}"). No SDL. */
#ifndef TC_TEXTOUT_H
#define TC_TEXTOUT_H

#include <stddef.h>
#include <stdint.h>

#include "library.h"

/* The three texts of n segments (in order), malloc'd UTF-8; NULL when there are none (or no
 * memory). A segment's end before its start is taken as its start; one without an end lasts
 * until the next one starts (the last: 2 s). */
char *textout_txt(const lib_segment *v, size_t n);
char *textout_srt(const lib_segment *v, size_t n);
char *textout_vtt(const lib_segment *v, size_t n);

/* "00:01:02,345" (SRT) or "00:01:02.345" (VTT) for ms (negative: 0). */
void textout_stamp(char *out, size_t cap, int64_t ms, char sep);

/* A title as a file name: no path or reserved characters (they become '_'), no control
 * characters, no dots or spaces at either end; "untitled" when nothing is left. */
void textout_safe_name(const char *title, char *out, size_t cap);

/* What a name pattern is filled with. */
typedef struct {
    int number, digits;         /* the note's place in the export, and how wide it is written (2 or 3) */
    const char *title;          /* "" or NULL: untitled */
    const char *tape;
    char side;                  /* 'A', 'B' (0: none) */
    int64_t date;               /* Unix seconds of the recording (0: none) */
    double length_s;
} textout_fields;

/* The default pattern: today's names, "02 - Second_ draft". */
#define TEXTOUT_PATTERN_DEFAULT "{n} - {title}"
/* Fills the pattern: {n} the number, {title}, {tape}, {side}, {date} (2026-12-24), {time} (14-05),
 * {length} (03m42s); an unknown {word} and anything else stays as written. The result is made
 * a safe file name (textout_safe_name). Returns 0, or -1 for an empty pattern (out gets the
 * default's name). */
int textout_name(const char *pattern, const textout_fields *f, char *out, size_t cap);
/* 1 if the pattern names each note apart ({n} in it), else 0: the export numbers duplicates. */
int textout_pattern_numbers(const char *pattern);

#endif
