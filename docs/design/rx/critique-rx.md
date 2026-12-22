# Tapes — "workstation" direction (RX-like), mockups only

The user asked for "a pro app with many different thingys", like iZotope RX. This set is dense
and technical. Every new instrument shows something Tapes measures or can work out locally from
the audio it already has, the dock it already talks to, or speech to text it already runs.
Nothing is decoration and nothing uses the network.

## Files

All files are in `/tmp/claude-1000/s/405305917340/scratchpad/redesign-rx/`.

- 1600×1000: `library-1600.png`, `review-1600.png`, `record-1600.png`, `dock-1600.png`
- 800×940, tabs: `review-800.png` (Clean tab), `review-800-split.png` (Split tab, extra),
  `record-800.png` (Deck tab)
- Sources: `src/*.html`, `rx.css` and `rx.js`. `build.py` adds the toolbar and status bar,
  `mk-review-800.py` and `mk-record-800.py` build the narrow pages from the wide ones, and
  `shot.sh NAME W H` renders a page.

**About the pictures.** The graphs are not hand-drawn. `rx.js` builds one deterministic model
for each side: speech envelope, pitch, tape hiss with a microcassette band limit, 50 Hz hum with
harmonics, and clicks. Every graph on a page is drawn from that one model, so they agree with
each other. The filter graphs are real RBJ biquad responses with the app's own settings: two HP
or LP sections for 24 dB/oct, notches at Q 30, and a bell at 3 kHz. The hiss and speech levels
in Split's legend are measured from the model the way `split_measure` would measure them.

**Style.** Graphite panels with 26 px title strips and 1 px separators. Text is 12 px Barlow
Semi Condensed. Numbers use JetBrains Mono, which is already in `assets/fonts`. Share Tech Mono
is kept only for the LCDs. The spectrogram uses an inferno-like colour map that ends in Tapes'
orange. The playhead is blue, hiss lines are cyan, hum lines are yellow, and orange marks state
and the main action. Text is at least 11 px; only axis numbers are 9.5–10.5 px.

---

## 1. New elements, the data behind each, and the cost

Cost means work in the C/SDL code:
- **cheap**: the data is already there, or one pass over samples Tapes already holds; drawing
  is simple.
- **medium**: needs a new measurement or for a module to keep something it already computes.
- **expensive**: needs new DSP, caching or threading.

### Review

