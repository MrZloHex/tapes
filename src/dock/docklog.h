/* What the dock thread keeps about its talk with the dock, for the Dock view: a log of
 * the commands and replies (and of Tapes' own events) in a fixed ring, the frequent
 * polls (PING, LEVEL?, STATE?) folded into one counted line each, and readings by time
 * (reply times per second, the dock's level per quarter second) over the last minutes.
 * Everything is fixed size: nothing grows however long the dock stays connected.
 *
 * No SDL, no threads, no clock of its own: the dock thread passes the times in and
 * keeps these under its lock; the UI reads them from the dock_get snapshot. */
#ifndef DOCK_DOCKLOG_H
#define DOCK_DOCKLOG_H

#define DOCK_LOG_N 64                   /* log lines kept */

enum { DL_EVENT, DL_CMD };

typedef struct {
    double wall;                        /* when: seconds since 1970, with the milliseconds */
    int kind;                           /* DL_EVENT (Tapes' own) or DL_CMD (a command and its reply) */
    int ok;                             /* DL_CMD: the dock gave the right answer */
    int ms;                             /* DL_CMD: the reply time, -1 none */
    char what[40];                      /* the command ("PLAY") or the event ("found the dock") */
    char text[96];                      /* the reply ("OK STATE PLAY REVIEW=0", "no reply"), or the event's detail */
} dock_log_line;

typedef struct {
    dock_log_line line[DOCK_LOG_N];
    long n;                             /* lines so far: the ring keeps the last DOCK_LOG_N */
} dock_log;

void dock_log_add(dock_log *l, double wall, int kind, int ok, int ms, const char *what, const char *text);
/* Lines kept, and line i of them (0 the oldest kept). */
int dock_log_count(const dock_log *l);
const dock_log_line *dock_log_at(const dock_log *l, int i);

/* A poll asked over and over, as one line: how often, how many answered, the reply times, the
 * last answer. */
typedef struct {
    double first, last;                 /* wall times of the first and the last */
    long count, answered;
    int min_ms, max_ms, last_ms;
    char last_text[96];
} dock_fold;
void dock_fold_add(dock_fold *f, double wall, int answered, int ms, const char *text);

/* Readings by time: n buckets of bucket_ms each (n <= DOCK_TR_MAX), the newest that of the time
 * last added. Each keeps the sum, the highest and the count of what fell in it. */
#define DOCK_TR_MAX 480
typedef struct {
    int n, bucket_ms;
    long long slot[DOCK_TR_MAX];        /* which bucket of time (ms / bucket_ms) it holds; -1 none */
    float sum[DOCK_TR_MAX], max[DOCK_TR_MAX];
    int cnt[DOCK_TR_MAX];
} dock_tring;
void dock_tring_init(dock_tring *t, int n, int bucket_ms);
void dock_tring_add(dock_tring *t, long long now_ms, float v);
/* The m buckets up to the one of now_ms, oldest first: their mean (mean 1) or highest value; NaN
 * where nothing fell. Returns how many have values. */
int dock_tring_get(const dock_tring *t, long long now_ms, int mean, float *out, int m);
/* Over the last m buckets up to now_ms: the mean of everything and the highest value (0 if none). */
int dock_tring_stats(const dock_tring *t, long long now_ms, int m, float *mean, float *max);

/* The wall clock now (seconds since 1970, with the milliseconds). */
double dock_wall_now(void);

#endif
