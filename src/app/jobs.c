#include "jobs.h"

#include <stdlib.h>

typedef struct job {
    job_run_fn run;
    job_done_fn done;
    void *data;
    int lane;                           /* 0, or 1..30 */
    int urgent;
    int helper;                         /* a worker's help with jobs_parallel: no done(), not pending */
    struct job *next;
} job;

typedef struct {
    job *head, *tail;
} queue;

struct jobs {
    SDL_Thread *thread[JOBS_MAX];
    int nthreads;
    SDL_Mutex *mu;
    SDL_Condition *cv;                  /* a job to run, or quit */
    SDL_Condition *pcv;                 /* an item of jobs_parallel done */
    SDL_AtomicInt quit;
    queue urgent, todo;                 /* queued: the urgent ones first */
    SDL_AtomicInt n_urgent;             /* urgent jobs queued or running */
    SDL_AtomicInt n_waiting;            /* urgent jobs queued */
    job *finished;                      /* ran, waiting for done(), newest first */
    int pending;                        /* queued + running + finished (helpers not counted) */
    Uint32 lanes;                       /* bit k: a job of lane k is running */
    Uint32 wake;
    /* a few nodes kept aside: a job is still queued when memory runs out, so its
     * done() runs as usual (callers set "busy" state before submitting) */
    job reserve[16];
    int reserve_used[16];
};

/* A node from the heap or, failing that, the reserve (under mu). */
static job *node_new(jobs *j)
{
    job *jb = malloc(sizeof *jb);
    if (jb) return jb;
    for (int i = 0; i < 16; i++)
        if (!j->reserve_used[i]) { j->reserve_used[i] = 1; return &j->reserve[i]; }
    return NULL;
}

static void node_free(jobs *j, job *jb)
{
    if (jb >= j->reserve && jb < j->reserve + 16) j->reserve_used[jb - j->reserve] = 0;
    else free(jb);
}

static void q_push(queue *q, job *jb)
{
    jb->next = NULL;
    if (q->tail) q->tail->next = jb;
    else q->head = jb;
    q->tail = jb;
}

static void q_push_front(queue *q, job *jb)
{
    jb->next = q->head;
    q->head = jb;
    if (!q->tail) q->tail = jb;
}

/* The first job of q whose lane is free, taken out of q (under mu): a lane's jobs keep their order. */
static job *q_take(jobs *j, queue *q)
{
    for (job *prev = NULL, *jb = q->head; jb; prev = jb, jb = jb->next) {
        Uint32 bit = jb->lane ? 1u << jb->lane : 0;
        if (bit & j->lanes) continue;           /* its lane's earlier job still runs */
        if (prev) prev->next = jb->next;
        else q->head = jb->next;
        if (q->tail == jb) q->tail = prev;
        jb->next = NULL;
        j->lanes |= bit;
        return jb;
    }
    return NULL;
}

static job *take(jobs *j)
{
    job *jb = q_take(j, &j->urgent);
    if (jb) {
        SDL_AddAtomicInt(&j->n_waiting, -1);
        return jb;
    }
    return q_take(j, &j->todo);
}

static int SDLCALL worker(void *ud)
{
    jobs *j = ud;
    SDL_LockMutex(j->mu);
    for (;;) {
        job *jb = NULL;
        while (!SDL_GetAtomicInt(&j->quit) && !(jb = take(j))) SDL_WaitCondition(j->cv, j->mu);
        if (!jb) break;
        SDL_UnlockMutex(j->mu);

        jb->run(jb->data);
        if (jb->urgent) SDL_AddAtomicInt(&j->n_urgent, -1);

        SDL_LockMutex(j->mu);
        if (jb->lane) {
            j->lanes &= ~(1u << jb->lane);
            SDL_BroadcastCondition(j->cv);      /* the lane's next job may wait for it */
        }
        if (jb->helper) {
            node_free(j, jb);
            continue;
        }
        jb->next = j->finished;
        j->finished = jb;
        if (j->wake) {
            SDL_Event ev;
            SDL_zero(ev);
            ev.type = j->wake;
            SDL_PushEvent(&ev);
        }
    }
    SDL_UnlockMutex(j->mu);
    return 0;
}

