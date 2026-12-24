#include "specgram.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "wav.h"

#define SG_SRCS 32                      /* sources the workers can be asked about */
#define SG_FALLBACK 6                   /* coarser levels looked at for a tile not made yet */
#define SG_THREADS 3                    /* tile makers at most (each with its own reader and FFT) */

typedef struct {
    sg_source s;
    uint64_t used;
} sg_src_entry;

struct specgram {
    SDL_Renderer *r;
    Uint32 wake;
    SDL_Thread *thread[SG_THREADS];     /* tiles are independent: each takes the next one wanted */
    int n_threads;
    SDL_Mutex *mu;
    SDL_Condition *cv;
    volatile int quit;
    spectro_table t;                    /* under mu */
    sg_src_entry src[SG_SRCS];          /* under mu */
    uint64_t now;                       /* the frame (UI thread writes, under mu) */
    int map;                            /* sg_set_look (UI thread) */
    float range_db;
    uint32_t order;                     /* tiles asked so far in this frame */
    int64_t made;
    double made_ms, last_ms;
};

void sg_source_set(sg_source *s, const char *path, int64_t a, int64_t b, int sr, float top_db)
{
    memset(s, 0, sizeof *s);
    snprintf(s->path, sizeof s->path, "%s", path);
    s->a = a;
    s->b = b;
    s->sr = sr;
    s->top_db = top_db;
    SDL_PathInfo pi;
    memset(&pi, 0, sizeof pi);
    SDL_GetPathInfo(path, &pi);
    uint64_t h = spectro_hash(0, s->path, strlen(s->path));
    h = spectro_hash(h, &pi.size, sizeof pi.size);
    h = spectro_hash(h, &pi.modify_time, sizeof pi.modify_time);
    h = spectro_hash(h, &a, sizeof a);
    h = spectro_hash(h, &b, sizeof b);
    h = spectro_hash(h, &sr, sizeof sr);
    int top = (int)lroundf(top_db * 4);
    h = spectro_hash(h, &top, sizeof top);
    s->key = h ? h : 1;
}

/* ---- the workers ---- */

static const sg_source *find_src(const specgram *g, uint64_t key)
{
    for (int i = 0; i < SG_SRCS; i++)
        if (g->src[i].s.key == key) return &g->src[i].s;
    return NULL;
}

static int SDLCALL worker(void *ud)
{
    specgram *g = ud;
    SDL_SetCurrentThreadPriority(SDL_THREAD_PRIORITY_LOW);
    spectro sp;
    memset(&sp, 0, sizeof sp);
    wav_reader *rd = NULL;
    uint64_t open_key = 0;              /* the source rd was opened for (a new file at the same path is another) */
    int64_t rpos = -1;
    sg_source job;
    SDL_LockMutex(g->mu);
    for (;;) {
        if (g->quit) break;
        int i = spectro_next(&g->t, g->now);
        if (i < 0) {
            /* nothing to do: let go of the file (it may be deleted or replaced) */
            if (rd) {
                SDL_UnlockMutex(g->mu);
                wav_reader_close(rd);
                rd = NULL;
                open_key = 0;
                SDL_LockMutex(g->mu);
                continue;
            }
            SDL_WaitCondition(g->cv, g->mu);
            continue;
        }
        spectro_key k = g->t.slot[i].key;
        const sg_source *src = find_src(g, k.src);
        if (!src) {
            g->t.slot[i].state = SPECTRO_FAILED;
            continue;
        }
        job = *src;
        SDL_UnlockMutex(g->mu);

        Uint64 t0 = SDL_GetTicksNS();
        int rc = TC_OK;
        if (!rd || open_key != job.key) {
            if (rd) wav_reader_close(rd);
            rd = NULL;
            open_key = 0;
            wav_info info;
            rc = wav_reader_open(job.path, &rd, &info);
            if (rc == TC_OK) open_key = job.key;
            else rd = NULL;
            rpos = -1;
        }
        if (rc == TC_OK && sp.sr != job.sr) {
            spectro_free(&sp);
            rc = spectro_init(&sp, job.sr);
        }
        uint8_t *px = NULL;
        if (rc == TC_OK) {
            px = malloc((size_t)SPECTRO_ROWS * SPECTRO_COLS * 4);
            if (!px) rc = TC_E_NOMEM;
        }
        if (rc == TC_OK)
            rc = spectro_tile_look(&sp, rd, &rpos, job.a, job.b, k.level, k.index, job.top_db, job.map, job.range_db, px,
                                   &g->quit);
        if (rc != TC_OK) {
            free(px);
            px = NULL;
            rpos = -1;
        }
        double ms = (double)(SDL_GetTicksNS() - t0) / 1e6;

        SDL_LockMutex(g->mu);
        spectro_slot *sl = &g->t.slot[i];
        if (sl->state == SPECTRO_WORKING && spectro_key_eq(sl->key, k)) {
            sl->pixels = px;
            sl->state = px ? SPECTRO_DONE : SPECTRO_FAILED;
            px = NULL;
        } else if (sl->state == SPECTRO_WORKING) {
            memset(sl, 0, sizeof *sl);  /* forgotten while it was made */
        }
        free(px);
        g->made++;
        g->made_ms += ms;
        g->last_ms = ms;
        if (g->wake) {
            SDL_Event ev;
            SDL_zero(ev);
            ev.type = g->wake;
            SDL_PushEvent(&ev);
        }
    }
    SDL_UnlockMutex(g->mu);
    if (rd) wav_reader_close(rd);
    spectro_free(&sp);
    return 0;
}

