#include "models.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sha256.h"
#include "tcfile.h"
#include "transcribe.h"

/* ---- the catalog ---- */

/* whisper.cpp's own files at the pinned revision; the qualities as app_quality_of names them
 * (0 Quick, 1 Balanced, 2 Most careful) */
static const mdl_entry CATALOG[] = {
    { "ggml-tiny.bin", 0, 77691713, "be07e048e1e599ad46341c8d2a135645097a538221678b7acdd1b1919c6e1b21",
      "fastest, most mistakes" },
    { "ggml-base.bin", 0, 147951465, "60ed5bc3dd14eea856493d334349b405782ddcaf0028d4b5df4088345fba2efe",
      "also the live text while recording" },
    { "ggml-small-q5_1.bin", 1, 190085487, "ae85e4a935d7a567bd102fe55afc16bb595bdb618e11b2fc7591bc08120411bb",
      "recommended" },
    { "ggml-medium-q5_0.bin", 1, 539212467, "19fea4b380c3a618ec4723c3eef2eb785ffba0d0538cf43f8f235e7b3b34220f", "" },
    { "ggml-large-v3-turbo-q5_0.bin", 2, 574041195,
      "394221709cd5ad1f40c46e6031ca61bce88931e6e088c188294c6d5a55ffa7e2", "for fast computers" },
    { "ggml-large-v3-q5_0.bin", 2, 1081140203, "d75795ecff3f83b5faa89d1900604ad8c780abd5739fae406de19f23ecd98ad1",
      "slowest, the fewest mistakes" },
};

static const mdl_entry *cat = CATALOG;
static int n_cat = (int)(sizeof CATALOG / sizeof *CATALOG);

int mdl_count(void) { return n_cat; }
const mdl_entry *mdl_at(int i) { return i >= 0 && i < n_cat ? &cat[i] : NULL; }

const mdl_entry *mdl_find(const char *name)
{
    for (int i = 0; name && i < n_cat; i++)
        if (!strcmp(cat[i].file, name)) return &cat[i];
    return NULL;
}

void mdl_set_catalog(const mdl_entry *v, int n)
{
    cat = v && n > 0 ? v : CATALOG;
    n_cat = v && n > 0 ? n : (int)(sizeof CATALOG / sizeof *CATALOG);
}

void mdl_url(const char *file, char *out, size_t cap) { snprintf(out, cap, MDL_FILE_URL "%s", file); }
void mdl_page_url(const char *file, char *out, size_t cap) { snprintf(out, cap, MDL_PAGE_URL "%s", file); }

/* ---- what a model file looks like ---- */

static int32_t le32(const unsigned char *b)
{
    return (int32_t)((uint32_t)b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24);
}

int mdl_header_ok(const unsigned char *b, size_t n)
{
    if (n < MDL_HEADER) return 0;
    /* whisper_model_load: the magic GGML_FILE_MAGIC 0x67676d6c (little-endian "lmgg"), then n_vocab,
     * n_audio_ctx, n_audio_state, n_audio_head, n_audio_layer, n_text_ctx, n_text_state, n_text_head,
     * n_text_layer, n_mels and ftype as 32-bit ints */
    if ((uint32_t)le32(b) != 0x67676d6cu) return 0;
    int32_t v[11];
    for (int i = 0; i < 11; i++) v[i] = le32(b + 4 + 4 * i);
    if (v[0] < 1 || v[0] > 1000000) return 0;                    /* n_vocab */
    for (int i = 1; i < 10; i++)
        if (v[i] < 1 || v[i] > 100000) return 0;
    if (v[2] != v[6]) return 0;                                  /* the audio and text states agree */
    if (v[4] > 256 || v[8] > 256 || v[9] > 1024) return 0;       /* layers, mel bands */
    return v[10] >= 0;
}

int mdl_file_header_ok(const char *path)
{
    unsigned char b[MDL_HEADER];
    FILE *f = tc_fopen(path, "rb");
    if (!f) return 0;
    size_t n = fread(b, 1, sizeof b, f);
    fclose(f);
    return mdl_header_ok(b, n);
}

