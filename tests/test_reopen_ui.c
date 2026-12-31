/* A saved side opened in Review again, driven headless: it comes with the library's notes and cleaning,
 * not a new split; Close leaves the library and every file as they were (asked first when something was
 * changed); Undo goes back to the saved notes; Save changes the side in place: what was not touched keeps
 * its file, a note cut in two its row, a dropped one goes after it was asked about, the original always
 * stays. While it is open its notes and its tape cannot be deleted, nothing can be recorded, and a restart
 * finds it open. */
#include <stdlib.h>
#include <string.h>

#include <SDL3/SDL.h>

#include "app.h"
#include "library_screen.h"
#include "record_screen.h"
#include "review_screen.h"
#include "testdir.h"
#include "testutil.h"
#include "wav.h"

#define ROOT "test_reopen_tmp"
#define SETTINGS ROOT "/settings.txt"
#define SR 16000
#define DIR_A "audio/tape-1"
#define ORIG DIR_A "/side-A-1-original.flac"

static app A;

static int drawn(const char *s)
{
    app_step(&A, 0);
    return A.ui.trace && strstr(A.ui.trace, s) != NULL;
}

static void key(SDL_Keycode k)
{
    SDL_Event e;
    SDL_zero(e);
    e.type = SDL_EVENT_KEY_DOWN;
    e.key.key = k;
    e.key.down = true;
    SDL_PushEvent(&e);
    app_step(&A, 0);
}

static int wait_for(int (*cond)(void), int ms)
{
    Uint64 end = SDL_GetTicks() + (Uint64)ms;
    for (int after = 0; SDL_GetTicks() < end || after++ < 3;) {
        if (cond()) return 1;
        app_step(&A, 10);
    }
    return cond();
}

static int click(int id, int arg)
{
    app_step(&A, 0);
    for (int i = A.ui.n_hits - 1; i >= 0; i--) {
        const ui_hitbox *h = &A.ui.hits[i];
        if (h->id != id || h->arg != arg) continue;
        SDL_Event e;
        SDL_zero(e);
        e.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
        e.button.button = SDL_BUTTON_LEFT;
        e.button.down = true;
        e.button.clicks = 1;
        e.button.x = (h->x + h->w / 2) * A.scale;
        e.button.y = (h->y + h->h / 2) * A.scale;
        SDL_PushEvent(&e);
        app_step(&A, 0);
        return 1;
    }
    printf("no hit box %d/%d on screen\n", id, arg);
    g_failures++;
    return 0;
}

static int ready(void) { return review_ready(&A) && !review_working(&A); }
static int closed(void) { return !A.has_pending; }
static int there(const char *rel) { char p[600]; snprintf(p, sizeof p, ROOT "/%s", rel); return SDL_GetPathInfo(p, NULL); }

static int64_t frames_of(const char *rel)
{
    char p[600];
    snprintf(p, sizeof p, ROOT "/%s", rel);
    float *x;
    int64_t n;
    int sr;
    if (wav_read(p, &x, &n, &sr) != TC_OK) return -1;
    free(x);
    return n;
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
    A.ui.trace_on = 1;
    app_step(&A, 0);
}

/* The library's notes of the side, in order: n of them, and the k-th from a to b seconds under this title. */
static lib_note *V;
static size_t N;
static int64_t SIDE;

static size_t look(void)
{
    lib_notes_free(V, N);
    V = NULL;
    N = 0;
    CHECK(lib_side_notes(A.lib, SIDE, &V, &N) == TC_OK);
    return N;
}

static int is(size_t k, int64_t id, double a, double b, const char *title)
{
    if (k >= N) return 0;
    int ok = (!id || V[k].id == id) && V[k].start_frame == (int64_t)(a * SR) && V[k].end_frame == (int64_t)(b * SR) &&
             !strcmp(V[k].title, title);
    if (!ok) printf("note %zu: %lld, %.3f to %.3f s, \"%s\"\n", k, (long long)V[k].id, (double)V[k].start_frame / SR,
                    (double)V[k].end_frame / SR, V[k].title);
    return ok;
}