static void sg_forget_key(specgram *g, uint64_t key);

specgram *sg_create(SDL_Renderer *r, Uint32 wake_event)
{
    specgram *g = calloc(1, sizeof *g);
    if (!g) return NULL;
    g->map = SPEC_CMAP_TAPES;
    g->range_db = SPECTRO_RANGE_DB;
    g->r = r;
    g->wake = wake_event;
    g->now = 2;
    g->mu = SDL_CreateMutex();
    g->cv = SDL_CreateCondition();
    if (!g->mu || !g->cv || spectro_table_init(&g->t, SG_SLOTS) != TC_OK) {
        sg_destroy(g);
        return NULL;
    }
    /* two or three, leaving a core to the UI, the player and the jobs */
    int n = SDL_GetNumLogicalCPUCores() - 1;
    n = n < 2 ? 2 : n > SG_THREADS ? SG_THREADS : n;
    for (int i = 0; i < n; i++) {
        g->thread[i] = SDL_CreateThread(worker, "spectrogram", g);
        if (!g->thread[i]) break;
        g->n_threads++;
    }
    if (!g->n_threads) {
        sg_destroy(g);
        return NULL;
    }
    return g;
}

/* What a slot held, freed (UI thread). */
static void free_payload(spectro_slot *sl)
{
    if (sl->tex) SDL_DestroyTexture(sl->tex);
    free(sl->pixels);
    sl->tex = sl->pixels = NULL;
}

void sg_destroy(specgram *g)
{
    if (!g) return;
    if (g->n_threads) {
        SDL_LockMutex(g->mu);
        g->quit = 1;
        SDL_BroadcastCondition(g->cv);
        SDL_UnlockMutex(g->mu);
        for (int i = 0; i < g->n_threads; i++) SDL_WaitThread(g->thread[i], NULL);
    }
    for (int i = 0; i < g->t.cap; i++) free_payload(&g->t.slot[i]);
    spectro_table_free(&g->t);
    if (g->cv) SDL_DestroyCondition(g->cv);
    if (g->mu) SDL_DestroyMutex(g->mu);
    free(g);
}

void sg_frame(specgram *g)
{
    if (!g) return;
    SDL_LockMutex(g->mu);
    g->now++;
    g->order = 0;
    for (int i = 0; i < g->t.cap; i++) {
        spectro_slot *sl = &g->t.slot[i];
        if (sl->state != SPECTRO_DONE) continue;
        SDL_Texture *tx = SDL_CreateTexture(g->r, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, SPECTRO_COLS,
                                            SPECTRO_ROWS);
        if (tx) {
            SDL_UpdateTexture(tx, NULL, sl->pixels, SPECTRO_COLS * 4);
            SDL_SetTextureBlendMode(tx, SDL_BLENDMODE_BLEND);
            SDL_SetTextureScaleMode(tx, SDL_SCALEMODE_LINEAR);
        }
        free(sl->pixels);
        sl->pixels = NULL;
        sl->tex = tx;
        sl->state = tx ? SPECTRO_READY : SPECTRO_FAILED;
    }
    SDL_UnlockMutex(g->mu);
}

/* The source in the worker's table (the least recently used one makes room). Under mu. */
static void note_src(specgram *g, const sg_source *s)
{
    int at = -1;
    for (int i = 0; i < SG_SRCS && at < 0; i++)
        if (g->src[i].s.key == s->key) at = i;
    if (at < 0) {
        at = 0;
        for (int i = 1; i < SG_SRCS; i++)
            if (g->src[i].used < g->src[at].used) at = i;
        g->src[at].s = *s;
    }
    g->src[at].used = g->now;
}

