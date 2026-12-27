/* The Library's proposed titles and Export as one document, driven headless (dummy video and
 * audio) with synthetic SDL events: an untitled note with text shows the title its text proposes,
 * greyed, and keeps its own until Use (or P, or a tape's menu) takes it; a tape's menu, the picked
 * notes and Shift X write one document (Markdown, RTF, TXT) named by the export's pattern into the
 * export folder; the note's sound files take the proposed title when Preferences says so. */
#include <stdlib.h>
#include <string.h>

#include <SDL3/SDL.h>

#include "app.h"
#include "common.h"
#include "library_screen.h"
#include "testdir.h"
#include "testutil.h"
#include "textout.h"
#include "wav.h"

#define ROOT "test_doc_ui_tmp"
#define SETTINGS ROOT "/settings.txt"
#define WAIT_MS 60000
#define RATE 8000
#define DAY 1766577600                  /* 2025-12-24, noon UTC: the same day in any zone */

/* Э-э, ну, завтра нужно купить хлеб. И молоко. */
#define BREAD_TEXT "\xD0\xAD-\xD1\x8D, \xD0\xBD\xD1\x83, \xD0\xB7\xD0\xB0\xD0\xB2\xD1\x82\xD1\x80\xD0\xB0 " \
                   "\xD0\xBD\xD1\x83\xD0\xB6\xD0\xBD\xD0\xBE \xD0\xBA\xD1\x83\xD0\xBF\xD0\xB8\xD1\x82\xD1\x8C " \
                   "\xD1\x85\xD0\xBB\xD0\xB5\xD0\xB1."
#define MILK_TEXT "\xD0\x98 \xD0\xBC\xD0\xBE\xD0\xBB\xD0\xBE\xD0\xBA\xD0\xBE."
/* Завтра нужно купить хлеб: what it proposes */
#define BREAD "\xD0\x97\xD0\xB0\xD0\xB2\xD1\x82\xD1\x80\xD0\xB0 \xD0\xBD\xD1\x83\xD0\xB6\xD0\xBD\xD0\xBE " \
              "\xD0\xBA\xD1\x83\xD0\xBF\xD0\xB8\xD1\x82\xD1\x8C \xD1\x85\xD0\xBB\xD0\xB5\xD0\xB1"
/* the same in RTF */
#define BREAD_RTF "\\u1047?\\u1072?\\u1074?\\u1090?\\u1088?\\u1072? \\u1085?\\u1091?\\u1078?\\u1085?\\u1086? " \
                  "\\u1082?\\u1091?\\u1087?\\u1080?\\u1090?\\u1100? \\u1093?\\u1083?\\u1077?\\u1073?"
#define FENCE "The fence needs paint before winter comes again\xE2\x80\xA6"
#define MD "\xC2\xB7"

static app A;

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

static const ui_hitbox *hit(int id, int arg)
{
    for (int i = A.ui.n_hits - 1; i >= 0; i--)
        if (A.ui.hits[i].id == id && A.ui.hits[i].arg == arg) return &A.ui.hits[i];
    return NULL;
}

static void click_at(float x, float y, int button)
{
    SDL_Event e;
    SDL_zero(e);
    e.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
    e.button.button = (Uint8)button;
    e.button.down = true;
    e.button.clicks = 1;
    e.button.x = x;
    e.button.y = y;
    push(&e);
    e.type = SDL_EVENT_MOUSE_BUTTON_UP;
    e.button.down = false;
    push(&e);
}

/* Clicks (or right-clicks) the centre of the hit box (id, arg) drawn in the last frame. */
static int click_button(int id, int arg, int button)
{
    step();
    const ui_hitbox *h = hit(id, arg);
    if (!h) {
        printf("no hit box %d/%d on screen\n", id, arg);
        g_failures++;
        return 0;
    }
    click_at((h->x + h->w / 2) * A.scale, (h->y + h->h / 2) * A.scale, button);
    return 1;
}

static int click(int id, int arg) { return click_button(id, arg, SDL_BUTTON_LEFT); }

