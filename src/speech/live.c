#include "live.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "speech.h"

#define RING (1u << 21)                 /* ~43 s at 48 kHz */
#define FRAME 960                       /* 20 ms at 48 kHz: the pause finder's step */
#define QUIET_DB (-48.0)                /* a piece quieter than this is not sent to whisper */
#define IDLE_FREE_MS 30000              /* the model is freed after this long without a session */
#define TAPS 48                         /* 48 -> 16 kHz low-pass */

struct live {
    /* audio thread -> worker */
    float *ring;
    SDL_SpinLock lock;                  /* wpos, frame_end, gap */
    uint32_t wpos;
    int64_t frame_end;                  /* file frame after the newest sample in the ring */
    int gap;                            /* samples were dropped: what is in the ring is not contiguous */
    SDL_AtomicInt active;

    /* worker only */
    uint32_t rpos;
    float *piece;                       /* LIVE_PIECE_S at 48 kHz */
    float *pcm;                         /* the same at 16 kHz */
    speech_model *model;
    char loaded[1100];
    Uint64 idle_since;
    float fir[TAPS];

    /* shared, under mu */
    SDL_Mutex *mu;
    SDL_Condition *cv;
    SDL_Thread *thread;
    int quit;
    int session;                        /* bumps on start and stop */
    int flush;
    char model_path[1100], vad[1100], lang[16];
    int threads;
    live_line lines[LIVE_LINES];
    int n_lines;                        /* total so far; the ring keeps the last LIVE_LINES */
    live_status st;
    char err[300];
    Uint32 wake;
};

/* ---- the piece cutter ---- */

static double frame_db(const float *x, int64_t n)
{
    double sq = 0;
    for (int64_t i = 0; i < n; i++) sq += (double)x[i] * x[i];
    return 10 * log10(sq / (n > 0 ? (double)n : 1) + 1e-12);
}

int64_t live_cut(const float *x, int64_t n, int final)
{
    const int64_t lo = (int64_t)(LIVE_MIN_S * LIVE_RATE), hi = (int64_t)(LIVE_PIECE_S * LIVE_RATE);
    if (n < lo) return final && n >= LIVE_RATE ? n : 0;
    int64_t m = n < hi ? n : hi;
    int nf = (int)(m / FRAME);
    double ref = -200, *db = malloc((size_t)(nf > 0 ? nf : 1) * sizeof *db);
    if (!db) return m;
    for (int i = 0; i < nf; i++) {
        db[i] = frame_db(x + (int64_t)i * FRAME, FRAME);
        if (db[i] > ref) ref = db[i];
    }
    double thr = ref - 25 > -55 ? ref - 25 : -55;
    /* the first pause of 300 ms or more that starts after LIVE_MIN_S */
    int run = 0, start = 0;
    int64_t cut = 0;
    for (int i = (int)(lo / FRAME); i < nf; i++) {
        if (db[i] < thr) {
            if (!run) start = i;
            run++;
            if (run == 15) {
                cut = (int64_t)(start + 7) * FRAME;
                break;
            }
        } else {
            run = 0;
        }
    }
    free(db);
    if (cut) return cut;
    if (n >= hi) return hi;
    return final ? n : 0;
}

/* ---- audio thread ---- */

void live_feed(live *l, const float *x, int64_t n, int64_t frame)
{
    if (!l || n <= 0 || !SDL_GetAtomicInt(&l->active)) return;
    SDL_LockSpinlock(&l->lock);
    uint32_t used = l->wpos - l->rpos;
    if ((uint64_t)used + (uint64_t)n > RING) {
        l->gap = 1;                     /* the draft loses this audio; the file does not */
    } else {
        uint32_t w = l->wpos;
        for (int64_t done = 0; done < n;) {
            uint32_t off = (w + (uint32_t)done) & (RING - 1);
            int64_t k = n - done < (int64_t)(RING - off) ? n - done : (int64_t)(RING - off);
            memcpy(l->ring + off, x + done, (size_t)k * sizeof *x);
            done += k;
        }
        l->wpos = w + (uint32_t)n;
    }
    l->frame_end = frame + n;
    SDL_UnlockSpinlock(&l->lock);
}

/* ---- worker ---- */

static void make_fir(float *h)
{
    /* windowed sinc, cut-off 7 kHz at 48 kHz */
    double fc = 7000.0 / LIVE_RATE, sum = 0;
    for (int i = 0; i < TAPS; i++) {
        double k = i - (TAPS - 1) / 2.0;
        double s = k == 0 ? 2 * fc : sin(2 * 3.14159265358979 * fc * k) / (3.14159265358979 * k);
        double w = 0.42 - 0.5 * cos(2 * 3.14159265358979 * i / (TAPS - 1)) + 0.08 * cos(4 * 3.14159265358979 * i / (TAPS - 1));
        h[i] = (float)(s * w);
        sum += h[i];
    }
    for (int i = 0; i < TAPS; i++) h[i] = (float)(h[i] / sum);
}

