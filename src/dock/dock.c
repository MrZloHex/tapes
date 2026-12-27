#include "dock.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#include <windows.h>
#else
#include <errno.h>
#include <pthread.h>
#include <time.h>
#endif

/* ---------------------------------------------------------------- time, threads */

#if defined(_WIN32)
static long long mono_ms(void) { return (long long)GetTickCount64(); }
typedef struct { CRITICAL_SECTION cs; CONDITION_VARIABLE cv; HANDLE th; } sync_t;
static void sync_init(sync_t *s) { InitializeCriticalSection(&s->cs); InitializeConditionVariable(&s->cv); s->th = NULL; }
static void sync_free(sync_t *s) { DeleteCriticalSection(&s->cs); }
static void lock(sync_t *s) { EnterCriticalSection(&s->cs); }
static void unlock(sync_t *s) { LeaveCriticalSection(&s->cs); }
static void wake(sync_t *s) { WakeConditionVariable(&s->cv); }
static void wait_ms(sync_t *s, int ms) { SleepConditionVariableCS(&s->cv, &s->cs, (DWORD)(ms < 0 ? 0 : ms)); }
typedef struct { void (*fn)(void *); void *arg; } thread_arg;
static DWORD WINAPI thread_main(LPVOID p)
{
    thread_arg *t = p;
    void (*fn)(void *) = t->fn;
    void *arg = t->arg;
    free(t);
    fn(arg);
    return 0;
}
static int thread_start(sync_t *s, void (*fn)(void *), void *arg)
{
    thread_arg *t = malloc(sizeof *t);
    if (!t) return -1;
    t->fn = fn;
    t->arg = arg;
    s->th = CreateThread(NULL, 0, thread_main, t, 0, NULL);
    if (!s->th) {
        free(t);
        return -1;
    }
    return 0;
}
static void thread_join(sync_t *s) { WaitForSingleObject(s->th, INFINITE); CloseHandle(s->th); }
#else
static long long mono_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long long)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}
typedef struct { pthread_mutex_t m; pthread_cond_t c; pthread_t th; } sync_t;
static void sync_init(sync_t *s)
{
    pthread_mutex_init(&s->m, NULL);
#if defined(__APPLE__)
    pthread_cond_init(&s->c, NULL);                     /* waits below are relative there */
#else
    /* the wait runs on the monotonic clock: a wall clock that is set back must not stall the thread */
    pthread_condattr_t at;
    pthread_condattr_init(&at);
    pthread_condattr_setclock(&at, CLOCK_MONOTONIC);
    pthread_cond_init(&s->c, &at);
    pthread_condattr_destroy(&at);
#endif
}
static void sync_free(sync_t *s) { pthread_mutex_destroy(&s->m); pthread_cond_destroy(&s->c); }
static void lock(sync_t *s) { pthread_mutex_lock(&s->m); }
static void unlock(sync_t *s) { pthread_mutex_unlock(&s->m); }
static void wake(sync_t *s) { pthread_cond_signal(&s->c); }
static void wait_ms(sync_t *s, int ms)
{
    struct timespec t;
#if defined(__APPLE__)
    t.tv_sec = ms / 1000;
    t.tv_nsec = (long)(ms % 1000) * 1000000L;
    pthread_cond_timedwait_relative_np(&s->c, &s->m, &t);
    return;
#else
    clock_gettime(CLOCK_MONOTONIC, &t);
    t.tv_sec += ms / 1000;
    t.tv_nsec += (long)(ms % 1000) * 1000000L;
    if (t.tv_nsec >= 1000000000L) {
        t.tv_sec++;
        t.tv_nsec -= 1000000000L;
    }
    pthread_cond_timedwait(&s->c, &s->m, &t);
#endif
}
typedef struct { void (*fn)(void *); void *arg; } thread_arg;
static void *thread_main(void *p)
{
    thread_arg t = *(thread_arg *)p;
    free(p);
    t.fn(t.arg);
    return NULL;
}
static int thread_start(sync_t *s, void (*fn)(void *), void *arg)
{
    thread_arg *t = malloc(sizeof *t);
    if (!t) return -1;
    t->fn = fn;
    t->arg = arg;
    if (pthread_create(&s->th, NULL, thread_main, t) != 0) {
        free(t);
        return -1;
    }
    return 0;
}
static void thread_join(sync_t *s) { pthread_join(s->th, NULL); }
#endif

/* ---------------------------------------------------------------- the protocol */

const char *dock_pos_name(dock_pos p)
{
    return p == DOCK_POS_STOP ? "STOP" : p == DOCK_POS_PLAY ? "PLAY" : p == DOCK_POS_REC ? "REC" : "?";
}

static int word_eq(const char *s, const char *w)
{
    size_t n = strlen(w);
    return !strncmp(s, w, n) && (s[n] == 0 || isspace((unsigned char)s[n]));
}

static const char *skip_ws(const char *s)
{
    while (*s && isspace((unsigned char)*s)) s++;
    return s;
}

