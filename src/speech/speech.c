#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE                /* sysctlbyname next to _POSIX_C_SOURCE */
#endif
#include "speech.h"

#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <pthread.h>
#include <unistd.h>
#endif
#ifdef __APPLE__
#include <sys/sysctl.h>
#include <sys/types.h>
#endif

#ifdef TAPES_NEEDS_AVX2
#ifdef _MSC_VER
#include <intrin.h>
#else
#include <cpuid.h>
#endif
#endif

#include "tcfile.h"
#include "whisper.h"
#include "guard.h"
#ifdef TAPES_GPU_VULKAN
#include "vkload.h"
#endif

struct speech_model {
    struct whisper_context *ctx;
    char file[256];
    char path[1100];
    int on_gpu;                         /* the context runs on the GPU */
    int lost;                           /* ctx is a lost GPU's: not freed (to_cpu) */
    struct whisper_vad_context *vad;    /* loaded on first use */
    char vad_path[1100];
    int vad_win;                        /* its window, samples */
};

/* whisper.cpp and ggml report through one global log hook: keep quiet, but
 * remember the last error for the messages here. The live draft and the
 * transcription run whisper on two threads at once: each keeps its own. */
#if defined(_MSC_VER) && !defined(__clang__)
#define TC_THREAD_LOCAL __declspec(thread)
#else
#define TC_THREAD_LOCAL _Thread_local
#endif
static TC_THREAD_LOCAL char last_error[300];

static void on_log(enum ggml_log_level level, const char *text, void *ud)
{
    (void)ud;
    if (level != GGML_LOG_LEVEL_ERROR || !text) return;
    snprintf(last_error, sizeof last_error, "%s", text);
    size_t n = strlen(last_error);
    while (n && (last_error[n - 1] == '\n' || last_error[n - 1] == ' ')) last_error[--n] = 0;
}

static void quiet(void)
{
    whisper_log_set(on_log, NULL);
    last_error[0] = 0;
}

int speech_logical_cores(void)
{
    long n = 0;
#ifdef _WIN32
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    n = (long)si.dwNumberOfProcessors;
#elif defined(_SC_NPROCESSORS_ONLN)
    n = sysconf(_SC_NPROCESSORS_ONLN);
#endif
    return n < 1 ? 1 : n > 4096 ? 4096 : (int)n;
}

#if defined(__linux__)
static long read_long(const char *path)
{
    FILE *f = fopen(path, "r");
    long v = -1;
    if (f) {
        if (fscanf(f, "%ld", &v) != 1) v = -1;
        fclose(f);
    }
    return v;
}
#endif

int speech_physical_cores(void)
{
    int n = 0;
#if defined(_WIN32)
    DWORD len = 0;
    GetLogicalProcessorInformation(NULL, &len);
    SYSTEM_LOGICAL_PROCESSOR_INFORMATION *v = len ? malloc(len) : NULL;
    if (v && GetLogicalProcessorInformation(v, &len))
        for (DWORD i = 0; i < len / sizeof *v; i++) n += v[i].Relationship == RelationProcessorCore;
    free(v);
#elif defined(__APPLE__)
    int c = 0;
    size_t sz = sizeof c;
    if (sysctlbyname("hw.physicalcpu", &c, &sz, NULL, 0) == 0) n = c;
#elif defined(__linux__)
    /* distinct (package, core) pairs of the online processors */
    long conf = sysconf(_SC_NPROCESSORS_CONF);
    if (conf > 0 && conf <= 4096) {
        long *seen = malloc((size_t)conf * 2 * sizeof *seen);
        for (long c = 0; seen && c < conf; c++) {
            char path[96];
            snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%ld/online", c);
            if (read_long(path) == 0) continue;                  /* offline (cpu0 has no file) */
            snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%ld/topology/core_id", c);
            long core = read_long(path);
            snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%ld/topology/physical_package_id", c);
            long pkg = read_long(path);
            if (core < 0) continue;
            int dup = 0;
            for (int k = 0; k < n && !dup; k++) dup = seen[2 * k] == pkg && seen[2 * k + 1] == core;
            if (!dup) {
                seen[2 * n] = pkg;
                seen[2 * n + 1] = core;
                n++;
            }
        }
        free(seen);
    }
#endif
    if (n < 1) n = speech_logical_cores() / 2;      /* not told: assume two threads per core */
    return n < 1 ? 1 : n;
}

int speech_threads(void)
{
    int n = speech_physical_cores();
    return n > 8 ? 8 : n;
}

static const char *base_name(const char *path)
{
    const char *b = path;
    for (const char *p = path; *p; p++)
        if (*p == '/' || *p == '\\') b = p + 1;
    return b;
}

/* whisper.cpp reads models through this, from a file opened with tc_fopen:
 * its own file opening takes the ANSI code page on Windows with MinGW, which
 * fails for names outside it. */
static size_t file_read(void *ctx, void *out, size_t n) { return fread(out, 1, n, (FILE *)ctx); }
static bool file_eof(void *ctx) { return feof((FILE *)ctx) != 0; }
static void file_keep(void *ctx) { (void)ctx; }          /* closed by the caller */

/* A model's context through guard_init (guard.h); NULL with why in err (*threw: it threw). */
static struct whisper_context *init_model(const char *path, struct whisper_context_params cp, int test, int *threw,
                                          char *err, size_t cap)
{
    *threw = 0;
    if (err && cap) err[0] = 0;
    FILE *f = tc_fopen(path, "rb");
    if (!f) return NULL;
    whisper_model_loader ld = { f, file_read, file_eof, file_keep };
    struct whisper_context *ctx = guard_init(&ld, cp, test, threw, err, cap);
    fclose(f);
    if (!ctx && err && cap && !err[0]) snprintf(err, cap, "%s", last_error);
    return ctx;
}

static struct whisper_vad_context *init_vad(const char *path, struct whisper_vad_context_params vp)
{
    FILE *f = tc_fopen(path, "rb");
    if (!f) return NULL;
    whisper_model_loader ld = { f, file_read, file_eof, file_keep };
    struct whisper_vad_context *ctx = whisper_vad_init_with_params(&ld, vp);
    fclose(f);
    return ctx;
}

/* ---- the graphics card ----
 *
 * ggml sets up its backends once per process, the first time anything asks for them: the GPU is
 * looked for then (gpu_look, before whisper.cpp is first used: every model goes through
 * speech_load). look_lock is held while looking (it opens the graphics driver, which takes a
 * moment); state_lock only ever briefly, so the UI thread never waits on the driver. */

