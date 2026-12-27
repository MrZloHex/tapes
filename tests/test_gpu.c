/* Speech to text on the graphics card, and the CPU when there is none or it fails.
 *
 * Run several ways by ctest (one way per process: ggml looks for its devices once per process,
 * and a GPU failure lasts until the process ends):
 *   test_gpu              Auto: on the GPU where one is found (else the CPU), the known words of
 *                         jfk.wav; Off: the CPU, the same words.
 *   TAPES_NO_GPU=1        as without a graphics driver: Auto finds none, runs on the CPU, and the
 *                         Vulkan loader is never opened.
 *   test_gpu off-first    the setting Off before speech first runs: the Vulkan loader is never
 *                         opened, also after switching to Auto (looked for at the next start).
 *   test_gpu run-throws   the GPU throws in the middle of a run (a lost device): caught, the run
 *                         done again on the CPU (the segments so far dropped through
 *                         cb.restart), the same words, a notice, the GPU off from then on.
 *   test_gpu run-fails    the same with an error returned instead.
 *   test_gpu load-throws  the GPU throws while loading the model: the CPU, the GPU off.
 *   test_gpu load-fails   the model does not load on the GPU (no room): that model on the CPU,
 *                         and only that one; no notice the second time.
 * Without a GPU the failing ways run on the CPU and check the words only.
 * The words need a model (TAPES_TEST_MODEL); without one that part reports SKIPPED and the rest
 * runs. Each run prints its real-time factor (audio seconds per second of work). */
#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#include <SDL3/SDL.h>

#ifdef _WIN32
#include <windows.h>
#endif

#include "resample.h"
#include "speech.h"
#include "testutil.h"
#include "wav.h"

static double now_s(void) { return (double)SDL_GetTicksNS() / 1e9; }

/* Whether the Vulkan loader is in this process. */
static int loader_in_process(void)
{
#if defined(_WIN32)
    return GetModuleHandleW(L"vulkan-1.dll") != NULL;
#elif defined(__linux__)
    FILE *f = fopen("/proc/self/maps", "r");
    char line[600];
    int in = 0;
    while (f && !in && fgets(line, sizeof line, f)) in = strstr(line, "libvulkan.so") != NULL;
    if (f) fclose(f);
    return in;
#else
    return 0;
#endif
}

static const char *state_name(int st)
{
    switch (st) {
    case SPEECH_GPU_FOUND: return "found";
    case SPEECH_GPU_NONE: return "none";
    case SPEECH_GPU_NOT_BUILT: return "not built";
    case SPEECH_GPU_LOOKING: return "looking";
    case SPEECH_GPU_NOT_LOOKED: return "not looked for";
    case SPEECH_GPU_FAILED: return "failed";
    }
    return "?";
}

/* Lower case ASCII letters and digits, single spaces. */
static char *words_of(const speech_seg *v, size_t n)
{
    size_t cap = 2;
    for (size_t i = 0; i < n; i++) cap += strlen(v[i].text) + 1;
    char *out = malloc(cap);
    size_t o = 0;
    int space = 1;
    for (size_t i = 0; i < n; i++) {
        for (const char *p = v[i].text; *p; p++) {
            unsigned char c = (unsigned char)*p;
            if (isalnum(c) || c >= 0x80) {
                out[o++] = (char)tolower(c);
                space = 0;
            } else if (c != '\'' && !space) {
                out[o++] = ' ';
                space = 1;
            }
        }
        if (!space) {
            out[o++] = ' ';
            space = 1;
        }
    }
    while (o && out[o - 1] == ' ') o--;
    out[o] = 0;
    return out;
}

typedef struct {
    int segs, restarts;             /* segments since the last restart, restarts */
    int working, early;             /* cb.working calls; segments before the first */
} counts;

static void count_seg(void *ud, const speech_seg *s)
{
    (void)s;
    counts *c = ud;
    c->segs++;
    c->early += !c->working;
}

/* whisper has been through the first piece (on the GPU: its shaders are built): once a run, before any
 * segment, also when the run starts again on the CPU */
static void count_working(void *ud) { ((counts *)ud)->working++; }

static void count_restart(void *ud)
{
    counts *c = ud;
    c->segs = 0;
    c->restarts++;
}

/* Transcribes jfk.wav with m, checks the words; returns them (malloc'd, NULL on failure). */
static char *run_jfk(speech_model *m, const float *pcm, int64_t n, const char *what, counts *c, size_t *n_out)
{
    c->working = c->early = 0;
    speech_cb cb = { NULL, count_seg, NULL, c, 0, count_restart, count_working };
    speech_seg *segs = NULL;
    size_t ns = 0;
    char lang[16], err[400];
    double t0 = now_s();
    int rc = speech_run(m, pcm, n, "en", TAPES_TEST_VAD, speech_threads(), &cb, &segs, &ns, lang, sizeof lang,
                        err, sizeof err);
    double took = now_s() - t0;
    CHECK(rc == SPEECH_OK);
    CHECK(c->working == 1 && c->early == 0);
    char *t = rc == SPEECH_OK ? words_of(segs, ns) : NULL;
    double audio = (double)n / SPEECH_RATE;
    printf("%s, ended on %s: %.1f s of audio in %.2f s (%.1f x real time)\n  \"%s\"\n", what, speech_model_device(m),
           audio, took, audio / (took > 0 ? took : 1e-9), t ? t : err);
    CHECK(t && strstr(t, "ask not what your country can do for you"));
    CHECK(t && strstr(t, "what you can do for your country"));
    if (n_out) *n_out = ns;
    speech_segs_free(segs, ns);
    return t;
}

