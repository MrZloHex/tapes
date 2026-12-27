# Tapes: where the software is going

Decisions from the design discussion of 2026-12-21, after the first real use.
Each round is tried in real use before the next one starts.

## Words

The recorder's button names belong to the recorder only, written in capitals as
printed on it: PLAY, STOP, REC, REVIEW.

A rename of the views to **Copy** and **Edit** (and Listen to **Monitor**) was
tried and undone: the names stay **Record**, **Review** and **Listen**. Only the
capitals rule for the recorder's buttons stays.

Writing back onto a tape (later) will be called **Copy to tape**.

Instructions read: "Record → Start, then press PLAY on the recorder."

## Round 1 (in progress)

- **Record**: the tape is chosen on purpose (a new tape by default, a warning when
  the side already has audio); no log, no Steps panel (tried, removed: warnings
  go to Input level and the status bar); no R/M buttons, no file box, no import.
- **Review**: Clean presets Off / Light / Strong, and one "Fewer ↔ More notes"
  slider for Split, both above the single knobs, which are always visible; a
  knob moved by hand shows Custom; the splitter stops cutting continuous speech
  at short dips.
- **Library**: the chosen note's text, click a line to hear it, at every window size.
- **Dock panel** in Record (done, not yet tried on the hardware): the connection,
  STOP / PLAY / REC / REVIEW, what the dock pressed, the switches to check, and
  *Copy whole tape*; the dock stops the recorder when Tapes goes away.

## Round 2

- **Projects.** A side is the project: its original audio plus every decision
  (cuts, clean settings, names, keep or drop). It is a *draft* or *saved*, is
  saved as you go and can be opened in Review again at any time. Any number of
  drafts can wait (no single "pending" side). Edits are discrete steps, so a
  saved history can be added later without a redesign.
- **Notes go to the Library at once**, marked "not checked": Record ends → split,
  cleaned, turned into text automatically. Review is optional.
- **Notes are outputs.** Each knows what it was made from; when the project
  changes it is marked out of date (audio, cleaned copy, text) and made again.
  A note keeps its id, title and tags when its cut moves.
- **File-tapes.** An imported file is a tape of kind "file": one side, any
  length, no tape speed; tape-only controls (cassette, speed fix, side B lane)
  are hidden for it. A visible **Open file…** in the Library.
- **Text export**: a tape or the chosen notes as one document with titles and
  timestamps: txt, md, srt, rtf (or docx).
- **Proposed titles** from the first words of the text, shown greyed until taken.

## Round 3: the copy procedure and the dock

- **Copy procedure** as a state machine outside the interface: rewind → PLAY +
  capture → end (30 s of silence) → STOP → draft. It does not know what hardware
  is there; the **hands** do the recorder steps:
  - *you*, prompted on screen (Scarlett, or a dock without its remote), or
  - *the dock*, over its serial port (STOP / PLAY / REC / REVIEW).
- **Auto reverse**: one run copies side A and side B; the software finds where
  the tape turned and splits the capture into the two sides.
- The dock is blind: it knows what it pressed, not what the tape does. The audio
  is the sensor (e.g. the end of a rewind).
- **Dock panel**: later extended with the recorder settings the remote cannot set
  (side switch on REMOTE, speed, auto reverse) as a checklist remembered per
  tape. The first version is in Round 1.
- **Safety**: the software never presses REC by itself; REC by hand asks every
  time. The firmware goes to STOP when the computer goes away.
- **Copy button on the dock**: starts *Copy whole tape* in the app (running in
  the background); the OLED shows tape, side and time. Audio is never stored on
  the ESP32.

## Later

- **Tape header**: a short, slow, repeated data burst (FSK) written on blank tape
  at the start (or end) of a side through the DAC: the tape's ID, and known tones
  that give the exact playback speed. This is what *Copy to tape* is first for.
  First version written (2026-12-27), not yet tried on the hardware: Copy to tape
  in the Dock view, the header format in docs/manual.md, read back in Review.
- **Speed from mains hum** (50 Hz heard at 100 or 25 Hz), where there is hum.
- **Space**: originals stored as FLAC (still editable); "freeze" a tape to drop
  its original (no more editing, said plainly).
- **Open archive**: the library mirrored as a plain folder of audio, txt and json.
- **Tape numbers** (T07) on a small printed sticker and on the dock's OLED.
- **Telling speakers apart**, only if a local model does it well enough.

Everything stays on the computer. No model that cannot run locally is used.

## Hardware notes

- Recorder power: the L400 has no on/off switch and no DC input. Option: dummy
  AAA cells fed and switched by the dock (constant voltage, and an on/off switch).
  Meanwhile: USB-C lithium AAA cells (steady 1.5 V, but they stop abruptly).
- Remote: PC817 optocouplers being tried in place of the TLP222A-2.
