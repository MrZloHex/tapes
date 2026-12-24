#ifndef _WIN32
/* flock (BSD, not POSIX): glibc and macOS show it only with their own extensions */
#define _DEFAULT_SOURCE 1
#ifdef __APPLE__
#define _DARWIN_C_SOURCE 1
#endif
#endif
#include "tcfile.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <direct.h>
#include <io.h>
#include <windows.h>

/* UTF-8 to a malloc'd UTF-16 string, NULL on failure. */
static wchar_t *widen(const char *s)
{
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, NULL, 0);
    if (n <= 0) return NULL;
    wchar_t *w = malloc((size_t)n * sizeof *w);
    if (w && MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, w, n) != n) {
        free(w);
        w = NULL;
    }
    return w;
}

FILE *tc_fopen(const char *path, const char *mode)
{
    if (!path || !mode) return NULL;
    wchar_t *wp = widen(path), *wm = widen(mode);
    FILE *f = wp && wm ? _wfopen(wp, wm) : NULL;
    free(wp);
    free(wm);
    return f;
}

/* A file a virus scanner, the search indexer, OneDrive or our own background sync has open for a
 * moment cannot be renamed or removed: try again a few times before giving up. A file open
 * without FILE_SHARE_DELETE (as _wfopen opens) refuses with ERROR_ACCESS_DENIED, also the
 * destination of a rename that replaces it; that error is also a folder's or a read-only file's,
 * which no wait changes. e: GetLastError(); path: the file it may be about. */
static int busy_error(DWORD e, const wchar_t *path)
{
    if (e == ERROR_SHARING_VIOLATION || e == ERROR_LOCK_VIOLATION) return 1;
    if (e != ERROR_ACCESS_DENIED) return 0;
    DWORD at = GetFileAttributesW(path);
    return at != INVALID_FILE_ATTRIBUTES && !(at & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_READONLY));
}

