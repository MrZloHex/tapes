/* The spectrogram's core (spectro.h): the frequency scale, the colour map, a column's rows
 * for tones, tiles from a file (the same from WAV and FLAC, the same however they are read,
 * the colours from the top level, transparent past the end, wide columns as a mean), the
 * level for a zoom, and the table of tiles (asking, taking turns, least recently used). */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "spectro.h"
#include "testutil.h"
#include "wav.h"


static float lum(uint32_t c) { return 0.2126f * (c >> 16 & 255) + 0.7152f * (c >> 8 & 255) + 0.0722f * (c & 255); }

static void test_scale(void)
{
    CHECK(spectro_fft_size(48000) == 2048 && spectro_fft_size(44100) == 2048);
    CHECK(spectro_fft_size(16000) == 1024 && spectro_fft_size(8000) == 512);
    CHECK_NEAR(spectro_f_hi(48000), 24000, 1e-9);
    CHECK_NEAR(spectro_f_hi(44100), 22050, 1e-9);
    CHECK_NEAR(spectro_f_hi(96000), 24000, 1e-9);           /* at most 24 kHz */
    CHECK_NEAR(spectro_freq_pos(48000, SPECTRO_F_LO), 0, 1e-6);
    CHECK_NEAR(spectro_freq_pos(48000, 24000), 1, 1e-6);
    CHECK(spectro_freq_pos(48000, 10) == 0);
    for (int i = 0; i <= 10; i++) {
        float t = i / 10.0f;
        CHECK_NEAR(spectro_freq_pos(44100, spectro_pos_freq(44100, t)), t, 1e-5);
    }
    /* the log scale: an octave is the same height everywhere */
    float o1 = spectro_freq_pos(48000, 200) - spectro_freq_pos(48000, 100);
    float o2 = spectro_freq_pos(48000, 8000) - spectro_freq_pos(48000, 4000);
    CHECK_NEAR(o1, o2, 1e-5);
    /* the colours' top follows the peak, within limits */
    CHECK(spectro_top_db(-1) > spectro_top_db(-20));
    CHECK(spectro_top_db(10) <= 0 && spectro_top_db(-150) >= -60 && spectro_top_db(-200) == spectro_top_db(-6));
    /* the level for a zoom: about one column a pixel, within its limits */
    CHECK(spectro_level_for(1024) == 10 && spectro_level_for(1400) == 10 && spectro_level_for(1500) == 11);
    CHECK(spectro_level_for(1) == SPECTRO_LEVEL_MIN && spectro_level_for(1e15) == SPECTRO_LEVEL_MAX);
}

static void test_cmap(void)
{
    uint32_t c0 = spectro_cmap(0), c1 = spectro_cmap(1);
    CHECK(lum(c0) < 12);                                     /* dark */
    CHECK(lum(c1) > 220 && (c1 >> 16 & 255) > 240 && (c1 & 255) < (c1 >> 16 & 255));   /* pale yellow */
    CHECK(spectro_cmap(-1) == c0 && spectro_cmap(2) == c1 && spectro_cmap(NAN) == c0);
    CHECK(spectro_cmap(0.82f) == 0xFF6A1F);                  /* Tapes' orange */
    uint32_t p = spectro_cmap(0.35f);                         /* purple: blue and red over green */
    CHECK((p & 255) > (p >> 8 & 255) && (p >> 16 & 255) > (p >> 8 & 255));
    /* brighter all the way up */
    float last = -1;
    int up = 1;
    for (int i = 0; i <= 100; i++) {
        float l = lum(spectro_cmap(i / 100.0f));
        if (l < last - 0.5f) up = 0;
        last = l;
    }
    CHECK(up);
    /* the other maps: dark to light as well, each its own, known by name */
    for (int m = 0; m < SPEC_CMAPS; m++) {
        CHECK(spectro_cmap_find(spectro_cmap_key(m)) == m && spectro_cmap_name(m)[0]);
        CHECK(lum(spectro_cmap_of(m, 0)) < 20 && lum(spectro_cmap_of(m, 1)) > 200);
        CHECK(spectro_cmap_of(m, -1) == spectro_cmap_of(m, 0) && spectro_cmap_of(m, NAN) == spectro_cmap_of(m, 0));
        float lm = -1;
        int upm = 1;
        for (int i = 0; i <= 100; i++) {
            float l = lum(spectro_cmap_of(m, i / 100.0f));
            if (l < lm - 0.5f) upm = 0;
            lm = l;
        }
        CHECK(upm);
        for (int k = 0; k < m; k++) CHECK(spectro_cmap_of(m, 0.5f) != spectro_cmap_of(k, 0.5f));
    }
    CHECK(spectro_cmap_of(SPEC_CMAP_TAPES, 0.82f) == spectro_cmap(0.82f) && spectro_cmap_of(99, 0.3f) == spectro_cmap(0.3f));
    uint32_t g = spectro_cmap_of(SPEC_CMAP_GREY, 0.5f);
    CHECK((g >> 16) == (g >> 8 & 255) && (g & 255) == (g >> 8 & 255));        /* grey is grey */
    CHECK(spectro_cmap_find("plaid") == -1 && !strcmp(spectro_cmap_key(-3), "tapes"));
}

