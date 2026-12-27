/* Firmware update: a dialog over the Dock view that writes a firmware file (tapes-dock-<version>.bin)
 * into the dock's ESP32-S3 through the board's COM socket (src/dock/espflash.h). It works without a
 * dock connected: a blank or broken board can be flashed as well.
 *
 * Port: the serial ports by name (none is opened until Flash), and Refresh. File: Choose file... (the
 * system's file dialog, *.bin), or a file dropped on the window while the dialog is open; what the
 * file is (version, size, whole image or app only) or why it is refused, and the dock's version now.
 * Flash asks twice; then the stages, a bar, the readings (speed, chip, written, time), the loader's
 * log and the result. Cancel before writing begins is clean; while writing it asks twice, since the
 * dock has no working firmware until it is flashed again. While a flash runs the dialog stays open,
 * the dock thread lets go of every port (dock_pause), and Tapes asks before it quits.
 * Refused while a recording or a copy runs: flashing resets the dock. app.c hands it the events and
 * draws it while a->dialog is DLG_FLASH. */
#ifndef APP_FLASHDLG_H
#define APP_FLASHDLG_H

#include "app.h"

/* Opens the dialog (DLG_FLASH); the ports are listed anew. */
void flashdlg_open(app *a);
void flashdlg_draw(app *a);
/* Every event while it is open. 1 = used (all are, but for those that are not for a dialog). */
int flashdlg_event(app *a, SDL_Event *e);
/* The firmware file: from Choose file..., a file dropped on the window, or a test. 0 if it is one for
 * the dock; -1 if refused (the dialog says why). */
int flashdlg_set_file(app *a, const char *path);
/* The port to flash through (tests, screenshots: one not in the list is taken as it is). */
void flashdlg_set_port(app *a, const char *port);
/* Every step of the app (also when nothing is drawn, the window minimised): the dock letting go of
 * its port, the flash's status, and once it has ended the dock looked for again. */
void flashdlg_tick(app *a);
/* A flash is under way (or waits for the dock to let go): the dialog stays, Tapes asks before quitting. */
int flashdlg_busy(const app *a);
/* Screenshots: shows a flash at percent of the writing, nothing opened, nothing written. */
void flashdlg_demo(app *a, int percent);
/* At shutdown: a flash under way is stopped (the dock then needs another). */
void flashdlg_free(app *a);

#endif
