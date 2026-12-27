/* Dragging the borders between panels in the headless app (dummy drivers), through
 * SDL events: Library's columns and its Notes / Text border, the weights saved in the
 * settings file and read back after a restart, the double click, Preferences' Reset
 * layout, a settings file with garbage in it, and Review's splits. */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include <SDL3/SDL.h>

#include "app.h"
#include "prefs.h"
#include "common.h"
#include "dock_screen.h"
#include "library_screen.h"
#include "record_screen.h"
#include "review_screen.h"
#include "testdir.h"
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

/* Windows: the app's background sync holds the file open for writing for a moment, and
 * SDL_LoadFile cannot open it then: tried again */
static char *file_text(void)
{
    char *t = SDL_LoadFile(SETTINGS, NULL);
    for (int k = 0; !t && k < 50 && SDL_GetPathInfo(SETTINGS, NULL); k++) {
        SDL_Delay(10);
        t = SDL_LoadFile(SETTINGS, NULL);
    }
    return t;
}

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

/* The Library's default columns at 1440 x 900: its weights (240, 784, 320) over the room its view has
 * (the window less the gaps around and between the panels). */
#define LIB_ROOM (1440.0f - 4 * APP_GAP)
#define LIB_B (240 * LIB_ROOM / 1344)
#define LIB_M (784 * LIB_ROOM / 1344)
#define LIB_I (320 * LIB_ROOM / 1344)

static void test_library(void)
{
    start_app(1440, 900);
    CHECK(A.cur == TAB_LIBRARY);
    CHECK(file_text() == NULL || !file_has("layout_"));
    /* the defaults: the weights' shares at this size */
    CHECK_NEAR(panel_w(LAY_LIBRARY, 0, 0), LIB_B, 1);
    CHECK_NEAR(panel_w(LAY_LIBRARY, 0, 2), LIB_I, 1);
    float mid0 = panel_w(LAY_LIBRARY, 0, 1);

    /* hovering a border shows the highlight and does not change anything */
    const lay_split *s = split_of(LAY_LIBRARY, 0);
    lay_rect b;
    CHECK(s && lay_band(s, 0, &b));
    mouse(SDL_EVENT_MOUSE_MOTION, b.x + b.w / 2, b.y + 100, 0);
    CHECK(A.lay.hover);

    drag_border(LAY_LIBRARY, 0, 0, 80, 0);
    step();
    CHECK_NEAR(panel_w(LAY_LIBRARY, 0, 0), LIB_B + 80, 1);
    CHECK_NEAR(panel_w(LAY_LIBRARY, 0, 1), mid0 - 80, 1);
    CHECK_NEAR(panel_w(LAY_LIBRARY, 0, 2), LIB_I, 1);
    CHECK(!A.lay.dragging);
    CHECK(file_has("layout_library="));

    /* the second border, to the left: the inspector grows */
    drag_border(LAY_LIBRARY, 0, 1, -60, 0);
    CHECK_NEAR(panel_w(LAY_LIBRARY, 0, 2), LIB_I + 60, 1);
    CHECK_NEAR(panel_w(LAY_LIBRARY, 0, 0), LIB_B + 80, 1);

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
    key(SDLK_COMMA, T_KMOD_CMD);
    CHECK(A.dialog == DLG_PREFS);
    A.pref_section = PS_SAFETY;                     /* where Reset layout is */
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
    CHECK_NEAR(panel_w(LAY_LIBRARY, 0, 0), LIB_B, 1);
    app_shutdown(&A);
    /* weights of the right shape are taken */
    write_settings("layout_library=1,3,1;0\n");
    start_app(1440, 900);
    CHECK_NEAR(panel_w(LAY_LIBRARY, 0, 0) / panel_w(LAY_LIBRARY, 0, 1), 1.0 / 3.0, 0.01);
    app_shutdown(&A);
    /* garbage in the tabs: none chosen; good tabs are taken */
    write_settings("tabs_library=9,9\ntabs_review=abc\nvolume=34\n");
    start_app(1440, 900);
    CHECK(A.set.volume == 34 && A.set.layout[LAY_LIBRARY].tab[0] == 0 && A.set.layout[LAY_REVIEW].tab[3] == 0);
    app_shutdown(&A);
    write_settings("tabs_library=2,-1\ntabs_review=-1,-1,-1,1,-1\n");
    start_app(1440, 900);
    CHECK(A.set.layout[LAY_LIBRARY].tab[0] == 3 && A.set.layout[LAY_LIBRARY].tab[1] == 0 && A.set.layout[LAY_REVIEW].tab[3] == 2);
    app_shutdown(&A);
    /* what the earlier Review (two splits of three) saved is refused, the rest of the file is read */
    write_settings("layout_review=0.5,0.5,0;0.5,0.2,0.3\ntabs_review=-1,1\nvolume=35\n");
    start_app(1440, 900);
    {
        const lay_state *rv = &A.set.layout[LAY_REVIEW];
        CHECK(A.set.volume == 35 && rv->w[0][0] == 0 && rv->w[1][1] == 0 && rv->tab[1] == 0 && rv->tab[3] == 0);
    }
    app_shutdown(&A);
    /* a file written before layouts existed */
    write_settings("# tapes settings\nstyle=studio\nsize=0\nwindow=1440x900\nvolume=67\n");
    start_app(1440, 900);
    CHECK_NEAR(panel_w(LAY_LIBRARY, 0, 1), LIB_M, 2);
    app_shutdown(&A);
}

