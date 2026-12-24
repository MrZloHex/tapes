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
    m->hear_ms = CT_HEAR_MS;
}

void ct_set_limits(copy_tape *m, long long hear_ms, long long max_ms)
{
    m->hear_ms = hear_ms > 0 ? hear_ms : CT_HEAR_MS;
    m->max_ms = max_ms > 0 ? max_ms : 0;
}

void ct_set_turn(copy_tape *m, long long turn_ms)
{
    m->turn_ms = turn_ms > 0 ? turn_ms : 0;
}

void ct_silence(copy_tape *m, long long now, long long rec_ms, long long silent_ms)
{
    if (m->state != CT_COPYING || !m->turn_ms || m->turned || !m->heard) return;
    if (rec_ms < m->turn_ms || silent_ms < CT_TURN_SILENCE_MS) return;
    m->turned = 1;
    push(m, CTA_TURN);
    enter(m, CT_COPYING, now);                  /* side B: its own wait for sound, its own length */
    m->heard = 0;
}

void ct_heard(copy_tape *m)
{
    if (m->state == CT_PLAY || m->state == CT_COPYING) m->heard = 1;
}

/* "1:05" for ms (whole seconds). */
static void mmss(char *out, size_t cap, long long ms)
{
    long long s = (ms + 500) / 1000;
    snprintf(out, cap, "%lld:%02lld", s / 60, s % 60);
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
    case CT_COPYING:
        /* the auto-stop needs sound first: without any, the recording would go on until the disk is full */
        if (!m->heard && m->turned && now - m->t_state >= m->hear_ms) {
            /* nothing on side B: a side recorded on one side only. Side A is kept, and that is the copy */
            long long s = (m->hear_ms + 500) / 1000;
            snprintf(m->why, sizeof m->why, "nothing was heard on side B for %lld s after the turn", s > 0 ? s : 1);
            push(m, CTA_STOP);
            push(m, CTA_STOP_RECORDING);
            enter(m, CT_DONE, now);
        } else if (!m->heard && now - m->t_state >= m->hear_ms) {
            long long s = (m->hear_ms + 500) / 1000;
            snprintf(m->why, sizeof m->why, "nothing was heard for %lld s after PLAY; check the cassette, the battery "
                     "and the cable", s > 0 ? s : 1);
            push(m, CTA_STOP);
            push(m, CTA_STOP_RECORDING);                /* kept: a very quiet side is still a side */
            enter(m, CT_FAILED, now);
        } else if (m->max_ms > 0 && now - m->t_state >= m->max_ms) {
            char t[24];
            mmss(t, sizeof t, m->max_ms);
            snprintf(m->why, sizeof m->why, "%s went by (the side and a margin) without the silence at its end; "
                     "what was recorded is kept", t);
            push(m, CTA_STOP);
            push(m, CTA_STOP_RECORDING);
            enter(m, CT_FAILED, now);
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

long long ct_copy_max_ms(double total_s, int margin_pct, int margin_min_s)
{
    if (!(total_s > 0) || total_s > 1e7) return 0;
    if (margin_pct < 0) margin_pct = 0;
    if (margin_min_s < 0) margin_min_s = 0;
    double margin = total_s * margin_pct / 100.0;
    if (margin < margin_min_s) margin = margin_min_s;
    return (long long)((total_s + margin) * 1000);
}
