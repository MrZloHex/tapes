/* Settings beside their controls, driven headless through keys and clicks
 * (dummy drivers): Preferences (style and size, by the gear and Ctrl+,), Help
 * per view, a transport tooltip, the Record options and Live text On/Off, the
 * drop-downs (open, Esc, a click outside, a choice, opening upwards near the
 * bottom), the Split and Clean knobs (wheel, drag sideways and upwards,
 * double-click) and "Keep as starting values". Then the settings file, a
 * restart, a new side starting with the kept values and switching the library
 * folder; the input channel and the recording quality in files written before
 * they existed, and the two resets. Last the rest of Preferences: every
 * control inside the dialog at 1100 x 700, 1440 x 900 and Biggest; Change
 * folder only there; Recording quality and what follows it; Speech to text;
 * Reset asking first; and what a recording locks. */
#include <stdlib.h>
#include <string.h>

#include <SDL3/SDL.h>

#include "app.h"
#include "common.h"
#include "dsp.h"
#include "library_screen.h"
#include "prefs.h"
#include "record_screen.h"
#include "review_screen.h"
#include "spectro.h"
#include "speech.h"
#include "split.h"
#include "libcare.h"
#include "sqlite3.h"
#include "store.h"
#include "testdir.h"
#include "testutil.h"
#include "textout.h"
#include "theme.h"
#include "tcfile.h"
#include "wav.h"
#ifndef _WIN32
#include <sys/stat.h>
#endif

#define ROOT "test_settings_tmp"
#define ROOT2 ROOT "/other"
#define ROOT3 ROOT "/third"
#define SETTINGS ROOT "/settings.txt"
#define PREFS ROOT "/prefs.txt"
#define SIDE_WAV ROOT "/side.wav"

static app A;

/* Removes a directory tree. */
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

static void push(SDL_Event *e)
{
    SDL_PushEvent(e);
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
    push(&e);
}

/* x, y in logical px; headless, the events carry device px */
static void mouse(Uint32 type, float x, float y, int clicks)
{
    x *= A.scale;
    y *= A.scale;
    SDL_Event e;
    SDL_zero(e);
    e.type = type;
    if (type == SDL_EVENT_MOUSE_MOTION) {
        e.motion.x = x;
        e.motion.y = y;
    } else {
        e.button.button = SDL_BUTTON_LEFT;
        e.button.down = type == SDL_EVENT_MOUSE_BUTTON_DOWN;
        e.button.clicks = (Uint8)clicks;
        e.button.x = x;
        e.button.y = y;
    }
    push(&e);
}

static void click_at(float x, float y, int clicks)
{
    mouse(SDL_EVENT_MOUSE_BUTTON_DOWN, x, y, clicks);
    mouse(SDL_EVENT_MOUSE_BUTTON_UP, x, y, clicks);
}

/* The centre of the hit box (id, arg) drawn in the last frame (copied: the
 * boxes are made again every frame). */
static int centre(int id, int arg, float *x, float *y)
{
    for (int i = A.ui.n_hits - 1; i >= 0; i--) {
        const ui_hitbox *h = &A.ui.hits[i];
        if (h->id != id || h->arg != arg) continue;
        *x = h->x + h->w / 2;
        *y = h->y + h->h / 2;
        return 1;
    }
    printf("no hit box %d/%d on screen\n", id, arg);
    g_failures++;
    return 0;
}

static int has_hit(int id, int arg)
{
    for (int i = A.ui.n_hits - 1; i >= 0; i--)
        if (A.ui.hits[i].id == id && A.ui.hits[i].arg == arg) return 1;
    return 0;
}

static int click_n(int id, int arg, int clicks)
{
    float x, y;
    if (!centre(id, arg, &x, &y)) return 0;
    click_at(x, y, clicks);
    return 1;
}

static int click(int id, int arg) { return click_n(id, arg, 1); }

static void wheel(int id, int arg, int notches)
{
    float x, y;
    if (!centre(id, arg, &x, &y)) return;
    for (int k = 0; k < (notches < 0 ? -notches : notches); k++) {
        SDL_Event e;
        SDL_zero(e);
        e.type = SDL_EVENT_MOUSE_WHEEL;
        e.wheel.y = notches < 0 ? -1.0f : 1.0f;
        e.wheel.integer_y = notches < 0 ? -1 : 1;
        e.wheel.mouse_x = x * A.scale;
        e.wheel.mouse_y = y * A.scale;
        push(&e);
    }
}

/* Drags a knob by (dx, dy) from its centre in one motion, then lets go. */
static void drag(int id, int arg, float dx, float dy)
{
    float x, y;
    if (!centre(id, arg, &x, &y)) return;
    mouse(SDL_EVENT_MOUSE_BUTTON_DOWN, x, y, 1);
    mouse(SDL_EVENT_MOUSE_MOTION, x + dx, y + dy, 0);
    mouse(SDL_EVENT_MOUSE_BUTTON_UP, x + dx, y + dy, 1);
}

/* Whether the last frame drew this text, any case (some styles draw labels in
 * capitals; strings drawn one after another are separated by a newline). */
static int drawn(const char *s)
{
    return A.ui.trace && SDL_strcasestr(A.ui.trace, s) != NULL;
}

/* How often the last frame drew this text. */
static int drawn_n(const char *s)
{
    int n = 0;
    for (const char *p = A.ui.trace; p && (p = SDL_strcasestr(p, s)) != NULL; p += strlen(s)) n++;
    return n;
}

static const char *settings_file = SETTINGS;

static int file_has(const char *s)
{
    /* Windows: the app's background sync holds the file open for writing for a moment, and
     * SDL_LoadFile cannot open it then; that is no answer, so it tries again */
    char *txt = SDL_LoadFile(settings_file, NULL);
    for (int k = 0; !txt && k < 50 && SDL_GetPathInfo(settings_file, NULL); k++) {
        SDL_Delay(10);
        txt = SDL_LoadFile(settings_file, NULL);
    }
    int ok = txt && strstr(txt, s) != NULL;
    if (!ok) printf("settings file without \"%s\"\n", s);
    SDL_free(txt);
    return ok;
}

/* The app on ROOT with these settings, at w x h logical px and interface size
 * (-1: as the settings say). */
static void start_app_at(const char *settings_path, int w, int h, int size)
{
    settings_file = settings_path;
    app_options o;
    memset(&o, 0, sizeof o);
    o.library = ROOT;
    o.settings_path = settings_path;
    o.headless = 1;
    o.width = w;
    o.height = h;
    o.scale = 1;
    o.style = -1;                                       /* as the settings say */
    o.size = size;
    o.save_settings = 1;
    o.virtual_input = 1;
    if (app_init(&A, &o) != 0) {
        puts("app_init failed");
        exit(1);
    }
    A.ui.trace_on = 1;
    step();
}

static void start_app(void) { start_app_at(SETTINGS, 1440, 900, -1); }

static int wait_for(int (*cond)(void), int ms)
{
    Uint64 end = SDL_GetTicks() + (Uint64)ms;
    while (SDL_GetTicks() < end) {
        if (cond()) return 1;
        app_step(&A, 10);
    }
    return cond();
}

static int review_idle(void) { return review_ready(&A) && !review_working(&A); }
static int tip_shown(void) { return drawn("Record \xC2\xB7 R\n"); }

/* A short side: a buzz in the middle of one second at 16 kHz, brought in as a WAV. */
static void import_side(int64_t tape)
{
    record_select(&A, tape, 'A', 2.4);
    float *x = calloc(16000, sizeof *x);
    for (int i = 0; x && i < 16000; i++) x[i] = 0.3f * (float)((i / 40) % 2 ? 1 : -1) * (i > 4000 && i < 12000);
    CHECK(x && wav_write(SIDE_WAV, x, 16000, 16000) == TC_OK);
    free(x);
    record_import(&A, SIDE_WAV);
    CHECK(wait_for(review_idle, 20000) && A.cur == TAB_REVIEW);
    step();
    step();
}

/* ---- Preferences ---- */

static const ui_hitbox *hit_of(int id, int arg)
{
    for (int i = A.ui.n_hits - 1; i >= 0; i--)
        if (A.ui.hits[i].id == id && A.ui.hits[i].arg == arg) return &A.ui.hits[i];
    return NULL;
}

/* Opens a section of Preferences by its entry in the side bar (or, narrow, the drop-down). */
static void pref_section(int sec)
{
    step();
    if (hit_of(HIT_PREF_SECTION, sec)) {
        click(HIT_PREF_SECTION, sec);
    } else {
        click(HIT_PREF_DD, PD_SECTION);
        CHECK(A.ui.menu.open && A.ui.menu.id == MENU_PREF_SECTION);
        A.ui.menu.hover = 0;                            /* by the keys: down to it, Enter */
        for (int k = 0; k < sec; k++) key(SDLK_DOWN, 0);
        key(SDLK_RETURN, 0);
    }
    CHECK(A.pref_section == sec && A.dialog == DLG_PREFS);
    step();
}

/* Scrolls the section until hit (id, arg) is in view; NULL if it never is. */
static const ui_hitbox *pref_find(int id, int arg)
{
    step();
    A.dlg_scroll = 0;
    step();
    for (int k = 0; k < 60; k++) {
        const ui_hitbox *h = hit_of(id, arg);
        if (h) return h;
        if (A.dlg_scroll >= A.dlg_max) break;
        A.dlg_scroll += 100;                            /* less than a view: nothing is skipped */
        step();
    }
    return hit_of(id, arg);
}

/* Every control of each section of Preferences is drawn inside the dialog (scrolled to where it does
 * not fit), the dialog inside the window, and no two controls of a section overlap. */
static void check_prefs_layout(const char *where)
{
    step();
    const ui_hitbox *d = hit_of(HIT_DIALOG, 0);
    CHECK(d != NULL && A.dialog == DLG_PREFS);
    if (!d) return;
    ui_hitbox dlg = *d;
    if (!(dlg.x >= 0 && dlg.y >= 0 && dlg.x + dlg.w <= A.lw && dlg.y + dlg.h <= A.lh))
        printf("%s: the dialog %.0f,%.0f %.0f x %.0f is not inside %.0f x %.0f\n", where, dlg.x, dlg.y, dlg.w, dlg.h,
               A.lw, A.lh);
    CHECK(dlg.x >= 0 && dlg.y >= 0 && dlg.x + dlg.w <= A.lw && dlg.y + dlg.h <= A.lh);
    static const struct { int sec, id, arg; } want[] = {
        { PS_GENERAL, HIT_PREF_STYLE, 0 }, { PS_GENERAL, HIT_PREF_STYLE, 1 }, { PS_GENERAL, HIT_PREF_STYLE, 2 },
        { PS_GENERAL, HIT_PREF_STYLE, 3 }, { PS_GENERAL, HIT_PREF_STYLE, 4 }, { PS_GENERAL, HIT_PREF_SIZE, 0 },
        { PS_GENERAL, HIT_PREF_SIZE, 1 }, { PS_GENERAL, HIT_PREF_SIZE, 2 }, { PS_GENERAL, HIT_PREF_PICK + PC_TIME, 1 },
        { PS_GENERAL, HIT_PREF_PICK + PC_MOTION, 1 },
        { PS_AUDIO, HIT_PREF_DD, PD_INPUT }, { PS_AUDIO, HIT_PREF_PICK + PC_CHANNEL, 3 }, { PS_AUDIO, HIT_PREF_BITS, 0 },
        { PS_AUDIO, HIT_PREF_BITS, 1 }, { PS_AUDIO, HIT_PREF_PICK + PC_LISTEN, 2 },
        { PS_AUDIO, HIT_PREF_PICK + PC_AUTOSTOP, 1 }, { PS_AUDIO, HIT_PREF_PICK + PC_AUTOSTOP_S, 4 },
        { PS_AUDIO, HIT_PREF_PICK + PC_WAIT, 1 }, { PS_AUDIO, HIT_PREF_PICK + PC_DISKWARN, 4 },
        { PS_AUDIO, HIT_PREF_OUTPUT, 0 },
        { PS_CLEAN, HIT_PREF_PICK + PC_PRESET, 3 }, { PS_CLEAN, HIT_PREF_PICK + PC_MAINS, 2 },
        { PS_CLEAN, HIT_PREF_KNOB, PK_PAUSE }, { PS_CLEAN, HIT_PREF_KNOB, PK_QUIET }, { PS_CLEAN, HIT_PREF_KNOB, PK_SHORTEST },
        { PS_CLEAN, HIT_PREF_PICK + PC_TRIM, 1 }, { PS_CLEAN, HIT_PREF_PICK + PC_ONENOTE, 1 }, { PS_CLEAN, HIT_PREF_RESET, 0 },
        { PS_SPEECH, HIT_PREF_MODELS, 0 }, { PS_SPEECH, HIT_PREF_INFO, 1 }, { PS_SPEECH, HIT_PREF_DD, PD_QUALITY },
        { PS_SPEECH, HIT_PREF_DD, PD_LANG }, { PS_SPEECH, HIT_PREF_PICK + PC_LIVE, 1 },
        { PS_SPEECH, HIT_PREF_PICK + PC_AFTER, 1 }, { PS_SPEECH, HIT_PREF_PICK + PC_THREADS, 1 },
        { PS_SPEECH, HIT_PREF_PICK + PC_UNSURE, 4 }, { PS_SPEECH, HIT_PREF_MODEL, 0 }, { PS_SPEECH, HIT_PREF_MODEL, 5 },
        { PS_SPEECH, HIT_PREF_PICK + PC_GPU, 1 },
        { PS_SPEECH, HIT_PREF_MODEL_ADD, 0 },
        { PS_LIBRARY, HIT_PREF_LIBRARY, 0 }, { PS_LIBRARY, HIT_PREF_INFO, 0 },
        { PS_DISPLAY, HIT_PREF_PICK + PC_CMAP, 3 }, { PS_DISPLAY, HIT_PREF_PICK + PC_RANGE, 4 },
        { PS_DISPLAY, HIT_PREF_PICK + PC_VIEW_REVIEW, 2 }, { PS_DISPLAY, HIT_PREF_PICK + PC_VIEW_LIBRARY, 2 },
        { PS_SAFETY, HIT_PREF_PICK + PC_ASK_DELETE, 0 }, { PS_SAFETY, HIT_PREF_RESET, 1 }, { PS_SAFETY, HIT_PREF_RESET, 2 },
        { PS_ABOUT, HIT_PREF_ACT, PA_NOTICES }, { PS_ABOUT, HIT_PREF_ACT, PA_UPDATE_PAGE },
    };
    enum { N = (int)(sizeof want / sizeof *want) };
    for (int sec = 0; sec < PS_COUNT; sec++) {
        pref_section(sec);
        CHECK(hit_of(HIT_DIALOG_CLOSE, 0) != NULL);
        ui_hitbox got[N];
        int idx[N], ng = 0, seen[N];
        memset(seen, 0, sizeof seen);
        /* down the section a view at a time, each control taken where it is first seen whole */
        A.dlg_scroll = 0;
        step();
        for (int pass = 0; pass < 40; pass++) {
            for (int i = 0; i < N; i++) {
                if (want[i].sec != sec || seen[i]) continue;
                const ui_hitbox *h = hit_of(want[i].id, want[i].arg);
                if (!h) continue;
                seen[i] = 1;
                int in = h->w > 0 && h->h > 0 && h->x >= dlg.x && h->y >= dlg.y && h->x + h->w <= dlg.x + dlg.w &&
                         h->y + h->h <= dlg.y + dlg.h;
                if (!in) printf("%s: control %d/%d of section %d outside the dialog\n", where, want[i].id, want[i].arg, sec);
                CHECK(in);
                got[ng] = *h;
                got[ng].y += A.dlg_scroll;      /* where it is in the section, scrolled or not */
                idx[ng++] = i;
            }
            if (A.dlg_scroll >= A.dlg_max) break;
            A.dlg_scroll += 100;                /* less than a view: nothing is skipped */
            step();
        }
        for (int i = 0; i < N; i++)
            if (want[i].sec == sec && !seen[i]) {
                printf("%s: control %d/%d of section %d missing\n", where, want[i].id, want[i].arg, sec);
                CHECK(seen[i]);
            }
        for (int i = 0; i < ng; i++)
            for (int j = i + 1; j < ng; j++) {
                const ui_hitbox *p = &got[i], *q = &got[j];
                int over = p->x < q->x + q->w && q->x < p->x + p->w && p->y < q->y + q->h && q->y < p->y + p->h;
                if (over) printf("%s: controls %d/%d and %d/%d overlap\n", where, want[idx[i]].id, want[idx[i]].arg,
                                 want[idx[j]].id, want[idx[j]].arg);
                CHECK(!over);
            }
        /* nothing of the section is drawn over the side bar or past the dialog */
        for (int i = 0; i < A.ui.n_hits; i++) {
            const ui_hitbox *h = &A.ui.hits[i];
            int mine = (h->id >= HIT_PREF_STYLE && h->id <= HIT_PREF_MODEL_ADD) ||
                       (h->id >= HIT_PREF_PICK && h->id < HIT_PREF_PICK + PC_COUNT);
            if (!mine) continue;
            CHECK(h->x >= dlg.x && h->x + h->w <= dlg.x + dlg.w + 0.5f);
        }
        A.dlg_scroll = 0;
    }
    pref_section(PS_GENERAL);
}

