#include "update.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sha256.h"
#include "tcfile.h"

#define API_URL "https://api.github.com/repos/MrZloHex/tapes/releases/latest"
#define FILES_URL "https://github.com/MrZloHex/tapes/releases/download"     /* /v<version>/<file> */
#define STAGE ".tapes-update"           /* in the program's folder: the same disk, so files are only renamed */
#define MAX_FILES 512

#if defined(_WIN32)
#define PROG "tapes.exe"
#elif defined(__APPLE__)
#define PROG "Tapes.app"                /* the whole of it */
#define PROG_BIN "/Contents/MacOS/Tapes"
#else
#define PROG "bin/tapes"
#endif
#ifndef PROG_BIN
#define PROG_BIN ""
#endif

struct updater {
    Uint32 wake;
    char mine[32];              /* this copy's version */
    char root[1024];            /* the folder the package's files are in, no separator at the end; "" unknown */
    char prog[256];             /* the program in it (macOS: the bundle, whatever it is called now) */
    char cannot[200];
    char api[1100], files[1100];
    int local;                  /* tests: file:// addresses */
    SDL_Thread *th;
    SDL_Mutex *mu;              /* st */
    update_status st;
    SDL_AtomicInt stop;
    char pkg[1300];             /* the package being downloaded: its size is the progress */
    int end;                    /* what it came to (the thread's): told once its folder is tidied up */
    int keep;                   /* the old files could not all be put back: they are not removed */
    int demo;
};

/* ---- versions ---- */

static int version_of(const char *s, int v[3])
{
    v[0] = v[1] = v[2] = 0;
    for (int i = 0; i < 3; i++) {
        if (*s < '0' || *s > '9') return 0;
        for (; *s >= '0' && *s <= '9'; s++) {
            if (v[i] > 99999) return 0;
            v[i] = v[i] * 10 + (*s - '0');
        }
        if (i < 2) {
            if (*s != '.') return 0;
            s++;
        }
    }
    return *s == 0;
}

int update_version_cmp(const char *a, const char *b)
{
    int x[3], y[3];
    if (!version_of(a, x) || !version_of(b, y)) return 0;
    for (int i = 0; i < 3; i++)
        if (x[i] != y[i]) return x[i] < y[i] ? -1 : 1;
    return 0;
}

/* ---- GitHub's answer (JSON) ---- */

static const char *ws(const char *p)
{
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') p++;
    return p;
}

/* A string at p (after white space) into out (cut to fit; may be NULL): letters outside ASCII written as
 * \u come out as '?', nothing read here has any. The place after it, NULL if there is none. */
static const char *j_str(const char *p, char *out, size_t cap)
{
    size_t n = 0;
    p = ws(p);
    if (*p++ != '"') return NULL;
    for (; *p != '"'; p++) {
        char c = *p;
        if (!c) return NULL;
        if (c == '\\') {
            c = *++p;
            if (!c) return NULL;
            if (c == 'u') {
                for (int i = 0; i < 4; i++)
                    if (!*++p) return NULL;
                c = '?';
            } else if (c == 'n' || c == 't' || c == 'r' || c == 'b' || c == 'f') c = ' ';
        }
        if (out && n + 1 < cap) out[n++] = c;
    }
    if (out && cap) out[n] = 0;
    return p + 1;
}

/* Over any value. */
static const char *j_skip(const char *p, int depth)
{
    p = ws(p);
    if (*p == '"') return j_str(p, NULL, 0);
    if (*p == '{' || *p == '[') {
        int obj = *p == '{';
        char end = obj ? '}' : ']';
        if (depth > 32) return NULL;
        p = ws(p + 1);
        if (*p == end) return p + 1;
        for (;;) {
            if (obj) {
                p = j_str(p, NULL, 0);
                if (!p) return NULL;
                p = ws(p);
                if (*p++ != ':') return NULL;
            }
            p = j_skip(p, depth + 1);
            if (!p) return NULL;
            p = ws(p);
            if (*p == end) return p + 1;
            if (*p++ != ',') return NULL;
        }
    }
    const char *s = p;
    while (*p && !strchr(",]} \t\r\n", *p)) p++;
    return p > s ? p : NULL;
}