| New element | Data behind it | Cost |
|---|---|---|
| **Spectrogram under the waveform** (main view), with a log Hz axis (50–20k), a dB scale for the waveform, and the time ruler | STFT of the side's samples (already in memory for Review). Draw the waveform from `peaks_minmax`. The STFT is computed once per side and per zoom, cached as tiles, and redrawn when the cleaned copy changes | **expensive**: FFT tiles, a cache, a background thread, a colour map, zoom/scroll |
| WAVE / SPECTRUM / BOTH switch in the panel strip | display setting only | cheap once the spectrogram exists |
| **Overview strip** above the view, showing the whole side with notes coloured and the zoom window boxed | `peaks_minmax` over the whole side and the split result | cheap |
| **Note lane** with named chips over their time span, and orange cut handles at the cuts | the split result and the user's cuts (exist today) | cheap |
| The chosen note shaded with blue edges, and dashed cut lines through the view | the chosen note and the cuts (exist today) | cheap |
| Readout in the tool row: "note 2 01:21.4 – 02:49.0 · 01:27.6" | the chosen note's start, end and length | cheap |
| Playhead time tag on the ruler | playback position | cheap |
| Notes table: **Peak** and **LUFS** columns | `dsp_level` per note; loudness from a BS.1770 K-weighted mean (two biquads plus a mean square) | cheap (LUFS is medium: new but small) |
| **"Note 2 · measured" tiles**: start, end, length, speech %, peak, RMS, floor, SNR, pauses > 0.5 s, longest pause, clicks, clipped | split levels (20 ms frames, already computed), `dsp_level`, `dsp_noise_floor_db`, and a dry run of the click detector (count only) | cheap; clicks are medium (needs a count-only run of `dsp_click_remove`) |
| **Split: level histogram** of the side's 20 ms frames, with hiss (grey), pause threshold (orange) and speech (white) markers. A fixed 3-column legend below it, so readings can't collide | `split_levels_*` frames, `split_measure`, `split_threshold_db` (all exist) | cheap |
| Split footer: "shortest note 00:28" | the split result | cheap |
| **Spectrum analyser** at the playhead: original (grey) and cleaned (orange) curves, a dashed cyan hiss-floor profile, yellow lines at the 50 Hz hum and its harmonics, and the speech band 300–3400 Hz shaded | One 4096-point FFT of the original and the cleaned copy around the playhead. The hiss profile is the mean spectrum of the quietest 10 % of frames | medium (a small FFT, done when the playhead moves) |
| "Hum found: 50 Hz and 4 harmonics, up to 28 dB over the hiss" | `dsp_hum_detect` (exists) plus the analyser's levels | cheap |
| **Clean as a module rack.** Each of the 8 tools is one row: light, name, a short note on what it is, knob, value, and a small graph | the existing Clean settings | cheap (layout) |
| HISS graph: the hiss profile and the profile after reduction | the hiss profile above, minus the gate floor `dsp_hiss_reduce` uses for its strength | medium |
| HUM graph: the response of the 5 notches (Q 30, mixed by strength), and "50 Hz found" | the biquad maths (exists in `dsp_biquad_notch`), `dsp_hum_detect` | cheap |
| CLICKS graph: tick marks where clicks are found on the side, and "8 found on the side" | a count-only run of the click detector, keeping the positions | medium |
| GATE graph: the frame-level histogram with the opening threshold | split levels plus the gate threshold (hiss + a few dB, as `dsp_gate` computes it) | cheap |
| LOW CUT, HIGH CUT, CLARITY graphs: frequency response | RBJ biquad maths with the knob value | cheap |
| VOLUME graph: the gain the volume tool applies over the side | `dsp_level_out_to` would need to hand back its gain curve | medium |
| Strip readouts: "2 of 8 on", "cleaned copy made in 1.8 s" | the settings, and a timer around the cleaning | cheap |
| **METERS panel**: vertical PK and RMS bars with peak hold, and tiles for peak, RMS, LUFS-S, LUFS-I of the side, floor, SNR, clipped samples, DC offset, rate | Playback block levels (`dsp_level`). LUFS-S is a 3 s K-weighted window. LUFS-I runs over the side. Floor is `dsp_noise_floor_db`. DC offset is the sample mean | medium (the LUFS meter is new; the rest is cheap) |
| Save bar: "about 28 MB as WAV" | length × rate × bytes for the chosen format | cheap |
| Status bar: "cleaned copy ready · made in 1.8 s" | the same timer | cheap |

### Library

| New element | Data behind it | Cost |
|---|---|---|
| **Tape maps** under each tape in the browser: two thin lanes A/B showing where the notes sit | note positions on their sides (exist; the lanes in the middle already use them) | cheap |
| **"In the library"** readouts: notes and total time, notes with text and word count, languages, cleaned copies, size on disk | the library DB plus file sizes | cheap |
| A disk gauge under the library folder | `statvfs` (the free space is already shown) | cheap |
| Note lanes show a level envelope in each clip | `peaks_*` of each note's file | cheap |
| **Note overview panel**: spectrogram and waveform of the chosen note, transcript line markers (1 · 00:00, 2 · 00:30 …) over their times, playhead, Hz axis, ruler, and WAVE / SPECTRUM / BOTH | the note's file and its transcript lines (the times exist) | **expensive** (the same spectrogram engine as Review; cheap once that exists) |
| Notes table: **Words**, **LUFS**, **Floor** columns | word count of the text; loudness and floor measured at save and stored with the note | medium (store at save; old notes need one pass) |
| Text panel: words per line, the detected language with its confidence, and **unsure words** underlined | whisper gives token and language probabilities; Tapes keeps neither today | medium |
| Inspector **"Measured"** grid: length, rate, original and cleaned file sizes, peak, RMS, loudness, floor, SNR, hum (found, left or removed), clicks, the Clean preset and how many tools are on | file headers and sizes, the measurements stored at save, and the Clean settings used | cheap to medium (store at save) |
| Inspector text extras: pace (words/min) and speech % of the note | word count ÷ length; speech frames from split levels | cheap |
| Inspector tape position: starts at, ends at, side length, used, metres of tape, and a bar | note offsets, cassette length and speed (exist); metres = seconds × 2.4 or 1.2 cm/s | cheap |
| Player: **OUT and LUFS bars** with numbers | playback levels (this replaces the full-height OUT column) | cheap (LUFS is medium) |