static int not_busy(void) { return !app_busy(&A); }

static int64_t first_tape(void)
{
    lib_tape *t;
    size_t n;
    int64_t id = 0;
    if (lib_tapes_list(A.lib, &t, &n) == TC_OK) {
        if (n) id = t[0].id;
        lib_tapes_free(t, n);
    }
    return id;
}

static int pending_bits(void)
{
    char p[1100];
    wav_reader *r = NULL;
    wav_info info;
    if (!A.has_pending) return -1;
    app_path(&A, A.pending.path, p, sizeof p);
    if (wav_reader_open(p, &r, &info) != TC_OK) return -1;
    wav_reader_close(r);
    return info.bits;
}

static void library_chosen(const char *dir)
{
    SDL_Event e;
    SDL_zero(e);
    e.type = A.ev_library;
    e.user.data1 = SDL_strdup(dir);
    push(&e);
}

static void test_prefs(void)
{
    /* the smallest window, a narrow one and one at 1100 x 700, at Normal and at Biggest: everything inside,
     * nothing overlapping (narrow: the sections in a drop-down) */
    start_app_at(PREFS, APP_MIN_W, APP_MIN_H, 0);
    key(SDLK_COMMA, T_KMOD_CMD);
    step();
    CHECK(!has_hit(HIT_PREF_SECTION, 0) && has_hit(HIT_PREF_DD, PD_SECTION));
    check_prefs_layout("640 x 480");
    app_shutdown(&A);
    start_app_at(PREFS, 800, 940, 0);
    key(SDLK_COMMA, T_KMOD_CMD);
    step();
    CHECK(has_hit(HIT_PREF_SECTION, 0));
    check_prefs_layout("800 x 940");
    app_shutdown(&A);
    start_app_at(PREFS, 1100, 700, 0);
    key(SDLK_COMMA, T_KMOD_CMD);
    check_prefs_layout("1100 x 700");
    app_shutdown(&A);
    start_app_at(PREFS, 1100, 700, 2);
    CHECK(A.set.size == 2);
    CHECK_NEAR(A.lw, 1100, 0.01);
    CHECK_NEAR(A.lh, 700, 0.01);
    key(SDLK_COMMA, T_KMOD_CMD);
    check_prefs_layout("1100 x 700, Biggest");
    app_shutdown(&A);

    start_app_at(PREFS, 1440, 900, 0);
    CHECK(A.cur == TAB_LIBRARY && A.set.rec_bits == 24 && drawn("24 bit \xC2\xB7 mono\n"));

    /* Change folder is in Preferences only: the Library shows the folder and its free space */
    CHECK(drawn("Library folder\n") && !drawn("Change") && !has_hit(HIT_PREF_LIBRARY, 0));
    CHECK(app_disk_free(&A) < 0 || drawn(" free \xC2\xB7 about "));
    click(HIT_GEAR, 0);
    check_prefs_layout("1440 x 900");
    pref_section(PS_LIBRARY);
    CHECK(drawn("Change folder\n"));
    pref_section(PS_SPEECH);
    CHECK(drawn("Open folder\n"));
    pref_section(PS_AUDIO);
    CHECK(drawn("30 minutes: about 259 MB\n"));

    /* Recording quality: kept at once; the status bar, the size per side, the
     * hours the disk holds and Record follow it */
    char free24[96], free16[96];
    app_free_text(&A, free24, sizeof free24);
    click(HIT_PREF_BITS, 1);
    CHECK(A.set.rec_bits == 16 && A.dialog == DLG_PREFS && file_has("rec_bits=16\n"));
    step();
    CHECK(drawn("16 bit \xC2\xB7 mono\n") && !drawn("24 bit \xC2\xB7 mono\n") && drawn("30 minutes: about 173 MB\n"));
    app_free_text(&A, free16, sizeof free16);
    CHECK(app_disk_free(&A) < 2000000000 || strcmp(free16, free24) != 0);
    key(SDLK_ESCAPE, 0);
    key(SDLK_2, 0);
    step();
    CHECK(A.cur == TAB_RECORD && drawn("48 kHz \xC2\xB7 16 bit \xC2\xB7 mono\n"));
    key(SDLK_1, 0);
    click(HIT_GEAR, 0);
    CHECK(A.pref_section == PS_AUDIO);                  /* it opens where it was */
    click(HIT_PREF_BITS, 0);
    CHECK(A.set.rec_bits == 24 && file_has("rec_bits=24\n"));
    pref_section(PS_SPEECH);

    /* Speech to text: the model list with the three qualities; Open folder makes the folder (headless
     * it shows nothing); a file put there shows as installed (this one not the size of the known
     * file), and is used once Preferences closes */
    SDL_PathInfo info;
    int had_model = app_has_model(&A);
    CHECK(!SDL_GetPathInfo(ROOT "/models", NULL));
    step();
    CHECK(drawn("Quick\n") && drawn("Balanced\n") && drawn("Most careful\n"));
    if (!had_model) CHECK(drawn_n("not installed\n") == mdl_count());
    click(HIT_PREF_MODELS, 0);
    CHECK(SDL_GetPathInfo(ROOT "/models", &info) && info.type == SDL_PATHTYPE_DIRECTORY && A.dialog == DLG_PREFS);
    {
        char *fake = calloc(1, 3000000);
        CHECK(fake && SDL_SaveFile(ROOT "/models/ggml-base.bin", fake, 3000000));
        free(fake);
    }
    step();
    CHECK(drawn("installed \xC2\xB7 not the known size\n") && drawn("3 MB\n"));
    if (!had_model) CHECK(drawn_n("not installed\n") == mdl_count() - 1);
    key(SDLK_ESCAPE, 0);
    CHECK(A.dialog == DLG_NONE && app_has_model(&A) && strstr(A.model_path, "ggml-base.bin"));

    /* Change folder: the chosen folder arrives as the dialog's event; the
     * library switches, Preferences stays open and says so */
    CHECK(wait_for(not_busy, 10000));
    click(HIT_GEAR, 0);
    pref_section(PS_LIBRARY);
    unsigned gen = A.notice_gen;
    click(HIT_PREF_LIBRARY, 0);                         /* headless: no folder dialog */
    CHECK(A.notice_gen == gen && A.dialog == DLG_PREFS);
    library_chosen(ROOT3);
    CHECK(!strcmp(A.root, ROOT3) && !strcmp(A.set.root, ROOT3) && A.dialog == DLG_PREFS);
    step();
    CHECK(drawn_n("library: " ROOT3 "\n") == 2);        /* in the dialog and in the status bar */
    CHECK(!strcmp(A.model_dirs[0], ROOT3 "/models"));
    CHECK(app_set_library(&A, ROOT) == 0);
    key(SDLK_ESCAPE, 0);

    /* Reset split and clean: asks first; a side in Review follows */
    int64_t tape = first_tape();
    CHECK(tape > 0);
    import_side(tape);
    wheel(VH_KNOB, KN_PAUSE, 2);
    CHECK(wait_for(review_idle, 5000));
    click(VH_SPLIT_KEEP, 0);
    wheel(VH_KNOB, KN_STRENGTH, 1);
    click(VH_CLEAN_KEEP, 0);
    CHECK(A.set.split.pause_s == 5.0 && A.set.clean.strength == 35);
    wheel(VH_KNOB, KN_PAUSE, 1);                        /* and one not kept */
    CHECK(wait_for(review_idle, 5000));
    step();
    CHECK(drawn("5.5 s\n") && drawn("35 %\n"));
    key(SDLK_COMMA, T_KMOD_CMD);
    pref_section(PS_CLEAN);
    click(HIT_PREF_RESET, 0);
    CHECK(A.pref_confirm == 1 && A.set.split.pause_s == 5.0);
    step();
    CHECK(drawn("Reset? Click again\n") && !drawn("Reset split and clean\n"));
    click(HIT_PREF_RESET, 0);
    CHECK(A.pref_confirm == 0 && A.dialog == DLG_PREFS);
    {
        settings d;
        settings_default(&d);
        CHECK(!memcmp(&A.set.split, &d.split, sizeof d.split) && !memcmp(&A.set.clean, &d.clean, sizeof d.clean));
    }
    CHECK(file_has("split=4.00:-30.0:1:0\n") && file_has("clean=1:30:1:0:1\n"));
    step();
    CHECK(drawn("split and clean starting values are back to the factory values"));
    key(SDLK_ESCAPE, 0);
    CHECK(wait_for(review_idle, 5000));
    step();
    CHECK(review_split_is_start(&A) && review_clean_is_start(&A) && drawn("4.0 s\n") && drawn("30 %\n"));

    /* Reset all settings: asks first; then a fresh install's settings, applied at
     * once, the library folder and its recent notes kept; the dialog stays */
    key(SDLK_COMMA, T_KMOD_CMD);
    pref_section(PS_GENERAL);
    click(HIT_PREF_STYLE, STYLE_LIGHT);
    click(HIT_PREF_SIZE, 1);
    CHECK(A.set.style == STYLE_LIGHT && A.set.size == 1 && A.scale == 1.15f);
    pref_section(PS_AUDIO);
    click(HIT_PREF_BITS, 1);
    app_set_save_format(&A, AF_FLAC);
    CHECK(file_has("save_format=flac\n"));
    app_set_save_format(&A, AF_OPUS);
    app_set_save_value(&A, AF_OPUS, 24);
    app_set_save_value(&A, AF_MP3, 999);             /* not offered: the default */
    app_set_save_value(&A, AF_FLAC, 8);
    app_set_save_value(&A, AF_M4A, 64);             /* in a build without AAC: nothing */
    app_set_save_keep_full(&A, 0);
    CHECK(file_has("save_format=opus\n") && file_has("save_opus_kbps=24\n") && file_has("save_mp3_kbps=128\n") &&
          file_has("save_flac_level=8\n") && file_has("save_keep_full=0\n"));
    CHECK(store_codec_of(AF_M4A) ? file_has("save_m4a_kbps=64\n") : !file_has("save_m4a_kbps"));
    app_set_volume(&A, 20);
    app_set_language(&A, "ru");
    A.set.live_text = 0;
    A.set.rec_wait = 1;
    A.set.rec_channel = REC_CH_LEFT;
    A.set.split.pause_s = 6;
    snprintf(A.set.input, sizeof A.set.input, "a device not here");
    settings_add_recent(&A.set, 5, 77);
    settings_add_speed(&A.set, "ggml-base.bin", 60, 10);
    pref_section(PS_SAFETY);
    click(HIT_PREF_RESET, 1);
    CHECK(A.pref_confirm == 2 && A.set.style == STYLE_LIGHT && A.set.volume == 20);
    click(HIT_PREF_RESET, 1);
    {
        settings d;
        settings_default(&d);
        CHECK(A.pref_confirm == 0 && A.dialog == DLG_PREFS);
        CHECK(A.set.style == STYLE_DECK && A.ui.t->id == STYLE_DECK && A.set.size == 0 && A.scale == 1);
        CHECK(A.set.volume == d.volume && !strcmp(A.set.language, "auto") && A.set.rec_bits == 24 &&
              A.set.save_format == AF_WAV && A.set.save_keep_full == 1 && A.set.save_value[AF_OPUS] == 48 &&
              A.set.save_value[AF_MP3] == 128 && A.set.save_value[AF_FLAC] == 5 &&
              A.set.save_value[AF_M4A] == d.save_value[AF_M4A]);
        CHECK(A.set.live_text == 1 && A.set.rec_wait == 0 && A.set.rec_channel == REC_CH_AUTO && A.set.n_speed == 0);
        CHECK(!memcmp(&A.set.split, &d.split, sizeof d.split) && !A.set.input[0] && !A.input_missing[0]);
        CHECK(!strcmp(A.set.root, ROOT) && !strcmp(A.root, ROOT) && A.set.n_recent >= 1 && A.set.recent_id[0] == 5);
    }
    CHECK(file_has("style=deck\n") && file_has("size=0\n") && file_has("rec_bits=24\n") && file_has("root=" ROOT "\n"));
    CHECK(file_has("save_format=wav\n") && file_has("save_keep_full=1\n") && file_has("save_opus_kbps=48\n") &&
          file_has("save_flac_level=5\n"));
    if (store_codec_of(AF_M4A)) CHECK(file_has("save_m4a_kbps=96\n"));
    step();
    CHECK(drawn("all settings are back to the factory values"));
    check_prefs_layout("after Reset all settings");

    /* the question: a click outside takes it back (the dialog stays), the next
     * closes; Esc the same; it lasts 5 s; another key asks on its own */
    pref_section(PS_SAFETY);
    click(HIT_PREF_RESET, 1);
    CHECK(A.pref_confirm == 2);
    click_at(4, A.lh - 4, 1);
    CHECK(A.pref_confirm == 0 && A.dialog == DLG_PREFS);
    click_at(4, A.lh - 4, 1);
    CHECK(A.dialog == DLG_NONE);
    key(SDLK_COMMA, T_KMOD_CMD);
    CHECK(A.pref_section == PS_SAFETY);
    click(HIT_PREF_RESET, 2);
    CHECK(A.pref_confirm == 3);
    key(SDLK_ESCAPE, 0);
    CHECK(A.pref_confirm == 0 && A.dialog == DLG_PREFS);
    key(SDLK_ESCAPE, 0);
    CHECK(A.dialog == DLG_NONE);
    key(SDLK_COMMA, T_KMOD_CMD);
    A.set.volume = 33;
    click(HIT_PREF_RESET, 2);
    click(HIT_PREF_RESET, 1);
    CHECK(A.pref_confirm == 2 && A.set.volume == 33);
    click(HIT_PREF_RESET, 2);
    CHECK(A.pref_confirm == 3 && A.set.volume == 33);
    A.pref_confirm_until = SDL_GetTicks() - 1;          /* 5 s later */
    step();
    CHECK(A.pref_confirm == 0);
    click(HIT_PREF_RESET, 1);
    CHECK(A.pref_confirm == 2 && A.set.volume == 33);
    click(HIT_PREF_PICK + PC_ASK_DELETE, 1);            /* another control takes it back */
    CHECK(A.pref_confirm == 0 && A.set.volume == 33);
    click(HIT_PREF_RESET, 0 + 1);
    CHECK(A.pref_confirm == 2);
    pref_section(PS_CLEAN);                             /* so does another section */
    CHECK(A.pref_confirm == 0 && A.set.volume == 33);
    A.set.split.pause_s = 5;
    key(SDLK_ESCAPE, 0);

    /* a recording (16 bit) locks the folder, the quality and the resets */
    click(VH_DISCARD, 0);
    click(VH_DISCARD, 0);
    CHECK(!A.has_pending);
    key(SDLK_COMMA, T_KMOD_CMD);
    pref_section(PS_AUDIO);
    click(HIT_PREF_BITS, 1);
    key(SDLK_ESCAPE, 0);
    key(SDLK_2, 0);
    record_select(&A, tape, 'B', 2.4);
    CHECK(A.cur == TAB_RECORD && record_start(&A) == 0 && app_recording(&A));
    {
        float *x = calloc(REC_RATE / 2, sizeof *x);
        add_noise(x, 0, REC_RATE / 2, -20);
        recorder_feed(A.rec, x, REC_RATE / 2);
        free(x);
    }
    step();
    CHECK(drawn("48 kHz \xC2\xB7 16 bit \xC2\xB7 mono \xC2\xB7 ") && pending_bits() == 16);   /* the file on disk */
    key(SDLK_COMMA, T_KMOD_CMD);
    CHECK(A.dialog == DLG_PREFS && A.pref_section == PS_AUDIO);
    click(HIT_PREF_BITS, 0);
    CHECK(A.set.rec_bits == 16 && strstr(A.notice, "the recording quality stays: a recording is running"));
    {
        int ch = A.set.rec_channel, as = A.set.rec_autostop_s;
        click(HIT_PREF_PICK + PC_CHANNEL, REC_CH_RIGHT);    /* and the input's other settings */
        CHECK(A.set.rec_channel == ch && strstr(A.notice, "the channel stays: a recording is running"));
        click(HIT_PREF_PICK + PC_AUTOSTOP_S, 0);
        CHECK(A.set.rec_autostop_s == as);
    }
    pref_section(PS_CLEAN);
    click(HIT_PREF_RESET, 0);
    click(HIT_PREF_RESET, 0);
    CHECK(A.pref_confirm == 0 && A.set.split.pause_s == 5 && strstr(A.notice, "the settings stay"));
    pref_section(PS_SAFETY);
    click(HIT_PREF_RESET, 1);
    click(HIT_PREF_RESET, 1);
    CHECK(A.pref_confirm == 0 && A.set.split.pause_s == 5 && A.set.rec_bits == 16);
    pref_section(PS_LIBRARY);
    {
        int sf = A.set.save_format;                         /* the greyed Store originals as is refused */
        int other = store_codec_at(0)->format == sf ? 1 : 0;
        CHECK(pref_find(HIT_PREF_PICK + PC_SAVE_FORMAT, other) != NULL);
        click(HIT_PREF_PICK + PC_SAVE_FORMAT, other);
        CHECK(A.set.save_format == sf && strstr(A.notice, "the format stays: a recording is running"));
        A.dlg_scroll = 0;
        step();
    }
    click(HIT_PREF_LIBRARY, 0);
    CHECK(strstr(A.notice, "the library folder stays: a recording is running") != NULL);
    step();
    CHECK(drawn_n("the library folder stays") == 2);    /* in the dialog too */
    library_chosen(ROOT3);                              /* a folder chosen before it began */
    CHECK(!strcmp(A.root, ROOT) && app_recording(&A) && A.dialog == DLG_PREFS);
    key(SDLK_ESCAPE, 0);
    record_discard(&A);
    CHECK(!app_recording(&A) && !A.has_pending);
    app_shutdown(&A);
    settings_file = PREFS;
    CHECK(file_has("rec_bits=16\n"));
}