#ifdef _WIN32
typedef SRWLOCK gpu_mutex;
#define GPU_MUTEX_INIT SRWLOCK_INIT
static void mutex_take(gpu_mutex *mu) { AcquireSRWLockExclusive(mu); }
static void mutex_give(gpu_mutex *mu) { ReleaseSRWLockExclusive(mu); }
#else
typedef pthread_mutex_t gpu_mutex;
#define GPU_MUTEX_INIT PTHREAD_MUTEX_INITIALIZER
static void mutex_take(gpu_mutex *mu) { pthread_mutex_lock(mu); }
static void mutex_give(gpu_mutex *mu) { pthread_mutex_unlock(mu); }
#endif
static gpu_mutex look_lock = GPU_MUTEX_INIT, state_lock = GPU_MUTEX_INIT;   /* taken in this order */

#if defined(TAPES_GPU_VULKAN)
#define GPU_API " (Vulkan)"
#elif defined(TAPES_GPU_METAL)
#define GPU_API " (Metal)"
#endif

#define TOO_BIG_MAX 8

/* look_lock: set once, before gpu_ready */
static int gpu_looked;                  /* the backends are set up */
static int gpu_allowed;                 /* ... with the GPU allowed (Auto then, not hidden) */
static int gpu_hidden;                  /* TAPES_NO_GPU, or speech_cannot */
static char gpu_name[160];              /* the device whisper takes, "" none */
static ggml_backend_dev_t gpu_dev;      /* ... and its ggml device */
/* state_lock */
static int gpu_ready;                   /* the above are set */
static int gpu_mode = SPEECH_GPU_AUTO;
static int gpu_failed;                  /* it failed: the CPU from then on */
static char too_big[TOO_BIG_MAX][256];  /* model files that would not load on it: the CPU for them */
static int n_too_big;
static unsigned gpu_fail_gen;
static char gpu_fail_msg[500];
static int gpu_test;                    /* speech_gpu_fail_next */

/* ---- the processor ---- */

#ifdef TAPES_NEEDS_AVX2
static void cpu_leaf(unsigned leaf, unsigned r[4])
{
#ifdef _MSC_VER
    __cpuidex((int *)r, (int)leaf, 0);
#else
    __cpuid_count(leaf, 0, r[0], r[1], r[2], r[3]);
#endif
}

/* What ggml is built with (CMakeLists.txt: AVX, AVX2, FMA, F16C, BMI2), and a system that keeps the
 * AVX registers. */
static int cpu_has_all(void)
{
    const unsigned c1 = 1u << 12 | 1u << 27 | 1u << 28 | 1u << 29;      /* FMA, OSXSAVE, AVX, F16C */
    const unsigned b7 = 1u << 5 | 1u << 8;                              /* AVX2, BMI2 */
    unsigned r[4], xcr0;
    cpu_leaf(0, r);
    if (r[0] < 7) return 0;
    cpu_leaf(1, r);
    if ((r[2] & c1) != c1) return 0;
#ifdef _MSC_VER
    xcr0 = (unsigned)_xgetbv(0);
#else
    unsigned hi;
    __asm__ volatile("xgetbv" : "=a"(xcr0), "=d"(hi) : "c"(0));
    (void)hi;
#endif
    if ((xcr0 & 6) != 6) return 0;
    cpu_leaf(7, r);
    return (r[1] & b7) == b7;
}
#else
static int cpu_has_all(void) { return 1; }      /* built for this computer, or not x86-64 */
#endif

const char *speech_cannot(void)
{
    static const char *why;
    static int known;                   /* state_lock */
    mutex_take(&state_lock);
    if (!known) {
        const char *none = getenv("TAPES_NO_AVX2");
        if ((none && none[0] && strcmp(none, "0")) || !cpu_has_all())
            why = "Speech to text cannot run on this computer: its processor lacks AVX2";
#if defined(__APPLE__) && defined(__x86_64__)
        /* Rosetta: an Apple chip running the package for Intel Macs */
        int rosetta = 0;
        size_t n = sizeof rosetta;
        if (why && sysctlbyname("sysctl.proc_translated", &rosetta, &n, NULL, 0) == 0 && rosetta)
            why = "This is Tapes for Intel Macs: speech to text on this Mac needs the macOS-arm64 one";
#endif
        known = 1;
    }
    const char *w = why;
    mutex_give(&state_lock);
    return w;
}

static int mode_now(void)
{
    mutex_take(&state_lock);
    int m = gpu_mode;
    mutex_give(&state_lock);
    return m;
}

/* look_lock held */
static void gpu_look(void)
{
    if (gpu_looked) return;
    gpu_looked = 1;
    /* TAPES_NO_GPU (tests): as if there were no graphics driver at all */
    const char *hide = getenv("TAPES_NO_GPU");
    gpu_hidden = hide && hide[0] && strcmp(hide, "0");
    if (speech_cannot()) {              /* not a call into ggml */
        gpu_hidden = 1;
        mutex_take(&state_lock);
        gpu_ready = 1;
        mutex_give(&state_lock);
        return;
    }
    gpu_allowed = mode_now() == SPEECH_GPU_AUTO && !gpu_hidden;
#ifdef TAPES_GPU_VULKAN
    vkload_allow(gpu_allowed);
#endif
#if defined(TAPES_GPU_METAL) && !defined(_WIN32)
    /* ggml makes its Metal devices as it sets up (and calls setenv: speech_gpu_early); none when
     * the GPU is not to be used */
    if (!gpu_allowed) setenv("GGML_METAL_DEVICES", "0", 1);
#endif
    quiet();
    /* the first call sets the backends up (Vulkan: opens the loader, lists the devices) */
    size_t n = ggml_backend_dev_count();
#ifdef GPU_API
    for (size_t i = 0; gpu_allowed && i < n; i++) {
        ggml_backend_dev_t d = ggml_backend_dev_get(i);
        enum ggml_backend_dev_type t = ggml_backend_dev_type(d);
        if (t != GGML_BACKEND_DEVICE_TYPE_GPU && t != GGML_BACKEND_DEVICE_TYPE_IGPU) continue;
        /* the first one, as whisper.cpp takes (gpu_device 0) */
        const char *desc = ggml_backend_dev_description(d);
        snprintf(gpu_name, sizeof gpu_name, "%.140s" GPU_API, desc && desc[0] ? desc : ggml_backend_dev_name(d));
        gpu_dev = d;
        break;
    }
#else
    (void)n;
#endif
    mutex_take(&state_lock);
    gpu_ready = 1;
    mutex_give(&state_lock);
}

static void look(void)
{
    mutex_take(&look_lock);
    gpu_look();
    mutex_give(&look_lock);
}

void speech_gpu_early(void)
{
#ifdef TAPES_GPU_METAL
    look();
#endif
}

