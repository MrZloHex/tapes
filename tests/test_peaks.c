#include <stdlib.h>

#include "peaks.h"
#include "testutil.h"
#include "wav.h"

#define PATH "test_peaks_tmp.wav"

int main(void)
{
    enum { N = 1000, COLS = 10 };
    float x[N], mn[COLS], mx[COLS], ab[COLS];

    /* ramp 0..N-1: column c holds [100c, 100c+99] */
    for (int i = 0; i < N; i++) x[i] = (float)i;
    CHECK(peaks_minmax(x, N, COLS, mn, mx) == TC_OK);
    for (int c = 0; c < COLS; c++) { CHECK(mn[c] == 100.0f * c); CHECK(mx[c] == 100.0f * c + 99); }

    /* sine with exactly 5 periods over 1000 samples, 10 columns of half a period */
    for (int i = 0; i < N; i++) x[i] = (float)sin(2 * TPI * 5.0 * i / N);
    CHECK(peaks_minmax(x, N, COLS, mn, mx) == TC_OK);
    for (int c = 0; c < COLS; c++) {
        CHECK_NEAR(c % 2 ? mn[c] : mx[c], c % 2 ? -1.0 : 1.0, 0.01);   /* extreme of that half */
        CHECK_NEAR(c % 2 ? mx[c] : mn[c], 0.0, 0.07);
    }
    CHECK(peaks_abs(x, N, COLS, ab) == TC_OK);
    for (int c = 0; c < COLS; c++) CHECK_NEAR(ab[c], 1.0, 0.01);

    /* fewer samples than columns: no empty columns */
    float few[3] = { 0.5f, -0.25f, 0.75f };
    float m2[8], x2[8];
    CHECK(peaks_minmax(few, 3, 8, m2, x2) == TC_OK);
    for (int c = 0; c < 8; c++) CHECK(m2[c] <= x2[c] && x2[c] >= -0.25f && x2[c] <= 0.75f);

    /* the file path gives the same columns for a sub-range */
    float ramp[N];
    for (int i = 0; i < N; i++) ramp[i] = (float)i / N - 0.5f;
    CHECK(wav_write(PATH, ramp, N, 48000) == TC_OK);
    CHECK(peaks_wav_minmax(PATH, 200, 700, 5, mn, mx) == TC_OK);
    for (int c = 0; c < 5; c++) {
        CHECK_NEAR(mn[c], ramp[200 + 100 * c], 2.0 / 32768);
        CHECK_NEAR(mx[c], ramp[200 + 100 * c + 99], 2.0 / 32768);
    }
    CHECK(peaks_wav_abs(PATH, 0, 1000000, 4, ab) == TC_OK);       /* range clamps */
    CHECK_NEAR(ab[0], 0.5, 2.0 / 32768);
    CHECK_NEAR(ab[3], ramp[N - 1], 2.0 / 32768);
    CHECK(peaks_minmax(x, N, 0, mn, mx) == TC_E_ARG);
    remove(PATH);
    TEST_DONE();
}
