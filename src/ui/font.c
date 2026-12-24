#include "font.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "stb_truetype.h"
#include "utf8.h"

/* the embedded font files (cmake/embed.cmake) */
#define EMBEDDED(name) extern const unsigned char name[]; extern const unsigned int name##_size;
EMBEDDED(font_inter_regular)
EMBEDDED(font_inter_semibold)
EMBEDDED(font_jetbrainsmono_regular)
EMBEDDED(font_dmsans_regular)
EMBEDDED(font_dmsans_semibold)
EMBEDDED(font_dmmono_regular)
EMBEDDED(font_barlowsemicondensed_regular)
EMBEDDED(font_barlowsemicondensed_semibold)
EMBEDDED(font_sharetechmono_regular)
EMBEDDED(font_ibmplexsans_regular)
EMBEDDED(font_ibmplexsans_semibold)
EMBEDDED(font_ibmplexmono_regular)
EMBEDDED(font_jost_regular)
EMBEDDED(font_jost_semibold)

static const struct {
    const unsigned char *data;
    const unsigned int *size;
    int fallback;               /* face for missing glyphs, -1 = none */
} FACES[FACE_COUNT] = {
    [FACE_INTER] = { font_inter_regular, &font_inter_regular_size, FACE_JBMONO },
    [FACE_INTER_SEMI] = { font_inter_semibold, &font_inter_semibold_size, FACE_INTER },
    [FACE_JBMONO] = { font_jetbrainsmono_regular, &font_jetbrainsmono_regular_size, -1 },
    [FACE_DMSANS] = { font_dmsans_regular, &font_dmsans_regular_size, FACE_INTER },
    [FACE_DMSANS_SEMI] = { font_dmsans_semibold, &font_dmsans_semibold_size, FACE_INTER_SEMI },
    [FACE_DMMONO] = { font_dmmono_regular, &font_dmmono_regular_size, FACE_JBMONO },
    [FACE_BARLOW] = { font_barlowsemicondensed_regular, &font_barlowsemicondensed_regular_size, FACE_INTER },
    [FACE_BARLOW_SEMI] = { font_barlowsemicondensed_semibold, &font_barlowsemicondensed_semibold_size,
                           FACE_INTER_SEMI },
    [FACE_SHARETECH] = { font_sharetechmono_regular, &font_sharetechmono_regular_size, FACE_JBMONO },
    [FACE_PLEX] = { font_ibmplexsans_regular, &font_ibmplexsans_regular_size, FACE_INTER },
    [FACE_PLEX_SEMI] = { font_ibmplexsans_semibold, &font_ibmplexsans_semibold_size, FACE_INTER_SEMI },
    [FACE_PLEXMONO] = { font_ibmplexmono_regular, &font_ibmplexmono_regular_size, FACE_JBMONO },
    [FACE_JOST] = { font_jost_regular, &font_jost_regular_size, FACE_INTER },
    [FACE_JOST_SEMI] = { font_jost_semibold, &font_jost_semibold_size, FACE_INTER_SEMI },
};

#define PAGE 1024             /* atlas page size */
#define MAX_PAGES 6
#define MAX_SIZES 96
#define PAD 1
#define KERN_SETS 4096        /* the kerning cache: 4096 sets of 2 pairs (64 KiB) */

typedef struct {
    uint32_t key;             /* codepoint + 1; 0 = empty */
    int16_t face;             /* face that has it */
    int16_t page;             /* -1: nothing to draw (space) */
    int glyph;
    float adv;
    int16_t x, y, w, h;       /* atlas rectangle */
    int16_t xo, yo;           /* bitmap offset from pen and baseline */
} glyph;

typedef struct {
    int face;
    float px;
    float asc, desc;
    glyph *tab;
    int cap, count;
} size_cache;

struct fonts {
    SDL_Renderer *r;
    stbtt_fontinfo info[FACE_COUNT];
    SDL_Texture *page[MAX_PAGES];
    int n_pages;
    int sx, sy, shelf_h;      /* shelf packer on the last page */
    size_cache sizes[MAX_SIZES];
    int n_sizes;
    int last_size;            /* get_size's last answer (an index into sizes), -1 none */
    /* kerning of glyph pairs in font units, which do not change with the size: per entry the
     * face + 1, the two glyphs (16 bits each) and the kerning (16 bits); 0 empty. Two ways per
     * set, the newer first */
    uint64_t kern[KERN_SETS][2];
    unsigned char gamma[256];
    unsigned char *bm;        /* scratch bitmap */
    int bm_cap;
};

