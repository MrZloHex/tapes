#include "split.h"

#include <math.h>
#include <stdlib.h>

#include "dsp.h"

#define FRAME_S 0.020
#define PAD_S 0.150
#define MIN_SPEECH_DB (-70.0)   /* below this the side holds no usable signal */
#define HISS_PCT 0.10           /* the hiss is the level the quietest tenth of the frames sit at */
#define CLEAN_DIST_DB 50.0      /* hiss this far under the speech or more: the knob is plain dB */
#define MIN_POS 0.1             /* ... less: the knob picks a place between hiss (0) and speech (1) */

void split_params_default(split_params *p)
{
    p->quieter_than_db = 30;
    p->pause_longer_than_s = 2.0;
    p->shortest_note_s = 5.0;
    p->trim_ends = 1;
    p->no_split = 0;
}

static int cmp_double(const void *a, const void *b)
{
    double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

/* ---- stage 1: RMS (dB) of the band-passed signal per 20 ms frame ---- */

struct split_levels {
    dsp_biquad bq[4];
    int64_t flen;           /* samples per frame */
    int64_t in_frame;       /* samples in the current frame */
    double acc;             /* their sum of squares */
    int64_t frames;         /* samples fed */
    double *db;
    int64_t nf, cap;
    int failed;
};

split_levels *split_levels_begin(int sr)
{
    if (sr < 8000) return NULL;
    split_levels *s = calloc(1, sizeof *s);
    if (!s) return NULL;
    double hi = 3000.0 < 0.45 * sr ? 3000.0 : 0.45 * sr;
    dsp_biquad_highpass(&s->bq[0], 300, 0.5412, sr);   /* 4th-order Butterworth pairs */
    dsp_biquad_highpass(&s->bq[1], 300, 1.3066, sr);
    dsp_biquad_lowpass(&s->bq[2], hi, 0.5412, sr);
    dsp_biquad_lowpass(&s->bq[3], hi, 1.3066, sr);
    s->flen = (int64_t)(sr * FRAME_S + 0.5);
    return s;
}

static void push_frame(split_levels *s)
{
    if (s->nf == s->cap) {
        int64_t nc = s->cap ? s->cap * 2 : 4096;
        double *nv = realloc(s->db, (size_t)nc * sizeof *nv);
        if (!nv) { s->failed = 1; return; }
        s->db = nv;
        s->cap = nc;
    }
    s->db[s->nf++] = 10.0 * log10(s->acc / (double)s->in_frame + 1e-12);
    s->acc = 0;
    s->in_frame = 0;
}

int split_levels_feed(split_levels *s, const float *x, int64_t n)
{
    if (!s || (!x && n > 0) || n < 0) return TC_E_ARG;
    for (int64_t i = 0; i < n && !s->failed; i++) {
        float v = x[i];
        for (int k = 0; k < 4; k++) v = dsp_biquad_run(&s->bq[k], v);
        s->acc += (double)v * v;
        if (++s->in_frame == s->flen) push_frame(s);
    }
    s->frames += n;
    return s->failed ? TC_E_NOMEM : TC_OK;
}

int split_levels_end(split_levels *s, double **db, int64_t *nf, int64_t *frames)
{
    if (!s || !db || !nf || !frames) { if (s) free(s->db); free(s); return TC_E_ARG; }
    if (s->in_frame > 0) push_frame(s);
    int rc = s->failed ? TC_E_NOMEM : TC_OK;
    if (rc == TC_OK) { *db = s->db; *nf = s->nf; *frames = s->frames; }
    else free(s->db);
    free(s);
    return rc;
}

/* ---- stage 2: notes from the levels ---- */

int split_notes(const float *x, int64_t n, int sr, const split_params *p,
                split_note **notes, int64_t *count)
{
    if (!p || !notes || !count || (!x && n > 0) || n < 0 || sr < 8000) return TC_E_ARG;
    split_levels *lv = split_levels_begin(sr);
    if (!lv) return TC_E_NOMEM;
    double *db = NULL;
    int64_t nf = 0, fed = 0;
    int rc = split_levels_feed(lv, x, n);
    int rc2 = split_levels_end(lv, &db, &nf, &fed);
    if (rc == TC_OK) rc = rc2;
    if (rc == TC_OK) rc = split_notes_levels(db, nf, n, sr, p, notes, count);
    free(db);
    return rc;
}

int split_measure(const double *db, int64_t nf, double *hiss, double *speech)
{
    if (!db || nf <= 0 || !hiss || !speech) return TC_E_ARG;
    double *sorted = malloc((size_t)nf * sizeof(double));
    if (!sorted) return TC_E_NOMEM;
    for (int64_t i = 0; i < nf; i++) sorted[i] = db[i];
    qsort(sorted, (size_t)nf, sizeof(double), cmp_double);
    *hiss = sorted[(int64_t)(HISS_PCT * (double)(nf - 1))];
    *speech = sorted[(int64_t)(0.95 * (double)(nf - 1))];
    free(sorted);
    return TC_OK;
}

double split_threshold_db(double hiss_db, double speech_db, double quieter_than_db)
{
    double dist = speech_db - hiss_db, thr = speech_db - quieter_than_db;
    if (dist < CLEAN_DIST_DB) {
        double t = 1.0 - quieter_than_db / CLEAN_DIST_DB;
        thr = hiss_db + dist * (t < MIN_POS ? MIN_POS : t);
    }
    return thr;
}

int split_notes_levels(const double *db, int64_t nf, int64_t n, int sr, const split_params *p,
                       split_note **notes, int64_t *count)
{
    if (!p || !notes || !count || (!db && nf > 0) || n < 0 || nf < 0 || sr < 8000) return TC_E_ARG;
    if (p->quieter_than_db < 10 || p->quieter_than_db > 60 ||
        p->pause_longer_than_s < 0.5 || p->pause_longer_than_s > 10 ||
        p->shortest_note_s < 0)
        return TC_E_ARG;
    *notes = NULL;
    *count = 0;
    if (n == 0 || nf == 0) return TC_OK;

    int64_t flen = (int64_t)(sr * FRAME_S + 0.5);
    if (nf > (n + flen - 1) / flen) nf = (n + flen - 1) / flen;
    int64_t pad = (int64_t)(sr * PAD_S + 0.5);
    double *sorted = malloc((size_t)nf * sizeof(double));
    char *quiet = malloc((size_t)nf);
    /* stretch boundaries (frame indices), at most nf + 1 */
    int64_t *bound = malloc((size_t)(nf + 1) * sizeof(int64_t));
    split_note *out = malloc((size_t)(nf + 1) * sizeof(split_note));
    int rc = TC_OK;
    int64_t nb = 0, nout = 0;
    if (!sorted || !quiet || !bound || !out) { rc = TC_E_NOMEM; goto done; }

    for (int64_t i = 0; i < nf; i++) sorted[i] = db[i];
    qsort(sorted, (size_t)nf, sizeof(double), cmp_double);
    double speech = sorted[(int64_t)(0.95 * (double)(nf - 1))];
    double hiss = sorted[(int64_t)(HISS_PCT * (double)(nf - 1))];
    if (speech < MIN_SPEECH_DB) goto done;

    /* "quieter than" counts down from the speech. On a clean side that is the whole
     * story; when the hiss is closer than CLEAN_DIST_DB the same knob is scaled to
     * the hiss-to-speech distance, so every position still moves the threshold
     * (only the very top of the range meets the floor, MIN_POS above the hiss) */
    double thr = split_threshold_db(hiss, speech, p->quieter_than_db);
    for (int64_t i = 0; i < nf; i++) quiet[i] = db[i] < thr;

    /* stretch i spans [bound[i], bound[i+1]); cuts sit in the middle of each pause */
    bound[nb++] = 0;
    if (!p->no_split) {
        int64_t min_run = (int64_t)ceil(p->pause_longer_than_s / FRAME_S - 1e-9);
        for (int64_t i = 0; i < nf;) {
            if (!quiet[i]) { i++; continue; }
            int64_t j = i;
            while (j < nf && quiet[j]) j++;
            if (j - i >= min_run && i > 0 && j < nf) bound[nb++] = (i + j) / 2;   /* leading/trailing silence stays in its note */
            i = j;
        }
    }
    bound[nb++] = nf;

    for (int64_t s = 0; s + 1 < nb; s++) {
        int64_t fa = bound[s], fb = bound[s + 1], first = -1, last = -1;
        for (int64_t i = fa; i < fb; i++)
            if (!quiet[i]) { if (first < 0) first = i; last = i; }
        if (first < 0) continue;                                   /* only silence */
        if (!p->no_split && (double)(last - first + 1) * FRAME_S < p->shortest_note_s) continue;

        int64_t a = fa * flen, b = fb * flen < n ? fb * flen : n;
        if (p->trim_ends) {
            int64_t ta = first * flen - pad, tb = (last + 1) * flen + pad;
            if (ta > a) a = ta;
            if (tb < b) b = tb;
        }
        out[nout].start_frame = a;
        out[nout].end_frame = b;
        nout++;
    }

done:
    free(sorted); free(quiet); free(bound);
    if (rc != TC_OK || nout == 0) { free(out); return rc; }
    *notes = out;
    *count = nout;
    return TC_OK;
}
