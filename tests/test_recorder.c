/* The recorder fed with synthetic audio through recorder_feed: file length
 * and format (24 bit, or 16 when set), meter, pause, auto-stop, waiting for sound, a
 * crash-readable file, the settle time after an open and the stall watchdog
 * (fake clock); through recorder_feed_stereo the channel modes and Auto's
 * choice. One check also runs the real SDL capture path (dummy driver). */
#include <stdlib.h>
#include <string.h>

#include <SDL3/SDL.h>

#include "recorder.h"
#include "testutil.h"
#include "wav.h"

#define R REC_RATE
#define SEC(s) ((int64_t)((s) * R))
#define PATH "test_recorder_tmp.wav"

/* Feeds x[0, n) in uneven pieces, as a capture callback would. Much faster than
 * real time, so it lets the writer catch up as real time would. */
static void feed(recorder *r, const float *x, int64_t n)
{
    static const int64_t pieces[] = { 480, 1, 1023, 4410, 77, 2400, 9600 };
    for (int64_t at = 0, i = 0; at < n; i++) {
        int64_t k = pieces[i % 7];
        if (k > n - at) k = n - at;
        recorder_feed(r, x + at, k);
        at += k;
        while (recorder_backlog(r) > SEC(10)) SDL_Delay(1);
    }
}

/* Speech-like bursts over tape hiss: a pitched buzz in short words with gaps. */
static float *speech(int64_t n, double level)
{
    float *x = calloc((size_t)n, sizeof *x);
    add_noise(x, 0, n, -58);
    double ph = 0;
    for (int64_t i = 0; i < n; i++) {
        double t = (double)i / R;
        ph += 2 * TPI * (140 + 25 * sin(2 * TPI * t / 1.3)) / R;
        double word = fmax(0, sin(2 * TPI * t / 0.45));          /* ~0.2 s words */
        double v = 0;
        for (int k = 1; k <= 8; k++) v += sin(k * ph) / k;
        x[i] += (float)(level * word * v / 2.2);
    }
    return x;
}

static float *silence(int64_t n) { return calloc((size_t)n, sizeof(float)); }

static int64_t file_frames(void)
{
    float *y;
    int64_t n;
    int sr;
    if (wav_read(PATH, &y, &n, &sr) != TC_OK || sr != R) return -1;
    free(y);
    return n;
}

static void test_meter(recorder *r)
{
    rec_status st;
    CHECK(recorder_open(r, 0) == 0);
    recorder_status(r, &st);
    CHECK(st.state == REC_MONITORING && st.level_db < -100 && st.frames == 0);

    /* one block peaking at -6 dB (after the settle time): level and hold follow it */
    float *x = silence(SEC(3));
    feed(r, x, REC_SETTLE);
    x[100] = 0.5f;
    feed(r, x, REC_BLOCK);
    recorder_status(r, &st);
    CHECK_NEAR(st.level_db, -6.02, 0.01);
    CHECK_NEAR(st.hold_db, -6.02, 0.01);
    CHECK(!st.clipped && st.frames == 0);       /* monitoring writes nothing */

    /* quieter blocks: the level falls at once, the hold stays for 1.5 s */
    for (int64_t i = 0; i < SEC(3); i++) x[i] = (i % 100 == 0) ? 0.1f : 0;
    feed(r, x, REC_BLOCK * (REC_HOLD_BLOCKS - 2));
    recorder_status(r, &st);
    CHECK_NEAR(st.level_db, -20, 0.01);
    CHECK_NEAR(st.rms_db, -40, 0.01);           /* one sample in a hundred at 0.1 */
    CHECK_NEAR(st.hold_db, -6.02, 0.01);
    feed(r, x, REC_BLOCK * 3);
    recorder_status(r, &st);
    CHECK_NEAR(st.hold_db, -20, 0.01);

    /* above the limit, then full scale */
    x[5] = 0.8f;                                 /* -1.9 dB */
    feed(r, x, REC_BLOCK);
    recorder_status(r, &st);
    CHECK(st.hold_db > REC_LIMIT_DB && !st.clipped);
    x[7] = -1.0f;
    feed(r, x, REC_BLOCK);
    recorder_status(r, &st);
    CHECK(st.clipped && st.hold_db > -0.01);

    /* LAST 60 S: one column per 0.5 s, newest last */
    memset(x, 0, SEC(3) * sizeof *x);
    feed(r, x, SEC(1.5));
    recorder_status(r, &st);
    CHECK(st.trend[REC_TREND - 1] < -100 && st.trend[REC_TREND - 2] < -100);
    CHECK(st.trend[REC_TREND - 3] > -1);
    free(x);
    recorder_close(r);
    recorder_status(r, &st);
    CHECK(st.state == REC_OFF);
}