static int gpu_state(char *name, size_t cap)
{
    if (name && cap) name[0] = 0;
#ifndef GPU_API
    return SPEECH_GPU_NOT_BUILT;
#else
    mutex_take(&state_lock);
    int st = !gpu_ready ? SPEECH_GPU_LOOKING
           : !gpu_allowed ? (gpu_hidden ? SPEECH_GPU_NONE : SPEECH_GPU_NOT_LOOKED)
           : !gpu_name[0] ? SPEECH_GPU_NONE
           : gpu_failed ? SPEECH_GPU_FAILED : SPEECH_GPU_FOUND;
    if ((st == SPEECH_GPU_FOUND || st == SPEECH_GPU_FAILED) && name && cap) snprintf(name, cap, "%s", gpu_name);
    mutex_give(&state_lock);
    return st;
#endif
}

void speech_gpu_set(int mode)
{
    mutex_take(&state_lock);
    gpu_mode = mode == SPEECH_GPU_OFF ? SPEECH_GPU_OFF : SPEECH_GPU_AUTO;
    mutex_give(&state_lock);
}

int speech_gpu_get(void) { return mode_now(); }

int speech_gpu_find(char *name, size_t cap)
{
    look();
    return gpu_state(name, cap);
}

int speech_gpu_peek(char *name, size_t cap) { return gpu_state(name, cap); }

unsigned speech_gpu_failures(char *msg, size_t cap)
{
    mutex_take(&state_lock);
    unsigned g = gpu_fail_gen;
    if (msg && cap) snprintf(msg, cap, "%s", gpu_fail_msg);
    mutex_give(&state_lock);
    return g;
}

void speech_gpu_fail_next(int how)
{
    mutex_take(&state_lock);
    gpu_test = how;
    mutex_give(&state_lock);
}

/* The test asked for, if it is one of these two; it is then used up. */
static int take_test(int a, int b)
{
    mutex_take(&state_lock);
    int t = gpu_test == a || gpu_test == b ? gpu_test : 0;
    if (t) gpu_test = 0;
    mutex_give(&state_lock);
    return t;
}

/* state_lock held */
static int is_too_big(const char *file)
{
    for (int i = 0; i < n_too_big; i++)
        if (!strcmp(too_big[i], file)) return 1;
    return 0;
}

/* The card failed: the CPU for everything until the process ends. */
static void gpu_fail(const char *what, const char *why)
{
    mutex_take(&state_lock);
    gpu_failed = 1;
    gpu_fail_gen++;
    snprintf(gpu_fail_msg, sizeof gpu_fail_msg, "the graphics card (%.120s) %s%s%.150s: speech to text runs on the "
             "CPU until Tapes starts again", gpu_name, what, why && why[0] ? ": " : "", why ? why : "");
    mutex_give(&state_lock);
}

/* A model would not load on the card (no room for it, say): that model on the CPU, the rest
 * stays on the card. */
static void gpu_too_big(const char *file, const char *why)
{
    mutex_take(&state_lock);
    if (!is_too_big(file)) {
        if (n_too_big == TOO_BIG_MAX) {
            memmove(too_big[0], too_big[1], sizeof too_big[0] * (TOO_BIG_MAX - 1));
            n_too_big--;
        }
        snprintf(too_big[n_too_big++], sizeof too_big[0], "%s", file);
        gpu_fail_gen++;
        snprintf(gpu_fail_msg, sizeof gpu_fail_msg, "%.100s could not be loaded on the graphics card (%.120s)%s%.150s: "
                 "it runs on the CPU", file, gpu_name, why && why[0] ? ": " : "", why ? why : "");
    }
    mutex_give(&state_lock);
}

/* Whether a model of this file goes to the GPU now. */
static int gpu_wanted(const char *file)
{
    look();                             /* also with the GPU Off: ggml must not open the driver then */
    mutex_take(&state_lock);
    int on = gpu_mode == SPEECH_GPU_AUTO && !gpu_failed && !is_too_big(file);
    mutex_give(&state_lock);
    return on && gpu_allowed && gpu_name[0];
}

int speech_gpu_device_for(const char *file_name, char *out, size_t cap)
{
    mutex_take(&state_lock);
    int on = gpu_ready && gpu_allowed && gpu_name[0] && gpu_mode == SPEECH_GPU_AUTO && !gpu_failed &&
             !is_too_big(file_name ? file_name : "");
    snprintf(out, cap, "%s", on ? gpu_name : "CPU");
    mutex_give(&state_lock);
    return on;
}

speech_model *speech_load(const char *path, char *err, size_t cap)
{
    if (speech_cannot()) {
        snprintf(err, cap, "%s", speech_cannot());
        return NULL;
    }
    if (!path || !path[0]) {
        snprintf(err, cap, "no model file given");
        return NULL;
    }
    const char *name = base_name(path);
    FILE *f = tc_fopen(path, "rb");
    if (!f) {
        snprintf(err, cap, "cannot open the model file %s", path);
        return NULL;
    }
    unsigned char magic[4] = { 0 };
    size_t got = fread(magic, 1, 4, f);
    fclose(f);
    /* ggml whisper files start with the 32-bit little-endian 0x67676d6c */
    if (got != 4 || magic[0] != 0x6c || magic[1] != 0x6d || magic[2] != 0x67 || magic[3] != 0x67) {
        snprintf(err, cap, "%s is not a whisper model (a ggml .bin file)", name);
        return NULL;
    }
    speech_model *m = calloc(1, sizeof *m);
    if (!m) {
        snprintf(err, cap, "out of memory");
        return NULL;
    }
    snprintf(m->file, sizeof m->file, "%s", name);
    snprintf(m->path, sizeof m->path, "%s", path);
    struct whisper_context_params cp = whisper_context_default_params();
    cp.use_gpu = false;                 /* its default is true */
    char why[300] = "";
    int threw = 0;
    if (gpu_wanted(name)) {
        int test = take_test(SPEECH_GPU_TEST_LOAD_FAILS, SPEECH_GPU_TEST_LOAD_THROWS);
        quiet();
        /* whisper.cpp goes on on the CPU, saying nothing, when the device's backend cannot be
         * made: tried first, so the device shown is the one used */
        if (!guard_dev_check(gpu_dev, &threw, why, sizeof why)) {
            gpu_fail(threw ? "failed" : "could not be opened", why);
        } else {
            cp.use_gpu = true;
            if (test == SPEECH_GPU_TEST_LOAD_FAILS) snprintf(why, sizeof why, "test: no room for it");
            else m->ctx = init_model(path, cp, test == SPEECH_GPU_TEST_LOAD_THROWS, &threw, why, sizeof why);
            if (!m->ctx && threw) gpu_fail("failed while loading a model", why);
        }
    }
    int gpu = m->ctx != NULL;
    if (!m->ctx) {
        int gpu_tried = cp.use_gpu && !threw;
        quiet();
        cp.use_gpu = false;
        char cpu_why[300];
        int cpu_threw;
        m->ctx = init_model(path, cp, 0, &cpu_threw, cpu_why, sizeof cpu_why);
        /* the card's fault only when the CPU loads it (else it is the file's) */
        if (m->ctx && gpu_tried) gpu_too_big(name, why);
        if (!m->ctx) snprintf(why, sizeof why, "%s", cpu_why);
    }
    if (!m->ctx) {
        snprintf(err, cap, "%s could not be loaded%s%s", name, why[0] ? ": " : "", why);
        free(m);
        return NULL;
    }
    m->on_gpu = gpu;
    return m;
}

