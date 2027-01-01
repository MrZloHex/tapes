/* The dock: protocol, finding the port, the thread that talks to it, REC asking
 * twice and the copy-a-tape steps, against a pseudo-terminal that plays the
 * dock. No hardware. */
#define _POSIX_C_SOURCE 200809L
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <sys/stat.h>
#include "copy_tape.h"
#include "dock.h"
#include "fakedock.h"
#include "testutil.h"

static long long mono(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long long)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static void sleep_ms(int ms)
{
    struct timespec t = { ms / 1000, (long)(ms % 1000) * 1000000L };
    nanosleep(&t, NULL);
}

/* Waits up to ms for the dock status to satisfy cond. */
#define WAIT_FOR(d, st, ms, cond) \
    do { long long end_ = mono() + (ms); for (;;) { dock_get((d), &(st)); if ((cond) || mono() > end_) break; sleep_ms(10); } } while (0)

static void test_parse(void)
{
    dock_reply r;
    CHECK(dock_parse_reply("OK TAPES-DOCK 0.1.0", &r) == 0 && r.ok && r.is_dock && !strcmp(r.version, "0.1.0"));
    CHECK(dock_parse_reply("OK STATE PLAY", &r) == 0 && r.state == DOCK_POS_PLAY && !r.has_review);
    CHECK(dock_parse_reply("OK STATE REC REVIEW=1 RELAYS=0x3 RAW=0", &r) == 0 && r.state == DOCK_POS_REC && r.has_review && r.review);
    CHECK(dock_parse_reply("  ok state stop review=0", &r) != 0);                  /* the dock answers in capitals */
    CHECK(dock_parse_reply("OK STATE STOP REVIEW=0 RELAYS=0x0 RAW=0", &r) == 0 && r.state == DOCK_POS_STOP && !r.review);
    CHECK(dock_parse_reply("OK REVIEW ON", &r) == 0 && r.has_review && r.review && r.review_ms == 0);
    CHECK(dock_parse_reply("OK REVIEW OFF", &r) == 0 && r.has_review && !r.review);
    CHECK(dock_parse_reply("OK REVIEW 1500", &r) == 0 && r.review && r.review_ms == 1500);
    CHECK(dock_parse_reply("OK LEVEL -12.3", &r) == 0 && r.has_level);
    CHECK_NEAR(r.level_db, -12.3, 0.01);
    CHECK(dock_parse_reply("ERR unknown command", &r) == 0 && !r.ok && !strcmp(r.text, "unknown command"));
    CHECK(dock_parse_reply("ERR", &r) == 0 && !r.ok);
    CHECK(dock_parse_reply("OKAY", &r) != 0);
    CHECK(dock_parse_reply("hello", &r) != 0);
    CHECK(dock_parse_reply("", &r) != 0);
    CHECK(dock_parse_reply("OK", &r) == 0 && r.ok && !r.is_dock);

    char c[40];
    dock_command_line(DOCK_CMD_STOP, 0, c, sizeof c);
    CHECK(!strcmp(c, "STOP"));
    dock_command_line(DOCK_CMD_REVIEW_ON, 0, c, sizeof c);
    CHECK(!strcmp(c, "REVIEW ON"));
    dock_command_line(DOCK_CMD_REVIEW_MS, 99999, c, sizeof c);
    CHECK(!strcmp(c, "REVIEW 60000"));
    dock_command_line(DOCK_CMD_REVIEW_MS, 0, c, sizeof c);
    CHECK(!strcmp(c, "REVIEW 1"));
    dock_command_line(DOCK_CMD_REC, 0, c, sizeof c);
    CHECK(!strcmp(c, "REC"));
}

static void test_rec_guard(void)
{
    dock_rec_guard g = { 0 };
    CHECK(dock_rec_press(&g, 1000) == 0);                       /* the first press only asks */
    CHECK(dock_rec_armed(&g, 1000));
    CHECK(dock_rec_press(&g, 2000) == 1);                       /* the second confirms */
    CHECK(!dock_rec_armed(&g, 2000));
    CHECK(dock_rec_press(&g, 3000) == 0);                       /* every time: asks again */
    CHECK(!dock_rec_armed(&g, 3000 + DOCK_REC_CONFIRM_MS + 1));
    CHECK(dock_rec_press(&g, 3000 + DOCK_REC_CONFIRM_MS + 1) == 0);   /* too late: it asks again */
    dock_rec_disarm(&g);
    CHECK(dock_rec_press(&g, 20000) == 0);
}

/* The rewind by the recorder's counter: 2.70 counts a second after 0.84 s, to one count before 000. */
static void test_rewind_time(void)
{
    CHECK(dock_rewind_ms(0) == 0 && dock_rewind_ms(1) == 0 && dock_rewind_ms(-5) == 0);     /* at the start */
    CHECK(dock_rewind_ms(2) == 1210);                   /* one count: 0.37 s, and the 0.84 s before it moves */
    CHECK(dock_rewind_ms(9) == 3803 && dock_rewind_ms(80) == 30099);
    CHECK(dock_rewind_ms(90) == 33803);
    CHECK(dock_rewind_ms(293) == 108988);               /* 01:49 */
    CHECK(dock_rewind_ms(708) == 262692);               /* the end of a side of 30 minutes */
    for (int n = 2; n <= DOCK_COUNTER_MAX; n++) CHECK(dock_rewind_ms(n) > dock_rewind_ms(n - 1));
    /* never as long as from the counter itself to 000: it ends before the start of the tape */
    CHECK(dock_rewind_ms(293) < (int)((293 / DOCK_REW_COUNTS_S + DOCK_REW_DELAY_S) * 1000));

    /* the largest counter a side can believably show */
    CHECK(dock_counter_max(30) == 760 && dock_counter_max(15) == 400 && dock_counter_max(45) == 999);
    CHECK(dock_counter_max(0) == 760);
    CHECK(dock_counter_max(30) > DOCK_REW_SIDE30 && dock_counter_max(45) <= DOCK_COUNTER_MAX);

    /* a whole side, from its end */
    CHECK(dock_auto_rewind_s(30) == 263 && dock_auto_rewind_s(15) == 132 && dock_auto_rewind_s(45) == 395);
    CHECK(dock_auto_rewind_s(0) == 263);
    CHECK(dock_auto_rewind_s(30) * 1000 >= dock_rewind_ms(DOCK_REW_SIDE30));
}

/* ---- copy_tape ---- */

static int has(const ct_action *v, int n, ct_action a)
{
    for (int i = 0; i < n; i++)
        if (v[i] == a) return 1;
    return 0;
}

static int drain(copy_tape *m, ct_action *out, int cap)
{
    int n = 0;
    for (ct_action a; (a = ct_next(m)) != CTA_NONE;)
        if (n < cap) out[n++] = a;
    return n;
}