static void test_record_pause(recorder *r)
{
    rec_status st;
    CHECK(recorder_open(r, 0) == 0);
    recorder_set_autostop(r, 1);
    CHECK(recorder_start(r, PATH, 0) == 0);
    CHECK(recorder_start(r, PATH, 0) == -1);     /* already recording */
    float *x = speech(SEC(10), 0.5);
    feed(r, x, SEC(6));
    recorder_status(r, &st);
    CHECK(st.state == REC_RECORDING && st.frames == SEC(6) && st.heard && !st.clipped);

    /* the file is readable before it is closed (what a crash would leave) */
    Uint64 until = SDL_GetTicks() + 15000;     /* a deadline, not a margin: it ends when the file has them */
    int64_t got = -1;
    while (SDL_GetTicks() < until && (got = file_frames()) < SEC(4)) SDL_Delay(20);
    CHECK(got >= SEC(4) && got <= SEC(6));

    /* paused audio is left out of the file and the counter */
    recorder_pause(r, 1);
    float *loud = silence(SEC(3));
    for (int64_t i = 0; i < SEC(3); i++) loud[i] = 0.9f;
    feed(r, loud, SEC(3));
    recorder_status(r, &st);
    CHECK(st.state == REC_PAUSED && st.frames == SEC(6));
    recorder_pause(r, 0);
    feed(r, x + SEC(6), SEC(4));
    int64_t frames = 0;
    CHECK(recorder_stop(r, &frames) == 0 && frames == SEC(10));
    CHECK(recorder_stop(r, &frames) == -1);       /* nothing to stop */
    recorder_status(r, &st);
    CHECK(st.state == REC_MONITORING && st.frames == SEC(10));

    float *y;
    int64_t n;
    int sr;
    CHECK(wav_read(PATH, &y, &n, &sr) == TC_OK && n == SEC(10) && sr == R);
    if (n == SEC(10)) {
        double worst = 0;
        for (int64_t i = 0; i < n; i++) worst = fmax(worst, fabs(y[i] - x[i]));
        CHECK(worst <= 1.0 / 8388608);            /* every sample, none of the paused ones */
    }
    free(y);
    /* on disk: 24-bit PCM, mono, 3 bytes a frame */
    wav_reader *rd = NULL;
    wav_info info;
    CHECK(wav_reader_open(PATH, &rd, &info) == TC_OK);
    if (rd) CHECK(info.bits == REC_BITS && info.bits == 24 && info.channels == 1 && info.frames == SEC(10));
    wav_reader_close(rd);
    FILE *f = fopen(PATH, "rb");
    CHECK(f != NULL);
    if (f) {
        fseek(f, 0, SEEK_END);
        CHECK(ftell(f) == 44 + 3 * SEC(10));
        fclose(f);
    }
    free(x);
    free(loud);
    recorder_close(r);
}

/* Bits per sample and size of the file at PATH; -1 bits if unreadable. */
static int file_bits(int64_t *frames, long *bytes)
{
    wav_reader *rd = NULL;
    wav_info info;
    *frames = 0;
    *bytes = -1;
    if (wav_reader_open(PATH, &rd, &info) != TC_OK) return -1;
    wav_reader_close(rd);
    *frames = info.frames;
    FILE *f = fopen(PATH, "rb");
    if (f) {
        fseek(f, 0, SEEK_END);
        *bytes = ftell(f);
        fclose(f);
    }
    return info.bits;
}

/* One recording of `secs` of speech at the bits set. */
static void record_once(recorder *r, double secs)
{
    CHECK(recorder_open(r, 0) == 0);
    CHECK(recorder_start(r, PATH, 0) == 0);
    float *x = speech(SEC(secs), 0.5);
    feed(r, x, SEC(secs));
    int64_t frames = 0;
    CHECK(recorder_stop(r, &frames) == 0 && frames == SEC(secs));
    free(x);
    recorder_close(r);
}

/* Preferences' Recording quality: 16 bit selected makes 16-bit files, 24 bit
 * 24-bit ones; a recording that runs keeps the depth it started with. */
