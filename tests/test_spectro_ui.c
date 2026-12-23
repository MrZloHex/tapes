/* The spectrogram in Review's main view and the Library's Note panel, driven headless: it
 * draws once its tiles are made (on its own thread; the waveform shows until then), the WAVE /
 * SPECTRUM / BOTH switch and its setting kept over a restart, zoom, the cleaned copy, a tone
 * bright at its height and the hiss dark, and the tiles kept within their bound. Prints how long
 * the first tile and the whole view took. */
#include <stdlib.h>
#include <string.h>

#include <SDL3/SDL.h>

#include "app.h"
#include "library_screen.h"
#include "review_screen.h"
#include "specgram.h"
#include "testdir.h"
#include "testutil.h"
#include "wav.h"

#define ROOT "test_spectro_ui_tmp"
#define SETTINGS ROOT "/settings.txt"
#define SR 48000
#define TONE_HZ 3000.0                  /* off the middle, where the waveform is drawn over it */

static app A;

static SDL_EnumerationResult SDLCALL rm_entry(void *ud, const char *dir, const char *name);

static void rm_tree(const char *path)
{
    SDL_PathInfo info;
    if (!SDL_GetPathInfo(path, &info)) return;
    if (info.type == SDL_PATHTYPE_DIRECTORY) SDL_EnumerateDirectory(path, rm_entry, NULL);
    SDL_RemovePath(path);
}

static SDL_EnumerationResult SDLCALL rm_entry(void *ud, const char *dir, const char *name)
{
    (void)ud;
    char p[1200];
    snprintf(p, sizeof p, "%s%s", dir, name);
    rm_tree(p);
    return SDL_ENUM_CONTINUE;
}

/* 20 s: hiss at -60 dB, a voice-like hum of harmonics from 2 to 6 s, a 3 kHz tone at -12 dB from 8 to 12 s. */
static void write_side(const char *path)
{
    int64_t n = 20 * SR;
    float *x = calloc((size_t)n, sizeof *x);
    add_noise(x, 0, n, -60);
    for (int h = 1; h <= 8; h++) add_sine(x, 2 * SR, 6 * SR, 150.0 * h, 0.2 / h, SR);
    add_sine(x, 8 * SR, 12 * SR, TONE_HZ, 0.25, SR);
    wav_writer *w;
    CHECK(wav_writer_open_bits(path, SR, 24, &w) == TC_OK && wav_writer_append(w, x, n) == TC_OK &&
          wav_writer_close(w) == TC_OK);
    free(x);
}

static void start_app(void)
{
    app_options o;
    memset(&o, 0, sizeof o);
    o.library = ROOT;
    o.settings_path = SETTINGS;
    o.headless = 1;
    o.width = 1440;
    o.height = 900;
    o.scale = 1;
    o.save_settings = 1;
    o.virtual_input = 1;
    if (app_init(&A, &o) != 0) {
        puts("app_init failed");
        exit(1);
    }
}

static void step(void) { app_step(&A, 0); }

static void push(SDL_Event *e)
{
    SDL_PushEvent(e);
    step();
}

static void key(SDL_Keycode k)
{
    SDL_Event e;
    SDL_zero(e);
    e.type = SDL_EVENT_KEY_DOWN;
    e.key.key = k;
    e.key.down = true;
    push(&e);
}

static int click(int id, int arg)
{
    for (int i = A.ui.n_hits - 1; i >= 0; i--) {
        const ui_hitbox *h = &A.ui.hits[i];
        if (h->id != id || h->arg != arg) continue;
        SDL_Event e;
        SDL_zero(e);
        e.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
        e.button.button = SDL_BUTTON_LEFT;
        e.button.down = true;
        e.button.clicks = 1;
        e.button.x = h->x + h->w / 2;
        e.button.y = h->y + h->h / 2;
        push(&e);
        e.type = SDL_EVENT_MOUSE_BUTTON_UP;
        e.button.down = false;
        push(&e);
        return 1;
    }
    printf("no hit box %d/%d on screen\n", id, arg);
    g_failures++;
    return 0;
}

