/* tapes-cli seed-demo: a demo library shaped like the design mockup, with
 * synthetic audio (speech-like tone bursts, hiss and 50 Hz hum) so the GUI can
 * be developed and checked without a real tape. A developer tool. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "dsp.h"
#include "library.h"
#include "tcfile.h"
#include "wav.h"

#define RATE 16000
#define PI2 6.28318530717958647692

typedef struct {
    const char *title;
    int seconds;
    const char *tags;          /* csv or NULL */
    int clean;                 /* make a cleaned copy */
    const char *recorded, *notes;
    const lib_segment *segs;
    size_t n_segs;
} demo_note;

typedef struct {
    const char *name, *cassette;
    char side;
    double speed;
    int day;                   /* digitized on <day> dec 2026 */
    const demo_note *notes;
    size_t n;
} demo_side;

static const lib_segment SEG_CAR[] = {
    { 2000, 9000, "Remind me to call the garage about the brakes on Monday.", NULL },
    { 31000, 52000, "And the insurance runs out at the end of the month, the papers are in the blue folder.", NULL },
};
static const lib_segment SEG_LETTER1[] = {
    { 4000, 30000, "Hello everyone. I am recording this on the balcony, so there may be some wind.", NULL },
    { 31000, 70000, "We arrived on Tuesday. The train was late, but the weather has been lovely all week.", NULL },
    { 72000, 120000, "Tomorrow we are going to the market to buy the things on your list.", NULL },
    { 125000, 200000, "I will send the second part of this letter as soon as the tape comes back.", NULL },
};
static const lib_segment SEG_LETTER2[] = {
    { 3000, 60000, "This is the second part. The children send their love and a drawing.", NULL },
    { 64000, 180000, "We visited the old house. The garden is still there, smaller than I remembered.", NULL },
    { 190000, 300000, "Write back soon, and tell us when you can come in the summer.", NULL },
};
static const lib_segment SEG_BABUSHKA[] = {
    { 2000, 20000, "\xD0\x97\xD0\xB4\xD1\x80\xD0\xB0\xD0\xB2\xD1\x81\xD1\x82\xD0\xB2\xD1\x83\xD0\xB9, "
                   "\xD0\xB1\xD0\xB0\xD0\xB1\xD1\x83\xD1\x88\xD0\xBA\xD0\xB0! \xD0\x9F\xD0\xB8\xD1\x88\xD1\x83 "
                   "\xD1\x82\xD0\xB5\xD0\xB1\xD0\xB5 \xD0\xBD\xD0\xB0 \xD0\xBA\xD0\xB0\xD1\x81\xD1\x81\xD0\xB5"
                   "\xD1\x82\xD1\x83, \xD1\x82\xD0\xB0\xD0\xBA \xD0\xB1\xD1\x8B\xD1\x81\xD1\x82\xD1\x80\xD0\xB5"
                   "\xD0\xB5.", NULL },
    { 21000, 44000, "\xD0\xA3 \xD0\xBD\xD0\xB0\xD1\x81 \xD0\xB2\xD1\x81\xD1\x91 \xD1\x85\xD0\xBE\xD1\x80\xD0"
                    "\xBE\xD1\x88\xD0\xBE, \xD0\x9C\xD0\xB0\xD1\x88\xD0\xB0 \xD0\xBF\xD0\xBE\xD1\x88\xD0\xBB"
                    "\xD0\xB0 \xD0\xB2 \xD1\x88\xD0\xBA\xD0\xBE\xD0\xBB\xD1\x83 \xD0\xB8 \xD1\x83\xD0\xB6\xD0"
                    "\xB5 \xD1\x87\xD0\xB8\xD1\x82\xD0\xB0\xD0\xB5\xD1\x82 \xD0\xBF\xD0\xBE \xD1\x81\xD0\xBB"
                    "\xD0\xBE\xD0\xB3\xD0\xB0\xD0\xBC.", NULL },
    { 45000, 70000, "\xD0\x9F\xD1\x80\xD0\xB8\xD0\xB5\xD0\xB4\xD0\xB5\xD0\xBC \xD0\xBB\xD0\xB5\xD1\x82\xD0"
                    "\xBE\xD0\xBC, \xD0\xBF\xD1\x80\xD0\xB8\xD0\xB2\xD0\xB5\xD0\xB7\xD1\x91\xD0\xBC "
                    "\xD0\xB2\xD0\xB0\xD1\x80\xD0\xB5\xD0\xBD\xD1\x8C\xD0\xB5 \xD0\xB8 \xD1\x84\xD0\xBE\xD1"
                    "\x82\xD0\xBE\xD0\xB3\xD1\x80\xD0\xB0\xD1\x84\xD0\xB8\xD0\xB8.", NULL },
};
#define SEGS(a) a, sizeof a / sizeof *a