static void test_bits(recorder *r)
{
    int64_t n;
    long bytes;
    recorder_set_bits(r, 16);
    record_once(r, 2);
    CHECK(file_bits(&n, &bytes) == 16 && n == SEC(2) && bytes == 44 + 2 * SEC(2));
    recorder_set_bits(r, 24);
    record_once(r, 2);
    CHECK(file_bits(&n, &bytes) == 24 && n == SEC(2) && bytes == 44 + 3 * SEC(2));
    recorder_set_bits(r, 20);                       /* not a choice: the default */
    record_once(r, 1);
    CHECK(file_bits(&n, &bytes) == REC_BITS && n == SEC(1));

    /* set while recording: the file keeps its depth, the next one takes it */
    recorder_set_bits(r, 24);
    CHECK(recorder_open(r, 0) == 0);
    CHECK(recorder_start(r, PATH, 0) == 0);
    recorder_set_bits(r, 16);
    float *x = speech(SEC(1), 0.5);
    feed(r, x, SEC(1));
    free(x);
    int64_t frames = 0;
    CHECK(recorder_stop(r, &frames) == 0 && frames == SEC(1));
    recorder_close(r);
    CHECK(file_bits(&n, &bytes) == 24 && bytes == 44 + 3 * SEC(1));
    record_once(r, 1);
    CHECK(file_bits(&n, &bytes) == 16 && bytes == 44 + 2 * SEC(1));
    recorder_set_bits(r, REC_BITS);
}

static void test_autostop(recorder *r)
{
    rec_status st;
    CHECK(recorder_open(r, 0) == 0);
    recorder_set_autostop(r, 1);
    CHECK(recorder_start(r, PATH, 0) == 0);
    float *quiet = silence(SEC(40));
    add_noise(quiet, 0, SEC(40), -60);            /* hiss well below -50 dBFS */
    float *x = speech(SEC(5), 0.5);

    /* silence before any sound does not stop the recording */
    feed(r, quiet, SEC(35));
    recorder_status(r, &st);
    CHECK(!st.heard && !st.autostopped && st.frames == SEC(35));

    /* sound, then 30 s of silence: stops, keeping 2 s of it */
    feed(r, x, SEC(5));
    feed(r, quiet, SEC(29.9));
    recorder_status(r, &st);
    CHECK(st.heard && !st.autostopped);
    feed(r, quiet, SEC(0.2));
    recorder_status(r, &st);
    CHECK(st.autostopped && st.frames == SEC(42) && st.dropped == 0);
    feed(r, x, SEC(5));                           /* after the stop nothing more is written */
    int64_t frames = 0;
    CHECK(recorder_stop(r, &frames) == 0 && frames == SEC(42));
    CHECK(file_frames() == SEC(42));

    /* with the option off the same audio keeps recording */
    recorder_set_autostop(r, 0);
    CHECK(recorder_start(r, PATH, 0) == 0);
    feed(r, x, SEC(5));
    feed(r, quiet, SEC(40));
    recorder_status(r, &st);
    CHECK(!st.autostopped && st.frames == SEC(45));
    CHECK(recorder_stop(r, &frames) == 0 && frames == SEC(45));

    /* a shorter silence (Preferences): 10 s ends it, keeping 2 s of them */
    recorder_set_autostop(r, 1);
    recorder_set_autostop_s(r, 10);
    CHECK(recorder_start(r, PATH, 0) == 0);
    feed(r, x, SEC(5));
    feed(r, quiet, SEC(9.9));
    recorder_status(r, &st);
    CHECK(st.heard && !st.autostopped);
    feed(r, quiet, SEC(0.2));
    recorder_status(r, &st);
    CHECK(st.autostopped && st.frames == SEC(7));
    CHECK(recorder_stop(r, &frames) == 0 && frames == SEC(7));
    recorder_set_autostop_s(r, 1);                /* not more than the 2 s kept: the usual 30 s */
    CHECK(recorder_start(r, PATH, 0) == 0);
    feed(r, x, SEC(5));
    feed(r, quiet, SEC(29.9));
    recorder_status(r, &st);
    CHECK(!st.autostopped);
    feed(r, quiet, SEC(0.2));
    recorder_status(r, &st);
    CHECK(st.autostopped && st.frames == SEC(7));
    CHECK(recorder_stop(r, &frames) == 0);
    recorder_set_autostop_s(r, REC_AUTOSTOP_S);
    recorder_set_autostop(r, 0);
    free(quiet);
    free(x);
    recorder_close(r);
}

