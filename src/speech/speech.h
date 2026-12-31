/* Speech to text with whisper.cpp, in this process and synchronous: the caller
 * owns the threading (the app's transcription worker, or tapes-cli).
 *
 * A model is a ggml whisper file (ggml-base.bin, ggml-large-v3-turbo-q5_0.bin...).
 * Before decoding, whisper.cpp's own speech detector (Silero VAD, ggml) keeps
 * only the parts with a voice in them, so silence and tape hiss are not turned
 * into invented text; segments that are only a non-speech tag ("[BLANK_AUDIO]",
 * "(music)") are dropped as well. */
#ifndef SPEECH_SPEECH_H
#define SPEECH_SPEECH_H

#include <stddef.h>
#include <stdint.h>

#define SPEECH_RATE 16000            /* the audio speech_run takes: mono float */

enum { SPEECH_OK = 0, SPEECH_CANCELLED = 1, SPEECH_FAILED = -1 };

typedef struct speech_model speech_model;

typedef struct {
    int64_t t0_ms, t1_ms;            /* within the audio given, t0 <= t1, in order */
    char *text;                      /* UTF-8, trimmed */
    char *unsure;                    /* the words whisper was unsure of: byte ranges of text, "start:len,..."
                                        (malloc'd; NULL none) */
} speech_seg;

/* All optional; they are called on the thread that runs speech_run. */
typedef struct {
    void (*progress)(void *ud, int percent);            /* 0..100 */
    void (*segment)(void *ud, const speech_seg *seg);    /* each kept segment, as it comes */
    int (*abort)(void *ud);                              /* nonzero: stop soon */
    void *ud;
    float unsure_p;     /* a word is unsure under this probability (speech_unsure_at); 0: SPEECH_UNSURE_P */
    void (*restart)(void *ud);  /* the run starts again (on the CPU, after the GPU failed): the
                                   segments given so far are dropped, they come again */
    void (*working)(void *ud);  /* whisper has been through the first piece of the audio, once a run (on
                                   a graphics card its shaders are built by then: the first run of a
                                   model there takes a while before it, 13-54 s with Vulkan); not when
                                   nothing was said (the speech detector found nothing) */
} speech_cb;

/* Threads for whisper: the physical cores, at most 8. More (the hyperthreads)
 * measured slower, and leaving them free keeps the UI responsive. */
int speech_threads(void);
int speech_physical_cores(void);    /* where the system says; else logical / 2, at least 1 */
int speech_logical_cores(void);

/* Why speech to text cannot run on this computer, as a sentence without its full stop; NULL when it
 * can. The packages' whisper.cpp is built for processors with AVX2 (TAPES_PORTABLE_CPU) and would
 * end the program on another one, also while only looking for the graphics card: there nothing here
 * calls it, speech_load says this and speech_gpu_find finds none. TAPES_NO_AVX2=1 (tests): as if
 * the processor had none. */
const char *speech_cannot(void);

/* ---- the graphics card ----
 * whisper runs on the GPU where the build has a GPU backend (Metal on Apple silicon, Vulkan on
 * Windows and Linux), the setting is Auto and a device is found; else on the CPU. Every model
 * size, live text's too: each measured faster there, even on an integrated GPU (docs/manual.md).
 * A model that will not load on the GPU (no room for it) runs on the CPU, the others stay on the
 * GPU. A run that fails there, or anything the GPU throws (a lost device: caught, guard.h), runs
 * again on the CPU and leaves the GPU alone until the process ends. Each says why in
 * speech_gpu_failures. */
enum { SPEECH_GPU_AUTO = 0, SPEECH_GPU_OFF = 1 };
/* For the models loaded after this (speech_model_current says which are not). Vulkan: Off before
 * speech first runs leaves the graphics driver unopened for the whole process. Metal: Off before
 * speech_gpu_early makes no Metal device. */
void speech_gpu_set(int mode);
int speech_gpu_get(void);
/* On the main thread at startup, after speech_gpu_set and before other threads use speech: on
 * macOS ggml sets Metal up here (it calls setenv while doing so, which must not race with getenv
 * on another thread). Elsewhere nothing. */
void speech_gpu_early(void);

enum {
    SPEECH_GPU_FOUND,               /* name: the device, "AMD Radeon Graphics (RADV RENOIR) (Vulkan)" */
    SPEECH_GPU_NONE,                /* no device (no driver, no Vulkan) */
    SPEECH_GPU_NOT_BUILT,           /* this build has no GPU backend */
    SPEECH_GPU_LOOKING,             /* not looked for yet (speech_gpu_peek) */
    SPEECH_GPU_NOT_LOOKED,          /* the setting was Off when speech first ran: looked for at the next start */
    SPEECH_GPU_FAILED               /* name: the device; it failed, the CPU until the process ends */
};
/* Looks for the device once per process (opens the graphics driver: not on the UI thread).
 * Fills name ("" when there is none) and returns SPEECH_GPU_*. */