### Record (shown while recording, at 12:47)

| New element | Data behind it | Cost |
|---|---|---|
| On the recorder: one side length, tape length, tape passed (m and %) | cassette, speed and elapsed time | cheap |
| Options: the silence count for "Stop at the end" ("1.2 / 30 s", with a bar) | the stop-at-end detector's current silence run (exists internally) | cheap |
| **Recording file panel**: file name, format, bytes written, data rate, when the length was last saved, lost buffers, disk free, room left | the recorder: the path, the bytes, the 30 s header rewrite, and `dropped` in `recorder.h` | cheap |
| Deck: start and estimated end time; "input → disk 21 ms" | wall clock plus remaining time; the audio buffer size ÷ rate | cheap |
| Side so far: a **level envelope of everything recorded**, plus "▼" marks where a pause ≥ the split pause has happened so far | peaks kept while recording; `split_levels_feed` can run as the audio arrives | cheap / medium |
| Input: the **level history** for the last 60 s drawn as peak and RMS areas, with the limit and hiss lines and a dB axis (this replaces the flat scope) | block levels kept in a ring buffer | cheap |
| Input: **live spectrum** with hum lines, hiss floor and speech band | a 2048-point FFT of the newest input block, 10–20 times a second | medium |
| Status line "GOOD LEVEL · speech peaks around −9 dB" (alongside the existing NO SOUND, too quiet, clipping and other messages), with hum and DC notes | the existing level checks, `dsp_hum_detect` over the last 30 s, and the sample mean | cheap |
| PEAK / RMS bar meters with scale and hold | block levels (the meter exists) | cheap |
| **Diagnostics tiles**: Peak, Average, Clip (all three exist) plus LUFS-S, Floor, SNR, Hum, DC offset, Silence (and Lost buffers at 800 px) | the measurements listed above | cheap (LUFS is medium) |
| Live text: model, how far behind, speed × real time, word count, and the draft lines with times | `live.c` knows its model, its queue and the time each piece took | cheap |

### Dock (shown during a Copy whole tape, at 11:24)

| New element | Data behind it | Cost |
|---|---|---|
| "last key sent 11:26 ago", "Connected · for 41 min" | timestamps of the dock thread's commands and of the connection | cheap |
| **Link**: reply time now / average / max with a 2-minute sparkline; keepalive (PING every 1.5 s, last answer); commands sent / done / failed; level polls and how many went unanswered | time each `exchange()` round trip in `dock.c`. `keepalive_ms` exists, as do `issued_seq`, `done_seq` and `failed_seq` in `dock_status`. Count LEVEL? replies | cheap |
| Input at the dock: a **2-minute level history** under the meter, with peak and floor | `level_db` (LEVEL? four times a second) kept in a ring buffer | cheap |
| Copy whole tape: the cassette drawing, a side lane growing as it records, and tiles (copying, left, rewound, silence count, written) | `copy_tape` state and times, the recorder's bytes, the silence detector | cheap |
| The progress bar and **one** status line ("Playing side A · 11:24 of about 30:00 · ends after 30 s of silence"), **not a steps list** | `ct_state` plus elapsed time | cheap |
| On the recorder: side length, full-rewind time for this cassette, whether side B follows | cassette, speed and auto reverse settings; the Auto rewind value | cheap |
| **Dock log**: time, → command, ← reply, reply ms; Tapes events (found the dock, copy started, recording started, REC not sent until pressed again); PING and LEVEL? folded into one counted line each | the dock thread's commands and replies (log them into a ring buffer) | cheap |
| **Level · dock and recording**: the dock's LEVEL? and the recorded peak over the last 2 min on one graph, plus "dock reads 3.2 dB lower" | the two ring buffers above; the offset is the mean difference while both have speech | cheap |