/* Review's splits (review.c): the view (top, the narrow out line, the bar), top (left, Clean's rack),
 * left (the editor, the lower row), the lower row (Notes, Split, Clean when narrow, Spectrum), right
 * (Clean, Meters). */
enum { RS_VIEW, RS_TOP, RS_LEFT, RS_LOW, RS_RIGHT };
static const ui_hitbox *find_hit(int id, int arg);

static void test_review(void)
{
    cleanup();
    SDL_CreateDirectory(ROOT);
    start_app(1600, 1000);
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
    /* as the mockup at this size: the bar, Clean's rack and the meters fixed; Notes | Split | Spectrum */
    CHECK_NEAR(panel_h(LAY_REVIEW, RS_VIEW, 2), 42, 1e-3);
    CHECK(panel_h(LAY_REVIEW, RS_VIEW, 1) == 0);                    /* no out line: the Meters panel */
    CHECK_NEAR(panel_w(LAY_REVIEW, RS_TOP, 1), 392, 1e-3);
    CHECK_NEAR(panel_h(LAY_REVIEW, RS_RIGHT, 1), 172, 1e-3);
    float ed0 = panel_h(LAY_REVIEW, RS_LEFT, 0), low0 = panel_h(LAY_REVIEW, RS_LEFT, 1);
    float notes0 = panel_w(LAY_REVIEW, RS_LOW, 0), split0 = panel_w(LAY_REVIEW, RS_LOW, 1), spec0 = panel_w(LAY_REVIEW, RS_LOW, 3);
    CHECK_NEAR(notes0, 473, 1);
    CHECK_NEAR(split0, 330, 1);
    CHECK_NEAR(spec0, 380, 1);
    CHECK(panel_w(LAY_REVIEW, RS_LOW, 2) == 0);                     /* Clean is not in the lower row */
    CHECK(find_hit(VH_PRESET, 0) && find_hit(VH_GRAPH, 3) && find_hit(VH_GRAPH, 6) && find_hit(VH_SCALE, 0));

    /* the editor and the lower row: up makes the lower row taller */
    drag_border(LAY_REVIEW, RS_LEFT, 0, 0, -60);
    CHECK_NEAR(panel_h(LAY_REVIEW, RS_LEFT, 0), ed0 - 60, 1);
    CHECK_NEAR(panel_h(LAY_REVIEW, RS_LEFT, 1), low0 + 60, 1);
    CHECK_NEAR(panel_h(LAY_REVIEW, RS_VIEW, 2), 42, 1e-3);
    /* the lower row cannot get lower than its contents need */
    drag_border(LAY_REVIEW, RS_LEFT, 0, 0, 400);
    CHECK_NEAR(panel_h(LAY_REVIEW, RS_LEFT, 1), 362, 1);
    /* Notes | Split and Split | Spectrum */
    drag_border(LAY_REVIEW, RS_LOW, 0, -40, 0);
    CHECK_NEAR(panel_w(LAY_REVIEW, RS_LOW, 0), notes0 - 40, 1);
    CHECK_NEAR(panel_w(LAY_REVIEW, RS_LOW, 1), split0 + 40, 1);
    drag_border(LAY_REVIEW, RS_LOW, 1, 30, 0);
    CHECK_NEAR(panel_w(LAY_REVIEW, RS_LOW, 1), split0 + 70, 1);
    CHECK_NEAR(panel_w(LAY_REVIEW, RS_LOW, 3), spec0 - 30, 1);
    /* Split cannot grow past what its contents use: the border stops there */
    drag_border(LAY_REVIEW, RS_LOW, 0, -300, 0);
    CHECK_NEAR(panel_w(LAY_REVIEW, RS_LOW, 1), 420, 1);
    CHECK(file_has("layout_review="));
    CHECK(!file_has("layout_library="));
    app_shutdown(&A);
}

/* ---- narrow windows: panels that do not fit become tabs; nothing is outside the window ---- */

/* Every hit box of the last frame lies inside the window. */
static void check_hits_inside(float w, float h, const char *what)
{
    int bad = 0;
    for (int i = 0; i < A.ui.n_hits; i++) {
        const ui_hitbox *b = &A.ui.hits[i];
        if (b->x < -0.5f || b->y < -0.5f || b->x + b->w > w + 0.5f || b->y + b->h > h + 0.5f) {
            printf("outside: %s hit %d (%g,%g %gx%g) id %d\n", what, i, b->x, b->y, b->w, b->h, b->id);
            bad++;
        }
    }
    CHECK(bad == 0);
}

