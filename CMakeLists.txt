cmake_minimum_required(VERSION 3.28)
# macOS: the oldest system the app is built for (before project(): it sets the compiler flags)
set(CMAKE_OSX_DEPLOYMENT_TARGET "11.0" CACHE STRING "Oldest macOS the app runs on")
project(l400 VERSION 1.0.0 LANGUAGES C)

# ---- build choices ----
# Packages: one self-contained program. TAPES_PORTABLE_CPU builds whisper.cpp
# for a baseline processor instead of this computer's (x86-64: AVX2, FMA, F16C,
# i.e. most PCs from 2015 on; arm64: every Apple silicon Mac).
option(TAPES_PORTABLE_CPU "Build whisper.cpp for a baseline CPU, not this machine's" OFF)
# libstdc++ / libgcc (and on MinGW winpthread) linked into the executables, so
# a package needs no compiler runtime; MSVC links its C runtime statically.
if(TAPES_SANITIZE)
  set(_static_runtime_default OFF)
else()
  set(_static_runtime_default ON)
endif()
option(TAPES_STATIC_RUNTIME "Link the C/C++ compiler runtime statically into the executables"
       ${_static_runtime_default})
if(TAPES_STATIC_RUNTIME)
  set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()
set(TAPES_BUNDLE_MODEL "" CACHE STRING "Whisper models (ggml-*.bin, several separated by ;) to put into the package's models folder")
set(TAPES_BUNDLE_ID "local.tapes.Tapes" CACHE STRING "macOS bundle identifier")
if(MINGW)
  add_compile_definitions(__USE_MINGW_ANSI_STDIO=1)    # C99 printf (%lld, %zu) on old msvcrt
endif()
if(NOT WIN32)
  add_compile_definitions(_FILE_OFFSET_BITS=64)        # 64-bit file offsets on 32-bit systems too
endif()

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

enable_testing()

# SQLite amalgamation with FTS5 (third-party: warnings off).
find_package(Threads REQUIRED)
add_library(sqlite3 STATIC third_party/sqlite/sqlite3.c)
target_include_directories(sqlite3 PUBLIC third_party/sqlite)
target_compile_definitions(sqlite3 PUBLIC SQLITE_ENABLE_FTS5)
target_compile_definitions(sqlite3 PRIVATE SQLITE_OMIT_LOAD_EXTENSION SQLITE_DQS=0)
target_link_libraries(sqlite3 PUBLIC Threads::Threads)
if(MSVC)
  target_compile_options(sqlite3 PRIVATE /w)
else()
  target_compile_options(sqlite3 PRIVATE -w)
endif()

# Sanitizers for our own targets only (whisper.cpp, ggml and SQLite are built
# as usual and linked in), e.g. -DTAPES_SANITIZE=address,undefined
set(TAPES_SANITIZE "" CACHE STRING "Sanitizers for this project's own code, e.g. address,undefined")

# Static compiler runtime for an executable (see TAPES_STATIC_RUNTIME).
function(static_runtime target)
  if(TAPES_STATIC_RUNTIME AND NOT MSVC AND NOT APPLE)
    target_link_options(${target} PRIVATE -static-libgcc $<$<LINK_LANGUAGE:CXX>:-static-libstdc++>)
    if(MINGW)
      target_link_options(${target} PRIVATE -static)
    endif()
  endif()
endfunction()

# Warnings (and the sanitizers above) for one of our targets.
function(project_warnings target)
  if(MSVC)
    target_compile_options(${target} PRIVATE /W3)
  else()
    target_compile_options(${target} PRIVATE -Wall -Wextra)
    if(TAPES_SANITIZE)
      target_compile_options(${target} PRIVATE -fsanitize=${TAPES_SANITIZE} -fno-omit-frame-pointer
                             -fno-sanitize-recover=all)
      target_link_options(${target} PRIVATE -fsanitize=${TAPES_SANITIZE})
    endif()
  endif()
endfunction()