/* The later cleaning knobs in the starting values: round trip, old files, bad values. */
/* The panel layouts in the settings file: written only when changed, read back, refused when
 * garbled, kept apart per view, untouched by the old resets, cleared by Reset layout and Reset all. */
static void test_layout_settings(void)
{
    const char *path = "test_settings_layout_tmp.ini";
    settings a, b, d;
    settings_default(&a);
    settings_default(&d);
    CHECK(settings_save(&a, path) == 0);
    char *txt = SDL_LoadFile(path, NULL);
    CHECK(txt && !strstr(txt, "layout_"));
    SDL_free(txt);
    a.layout[LAY_LIBRARY].w[0][0] = 3;
    a.layout[LAY_LIBRARY].w[0][1] = 5;
    a.layout[LAY_LIBRARY].w[0][2] = 2;
    a.layout[LAY_REVIEW].w[3][0] = 7;            /* Review's lower row: Notes, Split, Clean, Spectrum */
    a.layout[LAY_REVIEW].w[3][1] = 1;
    a.layout[LAY_REVIEW].w[3][2] = 1;
    a.layout[LAY_REVIEW].w[3][3] = 1;
    CHECK(settings_save(&a, path) == 0 && settings_load(&b, path) == 0);
    txt = SDL_LoadFile(path, NULL);
    CHECK(txt && strstr(txt, "layout_library=0.3,0.5,0.2;0\n") && strstr(txt, "layout_review=0;0;0;0.7,0.1,0.1,0.1;0\n"));
    SDL_free(txt);
    CHECK_NEAR(b.layout[LAY_LIBRARY].w[0][1], 0.5, 1e-4);
    CHECK_NEAR(b.layout[LAY_REVIEW].w[3][0], 0.7, 1e-4);
    CHECK(b.layout[LAY_REVIEW].w[0][0] == 0 && b.layout[LAY_LIBRARY].w[1][1] == 0);
    /* the other resets leave it; Reset layout and Reset all clear it */
    settings_reset_split_clean(&b);
    CHECK(b.layout[LAY_LIBRARY].w[0][1] > 0);
    settings c = b;
    settings_reset_layout(&c);
    CHECK(!memcmp(c.layout, d.layout, sizeof d.layout) && c.volume == b.volume);
    settings_reset_all(&b);
    CHECK(!memcmp(b.layout, d.layout, sizeof d.layout));
    /* garbled: refused, the defaults stay; and the rest of the file loads */
    FILE *f = fopen(path, "wb");
    if (f) {
        fputs("layout_library=0.3,0.5;0\nlayout_review=0.3,0.5,0.2;0.1,nan,0.2\nvolume=12\n", f);
        fclose(f);
        CHECK(settings_load(&b, path) == 0 && b.volume == 12 && !memcmp(b.layout, d.layout, sizeof d.layout));
    }
    remove(path);
}

static void test_clean_more(void)
{
    const char *path = "test_settings_clean_more_tmp.ini";
    settings a, b;
    settings_default(&a);
    CHECK(!a.clean.lowcut && !a.clean.highcut && !a.clean.clarity && !a.clean.click && !a.clean.gate);
    CHECK(a.clean.level_db == -20 && a.clean.hum_strength == 100 && a.clean.lowcut_hz == 80 &&
          a.clean.highcut_hz == 7000 && a.clean.clarity_db == 3 && a.clean.click_strength == 50 && a.clean.gate_db == 12);
    a.clean.level_db = -25;
    a.clean.hum_strength = 60;
    a.clean.lowcut = 1; a.clean.lowcut_hz = 150;
    a.clean.highcut = 1; a.clean.highcut_hz = 6500;
    a.clean.clarity = 1; a.clean.clarity_db = 4.5;
    a.clean.click = 1; a.clean.click_strength = 35;
    a.clean.gate = 1; a.clean.gate_db = 18;
    CHECK(settings_save(&a, path) == 0 && settings_load(&b, path) == 0);
    CHECK(!memcmp(&a.clean, &b.clean, sizeof a.clean));
    settings_reset_split_clean(&b);
    settings d;
    settings_default(&d);
    CHECK(!memcmp(&b.clean, &d.clean, sizeof d.clean));

    /* a file from before them: the old line alone loads, the new knobs stay at the defaults */
    FILE *f = fopen(path, "wb");
    CHECK(f != NULL);
    if (f) {
        fputs("# tapes settings\nclean=0:35:1:60:0\n", f);
        fclose(f);
        CHECK(settings_load(&b, path) == 0 && !b.clean.hiss && b.clean.strength == 35 && b.clean.hum_hz == 60 &&
              !b.clean.gate && b.clean.gate_db == 12 && b.clean.level_db == -20 && b.clean.hum_strength == 100);
    }
    /* out of range values are held to the ranges; a short line is ignored */
    f = fopen(path, "wb");
    if (f) {
        fputs("clean_more=-99:500:1:5:1:99999:1:40:1:300:1:99\n", f);
        fclose(f);
        CHECK(settings_load(&b, path) == 0 && b.clean.level_db == -30 && b.clean.hum_strength == 100 &&
              b.clean.lowcut_hz == 40 && b.clean.highcut_hz == 12000 && b.clean.clarity_db == 9 &&
              b.clean.click_strength == 100 && b.clean.gate_db == 30 && b.clean.gate);
        f = fopen(path, "wb");
        fputs("clean_more=-25:60:1\n", f);
        fclose(f);
        CHECK(settings_load(&b, path) == 0 && !memcmp(&b.clean, &d.clean, sizeof d.clean));
    }
    remove(path);
}

/* Auto as the Clean starting values: off by default and in files from before it (the knobs as
 * they were), kept and read back. */
static void test_clean_auto(void)
{
    const char *path = "test_settings_clean_auto_tmp.ini";
    settings a, b, d;
    settings_default(&d);
    CHECK(!d.clean.auto_on && d.clean.hiss && d.clean.strength == 30);          /* new installs: Light, as before */
    CHECK(settings_save(&d, path) == 0 && settings_load(&b, path) == 0 && !b.clean.auto_on);
    CHECK(!memcmp(&b.clean, &d.clean, sizeof d.clean));
    settings_default(&a);
    a.clean.auto_on = 1;
    a.clean.strength = 45;
    CHECK(settings_save(&a, path) == 0 && settings_load(&b, path) == 0);
    CHECK(b.clean.auto_on && !memcmp(&a.clean, &b.clean, sizeof a.clean));
    FILE *f = fopen(path, "rb");
    char txt[4096] = { 0 };
    if (f) {
        size_t got = fread(txt, 1, sizeof txt - 1, f);
        txt[got] = 0;
        fclose(f);
    }
    CHECK(strstr(txt, "clean_auto=1\n") && strstr(txt, "clean=1:45:1:0:1\n"));
    settings_reset_split_clean(&b);
    CHECK(!b.clean.auto_on);
    /* a file from before Auto: as it was */
    f = fopen(path, "wb");
    if (f) {
        fputs("# tapes settings\nclean=1:60:1:0:1\nclean_more=-20.0:100:1:80:1:7000:0:3.0:1:40:0:12.0\n", f);
        fclose(f);
        CHECK(settings_load(&b, path) == 0 && !b.clean.auto_on && b.clean.strength == 60 && b.clean.lowcut &&
              b.clean.highcut && b.clean.click && b.clean.click_strength == 40);
    }
    /* anything but 1 is not Auto */
    f = fopen(path, "wb");
    if (f) {
        fputs("clean_auto=yes\n", f);
        fclose(f);
        CHECK(settings_load(&b, path) == 0 && !b.clean.auto_on);
    }
    remove(path);
}

/* A number that is none ("nan", "inf"): the default, never a NaN that passes every clamp. */
static void test_not_numbers(void)
{
    const char *path = "test_settings_nan_tmp.ini";
    FILE *f = fopen(path, "wb");
    CHECK(f != NULL);
    if (!f) return;
    fputs("split=nan:-inf:1:0\nclean_more=nan:60:1:150:0:7000:1:inf:0:50:1:-nan\n", f);
    fclose(f);
    settings b, d;
    settings_default(&d);
    CHECK(settings_load(&b, path) == 0);
    CHECK(b.split.pause_s == d.split.pause_s && b.split.quiet_db == d.split.quiet_db && b.split.trim == 1);
    CHECK(b.clean.level_db == d.clean.level_db && b.clean.clarity_db == d.clean.clarity_db &&
          b.clean.gate_db == d.clean.gate_db && b.clean.lowcut_hz == 150 && b.clean.clarity && b.clean.gate);
    remove(path);
}

/* The app with a settings file of its own on a library of its own. */
static void start_ids_app(const char *settings_path, const char *root)
{
    settings_file = settings_path;
    app_options o;
    memset(&o, 0, sizeof o);
    o.library = root;
    o.settings_path = settings_path;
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
    step();
}

/* A library folder longer than the settings keep is not cut short (to another folder): none */
static void test_long_root(void)
{
    const char *path = ROOT "/longroot.txt";
    for (int len = 1100; len <= 3000; len += 1900) {
        char *txt = malloc((size_t)len + 64);
        int k = snprintf(txt, 64, "volume=12\nroot=/");
        memset(txt + k, 'r', (size_t)len);
        snprintf(txt + k + len, (size_t)(64 - k), "\nvolume=34\nlanguage=de\n");   /* what is left of it */
        CHECK(SDL_SaveFile(path, txt, strlen(txt)));
        free(txt);
        settings s;
        CHECK(settings_load(&s, path) == 0);
        CHECK(s.root[0] == 0 && s.volume == 34 && !strcmp(s.language, "de"));
    }
    const char *ok = "root=/a/b\n";
    CHECK(SDL_SaveFile(path, ok, strlen(ok)));
    settings s;
    CHECK(settings_load(&s, path) == 0 && !strcmp(s.root, "/a/b"));
}

/* A settings file from when the dock's rewind was a time (dock_rewind=): it loads as any other, the
 * line counts for nothing, and it is not written again. */
static void test_old_dock_rewind(void)
{
    const char *path = ROOT "/oldrewind.txt";
    const char *txt = "# tapes settings\nversion=1\nvolume=12\nrec_slow=1\ndock_rewind=143\ndock_port=/dev/ttyX\nlanguage=de\n";
    CHECK(SDL_SaveFile(path, txt, strlen(txt)));
    settings s;
    CHECK(settings_load(&s, path) == 0);
    CHECK(s.volume == 12 && s.rec_slow == 1 && !strcmp(s.dock_port, "/dev/ttyX") && !strcmp(s.language, "de"));
    CHECK(settings_save(&s, path) == 0);
    char *back = SDL_LoadFile(path, NULL);
    CHECK(back && !strstr(back, "dock_rewind") && strstr(back, "dock_port=/dev/ttyX\n"));
    SDL_free(back);
    settings again;
    CHECK(settings_load(&again, path) == 0 && again.volume == 12 && !strcmp(again.dock_port, "/dev/ttyX"));
}

/* A settings file that is there but cannot be read: the app runs on the defaults, says so, and
 * never writes over it (nor makes the default library folder its own). */
static void test_unreadable_settings(void)
{
    settings s;
    CHECK(settings_load(&s, ROOT) == -1);               /* a folder: there, not readable as a file */
    CHECK(settings_load(&s, ROOT "/no such file") == 0);
#ifndef _WIN32
    const char *path = ROOT "/locked.txt", *txt = "# tapes settings\nstyle=l400\nroot=/somewhere/else\n";
    CHECK(SDL_SaveFile(path, txt, strlen(txt)));
    chmod(path, 0);
    FILE *f = fopen(path, "rb");
    if (f) {
        fclose(f);
        printf("unreadable settings: skipped (the file reads anyway: root?)\n");
    } else {
        start_ids_app(path, ROOT "/lib_locked");
        CHECK(A.save_settings == 0 && app_notice_text(&A) && strstr(app_notice_text(&A), "settings"));
        app_set_style(&A, STYLE_DECK);
        app_shutdown(&A);
        chmod(path, 0644);
        char *now = SDL_LoadFile(path, NULL);
        CHECK(now && !strcmp(now, txt));
        SDL_free(now);
        CHECK(tc_path_kind(ROOT "/locked.txt.part") == TC_PATH_NONE);
    }
    chmod(path, 0644);
    remove(path);
#endif
}

static int ids_idle(void) { return !app_busy(&A); }

