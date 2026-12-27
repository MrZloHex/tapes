#include "transcribe.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "resample.h"
#include "speech.h"

struct transcriber {
    SDL_Mutex *mu;                  /* guards everything below but the worker-only part */
    SDL_Condition *cv;              /* the worker waits on it */
    SDL_Thread *th;
    Uint32 wake;
    int quit;
    int exited;                     /* the worker has returned (tr_destroy_wait) */
    SDL_Condition *exit_cv;
    SDL_AtomicInt abort;            /* stop the running note */

    tr_item *q;                     /* waiting, first in first out */
    size_t qn, qcap;
    int64_t run_id;                 /* running note, 0 = none */
    int run_cancelled;              /* it was cancelled: shown as gone at once while
                                       whisper finishes the step it is in */
    double run_audio_s;             /* its length */
    char run_model[96], run_device[160];    /* its model and where it runs (tr_run) */
    int run_worked;                 /* whisper has been through its first piece */
    Uint64 run_since;
    int pct;
    lib_segment *live;              /* its segments so far */
    size_t nlive, live_cap;
    unsigned gen;
    int batch_total, batch_done;    /* since the queue was last empty */
    int demo;                       /* tr_demo_state: the worker takes nothing */
    int hold;                       /* tr_hold: the worker takes nothing */

    tr_result *done;                /* finished, for tr_poll */
    size_t ndone, done_cap;

    char model_path[1100], lang[16], vad[1100];
    int threads;
    float unsure_p;

    /* worker only */
    speech_model *m;
    char m_path[1100];
};

static void wake(transcriber *t)
{
    if (!t->wake) return;
    SDL_Event e;
    SDL_zero(e);
    e.type = t->wake;
    SDL_PushEvent(&e);
}

static char *dupstr(const char *s)
{
    size_t n = strlen(s) + 1;
    char *p = malloc(n);
    if (p) memcpy(p, s, n);
    return p;
}

static void clear_live(transcriber *t)
{
    for (size_t i = 0; i < t->nlive; i++) free((char *)t->live[i].text);
    t->nlive = 0;
}

/* mu held */
static int append_live(transcriber *t, int64_t t0, int64_t t1, const char *text)
{
    if (t->nlive == t->live_cap) {
        size_t nc = t->live_cap ? t->live_cap * 2 : 64;
        lib_segment *nv = realloc(t->live, nc * sizeof *nv);
        if (!nv) return -1;
        t->live = nv;
        t->live_cap = nc;
    }
    char *s = dupstr(text);
    if (!s) return -1;
    t->live[t->nlive].t0_ms = t0;
    t->live[t->nlive].t1_ms = t1;
    t->live[t->nlive].text = s;
    t->live[t->nlive].unsure = NULL;                /* the draft lines as they come: the words are judged when saved */
    t->nlive++;
    return 0;
}

/* ---- worker ---- */

static int aborted(void *ud)
{
    transcriber *t = ud;
    return SDL_GetAtomicInt(&t->abort) != 0;
}

static void on_progress(void *ud, int pct)
{
    transcriber *t = ud;
    SDL_LockMutex(t->mu);
    int changed = pct != t->pct;
    if (changed) {
        t->pct = pct;
        t->gen++;
    }
    SDL_UnlockMutex(t->mu);
    if (changed) wake(t);
}

static void on_segment(void *ud, const speech_seg *s)
{
    transcriber *t = ud;
    SDL_LockMutex(t->mu);
    append_live(t, s->t0_ms, s->t1_ms, s->text);  /* the live view only; the result keeps its own */
    t->gen++;
    SDL_UnlockMutex(t->mu);
    wake(t);
}

/* whisper has been through the first piece (on a graphics card: its shaders are built). */
static void on_working(void *ud)
{
    transcriber *t = ud;
    SDL_LockMutex(t->mu);
    t->run_worked = 1;
    t->gen++;
    SDL_UnlockMutex(t->mu);
    wake(t);
}

