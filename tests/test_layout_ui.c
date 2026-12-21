/* Dragging the borders between panels in the headless app (dummy drivers), through
 * SDL events: Library's columns and its Notes / Text border, the weights saved in the
 * settings file and read back after a restart, the double click, Preferences' Reset
 * layout, a settings file with garbage in it, and Review's two splits. */
#include <stdlib.h>
#include <string.h>

#include <SDL3/SDL.h>

#include "app.h"
#include "common.h"
#include "library_screen.h"
#include "record_screen.h"
#include "review_screen.h"
#include "testutil.h"
#include "wav.h"

#define ROOT "test_layout_ui_tmp"
#define SETTINGS ROOT "/settings.txt"
#define SIDE_WAV ROOT "/side.wav"

static app A;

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

static void cleanup(void)
{
    SDL_EnumerateDirectory(ROOT, rm_entry, NULL);
    SDL_RemovePath(ROOT);
}

static void step(void) { app_step(&A, 0); }

static void mouse(Uint32 type, float x, float y, int clicks)
{
    SDL_Event e;
    SDL_zero(e);
    e.type = type;
    if (type == SDL_EVENT_MOUSE_MOTION) {
        e.motion.x = x * A.scale;
        e.motion.y = y * A.scale;
    } else {
        e.button.button = SDL_BUTTON_LEFT;
        e.button.down = type == SDL_EVENT_MOUSE_BUTTON_DOWN;
        e.button.clicks = (Uint8)clicks;
        e.button.x = x * A.scale;
        e.button.y = y * A.scale;
    }
    SDL_PushEvent(&e);
    step();
}

static void key(SDL_Keycode k, SDL_Keymod mod)
{
    SDL_Event e;
    SDL_zero(e);
    e.type = SDL_EVENT_KEY_DOWN;
    e.key.key = k;
    e.key.mod = mod;
    e.key.down = true;
    SDL_PushEvent(&e);
    step();
}

static void start_app(int w, int h)
{
    app_options o;
    memset(&o, 0, sizeof o);
    o.library = ROOT;
    o.settings_path = SETTINGS;
    o.headless = 1;
    o.width = w;
    o.height = h;
    o.scale = 1;
    o.style = -1;
    o.size = -1;
    o.save_settings = 1;
    o.virtual_input = 1;
    if (app_init(&A, &o) != 0) {
        puts("app_init failed");
        exit(1);
    }
    step();
}

static char *file_text(void) { return SDL_LoadFile(SETTINGS, NULL); }

static int file_has(const char *s)
{
    char *t = file_text();
    int ok = t && strstr(t, s);
    SDL_free(t);
    return ok;
}

static void write_settings(const char *text)
{
    SDL_IOStream *io = SDL_IOFromFile(SETTINGS, "wb");
    if (io) {
        SDL_WriteIO(io, text, strlen(text));
        SDL_CloseIO(io);
    }
}

/* The split (the one registered with this view's weights, id) of the last frame. */
static const lay_split *split_of(int view, int id)
{
    for (int i = 0; i < A.lay.n; i++)
        if (A.lay.sp[i].st == &A.set.layout[view] && A.lay.sp[i].id == id) return &A.lay.sp[i];
    printf("no split %d/%d in the last frame\n", view, id);
    g_failures++;
    return NULL;
}

/* Drags the border after item a of a split by (dx, dy) in several motions, as a hand would. */
static void drag_border(int view, int id, int a, float dx, float dy)
{
    const lay_split *s = split_of(view, id);
    lay_rect b;
    if (!s || !lay_band(s, a, &b)) {
        g_failures++;
        puts("no border to drag");
        return;
    }
    float x = b.x + b.w / 2, y = b.y + b.h / 2;
    mouse(SDL_EVENT_MOUSE_MOTION, x, y, 0);
    mouse(SDL_EVENT_MOUSE_BUTTON_DOWN, x, y, 1);
    for (int k = 1; k <= 4; k++) mouse(SDL_EVENT_MOUSE_MOTION, x + dx * (float)k / 4, y + dy * (float)k / 4, 0);
    mouse(SDL_EVENT_MOUSE_BUTTON_UP, x + dx, y + dy, 1);
}

static float panel_w(int view, int id, int i)
{
    const lay_split *s = split_of(view, id);
    return s ? s->rect[i].w : 0;
}

static float panel_h(int view, int id, int i)
{
    const lay_split *s = split_of(view, id);
    return s ? s->rect[i].h : 0;
}

static int review_idle(void) { return review_ready(&A) && !review_working(&A); }

static int wait_for(int (*cond)(void), int ms)
{
    Uint64 end = SDL_GetTicks() + (Uint64)ms;
    while (SDL_GetTicks() < end) {
        if (cond()) return 1;
        app_step(&A, 10);
    }
    return cond();
}

