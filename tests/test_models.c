/* The whisper model files (models.h), never online: the catalog (names, checksums, sizes, the
 * qualities the app gives them); a whisper header; adding a file the user has (a known one checked
 * by its SHA-256, a wrong one refused, another whisper model taken unchecked, anything else
 * refused, never over a model there); downloading with a fake curl (TAPES_CURL: a shell script
 * that copies a local file, slowly, or fails, or writes a damaged one): progress, the model found
 * for its quality, failures leaving nothing, cancel removing the .part, quitting keeping it, no
 * curl at all. Then Preferences, Speech to text, driven headless: the list, Download to installed,
 * Delete asking first, a file dropped on the window, and the Library's way to the list. The fake
 * curl is a POSIX shell script: on Windows those parts are skipped. */
#include <stdlib.h>
#include <string.h>

#include <SDL3/SDL.h>

#include "app.h"
#include "common.h"
#include "library_screen.h"
#include "models.h"
#include "prefs.h"
#include "sha256.h"
#include "tcfile.h"
#include "testdir.h"
#include "testutil.h"
#ifndef _WIN32
#include <sys/stat.h>
#endif

#define SRC "src"               /* the files the fake curl and the adding take from */
#define MDIR "lib/models"

static app A;
static int have_app;

/* ---- files ---- */

static int64_t size_of(const char *path)
{
    SDL_PathInfo info;
    return SDL_GetPathInfo(path, &info) && info.type == SDL_PATHTYPE_FILE ? (int64_t)info.size : -1;
}

static int exists(const char *path) { return size_of(path) >= 0; }

/* A whisper header (base's sizes) and n bytes after it from a seed; its SHA-256 in hex. */
static void make_model(const char *path, size_t n, unsigned seed, char hex[65])
{
    size_t total = MDL_HEADER + n;
    unsigned char *b = malloc(total);
    static const int32_t h[11] = { 51865, 1500, 512, 8, 6, 448, 512, 8, 6, 80, 1 };
    b[0] = 'l', b[1] = 'm', b[2] = 'g', b[3] = 'g';
    for (int i = 0; i < 11; i++)
        for (int k = 0; k < 4; k++) b[4 + 4 * i + k] = (unsigned char)((uint32_t)h[i] >> (8 * k));
    for (size_t i = MDL_HEADER; i < total; i++) {
        seed = seed * 1664525u + 1013904223u;
        b[i] = (unsigned char)(seed >> 24);
    }
    CHECK(SDL_SaveFile(path, b, total));
    sha256_of(b, total, hex);
    free(b);
}

static int same_files(const char *x, const char *y)
{
    size_t nx, ny;
    void *a = SDL_LoadFile(x, &nx), *b = SDL_LoadFile(y, &ny);
    int same = a && b && nx == ny && !memcmp(a, b, nx);
    SDL_free(a);
    SDL_free(b);
    return same;
}

/* The fake catalog: small files standing in for the real ones (the same names and qualities). */
static char sha_base[65], sha_small[65], sha_turbo[65];
static mdl_entry fake[3];

static void make_sources(void)
{
    SDL_CreateDirectory(SRC);
    make_model(SRC "/ggml-base.bin", 300000, 1, sha_base);
    make_model(SRC "/ggml-small-q5_1.bin", 200000, 2, sha_small);
    make_model(SRC "/ggml-large-v3-turbo-q5_0.bin", 400000, 3, sha_turbo);
    fake[0] = (mdl_entry){ "ggml-base.bin", Q_QUICK, MDL_HEADER + 300000, sha_base, "also the live text" };
    fake[1] = (mdl_entry){ "ggml-small-q5_1.bin", Q_BALANCED, MDL_HEADER + 200000, sha_small, "recommended" };
    fake[2] = (mdl_entry){ "ggml-large-v3-turbo-q5_0.bin", Q_CAREFUL, MDL_HEADER + 400000, sha_turbo, "" };
}

/* ---- the catalog ---- */