/* A side of 30 s stored as FLAC, three notes, cleaned (the low cut only). */
static void make_library(int64_t id[3])
{
    CHECK(SDL_CreateDirectory(ROOT "/" DIR_A));
    int64_t n = 30 * SR;
    float *x = calloc((size_t)n, sizeof *x);
    if (!x) exit(1);
    add_noise(x, 0, n, -60);
    double at[3][2] = { { 1, 8 }, { 10, 18 }, { 20, 29 } };
    for (int k = 0; k < 3; k++) add_noise(x, (int64_t)(at[k][0] * SR), (int64_t)(at[k][1] * SR), -20);
    wav_writer *w;
    CHECK(wav_writer_open_format(ROOT "/" ORIG, SR, 16, AF_FLAC, &w) == TC_OK);
    CHECK(wav_writer_append(w, x, n) == TC_OK && wav_writer_close(w) == TC_OK);
    lib *l;
    int64_t t;
    CHECK(lib_open(ROOT, &l) == TC_OK && lib_tape_create(l, "Alpha", "MC-60", &t) == TC_OK && t == 1);
    lib_side_new sn = { t, 'A', 2.4, SR, n, ORIG, 1766577600, { 0 } };
    clean_settings_default(&sn.clean);
    sn.clean.hiss_on = sn.clean.hum_on = sn.clean.level_on = sn.clean.speed_on = 0;
    sn.clean.lowcut_on = 1;
    sn.clean.lowcut_hz = 130;
    lib_note_new nn[3] = { { "One", 0, 0, DIR_A "/side-A-1-note-01.wav", "", "" }, { "Two", 0, 0, DIR_A "/side-A-1-note-02.wav", "", "" },
                           { "Three", 0, 0, DIR_A "/side-A-1-note-03.wav", "", "" } };
    for (int k = 0; k < 3; k++) {
        nn[k].start_frame = (int64_t)(at[k][0] * SR);
        nn[k].end_frame = (int64_t)(at[k][1] * SR);
        char p[600];
        snprintf(p, sizeof p, ROOT "/%s", nn[k].cleaned_path);
        CHECK(wav_write(p, x + nn[k].start_frame, nn[k].end_frame - nn[k].start_frame, SR) == TC_OK);
    }
    CHECK(lib_side_add(l, &sn, nn, 3, &SIDE, id) == TC_OK);
    lib_close(l);
    free(x);
}