static void test_library(void)
{
    start_app(1440, 900);
    CHECK(A.cur == TAB_LIBRARY);
    CHECK(file_text() == NULL || !file_has("layout_"));
    /* the defaults: the widths of the old fixed layout at this size */
    CHECK_NEAR(panel_w(LAY_LIBRARY, 0, 0), 240, 1);
    CHECK_NEAR(panel_w(LAY_LIBRARY, 0, 2), 320, 1);
    float mid0 = panel_w(LAY_LIBRARY, 0, 1);

    /* hovering a border shows the highlight and does not change anything */
    const lay_split *s = split_of(LAY_LIBRARY, 0);
    lay_rect b;
    CHECK(s && lay_band(s, 0, &b));
    mouse(SDL_EVENT_MOUSE_MOTION, b.x + b.w / 2, b.y + 100, 0);
    CHECK(A.lay.hover);

    drag_border(LAY_LIBRARY, 0, 0, 80, 0);
    step();
    CHECK_NEAR(panel_w(LAY_LIBRARY, 0, 0), 320, 1);
    CHECK_NEAR(panel_w(LAY_LIBRARY, 0, 1), mid0 - 80, 1);
    CHECK_NEAR(panel_w(LAY_LIBRARY, 0, 2), 320, 1);
    CHECK(!A.lay.dragging);
    CHECK(file_has("layout_library="));

    /* the second border, to the left: the inspector grows */
    drag_border(LAY_LIBRARY, 0, 1, -60, 0);
    CHECK_NEAR(panel_w(LAY_LIBRARY, 0, 2), 380, 1);
    CHECK_NEAR(panel_w(LAY_LIBRARY, 0, 0), 320, 1);

    /* Notes over Text (the demo-less library has no notes: no text panel, hence no border yet) */
    CHECK(!split_of(LAY_LIBRARY, 1) || !lay_band(split_of(LAY_LIBRARY, 1), 1, &b));

    /* a restart: the weights come back from the file; so do they in another window size, as proportions */
    float wl = panel_w(LAY_LIBRARY, 0, 0), wr = panel_w(LAY_LIBRARY, 0, 2);
    app_shutdown(&A);
    start_app(1440, 900);
    CHECK_NEAR(panel_w(LAY_LIBRARY, 0, 0), wl, 1);
    CHECK_NEAR(panel_w(LAY_LIBRARY, 0, 2), wr, 1);
    app_shutdown(&A);
    start_app(1920, 1080);
    CHECK_NEAR(panel_w(LAY_LIBRARY, 0, 0) / panel_w(LAY_LIBRARY, 0, 2), wl / wr, 0.01);
    CHECK(panel_w(LAY_LIBRARY, 0, 0) > wl);

    /* a double click on a border: the defaults are back, and saved */
    const lay_split *s2 = split_of(LAY_LIBRARY, 0);
    CHECK(s2 && lay_band(s2, 0, &b));
    float x = b.x + b.w / 2, y = b.y + 200;
    mouse(SDL_EVENT_MOUSE_BUTTON_DOWN, x, y, 1);
    mouse(SDL_EVENT_MOUSE_BUTTON_UP, x, y, 1);
    mouse(SDL_EVENT_MOUSE_BUTTON_DOWN, x, y, 2);
    mouse(SDL_EVENT_MOUSE_BUTTON_UP, x, y, 2);
    step();
    CHECK(!A.lay.dragging);
    CHECK_NEAR(panel_w(LAY_LIBRARY, 0, 0) / panel_w(LAY_LIBRARY, 0, 2), 240.0 / 320.0, 0.01);
    CHECK(!file_has("layout_library="));

    /* Preferences' Reset layout asks first; it works even in a view that has no splitters of its own */
    drag_border(LAY_LIBRARY, 0, 0, 50, 0);
    CHECK(file_has("layout_library="));
    key(SDLK_COMMA, SDL_KMOD_LCTRL);
    CHECK(A.dialog == DLG_PREFS);
    step();
    const ui_hitbox *h = NULL;
    for (int i = A.ui.n_hits - 1; i >= 0 && !h; i--)
        if (A.ui.hits[i].id == HIT_PREF_RESET && A.ui.hits[i].arg == 2) h = &A.ui.hits[i];
    CHECK(h != NULL);
    if (h) {
        float cx = h->x + h->w / 2, cy = h->y + h->h / 2;
        mouse(SDL_EVENT_MOUSE_BUTTON_DOWN, cx, cy, 1);
        mouse(SDL_EVENT_MOUSE_BUTTON_UP, cx, cy, 1);
        CHECK(A.pref_confirm == 3 && file_has("layout_library="));
        mouse(SDL_EVENT_MOUSE_BUTTON_DOWN, cx, cy, 1);
        mouse(SDL_EVENT_MOUSE_BUTTON_UP, cx, cy, 1);
        CHECK(A.pref_confirm == 0 && !file_has("layout_library="));
    }
    /* a border under the open dialog is not hovered or dragged */
    key(SDLK_ESCAPE, 0);
    step();
    CHECK_NEAR(panel_w(LAY_LIBRARY, 0, 0) / panel_w(LAY_LIBRARY, 0, 2), 240.0 / 320.0, 0.01);
    app_shutdown(&A);
}

