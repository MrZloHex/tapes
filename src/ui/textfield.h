/* Single-line UTF-8 text field: SDL text input, Backspace/Delete, arrows, Home/End,
 * Ctrl+V paste, a bar cursor and horizontal scrolling. No IME composition. */
#ifndef UI_TEXTFIELD_H
#define UI_TEXTFIELD_H

#include <SDL3/SDL.h>

#include "ui.h"

typedef struct {
    char *s;          /* NUL-terminated UTF-8 */
    int len, cap;
    int cur;          /* cursor, byte offset */
    int first;        /* first visible codepoint (scrolling) */
} textfield;

enum {
    TF_IGNORED = -1,  /* not a text field event, or a Ctrl (Cmd) key it leaves to the app */
    TF_NONE,          /* handled, nothing to report (cursor moved) */
    TF_CHANGED,
    TF_ENTER,
    TF_ESCAPE,
    TF_TAB,
    TF_BACKTAB
};

void tf_init(textfield *t);
void tf_free(textfield *t);
void tf_set(textfield *t, const char *s);       /* cursor at the end */
void tf_insert(textfield *t, const char *s);    /* at the cursor; control chars become spaces */
int tf_event(textfield *t, const SDL_Event *e);
/* Draws the visible part in w pixels centred on cy; a cursor when focused. */
void tf_draw(ui *u, textfield *t, ui_font f, float x, float cy, float w, uint32_t rgb, int focused);
/* Byte offset for a click dx pixels right of the field's text start (after tf_draw). */
int tf_hit(ui *u, textfield *t, ui_font f, float dx);

#endif