fonts *fonts_create(SDL_Renderer *r)
{
    fonts *f = calloc(1, sizeof *f);
    if (!f) return NULL;
    f->r = r;
    f->last_size = -1;
    for (int i = 0; i < FACE_COUNT; i++) {
        const unsigned char *d = FACES[i].data;
        if (*FACES[i].size < 12 || !stbtt_InitFont(&f->info[i], d, stbtt_GetFontOffsetForIndex(d, 0))) {
            free(f);
            return NULL;
        }
    }
    /* a slight lift of the coverage so small light-on-dark text does not look thin */
    for (int i = 0; i < 256; i++) f->gamma[i] = (unsigned char)lroundf(255.0f * powf(i / 255.0f, 0.85f));
    return f;
}

static void clear_sizes(fonts *f)
{
    for (int i = 0; i < f->n_sizes; i++) free(f->sizes[i].tab);
    f->n_sizes = 0;
    f->last_size = -1;
}

void fonts_destroy(fonts *f)
{
    if (!f) return;
    clear_sizes(f);
    for (int i = 0; i < f->n_pages; i++) SDL_DestroyTexture(f->page[i]);
    free(f->bm);
    free(f);
}

static void reset_atlas(fonts *f)
{
    clear_sizes(f);
    for (int i = 0; i < f->n_pages; i++) SDL_DestroyTexture(f->page[i]);
    f->n_pages = 0;
}

static int new_page(fonts *f)
{
    if (f->n_pages == MAX_PAGES) return 0;
    SDL_Texture *t = SDL_CreateTexture(f->r, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STATIC, PAGE, PAGE);
    if (!t) return 0;
    SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND);
    SDL_SetTextureScaleMode(t, SDL_SCALEMODE_NEAREST);
    /* start transparent */
    uint32_t *zero = calloc((size_t)PAGE * 64, 4);
    if (zero) {
        for (int y = 0; y < PAGE; y += 64) SDL_UpdateTexture(t, &(SDL_Rect){ 0, y, PAGE, 64 }, zero, PAGE * 4);
        free(zero);
    }
    f->page[f->n_pages++] = t;
    f->sx = f->sy = f->shelf_h = 0;
    return 1;
}

/* Finds room for w x h; returns the page or -1. */
static int pack(fonts *f, int w, int h, int *x, int *y)
{
    if (w + 2 * PAD > PAGE || h + 2 * PAD > PAGE) return -1;
    if (!f->n_pages && !new_page(f)) return -1;
    if (f->sx + w + 2 * PAD > PAGE) {
        f->sx = 0;
        f->sy += f->shelf_h;
        f->shelf_h = 0;
    }
    if (f->sy + h + 2 * PAD > PAGE) {
        if (!new_page(f)) return -1;
    }
    *x = f->sx + PAD;
    *y = f->sy + PAD;
    f->sx += w + 2 * PAD;
    if (h + 2 * PAD > f->shelf_h) f->shelf_h = h + 2 * PAD;
    return f->n_pages - 1;
}

static size_cache *get_size(fonts *f, int face, float px)
{
    px = roundf(px * 2) / 2;
    if (px < 4) px = 4;
    /* text is mostly measured and drawn a run at a time in one size: the last answer first */
    if (f->last_size >= 0 && f->sizes[f->last_size].face == face && f->sizes[f->last_size].px == px)
        return &f->sizes[f->last_size];
    for (int i = 0; i < f->n_sizes; i++)
        if (f->sizes[i].face == face && f->sizes[i].px == px) {
            f->last_size = i;
            return &f->sizes[i];
        }
    if (f->n_sizes == MAX_SIZES) reset_atlas(f);
    size_cache *c = &f->sizes[f->n_sizes];
    memset(c, 0, sizeof *c);
    c->face = face;
    c->px = px;
    c->cap = 256;
    c->tab = calloc((size_t)c->cap, sizeof *c->tab);
    if (!c->tab) return NULL;
    const stbtt_fontinfo *in = &f->info[face];
    int asc, desc, gap;
    stbtt_GetFontVMetrics(in, &asc, &desc, &gap);
    float sc = stbtt_ScaleForMappingEmToPixels(in, px);
    c->asc = asc * sc;
    c->desc = -desc * sc;
    f->last_size = f->n_sizes++;
    return c;
}