/* The row a frequency falls in (top row first). */
static int row_of(int sr, double f) { return (int)((1 - spectro_freq_pos(sr, f)) * SPECTRO_ROWS); }

static void test_rows(void)
{
    int sr = 48000;
    spectro s;
    CHECK(spectro_init(&s, sr) == TC_OK && s.n == 2048);
    CHECK(spectro_init(&(spectro){ 0 }, 100) == TC_E_ARG);
    float x[2048], db[SPECTRO_ROWS];
    static const double fs[] = { 100, 1000, 7000 };
    for (int k = 0; k < 3; k++) {
        memset(x, 0, sizeof x);
        add_sine(x, 0, 2048, fs[k], 1.0, sr);
        memset(s.acc, 0, (size_t)(s.n / 2 + 1) * sizeof *s.acc);
        spectro_add_power(&s, x);
        spectro_rows_db(&s, 1, db);
        int best = 0;
        for (int r = 1; r < SPECTRO_ROWS; r++)
            if (db[r] > db[best]) best = r;
        CHECK(abs(best - row_of(sr, fs[k])) <= 2);
        CHECK(db[best] > -3 && db[best] < 0.5);              /* a full-scale sine: about 0 dB */
        CHECK(fs[k] * 4 > 24000 || db[row_of(sr, fs[k] * 4)] < -60);
    }
    /* the mean of two spectra: one with the tone, one without, reads 3 dB lower */
    memset(s.acc, 0, (size_t)(s.n / 2 + 1) * sizeof *s.acc);
    memset(x, 0, sizeof x);
    add_sine(x, 0, 2048, 1000, 1.0, sr);
    spectro_add_power(&s, x);
    float one[SPECTRO_ROWS];
    spectro_rows_db(&s, 1, one);
    memset(x, 0, sizeof x);
    spectro_add_power(&s, x);
    spectro_rows_db(&s, 2, db);
    CHECK_NEAR(db[row_of(sr, 1000)], one[row_of(sr, 1000)] - 3.01, 0.05);
    spectro_free(&s);
}

/* A test file of `secs` seconds: hiss at -70 dB, a 1 kHz tone at -6 dB from 2 to 4 s and 300 Hz from
 * 6 s on. */
static float *make_signal(int sr, double secs, int64_t *n)
{
    *n = (int64_t)(secs * sr);
    float *x = calloc((size_t)*n, sizeof *x);
    add_noise(x, 0, *n, -70);
    add_sine(x, 2 * sr, 4 * sr, 1000, 0.5, sr);
    add_sine(x, 6 * sr, *n, 300, 0.5, sr);
    return x;
}