int dock_parse_reply(const char *line, dock_reply *r)
{
    memset(r, 0, sizeof *r);
    r->state = DOCK_POS_UNKNOWN;
    line = skip_ws(line);
    const char *rest;
    if (word_eq(line, "OK")) {
        r->ok = 1;
        rest = skip_ws(line + 2);
    } else if (word_eq(line, "ERR")) {
        r->ok = 0;
        rest = skip_ws(line + 3);
    } else {
        return -1;
    }
    snprintf(r->text, sizeof r->text, "%s", rest);
    if (!r->ok) return 0;
    if (word_eq(rest, "TAPES-DOCK")) {
        r->is_dock = 1;
        snprintf(r->version, sizeof r->version, "%s", skip_ws(rest + 10));
        char *sp = strpbrk(r->version, " \t");
        if (sp) *sp = 0;
    } else if (word_eq(rest, "STATE")) {
        const char *p = skip_ws(rest + 5);
        r->state = word_eq(p, "STOP") ? DOCK_POS_STOP : word_eq(p, "PLAY") ? DOCK_POS_PLAY
                 : word_eq(p, "REC") ? DOCK_POS_REC : DOCK_POS_UNKNOWN;
        const char *rv = strstr(p, "REVIEW=");
        if (rv) {
            r->has_review = 1;
            r->review = rv[7] == '1';
        }
    } else if (word_eq(rest, "REVIEW")) {
        const char *p = skip_ws(rest + 6);
        r->has_review = 1;
        if (word_eq(p, "OFF")) r->review = 0;
        else {
            r->review = 1;
            if (isdigit((unsigned char)*p)) r->review_ms = atoi(p);
        }
    } else if (word_eq(rest, "LEVEL")) {
        const char *p = skip_ws(rest + 5);
        char *end;
        double v = strtod(p, &end);
        if (end != p) {
            r->has_level = 1;
            r->level_db = (float)v;
        }
    }
    return 0;
}

void dock_command_line(dock_cmd c, int arg, char *out, size_t cap)
{
    switch (c) {
    case DOCK_CMD_STOP: snprintf(out, cap, "STOP"); break;
    case DOCK_CMD_PLAY: snprintf(out, cap, "PLAY"); break;
    case DOCK_CMD_REC: snprintf(out, cap, "REC"); break;
    case DOCK_CMD_REVIEW_ON: snprintf(out, cap, "REVIEW ON"); break;
    case DOCK_CMD_REVIEW_OFF: snprintf(out, cap, "REVIEW OFF"); break;
    case DOCK_CMD_REVIEW_MS:
        if (arg < 1) arg = 1;
        if (arg > 60000) arg = 60000;
        snprintf(out, cap, "REVIEW %d", arg);
        break;
    default: if (cap) out[0] = 0; break;
    }
}

int dock_rec_press(dock_rec_guard *g, long long now_ms)
{
    if (g->armed_until > now_ms) {
        g->armed_until = 0;
        return 1;
    }
    g->armed_until = now_ms + DOCK_REC_CONFIRM_MS;
    return 0;
}

int dock_rec_armed(const dock_rec_guard *g, long long now_ms) { return g->armed_until > now_ms; }
void dock_rec_disarm(dock_rec_guard *g) { g->armed_until = 0; }

int dock_rewind_ms(int counter)
{
    if (counter <= DOCK_REW_SHORT) return 0;
    return (int)(((counter - DOCK_REW_SHORT) / DOCK_REW_COUNTS_S + DOCK_REW_DELAY_S) * 1000 + 0.5);
}

int dock_counter_max(int cassette_minutes)
{
    if (cassette_minutes <= 0) cassette_minutes = 30;
    return cassette_minutes <= 15 ? 400 : cassette_minutes <= 30 ? 760 : DOCK_COUNTER_MAX;
}

int dock_auto_rewind_s(int cassette_minutes)
{
    if (cassette_minutes <= 0) cassette_minutes = 30;
    double s = (DOCK_REW_SIDE30 / DOCK_REW_COUNTS_S + DOCK_REW_DELAY_S) * cassette_minutes / 30;
    return (int)(s + 0.5);
}

/* ---------------------------------------------------------------- one exchange */

/* Sends one command line and reads until a reply (OK or ERR) comes; lines that
 * are not replies (anything stale) are skipped. 0 got a reply, SERIAL_TIMEOUT or
 * SERIAL_GONE otherwise. */
/* Is this reply the answer to cmd? An error is. A late answer to an earlier command is not: the
 * state it names has to be the one this command asks for. */
static int reply_matches(const char *cmd, const dock_reply *r)
{
    if (!r->ok) return 1;
    if (!strncmp(cmd, "PING", 4)) return r->is_dock;
    if (!strcmp(cmd, "STOP")) return r->state == DOCK_POS_STOP && !r->has_review;
    if (!strcmp(cmd, "PLAY")) return r->state == DOCK_POS_PLAY && !r->has_review;
    if (!strcmp(cmd, "REC")) return r->state == DOCK_POS_REC && !r->has_review;
    if (!strcmp(cmd, "STATE?")) return r->state != DOCK_POS_UNKNOWN && r->has_review;
    if (!strcmp(cmd, "LEVEL?")) return r->has_level;
    if (!strncmp(cmd, "REVIEW ", 7)) {
        const char *a = cmd + 7;
        if (!strcmp(a, "OFF")) return r->has_review && !r->review && !strncmp(r->text, "REVIEW OFF", 10);
        if (!strcmp(a, "ON")) return r->has_review && r->review && r->review_ms == 0 && !strncmp(r->text, "REVIEW ON", 9);
        return r->has_review && r->review && r->review_ms > 0;
    }
    return r->state == DOCK_POS_UNKNOWN && !r->is_dock;
}

