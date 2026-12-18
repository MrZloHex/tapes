/* File access with UTF-8 paths on every platform. */
#ifndef TC_FILE_H
#define TC_FILE_H

#include <stddef.h>
#include <stdio.h>

/* fopen for a UTF-8 path. On Windows the path and mode are converted to UTF-16
 * for _wfopen, so non-ASCII paths work; elsewhere this is plain fopen. */
FILE *tc_fopen(const char *path_utf8, const char *mode);

/* Flushes stdio buffers and asks the OS to put the data on the disk. 0 on success. */
int tc_fsync(FILE *f);

/* Cuts an open file to size bytes (flushes first). 0 on success. */
int tc_ftruncate(FILE *f, long long size);

/* Renames a file, replacing what is at `to` (UTF-8 paths). 0 on success. */
int tc_rename(const char *from_utf8, const char *to_utf8);
/* Removes a file (UTF-8 path). 0 on success. */
int tc_remove(const char *path_utf8);

/* Creates one directory (UTF-8 path). 0 on success or if it already is a
 * directory, -1 otherwise. */
int tc_mkdir(const char *path_utf8);

enum { TC_PATH_NONE, TC_PATH_FILE, TC_PATH_DIR };
int tc_path_kind(const char *path_utf8);

/* 1 if the directory is missing or has no entries but "." and "..". */
int tc_dir_empty(const char *path_utf8);

/* The directory of the running executable, UTF-8, with a trailing separator.
 * Returns 0 and "" when the platform does not say. */
int tc_exe_dir(char *out, size_t cap);

/* A file or directory that ships with the program, found from the directory of
 * the executable (base, with a trailing separator) in each package layout:
 *   base/name                  Windows zip, macOS app (base is .app/Contents/Resources
 *                              for SDL_GetBasePath), the build tree
 *   base/../share/tapes/name   Linux: bin/ and share/tapes/
 *   base/../Resources/name     macOS: a tool in .app/Contents/MacOS
 *   base/../name               the build tree's tests/ directory
 * Returns 1 with the path in out; 0 (and base/name in out) if none exists. */
int tc_resource(const char *base, const char *name, int want_dir, char *out, size_t cap);

#endif