static glyph *slot(size_cache *c, uint32_t cp)
{
    uint32_t key = cp + 1, m = (uint32_t)c->cap - 1, i = (cp * 2654435761u) & m;
    while (c->tab[i].key && c->tab[i].key != key) i = (i + 1) & m;
    return &c->tab[i];
}

static int grow(size_cache *c)
{
    int cap = c->cap * 2;
    glyph *old = c->tab, *nt = calloc((size_t)cap, sizeof *nt);
    if (!nt) return 0;
    int oc = c->cap;
    c->tab = nt;
    c->cap = cap;
    for (int i = 0; i < oc; i++)
        if (old[i].key) *slot(c, old[i].key - 1) = old[i];
    free(old);
    return 1;
}

/* A letter's height (y) or its advance (x) as a share of the em, from 'x' / 'n'. */
static float letter_share(const stbtt_fontinfo *in, int x_axis)
{
    int gi = stbtt_FindGlyphIndex(in, x_axis ? 'n' : 'x');
    if (!gi) return 0;
    float em = stbtt_ScaleForMappingEmToPixels(in, 1.0f);
    if (x_axis) {
        int adv, lsb;
        stbtt_GetGlyphHMetrics(in, gi, &adv, &lsb);
        return adv * em;
    }
    int x0, y0, x1, y1;
    if (!stbtt_GetGlyphBox(in, gi, &x0, &y0, &x1, &y1)) return 0;
    return (y1 - y0) * em;
}

/* How much a fallback face's glyphs are scaled to sit with the face that asked
 * for them: the same x-height, and narrowed or widened to the same letter width,
 * so a Cyrillic word in a condensed face does not stand out larger. */
static void fallback_scale(fonts *f, int face, int fc, float *sx, float *sy)
{
    *sx = *sy = 1.0f;
    if (face == fc) return;
    float hp = letter_share(&f->info[face], 0), hf = letter_share(&f->info[fc], 0);
    float wp = letter_share(&f->info[face], 1), wf = letter_share(&f->info[fc], 1);
    if (hp > 0 && hf > 0) *sy = hp / hf;
    if (*sy < 0.8f) *sy = 0.8f;
    if (*sy > 1.2f) *sy = 1.2f;
    float w = wp > 0 && wf > 0 ? wp / wf : 1.0f;
    if (w < 0.75f) w = 0.75f;
    if (w > 1.15f) w = 1.15f;
    *sx = w;
}