/* 1 if hit (id, arg) is on the last frame and inside the window. */
static const ui_hitbox *find_hit(int id, int arg)
{
    for (int i = A.ui.n_hits - 1; i >= 0; i--)
        if (A.ui.hits[i].id == id && A.ui.hits[i].arg == arg) return &A.ui.hits[i];
    return NULL;
}

static int has_id(int id)
{
    for (int i = 0; i < A.ui.n_hits; i++)
        if (A.ui.hits[i].id == id) return 1;
    return 0;
}

/* The tab that shows in a split's tab group in the last frame; -1 if it is not one. */
static int tab_sel(int view, int id)
{
    const lay_split *s = split_of(view, id);
    return s && s->tabbed ? s->sel : -1;
}

static void click_tab(int view, int id, int item)
{
    const lay_split *s = split_of(view, id);
    lay_rect r;
    if (!s || !lay_tab_rect(s, item, &r)) {
        g_failures++;
        puts("no such tab");
        return;
    }
    mouse(SDL_EVENT_MOUSE_BUTTON_DOWN, r.x + r.w / 2, r.y + r.h / 2, 1);
    mouse(SDL_EVENT_MOUSE_BUTTON_UP, r.x + r.w / 2, r.y + r.h / 2, 1);
    step();
}

/* A demo library: two tapes, notes on the first. */
static void seed_library(void)
{
    int64_t t1 = 0, t2 = 0;
    CHECK(lib_tape_create(A.lib, "Tape 01", "MC-60", &t1) == TC_OK);
    CHECK(lib_tape_create(A.lib, "Tape 02", "MC-60", &t2) == TC_OK);
    lib_side_new side = { .tape_id = t1, .side = 'A', .speed_cms = 2.4, .sample_rate = 16000, .frames = 16000 * 60,
                          .original_path = "audio/none.wav" };
    lib_note_new notes[3] = { { .title = "Shopping", .start_frame = 0, .end_frame = 16000 * 20 },
                              { .title = "Phone numbers", .start_frame = 16000 * 20, .end_frame = 16000 * 40 },
                              { .title = "Recipe", .start_frame = 16000 * 40, .end_frame = 16000 * 60 } };
    CHECK(lib_side_add(A.lib, &side, notes, 3, NULL, NULL) == TC_OK);
    app_library_changed(&A);
    step();
}

static void test_narrow_library(int w, int h)
{
    cleanup();
    SDL_CreateDirectory(ROOT);
    start_app(w, h);
    seed_library();
    step();
    char what[32];
    snprintf(what, sizeof what, "library %dx%d", w, h);
    /* three columns that do not fit side by side: tabs, Notes first; one panel has the whole width */
    CHECK(tab_sel(LAY_LIBRARY, 0) == 1);
    const lay_split *s = split_of(LAY_LIBRARY, 0);
    CHECK(s && s->rect[0].w == 0 && s->rect[2].w == 0 && s->rect[1].w > (float)w - 20);
    CHECK(find_hit(LH_ROW, 0) != NULL && find_hit(LH_SEARCH, 0) == NULL);        /* the notes are there, the search is not */
    CHECK(find_hit(LH_VERSION, 0) && find_hit(LH_VOLUME, 0) && find_hit(LH_DD_OUT, 0) && find_hit(LH_SCRUB, 0));
    check_hits_inside((float)w, (float)h, what);

    /* the tabs: Tapes has the browser (and nothing of the notes), Details the inspector */
    click_tab(LAY_LIBRARY, 0, 0);
    CHECK(tab_sel(LAY_LIBRARY, 0) == 0 && find_hit(LH_SEARCH, 0) && find_hit(LH_TAPE, 0) && !find_hit(LH_ROW, 0));
    CHECK(file_has("tabs_library=0,-1"));
    check_hits_inside((float)w, (float)h, what);
    /* a click on a tape: its notes, on the Notes tab */
    const ui_hitbox *tp = find_hit(LH_TAPE, 0);
    if (tp) {
        mouse(SDL_EVENT_MOUSE_BUTTON_DOWN, tp->x + 20, tp->y + tp->h / 2, 1);
        mouse(SDL_EVENT_MOUSE_BUTTON_UP, tp->x + 20, tp->y + tp->h / 2, 1);
        step();
    }
    CHECK(tab_sel(LAY_LIBRARY, 0) == 1 && find_hit(LH_ROW, 0));
    click_tab(LAY_LIBRARY, 0, 2);
    CHECK(tab_sel(LAY_LIBRARY, 0) == 2 && find_hit(LH_FIELD, FD_TITLE) && !find_hit(LH_ROW, 0));
    check_hits_inside((float)w, (float)h, what);
    CHECK(file_has("tabs_library=2,-1"));

    /* the keys keep working, and bring up the panel they act on */
    click_tab(LAY_LIBRARY, 0, 1);
    key(SDLK_SLASH, 0);                                  /* search: in the browser */
    CHECK(tab_sel(LAY_LIBRARY, 0) == 0 && A.cur == TAB_LIBRARY);
    key(SDLK_DOWN, 0);                                   /* out of the search, to the list */
    CHECK(tab_sel(LAY_LIBRARY, 0) == 1);
    key(SDLK_E, 0);                                      /* edit the title: in the details */
    CHECK(tab_sel(LAY_LIBRARY, 0) == 2);
    key(SDLK_ESCAPE, 0);
    click_tab(LAY_LIBRARY, 0, 1);
    key(SDLK_TAB, 0);                                    /* the focus was at the details: next is the browser's */
    CHECK(tab_sel(LAY_LIBRARY, 0) == 0);
    check_hits_inside((float)w, (float)h, what);
    /* the choice is remembered over a restart */
    click_tab(LAY_LIBRARY, 0, 2);
    app_shutdown(&A);
    start_app(w, h);
    CHECK(tab_sel(LAY_LIBRARY, 0) == 2);
    /* and in a window wide enough, the same file gives the three columns again */
    app_shutdown(&A);
    start_app(1440, 900);
    CHECK(tab_sel(LAY_LIBRARY, 0) == -1);
    CHECK_NEAR(panel_w(LAY_LIBRARY, 0, 0), LIB_B, 1);
    app_shutdown(&A);
}