/* The answers still to come for lines that went out and were not answered in time (an exchange cut
 * short, or no reply within its wait). The dock answers every line once, in order: those answers come
 * before the next line's own. An ERR carries no command name ("ERR unknown command", firmware
 * cmd.c), so this is how a late ERR to a LEVEL? that was cut short is told from the command's. */
#define OWED_MAX 3
typedef struct {
    int n;
    long long at;
    char cmd[OWED_MAX][16];             /* the lines owed an answer, oldest first */
    int level_refused;                  /* an owed answer was an ERR to LEVEL?: this firmware has no LEVEL? */
} owed_t;
#define DOCK_WRONG_ANSWER (-3)          /* exchange: the dock answered the line, but not with what it asks for
                                         * ("OK STATE STOP" to PLAY); the answer is in r */
#define OWED_MS 2000                    /* an answer this late is not looked for any more */

/* Sends one command line and reads until its reply comes. What was received before (a late reply
 * to an earlier command) is thrown away first, and any other reply is skipped; while answers are
 * owed (owed, may be NULL) nothing is thrown away, and the first replies that are not this command's
 * OK (an ERR too) are taken as the owed ones. A wait that ends without the reply makes its answer
 * owed only if no reply other than an owed one came in it: one that did was this line's (the dock
 * answers once, in order), however it read. quit (may be NULL) ends the wait early, looked at every
 * slice_ms; set before the line went out, the line is not sent. 0 got the reply, SERIAL_TIMEOUT or
 * SERIAL_GONE otherwise. */
static int exchange(serial *p, const char *cmd, int reply_ms, dock_reply *r, const volatile int *quit, owed_t *owed,
                    int slice_ms)
{
    char line[SERIAL_PATH + 8];
    snprintf(line, sizeof line, "%s\n", cmd);
    if (quit && *quit) return SERIAL_TIMEOUT;                   /* cut short before it went out: nothing owed */
    if (owed && owed->n > 0 && mono_ms() - owed->at > OWED_MS) owed->n = 0;
    if (!owed || owed->n == 0) serial_flush_input(p);
    if (serial_write(p, line, strlen(line), reply_ms) != 0) return SERIAL_GONE;
    long long end = mono_ms() + reply_ms;
    int answered = 0;                                           /* a reply came that was not an owed one */
    dock_reply wrong;                                           /* the last of them */
    memset(&wrong, 0, sizeof wrong);
    for (;;) {
        long long left = end - mono_ms();
        if (left <= 0 || (quit && *quit)) {
            if (owed && !answered) {                            /* its answer may still come */
                if (owed->n < OWED_MAX) snprintf(owed->cmd[owed->n++], sizeof owed->cmd[0], "%s", cmd);
                owed->at = mono_ms();
            }
            if (answered && !(quit && *quit)) {                 /* it answered, but not what was asked */
                *r = wrong;
                return DOCK_WRONG_ANSWER;
            }
            return SERIAL_TIMEOUT;
        }
        char buf[256];
        int n = serial_read_line(p, buf, sizeof buf, left > slice_ms ? slice_ms : (int)left);   /* slices: quit is looked at */
        if (n == SERIAL_GONE) return n;
        if (n == SERIAL_TIMEOUT) continue;
        if (dock_parse_reply(buf, r) != 0) continue;
        if (r->ok && reply_matches(cmd, r)) {
            if (owed) owed->n = 0;                              /* in order: what was owed is not coming */
            return 0;
        }
        if (owed && owed->n > 0) {                              /* the answer to an earlier line */
            /* late, but an answer all the same: an ERR to a LEVEL? says this firmware has none (a dock slower
             * than the LEVEL? wait would else never be found out: each answer comes in the next one's wait) */
            if (!r->ok && !strcmp(owed->cmd[0], "LEVEL?")) owed->level_refused = 1;
            memmove(owed->cmd[0], owed->cmd[1], (size_t)(OWED_MAX - 1) * sizeof owed->cmd[0]);
            owed->n--;
            continue;
        }
        if (reply_matches(cmd, r)) return 0;
        answered = 1;
        wrong = *r;
    }
}

int dock_find(const char *const *paths, size_t n, int reply_ms, char *version, size_t vcap, size_t *tried,
              const volatile int *quit)
{
    size_t k = 0;
    int found = -1;
    for (; k < n; k++) {
        if (quit && *quit) break;
        serial *p = serial_open(paths[k], NULL, 0);
        if (!p) continue;
        dock_reply r;
        /* the dock may have been talking to a terminal before: what is stale goes first */
        serial_flush_input(p);
        int rc = exchange(p, "PING", reply_ms > 300 ? 300 : reply_ms, &r, quit, NULL, 50);
        serial_close(p);
        if (rc == 0 && r.ok && r.is_dock) {
            if (version && vcap) snprintf(version, vcap, "%s", r.version);
            found = (int)k;
            k++;
            break;
        }
    }
    if (tried) *tried = k;
    return found;
}