static void test_wait_for_sound(recorder *r)
{
    rec_status st;
    CHECK(recorder_open(r, 0) == 0);
    CHECK(recorder_start(r, PATH, 1) == 0);
    float *x = silence(SEC(6));
    add_noise(x, 0, SEC(6), -60);
    for (int64_t i = SEC(3); i < SEC(6); i++) x[i] += (float)(0.4 * sin(2 * TPI * 440 * (double)i / R));
    feed(r, x, SEC(2.9));
    recorder_status(r, &st);
    CHECK(st.state == REC_ARMED && st.frames == 0);
    feed(r, x + SEC(2.9), SEC(3.1));
    recorder_status(r, &st);
    CHECK(st.state == REC_RECORDING);
    int64_t frames = 0;
    /* the first loud block starts at 3.0 s: the file starts 0.5 s before it */
    CHECK(recorder_stop(r, &frames) == 0 && frames == SEC(3.5));
    float *y;
    int64_t n;
    int sr;
    CHECK(wav_read(PATH, &y, &n, &sr) == TC_OK && n == SEC(3.5));
    if (n == SEC(3.5)) {
        CHECK_NEAR(y[0], x[SEC(2.5)], 1e-4);
        CHECK_NEAR(y[SEC(0.5) + 1234], x[SEC(3) + 1234], 1e-4);
        CHECK(rms_db_range(y, 0, SEC(0.5)) < -55 && rms_db_range(y, SEC(0.5), SEC(1)) > -15);
    }
    free(y);

    /* armed and stopped before any sound: an empty file */
    CHECK(recorder_start(r, PATH, 1) == 0);
    feed(r, x, SEC(2));
    CHECK(recorder_stop(r, &frames) == 0 && frames == 0);
    free(x);
    recorder_close(r);
}

/* A full-scale click right after the open (as real devices make): recorded as it
 * is, but invisible to the meter, the clip flag and the start-on-sound check. */
static void test_settle(recorder *r)
{
    rec_status st;
    float *x = silence(SEC(2));
    add_noise(x, 0, SEC(2), -60);
    for (int64_t i = SEC(0.05); i < SEC(0.2); i++) x[i] = (i / 37) % 2 ? 1.0f : -1.0f;

    /* monitoring */
    CHECK(recorder_open(r, 0) == 0);
    feed(r, x, REC_SETTLE);
    recorder_status(r, &st);
    CHECK(st.level_db < -100 && st.hold_db < -100 && !st.clipped);
    CHECK(st.trend[REC_TREND - 1] < -100);
    feed(r, x + REC_SETTLE, REC_BLOCK);          /* the first measured block: hiss */
    recorder_status(r, &st);
    CHECK(st.level_db < -40 && st.level_db > -80 && st.hold_db < -40 && !st.clipped);

    /* waiting for sound: the click does not start the recording */
    recorder_close(r);
    CHECK(recorder_open(r, 0) == 0);
    CHECK(recorder_start(r, PATH, 1) == 0);
    feed(r, x, SEC(2));
    recorder_status(r, &st);
    CHECK(st.state == REC_ARMED && st.frames == 0 && !st.clipped && st.hold_db < -40);
    int64_t frames = -1;
    CHECK(recorder_stop(r, &frames) == 0 && frames == 0);

    /* recording from the open: every sample is written, the click included */
    recorder_close(r);
    CHECK(recorder_open(r, 0) == 0);
    recorder_set_autostop(r, 0);
    CHECK(recorder_start(r, PATH, 0) == 0);
    feed(r, x, SEC(2));
    recorder_status(r, &st);
    CHECK(st.state == REC_RECORDING && st.frames == SEC(2) && !st.clipped && !st.heard);
    CHECK(recorder_stop(r, &frames) == 0 && frames == SEC(2));
    float *y;
    int64_t n;
    int sr;
    CHECK(wav_read(PATH, &y, &n, &sr) == TC_OK && n == SEC(2));
    if (n == SEC(2)) {
        double worst = 0;
        for (int64_t i = 0; i < n; i++) worst = fmax(worst, fabs(y[i] - x[i]));
        CHECK(worst < 1e-4);
        CHECK(fabs(y[SEC(0.1)]) > 0.99);
    }
    free(y);

    /* after the settle time a full-scale block counts as clipped */
    feed(r, x + SEC(0.05), REC_BLOCK);
    recorder_status(r, &st);
    CHECK(st.clipped && st.hold_db > -0.01);
    free(x);
    recorder_close(r);
}

