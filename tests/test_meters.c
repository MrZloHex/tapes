/* The readings Record and Dock keep as they go: the level history and the pauses of a
 * recording (levelhist.h), the dock's log, its folded polls and its readings by time
 * (docklog.h). Pure code: no SDL, no threads, no clock. */
#include <math.h>
#include <string.h>

#include "docklog.h"
#include "levelhist.h"
#include "testutil.h"

static void test_lvh(void)
{
    lvh h;
    CHECK(lvh_init(&h, 3, 2) == 0);
    float pk[5], rm[5];
    CHECK(lvh_get(&h, 5, pk, rm) == 0 && pk[0] == LVH_NONE && rm[4] == LVH_NONE);
    CHECK(lvh_rms_pct(&h, 3, 0.1) == LVH_NONE && lvh_peak(&h, 3) == LVH_NONE);
    /* two blocks make a column: the higher peak, the mean of the powers */
    lvh_add(&h, -10, -20);
    CHECK(h.n == 0);
    lvh_add(&h, -6, -20);
    CHECK(h.n == 1);
    CHECK(lvh_get(&h, 2, pk, rm) == 1);
    CHECK(pk[0] == LVH_NONE && pk[1] == -6);
    CHECK_NEAR(rm[1], -20, 1e-4);
    lvh_add(&h, -30, -40);
    lvh_add(&h, -30, -200);                     /* silence adds no power: half of -40 dB */
    CHECK(lvh_get(&h, 2, pk, rm) == 2);
    CHECK_NEAR(rm[1], -40 - 10 * log10(2.0), 1e-3);
    /* the ring keeps 3: after 5 columns the oldest two are gone, newest last */
    for (int k = 0; k < 3; k++) {
        lvh_add(&h, (float)(-1 - k), -50 + 10 * k);
        lvh_add(&h, (float)(-1 - k), -50 + 10 * k);
    }
    CHECK(h.n == 5);
    CHECK(lvh_get(&h, 5, pk, rm) == 3);
    CHECK(pk[0] == LVH_NONE && pk[1] == LVH_NONE && pk[2] == -1 && pk[3] == -2 && pk[4] == -3);
    CHECK_NEAR(rm[2], -50, 1e-3);
    CHECK_NEAR(rm[4], -30, 1e-3);
    CHECK(lvh_peak(&h, 3) == -1 && lvh_peak(&h, 1) == -3);
    /* percentiles of the RMS: the floor and the speech */
    CHECK_NEAR(lvh_rms_pct(&h, 3, 0), -50, 1e-3);
    CHECK_NEAR(lvh_rms_pct(&h, 3, 1), -30, 1e-3);
    CHECK_NEAR(lvh_rms_pct(&h, 3, 0.5), -40, 1e-3);
    CHECK_NEAR(lvh_rms_pct(&h, 1, 0.1), -30, 1e-3);
    lvh_reset(&h);
    CHECK(lvh_get(&h, 3, pk, NULL) == 0);
    lvh_free(&h);

    /* a long history: 1200 columns of 2 blocks, read back in order */
    CHECK(lvh_init(&h, 1200, 2) == 0);
    for (int i = 0; i < 5000; i++) lvh_add(&h, (float)-(i / 2 % 60), -70);
    static float big[1200];
    CHECK(lvh_get(&h, 1200, big, NULL) == 1200);
    CHECK(big[1199] == -(float)(2499 % 60) && big[0] == -(float)((2499 - 1199) % 60));
    lvh_free(&h);
}

static void test_pauses(void)
{
    pause_track p;
    pause_init(&p, 4);
    int64_t f = 0, made = 0;
    /* sound, 3 quiet blocks (too short), sound, 6 quiet (a pause), sound, 4 quiet (a pause) */
    const char *pat = "SSQQQSSQQQQQQSSQQQQS";
    for (const char *c = pat; *c; c++) {
        f += 100;
        made += pause_feed(&p, *c == 'Q', f, 100);
    }
    CHECK(made == 2 && p.n == 2);
    CHECK(p.at[0] == 700 && p.at[1] == 1500);   /* where the quiet began */
    pause_reset(&p);
    CHECK(p.n == 0);
    for (int i = 0; i < 1000; i++) pause_feed(&p, i % 10 >= 5, (i + 1) * 10, 10);   /* 5 quiet in each 10 */
    CHECK(p.n == 100 && p.at[99] == 9950);
    pause_free(&p);
}