static int64_t down3(const live *l, const float *x, int64_t n, float *out)
{
    int64_t m = 0;
    for (int64_t i = 0; i < n; i += 3) {
        double acc = 0;
        for (int k = 0; k < TAPS; k++) {
            int64_t j = i + k - TAPS / 2;
            if (j >= 0 && j < n) acc += (double)l->fir[k] * x[j];
        }
        out[m++] = (float)acc;
    }
    return m;
}

typedef struct {
    live *l;
    int session;
} abort_ctx;

static int should_abort(void *ud)
{
    abort_ctx *c = ud;
    SDL_LockMutex(c->l->mu);
    int stop = c->l->quit || c->l->session != c->session;
    SDL_UnlockMutex(c->l->mu);
    return stop;
}

static void bump(live *l)
{
    l->st.gen++;
    if (l->wake) {
        SDL_Event ev;
        SDL_zero(ev);
        ev.type = l->wake;
        SDL_PushEvent(&ev);
    }
}

static void set_state(live *l, live_state s)
{
    SDL_LockMutex(l->mu);
    if (l->st.state != s) {
        l->st.state = s;
        bump(l);
    }
    SDL_UnlockMutex(l->mu);
}

/* Loads the model the session wants; 0 if there is none or it failed. */
static int ensure_model(live *l)
{
    char want[1100];
    SDL_LockMutex(l->mu);
    snprintf(want, sizeof want, "%s", l->model_path);
    SDL_UnlockMutex(l->mu);
    if (!want[0]) {
        if (l->model) speech_free(l->model);
        l->model = NULL;
        l->loaded[0] = 0;
        set_state(l, LIVE_NO_MODEL);
        return 0;
    }
    if (l->model && !strcmp(want, l->loaded)) return 1;
    if (l->model) speech_free(l->model);
    l->model = NULL;
    char err[300] = "";
    l->model = speech_load(want, err, sizeof err);
    snprintf(l->loaded, sizeof l->loaded, "%s", l->model ? want : "");
    if (!l->model) {
        SDL_LockMutex(l->mu);
        snprintf(l->err, sizeof l->err, "%s", err);
        SDL_UnlockMutex(l->mu);
        set_state(l, LIVE_FAILED);
        return 0;
    }
    return 1;
}

static void add_line(live *l, double t, const char *text)
{
    live_line *ln = &l->lines[l->n_lines % LIVE_LINES];
    ln->t = t;
    size_t k = strlen(text);
    if (k >= sizeof ln->text) {
        k = sizeof ln->text - 1;
        while (k > 0 && ((unsigned char)text[k] & 0xC0) == 0x80) k--;   /* whole characters */
    }
    memcpy(ln->text, text, k);
    ln->text[k] = 0;
    l->n_lines++;
    l->st.lines = l->n_lines;
}

static void run_piece(live *l, int session, int64_t frame0, int64_t n)
{
    double peak = -200;
    for (int64_t i = 0; i + FRAME <= n; i += FRAME) {
        double d = frame_db(l->piece + i, FRAME);
        if (d > peak) peak = d;
    }
    if (peak < QUIET_DB) {              /* nothing to hear: whisper need not look */
        SDL_LockMutex(l->mu);
        if (l->session == session) {
            l->st.last_empty = 1;
            bump(l);
        }
        SDL_UnlockMutex(l->mu);
        return;
    }
    int64_t m = down3(l, l->piece, n, l->pcm);
    char lang[16], vad[1100];
    int threads;
    SDL_LockMutex(l->mu);
    snprintf(lang, sizeof lang, "%s", l->lang);
    snprintf(vad, sizeof vad, "%s", l->vad);
    threads = l->threads;
    SDL_UnlockMutex(l->mu);
    set_state(l, LIVE_WORKING);
    abort_ctx ac = { l, session };
    speech_cb cb = { 0 };
    cb.abort = should_abort;
    cb.ud = &ac;
    speech_seg *segs = NULL;
    size_t ns = 0;
    char lang_out[16], err[300];
    Uint64 t0 = SDL_GetTicksNS();
    int rc = speech_run_draft(l->model, l->pcm, m, lang, vad[0] ? vad : NULL, threads, &cb, &segs, &ns, lang_out,
                              sizeof lang_out, err, sizeof err);
    double took = (double)(SDL_GetTicksNS() - t0) / 1e9;
    SDL_LockMutex(l->mu);
    if (rc == SPEECH_OK && l->session == session) {
        double t = (double)frame0 / LIVE_RATE;
        for (size_t i = 0; i < ns; i++) add_line(l, t + (double)segs[i].t0_ms / 1000.0, segs[i].text);
        l->st.last_empty = ns == 0;
        double audio = (double)n / LIVE_RATE;
        /* real-time factor over all pieces of the session */
        double wall = l->st.rtf * l->st.pieces_s + took;
        l->st.pieces_s += audio;
        l->st.rtf = wall / l->st.pieces_s;
        bump(l);
    } else if (rc == SPEECH_FAILED) {
        snprintf(l->err, sizeof l->err, "%s", err);
    }
    SDL_UnlockMutex(l->mu);
    speech_segs_free(segs, ns);
    set_state(l, LIVE_LISTENING);
}

