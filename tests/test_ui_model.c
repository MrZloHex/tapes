/* Library and Review speech to text driven through the UI with a real whisper
 * model (TAPES_TEST_MODEL; without it the test reports SKIPPED, exit code 77):
 * t queues, the Text column runs, the text appears; Enter on a line seeks; a
 * line edited in place is found by search; T queues the rest; one is
 * cancelled; a Redo cancelled half way keeps the old text; Review's "Speech
 * to text after saving" queues the saved notes. */
#include <stdlib.h>
#include <string.h>

#include <SDL3/SDL.h>

#include "app.h"
#include "library_screen.h"
#include "record_screen.h"
#include "resample.h"
#include "review_screen.h"
#include "testdir.h"
#include "testutil.h"
#include "wav.h"

#define ROOT "test_ui_model_tmp"
#define SETTINGS ROOT "-settings.txt"
#define IMPORT_WAV ROOT "-import.wav"
#define SR 16000
#define SKIP 77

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

static libscreen *L(void) { return A.state[0]; }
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

static int has_hit(int id)
{
    for (int i = 0; i < A.ui.n_hits; i++)
        if (A.ui.hits[i].id == id) return 1;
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

static int64_t g_ids[4];
static int g_watch = 0, g_max_pct = -1;

static int note_has_transcript(int64_t id)
{
    lib_note n;
    if (lib_note_get(A.lib, id, &n) != TC_OK) return 0;
    int has = n.has_transcript;
    lib_note_clear(&n);
    return has;
}

/* Waits for g_watch to run to its end, noting the percentages seen. */
static int watched_done(void)
{
    int pct = 0;
    if (tr_note_state(A.tr, g_ids[g_watch], &pct) == TR_RUNNING && pct > g_max_pct) g_max_pct = pct;
    return note_has_transcript(g_ids[g_watch]) && !tr_note_state(A.tr, g_ids[g_watch], NULL);
}
static int running_with_lines(void)
{
    return tr_note_state(A.tr, g_ids[0], NULL) == TR_RUNNING && L()->live_id == g_ids[0] && L()->n_live > 0;
}
static int idle(void) { return !tr_busy(A.tr, NULL, NULL, NULL); }
static int playing(void) { return player_state(A.pl) == PL_PLAYING && app_now_pos(&A) > 0; }
static int ready(void) { return review_ready(&A) && !review_working(&A); }
static int in_library(void) { return A.cur == TAB_LIBRARY && !review_working(&A); }

static const char *base_name(const char *path)
{
    const char *b = strrchr(path, '/');
#ifdef _WIN32
    const char *b2 = strrchr(path, '\\');
    if (b2 && (!b || b2 > b)) b = b2;
#endif
    return b ? b + 1 : path;
}

static int contains_ci(const char *hay, const char *needle)
{
    size_t n = strlen(needle);
    for (const char *p = hay; *p; p++)
        if (!SDL_strncasecmp(p, needle, n)) return 1;
    return 0;
}

static int transcript_has(int64_t id, const char *word)
{
    lib_segment *v;
    size_t n;
    int found = 0;
    if (lib_transcript_get(A.lib, id, &v, &n) != TC_OK) return 0;
    for (size_t i = 0; i < n; i++) found |= contains_ci(v[i].text, word);
    lib_transcript_free(v, n);
    return found;
}

/* jfk.wav at 16 kHz with quiet tape hiss; *n frames. */
static float *load_jfk(int64_t *n)
{
    float *x = NULL, *y = NULL;
    int64_t nx;
    int sr;
    if (wav_read(TAPES_TEST_JFK, &x, &nx, &sr) != TC_OK) return NULL;
    int rc = resample_16k(x, nx, sr, &y, n);
    free(x);
    return rc == TC_OK ? y : NULL;
}

/* Tape "Speech": note 1 is jfk six times (70 s, more than two of whisper's
 * 30 s windows of speech, with an old transcript), notes 2-4 jfk once each.
 * Tape "Imports" is empty. */
static int make_library(int64_t *tape_imports)
{
    int64_t n;
    float *j = load_jfk(&n);
    if (!j) {
        printf("cannot read %s\n", TAPES_TEST_JFK);
        return -1;
    }
    enum { REPEAT = 6 };
    int64_t gap = SR, first = REPEAT * n + (REPEAT - 1) * gap, total = first + 3 * (gap + n);
    float *x = calloc((size_t)total, sizeof *x);
    add_noise(x, 0, total, -55);
    int64_t at[REPEAT + 3];
    for (int k = 0; k < REPEAT; k++) at[k] = k * (n + gap);
    for (int k = 0; k < 3; k++) at[REPEAT + k] = first + gap + k * (n + gap);
    for (int k = 0; k < REPEAT + 3; k++)
        for (int64_t i = 0; i < n; i++) x[at[k] + i] += j[i];
    lib *l;
    int ok = lib_open(ROOT, &l) == TC_OK;
    int64_t tape = 0;
    ok = ok && lib_tape_create(l, "Speech", "MC-60", &tape) == TC_OK;
    ok = ok && lib_tape_create(l, "Imports", "MC-60", tape_imports) == TC_OK;
    ok = ok && wav_write(ROOT "/audio/speech.wav", x, total, SR) == TC_OK;
    lib_side_new s = { tape, 'A', 2.4, SR, total, "audio/speech.wav", 0, { 0 } };
    clean_settings_default(&s.clean);
    lib_note_new nn[4] = {
        { "Three times", 0, first, NULL, "", "" },
        { "Once", at[REPEAT], at[REPEAT] + n, NULL, "", "" },
        { "Again", at[REPEAT + 1], at[REPEAT + 1] + n, NULL, "", "" },
        { "Last", at[REPEAT + 2], at[REPEAT + 2] + n, NULL, "", "" },
    };
    ok = ok && lib_side_add(l, &s, nn, 4, NULL, g_ids) == TC_OK;
    lib_segment old = { 0, 2000, "old words here", NULL };
    ok = ok && lib_transcript_replace(l, g_ids[0], &old, 1) == TC_OK;
    if (l) lib_close(l);

    /* the side REVIEW imports: jfk, a pause, jfk */
    int64_t m = 2 * SR + n + 4 * SR + n + 2 * SR;
    float *y = calloc((size_t)m, sizeof *y);
    add_noise(y, 0, m, -60);
    for (int64_t i = 0; i < n; i++) {
        y[2 * SR + i] += j[i];
        y[6 * SR + n + i] += j[i];
    }
    ok = ok && wav_write(IMPORT_WAV, y, m, SR) == TC_OK;
    free(y);
    free(x);
    free(j);
    return ok ? 0 : -1;
}

int main(void)
{
    const char *model = getenv("TAPES_TEST_MODEL");
    if (!model || !*model) {
        printf("SKIPPED: no whisper model; set TAPES_TEST_MODEL=/path/ggml-base.bin "
               "(environment or CMake cache) to run this test\n");
        return SKIP;
    }
    if (testdir_enter("test_ui_model") != 0) return 1;
    rm_tree(ROOT);
    remove(SETTINGS);
    int64_t tape_imports = 0;
    if (make_library(&tape_imports) != 0) return 1;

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
    o.virtual_input = 1;
    o.model = model;
    if (app_init(&A, &o) != 0) { puts("app_init failed"); return 1; }
    libscreen *s = L();
    CHECK(app_has_model(&A) && !strcmp(A.model_path, model));
    CHECK(s->n_notes == 4 && s->focus == LF_CENTRE);

    /* t on a note without text: queued, then running with a
     * percentage, then the transcript, with the model and language */
    key(SDLK_DOWN, 0);
    CHECK(s->cur == 1);
    key(SDLK_T, 0);
    CHECK(tr_note_state(A.tr, g_ids[1], NULL) != TR_NONE);
    g_watch = 1;
    CHECK(wait_for(watched_done, 60000));
    printf("note 2: highest percentage seen while running: %d\n", g_max_pct);
    CHECK(g_max_pct >= 10);
    step();
    lib_note n;
    CHECK(lib_note_get(A.lib, g_ids[1], &n) == TC_OK && n.has_transcript && !strcmp(n.transcript_lang, "en") &&
          !strcmp(n.transcript_model, base_name(model)) && n.transcript_at > 0);
    lib_note_clear(&n);
    CHECK(s->cur == 1 && s->notes[1].has_transcript && s->n_segs >= 2);
    CHECK(transcript_has(g_ids[1], "ask not what your country"));
    for (size_t i = 0; i < s->n_segs; i++) printf("  %lld ms  %s\n", (long long)s->segs[i].t0_ms, s->segs[i].text);

    /* Enter on the second line plays the note from there */
    click(LH_INSPECT, 0);
    CHECK(s->focus == LF_RIGHT);
    key(SDLK_HOME, 0);
    key(SDLK_DOWN, 0);
    CHECK(s->tr_cur == 1);
    double t1 = s->n_segs >= 2 ? (double)s->segs[1].t0_ms / 1000.0 : 0;
    key(SDLK_RETURN, 0);
    CHECK(wait_for(playing, 5000));
    CHECK(app_now_id(&A) == g_ids[1] && app_now_pos(&A) >= t1 - 0.05 && app_now_pos(&A) < t1 + 1.0);
    key(SDLK_SPACE, 0);

    /* the line edited in place; search finds the new word */
    char was[512];
    snprintf(was, sizeof was, "%s", s->n_segs >= 2 ? s->segs[1].text : "");
    key(SDLK_E, 0);
    CHECK(s->edit == LE_LINE && !strcmp(s->line.s, was));
    keys(SDLK_BACKSPACE, (int)strlen("country."));
    text("planet.");
    key(SDLK_RETURN, 0);
    CHECK(s->edit == LE_NONE && s->n_segs >= 2 && strstr(s->segs[1].text, "your planet."));
    int64_t *found = NULL;
    size_t nfound = 0;
    CHECK(lib_search(A.lib, "planet", &found, &nfound) == TC_OK && nfound == 1 && found && found[0] == g_ids[1]);
    free(found);

    /* T: the notes without text; one of them cancelled with t */
    click(LH_LIST, 0);
    key(SDLK_T, SDL_KMOD_LSHIFT);
    CHECK(tr_note_state(A.tr, g_ids[2], NULL) != TR_NONE && tr_note_state(A.tr, g_ids[3], NULL) != TR_NONE);
    CHECK(tr_note_state(A.tr, g_ids[0], NULL) == TR_NONE && tr_note_state(A.tr, g_ids[1], NULL) == TR_NONE);
    key(SDLK_END, 0);
    CHECK(s->cur == 3);
    key(SDLK_T, 0);
    CHECK(tr_note_state(A.tr, g_ids[3], NULL) == TR_NONE);
    CHECK(wait_for(idle, 60000));
    step();
    CHECK(note_has_transcript(g_ids[2]) && transcript_has(g_ids[2], "your country"));
    CHECK(!note_has_transcript(g_ids[3]));

    /* replacing a transcript asks first; cancelled half way (lines already
     * showing), the old transcript stays */
    key(SDLK_HOME, 0);
    CHECK(s->cur == 0);
    key(SDLK_T, 0);
    CHECK(s->confirm_id == g_ids[0] && tr_note_state(A.tr, g_ids[0], NULL) == TR_NONE);
    key(SDLK_T, 0);                                   /* asked twice: Redo */
    CHECK(tr_note_state(A.tr, g_ids[0], NULL) != TR_NONE);
    CHECK(wait_for(running_with_lines, 60000));
    int pct = 0;
    tr_note_state(A.tr, g_ids[0], &pct);
    printf("note 1: %u line(s) showing at %d%% when cancelled\n", (unsigned)s->n_live, pct);
    CHECK(pct > 10 && pct < 100);
    key(SDLK_T, 0);                                   /* gone from the screen at once */
    CHECK(tr_note_state(A.tr, g_ids[0], NULL) == TR_NONE && !tr_busy(A.tr, NULL, NULL, NULL));
    CHECK(s->live_id == 0 && s->n_segs == 1);
    for (Uint64 end = SDL_GetTicks() + 3000; SDL_GetTicks() < end;)
        app_step(&A, 10);                             /* whisper ends its step; nothing is stored */
    lib_segment *segs;
    size_t nsegs;
    CHECK(lib_transcript_get(A.lib, g_ids[0], &segs, &nsegs) == TC_OK && nsegs == 1 && nsegs &&
          !strcmp(segs[0].text, "old words here"));
    lib_transcript_free(segs, nsegs);
    CHECK(s->n_segs == 1 && s->live_id == 0);

    /* Review: "Speech to text after saving" queues the saved notes */
    record_select(&A, tape_imports, 'A', 2.4);
    SDL_Event fe;
    SDL_zero(fe);
    fe.type = A.ev_file;
    fe.user.data1 = SDL_strdup(IMPORT_WAV);
    push(&fe);
    CHECK(wait_for(ready, 30000));
    CHECK(A.cur == TAB_REVIEW && review_note_count(&A) == 2);
    step();
    CHECK(A.set.tr_after_save == 1 && has_hit(VH_DD_SAVE));
    click(VH_DD_SAVE, 0);                         /* off and on again: it is a switch in the Save options panel */
    step();
    for (int k = 0; k < 2; k++) {
        const ui_menu_row *tg = NULL;
        for (int i = 0; i < A.ui.menu.nrows; i++)
            if (A.ui.menu.row[i].kind == UI_ROW_TOGGLE && A.ui.menu.row[i].ord == 1) tg = &A.ui.menu.row[i];
        CHECK(A.ui.menu.open && tg);
        if (!tg) break;
        float cx = tg->x + tg->w / 2, cy = tg->y + tg->h / 2;
        SDL_Event e;
        SDL_zero(e);
        e.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
        e.button.button = SDL_BUTTON_LEFT;
        e.button.down = true;
        e.button.clicks = 1;
        e.button.x = cx;
        e.button.y = cy;
        push(&e);
        e.type = SDL_EVENT_MOUSE_BUTTON_UP;
        e.button.down = false;
        push(&e);
        step();
        CHECK(A.set.tr_after_save == k);             /* off, then on again */
    }
    key(SDLK_ESCAPE, 0);
    CHECK(!A.ui.menu.open && A.set.tr_after_save == 1);
    key(SDLK_W, 0);
    CHECK(wait_for(in_library, 30000));
    lib_note *notes;
    size_t nn;
    CHECK(lib_notes_of_tape(A.lib, tape_imports, &notes, &nn) == TC_OK && nn == 2);
    for (size_t i = 0; i < nn; i++) CHECK(tr_note_state(A.tr, notes[i].id, NULL) != TR_NONE ||
                                          note_has_transcript(notes[i].id));
    CHECK(wait_for(idle, 60000));
    step();
    for (size_t i = 0; i < nn; i++) {
        CHECK(note_has_transcript(notes[i].id) && transcript_has(notes[i].id, "your country"));
        if (notes[i].cleaned_path) printf("saved note %d was transcribed from %s\n", (int)i + 1, notes[i].cleaned_path);
        /* the words whisper was unsure of are kept with each line: whole words inside its text; the word
         * count follows the text */
        lib_segment *sg;
        size_t ns;
        int64_t words = 0;
        int unsure = 0;
        CHECK(lib_transcript_get(A.lib, notes[i].id, &sg, &ns) == TC_OK);
        for (size_t k = 0; k < ns; k++) {
            words += lib_count_words(sg[k].text);
            int tl = (int)strlen(sg[k].text);
            for (const char *p = sg[k].unsure; p && *p;) {
                char *e;
                long a0 = strtol(p, &e, 10), len = *e == ':' ? strtol(e + 1, &e, 10) : -1;
                CHECK(a0 >= 0 && len > 0 && a0 + len <= tl);
                CHECK(a0 + len > tl || a0 + len == tl || (unsigned char)sg[k].text[a0 + len] <= ' ');
                CHECK(a0 == 0 || (unsigned char)sg[k].text[a0 - 1] <= ' ');
                unsure++;
                if (*e != ',') break;
                p = e + 1;
            }
        }
        lib_transcript_free(sg, ns);
        lib_note got;
        CHECK(lib_note_get(A.lib, notes[i].id, &got) == TC_OK && got.words == words && words > 0);
        lib_note_clear(&got);
        printf("saved note %d: %lld words, %d unsure\n", (int)i + 1, (long long)words, unsure);
    }
    lib_notes_free(notes, nn);

    app_shutdown(&A);
    settings st;
    CHECK(settings_load(&st, SETTINGS) == 0 && st.tr_after_save == 1);
    rm_tree(ROOT);
    remove(SETTINGS);
    remove(IMPORT_WAV);
    testdir_leave();
    TEST_DONE();
}
