/* The spectrogram view's engine: tiles of spectro.h made on two or three threads of its
 * own (never the UI's, the player's or the recorder's; each with its own reader and FFT,
 * taking the next tile wanted, the middle of the view first), uploaded to textures on the
 * UI thread only, kept while they are used and dropped least recently used first
 * (at most SG_SLOTS tiles: SG_SLOTS x 256 KiB of textures). A view asks for what it
 * shows each frame; what is not ready yet is left to the view (it draws the
 * waveform there), or covered by a coarser tile of the same place that is. */
#ifndef UI_SPECGRAM_H
#define UI_SPECGRAM_H

#include <stdint.h>
#include <SDL3/SDL.h>

#include "spectro.h"
#include "ui.h"

#define SG_SLOTS 96                     /* tiles kept: 96 x 256 x 256 x 4 bytes = 24 MiB */

/* What to show: frames [a, b) of a sound file, coloured from top_db (spectro_top_db). */
typedef struct {
    char path[1100];
    int64_t a, b;
    int sr;
    float top_db;
    uint64_t key;                       /* sg_source_set: the file (its size and time too), range, colours */
    int map;                            /* as drawn: the look of sg_set_look (set by sg_draw) */
    float range_db;
} sg_source;

/* Sets up a source (looks at the file once: a new file at the same path is another source). */
void sg_source_set(sg_source *s, const char *path, int64_t a, int64_t b, int sr, float top_db);
static inline int64_t sg_source_len(const sg_source *s) { return s->b > s->a ? s->b - s->a : 0; }

typedef struct specgram specgram;

specgram *sg_create(SDL_Renderer *r, Uint32 wake_event);
void sg_destroy(specgram *g);
/* The colours (SPEC_CMAP_*) and how far under the top they reach (dB, <= 0: SPECTRO_RANGE_DB), for
 * every source from now on; tiles in another look are other tiles (the old ones age out). */
void sg_set_look(specgram *g, int map, float range_db);
/* Each frame before drawing: puts the finished tiles into textures. */
void sg_frame(specgram *g);
/* Draws frames [f0, f1) of the source (counted from its a; fractions are fine) over x..x+w,
 * y..y+h (logical px), asking for the tiles it lacks. Returns the share of the source's frames
 * in view that was drawn (0..1). */
float sg_draw(specgram *g, ui *u, const sg_source *src, double f0, double f1, float x, float y, float w, float h);
/* Drops a source's tiles (its file changed or went). */
void sg_forget(specgram *g, uint64_t key);
/* Tiles asked for and not made yet (a screenshot waits for them). */
int sg_pending(specgram *g);

typedef struct {
    int ready, pending;                 /* tiles in textures; asked for and not made */
    int64_t made;                       /* tiles made since the start */
    double made_ms;                     /* the time spent making them */
    double last_ms;                     /* the last one's */
} sg_info;
void sg_get_info(specgram *g, sg_info *out);

/* The Hz scale beside a spectrogram drawn at y..y+h: labels 50 .. 20k at their heights, right of
 * x (left aligned), those that do not fit left out. */
void sg_hz_axis(ui *u, int sr, float x, float y, float h, ui_font f, uint32_t rgb);

#endif
