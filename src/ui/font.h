/* The bundled typefaces (see assets/fonts), rasterized with stb_truetype into
 * antialiased glyph atlases on demand, one cache per face and pixel size. Glyphs
 * a face lacks (Cyrillic in some of them, arrows, check marks) come from Inter or
 * JetBrains Mono. Sizes and positions are device pixels; glyphs snap to whole ones. */
#ifndef UI_FONT_H
#define UI_FONT_H

#include <stdint.h>
#include <SDL3/SDL.h>

enum {
    FACE_INTER, FACE_INTER_SEMI, FACE_JBMONO,
    FACE_DMSANS, FACE_DMSANS_SEMI, FACE_DMMONO,
    FACE_BARLOW, FACE_BARLOW_SEMI, FACE_SHARETECH,
    FACE_PLEX, FACE_PLEX_SEMI, FACE_PLEXMONO,
    FACE_JOST, FACE_JOST_SEMI,
    FACE_COUNT
};

typedef struct fonts fonts;

/* NULL if the renderer cannot make textures or a face does not load. */
fonts *fonts_create(SDL_Renderer *r);
void fonts_destroy(fonts *f);

/* Ascent and descent (positive, below the baseline) of a face at px. */
void fonts_metrics(fonts *f, int face, float px, float *ascent, float *descent);
/* Advance width of n bytes of UTF-8 (n < 0: to the NUL); ls is added after every
 * character. */
float fonts_width(fonts *f, int face, float px, float ls, const char *s, int n);
/* A width measured a piece at a time: after fonts_run_init, each fonts_run_add of the next bytes
 * returns what fonts_width of all of them so far would (kerning across the pieces included),
 * without walking the earlier ones again. Pieces must end on character boundaries. */
typedef struct {
    float pen;
    int prev_face, prev_glyph;          /* the last glyph (prev_face < 0: none yet) */
} fonts_run;
static inline void fonts_run_init(fonts_run *r)
{
    r->pen = 0;
    r->prev_face = -1;
    r->prev_glyph = 0;
}
float fonts_run_add(fonts *f, int face, float px, float ls, fonts_run *run, const char *s, int n);
/* Draws with the baseline at y; returns the advance. */
float fonts_draw(fonts *f, int face, float px, float ls, float x, float y, const char *s, int n,
                 SDL_FColor c);
/* Byte offset in s of the character boundary nearest to pixel offset dx. */
int fonts_hit(fonts *f, int face, float px, float ls, const char *s, int n, float dx);

/* Whether some face can draw cp (the single answer to "will this show as a
 * glyph"); needs no renderer and may be called from any thread. Characters no
 * face has are skipped when drawing, not shown as a diamond; a stray byte (not
 * valid UTF-8) still shows the U+FFFD marker. */
int fonts_has_glyph(uint32_t cp);
/* Whether s has at least one visible, drawable character. */
int fonts_visible(const char *s);

#endif
