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

## Licence texts in the packages

`../THIRD-PARTY-NOTICES.txt` collects the licence texts of everything above,
plus the Whisper model weights (MIT, "Copyright (c) 2022 OpenAI", from
https://github.com/openai/whisper/blob/main/LICENSE) and the typefaces built
into the program (SIL Open Font License 1.1; each family's licence file is in
`../assets/fonts/OFL-*.txt`). Every package includes it.
