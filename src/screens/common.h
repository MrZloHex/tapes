/* What the three views share: table columns and heads, waveform bars at any
 * count, and the drop-down menus for language, quality, input and output (the
 * same setting wherever its control appears). */
#ifndef SCREENS_COMMON_H
#define SCREENS_COMMON_H

#include "app.h"

#define DOT " \xC2\xB7 "                /* " · " */
#define DASH "\xE2\x80\x94"             /* — */
#define ELLIPSIS "\xE2\x80\xA6"         /* … */
#define MINUS "\xE2\x88\x92"            /* − */

/* menu ids the views share (views use 100 and up) */
enum { MENU_LANG = 50, MENU_QUALITY, MENU_OUTPUT, MENU_INPUT, MENU_SAVE,
       MENU_LIB_TAPE, MENU_LIB_NOTE, MENU_LIB_MOVE,     /* Library's right-click menus */
       MENU_PREF_SECTION, MENU_PREF_PORT,               /* Preferences: the sections (narrow), the dock's port */
       MENU_FLASH_PORT };                               /* Firmware update: the port */

/* Grid columns as the mockup's tables lay them out: widths > 0 are fixed, 0 takes
 * what is left; gap between columns, pad on both sides. */
typedef struct {
    float x[10], w[10];
    int n;
} cols;
void cols_layout(cols *c, float x, float w, const float *spec, int n, float gap, float pad);
/* Table head row (24 high, bar colour, labels); right_last puts the last label
 * flush right. */
void table_head(ui *u, float x, float y, float w, const cols *c, const char *const *labels, int right_last);
/* The font of table heads: words in the workstation look, small capitals in the others. */
ui_font table_head_font(const ui *u);
/* The same, the labels of the columns in the bits of right flush right. */
void table_head_r(ui *u, float x, float y, float w, const cols *c, const char *const *labels, unsigned right);

/* Resamples peaks v[n] to out[m] (maximum of each span). */
void peaks_to(const float *v, int n, float *out, int m);

/* The language as the drop-downs show it: "Auto", "Russian". */
void lang_value(const app *a, char *out, size_t cap);
/* The quality of the model in use: "Balanced", or "none" without a model. */
const char *quality_value(const app *a);
/* Short output and input names for the drop-downs. */
void output_value(const app *a, char *out, size_t cap);
void input_value(const app *a, char *out, size_t cap);

/* Opens a shared drop-down hanging from the button at x, y, w, h. */
int lang_cells(const app *a, char cell[][UI_MENU_CELL], int *sel);
void lang_pick(app *a, int cell);
void menu_language(app *a, float x, float y, float w, float h, int up, int right);
void menu_quality(app *a, float x, float y, float w, float h, int up, int right);
void menu_output(app *a, float x, float y, float w, float h, int up, int right);
void menu_input(app *a, float x, float y, float w, float h, int up, int right);
/* A choice in a shared menu; 1 if it was one (the language list may open the
 * longer list in its place). */
int menu_choose(app *a, int id, int arg, int index);

#endif