#define QUEUE 16
#define POLL_IDLE_MS 3000
#define FINAL_STOP_MS 250               /* per try; two tries: quitting waits for the dock at most about 550 ms */
#define LEVEL_MISSES 3                  /* LEVEL? unanswered this many times in a row: */
#define LEVEL_PAUSE_MS 2000             /* not asked for this long */

typedef struct {
    char line[32];
    long seq;
} queued;

struct dock {
    dock_options o;
    char extra[SERIAL_PATH];            /* the user's port, our copy */
    int rescan_ms, keepalive_ms, reply_ms;
    sync_t sy;
    volatile int quit;
    int rescan_now;
    int paused;                         /* dock_pause asked: no port open, none looked for */
    volatile int search_cut;            /* quitting or pausing: a search under way stops between ports */
    queued q[QUEUE];
    int qn;
    dock_status st;
    long long review_until;             /* a timed REVIEW ends by itself then; 0 none */
    int watch_level;                    /* dock_watch_level: LEVEL? is asked */
    volatile int level_cut;             /* a command was queued (or quitting): a LEVEL? or a keepalive waiting for its
                                           answer gives up */
    /* the dock thread only */
    serial *port;
    owed_t owed;                        /* answers still to come for lines not answered in time */
    int talk_cut;                       /* the last talk was cut short (or never sent): no answer, and no miss */
    int failures;
    int no_level;                       /* this dock refused LEVEL? */
    int level_misses;                   /* LEVEL? unanswered in a row */
    long long level_pause_until;
};

static void changed(dock *d)
{
    d->st.gen++;
}

/* One exchange with the dock, timed, and what it says written down (under the lock): the reply time,
 * the log line, or the count of its poll. fold: a poll (PING, LEVEL?, a STATE? of the keepalive),
 * folded into one counted line; a STATE? whose answer changed is logged all the same. */
static int talk(dock *d, const char *cmd, int reply_ms, dock_reply *r, const volatile int *quit, int fold)
{
    long long t0 = mono_ms();
    /* a wait a queued command cuts short looks at it often: polling must not hold a command back */
    int rc = exchange(d->port, cmd, reply_ms, r, quit, &d->owed, quit == &d->level_cut ? DOCK_CUT_SLICE_MS : 50);
    long long t1 = mono_ms();
    int ms = (int)(t1 - t0);
    double wall = dock_wall_now();
    char text[96];
    int answer = rc == 0 || rc == DOCK_WRONG_ANSWER;   /* the dock answered */
    if (answer) snprintf(text, sizeof text, "%s %.80s", r->ok ? "OK" : "ERR", r->text);
    else snprintf(text, sizeof text, "%s", rc == SERIAL_GONE ? "the port is gone" : quit && *quit ? "cut short" : "no reply");
    lock(&d->sy);
    if (answer) {
        dock_tring_add(&d->st.rt, t1, (float)ms);
        d->st.reply_ms = ms;
        d->st.last_reply_ms = t1;
    }
    int is_ping = !strcmp(cmd, "PING"), is_level = !strcmp(cmd, "LEVEL?"), is_state = !strcmp(cmd, "STATE?");
    /* cut short by a queued command (or quitting), or never sent: neither answered nor not */
    int cut = rc != 0 && quit && *quit;
    d->talk_cut = cut;
    if (d->owed.level_refused) {        /* a late ERR to a LEVEL?, in this exchange's wait: no LEVEL? here */
        d->owed.level_refused = 0;
        d->no_level = 1;
        d->st.level_unsupported = 1;
        d->st.has_level = 0;
    }                  /* what the caller goes by too: the same answer to the same question */
    if (cut) {
    } else if (fold && is_ping) {
        dock_fold_add(&d->st.f_ping, wall, rc == 0, ms, text);
    } else if (fold && is_level) {
        dock_fold_add(&d->st.f_level, wall, rc == 0 && r->ok, ms, text);
    } else if (fold && is_state && rc == 0 && r->ok && !strcmp(text, d->st.f_state.last_text)) {
        dock_fold_add(&d->st.f_state, wall, 1, ms, text);
    } else {
        if (is_state && rc == 0 && r->ok) dock_fold_add(&d->st.f_state, wall, 1, ms, text);
        dock_log_add(&d->st.log, wall, DL_CMD, rc == 0 && r->ok, answer ? ms : -1, cmd, text);
    }
    changed(d);
    unlock(&d->sy);
    return rc;
}

/* Under the lock: one of Tapes' events in the log. */
static void log_event(dock *d, const char *what, const char *detail)
{
    dock_log_add(&d->st.log, dock_wall_now(), DL_EVENT, 1, -1, what, detail);
    changed(d);
}

/* Calls the change hook, without the lock. */
static void notify(dock *d)
{
    if (d->o.on_change) d->o.on_change(d->o.ctx);
}