### Toolbar and status bar
- The toolbar loses the OUT meter (see L1) and keeps the LCD, transport, views, status, gear and ?.
- The status bar shows a bit more of what is going on: bytes written while recording, the
  playing note, and the cleaned copy's time.

**Expensive overall:** the spectrogram view (Review main view and Library note overview), with
STFT tiles, a cache, threading and zoom. **Medium:** the analyser FFT (Review at the playhead,
Record live), the LUFS meter (one K-weighting filter, then shared everywhere), keeping the gain
curve and click positions from the Clean tools, keeping whisper's probabilities, and storing
measurements at save time. **Everything else is cheap:** data that already exists plus simple
drawing.

---

## 2. Every existing control is still there. What moved (layout changes, need the user's OK)

- **L1.** The full-height OUT meter column is gone. Review now has a **METERS** panel under the
  Clean rack, and the Library player has OUT / LUFS bars. In narrow Review there is an OUT strip
  above the save bar. Record and Dock keep their own input meters as today.
- **L2.** Review is rearranged:
  - The editor is on top, with the WAVE / SPECTRUM / BOTH switch, the overview and the note lane.
  - Under it, Notes | Split | **Spectrum**.
  - **Clean becomes a full-height rack on the right**, with Meters under it.
  - The tool row is unchanged: all 14 keys, the zoom readout, jog wheel, SPEED, VOLUME, ORIGINAL / CLEANED.
- **L3.** In the Clean rack each tool's light sits at the start of its row, before the name.
  Clicking the light or the name still switches the tool. Custom is the fourth, non-clickable
  segment of the presets. HALF / RIGHT / DOUBLE, fine speed and 50 / 60 HZ are in one row under
  the modules. "Hiss between the words" with its before / after meters is at the bottom of the rack.
- **L4.** Split's hiss / pause / speech readings move into a legend under the histogram.
- **L5.** In narrow Review the tabs are **Notes · Split · Clean · Spectrum** (Spectrum is new).
  The Clean tab shows the rack as two columns of four modules. "Keep all / Drop all" and
  "Starting values ✓" sit at the right of the tab strip for the tab shown. The tool row wraps
  into two lines.
- **L6.** Library gains a **Note** overview panel between All notes and Notes. The Text panel
  keeps its place under Notes.
- **L7.** Record gains a **Recording file** panel under Options. The Input panel puts the level
  history and the live spectrum side by side, with the meters and diagnostics under them.
- **L8.** Dock is three rows:
  1. **Dock**: the keys in its strip as today (small icon keys REVIEW / PLAY / STOP / REC, lit
     name, Search), with Status, Link and Input at the dock under them.
  2. **Copy whole tape** and **On the recorder**.
  3. Two new panels: **Dock log**, and **Level · dock and recording**.
- **L9.** The narrow toolbar shows the logo mark only, and the toolbar status moves to the status
  bar (as in the first set).

No control was renamed. All case is as today: the recorder keys in capitals (REVIEW, PLAY,
STOP, REC); the knob names HISS … VOLUME, PAUSE, QUIET BELOW, SHORTEST; and keys such as
SAVE 3 NOTES and STOP (S).

The views show other states than the screenshots, and those states show existing labels:
- Record is mid-recording, so **STOP (S)** takes Record (R)'s place, as in the app.
- Dock is mid-copy, so the copy key reads **CANCEL COPY**. The input reads "good level".
- Review shows a 3-note side.

## 3. New controls (also need OK)

Only two. Everything else is a readout.
- **WAVE / SPECTRUM / BOTH**, in Review's editor strip and the Library note panel.
- The **Spectrum** tab in narrow Review.

There is no steps list anywhere (Copy whole tape has one bar and one line). Nothing is behind a
menu or expander, and every Split and Clean knob is always shown.
