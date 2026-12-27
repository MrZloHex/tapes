/* Record and Review driven headless with synthetic SDL events, audio fed
 * through recorder_feed (a virtual input), then the library and files checked:
 * recording (24-bit originals), the auto-stop at the end of the side, the log,
 * a stereo input on Auto, quitting while recording, restart with a waiting
 * side, discard, import, the Split knobs, cut / join / undo my cuts, titles,
 * keep, the cleaned preview and saving; a 16-bit original from before; last
 * the Save bar's Format: the bar and the Format panel at 1100 x 700, FLAC
 * stored and checked, a FLAC that cannot be written keeping the WAV, and MP3,
 * Opus and M4A (in a build with AAC) with the full-quality copy kept and not
 * (and failing). */
#include <math.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <sys/stat.h>
#include <unistd.h>
#endif

#include <SDL3/SDL.h>

#include "app.h"
#include "common.h"
#include "library_screen.h"
#include "record_screen.h"
#include "resample.h"
#include "review_screen.h"
#include "store.h"
#include "testdir.h"
#include "testutil.h"
#include "wav.h"

#define ROOT "test_review_tmp"
#define SETTINGS ROOT "/settings.txt"
/* how long a wait for the app to finish something may take: generous, for a loaded machine (a wait
 * ends as soon as what it waits for holds) */
#define WAIT_MS 60000
#define SIDE_WAV ROOT "/in/side.wav"
#define SR 16000                        /* the imported side */
#define RU_TITLE "\xD0\x9F\xD0\xB8\xD1\x81\xD1\x8C\xD0\xBC\xD0\xBE \xD0\xBC\xD0\xB0\xD0\xBC\xD0\xB5"   /* Письмо маме */

static app A;

/* ---- files ---- */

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

static int exists(const char *path) { return SDL_GetPathInfo(path, NULL); }

static int64_t wav_frames(const char *path)
{
    float *x;
    int64_t n;
    int sr;
    if (wav_read(path, &x, &n, &sr) != TC_OK) return -1;
    free(x);
    return n;
}

static SDL_EnumerationResult SDLCALL count_previews(void *ud, const char *dir, const char *name)
{
    (void)dir;
    if (strstr(name, "-preview-")) { (*(int *)ud)++; printf("left behind: %s\n", name); }
    return SDL_ENUM_CONTINUE;
}

/* ---- synthetic speech ---- */

/* A voice-like burst train from t0 to t1 seconds: syllables of a harmonic tone
 * with short gaps and breaths, all well under the 2 s pause that splits. */
static void add_voice(float *x, int sr, double t0, double t1, double amp)
{
    double t = t0, ph = 0;
    while (t < t1) {
        double syl = 0.15 + 0.15 * (lcg_noise() * 0.5 + 0.5);
        if (t + syl > t1) break;
        int64_t a = (int64_t)(t * sr), b = (int64_t)((t + syl) * sr);
        double f0 = 140 + 30 * lcg_noise();
        for (int64_t i = a; i < b; i++) {
            double e = sin(TPI * (double)(i - a) / (double)(b - a));
            ph += 2 * TPI * f0 / sr;
            double v = 0;
            for (int h = 1; h <= 8; h++) v += sin(h * ph) / h;
            x[i] += (float)(amp * e * v / 2);
        }
        t += syl + 0.05 + 0.1 * (lcg_noise() * 0.5 + 0.5);
        if (lcg_noise() > 0.7) t += 0.5;                     /* a breath */
    }
}

/* Three 12 s notes at 2, 20 and 38 s with 6 s of tape hiss between them. */
static void make_side(void)
{
    int64_t n = 52 * SR;
    float *x = calloc((size_t)n, sizeof *x);
    add_noise(x, 0, n, -60);
    for (int k = 0; k < 3; k++) add_voice(x, SR, 2 + 18 * k, 14 + 18 * k, 0.3);
    CHECK(SDL_CreateDirectory(ROOT "/in"));
    CHECK(wav_write(SIDE_WAV, x, n, SR) == TC_OK);
    free(x);
}

/* ---- the app ---- */

static void start_app_at(int w, int h)
{
    app_options o;
    memset(&o, 0, sizeof o);
    o.library = ROOT;
    o.settings_path = SETTINGS;
    o.headless = 1;
    o.width = w;
    o.height = h;
    o.scale = 1;
    o.save_settings = 1;
    o.virtual_input = 1;               /* audio comes from recorder_feed */
    if (app_init(&A, &o) != 0) {
        puts("app_init failed");
        exit(1);
    }
}

static void start_app(void) { start_app_at(1440, 900); }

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

static void keys(SDL_Keycode k, int n) { while (n-- > 0) key(k, 0); }

/* A key held down: SDL's repeat of it. */
static void key_repeat(SDL_Keycode k)
{
    SDL_Event e;
    SDL_zero(e);
    e.type = SDL_EVENT_KEY_DOWN;
    e.key.key = k;
    e.key.down = true;
    e.key.repeat = true;
    push(&e);
}

static void text(const char *utf8)
{
    SDL_Event e;
    SDL_zero(e);
    e.type = SDL_EVENT_TEXT_INPUT;
    e.text.text = utf8;
    push(&e);
}

static int has_hit(int id, int arg)
{
    for (int i = 0; i < A.ui.n_hits; i++)
        if (A.ui.hits[i].id == id && A.ui.hits[i].arg == arg) return 1;
    return 0;
}

/* Window coordinates of a logical one (events come in those; Bigger and Biggest scale). */
static float win_px(float v)
{
    float d = A.win ? SDL_GetWindowPixelDensity(A.win) : 1;
    return v * A.scale / (d > 0 ? d : 1);
}