static const glyph *get_glyph(fonts *f, size_cache *c, uint32_t cp)
{
    glyph *g = slot(c, cp);
    if (g->key) return g;
    if ((c->count + 1) * 2 > c->cap) {
        if (!grow(c)) return NULL;
        g = slot(c, cp);
    }
    /* find a face with the glyph */
    int face = c->face, gi = 0;
    for (int fc = face; fc >= 0; fc = FACES[fc].fallback) {
        gi = stbtt_FindGlyphIndex(&f->info[fc], (int)cp);
        if (gi) {
            face = fc;
            break;
        }
    }
    if (!gi) {
        if (cp != 0xFFFD) {
            /* no face has it: nothing is drawn and it takes no room. Only U+FFFD itself,
             * which is what a stray byte decodes to, keeps a visible marker */
            glyph none = { 0 };
            none.key = cp + 1;
            none.face = (int16_t)c->face;
            none.page = -1;
            *g = none;
            c->count++;
            return g;
        }
        face = c->face;
    }
    const stbtt_fontinfo *in = &f->info[face];
    float sc = stbtt_ScaleForMappingEmToPixels(in, c->px), fx, fy;
    fallback_scale(f, c->face, face, &fx, &fy);
    float scx = sc * fx, scy = sc * fy;
    int adv, lsb, x0, y0, x1, y1;
    stbtt_GetGlyphHMetrics(in, gi, &adv, &lsb);
    stbtt_GetGlyphBitmapBox(in, gi, scx, scy, &x0, &y0, &x1, &y1);
    glyph ng = { 0 };
    ng.key = cp + 1;
    ng.face = (int16_t)face;
    ng.glyph = gi;
    ng.adv = adv * scx;
    /* glyphs land on whole pixels, so at small sizes a condensed face's narrow space can all but
     * vanish between two words: a space is never narrower than a quarter of the em */
    if (cp == ' ' && ng.adv < 0.25f * c->px) ng.adv = 0.25f * c->px;
    ng.page = -1;
    int w = x1 - x0, h = y1 - y0;
    if (w > 0 && h > 0) {
        int px, py, page = pack(f, w, h, &px, &py);
        if (page < 0) {
            /* the atlas is full: start over (rare: many sizes in use) */
            reset_atlas(f);
            return NULL;
        }
        int off = (w * h + 3) & ~3, need = off + w * h * 4;
        if (need > f->bm_cap) {
            unsigned char *b = realloc(f->bm, (size_t)need);
            if (!b) return NULL;
            f->bm = b;
            f->bm_cap = need;
        }
        stbtt_MakeGlyphBitmap(in, f->bm, w, h, w, scx, scy, gi);
        uint32_t *rgba = (uint32_t *)(void *)(f->bm + off);
        for (int i = 0; i < w * h; i++) rgba[i] = ((uint32_t)f->gamma[f->bm[i]] << 24) | 0xFFFFFFu;
        SDL_UpdateTexture(f->page[page], &(SDL_Rect){ px, py, w, h }, rgba, w * 4);
        ng.page = (int16_t)page;
        ng.x = (int16_t)px;
        ng.y = (int16_t)py;
        ng.w = (int16_t)w;
        ng.h = (int16_t)h;
        ng.xo = (int16_t)x0;
        ng.yo = (int16_t)y0;
    }
    *g = ng;
    c->count++;
    return g;
}

void fonts_metrics(fonts *f, int face, float px, float *ascent, float *descent)
{
    size_cache *c = get_size(f, face, px);
    if (ascent) *ascent = c ? c->asc : px * 0.8f;
    if (descent) *descent = c ? c->desc : px * 0.2f;
}

/* The kerning of glyphs a, b of a face in font units (stb_truetype looks it up in the GPOS or
 * kern table each time, which costs more than the rest of measuring the pair). */
static int kern_units(fonts *f, int face, int a, int b)
{
    if (a < 0 || a > 0xFFFF || b < 0 || b > 0xFFFF) return stbtt_GetGlyphKernAdvance(&f->info[face], a, b);
    uint64_t key = (uint64_t)(face + 1) << 32 | (uint64_t)a << 16 | (uint64_t)b;
    uint64_t *set = f->kern[(uint32_t)((key * 0x9E3779B97F4A7C15ull) >> 52) & (KERN_SETS - 1)];
    for (int w = 0; w < 2; w++)
        if (set[w] && set[w] >> 16 == key) return (int16_t)(uint16_t)(set[w] & 0xFFFF);
    int k = stbtt_GetGlyphKernAdvance(&f->info[face], a, b);
    if (k < INT16_MIN || k > INT16_MAX) return k;          /* not kept (no font has such) */
    set[1] = set[0];
    set[0] = key << 16 | (uint16_t)(int16_t)k;
    return k;
}

/* The kerning between the glyph before (prev_face < 0: none) and b. */
static float kern(fonts *f, int prev_face, int prev_glyph, const glyph *b, float px)
{
    if (prev_face < 0 || prev_face != b->face || !prev_glyph || !b->glyph) return 0;
    const stbtt_fontinfo *in = &f->info[b->face];
    int k = kern_units(f, b->face, prev_glyph, b->glyph);
    return k ? k * stbtt_ScaleForMappingEmToPixels(in, px) : 0;
}

/* Walks s from where run left off (its pen and the glyph before): calls back per glyph with its
 * pen x. Returns the total advance, which run keeps with the last glyph. */