int mdl_name_ok(const char *name) { return name && tr_model_rank(name) >= 0; }

/* ---- the jobs ---- */

struct models {
    Uint32 wake;
    int job;                    /* MJ_* */
    int demo;
    char file[256];
    char part[1200];            /* what is written: dst.part (a download) or dst.adding (a copy) */
    char dst[1100], src[1200];
    int64_t total;
    int known;                  /* a model of the catalog: want is its SHA-256 */
    char want[65];
    SDL_Process *proc;          /* the download's curl */
    SDL_Thread *th;             /* the check or the copy */
    SDL_AtomicInt stop;         /* 1 cancelled (the part goes), 2 the app ends */
    SDL_AtomicInt finished;
    volatile int64_t done;      /* the thread's bytes so far */
    int t_ok;                   /* its answer, read once it has ended */
    char t_msg[400];
    char err_file[256], err_msg[400];
    int err_no_curl;
};

static const char *base_name(const char *path)
{
    const char *b = path;
    for (const char *p = path; *p; p++)
        if (*p == '/' || *p == '\\') b = p + 1;
    return b;
}

static int64_t file_size(const char *path)
{
    SDL_PathInfo info;
    if (!SDL_GetPathInfo(path, &info) || info.type != SDL_PATHTYPE_FILE) return -1;
    return (int64_t)info.size;
}

static void mb(char *out, size_t cap, int64_t b)
{
    if (b >= 1000000000) snprintf(out, cap, "%.1f GB", (double)b / 1e9);
    else snprintf(out, cap, "%.0f MB", (double)b / 1e6);
}

models *models_create(Uint32 wake_event)
{
    models *m = calloc(1, sizeof *m);
    if (m) m->wake = wake_event;
    return m;
}

static void set_err(models *m, const char *file, const char *msg, int no_curl)
{
    snprintf(m->err_file, sizeof m->err_file, "%s", file);
    snprintf(m->err_msg, sizeof m->err_msg, "%s", msg);
    m->err_no_curl = no_curl;
}

static void clear_err(models *m, const char *file)
{
    if (strcmp(m->err_file, file)) return;
    m->err_file[0] = m->err_msg[0] = 0;
    m->err_no_curl = 0;
}

/* Reads src, hashing it, and (dst not NULL) writes it to dst on the way. 0 done (hex and *n set),
 * 1 stopped, -1 src unreadable, -2 dst not written. */
static int pass(models *m, const char *src, const char *dst, char hex[65], int64_t *n)
{
    enum { BUF = 1 << 20 };
    unsigned char *buf = malloc(BUF);
    if (!buf) return -1;
    FILE *in = tc_fopen(src, "rb"), *out = dst ? tc_fopen(dst, "wb") : NULL;
    int rc = !in ? -1 : dst && !out ? -2 : 0;
    sha256_ctx c;
    sha256_init(&c);
    *n = 0;
    while (rc == 0) {
        if (SDL_GetAtomicInt(&m->stop)) {
            rc = 1;
            break;
        }
        size_t k = fread(buf, 1, BUF, in);
        if (k == 0) {
            if (ferror(in)) rc = -1;
            break;
        }
        sha256_update(&c, buf, k);
        if (out && fwrite(buf, 1, k, out) != k) rc = -2;
        *n += (int64_t)k;
        m->done = *n;
    }
    if (in) fclose(in);
    if (out) {
        if (rc == 0 && tc_fsync(out) != 0) rc = -2;
        if (fclose(out) != 0 && rc == 0) rc = -2;
    }
    free(buf);
    if (rc == 0) {
        uint8_t d[32];
        sha256_final(&c, d);
        sha256_hex(d, hex);
    }
    return rc;
}

