/* The splitters of layout.h on screen: the mouse (hover, press, drag, double
 * click), the resize cursor and the highlight line. */
#ifndef UI_SPLITTER_H
#define UI_SPLITTER_H

#include <SDL3/SDL.h>

#include "layout.h"
#include "ui.h"

/* Feeds a mouse event whose coordinates are already logical. Returns 0: not for a
 * splitter; 1: used (a press on one, a drag step, the end of a drag); 2: used, and the
 * weights of a split changed for good (the end of a drag, a double click): save them. */
int splitter_event(lay_frame *f, const SDL_Event *e);
/* After the view is drawn: finds the splitter under the mouse (when allowed: not under
 * a dialog or a menu), sets the resize cursor and draws the highlight line over the
 * gap of the hovered or dragged one. */
void splitter_draw(ui *u, lay_frame *f, int allowed);
/* Frees the cursors (at exit). */
void splitter_shutdown(void);

#endif
