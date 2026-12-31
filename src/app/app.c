#include "app.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <sys/statvfs.h>
#endif

#include "common.h"
#include "dock_screen.h"
#include "dockname.h"
#include "totape.h"
#include "flashdlg.h"
#include "docdlg.h"
#include "help.h"
#include "notify.h"
#include "prefs.h"
#include "recovery.h"
#include "care.h"
#include "library_screen.h"
#include "measure.h"
#include "peaks.h"
#include "record_screen.h"
#include "review_screen.h"
#include "speech.h"
#include "tcfile.h"
#include "utf8.h"
#include "store.h"
#include "wav.h"

static void live_model_refresh(app *a);

/* ---- formatting ---- */

static int time_fmt;            /* SET_TIME_* (Preferences) */

void fmt_set_time_format(int f) { time_fmt = f == SET_TIME_HMS ? SET_TIME_HMS : SET_TIME_MMSS; }

void fmt_mmss(char *out, size_t cap, double s)
{
    int t = s > 0 ? (s < 359999 ? (int)s : 359999) : 0;   /* up to 5999:59 */
    if (time_fmt == SET_TIME_HMS && t >= 3600) snprintf(out, cap, "%d:%02d:%02d", t / 3600, t / 60 % 60, t % 60);
    else snprintf(out, cap, "%02d:%02d", t / 60 % 6000, t % 60);
}

void fmt_date(char *out, size_t cap, int64_t t)
{
    static const char *mon[] = { "jan", "feb", "mar", "apr", "may", "jun",
                                 "jul", "aug", "sep", "oct", "nov", "dec" };
    time_t tt = (time_t)t;
    struct tm *tm = localtime(&tt);
    if (!tm) { snprintf(out, cap, "?"); return; }
    snprintf(out, cap, "%d %s %d", tm->tm_mday, mon[tm->tm_mon], tm->tm_year + 1900);
}

void fmt_size(char *out, size_t cap, int64_t b)
{
    double mb = (double)b / 1e6;
    if (mb >= 1000) snprintf(out, cap, "%.1f GB", mb / 1000);
    else if (mb >= 1) snprintf(out, cap, "%.0f MB", mb);
    else snprintf(out, cap, "%.0f KB", b > 0 ? fmax(1, (double)b / 1e3) : 0);
}

void fmt_speed(char *out, size_t cap, double v)
{
    if (!(v > 0)) snprintf(out, cap, "not measured yet");
    else if (v >= 1.95) snprintf(out, cap, "about %.0f\xC3\x97 real time", v);
    else snprintf(out, cap, "about %.1f\xC3\x97 real time", v);
}

void fmt_middle(char *out, size_t cap, const char *s, int cols)
{
    int len = (int)strlen(s), n = utf8_count(s, len);
    if (n <= cols || cols < 5) {
        snprintf(out, cap, "%s", s);
        return;
    }
    int head = (cols - 1) / 2, tail = cols - 1 - head;
    int h_end = utf8_offset(s, len, head), t_start = utf8_offset(s, len, n - tail);
    snprintf(out, cap, "%.*s\xE2\x80\xA6%s", h_end, s, s + t_start);
}

void fmt_folder(char *out, size_t cap, const char *path)
{
    const char *home = SDL_GetUserFolder(SDL_FOLDER_HOME);
    size_t hl = home ? strlen(home) : 0;
    if (hl && !strncmp(path, home, hl) && path[hl]) {
        const char *r = path + hl;
        while (*r == '/' || *r == '\\') r++;
        snprintf(out, cap, "%s", r);
    } else {
        snprintf(out, cap, "%s", path);
    }
}

const char *path_name(const char *path)
{
    const char *b = path;
    for (const char *p = path; *p; p++)
        if (*p == '/' || *p == '\\') b = p + 1;
    return b;
}

double note_seconds(const lib_note *n)
{
    return n->sample_rate > 0 ? (double)(n->end_frame - n->start_frame) / n->sample_rate : 0;
}

void app_path(const app *a, const char *rel, char *out, size_t cap)
{
    snprintf(out, cap, "%s/%s", a->root, rel ? rel : "");
}

/* ---- settings and paths ---- */

static void save_settings(app *a)
{
    if (!a->save_settings) return;
    if (settings_save(&a->set, a->settings_path) != 0)
        fprintf(stderr, "tapes: cannot write %s\n", a->settings_path);
    else rcv_sync_file(a, a->settings_path);    /* on the disk a moment later, off this thread */
}

void app_save_settings(app *a) { save_settings(a); }

void app_notice(app *a, int k, Uint32 ms, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(a->notice, sizeof a->notice, fmt, ap);
    va_end(ap);
    a->notice_k = k;
    a->notice_gen++;
    a->notice_until = ms ? SDL_GetTicks() + ms : UINT64_MAX;
    if (ms) app_wake_in(a, ms + 1);
}

void app_notify(app *a, int bad, const char *fmt, ...)
{
    if (!a->set.notify) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(a->notified, sizeof a->notified, fmt, ap);
    va_end(ap);
    a->n_notified++;
    if (!a->win) return;
    if (!(SDL_GetWindowFlags(a->win) & SDL_WINDOW_INPUT_FOCUS)) SDL_FlashWindow(a->win, SDL_FLASH_UNTIL_FOCUSED);
    notify_show(a->win, bad, "Tapes", a->notified);
}

const char *app_notice_text(app *a)
{
    if (!a->notice[0]) return NULL;
    if (SDL_GetTicks() >= a->notice_until) { a->notice[0] = 0; return NULL; }
    return a->notice;
}

int64_t app_disk_free(app *a)
{
    Uint64 now = SDL_GetTicks();
    if (a->disk_at && now - a->disk_at < 10000) return a->disk_free;
    a->disk_at = now;
    a->disk_free = -1;
    a->disk_total = -1;
#ifdef _WIN32
    wchar_t w[1100];
    if (MultiByteToWideChar(CP_UTF8, 0, a->root, -1, w, 1100) > 0) {
        ULARGE_INTEGER avail, total;
        if (GetDiskFreeSpaceExW(w, &avail, &total, NULL)) {
            a->disk_free = (int64_t)avail.QuadPart;
            a->disk_total = (int64_t)total.QuadPart;
        }
    }
#else
    struct statvfs v;
    if (statvfs(a->root, &v) == 0) {
        a->disk_free = (int64_t)v.f_bavail * (int64_t)v.f_frsize;
        a->disk_total = (int64_t)v.f_blocks * (int64_t)v.f_frsize;
    }
#endif
    return a->disk_free;
}

int64_t app_disk_total(app *a)
{
    app_disk_free(a);
    return a->disk_total;
}

void app_free_text(app *a, char *out, size_t cap)
{
    int64_t fb = app_disk_free(a);
    if (fb < 0) {
        snprintf(out, cap, "free space unknown");
        return;
    }
    char sz[32];
    fmt_size(sz, sizeof sz, fb);
    double hours = (double)fb / ((double)REC_RATE * (a->set.rec_bits == 16 ? 2 : 3) * 3600);
    if (hours >= 10)
        snprintf(out, cap, "%s free \xC2\xB7 about %.0f hours", sz, hours >= 100 ? floor(hours / 10) * 10 : hours);
    else
        snprintf(out, cap, "%s free \xC2\xB7 about %.1f hours", sz, hours);
}

static int choose_root(app *a, const app_options *o)
{
    if (o->library && *o->library) {
        if (snprintf(a->root, sizeof a->root, "%s", o->library) >= (int)sizeof a->root) {
            fprintf(stderr, "tapes: the library path is too long: %s\n", o->library);
            return -1;
        }
    } else if (a->set.root[0]) {
        snprintf(a->root, sizeof a->root, "%s", a->set.root);
    } else {
        const char *docs = SDL_GetUserFolder(SDL_FOLDER_DOCUMENTS);
        if (!docs) docs = SDL_GetUserFolder(SDL_FOLDER_HOME);
        snprintf(a->root, sizeof a->root, "%sTapes", docs ? docs : "./");
    }
    size_t n = strlen(a->root);
    while (n > 1 && (a->root[n - 1] == '/' || a->root[n - 1] == '\\')) a->root[--n] = 0;
    if (strcmp(a->root, a->set.root) != 0) {       /* recent notes belong to one library */
        snprintf(a->set.root, sizeof a->set.root, "%s", a->root);
        a->set.n_recent = 0;
    }
    return 0;
}

/* ---- recording devices ---- */

/* The recording devices as SDL lists them, or the fake list (tests, screenshots: ids 1001 on, the
 * first the default). */
static int list_inputs(app *a, const char **def_out)
{
    a->n_inputs = 0;
    if (a->fake_in_on) {
        for (int i = 0; i < a->fake_in_n && a->n_inputs < APP_MAX_INPUTS; i++) {
            app_input *in = &a->inputs[a->n_inputs++];
            in->id = (SDL_AudioDeviceID)(1001 + i);
            snprintf(in->name, sizeof in->name, "%s", a->fake_in[i]);
            in->is_default = i == 0;
        }
        *def_out = a->fake_in_n ? a->fake_in[0] : NULL;
        return a->fake_in_test_id;
    }
    int n = 0;
    SDL_AudioDeviceID *ids = SDL_GetAudioRecordingDevices(&n);
    const char *def = SDL_GetAudioDeviceName(SDL_AUDIO_DEVICE_DEFAULT_RECORDING);
    for (int i = 0; ids && i < n && a->n_inputs < APP_MAX_INPUTS; i++) {
        const char *name = SDL_GetAudioDeviceName(ids[i]);
        app_input *in = &a->inputs[a->n_inputs++];
        in->id = ids[i];
        snprintf(in->name, sizeof in->name, "%s", name ? name : "recording device");
        in->is_default = def && name && !strcmp(def, name);
    }
    SDL_free(ids);
    *def_out = def;
    /* PipeWire and PulseAudio name the dock by the USB ID database while it has the test ID */
    for (int i = 0; i < a->n_inputs; i++)
        if (dockname_audio(a->inputs[i].name, 0) != dockname_audio(a->inputs[i].name, 1))
            return dockname_test_id_present(NULL);
    return 0;
}

void app_refresh_inputs(app *a)
{
    const char *def = NULL;
    int test_id = list_inputs(a, &def);
    if (a->n_inputs && def) {          /* the default first, the rest in SDL's order */
        for (int i = 1; i < a->n_inputs; i++)
            if (a->inputs[i].is_default) {
                app_input t = a->inputs[i];
                memmove(&a->inputs[1], &a->inputs[0], (size_t)i * sizeof t);
                a->inputs[0] = t;
                break;
            }
        if (!a->inputs[0].is_default && a->n_inputs == 1) a->inputs[0].is_default = 1;
    }
    /* the dock's sound: taken by itself when it comes (unless another input was chosen while it was
     * there), not while the input is held; when it goes, the input chosen before is the input again */
    int dock = -1, was_on = a->input_on_dock, came = 0;
    for (int i = 0; i < a->n_inputs && dock < 0; i++)
        if (dockname_audio(a->inputs[i].name, test_id)) dock = i;
    if (a->set.input[0] && dockname_audio(a->set.input, test_id)) {
        a->set.input[0] = 0;                            /* chosen by name before Tapes took it by itself */
        save_settings(a);
    }
    a->input_dock = dock;
    if (dock < 0) {
        a->input_on_dock = 0;
        a->input_dock_wait = 0;
        a->input_dock_raw[0] = 0;
        if (a->set.input_dock_skip) {                   /* the next time it comes, it is taken */
            a->set.input_dock_skip = 0;
            save_settings(a);
        }
    } else {
        snprintf(a->input_dock_raw, sizeof a->input_dock_raw, "%s", a->inputs[dock].name);
        if (!a->input_on_dock && !a->set.input_dock_skip) {
            if (record_input_held(a)) a->input_dock_wait = 1;
            else {
                a->input_on_dock = 1;
                a->input_dock_wait = 0;
                came = 1;
            }
        }
    }
    /* the chosen device by name, else the default */
    a->input_sel = a->n_inputs ? 0 : -1;
    a->input_missing[0] = 0;
    if (a->input_on_dock) a->input_sel = dock;
    else if (a->set.input[0]) {
        int found = -1;
        for (int i = 0; i < a->n_inputs; i++)
            if (!strcmp(a->inputs[i].name, a->set.input)) found = i;
        if (found >= 0) a->input_sel = found;
        else snprintf(a->input_missing, sizeof a->input_missing, "%s", a->set.input);
    }
    a->input_ok = a->input_sel >= 0;
    snprintf(a->input_name, sizeof a->input_name, "%s",
             !a->input_ok ? "no input" : a->input_on_dock ? DOCKNAME : a->inputs[a->input_sel].name);
    if (came) app_notice(a, K_TEXT, 6000, "Input: " DOCKNAME " (the dock's sound)");
    else if (was_on && !a->input_on_dock) {
        a->input_dock_left = 1;
        if (a->input_missing[0]) app_notice(a, K_ORANGE, 8000, "the dock's sound went away; %s is not plugged in", a->input_missing);
        else app_notice(a, K_ORANGE, 8000, "the dock's sound went away: Input %s", a->input_ok ? a->input_name : "none");
    }
}

void app_choose_input(app *a, int i)
{
    if (i < 0 || i >= a->n_inputs) return;
    if (i == a->input_dock) {
        app_use_dock_input(a);
        return;
    }
    snprintf(a->set.input, sizeof a->set.input, "%s", a->inputs[i].name);
    /* another input while the dock's sound is there: it stays until the dock's sound comes again */
    a->set.input_dock_skip = a->input_dock >= 0;
    a->input_on_dock = 0;
    a->input_dock_wait = 0;
    save_settings(a);
    app_refresh_inputs(a);
}

void app_set_fake_outputs(app *a, const char *names)
{
    a->fake_out_on = names != NULL;
    a->fake_out_n = 0;
    for (const char *p = names; p && *p && a->fake_out_n < APP_MAX_INPUTS;) {
        const char *e = strchr(p, ';');
        size_t len = e ? (size_t)(e - p) : strlen(p);
        if (len) snprintf(a->fake_out[a->fake_out_n++], sizeof a->fake_out[0], "%.*s", (int)len, p);
        p = e ? e + 1 : p + len;
    }
    app_refresh_outputs(a);
}

int app_dock_output(app *a, SDL_AudioDeviceID *dev, char *why, size_t cap)
{
    *dev = 0;
    if (a->output_dock < 0 || a->output_dock >= a->n_outputs) {
        snprintf(why, cap, "the dock's sound output is not in this computer's list of playback devices: is the "
                           "dock's USB socket plugged in?");
        return -1;
    }
    if (a->fake_out_on) {
        /* a list of names only: played on SDL's dummy device (tests), never on a real one */
        const char *drv = SDL_GetCurrentAudioDriver();
        if (!drv || strcmp(drv, "dummy")) {
            snprintf(why, cap, "the playback devices are a list of names (--fake-outputs): nothing is played");
            return -1;
        }
        *dev = SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK;
        return 0;
    }
    *dev = a->outputs[a->output_dock].id;
    return 0;
}

int app_use_dock_input(app *a)
{
    if (a->input_dock < 0) {
        app_notice(a, K_ORANGE, 6000, "the dock's sound is not here: is the dock's USB socket plugged in?");
        return -1;
    }
    if (app_recording(a)) {
        app_notice(a, K_ORANGE, 6000, "the input stays: a recording is running");
        return -1;
    }
    a->set.input_dock_skip = 0;
    a->input_on_dock = 1;
    a->input_dock_wait = 0;
    save_settings(a);
    app_refresh_inputs(a);
    return 0;
}

void app_set_fake_inputs(app *a, const char *names)
{
    a->fake_in_on = names != NULL;
    a->fake_in_n = 0;
    for (const char *p = names; p && *p && a->fake_in_n < APP_MAX_INPUTS;) {
        const char *e = strchr(p, ';');
        size_t len = e ? (size_t)(e - p) : strlen(p);
        if (len) snprintf(a->fake_in[a->fake_in_n++], sizeof a->fake_in[0], "%.*s", (int)len, p);
        p = e ? e + 1 : p + len;
    }
    if (names) a->virtual_input = 1;                    /* none of them is a device */
    app_refresh_inputs(a);
}

int app_recording(app *a)
{
    rec_status st;
    if (!a->rec) return 0;
    recorder_status(a->rec, &st);
    return st.state == REC_ARMED || st.state == REC_RECORDING || st.state == REC_PAUSED;
}

/* ---- pending side ---- */

void app_pending_reload(app *a)
{
    if (a->has_pending) lib_pending_free(&a->pending);
    a->has_pending = lib_pending_get(a->lib, &a->pending) == TC_OK;
    a->pending_saved = a->has_pending ? lib_reopened(a->lib) : 0;
    a->pending_gen++;
}

const char *app_pending_says(const app *a)
{
    return a->pending_saved ? "a saved side is open in Review: save or close it first"
                            : "a side is waiting in Review: save or discard it first";
}

/* ---- playback devices ---- */

/* The playback devices as SDL lists them, or the fake list (ids 2001 on, the first the default). Whether
 * the dock's names may be the test USB ID's (as list_inputs). */