/* The run starts again (on the CPU, after the GPU failed): its segments so far go. */
static void on_restart(void *ud)
{
    transcriber *t = ud;
    SDL_LockMutex(t->mu);
    clear_live(t);
    snprintf(t->run_device, sizeof t->run_device, "CPU");
    t->gen++;
    SDL_UnlockMutex(t->mu);
    wake(t);
}

static const char *base_name(const char *path)
{
    const char *b = path;
    for (const char *p = path; *p; p++)
        if (*p == '/' || *p == '\\') b = p + 1;
    return b;
}

static void run_one(transcriber *t, const tr_item *it, const char *model, const char *lang,
                    const char *vad, int threads, float unsure_p, tr_result *r)
{
    Uint64 start = SDL_GetTicks();
    memset(r, 0, sizeof *r);
    r->note_id = it->note_id;
    r->status = SPEECH_FAILED;
    if (!model[0]) {
        snprintf(r->msg, sizeof r->msg, "no speech model installed");
        return;
    }
    if (!t->m || strcmp(t->m_path, model) || !speech_model_current(t->m)) {   /* or the GPU setting changed */
        speech_free(t->m);
        t->m = NULL;
        t->m_path[0] = 0;
        t->m = speech_load(model, r->msg, sizeof r->msg);
        if (!t->m) return;
        snprintf(t->m_path, sizeof t->m_path, "%s", model);
    }
    SDL_LockMutex(t->mu);
    snprintf(t->run_device, sizeof t->run_device, "%s", speech_model_device(t->m));     /* where it is now */
    t->gen++;
    SDL_UnlockMutex(t->mu);
    if (aborted(t)) {
        r->status = SPEECH_CANCELLED;
        return;
    }
    start = SDL_GetTicks();             /* the note's own time, without loading the model */
    float *pcm = NULL;
    int64_t n = 0;
    int rc = resample_wav_16k(it->path, it->a, it->b, &pcm, &n, aborted, t);
    if (rc == RS_CANCELLED) {
        r->status = SPEECH_CANCELLED;
        return;
    }
    if (rc != TC_OK) {
        snprintf(r->msg, sizeof r->msg, "cannot read %.300s: %s", base_name(it->path), tc_strerror(rc));
        return;
    }
    speech_cb cb = { on_progress, on_segment, aborted, t, unsure_p, on_restart, on_working };
    speech_seg *segs = NULL;
    size_t ns = 0;
    r->status = speech_run(t->m, pcm, n, lang, vad[0] ? vad : NULL, threads, &cb, &segs, &ns,
                           r->lang, sizeof r->lang, r->msg, sizeof r->msg);
    free(pcm);
    r->audio_s = (double)n / SPEECH_RATE;
    if (r->status == SPEECH_OK && ns) {
        r->segs = malloc(ns * sizeof *r->segs);
        if (!r->segs) {
            speech_segs_free(segs, ns);
            r->status = SPEECH_FAILED;
            snprintf(r->msg, sizeof r->msg, "out of memory");
            return;
        }
        for (size_t i = 0; i < ns; i++) {
            r->segs[i].t0_ms = segs[i].t0_ms;
            r->segs[i].t1_ms = segs[i].t1_ms;
            r->segs[i].text = segs[i].text;              /* ownership moves */
            r->segs[i].unsure = segs[i].unsure;
        }
        r->n = ns;
        free(segs);
    } else {
        speech_segs_free(segs, ns);
    }
    snprintf(r->model, sizeof r->model, "%s", speech_model_file(t->m));
    snprintf(r->device, sizeof r->device, "%s", speech_model_device(t->m));
    r->took_s = (double)(SDL_GetTicks() - start) / 1000.0;
    SDL_LockMutex(t->mu);
    r->worked = t->run_worked;
    SDL_UnlockMutex(t->mu);
}

/* mu held */
static void push_done(transcriber *t, tr_result *r)
{
    if (t->ndone == t->done_cap) {
        size_t nc = t->done_cap ? t->done_cap * 2 : 8;
        tr_result *nv = realloc(t->done, nc * sizeof *nv);
        if (!nv) {
            tr_result_free(r);
            return;
        }
        t->done = nv;
        t->done_cap = nc;
    }
    t->done[t->ndone++] = *r;
}