static void test_copy_happy(void)
{
    copy_tape m;
    ct_action v[16];
    ct_init(&m);
    CHECK(ct_start(&m, 0, 10000) == 0);
    CHECK(ct_start(&m, 0, 10000) == -1);                        /* one at a time */
    int n = drain(&m, v, 16);
    CHECK(n == 1 && v[0] == CTA_REVIEW_ON && m.state == CT_REWIND);
    ct_tick(&m, 5000);
    CHECK(drain(&m, v, 16) == 0 && m.state == CT_REWIND);       /* still rewinding */
    ct_tick(&m, 10000);
    n = drain(&m, v, 16);
    CHECK(n == 2 && v[0] == CTA_REVIEW_OFF && v[1] == CTA_STOP && m.state == CT_SETTLE);
    ct_tick(&m, 10500);
    CHECK(drain(&m, v, 16) == 0);                               /* the mechanism settles first */
    ct_tick(&m, 10000 + CT_SETTLE_MS);
    n = drain(&m, v, 16);
    CHECK(n == 1 && v[0] == CTA_START_RECORDING && m.state == CT_STARTING);
    ct_recording_started(&m, 11000, 1, NULL);
    n = drain(&m, v, 16);
    CHECK(n == 1 && v[0] == CTA_PLAY && m.state == CT_PLAY);     /* not copying until the dock says so */
    ct_recording_ended(&m, 11500, 1, NULL);                     /* silence before PLAY was confirmed: no side */
    CHECK(m.state == CT_FAILED);
    ct_init(&m);
    ct_start(&m, 0, 0);
    drain(&m, v, 16);
    ct_tick(&m, CT_SETTLE_MS);
    drain(&m, v, 16);
    ct_recording_started(&m, 11000, 1, NULL);
    drain(&m, v, 16);
    ct_play_acked(&m, 11100);
    CHECK(m.state == CT_COPYING);
    ct_tick(&m, 20000);
    ct_heard(&m);                                               /* the tape plays */
    ct_tick(&m, 600000);
    CHECK(drain(&m, v, 16) == 0 && m.state == CT_COPYING);      /* no limit given: waits as long as it takes */
    ct_recording_ended(&m, 601000, 1, NULL);                    /* the auto-stop */
    n = drain(&m, v, 16);
    CHECK(n == 1 && v[0] == CTA_STOP && m.state == CT_DONE && !ct_running(&m));
    CHECK(ct_start(&m, 700000, 0) == 0);                        /* and again: no rewind */
    n = drain(&m, v, 16);
    CHECK(n == 1 && v[0] == CTA_STOP && m.state == CT_SETTLE);
}

/* Copying ends by itself when nothing was heard after PLAY (no cassette, a flat battery, a loose
 * cable), and when the side's length (and a margin) went by without the auto-stop; both STOP the
 * dock and keep what was recorded. */
static void test_copy_limits(void)
{
    copy_tape m;
    ct_action v[16];
    for (int heard_early = 0; heard_early < 2; heard_early++) {
        ct_init(&m);
        ct_start(&m, 0, 0);
        ct_set_limits(&m, 0, 0);                                /* the usual: CT_HEAR_MS, no length limit */
        CHECK(m.hear_ms == CT_HEAR_MS && m.max_ms == 0);
        ct_heard(&m);                                           /* sound before recording counts for nothing */
        CHECK(!m.heard);
        drain(&m, v, 16);
        ct_tick(&m, CT_SETTLE_MS);
        drain(&m, v, 16);
        ct_recording_started(&m, 1000, 1, NULL);
        drain(&m, v, 16);
        if (heard_early) ct_heard(&m);                          /* heard before the dock's answer came */
        ct_play_acked(&m, 1100);
        ct_tick(&m, 1100 + CT_HEAR_MS - 1);
        CHECK(drain(&m, v, 16) == 0 && m.state == CT_COPYING);
        ct_tick(&m, 1100 + CT_HEAR_MS);
        int n = drain(&m, v, 16);
        if (heard_early) {
            CHECK(n == 0 && m.state == CT_COPYING);
        } else {
            CHECK(n == 2 && v[0] == CTA_STOP && v[1] == CTA_STOP_RECORDING && m.state == CT_FAILED);
            CHECK(strstr(m.why, "nothing was heard for 120 s after PLAY") && strstr(m.why, "cassette") &&
                  strstr(m.why, "battery") && strstr(m.why, "cable"));
        }
    }
    /* heard late enough: in time is in time */
    ct_init(&m);
    ct_start(&m, 0, 0);
    ct_set_limits(&m, 2000, 0);
    CHECK(m.hear_ms == 2000);
    drain(&m, v, 16);
    ct_tick(&m, CT_SETTLE_MS);
    ct_recording_started(&m, 1000, 1, NULL);
    ct_play_acked(&m, 1100);
    drain(&m, v, 16);
    ct_tick(&m, 2500);
    ct_heard(&m);
    ct_tick(&m, 9000);
    CHECK(drain(&m, v, 16) == 0 && m.state == CT_COPYING);
    ct_recording_ended(&m, 9100, 1, NULL);
    CHECK(m.state == CT_DONE);
    /* a minute of blank leader before the first sound is not a dead tape */
    ct_init(&m);
    ct_start(&m, 0, 0);
    ct_set_limits(&m, 0, 0);
    CHECK(CT_HEAR_MS >= 120000);
    drain(&m, v, 16);
    ct_tick(&m, CT_SETTLE_MS);
    ct_recording_started(&m, 1000, 1, NULL);
    ct_play_acked(&m, 1100);
    drain(&m, v, 16);
    for (long long t = 1100; t <= 1100 + 60000; t += 500) ct_tick(&m, t);
    CHECK(drain(&m, v, 16) == 0 && m.state == CT_COPYING);
    ct_heard(&m);
    ct_tick(&m, 1100 + CT_HEAR_MS + 1000);
    CHECK(drain(&m, v, 16) == 0 && m.state == CT_COPYING);
    /* the side's length and the margin */
    ct_init(&m);
    ct_start(&m, 0, 0);
    ct_set_limits(&m, 0, 33LL * 60 * 1000);
    drain(&m, v, 16);
    ct_tick(&m, CT_SETTLE_MS);
    ct_recording_started(&m, 1000, 1, NULL);
    ct_play_acked(&m, 1100);
    drain(&m, v, 16);
    ct_heard(&m);
    ct_tick(&m, 1100 + 33LL * 60 * 1000 - 1);
    CHECK(drain(&m, v, 16) == 0 && m.state == CT_COPYING);
    ct_tick(&m, 1100 + 33LL * 60 * 1000);
    int n = drain(&m, v, 16);
    CHECK(n == 2 && v[0] == CTA_STOP && v[1] == CTA_STOP_RECORDING && m.state == CT_FAILED);
    CHECK(strstr(m.why, "33:00 went by") && strstr(m.why, "kept"));
    ct_tick(&m, 99999999);                                      /* over: nothing more */
    CHECK(drain(&m, v, 16) == 0);
    /* a new copy starts with the usual limits and nothing heard */
    CHECK(ct_start(&m, 0, 0) == 0 && m.hear_ms == CT_HEAR_MS && m.max_ms == 0 && !m.heard);
}

/* Auto reverse from side A: a silence late enough on side A is the turn (no key, side B recorded
 * apart); B then has limits of its own, and nothing heard on B ends the copy as done. */