static int SDLCALL worker(void *ud)
{
    live *l = ud;
    SDL_SetCurrentThreadPriority(SDL_THREAD_PRIORITY_LOW);
    const int64_t piece_max = (int64_t)(LIVE_PIECE_S * LIVE_RATE);
    for (;;) {
        SDL_LockMutex(l->mu);
        if (l->quit) {
            SDL_UnlockMutex(l->mu);
            break;
        }
        int session = l->session, flush = l->flush;
        SDL_UnlockMutex(l->mu);

        if (!SDL_GetAtomicInt(&l->active)) {
            if (l->model && SDL_GetTicks() - l->idle_since > IDLE_FREE_MS) {
                speech_free(l->model);
                l->model = NULL;
                l->loaded[0] = 0;
            }
            SDL_LockMutex(l->mu);
            if (!l->quit) SDL_WaitConditionTimeout(l->cv, l->mu, 500);
            SDL_UnlockMutex(l->mu);
            continue;
        }
        l->idle_since = SDL_GetTicks();
        if (!ensure_model(l)) {
            /* nothing to do with the audio: keep the ring empty */
            SDL_LockSpinlock(&l->lock);
            l->rpos = l->wpos;
            l->gap = 0;
            SDL_UnlockSpinlock(&l->lock);
            SDL_LockMutex(l->mu);
            if (!l->quit && l->session == session) SDL_WaitConditionTimeout(l->cv, l->mu, 1000);
            SDL_UnlockMutex(l->mu);
            continue;
        }
        if (l->st.state == LIVE_NO_MODEL || l->st.state == LIVE_FAILED || l->st.state == LIVE_OFF)
            set_state(l, LIVE_LISTENING);

        SDL_LockSpinlock(&l->lock);
        uint32_t w = l->wpos;
        int64_t fe = l->frame_end;
        if (l->gap) {
            l->rpos = w;
            l->gap = 0;
        }
        SDL_UnlockSpinlock(&l->lock);
        uint32_t avail = w - l->rpos;
        if (avail > (uint32_t)(LIVE_BEHIND_S * LIVE_RATE)) {
            /* behind: leave the older audio out of the draft */
            uint32_t skip = avail - (uint32_t)piece_max;
            SDL_LockMutex(l->mu);
            if (l->session == session) {
                SDL_LockSpinlock(&l->lock);
                l->rpos += skip;
                SDL_UnlockSpinlock(&l->lock);
                l->st.skipped_s += (double)skip / LIVE_RATE;
                bump(l);
            }
            SDL_UnlockMutex(l->mu);
            avail -= skip;
        }
        int64_t n = avail < (uint32_t)piece_max ? (int64_t)avail : piece_max;
        for (int64_t done = 0; done < n;) {
            uint32_t off = (l->rpos + (uint32_t)done) & (RING - 1);
            int64_t k = n - done < (int64_t)(RING - off) ? n - done : (int64_t)(RING - off);
            memcpy(l->piece + done, l->ring + off, (size_t)k * sizeof *l->piece);
            done += k;
        }
        int64_t cut = live_cut(l->piece, n, flush);
        if (!cut) {
            if (flush) {
                SDL_LockMutex(l->mu);
                if (l->session == session) l->flush = 0;
                SDL_UnlockMutex(l->mu);
            }
            SDL_LockMutex(l->mu);
            if (!l->quit && l->session == session) SDL_WaitConditionTimeout(l->cv, l->mu, 250);
            SDL_UnlockMutex(l->mu);
            continue;
        }
        int64_t frame0 = fe - (int64_t)avail;
        run_piece(l, session, frame0, cut);
        SDL_LockMutex(l->mu);
        if (l->session == session) {    /* a new session has its own start */
            SDL_LockSpinlock(&l->lock);
            l->rpos += (uint32_t)cut;
            SDL_UnlockSpinlock(&l->lock);
        }
        SDL_UnlockMutex(l->mu);
    }
    if (l->model) speech_free(l->model);
    l->model = NULL;
    return 0;
}