static int SDLCALL worker(void *ud)
{
    transcriber *t = ud;
    /* low, as live text: a long batch keeps its cores, but the window, the player and the recorder
     * come first (whisper's threads, made from this one, start low too where the system passes it on) */
    SDL_SetCurrentThreadPriority(SDL_THREAD_PRIORITY_LOW);
    Uint64 idle_since = SDL_GetTicks();
    SDL_LockMutex(t->mu);
    while (!t->quit) {
        if (!t->qn || t->demo || t->hold) {
            if (t->m) {
                Uint64 now = SDL_GetTicks();
                if (now - idle_since >= TR_IDLE_MS) {
                    /* nothing to do for a while: give the memory back */
                    speech_model *m = t->m;
                    t->m = NULL;
                    t->m_path[0] = 0;
                    SDL_UnlockMutex(t->mu);
                    speech_free(m);
                    SDL_LockMutex(t->mu);
                    continue;
                }
                SDL_WaitConditionTimeout(t->cv, t->mu, (Sint32)(TR_IDLE_MS - (now - idle_since)));
            } else {
                SDL_WaitCondition(t->cv, t->mu);
            }
            continue;
        }
        tr_item it = t->q[0];
        memmove(t->q, t->q + 1, (t->qn - 1) * sizeof *t->q);
        t->qn--;
        t->run_id = it.note_id;
        t->run_audio_s = it.audio_s;
        t->run_cancelled = 0;
        t->pct = 0;
        clear_live(t);
        SDL_SetAtomicInt(&t->abort, 0);
        t->gen++;
        char model[1100], lang[16], vad[1100];
        memcpy(model, t->model_path, sizeof model);
        /* its model, and where it runs (the one loaded, or where a load would put it) */
        snprintf(t->run_model, sizeof t->run_model, "%.95s", base_name(model));
        if (t->m && !strcmp(t->m_path, model) && speech_model_current(t->m))
            snprintf(t->run_device, sizeof t->run_device, "%s", speech_model_device(t->m));
        else speech_gpu_device_for(t->run_model, t->run_device, sizeof t->run_device);
        t->run_worked = 0;
        t->run_since = SDL_GetTicks();
        memcpy(lang, t->lang, sizeof lang);
        memcpy(vad, t->vad, sizeof vad);
        int threads = t->threads;
        float unsure_p = t->unsure_p;
        SDL_UnlockMutex(t->mu);
        wake(t);

        tr_result r;
        run_one(t, &it, model, lang, vad, threads, unsure_p, &r);

        SDL_LockMutex(t->mu);
        if (t->run_cancelled && r.status != SPEECH_CANCELLED) {
            tr_result_free(&r);                 /* finished just as it was cancelled */
            r.status = SPEECH_CANCELLED;
        }
        push_done(t, &r);
        if (!t->run_cancelled) t->batch_done++;
        t->run_id = 0;
        t->run_cancelled = 0;
        clear_live(t);
        t->gen++;
        idle_since = SDL_GetTicks();
        SDL_UnlockMutex(t->mu);
        wake(t);
        SDL_LockMutex(t->mu);
    }
    t->exited = 1;
    SDL_BroadcastCondition(t->exit_cv);
    SDL_UnlockMutex(t->mu);
    return 0;
}

/* ---- main thread ---- */

transcriber *tr_create(Uint32 wake_event)
{
    transcriber *t = calloc(1, sizeof *t);
    if (!t) return NULL;
    t->wake = wake_event;
    t->threads = speech_threads();
    t->unsure_p = SPEECH_UNSURE_P;
    snprintf(t->lang, sizeof t->lang, "auto");
    t->mu = SDL_CreateMutex();
    t->cv = SDL_CreateCondition();
    t->exit_cv = SDL_CreateCondition();
    if (t->mu && t->cv && t->exit_cv) t->th = SDL_CreateThread(worker, "transcribe", t);
    if (!t->th) {
        SDL_DestroyCondition(t->exit_cv);
        SDL_DestroyCondition(t->cv);
        SDL_DestroyMutex(t->mu);
        free(t);
        return NULL;
    }
    return t;
}