static void test_catalog(void)
{
    CHECK(mdl_count() == 6);
    int per_q[Q_COUNT] = { 0 };
    for (int i = 0; i < mdl_count(); i++) {
        const mdl_entry *e = mdl_at(i);
        CHECK(e && e->file && e->size > 0 && e->note);
        if (!e) continue;
        for (int j = 0; j < i; j++) CHECK(strcmp(mdl_at(j)->file, e->file) != 0);
        CHECK(strlen(e->sha256) == 64 && strspn(e->sha256, "0123456789abcdef") == 64);
        for (int j = 0; j < i; j++) CHECK(strcmp(mdl_at(j)->sha256, e->sha256) != 0);
        /* the quality the app gives the file's name, a name it takes for a model */
        CHECK(e->quality == app_quality_of(e->file));
        CHECK(mdl_name_ok(e->file) && tr_model_rank(e->file) >= 0);
        CHECK(mdl_find(e->file) == e);
        if (e->quality >= 0 && e->quality < Q_COUNT) per_q[e->quality]++;
        char url[600];
        mdl_url(e->file, url, sizeof url);
        CHECK(!strncmp(url, "https://huggingface.co/ggerganov/whisper.cpp/resolve/"
                            "5359861c739e955e79d9a303bcbc70fb988958b1/", 94) && strstr(url, e->file));
        mdl_page_url(e->file, url, sizeof url);
        CHECK(strstr(url, "/blob/5359861c739e955e79d9a303bcbc70fb988958b1/") && strstr(url, e->file));
    }
    for (int q = 0; q < Q_COUNT; q++) CHECK(per_q[q] == 2);
    const mdl_entry *s = mdl_find("ggml-small-q5_1.bin"), *b = mdl_find("ggml-base.bin");
    CHECK(s && !strcmp(s->note, "recommended") && s->size == 190085487);
    CHECK(b && strstr(b->note, "live text"));
    CHECK(!mdl_find("ggml-foo.bin") && !mdl_find(NULL));
    CHECK(!mdl_name_ok("ggml-silero-v6.2.0.bin") && !mdl_name_ok("model.bin") && !mdl_name_ok("ggml-base.bin.part"));

    /* the header as whisper.cpp reads it */
    unsigned char h[MDL_HEADER];
    memset(h, 0, sizeof h);
    CHECK(!mdl_header_ok(h, sizeof h));
    char hex[65];
    make_model("header.bin", 0, 9, hex);
    size_t n;
    unsigned char *f = SDL_LoadFile("header.bin", &n);
    CHECK(f && n == MDL_HEADER && mdl_header_ok(f, n) && !mdl_header_ok(f, n - 1));
    if (f) {
        f[0] = 'g';                                     /* big-endian magic: not what the loader reads */
        CHECK(!mdl_header_ok(f, n));
    }
    SDL_free(f);
}

/* ---- the jobs, without the app ---- */

static int poll_until(models *m, mdl_result *r, int ms)
{
    Uint64 end = SDL_GetTicks() + (Uint64)ms;
    while (SDL_GetTicks() < end) {
        if (models_poll(m, r)) return 1;
        mdl_status st;
        models_get_status(m, &st);
        if (st.job == MJ_NONE) break;               /* nothing under way: nothing will come */
        SDL_Delay(5);
    }
    return 0;
}

