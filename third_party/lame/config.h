/* LAME's config.h for building libmp3lame (LAME 3.100) with our own CMake
 * target instead of its configure script; the same on Linux, Windows (MSVC,
 * MinGW) and macOS. The encoder only: no mpglib decoder, no assembler or SSE
 * paths, no IEEE-754 tricks; just C99 with <stdint.h>. */
#ifndef LAME_CONFIG_H
#define LAME_CONFIG_H

#define STDC_HEADERS 1
#define HAVE_STDINT_H 1
#define HAVE_INTTYPES_H 1
#define HAVE_LIMITS_H 1
#define HAVE_ERRNO_H 1
#define HAVE_FCNTL_H 1
#define HAVE_STRCHR 1
#define HAVE_MEMCPY 1
#define USE_FAST_LOG 1            /* configure's default */
#define LAME_LIBRARY_BUILD 1
#define PACKAGE "lame"

typedef float ieee754_float32_t;  /* what configure adds when the system lacks the type */
typedef double ieee754_float64_t;

#endif
