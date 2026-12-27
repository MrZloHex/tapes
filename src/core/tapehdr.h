/* The tape header: a few seconds of tones written onto a blank tape (through the dock's DAC and the
 * recorder's MIC jack) that say which tape and side it is, and how fast the tape plays.
 *
 * The path it has to survive is a cheap microcassette: about 300 Hz to 5 kHz, wow and flutter,
 * hiss, a speed that may be 10 % off (or half or double, with the speed switch set wrong) and a
 * level nobody knows. So it is slow, uses only tones well inside that band, says how fast the tape
 * runs before it says anything else, and says it three times.
 *
 * The format (version 1), as written at speed 1 (played at another speed every frequency and
 * every length scales with it):
 *
 *   pilot     1000 Hz, 1.5 s. Its frequency on playback is the speed: 1020 Hz is 2 % fast.
 *   lead      1200 Hz (mark: the line at rest), 0.15 s
 *   frame     22 bytes as 220 bits of 300 baud FSK (Bell 202 tones: mark 1200 Hz = 1,
 *             space 2200 Hz = 0), each byte as on a serial line: a start bit (0), 8 data bits
 *             with the lowest first, a stop bit (1). Phase-continuous, 0.733 s
 *   gap       mark, 0.1 s
 *   (frame and gap three times in all)
 *   close     1000 Hz, 0.5 s
 *
 * 4.65 s in all, at -6 dBFS (TH_AMP; the level to tape scales it like the rest), with 5 ms fades
 * at its ends. The 22 bytes of a frame:
 *
 *   0..1    "TH" (0x54 0x48)
 *   2       version (1)
 *   3       side: 'A', 'B', or 0
 *   4       flags: bit 0 written at the end of the side; bits 1..2 the speed switch when
 *           written: 1 = 2.4 cm/s, 2 = 1.2 cm/s, 0 not said
 *   5..8    the tape's id in the library, unsigned 32-bit, lowest byte first
 *   9..10   the date written: days since 2000-01-01, unsigned 16-bit, lowest byte first (0: none)
 *   11..19  a short label ("T07"), ASCII, padded with zeros
 *   20..21  CRC-16/CCITT (polynomial 0x1021, starting at 0xFFFF) of bytes 0..19, lowest byte first
 *
 * Reading (th_find) looks for the pilot first: a single tone between 450 and 2200 Hz that holds
 * for half a second or more. Its frequency, measured from the slope of its phase, gives the speed;
 * the FSK is then read at the tones and the baud rate that speed makes them, each byte timed anew
 * from the edge of its own start bit (so wow and a speed slightly off do not add up), and checked
 * by its CRC. When no copy is right by itself, the copies are added up bit by bit and checked once
 * more. Pure C, no SDL. */
#ifndef TC_TAPEHDR_H
#define TC_TAPEHDR_H

#include <stddef.h>
#include <stdint.h>

#define TH_PILOT_HZ 1000.0
#define TH_MARK_HZ 1200.0
#define TH_SPACE_HZ 2200.0
#define TH_BAUD 300.0
#define TH_PILOT_S 1.5
#define TH_LEAD_S 0.15
#define TH_GAP_S 0.1
#define TH_CLOSE_S 0.5
#define TH_COPIES 3
#define TH_BYTES 22
#define TH_LABEL 9                      /* bytes of the label */
#define TH_AMP 0.5                      /* -6 dBFS before the level to tape */
#define TH_FADE_S 0.005
#define TH_VERSION 1
#define TH_MIN_SPEED 0.45               /* the speeds it is read at: played at half to double */
#define TH_MAX_SPEED 2.2
#define TH_LOOK_S 30                    /* a side is searched this far from its start and its end */
#define TH_TONE_HZ 1000.0               /* the test tone of Copy to tape */

typedef struct {
    uint32_t tape_id;                   /* the tape's id in the library (0: none) */
    char side;                          /* 'A', 'B' or 0 */
    char label[TH_LABEL + 1];           /* "T07" */
    int year, month, day;               /* the date written (all 0: none) */
    int speed10;                        /* the speed switch when written, tenths of cm/s: 24, 12, or 0 */
    int at_end;                         /* written at the end of the side */
} th_info;

/* The 22 bytes of a frame, CRC and all. */
void th_pack(const th_info *h, uint8_t out[TH_BYTES]);
/* 0 and *h when the magic, the version and the CRC are right; -1 when not (*h untouched). */
int th_unpack(const uint8_t in[TH_BYTES], th_info *h);
uint16_t th_crc16(const uint8_t *p, size_t n);

/* Samples of the header at this rate. */
int64_t th_length(int sample_rate);
/* The header (TH_AMP, mono): *out is malloc'd (free it), *n = th_length. 0, or -1 (no memory, a bad rate). */
int th_encode(const th_info *h, int sample_rate, float **out, int64_t *n);
/* The same from the 22 bytes as they are (tests: a frame whose CRC is wrong). */
int th_encode_bytes(const uint8_t b[TH_BYTES], int sample_rate, float **out, int64_t *n);
/* A sine of hz for secs at amp, with TH_FADE_S fades (the test tone). 0 or -1. */
int th_tone(double hz, double secs, double amp, int sample_rate, float **out, int64_t *n);

typedef struct {
    th_info info;
    double speed;                       /* how fast the tape plays against how it was written: 1.02 is 2 % fast */
    double pilot_hz;                    /* the pilot as measured */
    int64_t start, end;                 /* the header's frames in the audio searched: [start, end) */
    int copies;                         /* frames read with a right CRC; 0: only all of them added up */
} th_found;

/* Looks for a header anywhere in x (mono, any level, any DC offset). 1 and *out when one is found,
 * 0 when none, -1 out of memory. */
int th_find(const float *x, int64_t n, int sample_rate, th_found *out);

/* "T07 side A, written 2026-12-27" (what there is of it). */
void th_describe(const th_info *h, char *out, size_t cap);
/* The speed error as a percentage: +2.0 for a tape that plays 2 % fast. */
double th_speed_pct(double speed);
/* The date as days since 2000-01-01 and back (proleptic Gregorian). */
int th_days(int year, int month, int day);
void th_date(int days, int *year, int *month, int *day);

#endif
