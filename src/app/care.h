/* Library care from the app (Preferences, Library): the disk the library takes, Back up now, the
 * automatic backups and Check library. The work runs as a job (jobs.h), one at a time; what it
 * found comes back into a->care for Preferences to show. */
#ifndef APP_CARE_H
#define APP_CARE_H

#include "app.h"

/* Each returns 0 when the job was started; -1 when another is under way or it cannot be (a notice
 * says why, but for care_usage). with_audio: the sound files as well. */
int care_usage(app *a);
int care_backup(app *a, int with_audio);
int care_check(app *a);
/* Every frame: starts the daily backup once it is due (looked at once an hour). */
void care_tick(app *a);
/* At the end: the backup "on quit" (tapes.db only, then the old ones beyond Keep go). */
void care_quit(app *a);

#endif