static int list_outputs(app *a, const char **def_out)
{
    a->n_outputs = 0;
    if (a->fake_out_on) {
        for (int i = 0; i < a->fake_out_n && a->n_outputs < APP_MAX_INPUTS; i++) {
            app_output *o = &a->outputs[a->n_outputs++];
            o->id = (SDL_AudioDeviceID)(2001 + i);
            snprintf(o->name, sizeof o->name, "%s", a->fake_out[i]);
            o->is_default = i == 0;
        }
        *def_out = a->fake_out_n ? a->fake_out[0] : NULL;
        return a->fake_in_test_id;
    }
    int n = 0;
    SDL_AudioDeviceID *ids = SDL_GetAudioPlaybackDevices(&n);
    const char *def = SDL_GetAudioDeviceName(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK);
    for (int i = 0; ids && i < n && a->n_outputs < APP_MAX_INPUTS; i++) {
        const char *name = SDL_GetAudioDeviceName(ids[i]);
        app_output *o = &a->outputs[a->n_outputs++];
        o->id = ids[i];
        snprintf(o->name, sizeof o->name, "%s", name ? name : "playback device");
        o->is_default = def && name && !strcmp(def, name);
    }
    SDL_free(ids);
    *def_out = def;
    for (int i = 0; i < a->n_outputs; i++)
        if (dockname_audio(a->outputs[i].name, 0) != dockname_audio(a->outputs[i].name, 1))
            return dockname_test_id_present(NULL);
    return 0;
}

void app_refresh_outputs(app *a)
{
    const char *def = NULL;
    int test_id = list_outputs(a, &def);
    if (a->n_outputs && def) {
        for (int i = 1; i < a->n_outputs; i++)
            if (a->outputs[i].is_default) {
                app_output t = a->outputs[i];
                memmove(&a->outputs[1], &a->outputs[0], (size_t)i * sizeof t);
                a->outputs[0] = t;
                break;
            }
        if (!a->outputs[0].is_default && a->n_outputs == 1) a->outputs[0].is_default = 1;
    }
    a->output_sel = a->n_outputs ? 0 : -1;
    a->output_missing[0] = 0;
    if (a->set.output[0]) {
        int found = -1;
        for (int i = 0; i < a->n_outputs; i++)
            if (!strcmp(a->outputs[i].name, a->set.output)) found = i;
        if (found >= 0) a->output_sel = found;
        else snprintf(a->output_missing, sizeof a->output_missing, "%s", a->set.output);
    }
    snprintf(a->output_name, sizeof a->output_name, "%s", a->output_sel >= 0 ? a->outputs[a->output_sel].name : "no output");
    /* the dock's own output: Copy to tape plays there, and only there */
    a->output_dock = -1;
    a->output_dock_raw[0] = 0;
    for (int i = 0; i < a->n_outputs && a->output_dock < 0; i++)
        if (dockname_audio(a->outputs[i].name, test_id)) {
            a->output_dock = i;
            snprintf(a->output_dock_raw, sizeof a->output_dock_raw, "%s", a->outputs[i].name);
        }
    /* the chosen device by id, the default (0) when it is the default or missing (a fake list: the default) */
    SDL_AudioDeviceID dev = !a->fake_out_on && (a->output_sel > 0 || (a->output_sel == 0 && !a->outputs[0].is_default))
                                ? a->outputs[a->output_sel].id : 0;
    if (a->pl) player_set_device(a->pl, dev);
    if (a->rec) recorder_set_output(a->rec, dev);
}

void app_choose_output(app *a, int i)
{
    if (i < 0 || i >= a->n_outputs) return;
    /* the default follows the system; any other is kept by name */
    snprintf(a->set.output, sizeof a->set.output, "%s", a->outputs[i].is_default ? "" : a->outputs[i].name);
    save_settings(a);
    app_refresh_outputs(a);
}

/* ---- window, scale and style ---- */

/* The cassette mark of the program's icon (tools/make_icons.py), drawn for the
 * window: Windows takes it from the .exe and macOS from the bundle, X11 and
 * Wayland get it from here. */
static void set_window_icon(SDL_Window *w)
{
#ifndef __APPLE__
    const int n = 64, u = 2;
    SDL_Surface *s = SDL_CreateSurface(n, n, SDL_PIXELFORMAT_XRGB8888);
    if (!s) return;
    const SDL_PixelFormatDetails *f = SDL_GetPixelFormatDetails(s->format);
    Uint32 amber = SDL_MapRGB(f, NULL, 0xFF, 0xAF, 0x00), ground = SDL_MapRGB(f, NULL, 0x22, 0x22, 0x22);
    SDL_FillSurfaceRect(s, NULL, amber);
    SDL_Rect in = { 2, 2, n - 4, n - 4 };
    SDL_FillSurfaceRect(s, &in, ground);
    int mw = 22 * u, mh = 14 * u, x = (n - mw) / 2, y = (n - mh) / 2;
    SDL_Rect r[] = { { x, y, mw, mh }, { x + 2 * u, y + 2 * u, mw - 4 * u, mh - 4 * u },
                     { x + 6 * u, y + 6 * u, 2 * u, 2 * u }, { x + 14 * u, y + 6 * u, 2 * u, 2 * u } };
    SDL_FillSurfaceRect(s, &r[0], amber);
    SDL_FillSurfaceRect(s, &r[1], ground);
    SDL_FillSurfaceRect(s, &r[2], amber);
    SDL_FillSurfaceRect(s, &r[3], amber);
    SDL_SetWindowIcon(w, s);
    SDL_DestroySurface(s);
#else
    (void)w;
#endif
}

/* Steps small enough that Biggest still fits an ordinary laptop screen. */
float app_size_factor(int size) { return size <= 0 ? 1.0f : size == 1 ? 1.15f : 1.3f; }

/* Usable size of a display in pixels. */
static void display_px(SDL_DisplayID d, int *upw, int *uph)
{
    SDL_Rect ub = { 0, 0, 1440, 900 };
    SDL_GetDisplayUsableBounds(d, &ub);
    const SDL_DisplayMode *m = SDL_GetDesktopDisplayMode(d);
    float dens = m && m->pixel_density > 0 ? m->pixel_density : 1;
    *upw = (int)((float)ub.w * dens);
    *uph = (int)((float)ub.h * dens);
}

/* Device pixels per logical pixel at Normal size: what the display asks for
 * (its content scale and pixel density). */
static float display_scale(SDL_Window *w, SDL_DisplayID d)
{
    float s = w ? SDL_GetWindowDisplayScale(w) : 0;
    if (!(s > 0)) {
        const SDL_DisplayMode *m = SDL_GetDesktopDisplayMode(d);
        float dens = m && m->pixel_density > 0 ? m->pixel_density : 1, cs = SDL_GetDisplayContentScale(d);
        s = dens * (cs > 0 ? cs : 1);
    }
    return s < 1 ? 1 : s > 4 ? 4 : s;
}

/* The size of what is drawn into, in device pixels (the window, or the screenshot's surface). */
static void output_px(app *a, int *pw, int *ph)
{
    *pw = *ph = 0;
    if (a->ren) SDL_GetCurrentRenderOutputSize(a->ren, pw, ph);
    if ((*pw <= 0 || *ph <= 0) && a->win) SDL_GetWindowSizeInPixels(a->win, pw, ph);
}

int app_size_fits(app *a, int size)
{
    if (size < 0 || size > 2) return 0;
    if (size == 0) return 1;                            /* Normal is always there: it draws smaller if it must */
    float s = a->base_scale * app_size_factor(size);
    int pw, ph;
    output_px(a, &pw, &ph);                             /* the window as it is (a tile, say) */
    if (pw > 0 && ph > 0 && ((float)pw < APP_MIN_W * s || (float)ph < APP_MIN_H * s)) return 0;
    if (!a->win) return 1;
    int upw, uph;
    display_px(SDL_GetDisplayForWindow(a->win), &upw, &uph);
    return (float)upw >= APP_MIN_W * s && (float)uph >= APP_MIN_H * s;
}

/* The scale things are drawn at in an output of pw x ph pixels: the one the chosen Size asks for,
 * or less when the window is smaller than the layout needs at it (a tile smaller than the Size's
 * minimum, two windows stacked, a floating window resized small). Then everything is drawn smaller,
 * down to below Normal if it must, so that nothing is ever cut off; the chosen Size stays as it is
 * and comes back as the window grows. The window is never asked to change size: a tiling window
 * manager (sway) does not take that, and SDL would draw at the asked size anyway. */
static float fit_scale(app *a, int pw, int ph)
{
    float want = a->base_scale * app_size_factor(a->set.size);
    if (pw <= 0 || ph <= 0) return want;
    float fit = fminf((float)pw / APP_MIN_W, (float)ph / APP_MIN_H);
    float s = fminf(want, fit);
    return s < APP_MIN_SCALE ? APP_MIN_SCALE : s;
}

void app_set_size(app *a, int size)
{
    if (size < 0) size = 0;
    if (size > 2) size = 2;
    if (!app_size_fits(a, size)) {
        app_notice(a, K_ORANGE, 5000, "that size does not fit this window");
        return;
    }
    a->set.size = size;
    /* The window keeps its size and the layout fits itself into it. Asking for a new window size
     * (or a minimum size: SDL then asks for the size it remembers) broke tiling window managers
     * (sway): a tiled window cannot change size, and the drawing went on at the asked size, cut
     * off at the bottom or short of the tile. */
    int pw, ph;
    output_px(a, &pw, &ph);
    a->scale = fit_scale(a, pw, ph);
    save_settings(a);
}

void app_set_style(app *a, int style)
{
    if (style < 0 || style >= STYLE_COUNT) return;
    a->set.style = style;
    ui_set_style(&a->ui, style);
    save_settings(a);
}

