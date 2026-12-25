/* The whisper model files: the official ones (a catalog pinned in the code), downloading one with the
 * system's curl, adding a file the user already has, deleting one.
 *
 * One job at a time: a download (curl runs as a child process; nothing else here goes online), the
 * check of a downloaded file, or a file being added. The checks and copies run on a thread of their
 * own, so hashing a big file never holds up the window. All functions are for the main thread. */
#ifndef SPEECH_MODELS_H
#define SPEECH_MODELS_H

#include <stddef.h>
#include <stdint.h>
#include <SDL3/SDL.h>

/* whisper.cpp's models at Hugging Face, at the revision the CI fetches too (build.yml) */
#define MDL_REVISION "5359861c739e955e79d9a303bcbc70fb988958b1"
#define MDL_FILE_URL "https://huggingface.co/ggerganov/whisper.cpp/resolve/" MDL_REVISION "/"
#define MDL_PAGE_URL "https://huggingface.co/ggerganov/whisper.cpp/blob/" MDL_REVISION "/"

/* A model of the catalog. */
typedef struct {
    const char *file;           /* "ggml-small-q5_1.bin" */
    int quality;                /* Q_QUICK, Q_BALANCED or Q_CAREFUL (app.h) */
    int64_t size;               /* bytes */
    const char *sha256;         /* 64 lower-case hex digits */
    const char *note;           /* what to know about it, "" nothing */
} mdl_entry;

int mdl_count(void);
const mdl_entry *mdl_at(int i);
const mdl_entry *mdl_find(const char *file_name);  /* NULL: not one of the catalog */
/* Tests: another catalog (kept by pointer; NULL: the built-in one again). */
void mdl_set_catalog(const mdl_entry *v, int n);
void mdl_url(const char *file, char *out, size_t cap);         /* what Download fetches */
void mdl_page_url(const char *file, char *out, size_t cap);    /* its page, for a browser */

/* Whether n bytes from the start of a file are the header of a whisper model as whisper.cpp's loader
 * reads it: the magic "ggml" and sane sizes after it. MDL_HEADER bytes are enough. */
#define MDL_HEADER 48
int mdl_header_ok(const unsigned char *b, size_t n);
int mdl_file_header_ok(const char *path);
/* Whether a file name is one the app takes for a whisper model (ggml-*.bin, not the speech
 * detector's). */
int mdl_name_ok(const char *file_name);

enum { MJ_NONE, MJ_DOWNLOAD, MJ_CHECK, MJ_ADD };   /* the job under way */
typedef struct {
    int job;
    char file[256];             /* the model it is for */
    int64_t done, total;        /* bytes downloaded, checked or copied; of */
} mdl_status;

enum { MR_INSTALLED, MR_FAILED };
typedef struct {
    int kind;                   /* MR_* */
    char file[256];
    char path[1200];            /* MR_INSTALLED: where it is now */
    int checked;                /* its SHA-256 is the catalog's (else: not one of the known models) */
    char msg[400];              /* MR_FAILED: why */
} mdl_result;

typedef struct models models;

/* wake_event: an SDL event type pushed when a job's thread is done (0: none). */
models *models_create(Uint32 wake_event);
/* Kills a download's curl (its .part stays, the next Download goes on from it) and waits for a
 * check or a copy to give up. */
void models_destroy(models *m);

/* Downloads a model of the catalog into dir as file.part, then checks its size and SHA-256 and
 * renames it. free_bytes: room on that disk (-1 unknown). The program run is $TAPES_CURL if set,
 * else curl. 0 if started; else why in why (and a curl that cannot be started is remembered for
 * the file: models_last_error says so). */
int models_download(models *m, const char *dir, const char *file, int64_t free_bytes, char *why, size_t cap);
/* Copies a file the user has into dir (never over a model there). A model of the catalog must have
 * its SHA-256; another one needs a ggml-*.bin name and a whisper header. 0 if started. */
int models_add_file(models *m, const char *src, const char *dir, int64_t free_bytes, char *why, size_t cap);
/* Stops the job: a download's curl is killed and its .part removed; a check or a copy gives up
 * (and its part goes). Returns once it has. 1 if there was one. */
int models_cancel(models *m);
void models_get_status(models *m, mdl_status *st);
/* Watches the job: 1 with out filled when one has ended (installed, or failed). */
int models_poll(models *m, mdl_result *out);
/* What went wrong last for this file ("" nothing; until another job for it); *no_curl: curl could
 * not be started for it (the row offers the download page). */
const char *models_last_error(models *m, const char *file, int *no_curl);

/* Removes dir/file (a model file the user put in the library). 0 on success. */
int models_delete(const char *dir, const char *file, char *why, size_t cap);
/* Bytes of dir/file.part (a download not finished), 0 none. */
int64_t models_part_size(const char *dir, const char *file);

/* Screenshots only: file shows as downloading at done of its size; nothing runs. */
void models_demo(models *m, const char *file, int64_t done);

#endif