static const demo_note TAPE01_A[] = {
    { "Shopping for the dacha", 41, "errands", 1, "", "", NULL, 0 },
    { "\xD0\x9F\xD0\xB8\xD1\x81\xD1\x8C\xD0\xBC\xD0\xBE \xD0\xB1\xD0\xB0\xD0\xB1\xD1\x83\xD1\x88\xD0\xBA\xD0\xB5",
      72, "family, letters", 1, "winter 1995", "", SEGS(SEG_BABUSHKA) },
    { "Phone numbers", 27, NULL, 0, "", "", NULL, 0 },
    { "Grandmother's recipe", 65, "family", 1, "", "apple pie", NULL, 0 },
    { "Weather on the first of May", 38, NULL, 1, "1 may 1996", "", NULL, 0 },
    { "Birthday wishes", 52, "family", 1, "", "", NULL, 0 },
    { "Untitled note 4", 33, NULL, 0, "", "", NULL, 0 },
    { "Car repair costs", 46, NULL, 1, "", "", NULL, 0 },
};
static const demo_note TAPE02_A[] = {
    { "Shopping list", 48, "errands", 1, "", "", NULL, 0 },
    { "Reminder about the car", 80, "errands", 1, "", "", SEGS(SEG_CAR) },
    { "Voice letter, part one", 222, "family, letters", 1, "spring 1996 (approx.)",
      "Some wind noise at the start.", SEGS(SEG_LETTER1) },
    { "Voice letter, part two", 307, "family, letters", 1, "spring 1996 (approx.)", "", SEGS(SEG_LETTER2) },
};
static const demo_note TAPE02_B[] = {
    { "Untitled note 1", 375, NULL, 1, "", "", NULL, 0 },
    { "Untitled note 2", 271, NULL, 1, "", "", NULL, 0 },
    { "Untitled note 3", 146, NULL, 0, "", "", NULL, 0 },
};
static const demo_note TAPE03_A[] = {
    { "Lecture notes, part 1", 130, NULL, 1, "", "", NULL, 0 },
    { "Letter from Kyiv", 90, "letters", 1, "", "", NULL, 0 },
    { "Song for Masha", 65, "family", 1, "", "", NULL, 0 },
    { "Untitled note 5", 50, NULL, 0, "", "", NULL, 0 },
};

static const demo_side SIDES[] = {
    { "Tape 01", "MC-60", 'A', 2.4, 2, TAPE01_A, sizeof TAPE01_A / sizeof *TAPE01_A },
    { "Tape 02", "MC-60", 'A', 2.4, 14, TAPE02_A, sizeof TAPE02_A / sizeof *TAPE02_A },
    { "Tape 02", "MC-60", 'B', 2.4, 14, TAPE02_B, sizeof TAPE02_B / sizeof *TAPE02_B },
    { "Tape 03", "MC-90", 'A', 1.2, 16, TAPE03_A, sizeof TAPE03_A / sizeof *TAPE03_A },
};

/* ---- synthetic audio ---- */

static uint32_t g_rng = 1;
static double rnd(void)                       /* [0, 1) */
{
    g_rng = g_rng * 1664525u + 1013904223u;
    return (double)(g_rng >> 8) / 16777216.0;
}

#define TABLE 512
#define VOWELS 4

/* One period of a voiced sound with two formants, unit peak. */
static void vowel_table(float *t, double f0, double f1, double f2)
{
    double peak = 0;
    for (int i = 0; i < TABLE; i++) {
        double v = 0;
        for (int h = 1; h <= 30 && h * f0 < RATE / 2; h++) {
            double f = h * f0;
            double w = exp(-pow((f - f1) / 180, 2)) + 0.6 * exp(-pow((f - f2) / 260, 2)) + 0.25 / h;
            v += w * sin(PI2 * h * i / TABLE);
        }
        t[i] = (float)v;
        if (fabs(v) > peak) peak = fabs(v);
    }
    for (int i = 0; i < TABLE; i++) t[i] = (float)(t[i] / peak);
}