static int create_target(app *a, const app_options *o)
{
    int lw = o->width ? o->width : a->set.win_w ? a->set.win_w : 1440;
    int lh = o->height ? o->height : a->set.win_h ? a->set.win_h : 900;
    int size = o->size >= 0 ? o->size : a->set.size;
    if (o->headless) {
        a->base_scale = o->scale > 0 ? o->scale : 1;
        a->scale = a->base_scale * app_size_factor(size);
        a->set.size = size;
        int pw = (int)lroundf((float)lw * a->scale), ph = (int)lroundf((float)lh * a->scale);
        a->surface = SDL_CreateSurface(pw, ph, SDL_PIXELFORMAT_XRGB8888);
        if (!a->surface) return -1;
        a->ren = SDL_CreateSoftwareRenderer(a->surface);
        return a->ren ? 0 : -1;
    }

    SDL_DisplayID d = SDL_GetPrimaryDisplay();
    int upw, uph;
    display_px(d, &upw, &uph);
    a->base_scale = display_scale(NULL, d);
    /* the chosen size stays chosen: on a screen too small for it, it is drawn smaller (fit_scale) */
    a->set.size = size;
    a->scale = a->base_scale * app_size_factor(size);
    if (lw * a->scale > upw) lw = (int)(upw / a->scale);
    if (lh * a->scale > uph) lh = (int)(uph / a->scale);
    const SDL_DisplayMode *m = SDL_GetDesktopDisplayMode(d);
    float dens = m && m->pixel_density > 0 ? m->pixel_density : 1;
    a->win = SDL_CreateWindow("Tapes", (int)((float)lw * a->scale / dens), (int)((float)lh * a->scale / dens),
                              SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
    if (!a->win) return -1;
    set_window_icon(a->win);
    float ws = display_scale(a->win, d);
    if (fabsf(ws - a->base_scale) > 0.01f) a->base_scale = ws;
    /* no minimum size either: sway ignores it, and SDL's Wayland backend would then lay out for a
     * bigger window than the tile it has (cut off); below the minimum it is drawn smaller instead */
    a->ren = SDL_CreateRenderer(a->win, NULL);
    if (!a->ren) return -1;
    int pw, ph;
    output_px(a, &pw, &ph);
    a->scale = fit_scale(a, pw, ph);
    SDL_SetRenderVSync(a->ren, 1);
    return 0;
}

/* The window moved to another display or the display changed its scale. */
static void display_changed(app *a)
{
    if (!a->win) return;
    float ws = display_scale(a->win, SDL_GetDisplayForWindow(a->win));
    if (fabsf(ws - a->base_scale) < 0.01f) return;
    a->base_scale = ws;
    int pw, ph;
    output_px(a, &pw, &ph);
    a->scale = fit_scale(a, pw, ph);                    /* the chosen size stays; drawn smaller if it must */
}

void app_text_input(app *a, int on)
{
    if (on == a->text_input) return;
    a->text_input = on;
    if (!a->win) return;
    if (on) SDL_StartTextInput(a->win);
    else SDL_StopTextInput(a->win);
}

int app_show_tip(app *a, int id, int arg)
{
    ui *u = &a->ui;
    for (int i = 0; i < u->n_hits; i++)
        if (u->hits[i].id == id && u->hits[i].arg == arg) {
            u->mx = u->hits[i].x + u->hits[i].w / 2;
            u->my = u->hits[i].y + u->hits[i].h / 2;
            u->mouse_in = 1;
            u->tip_show = 1;
            return 1;
        }
    return 0;
}

/* 1: the file is gone (and its folder, if that was left empty). */
static int remove_with_folder(const char *path)
{
    if (!SDL_RemovePath(path) && SDL_GetPathInfo(path, NULL)) return 0;
    char dir[1100];
    snprintf(dir, sizeof dir, "%s", path);
    char *slash = strrchr(dir, '/');
#ifdef _WIN32
    char *back = strrchr(dir, '\\');
    if (back && (!slash || back > slash)) slash = back;
#endif
    if (slash) {
        *slash = 0;
        SDL_RemovePath(dir);                            /* only if now empty */
    }
    return 1;
}

void app_remove_later(app *a, const char *path)
{
    if (!path || !path[0] || remove_with_folder(path)) return;
    for (int i = 0; i < a->n_doomed; i++)
        if (!strcmp(a->doomed[i], path)) return;
    if (a->n_doomed == (int)(sizeof a->doomed / sizeof *a->doomed)) {    /* full: the oldest waits for quit no more */
        memmove(a->doomed[0], a->doomed[1], sizeof a->doomed - sizeof a->doomed[0]);
        a->n_doomed--;
    }
    snprintf(a->doomed[a->n_doomed++], sizeof a->doomed[0], "%s", path);
    a->doomed_next = SDL_GetTicks() + 250;
    app_wake_in(a, 260);
}

static void doomed_tick(app *a, int now)
{
    if (!a->n_doomed || (!now && SDL_GetTicks() < a->doomed_next)) return;
    int k = 0;
    for (int i = 0; i < a->n_doomed; i++)
        if (!remove_with_folder(a->doomed[i])) {
            if (k != i) memcpy(a->doomed[k], a->doomed[i], sizeof a->doomed[0]);
            k++;
        }
    a->n_doomed = k;
    if (k) {
        a->doomed_next = SDL_GetTicks() + 250;
        app_wake_in(a, 260);
    }
}

void app_wake_in(app *a, Uint32 ms)
{
    Uint64 t = SDL_GetTicks() + ms;
    if (!a->wake_at || t < a->wake_at) a->wake_at = t;
}

/* ---- background jobs ---- */

/* The pool's threads: a core is left to the window, the player and the recorder (the physical
 * cores less one, 2 to 8); TAPES_JOBS=n says otherwise (1: one at a time, in order). */
static int jobs_threads_wanted(void)
{
    const char *e = SDL_getenv("TAPES_JOBS");
    if (e && *e) {
        int n = SDL_atoi(e);
        if (n >= 1) return n < JOBS_MAX ? n : JOBS_MAX;
    }
    int n = speech_physical_cores() - 1;
    return n < 2 ? 2 : n > 8 ? 8 : n;
}

/* ---- peaks ---- */

typedef struct {
    int64_t id;
    unsigned serial;                    /* of the entry it is for (a deleted note's id may come back) */
    char path[1100];
    int64_t a, b;
    int rc;
    float full[PLAYER_PEAKS];
} peak_job;

static void peak_run(void *d)
{
    peak_job *j = d;
    j->rc = peaks_wav_abs(j->path, j->a, j->b, PLAYER_PEAKS, j->full);
}

static app_peak_entry *find_peaks(app *a, int64_t id)
{
    for (size_t i = 0; i < a->n_peaks; i++)
        if (a->peaks[i].id == id) return &a->peaks[i];
    return NULL;
}

static void peak_done(void *ctx, void *d)
{
    app *a = ctx;
    peak_job *j = d;
    app_peak_entry *e = a ? find_peaks(a, j->id) : NULL;
    if (e && e->serial == j->serial) {
        e->ready = j->rc == TC_OK ? 1 : -1;
        memcpy(e->full, j->full, sizeof e->full);
        /* 120 columns are exactly 5 per mini column */
        for (int c = 0; c < 24; c++) {
            float m = 0;
            for (int k = 0; k < 5; k++) m = fmaxf(m, j->full[c * 5 + k]);
            e->mini[c] = m;
        }
    }
    free(j);
}

const float *app_peaks(app *a, const lib_note *n, int full)
{
    app_peak_entry *e = find_peaks(a, n->id);
    if (!e) {
        if (a->n_peaks == a->cap_peaks) {
            size_t nc = a->cap_peaks ? a->cap_peaks * 2 : 64;
            app_peak_entry *nv = realloc(a->peaks, nc * sizeof *nv);
            if (!nv) return NULL;
            a->peaks = nv;
            a->cap_peaks = nc;
        }
        e = &a->peaks[a->n_peaks++];
        memset(e, 0, sizeof *e);
        e->id = n->id;
        e->serial = ++a->peaks_serial;
        peak_job *j = calloc(1, sizeof *j);
        if (!j) { e->ready = -1; return NULL; }
        j->id = n->id;
        j->serial = e->serial;
        app_path(a, n->original_path, j->path, sizeof j->path);
        j->a = n->start_frame;
        j->b = n->end_frame;
        jobs_submit_lane(a->jobs, JOB_URGENT, peak_run, peak_done, j);     /* on the screen now */
        return NULL;
    }
    return e->ready == 1 ? (full ? e->full : e->mini) : NULL;
}

/* ---- measuring notes ---- */

typedef struct {
    int64_t id;
    int64_t created_at;                 /* with the paths and frames: still the same note at the end? */
    char orig[1100], cleaned[1100];     /* cleaned "": none */
    int64_t a, b;
    int rc;
    meas_note heard, orig_m;
    int have_orig;
} meas_job;

static void meas_run(void *d)
{
    meas_job *j = d;
    if (j->cleaned[0]) {
        j->rc = meas_file(j->cleaned, 0, -1, CLEAN_CLICK_DEF, &j->heard, NULL);
        if (j->rc == TC_OK && meas_file(j->orig, j->a, j->b, CLEAN_CLICK_DEF, &j->orig_m, NULL) == TC_OK) j->have_orig = 1;
    } else {
        j->rc = meas_file(j->orig, j->a, j->b, CLEAN_CLICK_DEF, &j->heard, NULL);
        j->orig_m = j->heard;
        j->have_orig = j->rc == TC_OK;
    }
}

static void meas_next(app *a);

/* Whether the note with the job's id is still the one measured: not deleted (app_note_forgotten),
 * and no other note under its id since (SQLite gives a deleted note's id to the next one), nor
 * other audio (its cleaned copy made or gone meanwhile). */
static int meas_same_note(app *a, const meas_job *j)
{
    if (a->meas_run_forgotten) return 0;
    lib_note n;
    if (lib_note_get(a->lib, j->id, &n) != TC_OK) return 0;
    char p[1100];
    app_path(a, n.original_path, p, sizeof p);
    int same = n.created_at == j->created_at && n.start_frame == j->a && n.end_frame == j->b && !strcmp(p, j->orig);
    if (n.cleaned_path) app_path(a, n.cleaned_path, p, sizeof p);
    else p[0] = 0;
    if (strcmp(p, j->cleaned)) same = 0;
    lib_note_clear(&n);
    return same;
}

static void meas_done(void *ctx, void *d)
{
    app *a = ctx;
    meas_job *j = d;
    if (a) {
        int same = j->rc == TC_OK && meas_same_note(a, j);
        if (j->rc == TC_OK && !same && !a->meas_run_forgotten) {
            /* the note changed under the job: it may be measured again */
            for (size_t i = 0; i < a->meas_ntried; i++)
                if (a->meas_tried[i] == j->id) { a->meas_tried[i] = a->meas_tried[--a->meas_ntried]; break; }
        }
        a->meas_run = 0;
        a->meas_run_forgotten = 0;
        if (same) {
            lib_meas m;
            memset(&m, 0, sizeof m);
            m.peak_db = j->heard.peak_db;
            m.rms_db = j->heard.rms_db;
            m.lufs = j->heard.lufs;
            m.floor_db = j->heard.floor_db;
            m.snr_db = j->heard.snr_db;
            m.speech_pct = j->heard.speech_pct;
            m.clipped = j->heard.clipped;
            m.hum = j->heard.hum;
            m.clicks = j->heard.clicks;
            m.hum_orig = j->have_orig ? j->orig_m.hum : 0;
            m.clicks_orig = j->have_orig ? j->orig_m.clicks : -1;
            m.cleaned = j->cleaned[0] != 0;
            m.at = (int64_t)time(NULL);
            if (lib_note_set_meas(a->lib, j->id, &m) == TC_OK) library_note_measured(a, j->id, &m);
        }
        meas_next(a);
    }
    free(j);
}

static void meas_next(app *a)
{
    while (!a->meas_run && a->meas_qn > 0) {
        int64_t id = a->meas_q[0];
        memmove(a->meas_q, a->meas_q + 1, (size_t)(a->meas_qn - 1) * sizeof *a->meas_q);
        a->meas_qn--;
        lib_note n;
        if (lib_note_get(a->lib, id, &n) != TC_OK) continue;
        meas_job *j = calloc(1, sizeof *j);
        if (j) {
            j->id = id;
            j->created_at = n.created_at;
            app_path(a, n.original_path, j->orig, sizeof j->orig);
            if (n.cleaned_path) app_path(a, n.cleaned_path, j->cleaned, sizeof j->cleaned);
            j->a = n.start_frame;
            j->b = n.end_frame;
            a->meas_run = id;
            a->meas_run_forgotten = 0;
            if (!jobs_submit(a->jobs, meas_run, meas_done, j)) a->meas_run = 0;
        }
        lib_note_clear(&n);
    }
}

void app_measure(app *a, int64_t note_id)
{
    if (!a || note_id <= 0 || !a->lib || !a->jobs) return;
    for (size_t i = 0; i < a->meas_ntried; i++)
        if (a->meas_tried[i] == note_id) return;
    if (a->meas_ntried == a->meas_cap) {
        size_t nc = a->meas_cap ? a->meas_cap * 2 : 64;
        int64_t *nv = realloc(a->meas_tried, nc * sizeof *nv);
        if (!nv) return;
        a->meas_tried = nv;
        a->meas_cap = nc;
    }
    if (a->meas_qn >= (int)(sizeof a->meas_q / sizeof *a->meas_q)) return;      /* asked again later */
    a->meas_tried[a->meas_ntried++] = note_id;
    a->meas_q[a->meas_qn++] = note_id;
    meas_next(a);
}

/* ---- notes deleted ---- */

void app_note_forgotten(app *a, int64_t id)
{
    if (!a || id <= 0) return;
    app_play_drop(a, id, 0);
    if (a->tr) tr_cancel(a->tr, id);                    /* a text made for it, even one not stored yet */
    for (size_t i = 0; i < a->n_peaks; i++)
        if (a->peaks[i].id == id) {             /* a job still making it finds no entry of its serial */
            a->peaks[i] = a->peaks[--a->n_peaks];
            break;
        }
    for (size_t i = 0; i < a->meas_ntried; i++)
        if (a->meas_tried[i] == id) {
            a->meas_tried[i] = a->meas_tried[--a->meas_ntried];
            break;
        }
    for (int i = 0; i < a->meas_qn;)
        if (a->meas_q[i] == id) {
            memmove(a->meas_q + i, a->meas_q + i + 1, (size_t)(a->meas_qn - i - 1) * sizeof *a->meas_q);
            a->meas_qn--;
        } else {
            i++;
        }
    if (a->meas_run == id) a->meas_run_forgotten = 1;      /* what it finds is not saved */
    size_t k = 0;
    for (size_t i = 0; i < a->queue_n; i++) {
        if (a->queue[i] == id) {
            if (i < a->queue_i) a->queue_i--;
            continue;
        }
        a->queue[k++] = a->queue[i];
    }
    a->queue_n = k;
    if (a->queue_i >= a->queue_n) a->queue_i = a->queue_n ? a->queue_n - 1 : 0;
    int n = 0, gone = 0;
    for (int i = 0; i < a->set.n_recent; i++) {
        if (a->set.recent_id[i] == id) { gone = 1; continue; }
        a->set.recent_id[n] = a->set.recent_id[i];
        a->set.recent_at[n++] = a->set.recent_at[i];
    }
    a->set.n_recent = n;
    if (gone) save_settings(a);
}

/* Forgets every note the app keeps by id that is no longer in the library (when which notes were
 * deleted is not known). */
static void forget_gone(app *a)
{
    size_t n = a->queue_n + (size_t)a->set.n_recent + a->n_peaks + a->meas_ntried + (size_t)a->meas_qn + 2, k = 0;
    int64_t *ids = malloc(n * sizeof *ids);
    if (!ids) return;
    for (size_t i = 0; i < a->queue_n; i++) ids[k++] = a->queue[i];
    for (int i = 0; i < a->set.n_recent; i++) ids[k++] = a->set.recent_id[i];
    for (size_t i = 0; i < a->n_peaks; i++) ids[k++] = a->peaks[i].id;
    for (size_t i = 0; i < a->meas_ntried; i++) ids[k++] = a->meas_tried[i];
    for (int i = 0; i < a->meas_qn; i++) ids[k++] = a->meas_q[i];
    if (a->meas_run) ids[k++] = a->meas_run;
    if (a->has_now) ids[k++] = a->now.id;
    for (size_t i = 0; i < k; i++) {
        lib_note note;
        int rc = lib_note_get(a->lib, ids[i], &note);
        if (rc == TC_OK) lib_note_clear(&note);
        else if (rc == TC_E_NOTFOUND) app_note_forgotten(a, ids[i]);  /* twice is harmless */
    }
    free(ids);
}

int app_tape_delete(app *a, int64_t tape_id, lib_paths *paths)
{
    lib_note *v = NULL;
    size_t n = 0;
    if (!a || !a->lib) return TC_E_ARG;
    int listed = lib_notes_of_tape(a->lib, tape_id, &v, &n) == TC_OK;   /* its notes, while they are there */
    int rc = lib_tape_delete(a->lib, tape_id, paths);
    if (rc == TC_OK && listed)
        for (size_t i = 0; i < n; i++) app_note_forgotten(a, v[i].id);
    else if (rc == TC_OK)
        forget_gone(a);
    if (listed) lib_notes_free(v, n);
    return rc;
}

/* ---- playback ---- */

static void load_now(app *a, double start_s, double start_frac, int paused)
{
    char path[1100];
    player_src src;
    memset(&src, 0, sizeof src);
    int cleaned = a->prefer_cleaned && a->now.cleaned_path;
    if (cleaned) {
        app_path(a, a->now.cleaned_path, path, sizeof path);
        src.a = 0;
        src.b = -1;
    } else {
        app_path(a, a->now.original_path, path, sizeof path);
        src.a = a->now.start_frame;
        src.b = a->now.end_frame;
    }
    src.path = path;
    src.start_s = start_s;
    src.start_frac = start_frac;
    src.paused = paused;
    src.tag = a->now.id;
    a->now_cleaned = cleaned;
    player_load(a->pl, &src);
}

static void set_now_tape(app *a)
{
    lib_tape *t;
    size_t n;
    a->now_tape[0] = 0;
    if (lib_tapes_list(a->lib, &t, &n) != TC_OK) return;
    for (size_t i = 0; i < n; i++)
        if (t[i].id == a->now.tape_id) snprintf(a->now_tape, sizeof a->now_tape, "%s", t[i].name);
    lib_tapes_free(t, n);
}

/* Loads queue[queue_i] and starts it. */
static int start_note(app *a, double start_s)
{
    if (a->has_now) lib_note_clear(&a->now);
    a->has_now = 0;
    if (lib_note_get(a->lib, a->queue[a->queue_i], &a->now) != TC_OK) {
        player_stop(a->pl);
        return 0;
    }
    a->has_now = 1;
    set_now_tape(a);
    load_now(a, start_s, -1, 0);
    settings_add_recent(&a->set, a->now.id, (int64_t)time(NULL));
    save_settings(a);
    return 1;
}

/* Copy to tape is writing: nothing of Tapes' own is played (it could reach the tape). 1 if refused. */
static int play_refused(app *a)
{
    if (!totape_running(a)) return 0;
    app_notice(a, K_ORANGE, 5000, "nothing plays while Copy to tape writes onto the tape");
    return 1;
}

void app_play_src(app *a, const player_src *src)
{
    if (play_refused(a)) return;
    if (a->has_now) lib_note_clear(&a->now);
    a->has_now = 0;
    a->queue_n = a->queue_i = 0;
    player_load(a->pl, src);
}

void app_play(app *a, const int64_t *ids, size_t n, size_t index, double start_s)
{
    if (!n || index >= n || play_refused(a)) return;
    int64_t *q = malloc(n * sizeof *q);
    if (!q) return;
    memcpy(q, ids, n * sizeof *q);
    free(a->queue);
    a->queue = q;
    a->queue_n = n;
    a->queue_i = index;
    start_note(a, start_s);
}

void app_play_drop(app *a, int64_t note_id, int64_t tape_id)
{
    if (!a->has_now) return;
    if (a->now.id != note_id && !(tape_id && a->now.tape_id == tape_id)) return;
    player_stop(a->pl);
    lib_note_clear(&a->now);
    a->has_now = 0;
    a->queue_n = a->queue_i = 0;
}

void app_play_pause(app *a)
{
    if (!a->has_now) return;
    if (player_state(a->pl) != PL_PLAYING && play_refused(a)) return;
    switch (player_state(a->pl)) {
    case PL_PLAYING: player_pause(a->pl, 1); break;
    case PL_PAUSED: case PL_ENDED: player_pause(a->pl, 0); break;
    case PL_ERROR: case PL_IDLE: load_now(a, 0, -1, 0); break;
    case PL_LOADING: break;
    }
}

void app_stop(app *a)
{
    if (!a->has_now) return;
    pl_state st = player_state(a->pl);
    if (st == PL_PLAYING || st == PL_PAUSED || st == PL_ENDED) {
        player_pause(a->pl, 1);
        player_seek(a->pl, 0);
    }
}

void app_play_step(app *a, int dir)
{
    if (!a->has_now || !a->queue_n) return;
    long i = (long)a->queue_i + dir;
    if (i < 0 || i >= (long)a->queue_n) return;
    a->queue_i = (size_t)i;
    start_note(a, 0);
}

void app_seek(app *a, double s)
{
    if (!a->has_now) return;
    double len = player_len(a->pl);
    if (s < 0) s = 0;
    if (len > 0 && s > len) s = len;
    player_seek(a->pl, s);
}

void app_set_cleaned(app *a, int cleaned)
{
    a->prefer_cleaned = cleaned;
    if (!a->has_now) return;
    int want = cleaned && a->now.cleaned_path;
    if (want == a->now_cleaned) return;
    pl_state st = player_state(a->pl);
    double len = player_len(a->pl);
    double frac = len > 0 ? player_pos(a->pl) / len : 0;
    if (frac >= 1) frac = 0;
    load_now(a, 0, frac, st != PL_PLAYING && st != PL_LOADING);
}

void app_set_volume(app *a, int v)
{
    a->set.volume = v < 0 ? 0 : v > 100 ? 100 : v;
    player_set_volume(a->pl, a->set.volume);
}

int64_t app_now_id(const app *a) { return a->has_now ? a->now.id : 0; }

int app_now_running(app *a)
{
    pl_state s = player_state(a->pl);
    return a->has_now && (s == PL_PLAYING || s == PL_LOADING);
}

double app_now_pos(app *a)
{
    if (!a->has_now) return 0;
    if (player_state(a->pl) == PL_ENDED) return player_len(a->pl);
    return player_pos(a->pl);
}

double app_now_len(app *a) { return a->has_now ? player_len(a->pl) : 0; }

/* Next note at the end of one; stop at the end of the queue. */
static void playback_tick(app *a)
{
    player_update(a->pl);
    if (!a->has_now || player_state(a->pl) != PL_ENDED) return;
    while (a->queue_i + 1 < a->queue_n) {
        a->queue_i++;
        if (start_note(a, 0)) return;
    }
}

/* ---- library changes ---- */

void app_library_changed(app *a)
{
    if (a->has_now) {                         /* titles may have changed */
        lib_note n;
        if (lib_note_get(a->lib, a->now.id, &n) == TC_OK) {
            lib_note_clear(&a->now);
            a->now = n;
            set_now_tape(a);
        }
    }
    for (int i = 0; i < a->n_screens; i++)
        if (a->screens[i]->changed) a->screens[i]->changed(a, a->state[i]);
}

/* ---- transcription ---- */

/* A file next to the program, or (build trees: tests/) one directory up. */
/* A file that ships with the program, in whichever layout it was installed. */
static void beside_program(const char *name, int dir, char *out, size_t cap)
{
    const char *base = SDL_GetBasePath();
    tc_resource(base ? base : "", name, dir, out, cap);
}

void app_model_refresh(app *a)
{
    snprintf(a->model_dirs[0], sizeof a->model_dirs[0], "%s/models", a->root);
    beside_program("models", 1, a->model_dirs[1], sizeof a->model_dirs[1]);
    size_t n = strlen(a->model_dirs[1]);
    if (n > 1 && (a->model_dirs[1][n - 1] == '/' || a->model_dirs[1][n - 1] == '\\')) a->model_dirs[1][n - 1] = 0;
    const char *dirs[] = { a->model_dirs[0], a->model_dirs[1], NULL };
    if (speech_cannot() ||              /* no model is of use then */
        !tr_find_model(a->model_cli, a->set.model_path, dirs, a->model_path, sizeof a->model_path))
        a->model_path[0] = 0;
    if (a->tr) tr_set_model(a->tr, a->model_path);
    live_model_refresh(a);
}

int app_model_list(app *a, tr_model **out, int *n)
{
    const char *dirs[] = { a->model_dirs[0], a->model_dirs[1], NULL };
    tr_list_models(dirs, out, n);
    if (!a->model_path[0]) return *n;
    for (int i = 0; i < *n; i++)
        if (!strcmp((*out)[i].path, a->model_path)) return *n;
    /* the one in use lives elsewhere (chosen with the file dialog, --model): first */
    tr_model *v = realloc(*out, (size_t)(*n + 1) * sizeof *v);
    if (!v) return *n;
    memmove(v + 1, v, (size_t)*n * sizeof *v);
    memset(v, 0, sizeof *v);
    snprintf(v->path, sizeof v->path, "%s", a->model_path);
    const char *nm = path_name(a->model_path);
    size_t k = strlen(nm) < sizeof v->name ? strlen(nm) : sizeof v->name - 1;
    memcpy(v->name, nm, k);
    v->name[k] = 0;
    SDL_PathInfo info;
    v->size = SDL_GetPathInfo(a->model_path, &info) ? (int64_t)info.size : -1;
    v->rank = tr_model_rank(v->name);
    v->dir = -1;
    *out = v;
    return ++*n;
}

const char *const quality_names[Q_COUNT] = { "Quick", "Balanced", "Most careful" };

int app_quality_of(const char *name)
{
    if (!name) return -1;
    if (strstr(name, "large")) return Q_CAREFUL;
    if (strstr(name, "small") || strstr(name, "medium")) return Q_BALANCED;
    if (strstr(name, "base") || strstr(name, "tiny")) return Q_QUICK;
    return -1;
}

int app_quality(const app *a)
{
    return a->model_path[0] ? app_quality_of(path_name(a->model_path)) : -1;
}

/* The model of quality q in the list, -1 if there is none. */
static int quality_pick(const tr_model *m, int n, int q)
{
    int best = -1, best_score = -1;
    for (int i = 0; i < n; i++) {
        if (app_quality_of(m[i].name) != q) continue;
        /* multilingual first, then the typical one of the quality; the list's own
         * order (best first) breaks ties */
        int score = strstr(m[i].name, ".en") ? 0 : 100;
        if ((q == Q_QUICK && strstr(m[i].name, "base")) || (q == Q_BALANCED && strstr(m[i].name, "small")) ||
            (q == Q_CAREFUL && strstr(m[i].name, "turbo")))
            score += 10;
        if (score > best_score) {
            best_score = score;
            best = i;
        }
    }
    return best;
}

int app_quality_model(app *a, int q, char *out, size_t cap)
{
    tr_model *m = NULL;
    int n = 0;
    app_model_list(a, &m, &n);
    int best = quality_pick(m, n, q);
    if (best >= 0) snprintf(out, cap, "%s", m[best].path);
    free(m);
    return best >= 0;
}

void app_quality_sizes(app *a, int64_t size[Q_COUNT])
{
    tr_model *m = NULL;
    int n = 0;
    app_model_list(a, &m, &n);
    for (int q = 0; q < Q_COUNT; q++) {
        int i = quality_pick(m, n, q);
        size[q] = i >= 0 ? (m[i].size >= 0 ? m[i].size : 0) : -1;
    }
    free(m);
}

/* The quick model for the live drafts follows the models found. */
static void live_model_refresh(app *a)
{
    char path[1200];
    if (!a->live) return;
    live_set_model(a->live, !speech_cannot() && app_quality_model(a, Q_QUICK, path, sizeof path) ? path : "");
}

/* Looking for the graphics card opens its driver, which can take a moment: a job does it, once. */
static void gpu_find_run(void *d)
{
    (void)d;
    speech_gpu_find(NULL, 0);
}

static void gpu_find_done(void *ctx, void *d)
{
    (void)ctx;
    (void)d;
}

void app_gpu_find(app *a)
{
    if (a->gpu_find_sent || !a->jobs || a->set.gpu_off || speech_gpu_peek(NULL, 0) != SPEECH_GPU_LOOKING) return;
    a->gpu_find_sent = 1;
    jobs_submit(a->jobs, gpu_find_run, gpu_find_done, NULL);
}

void app_speed_key(const char *model, const char *device, char *out, size_t cap)
{
    if (!device || !device[0] || !strcmp(device, "CPU")) snprintf(out, cap, "%s", model);
    else snprintf(out, cap, "%.95s@%.150s", model, device);
}

int app_gpu_preparing(const app *a, const char *model, const char *device, int worked)
{
    if (worked || !model || !model[0] || !device || !device[0] || !strcmp(device, "CPU")) return 0;
    char key[256];
    app_speed_key(model, device, key, sizeof key);
    return !settings_gpu_ready(&a->set, key);
}

int app_tr_preparing(app *a, int64_t note_id)
{
    tr_run_info ri;
    if (!a->tr || !tr_run(a->tr, &ri) || (note_id && ri.note_id != note_id)) return 0;
    return app_gpu_preparing(a, ri.model, ri.device, ri.worked);
}

int app_live_preparing(app *a)
{
    if (!a->live) return 0;
    live_status ls;
    live_get_status(a->live, &ls);
    return (ls.state == LIVE_WORKING || ls.loading) && app_gpu_preparing(a, ls.model, ls.device, ls.worked);
}

/* The graphics card has been prepared for model: kept, so that the notice is for the first time only. */
static void gpu_prepared(app *a, const char *model, const char *device)
{
    if (!model || !model[0] || !device || !device[0] || !strcmp(device, "CPU")) return;
    char key[256];
    app_speed_key(model, device, key, sizeof key);
    for (int i = 0; i < a->set.n_gpu_ready; i++)
        if (!strcmp(a->set.gpu_ready[i], key)) return;
    settings_add_gpu_ready(&a->set, key);
    save_settings(a);
}

/* Each frame: a run on a graphics card that has been through its first piece (the transcription's, live
 * text's) has prepared it. */
static void gpu_ready_poll(app *a)
{
    tr_run_info ri;
    if (a->tr && tr_run(a->tr, &ri) && ri.worked) gpu_prepared(a, ri.model, ri.device);
    if (a->live) {
        live_status ls;
        live_get_status(a->live, &ls);
        if (ls.worked) gpu_prepared(a, ls.model, ls.device);
    }
}

double app_model_speed(app *a, const char *path)
{
    if (!path || !path[0]) return 0;
    char dev[160], key[256];
    app_gpu_find(a);                    /* until it is known: the CPU's */
    speech_gpu_device_for(path_name(path), dev, sizeof dev);     /* where it would run now */
    app_speed_key(path_name(path), dev, key, sizeof key);
    return settings_speed(&a->set, key);
}

int app_has_model(const app *a) { return a->model_path[0] != 0; }

void app_set_model(app *a, const char *path)
{
    snprintf(a->set.model_path, sizeof a->set.model_path, "%s", path);
    a->model_cli[0] = 0;                /* the user's choice wins over --model from now on */
    save_settings(a);
    app_model_refresh(a);
    int q = app_quality(a);
    app_notice(a, K_TEXT, 6000, "speech to text: %s%s%s", q >= 0 ? quality_names[q] : "own model",
               a->model_path[0] ? " \xC2\xB7 " : "", a->model_path[0] ? path_name(a->model_path) : "");
    app_library_changed(a);
}

void app_set_language(app *a, const char *code)
{
    snprintf(a->set.language, sizeof a->set.language, "%s", code && code[0] ? code : "auto");
    save_settings(a);
    if (a->tr) tr_set_language(a->tr, a->set.language);
    if (a->live) live_set_language(a->live, a->set.language);
}

/* ---- model files ---- */

/* No model is fetched or copied for a computer that cannot use it. */
static int model_of_no_use(app *a)
{
    const char *why = speech_cannot();
    if (why) app_notice(a, K_ORANGE, 10000, "%s", why);
    return why != NULL;
}

int app_model_download(app *a, const char *file)
{
    char why[400];
    if (model_of_no_use(a)) return -1;
    if (models_download(a->models, a->model_dirs[0], file, app_disk_free(a), why, sizeof why) != 0) {
        app_notice(a, K_ORANGE, 10000, "%s", why);
        return -1;
    }
    const mdl_entry *e = mdl_find(file);
    char sz[32];
    fmt_size(sz, sizeof sz, e ? e->size : 0);
    app_notice(a, K_TEXT, 6000, "downloading %s (%s) from huggingface.co", file, sz);
    app_wake_in(a, 200);
    return 0;
}

int app_model_add(app *a, const char *path)
{
    char why[400];
    if (model_of_no_use(a)) return -1;
    if (models_add_file(a->models, path, a->model_dirs[0], app_disk_free(a), why, sizeof why) != 0) {
        app_notice(a, K_ORANGE, 10000, "%s", why);
        return -1;
    }
    app_notice(a, K_TEXT, 6000, "adding %s to the models folder" ELLIPSIS, path_name(path));
    app_wake_in(a, 200);
    return 0;
}

static void SDLCALL model_file_chosen(void *ud, const char *const *list, int filter)
{
    app *a = ud;
    (void)filter;
    if (!list || !list[0]) return;                  /* cancelled or failed */
    SDL_Event e;
    SDL_zero(e);
    e.type = a->ev_model_file;
    e.user.data1 = SDL_strdup(list[0]);
    if (!SDL_PushEvent(&e)) SDL_free(e.user.data1);
}

void app_model_choose_file(app *a)
{
    static const SDL_DialogFileFilter filters[2] = { { "Whisper models (ggml-*.bin)", "bin" }, { "All files", "*" } };
    if (a->win) SDL_ShowOpenFileDialog(model_file_chosen, a, a->win, filters, 2, NULL, false);
}

int app_model_delete(app *a, const char *file)
{
    char path[1200], why[400];
    snprintf(path, sizeof path, "%s/%s", a->model_dirs[0], file);
    int in_use = !strcmp(path, a->model_path), quick = 0;
    char qp[1200];
    if (app_quality_model(a, Q_QUICK, qp, sizeof qp)) quick = !strcmp(qp, path);
    if ((in_use || quick) && app_recording(a)) {
        app_notice(a, K_ORANGE, 8000, "%s stays: a recording is running", file);
        return -1;
    }
    if (in_use && tr_busy(a->tr, NULL, NULL, NULL)) {
        app_notice(a, K_ORANGE, 8000, "%s stays: speech to text is using it", file);
        return -1;
    }
    if (models_delete(a->model_dirs[0], file, why, sizeof why) != 0) {
        app_notice(a, K_RED, 8000, "%s", why);
        return -1;
    }
    app_model_refresh(a);
    app_notice(a, K_TEXT, 6000, "%s is deleted%s", file, in_use && a->model_path[0] ? "; another model is in use" : "");
    app_library_changed(a);
    return 0;
}

void app_model_cancel(app *a)
{
    mdl_status st;
    models_get_status(a->models, &st);
    if (models_cancel(a->models))
        app_notice(a, K_TEXT, 5000, "%s: %s", st.file, st.job == MJ_ADD ? "not added" : "download cancelled");
}

int app_model_page(app *a, const char *file)
{
    char url[600];
    mdl_page_url(file, url, sizeof url);
    if (!a->win) return 0;              /* headless: nothing to show it in */
    if (!SDL_OpenURL(url)) {
        app_notice(a, K_RED, 8000, "cannot open %s: %s", url, SDL_GetError());
        return -1;
    }
    app_notice(a, K_TEXT, 10000, "the page of %s is open: once downloaded, drop the file on this window", file);
    return 0;
}

/* Each frame: a job that ended is said, and a model put in is used (Quality, live text) at once. */
static void models_tick(app *a)
{
    mdl_result r;
    while (a->models && models_poll(a->models, &r)) {
        if (r.kind == MR_INSTALLED) {
            int had = app_has_model(a);
            app_model_refresh(a);
            int q = app_quality_of(r.file);
            app_notice(a, K_GREEN, 10000, "%s is installed%s%s" DOT "%s%s", r.file, q >= 0 ? ": " : "",
                       q >= 0 ? quality_names[q] : "",
                       r.checked ? "checked" : "not checked: not one of the known models",
                       !had && app_has_model(a) ? DOT "speech to text uses it" : "");
            app_library_changed(a);
        } else {
            app_notice(a, K_RED, 12000, "%s: %s", r.file, r.msg);
        }
    }
    mdl_status st;
    models_get_status(a->models, &st);
    if (st.job != MJ_NONE) app_wake_in(a, 250);     /* its progress */
}

/* ---- the update (update.h) ---- */

/* Why Tapes cannot start again just now, NULL it can. */
static int model_job(app *a);
static const char *restart_held(app *a)
{
    record_dock_view dv;
    record_dock_view_get(a, &dv);
    return flashdlg_busy(a) ? "the dock's firmware is being written"
         : totape_running(a) ? "Copy to tape is writing onto the tape"
         : app_recording(a) || dv.running ? "a recording is running"
         : review_autosaving(a) || jobs_lane_busy(a->jobs, JOB_LANE_LIBRARY) ? "the library is being written to"
         : tr_busy(a->tr, NULL, NULL, NULL) ? "speech to text is running"
         : model_job(a) ? "a model file is being downloaded or added" : NULL;
}

void app_update_key(app *a)
{
    update_status st;
    if (!a->up) return;
    updater_get(a->up, &st);
    if (st.state == UP_DONE) {
        const char *why = restart_held(a);
        if (why) {
            app_notice(a, K_ORANGE, 8000, "not now: %s. Tapes %s is there at the next start too", why, st.version);
            return;
        }
        a->restart = 1;
        a->quit = 1;
    } else if (!updater_cancel(a->up)) {
        updater_start(a->up);
    }
}

void app_update_page(app *a)
{
    if (a->win && !SDL_OpenURL(UPDATE_PAGE)) app_notice(a, K_RED, 8000, "cannot open " UPDATE_PAGE ": %s", SDL_GetError());
}

/* Each frame: what an update came to is said, whatever is on the screen. */
static void update_tick(app *a)
{
    update_status st;
    if (!a->up) return;
    updater_get(a->up, &st);
    if (st.state == UP_LOOKING || st.state == UP_DOWNLOADING || st.state == UP_INSTALLING) app_wake_in(a, 250);
    if (st.state == a->up_seen) return;
    a->up_seen = st.state;
    if (st.state == UP_CURRENT) {
        app_notice(a, K_GREEN, 8000, "this is the newest Tapes");
    } else if (st.state == UP_DONE) {
        app_notice(a, K_GREEN, 30000, "Tapes %s is installed" DOT "restart Tapes to use it", st.version);
        app_notify(a, 0, "Tapes %s is installed. Restart Tapes to use it.", st.version);
    } else if (st.state == UP_FAILED) {
        app_notice(a, K_RED, 15000, "no update: %s", st.msg);
    }
}

/* The last thing a restart does: the program again (after an update the new one). */
static void relaunch(app *a)
{
    if (a->restart && a->up && updater_relaunch(a->up, a->re_args) != 0)
        fprintf(stderr, "tapes: cannot start again: %s\n", SDL_GetError());
    a->restart = 0;
}

/* A file dropped on the window: a .bin is a model to add; anything else is left as it was. */
static int ends_bin(const char *path)
{
    size_t n = path ? strlen(path) : 0;
    return n > 4 && !SDL_strcasecmp(path + n - 4, ".bin");
}

int app_transcribe(app *a, int64_t note_id)
{
    if (!a->tr || !app_has_model(a)) return -1;
    lib_note n;
    if (lib_note_get(a->lib, note_id, &n) != TC_OK) return -1;
    tr_item it;
    memset(&it, 0, sizeof it);
    it.note_id = n.id;
    if (n.cleaned_path) app_path(a, n.cleaned_path, it.path, sizeof it.path);
    if (n.cleaned_path && SDL_GetPathInfo(it.path, NULL)) {        /* the cleaned version, if it is there */
        it.a = 0;
        it.b = -1;
    } else {
        app_path(a, n.original_path, it.path, sizeof it.path);
        it.a = n.start_frame;
        it.b = n.end_frame;
    }
    it.audio_s = note_seconds(&n);
    lib_note_clear(&n);
    int rc = tr_queue(a->tr, &it);
    if (rc == 0) lib_tr_want(a->lib, note_id, 1);   /* asked again after an unexpected stop (recovery.h) */
    return rc;
}

int app_transcribe_cancel(app *a, int64_t note_id)
{
    if (a->lib) lib_tr_want(a->lib, note_id, 0);
    return a->tr ? tr_cancel(a->tr, note_id) : 0;
}

/* Main thread: stores finished transcripts. A cancelled or failed run stores
 * nothing, so an older transcript stays. */
static void transcribe_poll(app *a)
{
    tr_result r;
    int changed = 0;
    while (a->tr && tr_poll(a->tr, &r)) {
        lib_tr_want(a->lib, r.note_id, 0);  /* done (or failed, or cancelled): not asked again after a stop */
        if (r.worked) gpu_prepared(a, r.model, r.device);   /* a short note can end between two frames */
        if (r.status == SPEECH_OK && r.n && r.audio_s >= 5 && r.took_s > 0.1) {
            /* how fast this model runs here, for the time-left estimate (notes
             * without speech only run the detector and would flatter it) */
            char key[256];
            app_speed_key(r.model, r.device, key, sizeof key);
            settings_add_speed(&a->set, key, r.audio_s, r.took_s);
            save_settings(a);
        }
        if (r.status == SPEECH_OK) {
            int rc = lib_transcript_save(a->lib, r.note_id, r.segs, r.n, r.model, r.lang);
            if (rc == TC_OK) changed = 1;
            else if (rc != TC_E_NOTFOUND)       /* a deleted note needs nothing */
                app_notice(a, K_RED, 10000, "the text could not be saved: %s", lib_errmsg(a->lib));
        } else if (r.status == SPEECH_FAILED) {
            app_notice(a, K_RED, 12000, "speech to text failed: %s", r.msg);
        }
        tr_result_free(&r);
    }
    if (changed) app_library_changed(a);
    /* the graphics card failed (the transcription or live text): they go on on the CPU */
    char msg[400];
    unsigned g = speech_gpu_failures(msg, sizeof msg);
    if (g != a->gpu_fail_seen) {
        a->gpu_fail_seen = g;
        app_notice(a, K_ORANGE, 12000, "%s", msg);
    }
}

/* ---- library folder ---- */

static void SDLCALL library_chosen(void *ud, const char *const *list, int filter)
{
    app *a = ud;
    (void)filter;
    if (!list || !list[0]) return;
    SDL_Event ev;
    SDL_zero(ev);
    ev.type = a->ev_library;
    ev.user.data1 = SDL_strdup(list[0]);
    if (!SDL_PushEvent(&ev)) SDL_free(ev.user.data1);
}

static void SDLCALL export_dir_chosen(void *ud, const char *const *list, int filter)
{
    app *a = ud;
    (void)filter;
    if (!list || !list[0]) return;
    SDL_Event ev;
    SDL_zero(ev);
    ev.type = a->ev_export_dir;
    ev.user.data1 = SDL_strdup(list[0]);
    if (!SDL_PushEvent(&ev)) SDL_free(ev.user.data1);
}

void app_choose_export_dir(app *a)
{
    if (a->win) SDL_ShowOpenFolderDialog(export_dir_chosen, a, a->win, a->set.export_dir[0] ? a->set.export_dir : NULL, false);
}

int app_set_export_dir(app *a, const char *dir)
{
    if (!dir || strlen(dir) >= sizeof a->set.export_dir || strpbrk(dir, "\r\n")) {
        app_notice(a, K_RED, 8000, "the export folder stays: that path cannot be kept");
        return -1;
    }
    snprintf(a->set.export_dir, sizeof a->set.export_dir, "%s", dir);
    save_settings(a);
    if (dir[0]) app_notice(a, K_TEXT, 6000, "export folder: %s", dir);
    else app_notice(a, K_TEXT, 6000, "no export folder: Export asks where");
    return 0;
}

void app_choose_library(app *a)
{
    if (a->win) SDL_ShowOpenFolderDialog(library_chosen, a, a->win, a->root, false);
}

static int model_job(app *a)
{
    mdl_status st;
    models_get_status(a->models, &st);
    return st.job != MJ_NONE;
}

const char *app_library_locked(app *a)
{
    return app_recording(a) ? "a recording is running"
         : a->has_pending ? app_pending_says(a)
         : tr_busy(a->tr, NULL, NULL, NULL) ? "speech to text is running"
         : model_job(a) ? "a model file is being downloaded or added into it"
         : app_busy(a) ? "the library is busy, try again in a moment" : NULL;
}

int app_set_library(app *a, const char *dir)
{
    char root[sizeof a->root];
    if (snprintf(root, sizeof root, "%s", dir ? dir : "") >= (int)sizeof root) {
        /* cut short it would name another folder */
        app_notice(a, K_RED, 10000, "the library folder stays: the path of that folder is too long");
        return -1;
    }
    size_t n = strlen(root);
    while (n > 1 && (root[n - 1] == '/' || root[n - 1] == '\\')) root[--n] = 0;
    if (!n || !strcmp(root, a->root)) return 0;
    const char *why = app_library_locked(a);
    if (why) {
        app_notice(a, K_ORANGE, 8000, "the library folder stays: %s", why);
        return -1;
    }
    lib *nl = NULL;
    char detail[512];
    int rc = lib_open_why(root, &nl, detail, sizeof detail);
    if (rc != TC_OK) {
        app_notice(a, K_RED, 10000, "cannot open a library in %s: %s", root, detail[0] ? detail : tc_strerror(rc));
        return -1;
    }
    /* a transcript finished but not stored yet goes to the library it was made for (nothing is
     * queued or running: app_library_locked) */
    transcribe_poll(a);
    /* nothing may point into the old library any more */
    player_stop(a->pl);
    if (a->has_now) lib_note_clear(&a->now);
    a->has_now = 0;
    a->queue_n = a->queue_i = 0;
    a->n_peaks = 0;
    a->meas_ntried = 0;                     /* note ids are the old library's */
    a->meas_qn = 0;
    rcv_close(a, 1);
    lib_close(a->lib);
    a->lib = nl;
    snprintf(a->root, sizeof a->root, "%s", root);
    snprintf(a->set.root, sizeof a->set.root, "%s", root);
    rcv_open(a);                            /* that library's last run may not have ended either */
    a->disk_at = 0;                         /* the free space of the new folder's disk */
    a->set.n_recent = 0;                    /* recent notes belong to one library */
    save_settings(a);
    app_pending_reload(a);
    app_model_refresh(a);                   /* <library>/models is another folder now */
    app_library_changed(a);
    app_notice(a, K_TEXT, 6000, "library: %s", root);
    rcv_ready(a);
    return 0;
}

/* ---- Preferences ---- */

/* Refused while recording: says so. 1 if refused. */
static int recording_refuses(app *a, const char *what)
{
    if (!app_recording(a)) return 0;
    app_notice(a, K_ORANGE, 6000, "%s: a recording is running", what);
    return 1;
}

int app_recording_refuses(app *a, const char *what) { return recording_refuses(a, what); }

void app_set_save_format(app *a, int format)
{
    a->set.save_format = store_codec_of(format) ? format : AF_WAV;
    save_settings(a);
}

void app_set_save_value(app *a, int format, int value)
{
    const store_codec *c = store_codec_of(format);
    if (!c || !c->n) return;
    a->set.save_value[format] = store_value(c, value);
    save_settings(a);
}

void app_set_save_keep_full(app *a, int on)
{
    a->set.save_keep_full = on != 0;
    save_settings(a);
}

int app_set_rec_bits(app *a, int bits)
{
    if (recording_refuses(a, "the recording quality stays")) return -1;
    a->set.rec_bits = bits == 16 ? 16 : REC_BITS;
    save_settings(a);
    return 0;
}

int app_reset_split_clean(app *a)
{
    if (recording_refuses(a, "the settings stay")) return -1;
    settings_reset_split_clean(&a->set);
    save_settings(a);
    review_starting_values(a);
    app_notice(a, K_TEXT, 6000, "split and clean starting values are back to the factory values");
    return 0;
}

void app_reset_layout(app *a)
{
    settings_reset_layout(&a->set);
    save_settings(a);
    app_notice(a, K_TEXT, 6000, "the panels are back to their default sizes");
}

void app_apply_settings(app *a)
{
    fmt_set_time_format(a->set.time_fmt);
    if (a->rec) recorder_set_autostop_s(a->rec, a->set.rec_autostop_s);
    int n = a->set.tr_threads > 0 ? a->set.tr_threads : 0;
    if (a->tr) {
        tr_set_threads(a->tr, n);
        tr_set_unsure(a->tr, (float)a->set.unsure_pct / 100.0f);
    }
    /* the drafts get a third of whisper's threads: recording and the rest come first */
    if (a->live) live_set_threads(a->live, (n > 0 ? n : speech_threads()) / 3);
    speech_gpu_set(a->set.gpu_off ? SPEECH_GPU_OFF : SPEECH_GPU_AUTO);   /* for the models loaded next */
    sg_set_look(a->spec, a->set.spec_cmap, (float)a->set.spec_range_db);
}

int app_reset_all(app *a)
{
    if (recording_refuses(a, "the settings stay")) return -1;
    char model[sizeof a->model_path];
    snprintf(model, sizeof model, "%s", a->model_path);
    settings_reset_all(&a->set);
    /* everything that took a setting takes it again */
    ui_set_style(&a->ui, a->set.style);
    app_set_size(a, a->set.size);
    app_set_volume(a, a->set.volume);
    recorder_set_channel(a->rec, a->set.rec_channel);
    recorder_set_autostop(a->rec, a->set.rec_autostop);
    app_apply_settings(a);
    app_refresh_inputs(a);
    app_refresh_outputs(a);
    if (a->tr) tr_set_language(a->tr, a->set.language);
    if (a->live) live_set_language(a->live, a->set.language);
    app_model_refresh(a);
    review_starting_values(a);
    /* Record listening: the input opens again as now set */
    if (a->n_screens > TAB_RECORD && a->cur == TAB_RECORD && a->screens[TAB_RECORD]->shown)
        a->screens[TAB_RECORD]->shown(a, a->state[TAB_RECORD], 1);
    save_settings(a);
    if (strcmp(model, a->model_path) != 0) app_library_changed(a);
    app_notice(a, K_TEXT, 6000, "all settings are back to the factory values; the library folder stays");
    return 0;
}

/* file:///path with everything but letters, digits and -._~/: escaped. */
static void file_url(const char *path, char *out, size_t cap)
{
    static const char hex[] = "0123456789ABCDEF";
    int o = snprintf(out, cap, "file://%s", path[0] == '/' ? "" : "/");
    for (const unsigned char *p = (const unsigned char *)path; *p && o >= 0 && (size_t)o + 4 < cap; p++) {
        unsigned char c = *p == '\\' ? '/' : *p;
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || strchr("-._~/:", c)) {
            out[o++] = (char)c;
        } else {
            out[o++] = '%';
            out[o++] = hex[c >> 4];
            out[o++] = hex[c & 15];
        }
    }
    if (o >= 0 && (size_t)o < cap) out[o] = 0;
}

