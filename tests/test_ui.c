/* Library driven headless (dummy video and audio drivers) with synthetic SDL
 * events: the browser, the notes table, playback, the inspector's fields and
 * text, export, speech to text and its queue, the Language and Quality
 * drop-downs, search, tags, a new tape, scrolling and the Volume knob. The app
 * state and the database are checked afterwards. Last, on an empty library,
 * Record's cassette switch (30, 60, 90 min) and what follows it. */
#include <stdlib.h>
#include <string.h>

#include <SDL3/SDL.h>

#include "app.h"
#include "common.h"
#include "library_screen.h"
#include "record_screen.h"
#include "speech.h"
#include "testutil.h"
#include "wav.h"

#define ROOT "test_ui_tmp"
#define SETTINGS ROOT "/settings.txt"
#define ROOT_REC "test_ui_rec_tmp"
#define RATE 8000

static app A;

static libscreen *L(void) { return A.state[0]; }

static void cleanup(void)
{
    static const char *files[] = { ROOT "/tapes.db", ROOT "/tapes.db-journal", SETTINGS,
                                   ROOT "/audio/a.wav", ROOT "/audio/a2-clean.wav", ROOT "/audio/b.wav",
                                   ROOT "/audio/long.wav", ROOT "/audio",
                                   ROOT "/export/01 - \xD0\x9F\xD0\xB8\xD1\x81\xD1\x8C\xD0\xBC\xD0\xBE \xD0\xB4\xD0\xBE\xD0\xBC\xD0\xBE\xD0\xB9.wav",
                                   ROOT "/export/02 - Second_ draft.wav", ROOT "/export/03 - Third.wav",
                                   ROOT "/export/02 - Second_ draft.txt", ROOT "/export",
                                   ROOT "/models/ggml-tiny.bin", ROOT "/models", ROOT };
    for (size_t i = 0; i < sizeof files / sizeof *files; i++) remove(files[i]);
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

static void keys(SDL_Keycode k, int n) { while (n-- > 0) key(k, 0); }

static void text(const char *utf8)
{
    SDL_Event e;
    SDL_zero(e);
    e.type = SDL_EVENT_TEXT_INPUT;
    e.text.text = utf8;
    push(&e);
}

/* Clicks the centre of the hit box (id, arg) drawn in the last frame. */
static int click(int id, int arg, int clicks)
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

static char *read_file(const char *path)
{
    size_t n = 0;
    return SDL_LoadFile(path, &n);
}

static int tr_idle(void) { return !tr_busy(A.tr, NULL, NULL, NULL); }

static void wheel(float x, float y, int dy)
{
    SDL_Event e;
    SDL_zero(e);
    e.type = SDL_EVENT_MOUSE_WHEEL;
    e.wheel.y = (float)dy;
    e.wheel.integer_y = dy;
    e.wheel.mouse_x = x;
    e.wheel.mouse_y = y;
    push(&e);
}

static int tag_index(const char *name)
{
    for (size_t i = 0; i < L()->n_tags; i++)
        if (!strcmp(L()->tags[i].name, name)) return (int)i;
    return -1;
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

static int is_playing(void) { return player_state(A.pl) == PL_PLAYING; }
static int export_done(void) { return !L()->exporting; }

static int64_t wav_frames(const char *path)
{
    float *x;
    int64_t n;
    int sr;
    if (wav_read(path, &x, &n, &sr) != TC_OK) return -1;
    free(x);
    return n;
}
static int pos_moving(void) { return is_playing() && app_now_pos(&A) > 0.15; }
static int on_third(void) { return A.queue_i == 2 && is_playing(); }
static int list_done(void) { return player_state(A.pl) == PL_ENDED; }

static void tone(float *x, int64_t n, double f)
{
    for (int64_t i = 0; i < n; i++) x[i] = (float)(0.3 * sin(2 * TPI * f * (double)i / RATE));
}

/* Tape "Alpha": three 8 s notes, the second cleaned and transcribed;
 * tape "Beta": one note; tape "Long": 40 one-second notes. */
static void make_library(int64_t *ids)
{
    lib *l;
    CHECK(lib_open(ROOT, &l) == TC_OK);
    int64_t ta, tb, tl;
    CHECK(lib_tape_create(l, "Alpha", "MC-60", &ta) == TC_OK);
    CHECK(lib_tape_create(l, "Beta", "MC-90", &tb) == TC_OK);
    CHECK(lib_tape_create(l, "Long", "MC-60", &tl) == TC_OK);

    int64_t n = 24 * RATE;
    float *x = malloc((size_t)(40 * RATE) * sizeof *x);   /* the longest file */
    tone(x, 40 * RATE, 440);
    CHECK(wav_write(ROOT "/audio/a.wav", x, n, RATE) == TC_OK);
    CHECK(wav_write(ROOT "/audio/a2-clean.wav", x, 6 * RATE, RATE) == TC_OK);   /* cleaned: shorter */
    CHECK(wav_write(ROOT "/audio/b.wav", x, 8 * RATE, RATE) == TC_OK);
    CHECK(wav_write(ROOT "/audio/long.wav", x, 40 * RATE, RATE) == TC_OK);
    free(x);

    lib_side_new s = { ta, 'A', 2.4, RATE, n, "audio/a.wav", 0, { 0 } };
    clean_settings_default(&s.clean);
    lib_note_new an[3] = {
        { "First", 0, 8 * RATE, NULL, "", "" },
        { "Second: draft", 8 * RATE, 16 * RATE, "audio/a2-clean.wav", "", "" },
        { "Third", 16 * RATE, 24 * RATE, NULL, "", "" },
    };
    CHECK(lib_side_add(l, &s, an, 3, NULL, ids) == TC_OK);
    CHECK(lib_note_set_tags(l, ids[1], "errands") == TC_OK);
    lib_segment segs[2] = { { 0, 3000, "one" }, { 4000, 8000, "two" } };
    CHECK(lib_transcript_replace(l, ids[1], segs, 2) == TC_OK);

    lib_side_new sb = { tb, 'B', 1.2, RATE, 8 * RATE, "audio/b.wav", 0, { 0 } };
    lib_note_new bn = { "Beta note", 0, 8 * RATE, NULL, "", "" };
    CHECK(lib_side_add(l, &sb, &bn, 1, NULL, &ids[3]) == TC_OK);

    lib_side_new sl = { tl, 'A', 2.4, RATE, 40 * RATE, "audio/long.wav", 0, { 0 } };
    lib_note_new ln[40];
    char titles[40][16];
    for (int i = 0; i < 40; i++) {
        snprintf(titles[i], sizeof titles[i], "Long %02d", i + 1);
        ln[i] = (lib_note_new){ titles[i], i * RATE, (i + 1) * RATE, NULL, "", "" };
    }
    CHECK(lib_side_add(l, &sl, ln, 40, NULL, NULL) == TC_OK);
    lib_close(l);
}

/* The centre of menu row i of the open drop-down (after a frame drew it). */
static void menu_row(int i, float *x, float *y)
{
    const ui_menu *m = &A.ui.menu;
    *x = m->x + m->w / 2;
    *y = m->y + 4 + (float)(i - m->top) * 24 + 12;
}

static void click_at(float x, float y, int clicks)
{
    SDL_Event e;
    SDL_zero(e);
    e.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
    e.button.button = SDL_BUTTON_LEFT;
    e.button.down = true;
    e.button.clicks = (Uint8)clicks;
    e.button.x = x;
    e.button.y = y;
    push(&e);
    e.type = SDL_EVENT_MOUSE_BUTTON_UP;
    e.button.down = false;
    push(&e);
}

static const ui_hitbox *hit(int id, int arg)
{
    for (int i = A.ui.n_hits - 1; i >= 0; i--)
        if (A.ui.hits[i].id == id && A.ui.hits[i].arg == arg) return &A.ui.hits[i];
    return NULL;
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

static void rm_tree(const char *path)
{
    SDL_EnumerateDirectory(path, rm_entry, NULL);
    SDL_RemovePath(path);
}

/* Whether the frame just drawn (A.ui.trace_on) has this text, any case. */
static int drawn(const char *s)
{
    step();
    int ok = A.ui.trace && SDL_strcasestr(A.ui.trace, s) != NULL;
    if (!ok) printf("not drawn: \"%s\"\n", s);
    return ok;
}

/* The library holds one tape, of this cassette. */
static int one_tape(const char *cassette)
{
    lib_tape *t;
    size_t n = 0;
    if (lib_tapes_list(A.lib, &t, &n) != TC_OK) return 0;
    int ok = n == 1 && !strcmp(t[0].cassette, cassette);
    lib_tapes_free(t, n);
    return ok;
}

/* Record's cassette switch on an empty library: the choice sets the counter,
 * the time left, the track ruler and the toolbar's time left, and is kept for
 * the tape the first recording makes; then each cell sets that tape. */
static void test_cassette(void)
{
    rm_tree(ROOT_REC);
    app_options o;
    memset(&o, 0, sizeof o);
    o.library = ROOT_REC;
    o.settings_path = ROOT_REC "/settings.txt";
    o.headless = 1;
    o.width = 1440;
    o.height = 900;
    o.scale = 1;
    o.virtual_input = 1;
    if (app_init(&A, &o) != 0) {
        puts("app_init failed");
        g_failures++;
        return;
    }
    A.ui.trace_on = 1;
    key(SDLK_2, 0);
    CHECK(A.cur == TAB_RECORD);
    CHECK(drawn("\n30 min\n") && drawn("\n60 min\n") && drawn("\n90 min\n"));
    CHECK(drawn("60 min \xC2\xB7 2.4 cm/s \xC2\xB7 about 30:00 a side"));         /* the default */

    /* 30 min before there is a tape: a 15-minute side, 30 at 1.2 cm/s */
    click(RH_CASSETTE, 0, 1);
    CHECK(drawn("30 min \xC2\xB7 2.4 cm/s \xC2\xB7 about 15:00 a side") && drawn("left 15:00\n") &&
          drawn("of about 15:00\n"));
    step();
    CHECK(A.ui.trace && strstr(A.ui.trace, "\n10:00\n") && !strstr(A.ui.trace, "\n20:00\n"));   /* the ruler ends at 15 */
    click(RH_SPEED, 1, 1);
    CHECK(drawn("30 min \xC2\xB7 1.2 cm/s \xC2\xB7 about 30:00 a side") && drawn("left 30:00\n"));
    click(RH_SPEED, 0, 1);
    lib_tape *t;
    size_t n = 9;
    CHECK(lib_tapes_list(A.lib, &t, &n) == TC_OK && n == 0);                  /* nothing written yet */
    lib_tapes_free(t, n);

    /* the first recording makes Tape 01 with it; the switch is locked meanwhile */
    key(SDLK_R, 0);
    CHECK(app_recording(&A) && one_tape("MC-30"));
    step();
    CHECK(!hit(RH_CASSETTE, 0) && !hit(RH_CASSETTE, 2));
    {
        float *x = calloc(3 * REC_RATE, sizeof *x);
        add_noise(x, 0, 3 * REC_RATE, -20);
        recorder_feed(A.rec, x, 3 * REC_RATE);
        free(x);
        Uint64 end = SDL_GetTicks() + 5000;
        while (recorder_backlog(A.rec) > 0 && SDL_GetTicks() < end) SDL_Delay(1);
    }
    CHECK(drawn("left 14:57\n") && drawn("about 15:00 a side"));
    record_discard(&A);
    CHECK(!app_recording(&A) && !A.has_pending && one_tape("MC-30"));

    /* each cell sets the tape and the side's length */
    step();
    click(RH_CASSETTE, 1, 1);
    CHECK(one_tape("MC-60") && drawn("60 min \xC2\xB7 2.4 cm/s \xC2\xB7 about 30:00 a side") && drawn("\n20:00\n"));
    click(RH_CASSETTE, 2, 1);
    CHECK(one_tape("MC-90") && drawn("90 min \xC2\xB7 2.4 cm/s \xC2\xB7 about 45:00 a side") && drawn("of about 45:00\n"));
    click(RH_SPEED, 1, 1);
    CHECK(drawn("90 min \xC2\xB7 1.2 cm/s \xC2\xB7 about 90:00 a side"));
    click(RH_CASSETTE, 1, 1);
    CHECK(one_tape("MC-60") && drawn("60 min \xC2\xB7 1.2 cm/s \xC2\xB7 about 60:00 a side"));
    click(RH_SPEED, 0, 1);
    click(RH_CASSETTE, 0, 1);
    CHECK(one_tape("MC-30") && drawn("30 min \xC2\xB7 2.4 cm/s \xC2\xB7 about 15:00 a side"));
    click(RH_CASSETTE, 0, 1);                                                   /* the same again: no change */
    CHECK(one_tape("MC-30"));

    /* the Library says it */
    key(SDLK_1, 0);
    step();
    click(LH_TAPE, 0, 1);
    CHECK(A.cur == TAB_LIBRARY && drawn("30 min cassette \xC2\xB7 nothing saved from this tape yet"));
    app_shutdown(&A);
    rm_tree(ROOT_REC);
}

int main(void)
{
    cleanup();
    int64_t ids[4] = { 0 };
    make_library(ids);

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
    if (app_init(&A, &o) != 0) { puts("app_init failed"); app_shutdown(&A); return 1; }
    libscreen *s = L();
    step();

    /* starts on the first tape, focus in the centre */
    CHECK(s->view == LV_TAPE && s->n_notes == 3 && s->focus == LF_CENTRE);
    CHECK(s->n_tapes == 3 && !strcmp(s->tapes[0].name, "Alpha"));

    /* select another tape with the mouse, then back with the keys */
    click(LH_TAPE, 1, 1);
    CHECK(s->view == LV_TAPE && s->view_tape == s->tapes[1].id && s->n_notes == 1);
    CHECK(s->focus == LF_LEFT);
    key(SDLK_UP, 0);                                     /* the cursor walks the browser */
    CHECK(s->view_tape == s->tapes[0].id && s->n_notes == 3);
    key(SDLK_TAB, 0);
    CHECK(s->focus == LF_CENTRE);

    /* move the cursor */
    keys(SDLK_DOWN, 2);
    CHECK(s->cur == 2);
    key(SDLK_UP, 0);
    CHECK(s->cur == 1 && !strcmp(s->notes[1].title, "Second: draft"));
    CHECK(s->n_segs == 2 && s->side_k == 2 && s->side_n == 3);

    /* Enter plays the list from the cursor; the position comes from consumed audio */
    key(SDLK_RETURN, 0);
    CHECK(wait_for(pos_moving, 10000));
    CHECK(app_now_id(&A) == ids[1] && A.queue_n == 3 && A.queue_i == 1);
    CHECK(A.now_cleaned == 1);                          /* cleaned version preferred */
    CHECK_NEAR(player_len(A.pl), 6.0, 0.01);             /* the cleaned file is 6 s */

    /* space pauses: the position stops */
    key(SDLK_SPACE, 0);
    CHECK(player_state(A.pl) == PL_PAUSED);
    double p0 = app_now_pos(&A);
    SDL_Delay(200);
    step();
    CHECK_NEAR(app_now_pos(&A), p0, 0.001);

    /* o switches to the original keeping the relative position */
    key(SDLK_O, 0);
    Uint64 end = SDL_GetTicks() + 10000;
    while (player_state(A.pl) == PL_LOADING && SDL_GetTicks() < end) app_step(&A, 10);
    CHECK(A.now_cleaned == 0 && player_state(A.pl) == PL_PAUSED);
    CHECK_NEAR(player_len(A.pl), 8.0, 0.01);
    CHECK_NEAR(app_now_pos(&A), p0 / 6.0 * 8.0, 0.05);

    /* the right arrow seeks 5 s; the toolbar's play key resumes */
    key(SDLK_RIGHT, 0);
    CHECK(app_now_pos(&A) > p0 / 6.0 * 8.0 + 4.9);
    click(HIT_TP, TP_PLAY, 1);
    CHECK(is_playing());

    /* at the end of a note the next one in the list plays, at the end of the list it stops */
    CHECK(wait_for(on_third, 20000));
    CHECK(app_now_id(&A) == ids[2]);
    app_seek(&A, 7.5);
    CHECK(wait_for(list_done, 10000));
    CHECK(A.queue_i == 2 && app_now_id(&A) == ids[2]);

    /* the toolbar's previous key goes back a note (not playing: it only picks
     * it), play plays it, stop goes back to its start */
    CHECK(s->cur == 2);
    click(HIT_TP, TP_PREV, 1);
    CHECK(s->cur == 1 && !is_playing());
    click(HIT_TP, TP_PLAY, 1);
    CHECK(wait_for(pos_moving, 10000) && app_now_id(&A) == ids[1]);
    click(HIT_TP, TP_STOP, 1);
    CHECK(!is_playing() && app_now_pos(&A) < 0.01);

    /* text: focus the inspector, pick the second line, Enter seeks there */
    key(SDLK_TAB, 0);
    CHECK(s->focus == LF_RIGHT);
    key(SDLK_DOWN, 0);
    CHECK(s->tr_cur == 1);
    key(SDLK_RETURN, 0);
    CHECK(wait_for(is_playing, 10000));
    CHECK(app_now_id(&A) == ids[1] && app_now_pos(&A) >= 3.99);
    click(HIT_TP, TP_STOP, 1);              /* else the list plays on and the selection follows it */
    CHECK(!is_playing() && s->cur == 1);

    /* c copies the text */
    key(SDLK_C, 0);
    char *clip = SDL_GetClipboardText();
    CHECK(clip && !strcmp(clip, "one\ntwo\n"));                  /* plain text */
    SDL_free(clip);
    CHECK(!strcmp(s->status, "copied 2 lines of text"));

    /* edit the title (Cyrillic), the tags and the recorded text in place */
    key(SDLK_TAB, 0);
    key(SDLK_TAB, 0);
    CHECK(s->focus == LF_CENTRE);
    key(SDLK_HOME, 0);
    CHECK(s->cur == 0);
    key(SDLK_E, 0);
    CHECK(s->edit == LE_DETAILS && s->field == FD_TITLE && A.text_input);
    keys(SDLK_BACKSPACE, 10);
    CHECK(s->fields[FD_TITLE].len == 0);
    text("\xD0\x9F\xD0\xB8\xD1\x81\xD1\x8C\xD0\xBC\xD0\xBE");         /* Письмо */
    text(" \xD0\xB4\xD0\xBE\xD0\xBC\xD0\xBE\xD0\xB9");                 /* " домой" */
    key(SDLK_LEFT, 0);
    key(SDLK_BACKSPACE, 0);                                             /* drop "о" before "й" */
    text("\xD0\xBE");                                                  /* and put it back */
    key(SDLK_TAB, 0);
    CHECK(s->field == FD_TAGS);
    text("\xD1\x81\xD0\xB5\xD0\xBC\xD1\x8C\xD1\x8F, letters");          /* семья, letters */
    key(SDLK_TAB, 0);
    CHECK(s->field == FD_RECORDED);
    text("1997");
    key(SDLK_RETURN, 0);
    CHECK(s->edit == LE_NONE && !A.text_input);
    lib_note n;
    CHECK(lib_note_get(A.lib, ids[0], &n) == TC_OK);
    CHECK(!strcmp(n.title, "\xD0\x9F\xD0\xB8\xD1\x81\xD1\x8C\xD0\xBC\xD0\xBE \xD0\xB4\xD0\xBE\xD0\xBC\xD0\xBE\xD0\xB9"));
    CHECK(!strcmp(n.recorded_text, "1997"));
    lib_note_clear(&n);
    char *csv = NULL;
    CHECK(lib_note_get_tags(A.lib, ids[0], &csv) == TC_OK && csv &&
          !strcmp(csv, "letters, \xD1\x81\xD0\xB5\xD0\xBC\xD1\x8C\xD1\x8F"));
    free(csv);
    CHECK(s->cur == 0 && !strcmp(s->notes[0].title, "\xD0\x9F\xD0\xB8\xD1\x81\xD1\x8C\xD0\xBC\xD0\xBE \xD0\xB4\xD0\xBE\xD0\xBC\xD0\xBE\xD0\xB9"));
    CHECK(s->n_tags == 3 && tag_index("\xD1\x81\xD0\xB5\xD0\xBC\xD1\x8C\xD1\x8F") >= 0);

    /* export: the folder the dialog would return arrives as an event; files are
     * "NN - title.wav", the cleaned version when there is one, names made safe */
    CHECK(SDL_CreateDirectory(ROOT "/export"));
    SDL_Event fe;
    SDL_zero(fe);
    fe.type = A.ev_folder;
    fe.user.data1 = SDL_strdup(ROOT "/export");
    push(&fe);
    CHECK(wait_for(export_done, 5000));
    CHECK(wav_frames(ROOT "/export/01 - \xD0\x9F\xD0\xB8\xD1\x81\xD1\x8C\xD0\xBC\xD0\xBE \xD0\xB4\xD0\xBE\xD0\xBC\xD0\xBE\xD0\xB9.wav") == 8 * RATE);
    CHECK(wav_frames(ROOT "/export/02 - Second_ draft.wav") == 6 * RATE);
    CHECK(wav_frames(ROOT "/export/03 - Third.wav") == 8 * RATE);
    char *txt = read_file(ROOT "/export/02 - Second_ draft.txt");    /* the text beside it */
    CHECK(txt && !strcmp(txt, "00:00  one\n00:04  two\n"));
    SDL_free(txt);
    txt = read_file(ROOT "/export/01 - \xD0\x9F\xD0\xB8\xD1\x81\xD1\x8C\xD0\xBC\xD0\xBE \xD0\xB4\xD0\xBE\xD0\xBC\xD0\xBE\xD0\xB9.txt");
    CHECK(txt == NULL);                                               /* none without text */
    SDL_free(txt);
    CHECK(!strcmp(s->status, "exported 3 notes to " ROOT "/export"));

    /* Esc cancels an edit */
    key(SDLK_E, 0);
    text("zzz");
    key(SDLK_ESCAPE, 0);
    CHECK(s->edit == LE_NONE && lib_note_get(A.lib, ids[0], &n) == TC_OK && strstr(n.title, "zzz") == NULL);
    lib_note_clear(&n);

    /* no speech model: the button says so; nothing is queued */
    CHECK(!app_has_model(&A));
    click(LH_LIST, 0, 1);
    CHECK(s->focus == LF_CENTRE && s->cur == 0);
    click(LH_TX, 0, 1);
    CHECK(strstr(A.notice, "no speech model installed") && tr_note_state(A.tr, ids[0], NULL) == TR_NONE);

    /* a text line edited in place (Cyrillic): saved, and search follows it */
    key(SDLK_DOWN, 0);
    CHECK(s->cur == 1 && s->n_segs == 2);
    click(LH_INSPECT, 0, 1);
    key(SDLK_DOWN, 0);
    CHECK(s->focus == LF_RIGHT && s->tr_cur == 1);
    key(SDLK_E, 0);
    CHECK(s->edit == LE_LINE && A.text_input && !strcmp(s->line.s, "two"));
    keys(SDLK_BACKSPACE, 3);
    text("\xD0\xB4\xD0\xB2\xD0\xB0\xD0\xB6\xD0\xB4\xD1\x8B");          /* дважды */
    key(SDLK_RETURN, 0);
    CHECK(s->edit == LE_NONE && !A.text_input);
    lib_segment *sg = NULL;
    size_t nsg = 0;
    CHECK(lib_transcript_get(A.lib, ids[1], &sg, &nsg) == TC_OK && nsg == 2);
    if (nsg == 2) CHECK(!strcmp(sg[0].text, "one") && !strcmp(sg[1].text, "\xD0\xB4\xD0\xB2\xD0\xB0\xD0\xB6\xD0\xB4\xD1\x8B"));
    lib_transcript_free(sg, nsg);
    CHECK(s->cur == 1 && s->tr_cur == 1 && s->n_segs == 2);          /* the cursor stays on the line */
    int64_t *found = NULL;
    size_t nfound = 0;
    CHECK(lib_search(A.lib, "\xD0\xB4\xD0\xB2\xD0\xB0\xD0\xB6", &found, &nfound) == TC_OK && nfound == 1 &&
          found[0] == ids[1]);
    free(found);
    CHECK(lib_search(A.lib, "two", &found, &nfound) == TC_OK && nfound == 0);
    free(found);
    key(SDLK_E, 0);
    text("x");
    key(SDLK_ESCAPE, 0);                                                /* Esc keeps the line */
    CHECK(s->edit == LE_NONE && s->n_segs == 2 &&
          !strcmp(s->segs[1].text, "\xD0\xB4\xD0\xB2\xD0\xB0\xD0\xB6\xD0\xB4\xD1\x8B"));

    /* Quality drop-down: a "model" file that is not one is the Quick one; the
     * runs fail with a readable message and leave the text alone */
    CHECK(SDL_CreateDirectory(ROOT "/models"));
    SDL_IOStream *io = SDL_IOFromFile(ROOT "/models/ggml-tiny.bin", "wb");
    CHECK(io && SDL_WriteIO(io, "not a whisper model at all", 26) == 26);
    if (io) SDL_CloseIO(io);
    click(LH_DD_QUALITY, 0, 1);
    CHECK(A.ui.menu.open && A.ui.menu.id == MENU_QUALITY && A.ui.menu.n == Q_COUNT);
    float mx, my;
    menu_row(Q_QUICK, &mx, &my);
    click_at(mx, my, 1);
    CHECK(!A.ui.menu.open);
    CHECK(app_has_model(&A) && strstr(A.model_path, "ggml-tiny.bin") && strstr(A.set.model_path, "ggml-tiny.bin"));
    CHECK(app_quality(&A) == Q_QUICK);
    tr_hold(A.tr, 1);
    click(LH_LIST, 0, 1);
    key(SDLK_HOME, 0);
    key(SDLK_T, 0);
    CHECK(tr_note_state(A.tr, ids[0], NULL) == TR_QUEUED);
    click(LH_TX, 0, 1);                                                 /* again: cancelled */
    CHECK(tr_note_state(A.tr, ids[0], NULL) == TR_NONE);
    key(SDLK_T, SDL_KMOD_LSHIFT);                                       /* every note without text */
    CHECK(tr_note_state(A.tr, ids[0], NULL) == TR_QUEUED && tr_note_state(A.tr, ids[1], NULL) == TR_NONE &&
          tr_note_state(A.tr, ids[2], NULL) == TR_QUEUED);
    int tk = 0, tn = 0;
    CHECK(tr_busy(A.tr, &tk, &tn, NULL) && tk == 1 && tn == 2);
    key(SDLK_DOWN, 0);
    key(SDLK_T, 0);                                                     /* it has text: asks */
    CHECK(s->confirm_id == ids[1] && tr_note_state(A.tr, ids[1], NULL) == TR_NONE);
    key(SDLK_DOWN, 0);
    key(SDLK_UP, 0);
    click(LH_LIST, 0, 1);                                               /* a click elsewhere forgets it */
    CHECK(s->confirm_id == 0 && tr_note_state(A.tr, ids[1], NULL) == TR_NONE);
    key(SDLK_T, 0);
    key(SDLK_T, 0);                                                     /* asked and confirmed */
    CHECK(s->confirm_id == 0 && tr_note_state(A.tr, ids[1], NULL) == TR_QUEUED);
    tr_hold(A.tr, 0);
    CHECK(wait_for(tr_idle, 10000));
    step();
    CHECK(strstr(A.notice, "ggml-tiny.bin is not a whisper model") != NULL);
    CHECK(lib_transcript_get(A.lib, ids[1], &sg, &nsg) == TC_OK && nsg == 2);
    lib_transcript_free(sg, nsg);
    CHECK(lib_note_get(A.lib, ids[0], &n) == TC_OK && !n.has_transcript && !n.transcript_at);
    lib_note_clear(&n);

    /* Language drop-down: Esc closes it, a click outside closes it, a choice
     * closes it; "Another language…" opens the whole list at the same place */
    click(LH_DD_LANG, 0, 1);
    CHECK(A.ui.menu.open && A.ui.menu.id == MENU_LANG && A.ui.menu.n == 6);
    key(SDLK_ESCAPE, 0);
    CHECK(!A.ui.menu.open && s->view == LV_TAPE);
    click(LH_DD_LANG, 0, 1);
    CHECK(A.ui.menu.open);
    click_at(5, A.lh - 5, 1);                                           /* outside: only closes */
    CHECK(!A.ui.menu.open && s->cur == 1);
    click(LH_DD_LANG, 0, 1);
    menu_row(1, &mx, &my);                                              /* Russian */
    click_at(mx, my, 1);
    CHECK(!A.ui.menu.open && !strcmp(A.set.language, "ru"));
    click(LH_DD_LANG, 0, 1);
    float ax = A.ui.menu.x;
    menu_row(5, &mx, &my);                                              /* Another language… */
    click_at(mx, my, 1);
    CHECK(A.ui.menu.open && A.ui.menu.id == MENU_LANG && A.ui.menu.n > 50);
    step();
    CHECK_NEAR(A.ui.menu.x, ax, 0.5);
    /* the keys move in the whole list; Enter chooses */
    key(SDLK_DOWN, 0);
    key(SDLK_RETURN, 0);
    CHECK(!A.ui.menu.open && strcmp(A.set.language, "ru") != 0);
    click(LH_DD_LANG, 0, 1);
    menu_row(0, &mx, &my);                                              /* Find out by itself */
    click_at(mx, my, 1);
    CHECK(!strcmp(A.set.language, "auto"));
    click(LH_DD_LANG, 0, 1);
    menu_row(1, &mx, &my);
    click_at(mx, my, 1);
    CHECK(!strcmp(A.set.language, "ru"));

    /* the Play through drop-down near the bottom opens upwards */
    click(LH_DD_OUT, 0, 1);
    CHECK(A.ui.menu.open && A.ui.menu.id == MENU_OUTPUT);
    step();
    CHECK(A.ui.menu.y + A.ui.menu.h <= A.ui.menu.ay + 1);
    key(SDLK_ESCAPE, 0);
    CHECK(!A.ui.menu.open);

    /* live search over all tapes, Russian prefix; Esc clears and restores the tape */
    key(SDLK_SLASH, 0);
    CHECK(s->focus == LF_SEARCH && A.text_input);
    text("\xD0\xB4\xD0\xBE\xD0\xBC");                                   /* дом */
    CHECK(s->view == LV_SEARCH && s->n_notes == 1 && s->notes[0].id == ids[0]);
    key(SDLK_BACKSPACE, 0);
    key(SDLK_BACKSPACE, 0);
    key(SDLK_BACKSPACE, 0);
    CHECK(s->view != LV_SEARCH && s->n_notes == 3);                     /* empty query: back */
    text("beta");
    CHECK(s->view == LV_SEARCH && s->n_notes == 1 && s->notes[0].id == ids[3]);
    key(SDLK_ESCAPE, 0);
    CHECK(s->view == LV_TAPE && s->view_tape == s->tapes[0].id && s->n_notes == 3 && s->search.len == 0);
    CHECK(s->focus == LF_CENTRE && !A.text_input);

    /* tag filter across tapes */
    click(LH_TAG, tag_index("letters"), 1);
    CHECK(s->view == LV_TAG && s->n_notes == 1 && s->notes[0].id == ids[0]);
    click(LH_UNTAGGED, 0, 1);
    CHECK(s->view == LV_UNTAGGED && s->n_notes == (size_t)s->n_untagged && s->n_untagged == 42);
    click(LH_ALL, 0, 1);
    CHECK(s->view == LV_ALL && s->n_notes == 44);

    /* new tape: Esc cancels, Enter creates an MC-60 tape and shows it */
    click(LH_NEWTAPE, 0, 1);
    CHECK(s->edit == LE_NEWTAPE && !strcmp(s->newtape.s, "Tape 04"));
    text("x");
    key(SDLK_ESCAPE, 0);
    CHECK(s->edit == LE_NONE && s->n_tapes == 3);
    click(LH_NEWTAPE, 0, 1);
    keys(SDLK_BACKSPACE, 7);
    text("\xD0\x93\xD0\xB0\xD0\xBC\xD0\xBC\xD0\xB0");                   /* Гамма */
    key(SDLK_RETURN, 0);
    CHECK(s->edit == LE_NONE && s->n_tapes == 4);
    lib_tape *tapes;
    size_t nt;
    CHECK(lib_tapes_list(A.lib, &tapes, &nt) == TC_OK && nt == 4);
    if (nt == 4) {
        CHECK(!strcmp(tapes[3].name, "\xD0\x93\xD0\xB0\xD0\xBC\xD0\xBC\xD0\xB0") && !strcmp(tapes[3].cassette, "MC-60"));
        CHECK(s->view == LV_TAPE && s->view_tape == tapes[3].id && s->n_notes == 0);
    }
    lib_tapes_free(tapes, nt);

    /* a long list scrolls to keep the cursor visible; the wheel scrolls */
    click(LH_TAPE, 2, 1);
    CHECK(s->n_notes == 40);
    key(SDLK_TAB, 0);
    CHECK(s->focus == LF_CENTRE);
    key(SDLK_END, 0);
    step();
    CHECK(s->cur == 39 && s->top > 0 && s->cur >= s->top && s->cur < s->top + s->rows);
    int top = s->top;
    wheel(s->r_list.x + 100, s->r_list.y + s->r_list.h / 2, 1);
    step();
    CHECK(s->top == top - 3);
    key(SDLK_PAGEUP, 0);
    CHECK(s->cur == 39 - (s->rows - 1) && s->cur >= s->top);
    /* double click plays from that row */
    step();
    click(LH_ROW, s->top, 2);
    CHECK(wait_for(is_playing, 10000) && A.queue_n == 40 && A.queue_i == (size_t)s->top);

    /* the Volume knob: the wheel turns it a step, a drag sideways or upwards
     * turns it, a double click goes back to the starting value */
    const ui_hitbox *kh = hit(LH_VOLUME, 0);
    CHECK(kh != NULL);
    if (kh) {
        int v0 = A.set.volume;
        float kx = kh->x + kh->w / 2, ky = kh->y + kh->h / 2;
        wheel(kx, ky, -1);
        CHECK(A.set.volume == v0 - 5);
        SDL_Event e;
        SDL_zero(e);
        e.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
        e.button.button = SDL_BUTTON_LEFT;
        e.button.down = true;
        e.button.clicks = 1;
        e.button.x = kx;
        e.button.y = ky;
        push(&e);
        SDL_zero(e);
        e.type = SDL_EVENT_MOUSE_MOTION;
        e.motion.x = kx + 32;                                           /* 32 px right: +20 % */
        e.motion.y = ky;
        push(&e);
        CHECK(A.set.volume == v0 - 5 + 20);
        e.motion.x = kx + 32;
        e.motion.y = ky - 16;                                           /* and 16 px up: +10 % */
        push(&e);
        CHECK(A.set.volume == v0 - 5 + 30);
        SDL_zero(e);
        e.type = SDL_EVENT_MOUSE_BUTTON_UP;
        e.button.button = SDL_BUTTON_LEFT;
        e.button.x = kx + 32;
        e.button.y = ky - 16;
        push(&e);
        CHECK(!A.ui.drag);
        click_at(kx, ky, 2);
        CHECK(A.set.volume == 67);
        click_at(kx, ky, 1);                                            /* a click alone keeps it */
        CHECK(A.set.volume == 67);
        wheel(kx, ky, -1);
        wheel(kx, ky, -1);
        CHECK(A.set.volume == 57);
    }

    /* Ctrl+Q quits */
    SDL_Event q;
    SDL_zero(q);
    q.type = SDL_EVENT_KEY_DOWN;
    q.key.key = SDLK_Q;
    q.key.mod = SDL_KMOD_LCTRL;
    q.key.down = true;
    SDL_PushEvent(&q);
    CHECK(app_step(&A, 0) == 0 && A.quit);
    app_shutdown(&A);

    /* settings were written: volume, language, model */
    settings st;
    CHECK(settings_load(&st, SETTINGS) == 0);
    CHECK(st.volume == 57 && st.win_w == 1440 && st.win_h == 900);
    CHECK(!strcmp(st.language, "ru") && strstr(st.model_path, "ggml-tiny.bin") && st.tr_after_save == 1);
    CHECK(strstr(st.root, ROOT) != NULL);

    cleanup();
    test_cassette();
    TEST_DONE();
}