/* The part (complete and checked) becomes the model; never over one that is there. */
static int put_in_place(models *m)
{
    char name[256];
    snprintf(name, sizeof name, "%s", m->file);
    if (file_size(m->dst) >= 0) {
        tc_remove(m->part);
        snprintf(m->t_msg, sizeof m->t_msg, "%s is in the models folder already", name);
        return 0;
    }
    if (tc_rename(m->part, m->dst) != 0) {
        snprintf(m->t_msg, sizeof m->t_msg, "cannot put %s into the models folder", name);
        tc_remove(m->part);
        return 0;
    }
    tc_fsync_parent(m->dst);
    return 1;
}

/* A download done: its size and SHA-256 are the catalog's, then it is renamed. */
static int check_run(models *m)
{
    char hex[65], name[256];
    snprintf(name, sizeof name, "%s", m->file);
    int64_t n;
    int rc = pass(m, m->part, NULL, hex, &n);
    if (rc == 1) {
        if (SDL_GetAtomicInt(&m->stop) == 1) tc_remove(m->part);    /* the app ending keeps it */
        snprintf(m->t_msg, sizeof m->t_msg, "cancelled");
        return 0;
    }
    if (rc != 0) {
        snprintf(m->t_msg, sizeof m->t_msg, "cannot read the downloaded %s", name);
        return 0;
    }
    if (n != m->total || strcmp(hex, m->want)) {
        tc_remove(m->part);
        snprintf(m->t_msg, sizeof m->t_msg, "download damaged, try again");
        return 0;
    }
    tc_fsync_path(m->part);
    return put_in_place(m);
}

/* A file the user has: copied (hashed on the way), checked, renamed. */
static int add_run(models *m)
{
    char hex[65], name[256];
    snprintf(name, sizeof name, "%s", m->file);
    int64_t n;
    int rc = pass(m, m->src, m->part, hex, &n);
    if (rc != 0) {
        tc_remove(m->part);
        if (rc == 1) snprintf(m->t_msg, sizeof m->t_msg, "cancelled");
        else if (rc == -1) snprintf(m->t_msg, sizeof m->t_msg, "cannot read %s", name);
        else snprintf(m->t_msg, sizeof m->t_msg, "cannot write %s into the models folder (is the disk full?)", name);
        return 0;
    }
    if (m->known && (n != m->total || strcmp(hex, m->want))) {
        tc_remove(m->part);
        snprintf(m->t_msg, sizeof m->t_msg, "%s is not the known file (its SHA-256 differs): not added", name);
        return 0;
    }
    return put_in_place(m);
}

static int SDLCALL work(void *ud)
{
    models *m = ud;
    m->t_ok = m->job == MJ_ADD ? add_run(m) : check_run(m);
    SDL_SetAtomicInt(&m->finished, 1);
    if (m->wake) {
        SDL_Event e;
        SDL_zero(e);
        e.type = m->wake;
        SDL_PushEvent(&e);
    }
    return 0;
}

static int start_thread(models *m, int job, char *why, size_t cap)
{
    m->job = job;
    m->done = 0;
    m->t_ok = 0;
    m->t_msg[0] = 0;
    SDL_SetAtomicInt(&m->stop, 0);
    SDL_SetAtomicInt(&m->finished, 0);
    m->th = SDL_CreateThread(work, job == MJ_ADD ? "model-add" : "model-check", m);
    if (!m->th) {
        m->job = MJ_NONE;
        snprintf(why, cap, "cannot start the check: %s", SDL_GetError());
        return -1;
    }
    return 0;
}

static int busy_says(models *m, char *why, size_t cap)
{
    if (m->job == MJ_NONE) return 0;
    snprintf(why, cap, "%s is being %s: one model at a time", m->file,
             m->job == MJ_DOWNLOAD ? "downloaded" : m->job == MJ_CHECK ? "checked" : "added");
    return 1;
}

static int room_says(int64_t free_bytes, int64_t need, const char *file, char *why, size_t cap)
{
    if (free_bytes < 0 || free_bytes >= need + 16000000) return 0;
    char a[32], b[32];
    mb(a, sizeof a, need);
    mb(b, sizeof b, free_bytes);
    snprintf(why, cap, "%s does not fit: it needs %s, the disk has %s free", file, a, b);
    return 1;
}