int app_open_path(app *a, const char *path)
{
    if (!a->win) return 0;              /* headless: nothing to show it in */
    char url[3400];
    file_url(path, url, sizeof url);
    if (!SDL_OpenURL(url)) {
        app_notice(a, K_RED, 8000, "cannot open %s: %s", path_name(path), SDL_GetError());
        return -1;
    }
    return 0;
}

int app_open_models_folder(app *a)
{
    const char *dir = a->model_dirs[0];
    if (!SDL_CreateDirectory(dir)) {
        app_notice(a, K_RED, 8000, "cannot make the folder %s: %s", dir, SDL_GetError());
        return -1;
    }
    if (!a->win) return 0;              /* headless: nothing to show it in */
    char url[3400];
    file_url(dir, url, sizeof url);
    if (!SDL_OpenURL(url)) {
        app_notice(a, K_RED, 8000, "cannot open the folder: %s", SDL_GetError());
        return -1;
    }
    return 0;
}

/* ---- init / shutdown ---- */

/* The dock thread tells the loop its status changed. */
static void dock_changed(void *ctx)
{
    app *a = ctx;
    SDL_Event e;
    SDL_zero(e);
    e.type = a->ev_wake;
    SDL_PushEvent(&e);
}

/* Starts looking for the dock. A screenshot never opens a serial port (as it
 * never opens a sound input): it only says where it would look. Nor does it look
 * while "Connect automatically" is off, until Search or Connect asks for it (a port
 * named on the command line or the fake dock: as asked). */