/* ---- main thread ---- */

live *live_create(Uint32 wake_event)
{
    live *l = calloc(1, sizeof *l);
    if (!l) return NULL;
    l->wake = wake_event;
    l->ring = malloc(RING * sizeof *l->ring);
    l->piece = malloc((size_t)(LIVE_PIECE_S * LIVE_RATE) * sizeof *l->piece);
    l->pcm = malloc((size_t)(LIVE_PIECE_S * LIVE_RATE / 3 + 4) * sizeof *l->pcm);
    l->mu = SDL_CreateMutex();
    l->cv = SDL_CreateCondition();
    snprintf(l->lang, sizeof l->lang, "auto");
    l->threads = 2;
    make_fir(l->fir);
    if (!l->ring || !l->piece || !l->pcm || !l->mu || !l->cv) {
        live_destroy(l);
        return NULL;
    }
    l->thread = SDL_CreateThread(worker, "live-text", l);
    if (!l->thread) {
        live_destroy(l);
        return NULL;
    }
    return l;
}

void live_destroy(live *l)
{
    if (!l) return;
    SDL_SetAtomicInt(&l->active, 0);
    if (l->thread) {
        SDL_LockMutex(l->mu);
        l->quit = 1;
        l->session++;
        SDL_SignalCondition(l->cv);
        SDL_UnlockMutex(l->mu);
        SDL_WaitThread(l->thread, NULL);
    }
    if (l->cv) SDL_DestroyCondition(l->cv);
    if (l->mu) SDL_DestroyMutex(l->mu);
    free(l->ring);
    free(l->piece);
    free(l->pcm);
    free(l);
}

void live_set_model(live *l, const char *path)
{
    SDL_LockMutex(l->mu);
    snprintf(l->model_path, sizeof l->model_path, "%s", path ? path : "");
    SDL_SignalCondition(l->cv);
    SDL_UnlockMutex(l->mu);
}

void live_set_vad(live *l, const char *path)
{
    SDL_LockMutex(l->mu);
    snprintf(l->vad, sizeof l->vad, "%s", path ? path : "");
    SDL_UnlockMutex(l->mu);
}

void live_set_language(live *l, const char *code)
{
    SDL_LockMutex(l->mu);
    snprintf(l->lang, sizeof l->lang, "%s", code && code[0] ? code : "auto");
    SDL_UnlockMutex(l->mu);
}

void live_set_threads(live *l, int n)
{
    SDL_LockMutex(l->mu);
    l->threads = n < 1 ? 1 : n > LIVE_THREADS_MAX ? LIVE_THREADS_MAX : n;
    SDL_UnlockMutex(l->mu);
}

void live_start(live *l, int64_t frame)
{
    SDL_LockMutex(l->mu);
    l->session++;
    l->flush = 0;
    l->n_lines = 0;
    memset(&l->st, 0, sizeof l->st);
    l->st.state = LIVE_LISTENING;
    l->st.gen = (unsigned)l->session * 1000u;
    l->err[0] = 0;
    SDL_LockSpinlock(&l->lock);
    l->rpos = l->wpos;
    l->frame_end = frame;
    l->gap = 0;
    SDL_UnlockSpinlock(&l->lock);
    SDL_SetAtomicInt(&l->active, 1);
    SDL_SignalCondition(l->cv);
    SDL_UnlockMutex(l->mu);
}

void live_stop(live *l)
{
    SDL_SetAtomicInt(&l->active, 0);
    SDL_LockMutex(l->mu);
    l->session++;
    l->flush = 0;
    l->st.state = LIVE_OFF;
    l->st.gen++;
    SDL_SignalCondition(l->cv);
    SDL_UnlockMutex(l->mu);
}

void live_flush(live *l)
{
    SDL_LockMutex(l->mu);
    l->flush = 1;
    SDL_SignalCondition(l->cv);
    SDL_UnlockMutex(l->mu);
}

void live_get_status(live *l, live_status *st)
{
    SDL_LockMutex(l->mu);
    *st = l->st;
    SDL_UnlockMutex(l->mu);
}

int live_get_lines(live *l, live_line *out, int max)
{
    SDL_LockMutex(l->mu);
    int have = l->n_lines < LIVE_LINES ? l->n_lines : LIVE_LINES;
    int k = have < max ? have : max;
    for (int i = 0; i < k; i++) out[i] = l->lines[(l->n_lines - k + i) % LIVE_LINES];
    SDL_UnlockMutex(l->mu);
    return k;
}

const char *live_error(live *l) { return l->err; }
