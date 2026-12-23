#define _XOPEN_SOURCE 700
#include "fakedock.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
fakedock *fakedock_create(const fakedock_options *o) { (void)o; return NULL; }
void fakedock_destroy(fakedock *f) { (void)f; }
const char *fakedock_path(const fakedock *f) { (void)f; return ""; }
int fakedock_commands(fakedock *f, char (*out)[48], int max) { (void)f; (void)out; (void)max; return 0; }
int fakedock_count(fakedock *f, const char *cmd) { (void)f; (void)cmd; return 0; }
int fakedock_saw_rec(fakedock *f) { (void)f; return 0; }
void fakedock_state(fakedock *f, char *name, int cap, int *review) { (void)f; (void)name; (void)cap; (void)review; }
int fakedock_watchdog_fired(fakedock *f) { (void)f; return 0; }
void fakedock_set_fail(fakedock *f, const char *cmd) { (void)f; (void)cmd; }
void fakedock_set_mute(fakedock *f, const char *cmd) { (void)f; (void)cmd; }
void fakedock_set_ignore(fakedock *f, const char *cmd) { (void)f; (void)cmd; }
#else
#include <ctype.h>
#include <fcntl.h>
#include <poll.h>
#include <stdarg.h>
#include <pthread.h>
#include <time.h>
#include <unistd.h>

#define LOG_MAX 256

struct fakedock {
    fakedock_options o;
    int master;
    char path[128];
    pthread_t th;
    volatile int quit;
    pthread_mutex_t mu;
    char log[LOG_MAX][48];
    int n_log;
    int n_level;                /* LEVEL? asked (not in the log) */
    int saw_rec;
    int state;                  /* 0 STOP 1 PLAY 2 REC */
    int review;
    long long review_until;
    long long last_cmd;
    int watchdog_fired;
    char fail[48];              /* the command answered with an error, "" none */
    char mute[48];              /* the command never answered, "" none */
    char ignore[48];            /* the key not pressed, answered with the state as it is, "" none */
};

static long long now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long long)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static const char *const NAMES[3] = { "STOP", "PLAY", "REC" };