static void test_log(void)
{
    static dock_log l;
    memset(&l, 0, sizeof l);
    CHECK(dock_log_count(&l) == 0 && dock_log_at(&l, 0) == NULL);
    dock_log_add(&l, 100.5, DL_EVENT, 1, -1, "found the dock", "/dev/ttyACM0");
    dock_log_add(&l, 101.0, DL_CMD, 1, 12, "PLAY", "OK STATE PLAY REVIEW=0");
    CHECK(dock_log_count(&l) == 2);
    CHECK(!strcmp(dock_log_at(&l, 0)->what, "found the dock") && dock_log_at(&l, 1)->ms == 12);
    /* it never grows: the ring keeps the newest DOCK_LOG_N */
    for (int i = 0; i < 1000; i++) {
        char w[16];
        snprintf(w, sizeof w, "C%d", i);
        dock_log_add(&l, 200 + i, DL_CMD, i % 2, i, w, "a reply that is far too long to fit into the line it is given, "
                                                     "so it is cut short and stays within the ring's fixed size, always");
    }
    CHECK(dock_log_count(&l) == DOCK_LOG_N && l.n == 1002);
    CHECK(!strcmp(dock_log_at(&l, 0)->what, "C936") && !strcmp(dock_log_at(&l, DOCK_LOG_N - 1)->what, "C999"));
    CHECK(dock_log_at(&l, DOCK_LOG_N) == NULL && strlen(dock_log_at(&l, 3)->text) < sizeof l.line[0].text);

    dock_fold f;
    memset(&f, 0, sizeof f);
    dock_fold_add(&f, 10, 1, 12, "OK TAPES-DOCK 0.1.0");
    dock_fold_add(&f, 11, 0, 500, "no reply");
    dock_fold_add(&f, 12, 1, 9, "OK TAPES-DOCK 0.1.0");
    dock_fold_add(&f, 13, 1, 31, "OK TAPES-DOCK 0.1.1");
    CHECK(f.count == 4 && f.answered == 3 && f.min_ms == 9 && f.max_ms == 31 && f.last_ms == 31);
    CHECK(f.first == 10 && f.last == 13 && !strcmp(f.last_text, "OK TAPES-DOCK 0.1.1"));
}

static void test_tring(void)
{
    static dock_tring t;
    dock_tring_init(&t, 120, 1000);
    float v[120], mean, max;
    CHECK(dock_tring_get(&t, 5000, 1, v, 120) == 0 && isnan(v[119]));
    CHECK(dock_tring_stats(&t, 5000, 120, &mean, &max) == 0);
    /* reply times: 10 and 20 ms in second 100, 30 in second 101 */
    dock_tring_add(&t, 100100, 10);
    dock_tring_add(&t, 100900, 20);
    dock_tring_add(&t, 101000, 30);
    CHECK(dock_tring_get(&t, 101500, 1, v, 3) == 2);
    CHECK(isnan(v[0]) && v[1] == 15 && v[2] == 30);
    CHECK(dock_tring_get(&t, 101500, 0, v, 3) == 2 && v[1] == 20);
    CHECK(dock_tring_stats(&t, 101500, 120, &mean, &max) == 3 && mean == 20 && max == 30);
    /* 2 minutes later the old seconds are out of reach, even where their bucket was not reused */
    CHECK(dock_tring_get(&t, 221100, 1, v, 120) == 0);
    CHECK(dock_tring_stats(&t, 221100, 120, &mean, &max) == 0);
    dock_tring_add(&t, 220100, 7);              /* second 220 reuses bucket 100: the old one is gone */
    CHECK(dock_tring_stats(&t, 221100, 120, &mean, &max) == 1 && mean == 7 && max == 7);
    /* the level: the highest per quarter second */
    dock_tring_init(&t, 480, 250);
    for (int i = 0; i < 2000; i++) dock_tring_add(&t, 1000000 + i * 100LL, (float)-(i % 40));
    static float lv[480];
    CHECK(dock_tring_get(&t, 1000000 + 1999 * 100LL, 0, lv, 480) == 480);
    CHECK(lv[479] <= 0 && lv[479] >= -39);
}

int main(void)
{
    test_lvh();
    test_pauses();
    test_log();
    test_tring();
    TEST_DONE();
}