/* Under the lock: a problem (also kept as the last one). */
static void put_error(dock *d, const char *text)
{
    snprintf(d->st.error, sizeof d->st.error, "%s", text);
    if (text[0]) snprintf(d->st.last_error, sizeof d->st.last_error, "%s", text);
}

static void set_error(dock *d, const char *fmt, const char *a)
{
    char text[sizeof d->st.error];
    snprintf(text, sizeof text, fmt, a ? a : "");
    lock(&d->sy);
    put_error(d, text);
    changed(d);
    unlock(&d->sy);
}

/* Under the lock: a STOP ticket that failed (also when the dock went away before it was done). */
static void stop_failed(dock *d, long seq, const char *why)
{
    if (seq <= 0) return;
    d->st.stop_failed_seq = seq;
    snprintf(d->st.stop_failed_text, sizeof d->st.stop_failed_text, "%s", why);
}

/* Under the lock: tickets up to seq are dealt with; failed ones are remembered. */
static void finish_ticket(dock *d, long seq, int ok, const char *why)
{
    if (seq > d->st.done_seq) d->st.done_seq = seq;
    if (!ok && seq > 0) {
        if (seq > d->st.conn_seq) d->st.n_failed++;
        d->st.failed_seq = seq;
        snprintf(d->st.failed_text, sizeof d->st.failed_text, "%s", why);
    }
    changed(d);
}

static void disconnect_as(dock *d, const char *why, int problem);
static void disconnect(dock *d, const char *why) { disconnect_as(d, why, 1); }

/* Closes the port. problem: why is an error (the dock was lost), else only an event (paused). */
static void disconnect_as(dock *d, const char *why, int problem)
{
    if (d->port) serial_close(d->port);
    d->port = NULL;
    d->failures = 0;
    d->owed.n = 0;
    d->owed.level_refused = 0;
    lock(&d->sy);
    for (int i = 0; i < d->qn; i++)
        if (!strcmp(d->q[i].line, "STOP")) stop_failed(d, d->q[i].seq, why);
    d->st.connected = 0;
    d->st.port[0] = 0;
    d->st.version[0] = 0;
    d->st.pressed_known = 0;
    d->st.pressed = DOCK_POS_UNKNOWN;
    d->st.review = 0;
    d->review_until = 0;
    if (d->qn > 0 || d->st.issued_seq > d->st.done_seq) {
        long open = d->st.issued_seq - d->st.done_seq;   /* every one not dealt with fails */
        if (open > 1) d->st.n_failed += open - 1;
        finish_ticket(d, d->st.issued_seq, 0, why);
    }
    d->qn = 0;
    d->st.has_level = 0;
    d->st.level_unsupported = 0;
    d->st.connected_ms = 0;
    if (problem) put_error(d, why);
    log_event(d, problem ? "lost the dock" : "let go of the dock", why);
    changed(d);
    unlock(&d->sy);
    notify(d);
}

/* Applies a reply to the status. */
static void apply(dock *d, const dock_reply *r)
{
    lock(&d->sy);
    if (r->ok) {
        d->st.error[0] = 0;
        if (r->state != DOCK_POS_UNKNOWN) {
            d->st.pressed = r->state;
            d->st.pressed_known = 1;
        }
        if (r->state != DOCK_POS_UNKNOWN && !r->has_review) {    /* STOP / PLAY / REC end REVIEW */
            d->st.review = 0;
            d->review_until = 0;
        }
        if (r->has_review) {
            d->st.review = r->review;
            d->review_until = r->review && r->review_ms > 0 ? mono_ms() + r->review_ms : 0;
        }
    } else {
        char text[sizeof d->st.error];
        snprintf(text, sizeof text, "the dock says: %.140s", r->text);
        put_error(d, text);
    }
    changed(d);
    unlock(&d->sy);
}

/* One command to the port and its reply, with what the ticket needs: 1 if the dock acknowledged it
 * with the right state. STOP is tried up to three times and then checked with STATE?. cut (NULL:
 * only quitting) ends the wait early: a poll (no ticket) cut short that way returns -1, and is no
 * failure of the dock. */