/* The next key of an object: p at its '{' or after a value. NULL when it ends (or is broken: *bad). */
static const char *j_key(const char *p, char *key, size_t cap, int *bad)
{
    p = ws(p);
    if (*p == '}') return NULL;
    if (*p != '{' && *p != ',') {
        *bad = 1;
        return NULL;
    }
    p = ws(p + 1);
    if (*p == '}') return NULL;
    p = j_str(p, key, cap);
    if (p) p = ws(p);
    if (!p || *p != ':') {
        *bad = 1;
        return NULL;
    }
    return p + 1;
}

typedef struct { char name[128], digest[100]; int64_t size; } asset;

/* The packages: the one called want into *got. */
static const char *j_assets(const char *p, const char *want_tail, asset *got, int *n)
{
    p = ws(p);
    if (*p != '[') return NULL;
    p = ws(p + 1);
    while (*p != ']') {
        asset a;
        memset(&a, 0, sizeof a);
        if (*p != '{') return NULL;
        const char *q = p, *k;
        char key[64];
        int bad = 0;
        while ((k = j_key(q, key, sizeof key, &bad))) {
            const char *v = ws(k);
            if (!strcmp(key, "name") && *v == '"') q = j_str(v, a.name, sizeof a.name);
            else if (!strcmp(key, "digest") && *v == '"') q = j_str(v, a.digest, sizeof a.digest);
            else if (!strcmp(key, "size")) {
                a.size = strtoll(v, NULL, 10);
                q = j_skip(v, 0);
            } else q = j_skip(v, 0);
            if (!q) return NULL;
        }
        if (bad) return NULL;
        p = ws(ws(q)[0] == '{' ? ws(q) + 1 : q);        /* an object with nothing in it: q is still at its { */
        if (*p++ != '}') return NULL;
        size_t l = strlen(a.name), t = strlen(want_tail);
        if (l > t && !strcmp(a.name + l - t, want_tail) && !*n) {
            *got = a;
            *n = 1;
        }
        p = ws(p);
        if (*p == ',') p = ws(p + 1);
        else if (*p != ']') return NULL;
    }
    return p + 1;
}

int update_parse(const char *json, const char *tail, update_release *r)
{
    memset(r, 0, sizeof *r);
    const char *p = ws(json), *k;
    char key[64], tag[64] = "";
    asset got;
    int have = 0, bad = 0;
    memset(&got, 0, sizeof got);
    if (*p != '{') return -1;
    while ((k = j_key(p, key, sizeof key, &bad))) {
        const char *v = ws(k);
        if (!strcmp(key, "tag_name") && *v == '"') p = j_str(v, tag, sizeof tag);
        else if (!strcmp(key, "assets")) p = j_assets(v, tail, &got, &have);
        else p = j_skip(v, 0);
        if (!p) return -1;
    }
    int v3[3];
    if (bad || tag[0] != 'v' || !version_of(tag + 1, v3) || strlen(tag + 1) >= sizeof r->version) return -1;
    snprintf(r->version, sizeof r->version, "%.31s", tag + 1);
    /* the name is put together here, not taken: it becomes a path */
    char name[128];
    snprintf(name, sizeof name, "tapes-%s-%s", r->version, tail);
    if (!have || strcmp(got.name, name) || got.size <= 0) return -2;
    if (strncmp(got.digest, "sha256:", 7) || strlen(got.digest) != 7 + 64) return -3;
    for (int i = 0; i < 64; i++) {
        char c = got.digest[7 + i];
        if (c >= 'A' && c <= 'F') c = (char)(c - 'A' + 'a');
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return -3;
        r->sha256[i] = c;
    }
    r->sha256[64] = 0;
    snprintf(r->file, sizeof r->file, "%s", name);
    r->size = got.size;
    return 0;
}

const char *update_tail(void)
{
#if defined(_WIN32) && (defined(_M_X64) || defined(__x86_64__))
    return "Windows-x86_64.zip";
#elif defined(__APPLE__) && defined(__aarch64__)
    return "macOS-arm64.dmg";
#elif defined(__APPLE__) && defined(__x86_64__)
    return "macOS-x86_64.dmg";
#elif defined(__linux__) && defined(__x86_64__)
    return "Linux-x86_64.tar.gz";
#else
    return NULL;
#endif
}

/* ---- where this copy is ---- */

