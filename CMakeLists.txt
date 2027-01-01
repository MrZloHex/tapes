cmake_minimum_required(VERSION 3.28)
# macOS: the oldest system the app is built for (before project(): it sets the compiler flags)
set(CMAKE_OSX_DEPLOYMENT_TARGET "11.0" CACHE STRING "Oldest macOS the app runs on")
project(l400 VERSION 1.2.6 LANGUAGES C)
# macOS: SDL (Cocoa) and whisper.cpp (Metal) have Objective-C sources and enable the language
# in their own scopes; enabled here, at the top, so the generator has its rules for every target
if(APPLE)
  enable_language(OBJC)
endif()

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
if(APPLE)
  # macOS hides its own extensions under _POSIX_C_SOURCE (which several targets define):
  # pthread_cond_timedwait_relative_np, the termios speeds (B115200), flock, ...
  add_compile_definitions(_DARWIN_C_SOURCE)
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
    # /utf-8: our sources are UTF-8, whatever the code page of the machine building them
    target_compile_options(${target} PRIVATE /W3 /utf-8)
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
  src/core/flac.c
  src/core/mp3.c
  src/core/oggopus.c
  src/core/store.c
  src/core/dsp.c
  src/core/fft.c
  src/core/loudness.c
  src/core/measure.c
  src/core/levelhist.c
  src/core/spectro.c
  src/core/resample.c
  src/core/split.c
  src/core/tapehdr.c
  src/core/tapeprog.c
  src/core/peaks.c
  src/core/library.c
  src/core/libcare.c
  src/core/textout.c
  src/core/sha256.c
  src/core/md5.c
  src/core/tcfile.c)
target_include_directories(tapecore PUBLIC src/core)
target_compile_definitions(tapecore PRIVATE _POSIX_C_SOURCE=200809L)
target_link_libraries(tapecore PUBLIC sqlite3)
if(NOT WIN32)
  target_link_libraries(tapecore PUBLIC m)
endif()
project_warnings(tapecore)

# ---- the dock: serial port, its command protocol, the copy-a-tape steps and the firmware
# updater (no SDL) ----
add_library(tapedock STATIC
  src/dock/serial.c
  src/dock/dockname.c
  src/dock/dock.c
  src/dock/docklog.c
  src/dock/copy_tape.c
  src/dock/to_tape.c
  src/dock/espflash.c
  src/dock/fakedock.c
  src/dock/fakerom.c)
target_include_directories(tapedock PUBLIC src/dock)
if(NOT WIN32)
  target_compile_definitions(tapedock PRIVATE _POSIX_C_SOURCE=200809L)
endif()
target_link_libraries(tapedock PUBLIC Threads::Threads tapecore)   # tapecore: md5
if(WIN32)
  # the COM ports are listed from the registry; cfgmgr32: what a USB device says it is (its own name)
  target_link_libraries(tapedock PUBLIC advapi32 cfgmgr32)
elseif(APPLE)
  # the USB serial ports and what their devices are called
  target_sources(tapedock PRIVATE src/dock/serial_mac.c)
  target_link_libraries(tapedock PUBLIC "-framework IOKit" "-framework CoreFoundation")
endif()
project_warnings(tapedock)

# ---- speech: whisper.cpp (pinned release; third-party, its warnings are its own) ----
# -DTAPES_WHISPER_DIR=<path> builds from a local whisper.cpp source tree instead of
# downloading the release below.
enable_language(CXX)                       # whisper.cpp is C++; our own code stays C (but src/speech/guard.cpp)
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
# Speech to text on the graphics card (TAPES_GPU): Metal on Apple silicon, its shaders built into
# the program (no .metal file beside it); Vulkan on Windows and Linux (AMD, Intel, NVIDIA). Intel
# Macs stay on the CPU: ggml's Metal code is made for Apple's GPUs (whisper.cpp and llama.cpp build
# their Intel Mac releases without it). Off: the CPU only, nothing more needed to build.
# Vulkan needs its headers and glslc to build, not to run: the program does not link the Vulkan
# loader (vulkan-1.dll, libvulkan.so.1) but opens it when speech to text first runs
# (src/speech/vkload.c), so it starts, and runs on the CPU, where there is none.
if(DEFINED ENV{VULKAN_SDK})                # the LunarG SDK: its SPIRV-Headers too
  list(APPEND CMAKE_PREFIX_PATH "$ENV{VULKAN_SDK}")
