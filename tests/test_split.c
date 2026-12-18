#include <stdlib.h>

#include "split.h"
#include "testutil.h"

#define SR 48000
#define SEC(s) ((int64_t)((s) * SR))

/* Bursts of 1 kHz (start, end in seconds) over -38 dBFS noise. */
static float *make_side(int64_t n, const double (*bursts)[2], int count)
{
    float *x = calloc((size_t)n, sizeof(float));
    add_noise(x, 0, n, -38);
    for (int i = 0; i < count; i++) add_sine(x, SEC(bursts[i][0]), SEC(bursts[i][1]), 1000, 0.5, SR);
    return x;
}

int main(void)
{
    split_params p;
    split_note *notes;
    int64_t cnt;
    const double three[3][2] = { { 2, 10 }, { 13, 21 }, { 24, 33 } };
    int64_t n = SEC(36);
    float *x = make_side(n, three, 3);

    /* three bursts, 3 s gaps: edges within 50 ms of burst +- 150 ms padding (tolerance 100 ms) */
    split_params_default(&p);
    CHECK(split_notes(x, n, SR, &p, &notes, &cnt) == TC_OK);
    CHECK(cnt == 3);
    for (int i = 0; i < cnt && i < 3; i++) {
        CHECK_NEAR((double)notes[i].start_frame / SR, three[i][0] - 0.15, 0.1);
        CHECK_NEAR((double)notes[i].end_frame / SR, three[i][1] + 0.15, 0.1);
        printf("note %d: %.2f - %.2f s\n", i + 1, (double)notes[i].start_frame / SR, (double)notes[i].end_frame / SR);
    }
    free(notes);

    /* without trimming the notes tile the side and still split in the gaps */
    p.trim_ends = 0;
    CHECK(split_notes(x, n, SR, &p, &notes, &cnt) == TC_OK && cnt == 3);
    if (cnt == 3) {
        CHECK(notes[0].start_frame == 0 && notes[2].end_frame == n);
        CHECK_NEAR((double)notes[0].end_frame / SR, 11.5, 0.1);
    }
    free(notes);

    /* a pause longer than the gap threshold splits, shorter does not */
    p.trim_ends = 1;
    p.pause_longer_than_s = 4.0;
    CHECK(split_notes(x, n, SR, &p, &notes, &cnt) == TC_OK && cnt == 1);
    free(notes);

    /* no_split: one trimmed note for the whole side */
    split_params_default(&p);
    p.no_split = 1;
    CHECK(split_notes(x, n, SR, &p, &notes, &cnt) == TC_OK && cnt == 1);
    if (cnt == 1) {
        CHECK_NEAR((double)notes[0].start_frame / SR, 1.85, 0.1);
        CHECK_NEAR((double)notes[0].end_frame / SR, 33.15, 0.1);
    }
    free(notes);
    free(x);

    /* 1 s gap does not split at the default 2.0 s */
    const double short_gap[2][2] = { { 2, 10 }, { 11, 19 } };
    x = make_side(SEC(22), short_gap, 2);
    split_params_default(&p);
    CHECK(split_notes(x, SEC(22), SR, &p, &notes, &cnt) == TC_OK && cnt == 1);
    if (cnt == 1) CHECK_NEAR((double)notes[0].end_frame / SR, 19.15, 0.1);
    free(notes);
    free(x);

    /* a 2 s burst is dropped by shortest_note 5, kept when shortest is 1 */
    const double mixed[2][2] = { { 2, 10 }, { 14, 16 } };
    x = make_side(SEC(20), mixed, 2);
    CHECK(split_notes(x, SEC(20), SR, &p, &notes, &cnt) == TC_OK && cnt == 1);
    free(notes);
    p.shortest_note_s = 1.0;
    CHECK(split_notes(x, SEC(20), SR, &p, &notes, &cnt) == TC_OK && cnt == 2);
    free(notes);
    free(x);

    /* a hissy tape: speech only 17 dB over the hiss (in the speech band) still splits
     * at the default, where "30 dB under the speech" alone would find no pause */
    x = calloc((size_t)n, sizeof(float));
    add_noise(x, 0, n, -38);
    for (int i = 0; i < 3; i++) add_sine(x, SEC(three[i][0]), SEC(three[i][1]), 1000, 0.0423, SR);
    split_params_default(&p);
    CHECK(split_notes(x, n, SR, &p, &notes, &cnt) == TC_OK && cnt == 3);
    for (int i = 0; i < cnt && i < 3; i++) {
        CHECK_NEAR((double)notes[i].start_frame / SR, three[i][0] - 0.15, 0.2);
        CHECK_NEAR((double)notes[i].end_frame / SR, three[i][1] + 0.15, 0.2);
    }
    free(notes);
    /* the measured levels are what the Split panel shows */
    {
        split_levels *hl = split_levels_begin(SR);
        double *hdb = NULL, hiss = 0, speech = 0;
        int64_t hnf = 0, hfed = 0;
        CHECK(hl && split_levels_feed(hl, x, n) == TC_OK && split_levels_end(hl, &hdb, &hnf, &hfed) == TC_OK);
        CHECK(split_measure(hdb, hnf, &hiss, &speech) == TC_OK);
        CHECK_NEAR(speech - hiss, 17, 3);
        CHECK(split_measure(hdb, 0, &hiss, &speech) == TC_E_ARG);
        free(hdb);
    }
    free(x);

    /* the knob keeps working on a hissy tape: old saved values still split, and a murmur
     * 8 dB over the hiss in the first gap joins the notes when the knob is turned up */
    x = calloc((size_t)n, sizeof(float));
    add_noise(x, 0, n, -38);
    for (int i = 0; i < 3; i++) add_sine(x, SEC(three[i][0]), SEC(three[i][1]), 1000, 0.0423, SR);
    add_sine(x, SEC(three[0][1] + 0.3), SEC(three[1][0] - 0.3), 1000, 0.015, SR);
    split_params_default(&p);
    int64_t by_knob[3];
    double knobs[3] = {20, 30, 55};
    for (int i = 0; i < 3; i++) {
        p.quieter_than_db = knobs[i];
        CHECK(split_notes(x, n, SR, &p, &notes, &cnt) == TC_OK);
        by_knob[i] = cnt;
        free(notes);
    }
    CHECK(by_knob[0] == 3 && by_knob[2] == 2);
    free(x);

    /* no pauses at all (steady noise only, nothing over the hiss): no split into pieces */
    x = calloc((size_t)n, sizeof(float));
    add_noise(x, 0, n, -38);
    split_params_default(&p);
    CHECK(split_notes(x, n, SR, &p, &notes, &cnt) == TC_OK && cnt <= 1);
    free(notes);
    free(x);

    /* digital silence has no notes; bad parameters are rejected */
    x = calloc((size_t)SEC(5), sizeof(float));
    split_params_default(&p);
    CHECK(split_notes(x, SEC(5), SR, &p, &notes, &cnt) == TC_OK && cnt == 0);
    p.quieter_than_db = 5;
    CHECK(split_notes(x, SEC(5), SR, &p, &notes, &cnt) == TC_E_ARG);
    free(x);

    /* two stages, audio streamed in odd pieces: exactly the same notes, also when re-run */
    x = make_side(n, three, 3);
    split_levels *lv = split_levels_begin(SR);
    CHECK(lv != NULL);
    for (int64_t at = 0, step = 1; at < n; at += step, step = step * 7 % 100003 + 1)
        CHECK(split_levels_feed(lv, x + at, at + step <= n ? step : n - at) == TC_OK);
    double *db = NULL;
    int64_t nf = 0, fed = 0;
    CHECK(split_levels_end(lv, &db, &nf, &fed) == TC_OK && fed == n && nf == (n + SEC(0.02) - 1) / SEC(0.02));
    for (int pass = 0; pass < 3; pass++) {
        split_params_default(&p);
        if (pass == 1) p.pause_longer_than_s = 4;           /* the 3 s gaps no longer split */
        if (pass == 2) { p.no_split = 1; p.trim_ends = 0; }
        split_note *a = NULL, *b = NULL;
        int64_t ca = -1, cb = -2;
        CHECK(split_notes(x, n, SR, &p, &a, &ca) == TC_OK);
        CHECK(split_notes_levels(db, nf, n, SR, &p, &b, &cb) == TC_OK);
        CHECK(ca == cb && ca == (pass == 0 ? 3 : 1));
        for (int64_t i = 0; i < ca && ca == cb; i++)
            CHECK(a[i].start_frame == b[i].start_frame && a[i].end_frame == b[i].end_frame);
        if (pass == 2 && cb == 1) CHECK(b[0].start_frame == 0 && b[0].end_frame == n);
        free(a);
        free(b);
    }
    free(db);
    free(x);
    TEST_DONE();
}