static void test_copy_turn(void)
{
    copy_tape m;
    ct_action v[16];
    ct_init(&m);
    ct_start(&m, 0, 0);
    ct_set_limits(&m, 0, 33LL * 60 * 1000);
    ct_set_turn(&m, 27LL * 60 * 1000);
    drain(&m, v, 16);
    ct_tick(&m, CT_SETTLE_MS);
    ct_recording_started(&m, 1000, 1, NULL);
    ct_play_acked(&m, 1100);
    drain(&m, v, 16);
    ct_silence(&m, 2000, 900, CT_TURN_SILENCE_MS);              /* nothing heard yet: the leader */
    CHECK(drain(&m, v, 16) == 0 && !m.turned);
    ct_heard(&m);
    ct_silence(&m, 600000, 10LL * 60 * 1000, 20000);            /* a long pause, early on side A */
    CHECK(drain(&m, v, 16) == 0 && !m.turned);
    ct_silence(&m, 1700000, 28LL * 60 * 1000, CT_TURN_SILENCE_MS - 1);    /* late, but short */
    CHECK(drain(&m, v, 16) == 0 && !m.turned);
    ct_silence(&m, 1700100, 28LL * 60 * 1000, CT_TURN_SILENCE_MS);        /* the turn */
    int n = drain(&m, v, 16);
    CHECK(n == 1 && v[0] == CTA_TURN && m.turned && m.state == CT_COPYING && !m.heard && m.t_state == 1700100);
    ct_silence(&m, 1700200, 1000, CT_TURN_SILENCE_MS * 2);      /* once only */
    CHECK(drain(&m, v, 16) == 0);
    /* side B's own length limit, counted from the turn */
    ct_heard(&m);
    ct_tick(&m, 1700100 + 33LL * 60 * 1000 - 1);
    CHECK(drain(&m, v, 16) == 0 && m.state == CT_COPYING);
    ct_recording_ended(&m, 1700100 + 20LL * 60 * 1000, 1, NULL);    /* side B's auto-stop */
    n = drain(&m, v, 16);
    CHECK(n == 1 && v[0] == CTA_STOP && m.state == CT_DONE && !m.why[0]);

    /* nothing on side B: done, side A kept, side B's empty recording ended */
    ct_init(&m);
    ct_start(&m, 0, 0);
    ct_set_limits(&m, 5000, 0);
    ct_set_turn(&m, 2000);
    ct_tick(&m, CT_SETTLE_MS);
    ct_recording_started(&m, 1000, 1, NULL);
    ct_play_acked(&m, 1100);
    ct_heard(&m);
    drain(&m, v, 16);
    ct_silence(&m, 9000, 8000, CT_TURN_SILENCE_MS);
    CHECK(drain(&m, v, 16) == 1 && m.turned);
    ct_tick(&m, 9000 + 5000 - 1);
    CHECK(drain(&m, v, 16) == 0);
    ct_tick(&m, 9000 + 5000);
    n = drain(&m, v, 16);
    CHECK(n == 2 && v[0] == CTA_STOP && v[1] == CTA_STOP_RECORDING && m.state == CT_DONE);
    CHECK(strstr(m.why, "nothing was heard on side B for 5 s") != NULL);

    /* no turn without auto reverse (one side) */
    ct_init(&m);
    ct_start(&m, 0, 0);
    ct_tick(&m, CT_SETTLE_MS);
    ct_recording_started(&m, 1000, 1, NULL);
    ct_play_acked(&m, 1100);
    ct_heard(&m);
    drain(&m, v, 16);
    ct_silence(&m, 99000000, 99000000, 20000);
    CHECK(drain(&m, v, 16) == 0 && !m.turned);
}

static void test_copy_long_rewind_and_hook(void)
{
    copy_tape m;
    ct_action v[16];
    ct_init(&m);
    ct_start(&m, 0, 150000);
    drain(&m, v, 16);
    int refreshes = 0;
    for (long long t = 1000; t < 150000; t += 1000) {
        ct_tick(&m, t);
        refreshes += drain(&m, v, 16);
    }
    CHECK(refreshes >= 5 && m.state == CT_REWIND);              /* REVIEW ON again before the dock lets go (60 s) */
    ct_rewind_done(&m, 70000);                                  /* the hook: the audio says it is over */
    int n = drain(&m, v, 16);
    CHECK(n == 2 && v[0] == CTA_REVIEW_OFF && v[1] == CTA_STOP && m.state == CT_SETTLE);
}

static void test_copy_cancel_everywhere(void)
{
    for (int stage = 0; stage < 4; stage++) {
        copy_tape m;
        ct_action v[16];
        ct_init(&m);
        ct_start(&m, 0, 1000);
        drain(&m, v, 16);
        if (stage >= 1) { ct_tick(&m, 1000); drain(&m, v, 16); }                        /* settle */
        if (stage >= 2) { ct_tick(&m, 1000 + CT_SETTLE_MS); drain(&m, v, 16); }         /* starting */
        if (stage >= 3) { ct_recording_started(&m, 3000, 1, NULL); drain(&m, v, 16); ct_play_acked(&m, 3100); }  /* copying */
        ct_cancel(&m, 5000);
        int n = drain(&m, v, 16);
        CHECK(m.state == CT_CANCELLED && !ct_running(&m));
        CHECK(has(v, n, CTA_STOP));
        CHECK((stage == 0) == has(v, n, CTA_REVIEW_OFF));
        CHECK((stage >= 2) == has(v, n, CTA_STOP_RECORDING));
        ct_tick(&m, 99999);
        CHECK(drain(&m, v, 16) == 0);                           /* nothing more happens */
    }
    copy_tape m;
    ct_init(&m);
    ct_cancel(&m, 0);
    CHECK(m.state == CT_IDLE && m.qn == 0);
}