/* A side of one note on a buzz of amplitude amp in its own file; the note's id. */
static int64_t ids_note(int64_t tape, const char *rel, float amp)
{
    char abs[1200];
    app_path(&A, rel, abs, sizeof abs);
    float *x = calloc(16000, sizeof *x);
    for (int i = 0; x && i < 16000; i++) x[i] = amp * (float)((i / 40) % 2 ? 1 : -1);
    CHECK(x && wav_write(abs, x, 16000, 16000) == TC_OK);
    free(x);
    lib_side_new sd;
    memset(&sd, 0, sizeof sd);
    sd.tape_id = tape;
    sd.side = 'A';
    sd.speed_cms = 2.4;
    sd.sample_rate = 16000;
    sd.frames = 16000;
    sd.original_path = rel;
    clean_settings_default(&sd.clean);
    lib_note_new nn = { "n", 0, 16000, NULL, NULL, NULL };
    int64_t side = 0, id = 0;
    CHECK(lib_side_add(A.lib, &sd, &nn, 1, &side, &id) == TC_OK);
    return id;
}

static int has_peaks(int64_t id)
{
    for (size_t i = 0; i < A.n_peaks; i++)
        if (A.peaks[i].id == id) return 1;
    return 0;
}

/* SQLite gives a deleted note's id to the next note made: what the app kept of the deleted one
 * (waveform, measured or being measured, recent) is not the new one's. */
static void test_note_ids(void)
{
    const char *root = ROOT "/lib_ids";
    start_ids_app(ROOT "/ids.txt", root);
    int64_t tape = 0;
    CHECK(lib_tape_create(A.lib, "ids", "MC-60", &tape) == TC_OK);
    int64_t id = ids_note(tape, "audio/loud.wav", 0.5f);
    lib_note n;
    CHECK(lib_note_get(A.lib, id, &n) == TC_OK);
    CHECK(app_peaks(&A, &n, 1) == NULL && has_peaks(id));
    CHECK(wait_for(ids_idle, 10000) && app_peaks(&A, &n, 1) != NULL);
    lib_note_clear(&n);
    settings_add_recent(&A.set, id, 100);
    /* measured: the job runs, and before its result comes back the note goes and another takes its id */
    app_measure(&A, id);
    CHECK(A.meas_run == id);
    CHECK(lib_note_delete(A.lib, id, NULL) == TC_OK);
    app_note_forgotten(&A, id);
    CHECK(!has_peaks(id) && A.set.n_recent == 0);
    for (size_t i = 0; i < A.meas_ntried; i++) CHECK(A.meas_tried[i] != id);
    int64_t again = ids_note(tape, "audio/quiet.wav", 0.05f);
    CHECK(again == id);                                 /* the same id: the case this is about */
    CHECK(wait_for(ids_idle, 10000));
    CHECK(lib_note_get(A.lib, again, &n) == TC_OK && n.meas.at == 0);   /* the loud one's levels are not its */
    /* the new note is measured (it was never tried), and its waveform is its own */
    CHECK(app_peaks(&A, &n, 1) == NULL);
    app_measure(&A, again);
    CHECK(wait_for(ids_idle, 10000));
    const float *pk = app_peaks(&A, &n, 1);
    float most = 0;
    for (int i = 0; pk && i < PLAYER_PEAKS; i++) most = pk[i] > most ? pk[i] : most;
    CHECK(pk && most < 0.1f);
    lib_note_clear(&n);
    CHECK(lib_note_get(A.lib, again, &n) == TC_OK && n.meas.at > 0 && n.meas.peak_db < -20);
    lib_note_clear(&n);

    /* gone without the app being told (another program): the job's result is not saved on the next
     * note either, it is not that note */
    app_measure(&A, again);                             /* tried already: nothing */
    CHECK(A.meas_run == 0);
    int64_t third = ids_note(tape, "audio/loud2.wav", 0.5f);
    app_measure(&A, third);
    CHECK(A.meas_run == third);
    CHECK(lib_note_delete(A.lib, third, NULL) == TC_OK);
    int64_t fourth = ids_note(tape, "audio/quiet2.wav", 0.05f);
    CHECK(fourth == third);
    CHECK(wait_for(ids_idle, 10000));
    CHECK(lib_note_get(A.lib, fourth, &n) == TC_OK && n.meas.at == 0);
    lib_note_clear(&n);
    app_measure(&A, fourth);                            /* asked again: measured as itself */
    CHECK(wait_for(ids_idle, 10000));
    CHECK(lib_note_get(A.lib, fourth, &n) == TC_OK && n.meas.at > 0 && n.meas.peak_db < -20);
    lib_note_clear(&n);

    /* a tape: all its notes forgotten, once it is deleted; a delete that failed (the library held
     * by another program) forgets nothing, the notes are all there */
    settings_add_recent(&A.set, fourth, 200);
    settings_add_recent(&A.set, again, 201);
    sqlite3 *other = NULL;
    CHECK(sqlite3_open(ROOT "/lib_ids/tapes.db", &other) == SQLITE_OK &&
          sqlite3_exec(other, "BEGIN IMMEDIATE", NULL, NULL, NULL) == SQLITE_OK);
    CHECK(app_tape_delete(&A, tape, NULL) != TC_OK);
    CHECK(A.set.n_recent == 2 && has_peaks(again));
    sqlite3_exec(other, "ROLLBACK", NULL, NULL, NULL);
    sqlite3_close(other);
    CHECK(app_tape_delete(&A, tape, NULL) == TC_OK);
    CHECK(A.set.n_recent == 0 && !has_peaks(again));
    CHECK(lib_note_get(A.lib, again, &n) == TC_E_NOTFOUND);

    /* a folder path longer than the app keeps is refused, not cut short to another folder */
    char longp[1500];
    memset(longp, 'a', sizeof longp - 1);
    longp[sizeof longp - 1] = 0;
    memcpy(longp, ROOT "/", strlen(ROOT "/"));
    CHECK(app_set_library(&A, longp) != 0 && !strcmp(A.root, root) && strstr(app_notice_text(&A), "too long"));
    app_shutdown(&A);
}


static void write_file(const char *path, const char *text)
{
    FILE *f = fopen(path, "wb");
    if (f) {
        fputs(text, f);
        fclose(f);
    }
}

/* The Preferences settings: their defaults are today's behaviour, they come back from the file, a file
 * from before them loads unchanged, and anything that is not a value (or not a number) is the default. */
static void test_pref_settings_file(void)
{
    const char *path = "test_settings_prefs_tmp.ini";
    settings d, a, b;
    settings_default(&d);
    CHECK(d.export_format == AF_WAV && d.export_txt == 1 && !d.export_srt && !d.export_vtt && d.export_ask == 1 &&
          !strcmp(d.export_name, "{n} - {title}") && !d.export_dir[0] && d.export_value[AF_MP3] == 128 &&
          d.dock_auto == 1 && d.dock_autoctl == 0 && d.dock_hear_s == 120 && d.dock_margin_pct == 10 && d.dock_margin_min_s == 120 &&
          d.backup_auto == SET_BACKUP_OFF && d.backup_keep == 5 && !d.backup_audio);
    CHECK(d.export_doc == TEXTOUT_DOC_TXT && !d.export_proposed);       /* one document: plain text, real titles */
    /* and as it always was: times, details, tags, Recorded, no Notes field, "(no text)", lines, as listed */
    CHECK(d.doc_times == 1 && d.doc_details == 1 && d.doc_tags == 1 && d.doc_recorded == 1 && d.doc_notes == 0 &&
          d.doc_empty == 1 && d.doc_layout == TEXTOUT_LINES && d.doc_proposed == -1 && d.doc_order == TEXTOUT_AS_LISTED);
    CHECK(d.time_fmt == SET_TIME_MMSS && !d.reduce_motion && d.rec_autostop_s == REC_AUTOSTOP_S &&
          d.rec_autostop_s == 30 && !d.rec_autosave && d.notify == 1 && d.disk_warn_min == 10 && d.split.shortest_s == 5 && d.tr_threads == 0 &&
          d.unsure_pct == 50 && d.spec_cmap == SPEC_CMAP_TAPES && d.spec_range_db == 84 && d.ask_delete == 1 &&
          !d.gpu_off);
    {
        split_params sp;
        split_params_default(&sp);
        CHECK(sp.shortest_note_s == d.split.shortest_s);               /* the split as it always was */
    }
    CHECK(settings_clean_preset(&d.clean) == CLEAN_PRESET_LIGHT);      /* a new install starts Light */
    settings_default(&a);
    a.time_fmt = SET_TIME_HMS;
    a.reduce_motion = 1;
    a.rec_autostop_s = 60;
    a.disk_warn_min = 30;
    a.rec_autosave = 1;
    a.notify = 0;
    a.split.shortest_s = 12;
    a.tr_threads = 3;
    a.unsure_pct = 70;
    a.gpu_off = 1;
    a.spec_cmap = SPEC_CMAP_ICE;
    a.spec_range_db = 120;
    a.ask_delete = 0;
    a.export_format = AF_FLAC;
    a.export_value[AF_FLAC] = 8;
    a.export_value[AF_OPUS] = 24;
    a.export_txt = 0;
    a.export_srt = 1;
    a.export_vtt = 1;
    a.export_ask = 0;
    snprintf(a.export_name, sizeof a.export_name, "{tape} {side} {n} {title}");
    snprintf(a.export_dir, sizeof a.export_dir, "/some where/exports");
    a.export_doc = TEXTOUT_DOC_RTF;
    a.export_proposed = 1;
    a.doc_times = a.doc_details = a.doc_tags = a.doc_recorded = a.doc_empty = 0;
    a.doc_notes = 1;
    a.doc_layout = TEXTOUT_PARAS;
    a.doc_proposed = 1;
    a.doc_order = TEXTOUT_TAPE_ORDER;
    a.dock_auto = 0;
    a.dock_autoctl = 1;
    a.dock_hear_s = 300;
    a.dock_margin_pct = 20;
    a.dock_margin_min_s = 60;
    a.backup_auto = SET_BACKUP_DAILY;
    a.backup_keep = 10;
    a.backup_audio = 1;
    CHECK(settings_save(&a, path) == 0 && settings_load(&b, path) == 0);
    CHECK(b.export_format == AF_FLAC && b.export_value[AF_FLAC] == 8 && b.export_value[AF_OPUS] == 24 && !b.export_txt &&
          b.export_srt && b.export_vtt && !b.export_ask && !strcmp(b.export_name, "{tape} {side} {n} {title}") &&
          !strcmp(b.export_dir, "/some where/exports") && !b.dock_auto && b.dock_autoctl == 1 && b.dock_hear_s == 300 && b.dock_margin_pct == 20 &&
          b.dock_margin_min_s == 60 && b.backup_auto == SET_BACKUP_DAILY && b.backup_keep == 10 && b.backup_audio);
    CHECK(b.export_doc == TEXTOUT_DOC_RTF && b.export_proposed == 1);
    CHECK(b.doc_times == 0 && b.doc_details == 0 && b.doc_tags == 0 && b.doc_recorded == 0 && b.doc_notes == 1 &&
          b.doc_empty == 0 && b.doc_layout == TEXTOUT_PARAS && b.doc_proposed == 1 && b.doc_order == TEXTOUT_TAPE_ORDER);
    /* the document's titles apart from the names' */
    a.export_proposed = 0;
    CHECK(settings_save(&a, path) == 0 && settings_load(&b, path) == 0 && !b.export_proposed && b.doc_proposed == 1);
    /* not chosen in the dialog yet: the document follows Preferences' Proposed titles; a choice wins after */
    a.doc_proposed = -1;
    a.export_proposed = 1;
    CHECK(settings_save(&a, path) == 0 && settings_load(&b, path) == 0 && b.doc_proposed == -1 &&
          settings_doc_proposed(&b) == 1);
    b.export_proposed = 0;
    CHECK(settings_doc_proposed(&b) == 0);
    b.doc_proposed = 0;
    b.export_proposed = 1;
    CHECK(settings_doc_proposed(&b) == 0);
    CHECK(b.time_fmt == SET_TIME_HMS && b.reduce_motion == 1 && b.rec_autostop_s == 60 && b.rec_autosave == 1 && !b.notify && b.disk_warn_min == 30 &&
          b.split.shortest_s == 12 && b.tr_threads == 3 && b.unsure_pct == 70 && b.spec_cmap == SPEC_CMAP_ICE &&
          b.spec_range_db == 120 && b.ask_delete == 0 && b.gpu_off == 1);
    /* speeds kept apart for the CPU and a graphics card; a record without a device (older files)
     * is the CPU's */
    {
        char key[256];
        app_speed_key("ggml-base.bin", "CPU", key, sizeof key);
        CHECK(!strcmp(key, "ggml-base.bin"));
        app_speed_key("ggml-base.bin", "Test GPU (Vulkan)", key, sizeof key);
        CHECK(!strcmp(key, "ggml-base.bin@Test GPU (Vulkan)"));
        settings_default(&a);
        settings_add_speed(&a, "ggml-base.bin", 60, 10);
        settings_add_speed(&a, key, 60, 2);
        CHECK(settings_save(&a, path) == 0 && settings_load(&b, path) == 0);
        CHECK(b.n_speed == 2);
        CHECK_NEAR(settings_speed(&b, "ggml-base.bin"), 6, 1e-6);
        CHECK_NEAR(settings_speed(&b, key), 30, 1e-6);
    }
    /* a settings file of the version before: every new one at its default, the rest as it was */
    write_file(path, "# tapes settings\nstyle=light\nsize=1\nsplit=6.00:-40.0:0:1\nrec_autostop=0\nlanguage=ru\n");
    CHECK(settings_load(&b, path) == 0);
    CHECK(b.style == STYLE_LIGHT && b.size == 1 && b.split.pause_s == 6 && b.split.quiet_db == -40 && !b.split.trim &&
          b.split.one_note && !b.rec_autostop && !strcmp(b.language, "ru"));
    CHECK(b.export_format == AF_WAV && b.export_txt && !b.export_srt && b.export_ask && !strcmp(b.export_name, d.export_name) &&
          b.dock_auto && b.dock_hear_s == 120 && b.backup_auto == SET_BACKUP_OFF && b.backup_keep == 5 &&
          b.export_doc == TEXTOUT_DOC_TXT && !b.export_proposed);
    CHECK(b.doc_times == 1 && b.doc_details == 1 && b.doc_tags == 1 && b.doc_recorded == 1 && b.doc_notes == 0 &&
          b.doc_empty == 1 && b.doc_layout == TEXTOUT_LINES && b.doc_proposed == -1 && b.doc_order == TEXTOUT_AS_LISTED);
    CHECK(b.time_fmt == d.time_fmt && b.reduce_motion == d.reduce_motion && b.rec_autostop_s == d.rec_autostop_s &&
          b.disk_warn_min == d.disk_warn_min && b.split.shortest_s == d.split.shortest_s &&
          b.tr_threads == d.tr_threads && b.unsure_pct == d.unsure_pct && b.spec_cmap == d.spec_cmap &&
          b.spec_range_db == d.spec_range_db && b.ask_delete == d.ask_delete && !b.gpu_off);
    /* values that are not: the defaults */
    write_file(path, "time_format=12h\nreduce_motion=yes\nrec_autostop_s=nan\ndisk_warn_min=-5\nsplit_shortest=nan\n"
                     "speech_threads=999999\nunsure_pct=0.5\nspec_colours=plaid\nspec_range=1e9\nask_delete=maybe\n"
                     "speech_gpu=sometimes\n");
    CHECK(settings_load(&b, path) == 0);
    CHECK(b.time_fmt == d.time_fmt && b.reduce_motion == 0 && b.rec_autostop_s == 30 && b.disk_warn_min == 10 &&
          b.split.shortest_s == 5 && b.tr_threads == 0 && b.unsure_pct == 50 && b.spec_cmap == SPEC_CMAP_TAPES &&
          b.spec_range_db == 84 && b.ask_delete == 1 && !b.gpu_off);
    write_file(path, "export_format=wma\nexport_txt=yes\nexport_srt=2\nexport_mp3_kbps=100\nexport_name=   \n"
                     "dock_auto=maybe\ndock_autoctl=maybe\ndock_hear_s=1\ndock_margin_pct=-3\ndock_margin_min_s=x\nbackup_auto=hourly\n"
                     "backup_keep=0\nbackup_audio=2\nexport_doc=docx\nexport_proposed=yes\nexport_doc_times=no\n"
                     "export_doc_notes=2\nexport_doc_empty=\nexport_doc_layout=columns\nexport_doc_titles=1\n"
                     "export_doc_order=random\n");
    CHECK(settings_load(&b, path) == 0);
    CHECK(b.export_format == AF_WAV && b.export_txt == 1 && b.export_srt == 0 && b.export_value[AF_MP3] == 128 &&
          !strcmp(b.export_name, "{n} - {title}") && b.dock_auto == 1 && !b.dock_autoctl && b.dock_hear_s == 120 && b.dock_margin_pct == 10 &&
          b.dock_margin_min_s == 120 && b.backup_auto == SET_BACKUP_OFF && b.backup_keep == 5 && !b.backup_audio &&
          b.export_doc == TEXTOUT_DOC_TXT && !b.export_proposed);
    CHECK(b.doc_times == 1 && b.doc_notes == 0 && b.doc_empty == 1 && b.doc_layout == TEXTOUT_LINES && b.doc_proposed == -1 &&
          b.doc_order == TEXTOUT_AS_LISTED);
    write_file(path, "rec_autostop_s=2\nsplit_shortest=inf\nspec_range=12\nunsure_pct=99\nsplit_shortest=45\n");
    CHECK(settings_load(&b, path) == 0);
    CHECK(b.rec_autostop_s == 30 && b.split.shortest_s == 30 && b.spec_range_db == 84 && b.unsure_pct == 50);
    /* out of range in memory: written as the default */
    settings_default(&a);
    a.split.shortest_s = NAN;
    a.rec_autostop_s = -1;
    a.spec_cmap = 77;
    CHECK(settings_save(&a, path) == 0 && settings_load(&b, path) == 0);
    CHECK(b.split.shortest_s == 5 && b.rec_autostop_s == 30 && b.spec_cmap == SPEC_CMAP_TAPES);
    /* the starting presets */
    for (int p = 0; p <= CLEAN_PRESET_AUTO; p++) {
        settings_default(&a);
        a.clean.hum_hz = 60;
        settings_set_clean_preset(&a.clean, p);
        CHECK(settings_clean_preset(&a.clean) == p && a.clean.hum_hz == 60);       /* the mains stay */
    }
    settings_default(&a);
    a.clean.strength = 35;                                            /* kept by hand in Review */
    CHECK(settings_clean_preset(&a.clean) == -1);
    remove(path);
}