/* Speech-like note: syllables in words in phrases, pauses shorter than a split. */
static void synth_note(float *x, int64_t n, int seed)
{
    g_rng = (uint32_t)seed * 2654435761u + 17;
    float tables[VOWELS][TABLE];
    double base = 95 + 120 * rnd();
    for (int v = 0; v < VOWELS; v++)
        vowel_table(tables[v], base, 300 + 500 * rnd(), 900 + 1300 * rnd());
    double r = rnd(), level = 0.06 + 0.4 * r * r;
    double swell_t = RATE * (15 + 40 * rnd()), swell_ph = PI2 * rnd();   /* speaker moving about */
    int64_t i = (int64_t)(RATE * (0.2 + 0.3 * rnd()));
    int words_left = 4 + (int)(6 * rnd());
    double phase = 0;
    while (i < n) {
        int syl = 1 + (int)(3 * rnd());
        double swell = 0.35 + 0.65 * (0.5 + 0.5 * sin(PI2 * (double)i / swell_t + swell_ph));
        double word_amp = level * swell * (0.4 + 0.6 * rnd());
        for (int k = 0; k < syl && i < n; k++) {
            int64_t len = (int64_t)(RATE * (0.11 + 0.17 * rnd()));
            const float *t = tables[(int)(VOWELS * rnd())];
            double f0 = base * (0.85 + 0.3 * rnd()), glide = (rnd() - 0.5) * 0.4 / (double)len;
            for (int64_t j = 0; j < len && i + j < n; j++) {
                double env = sin(3.14159265 * (double)j / (double)len);
                double f = f0 * (1 + glide * (double)j);
                phase += f / RATE * TABLE;
                if (phase >= TABLE) phase -= TABLE;
                int p = (int)phase;
                double fr = phase - p, s = t[p] + fr * (t[(p + 1) % TABLE] - t[p]);
                x[i + j] += (float)(word_amp * env * env * s);
            }
            i += len;
            if (rnd() < 0.25 && i < n) {                     /* an "s" */
                int64_t sl = (int64_t)(RATE * (0.05 + 0.07 * rnd()));
                float prev = 0;
                for (int64_t j = 0; j < sl && i + j < n; j++) {
                    float w = (float)(rnd() * 2 - 1);
                    x[i + j] += (float)(word_amp * 0.25 * sin(3.14159265 * (double)j / (double)sl)) * (w - prev);
                    prev = w;
                }
                i += sl;
            }
            i += (int64_t)(RATE * (0.02 + 0.04 * rnd()));
        }
        i += (int64_t)(RATE * (0.08 + 0.15 * rnd()));
        if (--words_left == 0) {                             /* end of a phrase */
            i += (int64_t)(RATE * (0.35 + 0.6 * rnd()));
            words_left = 4 + (int)(6 * rnd());
            r = rnd();
            level = 0.06 + 0.4 * r * r;
        }
    }
}

/* Tape noise over the whole side: hiss and mains hum with a third harmonic. */
static void add_tape_noise(float *x, int64_t n, int seed)
{
    g_rng = (uint32_t)seed * 7919u + 3;
    double c1 = cos(PI2 * 50 / RATE), s1 = sin(PI2 * 50 / RATE);
    double re = 1, im = 0, prev = 0;
    for (int64_t i = 0; i < n; i++) {
        double w = rnd() * 2 - 1;
        double hiss = 0.0025 * (w - 0.6 * prev);              /* a little brighter than white */
        prev = w;
        double nr = re * c1 - im * s1, ni = re * s1 + im * c1;
        re = nr;
        im = ni;
        double s3 = im * (3 - 4 * im * im);                  /* sin(3x) */
        x[i] += (float)(hiss + 0.003 * im + 0.0012 * s3);
    }
}

/* ---- the library ---- */

static int dir_is_empty_or_missing(const char *path) { return tc_dir_empty(path); }

static int64_t dec_day(int day)
{
    struct tm tm;
    memset(&tm, 0, sizeof tm);
    tm.tm_year = 2026 - 1900;
    tm.tm_mon = 11;
    tm.tm_mday = day;
    tm.tm_hour = 12;
    tm.tm_isdst = -1;
    return (int64_t)mktime(&tm);
}

static int fail(const char *what, int rc)
{
    fprintf(stderr, "tapes-cli seed-demo: %s: %s\n", what, tc_strerror(rc));
    return 1;
}

