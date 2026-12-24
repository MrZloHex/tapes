/* After an unexpected stop (a power cut, a flat battery, a crash, the process killed): the next start
 * finds what the last run left half done and puts it right, and says so in one notice.
 *
 * A run marks the library folder as in use with a file of its own, .tapes-running-<pid>, which it
 * holds (tc_hold: the system lets go of it however the process ends) and removes when it quits
 * normally. One left behind that nobody holds is a run that did not end: the library is then
 * looked after (only when no other Tapes uses it at the same time; a second Tapes on the same
 * library works as before, and nothing of the first one's is touched):
 *   - the database gets PRAGMA quick_check; if it is damaged the notice says so and where the
 *     library's backups are (nothing is repaired);
 *   - a recording cut off (the pending side, and side B of a copy behind it) gets the length of
 *     the audio that is there written into its header (wav_repair) and waits in Review as usual;
 *     one with nothing recorded, or whose file is gone, is dropped, with a tape made just for it;
 *   - speech to text asked for and not done starts again (or the notice says the notes have none);
 *   - Review finds the work not saved on the waiting side (rcv_restore_review) and restores it.
 * Each start (alone on the library) also removes loose files (lib_sweep: a Save, an import or an
 * export cut short, files a delete left) and the leftovers of a backup cut short (libcare_clean).
 *
 * The marker also says what the run is doing (rcv_activity: a recording, a copy of the dock, an
 * import), for the notice. And while it runs, a thread of its own puts every commit on the disk
 * shortly after it was made (lib_syncer_run), so a power cut loses at most the last moment, while
 * the UI thread never waits for the disk. */
#ifndef APP_RECOVERY_H
#define APP_RECOVERY_H

#include <stdint.h>

struct app;

/* After the library opened, before the pending side is read: the marker, and the recovery when
 * the last run did not end. -1 only when out of memory. */
int rcv_open(struct app *a);
/* After the views exist and the speech model was looked for: speech to text asked for again, the
 * notice. */
void rcv_ready(struct app *a);
/* Each frame: anything written since the last one goes to the disk, in the background. */
void rcv_frame(struct app *a);
/* Before the library closes. clean: a normal quit (or another library chosen): what only a dead run
 * needs is forgotten and the marker goes; 0 leaves it (tests that play a crash). */
void rcv_close(struct app *a, int clean);
/* A file just written in place by a rename (the settings): put on the disk by the background thread
 * a moment later, with its folder, so a power cut soon after cannot leave it empty. */
void rcv_sync_file(struct app *a, const char *path);
/* What the run is doing now, kept in the marker for the next start's notice: "rec ..." (record.c),
 * "import ...", NULL or "" nothing. */
void rcv_activity(struct app *a, const char *line);
/* The last run on this library ended unexpectedly (this start looked after it). */
int rcv_unclean(const struct app *a);
/* No other Tapes uses this library now. */
int rcv_alone(struct app *a);
/* Review: restore the work of the last run on the waiting side (an unexpected stop) rather than
 * forget it. */
int rcv_restore_review(const struct app *a);
/* What the last start put right, as its notice said it ("" none). */
const char *rcv_message(const struct app *a);
/* Syncs done in the background so far (tests). */
int rcv_syncs(const struct app *a);

/* Tests: with TAPES_CRASH_AT=name in the environment the process ends here at once, as a kill -9
 * would (nothing flushed, nothing closed). */
void rcv_crash_point(const char *name);

#endif
