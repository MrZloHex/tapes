/* The dock by its names, not by its USB ID: the sound device it is in the system's lists and the
 * serial port that is its command port. The firmware's USB strings are "Tapes" (manufacturer),
 * "Tapes Dock" (product, and the name of its audio function), "Tapes Dock Remote" (the command
 * port's interface); its VID/PID is the pid.codes test ID 1209:0001 for now, and nothing here
 * depends on it but the one fallback below, so an ID of its own needs no change in Tapes.
 *
 * The names SDL gives the dock's recording device:
 *   Linux   PipeWire, PulseAudio  "<product> Mono" ("Tapes Dock Mono"; while the test ID is used,
 *                                 the USB ID database names the product "pid.codes Test PID")
 *           ALSA                  "Tapes Dock:USB Audio"
 *   Windows                       "Line (Tapes Dock)", "Line (2- Tapes Dock)"
 *   macOS                         "Tapes Dock"
 * No SDL here (the dock library): plain strings. */
#ifndef DOCK_DOCKNAME_H
#define DOCK_DOCKNAME_H

#define DOCKNAME "Tapes Dock"       /* how Tapes shows the dock's sound */

/* Does s name the dock: "Tapes Dock" as words, in any case, with a space, '_' or '-' between
 * (by-id paths have "Tapes_Dock")? "Tapes Dockyard" and "MyTapes Dock" do not. */
int dockname_has(const char *s);

/* Is this recording device (its name as SDL gives it) the dock's sound? A monitor of a playback
 * device ("Monitor of ...") never is. test_id: a USB device 1209:0001 named "Tapes Dock" is
 * plugged in (dockname_test_id_present), so that "pid.codes Test PID ..." (PipeWire, PulseAudio)
 * is the dock too. */
int dockname_audio(const char *name, int test_id);

/* Linux: is a USB device with the test ID 1209:0001 whose product string names the dock plugged
 * in (sysfs: <sys>/bus/usb/devices/<dev>/idVendor, idProduct, product)? sys: "/sys" when NULL
 * (tests: a tree of their own). Only reads those small files; nothing is opened besides. Elsewhere 0. */
int dockname_test_id_present(const char *sys);

#endif