/* Chooses row i of the open menu. */
static void pick(int i)
{
    const ui_menu *m = &A.ui.menu;
    click_at((m->x + m->w / 2) * A.scale, (m->y + 4 + (float)(i - m->top) * 24 + 12) * A.scale, SDL_BUTTON_LEFT);
}

/* Whether the frame just drawn has this text. */
static int drawn(const char *s)
{
    step();
    int ok = A.ui.trace && strstr(A.ui.trace, s) != NULL;
    if (!ok) printf("not drawn: \"%s\"\n", s);
    return ok;
}

static int export_done(void) { return !L()->exporting; }

static int wait_for(int (*cond)(void), int ms)
{
    Uint64 end = SDL_GetTicks() + (Uint64)ms;
    while (SDL_GetTicks() < end) {
        if (cond()) return 1;
        app_step(&A, 10);
    }
    return cond();
}

static char *read_file(const char *path)
{
    size_t n = 0;
    return SDL_LoadFile(path, &n);
}

static int exists(const char *path) { return SDL_GetPathInfo(path, NULL); }

/* The note's title as stored. */
static int stored_title(int64_t id, const char *want)
{
    lib_note n;
    if (lib_note_get(A.lib, id, &n) != TC_OK) return 0;
    int ok = !strcmp(n.title, want);
    if (!ok) printf("title \"%s\", not \"%s\"\n", n.title, want);
    lib_note_clear(&n);
    return ok;
}

/* Tape "Alpha", side A: an untitled note with Russian text, "Garden plans" with marks in its text
 * and two tags, an untitled note without text. Tape "Beta": an untitled note with English text, and
 * one with text whose title was typed by hand ("Untitled demo": its own, no proposal). */