static float walk(fonts *f, int face, float px, float ls, const char *s, int n, float x, float y,
                  SDL_FColor col, int draw, float hit_dx, int *hit, fonts_run *run)
{
    size_cache *c = get_size(f, face, px);
    if (!c || !s) return run->pen;
    if (n < 0) n = (int)strlen(s);
    float pen = run->pen;
    int prev_face = run->prev_face, prev_glyph = run->prev_glyph;
    int cur_page = -1, i = 0;
    while (i < n) {
        int start = i;
        uint32_t cp = utf8_decode(s, n, &i);
        const glyph *g = get_glyph(f, c, cp);
        if (!g) {
            /* the atlas was reset under us: the cache pointer is stale */
            c = get_size(f, face, px);
            if (!c) {
                run->pen = pen;
                run->prev_face = -1;
                return pen;
            }
            prev_face = -1;
            cur_page = -1;
            g = get_glyph(f, c, cp);
            if (!g) continue;
        }
        pen += kern(f, prev_face, prev_glyph, g, c->px);
        float adv = g->adv + ls;
        if (hit && hit_dx < pen + adv / 2) {
            *hit = start;
            return pen;
        }
        if (draw && g->page >= 0) {
            SDL_Texture *t = f->page[g->page];
            if (g->page != cur_page) {
                SDL_SetTextureColorModFloat(t, col.r, col.g, col.b);
                SDL_SetTextureAlphaModFloat(t, col.a);
                cur_page = g->page;
            }
            float gx = roundf(x + pen) + g->xo, gy = roundf(y) + g->yo;
            SDL_RenderTexture(f->r, t, &(SDL_FRect){ g->x, g->y, g->w, g->h }, &(SDL_FRect){ gx, gy, g->w, g->h });
        }
        pen += adv;
        prev_face = g->face;
        prev_glyph = g->glyph;
    }
    if (hit) *hit = n;
    run->pen = pen;
    run->prev_face = prev_face;
    run->prev_glyph = prev_glyph;
    return pen;
}

float fonts_width(fonts *f, int face, float px, float ls, const char *s, int n)
{
    fonts_run run;
    fonts_run_init(&run);
    return walk(f, face, px, ls, s, n, 0, 0, (SDL_FColor){ 0 }, 0, 0, NULL, &run);
}

float fonts_run_add(fonts *f, int face, float px, float ls, fonts_run *run, const char *s, int n)
{
    return walk(f, face, px, ls, s, n, 0, 0, (SDL_FColor){ 0 }, 0, 0, NULL, run);
}

float fonts_draw(fonts *f, int face, float px, float ls, float x, float y, const char *s, int n, SDL_FColor c)
{
    fonts_run run;
    fonts_run_init(&run);
    return walk(f, face, px, ls, s, n, x, y, c, 1, 0, NULL, &run);
}

int fonts_hit(fonts *f, int face, float px, float ls, const char *s, int n, float dx)
{
    int at = 0;
    fonts_run run;
    fonts_run_init(&run);
    walk(f, face, px, ls, s, n, 0, 0, (SDL_FColor){ 0 }, 0, dx, &at, &run);
    return at;
}

/* ---- what can be drawn ---- */

/* Every face's fallback chain ends in Inter or JetBrains Mono, so a codepoint is
 * drawable if one of those two has it. The tables are read-only once built; the
 * first caller (any thread) builds them. */
static stbtt_fontinfo probe[2];
static int probe_ok;
static SDL_InitState probe_state;

static void probe_init(void)
{
    if (!SDL_ShouldInit(&probe_state)) return;
    const int faces[2] = { FACE_INTER, FACE_JBMONO };
    probe_ok = 1;
    for (int i = 0; i < 2; i++) {
        const unsigned char *d = FACES[faces[i]].data;
        if (!stbtt_InitFont(&probe[i], d, stbtt_GetFontOffsetForIndex(d, 0))) probe_ok = 0;
    }
    SDL_SetInitialized(&probe_state, 1);
}

int fonts_has_glyph(uint32_t cp)
{
    probe_init();
    if (!probe_ok) return 1;            /* cannot tell: do not drop anything */
    if (cp > 0x10FFFF) return 0;
    return stbtt_FindGlyphIndex(&probe[0], (int)cp) || stbtt_FindGlyphIndex(&probe[1], (int)cp);
}

int fonts_visible(const char *s)
{
    if (!s) return 0;
    int n = (int)strlen(s);
    for (int i = 0; i < n;) {
        uint32_t cp = utf8_decode(s, n, &i);
        if (cp > ' ' && cp != 0xA0 && fonts_has_glyph(cp)) return 1;
    }
    return 0;
}