endif()
# the oldest Vulkan headers whisper.cpp 1.9.6's ggml-vulkan compiles with (vk::LayerSettingEXT,
# VK_EXT_layer_settings: 1.3.271 fails, 1.3.272 builds)
set(TAPES_VULKAN_MIN 1.3.272)
if(NOT DEFINED TAPES_GPU)                  # first configure: decide the default once
  if(APPLE)
    if(CMAKE_OSX_ARCHITECTURES MATCHES "x86_64" OR
       (NOT CMAKE_OSX_ARCHITECTURES AND CMAKE_SYSTEM_PROCESSOR STREQUAL "x86_64"))
      set(_gpu_default OFF)
    else()
      set(_gpu_default ON)
    endif()
  else()
    find_package(Vulkan QUIET COMPONENTS glslc)
    find_package(SPIRV-Headers QUIET CONFIG)
    if(Vulkan_FOUND AND Vulkan_glslc_FOUND AND SPIRV-Headers_FOUND AND
       NOT Vulkan_VERSION VERSION_LESS TAPES_VULKAN_MIN)
      set(_gpu_default ON)
    else()
      set(_gpu_default OFF)
      message(STATUS "TAPES_GPU: OFF (no Vulkan headers ${TAPES_VULKAN_MIN} or newer, glslc or SPIRV-Headers "
                     "found: speech to text on the CPU only)")
    endif()
  endif()
endif()
option(TAPES_GPU "Speech to text on the graphics card: Metal (Apple silicon) or Vulkan" ${_gpu_default})
foreach(backend CUDA HIP VULKAN SYCL OPENCL MUSA CANN KOMPUTE RPC METAL)
  set(GGML_${backend} OFF)
endforeach()
if(NOT APPLE)
  set(GGML_BLAS OFF)                       # macOS keeps whisper.cpp's default: Accelerate