int tr_destroy_wait(transcriber *t, int ms)
{
    if (!t) return 1;
    SDL_LockMutex(t->mu);
    t->quit = 1;
    SDL_SetAtomicInt(&t->abort, 1);
    SDL_SignalCondition(t->cv);
    Uint64 end = ms >= 0 ? SDL_GetTicks() + (Uint64)ms : 0;
    while (!t->exited) {
        if (ms < 0) {
            SDL_WaitCondition(t->exit_cv, t->mu);
            continue;
        }
        Uint64 now = SDL_GetTicks();
        if (now >= end) break;
        SDL_WaitConditionTimeout(t->exit_cv, t->mu, (Sint32)(end - now));
    }
    int done = t->exited;
    SDL_UnlockMutex(t->mu);
    if (!done) {
        /* still inside a whisper step: leave it be, the process is ending */
        SDL_DetachThread(t->th);
        return 0;
    }
    SDL_WaitThread(t->th, NULL);
    speech_free(t->m);
    for (size_t i = 0; i < t->ndone; i++) tr_result_free(&t->done[i]);
    free(t->done);
    clear_live(t);
    free(t->live);
    free(t->q);
    SDL_DestroyCondition(t->exit_cv);
    SDL_DestroyCondition(t->cv);
    SDL_DestroyMutex(t->mu);
    free(t);
    return 1;
}

void tr_destroy(transcriber *t) { tr_destroy_wait(t, -1); }

void tr_set_model(transcriber *t, const char *path)
{
    SDL_LockMutex(t->mu);
    snprintf(t->model_path, sizeof t->model_path, "%s", path ? path : "");
    SDL_UnlockMutex(t->mu);
}

void tr_set_language(transcriber *t, const char *code)
{
    SDL_LockMutex(t->mu);
    snprintf(t->lang, sizeof t->lang, "%s", code && code[0] ? code : "auto");
    SDL_UnlockMutex(t->mu);
}

void tr_set_vad(transcriber *t, const char *path)
{
    SDL_LockMutex(t->mu);
    snprintf(t->vad, sizeof t->vad, "%s", path ? path : "");
    SDL_UnlockMutex(t->mu);
}

int tr_threads(transcriber *t)
{
    SDL_LockMutex(t->mu);
    int n = t->threads;
    SDL_UnlockMutex(t->mu);
    return n;
}

void tr_set_threads(transcriber *t, int n)
{
    SDL_LockMutex(t->mu);
    t->threads = n > 0 ? n : speech_threads();
    SDL_UnlockMutex(t->mu);
}

void tr_set_unsure(transcriber *t, float p)
{
    SDL_LockMutex(t->mu);
    t->unsure_p = p > 0 && p < 1 ? p : SPEECH_UNSURE_P;
    SDL_UnlockMutex(t->mu);
}

float tr_unsure(transcriber *t)
{
    SDL_LockMutex(t->mu);
    float p = t->unsure_p;
    SDL_UnlockMutex(t->mu);
    return p;
}

/* mu held */
static long find_queued(const transcriber *t, int64_t id)
{
    for (size_t i = 0; i < t->qn; i++)
        if (t->q[i].note_id == id) return (long)i;
    return -1;
}

int tr_queue(transcriber *t, const tr_item *it)
{
    int rc = -1;
    SDL_LockMutex(t->mu);
    if (it->note_id && (t->run_id != it->note_id || t->run_cancelled) && find_queued(t, it->note_id) < 0) {
        if (t->qn == t->qcap) {
            size_t nc = t->qcap ? t->qcap * 2 : 16;
            tr_item *nv = realloc(t->q, nc * sizeof *nv);
            if (nv) {
                t->q = nv;
                t->qcap = nc;
            }
        }
        if (t->qn < t->qcap) {
            if ((!t->run_id || t->run_cancelled) && !t->qn) t->batch_total = t->batch_done = 0;
            t->q[t->qn++] = *it;
            t->batch_total++;
            t->gen++;
            SDL_SignalCondition(t->cv);
            rc = 0;
        }
    }
    SDL_UnlockMutex(t->mu);
    return rc;
}