static int64_t note_of_tape(int64_t tape, int i)
{
    lib_note *v = NULL;
    size_t n = 0;
    int64_t id = 0;
    if (lib_notes_of_tape(A.lib, tape, &v, &n) == TC_OK && (size_t)i < n) id = v[i].id;
    lib_notes_free(v, n);
    return id;
}

/* The new settings through Preferences: each reaches what it changes. */
static void test_pref_controls(void)
{
    start_app_at(PREFS, 1440, 900, 0);
    key(SDLK_COMMA, T_KMOD_CMD);
    char t[32];

    /* General: the time past an hour, and reduce motion */
    pref_section(PS_GENERAL);
    fmt_mmss(t, sizeof t, 3723);
    CHECK(!strcmp(t, "62:03"));
    click(HIT_PREF_PICK + PC_TIME, 1);
    fmt_mmss(t, sizeof t, 3723);
    CHECK(A.set.time_fmt == SET_TIME_HMS && !strcmp(t, "1:02:03") && file_has("time_format=hms\n"));
    fmt_mmss(t, sizeof t, 1803);
    CHECK(!strcmp(t, "30:03"));                                       /* under an hour as before */
    step();
    CHECK(drawn("62 min 3 s reads 1:02:03\n"));
    click(HIT_PREF_PICK + PC_TIME, 0);
    fmt_mmss(t, sizeof t, 3723);
    CHECK(!strcmp(t, "62:03") && file_has("time_format=mmss\n"));
    click(HIT_PREF_PICK + PC_MOTION, 1);
    step();
    CHECK(A.set.reduce_motion && A.ui.calm && file_has("reduce_motion=1\n"));
    click(HIT_PREF_PICK + PC_MOTION, 0);
    click(HIT_PREF_PICK + PC_NOTIFY, 0);
    CHECK(!A.set.notify && file_has("notify=0\n"));
    click(HIT_PREF_PICK + PC_NOTIFY, 1);
    CHECK(A.set.notify && file_has("notify=1\n"));
    step();
    CHECK(!A.ui.calm);

    /* Audio: the channel, listening, the auto-stop and its silence, the low disk warning */
    pref_section(PS_AUDIO);
    click(HIT_PREF_PICK + PC_CHANNEL, REC_CH_LEFT);
    CHECK(A.set.rec_channel == REC_CH_LEFT && file_has("rec_channel=left\n"));
    click(HIT_PREF_PICK + PC_LISTEN, 2);
    CHECK(A.set.rec_speakers == 2 && file_has("rec_speakers=2\n"));
    click(HIT_PREF_PICK + PC_AUTOSTOP_S, 0);
    CHECK(A.set.rec_autostop_s == 10 && file_has("rec_autostop_s=10\n"));
    click(HIT_PREF_PICK + PC_AUTOSTOP, 0);
    CHECK(!A.set.rec_autostop && file_has("rec_autostop=0\n"));
    click(HIT_PREF_PICK + PC_AUTOSTOP, 1);
    click(HIT_PREF_PICK + PC_WAIT, 1);
    CHECK(A.set.rec_autostop && A.set.rec_wait && file_has("rec_wait=1\n"));
    click(HIT_PREF_PICK + PC_WAIT, 0);
    click(HIT_PREF_PICK + PC_DISKWARN, 3);
    CHECK(A.set.disk_warn_min == 30 && file_has("disk_warn_min=30\n"));
    click(HIT_PREF_PICK + PC_AUTOSAVE, 1);
    CHECK(A.set.rec_autosave && file_has("rec_autosave=1\n"));
    click(HIT_PREF_PICK + PC_AUTOSAVE, 0);
    CHECK(!A.set.rec_autosave && file_has("rec_autosave=0\n"));
    key(SDLK_ESCAPE, 0);
    key(SDLK_2, 0);
    step();
    CHECK(A.cur == TAB_RECORD && drawn(DOT "10 s of silence\n"));      /* Record says it as well */
    key(SDLK_1, 0);
    key(SDLK_COMMA, T_KMOD_CMD);

    /* Cleaning & split: the starting preset, the mains, the knobs (wheel, double-click) */
    pref_section(PS_CLEAN);
    click(HIT_PREF_PICK + PC_PRESET, CLEAN_PRESET_STRONG);
    CHECK(settings_clean_preset(&A.set.clean) == CLEAN_PRESET_STRONG && A.set.clean.lowcut && A.set.clean.highcut);
    CHECK(file_has("clean=1:60:1:0:1\n"));
    click(HIT_PREF_PICK + PC_PRESET, CLEAN_PRESET_AUTO);
    CHECK(A.set.clean.auto_on && file_has("clean_auto=1\n"));
    click(HIT_PREF_PICK + PC_PRESET, CLEAN_PRESET_LIGHT);
    CHECK(!A.set.clean.auto_on && settings_clean_preset(&A.set.clean) == CLEAN_PRESET_LIGHT);
    click(HIT_PREF_PICK + PC_MAINS, 2);
    CHECK(A.set.clean.hum_hz == 60 && file_has("clean=1:30:1:60:1\n"));
    click(HIT_PREF_PICK + PC_MAINS, 0);
    CHECK(A.set.clean.hum_hz == 0);
    wheel(HIT_PREF_KNOB, PK_SHORTEST, 3);
    CHECK(A.set.split.shortest_s == 8 && file_has("split_shortest=8\n"));
    {
        double p0 = A.set.split.pause_s, q0 = A.set.split.quiet_db;
        wheel(HIT_PREF_KNOB, PK_PAUSE, -2);
        CHECK(A.set.split.pause_s == p0 - 1.0);
        wheel(HIT_PREF_KNOB, PK_QUIET, 1);
        CHECK(A.set.split.quiet_db == q0 + 2);
        A.set.split.quiet_db = -30;
        step();
        wheel(HIT_PREF_KNOB, PK_QUIET, 1);
        CHECK(A.set.split.quiet_db == -28);
    }
    click_n(HIT_PREF_KNOB, PK_PAUSE, 2);
    CHECK(A.set.split.pause_s == 4.0 && file_has("split=4.00:-28.0:1:0\n"));
    click(HIT_PREF_PICK + PC_TRIM, 0);
    click(HIT_PREF_PICK + PC_ONENOTE, 1);
    CHECK(!A.set.split.trim && A.set.split.one_note && file_has("split=4.00:-28.0:0:1\n"));
    click(HIT_PREF_PICK + PC_TRIM, 1);
    click(HIT_PREF_PICK + PC_ONENOTE, 0);
    step();
    CHECK(drawn("8 s\n") && drawn("28 dB\n") && drawn("4.0 s\n"));

    /* a new side starts with them: the Shortest knob too */
    key(SDLK_ESCAPE, 0);
    int64_t tape = first_tape();
    CHECK(tape > 0);
    import_side(tape);
    CHECK(review_split_is_start(&A));
    step();
    CHECK(drawn("8 s\n"));
    wheel(VH_KNOB, KN_SHORTEST, 2);                      /* Review's own knob, kept as the start */
    CHECK(wait_for(review_idle, 5000));
    CHECK(!review_split_is_start(&A));
    click(VH_SPLIT_KEEP, 0);
    CHECK(A.set.split.shortest_s == 10 && file_has("split_shortest=10\n") && review_split_is_start(&A));
    click(VH_DISCARD, 0);
    click(VH_DISCARD, 0);
    CHECK(!A.has_pending);
    key(SDLK_1, 0);
    key(SDLK_COMMA, T_KMOD_CMD);

    /* Speech to text: threads and the unsure threshold reach the transcriber, live text and the language
     * (under the model list: scrolled to them) */
    pref_section(PS_SPEECH);
    {
        int v[8], n = prefs_thread_choices(v, 8);
        CHECK(n >= 2 && v[0] == 0 && v[1] == 1);
        CHECK(pref_find(HIT_PREF_PICK + PC_THREADS, 1) != NULL);
        click(HIT_PREF_PICK + PC_THREADS, 1);
        CHECK(A.set.tr_threads == 1 && tr_threads(A.tr) == 1 && file_has("speech_threads=1\n"));
        click(HIT_PREF_PICK + PC_THREADS, n - 1);
        CHECK(A.set.tr_threads == v[n - 1] && tr_threads(A.tr) == v[n - 1]);
        click(HIT_PREF_PICK + PC_THREADS, 0);
        CHECK(A.set.tr_threads == 0 && tr_threads(A.tr) == speech_threads() && file_has("speech_threads=0\n"));
    }
    CHECK_NEAR(tr_unsure(A.tr), 0.5, 1e-6);
    CHECK(pref_find(HIT_PREF_PICK + PC_UNSURE, 4) != NULL);
    click(HIT_PREF_PICK + PC_UNSURE, 4);
    CHECK(A.set.unsure_pct == 70 && file_has("unsure_pct=70\n"));
    CHECK_NEAR(tr_unsure(A.tr), 0.7, 1e-6);
    click(HIT_PREF_PICK + PC_UNSURE, 2);
    /* the graphics card: Auto (what it found beside it), Off reaches speech to text and the file */
    CHECK(!A.set.gpu_off && speech_gpu_get() == SPEECH_GPU_AUTO);
    CHECK(pref_find(HIT_PREF_PICK + PC_GPU, 1) != NULL);
    click(HIT_PREF_PICK + PC_GPU, 1);
    CHECK(A.set.gpu_off && speech_gpu_get() == SPEECH_GPU_OFF && file_has("speech_gpu=off\n"));
    {
        /* the speed shown is the record of the device it would run on: Off, the CPU's */
        char dev[160], key[256];
        speech_gpu_device_for("ggml-test.bin", dev, sizeof dev);
        CHECK(!strcmp(dev, "CPU"));
        settings_add_speed(&A.set, "ggml-test.bin", 60, 10);
        app_speed_key("ggml-test.bin", "Test GPU (Vulkan)", key, sizeof key);
        settings_add_speed(&A.set, key, 60, 2);
        CHECK_NEAR(app_model_speed(&A, "models/ggml-test.bin"), 6, 1e-6);
    }
    click(HIT_PREF_PICK + PC_GPU, 0);
    CHECK(!A.set.gpu_off && speech_gpu_get() == SPEECH_GPU_AUTO && file_has("speech_gpu=auto\n"));
    click(HIT_PREF_PICK + PC_GPU, 1);                     /* kept over the restart below */
    CHECK(pref_find(HIT_PREF_PICK + PC_LIVE, 0) != NULL);
    click(HIT_PREF_PICK + PC_LIVE, 0);
    CHECK(!A.set.live_text && file_has("live_text=0\n"));
    click(HIT_PREF_PICK + PC_LIVE, 1);
    CHECK(pref_find(HIT_PREF_PICK + PC_AFTER, 0) != NULL);
    click(HIT_PREF_PICK + PC_AFTER, 0);
    CHECK(!A.set.tr_after_save && file_has("transcribe_after_save=0\n"));
    click(HIT_PREF_PICK + PC_AFTER, 1);
    CHECK(pref_find(HIT_PREF_DD, PD_LANG) != NULL);
    click(HIT_PREF_DD, PD_LANG);                         /* the language list, the same as everywhere */
    CHECK(A.ui.menu.open && A.ui.menu.id == MENU_LANG);
    A.ui.menu.hover = 0;
    for (int k = 0; k < 1; k++) key(SDLK_DOWN, 0);
    key(SDLK_RETURN, 0);
    CHECK(!strcmp(A.set.language, "ru") && file_has("language=ru\n") && A.dialog == DLG_PREFS);
    app_set_language(&A, "auto");

    /* Display: the spectrogram's colours and range, the views */
    pref_section(PS_DISPLAY);
    click(HIT_PREF_PICK + PC_CMAP, SPEC_CMAP_GREY);
    CHECK(A.set.spec_cmap == SPEC_CMAP_GREY && file_has("spec_colours=grey\n"));
    click(HIT_PREF_PICK + PC_RANGE, 0);
    CHECK(A.set.spec_range_db == 60 && file_has("spec_range=60\n"));
    click(HIT_PREF_PICK + PC_VIEW_REVIEW, SET_VIEW_WAVE);
    click(HIT_PREF_PICK + PC_VIEW_LIBRARY, SET_VIEW_SPECTRUM);
    CHECK(A.set.view_review == SET_VIEW_WAVE && A.set.view_library == SET_VIEW_SPECTRUM &&
          file_has("view_review=wave\n") && file_has("view_library=spectrum\n"));

    /* Safety: ask before deleting, off */
    pref_section(PS_SAFETY);
    click(HIT_PREF_PICK + PC_ASK_DELETE, 0);
    CHECK(!A.set.ask_delete && file_has("ask_delete=0\n"));

    /* Export: the format and its setting, the texts, the folder (headless: no dialog) and the name pattern typed */
    pref_section(PS_EXPORT);
    {
        int mp3 = -1;
        for (int i = 0; i < store_count(); i++)
            if (store_codec_at(i)->format == AF_MP3) mp3 = i;
        click(HIT_PREF_PICK + PC_EXPORT_FORMAT, mp3);
        CHECK(A.set.export_format == AF_MP3 && file_has("export_format=mp3\n"));
        click(HIT_PREF_PICK + PC_EXPORT_VALUE, 3);
        CHECK(A.set.export_value[AF_MP3] == 192 && file_has("export_mp3_kbps=192\n") && A.set.save_value[AF_MP3] == 128);
        click(HIT_PREF_PICK + PC_EXPORT_FORMAT, 0);
    }
    click(HIT_PREF_PICK + PC_EXPORT_TEXT, 1);
    click(HIT_PREF_PICK + PC_EXPORT_TEXT, 2);
    click(HIT_PREF_PICK + PC_EXPORT_TEXT, 0);
    CHECK(A.set.export_srt && A.set.export_vtt && !A.set.export_txt && file_has("export_srt=1\n") && file_has("export_txt=0\n"));
    click(HIT_PREF_PICK + PC_EXPORT_TEXT, 0);
    step();
    CHECK(drawn("02 - Second_ draft.wav\n") && drawn("02 - Second_ draft.txt   02 - Second_ draft.srt   02 - Second_ draft.vtt\n"));
    click(HIT_PREF_ACT, PA_EXPORT_DIR);                     /* headless: no dialog */
    CHECK(app_set_export_dir(&A, ROOT "/exports") == 0 && file_has("export_dir=" ROOT "/exports\n"));
    step();
    click(HIT_PREF_PICK + PC_EXPORT_ASK, 0);
    CHECK(!A.set.export_ask && file_has("export_ask=0\n"));
    /* one document: its format, the name a tape's gets; the proposed titles in names */
    click(HIT_PREF_PICK + PC_EXPORT_DOC, TEXTOUT_DOC_MD);
    step();
    CHECK(A.set.export_doc == TEXTOUT_DOC_MD && file_has("export_doc=md\n") && drawn("a tape: Tape 01.md\n"));
    click(HIT_PREF_PICK + PC_EXPORT_DOC, TEXTOUT_DOC_TXT);
    CHECK(A.set.export_doc == TEXTOUT_DOC_TXT && file_has("export_doc=txt\n"));
    click(HIT_PREF_PICK + PC_EXPORT_PROPOSED, 1);
    CHECK(A.set.export_proposed && file_has("export_proposed=1\n"));
    click(HIT_PREF_PICK + PC_EXPORT_PROPOSED, 0);
    CHECK(!A.set.export_proposed && file_has("export_proposed=0\n"));
    click(HIT_PREF_ACT, PA_NAME_FIELD);
    CHECK(prefs_editing(&A) && A.text_input);
    for (int k = 0; k < 7; k++) key(SDLK_BACKSPACE, 0);     /* "{n} - {title}" without "{title}" */
    {
        SDL_Event e;
        SDL_zero(e);
        e.type = SDL_EVENT_TEXT_INPUT;
        e.text.text = "{side}{title}";
        push(&e);
    }
    CHECK(!strcmp(A.set.export_name, "{n} - {side}{title}") && file_has("export_name={n} - {side}{title}\n"));
    {
        SDL_Event e;                                        /* keys are for the text: 2 is no view switch */
        SDL_zero(e);
        e.type = SDL_EVENT_TEXT_INPUT;
        e.text.text = "2";
        key(SDLK_2, 0);
        push(&e);
    }
    CHECK(A.cur == TAB_LIBRARY && !strcmp(A.set.export_name, "{n} - {side}{title}2"));
    key(SDLK_BACKSPACE, 0);
    key(SDLK_RETURN, 0);
    CHECK(!prefs_editing(&A) && !A.text_input && A.dialog == DLG_PREFS);
    step();
    {
        char pv[200];
        prefs_name_preview(&A, pv, sizeof pv);
        CHECK(drawn(pv) && strstr(pv, "02 - A"));
    }
    click(HIT_PREF_ACT, PA_NAME_FIELD);                     /* everything typed away: the one from before stays */
    for (int k = 0; k < 40; k++) key(SDLK_BACKSPACE, 0);
    CHECK(A.set.export_name[0]);
    key(SDLK_RETURN, 0);
    CHECK(!prefs_editing(&A) && A.dialog == DLG_PREFS && !strcmp(A.set.export_name, "{n} - {side}{title}") &&
          file_has("export_name={n} - {side}{title}\n"));
    click(HIT_PREF_ACT, PA_NAME_FIELD);                     /* Esc puts back what was there before typing */
    {
        SDL_Event e;
        SDL_zero(e);
        e.type = SDL_EVENT_TEXT_INPUT;
        e.text.text = "X2?s";
        push(&e);
    }
    CHECK(!strcmp(A.set.export_name, "{n} - {side}{title}X2?s"));
    key(SDLK_Q, T_KMOD_CMD);                             /* Ctrl+Q is not for the text: it asks to quit */
    CHECK(A.quit && !strstr(A.set.export_name, "q") && !strstr(A.set.export_name, "Q"));
    A.quit = 0;
    step();                                                 /* what the quitting step left in the queue */
    key(SDLK_ESCAPE, 0);
    CHECK(!prefs_editing(&A) && A.dialog == DLG_PREFS && !strcmp(A.set.export_name, "{n} - {side}{title}") &&
          file_has("export_name={n} - {side}{title}\n"));
    /* Ctrl +, Ctrl - and Ctrl 0 work with Preferences open, and with Help open; F1 opens Help while typing */
    key(SDLK_EQUALS, T_KMOD_CMD);
    CHECK(A.dialog == DLG_PREFS && A.set.size == 1 && A.scale == 1.15f);
    key(SDLK_0, T_KMOD_CMD);
    CHECK(A.dialog == DLG_PREFS && A.set.size == 0 && A.scale == 1);
    click(HIT_PREF_ACT, PA_NAME_FIELD);
    CHECK(prefs_editing(&A));
    key(SDLK_F1, 0);
    CHECK(A.dialog == DLG_HELP && !prefs_editing(&A) && !strcmp(A.set.export_name, "{n} - {side}{title}"));
    key(SDLK_KP_PLUS, T_KMOD_CMD);
    CHECK(A.dialog == DLG_HELP && A.set.size == 1);
    key(SDLK_MINUS, T_KMOD_CMD);
    CHECK(A.dialog == DLG_HELP && A.set.size == 0);
    key(SDLK_COMMA, T_KMOD_CMD);
    CHECK(A.dialog == DLG_PREFS);
    /* the greyed "Go straight there" (no export folder) is refused, and leaves Ask each time */
    click(HIT_PREF_ACT, PA_EXPORT_DIR_CLEAR);
    step();
    click(HIT_PREF_PICK + PC_EXPORT_ASK, 1);
    click(HIT_PREF_PICK + PC_EXPORT_ASK, 0);
    CHECK(A.set.export_ask && file_has("export_ask=1\n"));
    CHECK(app_set_export_dir(&A, ROOT "/exports") == 0);
    step();
    click(HIT_PREF_ACT, PA_NAME_DEFAULT);
    CHECK(!strcmp(A.set.export_name, "{n} - {title}") && file_has("export_name={n} - {title}\n"));
    click(HIT_PREF_ACT, PA_EXPORT_DIR_CLEAR);
    CHECK(!A.set.export_dir[0] && file_has("export_dir=\n"));

    /* Dock: the limits of a copy, connecting by itself (headless: never a port opened) */
    pref_section(PS_DOCK);
    CHECK(wait_for(not_busy, 5000) && A.pref_ports_state == 2);   /* listed by name in a job */
    click(HIT_PREF_PICK + PC_DOCK_HEAR, 0);
    click(HIT_PREF_PICK + PC_DOCK_MARGIN, 3);
    click(HIT_PREF_PICK + PC_DOCK_MARGIN_MIN, 3);
    CHECK(A.set.dock_hear_s == 30 && A.set.dock_margin_pct == 20 && A.set.dock_margin_min_s == 300 &&
          file_has("dock_hear_s=30\n") && file_has("dock_margin_pct=20\n") && file_has("dock_margin_min_s=300\n"));
    step();
    CHECK(drawn("a 30 min side stops by 36:00 at the latest, a 15 min one by 20:00\n"));
    click(HIT_PREF_PICK + PC_DOCK_AUTO, 0);
    CHECK(!A.set.dock_auto && A.dock_waiting && file_has("dock_auto=0\n"));
    step();
    CHECK(drawn("not looking: Connect automatically is off\n"));
    click(HIT_PREF_ACT, PA_DOCK_CONNECT);                   /* Connect now: it looks (headless: says where) */
    CHECK(!A.dock_waiting && A.dock_asked && A.dock != NULL);
    click(HIT_PREF_PICK + PC_DOCK_AUTO, 1);
    CHECK(A.set.dock_auto && !A.dock_waiting);
    click(HIT_PREF_DD, PD_PORT);
    CHECK(A.ui.menu.open && A.ui.menu.id == MENU_PREF_PORT && A.ui.menu.n == 1 + A.pref_n_ports);
    key(SDLK_ESCAPE, 0);
    CHECK(!A.ui.menu.open && A.dialog == DLG_PREFS);

    /* Library: storage, a backup made by its key (a job), its folder kept to Keep, the check */
    pref_section(PS_LIBRARY);
    CHECK(wait_for(not_busy, 10000) && A.care.have_use && A.care.use.db_bytes > 0);
    click(HIT_PREF_PICK + PC_BACKUP_KEEP, 0);
    CHECK(A.set.backup_keep == 3 && file_has("backup_keep=3\n"));
    click(HIT_PREF_ACT, PA_BACKUP);
    CHECK(A.care.busy == CARE_BACKUP || A.care.last == CARE_BACKUP);
    CHECK(wait_for(not_busy, 20000) && A.care.busy == CARE_NONE && A.care.msg_k == K_GREEN && A.care.use.backups == 1);
    CHECK(strstr(A.care.msg, "backup made: tapes-") != NULL);
    step();
    CHECK(drawn("backup made: tapes-"));
    click(HIT_PREF_ACT, PA_CHECK);
    CHECK(wait_for(not_busy, 20000) && A.care.have_rep && A.care.rep.db_ok && !A.care.rep.missing_originals);
    step();
    CHECK(drawn("database: ok\n"));
    click(HIT_PREF_PICK + PC_BACKUP_AUTO, SET_BACKUP_DAILY);
    CHECK(A.set.backup_auto == SET_BACKUP_DAILY && file_has("backup_auto=daily\n"));
    step();                                                 /* a backup from a moment ago: none due */
    CHECK(wait_for(not_busy, 5000) && A.care.use.backups == 1);
    click(HIT_PREF_PICK + PC_BACKUP_AUTO, SET_BACKUP_QUIT);
    /* the originals: Review's Format and its full-quality copy, the same settings */
    {
        int mp3 = -1;
        for (int i = 0; i < store_count(); i++)
            if (store_codec_at(i)->format == AF_MP3) mp3 = i;
        CHECK(pref_find(HIT_PREF_PICK + PC_SAVE_FORMAT, mp3) != NULL);
        click(HIT_PREF_PICK + PC_SAVE_FORMAT, mp3);
        CHECK(A.set.save_format == AF_MP3 && file_has("save_format=mp3\n"));
        CHECK(pref_find(HIT_PREF_PICK + PC_SAVE_KEEP, 0) != NULL);
        click(HIT_PREF_PICK + PC_SAVE_KEEP, 0);
        CHECK(!A.set.save_keep_full && file_has("save_keep_full=0\n"));
        click(HIT_PREF_PICK + PC_SAVE_VALUE, 0);
        CHECK(A.set.save_value[AF_MP3] == 64 && file_has("save_mp3_kbps=64\n") && A.set.export_value[AF_MP3] == 192);
        click(HIT_PREF_PICK + PC_SAVE_KEEP, 1);
        click(HIT_PREF_PICK + PC_SAVE_VALUE, 2);
        CHECK(pref_find(HIT_PREF_PICK + PC_SAVE_FORMAT, 0) != NULL);
        click(HIT_PREF_PICK + PC_SAVE_FORMAT, 0);
        CHECK(A.set.save_format == AF_WAV && A.set.save_keep_full);
        A.dlg_scroll = 0;
    }

    /* About and Keyboard: what they show */
    pref_section(PS_ABOUT);
    CHECK(drawn("Everything runs on this computer. Nothing is sent anywhere: no account, no cloud. Recordings, "));
    CHECK(drawn("This copy of Tapes was built from its source"));          /* no update for it, but the page */
    CHECK(drawn("Settings file\n") && drawn("Speech models\n"));
    pref_section(PS_KEYS);
    CHECK(drawn("Every view") && drawn("cut at the line (the \\ key)\n") && !drawn("Cable from EAR"));

    /* Tab goes round the sections */
    key(SDLK_TAB, 0);
    CHECK(A.pref_section == PS_ABOUT);
    key(SDLK_TAB, 0);
    CHECK(A.pref_section == PS_GENERAL);
    key(SDLK_TAB, SDL_KMOD_LSHIFT);
    CHECK(A.pref_section == PS_ABOUT);

    /* kept over a restart, and Reset all settings brings back the defaults */
    key(SDLK_ESCAPE, 0);
    app_shutdown(&A);
    start_app_at(PREFS, 1440, 900, 0);
    CHECK(A.set.rec_autostop_s == 10 && A.set.disk_warn_min == 30 && A.set.split.shortest_s == 10 &&
          A.set.spec_cmap == SPEC_CMAP_GREY && A.set.spec_range_db == 60 && !A.set.ask_delete &&
          tr_threads(A.tr) == speech_threads() && A.set.gpu_off && speech_gpu_get() == SPEECH_GPU_OFF);
    key(SDLK_COMMA, T_KMOD_CMD);
    pref_section(PS_SAFETY);
    click(HIT_PREF_RESET, 1);
    click(HIT_PREF_RESET, 1);
    {
        settings d;
        settings_default(&d);
        CHECK(A.set.rec_autostop_s == d.rec_autostop_s && A.set.disk_warn_min == d.disk_warn_min &&
              A.set.split.shortest_s == d.split.shortest_s && A.set.spec_cmap == d.spec_cmap && A.set.ask_delete &&
              A.set.unsure_pct == 50 && A.set.rec_channel == REC_CH_AUTO && !A.set.gpu_off &&
              speech_gpu_get() == SPEECH_GPU_AUTO);
        CHECK_NEAR(tr_unsure(A.tr), 0.5, 1e-6);
    }
    (void)note_of_tape;
    /* "on quit": a backup as it closes, the old ones beyond Keep gone */
    pref_section(PS_LIBRARY);
    click(HIT_PREF_PICK + PC_BACKUP_AUTO, SET_BACKUP_QUIT);
    {
        libcare_usage u0;
        libcare_usage_of(ROOT, &u0);
        app_shutdown(&A);
        libcare_usage u1;
        libcare_usage_of(ROOT, &u1);
        CHECK(u1.backups == u0.backups + 1 || u1.backups == 3);
    }
    start_app_at(PREFS, 1440, 900, 0);
    A.set.backup_auto = SET_BACKUP_OFF;
    app_save_settings(&A);
    app_shutdown(&A);
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);                  /* every line out, even before a crash */
    if (testdir_enter("test_settings") != 0) return 1;
    test_clean_more();
    test_clean_auto();
    test_pref_settings_file();
    test_not_numbers();
    test_layout_settings();
    SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy");
    SDL_SetHint(SDL_HINT_AUDIO_DRIVER, "dummy");
    cleanup();
    SDL_CreateDirectory(ROOT);

    /* first start: Tape deck, normal size, Library */
    start_app();
    CHECK(A.n_screens == TAB_COUNT && A.n_screens == 4 && A.cur == TAB_LIBRARY);
    CHECK(A.set.style == STYLE_DECK && A.ui.t->id == STYLE_DECK && A.set.size == 0 && A.scale == 1);
    CHECK(drawn("Library\n") && drawn("Record\n") && drawn("Review\n") && drawn("Dock\n"));

    /* ---- Preferences ---- */
    key(SDLK_COMMA, T_KMOD_CMD);
    CHECK(A.dialog == DLG_PREFS);
    step();
    CHECK(drawn("Preferences") && drawn("Dark studio") && drawn("Light desk") && drawn("Tape deck") &&
          drawn("Classic editor") && drawn("Pearlcorder L400") && drawn("Normal") && drawn("Bigger"));
    click(HIT_PREF_STYLE, STYLE_L400);                  /* applies at once, stays open */
    CHECK(A.dialog == DLG_PREFS && A.set.style == STYLE_L400 && A.ui.t->id == STYLE_L400);
    CHECK(file_has("style=l400\n"));
    key(SDLK_DOWN, 0);                                  /* the keys walk the styles, round */
    CHECK(A.set.style == STYLE_STUDIO && A.ui.t->id == STYLE_STUDIO);
    key(SDLK_UP, 0);
    key(SDLK_UP, 0);
    CHECK(A.set.style == STYLE_CLASSIC);
    click(HIT_PREF_SIZE, 1);
    CHECK(A.set.size == 1 && A.scale == 1.15f && file_has("size=1\n"));
    click(HIT_PREF_SIZE, 0);
    CHECK(A.set.size == 0 && A.scale == 1);
    key(SDLK_1, 0);                                     /* keys wait meanwhile */
    CHECK(A.dialog == DLG_PREFS && A.cur == TAB_LIBRARY);
    key(SDLK_ESCAPE, 0);
    CHECK(A.dialog == DLG_NONE);
    click(HIT_GEAR, 0);                                 /* the gear opens it too */
    CHECK(A.dialog == DLG_PREFS);
    click_at(4, A.lh - 4, 1);                           /* a click outside closes it */
    CHECK(A.dialog == DLG_NONE && A.cur == TAB_LIBRARY);
    click(HIT_GEAR, 0);
    click(HIT_PREF_STYLE, STYLE_LIGHT);
    click(HIT_DIALOG_CLOSE, 0);
    CHECK(A.dialog == DLG_NONE && A.set.style == STYLE_LIGHT && file_has("style=light\n"));

    /* ---- Help per view; a tooltip on the transport ---- */
    key(SDLK_QUESTION, 0);
    step();
    CHECK(A.dialog == DLG_HELP && drawn("Help \xC2\xB7 Library"));
    key(SDLK_2, 0);
    CHECK(A.dialog == DLG_HELP && A.cur == TAB_LIBRARY);
    key(SDLK_ESCAPE, 0);
    CHECK(A.dialog == DLG_NONE);
    key(SDLK_2, 0);
    CHECK(A.cur == TAB_RECORD);
    key(SDLK_F1, 0);
    step();
    CHECK(A.dialog == DLG_HELP && drawn("Help \xC2\xB7 Record"));
    click(HIT_DIALOG_CLOSE, 0);
    CHECK(A.dialog == DLG_NONE);
    step();
    float tx, ty;
    if (centre(HIT_TP, TP_REC, &tx, &ty)) {
        mouse(SDL_EVENT_MOUSE_MOTION, tx, ty, 0);
        CHECK(!tip_shown());
        CHECK(wait_for(tip_shown, 3000));
        mouse(SDL_EVENT_MOUSE_MOTION, 4, A.lh - 40, 0);
    }

    /* ---- Record: options and live text, kept at once ---- */
    int wait0 = A.set.rec_wait, live0 = A.set.live_text;
    CHECK(live0 == 1);
    click(RH_OPTION, RO_WAIT);
    CHECK(A.set.rec_wait == !wait0);
    /* Listen: off, while recording (the start), always */
    CHECK(A.set.rec_speakers == 1);
    CHECK(click(RH_LISTEN, 2) && A.set.rec_speakers == 2 && file_has("rec_speakers=2\n"));
    CHECK(click(RH_LISTEN, 0) && A.set.rec_speakers == 0 && file_has("rec_speakers=0\n"));
    CHECK(click(RH_LISTEN, 1) && A.set.rec_speakers == 1);
    click(RH_LIVE, 0);
    CHECK(A.set.live_text == 0 && file_has("live_text=0\n"));
    click(RH_LIVE, 0);
    click(RH_LIVE, 0);
    CHECK(A.set.live_text == 0);

    /* the Record from drop-down: Esc, a click outside, a choice */
    click(RH_DD_INPUT, 0);
    CHECK(A.ui.menu.open && A.ui.menu.id == MENU_INPUT && A.ui.menu.n >= 1);
    key(SDLK_ESCAPE, 0);
    CHECK(!A.ui.menu.open && A.cur == TAB_RECORD);
    click(RH_DD_INPUT, 0);
    CHECK(A.ui.menu.open);
    click(RH_DD_INPUT, 0);                              /* its button again closes it */
    CHECK(!A.ui.menu.open);
    click(RH_DD_INPUT, 0);
    click_at(A.lw / 2, 60, 1);                          /* outside: closes, nothing else */
    CHECK(!A.ui.menu.open && A.cur == TAB_RECORD);
    printf("sound inputs listed: %d\n", A.n_inputs);
    if (A.n_inputs > 0) {
        click(RH_DD_INPUT, 0);
        step();
        const ui_menu *m = &A.ui.menu;
        click_at(m->x + m->w / 2, m->y + 4 + 12, 1);   /* the first row */
        CHECK(!A.ui.menu.open && !strcmp(A.set.input, A.inputs[0].name) && A.input_sel == 0);
    }
    /* Channel beside it (the virtual input is not known to be mono): Auto by
     * default; a choice is kept at once and applies to the recorder */
    step();
    CHECK(A.set.rec_channel == REC_CH_AUTO && drawn("Channel\n") && drawn("Auto\n"));
    click(RH_DD_CHANNEL, 0);
    CHECK(A.ui.menu.open && A.ui.menu.id == MENU_CHANNEL && A.ui.menu.n == REC_CH_COUNT);
    CHECK(A.ui.menu.n == REC_CH_COUNT && !strcmp(A.ui.menu.item[0].name, "Auto") &&
          !strcmp(A.ui.menu.item[1].name, "Left") && !strcmp(A.ui.menu.item[2].name, "Right") &&
          !strcmp(A.ui.menu.item[3].name, "Both") && A.ui.menu.sel == REC_CH_AUTO);
    click(RH_DD_CHANNEL, 0);                            /* its button again closes it */
    CHECK(!A.ui.menu.open);
    click(RH_DD_CHANNEL, 0);
    step();
    {
        const ui_menu *m = &A.ui.menu;
        click_at(m->x + m->w / 2, m->y + 4 + 2 * 24 + 12, 1);   /* the third row: Right */
    }
    CHECK(!A.ui.menu.open && A.set.rec_channel == REC_CH_RIGHT && file_has("rec_channel=right\n"));
    {
        rec_status rs;
        recorder_status(A.rec, &rs);
        CHECK(rs.channel == REC_CH_RIGHT);
    }
    step();
    CHECK(drawn("Right\n"));

    /* the live text language is the same setting as everywhere */
    click(RH_DD_LANG, 0);
    CHECK(A.ui.menu.open && A.ui.menu.id == MENU_LANG);
    step();
    {
        const ui_menu *m = &A.ui.menu;
        click_at(m->x + m->w / 2, m->y + 4 + 24 + 12, 1);   /* the second row: Russian */
    }
    CHECK(!A.ui.menu.open && !strcmp(A.set.language, "ru"));

    /* ---- Review: knobs and starting values ---- */
    int64_t tape = 0;
    CHECK(lib_tape_create(A.lib, "Tape 01", "MC-60", &tape) == TC_OK);
    app_library_changed(&A);
    import_side(tape);
    CHECK(review_split_is_start(&A) && review_clean_is_start(&A));
    CHECK(drawn_n("Starting values \xE2\x9C\x93") == 2 && !drawn("Keep as starting values"));
    CHECK(drawn("4.0 s\n") && drawn(MINUS "30 dB\n") && drawn("30 %\n"));

    /* Quiet below dragged 32 px to the right: -20 dB */
    drag(VH_KNOB, KN_QUIET, 32, 0);
    CHECK(wait_for(review_idle, 5000) && !A.ui.drag);
    step();
    CHECK(!review_split_is_start(&A) && drawn(MINUS "20 dB\n"));
    CHECK(drawn_n("Starting values \xE2\x9C\x93") == 1 && drawn("Keep as starting values"));
    /* Pause length two notches up the wheel: 5.0 s */
    wheel(VH_KNOB, KN_PAUSE, 2);
    CHECK(wait_for(review_idle, 5000));
    step();
    CHECK(drawn("5.0 s\n"));
    click(VH_SPLIT_KEEP, 0);
    CHECK(review_split_is_start(&A) && A.set.split.pause_s == 5.0 && A.set.split.quiet_db == -20);
    CHECK(file_has("split=5.00:-20.0:1:0\n"));
    step();
    CHECK(drawn_n("Starting values \xE2\x9C\x93") == 2);
    /* dragged upwards 16 px: 6.0 s; a double click goes back to the kept 5.0 s */
    drag(VH_KNOB, KN_PAUSE, 0, -16);
    CHECK(wait_for(review_idle, 5000));
    step();
    CHECK(drawn("6.0 s\n") && !review_split_is_start(&A));
    click_n(VH_KNOB, KN_PAUSE, 2);
    CHECK(wait_for(review_idle, 5000) && review_split_is_start(&A));
    step();
    CHECK(drawn("5.0 s\n"));

    /* Strength one notch up: 35 %, kept */
    wheel(VH_KNOB, KN_STRENGTH, 1);
    step();
    CHECK(drawn("35 %\n") && !review_clean_is_start(&A) && review_split_is_start(&A));
    click(VH_CLEAN_KEEP, 0);
    CHECK(review_clean_is_start(&A) && A.set.clean.strength == 35 && file_has("clean=1:35:"));
    wheel(VH_KNOB, KN_STRENGTH, -3);
    step();
    CHECK(drawn("20 %\n"));
    click_n(VH_KNOB, KN_STRENGTH, 2);
    step();
    CHECK(drawn("35 %\n") && review_clean_is_start(&A));

    /* Off | Light | Strong set every tool at once; a knob by hand is Custom */
    click(VH_PRESET, CLEAN_PRESET_STRONG);
    step();
    {
        const clean_settings *c = review_clean(&A);
        CHECK(review_clean_preset(&A) == CLEAN_PRESET_STRONG && c->hiss_on && c->hiss_strength == 60 && c->lowcut_on &&
              c->highcut_on && c->click_on && c->level_on && !c->gate_on && !c->clarity_on);
        CHECK(drawn("Custom\n"));             /* the fourth cell is always there; it is lit only for hand-set knobs */
    }
    click(VH_PRESET, CLEAN_PRESET_LIGHT);
    step();
    CHECK(review_clean_preset(&A) == CLEAN_PRESET_LIGHT && review_clean(&A)->hiss_strength == 30 &&
          !review_clean(&A)->lowcut_on && !review_clean(&A)->click_on);
    wheel(VH_KNOB, KN_STRENGTH, 1);
    step();
    CHECK(review_clean_preset(&A) < 0 && drawn("Custom\n"));
    click(VH_PRESET, CLEAN_PRESET_OFF);
    step();
    CHECK(review_clean_preset(&A) == CLEAN_PRESET_OFF && !review_clean(&A)->hiss_on && !review_clean(&A)->level_on);
    /* a kept preset stays a preset: each side's own hum is looked for, not one frequency */
    click(VH_PRESET, CLEAN_PRESET_STRONG);
    click(VH_CLEAN_KEEP, 0);
    CHECK(review_clean_is_start(&A) && A.set.clean.strength == 60 && A.set.clean.hum && A.set.clean.hum_hz == 0 &&
          A.set.clean.lowcut && A.set.clean.highcut && A.set.clean.click);
    CHECK(!A.set.clean.auto_on && file_has("clean_auto=0\n"));
    /* Auto kept: the file says so; each side is measured for it */
    click(VH_PRESET, CLEAN_PRESET_AUTO);
    step();
    CHECK(review_clean_preset(&A) == CLEAN_PRESET_AUTO && review_auto_meas(&A) && drawn("Auto\n"));
    click(VH_CLEAN_KEEP, 0);
    CHECK(review_clean_is_start(&A) && A.set.clean.auto_on && A.set.clean.hum_hz == 0 && file_has("clean_auto=1\n"));
    click(VH_PRESET, CLEAN_PRESET_LIGHT);                /* back to the 35 % the later checks expect */
    wheel(VH_KNOB, KN_STRENGTH, 1);
    click(VH_CLEAN_KEEP, 0);
    CHECK(review_clean_is_start(&A) && A.set.clean.strength == 35 && !A.set.clean.lowcut && !A.set.clean.click);
    CHECK(!A.set.clean.auto_on && file_has("clean_auto=0\n"));
    /* the Fewer / More notes slider sets the pause and quiet level together; a knob by hand leaves it */
    CHECK(review_split_scale(&A) < 0);                   /* 5.0 s, -20 dB: set by hand */
    click(VH_SCALE, 0);                                  /* its hit box spans the track: the middle */
    CHECK(wait_for(review_idle, 5000));
    {
        double ps, q;
        int pos = review_split_scale(&A);
        CHECK(pos >= 0 && pos <= SPLIT_SCALE_MAX);
        split_scale(pos, &ps, &q);
        CHECK(ps >= 0.8 && ps <= 10 && q >= 18 && q <= 38);
    }
    click_n(VH_SCALE, 0, 2);                             /* a double click: the usual position */
    CHECK(wait_for(review_idle, 5000) && review_split_scale(&A) == SPLIT_SCALE_DEFAULT);
    click(VH_SPLIT_KEEP, 0);
    CHECK(A.set.split.pause_s == 4.0 && A.set.split.quiet_db == -30);
    step();
    CHECK(has_hit(VH_KNOB, KN_PAUSE) && has_hit(VH_KNOB, KN_STRENGTH));       /* the knobs are always there */
    wheel(VH_KNOB, KN_PAUSE, 2);                         /* 5.0 s again, as the checks below expect */
    CHECK(wait_for(review_idle, 5000));
    drag(VH_KNOB, KN_QUIET, 32, 0);
    CHECK(wait_for(review_idle, 5000) && !A.ui.drag);
    click(VH_SPLIT_KEEP, 0);
    CHECK(A.set.split.pause_s == 5.0 && A.set.split.quiet_db == -20);

    /* the bottom bar's one Save options button opens a panel upwards, with Language
     * in it; a choice there is kept and leaves it open */
    click(VH_DD_SAVE, 0);
    step();
    CHECK(A.ui.menu.open && A.ui.menu.id == MENU_SAVE && A.ui.menu.panel && A.ui.menu.up);
    CHECK(A.ui.menu.y + A.ui.menu.h <= A.ui.menu.ay + 1);
    {
        const ui_menu *m = &A.ui.menu;
        const ui_menu_row *lg = NULL, *tg = NULL;
        for (int i = 0; i < m->nrows; i++) {
            if (m->row[i].kind == UI_ROW_SEG && m->row[i].ord == 1) lg = &m->row[i];      /* Language */
            if (m->row[i].kind == UI_ROW_TOGGLE && m->row[i].ord == 1) tg = &m->row[i];   /* speech to text */
        }
        CHECK(lg && !strcmp(lg->label, "Language") && tg && !strncmp(tg->label, "Speech to text after saving", 27));
        if (lg) click_at(lg->cell_x[0] + lg->cell_w[0] / 2, lg->y + lg->h / 2, 1);       /* Auto */
        CHECK(A.ui.menu.open && !strcmp(A.set.language, "auto"));
        /* Speech to text after saving is a switch, kept */
        CHECK(A.set.tr_after_save == 1);
        if (tg) click_at(tg->x + tg->w / 2, tg->y + tg->h / 2, 1);
        CHECK(A.ui.menu.open && A.set.tr_after_save == 0 && file_has("transcribe_after_save=0\n"));
    }
    key(SDLK_ESCAPE, 0);
    CHECK(!A.ui.menu.open);

    /* the library folder cannot move while a side waits */
    CHECK(app_set_library(&A, ROOT2) != 0 && !strcmp(A.root, ROOT));
    click(VH_DISCARD, 0);
    click(VH_DISCARD, 0);
    CHECK(!A.has_pending);

    /* ---- restart: the same settings; a new side starts with the kept values ---- */
    app_shutdown(&A);
    start_app();
    CHECK(A.set.style == STYLE_LIGHT && A.ui.t->id == STYLE_LIGHT && A.set.size == 0);
    CHECK(A.set.rec_wait == !wait0 && A.set.live_text == 0 && A.set.tr_after_save == 0);
    CHECK(A.set.rec_channel == REC_CH_RIGHT);
    {
        rec_status rs;
        recorder_status(A.rec, &rs);
        CHECK(rs.channel == REC_CH_RIGHT);             /* the recorder starts with it */
    }
    CHECK(!strcmp(A.set.language, "auto"));
    CHECK(A.set.split.pause_s == 5.0 && A.set.split.quiet_db == -20 && A.set.split.trim == 1);
    CHECK(A.set.clean.hiss == 1 && A.set.clean.strength == 35);
    import_side(tape);
    CHECK(review_split_is_start(&A) && review_clean_is_start(&A));
    CHECK(drawn("5.0 s\n") && drawn(MINUS "20 dB\n") && drawn("35 %\n"));
    CHECK(drawn_n("Starting values \xE2\x9C\x93") == 2);
    click(VH_DISCARD, 0);
    click(VH_DISCARD, 0);
    CHECK(!A.has_pending);
    key(SDLK_2, 0);
    step();
    CHECK(has_hit(RH_LIVE, 0) && A.set.live_text == 0);

    /* the library folder: another one is opened (created) and remembered */
    {   /* not while the side just discarded is still being measured in the background */
        const char *why;
        Uint64 end = SDL_GetTicks() + 60000;
        while ((why = app_library_locked(&A)) != NULL && SDL_GetTicks() < end) app_step(&A, 10);
        if (why) printf("the library folder is locked: %s\n", why);
    }
    CHECK(app_set_library(&A, ROOT2) == 0 && !strcmp(A.root, ROOT2) && !strcmp(A.set.root, ROOT2));
    CHECK(!strcmp(A.model_dirs[0], ROOT2 "/models"));
    app_shutdown(&A);
    CHECK(file_has("root=" ROOT2 "\n"));
    settings st;
    CHECK(settings_load(&st, SETTINGS) == 0 && st.style == STYLE_LIGHT && st.split.pause_s == 5.0 &&
          st.clean.strength == 35 && st.live_text == 0 && st.rec_channel == REC_CH_RIGHT);

    /* the old default pause of 2 s cut notes in continuous speech: a file that kept it takes the new
     * default, one that was set to something else keeps it */
    {
        static const char *const f[] = { "split=2.00:-30.0:1:0\n", "split=2.50:-30.0:1:0\n", "split=2.00:-25.0:1:0\n" };
        static const double want[] = { 4.0, 2.5, 2.0 };
        for (int i = 0; i < 3; i++) {
            char txt[80];
            snprintf(txt, sizeof txt, "# tapes settings\n%s", f[i]);
            CHECK(SDL_SaveFile(SETTINGS, txt, strlen(txt)));
            settings m;
            CHECK(settings_load(&m, SETTINGS) == 0 && m.split.pause_s == want[i]);
        }
        /* but a pause of 2 s chosen in this version (the file has a version) stays 2 s */
        settings m;
        settings_default(&m);
        m.split.pause_s = 2.0;
        m.split.quiet_db = -30;
        CHECK(settings_save(&m, SETTINGS) == 0 && file_has("split=2.00:-30.0:"));
        settings back;
        CHECK(settings_load(&back, SETTINGS) == 0 && back.split.pause_s == 2.0 && back.split.quiet_db == -30);
        CHECK(settings_save(&back, SETTINGS) == 0 && settings_load(&back, SETTINGS) == 0 && back.split.pause_s == 2.0);
    }

    /* the channel in the file: every value round-trips; a file from before it
     * was kept, or with a value this version does not know, loads as Auto */
    for (int c = 0; c < REC_CH_COUNT; c++) {
        st.rec_channel = c;
        CHECK(settings_save(&st, SETTINGS) == 0);
        settings back;
        CHECK(settings_load(&back, SETTINGS) == 0 && back.rec_channel == c && back.style == STYLE_LIGHT);
    }
    static const char *const old[] = {
        "# tapes settings\nstyle=deck\nvolume=4\n",
        "# tapes settings\nstyle=deck\nsize=0\nwindow=1440x900\nvolume=9\nroot=x\nrecent=\ninput=\noutput=\n"
        "rec_autostop=1\nrec_speakers=0\nrec_wait=1\nlive_text=1\nsplit=2.00:-30.0:1:0\nclean=1:60:1:0:1\n"
        "model_path=\nlanguage=ru\ntranscribe_after_save=1\n",
        "# tapes settings\nstyle=deck\nrec_channel=middle\n",
        "# tapes settings\nstyle=deck\nrec_channel=\n",
    };
    /* Listen: three values, and anything else is the start value */
    {
        static const char *const in[] = { "rec_speakers=2\n", "rec_speakers=0\n", "rec_speakers=7\n", "rec_speakers=x\n" };
        static const int want[] = { 2, 0, 1, 0 };
        for (int i = 0; i < 4; i++) {
            CHECK(SDL_SaveFile(SETTINGS, in[i], strlen(in[i])));
            CHECK(settings_load(&st, SETTINGS) == 0 && st.rec_speakers == want[i]);
        }
    }
    for (size_t i = 0; i < sizeof old / sizeof *old; i++) {
        CHECK(SDL_SaveFile(SETTINGS, old[i], strlen(old[i])));
        CHECK(settings_load(&st, SETTINGS) == 0 && st.rec_channel == REC_CH_AUTO && st.style == STYLE_DECK);
        CHECK(st.rec_bits == 24);                       /* from before the recording quality */
        if (i == 1) CHECK(st.rec_wait == 1 && st.rec_speakers == 0 && !strcmp(st.language, "ru") && st.volume == 9);
    }

    /* the recording quality: both values round-trip; anything else loads as 24 */
    for (int b = 16; b <= 24; b += 8) {
        st.rec_bits = b;
        CHECK(settings_save(&st, SETTINGS) == 0 && file_has(b == 16 ? "rec_bits=16\n" : "rec_bits=24\n"));
        settings back;
        CHECK(settings_load(&back, SETTINGS) == 0 && back.rec_bits == b && back.style == STYLE_DECK);
    }
    static const char *const bad[] = { "rec_bits=8\n", "rec_bits=32\n", "rec_bits=\n", "rec_bits=16 bit\n",
                                       "rec_bits=0x10\n", "rec_bits\n" };
    for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) {
        char txt[128];
        snprintf(txt, sizeof txt, "# tapes settings\nstyle=l400\n%s", bad[i]);
        CHECK(SDL_SaveFile(SETTINGS, txt, strlen(txt)));
        CHECK(settings_load(&st, SETTINGS) == 0 && st.rec_bits == 24 && st.style == STYLE_L400);
    }

    /* Review's Format (what a saved original is): every format and every value
     * each offers round-trips, and the switch; missing or anything else loads
     * as the default */
    {
        settings def;
        settings_default(&def);
        CHECK(def.save_format == AF_WAV && def.save_keep_full == 1 && def.save_value[AF_FLAC] == 5 &&
              def.save_value[AF_MP3] == 128 && def.save_value[AF_OPUS] == 48 &&
              def.save_value[AF_M4A] == (store_codec_of(AF_M4A) ? 96 : 0));
        /* the formats this build has: five, M4A last (four without AAC) */
        CHECK(store_count() == (store_codec_of(AF_M4A) ? 5 : 4) && store_codec_at(store_count() - 1) &&
              store_codec_at(store_count() - 1)->format == (store_codec_of(AF_M4A) ? AF_M4A : AF_OPUS));
        for (int i = 0; i < store_count(); i++) {
            const store_codec *c = store_codec_at(i);
            for (int v = 0; v < (c->n ? c->n : 1); v++)
                for (int keep = 0; keep <= 1; keep++) {
                    char want[64];
                    st.save_format = c->format;
                    st.save_keep_full = keep;
                    if (c->n) st.save_value[c->format] = c->values[v];
                    snprintf(want, sizeof want, "save_format=%s\n", c->id);
                    CHECK(settings_save(&st, SETTINGS) == 0 && file_has(want) &&
                          file_has(keep ? "save_keep_full=1\n" : "save_keep_full=0\n"));
                    if (c->n) {
                        snprintf(want, sizeof want, "%s=%d\n", c->key, c->values[v]);
                        CHECK(file_has(want));
                    }
                    settings back;
                    CHECK(settings_load(&back, SETTINGS) == 0 && back.save_format == c->format &&
                          back.save_keep_full == keep && back.style == st.style &&
                          !memcmp(back.save_value, st.save_value, sizeof st.save_value));
                }
        }
    }
    static const char *const badf[] = { "", "save_format=FLAC\n", "save_format=flac \n", "save_format=ogg\n",
                                        "save_format=\n", "save_format\n", "save_format=1\n", "save_format=M4A\n",
                                        "save_format=aac\n" };
    for (size_t i = 0; i < sizeof badf / sizeof *badf; i++) {
        char txt[128];
        snprintf(txt, sizeof txt, "# tapes settings\nstyle=l400\n%s", badf[i]);
        CHECK(SDL_SaveFile(SETTINGS, txt, strlen(txt)));
        st.save_format = AF_FLAC;
        CHECK(settings_load(&st, SETTINGS) == 0 && st.save_format == AF_WAV && st.style == STYLE_L400);
    }
    /* M4A: itself; in a build without AAC, WAV (and its setting is left alone) */
    {
        const char *txt = "# tapes settings\nsave_format=m4a\nsave_m4a_kbps=48\n";
        CHECK(SDL_SaveFile(SETTINGS, txt, strlen(txt)));
        settings_default(&st);
        CHECK(settings_load(&st, SETTINGS) == 0);
        if (store_codec_of(AF_M4A)) CHECK(st.save_format == AF_M4A && st.save_value[AF_M4A] == 48);
        else CHECK(st.save_format == AF_WAV && st.save_value[AF_M4A] == 0);
    }
    /* a setting a format does not offer, or not a number: its default; the switch is on unless 0 */
    static const struct { const char *line; int format, value; } badv[] = {
        { "save_flac_level=3\n", AF_FLAC, 5 },     { "save_flac_level=-1\n", AF_FLAC, 5 },
        { "save_flac_level=8x\n", AF_FLAC, 5 },    { "save_flac_level=\n", AF_FLAC, 5 },
        { "save_flac_level=1\n", AF_FLAC, 1 },     { "save_mp3_kbps=320\n", AF_MP3, 128 },
        { "save_mp3_kbps=0x40\n", AF_MP3, 128 },   { "save_mp3_kbps= 64\n", AF_MP3, 128 },
        { "save_mp3_kbps=64\n", AF_MP3, 64 },      { "save_opus_kbps=128\n", AF_OPUS, 48 },
        { "save_opus_kbps=99999999999\n", AF_OPUS, 48 }, { "save_opus_kbps=24\n", AF_OPUS, 24 },
        { "save_m4a_kbps=256\n", AF_M4A, 96 },      { "save_m4a_kbps=-48\n", AF_M4A, 96 },
        { "save_m4a_kbps=48.0\n", AF_M4A, 96 },     { "save_m4a_kbps=48\n", AF_M4A, 48 },
    };
    for (size_t i = 0; i < sizeof badv / sizeof *badv; i++) {
        if (!store_codec_of(badv[i].format)) continue;         /* M4A without AAC */
        char txt[160];
        snprintf(txt, sizeof txt, "# tapes settings\nsave_format=mp3\nsave_keep_full=%s\n%s",
                 i % 3 == 0 ? "0" : i % 3 == 1 ? "yes" : "", badv[i].line);
        CHECK(SDL_SaveFile(SETTINGS, txt, strlen(txt)));
        settings_default(&st);
        st.save_value[badv[i].format] = 77;
        CHECK(settings_load(&st, SETTINGS) == 0 && st.save_format == AF_MP3 &&
              st.save_value[badv[i].format] == badv[i].value && st.save_keep_full == (i % 3 != 0));
    }
    settings_default(&st);

    /* the resets: exactly a fresh install's values; the library folder and its
     * recent notes stay (all), everything but split and clean stays (those) */
    {
        settings mod, got, want;
        settings_default(&mod);
        mod.style = STYLE_CLASSIC;
        mod.size = 2;
        mod.win_w = 1200;
        mod.win_h = 800;
        mod.volume = 12;
        snprintf(mod.root, sizeof mod.root, "somewhere/Tapes");
        settings_add_recent(&mod, 7, 100);
        settings_add_recent(&mod, 9, 200);
        snprintf(mod.input, sizeof mod.input, "USB audio");
        snprintf(mod.output, sizeof mod.output, "Headphones");
        mod.live_text = mod.rec_autostop = mod.rec_speakers = 0;
        mod.rec_wait = 1;
        mod.rec_channel = REC_CH_LEFT;
        mod.rec_bits = 16;
        mod.save_format = AF_MP3;
        mod.save_value[AF_MP3] = 64;
        mod.save_value[AF_OPUS] = 96;
        mod.save_value[AF_FLAC] = 1;
        mod.save_value[AF_M4A] = 128;
        mod.save_keep_full = 0;
        snprintf(mod.model_path, sizeof mod.model_path, "models/ggml-base.bin");
        snprintf(mod.language, sizeof mod.language, "ru");
        mod.tr_after_save = 0;
        mod.split.pause_s = 4.5;
        mod.split.quiet_db = -22;
        mod.split.trim = 0;
        mod.split.one_note = 1;
        mod.clean.hiss = 0;
        mod.clean.strength = 35;
        mod.clean.hum = 0;
        mod.clean.hum_hz = 60;
        mod.clean.even = 0;
        settings_add_speed(&mod, "ggml-base.bin", 60, 12);

        memcpy(&got, &mod, sizeof got);
        settings_reset_split_clean(&got);
        memcpy(&want, &mod, sizeof want);
        split_start_default(&want.split);
        clean_start_default(&want.clean);
        CHECK(memcmp(&got, &want, sizeof got) == 0 && got.split.pause_s == 4.0 && got.clean.strength == 30);

        memcpy(&got, &mod, sizeof got);
        settings_reset_all(&got);
        settings_default(&want);
        memcpy(want.root, mod.root, sizeof want.root);
        want.n_recent = mod.n_recent;
        memcpy(want.recent_id, mod.recent_id, sizeof want.recent_id);
        memcpy(want.recent_at, mod.recent_at, sizeof want.recent_at);
        CHECK(memcmp(&got, &want, sizeof got) == 0);
        CHECK(!strcmp(got.root, "somewhere/Tapes") && got.n_recent == 2 && got.recent_id[0] == 9 &&
              got.recent_at[1] == 100 && got.style == STYLE_DECK && got.rec_bits == 24 && got.n_speed == 0);
        CHECK(got.save_format == AF_WAV && got.save_keep_full == 1 && got.save_value[AF_MP3] == 128 &&
              got.save_value[AF_OPUS] == 48 && got.save_value[AF_FLAC] == 5 &&
              got.save_value[AF_M4A] == (store_codec_of(AF_M4A) ? 96 : 0));
    }

    test_prefs();
    test_pref_controls();
    test_unreadable_settings();
    test_long_root();
    test_old_dock_rewind();
    test_note_ids();

    cleanup();
    testdir_leave();
    TEST_DONE();
}
