#include "measure.h"

#include "dsp.h"
#include "wav.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

static int cmp_float(const void *a, const void *b)
{
    float x = *(const float *)a, y = *(const float *)b;
    return (x > y) - (x < y);
}

float meas_db(double ms) { return ms > 1e-20 ? (float)(10.0 * log10(ms)) : MEAS_NONE; }

int meas_begin(meas_side *m, int sr)
{
    memset(m, 0, sizeof *m);
    if (sr < 1000) return TC_E_ARG;
    m->sr = sr;
    m->fl = sr / 50;
    lufs_kw_init(&m->kw, sr);
    return TC_OK;
}

static int grow(meas_side *m)
{
    int64_t nc = m->cap ? m->cap * 2 : 4096;
    float *ms = realloc(m->ms, (size_t)nc * sizeof *ms);
    if (!ms) return TC_E_NOMEM;
    m->ms = ms;
    float *pk = realloc(m->pk, (size_t)nc * sizeof *pk);
    if (!pk) return TC_E_NOMEM;
    m->pk = pk;
    float *k = realloc(m->kms, (size_t)nc * sizeof *k);
    if (!k) return TC_E_NOMEM;
    m->kms = k;
    uint16_t *c = realloc(m->clip, (size_t)nc * sizeof *c);
    if (!c) return TC_E_NOMEM;
    m->clip = c;
    m->cap = nc;
    return TC_OK;
}

static int close_frame(meas_side *m)
{
    if (m->a_n <= 0) return TC_OK;
    if (m->nf == m->cap && grow(m) != TC_OK) return TC_E_NOMEM;
    m->ms[m->nf] = (float)(m->a_ms / (double)m->a_n);
    m->kms[m->nf] = (float)(m->a_k / (double)m->a_n);
    m->pk[m->nf] = m->a_pk;
    m->clip[m->nf] = (uint16_t)(m->a_clip > 65535 ? 65535 : m->a_clip);
    m->nf++;
    m->a_ms = m->a_k = 0;
    m->a_pk = 0;
    m->a_clip = 0;
    m->a_n = 0;
    return TC_OK;
}

int meas_feed(meas_side *m, const float *x, int64_t n)
{
    if (!m->fl) return TC_E_ARG;
    for (int64_t i = 0; i < n; i++) {
        float v = x[i], a = fabsf(v);
        double k = lufs_kw_run(&m->kw, v);
        m->a_ms += (double)v * v;
        m->a_k += k * k;
        if (a > m->a_pk) m->a_pk = a;
        if (a >= MEAS_CLIP) m->a_clip++;
        m->sum += v;
        if (++m->a_n == m->fl && close_frame(m) != TC_OK) return TC_E_NOMEM;
    }
    m->n += n;
    return TC_OK;
}

void meas_end(meas_side *m) { close_frame(m); }

void meas_free(meas_side *m)
{
    free(m->ms);
    free(m->pk);
    free(m->kms);
    free(m->clip);
    memset(m, 0, sizeof *m);
}

void meas_get(const meas_side *m, int64_t a, int64_t b, meas_range *out)
{
    *out = (meas_range){ MEAS_NONE, MEAS_NONE, (float)LUFS_NONE, MEAS_NONE, MEAS_NONE, MEAS_NONE, 0, 0 };
    if (!m->fl || m->nf <= 0) return;
    int64_t f0 = a / m->fl, f1 = (b + m->fl - 1) / m->fl;
    if (f0 < 0) f0 = 0;
    if (f1 > m->nf) f1 = m->nf;
    int64_t n = f1 - f0;
    if (n <= 0) return;
    double sum = 0;
    float pk = 0;
    int64_t clip = 0;
    float *sorted = malloc((size_t)n * sizeof *sorted);
    for (int64_t i = f0; i < f1; i++) {
        sum += m->ms[i];
        if (m->pk[i] > pk) pk = m->pk[i];
        clip += m->clip[i];
        if (sorted) sorted[i - f0] = m->ms[i];
    }
    out->peak_db = meas_db((double)pk * pk);
    out->rms_db = meas_db(sum / (double)n);
    out->clipped = clip;
    out->lufs = (float)lufs_gated(m->kms + f0, n, 20, 5);
    if (sorted) {
        qsort(sorted, (size_t)n, sizeof *sorted, cmp_float);
        int64_t k = n / 10 > 0 ? n / 10 : 1;
        double q = 0;
        for (int64_t i = 0; i < k; i++) q += sorted[i];
        q /= (double)k;
        out->floor_db = meas_db(q);
        double sp = 0;
        int64_t ns = 0;
        for (int64_t i = 0; i < n; i++)
            if (sorted[i] > q * 10.0 && sorted[i] > 1e-20f) { sp += sorted[i]; ns++; }
        if (ns > 0 && q > 1e-20) {
            out->speech_db = meas_db(sp / (double)ns);
            out->snr_db = out->speech_db - out->floor_db;
        }
        free(sorted);
    }
}

