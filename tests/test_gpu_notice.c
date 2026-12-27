/* The notice of a model's first run on the graphics card, driven headless (dummy video and audio) with no
 * GPU and no model: the transcription's running note is shown as running on one (tr_demo_device). While
 * whisper has not been through anything yet, the Library's text, the Inspector's key and the toolbar's
 * chip say the graphics card is being prepared; once it has, the notice goes and model@device is kept in
 * the settings, so the next run of that model there shows none (nor one that ran there before, by its
 * speed record); the CPU never does, another model on that card does. */
#include <stdlib.h>
#include <string.h>

#include <SDL3/SDL.h>

#include "app.h"
#include "library_screen.h"
#include "testdir.h"
#include "testutil.h"
#include "wav.h"

#define ROOT "test_gpu_notice_tmp"
#define SETTINGS ROOT "/settings.txt"
#define RATE 8000
#define GPU "Test GPU (Vulkan)"
#define MODEL "ggml-base.bin"

static app A;

static void step(void) { app_step(&A, 0); }

static int drawn(const char *s)
{
    step();
    return A.ui.trace && strstr(A.ui.trace, s) != NULL;
}

static int file_has(const char *want)
{
    size_t n = 0;
    char *t = SDL_LoadFile(SETTINGS, &n);
    int ok = t && strstr(t, want) != NULL;
    SDL_free(t);
    return ok;
}

static SDL_EnumerationResult SDLCALL rm_entry(void *ud, const char *dir, const char *name)
{
    (void)ud;
    char p[1200];
    snprintf(p, sizeof p, "%s%s", dir, name);
    SDL_PathInfo info;
    if (SDL_GetPathInfo(p, &info) && info.type == SDL_PATHTYPE_DIRECTORY) SDL_EnumerateDirectory(p, rm_entry, NULL);
    SDL_RemovePath(p);
    return SDL_ENUM_CONTINUE;
}

static void rm_root(void)
{
    SDL_EnumerateDirectory(ROOT, rm_entry, NULL);
    SDL_RemovePath(ROOT);
}

/* One tape, one note without text. */
static int64_t make_library(void)
{
    lib *l;
    CHECK(lib_open(ROOT, &l) == TC_OK);
    int64_t t, id = 0;
    CHECK(lib_tape_create(l, "Alpha", "MC-60", &t) == TC_OK);
    float *x = calloc((size_t)(8 * RATE), sizeof *x);
    for (int i = 0; x && i < 8 * RATE; i++) x[i] = (i / 20) % 2 ? 0.2f : -0.2f;
    CHECK(x && wav_write(ROOT "/audio/a.wav", x, 8 * RATE, RATE) == TC_OK);
    free(x);
    lib_side_new sa = { t, 'A', 2.4, RATE, 8 * RATE, "audio/a.wav", 1766577600, { 0 } };
    clean_settings_default(&sa.clean);
    lib_note_new n = { "A note", 0, 8 * RATE, NULL, "", "" };
    CHECK(lib_side_add(l, &sa, &n, 1, NULL, &id) == TC_OK);
    lib_close(l);
    return id;
}

/* The note shown as running on device, whisper through its first piece (worked) or not. */
static void running(int64_t id, const char *model, const char *device, int worked)
{
    tr_demo_state(A.tr, id, 0, NULL, 0, NULL, 0, 0);
    tr_demo_device(A.tr, model, device, worked);
    step();
}