/* The stall watchdog, on a fake clock: an open recorder that gets no samples for
 * REC_STALL_MS reports it, in monitoring and recording, and recovers. */
static Uint64 fake_ms;
static Uint64 fake_clock(void *ud)
{
    (void)ud;
    return fake_ms;
}

static void test_stall(recorder *r)
{
    rec_status st;
    float *x = silence(SEC(1));
    add_noise(x, 0, SEC(1), -60);
    fake_ms = 1000000;
    recorder_set_clock(r, fake_clock, NULL);
    recorder_status(r, &st);
    CHECK(st.state == REC_OFF && !st.stalled);
    fake_ms += 10000;
    recorder_status(r, &st);
    CHECK(!st.stalled);                          /* closed: nothing to watch */

    CHECK(recorder_open(r, 0) == 0);
    fake_ms += REC_STALL_MS - 100;
    recorder_status(r, &st);
    CHECK(st.state == REC_MONITORING && !st.stalled);
    fake_ms += 100;
    recorder_status(r, &st);
    CHECK(st.state == REC_MONITORING && st.stalled);
    feed(r, x, REC_BLOCK);
    recorder_status(r, &st);
    CHECK(!st.stalled);

    /* recording: the warning comes and goes, the recording and its counter go on */
    recorder_set_autostop(r, 1);
    CHECK(recorder_start(r, PATH, 0) == 0);
    feed(r, x, SEC(1));
    fake_ms += 2500;
    recorder_status(r, &st);
    CHECK(st.state == REC_RECORDING && st.stalled && st.frames == SEC(1));
    fake_ms += 60000;
    recorder_status(r, &st);
    CHECK(st.state == REC_RECORDING && st.stalled && st.frames == SEC(1) && !st.autostopped);
    feed(r, x, SEC(0.5));
    recorder_status(r, &st);
    CHECK(st.state == REC_RECORDING && !st.stalled && st.frames == SEC(1.5));
    int64_t frames = 0;
    CHECK(recorder_stop(r, &frames) == 0 && frames == SEC(1.5));
    recorder_close(r);
    fake_ms += 10000;
    recorder_status(r, &st);
    CHECK(st.state == REC_OFF && !st.stalled);
    recorder_set_clock(r, NULL, NULL);
    free(x);
}

/* ---- stereo input ---- */

/* Interleaves l and r (either may be NULL: silence). */
static float *stereo(const float *l, const float *r, int64_t n)
{
    float *x = calloc((size_t)(2 * n), sizeof *x);
    for (int64_t i = 0; i < n; i++) {
        x[2 * i] = l ? l[i] : 0;
        x[2 * i + 1] = r ? r[i] : 0;
    }
    return x;
}

/* Feeds n stereo frames in uneven pieces, as a capture callback would. */
static void feed_st(recorder *r, const float *lr, int64_t n)
{
    static const int64_t pieces[] = { 480, 1, 1023, 4410, 77, 2400, 9600 };
    for (int64_t at = 0, i = 0; at < n; i++) {
        int64_t k = pieces[i % 7];
        if (k > n - at) k = n - at;
        recorder_feed_stereo(r, lr + 2 * at, k);
        at += k;
        while (recorder_backlog(r) > SEC(10)) SDL_Delay(1);
    }
}

/* Records `mode` from 1 s of monitoring then n frames of lr; returns the file. */
static float *record_st(recorder *r, int mode, const float *lr, int64_t n, int64_t *frames, rec_status *st)
{
    CHECK(recorder_open(r, 0) == 0);
    recorder_set_autostop(r, 0);
    recorder_set_channel(r, mode);
    feed_st(r, lr, SEC(1));                       /* monitoring first, as in the app */
    CHECK(recorder_start(r, PATH, 0) == 0);
    feed_st(r, lr + 2 * SEC(1), n - SEC(1));
    recorder_status(r, st);
    *frames = -1;
    CHECK(recorder_stop(r, frames) == 0);
    recorder_close(r);
    float *y = NULL;
    int64_t got = 0;
    int sr = 0;
    if (wav_read(PATH, &y, &got, &sr) != TC_OK || got != *frames) {
        printf("cannot read back %s\n", PATH);
        g_failures++;
        free(y);
        return NULL;
    }
    return y;
}

/* The largest difference between the file and want[from, from + n). */
static double worst_diff(const float *y, const float *want, int64_t n)
{
    double w = 0;
    for (int64_t i = 0; y && i < n; i++) w = fmax(w, fabs((double)y[i] - want[i]));
    return w;
}