static void reply(fakedock *f, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void reply(fakedock *f, const char *fmt, ...)
{
    char buf[200];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof buf - 1, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if (f->o.reply_delay_ms > 0) {
        struct timespec ts = { f->o.reply_delay_ms / 1000, (long)(f->o.reply_delay_ms % 1000) * 1000000L };
        nanosleep(&ts, NULL);
    }
    buf[n++] = '\n';
    ssize_t w = write(f->master, buf, (size_t)n);
    (void)w;
}

static void handle(fakedock *f, char *line)
{
    for (char *p = line; *p; p++) *p = (char)toupper((unsigned char)*p);
    pthread_mutex_lock(&f->mu);
    if (!strcmp(line, "LEVEL?")) f->n_level++;
    else if (f->n_log < LOG_MAX) { memcpy(f->log[f->n_log], line, strnlen(line, 47)); f->log[f->n_log][strnlen(line, 47)] = 0; f->n_log++; }
    f->last_cmd = now_ms();
    int muted = f->mute[0] && !strcmp(line, f->mute);
    pthread_mutex_unlock(&f->mu);
    if (f->o.deaf || (f->o.mute && !strcmp(line, f->o.mute)) || muted) return;
    pthread_mutex_lock(&f->mu);
    int failing = (f->o.fail && !strcmp(line, f->o.fail)) || (f->fail[0] && !strcmp(line, f->fail));
    pthread_mutex_unlock(&f->mu);
    if (failing) {
        reply(f, "ERR relay fault");
        return;
    }
    if (f->o.fail_first_stops > 0 && !strcmp(line, "STOP")) {
        f->o.fail_first_stops--;
        reply(f, "ERR relay fault");
        return;
    }
    if (f->o.slow && !strcmp(line, f->o.slow)) {
        int ms = f->o.slow_ms > 0 ? f->o.slow_ms : 800;
        struct timespec ts = { ms / 1000, (long)(ms % 1000) * 1000000L };
        nanosleep(&ts, NULL);
    }
    pthread_mutex_lock(&f->mu);
    int st = f->state, rv = f->review;
    if (f->ignore[0] && !strcmp(line, f->ignore) && (!strcmp(line, "STOP") || !strcmp(line, "PLAY") || !strcmp(line, "REC"))) {
        pthread_mutex_unlock(&f->mu);
        reply(f, "OK STATE %s", NAMES[st]);
        return;
    }
    if (!strcmp(line, "PING")) {
        pthread_mutex_unlock(&f->mu);
        reply(f, "OK TAPES-DOCK %s", f->o.version ? f->o.version : "0.1.0");
        return;
    }
    if (!strcmp(line, "STOP") || !strcmp(line, "PLAY") || !strcmp(line, "REC")) {
        st = !strcmp(line, "STOP") ? 0 : !strcmp(line, "PLAY") ? 1 : 2;
        if (st == 2) f->saw_rec = 1;
        f->state = st;
        f->review = 0;
        pthread_mutex_unlock(&f->mu);
        reply(f, "OK STATE %s", NAMES[st]);
    } else if (!strncmp(line, "REVIEW ", 7)) {
        const char *a = line + 7;
        if (!strcmp(a, "ON")) {
            f->review = 1;
            f->review_until = now_ms() + 60000;
            pthread_mutex_unlock(&f->mu);
            reply(f, "OK REVIEW ON");
        } else if (!strcmp(a, "OFF")) {
            f->review = 0;
            pthread_mutex_unlock(&f->mu);
            reply(f, "OK REVIEW OFF");
        } else if (atoi(a) > 0) {
            int ms = atoi(a) > 60000 ? 60000 : atoi(a);
            f->review = 1;
            f->review_until = now_ms() + ms;
            pthread_mutex_unlock(&f->mu);
            reply(f, "OK REVIEW %d", ms);
        } else {
            pthread_mutex_unlock(&f->mu);
            reply(f, "ERR bad REVIEW argument");
        }
    } else if (!strcmp(line, "STATE?")) {
        pthread_mutex_unlock(&f->mu);
        reply(f, "OK STATE %s REVIEW=%d RELAYS=0x%X RAW=0", NAMES[st], rv, rv ? 3 : st == 1 ? 2 : st == 2 ? 1 : 0);
    } else if (!strcmp(line, "LEVEL?") && !f->o.old_firmware) {
        pthread_mutex_unlock(&f->mu);
        /* a level that wanders: a slow triangle between -27 and -9 dB, with some flutter */
        long long ms = now_ms();
        int ph = (int)(ms % 3000);
        double tri = (ph < 1500 ? ph : 3000 - ph) / 1500.0;
        reply(f, "OK LEVEL %.1f", -27.0 + 18.0 * tri + (double)((ms / 90) % 5 - 2) * 0.8);
    } else {
        pthread_mutex_unlock(&f->mu);
        reply(f, "ERR unknown command");
    }
}

static void *serve(void *arg)
{
    fakedock *f = arg;
    char buf[256];
    size_t len = 0;
    while (!f->quit) {
        struct pollfd p = { f->master, POLLIN, 0 };
        int r = poll(&p, 1, 20);
        long long now = now_ms();
        pthread_mutex_lock(&f->mu);
        if (f->review && now >= f->review_until) f->review = 0;
        if (f->o.watchdog_ms > 0 && (f->state != 0 || f->review) && now - f->last_cmd >= f->o.watchdog_ms) {
            f->state = 0;
            f->review = 0;
            f->watchdog_fired++;
        }
        pthread_mutex_unlock(&f->mu);
        if (r <= 0) continue;
        if (!(p.revents & POLLIN)) {           /* nobody has the slave open (yet) */
            struct timespec ts = { 0, 10000000L };
            nanosleep(&ts, NULL);
            continue;
        }
        ssize_t g = read(f->master, buf + len, sizeof buf - 1 - len);
        if (g <= 0) {
            struct timespec ts = { 0, 10000000L };
            nanosleep(&ts, NULL);
            continue;
        }
        len += (size_t)g;
        for (;;) {
            size_t i = 0;
            while (i < len && buf[i] != '\n' && buf[i] != '\r') i++;
            if (i >= len) break;
            buf[i] = 0;
            if (i > 0) handle(f, buf);
            memmove(buf, buf + i + 1, len - i - 1);
            len -= i + 1;
        }
        if (len >= sizeof buf - 1) len = 0;
    }
    return NULL;
}

fakedock *fakedock_create(const fakedock_options *o)
{
    fakedock *f = calloc(1, sizeof *f);
    if (!f) return NULL;
    if (o) f->o = *o;
    pthread_mutex_init(&f->mu, NULL);
    f->master = posix_openpt(O_RDWR | O_NOCTTY);
    char *name;
    if (f->master < 0 || grantpt(f->master) != 0 || unlockpt(f->master) != 0 || !(name = ptsname(f->master))) {
        if (f->master >= 0) close(f->master);
        free(f);
        return NULL;
    }
    snprintf(f->path, sizeof f->path, "%s", name);
    f->last_cmd = now_ms();
    if (pthread_create(&f->th, NULL, serve, f) != 0) {
        close(f->master);
        free(f);
        return NULL;
    }
    return f;
}

void fakedock_destroy(fakedock *f)
{
    if (!f) return;
    f->quit = 1;
    pthread_join(f->th, NULL);
    close(f->master);
    pthread_mutex_destroy(&f->mu);
    free(f);
}

const char *fakedock_path(const fakedock *f) { return f->path; }

int fakedock_commands(fakedock *f, char (*out)[48], int max)
{
    pthread_mutex_lock(&f->mu);
    int n = f->n_log;
    for (int i = 0; i < n && i < max; i++) snprintf(out[i], 48, "%s", f->log[i]);
    pthread_mutex_unlock(&f->mu);
    return n;
}

int fakedock_count(fakedock *f, const char *cmd)
{
    int c = 0;
    pthread_mutex_lock(&f->mu);
    if (!strcmp(cmd, "LEVEL?")) c = f->n_level;
    for (int i = 0; i < f->n_log; i++)
        if (!strcmp(f->log[i], cmd)) c++;
    pthread_mutex_unlock(&f->mu);
    return c;
}

int fakedock_saw_rec(fakedock *f)
{
    pthread_mutex_lock(&f->mu);
    int r = f->saw_rec;
    pthread_mutex_unlock(&f->mu);
    return r;
}

void fakedock_state(fakedock *f, char *name, int cap, int *review)
{
    pthread_mutex_lock(&f->mu);
    snprintf(name, (size_t)cap, "%s", NAMES[f->state]);
    if (review) *review = f->review;
    pthread_mutex_unlock(&f->mu);
}

void fakedock_set_fail(fakedock *f, const char *cmd)
{
    pthread_mutex_lock(&f->mu);
    snprintf(f->fail, sizeof f->fail, "%s", cmd ? cmd : "");
    pthread_mutex_unlock(&f->mu);
}

void fakedock_set_mute(fakedock *f, const char *cmd)
{
    pthread_mutex_lock(&f->mu);
    snprintf(f->mute, sizeof f->mute, "%s", cmd ? cmd : "");
    pthread_mutex_unlock(&f->mu);
}

void fakedock_set_ignore(fakedock *f, const char *cmd)
{
    pthread_mutex_lock(&f->mu);
    snprintf(f->ignore, sizeof f->ignore, "%s", cmd ? cmd : "");
    pthread_mutex_unlock(&f->mu);
}

int fakedock_watchdog_fired(fakedock *f)
{
    pthread_mutex_lock(&f->mu);
    int r = f->watchdog_fired;
    pthread_mutex_unlock(&f->mu);
    return r;
}
#endif
