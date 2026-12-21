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
#define BLIP_FRAMES 6           /* a noise of up to 120 ms inside a pause (the REC button's click,
                                   a bump of the recorder) does not end the pause ... */
#define BLIP_SIDE 25            /* ... when 0.5 s of quiet lies on each side of it */

void split_params_default(split_params *p)
{
    p->quieter_than_db = 30;
    p->pause_longer_than_s = 4.0;
    p->shortest_note_s = 5.0;
    p->trim_ends = 1;
    p->no_split = 0;
}

static const double SCALE_PAUSE_S[SPLIT_SCALE_MAX + 1] = { 10, 8, 6, 5, 4, 3, 2.5, 2, 1.5, 1, 0.8 };

void split_scale(int pos, double *pause_s, double *quieter_db)
{
    pos = pos < 0 ? 0 : pos > SPLIT_SCALE_MAX ? SPLIT_SCALE_MAX : pos;
    *pause_s = SCALE_PAUSE_S[pos];
    *quieter_db = 38 - 2 * pos;
}

int split_scale_of(double pause_s, double quieter_db)
{
    for (int i = 0; i <= SPLIT_SCALE_MAX; i++) {
        double ps, q;
        split_scale(i, &ps, &q);
        if (fabs(ps - pause_s) < 1e-6 && fabs(q - quieter_db) < 1e-6) return i;
    }
    return -1;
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
    char *pq = malloc((size_t)nf);          /* quiet, with the blips inside pauses filled in */
    char *inpause = calloc((size_t)nf, 1);  /* frames of a pause long enough to cut at */
    /* stretch boundaries (frame indices), at most nf + 1 */
    int64_t *bound = malloc((size_t)(nf + 1) * sizeof(int64_t));
    split_note *out = malloc((size_t)(nf + 1) * sizeof(split_note));
    int rc = TC_OK;
    int64_t nb = 0, nout = 0;
    if (!sorted || !quiet || !pq || !inpause || !bound || !out) { rc = TC_E_NOMEM; goto done; }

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

    /* A pause is a run of quiet frames, a short blip of noise inside it included:
     * a click between two notes would otherwise halve the pause, and a cut that a
     * longer pause should have made would be lost. */
    for (int64_t i = 0; i < nf; i++) pq[i] = quiet[i];
    for (int64_t i = 1; i < nf;) {
        if (quiet[i]) { i++; continue; }
        int64_t j = i;
        while (j < nf && !quiet[j]) j++;
        if (j < nf && quiet[i - 1] && j - i <= BLIP_FRAMES) {
            int64_t l = 0, r = 0;           /* a real pause on both sides of it, not flicker in noise */
            while (l < BLIP_SIDE && i - 1 - l >= 0 && quiet[i - 1 - l]) l++;
            while (r < BLIP_SIDE && j + r < nf && quiet[j + r]) r++;
            if (l == BLIP_SIDE && r == BLIP_SIDE)
                for (int64_t k = i; k < j; k++) pq[k] = 1;
        }
        i = j;
    }

    /* stretch i spans [bound[i], bound[i+1]); cuts sit in the middle of each pause */
    bound[nb++] = 0;
    if (!p->no_split) {
        int64_t min_run = (int64_t)ceil(p->pause_longer_than_s / FRAME_S - 1e-9);
        for (int64_t i = 0; i < nf;) {
            if (!pq[i]) { i++; continue; }
            int64_t j = i;
            while (j < nf && pq[j]) j++;
            if (j - i >= min_run) {
                for (int64_t k = i; k < j; k++) inpause[k] = 1;
                if (i > 0 && j < nf) bound[nb++] = (i + j) / 2;   /* leading/trailing silence stays in its note */
            }
            i = j;
        }
    }
    bound[nb++] = nf;

    /* the stretches that hold sound: [fa, fb) with its first and last sound frame */
    int64_t ns = 0;
    int64_t *sfa = malloc((size_t)nb * sizeof(int64_t)), *sfb = malloc((size_t)nb * sizeof(int64_t));
    int64_t *sfirst = malloc((size_t)nb * sizeof(int64_t)), *slast = malloc((size_t)nb * sizeof(int64_t));
    if (!sfa || !sfb || !sfirst || !slast) { free(sfa); free(sfb); free(sfirst); free(slast); rc = TC_E_NOMEM; goto done; }
    for (int64_t s = 0; s + 1 < nb; s++) {
        int64_t fa = bound[s], fb = bound[s + 1], first = -1, last = -1;
        for (int64_t i = fa; i < fb; i++)
            if (!quiet[i] && !inpause[i]) { if (first < 0) first = i; last = i; }
        if (first < 0) continue;                                   /* only silence */
        sfa[ns] = fa; sfb[ns] = fb; sfirst[ns] = first; slast[ns] = last;
        ns++;
    }
    /* a stretch shorter than the shortest note joins the neighbour across the shorter
     * pause (the only one at the side's ends), so no sound is dropped */
    while (!p->no_split && ns > 1) {
        int64_t w = -1;
        for (int64_t i = 0; i < ns; i++)
            if ((double)(slast[i] - sfirst[i] + 1) * FRAME_S < p->shortest_note_s &&
                (w < 0 || slast[i] - sfirst[i] < slast[w] - sfirst[w]))
                w = i;
        if (w < 0) break;
        int64_t to;
        if (w == 0) to = 1;
        else if (w == ns - 1) to = ns - 2;
        else to = sfirst[w] - slast[w - 1] <= sfirst[w + 1] - slast[w] ? w - 1 : w + 1;
        int64_t lo = to < w ? to : w, hi = to < w ? w : to;
        sfb[lo] = sfb[hi];
        slast[lo] = slast[hi];
        for (int64_t i = hi; i + 1 < ns; i++) {
            sfa[i] = sfa[i + 1]; sfb[i] = sfb[i + 1]; sfirst[i] = sfirst[i + 1]; slast[i] = slast[i + 1];
        }
        ns--;
    }
    for (int64_t s = 0; s < ns; s++) {
        int64_t first = sfirst[s], last = slast[s];
        int64_t a = sfa[s] * flen, b = sfb[s] * flen < n ? sfb[s] * flen : n;
        if (p->trim_ends) {
            int64_t ta = first * flen - pad, tb = (last + 1) * flen + pad;
            if (ta > a) a = ta;
            if (tb < b) b = tb;
        }
        out[nout].start_frame = a;
        out[nout].end_frame = b;
        nout++;
    }
    free(sfa); free(sfb); free(sfirst); free(slast);

done:
    free(sorted); free(quiet); free(pq); free(inpause); free(bound);
    if (rc != TC_OK || nout == 0) { free(out); return rc; }
    *notes = out;
    *count = nout;
    return TC_OK;
}