/* Why curl ended with code, for people. */
static void curl_why(int code, char *out, size_t cap)
{
    switch (code) {
    case 6: snprintf(out, cap, "huggingface.co was not found: is the computer online?"); break;
    case 7: snprintf(out, cap, "cannot connect to huggingface.co"); break;
    case 22: snprintf(out, cap, "the server would not give the file (an HTTP error)"); break;
    case 23: snprintf(out, cap, "cannot write the file (is the disk full?)"); break;
    case 28: snprintf(out, cap, "the download timed out"); break;
    case 35: case 51: case 53: case 54: case 58: case 59: case 60: case 77: case 80: case 83: case 90: case 91:
        snprintf(out, cap, "the secure connection to huggingface.co failed"); break;
    case 18: case 52: case 55: case 56: case 92:
        snprintf(out, cap, "the connection broke off"); break;
    default: snprintf(out, cap, "curl ended with code %d", code); break;
    }
}

int models_download(models *m, const char *dir, const char *file, int64_t free_bytes, char *why, size_t cap)
{
    why[0] = 0;
    if (busy_says(m, why, cap)) return -1;
    const mdl_entry *e = mdl_find(file);
    if (!e) {
        snprintf(why, cap, "%s is not one of the models Tapes knows", file);
        return -1;
    }
    if (tc_mkdir(dir) != 0) {
        snprintf(why, cap, "cannot make the folder %s", dir);
        return -1;
    }
    snprintf(m->file, sizeof m->file, "%s", e->file);
    snprintf(m->dst, sizeof m->dst, "%s/%s", dir, e->file);
    snprintf(m->part, sizeof m->part, "%s.part", m->dst);
    if (file_size(m->dst) >= 0) {
        snprintf(why, cap, "%s is installed already", e->file);
        return -1;
    }
    int64_t have = file_size(m->part);
    if (have > e->size) {                       /* not this file: from the start */
        tc_remove(m->part);
        have = -1;
    }
    if (have < 0) have = 0;
    if (room_says(free_bytes, e->size - have, e->file, why, cap)) return -1;
    clear_err(m, e->file);
    m->total = e->size;
    m->known = 1;
    snprintf(m->want, sizeof m->want, "%s", e->sha256);
    m->demo = 0;
    if (have == e->size) return start_thread(m, MJ_CHECK, why, cap);   /* all there from before: the check */

    char url[600];
    mdl_url(e->file, url, sizeof url);
    const char *prog = SDL_getenv_unsafe("TAPES_CURL");
    if (!prog || !*prog) prog = "curl";
#ifdef _WIN32
    /* in the folder itself, so the path curl gets is plain ASCII whatever the library's */
    char out_name[300];
    snprintf(out_name, sizeof out_name, "%s.part", e->file);
    const char *out = out_name;
#else
    const char *out = m->part;
#endif
    /* -f: an HTTP error is a failure, not a file; -L: Hugging Face sends the file from elsewhere;
     * HTTPS only, there and after; -C -: on from a .part left before; nothing else is sent */
    const char *args[] = { prog, "-f", "-L", "-s", "-S", "--proto", "=https", "--proto-redir", "=https",
                           "--retry", "3", "--connect-timeout", "30", "-C", "-", "-o", out, url, NULL };
    SDL_PropertiesID p = SDL_CreateProperties();
    SDL_SetPointerProperty(p, SDL_PROP_PROCESS_CREATE_ARGS_POINTER, (void *)args);
    /* no pipes: nothing can fill up and hold curl up */
    SDL_SetNumberProperty(p, SDL_PROP_PROCESS_CREATE_STDIN_NUMBER, SDL_PROCESS_STDIO_NULL);
    SDL_SetNumberProperty(p, SDL_PROP_PROCESS_CREATE_STDOUT_NUMBER, SDL_PROCESS_STDIO_NULL);
    SDL_SetNumberProperty(p, SDL_PROP_PROCESS_CREATE_STDERR_NUMBER, SDL_PROCESS_STDIO_NULL);
#ifdef _WIN32
    /* no console window for it; its exit code is then not known (the size and SHA-256 tell) */
    SDL_SetBooleanProperty(p, SDL_PROP_PROCESS_CREATE_BACKGROUND_BOOLEAN, true);
    SDL_SetStringProperty(p, SDL_PROP_PROCESS_CREATE_WORKING_DIRECTORY_STRING, dir);
#endif
    m->proc = SDL_CreateProcessWithProperties(p);
    SDL_DestroyProperties(p);
    if (!m->proc) {
        snprintf(why, cap, "curl cannot be started here (%s): open the download page instead", SDL_GetError());
        set_err(m, e->file, "curl is not here: open the page, then drop the file on the window", 1);
        return -1;
    }
    m->job = MJ_DOWNLOAD;
    m->done = have;
    return 0;
}