/* Asks for a tile (under mu); returns its slot when it is in a texture. */
static spectro_slot *want(specgram *g, spectro_key k, int ask)
{
    int i = spectro_find(&g->t, k);
    if (i >= 0) {
        spectro_slot *sl = &g->t.slot[i];
        if (sl->state == SPECTRO_READY) {
            sl->used = g->now;
            return sl;
        }
        if (sl->state == SPECTRO_WANTED && ask && sl->used != g->now) {
            sl->used = g->now;
            sl->order = g->order++;
        }
        return NULL;
    }
    if (!ask) return NULL;
    spectro_slot old;
    i = spectro_take(&g->t, k, g->now, g->order++, &old);
    if (i < 0) return NULL;
    free_payload(&old);
    SDL_SignalCondition(g->cv);
    return NULL;
}

/* Part [fa, fb) of a tile (frames of the source; tile 0 of the level starts at 0) drawn where it
 * goes in the view. Its ends are put on whole device pixels (and the part taken from the tile
 * after them), so tiles side by side neither overlap nor leave a gap. */
static void blit(ui *u, const spectro_slot *sl, int level, double fa, double fb, double f0, double f1, float x,
                 float y, float w, float h)
{
    double hop = (double)((int64_t)1 << level), t0 = (double)sl->key.index * SPECTRO_COLS * hop;
    double s = u->s, fpd = (f1 - f0) / (w * s);                 /* frames per device pixel */
    double d0 = round((x + (fa - f0) / (f1 - f0) * w) * s), d1 = round((x + (fb - f0) / (f1 - f0) * w) * s);
    if (d1 <= d0) return;
    double ga = f0 + (d0 - x * s) * fpd, gb = f0 + (d1 - x * s) * fpd;
    SDL_FRect sr = { (float)((ga - t0) / hop), 0, (float)((gb - ga) / hop), SPECTRO_ROWS };
    if (sr.x < 0) { sr.w += sr.x; sr.x = 0; }
    if (sr.x + sr.w > SPECTRO_COLS) sr.w = SPECTRO_COLS - sr.x;
    if (sr.w <= 0) return;
    SDL_FRect dr = { (float)d0, (float)(y * s), (float)(d1 - d0), (float)(h * s) };
    SDL_RenderTexture(u->r, sl->tex, &sr, &dr);
}

void sg_set_look(specgram *g, int map, float range_db)
{
    if (!g) return;
    g->map = map >= 0 && map < SPEC_CMAPS ? map : SPEC_CMAP_TAPES;
    g->range_db = range_db > 0 && range_db < 1000 ? range_db : SPECTRO_RANGE_DB;
}

/* The source as it is drawn now: its key mixed with the look, so tiles in other colours are other tiles. */
static sg_source looked(const specgram *g, const sg_source *src)
{
    sg_source s = *src;
    s.map = g->map;
    s.range_db = g->range_db > 0 ? g->range_db : SPECTRO_RANGE_DB;
    if (s.map != SPEC_CMAP_TAPES || s.range_db != SPECTRO_RANGE_DB) {
        int r = (int)lroundf(s.range_db * 4);
        uint64_t h = spectro_hash(src->key, &s.map, sizeof s.map);
        h = spectro_hash(h, &r, sizeof r);
        s.key = h ? h : 1;
    }
    return s;
}