int tc_rename(const char *from, const char *to)
{
    wchar_t *wf = from ? widen(from) : NULL, *wt = to ? widen(to) : NULL;
    int rc = -1;
    for (int i = 0; wf && wt && i < 6; i++) {
        if (MoveFileExW(wf, wt, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) { rc = 0; break; }
        DWORD e = GetLastError();       /* the one being replaced is the one usually held */
        if (!busy_error(e, wt) && !busy_error(e, wf)) break;
        Sleep(50u << (i < 3 ? i : 3));             /* 50, 100, 200, 400, 400 ms */
    }
    free(wf);
    free(wt);
    return rc;
}

int tc_remove(const char *path)
{
    wchar_t *w = path ? widen(path) : NULL;
    int rc = -1;
    for (int i = 0; w && i < 6; i++) {
        if (DeleteFileW(w)) { rc = 0; break; }     /* a file only: a folder is tc_rmdir's */
        if (!busy_error(GetLastError(), w)) break;
        Sleep(50u << (i < 3 ? i : 3));
    }
    free(w);
    return rc;
}

int tc_fsync(FILE *f)
{
    return fflush(f) == 0 && _commit(_fileno(f)) == 0 ? 0 : -1;
}

int tc_ftruncate(FILE *f, long long size)
{
    return fflush(f) == 0 && _chsize_s(_fileno(f), size) == 0 ? 0 : -1;
}

int tc_fsync_path(const char *path)
{
    wchar_t *w = path ? widen(path) : NULL;
    if (!w) return -1;
    /* shared for delete too: a rename that replaces it meanwhile is not refused */
    HANDLE h = CreateFileW(w, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    free(w);
    if (h == INVALID_HANDLE_VALUE) return -1;
    int rc = FlushFileBuffers(h) ? 0 : -1;
    CloseHandle(h);
    return rc;
}

int tc_fsync_dir(const char *dir)
{
    return dir ? 0 : -1;                /* NTFS: the directory's change is in its journal */
}

struct tc_hold { HANDLE h; wchar_t *path; };

tc_hold *tc_hold_take(const char *path, char *prev, size_t cap)
{
    if (prev && cap) prev[0] = 0;
    wchar_t *w = path ? widen(path) : NULL;
    if (!w) return NULL;
    /* others may read it, nobody may write or remove it while this handle is open */
    HANDLE h = CreateFileW(w, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, NULL, OPEN_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) { free(w); return NULL; }
    if (prev && cap > 1) {
        DWORD got = 0;
        if (!ReadFile(h, prev, (DWORD)(cap - 1), &got, NULL)) got = 0;
        prev[got] = 0;
    }
    tc_hold *t = malloc(sizeof *t);
    if (!t) { CloseHandle(h); free(w); return NULL; }
    t->h = h;
    t->path = w;
    return t;
}

int tc_hold_write(tc_hold *t, const char *text)
{
    if (!t || !text) return -1;
    DWORD n = (DWORD)strlen(text), put = 0;
    LARGE_INTEGER zero;
    zero.QuadPart = 0;
    if (!SetFilePointerEx(t->h, zero, NULL, FILE_BEGIN) || !WriteFile(t->h, text, n, &put, NULL) || put != n ||
        !SetEndOfFile(t->h))
        return -1;
    return 0;
}

void tc_hold_release(tc_hold *t, int remove)
{
    if (!t) return;
    CloseHandle(t->h);
    if (remove) DeleteFileW(t->path);
    free(t->path);
    free(t);
}

int tc_hold_busy(const char *path)
{
    wchar_t *w = path ? widen(path) : NULL;
    if (!w) return 0;
    HANDLE h = CreateFileW(w, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    int busy = h == INVALID_HANDLE_VALUE && GetLastError() == ERROR_SHARING_VIOLATION;
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    free(w);
    return busy;
}

int tc_mkdir(const char *path)
{
    wchar_t *w = path ? widen(path) : NULL;
    int rc = w && (_wmkdir(w) == 0 || errno == EEXIST) ? 0 : -1;
    free(w);
    return rc == 0 && tc_path_kind(path) == TC_PATH_DIR ? 0 : -1;
}

int tc_path_kind(const char *path)
{
    wchar_t *w = path ? widen(path) : NULL;
    DWORD at = w ? GetFileAttributesW(w) : INVALID_FILE_ATTRIBUTES;
    free(w);
    if (at == INVALID_FILE_ATTRIBUTES) return TC_PATH_NONE;
    return at & FILE_ATTRIBUTE_DIRECTORY ? TC_PATH_DIR : TC_PATH_FILE;
}

int tc_dir_empty(const char *path)
{
    size_t n = path ? strlen(path) : 0;
    char *pat = malloc(n + 3);
    if (!pat) return 0;
    memcpy(pat, path, n);
    memcpy(pat + n, "\\*", 3);
    wchar_t *w = widen(pat);
    free(pat);
    if (!w) return 0;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(w, &fd);
    free(w);
    /* missing counts as empty; a folder that cannot be read does not */
    if (h == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_FILE_NOT_FOUND || GetLastError() == ERROR_PATH_NOT_FOUND;
    int empty = 1;
    do {
        if (wcscmp(fd.cFileName, L".") && wcscmp(fd.cFileName, L"..")) empty = 0;
    } while (empty && FindNextFileW(h, &fd));
    FindClose(h);
    return empty;
}

int tc_dir_list(const char *path, tc_dir_fn fn, void *ud)
{
    size_t n = path ? strlen(path) : 0;
    char *pat = malloc(n + 3);
    if (!pat) return -1;
    memcpy(pat, path, n);
    memcpy(pat + n, "\\*", 3);
    wchar_t *w = widen(pat);
    free(pat);
    if (!w) return -1;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(w, &fd);
    free(w);
    if (h == INVALID_HANDLE_VALUE) return -1;
    int rc = 0;
    do {
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
        char name[1024];
        if (WideCharToMultiByte(CP_UTF8, 0, fd.cFileName, -1, name, (int)sizeof name, NULL, NULL) <= 0) continue;
        int dir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        long long size = (long long)fd.nFileSizeHigh << 32 | fd.nFileSizeLow;
        /* 100 ns since 1601 to Unix seconds */
        long long t = ((long long)fd.ftLastWriteTime.dwHighDateTime << 32 | fd.ftLastWriteTime.dwLowDateTime) / 10000000LL -
                      11644473600LL;
        if (fn(ud, name, dir, dir ? 0 : size, t)) { rc = 1; break; }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return rc;
}

int tc_rmdir(const char *path)
{
    wchar_t *w = path ? widen(path) : NULL;
    int rc = w && _wrmdir(w) == 0 ? 0 : -1;
    free(w);
    return rc;
}

int tc_exe_dir(char *out, size_t cap)
{
    wchar_t w[4096];
    out[0] = 0;
    DWORD n = GetModuleFileNameW(NULL, w, (DWORD)(sizeof w / sizeof *w));
    if (n == 0 || n >= sizeof w / sizeof *w) return 0;
    if (WideCharToMultiByte(CP_UTF8, 0, w, -1, out, (int)cap, NULL, NULL) <= 0) {
        out[0] = 0;
        return 0;
    }
    char *slash = strrchr(out, '\\');
    if (!slash) {
        out[0] = 0;
        return 0;
    }
    slash[1] = 0;
    return 1;
}

#else /* POSIX */

#include <sys/stat.h>
#include <unistd.h>
#ifdef __APPLE__
#include <limits.h>
#include <mach-o/dyld.h>
#include <stdint.h>
#endif

FILE *tc_fopen(const char *path, const char *mode)
{
    if (!path || !mode) return NULL;
    return fopen(path, mode);
}

int tc_rename(const char *from, const char *to)
{
    return from && to && rename(from, to) == 0 ? 0 : -1;
}

int tc_remove(const char *path)
{
    return path && remove(path) == 0 ? 0 : -1;
}

int tc_fsync(FILE *f)
{
    return fflush(f) == 0 && fsync(fileno(f)) == 0 ? 0 : -1;
}

int tc_ftruncate(FILE *f, long long size)
{
    return fflush(f) == 0 && ftruncate(fileno(f), (off_t)size) == 0 ? 0 : -1;
}

#include <fcntl.h>
#include <sys/file.h>

int tc_fsync_path(const char *path)
{
    int fd = path ? open(path, O_RDONLY | O_CLOEXEC) : -1;
    if (fd < 0) return -1;
    int rc = fsync(fd) == 0 ? 0 : -1;
    close(fd);
    return rc;
}

int tc_fsync_dir(const char *dir)
{
    if (!dir) return -1;
    int fd = open(dir, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    /* some file systems do not sync a directory (EINVAL): nothing more can be done there */
    int rc = fsync(fd) == 0 || errno == EINVAL ? 0 : -1;
    close(fd);
    return rc;
}

struct tc_hold { int fd; char *path; };

tc_hold *tc_hold_take(const char *path, char *prev, size_t cap)
{
    if (prev && cap) prev[0] = 0;
    if (!path) return NULL;
    int fd = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (fd < 0) return NULL;
    /* a file system without locks (some network shares) holds nothing: the file is used as it is */
    if (flock(fd, LOCK_EX | LOCK_NB) != 0 && (errno == EWOULDBLOCK || errno == EINTR)) {
        close(fd);
        return NULL;
    }
    if (prev && cap > 1) {
        ssize_t got = pread(fd, prev, cap - 1, 0);
        prev[got > 0 ? got : 0] = 0;
    }
    tc_hold *t = malloc(sizeof *t);
    size_t n = strlen(path) + 1;
    char *p = malloc(n);
    if (!t || !p) { free(t); free(p); close(fd); return NULL; }
    memcpy(p, path, n);
    t->fd = fd;
    t->path = p;
    return t;
}

int tc_hold_write(tc_hold *t, const char *text)
{
    if (!t || !text) return -1;
    size_t n = strlen(text);
    if (ftruncate(t->fd, 0) != 0) return -1;
    return pwrite(t->fd, text, n, 0) == (ssize_t)n ? 0 : -1;
}

void tc_hold_release(tc_hold *t, int remove)
{
    if (!t) return;
    if (remove) unlink(t->path);        /* while still held: nobody takes it for a dead run's */
    close(t->fd);
    free(t->path);
    free(t);
}

int tc_hold_busy(const char *path)
{
    int fd = path ? open(path, O_RDONLY | O_CLOEXEC) : -1;
    if (fd < 0) return 0;
    int busy = flock(fd, LOCK_EX | LOCK_NB) != 0 && errno == EWOULDBLOCK;
    close(fd);                          /* lets go of the lock if it was taken */
    return busy;
}

int tc_mkdir(const char *path)
{
    if (!path) return -1;
    if (mkdir(path, 0777) != 0 && errno != EEXIST) return -1;
    return tc_path_kind(path) == TC_PATH_DIR ? 0 : -1;
}

int tc_path_kind(const char *path)
{
    struct stat st;
    if (!path || stat(path, &st) != 0) return TC_PATH_NONE;
    return S_ISDIR(st.st_mode) ? TC_PATH_DIR : TC_PATH_FILE;
}

#include <dirent.h>

int tc_dir_empty(const char *path)
{
    if (!path) return 1;
    DIR *d = opendir(path);
    if (!d) return errno == ENOENT;     /* missing counts as empty; unreadable does not */
    int empty = 1;
    struct dirent *e;
    while (empty && (e = readdir(d)))
        if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..")) empty = 0;
    closedir(d);
    return empty;
}

int tc_dir_list(const char *path, tc_dir_fn fn, void *ud)
{
    DIR *d = path ? opendir(path) : NULL;
    if (!d) return -1;
    int rc = 0;
    struct dirent *e;
    size_t pl = strlen(path);
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        size_t nl = strlen(e->d_name);
        char *full = malloc(pl + nl + 2);
        if (!full) continue;
        memcpy(full, path, pl);
        full[pl] = '/';
        memcpy(full + pl + 1, e->d_name, nl + 1);
        struct stat st;
        int ok = lstat(full, &st) == 0;
        free(full);
        if (!ok) continue;
        int dir = S_ISDIR(st.st_mode);
        if (!dir && !S_ISREG(st.st_mode) && !S_ISLNK(st.st_mode)) continue;   /* devices, pipes: nothing to count */
        if (fn(ud, e->d_name, dir, dir || S_ISLNK(st.st_mode) ? 0 : (long long)st.st_size, (long long)st.st_mtime)) {
            rc = 1;
            break;
        }
    }
    closedir(d);
    return rc;
}

int tc_rmdir(const char *path) { return path && rmdir(path) == 0 ? 0 : -1; }

int tc_exe_dir(char *out, size_t cap)
{
    out[0] = 0;
#if defined(__APPLE__)
    char raw[PATH_MAX];
    uint32_t size = sizeof raw;
    if (_NSGetExecutablePath(raw, &size) != 0) return 0;
    char *real = realpath(raw, NULL);
    snprintf(out, cap, "%s", real ? real : raw);
    free(real);
#elif defined(__linux__)
    ssize_t n = readlink("/proc/self/exe", out, cap - 1);
    if (n <= 0 || (size_t)n >= cap - 1) {
        out[0] = 0;
        return 0;
    }
    out[n] = 0;
#else
    return 0;
#endif
    char *slash = strrchr(out, '/');
    if (!slash) {
        out[0] = 0;
        return 0;
    }
    slash[1] = 0;
    return 1;
}

#endif

static int is_sep(char c)
{
#ifdef _WIN32
    if (c == '\\') return 1;
#endif
    return c == '/';
}

/* Length of base without its last directory ("/opt/tapes/bin/" -> 11, keeping
 * the separator), so paths read /opt/tapes/share/... rather than bin/../share;
 * -1 when that cannot be done by cutting text ("", ".", "..", a bare root). */
static int parent_len(const char *base)
{
    size_t n = strlen(base), end;
    while (n > 0 && is_sep(base[n - 1])) n--;
    end = n;
    while (n > 0 && !is_sep(base[n - 1])) n--;
    size_t last = end - n;
    if (last == 0 || n == 0 || (last == 1 && base[n] == '.') ||
        (last == 2 && base[n] == '.' && base[n + 1] == '.'))
        return -1;
    return (int)n;
}

int tc_resource(const char *base, const char *name, int want_dir, char *out, size_t cap)
{
    static const char *const prefix[] = { "", "../share/tapes/", "../Resources/", "../" };
    if (!out || !cap) return 0;
    int want = want_dir ? TC_PATH_DIR : TC_PATH_FILE;
    if (!base) base = "";
    int up = parent_len(base);
    for (size_t i = 0; i < sizeof prefix / sizeof *prefix; i++) {
        if (up >= 0 && strncmp(prefix[i], "../", 3) == 0)
            snprintf(out, cap, "%.*s%s%s", up, base, prefix[i] + 3, name);
        else
            snprintf(out, cap, "%s%s%s", base, prefix[i], name);
        if (tc_path_kind(out) == want) return 1;
    }
    snprintf(out, cap, "%s%s", base, name);
    return 0;
}

int tc_fsync_parent(const char *file)
{
    if (!file) return -1;
    size_t n = strlen(file);
    char *dir = malloc(n + 2);
    if (!dir) return -1;
    memcpy(dir, file, n + 1);
    char *sl = strrchr(dir, '/');
#ifdef _WIN32
    char *bs = strrchr(dir, '\\');
    if (bs && (!sl || bs > sl)) sl = bs;
#endif
    if (sl == dir) sl[1] = 0;
    else if (sl) *sl = 0;
    else { dir[0] = '.'; dir[1] = 0; }
    int rc = tc_fsync_dir(dir);
    free(dir);
    return rc;
}