static void test_copy_failures(void)
{
    copy_tape m;
    ct_action v[16];
    ct_init(&m);
    ct_start(&m, 0, 0);
    drain(&m, v, 16);
    ct_tick(&m, CT_SETTLE_MS);
    drain(&m, v, 16);
    ct_recording_started(&m, 1000, 0, "no sound input");        /* Tapes could not start */
    int n = drain(&m, v, 16);
    CHECK(m.state == CT_FAILED && n == 1 && v[0] == CTA_STOP && !strcmp(m.why, "no sound input"));

    ct_init(&m);
    ct_start(&m, 0, 0);
    drain(&m, v, 16);
    ct_tick(&m, CT_SETTLE_MS);
    drain(&m, v, 16);
    ct_recording_started(&m, 1000, 1, NULL);
    drain(&m, v, 16);
    ct_play_acked(&m, 1100);
    ct_recording_ended(&m, 2000, 0, "the disk is full");          /* ended for another reason than silence */
    n = drain(&m, v, 16);
    CHECK(m.state == CT_FAILED && n == 1 && v[0] == CTA_STOP);

    ct_init(&m);
    ct_start(&m, 0, 5000);
    drain(&m, v, 16);
    ct_dock_lost(&m, 100, "the dock was lost");
    n = drain(&m, v, 16);
    CHECK(m.state == CT_FAILED && n == 0);                      /* nothing to press: the dock stops itself */
    ct_init(&m);
    ct_start(&m, 0, 0);
    drain(&m, v, 16);
    ct_tick(&m, CT_SETTLE_MS);
    drain(&m, v, 16);
    ct_recording_started(&m, 1000, 1, NULL);
    drain(&m, v, 16);
    ct_play_acked(&m, 1100);
    ct_dock_lost(&m, 2000, "gone");
    n = drain(&m, v, 16);
    CHECK(m.state == CT_FAILED && n == 1 && v[0] == CTA_STOP_RECORDING);   /* what was copied is kept */
    ct_recording_ended(&m, 3000, 1, NULL);                      /* a late event changes nothing */
    CHECK(m.state == CT_FAILED);

    /* the dock did not do what was asked */
    ct_init(&m);                                                /* REVIEW ON refused */
    ct_start(&m, 0, 5000);
    drain(&m, v, 16);
    ct_dock_failed(&m, 100, "the dock says: relay fault");
    n = drain(&m, v, 16);
    CHECK(m.state == CT_FAILED && has(v, n, CTA_STOP) && !has(v, n, CTA_DISCARD_RECORDING) && !ct_running(&m));
    CHECK(strstr(m.why, "relay fault"));
    ct_init(&m);                                                /* PLAY refused: the recording is silence, thrown away */
    ct_start(&m, 0, 0);
    drain(&m, v, 16);
    ct_tick(&m, CT_SETTLE_MS);
    drain(&m, v, 16);
    ct_recording_started(&m, 1000, 1, NULL);
    drain(&m, v, 16);
    CHECK(m.state == CT_PLAY);
    ct_dock_failed(&m, 1200, "no reply from the dock to PLAY");
    n = drain(&m, v, 16);
    CHECK(m.state == CT_FAILED && has(v, n, CTA_STOP) && has(v, n, CTA_DISCARD_RECORDING) && !has(v, n, CTA_STOP_RECORDING));
    ct_init(&m);                                                /* later: what was copied is kept */
    ct_start(&m, 0, 0);
    drain(&m, v, 16);
    ct_tick(&m, CT_SETTLE_MS);
    drain(&m, v, 16);
    ct_recording_started(&m, 1000, 1, NULL);
    drain(&m, v, 16);
    ct_play_acked(&m, 1100);
    ct_dock_failed(&m, 9000, "x");
    n = drain(&m, v, 16);
    CHECK(m.state == CT_FAILED && has(v, n, CTA_STOP) && has(v, n, CTA_STOP_RECORDING) && !has(v, n, CTA_DISCARD_RECORDING));
}

/* Whatever happens, the machine only asks for the actions it has: there is no
 * REC among them (CTA_* is the whole list the host executes), every run that
 * pressed anything ends with STOP, and it always ends. */
static void test_copy_never_rec(void)
{
    uint32_t seed = 99;
    for (int run = 0; run < 400; run++) {
        copy_tape m;
        ct_init(&m);
        long long t = 0;
        int pressed = 0, last_dock = -1;
        for (int step = 0; step < 60; step++) {
            seed = seed * 1664525u + 1013904223u;
            int r = (int)(seed >> 24) % 12;
            t += 300 + (long long)((seed >> 8) & 1023) * 20;
            if (r == 0 && !ct_running(&m)) ct_start(&m, t, (long long)((seed >> 12) & 3) * 3000);
            else if (r == 1) ct_cancel(&m, t);
            else if (r == 2) ct_recording_started(&m, t, (seed >> 20) & 1, "x");
            else if (r == 3) ct_recording_ended(&m, t, (seed >> 20) & 1, "x");
            else if (r == 4) ct_dock_lost(&m, t, "x");
            else if (r == 5) ct_rewind_done(&m, t);
            else if (r == 6) ct_play_acked(&m, t);
            else if (r == 8 && ((seed >> 21) & 1)) ct_heard(&m);
            else if (r == 9 && ((seed >> 21) & 7) == 0) ct_set_limits(&m, 1000 + (long long)((seed >> 4) & 7) * 1000,
                                                                       (long long)((seed >> 7) & 3) * 20000);
            else if (r == 7 && ((seed >> 22) & 3) == 0) ct_dock_failed(&m, t, "x");
            else ct_tick(&m, t);
            for (ct_action a; (a = ct_next(&m)) != CTA_NONE;) {
                CHECK(a >= CTA_REVIEW_ON && a <= CTA_DISCARD_RECORDING);
                if (a == CTA_REVIEW_ON || a == CTA_PLAY) pressed = 1;
                if (a == CTA_STOP) pressed = 0;
                if (a == CTA_REVIEW_ON || a == CTA_REVIEW_OFF || a == CTA_PLAY || a == CTA_STOP) last_dock = (int)a;
            }
        }
        if (ct_running(&m)) ct_cancel(&m, t + 1);
        for (ct_action a; (a = ct_next(&m)) != CTA_NONE;)
            if (a == CTA_STOP) pressed = 0;
        (void)last_dock;
        CHECK(!pressed || m.state == CT_FAILED);                /* a lost dock cannot be told to STOP */
        CHECK(!ct_running(&m));
    }
}

/* ---- the dock thread against a pseudo-terminal ---- */

static int log_has(fakedock *f, const char *cmd) { return fakedock_count(f, cmd); }

static void test_find(void)
{
    fakedock_options deaf = { .deaf = 1 };
    fakedock *a = fakedock_create(&deaf), *b = fakedock_create(NULL);
    CHECK(a && b);
    if (!a || !b) return;
    char version[32] = "";
    size_t tried = 0;
    const char *paths[4] = { "/nonexistent/ttyACM9", "/dev/null", fakedock_path(a), fakedock_path(b) };
    int k = dock_find(paths, 4, 150, version, sizeof version, &tried, NULL);
    CHECK(k == 3);                                              /* the one that answers PING, not the first */
    CHECK(tried == 4);
    CHECK(!strcmp(version, "0.1.0"));
    CHECK(log_has(a, "PING") >= 1);                             /* the silent one was asked, and ignored */
    const char *only[2] = { fakedock_path(a), "/dev/null" };
    CHECK(dock_find(only, 2, 150, NULL, 0, &tried, NULL) == -1);
    CHECK(tried == 2);
    volatile int quit = 1;
    CHECK(dock_find(paths, 4, 150, NULL, 0, &tried, &quit) == -1 && tried == 0);
    fakedock_destroy(a);
    fakedock_destroy(b);
}

typedef struct { int n; } counter;
static void on_change(void *ctx) { ((counter *)ctx)->n++; }