/* mu held. The note is gone for the caller at once; whisper stops at its next
 * check (the end of an encoder or decoder step) and its result is dropped. */
static void cancel_running(transcriber *t)
{
    SDL_SetAtomicInt(&t->abort, 1);
    t->run_cancelled = 1;
    t->batch_total--;
    clear_live(t);
    if (t->demo) {
        t->run_id = 0;
        t->run_cancelled = 0;
    }
}

int tr_cancel(transcriber *t, int64_t note_id)
{
    int found = 0;
    SDL_LockMutex(t->mu);
    long i = find_queued(t, note_id);
    if (i >= 0) {
        memmove(t->q + i, t->q + i + 1, (t->qn - (size_t)i - 1) * sizeof *t->q);
        t->qn--;
        t->batch_total--;
        found = 1;
    } else if (note_id && t->run_id == note_id && !t->run_cancelled) {
        cancel_running(t);
        found = 1;
    }
    /* finished but not collected: dropped too (the note is about to go, and its id may be the
     * next note's) */
    for (size_t k = 0; note_id && k < t->ndone; k++)
        if (t->done[k].note_id == note_id && t->done[k].status != SPEECH_CANCELLED) {
            tr_result_free(&t->done[k]);
            t->done[k].status = SPEECH_CANCELLED;
        }
    if (found) t->gen++;
    SDL_UnlockMutex(t->mu);
    return found;
}

void tr_cancel_all(transcriber *t)
{
    SDL_LockMutex(t->mu);
    t->batch_total -= (int)t->qn;
    t->qn = 0;
    if (t->run_id && !t->run_cancelled) cancel_running(t);
    t->gen++;
    SDL_UnlockMutex(t->mu);
}

int tr_run(transcriber *t, tr_run_info *out)
{
    memset(out, 0, sizeof *out);
    SDL_LockMutex(t->mu);
    int running = t->run_id != 0 && !t->run_cancelled;
    if (running) {
        out->note_id = t->run_id;
        snprintf(out->model, sizeof out->model, "%s", t->run_model);
        snprintf(out->device, sizeof out->device, "%s", t->run_device);
        out->worked = t->run_worked;
        out->since = t->run_since;
    }
    SDL_UnlockMutex(t->mu);
    return running;
}

tr_state tr_note_state(transcriber *t, int64_t note_id, int *percent)
{
    tr_state st = TR_NONE;
    SDL_LockMutex(t->mu);
    if (note_id && t->run_id == note_id && !t->run_cancelled) {
        st = TR_RUNNING;
        if (percent) *percent = t->pct;
    } else if (find_queued(t, note_id) >= 0) {
        st = TR_QUEUED;
    }
    SDL_UnlockMutex(t->mu);
    return st;
}

int tr_busy(transcriber *t, int *index, int *total, int *percent)
{
    SDL_LockMutex(t->mu);
    int running = t->run_id && !t->run_cancelled;
    int busy = running || t->qn;
    int tot = t->batch_total < 1 ? 1 : t->batch_total;
    int idx = t->batch_done + 1 > tot ? tot : t->batch_done + 1;
    if (index) *index = idx;
    if (total) *total = tot;
    if (percent) *percent = running ? t->pct : 0;
    SDL_UnlockMutex(t->mu);
    return busy;
}

double tr_remaining_s(transcriber *t)
{
    SDL_LockMutex(t->mu);
    double left = 0;
    if (t->run_id && !t->run_cancelled) left += t->run_audio_s * (100 - t->pct) / 100.0;
    for (size_t i = 0; i < t->qn; i++) left += t->q[i].audio_s;
    SDL_UnlockMutex(t->mu);
    return left;
}

