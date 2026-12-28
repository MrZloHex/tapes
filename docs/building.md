# Building Tapes from source
You need CMake 3.28 or newer, a C11 compiler and a C++17 compiler (for
whisper.cpp), and network access at the first configure: CMake downloads
whisper.cpp 1.9.6, libFLAC 1.5.0, LAME 3.100 (its MP3 encoder library only),
libopus 1.6.1, libogg 1.3.6, Fraunhofer FDK AAC 2.0.3 (for M4A; see
`TAPES_WITH_AAC` below) and, where needed, SDL 3.4.22 from their releases
(GitHub, Xiph and SourceForge) and checks them against pinned SHA-256 sums (see
`third_party/README.md`). MP3 files are read with dr_mp3, which is in
`third_party/`; the MP4 (M4A) file code is Tapes' own.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build -j
```

- **Linux:** install SDL 3.2 or newer with its development files (for example
  `libsdl3-dev`), or configure with `-DTAPES_VENDOR_SDL=ON` to build SDL from
  its release (then the X11/Wayland/ALSA/PulseAudio development packages are
  needed, as for any SDL build).
- **Windows:** Visual Studio 2022 (Desktop development with C++) and its
  "x64 Native Tools" prompt, or MinGW-w64 (for example from MSYS2). SDL is
  built from its release and linked in.
- **macOS:** Xcode command line tools (`xcode-select --install`) and CMake.
  `cmake --build build` makes `build/Tapes.app`. The app is for macOS 11 or
  newer (`CMAKE_OSX_DEPLOYMENT_TARGET`).

**Speech to text on the graphics card** (`TAPES_GPU`, see below) needs more to
build on Windows and Linux, nothing more to run:

- **Windows and Linux (Vulkan):** the Vulkan headers, `glslc` (the shader
  compiler) and SPIRV-Headers. The [LunarG Vulkan SDK](https://vulkan.lunarg.com/sdk/home)
  has all three (set `VULKAN_SDK`, or on Linux `source <sdk>/setup-env.sh`);
  the workflow uses 1.4.357.0. Distribution packages work where they are new
  enough: headers 1.3.272 or newer (for example `vulkan-headers`, `shaderc` and
  `spirv-headers` on Arch or Gentoo; Ubuntu 22.04's 1.3.204 are too old for
  whisper.cpp's Vulkan code). Without them, or with older headers, the first
  configure says so and builds for the CPU only; `-DTAPES_GPU=ON` then stops
  with the reason.
- **macOS (Metal):** nothing: Xcode has it. The shaders are compiled into the
  program, so the app needs no `.metal` file beside it.

Useful options:

| Option | Meaning |
| --- | --- |
| `TAPES_VENDOR_SDL=ON/OFF` | Build SDL from the pinned release and link it statically (default on Windows and macOS, and on Linux when no system SDL 3.2+ is found). |
| `TAPES_GPU=ON/OFF` | Speech to text on the graphics card: Vulkan on Windows and Linux (AMD, Intel and NVIDIA), Metal on Apple silicon. On by default where it can be built (Windows and Linux with the Vulkan SDK found, Macs with Apple silicon); off on Intel Macs, which stay on the CPU (ggml's Metal code is made for Apple's GPUs; whisper.cpp and llama.cpp build their Intel Mac releases without it). `OFF` builds for the CPU only. |
| `TAPES_PORTABLE_CPU=ON` | Build whisper.cpp for a baseline processor (x86-64 with AVX2/FMA/F16C, most PCs from 2015 on) instead of the build machine's. Use it for packages. |
| `TAPES_STATIC_RUNTIME=ON` | Link the compiler runtime (libstdc++/libgcc, MinGW's winpthread, MSVC's C runtime) into the program. On by default. |
| `TAPES_WHISPER_DIR=<dir>` | Build whisper.cpp from an unpacked release instead of downloading it. |
| `TAPES_WITH_AAC=ON/OFF` | M4A with the Fraunhofer FDK AAC library (on by default). Its licence grants no patent licence and sets conditions for passing the program on (see `THIRD-PARTY-NOTICES.txt`). With `OFF` the library is not downloaded or built: Save options has no M4A, a saved choice of M4A becomes WAV, and an M4A original says "cannot read this format in this build". |
| `TAPES_SANITIZE=address,undefined` | Sanitizers for this project's own code (gcc/clang). |
| `TAPES_TEST_MODEL=<ggml file>` | Run the tests that need a real speech model (see below). |
| `TAPES_BUNDLE_MODEL=<ggml file>[;<ggml file>…]` | Put these speech models into the package (one for each Quality you want to offer). |

The program does **not link the Vulkan loader** (`vulkan-1.dll`,
`libvulkan.so.1`): it would not start on a computer without one (a virtual
machine, a server, Linux without Vulkan installed). whisper.cpp's Vulkan code
takes nearly every Vulkan function through `vkGetInstanceProcAddr`; the build
renames that one and the three it calls directly to Tapes' own
(`src/speech/vkload.c`, the list is `TAPES_VK_DIRECT` in `CMakeLists.txt`),
which open the system's loader when speech to text first runs (on Windows only
from System32). Without a loader, without a driver, or without a GPU device,
whisper runs on the CPU. With the setting Off from the start the loader is never
opened. This keeps the one self-contained program; ggml's own way,
`GGML_BACKEND_DL`, would need whisper.cpp and every backend as shared libraries
beside it. A whisper.cpp update that calls another Vulkan function directly
fails to link (an undefined `vk...`): add it to that list and to `vkload.c`.
On Linux `readelf -d build/tapes | grep NEEDED` shows no `libvulkan`.

ggml's Vulkan code reports a lost device (a driver reset) by throwing a C++
exception from inside whisper.cpp, which only catches it while reading a
model. `src/speech/guard.cpp`, the one C++ file of Tapes' own (built with
exceptions, `/EHsc` on MSVC), wraps the whisper.cpp calls that can throw, so
the note is done again on the CPU instead of the program ending.

whisper.cpp is built without OpenMP: on the test laptop its own thread pool
was at least as fast (base model, 6 threads, 60.8 s of speech: 10.8–10.9 s
with OpenMP, 10.5 s without, alternating runs at 2.0 GHz, turbo off, power
saving, on mains power; same text), and the program then needs no `libgomp`,
`vcomp140.dll` or `libomp`.

## Tests

`ctest --test-dir build` runs the tests of the audio code, the library
database, the transcription queue, live text and the user interface (driven
headless with SDL's dummy video and audio drivers). Two tests need a real
whisper model; they report **Skipped** without one, and the live text test
then leaves out its part with a model. To run them:

```sh
cmake -B build -DTAPES_TEST_MODEL=/path/to/ggml-base.bin
ctest --test-dir build
# or for one run: TAPES_TEST_MODEL=/path/to/ggml-base.bin ctest --test-dir build
```

The base model is enough; the tests check the words of whisper.cpp's own
`jfk.wav` sample, timings, cancelling, the speech to text flow of the Library
and Review views and the live text draft with its speed.

The graphics card: `gpu` transcribes `jfk.wav` with the setting Auto (on the GPU
when one is found, else the CPU) and Off (the CPU, the same words);
`gpu_none` runs as if there were no graphics driver (`TAPES_NO_GPU=1`: the
Vulkan loader is never opened, everything on the CPU); `gpu_off_first` has the
setting Off before speech first runs (the loader stays closed);
`gpu_run_throws` and `gpu_run_fails` make a run on the GPU throw (from inside
whisper.cpp, as a lost device does) or fail (done again on the CPU, the
segments so far dropped, the GPU then left alone); `gpu_load_throws` and
`gpu_load_fails` do the same to a model load (a failed load puts only that
model on the CPU). They print what they ran on
and its real-time factor. `gpu_notice` checks the "Preparing the graphics
card" notice of a model's first run on a card, without a GPU or a model. `TAPES_NO_GPU=1` works for the programs too, and
`tapes-cli transcribe ... --cpu` runs on the processor; its last line says
which device it used.

## Packages

```sh
cmake -S . -B build-pkg -DCMAKE_BUILD_TYPE=Release -DTAPES_PORTABLE_CPU=ON \
      -DTAPES_VENDOR_SDL=ON [-DTAPES_BUNDLE_MODEL=/path/to/ggml-small-q5_1.bin]