static void test_add(void)
{
    models *m = models_create(0);
    char why[400];
    mdl_result r;
    CHECK(m != NULL);
    /* a known file: copied, checked, nothing left beside it */
    CHECK(models_add_file(m, SRC "/ggml-base.bin", MDIR, -1, why, sizeof why) == 0);
    mdl_status st;
    models_get_status(m, &st);
    CHECK(st.job == MJ_ADD && !strcmp(st.file, "ggml-base.bin") && st.total == fake[0].size);
    CHECK(poll_until(m, &r, 10000) && r.kind == MR_INSTALLED && r.checked);
    CHECK(!strcmp(r.path, MDIR "/ggml-base.bin") && same_files(r.path, SRC "/ggml-base.bin"));
    CHECK(!exists(MDIR "/ggml-base.bin.adding"));
    models_get_status(m, &st);
    CHECK(st.job == MJ_NONE);
    /* never over a model there */
    CHECK(models_add_file(m, SRC "/ggml-base.bin", MDIR, -1, why, sizeof why) != 0 && strstr(why, "already"));
    /* a known name with the right size and another SHA-256: copied, refused, gone */
    {
        size_t n;
        unsigned char *b = SDL_LoadFile(SRC "/ggml-small-q5_1.bin", &n);
        CHECK(b != NULL);
        SDL_CreateDirectory("bad");
        if (b) {
            b[n - 1] ^= 1;
            CHECK(SDL_SaveFile("bad/ggml-small-q5_1.bin", b, n));
        }
        SDL_free(b);
    }
    CHECK(models_add_file(m, "bad/ggml-small-q5_1.bin", MDIR, -1, why, sizeof why) == 0);
    CHECK(poll_until(m, &r, 10000) && r.kind == MR_FAILED && strstr(r.msg, "SHA-256"));
    CHECK(!exists(MDIR "/ggml-small-q5_1.bin") && !exists(MDIR "/ggml-small-q5_1.bin.adding"));
    int no_curl = 1;
    CHECK(strstr(models_last_error(m, "ggml-small-q5_1.bin", &no_curl), "SHA-256") && !no_curl);
    /* a known name of another size: refused at once */
    {
        char hex[65];
        make_model("bad/ggml-large-v3-turbo-q5_0.bin", 1000, 4, hex);
    }
    CHECK(models_add_file(m, "bad/ggml-large-v3-turbo-q5_0.bin", MDIR, -1, why, sizeof why) != 0 &&
          strstr(why, "not the known file"));
    /* another whisper model: taken, not checked */
    {
        char hex[65];
        make_model("bad/ggml-custom-q8_0.bin", 5000, 5, hex);
    }
    CHECK(models_add_file(m, "bad/ggml-custom-q8_0.bin", MDIR, -1, why, sizeof why) == 0);
    CHECK(poll_until(m, &r, 10000) && r.kind == MR_INSTALLED && !r.checked);
    CHECK(same_files(MDIR "/ggml-custom-q8_0.bin", "bad/ggml-custom-q8_0.bin"));
    /* not a whisper model, not a model's name, not there, no room */
    {
        char *zero = calloc(1, 4096);
        CHECK(SDL_SaveFile("bad/ggml-tiny.en.bin", zero, 4096));
        CHECK(SDL_SaveFile("bad/whisper.bin", zero, 4096));
        free(zero);
    }
    CHECK(models_add_file(m, "bad/ggml-tiny.en.bin", MDIR, -1, why, sizeof why) != 0 && strstr(why, "not a whisper model"));
    CHECK(!exists(MDIR "/ggml-tiny.en.bin"));
    CHECK(models_add_file(m, "bad/whisper.bin", MDIR, -1, why, sizeof why) != 0 && strstr(why, "ggml-*.bin"));
    CHECK(models_add_file(m, "bad/ggml-none.bin", MDIR, -1, why, sizeof why) != 0);
    CHECK(models_add_file(m, SRC "/ggml-small-q5_1.bin", MDIR, 1000, why, sizeof why) != 0 && strstr(why, "does not fit"));
    /* delete */
    CHECK(models_delete(MDIR, "ggml-custom-q8_0.bin", why, sizeof why) == 0 && !exists(MDIR "/ggml-custom-q8_0.bin"));
    CHECK(models_delete(MDIR, "ggml-custom-q8_0.bin", why, sizeof why) != 0);
    CHECK(models_delete(MDIR, "ggml-base.bin", why, sizeof why) == 0);
    models_destroy(m);
}

#ifndef _WIN32
static char curl_path[1200];

/* The fake curl: what it was given goes to curl-args; the file the URL names is taken from SRC.
 * mode: "ok" copies it, "slow" in pieces with pauses, "fail" ends as an HTTP error would, "zero"
 * writes as many zero bytes (a damaged download). */
static void fake_curl(const char *mode)
{
    char *cwd = SDL_GetCurrentDirectory();
    snprintf(curl_path, sizeof curl_path, "%sfake-curl.sh", cwd ? cwd : "./");
    char body[3000];
    const char *how = !strcmp(mode, "ok") ? "cp \"$src\" \"$out\""
                    : !strcmp(mode, "fail") ? "exit 22"
                    : !strcmp(mode, "zero") ? "dd if=/dev/zero of=\"$out\" bs=$size count=1 2>/dev/null"
                    : ": > \"$out\"; i=0\n"
                      "while [ $((i * 16384)) -lt $size ]; do\n"
                      "  dd if=\"$src\" bs=16384 skip=$i count=1 2>/dev/null >> \"$out\"; i=$((i + 1)); sleep 0.1\n"
                      "done";
    snprintf(body, sizeof body,
             "#!/bin/sh\n"
             "printf '%%s\\n' \"$@\" > '%scurl-args'\n"
             "out=''; url=''\n"
             "while [ $# -gt 0 ]; do\n"
             "  case \"$1\" in\n"
             "    -o) out=\"$2\"; shift 2;;\n"
             "    --proto|--proto-redir|--retry|--connect-timeout|-C) shift 2;;\n"
             "    -*) shift;;\n"
             "    *) url=\"$1\"; shift;;\n"
             "  esac\n"
             "done\n"
             "src='%s" SRC "/'\"${url##*/}\"\n"
             "size=$(($(wc -c < \"$src\")))\n"
             "%s\n", cwd ? cwd : "./", cwd ? cwd : "./", how);
    SDL_free(cwd);
    CHECK(SDL_SaveFile(curl_path, body, strlen(body)));
    chmod(curl_path, 0755);
    SDL_setenv_unsafe("TAPES_CURL", curl_path, 1);
}