int models_add_file(models *m, const char *src, const char *dir, int64_t free_bytes, char *why, size_t cap)
{
    why[0] = 0;
    if (busy_says(m, why, cap)) return -1;
    const char *name = base_name(src);
    int64_t size = file_size(src);
    if (size < 0) {
        snprintf(why, cap, "%s is not a file", name);
        return -1;
    }
    if (!mdl_name_ok(name)) {
        snprintf(why, cap, "%s is not a whisper model's name: only ggml-*.bin files are added", name);
        return -1;
    }
    if (tc_mkdir(dir) != 0) {
        snprintf(why, cap, "cannot make the folder %s", dir);
        return -1;
    }
    char dst[1100];
    snprintf(dst, sizeof dst, "%s/%s", dir, name);
    if (file_size(dst) >= 0) {
        snprintf(why, cap, "%s is in the models folder already: delete it there first", name);
        return -1;
    }
    const mdl_entry *e = mdl_find(name);
    if (e && size != e->size) {
        char a[32], b[32];
        mb(a, sizeof a, size);
        mb(b, sizeof b, e->size);
        snprintf(why, cap, "%s is not the known file: %s, it should be %s", name, a, b);
        return -1;
    }
    if (!mdl_file_header_ok(src)) {
        snprintf(why, cap, "%s is not a whisper model (whisper.cpp could not read it)", name);
        return -1;
    }
    if (room_says(free_bytes, size, name, why, cap)) return -1;
    clear_err(m, name);
    snprintf(m->file, sizeof m->file, "%s", name);
    snprintf(m->src, sizeof m->src, "%s", src);
    snprintf(m->dst, sizeof m->dst, "%s", dst);
    snprintf(m->part, sizeof m->part, "%s.adding", dst);
    m->total = size;
    m->known = e != NULL;
    snprintf(m->want, sizeof m->want, "%s", e ? e->sha256 : "");
    m->demo = 0;
    return start_thread(m, MJ_ADD, why, cap);
}

/* Ends the job now. keep: the app ends (a download's .part stays). */
static void stop_job(models *m, int keep)
{
    if (m->demo) {
        m->demo = 0;
        m->job = MJ_NONE;
        return;
    }
    if (m->proc) {
        SDL_KillProcess(m->proc, true);         /* our own child, by its handle */
        SDL_WaitProcess(m->proc, true, NULL);
        SDL_DestroyProcess(m->proc);
        m->proc = NULL;
        if (!keep) tc_remove(m->part);
    }
    if (m->th) {
        SDL_SetAtomicInt(&m->stop, keep ? 2 : 1);
        SDL_WaitThread(m->th, NULL);
        m->th = NULL;
    }
    m->job = MJ_NONE;
}

int models_cancel(models *m)
{
    if (!m || m->job == MJ_NONE) return 0;
    stop_job(m, 0);
    return 1;
}

void models_destroy(models *m)
{
    if (!m) return;
    stop_job(m, 1);
    free(m);
}