void speech_free(speech_model *m)
{
    if (!m) return;
    if (m->vad) whisper_vad_free(m->vad);
    if (!m->lost) whisper_free(m->ctx);
    free(m);
}

const char *speech_model_file(const speech_model *m) { return m->file; }

const char *speech_model_device(const speech_model *m)
{
    /* the name is set once, before any model is on the GPU */
    return m->on_gpu ? gpu_name : "CPU";
}

int speech_model_current(const speech_model *m) { return gpu_wanted(m->file) == m->on_gpu; }

/* After a failed run on the GPU: the model again, on the CPU. 0 if it would not load. lost: the
 * card threw (a lost device): its context is left as it is, as freeing it can throw again where
 * nothing catches it (a destructor); the memory goes when the process ends. */
static int to_cpu(speech_model *m, int lost)
{
    if (lost) m->lost = 1;
    quiet();
    struct whisper_context_params cp = whisper_context_default_params();
    cp.use_gpu = false;
    char why[300];
    int threw;
    struct whisper_context *c = init_model(m->path, cp, 0, &threw, why, sizeof why);
    if (!c) return 0;
    if (!m->lost) whisper_free(m->ctx);
    m->ctx = c;
    m->on_gpu = 0;
    m->lost = 0;
    return 1;
}

/* ---- non-speech text ---- */

/* Decodes one UTF-8 sequence; returns its length (1 for a stray byte: overlong
 * forms, surrogates, values past U+10FFFF and truncated sequences are stray). */
static int utf8_next(const unsigned char *p, const unsigned char *end, uint32_t *cp)
{
    if (p[0] < 0x80) { *cp = p[0]; return 1; }
    int n = p[0] >= 0xC2 && p[0] <= 0xDF ? 2 : p[0] >= 0xE0 && p[0] <= 0xEF ? 3 : p[0] >= 0xF0 && p[0] <= 0xF4 ? 4 : 1;
    if (n == 1 || end - p < n) { *cp = 0xFFFD; return 1; }
    uint32_t c = p[0] & (0x3F >> (n - 1));
    for (int i = 1; i < n; i++) {
        if ((p[i] & 0xC0) != 0x80) { *cp = 0xFFFD; return 1; }
        c = (c << 6) | (p[i] & 0x3F);
    }
    if ((n == 3 && c < 0x800) || (n == 4 && (c < 0x10000 || c > 0x10FFFF)) || (c >= 0xD800 && c <= 0xDFFF)) {
        *cp = 0xFFFD;
        return 1;
    }
    *cp = c;
    return n;
}

/* Letters and digits of any script count as words; punctuation, spaces and
 * music signs do not. */
int speech_word_char(uint32_t c)
{
    if (c < 0x80) return (c >= '0' && c <= '9') || ((c | 32) >= 'a' && (c | 32) <= 'z');
    if (c >= 0x80 && c <= 0xBF) return 0;            /* Latin-1 punctuation and signs */
    if (c == 0xD7 || c == 0xF7) return 0;
    if (c >= 0x2000 && c <= 0x2BFF) return 0;        /* punctuation, symbols, arrows, music */
    if (c >= 0x3000 && c <= 0x303F) return 0;        /* CJK punctuation */
    if (c >= 0xFE30 && c <= 0xFE4F) return 0;
    if (c >= 0xFF00 && c <= 0xFF0F) return 0;        /* fullwidth punctuation */
    if (c >= 0x1F000) return 0;                      /* emoji and pictographs */
    return c != 0xFFFD;
}

char *speech_clean_text(const char *text)
{
    if (!text) return NULL;
    const char *a = text, *b = text + strlen(text);
    while (a < b && (unsigned char)*a <= ' ') a++;
    while (b > a && (unsigned char)b[-1] <= ' ') b--;

    /* any word outside [..], (..) and *..*? */
    int square = 0, round = 0, star = 0, words = 0;
    for (const unsigned char *p = (const unsigned char *)a; p < (const unsigned char *)b && !words;) {
        uint32_t c;
        p += utf8_next(p, (const unsigned char *)b, &c);
        if (c == '[') square++;
        else if (c == ']') square -= square > 0;
        else if (c == '(') round++;
        else if (c == ')') round -= round > 0;
        else if (c == '*') star = !star;
        else if (!square && !round && !star && speech_word_char(c)) words = 1;
    }
    if (!words) return NULL;
    size_t n = (size_t)(b - a);
    char *out = malloc(n + 1);
    if (!out) return NULL;
    memcpy(out, a, n);
    out[n] = 0;
    return out;
}

/* ---- languages ---- */

int speech_lang_count(void) { return whisper_lang_max_id() + 1; }
const char *speech_lang_code(int i) { return whisper_lang_str(i); }
const char *speech_lang_name(int i) { return whisper_lang_str_full(i); }
/* The pinned release (whisper_version() says "-dev" for release tarballs). */
const char *speech_engine_version(void) { return TAPES_WHISPER_VERSION; }

int speech_lang_find(const char *code)
{
    if (!code || !code[0]) return -1;
    for (int i = 0; i < speech_lang_count(); i++) {
        const char *c = whisper_lang_str(i);
        if (c && !strcmp(c, code)) return i;
    }
    return -1;
}

/* ---- finding the speech ----
 *
 * whisper.cpp can run Silero VAD inside whisper_full, but there it can be
 * neither stopped nor followed (about 12 s for a 45-minute note). So the same
 * detector runs here through whisper.cpp's VAD API, a piece at a time; the
 * speech spans come from its probabilities with whisper.cpp's own rules
 * (whisper_vad_segments_from_probs, default parameters), and whisper_full then
 * gets only the speech, as it would with params.vad. */