static void test_narrow_chrome(void)
{
    /* Help and Preferences fit the smallest window: scrolled, with nothing outside it */
    cleanup();
    SDL_CreateDirectory(ROOT);
    start_app(APP_MIN_W, APP_MIN_H);
    CHECK(A.lw == APP_MIN_W && A.lh == APP_MIN_H);
    check_hits_inside(APP_MIN_W, APP_MIN_H, "chrome");
    CHECK(find_hit(HIT_TAB, 0) && find_hit(HIT_TAB, 2) && find_hit(HIT_TAB, TAB_DOCK) && find_hit(HIT_TP, TP_PLAY) &&
          find_hit(HIT_GEAR, 0) && find_hit(HIT_HELP, 0));
    /* the toolbar's parts do not run into each other: the view switch, the transport, Preferences */
    {
        const ui_hitbox *dk = find_hit(HIT_TAB, TAB_DOCK), *pv = find_hit(HIT_TP, TP_PREV), *rc = find_hit(HIT_TP, TP_REC),
                        *gear = find_hit(HIT_GEAR, 0);
        CHECK(dk && pv && rc && gear && dk->x + dk->w <= pv->x && rc->x + rc->w + 60 <= gear->x);
    }
    key(SDLK_COMMA, T_KMOD_CMD);
    CHECK(A.dialog == DLG_PREFS);
    step();
    check_hits_inside(APP_MIN_W, APP_MIN_H, "preferences");
    CHECK(A.dlg_max > 0);
    const ui_hitbox *last = find_hit(HIT_PREF_PICK + PC_MOTION, 1);
    CHECK(A.pref_section == PS_GENERAL && last == NULL);  /* Reduce motion is below the fold */
    SDL_Event e;
    SDL_zero(e);
    e.type = SDL_EVENT_MOUSE_WHEEL;
    /* a touchpad's small turns scroll it by pixels, and it stops at its ends */
    e.wheel.y = -0.1f;
    e.wheel.mouse_x = 300 * A.scale;
    e.wheel.mouse_y = 200 * A.scale;
    SDL_PushEvent(&e);
    step();
    CHECK(A.dlg_scroll > 0 && A.dlg_scroll < 10);
    float sc1 = A.dlg_scroll;
    SDL_PushEvent(&e);
    step();
    CHECK_NEAR(A.dlg_scroll, 2 * sc1, 0.01);
    check_hits_inside(APP_MIN_W, APP_MIN_H, "preferences partly scrolled");
    for (int k = 0; k < 2000 && A.dlg_scroll < A.dlg_max; k++) { SDL_PushEvent(&e); step(); }
    CHECK(A.dlg_scroll == A.dlg_max);
    SDL_PushEvent(&e);
    step();
    CHECK(A.dlg_scroll == A.dlg_max);
    e.wheel.y = 0.1f;
    for (int k = 0; k < 2000 && A.dlg_scroll > 0; k++) { SDL_PushEvent(&e); step(); }
    CHECK(A.dlg_scroll == 0);
    SDL_SetModState(SDL_KMOD_LCTRL);                        /* Ctrl+wheel: nothing (no zoom here) */
    e.wheel.y = -1;
    SDL_PushEvent(&e);
    step();
    SDL_SetModState(SDL_KMOD_NONE);
    CHECK(A.dlg_scroll == 0);
    e.wheel.y = -50;
    SDL_PushEvent(&e);
    step();
    CHECK(A.dlg_scroll > 0);
    key(SDLK_END, 0);
    step();
    CHECK(A.dlg_scroll >= A.dlg_max - 0.5f && find_hit(HIT_PREF_PICK + PC_MOTION, 1) != NULL);
    check_hits_inside(APP_MIN_W, APP_MIN_H, "preferences scrolled");
    for (int sec = 0; sec < PS_COUNT; sec++) {          /* every section, at its end */
        A.pref_section = sec;
        key(SDLK_END, 0);
        step();
        check_hits_inside(APP_MIN_W, APP_MIN_H, "preferences, a section scrolled");
    }
    A.pref_section = PS_SAFETY;
    key(SDLK_END, 0);
    step();
    CHECK(find_hit(HIT_PREF_RESET, 2) != NULL);
    key(SDLK_ESCAPE, 0);
    key(SDLK_QUESTION, SDL_KMOD_LSHIFT);
    CHECK(A.dialog == DLG_HELP);
    step();
    CHECK(A.dlg_max > 0);
    check_hits_inside(APP_MIN_W, APP_MIN_H, "help");
    e.wheel.y = -0.1f;                                      /* Help too: by pixels, to its end */
    SDL_PushEvent(&e);
    step();
    CHECK(A.dlg_scroll > 0 && A.dlg_scroll < 10);
    for (int k = 0; k < 4000 && A.dlg_scroll < A.dlg_max; k++) { SDL_PushEvent(&e); step(); }
    CHECK(A.dlg_scroll == A.dlg_max);
    key(SDLK_ESCAPE, 0);
    CHECK(A.dialog == DLG_NONE);
    app_shutdown(&A);
}