static void test_channels(recorder *r)
{
    const int64_t n = SEC(6);
    const double tol = 1.0 / 8388608;               /* half a 24-bit step, and float sums */
    float *l = speech(n, 0.5), *rt = calloc((size_t)n, sizeof *rt), *both = calloc((size_t)n, sizeof *both);
    for (int64_t i = 0; i < n; i++) rt[i] = (float)(0.3 * sin(2 * TPI * 523 * (double)i / R));
    for (int64_t i = 0; i < n; i++) both[i] = 0.5f * (l[i] + rt[i]);
    float *lr = stereo(l, rt, n);
    int64_t frames;
    rec_status st;

    /* Left, Right and Both: the one side, the other, their mean */
    float *y = record_st(r, REC_CH_LEFT, lr, n, &frames, &st);
    CHECK(frames == n - SEC(1) && st.channel == REC_CH_LEFT && !st.channel_fixed);
    CHECK(worst_diff(y, l + SEC(1), frames) <= tol);
    free(y);
    y = record_st(r, REC_CH_RIGHT, lr, n, &frames, &st);
    CHECK(frames == n - SEC(1) && st.channel == REC_CH_RIGHT);
    CHECK(worst_diff(y, rt + SEC(1), frames) <= tol);
    free(y);
    y = record_st(r, REC_CH_BOTH, lr, n, &frames, &st);
    CHECK(frames == n - SEC(1) && st.channel == REC_CH_BOTH);
    CHECK(worst_diff(y, both + SEC(1), frames) <= tol);
    free(y);

    /* Auto: the live side when the other is 20 dB or more down (here 30) */
    float *weak = calloc((size_t)n, sizeof *weak);
    add_noise(weak, 0, n, -60);                     /* speech() is about -30 dB RMS over a second */
    free(lr);
    lr = stereo(weak, l, n);
    y = record_st(r, REC_CH_AUTO, lr, n, &frames, &st);
    CHECK(st.channel == REC_CH_RIGHT && st.channel_fixed && st.channel_at == 0);
    CHECK(worst_diff(y, l + SEC(1), frames) <= tol);
    free(y);
    /* ... and both when they are alike (6 dB apart) */
    for (int64_t i = 0; i < n; i++) rt[i] = 0.5f * l[(i + 977) % n];
    free(lr);
    lr = stereo(l, rt, n);
    for (int64_t i = 0; i < n; i++) both[i] = 0.5f * (l[i] + rt[i]);
    y = record_st(r, REC_CH_AUTO, lr, n, &frames, &st);
    CHECK(st.channel == REC_CH_BOTH && st.channel_fixed);
    CHECK(worst_diff(y, both + SEC(1), frames) <= tol);
    free(y);

    /* the first sound decides, and the choice holds: silence on both sides
     * (Auto: both), then quiet speech on the left only, then a tone on the
     * right some 30 dB louder; while monitoring afterwards Auto follows the
     * input again */
    const int64_t m = SEC(12);
    float *a = calloc((size_t)m, sizeof *a), *b = calloc((size_t)m, sizeof *b), *sp = speech(SEC(8), 0.1);
    add_noise(a, 0, m, -90);
    add_noise(b, 0, m, -90);
    memcpy(a + SEC(3), sp, SEC(8) * sizeof *a);     /* the left from 3 s, its first block of sound decides */
    for (int64_t i = SEC(6); i < m; i++) b[i] = (float)(0.9 * sin(2 * TPI * 300 * (double)i / R));
    float *ab = stereo(a, b, m);
    CHECK(recorder_open(r, 0) == 0);
    recorder_set_autostop(r, 0);
    recorder_set_channel(r, REC_CH_AUTO);
    feed_st(r, ab, SEC(1));
    recorder_status(r, &st);
    CHECK(st.channel == REC_CH_BOTH && !st.channel_fixed);
    CHECK(recorder_start(r, PATH, 0) == 0);
    feed_st(r, ab + 2 * SEC(1), SEC(2));            /* to 3 s: silence, nothing decided */
    recorder_status(r, &st);
    CHECK(st.channel == REC_CH_BOTH && !st.channel_fixed);
    feed_st(r, ab + 2 * SEC(3), SEC(1));
    recorder_status(r, &st);
    CHECK(st.channel == REC_CH_LEFT && st.channel_fixed);
    int64_t at = st.channel_at;
    CHECK(at >= SEC(2) - REC_BLOCK && at <= SEC(2) + SEC(0.1));     /* the file began at 1 s */
    feed_st(r, ab + 2 * SEC(4), m - SEC(4));        /* the right side far louder from 6 s */
    recorder_status(r, &st);
    CHECK(st.channel == REC_CH_LEFT && st.channel_fixed && st.channel_at == at);
    CHECK(recorder_stop(r, &frames) == 0 && frames == m - SEC(1));
    y = NULL;
    int64_t got = 0;
    int sr = 0;
    CHECK(wav_read(PATH, &y, &got, &sr) == TC_OK && got == frames);
    if (got == frames) {
        CHECK(worst_diff(y + at, a + SEC(1) + at, frames - at) <= tol);   /* the left, from the first sound */
        /* before it the mean of two silent sides */
        CHECK(rms_db_range(y, 0, at) < -85);
        CHECK(fabs(rms_db_range(y, SEC(5.5), SEC(7.5)) - rms_db_range(a, SEC(6.5), SEC(8.5))) < 0.01);
    }
    free(y);
    feed_st(r, ab + 2 * SEC(6), SEC(2));            /* monitoring: the loud right side wins */
    recorder_status(r, &st);
    CHECK(st.state == REC_MONITORING && st.channel == REC_CH_RIGHT && !st.channel_fixed);
    recorder_set_channel(r, REC_CH_LEFT);           /* a fixed choice applies at once */
    recorder_status(r, &st);
    CHECK(st.channel == REC_CH_LEFT);
    feed_st(r, ab + 2 * SEC(6), SEC(1));
    recorder_status(r, &st);
    CHECK(st.level_db < -10);                       /* the meter reads the left side only */
    recorder_set_channel(r, REC_CH_AUTO);
    recorder_close(r);

    /* an input near the line does not flip: one side is taken at 20 dB, kept
     * down to 12, given up below that and not taken back until 20 again */
    {
        static const double down[] = { 22, 16, 8, 16 };
        static const int want[] = { REC_CH_LEFT, REC_CH_LEFT, REC_CH_BOTH, REC_CH_BOTH };
        float *t = calloc((size_t)(2 * SEC(2)), sizeof *t);
        CHECK(recorder_open(r, 0) == 0);
        recorder_set_channel(r, REC_CH_AUTO);
        for (int j = 0; j < 4; j++) {
            double g = pow(10, -down[j] / 20);
            for (int64_t i = 0; i < SEC(2); i++) {
                t[2 * i] = (float)(0.5 * sin(2 * TPI * 440 * (double)i / R));
                t[2 * i + 1] = (float)(0.5 * g * sin(2 * TPI * 300 * (double)i / R));
            }
            feed_st(r, t, SEC(2));
            recorder_status(r, &st);
            CHECK(st.channel == want[j]);
        }
        recorder_close(r);
        free(t);
    }

    /* the meter reads what is recorded: the right side alone at -6 dB */
    for (int64_t i = 0; i < n; i++) rt[i] = (i % 400 == 0) ? 0.5f : 0;
    free(lr);
    lr = stereo(NULL, rt, n);
    CHECK(recorder_open(r, 0) == 0);
    recorder_set_channel(r, REC_CH_RIGHT);
    feed_st(r, lr, SEC(1));
    recorder_status(r, &st);
    CHECK_NEAR(st.hold_db, -6.02, 0.01);
    recorder_set_channel(r, REC_CH_BOTH);
    feed_st(r, lr, SEC(2));
    recorder_status(r, &st);
    CHECK_NEAR(st.hold_db, -12.04, 0.01);
    recorder_set_channel(r, REC_CH_AUTO);
    recorder_close(r);

    /* waiting for the sound: the pre-roll, then the side that has it */
    free(lr);
    lr = stereo(sp, NULL, SEC(8));
    float *wait = calloc((size_t)(2 * SEC(10)), sizeof *wait);
    memcpy(wait + 2 * SEC(2), lr, (size_t)(2 * SEC(8)) * sizeof *wait);
    CHECK(recorder_open(r, 0) == 0);
    recorder_set_autostop(r, 0);
    CHECK(recorder_start(r, PATH, 1) == 0);
    feed_st(r, wait, SEC(10));
    recorder_status(r, &st);
    CHECK(st.state == REC_RECORDING && st.channel == REC_CH_LEFT && st.channel_fixed);
    CHECK(st.channel_at >= REC_PREROLL && st.channel_at <= REC_PREROLL + REC_BLOCK);
    CHECK(recorder_stop(r, &frames) == 0 && frames > SEC(8));
    recorder_close(r);

    free(wait);
    free(lr);
    free(ab);
    free(a);
    free(b);
    free(sp);
    free(weak);
    free(l);
    free(rt);
    free(both);
}