add_library(tapecore STATIC
  src/core/wav.c
  src/core/dsp.c
  src/core/resample.c
  src/core/split.c
  src/core/peaks.c
  src/core/library.c
  src/core/tcfile.c)
target_include_directories(tapecore PUBLIC src/core)
target_compile_definitions(tapecore PRIVATE _POSIX_C_SOURCE=200809L)
target_link_libraries(tapecore PUBLIC sqlite3)
if(NOT WIN32)
  target_link_libraries(tapecore PUBLIC m)
endif()
project_warnings(tapecore)

# ---- speech: whisper.cpp (pinned release; third-party, its warnings are its own) ----
# -DTAPES_WHISPER_DIR=<path> builds from a local whisper.cpp source tree instead of
# downloading the release below.
enable_language(CXX)                       # whisper.cpp is C++; our own code stays C
include(FetchContent)
set(TAPES_WHISPER_DIR "" CACHE PATH "Local whisper.cpp source tree (skips the download)")
if(TAPES_WHISPER_DIR)
  set(FETCHCONTENT_SOURCE_DIR_WHISPER "${TAPES_WHISPER_DIR}")
endif()
set(CMAKE_POLICY_DEFAULT_CMP0077 NEW)      # its option()s take the values set here
set(BUILD_SHARED_LIBS OFF)
set(WHISPER_BUILD_TESTS OFF)
set(WHISPER_BUILD_EXAMPLES OFF)
set(WHISPER_BUILD_SERVER OFF)
set(WHISPER_ALL_WARNINGS OFF)
set(WHISPER_CURL OFF)
set(WHISPER_SDL2 OFF)
if(NOT APPLE)
  # CPU only (macOS keeps whisper.cpp's default, Metal)
  foreach(backend CUDA HIP VULKAN SYCL OPENCL MUSA CANN BLAS KOMPUTE RPC)
    set(GGML_${backend} OFF)
  endforeach()
endif()
# No OpenMP: ggml's own thread pool measured as fast here (see the README), and
# the program then needs no libgomp / vcomp140.dll / libomp next to it.
set(GGML_OPENMP OFF)
if(TAPES_PORTABLE_CPU)
  set(GGML_NATIVE OFF)
  if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64|x64)$")
    foreach(ext AVX AVX2 FMA F16C BMI2)
      set(GGML_${ext} ON)
    endforeach()
  endif()
endif()
set(TAPES_WHISPER_VERSION 1.9.6)
FetchContent_Declare(whisper
  URL https://github.com/ggml-org/whisper.cpp/archive/refs/tags/v${TAPES_WHISPER_VERSION}.tar.gz
  URL_HASH SHA256=7ab15dc88022d2425ad94dcffd8abbf1b6d7018089b4e48d6b40780738e0b445
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE
  SYSTEM
  EXCLUDE_FROM_ALL)
FetchContent_MakeAvailable(whisper)

# The speech detector whisper.cpp runs before transcribing (Silero VAD, ggml):
# it sits next to the executables in the build tree; packages put it where
# tc_resource() looks (src/core/tcfile.h).
set(VAD_FILE ggml-silero-v6.2.0.bin)
configure_file(assets/models/${VAD_FILE} ${CMAKE_CURRENT_BINARY_DIR}/${VAD_FILE} COPYONLY)

add_library(tapespeech STATIC src/speech/speech.c)
target_include_directories(tapespeech PUBLIC src/speech)
target_link_libraries(tapespeech PUBLIC tapecore PRIVATE whisper)
target_compile_definitions(tapespeech PUBLIC TAPES_VAD_FILE="${VAD_FILE}"
                           PRIVATE _POSIX_C_SOURCE=200809L TAPES_WHISPER_VERSION="${TAPES_WHISPER_VERSION}")
project_warnings(tapespeech)

add_executable(tapes-cli src/cli/main.c src/cli/seed.c)
target_link_libraries(tapes-cli PRIVATE tapecore tapespeech)
target_compile_definitions(tapes-cli PRIVATE _POSIX_C_SOURCE=200809L)
if(WIN32)
  target_link_libraries(tapes-cli PRIVATE shell32)         # CommandLineToArgvW