static int wait_for(int (*cond)(void), int ms)
{
    Uint64 end = SDL_GetTicks() + (Uint64)ms;
    while (SDL_GetTicks() < end) {
        if (cond()) return 1;
        app_step(&A, 10);
    }
    return cond();
}

static int rv_ready(void) { return review_ready(&A) && !review_working(&A); }
static int rv_drawn(void) { return review_spec_cover(&A) >= 0.999f && sg_pending(A.spec) == 0; }
static int made_one(void)
{
    sg_info in;
    sg_get_info(A.spec, &in);
    return in.made > 0 && in.ready > 0;
}
static int lib_drawn(void) { return library_spec_cover(&A) >= 0.999f && sg_pending(A.spec) == 0; }
static int preview(void) { return review_preview_ready(&A) && !review_working(&A); }

/* The colour drawn at a logical point, as its brightness. */
static float lum_at(float x, float y)
{
    Uint8 r = 0, g = 0, b = 0, al = 0;
    CHECK(A.surface && SDL_ReadSurfacePixel(A.surface, (int)(x * A.scale), (int)(y * A.scale), &r, &g, &b, &al));
    return 0.2126f * r + 0.7152f * g + 0.0722f * b;
}

static int settings_say(const char *line)
{
    size_t len;
    char *t = SDL_LoadFile(SETTINGS, &len);
    int ok = t && strstr(t, line);
    SDL_free(t);
    return ok;
}