int main(void)
{
    if (testdir_enter("test_gpu_notice") != 0) return 1;
    rm_root();
    CHECK(SDL_CreateDirectory(ROOT "/audio"));
    int64_t id = make_library();

    SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy");
    SDL_SetHint(SDL_HINT_AUDIO_DRIVER, "dummy");
    app_options o;
    memset(&o, 0, sizeof o);
    o.library = ROOT;
    o.settings_path = SETTINGS;
    o.headless = 1;
    o.width = 1440;
    o.height = 900;
    o.scale = 1;
    o.save_settings = 1;
    if (app_init(&A, &o) != 0) {
        puts("app_init failed");
        app_shutdown(&A);
        return 1;
    }
    A.ui.trace_on = 1;
    step();
    libscreen *s = A.state[TAB_LIBRARY];
    CHECK(s->n_notes == 1 && s->notes[s->cur].id == id && A.set.n_gpu_ready == 0);

    /* the first run of the model on the card, nothing through yet: the notice where its progress shows */
    running(id, MODEL, GPU, 0);
    CHECK(app_tr_preparing(&A, id) && app_tr_preparing(&A, 0) && !app_tr_preparing(&A, id + 1));
    CHECK(drawn(APP_GPU_PREPARING "\xE2\x80\xA6\n") && drawn("Preparing the graphics card\xE2\x80\xA6\n") &&
          drawn("note 1 of 1 \xC2\xB7 preparing the graphics card"));
    /* through its first piece: gone, and kept */
    tr_demo_device(A.tr, MODEL, GPU, 1);
    step();
    CHECK(!app_tr_preparing(&A, id) && !drawn(APP_GPU_PREPARING) && !drawn("preparing the graphics card") &&
          drawn("Speech to text is working"));
    CHECK(A.set.n_gpu_ready == 1 && settings_gpu_ready(&A.set, MODEL "@" GPU) && file_has("gpu_ready=" MODEL "@" GPU "\n"));
    /* the next run of it there: none */
    running(id, MODEL, GPU, 0);
    CHECK(!app_tr_preparing(&A, id) && !drawn(APP_GPU_PREPARING));
    /* the CPU: never */
    running(id, "ggml-small.bin", "CPU", 0);
    CHECK(!app_tr_preparing(&A, id) && !drawn(APP_GPU_PREPARING));
    /* another model on that card: its own first time */
    running(id, "ggml-small.bin", GPU, 0);
    CHECK(app_tr_preparing(&A, id) && drawn(APP_GPU_PREPARING));
    /* one that ran there before the notice was kept (a speed record): none */
    settings_add_speed(&A.set, "ggml-medium.bin@" GPU, 60, 6);
    running(id, "ggml-medium.bin", GPU, 0);
    CHECK(!app_tr_preparing(&A, id) && !drawn(APP_GPU_PREPARING));
    /* the same rule for live text (Record): a GPU, never prepared, nothing through */
    CHECK(app_gpu_preparing(&A, "ggml-tiny.bin", GPU, 0) && !app_gpu_preparing(&A, "ggml-tiny.bin", GPU, 1) &&
          !app_gpu_preparing(&A, "ggml-tiny.bin", "CPU", 0) && !app_gpu_preparing(&A, MODEL, GPU, 0) &&
          !app_gpu_preparing(&A, "ggml-tiny.bin", "", 0));
    tr_cancel_all(A.tr);
    app_shutdown(&A);

    /* kept over a restart, the newest first, at most SETTINGS_GPU_READY */
    settings st;
    CHECK(settings_load(&st, SETTINGS) == 0 && st.n_gpu_ready >= 1 && settings_gpu_ready(&st, MODEL "@" GPU));
    settings_default(&st);
    for (int i = 0; i < SETTINGS_GPU_READY + 2; i++) {
        char k[64];
        snprintf(k, sizeof k, "m%d.bin@" GPU, i);
        settings_add_gpu_ready(&st, k);
    }
    settings_add_gpu_ready(&st, "m5.bin@" GPU);                /* again: to the front, not twice */
    CHECK(st.n_gpu_ready == SETTINGS_GPU_READY && !strcmp(st.gpu_ready[0], "m5.bin@" GPU) &&
          !settings_gpu_ready(&st, "m0.bin@" GPU) && settings_gpu_ready(&st, "m9.bin@" GPU));
    int fives = 0;
    for (int i = 0; i < st.n_gpu_ready; i++) fives += !strcmp(st.gpu_ready[i], "m5.bin@" GPU);
    CHECK(fives == 1);
    settings_add_gpu_ready(&st, "bad\nkey");
    CHECK(!settings_gpu_ready(&st, "bad\nkey"));
    rm_root();
    testdir_leave();
    TEST_DONE();
}