static int run(dock *d, const char *cmd, long seq, const volatile int *cut)
{
    dock_reply r;
    int is_stop = !strcmp(cmd, "STOP");
    int rc = 0, ok = 0, cut_short = 0;
    char why[160] = "";
    if (!cut) cut = &d->quit;
    for (int t = 0; t < (is_stop ? 3 : 1) && !ok; t++) {
        rc = talk(d, cmd, d->reply_ms, &r, cut, seq <= 0);
        if (rc == 0 && r.ok) {
            ok = 1;
            d->failures = 0;
            apply(d, &r);
        } else if (rc == 0) {
            d->failures = 0;
            apply(d, &r);
            snprintf(why, sizeof why, "the dock says: %s", r.text);
        } else if (rc == DOCK_WRONG_ANSWER) {
            /* it answers, so it is there (no step towards losing it): what it holds is not what was asked */
            d->failures = 0;
            apply(d, &r);
            snprintf(why, sizeof why, "the dock answered %s with %.100s", cmd, r.text);
        } else if (rc == SERIAL_GONE) {
            break;
        } else {
            if (d->talk_cut) {
                cut_short = 1;
                break;
            }
            snprintf(why, sizeof why, "no reply from the dock to %s", cmd);
            if (++d->failures >= 3) break;
        }
    }
    if (!ok && is_stop && rc != SERIAL_GONE && d->failures < 3 && !d->quit) {
        /* no good answer to STOP: ask what it holds */
        if (talk(d, "STATE?", d->reply_ms, &r, &d->quit, 0) == 0 && r.ok) {
            apply(d, &r);
            if (r.state == DOCK_POS_STOP && !r.review) ok = 1;
            else snprintf(why, sizeof why, "STOP was not obeyed: the dock holds %s", dock_pos_name(r.state));
        }
    }
    if (cut_short && seq <= 0 && !d->quit) return -1;     /* a command waits: the poll comes again later */
    if (rc == SERIAL_GONE || d->failures >= 3) {
        const char *lost = rc == SERIAL_GONE ? "the dock was unplugged" : "the dock does not answer";
        if (is_stop) {
            lock(&d->sy);
            stop_failed(d, seq, lost);
            unlock(&d->sy);
        }
        disconnect(d, lost);
        return 0;
    }
    if (!ok) set_error(d, "%s", why);
    lock(&d->sy);
    if (seq > 0) finish_ticket(d, seq, ok, why);
    if (!ok && is_stop) stop_failed(d, seq, why);
    unlock(&d->sy);
    notify(d);
    return ok;
}

static int is_stopped(dock *d)
{
    lock(&d->sy);
    int s = d->st.pressed_known && d->st.pressed == DOCK_POS_STOP && !d->st.review;
    unlock(&d->sy);
    return s;
}

/* Looks for the dock; connects if it finds it. Only the ports that name themselves as the dock
 * (serial_candidates) and the one the user named are opened. */
static void search(dock *d)
{
    char cand[17][SERIAL_PATH];
    const char *list[17];
    size_t n = 0;
    if (d->o.ports) {
        for (size_t i = 0; i < d->o.n_ports && n < 16; i++) snprintf(cand[n++], SERIAL_PATH, "%s", d->o.ports[i]);
    } else {
        n = serial_candidates(cand, 15);
        if (d->extra[0] && n < 16) {
            int dup = 0;
            for (size_t i = 0; i < n; i++)
                if (!strcmp(cand[i], d->extra)) dup = 1;
            if (!dup) snprintf(cand[n++], SERIAL_PATH, "%s", d->extra);
        }
    }
    for (size_t i = 0; i < n; i++) list[i] = cand[i];
    char version[32] = "";
    int k = dock_find(list, n, d->reply_ms, version, sizeof version, NULL, &d->search_cut);
    if (d->search_cut) return;                  /* paused (or quitting) meanwhile: the port is not taken */
    if (k < 0) return;
    char err[160];
    serial *p = serial_open(list[k], err, sizeof err);
    if (!p) {
        set_error(d, "%s", err);
        notify(d);
        return;
    }
    serial_flush_input(p);
    d->port = p;
    d->failures = 0;
    d->owed.n = 0;
    d->owed.level_refused = 0;
    lock(&d->sy);
    d->st.connected = 1;
    snprintf(d->st.port, sizeof d->st.port, "%s", list[k]);
    snprintf(d->st.version, sizeof d->st.version, "%s", version);
    d->st.pressed_known = 0;
    d->st.pressed = DOCK_POS_UNKNOWN;
    d->st.review = 0;
    d->st.error[0] = 0;
    d->st.has_level = 0;
    d->st.level_unsupported = 0;
    d->no_level = 0;
    d->level_misses = 0;
    d->level_pause_until = 0;
    d->st.connected_ms = mono_ms();
    d->st.conn_seq = d->st.issued_seq;  /* the commands are counted afresh */
    d->st.n_failed = 0;
    d->st.f_state.last_text[0] = 0;     /* the first answer is logged */
    {
        char det[160];
        snprintf(det, sizeof det, "%.100s" " \xC2\xB7 " "firmware %.30s", list[k], version[0] ? version : "?");
        log_event(d, "found the dock", det);
    }
    changed(d);
    unlock(&d->sy);
    notify(d);
    run(d, "STATE?", 0, NULL);          /* what it holds now */
}

/* One LEVEL? (not through run: it has no ticket, and an answer that does not come is no failure of
 * the dock; the keepalive and STATE? find out if the dock is gone). It gives up as soon as a command
 * is queued (level_cut, cleared by the caller under the lock). */
