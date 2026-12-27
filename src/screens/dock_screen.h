/* Dock: the view that controls the ESP32 dock on the recorder's REMOTE jack (src/dock). The Dock
 * panel across the top, the lower row under it: Copy whole tape | On the recorder, with a draggable
 * border (src/ui/layout.h, LAY_DOCK). Each panel is as high as what is in it; what is left of the
 * window stays empty below. A row too narrow for its two panels shows them as tabs, and a window too
 * short for the Dock panel and the row shows those two as tabs (Dock first).
 *
 * Dock: its title strip holds the recorder's keys REVIEW / PLAY / STOP / REC as icon keys like the
 * toolbar's transport (the names in their tooltips; REVIEW is held while pressed and a quick click
 * rewinds to the start by the Counter, REC asks twice and says so beside the keys), the key the dock
 * pressed last (lit, and in a word beside them), Firmware update... (always there: a blank or broken
 * board can be flashed too; flashdlg.h) and Search. Under it: connected or not, port,
 * firmware, the dock's sound (its recording device: there or not, and whether Record uses it, with Use
 * it when Record uses another), the last error and where it looked, and the input level the dock measures, asked for
 * with LEVEL? while this view shows. Copy whole tape: the Counter (what the recorder's counter shows,
 * typed or stepped: the copy rewinds by it), Copy whole tape / Cancel copy, a bar and one line about
 * where the copy is. On the recorder: cassette, speed switch, auto reverse, MAN / REMOTE: what is set
 * on the L400 itself, the same values as Record's On the recorder.
 *
 * Copy to tape, under them and over the log (totape.h; where the window is short, a tab beside the log, and
 * where the log gives way, alone when it fits): what is copied (From Library, Choose file...),
 * its length against what is left of the side, the level to tape with Test 10 s, the header (on or off,
 * what it says) with Write header only, and Copy to tape; a lane of the program (lead-in, header,
 * sound, tail) with where it is, and one line about it. The three keys that write ask twice.
 *
 * Without a dock the keys and Copy whole tape are greyed and the panel says how to connect it;
 * the switches stay editable. What the keys do, and the copy itself, belong to Record
 * (record_screen.h): a copy records like any other side, whichever view shows. */
#ifndef SCREENS_DOCK_SCREEN_H
#define SCREENS_DOCK_SCREEN_H

#include "app.h"

extern const screen dock_screen;

/* Brings up Copy to tape when the window shows the view's parts as tabs (the Library's Copy to tape...). */
void dock_show_totape(app *a);

enum {  /* hit ids */
    DH_REVIEW = 300,        /* held while pressed; a quick click rewinds to the start by the Counter */
    DH_PLAY, DH_STOP, DH_REC,
    DH_COPY,                /* Copy whole tape / Cancel copy */
    DH_CNT_DEC, DH_CNT_INC, /* the Counter: 1 less, 1 more */
    DH_CNT_START,           /* At start: 000 */
    DH_COUNTER,             /* its number: a click types it */
    DH_SCAN,                /* Search: look for the dock again now */
    DH_CASSETTE,            /* arg 0 30 min, 1 60, 2 90 */
    DH_SPEED,               /* arg 0 2.4 cm/s, 1 1.2 */
    DH_AUTOREV,             /* arg 0 off, 1 on */
    DH_REMOTE,              /* arg 0 MAN, 1 REMOTE */
    DH_NONE_TIP,            /* only carries a tooltip */
    DH_FIRMWARE,            /* Firmware update...: the dialog (flashdlg.h), there with a dock or without */
    DH_SOUND_USE,           /* Sound: Use it (Record takes the dock's sound) */
    /* Copy to tape (totape.h) */
    DH_TT_GO,               /* Copy to tape (twice) / Cancel */
    DH_TT_HEADER_ONLY,      /* Write header only (twice) */
    DH_TT_TEST,             /* Test 10 s (twice) */
    DH_TT_HEADER,           /* Header: arg 0 off, 1 on */
    DH_TT_LEVEL_DEC,        /* Level to tape: 1 dB less */
    DH_TT_LEVEL_INC,        /* 1 dB more */
    DH_TT_LIBRARY,          /* From Library: the Library's chosen notes (or tape) */
    DH_TT_FILE              /* Choose file... */
};

#endif