static uint8_t *pix(uint8_t *t, int row, int col) { return t + ((size_t)row * SPECTRO_COLS + col) * 4; }
static float plum(uint8_t *t, int row, int col)
{
    const uint8_t *p = pix(t, row, col);
    return lum((uint32_t)p[0] << 16 | (uint32_t)p[1] << 8 | p[2]);
}

/* A tile of the file with a fresh reader (rpos unknown). */
static int tile_of(const char *path, int64_t a, int64_t b, int level, int64_t index, float top, uint8_t *out)
{
    wav_reader *r;
    wav_info info;
    if (wav_reader_open(path, &r, &info) != TC_OK) return TC_E_IO;
    spectro s;
    int rc = spectro_init(&s, info.sample_rate);
    int64_t rpos = -1;
    if (rc == TC_OK) rc = spectro_tile(&s, r, &rpos, a, b, level, index, top, out, NULL);
    spectro_free(&s);
    wav_reader_close(r);
    return rc;
}

static void test_tiles(void)
{
    int sr = 16000;
    int64_t n;
    float *x = make_signal(sr, 10, &n);
    CHECK(wav_write("test_spectro.wav", x, n, sr) == TC_OK);
    wav_writer *w;
    CHECK(wav_writer_open_format("test_spectro.flac", sr, 16, AF_FLAC, &w) == TC_OK && wav_writer_append(w, x, n) == TC_OK &&
          wav_writer_close(w) == TC_OK);
    free(x);
    size_t sz = (size_t)SPECTRO_ROWS * SPECTRO_COLS * 4;
    uint8_t *t0 = malloc(sz), *t1 = malloc(sz), *t2 = malloc(sz);

    /* level 9: 512 frames a column (32 ms), 256 columns = 8.2 s a tile; the tone shows where it plays */
    CHECK(tile_of("test_spectro.wav", 0, n, 9, 0, -6, t0) == TC_OK);
    int r1k = row_of(sr, 1000), r300 = row_of(sr, 300);
    int c_tone = (int)(3.0 * sr / 512), c_quiet = (int)(1.0 * sr / 512), c_low = (int)(7.0 * sr / 512);
    uint32_t bright = spectro_cmap(0.9f);
    CHECK(lum(pix(t0, r1k, c_tone)[0] << 16 | pix(t0, r1k, c_tone)[1] << 8 | pix(t0, r1k, c_tone)[2]) > 0.8f * lum(bright));
    CHECK(pix(t0, r1k, c_quiet)[0] < 120);                  /* hiss: dark */
    CHECK(pix(t0, r300, c_low)[0] > 200 && pix(t0, r1k, c_low)[0] < 160);
    CHECK(pix(t0, 0, 0)[3] == 255);                          /* opaque where there is sound */

    /* the same tile from FLAC (16 bit, lossless), and when the reader has been elsewhere */
    CHECK(tile_of("test_spectro.flac", 0, n, 9, 0, -6, t1) == TC_OK);
    int diff = 0;
    for (size_t i = 0; i < sz; i++) diff = abs((int)t0[i] - (int)t1[i]) > diff ? abs((int)t0[i] - (int)t1[i]) : diff;
    CHECK(diff <= 3);
    {
        wav_reader *r;
        wav_info info;
        CHECK(wav_reader_open("test_spectro.flac", &r, &info) == TC_OK);
        spectro s;
        CHECK(spectro_init(&s, sr) == TC_OK);
        int64_t rpos = -1;
        CHECK(spectro_tile(&s, r, &rpos, 0, n, 7, 2, -6, t2, NULL) == TC_OK);  /* somewhere else first */
        CHECK(rpos > 0);
        CHECK(spectro_tile(&s, r, &rpos, 0, n, 9, 0, -6, t2, NULL) == TC_OK);
        CHECK(memcmp(t1, t2, sz) == 0);
        /* another map and range: the same place in other colours, quiet parts darker with less range */
        uint8_t *t3 = malloc(sz);
        CHECK(spectro_tile_look(&s, r, &rpos, 0, n, 9, 0, -6, SPEC_CMAP_TAPES, SPECTRO_RANGE_DB, t3, NULL) == TC_OK);
        CHECK(memcmp(t1, t3, sz) == 0);                     /* the usual look is spectro_tile's */
        CHECK(spectro_tile_look(&s, r, &rpos, 0, n, 9, 0, -6, SPEC_CMAP_GREY, SPECTRO_RANGE_DB, t3, NULL) == TC_OK);
        {
            const uint8_t *q = pix(t3, r1k, c_tone);
            CHECK(q[0] == q[1] && q[1] == q[2] && q[0] > 150);   /* grey, and bright where the tone is */
        }
        CHECK(spectro_tile_look(&s, r, &rpos, 0, n, 9, 0, -6, SPEC_CMAP_TAPES, 48, t3, NULL) == TC_OK);
        CHECK(plum(t3, r1k, c_quiet) < plum(t1, r1k, c_quiet));  /* the hiss sinks under a smaller range */
        CHECK(spectro_tile_look(&s, r, &rpos, 0, n, 9, 0, -6, SPEC_CMAP_TAPES, NAN, t3, NULL) == TC_OK);
        CHECK(memcmp(t1, t3, sz) == 0);                     /* no range: the usual */
        free(t3);
        /* a stop asked for ends it */
        volatile int stop = 1;
        CHECK(spectro_tile(&s, r, &rpos, 0, n, 9, 0, -6, t2, &stop) == TC_E_IO);
        spectro_free(&s);
        wav_reader_close(r);
    }

    /* past the end (and past b of a range): transparent */
    CHECK(pix(t0, 10, SPECTRO_COLS - 1)[3] == 255);         /* 8.2 s < 10 s */
    CHECK(tile_of("test_spectro.wav", 0, n, 9, 1, -6, t1) == TC_OK);
    int c_end = (int)((n - 256 * 512) / 512);
    CHECK(pix(t1, 10, c_end - 1)[3] == 255 && pix(t1, 10, c_end + 1)[3] == 0 && pix(t1, 10, SPECTRO_COLS - 1)[3] == 0);
    /* a range of the file: [2 s, 5 s) starts with the tone */
    CHECK(tile_of("test_spectro.wav", 2 * sr, 5 * sr, 9, 0, -6, t1) == TC_OK);
    CHECK(pix(t1, r1k, 3)[0] > 200 && pix(t1, r1k, (int)(2.5 * sr / 512))[0] < 160);
    CHECK(pix(t1, 10, (int)(3.2 * sr / 512))[3] == 0);
    /* the colours go with the top: 30 dB higher, the tone is darker */
    CHECK(tile_of("test_spectro.wav", 0, n, 9, 0, 24, t1) == TC_OK);
    CHECK(pix(t1, r1k, c_tone)[0] < pix(t0, r1k, c_tone)[0]);

    /* wide columns (level 13: 8192 frames, more than the 1024-frame window): the mean of their
     * windows, so a column half in the tone reads about 3 dB under one all in it */
    {
        wav_reader *r;
        wav_info info;
        CHECK(wav_reader_open("test_spectro.wav", &r, &info) == TC_OK);
        spectro s;
        CHECK(spectro_init(&s, sr) == TC_OK);
        int64_t rpos = -1;
        /* the top at 0, range 84: t = (db + 84) / 84 */
        CHECK(spectro_tile(&s, r, &rpos, 0, n, 13, 0, 0, t1, NULL) == TC_OK);
        /* column 3 = [24576, 32768) frames = [1.536 s, 2.048 s): the tone only in its last part;
         * column 4 = [2.048, 2.56) s: all tone */
        CHECK(plum(t1, r1k, 4) > plum(t1, r1k, 3) + 10);
        CHECK(plum(t1, r1k, 3) > plum(t1, r1k, 1) + 10);
        spectro_free(&s);
        wav_reader_close(r);
    }
    free(t0);
    free(t1);
    free(t2);
}

