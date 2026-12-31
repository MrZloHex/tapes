# Tapes manual

Everything about using Tapes, view by view. For a shorter introduction with pictures, see the
[user guide](https://mrzlohex.github.io/tapes/) (also `user-guide.html` in every package).

- [Using Tapes](#using-tapes)
- [Known limits](#known-limits)
## Using Tapes

### Connecting the recorder

1. **Cable.** Plug a 3.5 mm audio cable into the recorder's **EAR** socket and
   the other end into the computer's **line-in** (blue) or **microphone**
   (pink) socket.
   Many laptops have only one combined headset socket (headphones and
   microphone in one, four rings on the plug). An ordinary cable in such a
   socket often gives silence or a very weak signal. The reliable fix is a
   small **USB sound adapter with separate microphone (or line-in) and
   headphone sockets**; they cost a few euros. Choose it under **From** in the
   **Input** panel of the Record view. The recorder is mono: on a stereo input its cable
   usually feeds only one side (left on most adapters). **Channel**, beside
   From, set to **Auto** finds that side by itself and shows which one
   it chose in the drop-down ("Auto · left"); Left, Right and Both choose by
   hand. On a mono input it reads "Mono".
   With the dock (below) no cable is needed: its USB socket brings the sound
   from the recorder's EAR too, and Record takes it as its input by itself
   when the dock is plugged in ("Input: Tapes Dock" in the status bar; From
   shows **Tapes Dock**, marked "dock"). Another input chosen under From while
   the dock is there stays until the dock is plugged in again; when the dock
   goes, the input chosen before (or the system's default) is used again.
   Tapes never changes the input while it records, plays the input
   (Listen) or copies a tape: it waits until that ends.
2. **Volume wheel** on the recorder: about the middle.
3. **Level.** In Record, press PLAY on the recorder at a loud part of the tape.
   The **Input** panel should say **GOOD LEVEL**; turn the wheel down when it
   says TOO LOUD, up when it says TOO QUIET. NO SOUND means silence or a
   loose cable: push the plugs in fully at both ends, or choose another input.
4. **Rewind** the tape (REVIEW on the recorder), press record in Tapes
   (the record key or `r`) first, then **PLAY** on the recorder. Tapes stops by itself after 30
   seconds of silence at the end of the side; **Open in Review** then takes
   the side to Review.

### Recording a side

In the **Record** view you first choose the tape on purpose:
the list starts on **+ New tape**, and the tape is only made when the
recording starts. When the tape and side you chose already have audio, a line says so
and offers **New tape** or **Other side**, so nothing is recorded over by
mistake. Problems with the sound (too quiet, too loud, clipping, nothing
arriving) show in the **Input** panel; the others (lost sound, the disk
running out, a file that cannot be written) in the status bar. Two more options: start only when the sound begins, and
**Listen**, which plays the input through the computer's speakers: Off,
Recording (the default: only while a side records) or Always.

There is no file box and no import in this view. To bring in a sound file
instead, drag it onto the window, use `tapes --import FILE`, or click
**Bring in a sound file** in Review when nothing is waiting there.

The L400 has **two tape speeds** (2.4 and 1.2 cm/s), switched on the recorder.
Play a tape at the speed it was made at. If voices sound like chipmunks
or like slow giants, the switch was in the other position: record the side
again with the switch changed, or fix it afterwards in Review, **Clean**
panel, "Tape was played at": **Half** for chipmunks,
**Double** for slow giants (and the **Fine speed** knob for a recorder that
runs a little fast or slow).
In Record, panel **On the recorder**, also set the **cassette** length printed on
it: 30, 60 or 90 min (both sides at 2.4 cm/s). With the speed it sets the counter and the time
left on the side, and how much tape the little cassette shows on its reels.
The speed switch is remembered for the next time; a new tape gets the cassette
length of the tape chosen.

While a side records, the status bar says so when less than 10 minutes of room
are left on the disk; with one minute left the side ends by itself and waits
in Review, before the disk is full. The recording file is kept whole as it
grows (its length is written into it every 30 seconds), so even after a
power cut it opens, in Tapes and in any other program. When the input gives
exact digital silence for 10 seconds (no tape hiss at all), Input says
where to allow the microphone: a Mac or Windows that blocks it hands the
program silence, not an error.

### The dock (optional)

The ESP32 dock on the recorder's REMOTE jack is controlled in the **Dock** view
(key `4`), next to Library, Record and Review. It has **Dock** across the
top, **Copy whole tape** and **On the recorder** side by side under it,
**Copy to tape** under those, and the **Dock log** and **Level · dock and
recording** at the bottom (in a shorter window Copy to tape is a tab beside
them; see The window below).

- **Dock**: its title strip holds the recorder's keys **REVIEW**, **PLAY**,
  **STOP** and **REC**, small icon keys like the toolbar's (hover for their
  names). REVIEW rewinds while you hold it down; a quick click rewinds to the
  start of the tape by the Counter (see Copy whole tape; STOP ends it), and
  presses nothing while no counter is said. REC records over the tape, so it
  asks every
  time: press it again within 5 seconds (the strip says so in red). The lit key,
  named beside them, is what the dock sent last, not what the tape does: the
  recorder gives no feedback. Under it: connected or not, the port, the
  firmware, **Sound** (whether the dock's sound is in the computer's list of
  recording devices and whether Record uses it; **Use it** when Record uses
  another input), the last error, where it looked (with **Search** to look again now),
  and **Input at the dock**: the peak the dock measures at its input, asked for
  five times a second while the view shows (a dock whose firmware does not
  answer `LEVEL?` simply shows no level).
- **Copy whole tape** (key `c`): the **Counter** (what the recorder's counter
  shows now: click the number to type it, − and + step it by one, At start says
  000), the button, a bar and one line that says how far the copy is. The copy
  rewinds by the counter: REVIEW winds back 2.7 counts a second wherever the tape
  is, so from 293 it is held for 01:49 (the panel says how long), and let go
  about one count before 000. Held past the start of the tape, the recorder
  would turn round and play the other side. So the counter has to count from
  the start of the tape: with the tape at its start, open and close the
  recorder's lid, which sets it to 000. At 000 or 001 there is no rewind. A
  counter larger than the cassette can have is refused (a side of a 60 min
  cassette ends at about 708). The number is not kept: it is asked for again
  once the tape has moved (a copy or a recording, PLAY, REC or REVIEW from
  Tapes, the dock unplugged, another tape or side chosen). After the rewind the
  copy presses STOP, starts the recording of the tape and
  side chosen on Record, presses PLAY and ends on 30 seconds of silence; the side
  then waits in Review. It also stops, keeping what was recorded, if nothing is
  heard within 2 minutes of PLAY, or if the side's length and a margin (a tenth
  of the side, at least 2 minutes) go by without the silence at its end. It
  never presses REC. With auto reverse on (or not said) and side A chosen, the
  recorder turns over at the end of side A and plays side B, and the copy goes
  on by itself: the first silence of 4 seconds once side A has run nine tenths
  of its length is the turn. Side A's recording ends there and side B is
  recorded into a file of its own from its first sound, with the same limits
  as a side of its own. Both then wait in Review, side A first, and are filed
  as side A and side B. A copy stopped before the turn has only side A; when
  nothing is heard on side B within 2 minutes, side A alone is kept. A command the dock does not confirm ends the copy
  with STOP and a reason. If Tapes quits or the cable comes out, the dock stops the
  recorder.
- **On the recorder**: what the recorder is set to, as the dock cannot set it:
  the cassette, the speed switch (click it once for the tape), auto reverse
  (remembered per tape) and MAN · REMOTE (REMOTE, for the dock's keys to work).
  The cassette, the speed switch and auto reverse are the same settings as in
  Record's **On the recorder**.

- **Copy to tape**: writes sound from the computer onto the cassette. Tapes
  plays it to the dock's own sound output (its USB OUT: the DAC that feeds the
  recorder's MIC jack), never to the speakers, while the dock presses REC.
  **Source** is what is copied: **From Library** takes the Library's picked
  notes (else the chosen note), or right-click a note, the picked notes or a
  tape in the Library and choose **Copy to tape…** (a tape: its sides' whole
  recordings, A then B; a note as you hear it there, cleaned when it has a
  cleaned copy); **Choose file…** takes any WAV, FLAC, MP3, Opus or M4A file.
  **Length** is the sound, what goes onto the tape with the silences and the
  header, and the room left on the side by the Counter (the whole side when no
  counter is said). **Level to tape** (− and +, 1 dB steps, −30 to 0 dB,
  −6 dB to start with) sets how loud it reaches the MIC jack: 0 dB is about
  21 mV there. **Test 10 s** writes 10 seconds of 1 kHz at that level; copy it
  back with Record to see the level it gives. **Header** On (the default) writes a tape
  header first (below). **Copy to tape** presses REC, waits until the dock says it
  pressed it, plays 2 s of silence (`totape_leadin_s=` in the settings, 1 to
  10), the header and a second of silence, the sound (1.5 s of silence
  between notes or sides), 1.5 s more, and presses STOP. **Write header only**
  labels a tape before use. All three keys record over the tape, so each asks
  every time: press it again within 5 seconds. There is no rewind: it records
  from wherever the tape is, so wind it there first and say the Counter for
  the room left. It needs the dock, its sound
  output, MAN · REMOTE on REMOTE, and the sound must fit the room. The tape and
  side are those chosen on Record (a new tape is made when the header needs
  it). The lane shows the lead-in, the header, the sound and the tail, with a
  red line where it is. **Cancel** (or STOP, `s`) stops the sound and presses
  STOP. If the dock refuses a key or goes away, or the sound stops, it stops
  the same way and says what part of the tape got written ("the lead-in, the
  header and 0:42 of the 3:10 of sound"). STOP at the end comes from the sound
  itself, so it is pressed on time even with the window minimised. While it
  writes, nothing of Tapes' own plays (the player, Review, Listen), the dock
  is not restarted or flashed, and Ctrl+Q asks first (quitting anyway stops
  the sound and presses STOP); other programs' sounds still reach the tape if
  the dock is the computer's sound output, as the panel says. A tape header
  already in the sound (a side copied off a tape that had one) is left out: only
  the new one is written. Sound at another rate than 48 kHz is resampled with
  a low-pass, so nothing above what the dock plays folds back.

A copy records like any other side, so while it records you can switch between
Dock and Record (and only those) to watch the input and the live text; Record's
**Stop (S)** ends the copy as **Cancel copy** does. With a dock connected the
Record Deck says so in one line (a click on it opens Dock); its Record (R) and
Stop (S) stay for Tapes' own recording.

**Auto control**, beside Record (R) while a dock is connected, makes that
recording work the recorder too: Record starts recording and presses PLAY, and
when the recording ends (Stop, the silence at the end of the side, a problem)
the dock presses STOP. Pausing the recording stops the tape too, and going on
presses PLAY again. It does not rewind and never presses REC. If the dock does not
confirm PLAY the recording goes on and Tapes says to press PLAY on the recorder.
It is off until switched on, and stays as it was left. The recorder's MAN / REMOTE
switch must be on REMOTE. When nothing is heard for 30 seconds after its PLAY,
Tapes says so once and goes on recording.

**Save by itself** (Record's **Options**, and Preferences, Audio; off at first)
saves a side that ended by itself without Review: it is split and cleaned with
the starting values and goes into the Library while Record stays in view. Record
then goes on to the tape's other side, or to a new tape when both have sound. It
needs **Stop at the end**. A side waits in Review as before when it was ended with
Stop, when Review was opened before the saving began, when no note was found in it,
when its tape header names another tape or side, or when it cannot be read or saved.

**Notifications** (Preferences, General; on at first) are the system's own: a side
is done or saved, a copy ended, no sound after PLAY, STOP not confirmed, the disk
nearly full. Linux needs `notify-send` (libnotify); macOS shows them through
`osascript`, Windows from an icon in the notification area.

The dock's sound is found by its name: "Tapes Dock" in the system's list
("Line (Tapes Dock)" on Windows; on Linux with PipeWire also "pid.codes Test
PID Mono", the database's name for the dock's test USB ID, while the dock is
plugged in). Only Record's input follows the dock: its output (to the
recorder's MIC) is never made the speakers.

The dock is found when it names itself "Tapes" on USB (on Windows also a COM
port whose USB device says "Tapes Dock"); any other serial port
has to be given with `tapes --dock-port PATH` or `dock_port=` in the settings.
Without a dock the Dock view shows "No dock" with Search, where it looked and
how to connect it; its keys and Copy whole tape are greyed, the switches still
work.

#### The tape header

A tape header is 4.65 seconds of tones at the start of a side that say which
tape and side it is and give the exact speed it plays at. Copy to tape writes
it (Header On, or Write header only); whenever a side comes into Review
(recorded, copied with Copy whole tape, or imported) its first and last
30 seconds are searched for one. When there is one, the Side panel's title
says so ("Header T07 side A · speed +2.3 % · written 2026-12-27"), the first
note starts after it (at the end of a side: the last note ends before it; it is
no note and is not turned into text), **File under** files the side under the
tape and side it names when they differ from the ones chosen, and **Fix speed**
sets Clean's speed fix (Played at, Fine speed) to the speed its pilot tone
measured. File under is offered only when the library's tape of that id is the
one the header names (the same label, made by the day it was written: the
library gives a deleted tape's id to the next one). Fix speed is greyed when
the speed is too far between Half, Right and Double for the fine speed
(±10 %). A header written with Write header only past the middle of the side
(by the Counter) says it is at the end. `tapes-cli tape-header out.wav` writes one and
`tapes-cli read-header in.wav` reads one.

The format (version 1), as written; played faster or slower every frequency and
length scales with the speed:

| Part | What | Length |
| --- | --- | --- |
| pilot | 1000 Hz: its frequency on playback is the speed (1020 Hz: 2 % fast) | 1.5 s |
| lead | 1200 Hz (mark: the line at rest) | 0.15 s |
| frame | 22 bytes, 300 baud FSK, Bell 202 tones (1200 Hz = 1, 2200 Hz = 0); each byte a start bit (0), 8 data bits lowest first, a stop bit (1) | 0.733 s |
| gap | 1200 Hz | 0.1 s |
| | frame and gap three times in all | |
| close | 1000 Hz | 0.5 s |

At −6 dBFS before the level to tape, with 5 ms fades. The frame's bytes:
0–1 "TH"; 2 version (1); 3 side ('A', 'B' or 0); 4 flags (bit 0 written at
the end of the side, bits 1–2 the speed switch: 1 = 2.4 cm/s, 2 = 1.2 cm/s);
5–8 the tape's id in the library (32 bit, lowest byte first); 9–10 the date
(days since 2000-01-01); 11–19 a label, ASCII ("T07" for "Tape 07", else the
start of the tape's name); 20–21 CRC-16/CCITT of bytes 0–19 (polynomial
0x1021, from 0xFFFF). The reader finds the pilot (a tone between 450 and
2200 Hz that holds for half a second: half to double speed), measures it from
the slope of its phase, reads the FSK at the tones and baud rate that speed
gives, timing each byte from its own start bit, and checks the CRC; when no
copy is right by itself the three are added up bit by bit. In tests through a
simulated microcassette (0.9 to 1.1 and half and double speed, wow and
flutter, 300 Hz to 5 kHz, hiss, any level, DC, clipping) it reads the speed
within 0.25 % and reads through hiss as loud as the header.

#### Updating the dock's firmware

A new firmware comes as one file, `tapes-dock-<version>.bin` (the firmware's
build writes it: bootloader, partition table and app in one image for address
0x0). Tapes writes it into the dock's ESP32-S3 by itself, talking to the chip's
ROM loader as esptool does; nothing else needs to be installed. It works with no
dock connected too, so a blank or broken board is flashed the same way.

1. Plug the board's **COM** socket into the computer. The board has two USB
   sockets: COM (a USB-to-serial bridge, CP210x or CH34x) is for flashing; USB
   is the one the dock uses for sound and commands.
2. In the Dock view, click **Firmware update…** at the right of the Dock
   panel's title (it is there with a dock or without).
3. **Port**: the COM socket's port (Linux usually `/dev/ttyUSB0`, Windows a
   `COMn`, macOS `/dev/cu.usbserial-…` or `/dev/cu.wchusbserial-…`). The ports
   are only listed by name, none is opened until Flash; **Refresh** lists them
   again. A single USB-to-serial port is chosen by itself.
4. **File**: **Choose file…**, or drop the `.bin` on the window while the
   dialog is open (with the dialog closed a dropped `.bin` is still taken as a
   speech model). The dialog says what the file is ("Tapes dock firmware 0.3.4 ·
   391 KB · whole image (bootloader, partitions, app)"; an app alone,
   `tapes_dock.bin`, is written at 0x10000) and which firmware the dock has, or
   why the file is refused: not an ESP32 image, made for another chip, not the
   dock's firmware (its project is not `tapes_dock`), or too big for its
   partition.
5. **Flash**, then **Flash** again to confirm. Tapes resets the board into its
   loader (DTR and RTS), checks it is an ESP32-S3, goes up to 460800 baud,
   erases, writes in 1 KB blocks, has the chip read it back (MD5, against the
   file's) and restarts it. Of a whole image only the bootloader with the
   partition table (0x0) and the app (0x10000) are written, as `idf.py flash`
   does: the data partitions between them (nvs, phy_init) are neither erased
   nor written, so the dock keeps its settings (the relay map). The dialog shows the stages, a bar, the speed, the
   chip, what is written, the time, and a log of what was sent and answered.
   It ends with "Done: firmware 0.3.4 written and checked; the dock restarts";
   when the dock is back on its USB socket the panel shows the new version.

While it flashes the dialog stays open, Tapes lets go of the dock's port (it
looks for no port until the flash ends; the flash starts once it has) and asks
before it quits. The dock's own USB socket is refused as the port ("This is the
dock's USB socket (sound and commands); flashing goes through the board's COM
socket"). **Cancel**
before writing begins leaves the dock as it was; once the erase has begun it
asks again, as the dock then has no working firmware until it is flashed again.
Flashing is refused while a recording or Copy whole tape runs.

If there is no answer ("No answer from the ESP32"): check that the cable is in
the COM socket, not USB, and the port; then hold **BOOT**, tap **RST**, let go
of BOOT and press Flash again. `tapes-cli flash-dock PORT FILE` does the same
from a terminal.

### The window

Four views, chosen at the top left: **Library**, **Record**, **Review**
("Review · 1" when a recorded side is waiting) and **Dock**. The toolbar has the only
transport keys (previous, play or pause, stop, next, record); they act on the
view you are in. The sound going out shows in Review's **Meters** panel and in the
OUT and LUFS bars beside the Library's player; Record's **Input** panel shows the
sound coming in, and Dock the dock's own level. The bar at the bottom shows the input, the output, the recording
format, the free disk space and the version. **?** shows the help and keys of
the view; hovering over a control says what it does.

In a window too narrow for its columns a view shows them as tabs. Record's are
**Recorder** (Tape, On the recorder, Options), **Deck** (shown first) and **Live
text**; where the window is also too short, the Deck column offers Deck, Side so
far and Input as tabs, and the Recorder one Tape, Recorder and Options. The keys
of Record (r, space, s; m for the Options) bring up the tab they act on, and
the tab you chose is remembered. Dock needs tabs only in a window too short for
all of it (as 640 x 480 without a dock): **Dock** (with the keys), **Copy
whole tape · On the recorder** and **Log · Level · Copy to tape**; its keys w
and s bring up the Dock tab, c the copy. Copy to tape sits over the log where
there is room, as a tab beside it where there is less (Log · Level shows
first), and alone, without its lane, where the log gives way.

| View | What it is for | Main keys |
| --- | --- | --- |
| **Library** | Your tapes and notes: browse tapes and tags, search, play, edit titles, tags and text, speech to text, export, move notes to another tape, delete. Click a column head to sort the notes (again: the other way, a third time: as on the tape); **No text**, **With text** and **Untitled** narrow the list. Ctrl-click (Cmd-click on a Mac) or Shift-click picks several notes: the Inspector then tags, moves, exports, turns into text or deletes them together. A note's tags show as chips (a click lists that tag's notes); typing a tag offers the ones in use (Tab takes the first). The chosen note's text is shown at every window size: under the notes where the window is tall enough, in the Inspector where it is not, with the search's words lit in it. Click a line of the text to hear the note from there; double-click it to correct it. Above the notes, the tape's two sides are drawn as lanes with each note where it sits on the side; outside a tape's own view they show the selected note's tape, its notes that are not in the list dimmed (a click on one opens the tape there). The Inspector then shows the cassette wound to where the note sits on its side, the reels turning as it plays. Right-click a note or a tape for its menu. An untitled note with text shows a **proposed title** from its first words, greyed, until **Use** (in the Inspector), p or **Use proposed title(s)** (the note's or the tape's menu, or with several picked) takes it; only then is it stored. **Export as one document** (a tape's menu, **One document** above the list, Shift X, or the Inspector and the menu with several picked) opens its dialog, which sets the document up before it is saved (see below). | ↑↓ choose (shift: pick), Ctrl A pick all, esc back to one, enter play, space pause, / search, e edit, t speech to text, o original or cleaned, c copy the text, x export (shift x: as one document), p take the proposed title, del delete (twice) |
| **Record** | Choose the tape, the side and the input, check the level, record a side. Live text shows a draft of what is said while it records. | r record, space pause, s stop and review, m listen through the speakers |
| **Review** | The side you just recorded, or one waiting: split it into notes, clean it (hiss, hum, loudness, speed), cut, join, name, keep or drop notes, set the volume you hear, then save them to the library with the format and speech to text you choose in **Save options**. | enter play, `\` cut at the line, j join, u undo my cuts, `[` `]` start and end here, `,` `.` 5 s back and on, `+` `−` zoom, l loop, x keep or drop, e name, o original or cleaned, w save |
| **Dock** | The dock on the recorder's REMOTE jack: the recorder's keys, Copy whole tape, Copy to tape, the dock's state and level, and how the recorder's switches are set. | c Copy whole tape or cancel it, w rewind, s STOP |

**Instruments.** Each view also shows what Tapes measures, all worked out on this
computer from the sound it has. Review: the side as **Wave**, **Spectrum** (a
spectrogram: time across, frequency up on a log scale from 50 Hz to 20 kHz, loud
parts bright) or **Both** (the switch in the side's strip; with **Cleaned**, a
note's cleaned copy once it is made), an overview of the whole side over the note
lane, the **Spectrum** panel (the sound at the blue line, as recorded and cleaned,
with the hiss floor, the hum lines and the speech band), **Meters** (peak, RMS,
loudness, floor, signal to noise), each note **measured** in figures, Split's levels
of the side, and a small graph at each Clean tool. Library: the **Note** panel (the
chosen note's sound, spectrogram or both, with its text's lines over their times),
tape maps under each tape in the browser, **In the library**, the Inspector's
**Measured** readings and words the speech to text was unsure of underlined. Record: the
level of the last 60 s, a live spectrum, diagnostics and the **Recording file**
panel. Dock: **Link**, the **Dock log** and **Level · dock and recording**. The
Wave / Spectrum / Both choice is kept for Review and the Note panel each.

Everywhere: **1**–**4** switch views, **?** or **F1** help, **Ctrl ,**
Preferences, **Ctrl +** / **Ctrl −** / **Ctrl 0** the interface size, and
**Ctrl Q** quits (while recording, press it twice; the side is kept for Review).
On a Mac these are **Cmd ,**, **Cmd +** and so on, and **Cmd V** pastes.

Most settings sit beside the control they are for and are kept at once: the
options and Live text in Record, **Language** and **Quality** for speech to
text, **From**, **Channel** and **Play through** for the sound devices,
**Save options** in Review for what a saved side is kept as and whether it is turned into text.
In Review, **Keep as starting values** makes the Split and Clean values the
ones every new side starts with (the button then reads "Starting values ✓").
The **Volume** knob (in Review beside Original / Cleaned, and in the
Library's player) is one volume for all playback.
Knobs turn by dragging sideways or upwards or with the mouse wheel; a double
click puts a knob back to its starting value.
**The keys over the side in Review** are small picture keys in one row; hover
over one to see its name and key. From the left, the first group changes the
notes: **Cut at the line** (scissors, `\`), **Join** (`j`), **Undo my cuts**
(`u`) and **Split again** (the round arrow), which does the split once more
with the Split knobs and forgets the cuts you made, so it asks you to click it a
second time. The second group: **Start here** and **End here** (`[` and `]`)
make the chosen note start or end at the blue line; **Cut earlier** and **Cut
later** (`<` and `>`, that is shift with `,` and `.`) move the cut next to the
blue line by half a second. The two parts always stay at least half a second
long, and **Undo my cuts** takes these edits back too. Then the things to
hear it with: **5 s back** and **5 s on** (`,` and `.`) move the blue line, and
the sound with it if it is playing; **Loop note** (`l`) plays the chosen note
again and again; **Zoom out** and **Zoom in** (`−` and `+`) look closer at the
sound, twice as far each time, down to about a quarter of a second across (turn
the mouse wheel over it to move along). A pinch on a touchpad, or Ctrl and the
mouse wheel, over the sound, the overview or the ruler zooms by any amount and
keeps the moment under the pointer where it is. At the right, the **jog
wheel** moves the line along the side when you drag it sideways or turn the
mouse wheel over it, and the **Speed** knob plays faster or slower, from 0.5 to
2 times (double-click: 1 times); the pitch moves with it, like on a real deck,
and nothing you save changes. **Keep all** and **Drop all** sit in the strip of
the Notes panel and switch every note.

The **Split** panel has a slider on top, **Fewer notes ↔ More notes**: toward
More a shorter pause starts a new note (the pause is 4 s to begin with). The
slider moves the knobs under it (**Pause length** and **Quiet below**); when you
set a knob by hand, the slider's thumb turns hollow, to say the setting is your
own. The splitter keeps speech whole and does not cut at short dips, and a
stretch that is too short to be a note joins its neighbour, so no sound is
dropped. The knobs are always shown. **Quiet below** says how far under the
speech a pause is.
Tape hiss is often only about 20 dB under the speech, so Tapes also measures the
hiss of the side (shown at the bottom of the panel). When the hiss is that
close, the knob works between the hiss and the speech instead: turn it up to
cut at louder pauses, down to cut only at the quietest ones. **Pause length**
and **Shortest** (a stretch of sound shorter than this joins its neighbour, so
nothing is left out) are knobs too. Under them, **Levels
of this side** shows where the hiss and the speech of the side sit and, between
them, where a pause starts: everything left of that line counts as a pause.

The **Clean** panel has four presets on top, **Off**, **Light**, **Strong** and
**Auto** (a new install starts on Light); choosing one moves the knobs below to its
values. When you move a knob yourself the panel says **Custom**.
**Auto** measures the side when it is read (how far the speech stands over the
hiss, mains hum, rumble under 80 Hz, how much of the sound over 7 kHz is hiss,
clicks a minute) and sets each tool to suit it: more hiss reduction on a hissy
tape (never more than Strong), little or none on a clean one; a line under the
presets says what it chose. Kept as the starting values, Auto measures every
side anew.
Under them are eight tools in one rack, a row each, always shown and all alike:
a small light at the start of the row (click the light or the tool's name to
switch the tool on or off), the name with a few words on what it is for, a
knob, its value and a small graph. **Hiss** (how much of the steady hiss goes),
**Hum** (how fully the mains buzz goes), **Clicks** (mends pops and ticks),
**Gate** (quiets the gaps between the words), **Low cut** (takes away deep
rumble under the pitch you set), **High cut** (top-end hiss above it),
**Clarity** (lifts what makes voices clear) and **Loudness** (evens out quiet
and loud speech, to the loudness you set; not the **Volume** you hear it at).
Clicks, gate, low cut, high cut and clarity start off; turning a knob switches
its tool on, and a knob keeps its value while its tool is off. (Where Review
shows its panels as tabs, the Clean tab lays the rack out in two columns of
four when it is wide enough.) The row under the rack holds how fast the tape
was played (Half, Right, Double, and a small knob for fine speed) and, at the
right, the mains where the tape was made (50 or 60 Hz, for the hum); under it,
**Hiss between the words** compares the hiss of the chosen note before and
after cleaning.
Every change makes the cleaned note again, so you can hear it with **Cleaned**.

**Panel sizes.** The panels are sized by proportion, so they grow with the
window, and the borders between them can be dragged (the pointer turns into a
resize arrow, and a line shows which border): the Library's browser, middle and
inspector, and Notes over Text; Review's waveform over the lower row, and Notes,
Split and Clean side by side; Record's three columns and the panels in them;
Dock's Copy whole tape beside On the recorder (the Dock log and Level below
follow it). A panel never gets smaller than what its contents need; a double
click on a border puts that part back to its usual sizes, and **Reset layout**
in Preferences all of them. The sizes are kept between runs. (Version 1.2.1
put the Dock view's kept sizes back once, as the view got Copy to tape.)

**Preferences** (the gear, or Ctrl , ; Cmd , on a Mac): five styles (Dark studio, Light desk,
Tape deck, Classic editor and Pearlcorder L400; Tape deck is the default;
each draws the level meters its own way: glowing tube segments, printed ink,
a smooth bar, a slim average bar inside the peak bar, or LCD segments; the
scale is the same in all of them),
three interface sizes, the **library folder** (**Change folder**), what
**Export** writes (the sound, the texts beside it, the file names, **Proposed
titles** in them, off at first, the **One document** format, TXT at first, the
same setting as its dialog's, and the folder), the
**recording quality** of new recordings (24 bit, or 16 bit for files a third
smaller), **Playback** (**Play through**: the speakers or headphones the
notes play on, the same setting as in the Library's player), **Speech to text** (the
**Models** list to download, add and delete models, **Open folder**, **Quality**,
**Use the graphics card (GPU)**, the threads and more: see Speech to text below), and three resets: **Reset split and
clean** puts the Split and Clean starting values back to the factory ones,
**Reset all settings** every setting but the library folder, **Reset layout**
the panel sizes (see below). Each reset asks for a second click; none touches
tapes, notes or recordings. While a
recording runs, the library folder, the recording quality and the resets stay
as they are.
Screenshots of the views are on the [front page](../README.md#screenshots) and in the
[user guide](https://mrzlohex.github.io/tapes/) (there in the Tape deck and Light desk styles).

**Rename, move and delete.** Right-click a **note**, in the
table or on its side's lane, for a menu with the same things the keys do (play,
rename, **Use proposed title** when it has one, speech to text, copy the text,
**Export this note**, original or cleaned), **Move
to tape…**, which lists the other tapes, **Copy to tape…** (onto a cassette,
with the dock), and **Open side A in Review** (below). Right-click a **tape** in the browser to
rename it (type the new name, Enter), **Export as one document…**, give its notes
their proposed titles (**Use proposed titles**), **Copy to tape…**, or delete it.
With several notes picked, their menu acts on all of them (speech to text,
export, as one document, proposed titles, move, copy to tape, delete). **Delete note** and **Delete
tape** ask twice: the item turns into "Click again to delete" (when it is the
last note of its side, it says the side's recording goes too), and Esc or a
click elsewhere takes it back. The **Del** key does the same on the chosen note
(or on the tape, when the browser has the keys): press it twice. Deleting a tape
deletes its notes and their sound files. Deleting the last note of a side also
deletes that side's recording, so nothing is left on the disk that you cannot
reach. A note that was moved keeps playing from the same file, which is never
deleted while another tape's note still needs it. A tape with a recording
waiting in Review cannot be deleted until you save or discard that.

**Change a saved side.** **Open side A in Review** in a note's menu opens the
whole side again, with its notes and cleaning as saved, not a new split. **Save**
changes the side in place: a note keeps its title, tags, notes and text where most
of its sound stays, and each line of the text moves with its sound (joined notes
add up, a part cut off gets the tags and its lines). Sound that was in no note
before has no text until **Redo speech to text**. Only what changed is cleaned
again; the original stays in the format it was stored in, so there are no Save
options. When Save would delete a note, it asks first (unless **Ask before
deleting** is off). **Close** leaves everything as it was. Until then nothing can
be recorded or imported, and that side's notes cannot be deleted or moved.

**Export as one document.** A tape's menu, **One document** above the list,
Shift X, and with several notes picked the Inspector's key and their menu all
open the same dialog. At its top it says what is exported ("Tape 02 · 7
notes", "4 picked notes"). Then:

- **Format**: TXT, Markdown, RTF (Word, Pages, LibreOffice) or SRT (every
  line on one timeline, each note where it sits on its side), with a line on
  the one chosen.
- **Include**, each on or off: the **Times** of the lines (`[01:05]`), the
  **Details line** under each title (tape, side, date, length), **Tags**,
  **Recorded**, the **Notes field** (what you wrote in the Inspector; off at
  first) and **Notes without text** (on: their heading and "(no text)"; off:
  left out). Beside the last two, how many notes here have one.
- **Text**: **One line per segment**, or **Paragraphs**: a note's lines run on,
  a new paragraph after a pause of 3 seconds or more (or at the end of a
  sentence once one holds six lines); with times on, each paragraph starts
  with its time.
- **Titles**: **As kept**, or **With proposed titles** for the untitled notes
  that have one (in this document only; the file names of Export follow
  Preferences).
- **Order**: **As listed** (the list's order and sorting) or **As on the
  tape** (by tape, side and place on the side).
- **Where**: the file name, from the export's name pattern (click it to type
  another for this export; Enter keeps it, Esc puts it back), the export
  folder with **Choose folder…**, and **Go straight there** or **Ask each
  time** (the same setting as in Preferences). Under it the name it will be
  saved as ("Tape 02 (2).txt" beside one that is there), or that Save opens
  the folder dialog.

SRT is one timeline as on the tape: what it has no use for is greyed. Where
the dialog is wide enough, the first lines of the document show beside the
choices (an RTF as the text it holds). Every choice is kept at once and is
chosen again next time. **Save** (Enter) writes it; **Cancel** (Esc, or a
click outside) exports nothing.

### After a crash or a power cut

While recording, Tapes puts the sound on the disk every two seconds, and every
change in the library reaches the disk a moment after it is made. When Tapes
starts after it did not quit the normal way (a power cut, a flat battery, a
crash), it puts right what was left half done and says so in one message: a
side that was recording (or being copied with Copy whole tape) is kept up to
the last seconds and waits in Review; work in Review (cuts, titles, Keep,
Split and Clean) comes back; a save that was cut off either counts in full or
not at all (the side still waits); speech to text that was waiting starts
again; a half-made import, export or backup is removed. A damaged `tapes.db`
is not repaired: restore a backup (Preferences, Library).

### Where your recordings are

The library is a folder named **Tapes** in your **Documents** folder:

- Windows: `Documents\Tapes` (if OneDrive backs up your Documents, it also
  copies the recordings there: a 45-minute side takes about 390 MB, plus the
  cleaned notes),
- macOS: `Documents/Tapes` in your home folder,
- Linux: `Tapes` in your documents folder (`xdg-user-dir DOCUMENTS`), or in
  your home folder when there is none.

The Library's browser shows the folder and its free space; **Change folder**
in Preferences chooses another one. Choosing a folder that already holds a
Tapes library opens that library. When a newer version of Tapes first opens a
library made by an older one, it keeps a copy of the library's list as it was
(`tapes.db.v1.bak` and so on, beside `tapes.db`) before bringing it up to date.

Each recorded side is kept **untouched** as the original WAV file (24-bit, or
16-bit if chosen in Preferences; mono, 48 kHz; sides recorded by older
versions stay 16-bit and work the same), unless **Save options** below keeps it as
FLAC, MP3, Opus or M4A.
Only a constant offset from the input (DC, below 5 Hz) is taken out as it is
recorded, because it is not sound and would upset the level reading;
the notes are cleaned copies cut from it (16-bit). So nothing is lost if a
cleaning setting turns out wrong, and the library can play either version (**Original** /
**Cleaned** in the player, or **o**).

**Save options**, in Review beside **Save**, is one button for everything
that happens when you press Save, and it says it in short: "FLAC · Normal ·
text: Auto, Quick" (or "text: off"). Click it for its panel (Esc or a click
outside closes it; the arrow keys, Tab and Space work too). The panel has the
**Format** the original is kept as, then **Speech to text after saving**
with its **Language** and **Quality** (the same as the drop-downs in the
Library; **More languages…** opens the whole list). All of it is kept for
the next side. A side is always recorded as WAV; the format is made at Save.
The formats:

| Format | What it is | Its setting (the one first chosen in bold) |
| --- | --- | --- |
| **WAV** | As recorded; the same sound. | none: the depth is the recording quality in Preferences |
| **FLAC** | A smaller file with exactly the same sound (lossless). | **Compression**: Fast, **Normal**, Smallest (they differ by about 1 %) |
| **MP3** | Small, plays anywhere; not exactly the same sound (lossy). | **Bitrate**: 64, 96, **128**, 192 kbps, mono |
| **Opus** | The smallest; also lossy. | **Bitrate**: 24, 32, **48**, 64, 96 kbps, mono |
| **M4A** | Small, for Apple devices (AAC in an MP4 file, as iTunes makes); also lossy. | **Bitrate**: 48, 64, **96**, 128 kbps, mono, constant |

The panel shows about how big this side will be. For a 30-minute side of
speech over tape hiss (measured on 15 minutes): WAV 259 MB at 24 bit (173 MB
at 16 bit), FLAC about 190 MB (104 MB), MP3 14 / 22 / 29 / 43 MB, Opus 5 / 7 /
11 / 15 / 22 MB, M4A 11 / 15 / 22 / 29 MB. Every format stays at 48 kHz.

With MP3, Opus or M4A, **Keep the full-quality copy** (on at first) keeps the
WAV as the original and writes the smaller file beside it under the same name
(`…-original.wav` and `…-original.mp3`); the Inspector's **Digitized** line
names both ("WAV 24 bit + MP3 128 kbps"). Turned off, the smaller file
becomes the original and the WAV is removed, but only after the new file has
been read back in full and matches the WAV: no read error, the same length
(within one codec frame) and the same level (within 1 dB). FLAC is compared sample by sample. If a check fails, the WAV
stays the original, the side is saved anyway and an orange notice says why.
A side brought in at a rate the format does not take (MP3: 32, 44.1 or 48 kHz;
Opus: 48 kHz; M4A: 8 to 96 kHz, the 12 usual rates) stays WAV; the panel says
so. An M4A file records the encoder's delay and the exact length (an edit list
and the `iTunSMPB` tag), so Tapes reads it back sample-aligned with the WAV and
just as long.

The settings file lives in `%APPDATA%\tapes` (Windows),
`~/Library/Application Support/tapes` (macOS) or `~/.local/share/tapes`
(Linux).

### Speech to text

Tapes writes down what is said with [whisper.cpp](https://github.com/ggml-org/whisper.cpp).
Every note and every tape has a **Speech to text** button; Review can do it
for the notes it saves (**Speech to text after saving** in **Save options**). That needs a **speech model file**
(`ggml-<name>.bin`). Packages built with a model have one already. Otherwise
get one in **Preferences → Speech to text** (the Library's text panel has a
**Get a model…** key that opens it when no model is installed). The **Models**
list there has a row for each of whisper.cpp's official models: its quality,
file name, size, what it is good for (`ggml-small-q5_1.bin` is the recommended
one; `ggml-base.bin` is also what live text uses) and its status: not
installed, downloading with the percent and megabytes so far, checking,
installed (and in use), or comes with Tapes; with the measured speed once a
model has run. Every other `ggml-*.bin` found shows in the list too.

- **Download** fetches the file from whisper.cpp's model page at Hugging Face
  (<https://huggingface.co/ggerganov/whisper.cpp>, always the same pinned
  revision) with the computer's own `curl` (part of macOS, of Windows 10 1803
  and later, and of almost every Linux), checks its size and SHA-256 and only
  then puts it into the `models` folder inside your library folder. Only one
  model downloads at a time (the other Download keys wait), and Tapes refuses
  before it starts when the disk has no room for the file. The status bar
  shows the download too, so it is still visible with Preferences closed.
  **Cancel** stops it and removes what came so far; a download that is
  damaged is removed and says "download damaged, try again". Quitting during
  a download keeps the part already fetched, and the next **Download** goes
  on from there. **Only this and Update (Preferences, About) go online**, and
  only when you press them; nothing about you is sent. Without `curl` the row offers
  **Open download page** instead: download the file in the browser, then add
  it as below.
- **Add a model file…** (or dropping a `.bin` file on the Tapes window, from
  any view) copies a model you already have into the `models` folder. One of
  the official models is checked by its SHA-256 and refused if it differs.
  Another file is taken if it is named `ggml-<name>.bin` and is a whisper.cpp
  model inside; Tapes says it is not checked, not being one of the known
  models. A model already in the folder is never replaced: delete it first.
  Other files dropped on the window are ignored.
- **Delete** (click it twice to confirm) removes a model you put in the
  library's `models` folder. Models that come with the program have no
  Delete.

**Open folder** opens the models folder (making it if needed); files put there
by hand are found too. Tapes also looks in the `models` folder that comes with
the program. The **Quality** drop-down chooses among the models found:
**Quick** (base or tiny), **Balanced** (small or medium) and **Most careful**
(large). A model just installed is used at once. A model file elsewhere can be
given with `tapes --model <file>`.

Which model? Bigger models write better text but take longer. Speeds measured
on the test laptop, an AMD Ryzen 5 7530U held at 2.0 GHz (turbo off, "powersave"
governor), with 6 threads, on continuous speech; "5× real time" means a minute
of speech takes 12 seconds:

| Model | File size | Speed on that laptop | Good for |
| --- | --- | --- | --- |
| `ggml-base.bin` | 148 MB | about 5× real time (4.9× on battery, 5.8× on mains power): 45 minutes of continuous speech in about 9 minutes | slow computers, a first quick pass |
| `ggml-small-q5_1.bin` | 190 MB | about 2–3× real time (2.0× on a 10-second note, 3.3× on a minute, on battery) | **the default choice**: good text at a speed slow laptops manage |
| `ggml-large-v3-turbo-q5_0.bin` | 574 MB | about 0.2× real time on battery: 45 minutes of speech take almost 4 hours | fast computers only |

Pauses cost almost nothing (they are skipped), so sides with long silences go
faster than this. When several models are found, Tapes uses small, then medium,
large-v3-turbo, base, tiny. After the first note, the estimate of the time
left is measured on your own computer.

**The graphics card.** With **Use the graphics card (GPU)** on **Auto** (the
default, in **Preferences → Speech to text**) speech to text and live text run
on the computer's graphics card where there is one: through Vulkan on Windows
and Linux (AMD, Intel and NVIDIA, also the graphics built into the processor)
and Metal on Macs with Apple silicon. Beside the setting Tapes shows what it
uses, for example "GPU: AMD Radeon Graphics (RADV RENOIR) (Vulkan)" or
"Apple M2 (Metal)", or "none found: the processor" on a computer without one
(or without its Vulkan driver), where everything runs on the processor as
before. **Off** keeps it on the processor; set Off before speech to text first
runs and Tapes does not open the graphics driver at all (switching back to
Auto then takes effect when Tapes starts again). A model that does not fit on
the graphics card runs on the processor, with a notice; the other models stay on
the card. If a note fails on the card (the driver reset it, say), the note is
done again on the processor, a notice says so, and the card is left alone until
Tapes starts again. Intel Macs use the processor (whisper.cpp's Metal code is
made for Apple's chips).

On the test laptop's built-in graphics (AMD Radeon of the Ryzen 5 7530U, same
2.0 GHz power-saving mode, on mains power, 2 minutes of speech: `jfk.wav` ten
times) every model was faster on the graphics card and wrote the same text:

| Model | Processor (6 threads) | Graphics card (Vulkan) |
| --- | --- | --- |
| `ggml-base.bin` | 7.3–7.7 s (16× real time) | 3.5–4.0 s (30–35× real time) |
| `ggml-small-q5_1.bin` | 24.8–25.1 s (4.8×) | 6.1–6.3 s (19×) |
| `ggml-large-v3-turbo-q5_0.bin` | 107 s (1.1×) | 16–22 s (5.5–7.5×) |

Compare the two columns, not this table with the one above: this short clip,
said ten times with the language given, goes faster than continuous speech, and
the processor was also busy with other work during these runs, which slows it
more than the card. An 11-second note took 0.5 s on the card and 1.5 s on the processor
(base), and live text took 0.04 of the speech's length instead of about 0.2,
also with a transcription running on the card at the same time. **The first
time** a model runs on the graphics card, the driver prepares its programs for
it: that took 13 s (base, small) to 54 s (large-v3-turbo) once; the driver keeps
them, and later starts load the model in a fraction of a second. Until that
first run shows progress, the Library's text and its **Text** key, the toolbar
and Record's live text say **Preparing the graphics card, once, up to a
minute**; Tapes remembers each model and card it has prepared (in the settings,
`gpu_ready=`), so it says so the first time only.

**Language.** Tapes detects the language of each note, but the small models
guess wrong now and then on short or noisy notes (a Russian note came out in
Polish once in the tests). If your tapes are in one language, set it with the
**Language** drop-down.

**Live text.** While a side records, Record shows a rough draft of what is
said, in short pieces stamped with the tape time. It uses the Quick model
(base), whatever **Quality** is set to, so that model's file has to be in the
models folder for live text (the panel says so when it is not); it runs on two threads at low priority (on the graphics card where speech to text does) and is never saved as a note's text;
when the computer falls behind it skips ahead instead of slowing the
recording. With the language on Auto, once two of the first pieces agree the
draft keeps that language for the following ones (the Language box then says,
say, "Auto · Russian") and only now and then checks afresh, so one odd piece
does not come out in another language. The draft is tidied before it is
shown: a word said over and over by the quick model is cut short with "…", and
characters of scripts the fonts cannot draw (Chinese, Korean, Thai and the
like) are left out instead of showing as boxes. On the test laptop (same
2.0 GHz power-saving mode, on battery) a draft took about 0.1–0.2 of the
speech's length. Switch it off in the Live text panel if the computer is
busy.

### Updating Tapes

**Preferences → About → Update** looks at Tapes' releases on GitHub. When there
is a newer one it downloads it, checks it, puts it in place of the one you have
and offers **Restart Tapes**; when there is none it says so. You can go on
working meanwhile, also recording: the running program is not disturbed, and
the new one is there at the next start even if you do not press Restart. While
something is at work (a recording, a copy, saving, speech to text) Restart
says what, and waits.

- Nothing happens by itself: Tapes never looks for a new version unless you
  press the key, and nothing about you or your tapes is sent.
- The download comes from Tapes' own releases with the computer's `curl`, over
  HTTPS only; its size and SHA-256 have to be the ones GitHub gives for it. It
  is unpacked beside the program, and the new program has to start on your
  computer before any file is replaced. If a step fails, the old files are put
  back, the version you have stays, and **Download page** is offered.
- Your library, settings and speech models are elsewhere and are not touched. A
  newer Tapes keeps a copy of the library's list before it changes it
  ([Where your recordings are](#where-your-recordings-are)).
- **Mac:** Tapes has to be in Applications (not opened from the disk image or
  the Downloads folder). macOS may ask again whether Tapes may use the
  microphone: allow it. If macOS does not let Tapes replace itself, allow Tapes
  under System Settings → Privacy & Security → App Management, or use the
  download page.
- **Windows:** the folder has to be one you may write to (not Program Files).
  The old program is removed the next time Tapes starts.
- **Linux:** the files are replaced where you unpacked or copied them. A Tapes
  built from its source is not updated this way; About says so.

### Opening the program the first time

The packages are not signed with a paid developer certificate, so the systems
warn about them once:

- **macOS:** open the disk image and drag Tapes to Applications. The first
  time, **right-click (or Control-click) Tapes and choose Open**, then Open
  again in the dialog. If macOS only offers to move it to the bin: open System
  Settings → Privacy & Security, scroll down to the message about Tapes and
  click **Open Anyway**. If macOS says Tapes "is damaged", open Terminal and
  run `xattr -dr com.apple.quarantine /Applications/Tapes.app`, then open it
  again. macOS then asks once whether Tapes may use the microphone (that is
  the sound input from the recorder): allow it.
- **Windows:** unpack the ZIP into a folder of its own and start `tapes.exe`.
  If a blue "Windows protected your PC" (SmartScreen) window appears, click
  **More info**, then **Run anyway**.
- **Linux:** unpack the archive anywhere and start `bin/tapes` in it. To get
  Tapes into the application menu, copy its `bin` and `share` folders into
  `~/.local` (in a terminal, inside the unpacked folder:
  `cp -r bin share ~/.local/`); `~/.local/bin` must be on your `PATH`, as it
  is on most systems.

## Known limits

- **Windows and macOS are new.** Every push is built and all the tests run on
  Windows (Visual Studio 2022) and macOS (Apple silicon and Intel) by GitHub
  Actions, headless. But nobody has used Tapes there day to day yet, with a
  real recorder and sound input: expect rough edges.
- The cleaning (hiss, hum, levelling) and the splitting into notes were tuned
  on **synthetic test audio**, not on real L400 tapes. Check the first sides
  in Review and adjust; the untouched original is always kept.
- The speeds above are from one laptop held at a low clock; your computer may
  be faster or slower. Large models need a fast processor.
- Speech to text on the graphics card is new. A failure the driver reports, a
  lost device included, is caught and the note done again on the processor; but
  if the graphics driver itself crashes, Tapes goes down with it: set **Use the
  graphics card** to Off.
  It was tried on one AMD laptop (Linux, Vulkan); Windows, NVIDIA, Intel and
  Apple's Metal are built and tested headless by GitHub Actions only, which has
  no graphics card.
- Speech to text in the packages needs a processor with AVX2 on x86-64 (most PCs
  from 2015 on; some low-cost Celeron/Pentium Silver laptops lack it). Without it
  Tapes says so and everything else works. A copy built from source on such a
  computer has speech to text too.
- The packages are unsigned (see above).
- Whisper sometimes writes things that were not said, especially in noise; the
  speech detector removes most of that, but read transcripts with care.
