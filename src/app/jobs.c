#include "jobs.h"

#include <stdlib.h>

typedef struct job {
    job_run_fn run;
    job_done_fn done;
    void *data;
    struct job *next;
} job;

struct jobs {
    SDL_Thread *thread;
    SDL_Mutex *mu;
    SDL_Condition *cv;
    int quit;
    job *todo, *todo_tail;      /* queued */
    job *finished;              /* ran, waiting for done() (any order is fine) */
    int pending;                /* queued + running + finished */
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

static int SDLCALL worker(void *ud)
{
    jobs *j = ud;
    SDL_LockMutex(j->mu);
    for (;;) {
        while (!j->quit && !j->todo) SDL_WaitCondition(j->cv, j->mu);
        if (j->quit) break;
        job *jb = j->todo;
        j->todo = jb->next;
        if (!j->todo) j->todo_tail = NULL;
        SDL_UnlockMutex(j->mu);

        jb->run(jb->data);

        SDL_LockMutex(j->mu);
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

jobs *jobs_create(Uint32 wake_event)
{
    jobs *j = calloc(1, sizeof *j);
    if (!j) return NULL;
    j->wake = wake_event;
    j->mu = SDL_CreateMutex();
    j->cv = SDL_CreateCondition();
    if (j->mu && j->cv) j->thread = SDL_CreateThread(worker, "jobs", j);
    if (!j->thread) {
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
    j->quit = 1;
    SDL_SignalCondition(j->cv);
    SDL_UnlockMutex(j->mu);
    SDL_WaitThread(j->thread, NULL);
    drop_list(j, j->todo);
    drop_list(j, j->finished);
    SDL_DestroyCondition(j->cv);
    SDL_DestroyMutex(j->mu);
    free(j);
}

int jobs_submit(jobs *j, job_run_fn run, job_done_fn done, void *data)
{
    if (!j) { done(NULL, data); return 0; }
    SDL_LockMutex(j->mu);
    job *jb = node_new(j);
    if (!jb) {
        SDL_UnlockMutex(j->mu);
        done(NULL, data);
        return 0;
    }
    *jb = (job){ run, done, data, NULL };
    if (j->todo_tail) j->todo_tail->next = jb; else j->todo = jb;
    j->todo_tail = jb;
    j->pending++;
    SDL_SignalCondition(j->cv);
    SDL_UnlockMutex(j->mu);
    return 1;
}

int jobs_poll(jobs *j, void *ctx)
{
    if (!j) return 0;
    SDL_LockMutex(j->mu);
    job *list = j->finished;
    j->finished = NULL;
    SDL_UnlockMutex(j->mu);
    int n = 0;
    /* the list is newest first; reverse it to finish in submission order */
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