static void test_files(void)
{
    /* garbage in the weights: the defaults, and the rest of the file is read as always */
    write_settings("style=light\nlayout_library=1,2;9,x\nlayout_review=abc\nvolume=33\n");
    start_app(1440, 900);
    CHECK(A.set.style == STYLE_LIGHT && A.set.volume == 33);
    CHECK_NEAR(panel_w(LAY_LIBRARY, 0, 0), 240, 1);
    app_shutdown(&A);
    /* weights of the right shape are taken */
    write_settings("layout_library=1,3,1;0\n");
    start_app(1440, 900);
    CHECK_NEAR(panel_w(LAY_LIBRARY, 0, 0) / panel_w(LAY_LIBRARY, 0, 1), 1.0 / 3.0, 0.01);
    app_shutdown(&A);
    /* a file written before layouts existed */
    write_settings("# tapes settings\nstyle=studio\nsize=0\nwindow=1440x900\nvolume=67\n");
    start_app(1440, 900);
    CHECK_NEAR(panel_w(LAY_LIBRARY, 0, 1), 784, 2);
    app_shutdown(&A);
}

static void test_review(void)
{
    cleanup();
    SDL_CreateDirectory(ROOT);
    start_app(1440, 900);
    int64_t tape = 0;
    CHECK(lib_tape_create(A.lib, "Tape 01", "MC-60", &tape) == TC_OK);
    record_select(&A, tape, 'A', 2.4);
    float *x = calloc(16000, sizeof *x);
    for (int i = 0; x && i < 16000; i++) x[i] = 0.3f * (float)((i / 40) % 2 ? 1 : -1) * (i > 4000 && i < 12000);
    CHECK(x && wav_write(SIDE_WAV, x, 16000, 16000) == TC_OK);
    free(x);
    record_import(&A, SIDE_WAV);
    CHECK(wait_for(review_idle, 20000) && A.cur == TAB_REVIEW);
    step();
    step();
    float side0 = panel_h(LAY_REVIEW, 0, 0), low0 = panel_h(LAY_REVIEW, 0, 1);
    float notes0 = panel_w(LAY_REVIEW, 1, 0), split0 = panel_w(LAY_REVIEW, 1, 1), clean0 = panel_w(LAY_REVIEW, 1, 2);
    CHECK_NEAR(low0, 340, 1);
    CHECK_NEAR(panel_h(LAY_REVIEW, 0, 2), 46, 1e-3);
    CHECK_NEAR(split0, 250, 1);
    CHECK_NEAR(clean0, 412, 1);

    /* the waveform and the lower row: up makes the lower row taller */
    drag_border(LAY_REVIEW, 0, 0, 0, -60);
    CHECK_NEAR(panel_h(LAY_REVIEW, 0, 0), side0 - 60, 1);
    CHECK_NEAR(panel_h(LAY_REVIEW, 0, 1), low0 + 60, 1);
    CHECK_NEAR(panel_h(LAY_REVIEW, 0, 2), 46, 1e-3);
    /* the lower row cannot get lower than its contents need */
    drag_border(LAY_REVIEW, 0, 0, 0, 200);
    CHECK_NEAR(panel_h(LAY_REVIEW, 0, 1), 340, 1);
    /* Notes | Split and Split | Clean */
    drag_border(LAY_REVIEW, 1, 0, -40, 0);
    CHECK_NEAR(panel_w(LAY_REVIEW, 1, 0), notes0 - 40, 1);
    CHECK_NEAR(panel_w(LAY_REVIEW, 1, 1), split0 + 40, 1);
    drag_border(LAY_REVIEW, 1, 1, 30, 0);
    CHECK_NEAR(panel_w(LAY_REVIEW, 1, 1), split0 + 70, 1);
    CHECK_NEAR(panel_w(LAY_REVIEW, 1, 2), clean0 - 30, 1);
    /* Split cannot grow past what its contents use: the border stops there */
    drag_border(LAY_REVIEW, 1, 0, -300, 0);
    CHECK_NEAR(panel_w(LAY_REVIEW, 1, 1), 380, 1);
    CHECK(file_has("layout_review="));
    CHECK(!file_has("layout_library="));
    app_shutdown(&A);
}

int main(void)
{
    SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy");
    SDL_SetHint(SDL_HINT_AUDIO_DRIVER, "dummy");
    cleanup();
    SDL_CreateDirectory(ROOT);
    test_library();
    test_files();
    test_review();
    cleanup();
    TEST_DONE();
}
