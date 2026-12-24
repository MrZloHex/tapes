/* The small instruments Record, Dock and Library share (the workstation look of
 * docs/design/rx): reading tiles, label/value rows, a level history graph, a spectrum
 * graph with its hiss floor, hum lines and speech band, a sparkline. They draw what they
 * are given; nothing here measures. A level that is not known draws as a dash. */
#ifndef SCREENS_INSTR_H
#define SCREENS_INSTR_H

#include "ui.h"

#define IN_NONE (-199.0)                /* levels at or under this are "not known" */

/* the colours of the instruments, from the style */
uint32_t in_lit(const ui *u);          /* orange, a little lighter: the main curve */
uint32_t in_cyan(const ui *u);         /* hiss, the dock's level (the style's cursor colour: not cyan in every style) */
/* A plain word for a colour ("blue", "yellow", "grey"...), for tooltips that name what a style draws. */
const char *in_colour_name(uint32_t rgb);
ui_font in_ax(void);                    /* axis numbers */
ui_font in_cap(void);                   /* small captions over graphs */

/* "−23.6" with the real minus sign, a dash when not known (v <= IN_NONE or NaN). */
void in_db(char *out, size_t cap, double v, int decimals);

/* A tile: a small label over a value in mono, its unit after it (NULL: none); the value
 * in rgb (0: the text colour). */
void in_tile(ui *u, float x, float y, float w, float h, const char *label, const char *value, const char *unit,
             uint32_t rgb);
#define IN_TILE_H 42
/* A row of a readout list: label at x (dim), value flush right at x + w (mono, rgb; 0: text). */
void in_row(ui *u, float x, float cy, float w, const char *label, const char *value, uint32_t rgb);

/* A level history: n columns oldest first, peak and RMS in dB (either may be NULL), drawn as
 * areas over lo..hi dB with a light outline of the peaks; a dashed red line at limit_db and a
 * dashed line at hiss_db (each <= IN_NONE: none); the dB scale on the left (axis 1) and the time
 * under it, "-span s" to "now" (span 0: no time axis). Returns the plot's left edge. */
typedef struct {
    const float *pk, *rms;
    int n;
    double lo, hi;
    double limit_db, hiss_db;
    float span_s;
    int axis;                           /* dB labels on the left */
    uint32_t pk_rgb, rms_rgb;           /* 0: the accent */
    const float *pk2;                   /* a second level as a line over it (the dock's), NULL none */
    uint32_t pk2_rgb;
    int pk_line;                        /* the peaks as a line (in pk_rgb), not an area */
    int join;                           /* a line (pk_line, pk2) goes on over up to this many columns
                                         * without a level; a longer gap breaks it */
} in_hist;
float in_history(ui *u, float x, float y, float w, float h, const in_hist *g);
#define IN_AX_W 30                      /* room of the dB labels */
#define IN_AX_H 14                      /* room of the time / Hz labels */

/* A spectrum: power per bin (fft_power, linear), nb bins bin_hz apart; on a log axis from 20 Hz
 * to the top of the band, lo..hi dB. Optional: a second spectrum dashed in in_cyan (the hiss floor),
 * dashed K_YELLOW lines at the mains hum f0 and its harmonics (hum 0: none), the speech band
 * 300 - 3400 Hz shaded. Axes as in_history. */
typedef struct {
    const float *pw;
    int nb;
    double bin_hz;
    const float *floor_pw;              /* the same bins */
    int hum;
    double lo, hi, top_hz;
    int axis;
} in_spec;
void in_spectrum(ui *u, float x, float y, float w, float h, const in_spec *g);

/* A sparkline of n values (NaN: none) over lo..hi in a box, the last value marked. */
void in_spark(ui *u, float x, float y, float w, float h, const float *v, int n, float lo, float hi, uint32_t rgb);

/* A thin gauge bar 0..1 (frac < 0: empty). */
void in_bar(ui *u, float x, float y, float w, float h, float frac, uint32_t rgb);

#endif
