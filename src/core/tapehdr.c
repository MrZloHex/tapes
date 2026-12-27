/* The tape header: see tapehdr.h. */
#include "tapehdr.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fft.h"

#define TWO_PI 6.28318530717958647692

/* ---- the bytes ---- */

uint16_t th_crc16(const uint8_t *p, size_t n)
{
    uint16_t c = 0xFFFF;
    for (size_t i = 0; i < n; i++) {
        c ^= (uint16_t)(p[i] << 8);
        for (int k = 0; k < 8; k++) c = (uint16_t)(c & 0x8000 ? (c << 1) ^ 0x1021 : c << 1);
    }
    return c;
}

/* Days since 1970-01-01 of a date (Howard Hinnant's days_from_civil). */
static long civil_days(int y, int m, int d)
{
    y -= m <= 2;
    long era = (y >= 0 ? y : y - 399) / 400;
    long yoe = y - era * 400;
    long doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    long doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

int th_days(int year, int month, int day)
{
    if (year < 2000 || month < 1 || month > 12 || day < 1 || day > 31) return 0;
    return (int)(civil_days(year, month, day) - civil_days(2000, 1, 1));
}

void th_date(int days, int *year, int *month, int *day)
{
    long z = days + civil_days(2000, 1, 1) + 719468;
    long era = (z >= 0 ? z : z - 146096) / 146097;
    long doe = z - era * 146097;
    long yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    long doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    long mp = (5 * doy + 2) / 153;
    int d = (int)(doy - (153 * mp + 2) / 5 + 1), m = (int)(mp < 10 ? mp + 3 : mp - 9);
    *year = (int)(yoe + era * 400 + (m <= 2));
    *month = m;
    *day = d;
}

void th_pack(const th_info *h, uint8_t out[TH_BYTES])
{
    memset(out, 0, TH_BYTES);
    out[0] = 'T';
    out[1] = 'H';
    out[2] = TH_VERSION;
    out[3] = (uint8_t)(h->side == 'A' || h->side == 'B' ? h->side : 0);
    int sp = h->speed10 == 24 ? 1 : h->speed10 == 12 ? 2 : 0;
    out[4] = (uint8_t)((h->at_end ? 1 : 0) | sp << 1);
    for (int i = 0; i < 4; i++) out[5 + i] = (uint8_t)(h->tape_id >> (8 * i));
    int days = h->year ? th_days(h->year, h->month, h->day) : 0;
    if (days < 0 || days > 65535) days = 0;
    out[9] = (uint8_t)days;
    out[10] = (uint8_t)(days >> 8);
    for (int i = 0; i < TH_LABEL && h->label[i]; i++) {
        unsigned char c = (unsigned char)h->label[i];
        out[11 + i] = c >= 32 && c < 127 ? c : '?';
    }
    uint16_t c = th_crc16(out, TH_BYTES - 2);
    out[TH_BYTES - 2] = (uint8_t)c;
    out[TH_BYTES - 1] = (uint8_t)(c >> 8);
}

int th_unpack(const uint8_t in[TH_BYTES], th_info *h)
{
    if (in[0] != 'T' || in[1] != 'H' || in[2] != TH_VERSION) return -1;
    uint16_t c = th_crc16(in, TH_BYTES - 2);
    if (in[TH_BYTES - 2] != (uint8_t)c || in[TH_BYTES - 1] != (uint8_t)(c >> 8)) return -1;
    th_info r;
    memset(&r, 0, sizeof r);
    r.side = in[3] == 'A' || in[3] == 'B' ? (char)in[3] : 0;
    r.at_end = in[4] & 1;
    int sp = (in[4] >> 1) & 3;
    r.speed10 = sp == 1 ? 24 : sp == 2 ? 12 : 0;
    for (int i = 0; i < 4; i++) r.tape_id |= (uint32_t)in[5 + i] << (8 * i);
    int days = in[9] | in[10] << 8;
    if (days) th_date(days, &r.year, &r.month, &r.day);
    for (int i = 0; i < TH_LABEL; i++) {
        unsigned char ch = in[11 + i];
        if (!ch) break;
        r.label[i] = ch >= 32 && ch < 127 ? (char)ch : '?';
    }
    *h = r;
    return 0;
}

/* ---- writing ---- */

typedef struct {
    float *x;                           /* NULL: only counting */
    int64_t n;
    double ph;
    int sr;
} gen;

static void tone(gen *g, double hz, int64_t len)
{
    double step = TWO_PI * hz / g->sr;
    for (int64_t i = 0; i < len; i++) {
        if (g->x) g->x[g->n] = (float)(TH_AMP * sin(g->ph));
        g->n++;
        g->ph += step;
        if (g->ph > TWO_PI) g->ph -= TWO_PI;
    }
}

static void frame(gen *g, const uint8_t *b)
{
    double spb = g->sr / TH_BAUD, t = 0;
    int64_t done = 0;
    for (int j = 0; j < TH_BYTES; j++)
        for (int k = 0; k < 10; k++) {
            int bit = k == 0 ? 0 : k == 9 ? 1 : (b[j] >> (k - 1)) & 1;
            t += spb;
            int64_t end = llround(t);
            tone(g, bit ? TH_MARK_HZ : TH_SPACE_HZ, end - done);
            done = end;
        }
}

static void build(gen *g, const uint8_t *b)
{
    int sr = g->sr;
    tone(g, TH_PILOT_HZ, llround(TH_PILOT_S * sr));
    tone(g, TH_MARK_HZ, llround(TH_LEAD_S * sr));
    for (int c = 0; c < TH_COPIES; c++) {
        frame(g, b);
        tone(g, TH_MARK_HZ, llround(TH_GAP_S * sr));
    }
    tone(g, TH_PILOT_HZ, llround(TH_CLOSE_S * sr));
}

/* Raised-cosine fades at both ends. */
static void fades(float *x, int64_t n, int sr)
{
    int64_t f = llround(TH_FADE_S * sr);
    if (f * 2 > n) f = n / 2;
    for (int64_t i = 0; i < f; i++) {
        float w = (float)(0.5 - 0.5 * cos(3.14159265358979 * (double)i / (double)f));
        x[i] *= w;
        x[n - 1 - i] *= w;
    }
}

int64_t th_length(int sample_rate)
{
    if (sample_rate < 8000) return 0;
    uint8_t b[TH_BYTES] = { 0 };
    gen g = { NULL, 0, 0, sample_rate };
    build(&g, b);
    return g.n;
}

int th_encode(const th_info *h, int sample_rate, float **out, int64_t *n)
{
    uint8_t b[TH_BYTES];
    th_pack(h, b);
    return th_encode_bytes(b, sample_rate, out, n);
}

int th_encode_bytes(const uint8_t b[TH_BYTES], int sample_rate, float **out, int64_t *n)
{
    *out = NULL;
    *n = 0;
    int64_t len = th_length(sample_rate);
    if (len <= 0) return -1;
    float *x = malloc((size_t)len * sizeof *x);
    if (!x) return -1;
    gen g = { x, 0, 0, sample_rate };
    build(&g, b);
    fades(x, len, sample_rate);
    *out = x;
    *n = len;
    return 0;
}

int th_tone(double hz, double secs, double amp, int sample_rate, float **out, int64_t *n)
{
    *out = NULL;
    *n = 0;
    int64_t len = llround(secs * sample_rate);
    if (sample_rate < 8000 || len <= 0) return -1;
    float *x = malloc((size_t)len * sizeof *x);
    if (!x) return -1;
    for (int64_t i = 0; i < len; i++) x[i] = (float)(amp * sin(TWO_PI * hz * (double)i / sample_rate));
    fades(x, len, sample_rate);
    *out = x;
    *n = len;
    return 0;
}

/* ---- reading ---- */

/* Seconds of the whole header at speed 1. */
static double total_s(void)
{
    return TH_PILOT_S + TH_LEAD_S + TH_COPIES * (TH_BYTES * 10 / TH_BAUD + TH_GAP_S) + TH_CLOSE_S;
}

typedef struct { int64_t a, b; double hz; } run;
#define MAX_RUNS 32

/* Stretches where one tone in the pilot's range holds (a block of about 40 ms after another, half
 * of each overlapping the last, the strongest peak holding most of the power between 250 Hz and
 * 6 kHz, its frequency within 3 % of the stretch's); those long enough to be a pilot. Returns how
 * many, or -1. */
static int find_runs(const float *y, int64_t n, int sr, run *runs, int max)
{
    int N = 256;
    while (N < sr * 0.04) N *= 2;
    int hop = N / 2;
    fft_plan p;
    if (fft_plan_init(&p, N) != 0) return -1;
    float *buf = malloc((size_t)N * 3 * sizeof *buf), *pw = malloc((size_t)(N / 2 + 1) * sizeof *pw);
    if (!buf || !pw) {
        free(buf);
        free(pw);
        fft_plan_free(&p);
        return -1;
    }
    float *re = buf + N, *im = buf + 2 * N;
    double bin = (double)sr / N;
    int lo = (int)(250 / bin), hi = (int)(fmin(6000, sr * 0.45) / bin);
    int plo = (int)(TH_PILOT_HZ * TH_MIN_SPEED * 0.97 / bin), phi = (int)ceil(TH_PILOT_HZ * TH_MAX_SPEED * 1.03 / bin);
    if (plo < lo + 3) plo = lo + 3;
    if (phi > hi - 3) phi = hi - 3;
    double min_len = TH_PILOT_S / TH_MAX_SPEED * 0.75 * sr;
    int nr = 0, cnt = 0;
    int64_t ra = -1, rlast = 0;
    double rhz = 0;
    for (int64_t at = 0;; at += hop) {
        int end = at + N > n;
        double hz = 0;
        int like = 0;
        if (!end) {
            double mean = 0;
            for (int i = 0; i < N; i++) mean += y[at + i];
            mean /= N;
            for (int i = 0; i < N; i++) buf[i] = (float)(y[at + i] - mean);
            fft_power(&p, buf, re, im, pw);
            int k = plo;
            for (int i = plo; i <= phi; i++)
                if (pw[i] > pw[k]) k = i;
            double tot = 0, pk = 0;
            for (int i = lo; i <= hi; i++) tot += pw[i];
            for (int i = k - 2; i <= k + 2; i++) pk += pw[i];
            if (tot > 1e-14 && pk >= 0.5 * tot) {
                double l0 = log(pw[k - 1] + 1e-30), l1 = log(pw[k] + 1e-30), l2 = log(pw[k + 1] + 1e-30);
                double d = l0 - 2 * l1 + l2, off = d < 0 ? 0.5 * (l0 - l2) / d : 0;
                if (off > 0.5) off = 0.5;
                if (off < -0.5) off = -0.5;
                hz = (k + off) * bin;
                like = 1;
            }
        }
        if (like && ra >= 0 && fabs(hz - rhz) <= 0.03 * rhz) {
            rlast = at;
            cnt++;
            rhz += (hz - rhz) / cnt;
        } else {
            if (ra >= 0 && (double)(rlast + N - ra) >= min_len && nr < max) runs[nr++] = (run){ ra, rlast + N, rhz };
            ra = like ? at : -1;
            rlast = at;
            rhz = hz;
            cnt = like;
        }
        if (end) break;
    }
    free(buf);
    free(pw);
    fft_plan_free(&p);
    return nr;
}

/* The pilot's frequency over y[a, b), from the slope of its phase against hz (twice: the second
 * time against the first answer). Chunks of 1 ms. */
static double refine_hz(const float *y, int64_t a, int64_t b, int sr, double hz)
{
    int M = sr / 1000;
    if (M < 8) M = 8;
    int64_t nc = (b - a) / M;
    if (nc < 16) return hz;
    for (int pass = 0; pass < 2; pass++) {
        double w = TWO_PI * hz / sr, prev = 0, acc = 0;
        double s0 = 0, sx = 0, sy = 0, sxx = 0, sxy = 0;
        for (int64_t k = 0; k < nc; k++) {
            double re = 0, im = 0;
            for (int i = 0; i < M; i++) {
                int64_t at = a + k * M + i;
                double ph = w * (double)at;
                re += y[at] * cos(ph);
                im -= y[at] * sin(ph);
            }
            double ang = atan2(im, re);
            if (k) {
                double d = ang - prev;
                while (d > 3.14159265358979) d -= TWO_PI;
                while (d < -3.14159265358979) d += TWO_PI;
                acc += d;
            }
            prev = ang;
            double t = (double)k;
            s0 += 1;
            sx += t;
            sy += acc;
            sxx += t * t;
            sxy += t * acc;
        }
        double den = s0 * sxx - sx * sx;
        if (den <= 0) break;
        double slope = (s0 * sxy - sx * sy) / den;  /* radians per chunk */
        hz += slope * sr / (TWO_PI * M);
    }
    return hz;
}

/* |sum of y e^-jwi| over [s, s + M). */
static double mag_at(const float *y, int64_t s, int M, double w)
{
    double re = 0, im = 0;
    for (int i = 0; i < M; i++) {
        double ph = w * (double)(s + i);
        re += y[s + i] * cos(ph);
        im -= y[s + i] * sin(ph);
    }
    return sqrt(re * re + im * im);
}

/* Where the pilot of the stretch [ra, rb) begins: the window of 5 ms around it reaches half the
 * amplitude it has in its middle. */
static int64_t pilot_start(const float *y, int64_t n, int sr, int64_t ra, int64_t rb, double hz)
{
    int M = sr / 200;
    double w = TWO_PI * hz / sr, ref = 0;
    int k = 0;
    for (int64_t s = ra + (rb - ra) / 4; s + M <= rb - (rb - ra) / 4; s += M, k++) ref += mag_at(y, s, M, w);
    if (!k) return ra;
    ref /= k;
    int64_t from = ra - sr / 10 > 0 ? ra - sr / 10 : 0;
    int step = sr / 1000 > 0 ? sr / 1000 : 1;
    for (int64_t s = from; s + M <= n && s < ra + sr / 5; s += step)
        if (mag_at(y, s, M, w) >= 0.5 * ref) return s + M / 2;
    return ra;
}

/* The mean of d over [c - half, c + half]. */
static double soft_at(const float *d, int64_t m, double c, double half)
{
    int64_t a = (int64_t)ceil(c - half), b = (int64_t)floor(c + half);
    if (a < 0) a = 0;
    if (b > m - 1) b = m - 1;
    if (b < a) return 0;
    double s = 0;
    for (int64_t i = a; i <= b; i++) s += d[i];
    return s / (double)(b - a + 1);
}

/* A falling zero crossing of d (mark to space) in [from, to], the one nearest to near. */
static int fall_cross(const float *d, int64_t m, double from, double to, double near, double *at)
{
    int64_t a = (int64_t)ceil(from), b = (int64_t)floor(to);
    if (a < 1) a = 1;
    if (b > m - 1) b = m - 1;
    int found = 0;
    double best = 0;
    for (int64_t i = a; i <= b; i++)
        if (d[i - 1] >= 0 && d[i] < 0) {
            double e = (double)(i - 1) + d[i - 1] / (d[i - 1] - d[i]);
            if (!found || fabs(e - near) < fabs(best - near)) best = e;
            found = 1;
        }
    if (found) *at = best;
    return found;
}

/* One frame from the start bit's edge e: its bytes, the soft values of its data bits, where it
 * ends, and how many start and stop bits were wrong. -1 when it runs past the audio. */
static int read_frame(const float *d, int64_t m, double e, double T, float *soft, uint8_t *bytes, double *end, int *errs)
{
    *errs = 0;
    for (int j = 0; j < TH_BYTES; j++) {
        if (e + 10 * T > (double)m) return -1;
        if (soft_at(d, m, e + 0.5 * T, T / 4) >= 0) (*errs)++;
        if (soft_at(d, m, e + 9.5 * T, T / 4) <= 0) (*errs)++;
        uint8_t b = 0;
        for (int k = 1; k <= 8; k++) {
            double v = soft_at(d, m, e + (k + 0.5) * T, T / 4);
            soft[j * 8 + k - 1] = (float)v;
            if (v > 0) b |= (uint8_t)(1 << (k - 1));
        }
        bytes[j] = b;
        double e2;
        /* the next byte's start bit: timed anew from its own edge */
        if (j + 1 < TH_BYTES && fall_cross(d, m, e + 9.6 * T, e + 10.4 * T, e + 10 * T, &e2)) e = e2;
        else e += 10 * T;
    }
    *end = e;
    return 0;
}

#define MAX_CAND 8

/* The frames in y[from, to) at speed r: 1 and *h when one (or all of them added up) is right. */
static int read_frames(const float *y, int64_t n, int sr, double r, int64_t from, int64_t to, th_info *h, int *copies)
{
    double T = sr / (TH_BAUD * r);
    int L = (int)lround(T / 2);
    if (L < 2) L = 2;
    int64_t a = from - L > 0 ? from - L : 0, b = to + L < n ? to + L : n;
    int64_t m = b - a;
    if (m < (int64_t)(TH_BYTES * 10 * T)) return 0;
    double *cm = malloc((size_t)(m + 1) * 4 * sizeof *cm);
    float *d = malloc((size_t)m * sizeof *d), *soft = malloc((size_t)MAX_CAND * TH_BYTES * 8 * sizeof *soft);
    if (!cm || !d || !soft) {
        free(cm);
        free(d);
        free(soft);
        return -1;
    }
    /* running sums of y against the mark and the space tones: a box of L over them is how much of
     * each there is around a sample */
    double wm = TWO_PI * TH_MARK_HZ * r / sr, ws = TWO_PI * TH_SPACE_HZ * r / sr;
    double *mr = cm, *mi = cm + (m + 1), *sr_ = cm + 2 * (m + 1), *si = cm + 3 * (m + 1);
    mr[0] = mi[0] = sr_[0] = si[0] = 0;
    for (int64_t i = 0; i < m; i++) {
        double v = y[a + i];
        mr[i + 1] = mr[i] + v * cos(wm * (double)i);
        mi[i + 1] = mi[i] - v * sin(wm * (double)i);
        sr_[i + 1] = sr_[i] + v * cos(ws * (double)i);
        si[i + 1] = si[i] - v * sin(ws * (double)i);
    }
    for (int64_t i = 0; i < m; i++) {
        int64_t lo = i - L / 2, hi = lo + L;
        if (lo < 0) lo = 0;
        if (hi > m) hi = m;
        double er = mr[hi] - mr[lo], ei = mi[hi] - mi[lo], fr = sr_[hi] - sr_[lo], fi = si[hi] - si[lo];
        double em = er * er + ei * ei, es = fr * fr + fi * fi;
        d[i] = (float)((em - es) / (em + es + 1e-20));
    }
    free(cm);
    /* frame starts: a falling edge after at least 12 bits of mark (longer than any run of marks
     * inside a frame: the lead, a gap) */
    int nc = 0, found = 0, ok = 0;
    uint8_t bytes[TH_BYTES];
    double pos = (double)(from - a) + 12 * T;
    for (int tries = 0; tries < 400 && pos < (double)m; tries++) {
        int64_t i = (int64_t)ceil(pos);
        if (i < 1) i = 1;
        double e = -1;
        for (; i < m; i++)
            if (d[i - 1] >= 0 && d[i] < 0) {
                double c = (double)(i - 1) + d[i - 1] / (d[i - 1] - d[i]);
                if (soft_at(d, m, c - 6 * T, 5.8 * T) > 0.3) {
                    e = c;
                    break;
                }
            }
        if (e < 0) break;
        float *sv = soft + (nc < MAX_CAND ? nc : MAX_CAND - 1) * TH_BYTES * 8;
        double end;
        int errs;
        if (read_frame(d, m, e, T, sv, bytes, &end, &errs) != 0) break;
        if (errs > 6) {                             /* not a frame's start: the next edge */
            pos = e + 0.5 * T;
            continue;
        }
        if (nc < MAX_CAND) nc++;
        th_info got;
        if (th_unpack(bytes, &got) == 0) {
            if (!found) *h = got;
            found = 1;
            ok++;
        }
        pos = end - 0.5 * T;
    }
    if (!found && nc >= 2) {
        /* no copy right by itself: all of them added up, bit by bit */
        uint8_t sum[TH_BYTES];
        for (int j = 0; j < TH_BYTES; j++) {
            uint8_t v = 0;
            for (int k = 0; k < 8; k++) {
                double s = 0;
                for (int c = 0; c < nc; c++) s += soft[c * TH_BYTES * 8 + j * 8 + k];
                if (s > 0) v |= (uint8_t)(1 << k);
            }
            sum[j] = v;
        }
        if (th_unpack(sum, h) == 0) found = 1;
    }
    free(d);
    free(soft);
    *copies = ok;
    return found;
}

int th_find(const float *x, int64_t n, int sr, th_found *out)
{
    memset(out, 0, sizeof *out);
    if (!x || sr < 8000 || n < sr / 2) return 0;
    /* the DC offset out: a first-order high-pass at 20 Hz */
    float *y = malloc((size_t)n * sizeof *y);
    if (!y) return -1;
    double R = 1 - TWO_PI * 20 / sr, py = 0, px = x[0];
    for (int64_t i = 0; i < n; i++) {
        double v = x[i] - px + R * py;
        px = x[i];
        py = v;
        y[i] = (float)v;
    }
    run runs[MAX_RUNS];
    int nr = find_runs(y, n, sr, runs, MAX_RUNS), rc = nr < 0 ? -1 : 0;
    for (int k = 0; k < nr && rc == 0; k++) {
        int64_t a = runs[k].a + sr / 20, b = runs[k].b - sr / 20;
        if (b - a < sr / 10) {
            a = runs[k].a;
            b = runs[k].b;
        }
        double hz = refine_hz(y, a, b, sr, runs[k].hz), r = hz / TH_PILOT_HZ;
        if (r < TH_MIN_SPEED || r > TH_MAX_SPEED) continue;
        int64_t ps = pilot_start(y, n, sr, runs[k].a, runs[k].b, hz);
        int64_t from = ps + llround(TH_PILOT_S * sr / r);
        int64_t to = ps + llround((total_s() - TH_CLOSE_S + 0.1) * sr / r);
        if (to > n) to = n;
        th_info h;
        int copies = 0, got = read_frames(y, n, sr, r, from, to, &h, &copies);
        if (got < 0) rc = -1;
        if (got > 0) {
            out->info = h;
            out->speed = r;
            out->pilot_hz = hz;
            out->start = ps;
            out->end = ps + llround((total_s() + 0.05) * sr / r);
            if (out->end > n) out->end = n;
            out->copies = copies;
            rc = 1;
        }
    }
    free(y);
    return rc;
}

void th_describe(const th_info *h, char *out, size_t cap)
{
    char who[48], side[16] = "", date[32] = "";
    if (h->label[0]) snprintf(who, sizeof who, "%s", h->label);
    else snprintf(who, sizeof who, "tape %lu", (unsigned long)h->tape_id);
    if (h->side) snprintf(side, sizeof side, " side %c", h->side);
    if (h->year) snprintf(date, sizeof date, ", written %04d-%02d-%02d", h->year, h->month, h->day);
    snprintf(out, cap, "%s%s%s%s", who, side, date, h->at_end ? " (at its end)" : "");
}

double th_speed_pct(double speed) { return (speed - 1) * 100; }