static void dock_start(app *a)
{
    dock_options d;
    memset(&d, 0, sizeof d);
    d.on_change = dock_changed;
    d.ctx = a;
    const char *port[1], *only = a->fake_dock ? fakedock_path(a->fake_dock) : NULL;
    const char *extra = a->dock_cli_port[0] ? a->dock_cli_port : a->set.dock_port[0] ? a->set.dock_port : NULL;
    if (only) {
        port[0] = only;
        d.ports = port;
        d.n_ports = 1;
    } else {
        d.extra_port = extra;
        a->dock_waiting = !a->set.dock_auto && !a->dock_cli_port[0] && !a->dock_asked;
        d.offline = !a->win || a->dock_waiting;         /* a screenshot never opens a serial port */
    }
    a->dock = dock_create(&d);
}

int app_dock_restart(app *a)
{
    if (flashdlg_busy(a)) {
        app_notice(a, K_ORANGE, 6000, "the dock stays as it is: its firmware is being written");
        return -1;
    }
    if (totape_running(a)) {
        app_notice(a, K_ORANGE, 6000, "the dock stays as it is: Copy to tape is running");
        return -1;
    }
    int cs = a->n_screens > TAB_RECORD ? (int)record_dock_copy_state(a) : CT_IDLE;
    if (app_recording(a) || (cs != CT_IDLE && cs != CT_DONE && cs != CT_CANCELLED && cs != CT_FAILED)) {
        app_notice(a, K_ORANGE, 6000, "the dock stays as it is: %s", app_recording(a) ? "a recording is running"
                                                                                      : "a copy is running");
        return -1;
    }
    dock_destroy(a->dock);
    a->dock = NULL;
    dock_start(a);
    return 0;
}

int app_dock_search(app *a)
{
    if (a->dock_waiting) {                              /* not looking by itself: from now on it does */
        a->dock_asked = 1;
        return app_dock_restart(a);
    }
    if (a->dock) dock_rescan(a->dock);
    return a->dock ? 0 : -1;
}

static void live_tap(void *ud, const float *x, int64_t n, int64_t frame) { live_feed(ud, x, n, frame); }

/* ---- the library folder kept in the settings is missing ---- */

typedef struct {
    SDL_AtomicInt done;
    char path[sizeof ((app *)0)->root];
} folder_pick;

static void SDLCALL missing_folder_chosen(void *ud, const char *const *list, int filter)
{
    folder_pick *p = ud;
    (void)filter;
    if (list && list[0]) snprintf(p->path, sizeof p->path, "%s", list[0]);
    SDL_SetAtomicInt(&p->done, 1);
}

/* The folder dialog, waited for (before the main loop runs). 0 and the folder in out, or -1 when
 * it was cancelled. */
static int missing_choose(app *a, char *out, size_t cap)
{
    folder_pick *p = calloc(1, sizeof *p);         /* the dialog may answer from its own thread */
    if (!p) return -1;
    char start[sizeof a->root];
    snprintf(start, sizeof start, "%s", a->root);
    char *slash = strrchr(start, '/');
#ifdef _WIN32
    char *bs = strrchr(start, '\\');
    if (!slash || (bs && bs > slash)) slash = bs;
#endif
    if (slash && slash > start) *slash = 0;        /* where the folder was, if that is still there */
    SDL_ShowOpenFolderDialog(missing_folder_chosen, p, a->win, SDL_GetPathInfo(start, NULL) ? start : NULL, false);
    while (!SDL_GetAtomicInt(&p->done)) {
        SDL_Event e;
        SDL_WaitEventTimeout(&e, 100);
    }
    int rc = p->path[0] ? 0 : -1;
    if (!rc) snprintf(out, cap, "%s", p->path);
    free(p);
    return rc;
}

/* Tapes does not quietly make a new, empty library where the folder was: that looks as if every
 * tape were lost. It asks: where the folder is now, a new empty library there after all, or quit.
 * 0 to go on with a->root (perhaps another folder now), 1 to quit. */
static int library_missing(app *a, const app_options *o)
{
    for (;;) {
        int choice = o->missing_library;
        if (choice == APP_MISSING_ASK && !a->win) {
            fprintf(stderr, "tapes: the library folder %s is missing (moved, renamed, or on a drive that is not "
                    "connected); start with --library DIR\n", a->root);
            return 1;                               /* headless: nobody to ask, and nothing is made */
        }
        if (choice == APP_MISSING_ASK) {
            char msg[1400];
            snprintf(msg, sizeof msg,
                     "The library folder is missing:\n\n%s\n\n"
                     "It may have been moved or renamed, or it is on a drive that is not connected.\n\n"
                     "Choose the folder where it is now, or make a new empty library in its old place.",
                     a->root);
            const SDL_MessageBoxButtonData buttons[] = {
                { SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, APP_MISSING_CHOOSE, "Choose folder\xE2\x80\xA6" },
                { 0, APP_MISSING_CREATE, "Make a new empty library there" },
                { SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, APP_MISSING_QUIT, "Quit" },
            };
            SDL_MessageBoxData box;
            SDL_zero(box);
            box.flags = SDL_MESSAGEBOX_WARNING | SDL_MESSAGEBOX_BUTTONS_LEFT_TO_RIGHT;
            box.window = a->win;
            box.title = "Tapes: the library folder is missing";
            box.message = msg;
            box.numbuttons = (int)(sizeof buttons / sizeof *buttons);
            box.buttons = buttons;
            if (!SDL_ShowMessageBox(&box, &choice)) {
                fprintf(stderr, "tapes: the library folder %s is missing: %s\n", a->root, SDL_GetError());
                return 1;
            }
        }
        if (choice == APP_MISSING_CREATE) return 0;
        if (choice != APP_MISSING_CHOOSE) return 1;  /* Quit, or the box closed */
        char dir[sizeof a->root];
        if (o->missing_library_dir) snprintf(dir, sizeof dir, "%s", o->missing_library_dir);
        else if (!a->win || missing_choose(a, dir, sizeof dir) != 0) {
            if (o->missing_library == APP_MISSING_CHOOSE) return 1;
            continue;                               /* cancelled: ask again */
        }
        size_t n = strlen(dir);
        while (n > 1 && (dir[n - 1] == '/' || dir[n - 1] == '\\')) dir[--n] = 0;
        if (!n || !SDL_GetPathInfo(dir, NULL)) {
            if (o->missing_library != APP_MISSING_ASK) return 1;
            continue;
        }
        snprintf(a->root, sizeof a->root, "%s", dir);
        snprintf(a->set.root, sizeof a->set.root, "%s", dir);
        a->set.n_recent = 0;                        /* recent notes belong to one library */
        return 0;
    }
}

int app_init(app *a, const app_options *o)
{
    memset(a, 0, sizeof *a);
    a->save_settings = o->save_settings;
    a->virtual_input = o->virtual_input;
    a->prefer_cleaned = 1;
    a->disk_free = -1;
    a->disk_total = -1;

    SDL_SetAppMetadata("Tapes", TAPES_VERSION, TAPES_APP_ID);
    SDL_SetHint(SDL_HINT_WINDOWS_INTRESOURCE_ICON, "1");           /* the icon in tapes.rc */
    SDL_SetHint(SDL_HINT_WINDOWS_INTRESOURCE_ICON_SMALL, "1");
#ifdef __linux__
    /* SDL may pick XWayland on a Wayland desktop, which the compositor then
     * scales up as a blurry bitmap on a scaled display. Ask for Wayland first;
     * a driver named in the environment still wins. */
    if (!o->headless && !SDL_getenv("SDL_VIDEO_DRIVER") && !SDL_getenv("SDL_VIDEODRIVER"))
        SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "wayland,x11");
