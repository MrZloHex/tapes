/* Preferences: a dialog over the view with the sections in a side bar on the left (a drop-down at
 * the top where the window is narrow) and the chosen section's settings on the right. Every control
 * changes a setting at once and the settings file is written; nothing waits for an OK. app.c draws
 * the dimmed window behind it and hands it the events while it is open. */
#ifndef APP_PREFS_H
#define APP_PREFS_H

#include "app.h"

/* the sections, in the side bar's order */
enum { PS_GENERAL, PS_AUDIO, PS_CLEAN, PS_SPEECH, PS_LIBRARY, PS_DISPLAY, PS_SAFETY, PS_KEYS, PS_ABOUT,
       PS_COUNT };

/* the choices (HIT_PREF_PICK + PC_*, arg the cell) */
enum { PC_TIME, PC_MOTION, PC_CHANNEL, PC_LISTEN, PC_AUTOSTOP, PC_AUTOSTOP_S, PC_WAIT, PC_DISKWARN, PC_PRESET,
       PC_MAINS, PC_TRIM, PC_ONENOTE, PC_LIVE, PC_AFTER, PC_THREADS, PC_UNSURE, PC_CMAP, PC_RANGE, PC_VIEW_REVIEW,
       PC_VIEW_LIBRARY, PC_ASK_DELETE, PC_COUNT };
/* the drop-downs (HIT_PREF_DD) */
enum { PD_SECTION, PD_INPUT, PD_LANG, PD_QUALITY };
/* the knobs (HIT_PREF_KNOB): the split's starting values */
enum { PK_PAUSE, PK_QUIET, PK_SHORTEST };
/* the keys (HIT_PREF_ACT) */
enum { PA_NOTICES, PA_SETTINGS_FILE };

/* "general", "audio", "clean", "speech", "library", "display", "safety", "keyboard", "about" */
const char *prefs_section_key(int section);
const char *prefs_section_name(int section);
int prefs_section_find(const char *key);        /* -1: none */

void prefs_draw(app *a);
/* Every event while Preferences is open: its menus and knobs, clicks, the wheel and keys. 1 = used
 * (all are, but for those that are not for a dialog at all). */
int prefs_event(app *a, SDL_Event *e);
/* The cells offered for whisper's threads (Auto first, value 0) on this computer; returns how many. */
int prefs_thread_choices(int *values, int max);

#endif
