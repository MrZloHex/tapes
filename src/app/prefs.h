/* Preferences: a dialog over the view with the sections in a side bar on the left (a drop-down at
 * the top where the window is narrow) and the chosen section's settings on the right. Every control
 * changes a setting at once and the settings file is written; nothing waits for an OK. app.c draws
 * the dimmed window behind it and hands it the events while it is open. */
#ifndef APP_PREFS_H
#define APP_PREFS_H

#include "app.h"

/* the sections, in the side bar's order */
enum { PS_GENERAL, PS_AUDIO, PS_CLEAN, PS_SPEECH, PS_EXPORT, PS_DOCK, PS_LIBRARY, PS_DISPLAY, PS_SAFETY, PS_KEYS,
       PS_ABOUT, PS_COUNT };

/* the choices (HIT_PREF_PICK + PC_*, arg the cell) */
enum { PC_TIME, PC_MOTION, PC_CHANNEL, PC_LISTEN, PC_AUTOSTOP, PC_AUTOSTOP_S, PC_WAIT, PC_DISKWARN, PC_PRESET,
       PC_MAINS, PC_TRIM, PC_ONENOTE, PC_LIVE, PC_AFTER, PC_THREADS, PC_UNSURE, PC_CMAP, PC_RANGE, PC_VIEW_REVIEW,
       PC_VIEW_LIBRARY, PC_ASK_DELETE,
       PC_EXPORT_FORMAT, PC_EXPORT_VALUE, PC_EXPORT_TEXT /* arg 0 TXT, 1 SRT, 2 VTT: flips it */, PC_EXPORT_ASK,
       PC_DOCK_AUTO, PC_DOCK_HEAR, PC_DOCK_MARGIN, PC_DOCK_MARGIN_MIN,
       PC_BACKUP_AUTO, PC_BACKUP_KEEP, PC_BACKUP_AUDIO, PC_SAVE_FORMAT, PC_SAVE_VALUE, PC_SAVE_KEEP,
       PC_EXPORT_DOC, PC_EXPORT_PROPOSED, PC_GPU, PC_AUTOSAVE, PC_NOTIFY, PC_COUNT };
/* the drop-downs (HIT_PREF_DD) */
enum { PD_SECTION, PD_INPUT, PD_LANG, PD_QUALITY, PD_PORT };
/* the knobs (HIT_PREF_KNOB): the split's starting values */
enum { PK_PAUSE, PK_QUIET, PK_SHORTEST };
/* the keys (HIT_PREF_ACT) */
enum { PA_NOTICES, PA_SETTINGS_FILE, PA_EXPORT_DIR, PA_EXPORT_DIR_CLEAR, PA_NAME_FIELD, PA_NAME_DEFAULT,
       PA_DOCK_CONNECT, PA_LIST_PORTS, PA_BACKUP, PA_CHECK, PA_OPEN_BACKUPS,
       PA_UPDATE, PA_UPDATE_PAGE };

/* "general", "audio", "clean", "speech", "export", "dock", "library", "display", "safety", "keyboard",
 * "about" */
const char *prefs_section_key(int section);
const char *prefs_section_name(int section);
int prefs_section_find(const char *key);        /* -1: none */

/* Opens Preferences (if it is not open) at a section, PS_*. */
void prefs_open_at(app *a, int section);
void prefs_draw(app *a);
/* Every event while Preferences is open: its menus and knobs, clicks, the wheel and keys. 1 = used
 * (all are, but for those that are not for a dialog at all). */
int prefs_event(app *a, SDL_Event *e);
/* The dialog closed (or the app ends): typing in it ends. */
void prefs_closed(app *a);
/* The export's name pattern being typed: 1 while it has the keys. */
int prefs_editing(const app *a);
/* The example the Export section shows the pattern with (the note "02 - Second: draft"), into out
 * with its sound file's extension. */
void prefs_name_preview(const app *a, char *out, size_t cap);
/* The cells offered for whisper's threads (Auto first, value 0) on this computer; returns how many. */
int prefs_thread_choices(int *values, int max);

#endif