static void test_narrow_review(int w, int h)
{
    cleanup();
    SDL_CreateDirectory(ROOT);
    start_app(w, h);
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
    char what[32];
    snprintf(what, sizeof what, "review %dx%d", w, h);
    /* the lower row: Notes · Split · Clean · Spectrum as tabs; the editor stays on top */
    CHECK(tab_sel(LAY_REVIEW, RS_LOW) == 0);
    const lay_split *s = split_of(LAY_REVIEW, RS_LOW);
    CHECK(s && s->rect[0].w > (float)w - 20 && s->rect[1].w == 0 && s->rect[2].w == 0 && s->rect[3].w == 0);
    CHECK(panel_w(LAY_REVIEW, RS_TOP, 1) == 0);                     /* no rack on the right */
    CHECK(panel_h(LAY_REVIEW, RS_VIEW, 1) == 30);                   /* the output in a line */
    CHECK(find_hit(VH_ROW, 0) != NULL && find_hit(VH_WAVE, 0) != NULL);
    CHECK(find_hit(VH_SAVE, 0) && find_hit(VH_DISCARD, 0) && find_hit(VH_VERSION, 0) && find_hit(VH_VERSION, 1) &&
          find_hit(VH_VOLUME, 0) && find_hit(VH_CUT, 0) && find_hit(VH_ZOOM, 1));       /* the deck is all there */
    CHECK(find_hit(VH_KEEP_ALL, 0) || find_hit(VH_KEEP_ALL, 1) || h < 600);               /* Notes' keys in the tab strip */
    check_hits_inside((float)w, (float)h, what);

    click_tab(LAY_REVIEW, RS_LOW, 2);
    CHECK(tab_sel(LAY_REVIEW, RS_LOW) == 2 && find_hit(VH_PRESET, 0) && !find_hit(VH_ROW, 0));
    CHECK(find_hit(VH_HISS, 0) && find_hit(VH_KNOB, KN_STRENGTH));
    check_hits_inside((float)w, (float)h, what);
    CHECK(file_has("tabs_review=-1,-1,-1,2,-1"));
    click_tab(LAY_REVIEW, RS_LOW, 1);
    CHECK(tab_sel(LAY_REVIEW, RS_LOW) == 1 && has_id(VH_SCALE) && !find_hit(VH_ROW, 0));
    check_hits_inside((float)w, (float)h, what);
    click_tab(LAY_REVIEW, RS_LOW, 3);
    CHECK(tab_sel(LAY_REVIEW, RS_LOW) == 3 && find_hit(VH_GRAPH, 3) && !has_id(VH_SCALE));
    check_hits_inside((float)w, (float)h, what);
    /* the keys that act on the notes bring the list up */
    key(SDLK_E, 0);
    CHECK(tab_sel(LAY_REVIEW, RS_LOW) == 0 && A.ui.n_hits > 0);
    key(SDLK_ESCAPE, 0);
    click_tab(LAY_REVIEW, RS_LOW, 2);
    key(SDLK_X, 0);
    CHECK(tab_sel(LAY_REVIEW, RS_LOW) == 0);
    click_tab(LAY_REVIEW, RS_LOW, 1);
    key(SDLK_DOWN, 0);
    CHECK(tab_sel(LAY_REVIEW, RS_LOW) == 0);
    check_hits_inside((float)w, (float)h, what);
    /* a wide window has no tabs and the same file */
    app_shutdown(&A);
    start_app(1440, 900);
    CHECK(wait_for(review_idle, 20000) || app_set_tab(&A, TAB_REVIEW) == 0);
    CHECK(wait_for(review_idle, 20000) && A.cur == TAB_REVIEW);
    step();
    step();
    CHECK(tab_sel(LAY_REVIEW, RS_LOW) == -1);
    app_shutdown(&A);
}

