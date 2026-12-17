/* Help: a panel over the view with its steps and keys, then the keys every view
 * shares. ?, F1, Esc or a click outside closes it (app.c handles those). */
#ifndef APP_HELP_H
#define APP_HELP_H

#include "app.h"

/* Draws the panel for view sc centred in the window. */
void help_draw(app *a, const screen *sc);

/* Keys every view shares, shown under each view's own. */
extern const help_row help_common[];
extern const int help_common_n;

#endif