int main(void)
{
    if (testdir_enter("test_spectro_ui") != 0) return 1;
    rm_tree(ROOT);
    SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy");
    SDL_SetHint(SDL_HINT_AUDIO_DRIVER, "dummy");
    /* a tape with a saved side B of one note, and side A waiting in Review */
    {
        lib *l;
        int64_t tape;
        CHECK(lib_open(ROOT, &l) == TC_OK);
        CHECK(lib_tape_create(l, "Alpha", "MC-60", &tape) == TC_OK);
        char dir[256], rel_b[256], rel_a[256], abs[512];
        snprintf(dir, sizeof dir, ROOT "/audio/tape-%lld", (long long)tape);
        CHECK(SDL_CreateDirectory(dir));
        snprintf(rel_b, sizeof rel_b, "audio/tape-%lld/side-B-20261218-110000-original.wav", (long long)tape);
        snprintf(rel_a, sizeof rel_a, "audio/tape-%lld/side-A-20261218-120000-original.wav", (long long)tape);
        snprintf(abs, sizeof abs, ROOT "/%s", rel_b);
        write_side(abs);
        snprintf(abs, sizeof abs, ROOT "/%s", rel_a);
        write_side(abs);
        lib_side_new sd;
        memset(&sd, 0, sizeof sd);
        sd.tape_id = tape;
        sd.side = 'B';
        sd.speed_cms = 2.4;
        sd.sample_rate = SR;
        sd.frames = 20 * SR;
        sd.original_path = rel_b;
        clean_settings_default(&sd.clean);
        lib_note_new nn = { "Tone", 0, 20 * SR, NULL, NULL, NULL };
        CHECK(lib_side_add(l, &sd, &nn, 1, NULL, NULL) == TC_OK);
        lib_pending p = { tape, 'A', 2.4, rel_a, SR, 0 };
        CHECK(lib_pending_set(l, &p) == TC_OK);
        lib_close(l);
    }
    start_app();
    CHECK(A.spec != NULL);
    CHECK(A.set.view_review == SET_VIEW_BOTH && A.set.view_library == SET_VIEW_BOTH);   /* as the mockups */

    /* Review: Both at first; the waveform until the tiles are made, then the whole view */
    key(SDLK_3);
    CHECK(A.cur == TAB_REVIEW);
    CHECK(wait_for(rv_ready, 20000));
    Uint64 t0 = SDL_GetTicks();
    step();
    CHECK(review_spec_cover(&A) >= 0);
    CHECK(wait_for(made_one, 20000));
    Uint64 t1 = SDL_GetTicks();
    CHECK(wait_for(rv_drawn, 20000));
    Uint64 t2 = SDL_GetTicks();
    printf("Review, 20 s side at 1440 x 900: first tile after %d ms, the whole view after %d ms\n", (int)(t1 - t0),
           (int)(t2 - t0));

    /* Wave: no spectrogram; the choice is kept */
    click(VH_VIEW, SET_VIEW_WAVE);
    CHECK(A.set.view_review == SET_VIEW_WAVE && review_spec_cover(&A) < 0);
    CHECK(settings_say("view_review=wave"));
    /* Spectrum: the tone bright at its height, the hiss dark */
    click(VH_VIEW, SET_VIEW_SPECTRUM);
    CHECK(A.set.view_review == SET_VIEW_SPECTRUM && settings_say("view_review=spectrum"));
    CHECK(wait_for(rv_drawn, 20000));
    step();
    float r[4];
    review_wave_rect(&A, r);
    CHECK(r[2] > 100 && r[3] > 100);
    float ty = r[1] + 1 + (r[3] - 2) * (1 - spectro_freq_pos(SR, TONE_HZ));
    float tone = lum_at(r[0] + r[2] * 10 / 20.0f, ty), hiss = lum_at(r[0] + r[2] * 15 / 20.0f, ty);
    float low = lum_at(r[0] + r[2] * 4 / 20.0f, r[1] + 1 + (r[3] - 2) * (1 - spectro_freq_pos(SR, 150)));
    printf("brightness: tone %.0f, hiss %.0f, 150 Hz %.0f\n", tone, hiss, low);
    CHECK(tone > 150 && hiss < 90 && low > 120);

    /* zoomed in, scrolled: drawn again from its own tiles */
    click(VH_ZOOM, 1);
    click(VH_ZOOM, 1);
    CHECK(review_zoom(&A) == 4);
    CHECK(wait_for(rv_drawn, 20000));
    /* the cleaned copy: its own tiles over its note */
    sg_info before, after;
    sg_get_info(A.spec, &before);
    review_set_cleaned(&A, 1);
    step();
    CHECK(wait_for(preview, 30000));
    step();
    CHECK(wait_for(rv_drawn, 20000));
    sg_get_info(A.spec, &after);
    CHECK(after.made > before.made);
    CHECK(after.ready <= SG_SLOTS);

    /* Library: the note's spectrogram in the Note panel (Both), then Spectrum, kept */
    key(SDLK_1);
    CHECK(A.cur == TAB_LIBRARY);
    library_select(&A, 1, 1, NULL);
    CHECK(wait_for(lib_drawn, 20000));
    click(LH_VIEW, SET_VIEW_SPECTRUM);
    CHECK(A.set.view_library == SET_VIEW_SPECTRUM && settings_say("view_library=spectrum"));
    CHECK(wait_for(lib_drawn, 20000));
    step();
    library_note_rect(&A, r);
    ty = r[1] + r[3] * (1 - spectro_freq_pos(SR, TONE_HZ));
    tone = lum_at(r[0] + r[2] * 10 / 20.0f, ty);
    hiss = lum_at(r[0] + r[2] * 15 / 20.0f, ty);
    printf("Note panel brightness: tone %.0f, hiss %.0f\n", tone, hiss);
    CHECK(tone > 150 && hiss < 90);
    click(LH_VIEW, SET_VIEW_WAVE);
    CHECK(library_spec_cover(&A) < 0);
    click(LH_VIEW, SET_VIEW_SPECTRUM);

    /* the settings over a restart */
    app_shutdown(&A);
    start_app();
    CHECK(A.set.view_review == SET_VIEW_SPECTRUM && A.set.view_library == SET_VIEW_SPECTRUM);
    app_shutdown(&A);
    rm_tree(ROOT);
    testdir_leave();
    TEST_DONE();
}