void meas_all(const meas_side *m, meas_range *out)
{
    meas_get(m, 0, m->n, out);
    out->dc = m->n > 0 ? m->sum / (double)m->n : 0;
}

void meas_hist_db(const double *db, int64_t n, double lo, double hi, int bins, float *out)
{
    for (int k = 0; k < bins; k++) out[k] = 0;
    if (!db || bins <= 0 || !(hi > lo)) return;
    double scale = bins / (hi - lo);
    for (int64_t i = 0; i < n; i++) {
        double v = (db[i] - lo) * scale;
        if (v >= 0 && v < bins) out[(int)v] += 1;
    }
}

void meas_hist_ms(const float *ms, int64_t n, double lo, double hi, int bins, float *out)
{
    for (int k = 0; k < bins; k++) out[k] = 0;
    if (!ms || bins <= 0 || !(hi > lo)) return;
    double scale = bins / (hi - lo);
    for (int64_t i = 0; i < n; i++) {
        if (!(ms[i] > 1e-20f)) continue;
        double v = (10.0 * log10(ms[i]) - lo) * scale;
        if (v >= 0 && v < bins) out[(int)v] += 1;
    }
}

typedef struct { float e; int64_t at; } cand;

static int cmp_cand(const void *a, const void *b)
{
    const cand *x = a, *y = b;
    if (x->e != y->e) return (x->e > y->e) - (x->e < y->e);
    return (x->at > y->at) - (x->at < y->at);
}

static int cmp_i64(const void *a, const void *b)
{
    int64_t x = *(const int64_t *)a, y = *(const int64_t *)b;
    return (x > y) - (x < y);
}

int meas_quiet_starts(const meas_side *m, int64_t len, int count, int64_t *starts)
{
    if (!m->fl || m->nf <= 0 || len <= 0 || count <= 0) return 0;
    int64_t wf = (len + m->fl - 1) / m->fl;
    if (wf > m->nf) return 0;
    int64_t nc = m->nf - wf + 1;
    if (nc <= 0) return 0;
    cand *c = malloc((size_t)nc * sizeof *c);
    unsigned char *taken = calloc((size_t)m->nf, 1);
    if (!c || !taken) { free(c); free(taken); return 0; }
    double run = 0;
    for (int64_t i = 0; i < wf; i++) run += m->ms[i];
    for (int64_t i = 0; i < nc; i++) {
        if (i > 0) run += m->ms[i + wf - 1] - m->ms[i - 1];
        c[i].e = (float)(run > 0 ? run / (double)wf : 0);
        c[i].at = i;
    }
    qsort(c, (size_t)nc, sizeof *c, cmp_cand);
    int got = 0;
    /* digital silence (padding, a muted input) has no hiss to show: only where there is sound */
    for (int pass = 0; pass < 2 && got < count; pass++)
        for (int64_t k = 0; k < nc && got < count; k++) {
            if ((c[k].e > 1e-20f) != (pass == 0)) continue;
            int64_t f = c[k].at;
            int free_ = 1;
            for (int64_t j = f; j < f + wf && free_; j++)
                if (taken[j]) free_ = 0;
            if (!free_) continue;
            int64_t s0 = f * m->fl;
            if (s0 + len > m->n) continue;
            memset(taken + f, 1, (size_t)wf);
            starts[got++] = s0;
        }
    free(c);
    free(taken);
    qsort(starts, (size_t)got, sizeof *starts, cmp_i64);
    return got;
}

