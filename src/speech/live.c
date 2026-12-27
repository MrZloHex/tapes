#include "live.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "speech.h"
#include "font.h"
#include "utf8.h"

#define RING (1u << 21)                 /* ~43 s at 48 kHz */
#define FRAME 960                       /* 20 ms at 48 kHz: the pause finder's step */
#define QUIET_DB (-48.0)                /* a piece quieter than this is not sent to whisper */
#define IDLE_FREE_MS 30000              /* the model is freed after this long without a session */
#define RETRY_MS 60000                  /* a model that would not load is tried again after this long */
#define LIVE_STRAY_S 0.8                /* a piece this short in another language than the kept one is dropped */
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
    /* the model file that would not load, as it was then: not tried again until it or the
     * choice changes (loading can take seconds, every second of a session), or a while has
     * gone (it may have been short of memory while a batch transcription held a model) */
    char failed[1100], failed_err[300];
    Sint64 failed_size;
    SDL_Time failed_mtime;
    Uint64 failed_at;                   /* SDL_GetTicks */
    SDL_AtomicInt loads;                /* live_load_count */
    SDL_AtomicInt retry_ms;             /* RETRY_MS; live_set_retry_ms */
    Uint64 idle_since;
    float fir[TAPS];

    /* shared, under mu */
    SDL_Mutex *mu;
    SDL_Condition *cv;
    SDL_Condition *exit_cv;             /* signalled when the worker has returned */
    SDL_Thread *thread;
    int quit;
    int exited;                         /* the worker has returned (live_destroy_wait) */
    int session;                        /* bumps on start and stop */
    int flush;
    char model_path[1100], vad[1100], lang[16];
    live_lock keep;                     /* the language kept while lang is auto */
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

/* ---- tidying the draft ---- */

/* Case folding for comparing words: ASCII, Latin-1, Latin Extended-A, Cyrillic. */
static uint32_t fold(uint32_t c)
{
    if (c < 0x80) return c >= 'A' && c <= 'Z' ? c + 32 : c;
    if (c >= 0xC0 && c <= 0xDE && c != 0xD7) return c + 32;
    if (c >= 0x410 && c <= 0x42F) return c + 32;
    if (c >= 0x400 && c <= 0x40F) return c + 80;
    if (((c >= 0x100 && c <= 0x137) || (c >= 0x14A && c <= 0x177)) && !(c & 1)) return c + 1;
    if (((c >= 0x139 && c <= 0x148) || (c >= 0x179 && c <= 0x17E)) && (c & 1)) return c + 1;
    return c;
}

typedef struct {
    int a, b;                           /* bytes of the word, punctuation included */
    uint64_t h;                         /* of its letters, folded; 0: none */
} word;

static int is_space(unsigned char c) { return c <= ' ' || c == '-' || c == ','; }   /* "ha-ha-ha", "5,5,5": three words */

char *live_collapse_repeats(const char *text)
{
    if (!text) return NULL;
    int len = (int)strlen(text), nw = 0;
    word *w = malloc((size_t)(len / 2 + 2) * sizeof *w);
    char *out = malloc((size_t)len + 4 * (size_t)(len / 2 + 2) + 8);
    if (!w || !out) {
        free(w);
        free(out);
        return NULL;
    }
    for (int i = 0; i < len;) {
        while (i < len && is_space((unsigned char)text[i])) i++;
        if (i >= len) break;
        word *x = &w[nw++];
        x->a = i;
        x->h = 0;
        while (i < len && !is_space((unsigned char)text[i])) {
            uint32_t cp = utf8_decode(text, len, &i);
            if (speech_word_char(cp)) x->h = (x->h ^ fold(cp)) * 1099511628211ull + 1;
        }
        x->b = i;
    }
    int pos = 0, o = 0, changed = 0, whole = 0;
    for (int i = 0; i < nw;) {
        int k = 0, r = 0;
        if (w[i].h) {
            for (int kk = 1; kk <= 4 && i + kk <= nw && !r; kk++) {
                int ok = 1;
                for (int j = 0; j < kk; j++) ok = ok && w[i + j].h;
                if (!ok) continue;
                int rr = 1;
                while (i + (rr + 1) * kk <= nw) {
                    int same = 1;
                    for (int j = 0; j < kk && same; j++) same = w[i + j].h == w[i + rr * kk + j].h;
                    if (!same) break;
                    rr++;
                }
                if (rr >= 4) {
                    k = kk;
                    r = rr;
                }
            }
        }
        if (!r) {
            i++;
            continue;
        }
        /* one occurrence, without the punctuation after it, then the ellipsis */
        int end = w[i + k - 1].a;
        for (int j = w[i + k - 1].a; j < w[i + k - 1].b;) {
            uint32_t cp = utf8_decode(text, len, &j);
            if (speech_word_char(cp)) end = j;
        }
        memcpy(out + o, text + pos, (size_t)(end - pos));
        o += end - pos;
        memcpy(out + o, "\xE2\x80\xA6", 3);
        o += 3;
        pos = w[i + r * k - 1].b;
        if (pos < len && text[pos] == ',') pos++;       /* the comma that went with the last one */
        whole = i == 0 && i + r * k == nw;
        changed = 1;
        i += r * k;
    }
    free(w);
    if (!changed) {
        free(out);
        out = malloc((size_t)len + 1);
        if (out) memcpy(out, text, (size_t)len + 1);
        return out;
    }
    if (whole) {
        free(out);
        return NULL;
    }
    memcpy(out + o, text + pos, (size_t)(len - pos));
    o += len - pos;
    out[o] = 0;
    return out;
}

