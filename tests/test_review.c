/* Record and Review driven headless with synthetic SDL events, audio fed
 * through recorder_feed (a virtual input), then the library and files checked:
 * recording (24-bit originals), the auto-stop at the end of the side, the log,
 * a stereo input on Auto, quitting while recording, restart with a waiting
 * side, discard, import, the Split knobs, cut / join / undo my cuts, titles,
 * keep, the cleaned preview and saving; last a 16-bit original from before. */
#include <stdlib.h>
#include <string.h>

#include <SDL3/SDL.h>

#include "app.h"
#include "library_screen.h"
#include "record_screen.h"
#include "review_screen.h"
#include "testutil.h"
#include "wav.h"

#define ROOT "test_review_tmp"
#define SETTINGS ROOT "/settings.txt"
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
    o.virtual_input = 1;               /* audio comes from recorder_feed */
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

static int has_hit(int id, int arg)
{
    for (int i = 0; i < A.ui.n_hits; i++)
        if (A.ui.hits[i].id == id && A.ui.hits[i].arg == arg) return 1;
    return 0;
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

static int click(int id, int arg) { return click_n(id, arg, 1); }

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
            e.wheel.mouse_x = x;
            e.wheel.mouse_y = y;
            push(&e);
        }
        return;
    }
    printf("no knob %d/%d on screen\n", id, arg);
    g_failures++;
}