#define VAD_SHARE 10                /* percent of the progress for finding the speech */
#define VAD_THRESHOLD 0.5f
#define VAD_MIN_SPEECH (SPEECH_RATE * 250 / 1000)
#define VAD_MIN_SILENCE (SPEECH_RATE * 100 / 1000)
#define VAD_PAD (SPEECH_RATE * 30 / 1000)
#define VAD_MERGE_GAP (SPEECH_RATE * 200 / 1000)
#define VAD_OVERLAP (SPEECH_RATE / 10)   /* extra audio after each span but the last */
#define VAD_GAP (SPEECH_RATE / 10)       /* silence put between spans ... */
#define VAD_LONG_GAP SPEECH_RATE         /* ... or this much where the speaker paused for ... */
#define VAD_LONG_PAUSE (2 * SPEECH_RATE) /* ... at least this long: whisper then ends its
                                            segment there, and the times stay close */
#define VAD_PIECE_WINDOWS 1024           /* detector windows per abort check */

typedef struct { int64_t a, b; } span;

typedef struct {
    const speech_cb *cb;
    int64_t len_ms;
    int worked;                     /* cb->working called */
    int seen;                       /* whisper segments looked at */
    int64_t last_t0;
    speech_seg *v;
    size_t n, cap;
    int oom;
    /* processed (speech only) -> original sample positions, increasing */
    int64_t *kp, *ko;
    size_t nk;
} run_state;

static int want_abort(const run_state *rs) { return rs->cb && rs->cb->abort && rs->cb->abort(rs->cb->ud); }

/* whisper has been through the first piece of the audio: said once. */
static void worked(run_state *rs)
{
    if (rs->worked) return;
    rs->worked = 1;
    if (rs->cb && rs->cb->working) rs->cb->working(rs->cb->ud);
}

static void report(const run_state *rs, int pct)
{
    if (rs->cb && rs->cb->progress) rs->cb->progress(rs->cb->ud, pct < 0 ? 0 : pct > 100 ? 100 : pct);
}

static int span_push(span **v, size_t *n, size_t *cap, int64_t a, int64_t b)
{
    if (*n == *cap) {
        size_t nc = *cap ? *cap * 2 : 64;
        span *nv = realloc(*v, nc * sizeof *nv);
        if (!nv) return -1;
        *v = nv;
        *cap = nc;
    }
    (*v)[*n].a = a;
    (*v)[*n].b = b;
    (*n)++;
    return 0;
}

/* whisper.cpp's whisper_vad_segments_from_probs with its default parameters
 * (no maximum speech length), in samples. */
static int spans_from_probs(const float *probs, int64_t np, int win, int64_t n_audio, span **out, size_t *nout)
{
    span *v = NULL;
    size_t n = 0, cap = 0;
    float neg = VAD_THRESHOLD - 0.15f;
    int in_speech = 0, has_cur = 0;
    int64_t temp_end = 0, cur_start = 0, length = np * win;
    for (int64_t i = 0; i < np; i++) {
        float pr = probs[i];
        int64_t at = (int64_t)win * i;
        if (pr >= VAD_THRESHOLD && temp_end) temp_end = 0;
        if (pr >= VAD_THRESHOLD && !in_speech) {
            in_speech = has_cur = 1;
            cur_start = at;
            continue;
        }
        if (pr < neg && in_speech) {
            if (!temp_end) temp_end = at;
            if (at - temp_end < VAD_MIN_SILENCE) continue;
            if (temp_end - cur_start > VAD_MIN_SPEECH && span_push(&v, &n, &cap, cur_start, temp_end)) goto oom;
            temp_end = 0;
            in_speech = has_cur = 0;
        }
    }
    if (has_cur && length - cur_start > VAD_MIN_SPEECH && span_push(&v, &n, &cap, cur_start, length)) goto oom;

    /* merge close neighbours, drop what is still too short */
    size_t k = 0;
    for (size_t i = 0; i < n; i++) {
        if (k && v[i].a - v[k - 1].b < VAD_MERGE_GAP) v[k - 1].b = v[i].b;
        else v[k++] = v[i];
    }
    n = k;
    k = 0;
    for (size_t i = 0; i < n; i++)
        if (v[i].b - v[i].a >= VAD_MIN_SPEECH) v[k++] = v[i];
    n = k;

    /* padding: split small gaps, pad the rest */
    for (size_t i = 0; i < n; i++) {
        if (i == 0) v[i].a = v[i].a > VAD_PAD ? v[i].a - VAD_PAD : 0;
        if (i + 1 < n) {
            int64_t gap = v[i + 1].a - v[i].b;
            if (gap < 2 * VAD_PAD) {
                v[i].b += gap / 2;
                v[i + 1].a = v[i + 1].a > gap / 2 ? v[i + 1].a - gap / 2 : 0;
            } else {
                v[i].b = v[i].b + VAD_PAD < length ? v[i].b + VAD_PAD : length;
                v[i + 1].a = v[i + 1].a > VAD_PAD ? v[i + 1].a - VAD_PAD : 0;
            }
        } else {
            v[i].b = v[i].b + VAD_PAD < length ? v[i].b + VAD_PAD : length;
        }
        if (v[i].b > n_audio) v[i].b = n_audio;
    }
    *out = v;
    *nout = n;
    return 0;
oom:
    free(v);
    return -1;
}

/* The detector's window in samples, measured once: whisper.cpp gives one
 * probability per window and does not say how long a window is. */
static int vad_window(struct whisper_vad_context *vc)
{
    enum { PROBE = 1 << 16 };
    float *z = calloc(PROBE, sizeof *z);
    int win = 0;
    if (z && whisper_vad_detect_speech(vc, z, PROBE)) {
        int k = whisper_vad_n_probs(vc);
        if (k > 0 && PROBE % k == 0) win = PROBE / k;
    }
    free(z);
    whisper_vad_reset_state(vc);
    return win;
}