int speech_gpu_find(char *name, size_t cap);
/* The same without looking or waiting: SPEECH_GPU_LOOKING until it has been looked for. */
int speech_gpu_peek(char *name, size_t cap);
/* What a model of this file runs on when loaded now, without looking: the GPU's name (returns 1)
 * or "CPU" (0; also while not looked for yet). */
int speech_gpu_device_for(const char *file_name, char *out, size_t cap);
/* Bumps with each GPU failure and model that would not load there; msg: what happened, for a notice. */
unsigned speech_gpu_failures(char *msg, size_t cap);
/* Tests: the next load or run on the GPU fails as if the device had. */
enum {
    SPEECH_GPU_TEST_LOAD_FAILS = 1, /* the load says no (no room): that model on the CPU */
    SPEECH_GPU_TEST_LOAD_THROWS,    /* the load throws: the GPU off for the process */
    SPEECH_GPU_TEST_RUN_FAILS,      /* the run returns an error: again on the CPU, the GPU off */
    SPEECH_GPU_TEST_RUN_THROWS      /* the run throws (a lost device): the same */
};
void speech_gpu_fail_next(int how);

/* Loads a model, on the GPU as above; NULL with a readable message in err. */
speech_model *speech_load(const char *path, char *err, size_t err_cap);
void speech_free(speech_model *m);
const char *speech_model_file(const speech_model *m);    /* "ggml-base.bin" */
/* What it runs on: the GPU's name (as speech_gpu_find), or "CPU". */
const char *speech_model_device(const speech_model *m);
/* 0 when the GPU setting or a failure since it was loaded wants it on another device: load it again. */
int speech_model_current(const speech_model *m);

/* Transcribes n frames of 16 kHz mono audio.
 * lang: "auto" (or NULL / "") to detect, else a code such as "ru".
 * vad: the Silero VAD ggml file; NULL transcribes everything (tests only).
 * On SPEECH_OK *segs (malloc'd, may be NULL when n_segs is 0) holds the kept
 * segments and lang_out the language used ("" if nothing was said).
 * On SPEECH_FAILED err says why. */
int speech_run(speech_model *m, const float *pcm, int64_t n, const char *lang, const char *vad,
               int threads, const speech_cb *cb, speech_seg **segs, size_t *n_segs,
               char *lang_out, size_t lang_cap, char *err, size_t err_cap);
/* speech_run for short pieces (live text): faster, a little less careful. The
 * encoder only looks at the piece instead of a whole 30 s window. */
int speech_run_draft(speech_model *m, const float *pcm, int64_t n, const char *lang, const char *vad,
                     int threads, const speech_cb *cb, speech_seg **segs, size_t *n_segs,
                     char *lang_out, size_t lang_cap, char *err, size_t err_cap);
void speech_segs_free(speech_seg *v, size_t n);

/* A segment's text, trimmed; NULL when nothing but non-speech is left: text in
 * [brackets], (parentheses) or *asterisks*, music signs and punctuation. */
char *speech_clean_text(const char *text);
/* The words of text whose tokens had a probability under SPEECH_UNSURE_P (the lowest of each
 * word's tokens): "start:len,..." byte ranges of text, or NULL when none (or the tokens do not
 * spell raw). raw is the text as whisper gave it, text the trimmed copy of it at byte lead; the
 * n tokens with their texts and probabilities spell raw from its start. Public for the tests. */
#define SPEECH_UNSURE_P 0.5f
char *speech_unsure(const char *raw, const char *text, size_t lead, const char *const *tok, const float *p, int n);
/* The same with another threshold (Preferences: how unsure a word must be to be marked); one not
 * in (0, 1) is SPEECH_UNSURE_P. */
char *speech_unsure_at(const char *raw, const char *text, size_t lead, const char *const *tok, const float *p,
                       int n, float threshold);
/* Whether a codepoint counts as part of a word (a letter or digit of any script). */
int speech_word_char(uint32_t c);

/* Languages the linked whisper.cpp knows, in its order. */
int speech_lang_count(void);
const char *speech_lang_code(int i);      /* "en" */
const char *speech_lang_name(int i);      /* "english" */
const char *speech_engine_version(void);  /* the whisper.cpp release built in, "1.9.6" */
int speech_lang_find(const char *code);   /* index, or -1 */

#endif