static void poll_level(dock *d)
{
    dock_reply r;
    int ms = d->reply_ms < DOCK_LEVEL_REPLY_MS ? d->reply_ms : DOCK_LEVEL_REPLY_MS;
    int rc = talk(d, "LEVEL?", ms, &r, &d->level_cut, 1);
    if (rc == SERIAL_GONE) {
        disconnect(d, "the dock was unplugged");
        return;
    }
    lock(&d->sy);
    int had = d->st.has_level;
    float was = d->st.level_db;
    d->st.level_asked++;
    if (rc == 0 && r.ok) d->st.level_answered++;
    else if (rc != 0 && !d->talk_cut) d->st.level_missed++;
    if (rc == 0 && !r.ok) {                             /* a firmware without it: not asked again */
        d->no_level = 1;
        d->st.level_unsupported = 1;
        d->st.has_level = 0;
    } else if (rc == 0) {
        d->level_misses = 0;
        d->st.has_level = d->watch_level;
        d->st.level_db = r.level_db < -120 ? -120 : r.level_db > 0 ? 0 : r.level_db;
        dock_tring_add(&d->st.lv, mono_ms(), d->st.level_db);
    } else if (!d->talk_cut && ++d->level_misses >= LEVEL_MISSES) {
        d->level_misses = 0;
        d->level_pause_until = mono_ms() + LEVEL_PAUSE_MS;
        d->st.has_level = 0;
    }
    int news = had != d->st.has_level || (d->st.has_level && was != d->st.level_db) || d->no_level;
    if (news) changed(d);
    unlock(&d->sy);
    if (news) notify(d);
}

static void thread_run(void *arg)
{
    dock *d = arg;
    long long next_poll = 0, next_level = 0;
    lock(&d->sy);
    while (!d->quit) {
        if (d->paused) {
            if (d->port) {                      /* let go of the recorder (STOP) and of the port */
                unlock(&d->sy);
                dock_reply r;
                for (int t = 0; t < 2; t++)
                    if (exchange(d->port, "STOP", FINAL_STOP_MS, &r, NULL, &d->owed, 50) == 0 && r.ok) break;
                disconnect_as(d, "the dock's firmware is being updated", 0);
                lock(&d->sy);
                continue;
            }
            if (!d->st.paused) {                /* no port held any more: now it is paused */
                d->st.paused = 1;
                changed(d);
                unlock(&d->sy);
                notify(d);
                lock(&d->sy);
                continue;
            }
            wait_ms(&d->sy, 200);
            continue;
        }
        if (!d->port) {
            unlock(&d->sy);
            if (!d->o.offline) search(d);
            lock(&d->sy);
            if (d->quit) break;
            if (!d->port && !d->rescan_now) wait_ms(&d->sy, d->rescan_ms);
            d->rescan_now = 0;
            next_poll = 0;
            continue;
        }
        if (d->qn > 0) {
            queued c = d->q[0];
            memmove(d->q, d->q + 1, (size_t)(d->qn - 1) * sizeof *d->q);
            d->qn--;
            d->st.last_key_ms = mono_ms();
            unlock(&d->sy);
            run(d, c.line, c.seq, NULL);
            next_poll = mono_ms() + (d->port && is_stopped(d) ? POLL_IDLE_MS : d->keepalive_ms);
            lock(&d->sy);
            continue;
        }
        /* a timed REVIEW that ran out */
        long long now = mono_ms();
        if (d->review_until && now >= d->review_until) {
            d->review_until = 0;
            d->st.review = 0;
            changed(d);
            unlock(&d->sy);
            notify(d);
            lock(&d->sy);
        }
        if (now >= next_poll && next_poll) {
            int stopped = d->st.pressed_known && d->st.pressed == DOCK_POS_STOP && !d->st.review;
            d->level_cut = 0;                   /* a command queued from now on cuts the keepalive short */
            unlock(&d->sy);
            /* while anything is pressed the dock's watchdog wants to hear from us (any line does: a PING cut
             * short went out all the same, and the command that cut it goes out next) */
            int rc = 1;
            if (!stopped) rc = run(d, "PING", 0, &d->level_cut);
            if (d->port && rc >= 0) run(d, "STATE?", 0, &d->level_cut);
            next_poll = mono_ms() + (d->port && is_stopped(d) ? POLL_IDLE_MS : d->keepalive_ms);
            lock(&d->sy);
            continue;
        }
        if (!next_poll) next_poll = now + d->keepalive_ms;
        /* the level comes last: commands, the keepalive and STATE? went first */
        int level = d->watch_level && !d->no_level && now >= d->level_pause_until;
        if (level && now >= next_level) {
            d->level_cut = 0;
            unlock(&d->sy);
            poll_level(d);
            /* on a fixed clock (not after the answer: the round trip would stretch every interval
             * and leave quarter seconds without a reading); behind it, the next one goes out now */
            long long after = mono_ms();
            next_level = (next_level ? next_level : now) + DOCK_LEVEL_EVERY_MS;
            if (next_level < after) next_level = after;
            lock(&d->sy);
            continue;
        }
        long long wait = next_poll - now;
        if (level && next_level - now < wait) wait = next_level - now;
        if (d->watch_level && !d->no_level && now < d->level_pause_until && d->level_pause_until - now < wait)
            wait = d->level_pause_until - now;
        if (d->review_until && d->review_until - now < wait) wait = d->review_until - now;
        if (wait > 200) wait = 200;
        if (wait < 1) wait = 1;
        wait_ms(&d->sy, (int)wait);
    }
    unlock(&d->sy);
    /* quitting: the recorder must not be left running. Two short tries, not waiting for anything else. */
    if (d->port) {
        dock_reply r;
        for (int t = 0; t < 2; t++)
            if (exchange(d->port, "STOP", FINAL_STOP_MS, &r, NULL, &d->owed, 50) == 0 && r.ok) break;
        serial_close(d->port);
        d->port = NULL;
    }
}