int main(void)
{
    if (testdir_enter("reopen_ui") != 0) return 1;
    SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy");
    SDL_SetHint(SDL_HINT_AUDIO_DRIVER, "dummy");
    int64_t id[3];
    make_library(id);
    start_app();
    A.set.tr_after_save = 0;

    /* opened: the library's notes, their titles and cleaning, the note it was asked for; no Save options */
    CHECK(review_open_saved(&A, id[1]) == 0 && A.cur == TAB_REVIEW && A.pending_saved == SIDE);
    CHECK(wait_for(ready, 20000) && review_note_count(&A) == 3 && review_selected(&A) == 1);
    const rv_note *r = review_note(&A, 1);
    CHECK(r && r->a == 10 * SR && r->b == 18 * SR && r->title && !strcmp(r->title, "Two"));
    CHECK(review_clean(&A)->lowcut_on && review_clean(&A)->lowcut_hz == 130 && !review_clean(&A)->hiss_on);
    CHECK(drawn("Close") && !drawn("Discard") && !drawn("Save options") && drawn("saved: Alpha") && drawn("as saved in the Library"));

    /* while it is open: no recording, no deleting; asked for again, it is shown */
    CHECK(record_start(&A) != 0 && app_notice_text(&A) && strstr(app_notice_text(&A), "save or close it first"));
    record_discard(&A);
    CHECK(A.has_pending && there(ORIG));
    CHECK(lib_note_delete(A.lib, id[0], NULL) == TC_E_INREVIEW && lib_tape_delete(A.lib, 1, NULL) == TC_E_INREVIEW);
    app_set_tab(&A, TAB_LIBRARY);
    CHECK(drawn("a saved side open in review"));
    CHECK(review_open_saved(&A, id[2]) == 0 && A.cur == TAB_REVIEW && review_selected(&A) == 2);

    /* Close: at once, nothing changed */
    click(VH_DISCARD, 0);
    CHECK(closed() && A.cur == TAB_LIBRARY && there(ORIG) && there(DIR_A "/side-A-1-note-02.wav"));
    CHECK(look() == 3 && is(0, id[0], 1, 8, "One") && is(1, id[1], 10, 18, "Two") && is(2, id[2], 20, 29, "Three"));

    /* a cut, undone; cut again: Close asks, then drops it */
    CHECK(review_open_saved(&A, id[1]) == 0 && wait_for(ready, 20000));
    review_zoom_at(&A, 1, 14);
    key(SDLK_BACKSLASH);
    CHECK(review_note_count(&A) == 4);
    key(SDLK_U);
    CHECK(review_note_count(&A) == 3 && review_note(&A, 1)->b == 18 * SR);
    key(SDLK_U);
    CHECK(review_note_count(&A) == 3);
    review_zoom_at(&A, 1, 14);
    key(SDLK_BACKSLASH);
    click(VH_DISCARD, 0);
    A.notice[0] = 0;                    /* of the Close before: it covers the status line */
    CHECK(A.has_pending && drawn("Drop the changes? Click again") && drawn("changes not saved"));
    click(VH_DISCARD, 0);
    CHECK(closed() && there(ORIG) && look() == 3 && is(1, id[1], 10, 18, "Two"));

    /* cut and saved, a title changed in the Library meanwhile: the notes not touched keep their files */
    CHECK(review_open_saved(&A, id[1]) == 0 && wait_for(ready, 20000));
    review_zoom_at(&A, 1, 15);
    key(SDLK_BACKSLASH);
    CHECK(lib_note_update(A.lib, id[0], "One, renamed", NULL, NULL) == TC_OK);
    key(SDLK_W);
    CHECK(wait_for(closed, 20000) && A.cur == TAB_LIBRARY && A.pending_saved == 0);
    CHECK(look() == 4 && is(0, id[0], 1, 8, "One, renamed") && is(1, id[1], 10, 15, "Two") && is(3, id[2], 20, 29, "Three"));
    if (N == 4) {
        CHECK(V[2].start_frame == 15 * SR && V[2].end_frame == 18 * SR && V[2].id != id[1]);
        CHECK(!strcmp(V[0].cleaned_path, DIR_A "/side-A-1-note-01.wav") && !strcmp(V[3].cleaned_path, DIR_A "/side-A-1-note-03.wav"));
        CHECK(frames_of(V[1].cleaned_path) == 5 * SR && frames_of(V[2].cleaned_path) == 3 * SR);
        CHECK(there(V[0].cleaned_path) && there(V[3].cleaned_path) && !there(DIR_A "/side-A-1-note-02.wav") && there(ORIG));
        CHECK(strcmp(V[1].cleaned_path, V[2].cleaned_path) && strcmp(V[2].cleaned_path, V[3].cleaned_path));
    }

    /* a note dropped: Save says it goes, and it goes on the second press; joined ones become one */
    CHECK(review_open_saved(&A, id[0]) == 0 && wait_for(ready, 20000) && review_note_count(&A) == 4);
    key(SDLK_X);
    review_select(&A, 1);
    key(SDLK_J);
    CHECK(review_note_count(&A) == 3);
    key(SDLK_W);
    CHECK(A.has_pending && drawn("Deletes 1 note. Again") && look() == 4);
    key(SDLK_W);
    CHECK(wait_for(closed, 20000) && look() == 2 && is(0, id[1], 10, 18, "Two") && is(1, id[2], 20, 29, "Three"));
    CHECK(!there(DIR_A "/side-A-1-note-01.wav") && there(DIR_A "/side-A-1-note-03.wav") && there(ORIG));
    if (N == 2) CHECK(frames_of(V[0].cleaned_path) == 8 * SR);
    lib_note gone;
    CHECK(lib_note_get(A.lib, id[0], &gone) == TC_E_NOTFOUND);

    /* the cleaning off: no cleaned copies; nothing left over in the folder */
    CHECK(review_open_saved(&A, id[1]) == 0 && wait_for(ready, 20000));
    click(VH_PRESET, CLEAN_PRESET_OFF);
    CHECK(!review_clean(&A)->lowcut_on);
    key(SDLK_W);
    CHECK(wait_for(closed, 20000) && look() == 2 && !V[0].cleaned_path && !V[1].cleaned_path);
    int files = 0;
    char **list = SDL_GlobDirectory(ROOT "/" DIR_A, "*", 0, &files);
    CHECK(files == 1 && list && !strcmp(list[0], "side-A-1-original.flac"));
    SDL_free(list);

    /* quit with it open: it is still open, as it was saved; then closed */
    CHECK(review_open_saved(&A, id[1]) == 0 && wait_for(ready, 20000));
    review_zoom_at(&A, 1, 14);
    key(SDLK_BACKSLASH);
    app_shutdown(&A);
    start_app();
    CHECK(A.has_pending && A.pending_saved == SIDE);
    app_set_tab(&A, TAB_REVIEW);
    CHECK(wait_for(ready, 20000) && review_note_count(&A) == 2 && there(ORIG));
    click(VH_DISCARD, 0);
    CHECK(closed() && look() == 2 && there(ORIG));

    /* its original gone: said, not opened */
    CHECK(SDL_RenamePath(ROOT "/" ORIG, ROOT "/away.flac"));
    CHECK(review_open_saved(&A, id[1]) != 0 && !A.has_pending && strstr(app_notice_text(&A), "missing"));
    lib_notes_free(V, N);
    app_shutdown(&A);
    testdir_leave();
    TEST_DONE();
}