/* Speech spans of pcm. SPEECH_OK, SPEECH_CANCELLED or SPEECH_FAILED (err). */
static int find_speech(speech_model *m, const char *vad, const float *pcm, int64_t n, run_state *rs,
                       span **out, size_t *nout, char *err, size_t cap)
{
    *out = NULL;
    *nout = 0;
    if (!m->vad || strcmp(m->vad_path, vad)) {
        if (m->vad) whisper_vad_free(m->vad);
        m->vad_path[0] = 0;
        struct whisper_vad_context_params vp = whisper_vad_default_context_params();
        vp.use_gpu = false;
        m->vad = init_vad(vad, vp);
        m->vad_win = m->vad ? vad_window(m->vad) : 0;
        if (!m->vad || m->vad_win <= 0) {
            snprintf(err, cap, "the speech detector %s could not be loaded%s%s", base_name(vad),
                     last_error[0] ? ": " : "", last_error);
            if (m->vad) whisper_vad_free(m->vad);
            m->vad = NULL;
            return SPEECH_FAILED;
        }
        snprintf(m->vad_path, sizeof m->vad_path, "%s", vad);
    }
    int win = m->vad_win;
    int64_t np = (n + win - 1) / win, piece = (int64_t)win * VAD_PIECE_WINDOWS;
    float *probs = malloc((size_t)(np > 0 ? np : 1) * sizeof *probs);
    if (!probs) {
        snprintf(err, cap, "out of memory");
        return SPEECH_FAILED;
    }
    whisper_vad_reset_state(m->vad);
    int64_t got = 0;
    for (int64_t at = 0; at < n; at += piece) {
        if (want_abort(rs)) {
            free(probs);
            return SPEECH_CANCELLED;
        }
        int64_t len = n - at < piece ? n - at : piece;
        if (!whisper_vad_detect_speech_no_reset(m->vad, pcm + at, (int)len)) {
            free(probs);
            snprintf(err, cap, "finding the speech failed%s%s", last_error[0] ? ": " : "", last_error);
            return SPEECH_FAILED;
        }
        int k = whisper_vad_n_probs(m->vad);
        if (k > np - got) k = (int)(np - got);
        memcpy(probs + got, whisper_vad_probs(m->vad), (size_t)k * sizeof *probs);
        got += k;
        report(rs, (int)((at + len) * VAD_SHARE / n));
    }
    int rc = spans_from_probs(probs, got, win, n, out, nout);
    free(probs);
    if (rc) {
        snprintf(err, cap, "out of memory");
        return SPEECH_FAILED;
    }
    return SPEECH_OK;
}

/* Builds the speech-only audio whisper gets (spans with a little overlap and
 * silence between them, as whisper.cpp does; a longer silence for long pauses)
 * and the knots that map its positions back to the original. */
static int64_t gap_after(const span *v, size_t nv, size_t i)
{
    if (i + 1 >= nv) return 0;
    return v[i + 1].a - v[i].b >= VAD_LONG_PAUSE ? VAD_LONG_GAP : VAD_GAP;
}

static float *gather(const float *pcm, int64_t n, const span *v, size_t nv, run_state *rs, int64_t *n_out)
{
    int64_t total = 0;
    for (size_t i = 0; i < nv; i++) {
        int64_t b = i + 1 < nv ? v[i].b + VAD_OVERLAP : v[i].b;
        total += (b < n ? b : n) - v[i].a + gap_after(v, nv, i);
    }
    float *y = malloc((size_t)(total > 0 ? total : 1) * sizeof *y);
    rs->kp = malloc((nv * 2 + 1) * sizeof *rs->kp);
    rs->ko = malloc((nv * 2 + 1) * sizeof *rs->ko);
    if (!y || !rs->kp || !rs->ko) {
        free(y);
        return NULL;
    }
    int64_t off = 0;
    rs->nk = 0;
    for (size_t i = 0; i < nv; i++) {
        int64_t a = v[i].a, b = i + 1 < nv ? v[i].b + VAD_OVERLAP : v[i].b;
        if (b > n) b = n;
        if (i + 1 < nv && b > v[i + 1].a) b = v[i + 1].a;   /* never past the next span */
        memcpy(y + off, pcm + a, (size_t)(b - a) * sizeof *y);
        rs->kp[rs->nk] = off;                      /* sample for sample inside a span */
        rs->ko[rs->nk++] = a;
        rs->kp[rs->nk] = off + (b - a);
        rs->ko[rs->nk++] = b;
        off += b - a;
        int64_t gap = gap_after(v, nv, i);         /* stands for the silence */
        memset(y + off, 0, (size_t)gap * sizeof *y);
        off += gap;
    }
    *n_out = off;
    return y;
}

/* Position in the speech-only audio (samples) -> original (samples). */
static int64_t to_original(const run_state *rs, int64_t x)
{
    if (!rs->nk) return x;
    if (x <= rs->kp[0]) return rs->ko[0];
    if (x >= rs->kp[rs->nk - 1]) return rs->ko[rs->nk - 1];
    size_t lo = 0, hi = rs->nk - 1;                /* kp[lo] <= x < kp[hi] */
    while (hi - lo > 1) {
        size_t mid = (lo + hi) / 2;
        if (rs->kp[mid] <= x) lo = mid;
        else hi = mid;
    }
    int64_t dp = rs->kp[hi] - rs->kp[lo];
    return dp ? rs->ko[lo] + (x - rs->kp[lo]) * (rs->ko[hi] - rs->ko[lo]) / dp : rs->ko[lo];
}

/* ---- transcription ---- */

char *speech_unsure(const char *raw, const char *text, size_t lead, const char *const *tok, const float *p, int n)
{
    return speech_unsure_at(raw, text, lead, tok, p, n, SPEECH_UNSURE_P);
}

char *speech_unsure_at(const char *raw, const char *text, size_t lead, const char *const *tok, const float *p,
                       int n, float threshold)
{
    if (!(threshold > 0 && threshold < 1)) threshold = SPEECH_UNSURE_P;
    if (!raw || !text || n <= 0) return NULL;
    size_t rl = strlen(raw), tl = strlen(text), pos = 0;
    if (lead + tl > rl || memcmp(raw + lead, text, tl)) return NULL;
    /* the lowest probability of the tokens over each byte of text */
    float *low = malloc((tl + 1) * sizeof *low);
    if (!low) return NULL;
    for (size_t k = 0; k < tl; k++) low[k] = 1;
    for (int j = 0; j < n; j++) {
        size_t len = strlen(tok[j]);
        if (pos + len > rl || memcmp(raw + pos, tok[j], len)) {
            free(low);
            return NULL;                        /* they do not spell the text: nothing is said */
        }
        for (size_t b = pos; b < pos + len; b++)
            if (b >= lead && b - lead < tl && p[j] < low[b - lead]) low[b - lead] = p[j];
        pos += len;
    }
    /* the words (runs between spaces), each as unsure as its least sure byte */
    char *out = NULL;
    size_t on = 0, cap = 0;
    for (size_t a = 0; a < tl;) {
        while (a < tl && (unsigned char)text[a] <= ' ') a++;
        size_t b = a;
        float m = 1;
        int word = 0;
        while (b < tl && (unsigned char)text[b] > ' ') {
            unsigned char c = (unsigned char)text[b];
            if (c >= 0x80 || (c >= '0' && c <= '9') || ((c | 0x20) >= 'a' && (c | 0x20) <= 'z')) {
                word = 1;
                if (low[b] < m) m = low[b];
            }
            b++;
        }
        if (b > a && word && m < threshold) {
            char part[48];
            int k = snprintf(part, sizeof part, "%s%zu:%zu", on ? "," : "", a, b - a);
            if (on + (size_t)k + 1 > cap) {
                size_t nc = cap ? cap * 2 : 64;
                while (nc < on + (size_t)k + 1) nc *= 2;
                char *nv = realloc(out, nc);
                if (!nv) break;
                out = nv;
                cap = nc;
            }
            memcpy(out + on, part, (size_t)k + 1);
            on += (size_t)k;
        }
        a = b;
    }
    free(low);
    return out;
}