unsigned tr_gen(transcriber *t)
{
    SDL_LockMutex(t->mu);
    unsigned g = t->gen;
    SDL_UnlockMutex(t->mu);
    return g;
}

int tr_live(transcriber *t, int64_t note_id, lib_segment **out, size_t *n)
{
    *out = NULL;
    *n = 0;
    SDL_LockMutex(t->mu);
    int running = note_id && t->run_id == note_id && !t->run_cancelled;
    if (running && t->nlive) {
        lib_segment *v = malloc(t->nlive * sizeof *v);
        size_t k = 0;
        for (; v && k < t->nlive; k++) {
            v[k] = t->live[k];
            v[k].unsure = NULL;
            v[k].text = dupstr(t->live[k].text);
            if (!v[k].text) break;
        }
        if (v && k == t->nlive) {
            *out = v;
            *n = k;
        } else if (v) {
            lib_transcript_free(v, k);
        }
    }
    SDL_UnlockMutex(t->mu);
    return running;
}

int tr_poll(transcriber *t, tr_result *out)
{
    SDL_LockMutex(t->mu);
    int got = t->ndone > 0;
    if (got) {
        *out = t->done[0];
        memmove(t->done, t->done + 1, (t->ndone - 1) * sizeof *t->done);
        t->ndone--;
    }
    SDL_UnlockMutex(t->mu);
    return got;
}

void tr_result_free(tr_result *r)
{
    if (!r) return;
    lib_transcript_free(r->segs, r->n);
    r->segs = NULL;
    r->n = 0;
}

/* ---- finding a model ---- */

static int ends_with(const char *s, const char *tail)
{
    size_t a = strlen(s), b = strlen(tail);
    return a >= b && !strcmp(s + a - b, tail);
}

/* Size class of a model name: 1 tiny, 2 base, 3 small, 4 medium, 5 large-v3-turbo,
 * 6 other large ones, 0 unknown. */
static int size_class(const char *name)
{
    if (strstr(name, "tiny")) return 1;
    if (strstr(name, "base")) return 2;
    if (strstr(name, "small")) return 3;
    if (strstr(name, "medium")) return 4;
    if (strstr(name, "large-v3-turbo") || strstr(name, "turbo")) return 5;
    if (strstr(name, "large")) return 6;
    return 0;
}

int tr_model_rank(const char *name)
{
    if (strncmp(name, "ggml-", 5) || !ends_with(name, ".bin")) return -1;
    if (strstr(name, "silero") || strstr(name, "vad") || strstr(name, "for-tests")) return -1;
    /* small > medium > large-v3-turbo > other large > base > tiny: good text at a
     * speed slow computers manage; the large ones run below real time there */
    static const int by_class[7] = { 0, 1, 2, 6, 5, 4, 3 };
    int r = by_class[size_class(name)];
    /* English-only models after the multilingual ones of the same size */
    return r * 2 + !strstr(name, ".en");
}

int tr_model_small(const char *name)
{
    int c = name ? size_class(name) : 0;
    return c >= 1 && c <= 3;
}
static int file_exists(const char *path)
{
    SDL_PathInfo info;
    return path && path[0] && SDL_GetPathInfo(path, &info) && info.type == SDL_PATHTYPE_FILE;
}

static int model_cmp(const void *x, const void *y)
{
    const tr_model *a = x, *b = y;
    if (a->rank != b->rank) return b->rank - a->rank;
    if (a->dir != b->dir) return a->dir - b->dir;           /* earlier directories first */
    size_t la = strlen(a->name), lb = strlen(b->name);
    if (la != lb) return la < lb ? -1 : 1;                   /* unquantized before quantized */
    return strcmp(a->name, b->name);
}

