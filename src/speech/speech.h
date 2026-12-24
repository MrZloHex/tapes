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
} speech_cb;

/* Threads for whisper: the physical cores, at most 8. More (the hyperthreads)
 * measured slower, and leaving them free keeps the UI responsive. */
int speech_threads(void);
int speech_physical_cores(void);    /* where the system says; else logical / 2, at least 1 */
int speech_logical_cores(void);

/* Loads a model; NULL with a readable message in err. */
speech_model *speech_load(const char *path, char *err, size_t err_cap);
void speech_free(speech_model *m);
const char *speech_model_file(const speech_model *m);    /* "ggml-base.bin" */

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