/* A constant offset goes, the sound stays, and there is no step at the start. */
static void test_dc_block(void)
{
    const int n = (int)SEC(2);
    float *x = calloc((size_t)(2 * n), sizeof *x);
    for (int i = 0; i < n; i++) {
        x[2 * i] = (float)(0.063 + 0.1 * sin(2 * TPI * 440 * (double)i / R));
        x[2 * i + 1] = -0.2f;                       /* a dead side, offset only */
    }
    rec_dc d[2];
    memset(d, 0, sizeof d);
    /* in pieces, as a device delivers */
    for (int at = 0; at < n; at += 1000) {
        int k = n - at < 1000 ? n - at : 1000;
        rec_dc_block(&d[0], x + 2 * at, k, 2);
        rec_dc_block(&d[1], x + 2 * at + 1, k, 2);
    }
    double pk0 = 0, sum = 0, sq = 0, dead = 0;
    for (int i = 0; i < n; i++) {
        if (i < (int)SEC(0.1)) pk0 = fmax(pk0, fabs((double)x[2 * i]));
        dead = fmax(dead, fabs((double)x[2 * i + 1]));
        if (i >= n / 2) {
            sum += x[2 * i];
            sq += (double)x[2 * i] * x[2 * i];
        }
    }
    CHECK(pk0 < 0.105);                             /* no jump from the offset */
    CHECK(dead < 1e-6);                             /* the dead side is silent */
    CHECK(fabs(sum / (n / 2)) < 1e-4);              /* the offset is gone */
    CHECK_NEAR(sqrt(2 * sq / (n / 2)), 0.1, 0.0002);    /* the tone is whole */
    free(x);
}