#endif
    /* a driver named in the process environment (SDL_AUDIO_DRIVER=dummy, say), as a hint again at
     * every start: SDL reads its own copy of the environment, taken once, which misses a variable
     * set later in the process and a hint SDL_Quit reset (the tests start several apps) */
    {
        const char *ad = SDL_getenv_unsafe("SDL_AUDIO_DRIVER"), *vd = SDL_getenv_unsafe("SDL_VIDEO_DRIVER");
        if (ad && *ad) SDL_SetHint(SDL_HINT_AUDIO_DRIVER, ad);
        if (vd && *vd) SDL_SetHint(SDL_HINT_VIDEO_DRIVER, vd);
    }
    Uint32 flags = SDL_INIT_EVENTS | SDL_INIT_AUDIO | (o->headless ? 0 : SDL_INIT_VIDEO);
    if (!SDL_Init(flags)) {
        /* without audio the library still works; playback reports the error */
        if (!SDL_Init(flags & ~(Uint32)SDL_INIT_AUDIO)) {
            fprintf(stderr, "tapes: SDL_Init: %s\n", SDL_GetError());
            return -1;
        }
    }
    if (o->headless) SDL_InitSubSystem(SDL_INIT_VIDEO);   /* clipboard; fine to fail */

    if (o->settings_path) {
        snprintf(a->settings_path, sizeof a->settings_path, "%s", o->settings_path);
    } else {
        char *pref = SDL_GetPrefPath(NULL, "tapes");
        snprintf(a->settings_path, sizeof a->settings_path, "%ssettings.txt", pref ? pref : "./");
        SDL_free(pref);
    }
    /* a settings file there but unreadable: this session runs on defaults and never writes the
     * file, so the user's settings (and library folder) are still there next time */
    int settings_bad = settings_load(&a->set, a->settings_path) != 0;
    if (settings_bad) {
        fprintf(stderr, "tapes: cannot read %s: using defaults, settings are not saved this time\n", a->settings_path);
        a->save_settings = 0;
    }
    if (o->style >= 0 && o->style < STYLE_COUNT) a->set.style = o->style;
    /* the GPU setting before speech first runs (Off never opens the driver); macOS sets Metal up
     * now, on this thread (speech.h) */
    speech_gpu_set(a->set.gpu_off ? SPEECH_GPU_OFF : SPEECH_GPU_AUTO);
    speech_gpu_early();
    int saved_root = !(o->library && *o->library) && a->set.root[0];    /* not the first run's default folder */
    if (choose_root(a, o) != 0) return -1;

    Uint32 ev = SDL_RegisterEvents(8);
    if (ev == 0) { fprintf(stderr, "tapes: no user events\n"); return -1; }
    a->ev_wake = ev;
    a->ev_folder = ev + 1;
    a->ev_file = ev + 2;
    a->ev_library = ev + 3;
    a->ev_export_dir = ev + 4;
    a->ev_model_file = ev + 5;
    a->ev_flash_file = ev + 6;
    a->ev_totape_file = ev + 7;

    if (create_target(a, o) != 0) {
        fprintf(stderr, "tapes: cannot create the %s: %s\n", o->headless ? "surface" : "window", SDL_GetError());
        return -1;
    }
    a->fonts = fonts_create(a->ren);
    if (!a->fonts) { fprintf(stderr, "tapes: cannot load the fonts\n"); return -1; }
    ui_init(&a->ui, a->ren, a->fonts, a->set.style);

    /* the folder kept in the settings is gone: asked, never made again without a word */
    if (saved_root && !SDL_GetPathInfo(a->root, NULL) && library_missing(a, o) != 0) return 1;

    char why[1200];
    int rc = lib_open_why(a->root, &a->lib, why, sizeof why);
    if (rc != TC_OK) {
        if (strstr(why, "damaged")) {       /* point at the library's own backups; nothing is repaired */
            libcare_usage u;
            size_t k = strlen(why);
            if (libcare_usage_of(a->root, &u) == 0 && u.backups > 0) {
                char when[64];
                fmt_date(when, sizeof when, u.newest_backup);
                snprintf(why + k, sizeof why - k, ". Tapes did not try to repair it. Backups of it are in %s/%s, the "
                         "newest from %s: keep a copy of the whole folder, then put that backup in place of tapes.db",
                         a->root, LIBCARE_DIR, when);
            } else {
                snprintf(why + k, sizeof why - k, ". Tapes did not try to repair it, and there is no backup of it in "
                         "%s/%s: keep a copy of the whole folder before anything else", a->root, LIBCARE_DIR);
            }
        }
        fprintf(stderr, "tapes: cannot open the library in %s: %s\n", a->root, why[0] ? why : tc_strerror(rc));
        if (a->win) {
            char msg[1800];
            if (why[0]) snprintf(msg, sizeof msg, "Cannot open the library in\n%s\n\n%s", a->root, why);
            else snprintf(msg, sizeof msg, "Cannot open the library in\n%s\n(%s)", a->root, tc_strerror(rc));
            SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Tapes", msg, a->win);
        }
        return -1;
    }
    if (rcv_open(a) != 0) { fprintf(stderr, "tapes: out of memory\n"); return -1; }
    a->jobs = jobs_create(a->ev_wake, jobs_threads_wanted());
    a->pl = player_create(a->ev_wake);
    a->rec = recorder_create();
    a->tr = tr_create(a->ev_wake);
    a->live = live_create(a->ev_wake);
    a->models = models_create(a->ev_wake);
    if (!a->jobs || !a->pl || !a->rec || !a->tr || !a->live || !a->models) { fprintf(stderr, "tapes: out of memory\n"); return -1; }
    a->up = updater_create(TAPES_VERSION, a->ev_wake);          /* none: no Update key */
    {
        const char *k[4] = { "--library", "--settings", "--dock-port", "--model" };
        const char *v[4] = { o->library, o->settings_path, o->dock_port, o->model };
        for (int i = 0, n = 0; i < 4; i++)
            if (v[i] && *v[i]) {
                a->re_args[n++] = k[i];
                a->re_args[n++] = v[i];
            }
    }
    a->spec = sg_create(a->ren, a->ev_wake);       /* none: the views show the waveform only */
    if (o->dock_port) snprintf(a->dock_cli_port, sizeof a->dock_cli_port, "%s", o->dock_port);
    if (o->serial_dev_dir) snprintf(a->serial_dev_dir, sizeof a->serial_dev_dir, "%s", o->serial_dev_dir);
    if (o->fake_dock) {
        fakedock_options fo;
        memset(&fo, 0, sizeof fo);
        a->fake_dock = fakedock_create(&fo);
        if (!a->fake_dock) fprintf(stderr, "tapes: --fake-dock needs a POSIX system\n");
    }
    dock_start(a);
    if (o->model) snprintf(a->model_cli, sizeof a->model_cli, "%s", o->model);
    beside_program(TAPES_VAD_FILE, 0, a->vad_path, sizeof a->vad_path);
    tr_set_vad(a->tr, a->vad_path);
    tr_set_language(a->tr, a->set.language);
    live_set_vad(a->live, a->vad_path);
    live_set_language(a->live, a->set.language);
    app_apply_settings(a);                         /* threads, the auto-stop, the spectrogram's look ... */
    recorder_set_tap(a->rec, live_tap, a->live);
    recorder_set_channel(a->rec, a->set.rec_channel);
    app_model_refresh(a);
    player_set_volume(a->pl, a->set.volume);
    if (o->fake_inputs) app_set_fake_inputs(a, o->fake_inputs);
    else app_refresh_inputs(a);
    if (o->fake_outputs) app_set_fake_outputs(a, o->fake_outputs);
    else app_refresh_outputs(a);
    totape_init(a);
    app_pending_reload(a);

    a->screens[a->n_screens++] = &library_screen;
    a->screens[a->n_screens++] = &record_screen;
    a->screens[a->n_screens++] = &review_screen;
    a->screens[a->n_screens++] = &dock_screen;
    for (int i = 0; i < a->n_screens; i++) {
        a->state[i] = a->screens[i]->create(a);
        if (!a->state[i]) { fprintf(stderr, "tapes: cannot create a view\n"); return -1; }
    }
    rcv_ready(a);                                  /* after an unexpected stop: what was put right */
    if (settings_bad)
        app_notice(a, K_RED, 30000, "cannot read the settings file %s: defaults this time, settings are not saved",
                   a->settings_path);
    app_draw(a);
    return 0;
}

void app_shutdown(app *a)
{
    SDL_SetAtomicInt(&a->stopping, 1);
    if (a->lw > 0 && a->lh > 0) {
        a->set.win_w = (int)a->lw;
        a->set.win_h = (int)a->lh;
    }
    if (a->lib) save_settings(a);
    a->care.stop = 1;                /* a backup or a check under way gives up */
    if (a->tr) tr_cancel_all(a->tr); /* quitting cancels the transcription; nothing is stored */
    models_destroy(a->models);       /* our curl is killed; its .part stays for the next Download */
    a->models = NULL;
    if (a->n_screens && a->state[TAB_RECORD]) record_stop_keep(a);   /* a recording is never lost */
    flashdlg_free(a);                /* a flash under way stops (Ctrl+Q asked first) */
    docdlg_free(a);
    totape_quit(a);                  /* Copy to tape stops its sound and presses STOP */
    notify_quit();
    dock_destroy(a->dock);           /* presses STOP: the recorder is not left running */
    a->dock = NULL;
    fakedock_destroy(a->fake_dock);
    a->fake_dock = NULL;
    if (a->win) SDL_HideWindow(a->win);   /* gone at once, while whisper ends the step it is in */
    if (a->rec) recorder_set_tap(a->rec, NULL, NULL);
    if (a->live) live_stop(a->live);  /* its draft step gives way now; waited for below */
    recorder_destroy(a->rec);
    player_destroy(a->pl);
    jobs_destroy(a->jobs);           /* before the views: jobs may point into them */
    doomed_tick(a, 1);               /* the jobs that held them are gone */
    totape_free(a);
    prefs_closed(a);
    if (a->lib) care_quit(a);        /* "on quit": a copy of tapes.db, now nothing else uses it */
    for (int i = 0; i < a->n_screens; i++)
        if (a->state[i]) a->screens[i]->destroy(a, a->state[i]);
    sg_destroy(a->spec);             /* after the views, before the renderer: it holds textures */
    a->spec = NULL;
    if (a->has_pending) lib_pending_free(&a->pending);
    if (a->has_now) lib_note_clear(&a->now);
    free(a->queue);
    free(a->peaks);
    free(a->meas_tried);
    rcv_close(a, 1);                 /* a normal end: the library's marker goes */
    lib_close(a->lib);
    splitter_shutdown();
    ui_free(&a->ui);
    fonts_destroy(a->fonts);
    if (a->ren) SDL_DestroyRenderer(a->ren);
    if (a->surface) SDL_DestroySurface(a->surface);
    if (a->win) SDL_DestroyWindow(a->win);
    /* The recording, the library and the settings are closed. whisper checks for
     * cancelling between its steps only, one step of a big model on a slow computer
     * takes long, and a model load cannot be cancelled at all: wait for the live text
     * and the transcriber at most 2 s each, then end the process without them. */
    if (!a->restart) {
        updater_destroy(a->up);      /* a download stops; files being swapped are finished */
        a->up = NULL;
    }
    if (a->live && !live_destroy_wait(a->live, 2000)) {
        relaunch(a);
        fprintf(stderr, "tapes: the live text did not end within 2 s; quitting without it\n");
        fflush(NULL);
        _Exit(0);
    }
    a->live = NULL;
    if (a->tr && !tr_destroy_wait(a->tr, 2000)) {
        relaunch(a);
        fprintf(stderr, "tapes: the speech step did not end within 2 s; quitting without it\n");
        fflush(NULL);
        _Exit(0);
    }
    a->tr = NULL;
    relaunch(a);
    updater_destroy(a->up);
    SDL_Quit();
    memset(a, 0, sizeof *a);
}

/* ---- events ---- */

static void to_logical(app *a, float *x, float *y)
{
    float d = a->win ? SDL_GetWindowPixelDensity(a->win) : 1;
    if (d <= 0) d = 1;
    *x = *x * d / a->scale;
    *y = *y * d / a->scale;
}

int app_set_tab(app *a, int tab)
{
    if (tab < 0 || tab >= a->n_screens) return -1;
    if (tab == a->cur) return 0;
    /* a recording keeps to Record and Dock: a copy of the dock is followed on either */
    int rec_views = (tab == TAB_RECORD || tab == TAB_DOCK) && (a->cur == TAB_RECORD || a->cur == TAB_DOCK);
    if (app_recording(a) && !rec_views) {
        app_notice(a, K_ORANGE, 4000, "recording: stop it first (S)");
        return -1;
    }
    ui_menu_close(&a->ui);
    int old = a->cur;
    a->cur = tab;
    if (a->screens[old]->shown) a->screens[old]->shown(a, a->state[old], 0);
    if (a->screens[tab]->shown) a->screens[tab]->shown(a, a->state[tab], 1);
    return 0;
}

/* Ctrl+Q or closing the window: a recording needs a second request, then it is
 * stopped and kept as the side waiting for review. */
static void request_quit(app *a)
{
    if (flashdlg_busy(a) && !a->quit) {
        /* quitting stops the flash: the dock then has no working firmware until it is flashed again */
        Uint64 now = SDL_GetTicks();
        if (!a->quit_busy_until || now > a->quit_busy_until) {
            a->quit_busy_until = now + 8000;
            app_notice(a, K_ORANGE, 8000, "the dock's firmware is being written \xC2\xB7 press " UI_CMD "+Q again to stop it and quit");
            return;
        }
        a->quit = 1;
        return;
    }
    if (totape_running(a) && !a->quit) {
        /* Copy to tape writes onto the tape: quitting stops it (the sound stops, the dock presses STOP) */
        Uint64 now = SDL_GetTicks();
        if (!a->quit_busy_until || now > a->quit_busy_until) {
            a->quit_busy_until = now + 8000;
            app_notice(a, K_ORANGE, 8000, "Copy to tape is writing onto the tape \xC2\xB7 press " UI_CMD "+Q again to stop it and quit");
            return;
        }
        totape_cancel(a);                                       /* the sound stops, STOP goes to the dock now */
        a->quit = 1;
        return;
    }
    if (app_recording(a) && !a->quit_armed) {
        a->quit_armed = 1;
        app_notice(a, K_ORANGE, 8000, "recording \xC2\xB7 press " UI_CMD "+Q again to stop and quit");
        return;
    }
    if (app_recording(a)) record_stop_keep(a);
    else if (jobs_lane_busy(a->jobs, JOB_LANE_LIBRARY) && !a->quit) {
        /* a Save (or an import, an export, a backup) is not finished: quitting drops it, so it asks
         * first. The side stays waiting for review either way. */
        Uint64 now = SDL_GetTicks();
        if (!a->quit_busy_until || now > a->quit_busy_until) {
            a->quit_busy_until = now + 8000;
            app_notice(a, K_ORANGE, 8000, "saving into the library \xC2\xB7 press " UI_CMD "+Q again to quit without finishing");
            return;
        }
    }
    a->quit = 1;
}

static void transport(app *a, int action)
{
    if (action == TP_REC && a->cur != TAB_RECORD) {
        app_set_tab(a, TAB_RECORD);
        return;
    }
    const screen *sc = a->screens[a->cur];
    if (sc->transport) sc->transport(a, a->state[a->cur], action);
}

/* Shows Help or Preferences, or (which = the one open, or DLG_NONE) closes it. */
static void open_dialog(app *a, int which)
{
    int next = a->dialog == which ? DLG_NONE : which;
    if (a->dialog == DLG_FLASH && next != DLG_FLASH && flashdlg_busy(a)) return;     /* it stays while it flashes */
    ui_menu_close(&a->ui);
    if (a->dialog == DLG_PREFS && next != DLG_PREFS && !app_has_model(a)) {
        /* speech to text files put into the folder meanwhile are used now */
        app_model_refresh(a);
        if (app_has_model(a)) app_library_changed(a);
    }
    a->pref_confirm = 0;
    prefs_closed(a);
    if (a->dialog == DLG_DOC && next != DLG_DOC) docdlg_closed(a);   /* typing ends; but for Save nothing is exported */
    a->dialog_notice_gen = a->notice_gen;
    a->dlg_scroll = 0;
    a->dialog = next;
    lay_release(&a->lay);
}

static void close_dialog(app *a)
{
    if (a->dialog) open_dialog(a, a->dialog);
}

void app_dialog(app *a, int which) { open_dialog(a, which); }
void app_quit_request(app *a) { request_quit(a); }

int app_cmd_key(app *a, const SDL_Event *e)
{
    if (e->type != SDL_EVENT_KEY_DOWN || !(e->key.mod & UI_KMOD_CMD)) return 0;
    switch (e->key.key) {
    case SDLK_Q: request_quit(a); return 1;
    case SDLK_EQUALS: case SDLK_PLUS: case SDLK_KP_PLUS: app_set_size(a, a->set.size + 1); return 1;
    case SDLK_MINUS: case SDLK_KP_MINUS: if (a->set.size > 0) app_set_size(a, a->set.size - 1); return 1;
    case SDLK_0: case SDLK_KP_0: app_set_size(a, 0); return 1;
    case SDLK_COMMA: open_dialog(a, DLG_PREFS); return 1;
    default: return 0;
    }
}