float sg_draw(specgram *g, ui *u, const sg_source *src_in, double f0, double f1, float x, float y, float w, float h)
{
    /* (the share returned is of the part of the source in view) */
    if (!g || !src_in || !src_in->key || w < 1 || h < 1 || f1 <= f0) return 0;
    sg_source look = looked(g, src_in);
    const sg_source *src = &look;
    int64_t len = sg_source_len(src);
    if (len <= 0) return 0;
    double fpx = (f1 - f0) / (w * u->s);
    int k = spectro_level_for(fpx);
    double span = (double)SPECTRO_COLS * (double)((int64_t)1 << k);
    double vis0 = f0 < 0 ? 0 : f0, vis1 = f1 > (double)len ? (double)len : f1;
    if (vis1 <= vis0) return 0;
    int64_t i0 = (int64_t)floor(vis0 / span), i1 = (int64_t)floor((vis1 - 1e-9) / span), last = (len - 1) / (int64_t)span;
    if (i1 > last) i1 = last;
    double drawn = 0;
    SDL_LockMutex(g->mu);
    note_src(g, src);
    /* from the middle outwards: the worker takes them in the order asked */
    int64_t mid = (i0 + i1) / 2;
    for (int64_t d = 0; d <= i1 - i0 + 1; d++) {
        for (int side = 0; side < 2; side++) {
            int64_t i = side ? mid + d : mid - d;
            if ((side && d == 0) || i < i0 || i > i1) continue;
            double fa = fmax(vis0, (double)i * span), fb = fmin(vis1, (double)(i + 1) * span);
            spectro_slot *sl = want(g, (spectro_key){ src->key, k, i }, 1);
            if (sl) {
                blit(u, sl, k, fa, fb, f0, f1, x, y, w, h);
                drawn += fb - fa;
                continue;
            }
            /* not made yet: a coarser tile of the same place, when there is one */
            for (int c = k + 1; c <= k + SG_FALLBACK && c <= SPECTRO_LEVEL_MAX; c++) {
                double cspan = (double)SPECTRO_COLS * (double)((int64_t)1 << c);
                spectro_slot *cs = want(g, (spectro_key){ src->key, c, (int64_t)floor(fa / cspan) }, 0);
                if (!cs) continue;
                blit(u, cs, c, fa, fb, f0, f1, x, y, w, h);
                drawn += fb - fa;
                break;
            }
        }
    }
    /* and the next ones either side, for scrolling */
    if (i0 > 0) want(g, (spectro_key){ src->key, k, i0 - 1 }, 1);
    if (i1 < last) want(g, (spectro_key){ src->key, k, i1 + 1 }, 1);
    SDL_UnlockMutex(g->mu);
    return (float)(drawn / (vis1 - vis0));
}

void sg_forget(specgram *g, uint64_t key)
{
    if (!g || !key) return;
    if (g->map != SPEC_CMAP_TAPES || (g->range_db > 0 && g->range_db != SPECTRO_RANGE_DB)) {
        sg_source s;
        memset(&s, 0, sizeof s);
        s.key = key;
        uint64_t k2 = looked(g, &s).key;            /* the tiles in the colours of now go as well */
        if (k2 != key) sg_forget_key(g, k2);
    }
    sg_forget_key(g, key);
}

static void sg_forget_key(specgram *g, uint64_t key)
{
    SDL_LockMutex(g->mu);
    for (int i = 0; i < g->t.cap; i++) {
        spectro_slot *sl = &g->t.slot[i];
        if (sl->state == SPECTRO_FREE || sl->key.src != key) continue;
        if (sl->state == SPECTRO_WORKING) {
            sl->key.src = 0;            /* the worker's result finds another key and is dropped */
            continue;
        }
        free_payload(sl);
        memset(sl, 0, sizeof *sl);
    }
    for (int i = 0; i < SG_SRCS; i++)
        if (g->src[i].s.key == key) memset(&g->src[i], 0, sizeof g->src[i]);
    SDL_UnlockMutex(g->mu);
}

int sg_pending(specgram *g)
{
    if (!g) return 0;
    SDL_LockMutex(g->mu);
    int n = 0;
    for (int i = 0; i < g->t.cap; i++) {
        const spectro_slot *sl = &g->t.slot[i];
        n += (sl->state == SPECTRO_WANTED && sl->used + 1 >= g->now) || sl->state == SPECTRO_WORKING ||
             sl->state == SPECTRO_DONE;
    }
    SDL_UnlockMutex(g->mu);
    return n;
}

void sg_get_info(specgram *g, sg_info *out)
{
    memset(out, 0, sizeof *out);
    if (!g) return;
    SDL_LockMutex(g->mu);
    out->ready = spectro_count(&g->t, SPECTRO_READY);
    out->made = g->made;
    out->made_ms = g->made_ms;
    out->last_ms = g->last_ms;
    SDL_UnlockMutex(g->mu);
    out->pending = sg_pending(g);
}

void sg_hz_axis(ui *u, int sr, float x, float y, float h, ui_font f, uint32_t rgb)
{
    static const struct { double f; const char *s; } lb[] = {
        { 50, "50" }, { 100, "100" }, { 200, "200" }, { 500, "500" }, { 1000, "1k" },
        { 2000, "2k" }, { 5000, "5k" }, { 10000, "10k" }, { 20000, "20k" },
    };
    double top = spectro_f_hi(sr);
    float last = 1e9f;                  /* the y of the label above the last one drawn */
    for (int i = 0; i < (int)(sizeof lb / sizeof *lb); i++) {
        if (lb[i].f > top) break;
        float cy = y + h * (1 - spectro_freq_pos(sr, lb[i].f));
        if (cy < y + 5 || cy > y + h - 4) continue;
        if (last - cy < 13) continue;
        ui_str(u, f, x, cy, lb[i].s, rgb);
        last = cy;
    }
}