static void test_dock_thread(void)
{
    fakedock *f = fakedock_create(NULL);
    fakedock_options deaf = { .deaf = 1 };
    fakedock *dead = fakedock_create(&deaf);
    CHECK(f && dead);
    if (!f || !dead) return;
    const char *ports[2] = { fakedock_path(dead), fakedock_path(f) };
    counter ch = { 0 };
    dock_options o = { .ports = ports, .n_ports = 2, .rescan_ms = 100, .keepalive_ms = 100, .on_change = on_change, .ctx = &ch };
    dock *d = dock_create(&o);
    CHECK(d != NULL);
    dock_status st;
    dock_get(d, &st);
    CHECK(!st.connected && st.searched[0]);                     /* says where it looks */
    CHECK(dock_send(d, DOCK_CMD_PLAY, 0) == -1);                /* nothing to send to yet */
    WAIT_FOR(d, st, 3000, st.connected && st.pressed_known);
    CHECK(st.connected && !strcmp(st.port, fakedock_path(f)));  /* the PING-confirmed port */
    CHECK(!strcmp(st.version, "0.1.0"));
    CHECK(st.pressed == DOCK_POS_STOP && !st.review);
    CHECK(ch.n > 0);

    /* commands run off this thread and the replies come back as status */
    long long t0 = mono();
    CHECK(dock_send(d, DOCK_CMD_REVIEW_ON, 0) > 0);
    CHECK(mono() - t0 < 50);
    WAIT_FOR(d, st, 2000, st.review);
    CHECK(st.review);
    CHECK(dock_send(d, DOCK_CMD_PLAY, 0) > 0);
    WAIT_FOR(d, st, 2000, st.pressed == DOCK_POS_PLAY && !st.review);
    CHECK(st.pressed == DOCK_POS_PLAY && !st.review);

    /* while PLAY is held it is PINGed, and the dock's watchdog never fires */
    int pings = log_has(f, "PING");
    sleep_ms(700);
    for (int k = 0; k < 230 && log_has(f, "PING") < pings + 4; k++) sleep_ms(10);   /* a slow machine */
    CHECK(log_has(f, "PING") >= pings + 4);
    CHECK(log_has(f, "STATE?") >= 2);

    CHECK(dock_send(d, DOCK_CMD_STOP, 0) > 0);
    WAIT_FOR(d, st, 2000, st.pressed == DOCK_POS_STOP);
    CHECK(st.pressed == DOCK_POS_STOP);
    CHECK(!fakedock_saw_rec(f));

    /* the dock goes away: the status says so, nothing blocks */
    CHECK(dock_send(d, DOCK_CMD_PLAY, 0) > 0);
    WAIT_FOR(d, st, 2000, st.pressed == DOCK_POS_PLAY);
    fakedock_destroy(f);
    WAIT_FOR(d, st, 3000, !st.connected);
    CHECK(!st.connected && st.error[0] && !st.port[0]);
    t0 = mono();
    dock_destroy(d);
    CHECK(mono() - t0 < 1500);
    fakedock_destroy(dead);
}

static void test_dock_stop_on_destroy(void)
{
    fakedock *f = fakedock_create(NULL);
    CHECK(f != NULL);
    if (!f) return;
    const char *ports[1] = { fakedock_path(f) };
    dock_options o = { .ports = ports, .n_ports = 1, .rescan_ms = 100, .keepalive_ms = 100 };
    dock *d = dock_create(&o);
    dock_status st;
    WAIT_FOR(d, st, 3000, st.connected && st.pressed_known);
    dock_send(d, DOCK_CMD_PLAY, 0);
    WAIT_FOR(d, st, 2000, st.pressed == DOCK_POS_PLAY);
    char name[8];
    fakedock_state(f, name, sizeof name, NULL);
    CHECK(!strcmp(name, "PLAY"));
    dock_destroy(d);                                            /* the program quits: the recorder is stopped */
    fakedock_state(f, name, sizeof name, NULL);
    CHECK(!strcmp(name, "STOP"));
    CHECK(log_has(f, "STOP") >= 1);
    fakedock_destroy(f);
}

/* While the dock's firmware is updated: STOP, the port let go of, nothing looked for (not an error);
 * then found again at once. */
static void test_dock_pause(void)
{
    fakedock *f = fakedock_create(NULL);
    CHECK(f != NULL);
    if (!f) return;
    const char *ports[1] = { fakedock_path(f) };
    dock_options o = { .ports = ports, .n_ports = 1, .rescan_ms = 100, .keepalive_ms = 100 };
    dock *d = dock_create(&o);
    dock_status st;
    WAIT_FOR(d, st, 3000, st.connected && st.pressed_known);
    dock_send(d, DOCK_CMD_PLAY, 0);
    WAIT_FOR(d, st, 2000, st.pressed == DOCK_POS_PLAY);
    dock_pause(d, "the dock's firmware is being updated");
    WAIT_FOR(d, st, 2000, !st.connected);
    CHECK(st.paused && !strcmp(st.paused_why, "the dock's firmware is being updated") && !st.error[0]);
    char name[8];
    fakedock_state(f, name, sizeof name, NULL);
    CHECK(!strcmp(name, "STOP"));                               /* the recorder is not left running */
    CHECK(dock_send(d, DOCK_CMD_PLAY, 0) == -1);
    int pings = fakedock_count(f, "PING");
    sleep_ms(400);                                              /* four rescans' time: none */
    CHECK(fakedock_count(f, "PING") == pings);
    dock_get(d, &st);
    CHECK(!st.connected && st.paused);
    dock_pause(d, NULL);
    WAIT_FOR(d, st, 2000, st.connected);
    CHECK(!st.paused && !st.paused_why[0]);
    dock_destroy(d);
    fakedock_destroy(f);
}

static void test_dock_errors(void)
{
    fakedock_options fo = { .fail = "PLAY", .slow = "REVIEW ON" };
    fakedock *f = fakedock_create(&fo);
    CHECK(f != NULL);
    if (!f) return;
    const char *ports[1] = { fakedock_path(f) };
    dock_options o = { .ports = ports, .n_ports = 1, .rescan_ms = 100, .keepalive_ms = 5000 };
    dock *d = dock_create(&o);
    dock_status st;
    WAIT_FOR(d, st, 3000, st.connected && st.pressed_known);
    CHECK(st.connected);
    dock_send(d, DOCK_CMD_PLAY, 0);
    WAIT_FOR(d, st, 2000, strstr(st.error, "relay fault"));
    CHECK(strstr(st.error, "relay fault") != NULL);             /* an ERR reply is shown */
    CHECK(st.pressed == DOCK_POS_STOP);
    dock_send(d, DOCK_CMD_REVIEW_ON, 0);                        /* the reply comes after the 500 ms limit */
    WAIT_FOR(d, st, 2000, strstr(st.error, "no reply"));
    CHECK(strstr(st.error, "no reply") != NULL && st.connected);
    dock_send(d, DOCK_CMD_STOP, 0);                             /* the late "OK REVIEW ON" is not its answer */
    WAIT_FOR(d, st, 2000, st.pressed == DOCK_POS_STOP && !st.error[0]);
    CHECK(st.pressed == DOCK_POS_STOP && !st.error[0]);
    dock_destroy(d);
    fakedock_destroy(f);
}

/* Tickets: a command is done when the dock answered with the matching state; ERR, silence and
 * a stale reply for an earlier command are failures or are skipped, and STOP is retried. */