/* Clicks and keys while Help is open (Preferences: prefs_event). 1 = used. */
static int dialog_event(app *a, SDL_Event *e)
{
    if (!a->dialog) return 0;
    if (a->dialog == DLG_PREFS) return prefs_event(a, e);
    if (a->dialog == DLG_FLASH) return flashdlg_event(a, e);
    if (a->dialog == DLG_DOC) return docdlg_event(a, e);
    switch (e->type) {
    case SDL_EVENT_MOUSE_BUTTON_DOWN: {
        const ui_hitbox *h = ui_hit_at(&a->ui, e->button.x, e->button.y);
        if (!h) { close_dialog(a); return 1; }
        switch (h->id) {
        case HIT_DIALOG_CLOSE: close_dialog(a); break;
        case HIT_DIALOG: break;
        case HIT_GEAR: open_dialog(a, DLG_PREFS); break;
        case HIT_HELP: open_dialog(a, DLG_HELP); break;
        default: close_dialog(a); break;
        }
        return 1;
    }
    case SDL_EVENT_MOUSE_WHEEL: {
        float dx, dy;
        ui_wheel_d(&e->wheel, 0, &dx, &dy);
        a->dlg_scroll -= dy * 48;                   /* a dialog taller than the window scrolls */
        return 1;
    }
    case SDL_EVENT_MOUSE_BUTTON_UP: case SDL_EVENT_TEXT_INPUT:
        return 1;
    case SDL_EVENT_KEY_DOWN: {
        SDL_Keycode k = e->key.key;
        if (app_cmd_key(a, e)) return 1;               /* Ctrl+Q, Ctrl +/-/0, Ctrl+, as anywhere */
        if (k == SDLK_ESCAPE || k == SDLK_RETURN) close_dialog(a);
        else if (k == SDLK_PAGEDOWN || k == SDLK_DOWN) a->dlg_scroll += k == SDLK_DOWN ? 48 : a->lh * 0.6f;
        else if (k == SDLK_PAGEUP || k == SDLK_UP) a->dlg_scroll -= k == SDLK_UP ? 48 : a->lh * 0.6f;
        else if (k == SDLK_HOME) a->dlg_scroll = 0;
        else if (k == SDLK_END) a->dlg_scroll = 1e6f;
        else if (k == SDLK_F1 || k == SDLK_QUESTION || (k == SDLK_SLASH && (e->key.mod & SDL_KMOD_SHIFT)))
            open_dialog(a, DLG_HELP);
        return 1;
    }
    default:
        return 0;
    }
}

void app_handle_event(app *a, SDL_Event *e)
{
    ui *u = &a->ui;
    if (e->type == a->ev_file) {
        char *path = e->user.data1;
        if (path) record_import(a, path);
        SDL_free(path);
        return;
    }
    if (e->type == a->ev_totape_file) {
        char *path = e->user.data1;
        if (path) totape_set_file(a, path);
        SDL_free(path);
        return;
    }
    if (e->type == a->ev_export_dir) {
        char *path = e->user.data1;
        if (path) app_set_export_dir(a, path);
        SDL_free(path);
        return;
    }
    if (e->type == a->ev_model_file) {
        char *path = e->user.data1;
        if (path) app_model_add(a, path);
        SDL_free(path);
        return;
    }
    if (e->type == a->ev_flash_file) {
        char *path = e->user.data1;
        if (path) flashdlg_set_file(a, path);
        SDL_free(path);
        return;
    }
    if (e->type == a->ev_library) {
        char *path = e->user.data1;
        if (path) app_set_library(a, path);
        SDL_free(path);
        return;
    }
    switch (e->type) {
    case SDL_EVENT_QUIT:
        request_quit(a);
        return;
    case SDL_EVENT_WINDOW_DISPLAY_CHANGED: case SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED:
        display_changed(a);
        return;
    case SDL_EVENT_WINDOW_MOUSE_LEAVE:
        u->mouse_in = 0;
        return;
    case SDL_EVENT_DROP_FILE:
        if (a->dialog == DLG_FLASH) {               /* Firmware update is open: the file is for it */
            flashdlg_set_file(a, e->drop.data);
            return;
        }
        if (ends_bin(e->drop.data)) {
            app_model_add(a, e->drop.data);
            return;
        }
        break;
    case SDL_EVENT_AUDIO_DEVICE_ADDED: case SDL_EVENT_AUDIO_DEVICE_REMOVED:
    case SDL_EVENT_AUDIO_DEVICE_FORMAT_CHANGED:
        if (e->adevice.recording) app_refresh_inputs(a);
        else if (e->type != SDL_EVENT_AUDIO_DEVICE_FORMAT_CHANGED) app_refresh_outputs(a);
        /* the recorder may have lost its device whatever the view */
        if (a->n_screens > TAB_RECORD) a->screens[TAB_RECORD]->event(a, a->state[TAB_RECORD], e);
        return;
    case SDL_EVENT_MOUSE_MOTION:
        to_logical(a, &e->motion.x, &e->motion.y);
        u->mx = e->motion.x;
        u->my = e->motion.y;
        u->mouse_in = 1;
        break;
    case SDL_EVENT_MOUSE_BUTTON_DOWN: case SDL_EVENT_MOUSE_BUTTON_UP:
        to_logical(a, &e->button.x, &e->button.y);
        u->mx = e->button.x;
        u->my = e->button.y;
        u->mouse_in = 1;
        break;
    case SDL_EVENT_MOUSE_WHEEL:
        /* A touchpad sends a stream of small parts of a notch where a mouse wheel sends whole
         * ones: each handler moves in proportion (ui_wheel_d). With Ctrl it zooms the view under
         * the pointer (Review's editor), and does nothing anywhere else. */
        to_logical(a, &e->wheel.mouse_x, &e->wheel.mouse_y);
        if ((SDL_GetModState() & SDL_KMOD_CTRL) && (a->dialog || u->menu.open)) return;
        break;
#if UI_HAS_PINCH
    case SDL_EVENT_PINCH_BEGIN: case SDL_EVENT_PINCH_UPDATE: case SDL_EVENT_PINCH_END:
        /* two fingers drawn apart or together: the view under the pointer zooms (the view's own) */
        if (!a->dialog && !u->menu.open && a->n_screens) a->screens[a->cur]->event(a, a->state[a->cur], e);
        return;
#endif
    default:
        break;
    }
    if (dialog_event(a, e)) return;

    /* an open drop-down menu takes everything first */
    int id, arg, idx;
    int m = ui_menu_event(u, e, &id, &arg, &idx);
    if (m == 2) {
        const screen *sc = a->screens[a->cur];
        if (sc->choose) sc->choose(a, a->state[a->cur], id, arg, idx);
        return;
    }
    if (m == 1) return;

    float kv;
    int zoom_wheel = e->type == SDL_EVENT_MOUSE_WHEEL && (SDL_GetModState() & SDL_KMOD_CTRL);
    int k = zoom_wheel ? 0 : ui_knob_event(u, e, &id, &arg, &kv);
    if (k) {
        const screen *sc = a->screens[a->cur];
        if (k >= 2 && sc->knob) sc->knob(a, a->state[a->cur], id, arg, kv, k == 3);
        return;
    }

    /* the borders between panels */
    int sp = splitter_event(&a->lay, e);
    if (sp) {
        if (sp == 2) save_settings(a);
        return;
    }

    if (e->type == SDL_EVENT_MOUSE_BUTTON_DOWN && e->button.button == SDL_BUTTON_LEFT) {
        const ui_hitbox *h = ui_hit_at(u, e->button.x, e->button.y);
        if (h) {
            switch (h->id) {
            case HIT_TAB: app_set_tab(a, h->arg); return;
            case HIT_TP: transport(a, h->arg); return;
            case HIT_GEAR: open_dialog(a, DLG_PREFS); return;
            case HIT_HELP: open_dialog(a, DLG_HELP); return;
            case HIT_GO_RECORD: app_set_tab(a, TAB_RECORD); return;
            case HIT_GO_REVIEW: app_set_tab(a, TAB_REVIEW); return;
            default: break;
            }
        }
    }
    if (e->type == SDL_EVENT_KEY_DOWN) {
        SDL_Keymod mod = e->key.mod;
        SDL_Keycode key = e->key.key;
        if (app_cmd_key(a, e)) return;
        /* ? (shift+/ wherever the layout has it) or F1: Help. F1 types nothing, so it opens Help
         * while a text field has the keys too. */
        int qmark = !(mod & (UI_KMOD_CMD | SDL_KMOD_CTRL | SDL_KMOD_ALT)) &&
                    (key == SDLK_QUESTION || (key == SDLK_SLASH && (mod & SDL_KMOD_SHIFT)));
        if (key == SDLK_F1 || (qmark && !a->text_input)) {
            open_dialog(a, DLG_HELP);
            return;
        }
        if (!a->text_input && !(mod & (UI_KMOD_CMD | SDL_KMOD_CTRL | SDL_KMOD_ALT)) &&
            key >= SDLK_1 && key < SDLK_1 + (SDL_Keycode)a->n_screens) {
            app_set_tab(a, (int)(key - SDLK_1));
            return;
        }
    }
    if (a->n_screens) a->screens[a->cur]->event(a, a->state[a->cur], e);
    if (!a->lay.dragging && lay_take_changed(&a->lay)) save_settings(a);     /* a key brought up another tab */
}

int app_busy(app *a)
{
    return player_state(a->pl) == PL_LOADING || jobs_poll(a->jobs, a) > 0 || sg_pending(a->spec) > 0;
}

int app_step(app *a, int timeout)
{
    if (timeout < 0) {
        timeout = app_now_running(a) ? 100 : 1000;
        /* the tip is due after the last frame began (ui_tip_due): by now it may be due already, when
         * drawing took long (a slow or busy computer); "due - now" then went round to some 49 days,
         * which as an int is below 0, a wait for events alone: nothing timed was drawn until the
         * mouse moved (and a test that sends no events waited for ever) */
        Uint64 tip = ui_tip_due(&a->ui), t = SDL_GetTicks();
        if (tip) app_wake_in(a, tip > t ? (Uint32)(tip - t + 1) : 0);
        if (a->wake_at) {
            Uint64 now = SDL_GetTicks();
            Uint64 left = a->wake_at > now ? a->wake_at - now : 0;
            if (left < (Uint64)timeout) timeout = (int)left;
        }
    }
    SDL_Event e;
    if (SDL_WaitEventTimeout(&e, timeout)) {
        app_handle_event(a, &e);
        while (!a->quit && SDL_PollEvent(&e)) app_handle_event(a, &e);
    }
    if (a->wake_at && SDL_GetTicks() >= a->wake_at) a->wake_at = 0;
    flashdlg_tick(a);               /* not in drawing: a minimised window still ends a flash */
    totape_tick(a);                 /* nor Copy to tape: its STOP comes whether a frame is drawn or not */
    if (a->quit) return 0;
    app_draw(a);
    return 1;
}

/* ---- drawing ---- */

static float led_chip(app *a, float x, float cy, int round, uint32_t led, const char *text, uint32_t tc, int id)
{
    ui *u = &a->ui;
    ui_font b = ui_body(u);
    ui_led(u, x, cy, 1, led, round);
    float w = 9 + 6 + ui_str(u, b, x + 15, cy, text, tc);
    if (id) ui_hit(u, x, cy - 12, w, 24, id, 0);
    return w;
}

static float chip_w(app *a, const char *text) { return 15 + ui_str_w(&a->ui, ui_body(&a->ui), text); }

static void tp_key(app *a, float x, float y, float w, int icon, uint32_t icol, int kind, int dim, int action,
                   const char *tip)
{
    ui_tp_key(&a->ui, x, y, w, icon, icol, kind, dim, a->ui.t->tb_top, HIT_TP, action, tip);
}

/* How much of the toolbar there is room for. Level 0 is the full one (the logo with its name, the
 * counter with its label and the line after it, the chips as text); level 1 drops the logo's name
 * and the counter's second line and turns the chips into dots with tooltips; level 2 also drops the
 * counter's label and narrows the view switch, the transport and the counter's digits; level 3
 * (the smallest window with "Review · 1") narrows the view switch and the transport further. */
typedef struct {
    int mark_text, tc_label, tc_sub, dots;
    float tab_pad, key[5], tc_px;
} tb_level;

static const tb_level TB_LEVEL[4] = {
    { 1, 1, 1, 0, 32, { 34, 44, 34, 34, 34 }, 20 },
    { 0, 1, 0, 1, 32, { 34, 44, 34, 34, 34 }, 20 },
    { 0, 0, 0, 1, 18, { 30, 38, 30, 30, 30 }, 16 },
    { 0, 0, 0, 1, 10, { 28, 34, 28, 28, 28 }, 16 },
};

/* The workstation look shows a side waiting as a badge on Review ("Review · 1" elsewhere): its width. */
static float tb_badge_w(app *a, int tab)
{
    return a->ui.t->sg_lit && tab == TAB_REVIEW && a->n_waiting && !app_recording(a) ? 21 : 0;
}

/* The small label on the time display. */
static ui_font tb_lcd_label(const ui *u)
{
    if (u->t->lcd_face > 0) return (ui_font){ T_LCD, 1, 10.5f, 0.08f };
    return ui_label_font(u);
}

/* Where the toolbar's left part (to the end of the counter) ends at a level. */
static float toolbar_left_end(app *a, const view_info *vi, const tb_level *lv, const char *rv)
{
    ui *u = &a->ui;
    const ui_theme *t = u->t;
    float x = 12;
    if (lv->mark_text) x += 32 + ui_str_w(u, (ui_font){ T_SEMI, 0, 12, 0.16f }, "TAPES") + 14 + 8;
    else x += 24 + 8;
    const char *labels[TAB_COUNT] = { [TAB_LIBRARY] = "Library", [TAB_RECORD] = "Record", [TAB_REVIEW] = rv,
                                      [TAB_DOCK] = "Dock" };
    ui_font nf = { T_SEMI, (uint8_t)t->sg_upper, t->sg_lit ? 11.5f : 12, t->sg_ls };
    float total = 2 * t->sg_pad + 2;
    for (int i = 0; i < TAB_COUNT; i++) total += ui_str_w(u, nf, labels[i]) + lv->tab_pad + tb_badge_w(a, i);
    x += total + 14 + 10;
    x += lv->key[0] + lv->key[1] + lv->key[2] + lv->key[3] + lv->key[4] + 4 * 4 + 14;
    ui_font lf = tb_lcd_label(u), vf = ui_f(T_LCD, lv->tc_px), sf = ui_f(T_LCD, 11);
    float bw_ = 12 + (lv->tc_label ? ui_str_w(u, lf, vi->tc_label) + 10 : 0) + ui_str_w(u, vf, vi->tc) +
                (lv->tc_sub && vi->tc_sub[0] ? 10 + ui_str_w(u, sf, vi->tc_sub) : 0) + 12;
    return x + bw_;
}