void models_get_status(models *m, mdl_status *st)
{
    memset(st, 0, sizeof *st);
    if (!m || m->job == MJ_NONE) return;
    st->job = m->job;
    snprintf(st->file, sizeof st->file, "%s", m->file);
    st->total = m->total;
    if (m->job == MJ_DOWNLOAD && !m->demo) {
        int64_t n = file_size(m->part);
        st->done = n > 0 ? n : 0;
    } else {
        st->done = m->done;
    }
    if (st->done > st->total) st->done = st->total;
}

int models_poll(models *m, mdl_result *out)
{
    memset(out, 0, sizeof *out);
    if (!m || m->demo || m->job == MJ_NONE) return 0;
    snprintf(out->file, sizeof out->file, "%s", m->file);
    if (m->job == MJ_DOWNLOAD && m->proc) {
        int code = -1;
        if (!SDL_WaitProcess(m->proc, false, &code)) return 0;
        SDL_DestroyProcess(m->proc);
        m->proc = NULL;
        int64_t got = file_size(m->part);
        char why[300];
        if (code == 0 && got == m->total) {
            if (start_thread(m, MJ_CHECK, why, sizeof why) == 0) return 0;
        } else if (code == 0) {
            char a[32], b[32];
            mb(a, sizeof a, got > 0 ? got : 0);
            mb(b, sizeof b, m->total);
            snprintf(why, sizeof why, "the download stopped at %s of %s: try again", a, b);
        } else {
            curl_why(code, why, sizeof why);
        }
        tc_remove(m->part);
        m->job = MJ_NONE;
        int no_curl = code == 127;          /* the shell's "not found" */
        if (no_curl) snprintf(why, sizeof why, "curl is not here: open the page, then drop the file on the window");
        set_err(m, m->file, why, no_curl);
        out->kind = MR_FAILED;
        snprintf(out->msg, sizeof out->msg, "%s", why);
        return 1;
    }
    if (m->th && SDL_GetAtomicInt(&m->finished)) {
        SDL_WaitThread(m->th, NULL);
        m->th = NULL;
        m->job = MJ_NONE;
        if (m->t_ok) {
            out->kind = MR_INSTALLED;
            out->checked = m->known;
            snprintf(out->path, sizeof out->path, "%s", m->dst);
        } else {
            out->kind = MR_FAILED;
            snprintf(out->msg, sizeof out->msg, "%s", m->t_msg);
            set_err(m, m->file, m->t_msg, 0);
        }
        return 1;
    }
    return 0;
}

const char *models_last_error(models *m, const char *file, int *no_curl)
{
    if (no_curl) *no_curl = 0;
    if (!m || !m->err_msg[0] || strcmp(m->err_file, file)) return "";
    if (m->job != MJ_NONE && !strcmp(m->file, file)) return "";
    if (no_curl) *no_curl = m->err_no_curl;
    return m->err_msg;
}

int models_delete(const char *dir, const char *file, char *why, size_t cap)
{
    char p[1200];
    snprintf(p, sizeof p, "%s/%s", dir, file);
    if (file_size(p) < 0) {
        snprintf(why, cap, "%s is not in the models folder", file);
        return -1;
    }
    if (tc_remove(p) != 0) {
        snprintf(why, cap, "cannot delete %s", file);
        return -1;
    }
    return 0;
}

int64_t models_part_size(const char *dir, const char *file)
{
    char p[1200];
    snprintf(p, sizeof p, "%s/%s.part", dir, file);
    int64_t n = file_size(p);
    return n > 0 ? n : 0;
}

void models_demo(models *m, const char *file, int64_t done)
{
    const mdl_entry *e = mdl_find(file);
    if (!m || !e || m->job != MJ_NONE) return;
    m->demo = 1;
    m->job = MJ_DOWNLOAD;
    snprintf(m->file, sizeof m->file, "%s", e->file);
    m->total = e->size;
    m->done = done;
}
