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
static void sync_init(sync_t *s) { pthread_mutex_init(&s->m, NULL); pthread_cond_init(&s->c, NULL); }
static void sync_free(sync_t *s) { pthread_mutex_destroy(&s->m); pthread_cond_destroy(&s->c); }
static void lock(sync_t *s) { pthread_mutex_lock(&s->m); }
static void unlock(sync_t *s) { pthread_mutex_unlock(&s->m); }
static void wake(sync_t *s) { pthread_cond_signal(&s->c); }
static void wait_ms(sync_t *s, int ms)
{
    struct timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    t.tv_sec += ms / 1000;
    t.tv_nsec += (long)(ms % 1000) * 1000000L;
    if (t.tv_nsec >= 1000000000L) {
        t.tv_sec++;
        t.tv_nsec -= 1000000000L;
    }
    pthread_cond_timedwait(&s->c, &s->m, &t);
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

int dock_auto_rewind_s(int cassette_minutes)
{
    if (cassette_minutes <= 0) cassette_minutes = 30;
    double len_m = cassette_minutes * 60 * 0.024;           /* tape per side at 2.4 cm/s */
    double s = len_m / (15 * 0.024) * 1.15 + 5;
    return (int)(s + 0.5);
}

/* ---------------------------------------------------------------- one exchange */

/* Sends one command line and reads until a reply (OK or ERR) comes; lines that
 * are not replies (anything stale) are skipped. 0 got a reply, SERIAL_TIMEOUT or
 * SERIAL_GONE otherwise. */
static int reply_matches(const char *cmd, const dock_reply *r)
{
    if (!r->ok) return 1;                               /* an error is for what was just sent */
    const char *want = !strncmp(cmd, "PING", 4) ? "TAPES-DOCK"
                     : !strncmp(cmd, "REVIEW", 6) ? "REVIEW"
                     : !strncmp(cmd, "LEVEL", 5) ? "LEVEL" : "STATE";
    return !strncmp(r->text, want, strlen(want));
}

static int exchange(serial *p, const char *cmd, int reply_ms, dock_reply *r)
{
    char line[SERIAL_PATH + 8];
    snprintf(line, sizeof line, "%s\n", cmd);
    if (serial_write(p, line, strlen(line), reply_ms) != 0) return SERIAL_GONE;
    long long end = mono_ms() + reply_ms;
    for (;;) {
        long long left = end - mono_ms();
        if (left < 0) left = 0;
        char buf[256];
        int n = serial_read_line(p, buf, sizeof buf, (int)left);
        if (n == SERIAL_GONE || n == SERIAL_TIMEOUT) return n;
        /* a late answer to an earlier command is not this one's */
        if (dock_parse_reply(buf, r) == 0 && reply_matches(cmd, r)) return 0;
        if (mono_ms() >= end) return SERIAL_TIMEOUT;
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
        int rc = exchange(p, "PING", reply_ms, &r);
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

/* ---------------------------------------------------------------- the dock thread */

#define QUEUE 16
#define REJECT_N 8
#define REJECT_RETRY_MS 30000
#define POLL_IDLE_MS 3000

typedef struct { char line[32]; } queued;

struct dock {
    dock_options o;
    int rescan_ms, keepalive_ms, reply_ms;
    sync_t sy;
    volatile int quit;
    int rescan_now;
    queued q[QUEUE];
    int qn;
    dock_status st;
    long long review_until;             /* a timed REVIEW ends by itself then; 0 none */
    /* the dock thread only */
    serial *port;
    int failures;
    struct { char path[SERIAL_PATH]; long long at; } rej[REJECT_N];
};

static void changed(dock *d)
{
    d->st.gen++;
}

/* Calls the change hook, without the lock. */
static void notify(dock *d)
{
    if (d->o.on_change) d->o.on_change(d->o.ctx);
}

static void set_error(dock *d, const char *fmt, const char *a)
{
    lock(&d->sy);
    snprintf(d->st.error, sizeof d->st.error, fmt, a ? a : "");
    changed(d);
    unlock(&d->sy);
}

static void disconnect(dock *d, const char *why)
{
    if (d->port) serial_close(d->port);
    d->port = NULL;
    d->failures = 0;
    lock(&d->sy);
    d->st.connected = 0;
    d->st.port[0] = 0;
    d->st.version[0] = 0;
    d->st.pressed_known = 0;
    d->st.pressed = DOCK_POS_UNKNOWN;
    d->st.review = 0;
    d->review_until = 0;
    d->qn = 0;
    snprintf(d->st.error, sizeof d->st.error, "%s", why);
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
        if (r->has_review) {
            d->st.review = r->review;
            d->review_until = r->review && r->review_ms > 0 ? mono_ms() + r->review_ms : 0;
        }
    } else {
        snprintf(d->st.error, sizeof d->st.error, "the dock says: %s", r->text);
    }
    changed(d);
    unlock(&d->sy);
}

/* One command to the port and its reply. */
static void run(dock *d, const char *cmd)
{
    dock_reply r;
    int rc = exchange(d->port, cmd, d->reply_ms, &r);
    if (rc == 0) {
        d->failures = 0;
        apply(d, &r);
    } else if (rc == SERIAL_GONE) {
        disconnect(d, "the dock was unplugged");
        return;
    } else {
        /* no reply in time: say so; a few in a row mean the port is dead */
        if (++d->failures >= 3) {
            disconnect(d, "the dock does not answer");
            return;
        }
        set_error(d, "no reply from the dock to %s", cmd);
    }
    notify(d);
}

static int is_stopped(dock *d)
{
    lock(&d->sy);
    int s = d->st.pressed_known && d->st.pressed == DOCK_POS_STOP && !d->st.review;
    unlock(&d->sy);
    return s;
}

static int reject_find(dock *d, const char *path, long long now)
{
    for (int i = 0; i < REJECT_N; i++)
        if (d->rej[i].path[0] && !strcmp(d->rej[i].path, path) && now - d->rej[i].at < REJECT_RETRY_MS) return 1;
    return 0;
}

static void reject_add(dock *d, const char *path, long long now)
{
    int slot = 0;
    for (int i = 0; i < REJECT_N; i++) {
        if (!strcmp(d->rej[i].path, path)) { slot = i; break; }
        if (d->rej[i].at < d->rej[slot].at) slot = i;
    }
    snprintf(d->rej[slot].path, sizeof d->rej[slot].path, "%s", path);
    d->rej[slot].at = now;
}

/* Looks for the dock; connects if it finds it. Ports that are not named after the
 * dock and did not answer are left alone for 30 s: they may be somebody else's. */
static void search(dock *d)
{
    char cand[16][SERIAL_PATH];
    const char *list[16];
    size_t n = 0, named = 0;
    if (d->o.ports) {
        for (size_t i = 0; i < d->o.n_ports && n < 16; i++) {
            snprintf(cand[n], SERIAL_PATH, "%s", d->o.ports[i]);
            n++;
        }
        named = 0;
    } else {
        n = serial_candidates(cand, 16, &named);
    }
    long long now = mono_ms();
    size_t m = 0;
    int is_named[16];
    for (size_t i = 0; i < n; i++) {
        if (i >= named && reject_find(d, cand[i], now)) continue;
        is_named[m] = i < named;
        list[m++] = cand[i];
    }
    char version[32] = "";
    size_t tried = 0;
    int k = dock_find(list, m, d->reply_ms, version, sizeof version, &tried, &d->quit);
    for (size_t i = 0; i < tried && (k < 0 || i < (size_t)k); i++)
        if (!is_named[i]) reject_add(d, list[i], now);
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
    lock(&d->sy);
    d->st.connected = 1;
    snprintf(d->st.port, sizeof d->st.port, "%s", list[k]);
    snprintf(d->st.version, sizeof d->st.version, "%s", version);
    d->st.pressed_known = 0;
    d->st.pressed = DOCK_POS_UNKNOWN;
    d->st.review = 0;
    d->st.error[0] = 0;
    changed(d);
    unlock(&d->sy);
    notify(d);
    run(d, "STATE?");                   /* what it holds now */
}

static void thread_run(void *arg)
{
    dock *d = arg;
    long long next_poll = 0;
    lock(&d->sy);
    while (!d->quit) {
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
            unlock(&d->sy);
            run(d, c.line);
            next_poll = mono_ms() + (is_stopped(d) ? POLL_IDLE_MS : d->keepalive_ms);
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
            unlock(&d->sy);
            /* while anything is pressed the dock's watchdog wants to hear from us */
            if (!stopped) run(d, "PING");
            if (d->port) run(d, "STATE?");
            next_poll = mono_ms() + (is_stopped(d) ? POLL_IDLE_MS : d->keepalive_ms);
            lock(&d->sy);
            continue;
        }
        if (!next_poll) next_poll = now + d->keepalive_ms;
        long long wait = next_poll - now;
        if (d->review_until && d->review_until - now < wait) wait = d->review_until - now;
        if (wait > 200) wait = 200;
        if (wait < 1) wait = 1;
        wait_ms(&d->sy, (int)wait);
    }
    unlock(&d->sy);
    /* quitting: the recorder must not be left running */
    if (d->port) {
        dock_reply r;
        exchange(d->port, "STOP", d->reply_ms, &r);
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
    if (o->ports) {                         /* the caller's strings may go: keep our own copies */
        d->o.ports = NULL;
        d->o.n_ports = 0;
    }
    snprintf(d->st.searched, sizeof d->st.searched, "%s", o->ports ? "the given port" : serial_search_text());
    sync_init(&d->sy);
    if (o->ports) {
        /* copy the list */
        char **copy = calloc(o->n_ports + 1, sizeof *copy);
        if (copy) {
            for (size_t i = 0; i < o->n_ports; i++) copy[i] = strdup(o->ports[i]);
            d->o.ports = (const char *const *)copy;
            d->o.n_ports = o->n_ports;
        }
    }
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
    wake(&d->sy);
    unlock(&d->sy);
    thread_join(&d->sy);
    if (d->o.ports && d->o.n_ports) {
        for (size_t i = 0; i < d->o.n_ports; i++) free((char *)d->o.ports[i]);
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
}

int dock_send(dock *d, dock_cmd c, int arg)
{
    queued q;
    dock_command_line(c, arg, q.line, sizeof q.line);
    if (!q.line[0]) return -1;
    int rc = 0;
    lock(&d->sy);
    if (!d->st.connected) {
        rc = -1;
    } else if (c == DOCK_CMD_STOP) {
        d->q[0] = q;                        /* STOP goes first and ends whatever waited */
        d->qn = 1;
    } else if (d->qn >= QUEUE) {
        rc = -1;
    } else {
        d->q[d->qn++] = q;
    }
    if (rc == 0) wake(&d->sy);
    unlock(&d->sy);
    return rc;
}

void dock_rescan(dock *d)
{
    lock(&d->sy);
    d->rescan_now = 1;
    wake(&d->sy);
    unlock(&d->sy);
}
