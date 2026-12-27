/* Copy to tape: see to_tape.h. */
#include "to_tape.h"

#include <stdio.h>
#include <string.h>

static void push(to_tape *m, tt_action a)
{
    if (m->qn < TT_QUEUE) m->q[m->qn++] = a;
}

static void enter(to_tape *m, tt_state s, long long now)
{
    m->state = s;
    m->t_state = now;
}

const char *tt_blocked(const tt_check *c)
{
    if (!c->dock) return "no dock is connected";
    if (c->busy) return c->busy;
    if (!c->output) return "the dock's sound output is not there: is its USB socket plugged in?";
    if (!c->remote) return "set MAN " "\xC2\xB7" " REMOTE to REMOTE under On the recorder first";
    if (c->side != 'A' && c->side != 'B') return "choose the tape and side in the recorder";
    if (c->program_s < 0) return "measuring the sound" "\xE2\x80\xA6";
    if (c->program_s == 0) return "nothing to write: choose what to copy";
    if (c->room_s >= 0 && c->program_s > c->room_s) return "it is longer than what is left of the side";
    return NULL;
}

void tt_init(to_tape *m)
{
    memset(m, 0, sizeof *m);
    m->state = TT_IDLE;
}

int64_t tt_total(const tt_plan *p) { return p->leadin + p->header + p->gap + p->audio + p->tail; }

tt_phase tt_phase_at(const tt_plan *p, int64_t f, int64_t *into)
{
    int64_t part[4] = { p->leadin, p->header + p->gap, p->audio, p->tail };
    if (f < 0) f = 0;
    for (int k = 0; k < 4; k++) {
        if (f < part[k]) {
            if (into) *into = f;
            return (tt_phase)k;
        }
        f -= part[k];
    }
    if (into) *into = f;
    return TTP_END;
}

const char *tt_phase_name(tt_phase ph)
{
    static const char *const n[] = { "lead-in", "header", "sound", "tail", "end" };
    return n[ph];
}

const char *tt_state_name(tt_state s)
{
    static const char *const n[] = { "idle", "ask", "rec", "playing", "done", "cancelled", "failed" };
    return n[s];
}

int tt_running(const to_tape *m) { return m->state == TT_REC || m->state == TT_PLAYING; }

int tt_asking(const to_tape *m, long long now) { return m->state == TT_ASK && now < m->ask_until; }

int tt_press(to_tape *m, long long now, const tt_plan *plan)
{
    if (tt_running(m)) return -1;
    if (tt_asking(m, now) && plan && tt_total(plan) > 0) {
        /* the second press: REC records over the tape, and that was asked */
        m->plan = *plan;
        m->played = 0;
        m->rec_sent = 1;
        m->why[0] = 0;
        m->qn = 0;
        push(m, TTA_REC);
        enter(m, TT_REC, now);
        return 1;
    }
    m->qn = 0;
    m->why[0] = 0;
    m->rec_sent = 0;
    m->played = 0;
    enter(m, TT_ASK, now);
    m->ask_until = now + TT_CONFIRM_MS;
    return 0;
}

/* "0:42" */
static void mmss(char *out, size_t cap, double s)
{
    long t = (long)(s + 0.5);
    snprintf(out, cap, "%ld:%02ld", t / 60, t % 60);
}

void tt_written(const to_tape *m, char *out, size_t cap)
{
    const tt_plan *p = &m->plan;
    if (!m->rec_sent || m->played <= 0 || p->rate <= 0) {
        snprintf(out, cap, m->rec_sent ? "nothing but what REC wrote before the sound" : "nothing");
        return;
    }
    int64_t into = 0;
    tt_phase ph = tt_phase_at(p, m->played, &into);
    char a[24], b[24];
    switch (ph) {
    case TTP_LEADIN:
        snprintf(out, cap, "the silence before the sound only");
        break;
    case TTP_HEADER:
        snprintf(out, cap, "the lead-in and %s of the header (it will not read)", into >= p->header ? "all" : "part");
        break;
    case TTP_AUDIO:
        mmss(a, sizeof a, (double)into / p->rate);
        mmss(b, sizeof b, (double)p->audio / p->rate);
        snprintf(out, cap, "the lead-in, %s%s of the %s of sound", p->header ? "the header and " : "", a, b);
        break;
    default:
        snprintf(out, cap, "all of the sound%s", p->header ? ", after the header" : "");
        break;
    }
}

/* Ends a run: what has to be done, the state and why (with what got written). */
static void end_run(to_tape *m, long long now, tt_state s, const char *why, int stop_dock)
{
    if (!tt_running(m)) return;
    int playing = m->state == TT_PLAYING;
    if (playing) push(m, TTA_STOP_SOUND);
    if (stop_dock) push(m, TTA_STOP);
    char w[120];
    tt_written(m, w, sizeof w);
    snprintf(m->why, sizeof m->why, "%.70s; on the tape: %.119s", why && why[0] ? why : "stopped", w);
    enter(m, s, now);
}

void tt_tick(to_tape *m, long long now)
{
    switch (m->state) {
    case TT_ASK:
        if (now >= m->ask_until) enter(m, TT_IDLE, now);       /* not confirmed: nothing happened */
        break;
    case TT_REC:
        if (now - m->t_state >= TT_REC_WAIT_MS) end_run(m, now, TT_FAILED, "the dock did not say it pressed REC", 1);
        break;
    case TT_PLAYING:
        if (now - m->t_played >= TT_STALL_MS) end_run(m, now, TT_FAILED, "the sound stopped going to the dock", 1);
        break;
    default:
        break;
    }
}

void tt_rec_acked(to_tape *m, long long now)
{
    if (m->state != TT_REC) return;
    push(m, TTA_PLAY);
    enter(m, TT_PLAYING, now);
    m->t_played = now;
}

void tt_played(to_tape *m, long long now, int64_t frames)
{
    if (m->state != TT_PLAYING) return;
    if (frames > m->played) {
        m->played = frames;
        m->t_played = now;
    }
    if (m->played >= tt_total(&m->plan)) {
        m->played = tt_total(&m->plan);
        push(m, TTA_STOP_SOUND);
        push(m, TTA_STOP);
        enter(m, TT_DONE, now);
    }
}

void tt_sound_failed(to_tape *m, long long now, const char *why)
{
    end_run(m, now, TT_FAILED, why ? why : "the sound could not be played", 1);
}

void tt_dock_failed(to_tape *m, long long now, const char *why)
{
    end_run(m, now, TT_FAILED, why ? why : "the dock did not do what was asked", 1);
}

void tt_dock_lost(to_tape *m, long long now, const char *why)
{
    /* nothing can be pressed: the dock stops the recorder by itself when the computer goes away */
    end_run(m, now, TT_FAILED, why ? why : "the dock was lost", 0);
}

void tt_cancel(to_tape *m, long long now)
{
    if (m->state == TT_ASK) {
        enter(m, TT_IDLE, now);
        return;
    }
    end_run(m, now, TT_CANCELLED, "cancelled", 1);
}

tt_action tt_next(to_tape *m)
{
    if (m->qn == 0) return TTA_NONE;
    tt_action a = m->q[0];
    memmove(m->q, m->q + 1, (size_t)(m->qn - 1) * sizeof *m->q);
    m->qn--;
    return a;
}