static void test_tickets(void)
{
    fakedock_options fo = { .fail = "REC", .slow = "PLAY", .fail_first_stops = 2 };
    fakedock *f = fakedock_create(&fo);
    CHECK(f != NULL);
    if (!f) return;
    const char *ports[1] = { fakedock_path(f) };
    dock_options o = { .ports = ports, .n_ports = 1, .rescan_ms = 100, .keepalive_ms = 5000 };
    dock *d = dock_create(&o);
    dock_status st;
    WAIT_FOR(d, st, 3000, st.connected && st.pressed_known);

    long t1 = dock_send(d, DOCK_CMD_REVIEW_ON, 0);
    CHECK(t1 > 0);
    WAIT_FOR(d, st, 2000, st.done_seq >= t1);
    CHECK(st.done_seq >= t1 && st.failed_seq == 0 && st.review);

    long t2 = dock_send(d, DOCK_CMD_REC, 0);                    /* ERR: a failure with the dock's words */
    WAIT_FOR(d, st, 2000, st.done_seq >= t2);
    CHECK(st.failed_seq == t2 && strstr(st.failed_text, "relay fault"));

    long t3 = dock_send(d, DOCK_CMD_PLAY, 0);                   /* answered after the 500 ms limit */
    WAIT_FOR(d, st, 3000, st.done_seq >= t3);
    CHECK(st.failed_seq == t3 && strstr(st.failed_text, "no reply"));
    long t4 = dock_send(d, DOCK_CMD_STOP, 0);                   /* the late "OK STATE PLAY" is not STOP's answer;  */
    WAIT_FOR(d, st, 4000, st.done_seq >= t4);                   /* the first two STOPs get ERR and are retried */
    CHECK(st.failed_seq == t3 && st.pressed == DOCK_POS_STOP && !st.review);
    char name[8];
    int rv;
    fakedock_state(f, name, sizeof name, &rv);
    CHECK(!strcmp(name, "STOP") && !rv);
    CHECK(fakedock_count(f, "STOP") >= 3);

    dock_destroy(d);
    fakedock_destroy(f);

    /* the port goes away with commands waiting: their tickets fail */
    f = fakedock_create(NULL);
    ports[0] = fakedock_path(f);
    d = dock_create(&o);
    WAIT_FOR(d, st, 3000, st.connected && st.pressed_known);
    fakedock_destroy(f);
    long t5 = dock_send(d, DOCK_CMD_PLAY, 0);
    WAIT_FOR(d, st, 3000, !st.connected);
    CHECK(!st.connected && (t5 < 0 || st.failed_seq >= t5));
    dock_destroy(d);
}

static void test_firmware_watchdog_model(void)
{
    /* what the firmware does (firmware/README.md): STOP when nothing was heard for the
     * watchdog time while not STOP; the dock's PING every 1.5 s keeps it quiet */
    fakedock_options fo = { .watchdog_ms = 400 };
    fakedock *f = fakedock_create(&fo);
    CHECK(f != NULL);
    if (!f) return;
    const char *ports[1] = { fakedock_path(f) };
    dock_options o = { .ports = ports, .n_ports = 1, .rescan_ms = 100, .keepalive_ms = 150 };
    dock *d = dock_create(&o);
    dock_status st;
    WAIT_FOR(d, st, 3000, st.connected && st.pressed_known);
    dock_send(d, DOCK_CMD_PLAY, 0);
    sleep_ms(1200);
    char name[8];
    fakedock_state(f, name, sizeof name, NULL);
    CHECK(!strcmp(name, "PLAY") && fakedock_watchdog_fired(f) == 0);
    dock_destroy(d);
    fakedock_destroy(f);
}

/* The level (LEVEL?): asked only while watched, about four times a second, and never at the cost of a
 * command; a firmware without it, or one that does not answer it, is no failure of the dock. */
static void test_level(void)
{
    fakedock *f = fakedock_create(NULL);
    CHECK(f != NULL);
    if (!f) return;
    const char *ports[1] = { fakedock_path(f) };
    dock_options o = { .ports = ports, .n_ports = 1, .rescan_ms = 100 };
    dock *d = dock_create(&o);
    dock_status st;
    WAIT_FOR(d, st, 3000, st.connected && st.pressed_known);
    CHECK(st.connected);
    sleep_ms(400);
    dock_get(d, &st);
    CHECK(fakedock_count(f, "LEVEL?") == 0 && !st.has_level);     /* not watched: not asked */
    dock_watch_level(d, 1);
    WAIT_FOR(d, st, 1000, st.has_level);
    CHECK(st.has_level && st.level_db < -5 && st.level_db > -30);
    int n0 = fakedock_count(f, "LEVEL?");
    sleep_ms(1000);
    int n = fakedock_count(f, "LEVEL?") - n0;
    CHECK(n >= 3 && n <= 6);
    /* commands go first: PLAY and STOP are acknowledged at once while the level is asked for */
    for (int k = 0; k < 4; k++) {
        long long t0 = mono();
        long t = dock_send(d, k % 2 ? DOCK_CMD_STOP : DOCK_CMD_PLAY, 0);
        WAIT_FOR(d, st, 2000, st.done_seq >= t);
        CHECK(st.done_seq >= t && st.failed_seq < t && mono() - t0 < 150);
        sleep_ms(90 + 37 * k);
    }
    CHECK(fakedock_count(f, "PLAY") == 2 && st.pressed == DOCK_POS_STOP && !st.error[0]);
    dock_watch_level(d, 0);
    dock_get(d, &st);
    CHECK(!st.has_level);
    sleep_ms(100);
    n0 = fakedock_count(f, "LEVEL?");
    sleep_ms(600);
    CHECK(fakedock_count(f, "LEVEL?") == n0);                        /* off: no more */
    dock_destroy(d);
    fakedock_destroy(f);

    /* a firmware that refuses LEVEL?: asked once, no error, still connected */
    fakedock_options fo = { .fail = "LEVEL?" };
    f = fakedock_create(&fo);
    ports[0] = fakedock_path(f);
    d = dock_create(&o);
    WAIT_FOR(d, st, 3000, st.connected && st.pressed_known);
    dock_watch_level(d, 1);
    WAIT_FOR(d, st, 1000, st.level_unsupported);
    sleep_ms(600);
    dock_get(d, &st);
    CHECK(st.connected && st.level_unsupported && !st.has_level && !st.error[0] && !st.last_error[0]);
    CHECK(fakedock_count(f, "LEVEL?") == 1);
    dock_destroy(d);
    fakedock_destroy(f);

    /* one that never answers it: no error, the dock is not lost, the asking pauses, commands still go */
    fakedock_options fm = { .mute = "LEVEL?" };
    f = fakedock_create(&fm);
    ports[0] = fakedock_path(f);
    dock_options ok = { .ports = ports, .n_ports = 1, .rescan_ms = 100, .keepalive_ms = 200 };
    d = dock_create(&ok);
    WAIT_FOR(d, st, 3000, st.connected && st.pressed_known);
    dock_watch_level(d, 1);
    long t = dock_send(d, DOCK_CMD_PLAY, 0);                        /* the keepalive runs while PLAY is held */
    sleep_ms(2500);
    dock_get(d, &st);
    CHECK(st.connected && !st.has_level && !st.error[0] && st.done_seq >= t && st.failed_seq < t);
    n = fakedock_count(f, "LEVEL?");
    CHECK(n >= 3 && n <= 7);                                         /* three, a 2 s pause, then again */
    long long t0 = mono();
    t = dock_send(d, DOCK_CMD_STOP, 0);
    WAIT_FOR(d, st, 2000, st.done_seq >= t);
    CHECK(st.failed_seq < t && mono() - t0 < 150 && st.pressed == DOCK_POS_STOP);
    dock_destroy(d);
    fakedock_destroy(f);
}