endif()
if(TAPES_GPU)
  if(APPLE)
    set(GGML_METAL ON)
    set(GGML_METAL_EMBED_LIBRARY ON)
  else()
    find_package(Vulkan COMPONENTS glslc)
    find_package(SPIRV-Headers CONFIG)
    if(NOT (Vulkan_FOUND AND Vulkan_glslc_FOUND AND SPIRV-Headers_FOUND))
      message(FATAL_ERROR "TAPES_GPU needs the Vulkan headers, glslc and SPIRV-Headers (the LunarG Vulkan "
                          "SDK, or e.g. libvulkan-dev, glslc and spirv-headers); -DTAPES_GPU=OFF builds for the CPU only")
    endif()
    if(Vulkan_VERSION VERSION_LESS TAPES_VULKAN_MIN)
      message(FATAL_ERROR "TAPES_GPU: the Vulkan headers found (${Vulkan_INCLUDE_DIR}) are ${Vulkan_VERSION}; "
                          "whisper.cpp's Vulkan code needs ${TAPES_VULKAN_MIN} or newer (the LunarG Vulkan SDK "
                          "has them); -DTAPES_GPU=OFF builds for the CPU only")
    endif()
    set(GGML_VULKAN ON)
  endif()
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
    set(TAPES_NEEDS_AVX2 ON)               # speech.c looks for them before it calls ggml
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
if(GGML_VULKAN)
  # ggml-vulkan without the Vulkan loader linked in: it gets nearly every Vulkan function through
  # vkGetInstanceProcAddr; that and the few it calls directly are renamed here to ours
  # (src/speech/vkload.c, which opens the loader at run time). Only the headers come from the
  # Vulkan target. A whisper.cpp update that calls another one directly fails to link: add it
  # to this list and to vkload.c.
  set(TAPES_VK_DIRECT vkGetInstanceProcAddr vkGetDeviceProcAddr vkGetPhysicalDeviceFeatures2 vkCmdCopyBuffer)
  set(_vk_renames)
  foreach(f ${TAPES_VK_DIRECT})
    list(APPEND _vk_renames ${f}=tapes_${f})
  endforeach()
  add_library(tapes_vkload STATIC src/speech/vkload.c)
  target_include_directories(tapes_vkload PUBLIC src/speech)
  target_compile_definitions(tapes_vkload PRIVATE ${_vk_renames})
  target_link_libraries(tapes_vkload PRIVATE Vulkan::Headers ${CMAKE_DL_LIBS})
  project_warnings(tapes_vkload)
  foreach(prop LINK_LIBRARIES INTERFACE_LINK_LIBRARIES)
    get_target_property(_libs ggml-vulkan ${prop})
    if(_libs)
      list(REMOVE_ITEM _libs Vulkan::Vulkan "$<LINK_ONLY:Vulkan::Vulkan>")
      set_property(TARGET ggml-vulkan PROPERTY ${prop} "${_libs}")
    endif()
  endforeach()
  target_link_libraries(ggml-vulkan PRIVATE Vulkan::Headers tapes_vkload)
  target_compile_definitions(ggml-vulkan PRIVATE ${_vk_renames})
endif()

# ---- FLAC: libFLAC, the reference C library (pinned release, static, C only) ----
# Originals can be stored as FLAC (src/core/flac.c). Only the library is
# built: no libFLAC++, programs, Ogg, tests or docs; its settings stay in here.
set(TAPES_FLAC_VERSION 1.5.0)
block()
  foreach(opt BUILD_CXXLIBS BUILD_PROGRAMS BUILD_EXAMPLES BUILD_TESTING BUILD_DOCS BUILD_UTILS
              INSTALL_MANPAGES INSTALL_PKGCONFIG_MODULES INSTALL_CMAKE_CONFIG_MODULE
              WITH_OGG ENABLE_MULTITHREADING WITH_FORTIFY_SOURCE WITH_STACK_PROTECTOR)
    set(${opt} OFF)
  endforeach()
  set(CMAKE_C_EXTENSIONS ON)               # built as upstream builds it
  unset(CMAKE_C_STANDARD)
  FetchContent_Declare(flac
    URL https://github.com/xiph/flac/releases/download/${TAPES_FLAC_VERSION}/flac-${TAPES_FLAC_VERSION}.tar.xz
        https://downloads.xiph.org/releases/flac/flac-${TAPES_FLAC_VERSION}.tar.xz
    URL_HASH SHA256=f2c1c76592a82ffff8413ba3c4a1299b6c7ab06c734dee03fd88630485c2b920
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    SYSTEM
    EXCLUDE_FROM_ALL)
  FetchContent_MakeAvailable(flac)
endblock()
if(MSVC)
  target_compile_options(FLAC PRIVATE /w)  # third-party: its warnings are its own
else()
  target_compile_options(FLAC PRIVATE -w)
endif()
target_link_libraries(tapecore PRIVATE FLAC::FLAC)