/* Record in a window too narrow for three columns: Recorder | Deck | Live text as tabs (the Deck first),
 * and where a column is too short for its panels, tabs for those too. */
static void test_narrow_record(int w, int h)
{
    cleanup();
    SDL_CreateDirectory(ROOT);
    start_app(w, h);
    key(SDLK_2, 0);
    step();
    char what[32];
    snprintf(what, sizeof what, "record %dx%d", w, h);
    CHECK(A.cur == TAB_RECORD && tab_sel(LAY_RECORD, 0) == 1);
    int short_win = h < 700;                            /* the centre column is tabs too */
    CHECK(tab_sel(LAY_RECORD, 1) == (short_win ? 0 : -1));
    CHECK(find_hit(RH_REC_START, 0) && !find_hit(RH_CASSETTE, 0) && !find_hit(RH_LIVE, 0));
    CHECK((find_hit(RH_DD_INPUT, 0) != NULL) == !short_win);
    check_hits_inside((float)w, (float)h, what);

    click_tab(LAY_RECORD, 0, 0);                        /* Recorder: Tape, On the recorder, Options */
    CHECK(tab_sel(LAY_RECORD, 0) == 0 && file_has("tabs_record=0,"));
    CHECK(tab_sel(LAY_RECORD, 2) == (short_win ? 0 : -1));
    if (short_win) {
        CHECK(find_hit(RH_TAPE, 0) || find_hit(RH_NEWTAPE, 0));
        click_tab(LAY_RECORD, 2, 1);
        CHECK(find_hit(RH_CASSETTE, 1) && find_hit(RH_SPEED, 0) && find_hit(RH_DOCK_AUTOREV, 1) && !find_hit(RH_LISTEN, 0));
        check_hits_inside((float)w, (float)h, what);
        click_tab(LAY_RECORD, 2, 2);
        CHECK(find_hit(RH_LISTEN, 2) && find_hit(RH_OPTION, RO_AUTOSTOP) && !find_hit(RH_CASSETTE, 0));
    } else {
        CHECK(find_hit(RH_CASSETTE, 1) && find_hit(RH_LISTEN, 2) && find_hit(RH_OPTION, RO_WAIT) && find_hit(RH_SIDE, 1));
    }
    check_hits_inside((float)w, (float)h, what);
    CHECK(!find_hit(RH_REC_START, 0));

    click_tab(LAY_RECORD, 0, 2);                        /* Live text */
    CHECK(tab_sel(LAY_RECORD, 0) == 2 && find_hit(RH_LIVE, 0) && find_hit(RH_DD_LANG, 0) && !find_hit(RH_REC_START, 0));
    check_hits_inside((float)w, (float)h, what);

    /* the keys act on the Deck and bring it up; m acts on the Options */
    key(SDLK_R, 0);
    CHECK(tab_sel(LAY_RECORD, 0) == 1 && app_recording(&A) && find_hit(RH_REC_STOP, 0));
    key(SDLK_S, 0);
    CHECK(!app_recording(&A));
    click_tab(LAY_RECORD, 0, 2);
    int speakers = A.set.rec_speakers;
    key(SDLK_M, 0);
    CHECK(tab_sel(LAY_RECORD, 0) == 0 && A.set.rec_speakers != speakers);
    if (short_win) CHECK(tab_sel(LAY_RECORD, 2) == 2);
    click_tab(LAY_RECORD, 0, 2);
    key(SDLK_SPACE, 0);
    CHECK(tab_sel(LAY_RECORD, 0) == 1);

    if (short_win) {                                    /* the centre: Deck | Side so far | Input */
        click_tab(LAY_RECORD, 1, 2);
        CHECK(find_hit(RH_DD_INPUT, 0) && !find_hit(RH_REC_START, 0));
        check_hits_inside((float)w, (float)h, what);
        click_tab(LAY_RECORD, 1, 1);
        CHECK(!find_hit(RH_DD_INPUT, 0) && !find_hit(RH_REC_START, 0));
        check_hits_inside((float)w, (float)h, what);
        key(SDLK_R, 0);                                 /* back to the Deck */
        CHECK(tab_sel(LAY_RECORD, 1) == 0);
        key(SDLK_S, 0);
    }

    /* the choice is remembered over a restart, and a wide window shows the columns again */
    click_tab(LAY_RECORD, 0, 2);
    app_shutdown(&A);
    start_app(w, h);
    key(SDLK_2, 0);
    step();
    CHECK(tab_sel(LAY_RECORD, 0) == 2);
    app_shutdown(&A);
    start_app(1440, 900);
    key(SDLK_2, 0);
    step();
    CHECK(tab_sel(LAY_RECORD, 0) == -1 && tab_sel(LAY_RECORD, 1) == -1 && tab_sel(LAY_RECORD, 2) == -1);
    CHECK(find_hit(RH_REC_START, 0) && find_hit(RH_CASSETTE, 0) && find_hit(RH_LIVE, 0) && find_hit(RH_DD_INPUT, 0));
    app_shutdown(&A);
}