endif()
project_warnings(tapes-cli)
static_runtime(tapes-cli)

# ---- GUI ----
# SDL3: the system's, or the pinned release built into the program
# (TAPES_VENDOR_SDL; the default on Windows and macOS, and on Linux when no
# SDL 3.2 or later is installed).
set(TAPES_SDL_VERSION 3.4.22)
if(NOT DEFINED TAPES_VENDOR_SDL)           # first configure: decide the default once
  if(WIN32 OR APPLE)
    set(_vendor_sdl_default ON)
  else()
    find_package(SDL3 3.2 QUIET CONFIG)
    if(SDL3_FOUND)
      set(_vendor_sdl_default OFF)
    else()
      set(_vendor_sdl_default ON)
    endif()
  endif()
endif()
option(TAPES_VENDOR_SDL "Build SDL ${TAPES_SDL_VERSION} from its release and link it statically"
       ${_vendor_sdl_default})
if(TAPES_VENDOR_SDL)
  set(SDL_SHARED OFF)
  set(SDL_STATIC ON)
  set(SDL_TEST_LIBRARY OFF)
  set(SDL_TESTS OFF)
  set(SDL_EXAMPLES OFF)
  set(SDL_INSTALL OFF)
  FetchContent_Declare(SDL3
    URL https://github.com/libsdl-org/SDL/releases/download/release-${TAPES_SDL_VERSION}/SDL3-${TAPES_SDL_VERSION}.tar.gz
    URL_HASH SHA256=60311d7eb782ba4db8dcf29c01c25e04071973a464a31dd96016dcdbe3ec9427
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    SYSTEM
    EXCLUDE_FROM_ALL)
  FetchContent_MakeAvailable(SDL3)
elseif(NOT TARGET SDL3::SDL3)
  find_package(SDL3 3.2 REQUIRED CONFIG)
endif()

add_library(stb_truetype STATIC third_party/stb/stb_truetype.c)
target_include_directories(stb_truetype SYSTEM PUBLIC third_party/stb)
if(MSVC)
  target_compile_options(stb_truetype PRIVATE /w)
else()
  target_compile_options(stb_truetype PRIVATE -w)
endif()
if(NOT WIN32)
  target_link_libraries(stb_truetype PUBLIC m)
endif()

# The fonts are compiled into the binary as C arrays: two each for the five
# styles (sans regular and semibold, mono regular; see src/ui/theme.c).
set(TAPES_FONTS
  Inter-Regular:font_inter_regular
  Inter-SemiBold:font_inter_semibold
  JetBrainsMono-Regular:font_jetbrainsmono_regular
  DMSans-Regular:font_dmsans_regular
  DMSans-SemiBold:font_dmsans_semibold
  DMMono-Regular:font_dmmono_regular
  BarlowSemiCondensed-Regular:font_barlowsemicondensed_regular
  BarlowSemiCondensed-SemiBold:font_barlowsemicondensed_semibold
  ShareTechMono-Regular:font_sharetechmono_regular
  IBMPlexSans-Regular:font_ibmplexsans_regular
  IBMPlexSans-SemiBold:font_ibmplexsans_semibold
  IBMPlexMono-Regular:font_ibmplexmono_regular
  Jost-Regular:font_jost_regular
  Jost-SemiBold:font_jost_semibold)
set(FONT_SOURCES)
foreach(f ${TAPES_FONTS})
  string(REPLACE ":" ";" f ${f})
  list(GET f 0 _file)
  list(GET f 1 _name)
  set(_in ${CMAKE_CURRENT_SOURCE_DIR}/assets/fonts/${_file}.ttf)
  set(_out ${CMAKE_CURRENT_BINARY_DIR}/fonts/${_name}.c)
  add_custom_command(
    OUTPUT ${_out}
    COMMAND ${CMAKE_COMMAND} -DIN=${_in} -DOUT=${_out} -DNAME=${_name}
            -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed.cmake
    DEPENDS ${_in} ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed.cmake
    COMMENT "Embedding ${_file}")
  list(APPEND FONT_SOURCES ${_out})
