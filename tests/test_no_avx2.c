/* A computer whose processor lacks AVX2, which the packages' whisper.cpp is built for: a call into it
 * would end the program. Driven headless with TAPES_NO_AVX2=1 (set by ctest), with a model file in the
 * library: speech_load and the graphics card say no without calling whisper, the Library, Record,
 * Review's Save options and Preferences say why, and no model is downloaded or added. */
#include <stdlib.h>
#include <string.h>

#include <SDL3/SDL.h>

#include "app.h"
#include "library_screen.h"
#include "prefs.h"
#include "speech.h"
#include "testdir.h"
#include "testutil.h"
#include "wav.h"

#define ROOT "test_no_avx2_tmp"
#define SETTINGS ROOT "/settings.txt"
#define RATE 8000
#define MODEL ROOT "/models/ggml-base.bin"
#define WHY "cannot run on this computer"

static app A;

static int drawn(const char *s)
{
    app_step(&A, 0);
    return A.ui.trace && strstr(A.ui.trace, s) != NULL;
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

int main(void)
{
    if (!SDL_getenv("TAPES_NO_AVX2")) {
        puts("run by ctest, with TAPES_NO_AVX2=1");
        return 1;
    }
    if (testdir_enter("test_no_avx2") != 0) return 1;
    rm_root();
    CHECK(SDL_CreateDirectory(ROOT "/audio") && SDL_CreateDirectory(ROOT "/models"));
    CHECK(SDL_SaveFile(MODEL, "lmgg", 4));      /* the magic: speech_load would hand it to whisper */
    int64_t id = make_library();

    char err[300] = "", name[200] = "x";
    CHECK(speech_cannot() && strstr(speech_cannot(), WHY));
    CHECK(!speech_load(MODEL, err, sizeof err) && strstr(err, WHY));
    int gpu = speech_gpu_find(name, sizeof name);
    CHECK((gpu == SPEECH_GPU_NONE || gpu == SPEECH_GPU_NOT_BUILT) && !name[0]);     /* the Intel Macs' build has none */
    CHECK(speech_gpu_peek(NULL, 0) == gpu);

    app_options o;
    memset(&o, 0, sizeof o);
    o.library = ROOT;
    o.settings_path = SETTINGS;
    o.headless = 1;
    o.width = 1440;
    o.height = 900;
    o.scale = 1;
    if (app_init(&A, &o) != 0) {
        puts("app_init failed");
        app_shutdown(&A);
        return 1;
    }
    A.ui.trace_on = 1;

    /* the Library: why, and no key to the model list; nothing is queued */
    CHECK(!app_has_model(&A) && drawn(WHY) && !drawn("Get a model") && !drawn("No speech model installed"));
    CHECK(app_transcribe(&A, id) != 0 && tr_note_state(A.tr, id, NULL) == TR_NONE);

    /* Record: live text says why (it is on at first) */
    A.cur = TAB_RECORD;
    CHECK(A.set.live_text && drawn(WHY) && !drawn("Live text needs the Quick model"));

    /* Preferences, Speech to text: why, the graphics card not looked for; Download and Add do nothing */
    CHECK(app_model_download(&A, "ggml-tiny.bin") != 0 && app_model_add(&A, MODEL) != 0);
    mdl_status st;
    models_get_status(A.models, &st);
    CHECK(st.job == MJ_NONE);
    prefs_open_at(&A, PS_SPEECH);
    CHECK(drawn("Everything else in Tapes works") && drawn(WHY));

    app_shutdown(&A);
    rm_root();
    testdir_leave();
    TEST_DONE();
}