static void click_hit(int id, int arg)
{
    const ui_hitbox *b = find_hit(id, arg);
    if (!b) {
        printf("no hit %d/%d\n", id, arg);
        g_failures++;
        return;
    }
    float x = b->x + b->w / 2, y = b->y + b->h / 2;
    mouse(SDL_EVENT_MOUSE_BUTTON_DOWN, x, y, 1);
    mouse(SDL_EVENT_MOUSE_BUTTON_UP, x, y, 1);
    step();
}

/* Dock: the Dock panel (its title strip holds the keys) over Copy whole tape | On the recorder, each as
 * high as what is in it, and under them Dock log | Level · dock and recording in the rest. 800 x 940 has
 * room for all of it; 640 x 480 without a dock is too short: Dock | Copy whole tape · On the recorder |
 * Log · Level · Copy to tape as tabs, Dock first. No dock here: the keys are greyed (no hit boxes of their own), the
 * rest works. */
static void test_narrow_dock(int w, int h)
{
    cleanup();
    SDL_CreateDirectory(ROOT);
    /* what earlier versions saved (three splits with the Keys panel's among them; then two of two) is
     * not taken */
    write_settings("layout_dock=0.3,0.7;0.5,0.5;0.6,0.4\ntabs_dock=1,1\n");
    start_app(w, h);
    key(SDLK_4, 0);
    step();
    char what[32];
    snprintf(what, sizeof what, "dock %dx%d", w, h);
    CHECK(A.cur == TAB_DOCK);
    const lay_state *ls = &A.set.layout[LAY_DOCK];
    CHECK(ls->tab[0] == 0 && ls->tab[1] == 0 && ls->w[1][0] == 0 && ls->w[1][1] == 0);
    int small = h < 700;
    CHECK(tab_sel(LAY_DOCK, 0) == (small ? 0 : -1));
    CHECK(find_hit(DH_SCAN, 0) != NULL);                /* Search, in the Dock panel's title */
    CHECK(!has_id(DH_REVIEW) && !has_id(DH_PLAY) && !has_id(DH_STOP) && !has_id(DH_REC) && !has_id(DH_COPY));
    check_hits_inside((float)w, (float)h, what);
    if (small) {
        CHECK(!find_hit(DH_CNT_DEC, 0) && !find_hit(DH_CASSETTE, 0));
        click_tab(LAY_DOCK, 0, 1);
        CHECK(tab_sel(LAY_DOCK, 0) == 1 && file_has("tabs_dock=1,"));
        CHECK(find_hit(DH_CNT_DEC, 0) && find_hit(DH_CNT_INC, 0) && find_hit(DH_CNT_START, 0));
        CHECK(find_hit(DH_CASSETTE, 2) && find_hit(DH_SPEED, 1) && find_hit(DH_AUTOREV, 1) && find_hit(DH_REMOTE, 1));
        CHECK(!find_hit(DH_SCAN, 0));
        CHECK(tab_sel(LAY_DOCK, 1) == -1);              /* Copy whole tape | On the recorder side by side */
        check_hits_inside((float)w, (float)h, what);
        /* the switches are said without a dock too */
        CHECK((record_dock_checks(&A) & 1) == 0);
        click_hit(DH_REMOTE, 1);
        CHECK((record_dock_checks(&A) & 1) == 1);
        click_hit(DH_REMOTE, 0);
        CHECK((record_dock_checks(&A) & 1) == 0);
        /* a key that acts on the keys brings them up */
        key(SDLK_W, 0);
        CHECK(tab_sel(LAY_DOCK, 0) == 0);
        /* the choice is remembered over a restart */
        click_tab(LAY_DOCK, 0, 1);
        app_shutdown(&A);
        start_app(w, h);
        key(SDLK_4, 0);
        step();
        CHECK(tab_sel(LAY_DOCK, 0) == 1);
    } else {
        CHECK(find_hit(DH_CNT_DEC, 0) && find_hit(DH_CASSETTE, 0) && find_hit(DH_REMOTE, 1));
        /* the Dock panel on top, the row under it, both no higher than their content: room is left below */
        const lay_split *root = split_of(LAY_DOCK, 0);
        CHECK(root && root->rect[0].h > 150 && root->rect[0].h < 380);
        CHECK(root && root->rect[1].y > root->rect[0].y + root->rect[0].h && root->rect[1].h < 300);
        CHECK(root && root->rect[1].y + root->rect[1].h < (float)h * 0.75f);
        /* the lower row takes the rest: the log and the level side by side */
        CHECK(root && root->rect[2].y > root->rect[1].y + root->rect[1].h && root->rect[2].h >= 170);
        CHECK(root && root->rect[2].y + root->rect[2].h <= root->y + root->h + 0.5f);
        /* the lower row divides where the middle row does, at any width (the same widths for both) */
        {
            const lay_split *mr = split_of(LAY_DOCK, 1), *lr = split_of(LAY_DOCK, 2);
            CHECK(mr && lr && fabsf(mr->rect[0].w - lr->rect[0].w) < 0.5f && fabsf(mr->rect[1].x - lr->rect[1].x) < 0.5f);
        }
        /* the border between Copy whole tape and On the recorder drags, and is kept */
        float before = panel_w(LAY_DOCK, 1, 1);
        drag_border(LAY_DOCK, 1, 0, -60, 0);
        step();
        CHECK(panel_w(LAY_DOCK, 1, 1) > before + 30);
        CHECK(file_has("layout_dock="));
        check_hits_inside((float)w, (float)h, what);
    }
    app_shutdown(&A);
}