endforeach()

# Everything but main(), so the UI test can drive the real app.
add_library(tapesapp STATIC
  src/app/app.c
  src/app/help.c
  src/app/jobs.c
  src/app/settings.c
  src/ui/utf8.c
  src/ui/gfx.c
  src/ui/font.c
  src/ui/theme.c
  src/ui/ui.c
  src/ui/textfield.c
  src/ui/cassette.c
  src/audio/player.c
  src/audio/recorder.c
  src/screens/common.c
  src/screens/library.c
  src/screens/record.c
  src/screens/review.c
  src/speech/live.c
  src/speech/transcribe.c
  ${FONT_SOURCES})
target_include_directories(tapesapp PUBLIC src/app src/ui src/audio src/screens)
target_compile_definitions(tapesapp PRIVATE TAPES_VERSION="${PROJECT_VERSION}" TAPES_APP_ID="${TAPES_BUNDLE_ID}")
target_link_libraries(tapesapp PUBLIC tapecore tapespeech SDL3::SDL3 stb_truetype)
project_warnings(tapesapp)

add_executable(tapes src/app/main.c)
target_link_libraries(tapes PRIVATE tapesapp)
project_warnings(tapes)
static_runtime(tapes)

# Windows: a GUI program (no console), icon, version information and a manifest
# (UTF-8 code page, per-monitor DPI); tapes-cli the same without the icon.
if(WIN32)
  set(TAPES_VERSION_4 "${PROJECT_VERSION}.0")
  set(TAPES_ICO "${CMAKE_CURRENT_SOURCE_DIR}/assets/icon/tapes.ico")
  set(TAPES_MANIFEST "${CMAKE_CURRENT_BINARY_DIR}/tapes.manifest")
  configure_file(packaging/tapes.manifest ${TAPES_MANIFEST} @ONLY)
  foreach(t tapes tapes-cli)
    if(t STREQUAL "tapes")
      set(TAPES_RC_ICON 1)
      set(TAPES_RC_DESCRIPTION "Tapes")
    else()
      set(TAPES_RC_ICON 0)
      set(TAPES_RC_DESCRIPTION "Tapes command line tools")
    endif()
    set(TAPES_RC_NAME ${t})
    configure_file(packaging/tapes.rc.in ${CMAKE_CURRENT_BINARY_DIR}/${t}.rc @ONLY)
    target_sources(${t} PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/${t}.rc)
  endforeach()
  set_target_properties(tapes PROPERTIES WIN32_EXECUTABLE TRUE)
  if(MSVC)
    # the manifest comes from the .rc; the linker must not add its own
    target_link_options(tapes PRIVATE /MANIFEST:NO)
    target_link_options(tapes-cli PRIVATE /MANIFEST:NO)
  else()
    # what -mwindows means; said to the linker directly, because some
    # MinGW-style drivers (zig cc) drop -mwindows and leave a console window
    target_link_options(tapes PRIVATE -Wl,--subsystem,windows)
  endif()
endif()

# macOS: Tapes.app with the icon, Info.plist (microphone use, bundle id,
# minimum system) and the speech detector and models under Resources.
if(APPLE)
  set_target_properties(tapes PROPERTIES
    MACOSX_BUNDLE TRUE
    OUTPUT_NAME Tapes                           # Tapes.app/Contents/MacOS/Tapes
    MACOSX_BUNDLE_INFO_PLIST ${CMAKE_CURRENT_SOURCE_DIR}/packaging/Info.plist.in)
  set(_res assets/icon/tapes.icns ${CMAKE_CURRENT_BINARY_DIR}/${VAD_FILE})
  target_sources(tapes PRIVATE ${_res})
  set_source_files_properties(${_res} PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
endif()

add_subdirectory(tests)

# ---- install and packages ----
# Everything goes into the component "tapes"; the packages take only that, so
# nothing of whisper.cpp's or ggml's own install rules (headers, static
# libraries) ends up in them.
include(cmake/package.cmake)