static void test_table(void)
{
    spectro_table t;
    CHECK(spectro_table_init(&t, 4) == TC_OK);
    spectro_slot old;
    spectro_key k[6];
    for (int i = 0; i < 6; i++) k[i] = (spectro_key){ 77, 9, i };
    /* asked in frame 10, in order: the worker takes the first asked */
    for (int i = 0; i < 3; i++) CHECK(spectro_take(&t, k[i], 10, (uint32_t)i, &old) >= 0 && old.state == SPECTRO_FREE);
    CHECK(spectro_find(&t, k[1]) >= 0 && spectro_find(&t, k[5]) < 0);
    CHECK(spectro_count(&t, SPECTRO_WANTED) == 3);
    int w = spectro_next(&t, 10);
    CHECK(w >= 0 && spectro_key_eq(t.slot[w].key, k[0]) && t.slot[w].state == SPECTRO_WORKING);
    /* asked again in a newer frame: it goes first */
    int i2 = spectro_find(&t, k[2]);
    t.slot[i2].used = 11;
    t.slot[i2].order = 0;
    int nx = spectro_next(&t, 11);
    CHECK(nx == i2);
    t.slot[nx].state = SPECTRO_READY;               /* made and shown */
    t.slot[nx].used = 11;
    /* k[1] was last asked in frame 10: in frame 12 it is no longer on the screen and goes */
    CHECK(spectro_next(&t, 12) < 0);
    CHECK(spectro_find(&t, k[1]) < 0 && spectro_count(&t, SPECTRO_WANTED) == 0);
    /* full: the least recently used goes, never one being made, never one used this frame */
    t.slot[w].state = SPECTRO_WORKING;
    CHECK(spectro_take(&t, k[3], 12, 0, &old) >= 0 && old.state == SPECTRO_FREE);
    CHECK(spectro_take(&t, k[4], 12, 1, &old) >= 0 && old.state == SPECTRO_FREE);
    int f = spectro_find(&t, k[3]);
    t.slot[f].state = SPECTRO_READY;
    t.slot[f].tex = (void *)&t;                     /* a payload the owner frees */
    t.slot[f].used = 12;
    /* the table: k0 working, k2 ready (used 11), k3 ready (used 12), k4 wanted (12) */
    int at = spectro_take(&t, k[5], 13, 0, &old);
    CHECK(at >= 0 && old.state == SPECTRO_READY && spectro_key_eq(old.key, k[2]));
    CHECK(spectro_find(&t, k[2]) < 0 && spectro_find(&t, k[0]) >= 0);
    /* everything in use this frame or being made: no room */
    for (int i = 0; i < t.cap; i++)
        if (t.slot[i].state != SPECTRO_WORKING) t.slot[i].used = 14;
    CHECK(spectro_take(&t, (spectro_key){ 77, 9, 99 }, 14, 0, &old) == -1);
    /* the next frame there is: k3, the oldest, with its payload */
    for (int i = 0; i < t.cap; i++)
        if (spectro_key_eq(t.slot[i].key, k[3])) t.slot[i].used = 13;
    CHECK(spectro_take(&t, (spectro_key){ 77, 9, 99 }, 15, 0, &old) >= 0 && old.tex == (void *)&t);
    spectro_table_free(&t);
    /* source keys differ with what they cover */
    CHECK(spectro_hash(0, "a", 1) != spectro_hash(0, "b", 1));
    CHECK(spectro_hash(spectro_hash(0, "a", 1), "b", 1) != spectro_hash(spectro_hash(0, "b", 1), "a", 1));
}

int main(void)
{
    test_scale();
    test_cmap();
    test_rows();
    test_tiles();
    test_table();
    remove("test_spectro.wav");
    remove("test_spectro.flac");
    TEST_DONE();
}