/* The unsure words of segment i (speech_unsure) from its tokens. */
static char *unsure_of(struct whisper_context *ctx, struct whisper_state *st, int i, const char *raw, const char *text,
                       float threshold)
{
    int nt = st ? whisper_full_n_tokens_from_state(st, i) : whisper_full_n_tokens(ctx, i);
    if (nt <= 0) return NULL;
    const char **tok = malloc((size_t)nt * sizeof *tok);
    float *p = malloc((size_t)nt * sizeof *p);
    char *out = NULL;
    if (tok && p) {
        whisper_token eot = whisper_token_eot(ctx);
        int n = 0;
        for (int j = 0; j < nt; j++) {
            whisper_token id = st ? whisper_full_get_token_id_from_state(st, i, j) : whisper_full_get_token_id(ctx, i, j);
            if (id >= eot) continue;                    /* timestamps and the like are not in the text */
            tok[n] = st ? whisper_full_get_token_text_from_state(ctx, st, i, j) : whisper_full_get_token_text(ctx, i, j);
            p[n] = st ? whisper_full_get_token_p_from_state(st, i, j) : whisper_full_get_token_p(ctx, i, j);
            if (!tok[n]) break;
            n++;
        }
        const char *a = raw;
        while (*a && (unsigned char)*a <= ' ') a++;
        out = speech_unsure_at(raw, text, (size_t)(a - raw), tok, p, n, threshold);
    }
    free(tok);
    free(p);
    return out;
}

/* Segment i of the run: from the state the callbacks see, or (st NULL) from the
 * context's own state, which is the one whisper_full uses. */
static void take(run_state *rs, struct whisper_context *ctx, struct whisper_state *st, int i)
{
    const char *raw = st ? whisper_full_get_segment_text_from_state(st, i) : whisper_full_get_segment_text(ctx, i);
    char *text = speech_clean_text(raw);
    if (!text) return;
    /* centiseconds of the speech-only audio -> ms of the note, in order, inside it */
    int64_t c0 = st ? whisper_full_get_segment_t0_from_state(st, i) : whisper_full_get_segment_t0(ctx, i);
    int64_t c1 = st ? whisper_full_get_segment_t1_from_state(st, i) : whisper_full_get_segment_t1(ctx, i);
    int64_t t0 = to_original(rs, c0 * (SPEECH_RATE / 100)) * 1000 / SPEECH_RATE;
    int64_t t1 = to_original(rs, c1 * (SPEECH_RATE / 100)) * 1000 / SPEECH_RATE;
    if (t0 < rs->last_t0) t0 = rs->last_t0;
    if (t0 > rs->len_ms) t0 = rs->len_ms;
    if (t1 < t0) t1 = t0;
    if (t1 > rs->len_ms) t1 = rs->len_ms;
    if (rs->n == rs->cap) {
        size_t nc = rs->cap ? rs->cap * 2 : 64;
        speech_seg *nv = realloc(rs->v, nc * sizeof *nv);
        if (!nv) {
            free(text);
            rs->oom = 1;
            return;
        }
        rs->v = nv;
        rs->cap = nc;
    }
    speech_seg *s = &rs->v[rs->n++];
    s->t0_ms = t0;
    s->t1_ms = t1;
    s->text = text;
    s->unsure = unsure_of(ctx, st, i, raw, text, rs->cb ? rs->cb->unsure_p : 0);
    rs->last_t0 = t0;
    if (rs->cb && rs->cb->segment) rs->cb->segment(rs->cb->ud, s);
}

static void on_segment(struct whisper_context *ctx, struct whisper_state *st, int n_new, void *ud)
{
    run_state *rs = ud;
    (void)n_new;
    int total = whisper_full_n_segments_from_state(st);
    worked(rs);
    for (; rs->seen < total; rs->seen++) take(rs, ctx, st, rs->seen);
}

static void on_progress(struct whisper_context *ctx, struct whisper_state *st, int pct, void *ud)
{
    (void)ctx;
    (void)st;
    if (pct > 0) worked(ud);            /* whisper says where it is before each window: past the first one */
    report(ud, VAD_SHARE + pct * (100 - VAD_SHARE) / 100);
}

static bool on_encoder_begin(struct whisper_context *ctx, struct whisper_state *st, void *ud)
{
    (void)ctx;
    (void)st;
    return !want_abort(ud);
}

static bool on_abort(void *ud) { return want_abort(ud); }

void speech_segs_free(speech_seg *v, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        free(v[i].text);
        free(v[i].unsure);
    }
    free(v);
}

static int finish(run_state *rs, int rc, speech_seg **segs, size_t *n_segs)
{
    free(rs->kp);
    free(rs->ko);
    if (rc == SPEECH_OK) {
        *segs = rs->v;
        *n_segs = rs->n;
    } else {
        speech_segs_free(rs->v, rs->n);
    }
    return rc;
}

#define DRAFT_CTX_MIN 400           /* encoder frames (8 s) a draft always looks at */