cmake --build build-pkg -j
cd build-pkg && cpack
```

This makes `tapes-<version>-Linux-<arch>.tar.gz`, `tapes-<version>-Windows-<arch>.zip`
or `tapes-<version>-macOS-<arch>.dmg`. Every package has the program,
`tapes-cli` (command line tools: `tapes-cli transcribe <model> <file.wav>` and
others), the speech detector, a `models` folder (with the bundled model, if any),
the README, the user guide (`user-guide.html`) and `THIRD-PARTY-NOTICES.txt` with the licences of SDL, SQLite,
stb_truetype, whisper.cpp/ggml, libFLAC, LAME (LGPL; see the notices for what
that asks of a program linked with it), libopus, libogg, dr_mp3, Fraunhofer FDK
AAC (its own licence, with no patent licence; see the notices), the Whisper
model weights, Silero VAD and the typefaces (Inter, JetBrains Mono, DM Sans,
DM Mono, Barlow Semi Condensed, Share Tech Mono, IBM Plex Sans and Mono, Jost;
SIL Open Font License).

With `TAPES_VENDOR_SDL=ON` and the static runtime, the Linux programs need
only the system's C library (glibc), and of the version they were built
against or newer: build Linux packages on an old distribution (the workflow
uses Ubuntu 22.04) so that they run on most.

`.github/workflows/build.yml` builds, tests and packages on Linux, Windows and
macOS (Apple silicon and Intel) on every push, with Vulkan on Linux and Windows
(the LunarG SDK, pinned version and SHA-256, installed for the build; on Linux
it also checks that the programs do not need the Vulkan loader, on Windows with
`dumpbin /dependents`) and Metal on
Apple silicon. The runners have no GPU, so there the tests run on the CPU.
Started by hand, it can download a model from the whisper.cpp Hugging Face
repository (checked against a pinned SHA-256) and bundle it. A tag `v*` publishes the packages as a release.
Its page says what's new from `docs/releases/<version>.md` (write it before the tag), then the
downloads (`.github/release-notes.sh`). Changing such a file on master later updates the page of a
release that is already out (`.github/workflows/release-notes.yml`).

The icon is drawn by `tools/make_icons.py` (Python standard library only); its
outputs in `assets/icon/` are committed, so a build does not need it.

## The user guide

`docs/user-guide.html` is built from `docs/guide/` (the English and Russian text,
the screenshots and the fonts) with `python3 docs/guide/build.py`; the
screenshots are shot with `docs/guide/shoot.py` from the app's headless mode.
See `docs/guide/README.md`.
