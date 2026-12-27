/* Export as one document: a dialog over the Library that sets the document up before it is saved.
 * Every way to it opens it: a tape's menu, the One document key, Shift X, the picked notes' key and
 * their menu's row (the Library says what it is of: library_doc_* in library_screen.h).
 *
 * At its top what is exported ("Alpha · 3 notes", "4 picked notes"). Format: TXT, Markdown, RTF or
 * SRT, with a line on the one chosen. Include, each on or off: the times of the lines, the details
 * line (tape, side, date, length), the tags, the Recorded field, the Notes field, the notes without
 * text ("(no text)", or left out). Text: a line for each segment, or paragraphs. Titles: as kept, or
 * the proposed ones for the untitled notes. Order: as listed, or as on the tape. SRT is one timeline
 * by tape, side and place: what it has no use for is greyed. Where: the file name (the export's
 * pattern fills it; typed, it is this export's), the export folder with Choose folder..., and Go
 * straight there | Ask each time (the same setting as Preferences, Export). Beside it, where there is
 * room, the first lines of the document. Every choice is kept in the settings at once and is chosen
 * again next time; Preferences' Format row is the same setting.
 * Save (Enter) writes it, or opens the folder dialog first when asking each time; Cancel (Esc, a
 * click outside) exports nothing. app.c hands it the events and draws it while a->dialog is DLG_DOC. */
#ifndef APP_DOCDLG_H
#define APP_DOCDLG_H

#include "app.h"

/* the choices (HIT_DOC_PICK + DC_*, arg the cell; DC_INCLUDE: arg DI_*, flips it) */
enum { DC_FORMAT, DC_INCLUDE, DC_LAYOUT, DC_TITLES, DC_ORDER, DC_ASK, DC_COUNT };
enum { DI_TIMES, DI_DETAILS, DI_TAGS, DI_RECORDED, DI_NOTES, DI_EMPTY, DI_COUNT };
/* the keys (HIT_DOC_ACT) */
enum { DA_SAVE, DA_CANCEL, DA_FOLDER, DA_NAME, DA_NAME_RESET };

/* Opens it (DLG_DOC) once the Library has said what the document is of. */
void docdlg_open(app *a);
void docdlg_draw(app *a);
/* Every event while it is open. 1 = used (all are, but for those that are not for a dialog). */
int docdlg_event(app *a, SDL_Event *e);
/* It closed (Save, Cancel or another dialog): typing ends; but for Save nothing is exported. */
void docdlg_closed(app *a);
void docdlg_free(app *a);
/* The file name being typed: 1 while it has the keys. */
int docdlg_editing(const app *a);
/* The line on a format (TEXTOUT_DOC_*), as the dialog and Preferences show it. */
const char *docdlg_format_about(int format);

#endif