int meas_hum_lines(const float *pw, int nb, double bin_hz, int f0, float *over_db)
{
    int found = 0;
    for (int h = 1; h <= 5; h++) {
        over_db[h - 1] = MEAS_NONE;
        if (!pw || bin_hz <= 0 || f0 <= 0) continue;
        int c = (int)lround(h * f0 / bin_hz);
        if (c < 1 || c + 11 >= nb) continue;
        float line = 0;
        for (int d = -1; d <= 1; d++)
            if (pw[c + d] > line) line = pw[c + d];
        /* the spectrum around it: 4 to 10 bins away (clear of the window's main lobe), on
         * both sides where there is room above the lowest bins (DC leaks into those) */
        float side[14];
        int ns = 0;
        for (int d = 4; d <= 10; d++) {
            if (c - d >= 2) side[ns++] = pw[c - d];
            side[ns++] = pw[c + d];
        }
        qsort(side, (size_t)ns, sizeof *side, cmp_float);
        float med = ns % 2 ? side[ns / 2] : 0.5f * (side[ns / 2 - 1] + side[ns / 2]);
        if (!(line > 1e-30f) || !(med > 1e-30f)) continue;
        over_db[h - 1] = (float)(10.0 * log10((double)line / med));
        if (over_db[h - 1] >= 6) found++;
    }
    return found;
}

/* ---- a note from its file ---- */

int meas_file(const char *path, int64_t a, int64_t b, int click_strength, meas_note *out, const volatile int *stop)
{
    wav_reader *r = NULL;
    wav_info info;
    memset(out, 0, sizeof *out);
    out->peak_db = out->rms_db = out->lufs = out->floor_db = out->snr_db = MEAS_NONE;
    out->speech_pct = -1;
    int rc = wav_reader_open(path, &r, &info);
    if (rc != TC_OK) return rc;
    int sr = info.sample_rate;
    if (b < 0 && info.frames > 0) b = info.frames;
    if (a < 0) a = 0;
    if (sr <= 0 || (a > 0 && wav_reader_seek(r, a) != TC_OK)) {
        wav_reader_close(r);
        return TC_E_FORMAT;
    }
    meas_side m;
    if (meas_begin(&m, sr) != TC_OK) {
        wav_reader_close(r);
        return TC_E_NOMEM;
    }
    int64_t chunk = (int64_t)sr * 10, total = b > a ? b - a : -1;
    /* the hum: the first second of every step-th chunk, up to 60 of them */
    int64_t nchunks = total > 0 ? (total + chunk - 1) / chunk : 60, step = nchunks > 60 ? (nchunks + 59) / 60 : 1;
    float *x = malloc((size_t)chunk * sizeof *x), *hum = malloc((size_t)sr * 60 * sizeof *hum);
    int64_t nhum = 0, clicks = 0, done = 0, k = 0;
    rc = x && hum ? TC_OK : TC_E_NOMEM;
    while (rc == TC_OK) {
        if (stop && *stop) { rc = TC_E_IO; break; }
        int64_t want = total > 0 && total - done < chunk ? total - done : chunk;
        if (want <= 0) break;
        int64_t got = wav_reader_read(r, x, want);
        if (got < 0) { rc = (int)got; break; }
        if (got == 0) break;
        meas_feed(&m, x, got);
        int64_t c = 0;
        if (dsp_click_find(x, got, sr, click_strength, NULL, 0, &c) == TC_OK) clicks += c;
        if (k % step == 0 && nhum + sr <= (int64_t)sr * 60 && got >= sr) {
            memcpy(hum + nhum, x, (size_t)sr * sizeof *hum);
            nhum += sr;
        }
        done += got;
        k++;
    }
    wav_reader_close(r);
    if (rc == TC_OK) {
        meas_end(&m);
        meas_range g;
        meas_all(&m, &g);
        out->peak_db = g.peak_db;
        out->rms_db = g.rms_db;
        out->lufs = g.lufs;
        out->floor_db = g.floor_db;
        out->snr_db = g.snr_db;
        out->clipped = g.clipped;
        if (m.nf > 0 && g.floor_db > MEAS_NONE) {
            double thr = pow(10.0, (g.floor_db + 10) / 10.0);
            int64_t sp = 0;
            for (int64_t f = 0; f < m.nf; f++)
                if (m.ms[f] >= thr) sp++;
            out->speech_pct = (float)(100.0 * (double)sp / (double)m.nf);
        }
        out->hum = nhum >= sr ? dsp_hum_detect(hum, nhum, sr) : 0;
        out->clicks = clicks;
    }
    meas_free(&m);
    free(x);
    free(hum);
    return rc;
}