static int is_file(const char *dir, const char *name)
{
    char p[1400];
    snprintf(p, sizeof p, "%s/%s", dir, name);
    return tc_path_kind(p) == TC_PATH_FILE;
}

/* Cuts tail off the end of s: 1 if it was there. */
static int cut_end(char *s, const char *tail)
{
    size_t n = strlen(s), t = strlen(tail);
    if (n < t || strcmp(s + n - t, tail)) return 0;
    s[n - t] = 0;
    return 1;
}

static void find_root(updater *u)
{
    char dir[1024];
    static const char *const BUILT = "This copy of Tapes was built from its source: it is updated there.";
    snprintf(u->prog, sizeof u->prog, "%s", PROG);
    if (!update_tail()) {
        snprintf(u->cannot, sizeof u->cannot, "There is no ready-made Tapes for this kind of computer.");
        return;
    }
    if (!tc_exe_dir(dir, sizeof dir)) {
        snprintf(u->cannot, sizeof u->cannot, "Tapes cannot tell which folder it is in.");
        return;
    }
#if defined(__APPLE__)
    if (strstr(dir, "/AppTranslocation/") || !strncmp(dir, "/Volumes/", 9)) {
        snprintf(u->cannot, sizeof u->cannot, "Drag Tapes into Applications and open it there first: then it can update itself.");
        return;
    }
    char *slash;
    if (!cut_end(dir, ".app/Contents/MacOS/") || !(slash = strrchr(dir, '/')) || strlen(slash + 1) > 200) {
        snprintf(u->cannot, sizeof u->cannot, "%s", BUILT);
        return;
    }
    snprintf(u->prog, sizeof u->prog, "%.200s.app", slash + 1);
    *slash = 0;
    if (is_file(dir, "CMakeCache.txt")) {
#elif defined(_WIN32)
    if (!cut_end(dir, "\\")) cut_end(dir, "/");
    char up[1100];
    int built = is_file(dir, "CMakeCache.txt");         /* build/Release/tapes.exe, build/tests/Release/... */
    snprintf(up, sizeof up, "%s/..", dir);
    built |= is_file(up, "CMakeCache.txt");
    snprintf(up, sizeof up, "%s/../..", dir);
    if (built || is_file(up, "CMakeCache.txt")) {
#else
    if (!cut_end(dir, "/bin/") || !is_file(dir, "share/tapes/" TAPES_VAD_FILE)) {
#endif
        snprintf(u->cannot, sizeof u->cannot, "%s", BUILT);
        return;
    }
    snprintf(u->root, sizeof u->root, "%s", dir);
}

/* ---- the state ---- */

static void wake(updater *u)
{
    if (!u->wake) return;
    SDL_Event e;
    SDL_zero(e);
    e.type = u->wake;
    SDL_PushEvent(&e);
}

static void set_state(updater *u, int state)
{
    SDL_LockMutex(u->mu);
    u->st.state = state;
    SDL_UnlockMutex(u->mu);
    wake(u);
}

/* It ends with why; -1. */
static int fail(updater *u, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    SDL_LockMutex(u->mu);
    vsnprintf(u->st.msg, sizeof u->st.msg, fmt, ap);
    SDL_UnlockMutex(u->mu);
    va_end(ap);
    u->end = UP_FAILED;
    return -1;
}

static int stopped(updater *u) { return SDL_GetAtomicInt(&u->stop) != 0; }

/* ---- files ---- */

typedef struct { const char *dir; int depth; } rm_walk;
static void rm_tree(const char *path, int depth);
static int rm_one(void *ud, const char *name, int is_dir, long long size, long long mtime)
{
    const rm_walk *w = ud;
    char p[1400];
    (void)size;
    (void)mtime;
    if (snprintf(p, sizeof p, "%s/%s", w->dir, name) >= (int)sizeof p) return 0;
    if (is_dir) rm_tree(p, w->depth + 1);
    else tc_remove(p);                                  /* a link itself, not what it points at */
    return 0;
}
/* Removes a folder with all in it (only ever the update's own). */
static void rm_tree(const char *path, int depth)
{
    if (depth > 24) return;
    rm_walk w = { path, depth };
    if (tc_path_kind(path) == TC_PATH_DIR) tc_dir_list(path, rm_one, &w);
    tc_rmdir(path);
}

/* A virus scanner may hold a file just written for a moment (Windows). */
static int move_file(const char *from, const char *to)
{
#ifdef _WIN32
    for (int i = 0; i < 30; i++) {
        if (tc_rename(from, to) == 0) return 0;
        SDL_Delay(100);
    }
    return -1;
#else
    return tc_rename(from, to);
#endif
}

typedef struct {
    char *v[MAX_FILES];
    int n, full;
    const char *base;           /* the folder listed */
    const char *rel;            /* where in it now, "" or "share/" */
} file_list;

static int list_one(void *ud, const char *name, int is_dir, long long size, long long mtime)
{
    file_list *l = ud;
    char rel[1100];
    (void)size;
    (void)mtime;
    if (snprintf(rel, sizeof rel, "%s%s%s", l->rel, name, is_dir ? "/" : "") >= (int)sizeof rel) {
        l->full = 1;
        return 1;
    }
    if (is_dir) {
        char dir[1400];
        const char *before = l->rel;
        snprintf(dir, sizeof dir, "%s/%s", l->base, rel);
        dir[strlen(dir) - 1] = 0;
        l->rel = rel;
        if (tc_dir_list(dir, list_one, l) < 0) l->full = 1;
        l->rel = before;
    } else if (l->n == MAX_FILES || !(l->v[l->n] = SDL_strdup(rel))) {
        l->full = 1;
    } else l->n++;
    return l->full;
}

/* The folders of root/rel, one after the other. */
static int make_dirs(const char *root, const char *rel)
{
    char p[1400];
    int k = snprintf(p, sizeof p, "%s/%s", root, rel);
    if (k < 0 || k >= (int)sizeof p) return -1;
    for (char *s = p + strlen(root) + 1; (s = strchr(s, '/')); s++) {
        *s = 0;
        int rc = tc_mkdir(p);
        *s = '/';
        if (rc != 0) return -1;
    }
    return 0;
}

/* Puts the files of stage/new in place of those in the root, the program last; the old ones wait in
 * stage/old under numbers and come back if one cannot be put in. 0 on success, -1 all is as it was, -2 not
 * all of it came back. */
static int swap_files(updater *u, const char *stage)
{
    char fresh[1200], from[1400], to[1400], old[1300];
    file_list l;
    memset(&l, 0, sizeof l);
    snprintf(fresh, sizeof fresh, "%s/new", stage);
#ifdef __APPLE__
    l.v[l.n++] = SDL_strdup(PROG);                      /* the bundle whole: its seal covers all of it */
#else
    l.base = fresh;
    l.rel = "";
    if (tc_dir_list(fresh, list_one, &l) < 0) l.full = 1;
    for (int i = 0; i < l.n; i++)
        if (!strcmp(l.v[i], PROG)) {                    /* last */
            char *t = l.v[i];
            l.v[i] = l.v[l.n - 1];
            l.v[l.n - 1] = t;
            break;
        }
#endif
    int rc = l.full || !l.n || !l.v[0] ? -1 : 0, done = 0;
    char *had = SDL_calloc(MAX_FILES, 1);               /* 1: an old one is kept, 2: left out */
    if (!had) rc = -1;
    for (; rc == 0 && done < l.n; done++) {
        const char *f = l.v[done], *at = !strcmp(f, PROG) ? u->prog : f;
        snprintf(from, sizeof from, "%s/%s", fresh, f);
        snprintf(to, sizeof to, "%s/%s", u->root, at);
        snprintf(old, sizeof old, "%s/old/%d", stage, done);
        int there = tc_path_kind(to) != TC_PATH_NONE;
#if !defined(_WIN32) && !defined(__APPLE__)
        /* bin and share may have been copied into ~/.local without the papers beside them: none go there */
        if (!there && !strchr(f, '/')) {
            had[done] = 2;
            continue;
        }
#endif
        if (make_dirs(u->root, at) != 0) rc = -1;
        else if (there && move_file(to, old) != 0) rc = -1;
        else {
            had[done] = (char)there;
            if (move_file(from, to) != 0) rc = there && move_file(old, to) != 0 ? -2 : -1;
        }
        if (rc != 0) break;
    }
    if (rc != 0 && had)
        while (done-- > 0) {                            /* back, the last first */
            if (had[done] == 2) continue;
            const char *f = l.v[done], *at = !strcmp(f, PROG) ? u->prog : f;
            snprintf(from, sizeof from, "%s/%s", fresh, f);
            snprintf(to, sizeof to, "%s/%s", u->root, at);
            snprintf(old, sizeof old, "%s/old/%d", stage, done);
            if (move_file(to, from) != 0 || (had[done] && move_file(old, to) != 0)) rc = -2;
        }
    SDL_free(had);
    for (int i = 0; i < l.n; i++) SDL_free(l.v[i]);
    return rc;
}

/* ---- other programs ---- */

/* Runs one to its end: its exit code (a console program on Windows: always 0, what it made tells), -1 it
 * cannot be started, -2 stopped or out of time. cwd NULL: here. */
static int run(updater *u, const char *const *args, const char *cwd, int timeout_ms, int console, int can_stop)
{
    SDL_PropertiesID p = SDL_CreateProperties();
    SDL_SetPointerProperty(p, SDL_PROP_PROCESS_CREATE_ARGS_POINTER, (void *)args);
    SDL_SetNumberProperty(p, SDL_PROP_PROCESS_CREATE_STDIN_NUMBER, SDL_PROCESS_STDIO_NULL);
    SDL_SetNumberProperty(p, SDL_PROP_PROCESS_CREATE_STDOUT_NUMBER, SDL_PROCESS_STDIO_NULL);
    SDL_SetNumberProperty(p, SDL_PROP_PROCESS_CREATE_STDERR_NUMBER, SDL_PROCESS_STDIO_NULL);
#ifdef _WIN32
    if (console) SDL_SetBooleanProperty(p, SDL_PROP_PROCESS_CREATE_BACKGROUND_BOOLEAN, true);  /* no black window */
#else
    (void)console;
#endif
    if (cwd) SDL_SetStringProperty(p, SDL_PROP_PROCESS_CREATE_WORKING_DIRECTORY_STRING, cwd);
    SDL_Process *pr = SDL_CreateProcessWithProperties(p);
    SDL_DestroyProperties(p);
    if (!pr) return -1;
    int code = -1;
    Uint64 end = SDL_GetTicks() + (Uint64)timeout_ms;
    while (!SDL_WaitProcess(pr, false, &code)) {
        if ((can_stop && stopped(u)) || SDL_GetTicks() > end) {
            SDL_KillProcess(pr, true);                  /* our own child, by its handle */
            SDL_WaitProcess(pr, true, NULL);
            code = -2;
            break;
        }
        SDL_Delay(20);
    }
    SDL_DestroyProcess(pr);
    return code;
}

/* Fetches url as stage/name. curl's exit code, or run's. */
static int fetch(updater *u, const char *stage, const char *url, const char *name, int timeout_ms)
{
    const char *prog = SDL_getenv_unsafe("TAPES_CURL");
    if (!prog || !*prog) prog = "curl";
    const char *proto = u->local ? "=file" : "=https";
#ifdef _WIN32
    const char *out = name, *cwd = stage;               /* plain ASCII whatever the folder is called */
#else
    char full[1300];
    snprintf(full, sizeof full, "%s/%s", stage, name);
    const char *out = full, *cwd = NULL;
#endif
    /* -f: an HTTP error is a failure, not a file; a line that brings nothing for a minute is given up */
    const char *args[] = { prog, "-f", "-L", "-s", "-S", "--proto", proto, "--proto-redir", proto, "--retry", "3",
                           "--connect-timeout", "30", "--speed-limit", "1", "--speed-time", "60", "-o", out, url, NULL };
    return run(u, args, cwd, timeout_ms, 1, 1);
}

static int fetch_failed(updater *u, int code)
{
    switch (code) {
    case -1: case 127: return fail(u, "Tapes cannot download here (curl is missing). Use the download page.");
    case 6: case 7: return fail(u, "GitHub cannot be reached. Is this computer online?");
    case 22: return fail(u, "GitHub did not answer as it should. Try again later, or use the download page.");
    case 23: return fail(u, "The download cannot be written. Is the disk full?");
    case 35: case 51: case 53: case 54: case 58: case 59: case 60: case 77: case 80: case 83: case 90: case 91:
        return fail(u, "The secure connection to GitHub failed. Are the computer's date and time right?");
    default: return fail(u, "The connection to GitHub broke off. Try again.");
    }
}

/* ---- the steps ---- */

/* The package is what GitHub says it is. */
static int package_ok(updater *u, const update_release *r)
{
    enum { BUF = 1 << 18 };
    FILE *f = tc_fopen(u->pkg, "rb");
    unsigned char *buf = f ? malloc(BUF) : NULL;
    int64_t n = 0;
    size_t k;
    char hex[65] = "";
    if (buf) {
        sha256_ctx c;
        uint8_t d[32];
        sha256_init(&c);
        while ((k = fread(buf, 1, BUF, f)) > 0) {
            sha256_update(&c, buf, k);
            n += (int64_t)k;
        }
        sha256_final(&c, d);
        sha256_hex(d, hex);
    }
    free(buf);
    if (f) fclose(f);
    return n == r->size && !strcmp(hex, r->sha256);
}

/* Unpacks the package into stage/new. 0 on success. */
static int unpack(updater *u, const char *stage, const char *file)
{
#if defined(__APPLE__)
    char mnt[1200], from[1300], to[1300];
    (void)file;
    snprintf(mnt, sizeof mnt, "%s/mnt", stage);
    snprintf(from, sizeof from, "%s/" PROG, mnt);
    snprintf(to, sizeof to, "%s/new/" PROG, stage);
    if (tc_mkdir(mnt) != 0) return -1;
    const char *attach[] = { "/usr/bin/hdiutil", "attach", u->pkg, "-nobrowse", "-readonly", "-noautoopen", "-mountpoint",
                             mnt, NULL };
    if (run(u, attach, NULL, 120000, 1, 0) != 0) return -1;
    const char *copy[] = { "/usr/bin/ditto", from, to, NULL };
    int rc = run(u, copy, NULL, 300000, 1, 0);
    const char *detach[] = { "/usr/bin/hdiutil", "detach", mnt, "-force", NULL };
    run(u, detach, NULL, 60000, 1, 0);
    return rc == 0 ? 0 : -1;
#elif defined(_WIN32)
    /* Windows' own tar (10 and newer) reads ZIP too; another one on the PATH may not */
    char tar[400];
    const char *sys = SDL_getenv_unsafe("SystemRoot");
    snprintf(tar, sizeof tar, "%s\\System32\\tar.exe", sys && *sys ? sys : "C:\\Windows");
    const char *args[] = { tar, "-xf", file, "-C", "new", "--strip-components", "1", NULL };
    return run(u, args, stage, 300000, 1, 0) == 0 ? 0 : -1;
#else
    char to[1200];
    (void)file;
    snprintf(to, sizeof to, "%s/new", stage);
    const char *args[] = { "tar", "-xf", u->pkg, "-C", to, "--strip-components=1", NULL };
    return run(u, args, NULL, 300000, 1, 0) == 0 ? 0 : -1;
#endif
}

static int install(updater *u, const char *stage)
{
    char json[1200], url[1400], file[1400];
    set_state(u, UP_LOOKING);
    snprintf(json, sizeof json, "%s/latest.json", stage);
    int rc = fetch(u, stage, u->api, "latest.json", 90000);
    if (stopped(u)) return -1;
    if (rc != 0) return fetch_failed(u, rc);
    size_t n = 0;
    char *text = NULL;
    FILE *f = tc_fopen(json, "rb");
    if (!f) return fetch_failed(u, 6);                  /* curl's code is not known on Windows: most likely offline */
    enum { MAX_JSON = 4 << 20 };
    if ((text = malloc(MAX_JSON + 1))) n = fread(text, 1, MAX_JSON, f);
    fclose(f);
    if (!text) return fail(u, "Out of memory.");
    text[n] = 0;
    update_release r;
    rc = update_parse(text, update_tail(), &r);
    free(text);
    if (rc == -1) return fail(u, "GitHub's answer could not be read. Try again later, or use the download page.");
    SDL_LockMutex(u->mu);
    snprintf(u->st.version, sizeof u->st.version, "%s", r.version);
    SDL_UnlockMutex(u->mu);
    if (update_version_cmp(r.version, u->mine) <= 0) {
        u->end = UP_CURRENT;
        return 0;
    }
    if (rc == -2) return fail(u, "Tapes %s is out, but not for this kind of computer yet. Try again later.", r.version);
    if (rc != 0) return fail(u, "The package of Tapes %s cannot be checked. Use the download page.", r.version);

    snprintf(url, sizeof url, "%s/v%s/%s", u->files, r.version, r.file);
    SDL_LockMutex(u->mu);
    snprintf(u->pkg, sizeof u->pkg, "%s/%s", stage, r.file);
    u->st.total = r.size;
    u->st.state = UP_DOWNLOADING;
    SDL_UnlockMutex(u->mu);
    wake(u);
    rc = fetch(u, stage, url, r.file, 6 * 3600 * 1000);
    if (stopped(u)) return -1;
    if (rc != 0) return fetch_failed(u, rc);
    set_state(u, UP_INSTALLING);
    if (!package_ok(u, &r)) return fail(u, "The download is not complete or is damaged. Try again.");

    snprintf(file, sizeof file, "%s/new", stage);
    if (tc_mkdir(file) != 0 || unpack(u, stage, r.file) != 0)
        return fail(u, "The new version cannot be unpacked. Is the disk full?");
    tc_remove(u->pkg);
    snprintf(file, sizeof file, "%s/new/" PROG PROG_BIN, stage);
    /* it has to start on this computer before anything is touched */
    const char *args[] = { file, "--version", NULL };
    if (tc_path_kind(file) != TC_PATH_FILE || run(u, args, NULL, 90000, 0, 0) != 0)
        return fail(u, "Tapes %s does not start on this computer. This version stays.", r.version);
    rc = swap_files(u, stage);
    if (rc == -2) {
        u->keep = 1;
        return fail(u, "Tapes could not be replaced, nor put back whole: get it again from the download page. Your tapes are safe.");
    }
    if (rc != 0)
        return fail(u, "The system did not let Tapes replace itself. This version stays; use the download page.");
    snprintf(file, sizeof file, "%s/done", stage);      /* what is left here can go (updater_create) */
    f = tc_fopen(file, "wb");
    if (f) fclose(f);
    u->end = UP_DONE;
    return 0;
}

static void clean(updater *u, int only_done)
{
    char stage[1100], p[1200];
    if (!u->root[0]) return;
    snprintf(stage, sizeof stage, "%s/" STAGE, u->root);
    if (tc_path_kind(stage) != TC_PATH_DIR) return;
    snprintf(p, sizeof p, "%s/done", stage);
    int done = tc_path_kind(p) == TC_PATH_FILE;
    if (only_done && !done) return;                     /* perhaps another Tapes is at it right now */
    rm_tree(stage, 0);
    if (done && tc_path_kind(stage) == TC_PATH_DIR) {   /* the old program still runs (Windows): the next time */
        FILE *f = tc_fopen(p, "wb");
        if (f) fclose(f);
    }
}

static int SDLCALL work(void *ud)
{
    updater *u = ud;
    char stage[1100], old[1200];
    snprintf(stage, sizeof stage, "%s/" STAGE, u->root);
    snprintf(old, sizeof old, "%s/old", stage);
    clean(u, 0);
    if (tc_mkdir(stage) != 0 || tc_mkdir(old) != 0)
        fail(u, "Tapes may not write into its own folder. Use the download page.");
    else install(u, stage);
    if (!u->keep) clean(u, 0);
    set_state(u, stopped(u) && u->end != UP_DONE ? UP_IDLE : u->end);
    return 0;
}

/* ---- for the app ---- */

updater *updater_create(const char *version, Uint32 wake_event)
{
    updater *u = calloc(1, sizeof *u);
    if (!u) return NULL;
    u->wake = wake_event;
    u->mu = SDL_CreateMutex();
    snprintf(u->mine, sizeof u->mine, "%s", version);
    snprintf(u->api, sizeof u->api, "%s", API_URL);
    snprintf(u->files, sizeof u->files, "%s", FILES_URL);
    find_root(u);
    clean(u, 1);
    return u;
}

static void join(updater *u)
{
    if (!u->th) return;
    SDL_WaitThread(u->th, NULL);
    u->th = NULL;
}

void updater_destroy(updater *u)
{
    if (!u) return;
    SDL_SetAtomicInt(&u->stop, 1);
    join(u);
    SDL_DestroyMutex(u->mu);
    free(u);
}

const char *updater_cannot(const updater *u) { return u->cannot[0] && !u->demo ? u->cannot : NULL; }

int updater_start(updater *u)
{
    update_status st;
    updater_get(u, &st);
    if (updater_cannot(u) || st.state == UP_LOOKING || st.state == UP_DOWNLOADING || st.state == UP_INSTALLING ||
        st.state == UP_DONE)
        return -1;
    join(u);
    SDL_SetAtomicInt(&u->stop, 0);
    memset(&u->st, 0, sizeof u->st);
    u->pkg[0] = 0;
    u->st.state = UP_LOOKING;
    u->end = UP_IDLE;
    u->keep = 0;
    u->th = SDL_CreateThread(work, "update", u);
    if (!u->th) {
        fail(u, "The update cannot be started: %s", SDL_GetError());
        set_state(u, UP_FAILED);
        return -1;
    }
    return 0;
}

int updater_cancel(updater *u)
{
    update_status st;
    updater_get(u, &st);
    if (!u->th || (st.state != UP_LOOKING && st.state != UP_DOWNLOADING)) return 0;
    SDL_SetAtomicInt(&u->stop, 1);
    join(u);
    return 1;
}

void updater_get(updater *u, update_status *st)
{
    char pkg[sizeof u->pkg];
    SDL_LockMutex(u->mu);
    *st = u->st;
    snprintf(pkg, sizeof pkg, "%s", u->pkg);
    SDL_UnlockMutex(u->mu);
    if (st->state == UP_DOWNLOADING && !u->demo) {
        SDL_PathInfo info;
        st->done = SDL_GetPathInfo(pkg, &info) ? (int64_t)info.size : 0;
        if (st->done > st->total) st->done = st->total;
    }
}

int updater_relaunch(const updater *u, const char *const *args)
{
    const char *v[24];
    char prog[1400];
    int n = 0;
    if (!u->root[0]) return -1;
    snprintf(prog, sizeof prog, "%s/%s", u->root, u->prog);
#ifdef __APPLE__
    v[n++] = "/usr/bin/open";
    v[n++] = "-n";                                      /* another one, though this one has not quite ended */
    v[n++] = prog;
    v[n++] = "--args";
#else
    v[n++] = prog;
#endif
    for (int i = 0; args && args[i] && n < (int)(sizeof v / sizeof *v) - 1; i++) v[n++] = args[i];
    v[n] = NULL;
    SDL_PropertiesID p = SDL_CreateProperties();
    SDL_SetPointerProperty(p, SDL_PROP_PROCESS_CREATE_ARGS_POINTER, v);
    SDL_SetNumberProperty(p, SDL_PROP_PROCESS_CREATE_STDIN_NUMBER, SDL_PROCESS_STDIO_NULL);
    SDL_SetNumberProperty(p, SDL_PROP_PROCESS_CREATE_STDOUT_NUMBER, SDL_PROCESS_STDIO_NULL);
    SDL_SetNumberProperty(p, SDL_PROP_PROCESS_CREATE_STDERR_NUMBER, SDL_PROCESS_STDIO_NULL);
    SDL_SetBooleanProperty(p, SDL_PROP_PROCESS_CREATE_BACKGROUND_BOOLEAN, true);
    SDL_Process *pr = SDL_CreateProcessWithProperties(p);
    SDL_DestroyProperties(p);
    if (!pr) return -1;
    SDL_DestroyProcess(pr);
    return 0;
}

void updater_test(updater *u, const char *root, const char *api_url, const char *files_url)
{
    if (root) {
        snprintf(u->root, sizeof u->root, "%s", root);
        u->cannot[0] = 0;
        clean(u, 1);
    }
    if (api_url) {
        snprintf(u->api, sizeof u->api, "%s", api_url);
        u->local = !strncmp(api_url, "file:", 5);
    }
    if (files_url) snprintf(u->files, sizeof u->files, "%s", files_url);
}

void updater_demo(updater *u, int state, const char *version, int64_t done, int64_t total)
{
    u->demo = 1;
    memset(&u->st, 0, sizeof u->st);
    u->st.state = state;
    snprintf(u->st.version, sizeof u->st.version, "%s", version);
    u->st.done = done;
    u->st.total = total;
}