static void ctrl_q(void)
{
    SDL_Event e;
    SDL_zero(e);
    e.type = SDL_EVENT_KEY_DOWN;
    e.key.key = SDLK_Q;
    e.key.mod = SDL_KMOD_LCTRL;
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

/* Bits per sample of a WAV file, -1 if it cannot be read. */
static int wav_bits(const char *path)
{
    wav_reader *r = NULL;
    wav_info info;
    if (wav_reader_open(path, &r, &info) != TC_OK) return -1;
    wav_reader_close(r);
    return info.bits;
}

static int64_t abs_frames_of_pending(void)
{
    char p[1100];
    if (!A.has_pending) return -1;
    app_path(&A, A.pending.path, p, sizeof p);
    return wav_frames(p);
}

int main(void)
{
    rm_tree(ROOT);
    lib *l;
    int64_t tape;
    CHECK(lib_open(ROOT, &l) == TC_OK);
    CHECK(lib_tape_create(l, "Alpha", "MC-60", &tape) == TC_OK);
    lib_close(l);
    make_side();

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

    /* pause and go on (play key / space): the log has it with tape times */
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
    CHECK(A.ui.trace && strstr(A.ui.trace, "SIDE FINISHED") && strstr(A.ui.trace, "End of side \xC2\xB7 auto-stop"));
    CHECK(A.ui.trace && strstr(A.ui.trace, "00:01\nPaused") && strstr(A.ui.trace, "00:01\nResumed"));
    CHECK(A.ui.trace && strstr(A.ui.trace, "00:00\nRecord \xC2\xB7 Alpha side A"));
    A.ui.trace_on = 0;
    click(RH_OPEN_REVIEW, 0);
    CHECK(A.cur == TAB_REVIEW);
    CHECK(wait_for(ready, 10000));
    CHECK(review_side_frames(&A) == kept && review_sample_rate(&A) == REC_RATE);

    /* quit and start again: the side is still waiting and REVIEW shows it */
    app_shutdown(&A);
    start_app();
    CHECK(A.has_pending && A.cur == TAB_LIBRARY);
    key(SDLK_3, 0);
    CHECK(wait_for(ready, 10000));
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
    CHECK(!A.has_pending && !exists(orig) && !review_ready(&A));
    lib_pending pg;
    CHECK(lib_pending_get(A.lib, &pg) == TC_E_NOTFOUND);

    /* Ctrl+Q while recording asks once, then stops and keeps the side */
    key(SDLK_2, 0);
    CHECK(A.cur == TAB_RECORD && rstate() == REC_MONITORING);
    /* setup: the cassette is written to the tape, side and speed go with the recording */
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
     * side at the first sound and says so in the log */
    feed_left(2);
    {
        rec_status rs;
        recorder_status(A.rec, &rs);
        CHECK(rs.channel_fixed && rs.channel == REC_CH_LEFT);
    }
    A.ui.trace_on = 1;
    step();
    CHECK(A.ui.trace && strstr(A.ui.trace, "\nUsing the left input\n"));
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
    CHECK(wait_for(ready, 10000) && review_side_frames(&A) == 2 * REC_RATE);
    app_path(&A, A.pending.path, orig, sizeof orig);
    step();
    click(VH_DISCARD, 0);
    click(VH_DISCARD, 0);
    CHECK(!A.has_pending && !exists(orig));

    /* import a WAV file (as the file dialog would deliver it): REVIEW finds the 3 notes */
    SDL_Event fe;
    SDL_zero(fe);
    fe.type = A.ev_file;
    fe.user.data1 = SDL_strdup(SIDE_WAV);
    push(&fe);
    CHECK(wait_for(ready, 20000));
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

    /* the Pause length knob: 7.5 s joins everything; a double click goes back
     * to the starting value (2 s) */
    step();
    knob_wheel(VH_KNOB, VK_PAUSE, 11);
    CHECK(wait_for(settled, 5000) && review_note_count(&A) == 1 && review_confirm(&A) == 0);
    CHECK(!review_split_is_start(&A));
    click_n(VH_KNOB, VK_PAUSE, 2);
    CHECK(wait_for(settled, 5000) && review_note_count(&A) == 3 && review_split_is_start(&A));

    /* cut the first note 6 s in */
    key(SDLK_HOME, 0);
    keys(SDLK_RIGHT, 6);
    int64_t a0 = review_note(&A, 0)->a, cut = a0 + 6 * SR;
    key(SDLK_BACKSLASH, SDL_KMOD_LSHIFT);                       /* | */
    CHECK(review_note_count(&A) == 4 && review_selected(&A) == 1);
    CHECK(review_note(&A, 0)->b == cut && review_note(&A, 1)->a == cut);

    /* with a hand cut, a new split value asks first; Esc and "Keep my cuts" keep them */
    step();
    knob_wheel(VH_KNOB, VK_PAUSE, 11);
    CHECK(review_confirm(&A) == 1);
    key(SDLK_ESCAPE, 0);
    CHECK(wait_for(settled, 5000) && review_confirm(&A) == 0 && review_note_count(&A) == 4);
    step();
    click(VH_SPLIT_OPT, 0);
    CHECK(review_confirm(&A) == 1);
    step();
    click(VH_RESPLIT, 0);
    CHECK(wait_for(settled, 5000) && review_confirm(&A) == 0 && review_note_count(&A) == 4);

    /* Undo my cuts goes back to what the split found; the cut again */
    step();
    click(VH_UNDO, 0);
    CHECK(wait_for(settled, 5000) && review_note_count(&A) == 3);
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
    CHECK(wait_for(preview_ready, 20000));
    key(SDLK_RETURN, 0);
    CHECK(wait_for(playing, 5000));
    CHECK_NEAR(player_len(A.pl), (double)(cut - a0) / SR, 0.01);
    key(SDLK_SPACE, 0);
    CHECK(player_state(A.pl) == PL_PAUSED);
    key(SDLK_DOWN, 0);                                          /* note 2's preview too */
    CHECK(wait_for(preview_ready, 20000));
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
    CHECK(wait_for(settled, 20000));
    CHECK(A.cur == TAB_REVIEW && A.has_pending && strstr(review_message(&A), "could not save") != NULL);
    CHECK(!exists(note1));
    lib_note *notes;
    size_t nn;
    CHECK(lib_notes_of_tape(A.lib, tape, &notes, &nn) == TC_OK && nn == 0);
    lib_notes_free(notes, nn);
    SDL_RemovePath(note2);

    /* save: two kept notes, cleaned files, the pending side gone, LIBRARY on the tape */
    key(SDLK_W, 0);
    CHECK(wait_for(in_library, 20000));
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
        app_pending_reload(&A);
        key(SDLK_3, 0);
        CHECK(wait_for(ready, 20000));
        CHECK(review_sample_rate(&A) == REC_RATE && review_side_frames(&A) == n && review_note_count(&A) == 2);
        step();
        click(VH_DISCARD, 0);
        click(VH_DISCARD, 0);
        CHECK(!A.has_pending && !exists(old_abs));
    }

    app_shutdown(&A);
    rm_tree(ROOT);
    TEST_DONE();
}