static int args_have(const char *line)
{
    char *t = SDL_LoadFile("curl-args", NULL);
    int ok = t && strstr(t, line) != NULL;
    if (!ok) printf("curl was not given \"%s\"\n", line);
    SDL_free(t);
    return ok;
}

static void test_download(void)
{
    models *m = models_create(0);
    char why[400];
    mdl_result r;
    mdl_status st;
    /* done: checked and in place; what curl was given (HTTPS only, nothing of the user's) */
    fake_curl("ok");
    CHECK(models_download(m, MDIR, "ggml-small-q5_1.bin", -1, why, sizeof why) == 0);
    CHECK(poll_until(m, &r, 20000) && r.kind == MR_INSTALLED && r.checked);
    CHECK(same_files(MDIR "/ggml-small-q5_1.bin", SRC "/ggml-small-q5_1.bin") && !exists(MDIR "/ggml-small-q5_1.bin.part"));
    CHECK(args_have("\n=https\n") && args_have("--proto-redir\n") && args_have("-f\n") && args_have("-C\n-\n"));
    CHECK(args_have(MDL_FILE_URL "ggml-small-q5_1.bin\n") && args_have(".part\n"));
    {
        char *t = SDL_LoadFile("curl-args", NULL);
        CHECK(t && !strstr(t, "-H\n") && !strstr(t, "--user-agent") && !strstr(t, "-A\n") && !strstr(t, "@"));
        SDL_free(t);
    }
    /* installed already: not again */
    CHECK(models_download(m, MDIR, "ggml-small-q5_1.bin", -1, why, sizeof why) != 0 && strstr(why, "installed"));
    /* not in the catalog; no room */
    CHECK(models_download(m, MDIR, "ggml-foo.bin", -1, why, sizeof why) != 0);
    CHECK(models_download(m, MDIR, "ggml-large-v3-turbo-q5_0.bin", 100, why, sizeof why) != 0 && strstr(why, "does not fit"));

    /* slowly: the progress goes up through the .part; one job at a time */
    fake_curl("slow");
    CHECK(models_download(m, MDIR, "ggml-large-v3-turbo-q5_0.bin", -1, why, sizeof why) == 0);
    CHECK(models_download(m, MDIR, "ggml-base.bin", -1, why, sizeof why) != 0 && strstr(why, "one model at a time"));
    int64_t seen_mid = 0;
    Uint64 end = SDL_GetTicks() + 30000;
    int got = 0;
    while (!got && SDL_GetTicks() < end) {
        models_get_status(m, &st);
        if (st.job == MJ_DOWNLOAD && st.done > 0 && st.done < st.total) seen_mid = st.done;
        got = models_poll(m, &r);
        SDL_Delay(10);
    }
    CHECK(seen_mid > 0 && got && r.kind == MR_INSTALLED);
    CHECK(same_files(MDIR "/ggml-large-v3-turbo-q5_0.bin", SRC "/ggml-large-v3-turbo-q5_0.bin"));

    /* curl fails: nothing left, the row says why */
    fake_curl("fail");
    CHECK(models_download(m, MDIR, "ggml-base.bin", -1, why, sizeof why) == 0);
    CHECK(poll_until(m, &r, 20000) && r.kind == MR_FAILED && strstr(r.msg, "HTTP"));
    CHECK(!exists(MDIR "/ggml-base.bin") && !exists(MDIR "/ggml-base.bin.part"));
    int no_curl = 1;
    CHECK(strstr(models_last_error(m, "ggml-base.bin", &no_curl), "HTTP") && !no_curl);
    /* a damaged download: refused, removed */
    fake_curl("zero");
    CHECK(models_download(m, MDIR, "ggml-base.bin", -1, why, sizeof why) == 0);
    CHECK(!*models_last_error(m, "ggml-base.bin", NULL));         /* a new try: the old error goes */
    CHECK(poll_until(m, &r, 20000) && r.kind == MR_FAILED && strstr(r.msg, "download damaged, try again"));
    CHECK(!exists(MDIR "/ggml-base.bin") && !exists(MDIR "/ggml-base.bin.part"));

    /* cancel: curl killed, the .part removed */
    fake_curl("slow");
    CHECK(models_download(m, MDIR, "ggml-base.bin", -1, why, sizeof why) == 0);
    end = SDL_GetTicks() + 20000;
    do {
        SDL_Delay(20);
        models_get_status(m, &st);
    } while (st.done == 0 && SDL_GetTicks() < end);
    CHECK(st.job == MJ_DOWNLOAD && st.done > 0 && st.done < st.total);
    CHECK(models_cancel(m) == 1);
    models_get_status(m, &st);
    CHECK(st.job == MJ_NONE && !exists(MDIR "/ggml-base.bin.part") && !exists(MDIR "/ggml-base.bin"));
    CHECK(!models_poll(m, &r));

    /* the app ends while downloading: the .part stays for the next Download, which goes on */
    CHECK(models_download(m, MDIR, "ggml-base.bin", -1, why, sizeof why) == 0);
    end = SDL_GetTicks() + 20000;
    do {
        SDL_Delay(20);
        models_get_status(m, &st);
    } while (st.done == 0 && SDL_GetTicks() < end);
    models_destroy(m);
    int64_t kept = size_of(MDIR "/ggml-base.bin.part");
    CHECK(kept > 0 && kept < fake[0].size && models_part_size(MDIR, "ggml-base.bin") == kept);
    m = models_create(0);
    fake_curl("ok");
    CHECK(models_download(m, MDIR, "ggml-base.bin", -1, why, sizeof why) == 0);
    CHECK(poll_until(m, &r, 20000) && r.kind == MR_INSTALLED && same_files(MDIR "/ggml-base.bin", SRC "/ggml-base.bin"));
    /* a whole .part from before: only checked, curl is not run */
    CHECK(models_delete(MDIR, "ggml-base.bin", why, sizeof why) == 0);
    CHECK(SDL_CopyFile(SRC "/ggml-base.bin", MDIR "/ggml-base.bin.part"));
    fake_curl("fail");
    CHECK(models_download(m, MDIR, "ggml-base.bin", -1, why, sizeof why) == 0);
    models_get_status(m, &st);
    CHECK(st.job == MJ_CHECK);
    CHECK(poll_until(m, &r, 20000) && r.kind == MR_INSTALLED && !exists(MDIR "/ggml-base.bin.part"));
    CHECK(models_delete(MDIR, "ggml-base.bin", why, sizeof why) == 0);

    /* no curl at all: the row offers the download page */
    SDL_setenv_unsafe("TAPES_CURL", "/nonexistent/curl-for-tapes", 1);
    if (models_download(m, MDIR, "ggml-base.bin", -1, why, sizeof why) == 0) {
        /* some systems start the process and only its exit says (127, as a shell's "not found") */
        CHECK(poll_until(m, &r, 20000) && r.kind == MR_FAILED && strstr(r.msg, "curl is not here"));
    } else {
        CHECK(strstr(why, "download page") != NULL);
    }
    no_curl = 0;
    CHECK(*models_last_error(m, "ggml-base.bin", &no_curl) && no_curl);
    models_get_status(m, &st);
    CHECK(st.job == MJ_NONE);
    models_destroy(m);
    SDL_unsetenv_unsafe("TAPES_CURL");
}
#endif