dock *dock_create(const dock_options *o)
{
    dock *d = calloc(1, sizeof *d);
    if (!d) return NULL;
    d->o = *o;
    d->rescan_ms = o->rescan_ms > 0 ? o->rescan_ms : 2000;
    d->keepalive_ms = o->keepalive_ms > 0 ? o->keepalive_ms : 1500;
    d->reply_ms = o->reply_ms > 0 ? o->reply_ms : DOCK_REPLY_MS;
    if (d->reply_ms > DOCK_REPLY_MS) d->reply_ms = DOCK_REPLY_MS;
    if (o->extra_port) snprintf(d->extra, sizeof d->extra, "%s", o->extra_port);
    d->o.extra_port = NULL;
    d->o.ports = NULL;
    d->o.n_ports = 0;
    if (o->ports) d->o.ports = (const char *const *)calloc(o->n_ports + 1, sizeof(char *));   /* our own copies */
    if (o->ports && d->o.ports) {
        for (size_t i = 0; i < o->n_ports; i++) ((char **)d->o.ports)[i] = strdup(o->ports[i]);
        d->o.n_ports = o->n_ports;
    }
    snprintf(d->st.searched, sizeof d->st.searched, "%s", o->ports ? "the given port" : serial_search_text());
    if (d->extra[0] && !o->ports) {
        size_t n = strlen(d->st.searched);
        snprintf(d->st.searched + n, sizeof d->st.searched - n, ", %.60s", d->extra);
    }
    dock_tring_init(&d->st.rt, DOCK_RT_SECS, 1000);
    dock_tring_init(&d->st.lv, DOCK_LV_N, DOCK_LV_BUCKET_MS);
    d->st.reply_ms = -1;
    d->st.keepalive_ms = d->keepalive_ms;
    sync_init(&d->sy);
    if (thread_start(&d->sy, thread_run, d) != 0) {
        sync_free(&d->sy);
        free(d);
        return NULL;
    }
    return d;
}

void dock_destroy(dock *d)
{
    if (!d) return;
    lock(&d->sy);
    d->quit = 1;
    d->search_cut = 1;
    d->level_cut = 1;
    wake(&d->sy);
    unlock(&d->sy);
    thread_join(&d->sy);
    if (d->o.ports) {
        for (size_t i = 0; i < d->o.n_ports; i++) free(((char **)d->o.ports)[i]);
        free((void *)d->o.ports);
    }
    sync_free(&d->sy);
    free(d);
}

void dock_get(dock *d, dock_status *out)
{
    lock(&d->sy);
    *out = d->st;
    unlock(&d->sy);
    out->at_ms = mono_ms();
}

void dock_log_event(dock *d, const char *what, const char *detail)
{
    if (!d) return;
    lock(&d->sy);
    log_event(d, what, detail);
    unlock(&d->sy);
}

long dock_send(dock *d, dock_cmd c, int arg)
{
    queued q;
    dock_command_line(c, arg, q.line, sizeof q.line);
    if (!q.line[0]) return -1;
    long rc;
    lock(&d->sy);
    if (!d->st.connected || (c != DOCK_CMD_STOP && d->qn >= QUEUE)) {
        rc = -1;
    } else {
        q.seq = ++d->st.issued_seq;
        rc = q.seq;
        if (c == DOCK_CMD_STOP) {
            for (int i = 0; i < d->qn; i++)             /* STOP ends REVIEW anyway: that one is not lost */
                finish_ticket(d, d->q[i].seq, !strcmp(d->q[i].line, "REVIEW OFF"), "dropped: STOP came first");
            d->q[0] = q;                        /* STOP goes first and ends whatever waited */
            d->qn = 1;
        } else {
            d->q[d->qn++] = q;
        }
        d->level_cut = 1;                       /* a LEVEL? waiting for its answer gives way */
        changed(d);
        wake(&d->sy);
    }
    unlock(&d->sy);
    return rc;
}

void dock_watch_level(dock *d, int on)
{
    if (!d) return;
    lock(&d->sy);
    if (d->watch_level != (on != 0)) {
        d->watch_level = on != 0;
        if (!on) d->st.has_level = 0;
        changed(d);
        wake(&d->sy);
    }
    unlock(&d->sy);
}

void dock_pause(dock *d, const char *why)
{
    if (!d) return;
    lock(&d->sy);
    int on = why != NULL;
    if (on != d->paused) {
        d->paused = on;
        d->search_cut = on || d->quit;
        if (!on) d->st.paused = 0;          /* on: set by the thread once it holds no port */
        if (on) {
            snprintf(d->st.paused_why, sizeof d->st.paused_why, "%s", why);
            d->level_cut = 1;                   /* a LEVEL? or a keepalive waiting for its answer gives way */
        } else {
            d->st.paused_why[0] = 0;
            d->rescan_now = 1;                  /* looks again at once */
        }
        changed(d);
        wake(&d->sy);
    }
    unlock(&d->sy);
    notify(d);
}

void dock_rescan(dock *d)
{
    lock(&d->sy);
    d->rescan_now = 1;
    wake(&d->sy);
    unlock(&d->sy);
}
