# Third-party code

## SQLite 3.55.0 (amalgamation)

- Files: `sqlite/sqlite3.c`, `sqlite/sqlite3.h` (unmodified)
- Source: https://www.sqlite.org/2026/sqlite-amalgamation-3550000.zip
- SHA3-256 of the zip: d1ae05ff834bde94ce8d795034d3727ea12fae09711b96703539ba580b824214
- Public domain. Built with `-DSQLITE_ENABLE_FTS5`.

## stb_truetype v1.28

- File: `stb/stb_truetype.h` (unmodified); `stb/stb_truetype.c` is ours and only
  holds the implementation (`STB_TRUETYPE_IMPLEMENTATION`), compiled with warnings off.
- Source: https://raw.githubusercontent.com/nothings/stb/9f755b604db3492df2cbeb39bf84b81e3e3932e3/stb_truetype.h
  (commit 9f755b604db3492df2cbeb39bf84b81e3e3932e3)
- SHA-256: 428cfe93520f2aed5e413a220b0db5bba5b17e2ebe5a64e4a8efa9eeeb67ec5f
- Public domain or MIT, at your choice.

## whisper.cpp v1.9.6 (with ggml)

- Not in this tree: CMake `FetchContent` downloads the release tarball at configure
  time and builds the static `whisper` library from it (examples, tests and server
  off; CPU only on Linux and Windows, macOS keeps whisper.cpp's default Metal).
- Source: https://github.com/ggml-org/whisper.cpp/archive/refs/tags/v1.9.6.tar.gz
  (release v1.9.6, published 2026-11-23)
- SHA-256 of the tarball: 7ab15dc88022d2425ad94dcffd8abbf1b6d7018089b4e48d6b40780738e0b445
  (pinned with `URL_HASH`; CMake refuses anything else)
- Without network: `-DTAPES_WHISPER_DIR=/path/to/whisper.cpp-1.9.6` (the unpacked
  tarball) builds from that tree instead.
- MIT licence (`LICENSE` in the tarball, "Copyright (c) 2023-2026 The ggml authors").
- Its compiler warnings are its own; our targets build with `-Wall -Wextra` and
  include its headers as system headers.
- Built without OpenMP (`GGML_OPENMP=OFF`; ggml's own thread pool measured as
  fast) so the program needs no OpenMP runtime. `TAPES_PORTABLE_CPU=ON` (for
  packages) turns `GGML_NATIVE` off and builds for x86-64 with AVX2, FMA, F16C
  and BMI2, or the arm64 baseline.

## Silero VAD v6.2.0, converted to ggml for whisper.cpp

- File: `../assets/models/ggml-silero-v6.2.0.bin` (unmodified, 885,098 bytes), copied
  next to the executables by the build. whisper.cpp uses it to find the speech in a
  note before transcribing, so silence and tape hiss are not turned into text.
- Source: https://huggingface.co/ggml-org/whisper-vad/resolve/9ffd54a1e1ee413ddf265af9913beaf518d1639b/ggml-silero-v6.2.0.bin
  (the file whisper.cpp v1.9.6's `models/download-vad-model.sh` fetches; same
  bytes as `models/for-tests-silero-v6.2.0-ggml.bin` in the whisper.cpp tarball)
- SHA-256: 2aa269b785eeb53a82983a20501ddf7c1d9c48e33ab63a41391ac6c9f7fb6987
- MIT licence: the model card of ggml-org/whisper-vad says `license: mit`; the
  original model is Silero VAD (https://github.com/snakers4/silero-vad), MIT,
  "Copyright (c) 2020-present Silero Team". Text: `../assets/models/LICENSE-silero-vad.txt`.

## SDL 3.4.22

- Not in this tree. With `TAPES_VENDOR_SDL=ON` (the default on Windows and macOS,
  and on Linux when no system SDL 3.2 or newer is found) CMake `FetchContent`
  downloads the release tarball at configure time and builds SDL as a static
  library linked into the program (`SDL_SHARED=OFF`, tests, examples and SDL's
  own install rules off). Otherwise the system's SDL 3 is used.
- Source: https://github.com/libsdl-org/SDL/releases/download/release-3.4.22/SDL3-3.4.22.tar.gz
- SHA-256 of the tarball: 60311d7eb782ba4db8dcf29c01c25e04071973a464a31dd96016dcdbe3ec9427
  (pinned with `URL_HASH`; the same value GitHub lists for the release asset)
- Without network: `-DFETCHCONTENT_SOURCE_DIR_SDL3=/path/to/SDL3-3.4.22` (the
  unpacked tarball).
- zlib licence (`LICENSE.txt` in the tarball, "Copyright (C) 1997-2026 Sam Lantinga").

## libFLAC 1.5.0

- Not in this tree: CMake `FetchContent` downloads the release tarball at configure
  time and builds the static C library `FLAC` from it (no libFLAC++, programs,
  examples, tests, docs or Ogg; its options are set inside a `block()` in
  `../CMakeLists.txt`). It writes and reads FLAC originals (`../src/core/flac.c`).
- Source: https://github.com/xiph/flac/releases/download/1.5.0/flac-1.5.0.tar.xz
  (release 1.5.0, published 2025-02-11), with
  https://downloads.xiph.org/releases/flac/flac-1.5.0.tar.xz as the second URL
- SHA-256 of the tarball: f2c1c76592a82ffff8413ba3c4a1299b6c7ab06c734dee03fd88630485c2b920
  (pinned with `URL_HASH`; both URLs give the same bytes, and it is the value in
  Xiph's `SHA256SUMS.txt` for the release)
- Without network: `-DFETCHCONTENT_SOURCE_DIR_FLAC=/path/to/flac-1.5.0` (the
  unpacked tarball).
- BSD licence for the library (`COPYING.Xiph` in the tarball, "Copyright (C)
  2000-2009 Josh Coalson, Copyright (C) 2011-2025 Xiph.Org Foundation"); the GPL
  in the tarball covers the `flac` programs, which are not built.
- Its compiler warnings are its own (built with `-w`, `/w` on MSVC).

## LAME 3.100 (libmp3lame, the MP3 encoder)

- Not in this tree: CMake `FetchContent` downloads and unpacks the release tarball
  at configure time; the static library `mp3lame` is built from the 19 C files of
  its `libmp3lame/` by a target in `../CMakeLists.txt` (LAME has no CMake build).
  Only the encoder: no `lame` program, no mpglib decoder, no assembler (NASM)
  code, no SSE intrinsics. It writes MP3 originals (`../src/core/mp3.c`).
- `lame/config.h` is ours: LAME's `config.h` for this build, the same on Linux,
  Windows (MSVC and MinGW) and macOS (standard C headers only; `ieee754_float32_t`
  is `float`).
- Source: https://downloads.sourceforge.net/project/lame/lame/3.100/lame-3.100.tar.gz
  (release 3.100, published 2017-10-13), with Debian's copy of the same tarball,
  https://deb.debian.org/debian/pool/main/l/lame/lame_3.100.orig.tar.gz, as the
  second URL
- SHA-256 of the tarball: ddfe36cab873794038ae2c1210557ad34857a4b6bdc515785d1da9e175b1da1e
  (pinned with `URL_HASH`). SourceForge publishes an MD5 only: the download
  matches it (83e260acbe4389b54fe08e0bdbf7cddb); Debian's `lame_3.100-6.dsc`
  lists the SHA-256 above for the same file, and both URLs give the same bytes.
- Without network: `-DFETCHCONTENT_SOURCE_DIR_LAME=/path/to/lame-3.100` (the
  unpacked tarball).
- GNU Library General Public License version 2 (`COPYING` in the tarball). It is
  linked statically: `../THIRD-PARTY-NOTICES.txt` has the licence and says what
  that asks of whoever passes the program on (LAME's source, and the program's
  source or objects so that it can be linked again with a changed LAME).
- Its compiler warnings are its own (built with `-w`, `/w` on MSVC).

## dr_mp3 v0.7.4 (the MP3 decoder)

- Files: `dr_mp3/dr_mp3.h` (unmodified); `dr_mp3/dr_mp3.c` is ours and only holds
  the implementation (`DR_MP3_IMPLEMENTATION`, float output, no stdio), compiled
  with warnings off. It reads MP3 files (`../src/core/mp3.c`), taking off the
  encoder delay and padding the LAME tag gives.
- Source: https://raw.githubusercontent.com/mackron/dr_libs/mp3-0.7.4/dr_mp3.h
  (tag `mp3-0.7.4`, commit aec2dd20667f54acfdb66031217df6d240f56c52)
- SHA-256: f5c8020eeebb79877184432efdd2651f24869f5bb8f379d45450fd0aed1ee915
  (the tag's and the commit's file are the same bytes; dr_libs publishes no
  checksums)
- Public domain (Unlicense) or MIT No Attribution, at your choice; based on
  minimp3 (CC0).

## libopus 1.6.1 and libogg 1.3.6 (Opus files)

- Not in this tree: CMake `FetchContent` downloads both release tarballs at
  configure time. libopus is built with its own CMake as the static library
  `opus`, without programs, tests, DRED/OSCE models or install rules (its options
  are set inside a `block()` in `../CMakeLists.txt`). libogg's two C files are
  built by a target of ours as the static library `ogg`, with its
  `config_types.h` made from its template, so its install and CPack rules do not
  come along. Our own Ogg Opus writer and reader (`../src/core/oggopus.c`) use
  them; libopusenc and libopusfile are not used.
- libopus source: https://downloads.xiph.org/releases/opus/opus-1.6.1.tar.gz
  (release 1.6.1, published 2026-01-15; Xiph's server only, the GitHub project
  has no release files for it)
- SHA-256: 6ffcb593207be92584df15b32466ed64bbec99109f007c82205f0194572411a1
  (pinned with `URL_HASH`; the value in Xiph's `SHA256SUMS.txt` for the release)
- libogg source: https://github.com/xiph/ogg/releases/download/v1.3.6/libogg-1.3.6.tar.xz
  (release 1.3.6, published 2025-06-16), with
  https://downloads.xiph.org/releases/ogg/libogg-1.3.6.tar.xz as the second URL
- SHA-256: 5c8253428e181840cd20d41f3ca16557a9cc04bad4a3d04cce84808677fa1061
  (pinned; both URLs give the same bytes, and it is the value in Xiph's
  `SHA256SUMS.txt`)
- Without network: `-DFETCHCONTENT_SOURCE_DIR_OPUS=/path/to/opus-1.6.1` and
  `-DFETCHCONTENT_SOURCE_DIR_OGG=/path/to/libogg-1.3.6` (the unpacked tarballs).
- BSD licences (`COPYING` in each tarball; Opus also names its royalty-free
  patent licences there).
- Their compiler warnings are their own (built with `-w`, `/w` on MSVC).

## Fraunhofer FDK AAC 2.0.3 (M4A: the AAC encoder and decoder)

- Not in this tree: CMake `FetchContent` downloads and unpacks the release tarball
  at configure time; the static C++ library `fdk-aac` is built from its
  `lib*/src/*.cpp` files (the list in its `Makefile.am`; the `arm/` and `mips/`
  files below them are included by those) by a target in `../CMakeLists.txt`,
  with its own flags (`-fno-exceptions -fno-rtti`). Its `CMakeLists.txt` (install
  and CPack rules) and its programs are not used. `../src/core/m4a.c` uses it to
  write and read AAC-LC (mono, constant bitrate) in M4A files.
- Only with `-DTAPES_WITH_AAC=ON` (the default). With `OFF` nothing is
  downloaded or built for it, the program has no M4A format, a saved choice of
  M4A loads as WAV, and an M4A original gives "cannot read this format in this
  build".
- Source: https://downloads.sourceforge.net/project/opencore-amr/fdk-aac/fdk-aac-2.0.3.tar.gz
  (release 2.0.3, the last 2.x release; the official release files are on the
  opencore-amr project's SourceForge page)
- SHA-256 of the tarball: 829b6b89eef382409cda6857fd82af84fabb63417b08ede9ea7a553f811cb79e
  (pinned with `URL_HASH`). SourceForge lists an MD5 and a SHA-1 for the file:
  the download matches both (f43e593991caefdce509ad837d3301bd,
  29f5485a6ec718335243440600ff78418cd4765b). The tarball's sources are the same
  files as the GitHub tag `v2.0.3` (commit 716f4394641d53f0d79c9ddac3fa93b03a49f278),
  whose archive is byte for byte Debian's `fdk-aac_2.0.3.orig.tar.gz`; the
  release adds only the generated autotools files.
- Why not 3.0.0: it adds a separately licensed xHE-AAC encoder library that its
  CMake build always builds, and its codec sources differ from 2.0.3 only in
  details that do not matter here (AAC-LC, mono, 8 to 96 kHz).
- Without network: `-DFETCHCONTENT_SOURCE_DIR_FDKAAC=/path/to/fdk-aac-2.0.3` (the
  unpacked tarball).
- Its own licence (`NOTICE` in the tarball, "Software License for The Fraunhofer
  FDK AAC Codec Library for Android"): copyright permission with conditions, and
  **no patent licence** (AAC is patented; the licence allows use only for
  purposes covered by appropriate patent licences). Passing the program on in
  binary form requires the licence text in its documentation and the library's
  complete source offered free of charge; no copyright licence fees may be
  charged for the library. `../THIRD-PARTY-NOTICES.txt` has the full text and
  these points in plain words.
- Its compiler warnings are its own (built with `-w`, `/w` on MSVC).

## The MP4 (M4A) file code is our own

`../src/core/m4a.c` writes and reads the MP4 boxes itself (about 1,100 lines with
the AAC calls); no MP4 library is vendored. The small single-file muxers looked at
did not fit: minimp4 (CC0) writes a fixed `mp42`/`isom` file type (not `M4A `)
and no edit list, and its demuxer has a run of reported memory-safety bugs
(fuzzer crashes, heap and stack overflows). The writer makes the usual layout:
`ftyp` (`M4A `), `mdat`, then `moov` with one sound track (`mp4a` with its
`esds`), an edit list and the `iTunSMPB` tag for the encoder delay and the
exact length. The reader takes only what it needs from a file, checks every
size and offset against the file, and is tested with cut, damaged and
randomly corrupted files under AddressSanitizer and UBSan.

## Licence texts in the packages

`../THIRD-PARTY-NOTICES.txt` collects the licence texts of everything above,
plus the Whisper model weights (MIT, "Copyright (c) 2022 OpenAI", from
https://github.com/openai/whisper/blob/main/LICENSE) and the typefaces built
into the program (SIL Open Font License 1.1; each family's licence file is in
`../assets/fonts/OFL-*.txt`). Every package includes it.
