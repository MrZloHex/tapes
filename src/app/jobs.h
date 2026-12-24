/* A pool of background worker threads with a queue of jobs. run() executes on a
 * worker; done() runs later on the main thread from jobs_poll(), in the order the
 * jobs finished (with more than one thread that is not always the order they were
 * submitted in). Jobs of the same lane (JOB_LANE_*) run one at a time, in the order
 * they were submitted; jobs without a lane run side by side. At shutdown, jobs that
 * never ran get done(NULL, data) so they can free their data. */
#ifndef APP_JOBS_H
#define APP_JOBS_H

#include <SDL3/SDL.h>

typedef struct jobs jobs;
typedef void (*job_run_fn)(void *data);
typedef void (*job_done_fn)(void *ctx, void *data);   /* ctx NULL: dropped */

#define JOBS_MAX 16                     /* threads at most */

/* Lanes (1..30): what must not run side by side. */
enum {
    JOB_LANE_FREE = 0,                  /* any time, beside anything */
    JOB_LANE_LIBRARY = 1,               /* writes into the library's folder or reads all of it: import,
                                         * save, backup, check, its size */
};
#define JOB_URGENT 0x100                /* or'ed into the lane: ahead of the queued jobs (what the user waits for) */

/* wake_event: SDL event type pushed when a job finishes (0 = none). threads: 1..JOBS_MAX. */
jobs *jobs_create(Uint32 wake_event, int threads);
/* Waits for the running jobs, drops the queued ones. */
void jobs_destroy(jobs *j);
int jobs_threads(const jobs *j);        /* 1 for NULL */
/* Urgent jobs queued or running: background work can hold back while there are. */
int jobs_urgent(jobs *j);
/* A job of the lane (1..30) queued or running: its result is not in yet. */
int jobs_lane_busy(jobs *j, int lane);
/* Returns 0 if the job could not be queued (done(NULL, data) was called). */
int jobs_submit(jobs *j, job_run_fn run, job_done_fn done, void *data);
int jobs_submit_lane(jobs *j, int lane, job_run_fn run, job_done_fn done, void *data);
/* Main thread: calls done(ctx, data) for finished jobs. Returns jobs still pending. */
int jobs_poll(jobs *j, void *ctx);

/* From a job's run() (or any thread): fn(ctx, i) for i in 0..n-1, on this thread and on the
 * workers that are free, and returns when all are done. Items are taken in order; a free
 * worker helps until an urgent job waits for a thread. With j NULL or one thread: all on this one. */
void jobs_parallel(jobs *j, int n, void (*fn)(void *ctx, int i), void *ctx);

#endif
