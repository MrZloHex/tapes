/* What an export writes beside each sound file: the transcript as plain text ("mm:ss  text"
 * lines), as SubRip (.srt) and as WebVTT (.vtt) subtitles with the segments' own times; and the
 * file names, from a pattern the user sets ("{n} - {title}"). Many notes as one document (plain
 * text, Markdown, RTF or one SubRip timeline, with options), and the title a note's text proposes.
 * No SDL. */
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
 * characters, no dots or spaces at either end; "untitled" when nothing is left; a name Windows
 * keeps for a device (CON, PRN, AUX, NUL, COM1-9, LPT1-9, any case, any extension) gets a '_'
 * after it ("nul_.txt"). */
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

/* ---- many notes as one document ---- */

enum { TEXTOUT_DOC_TXT, TEXTOUT_DOC_MD, TEXTOUT_DOC_RTF, TEXTOUT_DOC_SRT, TEXTOUT_DOC_COUNT };

/* One note of a document. */
typedef struct {
    const char *title;          /* its heading ("" or NULL: "Untitled note") */
    const char *tape;           /* its tape's name ("" or NULL: none) */
    char side;                  /* 'A', 'B' (0: none) */
    int64_t date;               /* Unix seconds of the recording (0: none) */
    const char *recorded;       /* when it was said, as written in its Recorded field ("" or NULL: none) */
    const char *tags;           /* "a, b" ("" or NULL: none) */
    double length_s;
    double place_s;             /* where it starts on its side (the SRT's timeline) */
    const lib_segment *segs;    /* its text, in order; none: "(no text)" */
    size_t n_segs;
    const char *notes;          /* the user's own Notes field ("" or NULL: none) */
    const char *proposed;       /* the title its text proposes, for an untitled note ("" or NULL: none) */
    int tape_rank;              /* its tape's place in the library: the order "as on the tape" */
} textout_doc_note;

/* ".txt", ".md", ".rtf", ".srt"; and "TXT", "Markdown", "RTF", "SRT" ("" for another number). */
const char *textout_doc_ext(int format);
const char *textout_doc_label(int format);

/* How a document is made (Export as one document's dialog). */
enum { TEXTOUT_LINES, TEXTOUT_PARAS };              /* a note's text: a line for each segment, or paragraphs */
enum { TEXTOUT_AS_LISTED, TEXTOUT_TAPE_ORDER };     /* the notes as given, or by tape, side and place */
#define TEXTOUT_PARA_PAUSE_MS 3000  /* paragraphs: a pause this long before a segment starts a new one ... */
#define TEXTOUT_PARA_LINES 6        /* ... and so does a sentence's end once one has this many segments */
typedef struct {
    int format;                 /* TEXTOUT_DOC_* */
    int times;                  /* the time a line (or a paragraph) starts in the note, "[01:05]" */
    int details;                /* the line under a note's title: its tape, side, date and length */
    int tags;                   /* "Tags: a, b" */
    int recorded;               /* the Recorded field, on that line ("recorded spring 1996") */
    int notes;                  /* the Notes field, "Notes: ..." under the tags */
    int empty;                  /* a note without text: its heading and "(no text)"; 0: left out */
    int layout;                 /* TEXTOUT_LINES or TEXTOUT_PARAS */
    int proposed;               /* an untitled note is headed by the title its text proposes */
    int order;                  /* TEXTOUT_AS_LISTED or TEXTOUT_TAPE_ORDER (SRT: always by tape) */
} textout_doc_opts;
/* The document as it always was: times, the details line with the Recorded field, tags, no Notes
 * field, "(no text)", a line for each segment, the titles as kept, the notes as given. */
void textout_doc_opts_default(textout_doc_opts *o, int format);

/* The document of n notes, malloc'd; NULL only when there is no memory (or no such format).
 * TXT, Markdown and RTF: the document's title, then each note's title as a heading, a line with
 * its tape, side, date and length, its tags, and its text a line for each segment with the time
 * it starts in the note ("[01:05]"); the options leave parts out, or make the text paragraphs
 * (the segments run on; a new paragraph after a pause of TEXTOUT_PARA_PAUSE_MS, or at a sentence's
 * end once one holds TEXTOUT_PARA_LINES segments; with times, the time its first one starts).
 * SRT: every note's lines on one timeline, each note at its place on its side, the notes by tape,
 * side and place; a note that would start before the cue before it has ended (another side,
 * another tape) goes on after it; the other options do not apply. Text is UTF-8; RTF writes all of
 * it as plain ASCII. textout_doc is textout_doc_with the default options. */
char *textout_doc_with(const textout_doc_opts *o, const char *title, const textout_doc_note *v, size_t n);
char *textout_doc(int format, const char *title, const textout_doc_note *v, size_t n);
/* The name pattern filled for a document (textout_name): {title} and {tape} as given, {date} of
 * the first note, {length} of them all, and the fields of one note ({n}, {side}) left out with the
 * spaces, dashes and dots that are then left at either end (and spaces twice, a dash twice, in the
 * middle); nothing filled ("{n} {date}" without a date): the title. */
int textout_doc_name(const char *pattern, const textout_fields *f, char *out, size_t cap);

/* ---- proposed titles ---- */

#define TEXTOUT_PROPOSE_WORDS 8      /* at most this many words */
#define TEXTOUT_PROPOSE_CHARS 50     /* and characters, "…" not counted */
/* The title a note's text proposes: its first sentence, or its first words when that is longer,
 * cut at a word with "…" (a short word such as "the" or "и" not left at the end); without what
 * it starts with that is not words ("um", "uh", "э-э", "a-a-a", "ну", "well," and the like,
 * whisper's "[music]", a mark not closed, dashes); its first letter a capital (Latin, Greek,
 * Cyrillic). Never a control character or a byte that is no UTF-8 (they are left out). out is
 * always a string (cap > 0), never cut inside a character; cut for room, it is cut at a word
 * where it can be and ends in "…" where a character and the "…" fit. Returns 1, or 0 with ""
 * when the text gives none (empty, nothing but fillers and marks). */
int textout_propose_title(const char *text, char *out, size_t cap);

#endif
