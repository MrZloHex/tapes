/* One background worker thread with a FIFO of jobs. run() executes on the worker;
 * done() runs later on the main thread from jobs_poll(). At shutdown, jobs that
 * never ran get done(NULL, data) so they can free their data. */
#ifndef APP_JOBS_H
#define APP_JOBS_H

#include <SDL3/SDL.h>

typedef struct jobs jobs;
typedef void (*job_run_fn)(void *data);
typedef void (*job_done_fn)(void *ctx, void *data);   /* ctx NULL: dropped */

/* wake_event: SDL event type pushed when a job finishes (0 = none). */
jobs *jobs_create(Uint32 wake_event);
/* Waits for the running job, drops the queued ones. */
void jobs_destroy(jobs *j);
/* Returns 0 if the job could not be queued (done(NULL, data) was called). */
int jobs_submit(jobs *j, job_run_fn run, job_done_fn done, void *data);
/* Main thread: calls done(ctx, data) for finished jobs. Returns jobs still pending. */
int jobs_poll(jobs *j, void *ctx);

#endif