# ---- MP3: LAME's libmp3lame (encoder) and dr_mp3 (decoder) ----
# LAME has no CMake build: the release is only unpacked here and libmp3lame
# built by the target below with our config.h (third_party/lame). Only the
# encoder library: no frontend, no mpglib, no assembler. LGPL (see
# THIRD-PARTY-NOTICES.txt for what that asks of a package).
set(TAPES_LAME_VERSION 3.100)
FetchContent_Declare(lame
  URL https://downloads.sourceforge.net/project/lame/lame/${TAPES_LAME_VERSION}/lame-${TAPES_LAME_VERSION}.tar.gz
      https://deb.debian.org/debian/pool/main/l/lame/lame_${TAPES_LAME_VERSION}.orig.tar.gz
  URL_HASH SHA256=ddfe36cab873794038ae2c1210557ad34857a4b6bdc515785d1da9e175b1da1e
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
FetchContent_MakeAvailable(lame)           # no CMakeLists.txt in it: unpacked only
set(_lame ${lame_SOURCE_DIR}/libmp3lame)
add_library(mp3lame STATIC
  ${_lame}/VbrTag.c ${_lame}/bitstream.c ${_lame}/encoder.c ${_lame}/fft.c ${_lame}/gain_analysis.c
  ${_lame}/id3tag.c ${_lame}/lame.c ${_lame}/newmdct.c ${_lame}/presets.c ${_lame}/psymodel.c
  ${_lame}/quantize.c ${_lame}/quantize_pvt.c ${_lame}/reservoir.c ${_lame}/set_get.c ${_lame}/tables.c
  ${_lame}/takehiro.c ${_lame}/util.c ${_lame}/vbrquantize.c ${_lame}/version.c)
target_include_directories(mp3lame SYSTEM PUBLIC ${lame_SOURCE_DIR}/include)
target_include_directories(mp3lame PRIVATE third_party/lame ${_lame})
target_compile_definitions(mp3lame PRIVATE HAVE_CONFIG_H)
if(MSVC)
  target_compile_options(mp3lame PRIVATE /w)
  target_compile_definitions(mp3lame PRIVATE _CRT_SECURE_NO_WARNINGS)
else()
  target_compile_options(mp3lame PRIVATE -w)
endif()
if(NOT WIN32)
  target_link_libraries(mp3lame PRIVATE m)
endif()

add_library(dr_mp3 STATIC third_party/dr_mp3/dr_mp3.c)
target_include_directories(dr_mp3 SYSTEM PUBLIC third_party/dr_mp3)
if(MSVC)
  target_compile_options(dr_mp3 PRIVATE /w)
else()
  target_compile_options(dr_mp3 PRIVATE -w)
endif()

# ---- Opus: libopus and libogg (pinned releases, static, C only) ----
# Opus files are Ogg Opus, written and read by src/core/oggopus.c with these two.
# libopus: the library only (no programs, tests, DRED/OSCE models or install
# config). libogg: its two sources built here, so none of its install or CPack
# rules come along.
set(TAPES_OPUS_VERSION 1.6.1)
block()
  set(BUILD_SHARED_LIBS OFF)
  foreach(opt OPUS_BUILD_SHARED_LIBRARY OPUS_BUILD_TESTING OPUS_BUILD_PROGRAMS OPUS_CUSTOM_MODES
              OPUS_DRED OPUS_OSCE OPUS_INSTALL_PKG_CONFIG_MODULE OPUS_INSTALL_CMAKE_CONFIG_MODULE
              OPUS_FORTIFY_SOURCE OPUS_STACK_PROTECTOR BUILD_TESTING)
    set(${opt} OFF)
  endforeach()
  unset(CMAKE_C_STANDARD)                  # it picks its own
  FetchContent_Declare(opus
    URL https://downloads.xiph.org/releases/opus/opus-${TAPES_OPUS_VERSION}.tar.gz
    URL_HASH SHA256=6ffcb593207be92584df15b32466ed64bbec99109f007c82205f0194572411a1
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    SYSTEM
    EXCLUDE_FROM_ALL)
  FetchContent_MakeAvailable(opus)
endblock()
if(MSVC)
  target_compile_options(opus PRIVATE /w)
else()
  target_compile_options(opus PRIVATE -w)
endif()

set(TAPES_OGG_VERSION 1.3.6)
FetchContent_Declare(ogg
  URL https://github.com/xiph/ogg/releases/download/v${TAPES_OGG_VERSION}/libogg-${TAPES_OGG_VERSION}.tar.xz
      https://downloads.xiph.org/releases/ogg/libogg-${TAPES_OGG_VERSION}.tar.xz
  URL_HASH SHA256=5c8253428e181840cd20d41f3ca16557a9cc04bad4a3d04cce84808677fa1061
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE
  SOURCE_SUBDIR none)                      # its CMakeLists.txt is not used
FetchContent_MakeAvailable(ogg)
block()
  set(INCLUDE_INTTYPES_H 0)
  set(INCLUDE_STDINT_H 1)
  set(INCLUDE_SYS_TYPES_H 0)
  foreach(n 16 32 64)
    set(SIZE${n} int${n}_t)
    set(USIZE${n} uint${n}_t)
  endforeach()
  configure_file(${ogg_SOURCE_DIR}/include/ogg/config_types.h.in
                 ${CMAKE_CURRENT_BINARY_DIR}/ogg-include/ogg/config_types.h @ONLY)
endblock()
add_library(ogg STATIC ${ogg_SOURCE_DIR}/src/bitwise.c ${ogg_SOURCE_DIR}/src/framing.c)
target_include_directories(ogg SYSTEM PUBLIC ${ogg_SOURCE_DIR}/include ${CMAKE_CURRENT_BINARY_DIR}/ogg-include)
if(MSVC)
  target_compile_options(ogg PRIVATE /w)
else()
  target_compile_options(ogg PRIVATE -w)
endif()

target_link_libraries(tapecore PRIVATE mp3lame dr_mp3 opus ogg)

# ---- M4A: Fraunhofer FDK AAC (encoder and decoder; pinned release, static, C++) ----
# M4A files are AAC-LC in an MP4 file, written and read by src/core/m4a.c with
# this library (the MP4 boxes are its own). The FDK licence grants no patent
# licence and sets conditions on redistribution (THIRD-PARTY-NOTICES.txt):
# -DTAPES_WITH_AAC=OFF builds without it, and the app then has no M4A (it
# offers no such format and says it cannot read an M4A file).
option(TAPES_WITH_AAC "M4A (AAC) with the Fraunhofer FDK AAC library (see its licence)" ON)
if(TAPES_WITH_AAC)
  set(TAPES_FDK_AAC_VERSION 2.0.3)
  FetchContent_Declare(fdkaac
    URL https://downloads.sourceforge.net/project/opencore-amr/fdk-aac/fdk-aac-${TAPES_FDK_AAC_VERSION}.tar.gz
    URL_HASH SHA256=829b6b89eef382409cda6857fd82af84fabb63417b08ede9ea7a553f811cb79e
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    SOURCE_SUBDIR none)                    # its CMakeLists.txt (install and CPack rules) is not used
  FetchContent_MakeAvailable(fdkaac)
  # The library: every lib*/src/*.cpp, the list in its Makefile.am (the arm/
  # and mips/ files below them are included by those), its flags; no programs.
  file(GLOB _fdk_sources ${fdkaac_SOURCE_DIR}/lib*/src/*.cpp)
  file(GLOB _fdk_includes LIST_DIRECTORIES true ${fdkaac_SOURCE_DIR}/lib*/include)
  add_library(fdk-aac STATIC ${_fdk_sources})
  target_include_directories(fdk-aac SYSTEM PUBLIC ${fdkaac_SOURCE_DIR}/libAACdec/include
                             ${fdkaac_SOURCE_DIR}/libAACenc/include ${fdkaac_SOURCE_DIR}/libSYS/include)
  target_include_directories(fdk-aac PRIVATE ${_fdk_includes})
  if(MSVC)
    target_compile_options(fdk-aac PRIVATE /EHsc /w)
  else()
    target_compile_options(fdk-aac PRIVATE -fno-exceptions -fno-rtti -w)
  endif()
  if(NOT WIN32)
    target_link_libraries(fdk-aac PRIVATE m)
  endif()
  target_sources(tapecore PRIVATE src/core/m4a.c)
  target_compile_definitions(tapecore PRIVATE TAPES_WITH_AAC)
  target_link_libraries(tapecore PRIVATE fdk-aac)
endif()

# The speech detector whisper.cpp runs before transcribing (Silero VAD, ggml):
# it sits next to the executables in the build tree; packages put it where
# tc_resource() looks (src/core/tcfile.h).
set(VAD_FILE ggml-silero-v6.2.0.bin)
configure_file(assets/models/${VAD_FILE} ${CMAKE_CURRENT_BINARY_DIR}/${VAD_FILE} COPYONLY)

# guard.cpp: the whisper.cpp calls that can throw (a lost GPU), caught for speech.c; the only
# C++ of our own, built with exceptions (MSVC: /EHsc, also where the flags were changed).
add_library(tapespeech STATIC src/speech/speech.c src/speech/guard.cpp)
if(MSVC)
  set_source_files_properties(src/speech/guard.cpp PROPERTIES COMPILE_OPTIONS /EHsc)
endif()
target_include_directories(tapespeech PUBLIC src/speech)
target_link_libraries(tapespeech PUBLIC tapecore PRIVATE whisper)
target_compile_definitions(tapespeech PUBLIC TAPES_VAD_FILE="${VAD_FILE}"
                           PRIVATE _POSIX_C_SOURCE=200809L TAPES_WHISPER_VERSION="${TAPES_WHISPER_VERSION}")
if(TAPES_NEEDS_AVX2)
  target_compile_definitions(tapespeech PRIVATE TAPES_NEEDS_AVX2)
endif()
if(GGML_VULKAN)
  target_compile_definitions(tapespeech PRIVATE TAPES_GPU_VULKAN)
  target_link_libraries(tapespeech PRIVATE tapes_vkload)
elseif(GGML_METAL)
  target_compile_definitions(tapespeech PRIVATE TAPES_GPU_METAL)
endif()
project_warnings(tapespeech)

add_executable(tapes-cli src/cli/main.c src/cli/seed.c)
target_link_libraries(tapes-cli PRIVATE tapecore tapespeech tapedock)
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
  src/app/care.c
  src/app/flashdlg.c
  src/app/docdlg.c
  src/app/help.c
  src/app/jobs.c
  src/app/notify.c
  src/app/prefs.c
  src/app/recovery.c
  src/app/settings.c
  src/app/update.c
  src/ui/utf8.c
  src/ui/gfx.c
  src/ui/font.c
  src/ui/theme.c
  src/ui/layout.c
  src/ui/splitter.c
  src/ui/specgram.c
  src/ui/ui.c
  src/ui/textfield.c
  src/ui/cassette.c
  src/audio/player.c
  src/audio/recorder.c
  src/audio/tapeout.c
  src/screens/common.c
  src/screens/dock.c
  src/screens/instr.c
  src/screens/library.c
  src/screens/record.c
  src/screens/review.c
  src/screens/totape.c
  src/speech/live.c
  src/speech/models.c
  src/speech/transcribe.c
  ${FONT_SOURCES})
target_include_directories(tapesapp PUBLIC src/app src/ui src/audio src/screens)
target_compile_definitions(tapesapp PRIVATE TAPES_VERSION="${PROJECT_VERSION}" TAPES_APP_ID="${TAPES_BUNDLE_ID}")
target_link_libraries(tapesapp PUBLIC tapecore tapespeech tapedock SDL3::SDL3 stb_truetype)
if(WIN32)
  target_link_libraries(tapesapp PRIVATE shell32 user32)   # notify.c: Shell_NotifyIcon
endif()
project_warnings(tapesapp)

add_executable(tapes src/app/main.c)
target_link_libraries(tapes PRIVATE tapesapp)
target_compile_definitions(tapes PRIVATE TAPES_VERSION="${PROJECT_VERSION}")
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