jobs *jobs_create(Uint32 wake_event, int threads)
{
    jobs *j = calloc(1, sizeof *j);
    if (!j) return NULL;
    j->wake = wake_event;
    j->mu = SDL_CreateMutex();
    j->cv = SDL_CreateCondition();
    j->pcv = SDL_CreateCondition();
    if (threads < 1) threads = 1;
    if (threads > JOBS_MAX) threads = JOBS_MAX;
    if (j->mu && j->cv && j->pcv)
        for (int i = 0; i < threads; i++) {
            j->thread[i] = SDL_CreateThread(worker, "jobs", j);
            if (!j->thread[i]) break;
            j->nthreads++;
        }
    if (!j->nthreads) {
        SDL_DestroyCondition(j->pcv);
        SDL_DestroyCondition(j->cv);
        SDL_DestroyMutex(j->mu);
        free(j);
        return NULL;
    }
    return j;
}

static void drop_list(jobs *j, job *jb)
{
    while (jb) {
        job *next = jb->next;
        jb->done(NULL, jb->data);
        node_free(j, jb);
        jb = next;
    }
}

void jobs_destroy(jobs *j)
{
    if (!j) return;
    SDL_LockMutex(j->mu);
    SDL_SetAtomicInt(&j->quit, 1);
    SDL_BroadcastCondition(j->cv);
    SDL_UnlockMutex(j->mu);
    for (int i = 0; i < j->nthreads; i++) SDL_WaitThread(j->thread[i], NULL);
    drop_list(j, j->urgent.head);
    drop_list(j, j->todo.head);
    drop_list(j, j->finished);
    SDL_DestroyCondition(j->pcv);
    SDL_DestroyCondition(j->cv);
    SDL_DestroyMutex(j->mu);
    free(j);
}

int jobs_threads(const jobs *j) { return j ? j->nthreads : 1; }

int jobs_urgent(jobs *j) { return j ? SDL_GetAtomicInt(&j->n_urgent) : 0; }

int jobs_lane_busy(jobs *j, int lane)
{
    if (!j || lane <= 0 || lane > 30) return 0;
    SDL_LockMutex(j->mu);
    int busy = (j->lanes & (1u << lane)) != 0;
    for (int qi = 0; qi < 2 && !busy; qi++)
        for (const job *jb = (qi ? &j->todo : &j->urgent)->head; jb && !busy; jb = jb->next)
            busy = jb->lane == lane && !jb->helper;
    SDL_UnlockMutex(j->mu);
    return busy;
}

int jobs_submit_lane(jobs *j, int lane, job_run_fn run, job_done_fn done, void *data)
{
    if (!j) { done(NULL, data); return 0; }
    int urgent = (lane & JOB_URGENT) != 0;
    lane &= 0xFF;
    if (lane < 0 || lane > 30) lane = 0;
    SDL_LockMutex(j->mu);
    job *jb = node_new(j);
    if (!jb) {
        SDL_UnlockMutex(j->mu);
        done(NULL, data);
        return 0;
    }
    *jb = (job){ run, done, data, lane, urgent, 0, NULL };
    if (urgent) {
        q_push(&j->urgent, jb);
        SDL_AddAtomicInt(&j->n_urgent, 1);
        SDL_AddAtomicInt(&j->n_waiting, 1);
    } else {
        q_push(&j->todo, jb);
    }
    j->pending++;
    SDL_SignalCondition(j->cv);
    SDL_UnlockMutex(j->mu);
    return 1;
}

