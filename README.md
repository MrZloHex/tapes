<div align="center">

<img src="assets/icon/tapes-128.png" width="96" alt="Tapes icon">

# Tapes

**Bring old microcassettes back: record them, clean them, split them into notes and read what was said.**

Made for the Olympus L400 dictaphone · runs fully offline · Linux, macOS and Windows

[![Build](https://github.com/MrZloHex/tapes/actions/workflows/build.yml/badge.svg)](https://github.com/MrZloHex/tapes/actions/workflows/build.yml)
[![Latest release](https://img.shields.io/github/v/release/MrZloHex/tapes?label=release&color=f26b1d)](https://github.com/MrZloHex/tapes/releases/latest)
[![Downloads](https://img.shields.io/github/downloads/MrZloHex/tapes/total?color=f26b1d)](https://github.com/MrZloHex/tapes/releases)
![Platforms](https://img.shields.io/badge/platforms-Linux%20%C2%B7%20macOS%20%C2%B7%20Windows-555)
![Written in C11](https://img.shields.io/badge/C11-SDL3-555)
[![License: MIT](https://img.shields.io/badge/license-MIT-555)](LICENSE)

[**Download**](#download) · [**Screenshots**](#screenshots) · [**User guide**](https://mrzlohex.github.io/tapes/) · [**Build from source**](#building-from-source)

<br>

<img src="docs/readme/review.png" alt="Review: a side split into notes, with the spectrogram, the cleaning rack, the levels and the meters" width="100%">

</div>

<br>

Tapes copies microcassettes from a dictaphone into your computer. It cleans up
the hiss and hum, splits each side into notes and writes down what is said in
them. Then you can search the notes by title, tag or any word that was spoken,
play them, and export them as audio and text files.

> [!NOTE]
> **Everything stays on your computer.** Nothing is uploaded, there is no
> account and no cloud. Speech to text runs on your own processor or graphics
> card with [whisper.cpp](https://github.com/ggml-org/whisper.cpp). Tapes goes
> online only when you press Download for a speech model, or Update.

## What it does

|   |   |
| --- | --- |
| **Record** | Copies a whole side from the recorder's EAR socket. It checks the level live, shows the tape running on a cassette and stops by itself after the end of the tape. |
| **Split** | Finds the pauses and cuts a side into separate notes. You can move, join and drop cuts on a zoomable waveform or spectrogram before anything is saved. |
| **Clean** | A rack of hiss, hum, click, gate, low/high cut, clarity and loudness modules, with before/after meters. The untouched original is always kept. |
| **Speech to text** | Offline transcription in many languages, with a live draft while you record, on the graphics card where there is one (Vulkan, Metal). Models download from Preferences. Click a line of text to hear it. |
| **Library** | Tapes, sides, tags and dates in one place. Search by any spoken word; every note has its measurements (loudness, noise floor, SNR, hum). |
| **Export** | WAV, FLAC, MP3, Opus or M4A, plus the text, or a tape as one document (TXT, Markdown, RTF, SRT). You can also bring in existing sound files. |
| **Dock** *(optional)* | A small ESP32 board presses the recorder's keys over USB, so a whole tape rewinds and copies by itself, both sides with auto reverse. It also writes notes back onto a cassette. |
| **Survives a power cut** | After a crash or a flat battery, the next start keeps the recording that was cut off and brings back unsaved work in Review. |

## Download

Get the newest version from **[Releases](https://github.com/MrZloHex/tapes/releases/latest)**:

| System | File |
| --- | --- |
| **macOS**, Apple silicon (M1 and newer) | `tapes-<version>-macOS-arm64.dmg` |
| **macOS**, Intel | `tapes-<version>-macOS-x86_64.dmg` |
| **Windows** 10/11, 64-bit | `tapes-<version>-Windows-x86_64.zip` |
| **Linux**, x86-64 | `tapes-<version>-Linux-x86_64.tar.gz` |

The packages are not signed, so macOS and Windows warn about them the first
time you open them. [Opening the program the first time](docs/manual.md#opening-the-program-the-first-time)
shows how to get past the warning.

## Screenshots

<table>
  <tr>
    <td width="50%"><img src="docs/readme/library.png" alt="Library"><br><sub><b>Library</b>: tapes, notes, measurements and the transcript</sub></td>
    <td width="50%"><img src="docs/readme/record.png" alt="Record"><br><sub><b>Record</b>: the level, the spectrum and a live text draft</sub></td>
  </tr>
  <tr>
    <td width="50%"><img src="docs/readme/dock.png" alt="Dock"><br><sub><b>Dock</b>: copying a whole tape hands-free</sub></td>
    <td width="50%"><a href="https://mrzlohex.github.io/tapes/"><img src="docs/readme/guide.png" alt="User guide"></a><br><sub><b>User guide</b>: step by step with pictures, in English and Russian</sub></td>
  </tr>
</table>

## How it works

```
 L400 ──EAR──▶ sound input ──▶ Record ──▶ Review ──────────────▶ Library
 (dock presses               (level,      (split into notes,     (search, play,
  the keys)                   live text)   clean, check)          export, text)
                                                 │
                                    whisper.cpp + Silero VAD, on your computer
```

## User guide

<a href="https://mrzlohex.github.io/tapes/"><b>Open the user guide</b></a>: one page with pictures that walks
through connecting the recorder, copying a side, Review, the Library, speech to
text and the dock, in English and Russian, with a dark and a light look. Every
package has it too, as `user-guide.html`, so it opens offline.

## Building from source

You need CMake 3.28+, a C11 and a C++17 compiler, and network access the first
time (CMake downloads whisper.cpp, SDL and the audio codecs, checked against
pinned SHA-256 sums).

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build -j
```

The options, the tests and how the packages are made: [docs/building.md](docs/building.md).

## More

- [Full manual](docs/manual.md): every view, button and key, where the
  recordings are kept, the speech models and their speeds, known limits.
- [Building from source](docs/building.md): options, tests, packages.
- [Licence](LICENSE): MIT. [Third-party notices](THIRD-PARTY-NOTICES.txt): the licences of the libraries,
  the speech models and the typefaces.