static int run(speech_model *m, const float *pcm, int64_t n, const char *lang, const char *vad,
               int threads, const speech_cb *cb, speech_seg **segs, size_t *n_segs,
               char *lang_out, size_t lang_cap, char *err, size_t err_cap, int draft)
{
    *segs = NULL;
    *n_segs = 0;
    if (lang_out && lang_cap) lang_out[0] = 0;
    if (err && err_cap) err[0] = 0;
    if (!m || (n > 0 && !pcm) || n < 0) {
        snprintf(err, err_cap, "nothing to transcribe");
        return SPEECH_FAILED;
    }
    if (n > INT_MAX) {
        snprintf(err, err_cap, "the note is too long to transcribe in one piece");
        return SPEECH_FAILED;
    }
    int autolang = !lang || !lang[0] || !strcmp(lang, "auto");
    if (!autolang && speech_lang_find(lang) < 0) {
        snprintf(err, err_cap, "unknown language \"%s\"", lang);
        return SPEECH_FAILED;
    }
    if (vad) {
        FILE *f = tc_fopen(vad, "rb");
        if (!f) {
            snprintf(err, err_cap, "the speech detector file is missing: %s", vad);
            return SPEECH_FAILED;
        }
        fclose(f);
    }

    run_state rs;
    memset(&rs, 0, sizeof rs);
    rs.cb = cb;
    rs.len_ms = n * 1000 / SPEECH_RATE;
    quiet();

    /* only the speech goes to whisper */
    const float *audio = pcm;
    float *speech = NULL;
    int64_t n_audio = n;
    if (vad && n > 0) {
        span *v;
        size_t nv;
        int rc = find_speech(m, vad, pcm, n, &rs, &v, &nv, err, err_cap);
        if (rc != SPEECH_OK) return finish(&rs, rc, segs, n_segs);
        speech = nv ? gather(pcm, n, v, nv, &rs, &n_audio) : NULL;
        free(v);
        if (nv && !speech) {
            snprintf(err, err_cap, "out of memory");
            return finish(&rs, SPEECH_FAILED, segs, n_segs);
        }
        if (!nv) {                                 /* nothing was said */
            report(&rs, 100);
            if (!autolang) snprintf(lang_out, lang_cap, "%s", lang);
            return finish(&rs, SPEECH_OK, segs, n_segs);
        }
        audio = speech;
    }

    struct whisper_full_params p = whisper_full_default_params(WHISPER_SAMPLING_GREEDY);
    p.n_threads = threads > 0 ? threads : speech_threads();
    p.translate = false;
    p.print_special = p.print_progress = p.print_realtime = p.print_timestamps = false;
    p.language = autolang ? "auto" : lang;
    p.detect_language = false;
    p.suppress_nst = true;               /* no "(music)"-like tokens in the first place */
    p.new_segment_callback = on_segment;
    p.new_segment_callback_user_data = &rs;
    p.progress_callback = on_progress;
    p.progress_callback_user_data = &rs;
    p.encoder_begin_callback = on_encoder_begin;
    p.encoder_begin_callback_user_data = &rs;
    p.abort_callback = on_abort;
    p.abort_callback_user_data = &rs;
    p.vad = false;                       /* done above */
    if (draft) {
        /* a short piece: the encoder looks at the piece (50 frames a second and
         * a margin, never fewer than DRAFT_CTX_MIN: a smaller window makes it loop)
         * instead of a full 30 s window, no fallback passes, and no text carried
         * over from an earlier piece */
        int64_t ctx = n_audio * 50 / SPEECH_RATE + 64;
        if (ctx < DRAFT_CTX_MIN) ctx = DRAFT_CTX_MIN;
        p.audio_ctx = ctx < 1500 ? (int)ctx : 0;
        /* and a loop ends after a few repeats: about 6 tokens a second (timestamps
         * included) and a margin. whisper.cpp counts it per decoder pass over the
         * window, and a piece takes one or two passes */
        p.max_tokens = (int)(n_audio * 6 / SPEECH_RATE) + 8;
        p.temperature_inc = 0.0f;
        p.no_context = true;
    }

    int rc = 0;
    char why[300] = "";
    if (n_audio > 0 && !want_abort(&rs)) {
        int test = m->on_gpu ? take_test(SPEECH_GPU_TEST_RUN_THROWS, SPEECH_GPU_TEST_RUN_FAILS) : 0;
        int threw = 0;
        rc = test == SPEECH_GPU_TEST_RUN_FAILS ? -1
           : guard_full(m->ctx, p, audio, (int)n_audio, test == SPEECH_GPU_TEST_RUN_THROWS, &threw, why, sizeof why);
        if (rc != 0 && !threw) snprintf(why, sizeof why, "%s", test ? "test: it failed" : last_error);
        if (rc != 0 && m->on_gpu && !want_abort(&rs)) {
            /* failed on the graphics card: the whole run again on the CPU, the segments so far
             * dropped (cb->restart). A throw (a lost device) leaves the card alone from now on,
             * as does a failure the CPU then does not have. */
            int thrown = threw;
            if (thrown) gpu_fail("failed", why);
            speech_segs_free(rs.v, rs.n);
            rs.v = NULL;
            rs.n = rs.cap = 0;
            rs.seen = 0;
            rs.last_t0 = 0;
            rs.oom = 0;
            if (cb && cb->restart) cb->restart(cb->ud);
            char gpu_why[300];
            snprintf(gpu_why, sizeof gpu_why, "%s", why);
            if (to_cpu(m, thrown && test != SPEECH_GPU_TEST_RUN_THROWS)) {
                quiet();
                rc = guard_full(m->ctx, p, audio, (int)n_audio, 0, &threw, why, sizeof why);
                if (rc != 0 && !threw) snprintf(why, sizeof why, "%s", last_error);
                if (rc == 0 && !thrown) gpu_fail("failed", gpu_why);
            }
        }
    }
    free(speech);
    if (want_abort(&rs)) return finish(&rs, SPEECH_CANCELLED, segs, n_segs);
    if (rc != 0 || rs.oom) {
        if (rs.oom) snprintf(err, err_cap, "out of memory");
        else snprintf(err, err_cap, "transcription failed%s%s", why[0] ? ": " : "", why);
        return finish(&rs, SPEECH_FAILED, segs, n_segs);
    }
    if (n_audio > 0) worked(&rs);       /* a window without a segment in it */
    /* segments the callback did not report (none, normally) */
    int total = n_audio > 0 ? whisper_full_n_segments(m->ctx) : 0;
    for (; rs.seen < total && !rs.oom; rs.seen++) take(&rs, m->ctx, NULL, rs.seen);
    if (rs.oom) {
        snprintf(err, err_cap, "out of memory");
        return finish(&rs, SPEECH_FAILED, segs, n_segs);
    }
    report(&rs, 100);
    if (lang_out && lang_cap) {
        const char *used = !autolang ? lang : rs.n ? whisper_lang_str(whisper_full_lang_id(m->ctx)) : "";
        snprintf(lang_out, lang_cap, "%s", used ? used : "");
    }
    return finish(&rs, SPEECH_OK, segs, n_segs);
}

int speech_run(speech_model *m, const float *pcm, int64_t n, const char *lang, const char *vad,
               int threads, const speech_cb *cb, speech_seg **segs, size_t *n_segs,
               char *lang_out, size_t lang_cap, char *err, size_t err_cap)
{
    return run(m, pcm, n, lang, vad, threads, cb, segs, n_segs, lang_out, lang_cap, err, err_cap, 0);
}

int speech_run_draft(speech_model *m, const float *pcm, int64_t n, const char *lang, const char *vad,
                     int threads, const speech_cb *cb, speech_seg **segs, size_t *n_segs,
                     char *lang_out, size_t lang_cap, char *err, size_t err_cap)
{
    return run(m, pcm, n, lang, vad, threads, cb, segs, n_segs, lang_out, lang_cap, err, err_cap, 1);
}