static void make_library(int64_t *ids)
{
    lib *l;
    CHECK(lib_open(ROOT, &l) == TC_OK);
    int64_t ta, tb;
    CHECK(lib_tape_create(l, "Alpha", "MC-60", &ta) == TC_OK);
    CHECK(lib_tape_create(l, "Beta", "MC-60", &tb) == TC_OK);
    float *x = calloc((size_t)(24 * RATE), sizeof *x);
    for (int i = 0; x && i < 24 * RATE; i++) x[i] = (i / 20) % 2 ? 0.2f : -0.2f;
    CHECK(x && wav_write(ROOT "/audio/a.wav", x, 24 * RATE, RATE) == TC_OK);
    CHECK(x && wav_write(ROOT "/audio/b.wav", x, 8 * RATE, RATE) == TC_OK);
    free(x);
    lib_side_new sa = { ta, 'A', 2.4, RATE, 24 * RATE, "audio/a.wav", DAY, { 0 } };
    clean_settings_default(&sa.clean);
    lib_note_new an[3] = {
        { "Untitled note 1", 0, 8 * RATE, NULL, "", "" },
        { "Garden plans", 8 * RATE, 16 * RATE, NULL, "spring 1996", "" },
        { "Untitled note 3", 16 * RATE, 24 * RATE, NULL, "", "" },
    };
    CHECK(lib_side_add(l, &sa, an, 3, NULL, ids) == TC_OK);
    lib_segment s1[2] = { { 0, 3000, BREAD_TEXT, NULL }, { 65000, 66000, MILK_TEXT, NULL } };
    CHECK(lib_transcript_replace(l, ids[0], s1, 2) == TC_OK);
    lib_segment s2[1] = { { 1500, 4000, "Roses {red} and \\ *tulips* #1", NULL } };
    CHECK(lib_transcript_replace(l, ids[1], s2, 1) == TC_OK);
    CHECK(lib_note_set_tags(l, ids[1], "garden, home") == TC_OK);
    lib_side_new sb = { tb, 'A', 2.4, RATE, 8 * RATE, "audio/b.wav", DAY, { 0 } };
    clean_settings_default(&sb.clean);
    lib_note_new bn[2] = { { "Untitled note 1", 0, 4 * RATE, NULL, "", "" }, { "Untitled demo", 4 * RATE, 8 * RATE, NULL, "", "" } };
    CHECK(lib_side_add(l, &sb, bn, 2, NULL, &ids[3]) == TC_OK);
    lib_segment s3[1] = { { 0, 3000, "um, the fence needs paint before winter comes again this year", NULL } };
    CHECK(lib_transcript_replace(l, ids[3], s3, 1) == TC_OK);
    lib_segment s4[1] = { { 0, 3000, "Words that would make a title", NULL } };
    CHECK(lib_transcript_replace(l, ids[4], s4, 1) == TC_OK);
    lib_close(l);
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

int main(void)
{
    if (testdir_enter("test_doc_ui") != 0) return 1;
    SDL_EnumerateDirectory(ROOT, rm_entry, NULL);
    SDL_RemovePath(ROOT);
    CHECK(SDL_CreateDirectory(ROOT "/audio"));
    int64_t ids[5] = { 0 };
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
    if (app_init(&A, &o) != 0) {
        puts("app_init failed");
        app_shutdown(&A);
        return 1;
    }
    libscreen *s = L();
    const ui_menu *m = &A.ui.menu;
    A.ui.trace_on = 1;
    step();
    CHECK(s->view == LV_TAPE && s->n_notes == 3 && s->view_tape == s->tapes[0].id);
    /* the defaults: a plain text document, the titles as kept */
    CHECK(A.set.export_doc == TEXTOUT_DOC_TXT && !A.set.export_proposed);

    /* proposed: shown in the list and the Inspector, greyed, with Use; not the title */
    CHECK(drawn(BREAD) && drawn("proposed from its text"));
    CHECK(s->cur == 0 && hit(LH_PROPOSE, 0) != NULL);
    CHECK(stored_title(ids[0], "Untitled note 1") && !strcmp(s->notes[0].title, "Untitled note 1"));
    /* a note with a title of its own, or without text, has none */
    key(SDLK_DOWN, 0);
    CHECK(s->cur == 1 && (step(), hit(LH_PROPOSE, 0) == NULL));
    key(SDLK_DOWN, 0);
    CHECK(s->cur == 2 && (step(), hit(LH_PROPOSE, 0) == NULL));
    key(SDLK_P, 0);
    CHECK(strstr(s->status, "no text") && stored_title(ids[2], "Untitled note 3"));
    /* the note's menu has Use proposed title only where there is one */
    CHECK(click_button(LH_ROW, 2, SDL_BUTTON_RIGHT) && m->open && m->id == MENU_LIB_NOTE && m->n == 9);
    key(SDLK_ESCAPE, 0);
    CHECK(click_button(LH_ROW, 0, SDL_BUTTON_RIGHT) && m->open && m->n == 10 &&
          !strcmp(m->item[2].name, "Use proposed title") && !strcmp(m->item[3].name, "Redo speech to text"));
    key(SDLK_ESCAPE, 0);

    /* the tape's menu: one document, Markdown, straight into the export folder, named by the
     * pattern without the number; the titles as kept */
    A.set.export_doc = TEXTOUT_DOC_MD;
    A.set.export_ask = 0;
    CHECK(app_set_export_dir(&A, ROOT "/docs") == 0);
    CHECK(click_button(LH_TAPE, 0, SDL_BUTTON_RIGHT) && m->open && m->id == MENU_LIB_TAPE && m->n == 5 &&
          !strcmp(m->item[1].name, "Export as one document") && !strcmp(m->item[1].info, "Markdown") &&
          !strcmp(m->item[2].name, "Use proposed titles") && !strcmp(m->item[2].info, "1"));
    pick(1);
    CHECK(wait_for(export_done, WAIT_MS));
    char *t = read_file(ROOT "/docs/Alpha.md");
    CHECK(t && !strcmp(t, "# Alpha\n\n"
                          "## Untitled note 1\n\n*Alpha, side A " MD " 2025-12-24 " MD " 00:08*\n\n"
                          "- `00:00` " BREAD_TEXT "\n- `01:05` " MILK_TEXT "\n\n"
                          "## Garden plans\n\n*Alpha, side A " MD " 2025-12-24 " MD " 00:08 " MD " recorded spring 1996*\n\n"
                          "Tags: garden, home\n\n"
                          "- `00:01` Roses {red} and \\\\ \\*tulips\\* \\#1\n\n"
                          "## Untitled note 3\n\n*Alpha, side A " MD " 2025-12-24 " MD " 00:08*\n\n*(no text)*\n"));
    SDL_free(t);
    CHECK(strstr(s->status, "exported 3 notes as one document") && strstr(s->status, "Alpha.md"));
    CHECK(!exists(ROOT "/docs/Alpha.md.part"));
    /* again: beside it, not over it */
    CHECK(click_button(LH_TAPE, 0, SDL_BUTTON_RIGHT) && m->open && m->id == MENU_LIB_TAPE);
    pick(1);
    CHECK(wait_for(export_done, WAIT_MS));
    t = read_file(ROOT "/docs/Alpha (2).md");
    char *t1 = read_file(ROOT "/docs/Alpha.md");
    CHECK(t && t1 && !strcmp(t, t1) && strstr(s->status, "Alpha (2).md"));
    SDL_free(t);
    SDL_free(t1);

    /* picked notes without a proposal: the menu's Use proposed titles is greyed and does nothing */
    click(LH_ROW, 1);
    key(SDLK_DOWN, SDL_KMOD_SHIFT);
    CHECK(s->n_picks == 2);
    CHECK(click_button(LH_ROW, 1, SDL_BUTTON_RIGHT) && m->open && m->id == MENU_LIB_NOTE &&
          !strcmp(m->item[3].name, "Use proposed titles " MD " 0") && m->item[3].dim && !m->item[2].dim);
    pick(3);
    CHECK(m->open && stored_title(ids[2], "Untitled note 3"));
    key(SDLK_ESCAPE, 0);
    key(SDLK_ESCAPE, 0);
    CHECK(!m->open && s->n_picks == 0);

    /* the picked notes, RTF, with the proposed titles (Preferences, Export, Proposed titles: On) */
    A.set.export_doc = TEXTOUT_DOC_RTF;
    A.set.export_proposed = 1;
    click(LH_ROW, 0);
    key(SDLK_DOWN, SDL_KMOD_SHIFT);
    CHECK(s->n_picks == 2);
    CHECK(drawn("Use proposed titles " MD " 1"));
    CHECK(click(LH_GROUP, GA_DOC));
    CHECK(wait_for(export_done, WAIT_MS));
    t = read_file(ROOT "/docs/Alpha, 2 notes.rtf");
    CHECK(t && !strncmp(t, "{\\rtf1\\ansi", 11));
    CHECK(t && strstr(t, "{\\pard\\plain\\f0\\sa240\\b\\fs36 Alpha, 2 notes\\par}\n"));
    CHECK(t && strstr(t, "\\b\\fs28 " BREAD_RTF "\\par}\n"));
    CHECK(t && strstr(t, "{\\cf1 [00:01]}\\tab Roses \\{red\\} and \\\\ *tulips* #1\\par}"));
    CHECK(t && !strstr(t, "Untitled note 3") && !strstr(t, "Untitled note 1"));
    SDL_free(t);
    /* still not the title: the export used it, the library did not take it */
    CHECK(stored_title(ids[0], "Untitled note 1"));

    /* the sound files take it too (x) */
    A.set.export_txt = 0;
    key(SDLK_ESCAPE, 0);
    CHECK(s->n_picks == 0);
    CHECK(app_set_export_dir(&A, ROOT "/notes") == 0);
    key(SDLK_X, 0);
    CHECK(wait_for(export_done, WAIT_MS));
    CHECK(exists(ROOT "/notes/01 - " BREAD ".wav") && exists(ROOT "/notes/02 - Garden plans.wav") &&
          exists(ROOT "/notes/03 - Untitled note 3.wav"));

    /* Shift X: the notes listed as one document, plain text */
    A.set.export_doc = TEXTOUT_DOC_TXT;
    key(SDLK_X, SDL_KMOD_SHIFT);
    CHECK(wait_for(export_done, WAIT_MS));
    t = read_file(ROOT "/notes/Alpha.txt");
    CHECK(t && !strncmp(t, "Alpha\n=====\n\n" BREAD "\n", strlen("Alpha\n=====\n\n" BREAD "\n")));
    CHECK(t && strstr(t, "[00:00] " BREAD_TEXT "\n[01:05] " MILK_TEXT "\n") && strstr(t, "\n(no text)\n"));
    SDL_free(t);

    /* SRT: one timeline by place on the side, whatever the list's order (by title: Garden plans first);
     * Garden plans' place (0:09.5) is before the first note's last line ends: it goes on after it */
    A.set.export_doc = TEXTOUT_DOC_SRT;
    CHECK(click(LH_HEAD, SORT_TITLE));
    CHECK(s->sort == SORT_TITLE && !strcmp(s->notes[0].title, "Garden plans"));
    key(SDLK_X, SDL_KMOD_SHIFT);
    CHECK(wait_for(export_done, WAIT_MS));
    t = read_file(ROOT "/notes/Alpha.srt");
    CHECK(t && !strcmp(t, "1\n00:00:00,000 --> 00:00:03,000\n" BREAD_TEXT "\n\n"
                          "2\n00:01:05,000 --> 00:01:06,000\n" MILK_TEXT "\n\n"
                          "3\n00:01:06,000 --> 00:01:08,500\nRoses {red} and \\ *tulips* #1\n\n"));
    SDL_free(t);
    CHECK(click(LH_HEAD, SORT_TITLE) && click(LH_HEAD, SORT_TITLE));
    CHECK(s->sort == SORT_NONE && !s->sort_desc && s->notes[0].id == ids[0]);

    /* Use takes it: the title now, stored; no longer greyed, Use gone */
    click(LH_ROW, 0);
    CHECK(s->cur == 0 && click(LH_PROPOSE, 0));
    CHECK(stored_title(ids[0], BREAD) && !strcmp(s->notes[0].title, BREAD));
    step();
    CHECK(hit(LH_PROPOSE, 0) == NULL && !strstr(s->status, "not saved"));
    /* and the tape's menu has no Use proposed titles any more */
    CHECK(click_button(LH_TAPE, 0, SDL_BUTTON_RIGHT) && m->open && m->n == 4);
    key(SDLK_ESCAPE, 0);

    /* a tape's menu takes all of its notes' proposed titles */
    CHECK(click_button(LH_TAPE, 1, SDL_BUTTON_RIGHT) && m->open && m->n == 5 &&
          !strcmp(m->item[2].name, "Use proposed titles") && !strcmp(m->item[2].info, "1"));
    pick(2);
    CHECK(stored_title(ids[3], FENCE) && strstr(s->status, "1 note took the title proposed"));
    /* a title typed by hand that starts with "Untitled" is its own: never a proposal, never taken */
    CHECK(stored_title(ids[4], "Untitled demo") && s->view_tape == s->tapes[1].id && s->n_notes == 2);
    click(LH_ROW, 1);
    step();
    CHECK(s->cur == 1 && hit(LH_PROPOSE, 0) == NULL && !strstr(A.ui.trace, "proposed from its text"));
    key(SDLK_P, 0);
    CHECK(strstr(s->status, "a title of its own") && stored_title(ids[4], "Untitled demo"));
    /* the Untitled filter still lists it */
    CHECK(click(LH_FILTER, FL_UNTITLED) && s->n_notes == 1 && s->notes[0].id == ids[4]);
    click(LH_FILTER, FL_ALL);

    app_shutdown(&A);

    /* the choices are kept */
    settings st;
    CHECK(settings_load(&st, SETTINGS) == 0 && st.export_doc == TEXTOUT_DOC_SRT && st.export_proposed == 1);
    SDL_EnumerateDirectory(ROOT, rm_entry, NULL);
    SDL_RemovePath(ROOT);
    testdir_leave();
    TEST_DONE();
}
