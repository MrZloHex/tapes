/* Dock: the view that controls the ESP32 dock on the recorder's REMOTE jack (src/dock). Two
 * columns with draggable borders (src/ui/layout.h, LAY_DOCK); in a narrow window they are tabs
 * (Keys | Dock), and a column too short for its two panels shows them as tabs too.
 *
 * Left: Keys (a readout of what the dock pressed last, then REVIEW / PLAY / STOP / REC as
 * hardware keys: REVIEW is held while pressed and a quick click rewinds for the Rewind time, REC
 * asks twice) and Copy whole tape (the Rewind time, Copy whole tape / Cancel copy, a bar and one
 * line about where the copy is). Right: Dock (connected or not, port, firmware, the last error,
 * Search and where it looked, and the input level the dock measures, asked for with LEVEL? while
 * this view shows) and On the recorder (cassette, speed switch, auto reverse, MAN / REMOTE: what
 * is set on the L400 itself, the same values as Record's On the recorder).
 *
 * Without a dock the keys and Copy whole tape are greyed and the panel says how to connect it;
 * the switches stay editable. What the keys do, and the copy itself, belong to Record
 * (record_screen.h): a copy records like any other side, whichever view shows. */
#ifndef SCREENS_DOCK_SCREEN_H
#define SCREENS_DOCK_SCREEN_H

#include "app.h"

extern const screen dock_screen;

enum {  /* hit ids */
    DH_REVIEW = 300,        /* held while pressed; a quick click rewinds for the Rewind time */
    DH_PLAY, DH_STOP, DH_REC,
    DH_COPY,                /* Copy whole tape / Cancel copy */
    DH_REW_DEC, DH_REW_INC, DH_REW_AUTO,
    DH_SCAN,                /* Search: look for the dock again now */
    DH_CASSETTE,            /* arg 0 30 min, 1 60, 2 90 */
    DH_SPEED,               /* arg 0 2.4 cm/s, 1 1.2 */
    DH_AUTOREV,             /* arg 0 off, 1 on */
    DH_REMOTE,              /* arg 0 MAN, 1 REMOTE */
    DH_NONE_TIP             /* only carries a tooltip */
};

#endif