char *live_tidy(const char *text, int any_script)
{
    if (!text) return NULL;
    int len = (int)strlen(text), o = 0;
    char *b = malloc((size_t)len + 1);
    if (!b) return NULL;
    for (int i = 0; i < len;) {
        uint32_t cp = utf8_decode(text, len, &i);
        if (cp == 0xFFFD) continue;                     /* a stray byte, or the marker itself */
        if (cp < 0x20 || cp == 0x7F) cp = ' ';
        if (cp != ' ' && !any_script && !fonts_has_glyph(cp)) continue;
        if (cp == ' ' && (o == 0 || b[o - 1] == ' ')) continue;
        o += utf8_encode(cp, b + o);
    }
    b[o] = 0;
    char *clean = speech_clean_text(b);                 /* trims; NULL: no words left */
    free(b);
    if (!clean) return NULL;
    char *r = live_collapse_repeats(clean);
    free(clean);
    return r;
}

int live_lang_undrawable(const char *code)
{
    /* scripts none of the bundled fonts has (Latin, Cyrillic and Greek are drawn) */
    static const char list[] = " zh yue ja ko th lo km my ar fa ur ps sd ug he yi hi mr ne sa bn pa gu ta te kn ml si "
                               "ka hy am ti bo ";
    if (!code || !code[0] || strlen(code) > 3) return 0;
    char key[8];
    snprintf(key, sizeof key, " %s ", code);
    return strstr(list, key) != NULL;
}

/* ---- the language kept for the pieces ---- */

void live_lock_reset(live_lock *k) { memset(k, 0, sizeof *k); }

const char *live_lock_pick(live_lock *k)
{
    k->probing = 0;
    if (!k->lock[0]) return "auto";
    if (++k->since >= LIVE_PROBE_EVERY) {
        k->since = 0;
        k->probing = 1;
        return "auto";
    }
    return k->lock;
}