static void draw_toolbar(app *a, const view_info *vi)
{
    ui *u = &a->ui;
    const ui_theme *t = u->t;
    float w = a->lw, h = APP_TOOLBAR;
    ui_rrect_v(u, 0, 0, w, h - 1, 0, t->tb_top, t->tb_bot);
    ui_rect(u, 0, h - 1, w, 1, t->tb_edge);
    u->band = 1;

    /* the sides waiting: the pending one, and a copy's side B behind it */
    a->n_waiting = a->has_pending ? 1 + (lib_pending_has_next(a->lib) != 0) : 0;
    char rv[32];
    if (a->n_waiting && !app_recording(a) && !t->sg_lit) snprintf(rv, sizeof rv, "Review \xC2\xB7 %d", a->n_waiting);
    else snprintf(rv, sizeof rv, "Review");
    /* the fullest level whose left part and the two buttons on the right fit */
    int level = 0;
    while (level < 3 && toolbar_left_end(a, vi, &TB_LEVEL[level], rv) + 18 + 82 > w) level++;
    const tb_level *lv = &TB_LEVEL[level];

    /* mark */
    float x = 12, cy = h / 2, ty = (h - UI_TP_H) / 2;
    ui_icon(u, ICON_MARK, x + 12, cy, t->tb_mark);
    if (lv->mark_text) {
        ui_font mark = { T_SEMI, 0, t->sg_lit ? 12.5f : 12, t->sg_lit ? 0.14f : 0.16f };
        x += 32 + ui_str(u, mark, x + 32, cy, "TAPES", t->tb_mark) + 14 + 8;
    } else {
        x += 24 + 8;
    }

    /* view switch */
    const char *labels[TAB_COUNT] = { [TAB_LIBRARY] = "Library", [TAB_RECORD] = "Record", [TAB_REVIEW] = rv,
                                      [TAB_DOCK] = "Dock" };
    ui_font nf = { T_SEMI, (uint8_t)t->sg_upper, t->sg_lit ? 11.5f : 12, t->sg_ls };
    float pad = t->sg_pad, ny = t->sg_lit ? ty : 9;
    float tw[TAB_COUNT], total = 2 * pad + 2;
    for (int i = 0; i < TAB_COUNT; i++) total += tw[i] = ui_str_w(u, nf, labels[i]) + lv->tab_pad + tb_badge_w(a, i);
    ui_segbox sg;
    ui_seg_frame(u, x, ny, total, (t->sg_lit ? UI_TP_H - 2 * pad : 28) + 2 * pad, &sg);
    for (int i = 0; i < TAB_COUNT; i++) {
        float nx, nw;
        ui_seg_cell(u, &sg, tw, TAB_COUNT, i, &nx, &nw);
        int on = i == a->cur;
        uint32_t tc = ui_seg_cell_look(u, &sg, nx, nw, on, ui_hover(u, nx, sg.y, nw, sg.h), 0);
        float bw = tb_badge_w(a, i), lx = nx + (nw - bw) / 2;
        ui_str_c(u, nf, lx, sg.y + sg.h / 2, labels[i], tc);
        if (bw > 0) {           /* the badge: a side is waiting */
            float bx = lx + ui_str_w(u, nf, labels[i]) / 2 + 6 + 7.5f;
            ui_circle(u, bx, sg.y + sg.h / 2, 7.5f, UK(u, K_ACCENT));
            char nb[8];
            snprintf(nb, sizeof nb, "%d", a->n_waiting);
            ui_str_c(u, (ui_font){ T_SEMI, 0, 10.5f, 0 }, bx, sg.y + sg.h / 2, nb, UK(u, K_ONACCENT));
        }
        ui_hit(u, nx, sg.y, nw, sg.h, HIT_TAB, i);
    }
    x += total + 14 + 10;

    /* the transport */
    uint32_t ic = UK(u, K_TEXT);
    tp_key(a, x, ty, lv->key[0], ICON_PREV, ic, KEY_PLAIN, !vi->nav_ok, TP_PREV, "Previous note");
    x += lv->key[0] + 4;
    tp_key(a, x, ty, lv->key[1], vi->playing ? ICON_PAUSE : ICON_PLAY, vi->playing ? UK(u, K_ACCENT) : ic, KEY_PLAIN,
           !vi->play_ok, TP_PLAY, "Play / pause \xC2\xB7 Space");
    x += lv->key[1] + 4;
    tp_key(a, x, ty, lv->key[2], ICON_STOP, ic, KEY_PLAIN, 0, TP_STOP, "Stop \xC2\xB7 S");
    x += lv->key[2] + 4;
    tp_key(a, x, ty, lv->key[3], ICON_NEXT, ic, KEY_PLAIN, !vi->nav_ok, TP_NEXT, "Next note");
    x += lv->key[3] + 4;
    rec_status rs;
    recorder_status(a->rec, &rs);
    int recording = rs.state == REC_RECORDING || rs.state == REC_ARMED;
    tp_key(a, x, ty, lv->key[4], ICON_RECORD, recording ? 0xFFFFFF : UK(u, K_RED),
           recording ? KEY_REC : vi->rec_ready ? KEY_RECREADY : KEY_PLAIN, 0, TP_REC, "Record \xC2\xB7 R");
    x += lv->key[4] + 14;

    /* time display */
    ui_font lf = tb_lcd_label(u), vf = ui_f(T_LCD, lv->tc_px), sf = ui_f(T_LCD, 11);
    float lw_ = lv->tc_label ? ui_str_w(u, lf, vi->tc_label) : 0, vw = ui_str_w(u, vf, vi->tc);
    float sw = lv->tc_sub && vi->tc_sub[0] ? ui_str_w(u, sf, vi->tc_sub) : 0;
    float lgap = lv->tc_label ? 10 : 0;
    float bw_ = 12 + lw_ + lgap + vw + (sw > 0 ? 10 + sw : 0) + 12;
    float tc_end = x + bw_;
    float ly = t->sg_lit ? ty : 8, lh = t->sg_lit ? UI_TP_H : 32;
    uint32_t lcd = ui_lcd(u, x, ly, bw_, lh, UK(u, K_ACCENT));
    float a20, base;
    a20 = ui_ascent(u, vf);
    base = ly + 1 + 4 + 2 + a20 * 0.86f - (32 - lh) / 2;
    {
        /* the three on one baseline: centre each on its own cap height */
        float cy_v = lv->tc_px == 20 ? base - a20 * 0.36f : base - a20 * 0.36f + 1;
        if (lv->tc_label) ui_str(u, lf, x + 12, cy_v + 1, vi->tc_label, t->lcd ? lcd : UK(u, K_DIM));
        ui_str(u, vf, x + 12 + lw_ + lgap, cy_v, vi->tc, lcd);
        if (sw > 0) ui_str(u, sf, x + 12 + lw_ + lgap + vw + 10, cy_v + 2, vi->tc_sub, t->lcd ? lcd : UK(u, K_DIM));
    }

    /* right: Help and Preferences, then the chips right to left */
    float r = w - 12;
    float kh = t->sg_lit ? 26 : 30, kt = (h - kh) / 2, kw = t->sg_lit ? 28 : 30, gw = t->sg_lit ? 28 : 34;
    r -= kw;
    ui_key(u, r, kt, kw, kh, "?", KEY_PLAIN, 0, HIT_HELP, 0);
    ui_tip(u, "Help \xC2\xB7 ?");
    r -= 6 + gw;
    ui_key_face(u, r, kt, gw, kh, KEY_PLAIN, ui_hover(u, r, kt, gw, kh));
    ui_icon(u, ICON_GEAR, r + gw / 2, cy, UK(u, K_TEXT));
    ui_hit(u, r, kt, gw, kh, HIT_GEAR, 0);
    ui_tip(u, "Preferences \xC2\xB7 " UI_CMD "+,");
    r -= 18;
    float left = tc_end + 18;

    /* the chips: text where there is room, else a dot with its text as the tooltip (the tooltip
     * outlives this function, so the texts are kept) */
    static char chip_tip[4][96];
    int nchip = 0;
#define CHIP(round, led, text, tcol, id)                                                                    \
    do {                                                                                                    \
        const char *txt_ = (text);                                                                          \
        int dot_ = lv->dots || r - chip_w(a, txt_) < left;     /* no room for its text: a dot */            \
        float cw_ = dot_ ? 9 : chip_w(a, txt_);                                                              \
        if (r - cw_ >= left && nchip < 4) {                                                                 \
            if (dot_) {                                                                                     \
                snprintf(chip_tip[nchip], sizeof chip_tip[nchip], "%.90s", txt_);                              \
                ui_led(u, r - cw_, cy, 1, (led), (round));                                                  \
                ui_hit(u, r - cw_ - 4, cy - 12, cw_ + 8, 24, (id), 0);                                     \
                ui_tip(u, chip_tip[nchip++]);                                                               \
            } else {                                                                                        \
                led_chip(a, r - cw_, cy, (round), (led), txt_, (tcol), (id));                               \
            }                                                                                               \
            r -= cw_ + (dot_ ? 14 : 18);                                                                    \
        }                                                                                                   \
    } while (0)

    /* input */
    char in[300];
    uint32_t in_led = UK(u, K_FAINT);
    const char *state = "ready";
    if (!a->input_ok) {
        snprintf(in, sizeof in, "%s", a->input_missing[0] ? "input not plugged in" : "no input");
        in_led = UK(u, K_RED);
    } else {
        if (rs.state != REC_OFF && rs.stalled && !a->virtual_input) {
            state = "no sound arriving";
            in_led = UK(u, K_RED);
        } else if (rs.state != REC_OFF) {
            int sound = rs.level_db > REC_SOUND_DB || rs.hold_db > REC_SOUND_DB;
            state = sound ? "sound arriving" : "no sound";
            in_led = sound ? UK(u, K_GREEN) : UK(u, K_RED);
        }
        /* only the state: the device is named in the status bar (and in Record) */
        snprintf(in, sizeof in, "Input \xC2\xB7 %s", state);
    }
    CHIP(1, in_led, in, t->tb_dim, 0);
    /* a side waiting (while recording, the pending side is the recording) */
    int busy = rs.state == REC_RECORDING || rs.state == REC_PAUSED || rs.state == REC_ARMED;
    if (a->n_waiting && !busy && a->cur != TAB_REVIEW)
        CHIP(0, UK(u, K_ACCENT), a->pending_saved ? "a saved side open in review" : a->n_waiting > 1 ? "2 sides waiting in review"
             : "1 side waiting in review", t->tb_text,
             HIT_GO_REVIEW);
    /* speech to text */
    int ti = 0, tn = 0, tp = 0;
    if (a->tr && tr_busy(a->tr, &ti, &tn, &tp)) {
        char j[128];
        snprintf(j, sizeof j, "speech to text \xC2\xB7 note %d of %d%s", ti, tn,
                 app_tr_preparing(a, 0) ? " \xC2\xB7 preparing the graphics card" ELLIPSIS : "");
        CHIP(0, UK(u, K_ACCENT), j, t->tb_text, 0);
    }
    /* recording (a way back to it from the other views) */
    if (busy) {
        char c[64], mm[16];
        fmt_mmss(mm, sizeof mm, (double)rs.frames / REC_RATE);
        /* "Start with the sound" waits: nothing is recorded yet */
        if (rs.state == REC_ARMED) snprintf(c, sizeof c, "waiting for the sound");
        else snprintf(c, sizeof c, "%s %s", rs.state == REC_PAUSED ? "paused at" : "recording", mm);
        CHIP(1, rs.state == REC_RECORDING ? UK(u, K_RED) : UK(u, K_ORANGE), c, t->tb_text,
             a->cur != TAB_RECORD ? HIT_GO_RECORD : 0);
    }
#undef CHIP
    u->band = 0;
}

static void draw_status(app *a, const view_info *vi)
{
    ui *u = &a->ui;
    const ui_theme *t = u->t;
    float y = a->lh - APP_STATUS, w = a->lw;
    if (!t->sb_clear) ui_rrect_v(u, 0, y, w, APP_STATUS, 0, t->sb_top, t->sb_bot);
    ui_rect(u, 0, y, w, 1, UK(u, K_EDGE));
    float cy = y + APP_STATUS / 2 + 0.5f, x = 12;
    ui_font f = ui_f(T_SANS, 11), fs = ui_f(T_SEMI, 11), lb = ui_label_font(u);

    /* left: the view's chip first, so the room for the rest is known */
    float left_end = x + 15 + ui_str_w(u, fs, vi->chip) + 12;

    /* right: readouts and the version; whatever does not fit is left out, the version first and then
     * In, Out, the format and Disk (the status text has what is left, and is cut with an ellipsis) */
    float r = w - 12;
    ui_font vm = ui_f(T_MONO, 10);
    float verw = ui_str_w(u, vm, TAPES_VERSION);
    char disk[48], dv[32];
    int64_t fb = app_disk_free(a);
    if (fb >= 0) {
        fmt_size(dv, sizeof dv, fb);
        snprintf(disk, sizeof disk, "%s free", dv);
    } else {
        snprintf(disk, sizeof disk, "\xE2\x80\x94");
    }
    char inn[64], outn[64];
    fmt_middle(inn, sizeof inn, a->input_ok ? a->input_name : "none", 30);
    fmt_middle(outn, sizeof outn, a->output_sel >= 0 ? a->output_name : "none", 30);
    const char *keys[5] = { "Disk", "48 kHz", "Out", "In" };
    const char *vals[5] = { disk, a->set.rec_bits == 16 ? "16 bit \xC2\xB7 mono" : "24 bit \xC2\xB7 mono", outn, inn };
    int nkv = 4;
    /* a model being downloaded or added shows here too, first, with Preferences closed */
    char mjob[300];
    mdl_status ms;
    models_get_status(a->models, &ms);
    if (ms.job != MJ_NONE) {
        int pct = ms.total > 0 ? (int)(ms.done * 100 / ms.total) : 0;
        char name[64];
        fmt_middle(name, sizeof name, ms.file, 28);
        snprintf(mjob, sizeof mjob, "%s %d %%" DOT "%s", ms.job == MJ_DOWNLOAD ? "downloading" : ms.job == MJ_CHECK
                 ? "checking" : "adding", pct, name);
        memmove(keys + 1, keys, 4 * sizeof *keys);
        memmove(vals + 1, vals, 4 * sizeof *vals);
        keys[0] = "Model";
        vals[0] = mjob;
        nkv = 5;
    }
    update_status us;
    memset(&us, 0, sizeof us);
    if (a->up) updater_get(a->up, &us);
    if (nkv == 4 && (us.state == UP_DOWNLOADING || us.state == UP_INSTALLING)) {
        if (us.state == UP_INSTALLING) snprintf(mjob, sizeof mjob, "installing %s", us.version);
        else snprintf(mjob, sizeof mjob, "downloading %d %%", us.total > 0 ? (int)(us.done * 100 / us.total) : 0);
        memmove(keys + 1, keys, 4 * sizeof *keys);
        memmove(vals + 1, vals, 4 * sizeof *vals);
        keys[0] = "Update";
        vals[0] = mjob;
        nkv = 5;
    }
    /* at the full width the status text keeps 360 px, as it always had; narrower, what it needs to say something */
    float min_left = w >= 1100 ? x + 360 : left_end + 150;
    int shown = 0;
    float used = w >= 1100 ? verw + 16 : 0;
    for (int i = 0; i < nkv; i++) {
        float need = ui_str_w(u, f, vals[i]) + 5 + ui_str_w(u, lb, keys[i]) + 16;
        if (w - 12 - used - need + 16 < min_left) break;
        used += need;
        shown++;
    }
    int ver = w >= 1100 || w - 12 - used - verw - 16 >= min_left;
    if (ver) {
        r -= verw;
        ui_str(u, vm, r, cy, TAPES_VERSION, UK(u, K_DIM));
        r -= 16;
    }
    for (int i = 0; i < shown; i++) {
        float vw = ui_str_w(u, f, vals[i]), kw = ui_str_w(u, lb, keys[i]);
        r -= vw;
        ui_str(u, f, r, cy, vals[i], nkv == 5 && i == 0 ? UK(u, K_ACCENT) : UK(u, K_DIM));
        r -= 5 + kw;
        ui_str(u, lb, r, cy, keys[i], UK(u, K_HEAD));
        r -= 16;
    }

    /* left: the view's chip and status, or a notice */
    ui_led(u, x, cy, 1, UK(u, vi->chip_k), 1);
    x += 15;
    x += ui_str(u, fs, x, cy, vi->chip, UK(u, K_TEXT)) + 12;
    float room = r - x;
    const char *n = app_notice_text(a);
    if (n) {
        ui_str_fit(u, f, x, cy, room, n, UK(u, a->notice_k));
    } else {
        float sw = ui_str_w(u, f, vi->status);
        if (sw > room) {
            ui_str_fit(u, f, x, cy, room, vi->status, UK(u, K_TEXT));
        } else {
            ui_str(u, f, x, cy, vi->status, UK(u, K_TEXT));
            if (vi->status_sub[0]) {
                float left = room - sw - 8;
                if (left > 40) ui_str_fit(u, f, x + sw + 8, cy, left, vi->status_sub, UK(u, K_DIM));
            }
        }
    }
}

static void dim_all(app *a)
{
    ui *u = &a->ui;
    ui_rect_a(u, 0, 0, a->lw, a->lh, 0x000000, 0.55f);
    ui_hit(u, 0, 0, a->lw, a->lh, 0, 0);       /* clicks outside close the dialog */
}

void app_draw(app *a)
{
    int pw = 0, ph = 0;
    SDL_GetCurrentRenderOutputSize(a->ren, &pw, &ph);
    a->scale = fit_scale(a, pw, ph);                    /* the window as it is now */
    a->lw = (float)pw / a->scale;
    a->lh = (float)ph / a->scale;

    playback_tick(a);
    jobs_poll(a->jobs, a);
    care_tick(a);                    /* the daily backup, when it is due */
    sg_frame(a->spec);
    transcribe_poll(a);
    gpu_ready_poll(a);
    models_tick(a);
    update_tick(a);
    doomed_tick(a, 0);
    if (a->n_screens && a->screens[a->cur]->tick) a->screens[a->cur]->tick(a, a->state[a->cur]);
    if (a->n_screens > TAB_RECORD && a->cur != TAB_RECORD) record_background_tick(a);   /* the dock and a copy go on */
    if (a->n_screens > TAB_REVIEW) review_autosave_tick(a);     /* a side that saves itself, whichever view shows */
    rcv_frame(a);                    /* what was written goes to the disk, off this thread */

    ui *u = &a->ui;
    ui_begin(u, a->scale, a->lw, a->lh, SDL_GetTicks());
    u->calm = a->set.reduce_motion;
    const ui_theme *t = u->t;
    SDL_SetRenderDrawColor(a->ren, 0, 0, 0, 255);
    SDL_RenderClear(a->ren);
    ui_rrect_v(u, 0, 0, a->lw, a->lh, 0, t->app_top, t->app_bot);
    lay_frame_begin(&a->lay);
    if (a->n_screens) {
        view_info vi;
        memset(&vi, 0, sizeof vi);
        vi.chip_k = K_ACCENT;
        snprintf(vi.chip, sizeof vi.chip, "%s", a->screens[a->cur]->name);
        if (a->screens[a->cur]->info) a->screens[a->cur]->info(a, a->state[a->cur], &vi);
        /* the views have the whole width: the output level is in each view's own meters (Review's
         * Meters panel, the Library player), the input's on Record and Dock */
        float bx = APP_GAP, by = APP_TOOLBAR + APP_GAP, bw_ = a->lw - 2 * APP_GAP,
              bh = a->lh - APP_TOOLBAR - APP_STATUS - 2 * APP_GAP;
        a->screens[a->cur]->draw(a, a->state[a->cur], bx, by, bw_, bh);
        splitter_draw(u, &a->lay, !a->dialog && !u->menu.open);
        draw_toolbar(a, &vi);
        draw_status(a, &vi);
        if (a->dialog == DLG_HELP) {
            dim_all(a);
            help_draw(a, a->screens[a->cur]);
        } else if (a->dialog == DLG_PREFS) {
            dim_all(a);
            prefs_draw(a);
        } else if (a->dialog == DLG_FLASH) {
            dim_all(a);
            flashdlg_draw(a);
        } else if (a->dialog == DLG_DOC) {
            dim_all(a);
            docdlg_draw(a);
        }
    }
    ui_end(u);
    if (a->win) SDL_RenderPresent(a->ren);
    else SDL_FlushRenderer(a->ren);
}

int app_save_bmp(app *a, const char *path)
{
    SDL_Surface *s = a->surface ? a->surface : SDL_RenderReadPixels(a->ren, NULL);
    if (!s) return -1;
    int ok = SDL_SaveBMP(s, path);
    if (s != a->surface) SDL_DestroySurface(s);
    return ok ? 0 : -1;
}
