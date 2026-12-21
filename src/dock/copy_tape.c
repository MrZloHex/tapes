#include "copy_tape.h"

#include <stdio.h>
#include <string.h>

static void push(copy_tape *m, ct_action a)
{
    if (m->qn < CT_QUEUE) m->q[m->qn++] = a;
}

static void enter(copy_tape *m, ct_state s, long long now)
{
    m->state = s;
    m->t_state = now;
}

void ct_init(copy_tape *m)
{
    memset(m, 0, sizeof *m);
    m->state = CT_IDLE;
}

int ct_running(const copy_tape *m)
{
    return m->state == CT_REWIND || m->state == CT_SETTLE || m->state == CT_STARTING || m->state == CT_PLAY ||
           m->state == CT_COPYING;
}

const char *ct_state_name(ct_state s)
{
    static const char *const n[] = { "idle", "rewind", "settle", "starting", "play", "copying", "done", "cancelled", "failed" };
    return n[s];
}

int ct_start(copy_tape *m, long long now, long long rewind_ms)
{
    if (ct_running(m)) return -1;
    ct_init(m);
    m->rewind_ms = rewind_ms;
    if (rewind_ms > 0) {
        enter(m, CT_REWIND, now);
        m->t_refresh = now;
        push(m, CTA_REVIEW_ON);
    } else {
        enter(m, CT_SETTLE, now);
        push(m, CTA_STOP);
    }
    return 0;
}

/* The rewind is over: let go of REVIEW, press STOP. */
static void end_rewind(copy_tape *m, long long now)
{
    push(m, CTA_REVIEW_OFF);
    push(m, CTA_STOP);
    enter(m, CT_SETTLE, now);
}

void ct_rewind_done(copy_tape *m, long long now)
{
    if (m->state == CT_REWIND) end_rewind(m, now);
}

void ct_tick(copy_tape *m, long long now)
{
    switch (m->state) {
    case CT_REWIND:
        if (now - m->t_state >= m->rewind_ms) {
            end_rewind(m, now);
        } else if (now - m->t_refresh >= CT_REFRESH_MS) {
            m->t_refresh = now;
            push(m, CTA_REVIEW_ON);             /* the dock lets go of REVIEW after its own maximum */
        }
        break;
    case CT_SETTLE:
        if (now - m->t_state >= CT_SETTLE_MS) {
            push(m, CTA_START_RECORDING);
            enter(m, CT_STARTING, now);
        }
        break;
    default:
        break;
    }
}

void ct_recording_started(copy_tape *m, long long now, int ok, const char *why)
{
    if (m->state != CT_STARTING) return;
    if (!ok) {
        snprintf(m->why, sizeof m->why, "%s", why ? why : "the recording did not start");
        push(m, CTA_STOP);
        enter(m, CT_FAILED, now);
        return;
    }
    push(m, CTA_PLAY);
    enter(m, CT_PLAY, now);
}

void ct_play_acked(copy_tape *m, long long now)
{
    if (m->state == CT_PLAY) enter(m, CT_COPYING, now);
}

void ct_dock_failed(copy_tape *m, long long now, const char *why)
{
    if (!ct_running(m)) return;
    snprintf(m->why, sizeof m->why, "%s", why && why[0] ? why : "the dock did not do what was asked");
    push(m, CTA_STOP);                                  /* try to stop the recorder whatever happened */
    if (m->state == CT_PLAY) push(m, CTA_DISCARD_RECORDING);     /* it never played: this is silence */
    else if (m->state == CT_COPYING || m->state == CT_STARTING) push(m, CTA_STOP_RECORDING);
    enter(m, CT_FAILED, now);
}

void ct_recording_ended(copy_tape *m, long long now, int by_silence, const char *why)
{
    if (m->state != CT_COPYING && m->state != CT_STARTING && m->state != CT_PLAY) return;
    push(m, CTA_STOP);
    if (by_silence && m->state == CT_COPYING) {
        enter(m, CT_DONE, now);
    } else {
        snprintf(m->why, sizeof m->why, "%s", why ? why : "the recording ended");
        enter(m, CT_FAILED, now);
    }
}

void ct_dock_lost(copy_tape *m, long long now, const char *why)
{
    if (!ct_running(m)) return;
    snprintf(m->why, sizeof m->why, "%s", why ? why : "the dock was lost");
    /* the dock is gone: nothing can be pressed (it stops the recorder itself),
     * but what Tapes has recorded is kept */
    if (m->state == CT_COPYING || m->state == CT_STARTING || m->state == CT_PLAY) push(m, CTA_STOP_RECORDING);
    enter(m, CT_FAILED, now);
}

void ct_cancel(copy_tape *m, long long now)
{
    if (!ct_running(m)) return;
    if (m->state == CT_REWIND) push(m, CTA_REVIEW_OFF);
    push(m, CTA_STOP);
    if (m->state == CT_COPYING || m->state == CT_STARTING || m->state == CT_PLAY) push(m, CTA_STOP_RECORDING);
    snprintf(m->why, sizeof m->why, "cancelled");
    enter(m, CT_CANCELLED, now);
}

ct_action ct_next(copy_tape *m)
{
    if (m->qn == 0) return CTA_NONE;
    ct_action a = m->q[0];
    memmove(m->q, m->q + 1, (size_t)(m->qn - 1) * sizeof *m->q);
    m->qn--;
    return a;
}
