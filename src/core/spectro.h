/* The spectrogram behind Review's main view and the Library's Note panel, without SDL
 * (src/ui/specgram.c computes on its own thread and draws): short-time spectra of a
 * sound file (Hann window of about 43 ms), put on a log-frequency scale and
 * coloured, in tiles of SPECTRO_COLS columns. A tile at level k has columns 2^k
 * frames apart; a column wider than the window is the mean power of up to
 * SPECTRO_SUB windows spread over it. Also the colour map and the little table
 * that says which tiles are wanted, kept, or to be dropped (least recently used). */
#ifndef TC_SPECTRO_H
#define TC_SPECTRO_H

#include <stddef.h>
#include <stdint.h>
#include "err.h"
#include "fft.h"
#include "wav.h"

#define SPECTRO_COLS 256                /* columns of a tile */
#define SPECTRO_ROWS 256                /* rows: SPECTRO_F_LO at the bottom up to spectro_f_hi */
#define SPECTRO_F_LO 40.0
#define SPECTRO_LEVEL_MIN 6             /* columns at least 64 frames apart */
#define SPECTRO_LEVEL_MAX 26
#define SPECTRO_SUB 12                  /* windows averaged in a wide column, at most */
#define SPECTRO_RANGE_DB 84.0f          /* the colours span this far under the top */

/* ---- the frequency scale ---- */
int spectro_fft_size(int sample_rate);              /* 2048 at 32 kHz and over, 1024, 512 */
double spectro_f_hi(int sample_rate);               /* the top row: half the rate, at most 24 kHz */
/* Where f sits from the bottom (0) to the top (1); and back. */
float spectro_freq_pos(int sample_rate, double f);
double spectro_pos_freq(int sample_rate, float t);

/* The colours' top for a recording with this peak (dBFS): a full-scale sine centred on a bin
 * reads 0 dB in a column, so the top sits a little under the peak. */
float spectro_top_db(float peak_db);

/* ---- the colour map: dark, purple, red, Tapes' orange, pale yellow ---- */
uint32_t spectro_cmap(float t);                     /* t 0..1 (clamped): 0xRRGGBB */
/* The maps Preferences offers, the first being spectro_cmap: Tapes, Grey (black to white), Ice (navy,
 * blue, cyan, white), Green (a phosphor screen). Their names in the settings file and on screen. */
enum { SPEC_CMAP_TAPES, SPEC_CMAP_GREY, SPEC_CMAP_ICE, SPEC_CMAP_GREEN, SPEC_CMAPS };
uint32_t spectro_cmap_of(int map, float t);         /* an unknown map: Tapes */
const char *spectro_cmap_key(int map);              /* "tapes"; an unknown map: "tapes" */
const char *spectro_cmap_name(int map);             /* "Tapes" */
int spectro_cmap_find(const char *key);             /* -1: none */

/* ---- columns ---- */
typedef struct {
    int sr, n;                          /* rate, FFT size */
    fft_plan plan;
    float *win, *re, *im, *pw, *acc, *x;
    int *b0, *b1;                       /* per row (top first): the strongest of the bins [b0, b1), */
    float *pos;                         /* or (b1 <= b0) the power read between bins at pos */
} spectro;

int spectro_init(spectro *s, int sample_rate);
void spectro_free(spectro *s);
/* The power spectrum of s->n frames x (Hann) added to s->acc (bins 0..n/2). */
void spectro_add_power(spectro *s, const float *x);
/* The mean of `count` spectra in s->acc as SPECTRO_ROWS levels in dB, top row first. */
void spectro_rows_db(const spectro *s, int count, float *out_db);

/* A tile: columns index * SPECTRO_COLS .. + SPECTRO_COLS of frames [a, b) of the file read
 * by r (a sound file of s->sr), 2^level frames each, from frame a. Out: SPECTRO_ROWS rows of
 * SPECTRO_COLS RGBA pixels (bytes R, G, B, A; top row first), coloured from top_db down
 * SPECTRO_RANGE_DB; columns past b are transparent. *rpos is where r stands (-1 unknown) and
 * is kept up to date. stop (may be NULL) ends it early: TC_E_IO. */
int spectro_tile(spectro *s, wav_reader *r, int64_t *rpos, int64_t a, int64_t b, int level, int64_t index,
                 float top_db, uint8_t *rgba, const volatile int *stop);
/* The same in map's colours (SPEC_CMAP_*), spanning range_db under top_db (<= 0: SPECTRO_RANGE_DB). */
int spectro_tile_look(spectro *s, wav_reader *r, int64_t *rpos, int64_t a, int64_t b, int level, int64_t index,
                      float top_db, int map, float range_db, uint8_t *rgba, const volatile int *stop);

/* The level whose columns come nearest to one per pixel at fpx frames per pixel. */
int spectro_level_for(double frames_per_px);

/* ---- which tiles: a table of slots, least recently used dropped first ---- */
enum { SPECTRO_FREE, SPECTRO_WANTED, SPECTRO_WORKING, SPECTRO_DONE, SPECTRO_READY, SPECTRO_FAILED };

typedef struct {
    uint64_t src;                       /* the source (file, range, colours) */
    int level;
    int64_t index;
} spectro_key;

typedef struct {
    spectro_key key;
    int state;
    uint64_t used;                      /* the frame it was last drawn or asked for */
    uint32_t order;                     /* asked as the order-th in that frame (the worker takes the first) */
    void *pixels;                       /* DONE: the RGBA the worker made */
    void *tex;                          /* READY: what it was uploaded to (the owner's) */
} spectro_slot;

typedef struct {
    spectro_slot *slot;
    int cap;
} spectro_table;

int spectro_table_init(spectro_table *t, int cap);
void spectro_table_free(spectro_table *t);       /* only the slots: their payloads are the owner's */
int spectro_key_eq(spectro_key x, spectro_key y);
/* The slot with this key, or -1. */
int spectro_find(const spectro_table *t, spectro_key k);
/* A slot for a new key: a free one, else the least recently used one that is not WORKING and
 * was not used in frame `now` (its old contents copied to *evicted for the owner to free;
 * evicted->state SPECTRO_FREE when nothing was there). -1: every slot is busy. The slot comes
 * back WANTED, used = now. */
int spectro_take(spectro_table *t, spectro_key k, uint64_t now, uint32_t order, spectro_slot *evicted);
/* The next tile to make: the WANTED slot asked most recently (the first asked in that frame), if
 * it was asked in frame now or now - 1; -1 none. It becomes WORKING. WANTED ones asked longer
 * ago are no longer on the screen: they are freed. */
int spectro_next(spectro_table *t, uint64_t now);
/* Slots in that state. */
int spectro_count(const spectro_table *t, int state);

/* A 64-bit hash (FNV-1a) of bytes, for source keys. */
uint64_t spectro_hash(uint64_t h, const void *p, size_t n);

#endif