int jobs_submit(jobs *j, job_run_fn run, job_done_fn done, void *data)
{
    return jobs_submit_lane(j, JOB_LANE_FREE, run, done, data);
}

int jobs_poll(jobs *j, void *ctx)
{
    if (!j) return 0;
    SDL_LockMutex(j->mu);
    job *list = j->finished;
    j->finished = NULL;
    SDL_UnlockMutex(j->mu);
    int n = 0;
    /* the list is newest first; reverse it to finish in the order they ran to the end */
    job *rev = NULL;
    while (list) { job *next = list->next; list->next = rev; rev = list; list = next; }
    job *ran = NULL;
    while (rev) {
        job *next = rev->next;
        rev->done(ctx, rev->data);
        rev->next = ran;                /* freed below, under the lock the reserve needs */
        ran = rev;
        rev = next;
        n++;
    }
    SDL_LockMutex(j->mu);
    while (ran) { job *next = ran->next; node_free(j, ran); ran = next; }
    j->pending -= n;
    int left = j->pending;
    SDL_UnlockMutex(j->mu);
    return left;
}

/* ---- jobs_parallel ---- */

/* Its state is kept under the pool's mutex (an item is long next to taking the lock): what the
 * items wrote is seen by the caller through it. */
typedef struct {
    jobs *j;
    int n;
    void (*fn)(void *ctx, int i);
    void *ctx;
    int next;                           /* the next item to take */
    int finished;                       /* items done */
    int refs;                           /* the caller and the helpers queued or running */
} par;

static void par_release(par *p)
{
    SDL_LockMutex(p->j->mu);
    int last = --p->refs == 0;
    SDL_UnlockMutex(p->j->mu);
    if (last) free(p);
}

/* Takes and runs items until there are none; a helper (not the caller) stops too when an
 * urgent job waits for a thread, or the pool is closing. */
static void par_work(par *p, int helper)
{
    jobs *j = p->j;
    SDL_LockMutex(j->mu);
    while (p->next < p->n) {
        if (helper && (SDL_GetAtomicInt(&j->n_waiting) > 0 || SDL_GetAtomicInt(&j->quit))) break;
        int i = p->next++;
        SDL_UnlockMutex(j->mu);
        p->fn(p->ctx, i);
        SDL_LockMutex(j->mu);
        if (++p->finished == p->n) SDL_BroadcastCondition(j->pcv);
    }
    SDL_UnlockMutex(j->mu);
}

static void par_help(void *d)
{
    par *p = d;
    par_work(p, 1);
    par_release(p);
}

static void par_drop(void *ctx, void *d)
{
    (void)ctx;
    par_release(d);
}

void jobs_parallel(jobs *j, int n, void (*fn)(void *ctx, int i), void *ctx)
{
    if (n <= 0) return;
    int helpers = j ? j->nthreads - 1 : 0;
    if (helpers > n - 1) helpers = n - 1;
    par *p = helpers > 0 ? calloc(1, sizeof *p) : NULL;
    if (!p) {
        for (int i = 0; i < n; i++) fn(ctx, i);
        return;
    }
    p->j = j;
    p->n = n;
    p->fn = fn;
    p->ctx = ctx;
    p->refs = 1;
    SDL_LockMutex(j->mu);
    for (int h = 0; h < helpers; h++) {
        job *jb = malloc(sizeof *jb);  /* not the reserve: kept for the jobs that must get their done() */
        if (!jb) break;
        *jb = (job){ par_help, par_drop, p, 0, 0, 1, NULL };
        p->refs++;
        q_push_front(&j->todo, jb);     /* ahead of the queued jobs: this one has begun */
        SDL_SignalCondition(j->cv);
    }
    SDL_UnlockMutex(j->mu);
    par_work(p, 0);
    SDL_LockMutex(j->mu);
    while (p->finished < n) SDL_WaitCondition(j->pcv, j->mu);
    SDL_UnlockMutex(j->mu);
    par_release(p);
}