/* The real capture path: SDL's dummy recording device delivers (silent) audio. */
static void test_device(recorder *r)
{
    int n = 0;
    SDL_AudioDeviceID *ids = SDL_GetAudioRecordingDevices(&n);
    CHECK(ids && n > 0);
    if (ids && n > 0) {
        CHECK(recorder_open(r, ids[0]) == 0);
        CHECK(recorder_is_device(r, ids[0]) && !recorder_is_device(r, 0));
        recorder_set_playthrough(r, 1, 50);
        rec_status st;
        Uint64 until = SDL_GetTicks() + 15000;          /* a deadline: it ends when the device has delivered */
        do {
            SDL_Delay(20);
            recorder_status(r, &st);
        } while (st.fed < REC_BLOCK * 4 && SDL_GetTicks() < until);
        CHECK(st.fed >= REC_BLOCK * 4 && st.state == REC_MONITORING);
        CHECK(st.channels == 1 || st.channels == 2);    /* as the device says (stereo if it does not) */
        printf("dummy recording device: %d channel(s)\n", st.channels);
        CHECK(recorder_start(r, PATH, 0) == 0);
        until = SDL_GetTicks() + 10000;              /* a deadline, not a margin: slow machines pass */
        do {
            SDL_Delay(20);
            recorder_status(r, &st);
        } while (st.frames < REC_BLOCK && SDL_GetTicks() < until);
        int64_t frames = 0;
        CHECK(recorder_stop(r, &frames) == 0 && frames > 0 && file_frames() == frames);
        recorder_set_playthrough(r, 0, 0);
        recorder_close(r);
        CHECK(!recorder_is_device(r, ids[0]));
    }
    SDL_free(ids);
}

int main(void)
{
    SDL_SetHint(SDL_HINT_AUDIO_DRIVER, "dummy");
    if (!SDL_Init(SDL_INIT_AUDIO)) { printf("SDL_Init: %s\n", SDL_GetError()); return 1; }
    recorder *r = recorder_create();
    CHECK(r != NULL);
    if (!r) return 1;
    test_meter(r);
    test_record_pause(r);
    test_bits(r);
    test_autostop(r);
    test_wait_for_sound(r);
    test_settle(r);
    test_stall(r);
    test_channels(r);
    test_dc_block();
    test_device(r);
    recorder_destroy(r);
    remove(PATH);
    SDL_Quit();
    TEST_DONE();
}