int tr_list_models(const char *const *dirs, tr_model **out, int *n)
{
    *out = NULL;
    *n = 0;
    tr_model *v = NULL;
    int nv = 0, cap = 0;
    for (int d = 0; dirs && dirs[d]; d++) {
        if (!dirs[d][0]) continue;
        int count = 0;
        char **names = SDL_GlobDirectory(dirs[d], "ggml-*.bin", 0, &count);
        for (int i = 0; names && i < count; i++) {
            int r = tr_model_rank(names[i]);
            if (r < 0) continue;
            tr_model m;
            memset(&m, 0, sizeof m);
            snprintf(m.path, sizeof m.path, "%s/%s", dirs[d], names[i]);
            SDL_PathInfo info;
            if (!SDL_GetPathInfo(m.path, &info) || info.type != SDL_PATHTYPE_FILE) continue;
            snprintf(m.name, sizeof m.name, "%s", names[i]);
            m.size = (int64_t)info.size;
            m.rank = r;
            m.dir = d;
            int dup = 0;                    /* the same directory listed twice */
            for (int k = 0; k < nv && !dup; k++) dup = !strcmp(v[k].path, m.path);
            if (dup) continue;
            if (nv == cap) {
                int nc = cap ? cap * 2 : 8;
                tr_model *nvp = realloc(v, (size_t)nc * sizeof *v);
                if (!nvp) break;
                v = nvp;
                cap = nc;
            }
            v[nv++] = m;
        }
        SDL_free(names);
    }
    if (nv > 1) qsort(v, (size_t)nv, sizeof *v, model_cmp);
    *out = v;
    *n = nv;
    return nv;
}

int tr_find_model(const char *explicit_path, const char *preferred, const char *const *dirs,
                  char *out, size_t cap)
{
    if (explicit_path && explicit_path[0]) {
        snprintf(out, cap, "%s", explicit_path);
        return 1;
    }
    if (file_exists(preferred)) {
        snprintf(out, cap, "%s", preferred);
        return 1;
    }
    tr_model *v;
    int n;
    tr_list_models(dirs, &v, &n);
    if (n) snprintf(out, cap, "%s", v[0].path);
    else out[0] = 0;
    free(v);
    return n > 0;
}

void tr_hold(transcriber *t, int on)
{
    SDL_LockMutex(t->mu);
    t->hold = on;
    SDL_SignalCondition(t->cv);
    SDL_UnlockMutex(t->mu);
}

/* ---- screenshots ---- */

void tr_demo_state(transcriber *t, int64_t note_id, int percent, const lib_segment *live, size_t n_live,
                   const int64_t *queued, size_t n_queued, int done_before)
{
    SDL_LockMutex(t->mu);
    t->demo = 1;
    t->run_id = note_id;
    t->pct = percent;
    clear_live(t);
    for (size_t i = 0; i < n_live; i++) append_live(t, live[i].t0_ms, live[i].t1_ms, live[i].text);
    t->qn = 0;
    for (size_t i = 0; i < n_queued; i++) {
        if (t->qn == t->qcap) {
            size_t nc = t->qcap ? t->qcap * 2 : 16;
            tr_item *nv = realloc(t->q, nc * sizeof *nv);
            if (!nv) break;
            t->q = nv;
            t->qcap = nc;
        }
        memset(&t->q[t->qn], 0, sizeof *t->q);
        t->q[t->qn++].note_id = queued[i];
    }
    t->batch_done = done_before;
    t->batch_total = done_before + 1 + (int)t->qn;
    snprintf(t->run_model, sizeof t->run_model, "%.95s", base_name(t->model_path));
    snprintf(t->run_device, sizeof t->run_device, "CPU");
    t->run_worked = percent > 0;
    t->run_since = SDL_GetTicks();
    t->gen++;
    SDL_UnlockMutex(t->mu);
}

void tr_demo_device(transcriber *t, const char *model, const char *device, int worked)
{
    SDL_LockMutex(t->mu);
    if (model) snprintf(t->run_model, sizeof t->run_model, "%s", model);
    snprintf(t->run_device, sizeof t->run_device, "%s", device ? device : "CPU");
    t->run_worked = worked;
    t->gen++;
    SDL_UnlockMutex(t->mu);
}
