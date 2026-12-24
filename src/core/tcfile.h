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
/* The same for a closed file by its path, without getting in the way of a rename that replaces it
 * meanwhile (Windows: opened shared for delete). 0 on success. */
int tc_fsync_path(const char *path_utf8);

/* Puts a directory's entries on the disk (POSIX: fsync of the directory), so a file just made or
 * renamed in it is still there after a power cut; tc_fsync_parent does it for the folder a file is
 * in. Windows: NTFS keeps its directories in its own journal, nothing to do. 0 on success. */
int tc_fsync_dir(const char *dir_utf8);
int tc_fsync_parent(const char *file_utf8);

/* A file this process holds while it runs (an exclusive lock the system lets go of when the process
 * ends, however it ends: POSIX flock, Windows a handle nobody else may open). tc_hold_take makes
 * the file if needed and takes it; prev (cap bytes, may be NULL) gets what it held before (a dead
 * run's text), "" if it was new. NULL: someone holds it, or it cannot be made. tc_hold_write
 * replaces its text (not synced: what it says is a hint); tc_hold_release lets go and, with
 * remove, removes the file first. tc_hold_busy: 1 if a running process holds path, 0 if not (or
 * it is not there). */
typedef struct tc_hold tc_hold;
tc_hold *tc_hold_take(const char *path_utf8, char *prev, size_t cap);
int tc_hold_write(tc_hold *h, const char *text);
void tc_hold_release(tc_hold *h, int remove);
int tc_hold_busy(const char *path_utf8);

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

/* Calls fn for each entry of a directory but "." and "..": its UTF-8 name, whether it is a
 * directory, its size in bytes (0 for directories and links) and when it last changed (Unix
 * seconds). A link is not followed (it counts as a file of size 0). fn returns non-zero to stop.
 * 0 when all were seen, 1 when fn stopped it, -1 when the directory cannot be read. */
typedef int (*tc_dir_fn)(void *ud, const char *name, int is_dir, long long size, long long mtime);
int tc_dir_list(const char *path_utf8, tc_dir_fn fn, void *ud);
/* Removes an empty directory. 0 on success. */
int tc_rmdir(const char *path_utf8);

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