/* A poll a command cuts short: the late answer to it is not the command's. An old firmware answers
 * LEVEL? with "ERR unknown command" (and an ERR names no command): that must not fail the PLAY that
 * cut the LEVEL? short. */
static void test_cut_poll_late_err(void)
{
    for (int run = 0; run < 3; run++) {
        fakedock_options fo = { .old_firmware = 1, .slow = "LEVEL?", .slow_ms = 60 };   /* well in the 150 ms wait */
        fakedock *f = fakedock_create(&fo);
        CHECK(f != NULL);
        if (!f) return;
        const char *ports[1] = { fakedock_path(f) };
        dock_options o = { .ports = ports, .n_ports = 1, .rescan_ms = 100, .keepalive_ms = 5000 };
        dock *d = dock_create(&o);
        dock_status st;
        WAIT_FOR(d, st, 3000, st.connected && st.pressed_known);
        dock_watch_level(d, 1);
        long long end = mono() + 2000;
        while (fakedock_count(f, "LEVEL?") < 1 && mono() < end) {}      /* the LEVEL? is out, its ERR to come */
        long t = dock_send(d, run == 1 ? DOCK_CMD_REVIEW_ON : DOCK_CMD_PLAY, 0);
        WAIT_FOR(d, st, 2000, st.done_seq >= t);
        CHECK(t > 0 && st.done_seq >= t && st.failed_seq < t && !st.error[0]);
        CHECK(run == 1 ? st.review : st.pressed == DOCK_POS_PLAY);
        WAIT_FOR(d, st, 6000, st.level_unsupported);                    /* asked again later, and refused */
        CHECK(st.level_unsupported && st.connected && !st.error[0]);
        /* a real ERR to a command is still the command's */
        fakedock_set_fail(f, "STOP");
        t = dock_send(d, DOCK_CMD_STOP, 0);
        WAIT_FOR(d, st, 4000, st.done_seq >= t);
        CHECK(st.failed_seq == t && st.stop_failed_seq == t && strstr(st.stop_failed_text, "STOP was not obeyed"));
        fakedock_set_fail(f, NULL);
        long t2 = dock_send(d, DOCK_CMD_PLAY, 0);                       /* a later failure is not STOP's */
        fakedock_set_fail(f, "PLAY");
        WAIT_FOR(d, st, 2000, st.done_seq >= t2);
        CHECK(st.stop_failed_seq == t);
        fakedock_set_fail(f, NULL);
        dock_destroy(d);
        fakedock_destroy(f);
    }
}

/* The keepalive gives way to a command: a PING the dock does not answer does not hold a STOP back
 * for its whole wait, and is no failure of the dock (the STATE? that follows it answers). */
/* An old firmware that answers LEVEL? ("ERR unknown command") later than the LEVEL? wait: each ERR
 * comes in the next exchange's wait, as an answer owed. It still says there is no LEVEL? here (it
 * was never found out before: every LEVEL? timed out and swallowed the one before it, seen on a slow
 * macOS runner); a command's own ERR stays the command's. */
static void test_level_late_err(void)
{
    fakedock_options fo = { .old_firmware = 1, .slow = "LEVEL?", .slow_ms = 220 };   /* past the 150 ms wait */
    fakedock *f = fakedock_create(&fo);
    CHECK(f != NULL);
    if (!f) return;
    const char *ports[1] = { fakedock_path(f) };
    dock_options o = { .ports = ports, .n_ports = 1, .rescan_ms = 100, .keepalive_ms = 5000 };
    dock *d = dock_create(&o);
    dock_status st;
    WAIT_FOR(d, st, 3000, st.connected && st.pressed_known);
    dock_watch_level(d, 1);
    WAIT_FOR(d, st, 4000, st.level_unsupported);
    CHECK(st.level_unsupported && st.connected && !st.error[0] && st.level_answered == 0 && !st.has_level);
    sleep_ms(500);                                                  /* the last one may still be on its way to the dock: counted too */
    int asked = fakedock_count(f, "LEVEL?");
    sleep_ms(600);
    CHECK(fakedock_count(f, "LEVEL?") == asked);                    /* not asked again */
    long t = dock_send(d, DOCK_CMD_PLAY, 0);
    WAIT_FOR(d, st, 3000, st.done_seq >= t);
    CHECK(t > 0 && st.failed_seq < t && st.pressed == DOCK_POS_PLAY && !st.error[0]);
    fakedock_set_fail(f, "STOP");
    t = dock_send(d, DOCK_CMD_STOP, 0);
    WAIT_FOR(d, st, 4000, st.done_seq >= t);
    CHECK(st.failed_seq == t && st.stop_failed_seq == t);
    fakedock_set_fail(f, NULL);
    dock_destroy(d);
    fakedock_destroy(f);
}

static void test_keepalive_cut(void)
{
    fakedock *f = fakedock_create(NULL);
    CHECK(f != NULL);
    if (!f) return;
    const char *ports[1] = { fakedock_path(f) };
    dock_options o = { .ports = ports, .n_ports = 1, .rescan_ms = 100, .keepalive_ms = 100 };
    dock *d = dock_create(&o);
    dock_status st;
    WAIT_FOR(d, st, 3000, st.connected && st.pressed_known);
    fakedock_set_mute(f, "PING");                                       /* found it; from now on PING says nothing */
    long t = dock_send(d, DOCK_CMD_PLAY, 0);
    WAIT_FOR(d, st, 2000, st.done_seq >= t);
    CHECK(st.pressed == DOCK_POS_PLAY);
    int fast = 0;
    for (int k = 0; k < 4; k++) {
        int pings = fakedock_count(f, "PING");
        long long end = mono() + 3000;
        while (fakedock_count(f, "PING") == pings && mono() < end) sleep_ms(1);   /* a PING waits for its answer */
        sleep_ms(20);
        long long t0 = mono();
        t = dock_send(d, k % 2 ? DOCK_CMD_PLAY : DOCK_CMD_STOP, 0);
        WAIT_FOR(d, st, 2000, st.done_seq >= t);
        CHECK(st.done_seq >= t && st.failed_seq < t);
        if (mono() - t0 < 300) fast++;                                  /* not after the PING's 500 ms */
    }
    CHECK(fast >= 3);
    sleep_ms(1500);                                                     /* unanswered PINGs: still connected */
    dock_get(d, &st);
    CHECK(st.connected && st.pressed == DOCK_POS_PLAY);
    /* a PING that gave way is not one that went unanswered: the PING line counts only the others */
    /* (+1: the PING that may be on its way, counted here and not yet read there) */
    CHECK(st.f_ping.count - st.f_ping.answered + fast <= fakedock_count(f, "PING") + 1);
    dock_destroy(d);
    fakedock_destroy(f);
}

/* A LEVEL? a command cut short is neither answered nor not: the Dock log's LEVEL? line counts only
 * the ones that had their whole wait. */