static int click_n(int id, int arg, int clicks)
{
    for (int i = A.ui.n_hits - 1; i >= 0; i--) {
        const ui_hitbox *h = &A.ui.hits[i];
        if (h->id != id || h->arg != arg) continue;
        SDL_Event e;
        SDL_zero(e);
        e.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
        e.button.button = SDL_BUTTON_LEFT;
        e.button.down = true;
        e.button.clicks = (Uint8)clicks;
        e.button.x = win_px(h->x + h->w / 2);
        e.button.y = win_px(h->y + h->h / 2);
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

static int click(int id, int arg) { return click_n(id, arg, 1); }

static void click_at(float x, float y)
{
    SDL_Event e;
    SDL_zero(e);
    e.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
    e.button.button = SDL_BUTTON_LEFT;
    e.button.down = true;
    e.button.clicks = 1;
    e.button.x = win_px(x);
    e.button.y = win_px(y);
    push(&e);
    e.type = SDL_EVENT_MOUSE_BUTTON_UP;
    e.button.down = false;
    push(&e);
}

/* A mouse event at a logical point (button: down 1, up 0, a move -1). */
static void mouse(int button, float x, float y)
{
    SDL_Event e;
    SDL_zero(e);
    if (button < 0) {
        e.type = SDL_EVENT_MOUSE_MOTION;
        e.motion.x = win_px(x);
        e.motion.y = win_px(y);
        e.motion.state = SDL_BUTTON_LMASK;
    } else {
        e.type = button ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
        e.button.button = SDL_BUTTON_LEFT;
        e.button.down = button != 0;
        e.button.clicks = 1;
        e.button.x = win_px(x);
        e.button.y = win_px(y);
    }
    push(&e);
}

static const ui_hitbox *hit_of(int id, int arg)
{
    for (int i = A.ui.n_hits - 1; i >= 0; i--)
        if (A.ui.hits[i].id == id && A.ui.hits[i].arg == arg) return &A.ui.hits[i];
    return NULL;
}

/* Where frame f of the side is in the waveform as it was last drawn (its hit box is the box). */
static float wave_x_of(const ui_hitbox *w, int64_t f)
{
    int64_t side = review_side_frames(&A), vl = side / review_zoom(&A);
    return w->x + 1 + (float)((double)(f - review_view_start(&A)) / (double)vl * (w->w - 2));
}

/* Turns a knob by the mouse wheel, one step per notch. */
static void knob_wheel(int id, int arg, int notches)
{
    for (int i = A.ui.n_hits - 1; i >= 0; i--) {
        const ui_hitbox *h = &A.ui.hits[i];
        if (h->id != id || h->arg != arg) continue;
        float x = h->x + h->w / 2, y = h->y + h->h / 2;      /* the hit boxes are redone every frame */
        for (int k = 0; k < (notches < 0 ? -notches : notches); k++) {
            SDL_Event e;
            SDL_zero(e);
            e.type = SDL_EVENT_MOUSE_WHEEL;
            e.wheel.y = notches < 0 ? -1.0f : 1.0f;
            e.wheel.integer_y = notches < 0 ? -1 : 1;
            e.wheel.mouse_x = win_px(x);                     /* events come in window coordinates */
            e.wheel.mouse_y = win_px(y);
            push(&e);
        }
        return;
    }
    printf("no knob %d/%d on screen\n", id, arg);
    g_failures++;
}

/* The wheel at x, y (logical) turned dx, dy (a touchpad: parts of a notch), with mod held. */
static void wheel_at(float x, float y, float dx, float dy, SDL_Keymod mod)
{
    SDL_Event e;
    SDL_zero(e);
    e.type = SDL_EVENT_MOUSE_WHEEL;
    e.wheel.x = dx;
    e.wheel.y = dy;
    e.wheel.integer_x = (Sint32)dx;
    e.wheel.integer_y = (Sint32)dy;
    e.wheel.mouse_x = win_px(x);
    e.wheel.mouse_y = win_px(y);
    SDL_SetModState(mod);
    push(&e);
    SDL_SetModState(SDL_KMOD_NONE);
}

static float ptr_x, ptr_y;               /* where pointer_to put the pointer */

/* The pointer moved to x, y (no button held). */
static void pointer_to(float x, float y)
{
    ptr_x = x;
    ptr_y = y;
    SDL_Event e;
    SDL_zero(e);
    e.type = SDL_EVENT_MOUSE_MOTION;
    e.motion.x = win_px(x);
    e.motion.y = win_px(y);
    push(&e);
}

/* A pinch update: the fingers' distance changed by scale since the last one. */
static void pinch(float scale)
{
#if UI_HAS_PINCH
    SDL_Event e;
    SDL_zero(e);
    e.type = SDL_EVENT_PINCH_UPDATE;
    e.pinch.scale = scale;
    push(&e);
#else
    wheel_at(ptr_x, ptr_y, 0, (float)(log2(scale) / 0.5), SDL_KMOD_LCTRL);    /* an SDL without pinches: the same zoom */
#endif
}

/* The frame under x in the waveform as it was last drawn (w: its hit box). */
static double frame_under(const ui_hitbox *w, float x)
{
    double vl = (double)(int64_t)((double)review_side_frames(&A) / review_zoom(&A));
    return (double)review_view_start(&A) + (x - w->x - 1) / (w->w - 2) * vl;
}

static int view_peaks_read(void) { return review_view_peaks(&A) == 1; }

static void ctrl_q(void)
{
    SDL_Event e;
    SDL_zero(e);
    e.type = SDL_EVENT_KEY_DOWN;
    e.key.key = SDLK_Q;
    e.key.mod = T_KMOD_CMD;
    e.key.down = true;
    SDL_PushEvent(&e);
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

static rec_state rstate(void)
{
    rec_status st;
    recorder_status(A.rec, &st);
    return st.state;
}

static int ready(void) { return review_ready(&A) && !review_working(&A); }
static char gone_path[1100];
static int gone(void) { return !exists(gone_path); }  /* a job still reading it may hold it a moment (Windows) */
static int settled(void) { return !review_working(&A) && !app_busy(&A); }
static int preview_ready(void) { return review_preview_ready(&A); }
static int playing(void) { return player_state(A.pl) == PL_PLAYING; }
static int in_library(void) { return A.cur == TAB_LIBRARY && !review_working(&A); }

/* Feeds the recorder `sound` seconds of voice, then `quiet` seconds of near
 * silence; returns where the voice really ends, in frames. */
static int64_t feed(double sound, double quiet)
{
    int64_t n = (int64_t)((sound + quiet) * REC_RATE), last = 0;
    float *x = calloc((size_t)n, sizeof *x);
    add_voice(x, REC_RATE, 0.05, sound, 0.4);
    add_noise(x, 0, n, -70);
    for (int64_t i = 0; i < n; i++)
        if (fabsf(x[i]) > 0.01f) last = i + 1;
    for (int64_t at = 0; at < n; at += 4800) {
        recorder_feed(A.rec, x + at, n - at < 4800 ? n - at : 4800);
        while (recorder_backlog(A.rec) > 10 * REC_RATE) SDL_Delay(1);   /* as fast as the disk */
    }
    free(x);
    step();
    return last;
}

/* The same, from a stereo input: the voice on the left, the right silent. */
static void feed_left(double sound)
{
    int64_t n = (int64_t)(sound * REC_RATE);
    float *x = calloc((size_t)n, sizeof *x), *lr = calloc((size_t)(2 * n), sizeof *lr);
    add_voice(x, REC_RATE, 0.05, sound, 0.4);
    add_noise(x, 0, n, -70);
    for (int64_t i = 0; i < n; i++) lr[2 * i] = x[i];
    for (int64_t at = 0; at < n; at += 4800) {
        recorder_feed_stereo(A.rec, lr + 2 * at, n - at < 4800 ? n - at : 4800);
        while (recorder_backlog(A.rec) > 10 * REC_RATE) SDL_Delay(1);
    }
    free(x);
    free(lr);
    step();
}

/* AF_WAV or AF_FLAC by the file's content, -1 if it cannot be read. */
static int file_format(const char *path)
{
    wav_reader *r = NULL;
    wav_info info;
    if (wav_reader_open(path, &r, &info) != TC_OK) return -1;
    wav_reader_close(r);
    return info.format;
}

static int loaded(void) { return player_state(A.pl) != PL_LOADING; }

/* The Save bar's controls: inside the view, side by side, none on another. */
static void check_bar(const char *where)
{
    static const int ids[] = { VH_DD_SAVE, VH_DISCARD, VH_SAVE };
    enum { N = (int)(sizeof ids / sizeof *ids) };
    const ui_hitbox *hb[N];
    float right = A.lw - APP_GAP;   /* the view's right edge */
    for (int i = 0; i < N; i++) {
        hb[i] = NULL;
        for (int k = 0; k < A.ui.n_hits; k++)
            if (A.ui.hits[k].id == ids[i]) hb[i] = &A.ui.hits[k];
        if (!hb[i]) printf("%s: control %d missing\n", where, ids[i]);
        CHECK(hb[i]);
        if (!hb[i]) continue;
        int in = hb[i]->x >= 8 + 14 && hb[i]->x + hb[i]->w <= right && hb[i]->y >= 0 && hb[i]->y + hb[i]->h <= A.lh;
        if (!in) printf("%s: control %d at %.0f..%.0f, the view ends at %.0f\n", where, ids[i], hb[i]->x,
                        hb[i]->x + hb[i]->w, right);
        CHECK(in);
    }
    for (int i = 0; i < N; i++)
        for (int k = i + 1; k < N; k++) {
            const ui_hitbox *p = hb[i], *q = hb[k];
            if (!p || !q) continue;
            int over = p->x < q->x + q->w && q->x < p->x + p->w && p->y < q->y + q->h && q->y < p->y + p->h;
            if (over) printf("%s: controls %d and %d overlap\n", where, ids[i], ids[k]);
            CHECK(!over && p->x < q->x);                /* in this order, left to right */
        }
    /* the volume knob sits in the side panel, apart from the Original | Cleaned switch */
    const ui_hitbox *vk = NULL, *vs = NULL;
    for (int k = 0; k < A.ui.n_hits; k++) {
        if (A.ui.hits[k].id == VH_VOLUME) vk = &A.ui.hits[k];
        if (A.ui.hits[k].id == VH_VERSION) vs = &A.ui.hits[k];
    }
    CHECK(vk && vs && vk->x >= 8 && vk->x + vk->w <= vs->x && vk->y >= 0 && vk->y + vk->h <= vs->y + vs->h + 20);
}

/* How far apart two turns of a wheel are, the short way round. */
static double turn_off(double a, double b)
{
    double d = fabs(a - b);
    d -= floor(d);
    return d < 0.5 ? d : 1 - d;
}

/* Drags the jog wheel sideways by dx logical px. */
static void jog_drag(float dx)
{
    for (int i = A.ui.n_hits - 1; i >= 0; i--) {
        const ui_hitbox *h = &A.ui.hits[i];
        if (h->id != VH_JOG) continue;
        float x = h->x + h->w / 2, y = h->y + h->h / 2;
        SDL_Event e;
        SDL_zero(e);
        e.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
        e.button.button = SDL_BUTTON_LEFT;
        e.button.down = true;
        e.button.clicks = 1;
        e.button.x = win_px(x);
        e.button.y = win_px(y);
        push(&e);
        SDL_zero(e);
        e.type = SDL_EVENT_MOUSE_MOTION;
        e.motion.x = win_px(x + dx);
        e.motion.y = win_px(y);
        push(&e);
        SDL_zero(e);
        e.type = SDL_EVENT_MOUSE_BUTTON_UP;
        e.button.button = SDL_BUTTON_LEFT;
        e.button.x = win_px(x + dx);
        e.button.y = win_px(y);
        push(&e);
        return;
    }
    printf("no jog wheel on screen\n");
    g_failures++;
}

/* The deck's, edit, Split and Clean controls: in the view, none over another. A narrow (or low) window
 * has the lower row as tabs (Notes · Split · Clean · Spectrum): the controls of each tab are looked for
 * on it, scrolled down to where the tab is taller than its room. */
enum { CG_ED = 1, CG_SPLIT = 2, CG_CLEAN = 4 };
typedef struct { int id, arg, grp; } ctl;
static const ctl CTLS[] = {
    { VH_CUT, 0, CG_ED }, { VH_AGAIN, 0, CG_ED }, { VH_VERSION, 0, CG_ED }, { VH_VOLUME, 0, CG_ED },
    { VH_START_HERE, 0, CG_ED }, { VH_END_HERE, 0, CG_ED }, { VH_NUDGE, -1, CG_ED }, { VH_NUDGE, 1, CG_ED },
    { VH_SEEK, -1, CG_ED }, { VH_SEEK, 1, CG_ED }, { VH_ZOOM, 1, CG_ED }, { VH_LOOP, 0, CG_ED }, { VH_JOG, 0, CG_ED },
    { VH_KNOB, KN_SPEED, CG_ED },
    { VH_SCALE, 0, CG_SPLIT }, { VH_KNOB, KN_SHORTEST, CG_SPLIT }, { VH_KNOB, KN_PAUSE, CG_SPLIT },
    { VH_KNOB, KN_QUIET, CG_SPLIT }, { VH_SPLIT_OPT, 0, CG_SPLIT }, { VH_SPLIT_OPT, 1, CG_SPLIT },
    { VH_PRESET, CLEAN_PRESET_OFF, CG_CLEAN }, { VH_PRESET, CLEAN_PRESET_LIGHT, CG_CLEAN },
    { VH_PRESET, CLEAN_PRESET_STRONG, CG_CLEAN }, { VH_PRESET, CLEAN_PRESET_AUTO, CG_CLEAN },
    { VH_KNOB, KN_FINE, CG_CLEAN }, { VH_PLAYED, 1, CG_CLEAN },
    { VH_KNOB, KN_STRENGTH, CG_CLEAN }, { VH_KNOB, KN_HUM, CG_CLEAN }, { VH_KNOB, KN_CLICK, CG_CLEAN },
    { VH_KNOB, KN_GATE, CG_CLEAN }, { VH_KNOB, KN_LOWCUT, CG_CLEAN }, { VH_KNOB, KN_HIGHCUT, CG_CLEAN },
    { VH_KNOB, KN_CLARITY, CG_CLEAN }, { VH_KNOB, KN_LEVEL, CG_CLEAN },
    { VH_HISS, 0, CG_CLEAN }, { VH_HUM, 0, CG_CLEAN }, { VH_CLICK, 0, CG_CLEAN }, { VH_GATE, 0, CG_CLEAN },
    { VH_LOWCUT, 0, CG_CLEAN }, { VH_HIGHCUT, 0, CG_CLEAN }, { VH_CLARITY, 0, CG_CLEAN }, { VH_EVEN, 0, CG_CLEAN },
};
#define N_CTLS ((int)(sizeof CTLS / sizeof *CTLS))

/* The controls of groups grp in this frame: each in the view, none over another; seen[] marks them. */
static void check_frame(const char *where, int grp, int *seen)
{
    const ui_hitbox *hb[N_CTLS];
    float right = A.lw - APP_GAP;
    for (int i = 0; i < N_CTLS; i++) {
        hb[i] = NULL;
        if (!(CTLS[i].grp & grp)) continue;
        for (int k = 0; k < A.ui.n_hits; k++)
            if (A.ui.hits[k].id == CTLS[i].id && A.ui.hits[k].arg == CTLS[i].arg) hb[i] = &A.ui.hits[k];
        if (!hb[i]) continue;
        seen[i] = 1;
        int in = hb[i]->x >= APP_GAP && hb[i]->x + hb[i]->w <= right && hb[i]->y >= 0 && hb[i]->y + hb[i]->h <= A.lh;
        if (!in) printf("%s: control %d/%d at %.0f,%.0f %.0fx%.0f is out of the view\n", where, CTLS[i].id,
                        CTLS[i].arg, hb[i]->x, hb[i]->y, hb[i]->w, hb[i]->h);
        CHECK(in);
    }
    for (int i = 0; i < N_CTLS; i++)
        for (int k = i + 1; k < N_CTLS; k++) {
            const ui_hitbox *p = hb[i], *q = hb[k];
            if (!p || !q) continue;
            int over = p->x < q->x + q->w - 1 && q->x < p->x + p->w - 1 && p->y < q->y + q->h - 1 && q->y < p->y + p->h - 1;
            if (over) printf("%s: controls %d/%d and %d/%d overlap\n", where, CTLS[i].id, CTLS[i].arg, CTLS[k].id,
                             CTLS[k].arg);
            CHECK(!over);
        }
}

/* The wheel over the right edge of the shown tab's panel: up (+1) or down (-1). */
static void tab_wheel(int item, int dir)
{
    lay_state *ls = &A.set.layout[LAY_REVIEW];
    for (int i = 0; i < A.lay.n; i++)
        if (A.lay.sp[i].st == ls && A.lay.sp[i].id == 3) {
            const lay_rect *r = &A.lay.sp[i].rect[item];
            SDL_Event e;
            SDL_zero(e);
            e.type = SDL_EVENT_MOUSE_WHEEL;
            e.wheel.y = (float)dir;
            e.wheel.integer_y = dir;
            e.wheel.mouse_x = win_px(r->x + r->w - 3);
            e.wheel.mouse_y = win_px(r->y + r->h / 2);
            push(&e);
            step();
            return;
        }
}

/* Shows tab item of the lower row and looks for grp there: scrolled to the top (where first shows),
 * then down until every one of grp was seen. */
static void check_tab(const char *where, int item, int grp, int first_id, int *seen)
{
    lay_select(&A.lay, &A.set.layout[LAY_REVIEW], 3, item);
    step();
    step();
    for (int k = 0; k < 20 && !has_hit(first_id, 0); k++) tab_wheel(item, 1);
    for (int k = 0; k < 20; k++) {
        check_frame(where, grp, seen);
        int all = 1;
        for (int i = 0; i < N_CTLS; i++)
            if ((CTLS[i].grp & grp & ~CG_ED) && !seen[i]) all = 0;
        if (all) break;
        tab_wheel(item, -1);
    }
}

static void check_controls(const char *where)
{
    int seen[N_CTLS] = { 0 };
    lay_state *ls = &A.set.layout[LAY_REVIEW];
    if (!lay_tabbed(ls, 3)) {
        check_frame(where, CG_ED | CG_SPLIT | CG_CLEAN, seen);
    } else {
        int was = lay_tab_sel(&(lay_spec){ .n = 4, .tab_def = 0 }, ls, 3);
        check_frame(where, CG_ED, seen);
        check_tab(where, 1, CG_ED | CG_SPLIT, VH_SCALE, seen);
        check_tab(where, 2, CG_ED | CG_CLEAN, VH_PRESET, seen);
        lay_select(&A.lay, ls, 3, was);
        step();
    }
    for (int i = 0; i < N_CTLS; i++) {
        if (!seen[i]) printf("%s: control %d/%d missing\n", where, CTLS[i].id, CTLS[i].arg);
        CHECK(seen[i]);
    }
}

/* All the controls of the view are there, none over another. */
static void check_deck(const char *where)
{
    check_controls(where);
}

/* Bits per sample of a WAV file, -1 if it cannot be read. */
static int wav_bits(const char *path)
{
    wav_reader *r = NULL;
    wav_info info;
    if (wav_reader_open(path, &r, &info) != TC_OK) return -1;
    wav_reader_close(r);
    return info.bits;
}

/* ---- Save options ---- */

static int codec_row(int format)
{
    for (int i = 0; i < store_count(); i++)
        if (store_codec_at(i)->format == format) return i;
    return -1;
}

static const ui_menu *open_save(void)
{
    step();
    if (!ui_menu_is_open(&A.ui, MENU_SAVE)) click(VH_DD_SAVE, 0);
    step();
    return &A.ui.menu;
}

static void panel_row(int i)
{
    const ui_menu *m = &A.ui.menu;
    click_at(m->x + m->w / 2, m->y + 4 + (float)(i - m->top) * 24 + 12);
}

/* The panel's k-th row of a kind (settings, switches; gaps too, as for the index). */
static const ui_menu_row *prow(int kind, int k)
{
    const ui_menu *m = &A.ui.menu;
    for (int i = 0; i < m->nrows; i++)
        if (m->row[i].kind == kind && m->row[i].ord == k) return &m->row[i];
    return NULL;
}

static void panel_cell(int k, int i)
{
    const ui_menu_row *r = prow(UI_ROW_SEG, k);
    CHECK(r && i < r->n);
    if (r && i < r->n) click_at(r->cell_x[i] + r->cell_w[i] / 2, r->y + r->h / 2);
}

static void panel_toggle(int k)
{
    const ui_menu_row *r = prow(UI_ROW_TOGGLE, k);
    CHECK(r && !r->gap);
    if (r) click_at(r->x + r->w / 2, r->y + r->h / 2);
}

static int inside(float x, float y, float w, float h, float X, float Y, float W, float H)
{
    return w > 0 && h > 0 && x >= X && y >= Y && x + w <= X + W && y + h <= Y + H;
}

/* The panel and all it holds: in the window, its parts in it and apart. */
static void check_panel(const char *where)
{
    const ui_menu *m = &A.ui.menu;
    int ok = m->open && m->panel && inside(m->x, m->y, m->w, m->h, 0, 0, A.lw, A.lh) && m->vis == m->n;
    for (int i = 0; i < m->n; i++) ok &= inside(m->x, m->y + 4 + (float)i * 24, m->w, 24, m->x, m->y, m->w, m->h);
    float below = m->y + 4 + (float)m->vis * 24;          /* the list's end, then each part under the one before */
    for (int i = 0; i < m->nrows; i++) {
        const ui_menu_row *r = &m->row[i];
        if (r->gap || r->w <= 0) continue;
        ok &= inside(r->x, r->y, r->w, r->h, m->x, m->y, m->w, m->h) && r->y >= below;
        below = r->y + r->h;
        for (int k = 0; k < r->n; k++) {
            ok &= inside(r->cell_x[k], r->y, r->cell_w[k], r->h, r->x, r->y, r->w, r->h) && r->cell_w[k] >= 24;
            if (k) ok &= r->cell_x[k] >= r->cell_x[k - 1] + r->cell_w[k - 1];
        }
    }
    if (!ok) printf("%s: panel %.0f,%.0f %.0fx%.0f in %.0fx%.0f\n", where, m->x, m->y, m->w, m->h, A.lw, A.lh);
    CHECK(ok);
}

static int drawn(const char *s)
{
    A.ui.trace_on = 1;
    step();
    int found = A.ui.trace && strstr(A.ui.trace, s);
    A.ui.trace_on = 0;
    if (!found) {
        printf("not on the screen: %s\n", s);
        for (const char *l = A.ui.trace; l && *l;) {
            const char *e = strchr(l, '\n');
            int n = e ? (int)(e - l) : (int)strlen(l);
            char line[256];
            snprintf(line, sizeof line, "%.*s", n, l);
            if (strstr(line, "kbps") || strstr(line, "bit")) printf("  drawn: %s\n", line);
            l = e ? e + 1 : l + n;
        }
    }
    return found;
}

static unsigned char *slurp(const char *path, size_t *len)
{
    return SDL_LoadFile(path, len);
}

/* A recorded side waiting for Review, as Record leaves one: 48 kHz, 24 bit, 20 s
 * with two notes of voice, on a new tape of its own. */
static int64_t make_pending(const char *name, char *rel, size_t cap)
{
    int64_t t = 0;
    CHECK(lib_tape_create(A.lib, name, "MC-60", &t) == TC_OK);
    char dir[1100], abs[1100];
    snprintf(rel, cap, "audio/tape-%lld", (long long)t);
    app_path(&A, rel, dir, sizeof dir);
    CHECK(SDL_CreateDirectory(dir));
    snprintf(rel, cap, "audio/tape-%lld/side-A-20261218-120000-original.wav", (long long)t);
    app_path(&A, rel, abs, sizeof abs);
    int64_t n = 20 * REC_RATE;
    float *x = calloc((size_t)n, sizeof *x);
    add_noise(x, 0, n, -60);
    add_voice(x, REC_RATE, 2, 8, 0.3);
    add_voice(x, REC_RATE, 12, 18, 0.3);
    wav_writer *w;
    CHECK(wav_writer_open_bits(abs, REC_RATE, 24, &w) == TC_OK && wav_writer_append(w, x, n) == TC_OK &&
          wav_writer_close(w) == TC_OK);
    free(x);
    lib_pending p = { t, 'A', 2.4, rel, REC_RATE, 0 };
    CHECK(lib_pending_set(A.lib, &p) == TC_OK);
    app_pending_reload(&A);
    app_library_changed(&A);
    return t;
}

static int64_t abs_frames_of_pending(void)
{
    char p[1100];
    if (!A.has_pending) return -1;
    app_path(&A, A.pending.path, p, sizeof p);
    return wav_frames(p);
}


/* ---- the jobs pool ---- */

static SDL_AtomicInt t_in_lane, t_lane_max, t_next, t_done, t_order_bad;

typedef struct { int k, sum; int item[64]; jobs *pool; } t_job;

static void t_item(void *ctx, int i)
{
    t_job *j = ctx;
    j->item[i] = i * i + j->k;
    SDL_DelayNS(20000);
}

static void t_lane_run(void *d)
{
    t_job *j = d;
    int now = SDL_AddAtomicInt(&t_in_lane, 1) + 1;
    if (now > SDL_GetAtomicInt(&t_lane_max)) SDL_SetAtomicInt(&t_lane_max, now);
    if (SDL_AddAtomicInt(&t_next, 1) != j->k) SDL_AddAtomicInt(&t_order_bad, 1);   /* in the order submitted */
    jobs_parallel(j->pool, 64, t_item, j);                  /* the free threads help */
    SDL_DelayNS(200000);
    SDL_AddAtomicInt(&t_in_lane, -1);
}

static void t_free_run(void *d)
{
    t_job *j = d;
    jobs_parallel(j->pool, 64, t_item, j);
}

static void t_done_fn(void *ctx, void *d)
{
    t_job *j = d;
    int ok = 1;
    for (int i = 0; i < 64; i++) ok &= j->item[i] == i * i + j->k;
    if (ctx && ok) SDL_AddAtomicInt(&t_done, 1);
    free(j);
}

/* Jobs of a lane run one at a time and in order; others beside them; jobs_parallel does every
 * item once; every done() comes; urgent ones go first; a pool closed with jobs queued drops them. */
static void test_jobs(void)
{
    for (int round = 0; round < 2; round++) {
        jobs *pool = jobs_create(0, round ? 1 : 5);
        CHECK(pool && jobs_threads(pool) == (round ? 1 : 5));
        SDL_SetAtomicInt(&t_in_lane, 0);
        SDL_SetAtomicInt(&t_lane_max, 0);
        SDL_SetAtomicInt(&t_next, 0);
        SDL_SetAtomicInt(&t_done, 0);
        SDL_SetAtomicInt(&t_order_bad, 0);
        for (int k = 0; k < 24; k++) {
            t_job *j = calloc(1, sizeof *j);
            j->pool = pool;
            j->k = k / 2;
            if (k % 2 == 0) CHECK(jobs_submit_lane(pool, JOB_LANE_LIBRARY, t_lane_run, t_done_fn, j));
            else CHECK(jobs_submit_lane(pool, k % 3 ? JOB_URGENT : JOB_LANE_FREE, t_free_run, t_done_fn, j));
        }
        Uint64 end = SDL_GetTicks() + WAIT_MS;
        int left = 1;
        while ((left = jobs_poll(pool, &A)) > 0 && SDL_GetTicks() < end) SDL_Delay(1);
        CHECK(left == 0 && SDL_GetAtomicInt(&t_done) == 24);
        CHECK(SDL_GetAtomicInt(&t_lane_max) == 1 && SDL_GetAtomicInt(&t_order_bad) == 0 && SDL_GetAtomicInt(&t_next) == 12);
        /* closing: the running ones end, the queued ones get done(NULL) */
        for (int k = 0; k < 8; k++) {
            t_job *j = calloc(1, sizeof *j);
            j->pool = pool;
            jobs_submit_lane(pool, JOB_LANE_LIBRARY, t_lane_run, t_done_fn, j);
        }
        jobs_destroy(pool);
        CHECK(SDL_GetAtomicInt(&t_in_lane) == 0);
    }
}

/* ---- the click tool's clicks on a side ---- */

/* The finder as it ran along the side while it was read once (the reference): windows of CH
 * samples plus a margin M each side, fed as the file streams by. */
typedef struct {
    int sr, strength, rc;
    int64_t M, CH, have, base, *pos, n, cap;
    float *buf;
} ref_scan;

static void ref_run(ref_scan *c, int64_t lo, int64_t hi)
{
    enum { MAXC = 4096 };
    static int64_t tmp[MAXC];
    int64_t cnt = 0;
    if (c->rc != TC_OK || c->have <= 0) return;
    c->rc = dsp_click_find(c->buf, c->have, c->sr, c->strength, tmp, MAXC, &cnt);
    for (int64_t k = 0; k < cnt && k < MAXC; k++) {
        int64_t p = c->base + tmp[k];
        if (p < lo || p >= hi) continue;
        if (c->n == c->cap) {
            c->cap = c->cap ? c->cap * 2 : 256;
            c->pos = realloc(c->pos, (size_t)c->cap * sizeof *c->pos);
        }
        c->pos[c->n++] = p;
    }
}

static int ref_clicks(const char *path, int strength, int64_t **pos, int64_t *n)
{
    wav_reader *r;
    wav_info info;
    if (wav_reader_open(path, &r, &info) != TC_OK) return TC_E_IO;
    ref_scan c = { info.sample_rate, strength, TC_OK, info.sample_rate / 25, (int64_t)info.sample_rate * 5, 0, 0, NULL, 0, 0, NULL };
    int64_t win = c.CH + 2 * c.M, got;
    c.buf = malloc((size_t)win * sizeof *c.buf);
    float *x = malloc(65536 * sizeof *x);
    while ((got = wav_reader_read(r, x, 65536)) > 0) {
        const float *p = x;
        while (got > 0) {
            int64_t take = win - c.have < got ? win - c.have : got;
            memcpy(c.buf + c.have, p, (size_t)take * sizeof *p);
            c.have += take;
            p += take;
            got -= take;
            if (c.have == win) {
                ref_run(&c, c.base ? c.base + c.M : 0, c.base + c.M + c.CH);
                memmove(c.buf, c.buf + c.CH, (size_t)(2 * c.M) * sizeof *c.buf);
                c.base += c.CH;
                c.have = 2 * c.M;
            }
        }
    }
    ref_run(&c, c.base ? c.base + c.M : 0, INT64_MAX);
    wav_reader_close(r);
    free(x);
    free(c.buf);
    *pos = c.pos;
    *n = c.n;
    return c.rc;
}

/* Clicks found window by window on a pool, put together in order, are those of one pass along
 * the side, at every strength; sides of several lengths (shorter than a window, ending just
 * after one, a margin after one). */
static void test_side_clicks(void)
{
    const int sr = 48000;
    const int64_t M = sr / 25, CH = (int64_t)sr * 5;
    const int64_t lens[] = { 37 * (int64_t)sr + 1234, 3 * (int64_t)sr, 4 * CH + 2 * M, 2 * CH + 2 * M + 1, 20 };
    jobs *pool = jobs_create(0, 4);
    CHECK(pool && jobs_threads(pool) == 4);
    char path[200];
    snprintf(path, sizeof path, "%s/clicks.wav", ROOT);
    for (size_t L = 0; L < sizeof lens / sizeof *lens; L++) {
        int64_t n = lens[L];
        float *x = calloc((size_t)n, sizeof *x);
        add_noise(x, 0, n, -52);
        if (n > 10 * sr) add_voice(x, sr, 2, 9, 0.3);
        if (n > 30 * sr) add_voice(x, sr, 14, 29, 0.25);
        /* clicks of all sizes and widths, some on the windows' edges */
        uint32_t q = 777u + (uint32_t)L;
        for (int k = 0; k < 400 && n > 100; k++) {
            q = q * 1664525u + 1013904223u;
            int64_t at = (int64_t)(q >> 4) % (n - 40) + 8;
            if (k % 5 == 0) at = (k / 5 + 1) * CH + (k % 3 - 1) * M + (int64_t)(q % 7) - 3;
            if (at < 8 || at >= n - 40) continue;
            int w = 1 + (int)(q >> 28) % (k % 7 == 0 ? 90 : 4);
            float amp = (float)(0.005 + 0.4 * ((q >> 12) & 1023) / 1023.0) * ((q & 1) ? 1 : -1);
            for (int i = 0; i < w; i++) x[at + i] += amp * (i == 0 || i == w - 1 ? 0.6f : 1.0f);
        }
        wav_writer *wr;
        CHECK(wav_writer_open_bits(path, sr, 24, &wr) == TC_OK && wav_writer_append(wr, x, n) == TC_OK &&
              wav_writer_close(wr) == TC_OK);
        free(x);
        int64_t total = 0, differ = 0;
        for (int st = 0; st <= 100; st++) {
            int64_t *rp = NULL, rn = 0, *pp = NULL, pn = 0, *sp = NULL, sn = 0;
            CHECK(ref_clicks(path, st, &rp, &rn) == TC_OK);
            CHECK(review_side_clicks(pool, path, st, &pp, &pn) == TC_OK);
            CHECK(review_side_clicks(NULL, path, st, &sp, &sn) == TC_OK);
            if (rn != pn || rn != sn || (rn && (memcmp(rp, pp, (size_t)rn * sizeof *rp) || memcmp(rp, sp, (size_t)rn * sizeof *rp))))
            {
                if (!differ) {
                    int64_t k = 0;
                    while (k < rn && k < pn && rp[k] == pp[k]) k++;
                    printf("  strength %d: %lld clicks in one pass, %lld on the pool, %lld on one thread; first apart at %lld (%lld, %lld)\n",
                           st, (long long)rn, (long long)pn, (long long)sn, (long long)k, k < rn ? (long long)rp[k] : -1LL,
                           k < pn ? (long long)pp[k] : -1LL);
                }
                differ++;
            }
            total += rn;
            free(rp);
            free(pp);
            free(sp);
        }
        printf("clicks on a side of %lld samples, strengths 0..100: %lld found, %lld strengths differ\n", (long long)n,
               (long long)total, (long long)differ);
        CHECK(differ == 0);
        CHECK(n < 10 * sr || total > 1000);
    }
    jobs_destroy(pool);
    SDL_RemovePath(path);
}

int main(void)
{
    if (testdir_enter("test_review") != 0) return 1;
    rm_tree(ROOT);
    lib *l;
    int64_t tape;
    CHECK(lib_open(ROOT, &l) == TC_OK);
    CHECK(lib_tape_create(l, "Alpha", "MC-60", &tape) == TC_OK);
    lib_close(l);
    make_side();
    test_jobs();
    test_side_clicks();

    SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy");
    SDL_SetHint(SDL_HINT_AUDIO_DRIVER, "dummy");
    start_app();

    /* Review with nothing waiting offers to record */
    CHECK(A.cur == TAB_LIBRARY && !A.has_pending);
    key(SDLK_3, 0);
    CHECK(A.cur == TAB_REVIEW && !review_ready(&A) && !review_working(&A));
    step();
    CHECK(has_hit(VH_GO_RECORD, 0) && has_hit(VH_IMPORT, 0));

    /* Library's Record a side opens Record on that tape; it listens at once */
    key(SDLK_1, 0);
    click(LH_RECORD, 0);
    CHECK(A.cur == TAB_RECORD && rstate() == REC_MONITORING);
    step();
    CHECK(has_hit(RH_TAPE, 0) && !has_hit(RH_OPEN_REVIEW, 0));

    /* record (the toolbar's record key): the pending side exists from the
     * start; tabs do not switch away */
    click(HIT_TP, TP_REC);
    CHECK(rstate() == REC_RECORDING && A.has_pending && A.pending.tape_id == tape && A.pending.side == 'A');
    CHECK(A.pending.path && strstr(A.pending.path, "audio/tape-") && strstr(A.pending.path, "-original.wav"));
    key(SDLK_1, 0);
    CHECK(A.cur == TAB_RECORD);
    CHECK(app_notice_text(&A) != NULL);

    /* pause and go on (play key / space) */
    feed(1, 0);
    key(SDLK_SPACE, 0);
    CHECK(rstate() == REC_PAUSED);
    click(HIT_TP, TP_PLAY);
    CHECK(rstate() == REC_RECORDING);

    /* 3 s of voice then 31 s of silence: auto-stop keeps 2 s of the silence;
     * the side is finished and Open in Review takes it there */
    int64_t voice_end = feed(3, 31) + REC_RATE;
    CHECK(A.cur == TAB_RECORD && rstate() == REC_OFF && A.has_pending);
    int64_t kept = abs_frames_of_pending();
    CHECK_NEAR((double)(kept - voice_end) / REC_RATE, REC_TAIL_S, 0.051);       /* 50 ms blocks */
    {
        char p[1100];
        app_path(&A, A.pending.path, p, sizeof p);
        CHECK(wav_bits(p) == 24);                                               /* the original: 24 bit */
    }
    A.ui.trace_on = 1;
    step();
    CHECK(A.ui.trace && strstr(A.ui.trace, "SIDE FINISHED") && strstr(A.ui.trace, "auto-stopped"));
    A.ui.trace_on = 0;
    click(RH_OPEN_REVIEW, 0);
    CHECK(A.cur == TAB_REVIEW);
    CHECK(wait_for(ready, WAIT_MS));
    CHECK(review_side_frames(&A) == kept && review_sample_rate(&A) == REC_RATE);
    /* what the graphs show is measured on the side when it is read: its frames (peak, loudness,
     * hiss), the hiss profile of its quietest stretches, the clicks the click tool finds */
    CHECK(wait_for(settled, WAIT_MS));
    {
        const meas_range *m = review_side_measure(&A);
        CHECK(m && m->peak_db > -40 && m->peak_db <= 0.01f && m->lufs > -70 && m->lufs < 0 && m->clipped >= 0);
        CHECK(m && m->floor_db < m->rms_db && m->floor_db > -200);
        CHECK(review_hiss_bins(&A) == 2049 && review_clicks_found(&A) >= 0);
    }

    /* quit and start again: the side is still waiting and REVIEW shows it */
    app_shutdown(&A);
    start_app();
    CHECK(A.has_pending && A.cur == TAB_LIBRARY);
    key(SDLK_3, 0);
    CHECK(wait_for(ready, WAIT_MS));
    CHECK(review_side_frames(&A) == kept);

    /* Discard asks (a second click); Esc keeps, the second click deletes the
     * file and the pending record */
    char orig[1100];
    app_path(&A, A.pending.path, orig, sizeof orig);
    step();
    click(VH_DISCARD, 0);
    CHECK(review_confirm(&A) == 2);
    key(SDLK_ESCAPE, 0);
    CHECK(review_confirm(&A) == 0 && A.has_pending && exists(orig));
    click(VH_DISCARD, 0);
    click(VH_DISCARD, 0);
    snprintf(gone_path, sizeof gone_path, "%s", orig);
    CHECK(!A.has_pending && !review_ready(&A) && wait_for(gone, WAIT_MS));
#ifndef _WIN32
    /* a file that cannot be deleted yet (here: its folder read-only, as Windows refuses an open file)
     * stays on the list and goes, with its folder, once it can */
    if (geteuid() != 0) {
        CHECK(SDL_CreateDirectory(ROOT "/held"));
        SDL_IOStream *io = SDL_IOFromFile(ROOT "/held/x.wav", "wb");
        CHECK(io && SDL_WriteU8(io, 1) && SDL_CloseIO(io));
        CHECK(chmod(ROOT "/held", 0500) == 0);
        app_remove_later(&A, ROOT "/held/x.wav");
        step();
        CHECK(exists(ROOT "/held/x.wav") && A.n_doomed == 1);
        CHECK(chmod(ROOT "/held", 0700) == 0);
        snprintf(gone_path, sizeof gone_path, "%s", ROOT "/held/x.wav");
        CHECK(wait_for(gone, WAIT_MS) && A.n_doomed == 0 && !exists(ROOT "/held"));
    }
#endif
    lib_pending pg;
    CHECK(lib_pending_get(A.lib, &pg) == TC_E_NOTFOUND);

    /* Ctrl+Q while recording asks once, then stops and keeps the side */
    key(SDLK_2, 0);
    CHECK(A.cur == TAB_RECORD && rstate() == REC_MONITORING);
    /* setup: the cassette is written to the tape, side and speed go with the recording */
    click(RH_TAPE, 0);                                         /* Alpha, on purpose: Record starts on a new tape */
    click(RH_CASSETTE, 2);                                     /* 90 min */
    click(RH_SIDE, 1);
    click(RH_SPEED, 1);
    lib_tape *tapes;
    size_t nt;
    CHECK(lib_tapes_list(A.lib, &tapes, &nt) == TC_OK && nt == 1 && !strcmp(tapes[0].cassette, "MC-90"));
    lib_tapes_free(tapes, nt);
    CHECK(has_hit(RH_DD_CHANNEL, 0));
    key(SDLK_R, 0);
    CHECK(rstate() == REC_RECORDING && A.pending.side == 'B' && A.pending.speed_cms < 1.5);
    CHECK(strstr(A.pending.path, "/side-B-") != NULL);
    CHECK(!has_hit(RH_CASSETTE, 0) && !has_hit(RH_TAPE, 0));     /* setup is locked while recording */
    CHECK(!has_hit(RH_DD_CHANNEL, 0));
    /* from a stereo input with the cable on the left: Auto takes the left
     * side at the first sound and says so beside the Channel drop-down */
    feed_left(2);
    {
        rec_status rs;
        recorder_status(A.rec, &rs);
        CHECK(rs.channel_fixed && rs.channel == REC_CH_LEFT);
    }
    A.ui.trace_on = 1;
    step();
    CHECK(A.ui.trace && strstr(A.ui.trace, "Auto \xC2\xB7 left"));
    A.ui.trace_on = 0;
    ctrl_q();
    CHECK(app_step(&A, 0) == 1 && !A.quit && rstate() == REC_RECORDING);
    ctrl_q();
    CHECK(app_step(&A, 0) == 0 && A.quit);
    CHECK(rstate() != REC_RECORDING && A.has_pending && abs_frames_of_pending() == 2 * REC_RATE);
    app_shutdown(&A);
    start_app();
    CHECK(A.has_pending);
    /* RECORD will not start another side while one waits */
    key(SDLK_2, 0);
    key(SDLK_R, 0);
    CHECK(rstate() == REC_OFF);
    key(SDLK_3, 0);
    CHECK(wait_for(ready, WAIT_MS) && review_side_frames(&A) == 2 * REC_RATE);
    app_path(&A, A.pending.path, orig, sizeof orig);
    step();
    click(VH_DISCARD, 0);
    click(VH_DISCARD, 0);
    CHECK(!A.has_pending && !exists(orig));

    /* import a WAV file (as the file dialog would deliver it): REVIEW finds the 3 notes;
     * with no tape chosen it would go onto a new one, so choose Alpha */
    record_select(&A, tape, 'A', 0);
    SDL_Event fe;
    SDL_zero(fe);
    fe.type = A.ev_file;
    fe.user.data1 = SDL_strdup(SIDE_WAV);
    push(&fe);
    CHECK(wait_for(ready, WAIT_MS));
    CHECK(A.cur == TAB_REVIEW && A.has_pending && A.pending.sample_rate == SR);
    {
        char p[1100];
        app_path(&A, A.pending.path, p, sizeof p);
        CHECK(wav_bits(p) == 16);                                  /* imports are copied as they were */
    }
    CHECK(review_sample_rate(&A) == SR && review_side_frames(&A) == 52 * SR);
    CHECK(review_note_count(&A) == 3);
    for (int k = 0; k < 3 && k < review_note_count(&A); k++) {
        const rv_note *n = review_note(&A, k);
        CHECK_NEAR((double)n->a / SR, 2 + 18 * k, 0.4);
        CHECK_NEAR((double)n->b / SR, 14 + 18 * k, 0.6);
        CHECK(n->keep && n->title == NULL);
    }
    CHECK(review_hum(&A) == 0);

    /* the Pause length knob: 9.5 s joins everything; a double click goes back
     * to the starting value (4 s) */
    step();
    knob_wheel(VH_KNOB, KN_PAUSE, 11);
    CHECK(wait_for(settled, WAIT_MS) && review_note_count(&A) == 1 && review_confirm(&A) == 0);
    CHECK(!review_split_is_start(&A));
    click_n(VH_KNOB, KN_PAUSE, 2);
    CHECK(wait_for(settled, WAIT_MS) && review_note_count(&A) == 3 && review_split_is_start(&A));

    /* a title being typed when a knob splits the side again goes to the note it was begun on, and
     * stays with it if a note still starts there; Enter then names nothing else */
    {
        int64_t a0 = review_note(&A, 0)->a;
        review_select(&A, 0);
        step();
        key(SDLK_E, 0);
        CHECK(A.text_input);
        text("Grandma");
        knob_wheel(VH_KNOB, KN_PAUSE, 11);
        CHECK(wait_for(settled, WAIT_MS) && review_note_count(&A) == 1 && review_note(&A, 0)->a == a0);
        CHECK(!A.text_input && review_note(&A, 0)->title && !strcmp(review_note(&A, 0)->title, "Grandma"));
        click_n(VH_KNOB, KN_PAUSE, 2);
        CHECK(wait_for(settled, WAIT_MS) && review_note_count(&A) == 3);
        CHECK(review_note(&A, 0)->title && !strcmp(review_note(&A, 0)->title, "Grandma") && !review_note(&A, 1)->title);
        /* begun on the second note, which the new split does not have: the first keeps its title */
        review_select(&A, 1);
        step();
        key(SDLK_E, 0);
        text("Letter");
        knob_wheel(VH_KNOB, KN_PAUSE, 11);
        CHECK(wait_for(settled, WAIT_MS) && review_note_count(&A) == 1 && !A.text_input);
        key(SDLK_RETURN, 0);
        CHECK(review_note(&A, 0)->title && !strcmp(review_note(&A, 0)->title, "Grandma"));
        click_n(VH_KNOB, KN_PAUSE, 2);
        CHECK(wait_for(settled, WAIT_MS) && review_note_count(&A) == 3 && !review_note(&A, 1)->title);
        /* the title is saved when the knob turns, not when the new split comes in: typing ends at
         * once, so the keys after the turn are not typed one moment and shortcuts the next */
        review_select(&A, 0);
        step();
        key(SDLK_E, 0);
        CHECK(A.text_input);
        text("Z");
        knob_wheel(VH_KNOB, KN_PAUSE, 1);
        CHECK(!A.text_input && review_note(&A, 0)->title && !strcmp(review_note(&A, 0)->title, "GrandmaZ"));
        CHECK(wait_for(settled, WAIT_MS) && review_note_count(&A) == 3);
        CHECK(review_note(&A, 0)->title && !strcmp(review_note(&A, 0)->title, "GrandmaZ"));
        click_n(VH_KNOB, KN_PAUSE, 2);
        CHECK(wait_for(settled, WAIT_MS) && review_note_count(&A) == 3);
        key(SDLK_E, 0);
        key(SDLK_BACKSPACE, 0);
        key(SDLK_RETURN, 0);
        CHECK(!A.text_input && review_note(&A, 0)->title && !strcmp(review_note(&A, 0)->title, "Grandma"));

        /* a click on a note's row, keep switch or label, when the notes changed since the frame it
         * was drawn in (a join earlier in the same batch of events), does nothing: its index may be
         * another note now */
        review_select(&A, 0);
        step();
        static const int ids[3] = { VH_KEEP, VH_ROW, VH_MARK };
        for (int k = 0; k < 3; k++) {
            const ui_hitbox *h = NULL;
            for (int i = 0; i < A.ui.n_hits && !h; i++)
                if (A.ui.hits[i].id == ids[k] && A.ui.hits[i].arg == 1) h = &A.ui.hits[i];
            CHECK(h != NULL);
            if (!h) continue;
            SDL_Event e;
            SDL_zero(e);
            e.type = SDL_EVENT_KEY_DOWN;
            e.key.key = SDLK_J;
            e.key.down = true;
            SDL_PushEvent(&e);                                  /* join the first two */
            SDL_zero(e);
            e.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
            e.button.button = SDL_BUTTON_LEFT;
            e.button.down = true;
            e.button.clicks = 1;
            e.button.x = win_px(h->x + h->w / 2);
            e.button.y = win_px(h->y + h->h / 2);
            SDL_PushEvent(&e);                                  /* on what was the second note */
            e.type = SDL_EVENT_MOUSE_BUTTON_UP;
            e.button.down = false;
            SDL_PushEvent(&e);
            step();
            CHECK(review_note_count(&A) == 2 && review_selected(&A) == 0);
            CHECK(review_note(&A, 0)->keep && review_note(&A, 1)->keep);
            click(VH_UNDO, 0);
            CHECK(wait_for(settled, WAIT_MS) && review_note_count(&A) == 3);
            review_select(&A, 0);
            step();
        }
        /* drawn again: the same click is on the second note */
        click(VH_KEEP, 1);
        CHECK(!review_note(&A, 1)->keep && review_note(&A, 0)->keep);
        click(VH_KEEP, 1);
        CHECK(review_note(&A, 1)->keep);
        key(SDLK_E, 0);                                         /* untitled again for what follows */
        keys(SDLK_BACKSPACE, 7);
        key(SDLK_RETURN, 0);
        CHECK(!review_note(&A, 0)->title);
    }

    /* a split that comes in while a title is typed (begun just after a split setting changed) leaves the
     * title box open with its text, on the note now there: the keys typed on go into the title, and
     * none of them is a shortcut ("w" would save the side) */
    {
        review_select(&A, 1);
        step();
        const ui_hitbox *h = NULL;
        for (int i = A.ui.n_hits - 1; i >= 0 && !h; i--)
            if (A.ui.hits[i].id == VH_SPLIT_OPT && A.ui.hits[i].arg == 1) h = &A.ui.hits[i];
        CHECK(h != NULL);
        if (h) {
            SDL_Event e;                                        /* "do not cut", E and the first letters: one batch */
            SDL_zero(e);
            e.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
            e.button.button = SDL_BUTTON_LEFT;
            e.button.down = true;
            e.button.clicks = 1;
            e.button.x = win_px(h->x + h->w / 2);
            e.button.y = win_px(h->y + h->h / 2);
            SDL_PushEvent(&e);
            e.type = SDL_EVENT_MOUSE_BUTTON_UP;
            e.button.down = false;
            SDL_PushEvent(&e);
            SDL_zero(e);
            e.type = SDL_EVENT_KEY_DOWN;
            e.key.key = SDLK_E;
            e.key.down = true;
            SDL_PushEvent(&e);
            SDL_zero(e);
            e.type = SDL_EVENT_TEXT_INPUT;
            e.text.text = "Gr";
            SDL_PushEvent(&e);
            step();
            CHECK(A.text_input);
            CHECK(wait_for(settled, WAIT_MS) && review_note_count(&A) == 1);
            CHECK(A.text_input && review_selected(&A) == 0);
            key(SDLK_W, 0);
            text("w");
            CHECK(A.cur == TAB_REVIEW && !review_working(&A) && A.text_input);
            key(SDLK_RETURN, 0);
            CHECK(!A.text_input && review_note(&A, 0)->title && !strcmp(review_note(&A, 0)->title, "Grw"));
            key(SDLK_E, 0);
            keys(SDLK_BACKSPACE, 3);
            key(SDLK_RETURN, 0);
            CHECK(!review_note(&A, 0)->title);
            click(VH_SPLIT_OPT, 1);
            CHECK(wait_for(settled, WAIT_MS) && review_note_count(&A) == 3 && review_split_is_start(&A));
        }

        /* the side read again under the title box (the waiting side changed): the letters typed
         * on at once are not shortcuts */
        int loop0 = review_loop(&A);
        key(SDLK_E, 0);
        text("a");
        CHECK(A.text_input);
        app_pending_reload(&A);
        step();
        CHECK(!A.text_input);
        key(SDLK_L, 0);
        key(SDLK_W, 0);
        CHECK(review_loop(&A) == loop0 && A.cur == TAB_REVIEW);
        CHECK(wait_for(ready, WAIT_MS) && wait_for(settled, WAIT_MS) && review_note_count(&A) == 3);

        /* a key held down: the one-time keys act once, moving along repeats */
        key(SDLK_HOME, 0);
        key_repeat(SDLK_L);
        key_repeat(SDLK_W);
        key_repeat(SDLK_X);
        CHECK(review_loop(&A) == loop0 && A.cur == TAB_REVIEW && review_note(&A, 0)->keep);
        key_repeat(SDLK_DOWN);
        key_repeat(SDLK_DOWN);
        CHECK(review_selected(&A) == 2);

        /* after a new split the selection stays at its place in the side (the line, in the third
         * note), not at its number */
        key(SDLK_RIGHT, 0);
        int64_t line = review_line(&A);
        CHECK(review_selected(&A) == 2 && line > review_note(&A, 2)->a);
        knob_wheel(VH_KNOB, KN_PAUSE, 11);
        CHECK(wait_for(settled, WAIT_MS) && review_note_count(&A) == 1);
        click_n(VH_KNOB, KN_PAUSE, 2);
        CHECK(wait_for(settled, WAIT_MS) && review_note_count(&A) == 3);
        CHECK(review_selected(&A) == 2 && review_line(&A) == line);

        /* Undo my cuts while a knob asks whether the cuts may go: it answers the question, and
         * the side is split with the knob's values */
        key(SDLK_HOME, 0);
        keys(SDLK_RIGHT, 3);
        key(SDLK_BACKSLASH, 0);
        CHECK(review_note_count(&A) == 4);
        knob_wheel(VH_KNOB, KN_PAUSE, 11);
        CHECK(review_confirm(&A) == 1 && review_note_count(&A) == 4);
        CHECK(!review_split_is_start(&A));                     /* the values asked about are shown */
        key(SDLK_U, 0);
        CHECK(review_confirm(&A) == 0);
        CHECK(wait_for(settled, WAIT_MS) && review_note_count(&A) == 1 && review_confirm(&A) == 0);
        click_n(VH_KNOB, KN_PAUSE, 2);
        CHECK(wait_for(settled, WAIT_MS) && review_note_count(&A) == 3 && review_split_is_start(&A));
        review_select(&A, 0);
        step();
    }

    /* the deck: speed, loop, zoom, 5 s back and on, the jog wheel */
    {
        step();
        knob_wheel(VH_KNOB, KN_SPEED, 5);
        CHECK_NEAR(review_speed(&A), 1.5, 1e-9);
        knob_wheel(VH_KNOB, KN_SPEED, -15);
        CHECK_NEAR(review_speed(&A), 0.5, 1e-9);
        click_n(VH_KNOB, KN_SPEED, 2);
        CHECK_NEAR(review_speed(&A), 1.0, 1e-9);
        CHECK(!review_loop(&A));
        key(SDLK_L, 0);
        CHECK(review_loop(&A));
        step();
        click(VH_LOOP, 0);
        CHECK(!review_loop(&A));

        key(SDLK_HOME, 0);
        int64_t l0 = review_line(&A);
        key(SDLK_PERIOD, 0);
        CHECK(review_line(&A) == l0 + 5 * SR);
        key(SDLK_COMMA, 0);
        CHECK(review_line(&A) == l0);
        step();
        click(VH_SEEK, 1);
        CHECK(review_line(&A) == l0 + 5 * SR);
        step();
        click(VH_SEEK, -1);
        CHECK(review_line(&A) == l0);
        knob_wheel(VH_JOG, 0, 2);                               /* half a second a notch */
        CHECK(review_line(&A) == l0 + SR);
        jog_drag(100);                                          /* 20 px a second */
        CHECK(review_line(&A) == l0 + 6 * SR);
        jog_drag(-120);
        CHECK(review_line(&A) == l0);

        /* the speed reaches the player */
        key(SDLK_RETURN, 0);
        CHECK(wait_for(playing, WAIT_MS));
        {
            /* playing, the jog wheel turns with the line: a turn is 10 s, as when it is dragged */
            step();
            int64_t p0 = review_line(&A);
            float t0 = review_jog(&A);
            for (Uint64 end = SDL_GetTicks() + 400; SDL_GetTicks() < end;) app_step(&A, 10);
            step();
            int64_t p1 = review_line(&A);
            double want = t0 + (double)(p1 - p0) / SR / 10;
            CHECK(playing() && p1 > p0);
            CHECK(turn_off(review_jog(&A), want) < 1e-4);
        }
        {
            /* reduce motion (Preferences): the wheel stands still while it plays */
            A.set.reduce_motion = 1;
            step();
            float t1 = review_jog(&A);
            int64_t q0 = review_line(&A);
            for (Uint64 end = SDL_GetTicks() + 300; SDL_GetTicks() < end;) app_step(&A, 10);
            step();
            CHECK(playing() && review_line(&A) > q0 && review_jog(&A) == t1);
            A.set.reduce_motion = 0;
        }
        knob_wheel(VH_KNOB, KN_SPEED, 2);
        CHECK_NEAR(player_speed(A.pl), 1.2, 1e-6);
        float jt = review_jog(&A);
        int64_t jl = review_line(&A);
        key(SDLK_PERIOD, 0);                                    /* on from where it plays */
        CHECK(player_state(A.pl) == PL_PLAYING && review_line(&A) >= l0 + 5 * SR - SR);
        {
            /* a seek turns the wheel as far as the line went */
            int64_t jl1 = review_line(&A);
            double want = jt + (double)(jl1 - jl) / SR / 10;
            CHECK(turn_off(review_jog(&A), want) < 1e-4);
        }
        click_n(VH_KNOB, KN_SPEED, 2);
        CHECK_NEAR(player_speed(A.pl), 1.0, 1e-6);
        key(SDLK_SPACE, 0);
        key(SDLK_HOME, 0);                                      /* stops */
        CHECK(!playing());

        /* zoom: + and - and the buttons; the wheel over the waveform moves along; a click gives
         * the frame of the zoomed view */
        CHECK(review_zoom(&A) == 1 && review_view_start(&A) == 0);
        key(SDLK_EQUALS, 0);
        CHECK(review_zoom(&A) == 2);
        step();
        click(VH_ZOOM, 1);
        CHECK(review_zoom(&A) == 4);
        /* in as far as a quarter of a second across (52 s at 16 kHz: 128 times, 0.41 s), not 16 */
        int mz = review_max_zoom(&A);
        {
            int64_t side = review_side_frames(&A);
            CHECK(mz == 128 && side / mz >= SR / 4 && side / (2 * mz) < SR / 4);
        }
        for (int k = 0; k < 12; k++) key(SDLK_PLUS, 0);
        CHECK(review_zoom(&A) == mz);                           /* no more */
        step();
        CHECK(!has_hit(VH_ZOOM, 1) && has_hit(VH_ZOOM, -1));
        /* the view's own peaks are read from the side (past what the kept ones show) */
        CHECK(wait_for(settled, WAIT_MS) && review_view_peaks(&A) == 1);
        for (int z = mz; z > 16; z /= 2) key(SDLK_MINUS, 0);
        CHECK(review_zoom(&A) == 16);
        key(SDLK_MINUS, 0);
        CHECK(review_zoom(&A) == 8);
        step();
        click(VH_ZOOM, -1);
        CHECK(review_zoom(&A) == 4);
        int64_t side = review_side_frames(&A), v0 = review_view_start(&A);
        CHECK(v0 >= 0 && v0 + side / 4 <= side);
        step();
        knob_wheel(VH_WAVE, 0, -3);                             /* the wheel down: on */
        CHECK(review_view_start(&A) > v0 || v0 + side / 4 == side);
        knob_wheel(VH_WAVE, 0, 30);
        CHECK(review_view_start(&A) == 0);
        step();
        click(VH_WAVE, 0);                                      /* the middle of the view */
        CHECK_NEAR((double)review_line(&A), (double)(review_view_start(&A) + side / 8), (double)side / 100);

        /* held and dragged, the line goes with the pointer; let go, it stays */
        {
            step();
            const ui_hitbox *w = hit_of(VH_WAVE, 0);
            CHECK(w != NULL);
            if (w) {
                float wx = w->x, ww = w->w, wy = w->y + w->h / 2;
                int64_t va = review_view_start(&A), vl = side / 4;
                mouse(1, wx + ww * 0.25f, wy);
                CHECK(review_dragging(&A));
                CHECK_NEAR((double)review_line(&A), (double)(va + vl / 4), (double)vl / 100);
                for (int k = 1; k <= 10; k++) mouse(-1, wx + ww * (0.25f + 0.05f * k), wy);
                CHECK_NEAR((double)review_line(&A), (double)(va + vl * 3 / 4), (double)vl / 100);
                CHECK(review_view_start(&A) == va && !playing());
                for (int i = 0; i < review_note_count(&A); i++)          /* the note under the line is chosen */
                    if (review_note(&A, i)->a <= review_line(&A) && review_line(&A) < review_note(&A, i)->b)
                        CHECK(review_selected(&A) == i);
                mouse(0, wx + ww * 0.75f, wy);
                CHECK(!review_dragging(&A) && !playing());
                CHECK_NEAR((double)review_line(&A), (double)(va + vl * 3 / 4), (double)vl / 100);

                /* dragged past the right edge and held: the view moves along at a steady speed, the
                 * line at its edge; back inside, it stops */
                step();
                va = review_view_start(&A);
                mouse(1, wx + ww * 0.5f, wy);
                mouse(-1, wx + ww * 0.8f, wy);
                mouse(-1, wx + ww + 30, wy);
                Uint64 t0 = SDL_GetTicks();
                for (Uint64 end = t0 + 500; SDL_GetTicks() < end;) app_step(&A, 10);
                double held = (double)(SDL_GetTicks() - t0) / 1000;
                int64_t moved = review_view_start(&A) - va;
                CHECK(moved > 0);
                /* 0.6 views a second (a frame's step is at most 50 ms: a slow machine moves it less) */
                CHECK(moved <= (int64_t)(0.6 * (held + 0.1) * (double)vl) + 1);
                CHECK(review_line(&A) >= review_view_start(&A) + vl - vl / 50 && review_line(&A) < review_view_start(&A) + vl);
                mouse(-1, wx + ww * 0.5f, wy);
                int64_t v1 = review_view_start(&A);
                for (Uint64 end = SDL_GetTicks() + 100; SDL_GetTicks() < end;) app_step(&A, 10);
                CHECK(review_view_start(&A) == v1);
                mouse(0, wx + ww * 0.5f, wy);
                CHECK(!review_dragging(&A));

                /* a click near the edge without a drag does not move the view */
                step();
                v1 = review_view_start(&A);
                mouse(1, wx + 4, wy);
                for (Uint64 end = SDL_GetTicks() + 100; SDL_GetTicks() < end;) app_step(&A, 10);
                mouse(0, wx + 4, wy);
                CHECK(review_view_start(&A) == v1);
            }
        }
        key(SDLK_MINUS, 0);
        key(SDLK_MINUS, 0);
        CHECK(review_zoom(&A) == 1 && review_view_start(&A) == 0);

        /* a pinch and Ctrl+wheel zoom by any amount around the pointer: the time under it stays
         * under it; Shift+wheel, a sideways swipe and the wheel move along in proportion */
        {
            step();
            const ui_hitbox *w0 = hit_of(VH_WAVE, 0);
            CHECK(w0 != NULL);
            if (w0) {
                const ui_hitbox w = *w0;
                float px = w.x + 1 + (w.w - 2) * 0.3f, wy = w.y + w.h / 2;
                double px_frames = (double)side / (w.w - 2);           /* a pixel at 1x */
                pointer_to(px, wy);
                double t0 = frame_under(&w, px);
                for (int k = 0; k < 10; k++) pinch(1.1f);
                double z = review_zoom(&A);
                CHECK_NEAR(z, pow(1.1, 10), 0.01);
                CHECK_NEAR(frame_under(&w, px), t0, px_frames / z);   /* within a pixel */
                CHECK(drawn("2.6" "\xC3\x97"));                     /* the readout: 2.6x */
                /* out again, as far as it goes: the whole side */
                for (int k = 0; k < 20; k++) pinch(0.9f);
                CHECK(review_zoom(&A) == 1 && review_view_start(&A) == 0);
                /* outside the editor (over the notes) a pinch does nothing */
                const ui_hitbox *row = hit_of(VH_ROW, 0);
                CHECK(row != NULL);
                if (row) {
                    pointer_to(row->x + row->w / 2, row->y + row->h / 2);
                    pinch(1.5f);
                    CHECK(review_zoom(&A) == 1);
                    int top0 = review_selected(&A);
                    wheel_at(row->x + row->w / 2, row->y + row->h / 2, 0, 1, SDL_KMOD_LCTRL);   /* nor Ctrl+wheel */
                    CHECK(review_zoom(&A) == 1 && review_selected(&A) == top0);
                }

                /* Ctrl+wheel: a mouse notch by the square root of 2, a touchpad's small turns in
                 * proportion; around the pointer, also over the ruler under the sound */
                float px2 = w.x + 1 + (w.w - 2) * 0.7f;
                wheel_at(px2, wy, 0, 1, SDL_KMOD_LCTRL);
                CHECK_NEAR(review_zoom(&A), sqrt(2.0), 1e-6);
                CHECK(drawn("1.4" "\xC3\x97"));
                double t1 = frame_under(&w, px2);
                wheel_at(px2, wy, 0, 1, SDL_KMOD_LCTRL);
                CHECK_NEAR(review_zoom(&A), 2, 1e-9);
                CHECK_NEAR(frame_under(&w, px2), t1, px_frames / 2);
                double t2 = frame_under(&w, px2);
                float ruler_y = w.y + w.h + 6;
                for (int k = 0; k < 20; k++) wheel_at(px2, ruler_y, 0, 0.1f, SDL_KMOD_LCTRL);
                CHECK_NEAR(review_zoom(&A), 4, 1e-3);
                CHECK_NEAR(frame_under(&w, px2), t2, px_frames / 4);
                wheel_at(px2, wy, 0, -0.5f, SDL_KMOD_LCTRL);              /* a touchpad turn back */
                CHECK_NEAR(review_zoom(&A), 4 * pow(2, -0.25), 1e-3);
                for (int k = 0; k < 40; k++) wheel_at(px2, wy, 0, 1, SDL_KMOD_LCTRL);
                CHECK(review_zoom(&A) == review_max_zoom(&A));          /* no further than + goes */

                /* the view's own peaks are read once a pinch has stopped, not on every step of it;
                 * a small pinch within what was read reads nothing new */
                key(SDLK_MINUS, 0);
                key(SDLK_MINUS, 0);
                key(SDLK_MINUS, 0);
                key(SDLK_MINUS, 0);                                     /* 8x */
                CHECK(review_zoom(&A) == 8);
                pointer_to(px, wy);
                for (int k = 0; k < 8; k++) pinch(1.25f);               /* about 48x */
                CHECK(review_view_peaks(&A) == 0);                      /* not yet: the fingers may go on */
                CHECK(wait_for(view_peaks_read, WAIT_MS));
                pinch(1.1f);
                CHECK(review_view_peaks(&A) == 1);                      /* the same read covers it */
                key(SDLK_PLUS, 0);                                      /* a key: twice, from any zoom */
                CHECK_NEAR(review_zoom(&A), 2 * 1.1 * pow(1.25, 8) * 8, 0.05);

                /* along the side: Shift+wheel and a sideways swipe; the wheel as it is; ends hold */
                while (review_zoom(&A) > 4) key(SDLK_MINUS, 0);
                z = review_zoom(&A);
                int64_t vl = (int64_t)((double)side / z);
                for (int k = 0; k < 200; k++) wheel_at(px, wy, -0.5f, 0, SDL_KMOD_NONE);
                CHECK(review_view_start(&A) == 0);
                for (int k = 0; k < 400; k++) wheel_at(px, ruler_y, 0.5f, 0, SDL_KMOD_NONE);
                CHECK(review_view_start(&A) == side - vl);
                for (int k = 0; k < 400; k++) wheel_at(px, wy, 0, 0.5f, SDL_KMOD_NONE);   /* the wheel up: back */
                CHECK(review_view_start(&A) == 0);
                wheel_at(px, wy, 0, -1, SDL_KMOD_LSHIFT);               /* Shift + the wheel down: later */
                CHECK_NEAR((double)review_view_start(&A), (double)(vl / 8), 2);
                wheel_at(px, wy, 0, 1, SDL_KMOD_LSHIFT);
                CHECK(review_view_start(&A) == 0);
                for (int k = 0; k < 10; k++) wheel_at(px, wy, 0.1f, 0, SDL_KMOD_NONE);    /* a swipe to the right */
                CHECK_NEAR((double)review_view_start(&A), (double)(vl / 8), 10);
                int64_t v1 = review_view_start(&A);
                for (int k = 0; k < 5; k++) wheel_at(px, wy, 0, 0.1f, SDL_KMOD_NONE);     /* the wheel up, a touchpad */
                CHECK(review_view_start(&A) < v1 && review_view_start(&A) > 0);
                CHECK(review_zoom(&A) == z);                            /* moving along does not zoom */
                printf("pinch and Ctrl+wheel zoom: around the pointer within a pixel; along the side at %.2fx\n", z);
            }
            key(SDLK_MINUS, 0);
            key(SDLK_MINUS, 0);
            key(SDLK_MINUS, 0);
            CHECK(review_zoom(&A) == 1 && review_view_start(&A) == 0);
        }

        /* a click while a note plays: it plays on from there, in another note or the same one;
         * between notes it stops; paused, a click does not start it */
        {
            CHECK(review_note_count(&A) == 3);
            key(SDLK_HOME, 0);
            key(SDLK_RETURN, 0);
            CHECK(wait_for(playing, WAIT_MS));
            step();
            const ui_hitbox *w = hit_of(VH_WAVE, 0);
            CHECK(w != NULL);
            if (w) {
                float y = w->y + w->h / 2;
                const rv_note *n1 = review_note(&A, 1);
                int64_t f = n1->a + (n1->b - n1->a) / 2;
                click_at(wave_x_of(w, f), y);
                CHECK(review_selected(&A) == 1 && !review_dragging(&A));
                CHECK(wait_for(playing, WAIT_MS));
                step();
                CHECK(review_line(&A) >= f - SR / 10 && review_line(&A) < f + SR);
                int64_t g = n1->a + (n1->b - n1->a) / 4;                /* back in the same note */
                w = hit_of(VH_WAVE, 0);
                click_at(wave_x_of(w, g), y);
                CHECK(playing() && review_selected(&A) == 1);
                step();
                CHECK(review_line(&A) >= g - SR / 10 && review_line(&A) < g + SR);
                int64_t gap = (review_note(&A, 1)->b + review_note(&A, 2)->a) / 2;
                w = hit_of(VH_WAVE, 0);
                click_at(wave_x_of(w, gap), y);
                CHECK(!playing());
                CHECK_NEAR((double)review_line(&A), (double)gap, (double)SR / 10);

                key(SDLK_RETURN, 0);                                    /* note 2 (the chosen one) */
                CHECK(wait_for(playing, WAIT_MS));
                key(SDLK_SPACE, 0);
                CHECK(!playing());
                step();
                const rv_note *n2 = review_note(&A, 2);
                w = hit_of(VH_WAVE, 0);
                click_at(wave_x_of(w, n2->a + (n2->b - n2->a) / 2), y);
                CHECK(!playing() && review_selected(&A) == 2);
                for (Uint64 end = SDL_GetTicks() + 100; SDL_GetTicks() < end;) app_step(&A, 10);
                CHECK(!playing());
            }
            review_select(&A, 0);
            step();
        }
    }

    /* where a note starts and ends, the cut next to the line, Split again, Keep all and Drop all */
    {
        key(SDLK_HOME, 0);
        int64_t a0 = review_note(&A, 0)->a, b0 = review_note(&A, 0)->b;
        CHECK(!has_hit(VH_START_HERE, 0));                      /* no line yet */
        key(SDLK_PERIOD, 0);
        step();
        CHECK(has_hit(VH_START_HERE, 0) && has_hit(VH_END_HERE, 0) && !has_hit(VH_UNDO, 0));
        click(VH_START_HERE, 0);
        CHECK(review_note(&A, 0)->a == a0 + 5 * SR && review_note(&A, 0)->b == b0 && review_note_count(&A) == 3);
        step();
        CHECK(has_hit(VH_UNDO, 0));                             /* a hand cut now */
        key(SDLK_PERIOD, 0);                                    /* 10 s into the side's note */
        key(SDLK_RIGHTBRACKET, 0);
        CHECK(review_note(&A, 0)->b == a0 + 10 * SR);
        key(SDLK_LEFTBRACKET, 0);                               /* the same place: nothing */
        key(SDLK_COMMA, 0);
        key(SDLK_COMMA, 0);                                     /* before the start: 0.5 s long needs room */
        key(SDLK_RIGHTBRACKET, 0);
        CHECK(review_note(&A, 0)->b == a0 + 10 * SR);           /* refused: the end would be before the start */
        CHECK(strstr(review_message(&A), "0.5 s") != NULL);
        step();
        click(VH_UNDO, 0);
        CHECK(wait_for(settled, WAIT_MS) && review_note_count(&A) == 3);
        CHECK(review_note(&A, 0)->a == a0 && review_note(&A, 0)->b == b0);

        /* cut at 7 s into the note, then move that cut 0.5 s: both notes move with it */
        key(SDLK_HOME, 0);
        key(SDLK_PERIOD, 0);
        int64_t cut = review_note(&A, 0)->a + 5 * SR;
        key(SDLK_BACKSLASH, SDL_KMOD_LSHIFT);
        CHECK(review_note_count(&A) == 4 && review_selected(&A) == 1 && review_note(&A, 1)->a == cut);
        key(SDLK_PERIOD, SDL_KMOD_LSHIFT);                      /* > */
        CHECK(review_note(&A, 0)->b == cut + SR / 2 && review_note(&A, 1)->a == cut + SR / 2);
        key(SDLK_COMMA, SDL_KMOD_LSHIFT);
        key(SDLK_COMMA, SDL_KMOD_LSHIFT);
        CHECK(review_note(&A, 0)->b == cut - SR / 2 && review_note(&A, 1)->a == cut - SR / 2);
        step();
        click(VH_NUDGE, 1);
        CHECK(review_note(&A, 0)->b == cut && review_note(&A, 1)->a == cut);
        step();
        click(VH_NUDGE, -1);
        CHECK(review_note(&A, 1)->a == cut - SR / 2);

        /* Keep all, Drop all */
        step();
        click(VH_KEEP_ALL, 0);
        for (int k = 0; k < review_note_count(&A); k++) CHECK(!review_note(&A, k)->keep);
        step();
        CHECK(!has_hit(VH_KEEP_ALL, 0) && has_hit(VH_KEEP_ALL, 1));
        click(VH_KEEP_ALL, 1);
        for (int k = 0; k < review_note_count(&A); k++) CHECK(review_note(&A, k)->keep);

        /* Split again asks for a second click, then drops the cuts */
        step();
        click(VH_AGAIN, 0);
        CHECK(review_confirm(&A) == 3 && review_note_count(&A) == 4);
        key(SDLK_ESCAPE, 0);
        CHECK(review_confirm(&A) == 0);
        step();
        click(VH_AGAIN, 0);
        CHECK(review_confirm(&A) == 3);
        step();
        click(VH_AGAIN, 0);
        CHECK(wait_for(settled, WAIT_MS) && review_note_count(&A) == 3 && review_confirm(&A) == 0);
        CHECK(review_note(&A, 0)->a == a0 && review_note(&A, 0)->b == b0);
        step();
        CHECK(!has_hit(VH_UNDO, 0));
    }

    /* the knobs of the cleaning: each switches its step on and changes the value (wheel), a double
     * click goes back to the starting value; Keep as starting values and the Reset take them all */
    {
        static const struct {
            int arg, notches;
            const char *name;
        } kn[] = { { KN_LEVEL, 3, "level" }, { KN_HUM, -2, "hum" }, { KN_LOWCUT, 3, "low cut" },
                   { KN_HIGHCUT, 2, "high cut" }, { KN_CLARITY, 2, "clarity" }, { KN_CLICK, 3, "clicks" },
                   { KN_GATE, 2, "gate" } };
        const clean_settings *c = review_clean(&A);
        CHECK(c && !c->lowcut_on && !c->highcut_on && !c->clarity_on && !c->click_on && !c->gate_on);
        for (int k = 0; k < 7; k++) {
            step();
            knob_wheel(VH_KNOB, kn[k].arg, kn[k].notches);
            CHECK(wait_for(settled, WAIT_MS));
        }
        CHECK(c->level_on && c->hum_on && c->lowcut_on && c->highcut_on && c->clarity_on && c->click_on && c->gate_on);
        CHECK_NEAR(c->level_db, CLEAN_LEVEL_DEF + 3 * CLEAN_LEVEL_STEP, 1e-6);
        CHECK(c->hum_strength == CLEAN_HUM_DEF - 2 * CLEAN_HUM_STEP);
        CHECK(c->lowcut_hz == CLEAN_LOWCUT_DEF + 3 * CLEAN_LOWCUT_STEP);
        CHECK(c->highcut_hz == CLEAN_HIGHCUT_DEF + 2 * CLEAN_HIGHCUT_STEP);
        CHECK_NEAR(c->clarity_db, CLEAN_CLARITY_DEF + 2 * CLEAN_CLARITY_STEP, 1e-6);
        CHECK(c->click_strength == CLEAN_CLICK_DEF + 3 * CLEAN_CLICK_STEP);
        CHECK_NEAR(c->gate_db, CLEAN_GATE_DEF + 2 * CLEAN_GATE_STEP, 1e-6);
        CHECK(!review_clean_is_start(&A));
        /* a change makes the cleaned preview again */
        review_set_cleaned(&A, 1);
        CHECK(wait_for(preview_ready, WAIT_MS));
        /* Keep as starting values: all of it */
        step();
        click(VH_CLEAN_KEEP, 0);
        CHECK(review_clean_is_start(&A));
        const clean_start *st = &A.set.clean;
        CHECK(st->lowcut && st->lowcut_hz == c->lowcut_hz && st->highcut && st->highcut_hz == c->highcut_hz);
        CHECK(st->clarity && st->click && st->click_strength == c->click_strength && st->gate);
        CHECK(st->hum_strength == c->hum_strength && fabs(st->level_db - c->level_db) < 1e-9);
        CHECK(fabs(st->gate_db - c->gate_db) < 1e-9 && fabs(st->clarity_db - c->clarity_db) < 1e-9);
        /* the switches and a double click */
        step();
        click(VH_LOWCUT, 0);
        CHECK(!c->lowcut_on && c->lowcut_hz == CLEAN_LOWCUT_DEF + 3 * CLEAN_LOWCUT_STEP && !review_clean_is_start(&A));
        step();
        click(VH_GATE, 0);
        click(VH_CLICK, 0);
        click(VH_HIGHCUT, 0);
        click(VH_CLARITY, 0);
        CHECK(!c->gate_on && !c->click_on && !c->highcut_on && !c->clarity_on);
        step();
        click(VH_LOWCUT, 0);
        for (int k = 0; k < 7; k++) {
            step();
            click_n(VH_KNOB, kn[k].arg, 2);
        }
        CHECK(wait_for(settled, WAIT_MS));
        CHECK(c->lowcut_on && c->lowcut_hz == CLEAN_LOWCUT_DEF + 3 * CLEAN_LOWCUT_STEP && review_clean_is_start(&A));
        /* Preferences' Reset takes the starting values back to the defaults; the side follows */
        settings_reset_split_clean(&A.set);
        review_starting_values(&A);
        CHECK(!c->lowcut_on && c->lowcut_hz == CLEAN_LOWCUT_DEF && !c->highcut_on && c->highcut_hz == CLEAN_HIGHCUT_DEF);
        CHECK(!c->clarity_on && fabs(c->clarity_db - CLEAN_CLARITY_DEF) < 1e-9 && !c->click_on);
        CHECK(c->click_strength == CLEAN_CLICK_DEF && !c->gate_on && fabs(c->gate_db - CLEAN_GATE_DEF) < 1e-9);
        CHECK(c->hum_strength == CLEAN_HUM_DEF && fabs(c->level_db - CLEAN_LEVEL_DEF) < 1e-9);
        CHECK(review_clean_is_start(&A));
        review_set_cleaned(&A, 0);
        CHECK(wait_for(settled, WAIT_MS));
    }

    /* Auto: the knobs show what it chose for this side (measured when the side was read), the
     * line under the presets says so; a knob turned by hand is Custom, Auto again puts it back */
    {
        step();
        click(VH_PRESET, CLEAN_PRESET_AUTO);
        CHECK(wait_for(settled, WAIT_MS));
        const clean_auto_meas *m = review_auto_meas(&A);
        const clean_settings *c = review_clean(&A);
        CHECK(m && review_clean_preset(&A) == CLEAN_PRESET_AUTO);
        clean_settings want = *c;
        if (m) clean_auto(&want, m);
        CHECK(!memcmp(&want, c, sizeof want) && c->level_on && !c->gate_on && !c->clarity_on);
        if (m) printf("auto on the side: %.1f dB over the hiss, rumble %.1f dB, top %.1f dB, %.1f clicks a minute -> "
                      "hiss %d %d, hum %d, low cut %d, high cut %d, clicks %d %d\n", m->speech_db - m->hiss_db,
                      m->rumble_db, m->top_db, m->clicks_min, c->hiss_on, c->hiss_strength, c->hum_on, c->lowcut_on,
                      c->highcut_on, c->click_on, c->click_strength);
        /* the synthetic side: voice 30 dB and more over hiss at -60 dBFS, no hum, no rumble, no clicks */
        CHECK(!c->hum_on && !c->lowcut_on && !c->click_on);
        char v[32];
        snprintf(v, sizeof v, "%d %%\n", c->hiss_strength);           /* the Hiss knob's value */
        A.ui.trace_on = 1;
        step();
        CHECK(A.ui.trace && strstr(A.ui.trace, v) && strstr(A.ui.trace, c->hiss_on ? "hiss " : "hiss off"));
        A.ui.trace_on = 0;
        int hiss = c->hiss_strength;
        knob_wheel(VH_KNOB, KN_STRENGTH, hiss >= 60 ? -1 : 1);
        CHECK(wait_for(settled, WAIT_MS));
        CHECK(review_clean_preset(&A) < 0 && c->hiss_on && c->hiss_strength != hiss);
        step();
        click(VH_PRESET, CLEAN_PRESET_AUTO);
        CHECK(review_clean_preset(&A) == CLEAN_PRESET_AUTO && c->hiss_strength == hiss);
        step();
        click(VH_PRESET, CLEAN_PRESET_LIGHT);                /* the starting values the later checks expect */
        CHECK(review_clean_preset(&A) == CLEAN_PRESET_LIGHT && review_clean_is_start(&A));
        CHECK(wait_for(settled, WAIT_MS));
    }

    /* cut the first note 6 s in */
    key(SDLK_HOME, 0);
    keys(SDLK_RIGHT, 6);
    int64_t a0 = review_note(&A, 0)->a, cut = a0 + 6 * SR;
    key(SDLK_BACKSLASH, SDL_KMOD_LSHIFT);                       /* | */
    CHECK(review_note_count(&A) == 4 && review_selected(&A) == 1);
    CHECK(review_note(&A, 0)->b == cut && review_note(&A, 1)->a == cut);

    /* with a hand cut, a new split value asks first; Esc and "Keep my cuts" keep them */
    step();
    knob_wheel(VH_KNOB, KN_PAUSE, 11);
    CHECK(review_confirm(&A) == 1);
    key(SDLK_ESCAPE, 0);
    CHECK(wait_for(settled, WAIT_MS) && review_confirm(&A) == 0 && review_note_count(&A) == 4);
    step();
    click(VH_SPLIT_OPT, 0);
    CHECK(review_confirm(&A) == 1);
    step();
    click(VH_RESPLIT, 0);
    CHECK(wait_for(settled, WAIT_MS) && review_confirm(&A) == 0 && review_note_count(&A) == 4);

    /* Undo my cuts goes back to what the split found; the cut again */
    step();
    click(VH_UNDO, 0);
    CHECK(wait_for(settled, WAIT_MS) && review_note_count(&A) == 3);
    key(SDLK_HOME, 0);
    keys(SDLK_RIGHT, 6);
    step();
    click(VH_CUT, 0);
    CHECK(review_note_count(&A) == 4 && review_note(&A, 0)->b == cut && review_selected(&A) == 1);

    /* join the second half with the next note */
    int64_t b2 = review_note(&A, 2)->b;
    review_select(&A, 1);
    step();
    click(VH_JOIN, 0);
    CHECK(review_note_count(&A) == 3 && review_note(&A, 1)->a == cut && review_note(&A, 1)->b == b2);

    /* rename two notes in a row (Tab goes on to the next title) */
    key(SDLK_HOME, 0);
    key(SDLK_E, 0);
    CHECK(A.text_input);
    text(RU_TITLE);
    key(SDLK_TAB, 0);
    CHECK(review_selected(&A) == 1 && A.text_input);
    text("Second part");
    key(SDLK_RETURN, 0);
    CHECK(!A.text_input);
    CHECK(review_note(&A, 0)->title && !strcmp(review_note(&A, 0)->title, RU_TITLE));
    CHECK(review_note(&A, 1)->title && !strcmp(review_note(&A, 1)->title, "Second part"));

    /* drop the last note (its keep switch) */
    step();
    click(VH_KEEP, 2);
    CHECK(!review_note(&A, 2)->keep);
    /* a title typed in the table */
    key(SDLK_END, 0);
    step();
    click(VH_TITLE, 2);
    CHECK(A.text_input && review_selected(&A) == 2);
    text("Dropped");
    key(SDLK_RETURN, 0);
    CHECK(review_note(&A, 2)->title && !strcmp(review_note(&A, 2)->title, "Dropped"));

    /* Cleaned: the preview of the selected note is made on the worker, then it plays */
    key(SDLK_HOME, 0);
    step();
    click(VH_VERSION, 1);
    CHECK(wait_for(preview_ready, WAIT_MS));
    key(SDLK_RETURN, 0);
    CHECK(wait_for(playing, WAIT_MS));
    CHECK_NEAR(player_len(A.pl), (double)(cut - a0) / SR, 0.01);
    key(SDLK_SPACE, 0);
    CHECK(player_state(A.pl) == PL_PAUSED);
    key(SDLK_DOWN, 0);                                          /* note 2's preview too */
    CHECK(wait_for(preview_ready, WAIT_MS));
    key(SDLK_HOME, 0);
    CHECK(preview_ready());

    int64_t na = review_note(&A, 0)->a, nb = review_note(&A, 0)->b;
    int64_t ma = review_note(&A, 1)->a, mb = review_note(&A, 1)->b;
    char stem[800], note1[1100], note2[1100], dir[1100];
    snprintf(stem, sizeof stem, "%s", A.pending.path);
    stem[strlen(stem) - strlen("-original.wav")] = 0;
    char rel[900];
    snprintf(rel, sizeof rel, "%s-note-01.wav", stem);
    app_path(&A, rel, note1, sizeof note1);
    snprintf(rel, sizeof rel, "%s-note-02.wav", stem);
    app_path(&A, rel, note2, sizeof note2);
    app_path(&A, A.pending.path, orig, sizeof orig);
    char pend_rel[900];
    snprintf(pend_rel, sizeof pend_rel, "%s", A.pending.path);

    /* a save that fails half way (note 2's name is taken by a folder) leaves
     * nothing behind and keeps the side waiting */
    CHECK(SDL_CreateDirectory(note2));
    step();
    click(VH_SAVE, 0);
    CHECK(wait_for(settled, WAIT_MS));
    CHECK(A.cur == TAB_REVIEW && A.has_pending && strstr(review_message(&A), "could not save") != NULL);
    CHECK(!exists(note1));
    lib_note *notes;
    size_t nn;
    CHECK(lib_notes_of_tape(A.lib, tape, &notes, &nn) == TC_OK && nn == 0);
    lib_notes_free(notes, nn);
    SDL_RemovePath(note2);

    /* save: two kept notes, cleaned files, the pending side gone, LIBRARY on the tape */
    key(SDLK_W, 0);
    CHECK(wait_for(in_library, WAIT_MS));
    CHECK(!A.has_pending && lib_pending_get(A.lib, &pg) == TC_E_NOTFOUND);
    CHECK(lib_notes_of_tape(A.lib, tape, &notes, &nn) == TC_OK && nn == 2);
    if (nn == 2) {
        CHECK(!strcmp(notes[0].title, RU_TITLE) && !strcmp(notes[1].title, "Second part"));
        CHECK(notes[0].start_frame == na && notes[0].end_frame == nb);
        CHECK(notes[1].start_frame == ma && notes[1].end_frame == mb);
        CHECK(notes[0].sample_rate == SR && notes[0].side == 'A');
        CHECK(!strcmp(notes[0].original_path, pend_rel) && !strcmp(notes[1].original_path, pend_rel));
        CHECK(notes[0].cleaned_path && strstr(notes[0].cleaned_path, "-note-01.wav"));
        CHECK(notes[1].cleaned_path && strstr(notes[1].cleaned_path, "-note-02.wav"));
        CHECK(wav_frames(note1) == nb - na);                      /* no speed change: same length */
        CHECK(wav_frames(note2) == mb - ma);
        libscreen *ls = A.state[TAB_LIBRARY];
        CHECK(ls->view == LV_TAPE && ls->view_tape == tape);
        CHECK(ls->n_notes == 2 && ls->notes[ls->cur].id == notes[0].id);
    }
    lib_notes_free(notes, nn);
    CHECK(exists(orig));                                          /* the original stays */
    int previews = 0;
    snprintf(dir, sizeof dir, "%s", orig);
    *strrchr(dir, '/') = 0;
    SDL_EnumerateDirectory(dir, count_previews, &previews);
    CHECK(previews == 0);
    key(SDLK_3, 0);
    CHECK(A.cur == TAB_REVIEW && !review_ready(&A));              /* nothing waits any more */

    /* a library from before 24-bit originals: a side recorded as 16 bit that
     * was never closed (its header unpatched) still opens in Review */
    {
        char old_rel[200], old_abs[1100];
        snprintf(old_rel, sizeof old_rel, "audio/tape-%lld/side-B-20250101-120000-original.wav", (long long)tape);
        app_path(&A, old_rel, old_abs, sizeof old_abs);
        int64_t n = 20 * REC_RATE;
        float *x = calloc((size_t)n, sizeof *x);
        add_noise(x, 0, n, -60);
        add_voice(x, REC_RATE, 2, 8, 0.3);
        add_voice(x, REC_RATE, 12, 18, 0.3);
        CHECK(wav_write(old_abs, x, n, REC_RATE) == TC_OK);        /* 16 bit, as before */
        free(x);
        FILE *f = fopen(old_abs, "r+b");                            /* sizes 0: never closed */
        CHECK(f != NULL);
        if (f) {
            unsigned char zero[4] = { 0 };
            fseek(f, 4, SEEK_SET);
            fwrite(zero, 1, 4, f);
            fseek(f, 40, SEEK_SET);
            fwrite(zero, 1, 4, f);
            fclose(f);
        }
        CHECK(wav_bits(old_abs) == 16);
        lib_pending op = { tape, 'B', 2.4, old_rel, REC_RATE, 0 };
        CHECK(lib_pending_set(A.lib, &op) == TC_OK);
        A.set.clean.auto_on = 1;                                    /* Auto kept: this side is measured for it */
        app_pending_reload(&A);
        key(SDLK_3, 0);
        CHECK(wait_for(ready, WAIT_MS));
        CHECK(review_sample_rate(&A) == REC_RATE && review_side_frames(&A) == n && review_note_count(&A) == 2);
        {
            const clean_auto_meas *m = review_auto_meas(&A);
            clean_settings want = *review_clean(&A);
            if (m) clean_auto(&want, m);
            CHECK(m && review_clean_preset(&A) == CLEAN_PRESET_AUTO && review_clean_is_start(&A) &&
                  !memcmp(&want, review_clean(&A), sizeof want));
        }
        A.set.clean.auto_on = 0;
        step();
        click(VH_DISCARD, 0);
        click(VH_DISCARD, 0);
        CHECK(!A.has_pending && !exists(old_abs));
    }

    /* Format FLAC at Save: a side recorded (as WAV, as always) and kept as a
     * FLAC of its depth, read back equal; the WAV goes */
    key(SDLK_2, 0);
    record_select(&A, tape, 'A', 0);
    CHECK(A.cur == TAB_RECORD && rstate() == REC_MONITORING);
    key(SDLK_R, 0);
    CHECK(rstate() == REC_RECORDING && A.pending.path && strstr(A.pending.path, "-original.wav"));
    char wrel[600], wabs[1100], frel[600], fabs_[1100];
    snprintf(wrel, sizeof wrel, "%s", A.pending.path ? A.pending.path : "");
    app_path(&A, wrel, wabs, sizeof wabs);
    snprintf(frel, sizeof frel, "%.*s-original.flac", (int)(strlen(wrel) - strlen("-original.wav")), wrel);
    app_path(&A, frel, fabs_, sizeof fabs_);
    feed(7, 4);
    feed(7, 31);                                                   /* the auto-stop */
    CHECK(rstate() == REC_OFF && A.has_pending && file_format(wabs) == AF_WAV && wav_bits(wabs) == 24);
    float *ref = NULL;
    int64_t nref = 0;
    CHECK(wav_read(wabs, &ref, &nref, NULL) == TC_OK && nref > 15 * REC_RATE);
    click(RH_OPEN_REVIEW, 0);
    CHECK(A.cur == TAB_REVIEW && wait_for(ready, WAIT_MS) && review_note_count(&A) == 2);

    /* the bar at the smallest window: every style, Normal and Biggest, Discard asking */
    app_shutdown(&A);
    start_app_at(1100, 700);
    key(SDLK_3, 0);
    CHECK(wait_for(ready, WAIT_MS));
    for (int st = 0; st < STYLE_COUNT; st++)
        for (int sz = 0; sz <= 2; sz += 2) {
            app_set_style(&A, st);
            app_set_size(&A, sz);
            for (int ask = 0; ask < 2; ask++) {
                if (ask) click(VH_DISCARD, 0);
                step();
                char where[64];
                snprintf(where, sizeof where, "1100 x 700 (logical %.0f x %.0f), style %d, size %d%s", A.lw, A.lh, st, sz, ask ? ", asking" : "");
                check_bar(where);
                key(SDLK_PERIOD, 0);                    /* a line, for Start here and End here */
                step();
                check_deck(where);                      /* side by side, or tab by tab (narrow or low) */
            }
            key(SDLK_ESCAPE, 0);
            CHECK(review_confirm(&A) == 0 && A.has_pending);
            /* the Save options panel with each format chosen: in the window, nothing outside it */
            for (int f = 0; f < store_count(); f++) {
                open_save();
                panel_row(f);
                step();
                char where[64];
                snprintf(where, sizeof where, "Save options panel, 1100 x 700, style %d, size %d, %s", st, sz,
                         store_codec_at(f)->name);
                CHECK(A.set.save_format == store_codec_at(f)->format);
                check_panel(where);
                check_bar(where);
            }
            key(SDLK_ESCAPE, 0);
            CHECK(!A.ui.menu.open);
        }
    app_set_style(&A, STYLE_DECK);
    app_set_size(&A, 0);
    app_set_save_format(&A, AF_WAV);
    app_shutdown(&A);

    /* a low window, one row of notes: the wheel over the table moves the choice while a title is
     * typed. The title box is on the chosen row, so the title goes to its note first and the box
     * closes (it used to stay open on the next row, and Enter named the first note). A window lower
     * than the layout's 480 is drawn smaller rather than cut; at half scale (the least) a 320 x 200
     * window holds the 640 x 400 layout with its one row */
    start_app_at(320, 200);
    key(SDLK_3, 0);
    CHECK(wait_for(ready, WAIT_MS) && review_note_count(&A) == 2);
    review_select(&A, 0);
    step();
    key(SDLK_E, 0);
    step();
    CHECK(A.text_input && has_hit(VH_ROW, 0));
    text("Wheel");
    knob_wheel(VH_ROW, 0, -1);
    CHECK(review_selected(&A) == 1 && !A.text_input);
    CHECK(review_note(&A, 0)->title && !strcmp(review_note(&A, 0)->title, "Wheel") && !review_note(&A, 1)->title);
    review_select(&A, 0);
    step();
    key(SDLK_E, 0);
    keys(SDLK_BACKSPACE, 5);
    key(SDLK_RETURN, 0);
    CHECK(!A.text_input && !review_note(&A, 0)->title);
    app_shutdown(&A);

    start_app();
    key(SDLK_3, 0);
    CHECK(wait_for(ready, WAIT_MS) && review_note_count(&A) == 2);

    /* the Save options panel: WAV until FLAC is chosen (it stays open); its setting;
     * Esc, a click outside; kept. The button says what saving will do. */
    step();
    CHECK(A.set.save_format == AF_WAV && drawn("Save options\nWAV \xC2\xB7 text: "));
    open_save();
    CHECK(A.ui.menu.open && A.ui.menu.id == MENU_SAVE && A.ui.menu.n == store_count() && A.ui.menu.panel);
    CHECK(prow(UI_ROW_SEG, 0) && prow(UI_ROW_SEG, 0)->n == 0 && !strcmp(prow(UI_ROW_SEG, 0)->unit, "24 bit"));
    CHECK(prow(UI_ROW_TOGGLE, 0)->gap);                             /* no copy to keep: its room stays */
    {
        const ui_menu_row *rd = prow(UI_ROW_READ, 0);
        CHECK(rd && !strncmp(rd->unit, "about ", 6));
    }
    panel_row(codec_row(AF_FLAC));
    CHECK(A.ui.menu.open && A.set.save_format == AF_FLAC);
    step();
    CHECK(prow(UI_ROW_SEG, 0)->n == 3 && prow(UI_ROW_SEG, 0)->sel == 1 && prow(UI_ROW_TOGGLE, 0)->gap);     /* Normal; no switch */
    panel_cell(0, 2);
    CHECK(A.set.save_value[AF_FLAC] == 8 && A.ui.menu.open && drawn("FLAC \xC2\xB7 Smallest"));
    panel_cell(0, 1);
    CHECK(A.set.save_value[AF_FLAC] == 5);
    key(SDLK_ESCAPE, 0);
    CHECK(!A.ui.menu.open && drawn("FLAC \xC2\xB7 Normal"));
    open_save();
    click_at(4, 4);                                                 /* outside: closes, nothing else */
    CHECK(!A.ui.menu.open && A.set.save_format == AF_FLAC && A.cur == TAB_REVIEW);

    /* speech to text lives in the panel too: its switch, Language, Quality; the same
     * settings as before, only kept where they were (settings.c) */
    {
        const ui_menu *m = open_save();
        int model = app_has_model(&A), after = A.set.tr_after_save;
        (void)model;
        char lang0[sizeof A.set.language];
        snprintf(lang0, sizeof lang0, "%s", A.set.language);
        CHECK(prow(UI_ROW_TOGGLE, 1) && !prow(UI_ROW_TOGGLE, 1)->gap && prow(UI_ROW_TOGGLE, 1)->on == after);
        panel_toggle(1);
        CHECK(m->open && A.set.tr_after_save == !after);
        panel_toggle(1);
        CHECK(m->open && A.set.tr_after_save == after);
        const ui_menu_row *lg = prow(UI_ROW_SEG, 1);
        CHECK(lg && lg->n >= 3 && !strcmp(lg->cell[0], "Auto") && !strcmp(lg->cell[lg->n - 1], "More languages\xE2\x80\xA6"));
        panel_cell(1, 1);                                           /* the first of the short list */
        CHECK(m->open && strcmp(A.set.language, lang0) && prow(UI_ROW_SEG, 1)->sel == 1);
        CHECK(A.set.tr_after_save != 0 || !model || drawn("text: off"));
        panel_cell(1, 0);                                           /* Auto */
        CHECK(m->open && !strcmp(A.set.language, "auto") && prow(UI_ROW_SEG, 1)->sel == 0);
        const ui_menu_row *ql = prow(UI_ROW_SEG, 2);
        CHECK(ql && ql->n == Q_COUNT);
        key(SDLK_ESCAPE, 0);
        /* More...: the full list takes the panel's place */
        open_save();
        panel_cell(1, prow(UI_ROW_SEG, 1)->n - 1);
        CHECK(A.ui.menu.open && A.ui.menu.id == MENU_LANG && A.ui.menu.n > 50);
        key(SDLK_ESCAPE, 0);
        CHECK(!A.ui.menu.open);
        snprintf(A.set.language, sizeof A.set.language, "%s", lang0);
        /* the keys: Tab runs through the list, the setting, the switches and the rest, round to the list */
        open_save();
        int stops = 0;
        do {
            key(SDLK_TAB, 0);
            stops++;
        } while (A.ui.menu.focus != 0 && stops < 20);
        CHECK(stops >= 5 && stops <= 7);                            /* list, setting, [copy,] switch, language, quality */
        key(SDLK_ESCAPE, 0);
        CHECK(!A.ui.menu.open);
        /* the volume: the library's one, a knob here too; double-click: 67 % */
        int v0 = A.set.volume;
        knob_wheel(VH_VOLUME, 0, 1);
        CHECK(A.set.volume == (v0 + 5 > 100 ? 100 : v0 + 5));
        click_n(VH_VOLUME, 0, 2);
        CHECK(A.set.volume == 67);
        app_set_volume(&A, v0);
    }
    key(SDLK_W, 0);
    CHECK(wait_for(in_library, 60000));
    CHECK(!A.has_pending && !exists(wabs) && exists(fabs_) && file_format(fabs_) == AF_FLAC && wav_bits(fabs_) == 24);
    {
        char part[1200];
        snprintf(part, sizeof part, "%s.part", fabs_);
        CHECK(!exists(part));
    }
    float *got = NULL;
    int64_t ngot = 0;
    CHECK(wav_read(fabs_, &got, &ngot, NULL) == TC_OK && ngot == nref && got && ref &&
          !memcmp(got, ref, (size_t)nref * sizeof *ref));         /* the same samples */
    free(got);
    CHECK(lib_notes_of_tape(A.lib, tape, &notes, &nn) == TC_OK);
    int on_flac = 0;
    int64_t fa = 0, fb = 0;
    for (size_t i = 0; i < nn; i++)
        if (!strcmp(notes[i].original_path, frel)) {
            if (!on_flac++) { fa = notes[i].start_frame; fb = notes[i].end_frame; }
            CHECK(notes[i].cleaned_path && strstr(notes[i].cleaned_path, "-note-") && strstr(notes[i].cleaned_path, ".wav"));
        }
    CHECK(on_flac == 2);
    lib_notes_free(notes, nn);
    /* speech to text reads it as it reads a WAV */
    {
        float *pcm = NULL;
        int64_t m = 0;
        CHECK(fb > fa && resample_wav_16k(fabs_, fa, fb, &pcm, &m, NULL, NULL) == TC_OK);
        CHECK(m > 0 && m >= (fb - fa) / 3 - 2 && m <= (fb - fa) / 3 + 2);
        free(pcm);
    }
    /* the library: described by what it is; the note plays, cleaned and original */
    {
        libscreen *ls = A.state[TAB_LIBRARY];
        CHECK(ls->n_notes > 0 && !strcmp(ls->notes[ls->cur].original_path, frel));
        A.ui.trace_on = 1;
        step();
        CHECK(A.ui.trace && strstr(A.ui.trace, " \xC2\xB7 FLAC 24 bit\n"));   /* Digitized: the date and the file */
        A.ui.trace_on = 0;
        key(SDLK_RETURN, 0);
        CHECK(wait_for(playing, WAIT_MS));
        key(SDLK_SPACE, 0);
        key(SDLK_O, 0);
        CHECK(wait_for(loaded, WAIT_MS));
        CHECK(A.now_cleaned == 0 && player_state(A.pl) == PL_PAUSED);
        CHECK_NEAR(player_len(A.pl), (double)(fb - fa) / REC_RATE, 0.001);
        double p0 = app_now_pos(&A);
        click(HIT_TP, TP_PLAY);
        Uint64 until = SDL_GetTicks() + WAIT_MS;
        while (app_now_pos(&A) < p0 + 0.2 && SDL_GetTicks() < until) app_step(&A, 10);
        CHECK(playing() && app_now_pos(&A) >= p0 + 0.2);             /* the original from the FLAC */
        key(SDLK_SPACE, 0);
    }
    free(ref);

    /* a FLAC that cannot be written (its temporary name taken by a folder): the
     * side is saved with its WAV, and the notice says so */
    SDL_Event fe2;
    SDL_zero(fe2);
    fe2.type = A.ev_file;
    fe2.user.data1 = SDL_strdup(SIDE_WAV);
    key(SDLK_2, 0);
    record_select(&A, tape, 'A', 0);                           /* on purpose: no tape chosen means a new one */
    push(&fe2);
    CHECK(wait_for(ready, WAIT_MS) && A.cur == TAB_REVIEW && A.has_pending && review_note_count(&A) == 3);
    char irel[600], iabs[1100], ipart[1200];
    snprintf(irel, sizeof irel, "%s", A.pending.path ? A.pending.path : "");
    app_path(&A, irel, iabs, sizeof iabs);
    snprintf(ipart, sizeof ipart, "%.*s-original.flac.part", (int)(strlen(iabs) - strlen("-original.wav")), iabs);
    CHECK(SDL_CreateDirectory(ipart));
    step();
    key(SDLK_W, 0);
    CHECK(wait_for(in_library, WAIT_MS));
    CHECK(!A.has_pending && exists(iabs) && file_format(iabs) == AF_WAV);
    CHECK(app_notice_text(&A) && strstr(app_notice_text(&A), "the original stays WAV"));
    CHECK(lib_notes_of_tape(A.lib, tape, &notes, &nn) == TC_OK);
    int on_wav = 0;
    for (size_t i = 0; i < nn; i++) on_wav += !strcmp(notes[i].original_path, irel);
    CHECK(on_wav == 3);
    lib_notes_free(notes, nn);
    SDL_RemovePath(ipart);

    /* MP3, Opus and M4A: chosen in the panel (by mouse, by keys), with the
     * full-quality copy kept (the WAV stays the original, the copy beside it;
     * deleting the tape takes both) and not (the copy is the original and plays,
     * the WAV goes); then failing (the WAV stays, the notice says so) */
    static const int lossy[] = { AF_MP3, AF_MP3, AF_OPUS, AF_OPUS, AF_MP3, AF_OPUS, AF_M4A, AF_M4A, AF_M4A, AF_M4A };
    for (int c = 0; c < (store_codec_of(AF_M4A) ? 10 : 6); c++) {
        int fmt = lossy[c], keep = c % 2 == 0, fail = c == 4 || c == 5 || c >= 8;
        const store_codec *codec = store_codec_of(fmt);
        int kbps = fmt == AF_MP3 ? 64 : fmt == AF_OPUS ? 32 : 64;
        char name[32], rel[600], abs[1100], lrel[600], labs[1100], kind[64];
        snprintf(name, sizeof name, "Lossy %d", c);
        int64_t t = make_pending(name, rel, sizeof rel);
        app_path(&A, rel, abs, sizeof abs);
        CHECK(store_beside(rel, fmt, lrel, sizeof lrel));
        app_path(&A, lrel, labs, sizeof labs);
        size_t wlen = 0;
        unsigned char *wbytes = slurp(abs, &wlen);
        float *wref = NULL;
        int64_t nw = 0;
        CHECK(wbytes && wav_read(abs, &wref, &nw, NULL) == TC_OK && nw == 20 * REC_RATE);
        key(SDLK_3, 0);
        CHECK(wait_for(ready, WAIT_MS) && A.cur == TAB_REVIEW && review_note_count(&A) == 2);
        const ui_menu *m = open_save();
        if (c % 2 == 0) {                                           /* the mouse */
            panel_row(codec_row(fmt));
            step();
            CHECK(m->open && A.set.save_format == fmt && prow(UI_ROW_SEG, 0)->n == codec->n && !prow(UI_ROW_TOGGLE, 0)->gap);
            panel_cell(0, store_value_index(codec, kbps));
            if (prow(UI_ROW_TOGGLE, 0)->on != keep) panel_toggle(0);
        } else {                                                    /* the keys: rows, Tab, arrows, Space */
            int from = codec_row(A.set.save_format), to = codec_row(fmt);
            keys(to > from ? SDLK_DOWN : SDLK_UP, to > from ? to - from : from - to);
            key(SDLK_RETURN, 0);
            CHECK(m->open && A.set.save_format == fmt);
            key(SDLK_TAB, 0);
            CHECK(m->focus == 1);
            while (A.set.save_value[fmt] > kbps && m->open) key(SDLK_LEFT, 0);
            while (A.set.save_value[fmt] < kbps && m->open) key(SDLK_RIGHT, 0);
            key(SDLK_TAB, 0);
            CHECK(m->focus == 2);                                   /* the row after the list's, the switch */
            if (prow(UI_ROW_TOGGLE, 0)->on != keep) key(SDLK_SPACE, 0);
        }
        step();
        CHECK(m->open && A.set.save_value[fmt] == kbps && A.set.save_keep_full == keep && prow(UI_ROW_TOGGLE, 0)->on == keep);
        CHECK(!strncmp(prow(UI_ROW_READ, 0)->unit, "about ", 6));
        key(SDLK_W, 0);                                             /* the panel has the keys */
        CHECK(m->open && A.has_pending && !review_working(&A));
        key(SDLK_ESCAPE, 0);
        CHECK(!m->open);
        snprintf(kind, sizeof kind, "%s \xC2\xB7 %d kbps", codec->name, kbps);
        CHECK(drawn(kind));                                         /* the field */
        char part[1200];
        snprintf(part, sizeof part, "%s.part", labs);
        if (fail) CHECK(SDL_CreateDirectory(part));
        key(SDLK_W, 0);
        if (review_working(&A)) CHECK(!has_hit(VH_DD_SAVE, 0));   /* locked while it saves */
        CHECK(wait_for(in_library, 60000));
        CHECK(!A.has_pending);
        lib_note *ln;
        size_t lc;
        CHECK(lib_notes_of_tape(A.lib, t, &ln, &lc) == TC_OK && lc == 2);
        const char *want_orig = keep || fail ? rel : lrel;
        int on = 0;
        int64_t na = 0, nb = 0;
        for (size_t i = 0; i < lc; i++)
            if (!strcmp(ln[i].original_path, want_orig) && !on++) { na = ln[i].start_frame; nb = ln[i].end_frame; }
        CHECK(on == 2);
        lib_notes_free(ln, lc);
        wav_info info = { 0 };
        if (fail) {
            CHECK(exists(abs) && !exists(labs) && app_notice_text(&A));
            CHECK(strstr(app_notice_text(&A), keep ? "only the WAV" : "the original stays WAV") != NULL);
            SDL_RemovePath(part);
        } else if (keep) {
            size_t len2 = 0;
            unsigned char *after = slurp(abs, &len2);
            CHECK(after && len2 == wlen && !memcmp(after, wbytes, wlen));     /* the WAV untouched */
            SDL_free(after);
            CHECK(wav_probe(labs, &info) == TC_OK && info.format == fmt && info.kbps == kbps);
            snprintf(kind, sizeof kind, "WAV 24 bit + %s %d kbps\n", codec->name, kbps);
            CHECK(drawn(kind));                                     /* the Inspector's Digitized row */
            /* deleting the tape gives both files (and the cleaned notes) to remove */
            lib_paths paths = { NULL, 0 };
            CHECK(lib_tape_delete(A.lib, t, &paths) == TC_OK);
            int has_wav = 0, has_copy = 0;
            for (size_t i = 0; i < paths.n; i++) {
                has_wav += !strcmp(paths.v[i], rel);
                has_copy += !strcmp(paths.v[i], lrel);
                char p[1100];
                app_path(&A, paths.v[i], p, sizeof p);
                SDL_RemovePath(p);
            }
            CHECK(has_wav == 1 && has_copy == 1 && paths.n == 4 && !exists(abs) && !exists(labs));
            lib_paths_free(&paths);
            app_library_changed(&A);
            step();
        } else {
            CHECK(!exists(abs) && exists(labs) && wav_probe(labs, &info) == TC_OK && info.format == fmt);
            snprintf(kind, sizeof kind, " \xC2\xB7 %s %d kbps\n", codec->name, kbps);
            CHECK(drawn(kind));
            /* the copy reads back as long as the WAV, close to it */
            float *y = NULL;
            int64_t ny = 0;
            CHECK(wav_read(labs, &y, &ny, NULL) == TC_OK && ny == nw);
            double e = 0, s2 = 0;
            for (int64_t i = 0; y && i < ny && i < nw; i++) {
                e += (double)(y[i] - wref[i]) * (y[i] - wref[i]);
                s2 += (double)wref[i] * wref[i];
            }
            printf("%s %d kbps as the original: %lld frames, the difference from the WAV %.1f dB under its level\n",
                   codec->name, kbps, (long long)ny, -10 * log10(e / s2));
            free(y);
            /* speech to text reads it */
            float *pcm = NULL;
            int64_t pm = 0;
            CHECK(nb > na && resample_wav_16k(labs, na, nb, &pcm, &pm, NULL, NULL) == TC_OK);
            CHECK(pm >= (nb - na) / 3 - 2 && pm <= (nb - na) / 3 + 2);
            free(pcm);
            /* the note plays; the original plays and goes on */
            libscreen *ls = A.state[TAB_LIBRARY];
            CHECK(ls->n_notes > 0 && !strcmp(ls->notes[ls->cur].original_path, lrel));
            app_set_cleaned(&A, 1);
            key(SDLK_RETURN, 0);
            CHECK(wait_for(playing, WAIT_MS));
            key(SDLK_SPACE, 0);
            key(SDLK_O, 0);
            CHECK(wait_for(loaded, WAIT_MS));
            CHECK(A.now_cleaned == 0 && player_state(A.pl) == PL_PAUSED);
            CHECK_NEAR(player_len(A.pl), (double)(nb - na) / REC_RATE, 0.001);
            double p0 = app_now_pos(&A);
            click(HIT_TP, TP_PLAY);
            Uint64 until = SDL_GetTicks() + WAIT_MS;
            while (app_now_pos(&A) < p0 + 0.2 && SDL_GetTicks() < until) app_step(&A, 10);
            CHECK(playing() && app_now_pos(&A) >= p0 + 0.2);
            key(SDLK_SPACE, 0);
        }
        SDL_free(wbytes);
        free(wref);
    }

    /* import takes the other formats too, told by their content: the same side
     * as a FLAC comes in as a WAV side with its three notes */
    {
        static const char fl[] = ROOT "/in/side.flac";
        store_opts so = { AF_FLAC, 0, NULL, NULL };
        CHECK(store_original(SIDE_WAV, fl, &so) == TC_OK);
        CHECK(!A.has_pending);
        SDL_Event fe3;
        SDL_zero(fe3);
        fe3.type = A.ev_file;
        fe3.user.data1 = SDL_strdup(fl);
        key(SDLK_2, 0);
        push(&fe3);
        CHECK(wait_for(ready, WAIT_MS) && A.cur == TAB_REVIEW && A.has_pending);
        CHECK(A.pending.sample_rate == SR && review_side_frames(&A) == 52 * SR && review_note_count(&A) == 3);
        char p[1100];
        app_path(&A, A.pending.path ? A.pending.path : "", p, sizeof p);
        CHECK(file_format(p) == AF_WAV && wav_bits(p) == 16);
    }

    app_shutdown(&A);
    rm_tree(ROOT);
    testdir_leave();
    TEST_DONE();
}