static int seed_side(lib *l, const char *root, const demo_side *sd, int64_t tape_id, int tape_no, int *seed)
{
    const int64_t gap = 3 * RATE, lead = 2 * RATE;
    int64_t total = lead;
    for (size_t i = 0; i < sd->n; i++) total += (int64_t)sd->notes[i].seconds * RATE + (i + 1 < sd->n ? gap : 0);
    total += lead;
    float *x = calloc((size_t)total, sizeof *x);
    lib_note_new *nn = calloc(sd->n, sizeof *nn);
    char (*cpaths)[64] = calloc(sd->n, sizeof *cpaths);
    if (!x || !nn || !cpaths) { free(x); free(nn); free(cpaths); return fail("memory", TC_E_NOMEM); }

    int64_t pos = lead;
    for (size_t i = 0; i < sd->n; i++) {
        int64_t len = (int64_t)sd->notes[i].seconds * RATE;
        synth_note(x + pos, len, ++*seed);
        nn[i].title = sd->notes[i].title;
        nn[i].start_frame = pos;
        nn[i].end_frame = pos + len;
        nn[i].recorded_text = sd->notes[i].recorded;
        nn[i].notes_text = sd->notes[i].notes;
        pos += len + gap;
    }
    add_tape_noise(x, total, *seed);

    char rel[64], path[1200];
    snprintf(rel, sizeof rel, "audio/tape%02d-%c.wav", tape_no, sd->side);
    snprintf(path, sizeof path, "%s/%s", root, rel);
    int rc = wav_write(path, x, total, RATE);
    if (rc != TC_OK) { free(x); free(nn); free(cpaths); return fail(path, rc); }

    clean_settings cs;
    clean_settings_default(&cs);
    cs.hiss_on = 1;
    cs.hum_on = 1;
    cs.hum_f0 = 50;
    cs.level_on = 1;
    for (size_t i = 0; i < sd->n && rc == TC_OK; i++) {
        if (!sd->notes[i].clean) continue;
        float *y;
        int64_t m;
        int64_t a = nn[i].start_frame, b = nn[i].end_frame;
        rc = clean_apply(x + a, b - a, RATE, &cs, &y, &m);
        if (rc != TC_OK) break;
        snprintf(cpaths[i], sizeof cpaths[i], "audio/tape%02d-%c-%02u-clean.wav", tape_no, sd->side, (unsigned)(i + 1));
        snprintf(path, sizeof path, "%s/%s", root, cpaths[i]);
        rc = wav_write(path, y, m, RATE);
        free(y);
        nn[i].cleaned_path = cpaths[i];
    }
    free(x);
    if (rc != TC_OK) { free(nn); free(cpaths); return fail("cleaning", rc); }

    lib_side_new side;
    memset(&side, 0, sizeof side);
    side.tape_id = tape_id;
    side.side = sd->side;
    side.speed_cms = sd->speed;
    side.sample_rate = RATE;
    side.frames = total;
    side.original_path = rel;
    side.digitized_at = dec_day(sd->day);
    side.clean = cs;
    int64_t *ids = calloc(sd->n, sizeof *ids);
    rc = ids ? lib_side_add(l, &side, nn, sd->n, NULL, ids) : TC_E_NOMEM;
    for (size_t i = 0; i < sd->n && rc == TC_OK; i++) {
        if (sd->notes[i].tags) rc = lib_note_set_tags(l, ids[i], sd->notes[i].tags);
        if (rc == TC_OK && sd->notes[i].n_segs)
            rc = lib_transcript_replace(l, ids[i], sd->notes[i].segs, sd->notes[i].n_segs);
    }
    free(ids);
    free(nn);
    free(cpaths);
    if (rc != TC_OK) return fail("database", rc);
    printf("  %s side %c: %u notes, %.1f min\n", sd->name, sd->side, (unsigned)sd->n, (double)total / RATE / 60);
    return 0;
}

int cmd_seed_demo(const char *root)
{
    if (!dir_is_empty_or_missing(root)) {
        fprintf(stderr, "tapes-cli seed-demo: %s is not empty; give a new or empty directory\n", root);
        return 1;
    }
    lib *l;
    int rc = lib_open(root, &l);
    if (rc != TC_OK) return fail(root, rc);
    printf("seeding a demo library in %s\n", root);
    int64_t tape_ids[3] = { 0, 0, 0 };
    int seed = 0, err = 0;
    for (size_t i = 0; i < sizeof SIDES / sizeof *SIDES && !err; i++) {
        int no = SIDES[i].name[6] - '0';          /* "Tape 0N" */
        if (!tape_ids[no - 1]) {
            rc = lib_tape_create(l, SIDES[i].name, SIDES[i].cassette, &tape_ids[no - 1]);
            if (rc != TC_OK) { err = fail("database", rc); break; }
        }
        err = seed_side(l, root, &SIDES[i], tape_ids[no - 1], no, &seed);
    }
    lib_close(l);
    if (!err) puts("done");
    return err;
}