/* Loads the model (as the app's transcription does) and runs it; the device in device. */
static char *jfk(const char *model, const float *pcm, int64_t n, const char *what, char *device, size_t cap)
{
    char err[400];
    double t0 = now_s();
    speech_model *m = speech_load(model, err, sizeof err);
    CHECK(m != NULL);
    if (!m) {
        printf("%s: cannot load %s: %s\n", what, model, err);
        return NULL;
    }
    printf("%s: loaded on %s in %.2f s\n", what, speech_model_device(m), now_s() - t0);
    counts c = { 0 };
    char *t = run_jfk(m, pcm, n, what, &c, NULL);
    snprintf(device, cap, "%s", speech_model_device(m));
    speech_free(m);
    return t;
}

int main(int argc, char **argv)
{
    const char *mode = argc > 1 ? argv[1] : "";
    int off_first = !strcmp(mode, "off-first");
    const char *hide = getenv("TAPES_NO_GPU");
    int hidden = hide && hide[0] && strcmp(hide, "0");
    const char *model = getenv("TAPES_TEST_MODEL");
    if (!SDL_Init(0)) return 1;

    /* nothing opened before speech first runs */
    char name[200];
    CHECK(speech_gpu_peek(name, sizeof name) == SPEECH_GPU_LOOKING || speech_gpu_peek(name, sizeof name) ==
                                                                          SPEECH_GPU_NOT_BUILT);
    CHECK(!loader_in_process());
    CHECK(speech_gpu_get() == SPEECH_GPU_AUTO);

    if (off_first) {
        speech_gpu_set(SPEECH_GPU_OFF);
        CHECK(speech_gpu_get() == SPEECH_GPU_OFF);
    }
    int st = speech_gpu_find(name, sizeof name);
    printf("graphics card: %s%s%s%s\n", state_name(st), name[0] ? " (" : "", name, name[0] ? ")" : "");
    CHECK(speech_gpu_peek(NULL, 0) == st);
    int built = st != SPEECH_GPU_NOT_BUILT;
    if (built && (off_first || hidden)) {
        CHECK(st == (off_first && !hidden ? SPEECH_GPU_NOT_LOOKED : SPEECH_GPU_NONE));
        CHECK(!name[0]);
        CHECK(!loader_in_process());
    }
    if (st == SPEECH_GPU_FOUND) CHECK(name[0] != 0);
    else CHECK(!name[0]);
    char dev[200];
    CHECK(speech_gpu_device_for("ggml-base.bin", dev, sizeof dev) == (st == SPEECH_GPU_FOUND));
    CHECK(!strcmp(dev, st == SPEECH_GPU_FOUND ? name : "CPU"));

    if (!model || !*model) {
        printf("SKIPPED (model part): no whisper model; set TAPES_TEST_MODEL=/path/ggml-base.bin to run it\n");
        TEST_DONE();
    }

    float *x = NULL, *pcm = NULL;
    int64_t nx = 0, n = 0;
    int sr = 0;
    if (wav_read(TAPES_TEST_JFK, &x, &nx, &sr) != TC_OK) {
        printf("cannot read %s\n", TAPES_TEST_JFK);
        return 1;
    }
    CHECK(resample_16k(x, nx, sr, &pcm, &n) == TC_OK);
    free(x);
    int gpu_expected = st == SPEECH_GPU_FOUND;
    const char *file = strrchr(model, '/');
    file = file ? file + 1 : model;
    char err[400], msg[500];
    unsigned g0 = speech_gpu_failures(NULL, 0);

    if (off_first) {
        /* Off from the start, then Auto: still the CPU, and the loader stays closed */
        char *t = jfk(model, pcm, n, "Off", dev, sizeof dev);
        CHECK(!strcmp(dev, "CPU"));
        free(t);
        speech_gpu_set(SPEECH_GPU_AUTO);
        t = jfk(model, pcm, n, "Auto after Off", dev, sizeof dev);
        CHECK(!strcmp(dev, "CPU"));
        free(t);
        CHECK(speech_gpu_find(name, sizeof name) == (built ? SPEECH_GPU_NOT_LOOKED : SPEECH_GPU_NOT_BUILT));
        CHECK(!loader_in_process());
    } else if (!strcmp(mode, "run-throws") || !strcmp(mode, "run-fails")) {
        /* the GPU fails in the middle of a run: the run again on the CPU, nothing ends the process */
        speech_model *m = speech_load(model, err, sizeof err);
        CHECK(m != NULL);
        if (m) {
            CHECK(!strcmp(speech_model_device(m), gpu_expected ? name : "CPU"));
            speech_gpu_fail_next(!strcmp(mode, "run-throws") ? SPEECH_GPU_TEST_RUN_THROWS : SPEECH_GPU_TEST_RUN_FAILS);
            counts c = { 0 };
            size_t ns = 0;
            free(run_jfk(m, pcm, n, mode, &c, &ns));
            CHECK(!strcmp(speech_model_device(m), "CPU"));
            /* the segments came once each after the restart */
            CHECK(c.restarts == (gpu_expected ? 1 : 0) && c.segs == (int)ns);
            CHECK(speech_model_current(m));               /* the CPU is where it belongs now */
            speech_free(m);
        }
        if (gpu_expected) {
            CHECK(speech_gpu_failures(msg, sizeof msg) == g0 + 1);
            printf("notice: %s\n", msg);
            CHECK(strstr(msg, "CPU") != NULL && strstr(msg, "test") != NULL);
            CHECK(speech_gpu_find(name, sizeof name) == SPEECH_GPU_FAILED && name[0]);
            CHECK(speech_gpu_device_for("ggml-other.bin", dev, sizeof dev) == 0 && !strcmp(dev, "CPU"));
        }
        char *t = jfk(model, pcm, n, "the next load", dev, sizeof dev);
        CHECK(!strcmp(dev, "CPU"));
        free(t);
    } else if (!strcmp(mode, "load-throws")) {
        speech_gpu_fail_next(SPEECH_GPU_TEST_LOAD_THROWS);
        char *t = jfk(model, pcm, n, mode, dev, sizeof dev);
        CHECK(!strcmp(dev, "CPU"));
        free(t);
        if (gpu_expected) {
            CHECK(speech_gpu_failures(msg, sizeof msg) == g0 + 1);
            printf("notice: %s\n", msg);
            CHECK(strstr(msg, "test") != NULL);
            CHECK(speech_gpu_find(name, sizeof name) == SPEECH_GPU_FAILED);
        }
    } else if (!strcmp(mode, "load-fails")) {
        /* no room for it on the GPU: this model on the CPU, the GPU stays for the others */
        speech_gpu_fail_next(SPEECH_GPU_TEST_LOAD_FAILS);
        char *t = jfk(model, pcm, n, mode, dev, sizeof dev);
        CHECK(!strcmp(dev, "CPU"));
        free(t);
        if (gpu_expected) {
            CHECK(speech_gpu_failures(msg, sizeof msg) == g0 + 1);
            printf("notice: %s\n", msg);
            CHECK(strstr(msg, file) != NULL && strstr(msg, "CPU") != NULL);
            CHECK(speech_gpu_find(name, sizeof name) == SPEECH_GPU_FOUND);
            CHECK(speech_gpu_device_for(file, dev, sizeof dev) == 0 && !strcmp(dev, "CPU"));
            CHECK(speech_gpu_device_for("ggml-other.bin", dev, sizeof dev) == 1 && !strcmp(dev, name));
        }
        /* loaded again: the CPU at once, no second notice, and current there */
        speech_model *m = speech_load(model, err, sizeof err);
        CHECK(m && !strcmp(speech_model_device(m), "CPU") && speech_model_current(m));
        if (m) speech_free(m);
        CHECK(speech_gpu_failures(NULL, 0) == g0 + (gpu_expected ? 1 : 0));
    } else {
        /* Auto: on the GPU found (or the CPU) */
        char *auto_words = jfk(model, pcm, n, "Auto", dev, sizeof dev);
        CHECK(!strcmp(dev, gpu_expected ? name : "CPU"));
        if (hidden) CHECK(!loader_in_process());

        /* Off: the CPU, the same words; a model loaded on the GPU is no longer current */
        speech_model *m = speech_load(model, err, sizeof err);
        CHECK(m != NULL);
        speech_gpu_set(SPEECH_GPU_OFF);
        CHECK(m && speech_model_current(m) == !gpu_expected);
        CHECK(speech_gpu_device_for(file, dev, sizeof dev) == 0 && !strcmp(dev, "CPU"));
        char *off_words = jfk(model, pcm, n, "Off", dev, sizeof dev);
        CHECK(!strcmp(dev, "CPU"));
        if (auto_words && off_words && strcmp(auto_words, off_words))
            printf("note: the GPU and the CPU wrote different words (each has the known ones)\n");
        speech_gpu_set(SPEECH_GPU_AUTO);
        CHECK(m && speech_model_current(m));
        if (m) speech_free(m);
        CHECK(speech_gpu_failures(NULL, 0) == g0);
        free(auto_words);
        free(off_words);
    }
    free(pcm);
    SDL_Quit();
    TEST_DONE();
}