/* ---- the app ---- */

static void step(void) { app_step(&A, 0); }

static void push(SDL_Event *e)
{
    SDL_PushEvent(e);
    step();
}

static void mouse(Uint32 type, float x, float y)
{
    SDL_Event e;
    SDL_zero(e);
    e.type = type;
    e.button.button = SDL_BUTTON_LEFT;
    e.button.down = type == SDL_EVENT_MOUSE_BUTTON_DOWN;
    e.button.clicks = 1;
    e.button.x = x * A.scale;
    e.button.y = y * A.scale;
    push(&e);
}

static const ui_hitbox *hit_of(int id, int arg)
{
    for (int i = A.ui.n_hits - 1; i >= 0; i--)
        if (A.ui.hits[i].id == id && A.ui.hits[i].arg == arg) return &A.ui.hits[i];
    return NULL;
}

static int click(int id, int arg)
{
    const ui_hitbox *h = hit_of(id, arg);
    if (!h) {
        printf("no hit box %d/%d on screen\n", id, arg);
        g_failures++;
        return 0;
    }
    float x = h->x + h->w / 2, y = h->y + h->h / 2;
    mouse(SDL_EVENT_MOUSE_BUTTON_DOWN, x, y);
    mouse(SDL_EVENT_MOUSE_BUTTON_UP, x, y);
    return 1;
}

