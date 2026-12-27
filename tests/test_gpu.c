/* Speech to text on the graphics card, and the CPU when there is none or it fails.
 *
 * Run three ways by ctest (one way per process: ggml looks for its devices once per process):
 *   test_gpu            Auto: on the GPU where one is found (else the CPU), the known words of
 *                       jfk.wav; Off: the CPU, the same words; a run failing on the GPU: again on
 *                       the CPU, the same words, and the GPU left alone from then on.
 *   TAPES_NO_GPU=1      as without a graphics driver: Auto finds none, runs on the CPU, and the
 *                       Vulkan loader is never opened.
 *   test_gpu off-first  the setting Off before speech first runs: the Vulkan loader is never
 *                       opened, also after switching to Auto (looked for at the next start).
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

/* Loads the model (as the app's transcription does), transcribes jfk.wav, checks the words;
 * returns them (malloc'd, NULL on failure) and the device it ran on. */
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
    double load_s = now_s() - t0;
    speech_seg *segs = NULL;
    size_t ns = 0;
    char lang[16];
    t0 = now_s();
    int rc = speech_run(m, pcm, n, "en", TAPES_TEST_VAD, speech_threads(), NULL, &segs, &ns, lang, sizeof lang,
                        err, sizeof err);
    double took = now_s() - t0;
    snprintf(device, cap, "%s", speech_model_device(m));
    CHECK(rc == SPEECH_OK);
    char *t = rc == SPEECH_OK ? words_of(segs, ns) : NULL;
    double audio = (double)n / SPEECH_RATE;
    printf("%s on %s: load %.2f s, %.1f s of audio in %.2f s (%.1f x real time)\n  \"%s\"\n", what, device, load_s,
           audio, took, audio / (took > 0 ? took : 1e-9), t ? t : err);
    CHECK(t && strstr(t, "ask not what your country can do for you"));
    CHECK(t && strstr(t, "what you can do for your country"));
    speech_segs_free(segs, ns);
    speech_free(m);
    return t;
}

int main(int argc, char **argv)
{
    int off_first = argc > 1 && !strcmp(argv[1], "off-first");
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

    char dev[200];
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
        free(pcm);
        SDL_Quit();
        TEST_DONE();
    }

    /* Auto: on the GPU found (or the CPU) */
    char *auto_words = jfk(model, pcm, n, "Auto", dev, sizeof dev);
    CHECK(!strcmp(dev, gpu_expected ? name : "CPU"));
    if (hidden) CHECK(!loader_in_process());

    /* Off: the CPU, the same words; a model loaded on the GPU is no longer current */
    char err[400];
    speech_model *m = speech_load(model, err, sizeof err);
    CHECK(m != NULL);
    speech_gpu_set(SPEECH_GPU_OFF);
    CHECK(m && speech_model_current(m) == !gpu_expected);
    char *off_words = jfk(model, pcm, n, "Off", dev, sizeof dev);
    CHECK(!strcmp(dev, "CPU"));
    if (auto_words && off_words && strcmp(auto_words, off_words))
        printf("note: the GPU and the CPU wrote different words (each has the known ones)\n");
    speech_gpu_set(SPEECH_GPU_AUTO);
    CHECK(m && speech_model_current(m));
    if (m) speech_free(m);

    /* a run failing on the GPU: the same run on the CPU, a notice, the CPU from then on */
    if (gpu_expected) {
        unsigned g0 = speech_gpu_failures(NULL, 0);
        speech_gpu_fail_next();
        char *fb = jfk(model, pcm, n, "Auto, the GPU failing", dev, sizeof dev);
        CHECK(!strcmp(dev, "CPU"));
        char msg[400];
        CHECK(speech_gpu_failures(msg, sizeof msg) == g0 + 1);
        printf("notice: %s\n", msg);
        CHECK(strstr(msg, "CPU") != NULL);
        CHECK(speech_gpu_find(name, sizeof name) == SPEECH_GPU_FAILED && name[0]);
        free(fb);
        char *after = jfk(model, pcm, n, "Auto after the failure", dev, sizeof dev);
        CHECK(!strcmp(dev, "CPU"));
        free(after);
    }
    free(auto_words);
    free(off_words);
    free(pcm);
    SDL_Quit();
    TEST_DONE();
}