void live_lock_note(live_lock *k, const char *code, int had_text)
{
    int probed = k->probing || !k->lock[0];
    k->probing = 0;
    if (!had_text) {
        if (k->lock[0] && ++k->empties >= LIVE_EMPTY_UNLOCK) live_lock_reset(k);
        return;
    }
    k->empties = 0;
    if (!probed || !code || !code[0] || live_lang_undrawable(code)) return;
    if (k->nh == 3) {
        memmove(k->hist[0], k->hist[1], 2 * sizeof k->hist[0]);
        k->nh--;
    }
    snprintf(k->hist[k->nh++], sizeof k->hist[0], "%s", code);
    for (int i = 0; i < k->nh; i++) {
        int same = 0;
        for (int j = 0; j < k->nh; j++) same += !strcmp(k->hist[i], k->hist[j]);
        if (same >= 2) {
            if (strcmp(k->lock, k->hist[i])) k->since = 0;
            snprintf(k->lock, sizeof k->lock, "%s", k->hist[i]);
            return;
        }
    }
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

/* whisper has been through the piece's audio (on a graphics card: the model's shaders are built). */
static void piece_working(void *ud)
{
    abort_ctx *c = ud;
    SDL_LockMutex(c->l->mu);
    if (!c->l->st.worked) {
        c->l->st.worked = 1;
        bump(c->l);
    }
    SDL_UnlockMutex(c->l->mu);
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

static void file_stamp(const char *path, Sint64 *size, SDL_Time *mtime)
{
    SDL_PathInfo info;
    if (SDL_GetPathInfo(path, &info)) {
        *size = (Sint64)info.size;
        *mtime = info.modify_time;
    } else {
        *size = -1;
        *mtime = 0;
    }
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
    if (l->model && !strcmp(want, l->loaded) && speech_model_current(l->model)) return 1;
    if (l->model) speech_free(l->model);
    l->model = NULL;
    Sint64 size;
    SDL_Time mtime;
    file_stamp(want, &size, &mtime);
    char err[300] = "";
    if (l->failed[0] && !strcmp(want, l->failed) && size == l->failed_size && mtime == l->failed_mtime &&
        SDL_GetTicks() - l->failed_at < (Uint64)SDL_GetAtomicInt(&l->retry_ms)) {
        snprintf(err, sizeof err, "%s", l->failed_err);        /* failed lately, and nothing changed */
    } else {
        SDL_AddAtomicInt(&l->loads, 1);
        SDL_LockMutex(l->mu);
        const char *sl = strrchr(want, '/'), *bs = strrchr(want, '\\');
        if (bs && (!sl || bs > sl)) sl = bs;
        speech_gpu_device_for(sl ? sl + 1 : want, l->st.device, sizeof l->st.device);    /* where it will run */
        l->st.loading = 1;
        l->st.worked = 0;
        bump(l);
        SDL_UnlockMutex(l->mu);
        l->model = speech_load(want, err, sizeof err);
        SDL_LockMutex(l->mu);
        snprintf(l->st.device, sizeof l->st.device, "%s", l->model ? speech_model_device(l->model) : "");
        l->st.loading = 0;
        bump(l);
        SDL_UnlockMutex(l->mu);
        snprintf(l->failed, sizeof l->failed, "%s", l->model ? "" : want);
        snprintf(l->failed_err, sizeof l->failed_err, "%s", err);
        l->failed_size = size;
        l->failed_mtime = mtime;
        l->failed_at = SDL_GetTicks();
    }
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
    char lang[16], vad[1100], use[16];
    int threads;
    SDL_LockMutex(l->mu);
    snprintf(lang, sizeof lang, "%s", l->lang);
    int autolang = !strcmp(lang, "auto");
    snprintf(use, sizeof use, "%s", autolang ? live_lock_pick(&l->keep) : lang);
    snprintf(vad, sizeof vad, "%s", l->vad);
    threads = l->threads;
    SDL_UnlockMutex(l->mu);
    set_state(l, LIVE_WORKING);
    abort_ctx ac = { l, session };
    speech_cb cb = { 0 };
    cb.abort = should_abort;
    cb.working = piece_working;
    cb.ud = &ac;
    speech_seg *segs = NULL;
    size_t ns = 0;
    char lang_out[16], err[300];
    Uint64 t0 = SDL_GetTicksNS();
    int rc = speech_run_draft(l->model, l->pcm, m, use, vad[0] ? vad : NULL, threads, &cb, &segs, &ns, lang_out,
                              sizeof lang_out, err, sizeof err);
    double took = (double)(SDL_GetTicksNS() - t0) / 1e9;
    /* tidy the text: scripts the fonts lack are dropped unless that is the language asked for */
    char **text = calloc(ns ? ns : 1, sizeof *text);
    double dur = 0;
    if (rc == SPEECH_OK && text)
        for (size_t i = 0; i < ns; i++) {
            text[i] = live_tidy(segs[i].text, !autolang && live_lang_undrawable(lang));
            dur += (double)(segs[i].t1_ms - segs[i].t0_ms) / 1000.0;
        }
    SDL_LockMutex(l->mu);
    if (rc == SPEECH_OK && l->session == session) {
        double t = (double)frame0 / LIVE_RATE;
        /* a short piece in another language than the kept one is a mis-hearing */
        int stray = autolang && l->keep.lock[0] && l->keep.probing && lang_out[0] && strcmp(lang_out, l->keep.lock) &&
                    dur < LIVE_STRAY_S;
        int kept = 0;
        for (size_t i = 0; i < ns && text && !stray; i++) {
            if (!text[i]) continue;
            const live_line *prev = l->n_lines ? &l->lines[(l->n_lines - 1) % LIVE_LINES] : NULL;
            if (prev && !strcmp(prev->text, text[i])) continue;     /* the same again */
            add_line(l, t + (double)segs[i].t0_ms / 1000.0, text[i]);
            kept++;
        }
        if (autolang && !strcmp(l->lang, lang)) {   /* not if the language was changed meanwhile */
            live_lock_note(&l->keep, stray ? "" : lang_out, kept > 0 || stray);
            snprintf(l->st.lang, sizeof l->st.lang, "%s", l->keep.lock);
        }
        l->st.last_empty = kept == 0;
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
    for (size_t i = 0; text && i < ns; i++) free(text[i]);
    free(text);
    speech_segs_free(segs, ns);
    /* a stop meanwhile has set its own state: leave it */
    SDL_LockMutex(l->mu);
    if (l->session == session && l->st.state != LIVE_LISTENING) {
        l->st.state = LIVE_LISTENING;
        bump(l);
    }
    SDL_UnlockMutex(l->mu);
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
            l->flush = 0;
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
            l->flush = 0;                       /* nothing will be written out */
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
    SDL_LockMutex(l->mu);
    l->exited = 1;
    SDL_BroadcastCondition(l->exit_cv);
    SDL_UnlockMutex(l->mu);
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
    l->exit_cv = SDL_CreateCondition();
    snprintf(l->lang, sizeof l->lang, "auto");
    l->threads = 2;
    SDL_SetAtomicInt(&l->retry_ms, RETRY_MS);
    make_fir(l->fir);
    if (!l->ring || !l->piece || !l->pcm || !l->mu || !l->cv || !l->exit_cv) {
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

int live_destroy_wait(live *l, int ms)
{
    if (!l) return 1;
    SDL_SetAtomicInt(&l->active, 0);
    if (l->thread) {
        SDL_LockMutex(l->mu);
        l->quit = 1;
        l->session++;
        SDL_SignalCondition(l->cv);
        Uint64 end = ms >= 0 ? SDL_GetTicks() + (Uint64)ms : 0;
        while (!l->exited) {
            if (ms < 0) {
                SDL_WaitCondition(l->exit_cv, l->mu);
                continue;
            }
            Uint64 now = SDL_GetTicks();
            if (now >= end) break;
            SDL_WaitConditionTimeout(l->exit_cv, l->mu, (Sint32)(end - now));
        }
        int done = l->exited;
        SDL_UnlockMutex(l->mu);
        if (!done) {
            /* still loading a model or inside a whisper step: leave it be, the process is ending */
            SDL_DetachThread(l->thread);
            return 0;
        }
        SDL_WaitThread(l->thread, NULL);
    }
    if (l->exit_cv) SDL_DestroyCondition(l->exit_cv);
    if (l->cv) SDL_DestroyCondition(l->cv);
    if (l->mu) SDL_DestroyMutex(l->mu);
    free(l->ring);
    free(l->piece);
    free(l->pcm);
    free(l);
    return 1;
}

void live_destroy(live *l) { live_destroy_wait(l, -1); }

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
    char want[16];
    snprintf(want, sizeof want, "%s", code && code[0] ? code : "auto");
    if (strcmp(want, l->lang)) {        /* another language: nothing is kept of the last one */
        snprintf(l->lang, sizeof l->lang, "%s", want);
        live_lock_reset(&l->keep);
        l->st.lang[0] = 0;
        l->st.gen++;
    }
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
    live_lock_reset(&l->keep);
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
    st->flushing = l->flush;
    const char *m = l->model_path, *sl = strrchr(m, '/'), *bs = strrchr(m, '\\');
    if (bs && (!sl || bs > sl)) sl = bs;
    snprintf(st->model, sizeof st->model, "%.95s", sl ? sl + 1 : m);
    SDL_UnlockMutex(l->mu);
    SDL_LockSpinlock(&l->lock);
    uint32_t behind = l->wpos - l->rpos;
    SDL_UnlockSpinlock(&l->lock);
    st->behind_s = SDL_GetAtomicInt(&l->active) ? (double)behind / LIVE_RATE : 0;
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
int live_load_count(live *l) { return SDL_GetAtomicInt(&l->loads); }
void live_set_retry_ms(live *l, int ms) { SDL_SetAtomicInt(&l->retry_ms, ms > 0 ? ms : RETRY_MS); }