static int drawn(const char *s) { return A.ui.trace && SDL_strcasestr(A.ui.trace, s) != NULL; }

static int drawn_n(const char *s)
{
    int n = 0;
    for (const char *p = A.ui.trace; p && (p = SDL_strcasestr(p, s)) != NULL; p += strlen(s)) n++;
    return n;
}

static void start_app(void)
{
    app_options o;
    memset(&o, 0, sizeof o);
    o.library = "lib";
    o.settings_path = "settings.txt";
    o.headless = 1;
    o.width = 1440;
    o.height = 900;
    o.scale = 1;
    o.style = -1;
    o.size = -1;
    o.save_settings = 1;
    o.virtual_input = 1;
    if (app_init(&A, &o) != 0) {
        puts("app_init failed");
        exit(1);
    }
    have_app = 1;
    A.ui.trace_on = 1;
    step();
}

static int job_running(void)
{
    mdl_status st;
    models_get_status(A.models, &st);
    return st.job != MJ_NONE;
}

static int wait_idle(int ms)
{
    Uint64 end = SDL_GetTicks() + (Uint64)ms;
    while (job_running() && SDL_GetTicks() < end) app_step(&A, 10);
    step();
    return !job_running();
}

static void test_ui(void)
{
    start_app();
    CHECK(!app_has_model(&A));
    /* a note, so the Library's inspector shows its text: no model, and the way to the list */
    int64_t t1 = 0;
    CHECK(lib_tape_create(A.lib, "Tape 01", "MC-60", &t1) == TC_OK);
    lib_side_new side = { .tape_id = t1, .side = 'A', .speed_cms = 2.4, .sample_rate = 16000, .frames = 16000 * 20,
                          .original_path = "audio/none.wav" };
    lib_note_new note = { .title = "Shopping", .start_frame = 0, .end_frame = 16000 * 20 };
    CHECK(lib_side_add(A.lib, &side, &note, 1, NULL, NULL) == TC_OK);
    app_library_changed(&A);
    library_select(&A, 1, 1, NULL);
    step();
    step();
    CHECK(drawn("No speech model installed"));
    CHECK(click(LH_GET_MODEL, 0));
    CHECK(A.dialog == DLG_PREFS && A.pref_section == PS_SPEECH);
    step();

    /* the list: one row per model of the catalog, each with its key */
    CHECK(drawn("ggml-base.bin\n") && drawn("ggml-small-q5_1.bin\n") && drawn("recommended\n"));
    CHECK(drawn_n("not installed\n") == mdl_count() && drawn_n("Download\n") == mdl_count());
    CHECK(hit_of(HIT_PREF_MODEL, 0) && hit_of(HIT_PREF_MODEL, mdl_count() - 1) && hit_of(HIT_PREF_MODEL_ADD, 0));
    CHECK(click(HIT_PREF_MODEL_ADD, 0));                /* headless: no file dialog, nothing happens */
    CHECK(A.dialog == DLG_PREFS && !job_running());

#ifndef _WIN32
    /* Download: progress in the row and the status bar, then installed and used */
    fake_curl("slow");
    CHECK(click(HIT_PREF_MODEL, 0));                    /* ggml-base.bin */
    CHECK(job_running());
    Uint64 end = SDL_GetTicks() + 20000;
    int seen = 0;
    while (job_running() && SDL_GetTicks() < end) {
        app_step(&A, 20);
        seen |= drawn("downloading ") && drawn("Model\n") && drawn("Cancel\n");
    }
    step();
    CHECK(seen && !job_running());
    CHECK(exists(MDIR "/ggml-base.bin") && same_files(MDIR "/ggml-base.bin", SRC "/ggml-base.bin"));
    char path[1200];
    CHECK(app_quality_model(&A, Q_QUICK, path, sizeof path) && !strcmp(path, MDIR "/ggml-base.bin"));
    CHECK(app_has_model(&A) && !strcmp(A.model_path, MDIR "/ggml-base.bin"));
    CHECK(drawn("installed \xC2\xB7 in use\n") && drawn("live text uses it\n") && drawn("Delete\n"));
    CHECK(drawn_n("not installed\n") == mdl_count() - 1);
    CHECK(app_notice_text(&A) && strstr(app_notice_text(&A), "ggml-base.bin is installed: Quick"));

    /* Cancel from the row: the .part goes */
    CHECK(click(HIT_PREF_MODEL, 1));                    /* ggml-small-q5_1.bin */
    end = SDL_GetTicks() + 20000;
    while (models_part_size(MDIR, "ggml-small-q5_1.bin") == 0 && SDL_GetTicks() < end) app_step(&A, 20);
    CHECK(job_running() && drawn("Cancel\n"));
    CHECK(click(HIT_PREF_MODEL, 1));
    CHECK(!job_running() && !exists(MDIR "/ggml-small-q5_1.bin.part"));

    /* Delete asks first */
    CHECK(click(HIT_PREF_MODEL, 0));
    step();
    CHECK(drawn("Delete? Click again\n") && exists(MDIR "/ggml-base.bin"));
    CHECK(click(HIT_PREF_MODEL, 0));
    step();
    CHECK(!exists(MDIR "/ggml-base.bin") && !app_has_model(&A) && drawn_n("not installed\n") == mdl_count());
    /* a click elsewhere takes the question back */
    fake_curl("ok");
    CHECK(click(HIT_PREF_MODEL, 2));
    CHECK(wait_idle(20000) && exists(MDIR "/ggml-large-v3-turbo-q5_0.bin") && app_quality(&A) == Q_CAREFUL);
    CHECK(click(HIT_PREF_MODEL, 2));
    step();
    CHECK(drawn("Delete? Click again\n"));
    CHECK(click(HIT_PREF_SECTION, PS_SPEECH));
    step();
    CHECK(!drawn("Delete? Click again\n") && exists(MDIR "/ggml-large-v3-turbo-q5_0.bin"));
    SDL_unsetenv_unsafe("TAPES_CURL");
#endif

    /* a file dropped on the window: a .bin is added (here one not in the catalog: its own row) */
    char hex[65];
    make_model(SRC "/ggml-mine.bin", 3000, 7, hex);
    char *cwd = SDL_GetCurrentDirectory();
    char drop[1200];
    snprintf(drop, sizeof drop, "%s" SRC "/ggml-mine.bin", cwd ? cwd : "");
    SDL_free(cwd);
    SDL_Event e;
    SDL_zero(e);
    e.type = SDL_EVENT_DROP_FILE;
    e.drop.data = drop;
    app_handle_event(&A, &e);
    CHECK(wait_idle(10000) && exists(MDIR "/ggml-mine.bin"));
    CHECK(app_notice_text(&A) && strstr(app_notice_text(&A), "not checked: not one of the known models"));
    CHECK(drawn("ggml-mine.bin\n") && drawn("not one of the known models\n") && drawn("Other\n"));
    /* the same again: never over it */
    app_handle_event(&A, &e);
    step();
    CHECK(!job_running() && app_notice_text(&A) && strstr(app_notice_text(&A), "already"));
    /* anything else dropped is left as it was */
    snprintf(drop, sizeof drop, "%s", "notes.txt");
    unsigned gen = A.notice_gen;
    app_handle_event(&A, &e);
    step();
    CHECK(!job_running() && A.notice_gen == gen);

    app_shutdown(&A);
    have_app = 0;
}

int main(void)
{
    if (testdir_enter("test_models") != 0) return 1;
    test_catalog();
    make_sources();
    SDL_CreateDirectory("lib");                         /* the library folder, as the app has it */
    mdl_set_catalog(fake, 3);
    test_add();
#ifndef _WIN32
    test_download();
#else
    puts("fake curl: a POSIX shell script, skipped on Windows");
#endif
    /* the app's models folder from the start */
    char why[400];
    for (int i = 0; i < 3; i++) models_delete(MDIR, fake[i].file, why, sizeof why);
    test_ui();
    mdl_set_catalog(NULL, 0);
    testdir_leave();
    TEST_DONE();
}