/* A window smaller than the layout needs at the chosen size (a small tile, two windows stacked) is
 * drawn smaller, down to below Normal, never cut off; the chosen size stays chosen. */
static void test_fit_scale(void)
{
    cleanup();
    SDL_CreateDirectory(ROOT);
    start_app(500, 380);
    CHECK(A.scale < 1 && A.lw >= APP_MIN_W - 0.5f && A.lh >= APP_MIN_H - 0.5f);
    for (int t = 0; t < TAB_COUNT; t++) {
        key((SDL_Keycode)(SDLK_1 + t), 0);
        step();
        CHECK(A.cur == t);
        check_hits_inside(A.lw, A.lh, "500x380");
    }
    CHECK(app_size_fits(&A, 0) && !app_size_fits(&A, 1) && !app_size_fits(&A, 2));
    app_set_size(&A, 2);                                /* does not fit this window: refused */
    CHECK(A.set.size == 0 && strstr(A.notice, "does not fit"));
    app_shutdown(&A);

    /* Biggest chosen before, in a window too narrow for it (headless, the window's pixels stay as they
     * were made: as a tile does): drawn as big as fits */
    start_app(752, 888);
    A.set.size = 2;
    step();
    CHECK(A.set.size == 2 && A.scale > 1.15f && A.scale < 1.3f && fabsf(A.lw - APP_MIN_W) < 0.5f);
    check_hits_inside(A.lw, A.lh, "752x888 biggest");
    CHECK(app_size_fits(&A, 1) && !app_size_fits(&A, 2));
    app_set_size(&A, 1);
    CHECK(A.set.size == 1 && A.scale == 1.15f);
    app_shutdown(&A);
    CHECK(file_has("size=1\n"));

    /* two sides waiting (a copy's side B behind side A): counted as two; at 1100 wide the chip that
     * has no room for its words is a dot that still leads to Review */
    for (int wide = 0; wide < 2; wide++) {
        start_app(wide ? 1512 : 1100, wide ? 892 : 700);
        int64_t t = 0;
        CHECK(lib_tape_create(A.lib, "Waiting", "MC-60", &t) == TC_OK);
        lib_pending pd = { t, 'A', 2.4, "audio/a.wav", 48000, 0 };
        CHECK(lib_pending_set(A.lib, &pd) == TC_OK);
        pd.side = 'B';
        pd.path = "audio/b.wav";
        CHECK(lib_pending_set_next(A.lib, &pd) == TC_OK);
        app_pending_reload(&A);
        A.ui.trace_on = 1;
        app_set_style(&A, STYLE_STUDIO);
        key(SDLK_1, 0);
        step();
        CHECK(A.n_waiting == 2 && find_hit(HIT_GO_REVIEW, 0) != NULL);
        CHECK(A.ui.trace && strstr(A.ui.trace, "Review \xC2\xB7 2") && !strstr(A.ui.trace, "1 side waiting"));
        if (wide) CHECK(strstr(A.ui.trace, "2 sides waiting in review") != NULL);
        lib_pending_clear_next(A.lib);
        lib_pending_clear(A.lib);
        app_pending_reload(&A);
        app_shutdown(&A);
    }
}

int main(void)
{
    if (testdir_enter("test_layout_ui") != 0) return 1;
    SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy");
    SDL_SetHint(SDL_HINT_AUDIO_DRIVER, "dummy");
    cleanup();
    SDL_CreateDirectory(ROOT);
    test_library();
    test_files();
    test_review();
    test_narrow_library(800, 940);
    test_narrow_library(640, 480);
    test_narrow_chrome();
    test_narrow_review(800, 940);
    test_narrow_review(640, 480);
    test_narrow_record(800, 940);
    test_narrow_record(640, 480);
    test_narrow_dock(800, 940);
    test_narrow_dock(640, 480);
    test_fit_scale();
    cleanup();
    testdir_leave();
    TEST_DONE();
}