static void test_level_cut_not_missed(void)
{
    fakedock_options fo = { .mute = "LEVEL?" };
    fakedock *f = fakedock_create(&fo);
    CHECK(f != NULL);
    if (!f) return;
    const char *ports[1] = { fakedock_path(f) };
    dock_options o = { .ports = ports, .n_ports = 1, .rescan_ms = 100, .keepalive_ms = 5000 };
    dock *d = dock_create(&o);
    dock_status st;
    WAIT_FOR(d, st, 3000, st.connected && st.pressed_known);
    dock_watch_level(d, 1);
    for (int k = 0; k < 12; k++) {
        int n = fakedock_count(f, "LEVEL?");
        long long end = mono() + 3000;
        while (fakedock_count(f, "LEVEL?") == n && mono() < end) sleep_ms(1);   /* a LEVEL? waits for its answer */
        long t = dock_send(d, k % 2 ? DOCK_CMD_STOP : DOCK_CMD_PLAY, 0);
        WAIT_FOR(d, st, 2000, st.done_seq >= t);
        CHECK(st.done_seq >= t && st.failed_seq < t);
    }
    dock_watch_level(d, 0);
    sleep_ms(300);
    dock_get(d, &st);
    CHECK(st.level_asked > st.f_level.count);                         /* some were cut short ... */
    CHECK(st.f_level.count - st.f_level.answered == st.level_missed); /* ... and are not counted as missed */
    for (int i = 0; i < dock_log_count(&st.log); i++)               /* nor logged */
        CHECK(strcmp(dock_log_at(&st.log, i)->what, "LEVEL?") != 0);
    dock_destroy(d);
    fakedock_destroy(f);
}

/* A command whose own answer came but was not the one asked for owes nothing: the ERR to the next
 * command is that command's, not taken for a late answer. */
static void test_wrong_answer_owes_nothing(void)
{
    fakedock *f = fakedock_create(NULL);
    CHECK(f != NULL);
    if (!f) return;
    const char *ports[1] = { fakedock_path(f) };
    dock_options o = { .ports = ports, .n_ports = 1, .rescan_ms = 100, .keepalive_ms = 5000 };
    dock *d = dock_create(&o);
    dock_status st;
    WAIT_FOR(d, st, 3000, st.connected && st.pressed_known);
    fakedock_set_ignore(f, "PLAY");                                     /* "OK STATE STOP" to PLAY */
    long t = dock_send(d, DOCK_CMD_PLAY, 0);
    WAIT_FOR(d, st, 3000, st.done_seq >= t);
    /* an answer, the wrong one: said so (not "no reply"), and no step towards losing the dock */
    CHECK(st.failed_seq == t && !strstr(st.failed_text, "no reply") &&
          strstr(st.failed_text, "answered PLAY with STATE STOP") && st.n_failed == 1);
    for (int i = 0; i < 3; i++) {
        long tw = dock_send(d, DOCK_CMD_PLAY, 0);
        WAIT_FOR(d, st, 3000, st.done_seq >= tw);
    }
    CHECK(st.connected && st.n_failed == 4 && st.issued_seq - st.conn_seq == 4);
    fakedock_set_ignore(f, NULL);
    fakedock_set_fail(f, "REVIEW ON");
    long t2 = dock_send(d, DOCK_CMD_REVIEW_ON, 0);
    WAIT_FOR(d, st, 3000, st.done_seq >= t2);
    CHECK(st.failed_seq == t2 && strstr(st.failed_text, "relay fault"));    /* its own ERR, at once */
    fakedock_set_fail(f, NULL);
    long t3 = dock_send(d, DOCK_CMD_PLAY, 0);                           /* and all is as it should be */
    WAIT_FOR(d, st, 2000, st.done_seq >= t3);
    CHECK(st.failed_seq < t3 && st.pressed == DOCK_POS_PLAY);
    dock_destroy(d);
    fakedock_destroy(f);
}

/* The margins of Copy whole tape, and the serial ports listed by name (in a folder of fake nodes:
 * plain files, so nothing could be opened as a port even by mistake). */
static void test_copy_margin_and_ports(void)
{
    CHECK(ct_copy_max_ms(1800, 10, 120) == (1800 + 180) * 1000LL);   /* the usual: 10 % */
    CHECK(ct_copy_max_ms(900, 10, 120) == (900 + 120) * 1000LL);     /* at least 2 min */
    CHECK(ct_copy_max_ms(1800, 20, 0) == (1800 + 360) * 1000LL);
    CHECK(ct_copy_max_ms(1800, 0, 0) == 1800 * 1000LL);
    CHECK(ct_copy_max_ms(1800, -5, -1) == 1800 * 1000LL);
    CHECK(ct_copy_max_ms(0, 10, 120) == 0 && ct_copy_max_ms(-1, 10, 120) == 0);

    const char *dir = "test_dock_ports_tmp";
    char p[256];
    mkdir(dir, 0777);
    snprintf(p, sizeof p, "%s/serial", dir);
    mkdir(p, 0777);
    snprintf(p, sizeof p, "%s/serial/by-id", dir);
    mkdir(p, 0777);
    static const char *const files[] = { "ttyUSB1", "ttyACM0", "tty0", "sda", "cu.usbmodem1101", "serial/by-id/usb-Arduino_Uno-if00" };
    for (int i = 0; i < 6; i++) {
        snprintf(p, sizeof p, "%s/%s", dir, files[i]);
        FILE *f = fopen(p, "w");
        if (f) fclose(f);
    }
    char out[8][SERIAL_PATH];
    size_t n = serial_list_ports(dir, out, 8);
#if defined(__APPLE__)
    CHECK(n == 1 && strstr(out[0], "/cu.usbmodem1101"));
#else
    CHECK(n == 3);
    if (n == 3) {
        CHECK(strstr(out[0], "/serial/by-id/usb-Arduino_Uno-if00") != NULL);     /* the names by id first */
        CHECK(strstr(out[1], "/ttyACM0") && strstr(out[2], "/ttyUSB1"));          /* then the nodes, sorted */
    }
#endif
    CHECK(serial_list_ports(dir, out, 1) == 1);                   /* never more than asked for */
    CHECK(serial_list_ports("test_dock_no_such_dir", out, 8) == 0);
    for (int i = 5; i >= 0; i--) {
        snprintf(p, sizeof p, "%s/%s", dir, files[i]);
        remove(p);
    }
    snprintf(p, sizeof p, "%s/serial/by-id", dir);
    rmdir(p);
    snprintf(p, sizeof p, "%s/serial", dir);
    rmdir(p);
    rmdir(dir);
}

int main(void)
{
    test_parse();
    test_rec_guard();
    test_rewind_time();
    test_copy_happy();
    test_copy_limits();
    test_copy_margin_and_ports();
    test_copy_turn();
    test_copy_long_rewind_and_hook();
    test_copy_cancel_everywhere();
    test_copy_failures();
    test_copy_never_rec();
    test_find();
    test_dock_thread();
    test_dock_stop_on_destroy();
    test_dock_pause();
    test_dock_errors();
    test_tickets();
    test_firmware_watchdog_model();
    test_level();
    test_cut_poll_late_err();
    test_level_late_err();
    test_keepalive_cut();
    test_level_cut_not_missed();
    test_wrong_answer_owes_nothing();
    TEST_DONE();
}
