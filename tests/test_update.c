/* Update (update.h), never online: versions; GitHub's answer read (and broken ones refused); then real
 * packages of this system's kind (tar.gz, ZIP, dmg, made with its own tools) taken from file://
 * addresses and put in place of a copy in a folder of the test's own, whose program is running
 * meanwhile: the new files in, the user's kept, nothing left behind. A damaged download, a program that
 * does not start, a file that cannot be replaced (all put back), no answer, and Cancel change nothing.
 * Last the Update key in Preferences, and Restart starting the new program with the same arguments.
 *
 * The programs in the packages are this test itself: --version ends well, --sleep waits, --library
 * says what it was started with. */
#include <stdlib.h>
#include <string.h>

#include <SDL3/SDL.h>

#include "app.h"
#include "prefs.h"
#include "sha256.h"
#include "tcfile.h"
#include "testdir.h"
#include "testutil.h"
#include "update.h"
#ifndef _WIN32
#include <sys/stat.h>
#endif

#define NEW "9.0.1"
#if defined(_WIN32)
#define SELF "test_update.exe"
#define PROG "tapes.exe"
#define DATA "models/README.txt"
#elif defined(__APPLE__)
#define SELF "test_update"
#define PROG "Tapes.app/Contents/MacOS/Tapes"
#define DATA "Tapes.app/Contents/Resources/data.bin"
#else
#define SELF "test_update"
#define PROG "bin/tapes"
#define DATA "share/tapes/data.bin"
#endif
#define PAPER "README.md"                       /* macOS: beside the app in the image, not installed */

static char cwd[1024], self_exe[1300];

/* ---- files ---- */

static void put(const char *path, const char *text) { CHECK(SDL_SaveFile(path, text, strlen(text))); }

static int is(const char *path, const char *text)
{
    size_t n;
    char *s = SDL_LoadFile(path, &n);
    int same = s && n == strlen(text) && !memcmp(s, text, n);
    SDL_free(s);
    return same;
}

static int there(const char *path) { return tc_path_kind(path) != TC_PATH_NONE; }

static void dirs_for(const char *path)
{
    char p[1300];
    snprintf(p, sizeof p, "%s", path);
    char *s = strrchr(p, '/');
    if (s) {
        *s = 0;
        CHECK(SDL_CreateDirectory(p));
    }
}

static void copy_exe(const char *to)
{
    dirs_for(to);
    CHECK(SDL_CopyFile(self_exe, to));
#ifndef _WIN32
    CHECK(chmod(to, 0755) == 0);
#endif
}

static int64_t size_of(const char *path)
{
    SDL_PathInfo i;
    return SDL_GetPathInfo(path, &i) ? (int64_t)i.size : -1;
}

static int run(const char *const *args)
{
    SDL_Process *p = SDL_CreateProcess(args, false);
    int code = -1;
    CHECK(p != NULL);
    if (!p) return -1;
    SDL_WaitProcess(p, true, &code);
    SDL_DestroyProcess(p);
    return code;
}

/* ---- a release: web/<name>/latest.json and web/<name>/v9.0.1/<package> ---- */

static void make_release(const char *name, int starts, int good_sum)
{
    char dir[300], tree[600], p[900], pkg[900], hex[65];
    snprintf(dir, sizeof dir, "web/%s", name);
    snprintf(pkg, sizeof pkg, "%s/v" NEW, dir);
    CHECK(SDL_CreateDirectory(pkg));
    snprintf(pkg, sizeof pkg, "%s/v" NEW "/tapes-" NEW "-%s", dir, update_tail());
    snprintf(tree, sizeof tree, "%s/tree/tapes-" NEW, dir);
    snprintf(p, sizeof p, "%s/" PROG, tree);
    if (starts) copy_exe(p);
    else {
        dirs_for(p);
        put(p, "not a program\n");
#ifndef _WIN32
        CHECK(chmod(p, 0755) == 0);
#endif
    }
    snprintf(p, sizeof p, "%s/" DATA, tree);
    dirs_for(p);
    put(p, "new data");
    snprintf(p, sizeof p, "%s/" PAPER, tree);
    put(p, "new paper");
#if defined(__APPLE__)
    snprintf(p, sizeof p, "%s/Tapes.app/Contents/Info.plist", tree);
    put(p, "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<plist version=\"1.0\"><dict>"
           "<key>CFBundleExecutable</key><string>Tapes</string>"
           "<key>CFBundleIdentifier</key><string>test.tapes.update</string>"
           "<key>CFBundlePackageType</key><string>APPL</string></dict></plist>\n");
    const char *args[] = { "/usr/bin/hdiutil", "create", "-quiet", "-ov", "-format", "UDZO", "-volname", "Tapes test",
                           "-srcfolder", tree, pkg, NULL };
#elif defined(_WIN32)
    char tar[400], in[600];
    const char *sys = SDL_getenv_unsafe("SystemRoot");
    snprintf(tar, sizeof tar, "%s\\System32\\tar.exe", sys ? sys : "C:\\Windows");
    snprintf(in, sizeof in, "%s/tree", dir);
    const char *args[] = { tar, "-a", "-cf", pkg, "-C", in, "tapes-" NEW, NULL };
#else
    char in[600];
    snprintf(p, sizeof p, "%s/NEW.txt", tree);
    put(p, "a paper that was not there before");
    snprintf(in, sizeof in, "%s/tree", dir);
    const char *args[] = { "tar", "-czf", pkg, "-C", in, "tapes-" NEW, NULL };
#endif
    int rc = -1;
    for (int i = 0; i < 5 && (rc = run(args)) != 0; i++) SDL_Delay(1000);   /* hdiutil: "Resource busy" now and then */
    CHECK(rc == 0);
    size_t n = 0;
    void *b = SDL_LoadFile(pkg, &n);
    CHECK(b && n > 0);
    sha256_of(b, n, hex);
    SDL_free(b);
    if (!good_sum) hex[5] = hex[5] == '0' ? '1' : '0';
    char json[2000];
    snprintf(json, sizeof json,
             "{\n \"url\": \"https:\\/\\/x\", \"id\": 12, \"draft\": false, \"author\": {\"login\": \"x\", \"list\": [1, {}, []]},\n"
             " \"tag_name\": \"v" NEW "\",\n \"assets\": [{\"name\": \"other.txt\", \"size\": 3}, {},\n"
             "  {\"uploader\": {\"name\": \"no\"}, \"name\": \"tapes-" NEW "-%s\", \"digest\": \"sha256:%s\", \"size\": %lld}],\n"
             " \"body\": \"says \\\"tag_name\\\": \\\"v1.0.0\\\" \\u2014 {[\"\n}\n", update_tail(), hex, (long long)n);
    snprintf(p, sizeof p, "%s/latest.json", dir);
    put(p, json);
}

/* A copy as it was unpacked before, in inst: its program is this test, so it can run. */
static void make_copy(void)
{
    copy_exe("inst/" PROG);
    dirs_for("inst/" DATA);
    put("inst/" DATA, "old data");
    put("inst/" PAPER, "old paper");
    dirs_for("inst/models/mine.bin");
    put("inst/models/mine.bin", "the user's own");
}

static void remove_copy(void)
{
    SDL_EnumerateDirectory("inst", testdir_rm, NULL);
    SDL_RemovePath("inst");
}

static updater *updater_for(const char *mine, const char *release)
{
    char root[1200], api[1300], files[1300];
    updater *u = updater_create(mine, 0);
    CHECK(u != NULL);
    CHECK(updater_cannot(u) != NULL);                   /* a build tree is not updated */
    snprintf(root, sizeof root, "%sinst", cwd);
    snprintf(api, sizeof api, "file://%s%sweb/%s/latest.json", cwd[0] == '/' ? "" : "/", cwd, release);
    snprintf(files, sizeof files, "file://%s%sweb/%s", cwd[0] == '/' ? "" : "/", cwd, release);
    updater_test(u, root, api, files);
    CHECK(!updater_cannot(u));
    return u;
}

static update_status wait_for(updater *u)
{
    update_status st;
    Uint64 end = SDL_GetTicks() + 120000;
    for (;;) {
        updater_get(u, &st);
        if ((st.state != UP_LOOKING && st.state != UP_DOWNLOADING && st.state != UP_INSTALLING) || SDL_GetTicks() > end) break;
        SDL_Delay(10);
    }
    return st;
}

static int old_copy(void)
{
    return is("inst/" DATA, "old data") && is("inst/" PAPER, "old paper") && size_of("inst/" PROG) == size_of(self_exe) &&
           is("inst/models/mine.bin", "the user's own");
}

/* ---- the tests ---- */

static void test_versions(void)
{
    CHECK(update_version_cmp("1.2.4", "1.2.4") == 0);
    CHECK(update_version_cmp("1.2.10", "1.2.9") == 1 && update_version_cmp("1.2.9", "1.2.10") == -1);
    CHECK(update_version_cmp("2.0.0", "1.99.99") == 1 && update_version_cmp("1.3.0", "1.2.9") == 1);
    CHECK(update_version_cmp("1.2", "1.2.3") == 0 && update_version_cmp("1.2.3-beta", "1.2.2") == 0 &&
          update_version_cmp("", "1.2.2") == 0 && update_version_cmp("9999999999.0.0", "1.2.2") == 0);
}

#define SUM "0123456789abcdef0123456789ABCDEF0123456789abcdef0123456789abcdef"
static void test_answer(void)
{
    update_release r;
    static const char *const good = "{\"tag_name\":\"v1.2.5\",\"assets\":[{\"name\":\"tapes-1.2.5-T.zip\",\"size\":77,"
                                    "\"digest\":\"sha256:" SUM "\"}]}";
    CHECK(update_parse(good, "T.zip", &r) == 0 && !strcmp(r.version, "1.2.5") && r.size == 77 &&
          !strcmp(r.file, "tapes-1.2.5-T.zip") && !strncmp(r.sha256 + 16, "0123456789abcdef", 16));
    CHECK(update_parse(good, "Other.zip", &r) == -2 && !strcmp(r.version, "1.2.5"));
    /* cut off anywhere: never taken */
    char cut[400];
    for (size_t n = 0; n < strlen(good); n++) {
        snprintf(cut, sizeof cut, "%.*s", (int)n, good);
        CHECK(update_parse(cut, "T.zip", &r) == -1);
    }
    CHECK(update_parse("{\"message\":\"API rate limit exceeded\"}", "T.zip", &r) == -1);
    CHECK(update_parse("<html>", "T.zip", &r) == -1 && update_parse("[]", "T.zip", &r) == -1);
    CHECK(update_parse("{\"tag_name\":\"v1.2.5\"}", "T.zip", &r) == -2);
    CHECK(update_parse("{\"tag_name\":\"v../../x\",\"assets\":[]}", "T.zip", &r) == -1);
    CHECK(update_parse("{\"tag_name\":\"v1.2.5-beta.1\",\"assets\":[]}", "T.zip", &r) == -1);
    /* a package of another name or without a checksum */
    CHECK(update_parse("{\"tag_name\":\"v1.2.5\",\"assets\":[{\"name\":\"../tapes-1.2.5-T.zip\",\"size\":7,\"digest\":\"sha256:"
                       SUM "\"}]}", "T.zip", &r) == -2);
    CHECK(update_parse("{\"tag_name\":\"v1.2.5\",\"assets\":[{\"name\":\"tapes-1.2.5-T.zip\",\"size\":7,\"digest\":null}]}",
                       "T.zip", &r) == -3);
    CHECK(update_parse("{\"tag_name\":\"v1.2.5\",\"assets\":[{\"name\":\"tapes-1.2.5-T.zip\",\"size\":7,\"digest\":\"sha256:zz\"}]}",
                       "T.zip", &r) == -3);
}

static void test_update(void)
{
    /* the newest already: nothing is touched */
    make_copy();
    updater *u = updater_for(NEW, "good");
    CHECK(updater_start(u) == 0 && updater_start(u) == -1);
    update_status st = wait_for(u);
    CHECK(st.state == UP_CURRENT && old_copy() && !there("inst/.tapes-update"));
    updater_destroy(u);
    u = updater_for("10.0.0", "good");                  /* newer than the release: never back */
    CHECK(updater_start(u) == 0 && wait_for(u).state == UP_CURRENT && old_copy());
    updater_destroy(u);

    /* a newer one, while the old program runs */
    const char *args[] = { "inst/" PROG, "--sleep", NULL };
    char abs[1400];
    snprintf(abs, sizeof abs, "%s%s", cwd, args[0]);
    args[0] = abs;
    SDL_Process *old = SDL_CreateProcess(args, false);
    CHECK(old != NULL);
    u = updater_for("1.2.4", "good");
    CHECK(updater_start(u) == 0);
    st = wait_for(u);
    if (st.state != UP_DONE) printf("FAIL the update: state %d, %s\n", st.state, st.msg);
    CHECK(st.state == UP_DONE && !strcmp(st.version, NEW));
    CHECK(is("inst/" DATA, "new data") && is("inst/models/mine.bin", "the user's own"));
#ifdef __APPLE__
    CHECK(is("inst/" PAPER, "old paper"));              /* only the app itself */
#else
    CHECK(is("inst/" PAPER, "new paper"));
#endif
    CHECK(!there("inst/NEW.txt"));                      /* Linux: ~/.local may be the folder */
    CHECK(updater_start(u) == -1);                      /* done: a restart is next */
    const char *ver[] = { abs, "--version", NULL };
    CHECK(run(ver) == 0);                               /* the new program, in place, starts */
    if (old) {
        CHECK(!SDL_WaitProcess(old, false, NULL));      /* the old one was not disturbed */
        SDL_KillProcess(old, true);
        SDL_WaitProcess(old, true, NULL);
        SDL_DestroyProcess(old);
    }
    updater_destroy(u);
    u = updater_for(NEW, "good");                       /* the next start: what was still held goes */
    for (int i = 0; i < 50 && there("inst/.tapes-update"); i++) {
        SDL_Delay(100);
        updater_destroy(u);
        u = updater_for(NEW, "good");
    }
    CHECK(!there("inst/.tapes-update"));
    updater_destroy(u);
    remove_copy();
}

static void fails(const char *release, const char *says)
{
    updater *u = updater_for("1.2.4", release);
    CHECK(updater_start(u) == 0);
    update_status st = wait_for(u);
    if (st.state != UP_FAILED || !strstr(st.msg, says)) printf("FAIL %s: state %d, \"%s\"\n", release, st.state, st.msg);
    CHECK(st.state == UP_FAILED && strstr(st.msg, says));
    if (!old_copy() || there("inst/.tapes-update")) printf("FAIL %s (%s): changed %d, left behind %d\n", release, says,
                                                           !old_copy(), there("inst/.tapes-update"));
    CHECK(old_copy() && !there("inst/.tapes-update"));
    updater_destroy(u);
}

static void test_failures(void)
{
    make_copy();
    fails("damaged", "damaged");
    fails("broken", "does not start");
    fails("nowhere", "GitHub");
#if defined(_WIN32)
    FILE *f = fopen("inst/" PAPER, "rb");               /* held open: it cannot be moved */
    fails("good", "did not let Tapes replace itself");
    if (f) fclose(f);
#elif !defined(__APPLE__)
    CHECK(chmod("inst/share/tapes", 0555) == 0);
    fails("good", "did not let Tapes replace itself");
    CHECK(chmod("inst/share/tapes", 0755) == 0);
    CHECK(chmod("inst", 0555) == 0);
    fails("good", "may not write into its own folder");
    CHECK(chmod("inst", 0755) == 0);
#endif
#ifndef _WIN32
    /* Cancel: at once, and nothing stays */
    put("slow", "#!/bin/sh\nexec sleep 30\n");
    CHECK(chmod("slow", 0755) == 0);
    char slow[1100];
    snprintf(slow, sizeof slow, "%sslow", cwd);
    SDL_setenv_unsafe("TAPES_CURL", slow, 1);
    updater *u = updater_for("1.2.4", "good");
    CHECK(!updater_cancel(u) && updater_start(u) == 0);
    SDL_Delay(200);
    Uint64 t = SDL_GetTicks();
    CHECK(updater_cancel(u) && SDL_GetTicks() - t < 3000);
    CHECK(wait_for(u).state == UP_IDLE && old_copy() && !there("inst/.tapes-update"));
    CHECK(updater_start(u) == 0);                       /* the app ends meanwhile */
    SDL_Delay(100);
    t = SDL_GetTicks();
    updater_destroy(u);
    CHECK(SDL_GetTicks() - t < 3000 && old_copy() && !there("inst/.tapes-update"));
    SDL_unsetenv_unsafe("TAPES_CURL");
#endif
    remove_copy();
}

static app A;

static void press_update(void)
{
    app_draw(&A);
    const ui_hitbox *h = NULL;
    for (int i = 0; i < A.ui.n_hits; i++)
        if (A.ui.hits[i].id == HIT_PREF_ACT && A.ui.hits[i].arg == PA_UPDATE) h = &A.ui.hits[i];
    CHECK(h != NULL);
    if (!h) return;
    SDL_Event e;
    SDL_zero(e);
    e.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
    e.button.button = SDL_BUTTON_LEFT;
    e.button.clicks = 1;
    e.button.down = true;
    e.button.x = h->x + h->w / 2;
    e.button.y = h->y + h->h / 2;
    app_handle_event(&A, &e);
    e.type = SDL_EVENT_MOUSE_BUTTON_UP;
    e.button.down = false;
    app_handle_event(&A, &e);
}

static void test_app(void)
{
    char lib[1100], root[1200], api[1300], files[1300];
    make_copy();
    snprintf(lib, sizeof lib, "%slib", cwd);
    CHECK(SDL_CreateDirectory(lib));
    app_options o;
    memset(&o, 0, sizeof o);
    o.library = lib;
    o.settings_path = "settings.txt";
    o.headless = 1;
    o.virtual_input = 1;
    o.width = 1100;
    o.height = 700;
    o.style = o.size = -1;
    if (app_init(&A, &o) != 0) {
        CHECK(!"the app starts");
        return;
    }
    snprintf(root, sizeof root, "%sinst", cwd);
    snprintf(api, sizeof api, "file://%s%sweb/good/latest.json", cwd[0] == '/' ? "" : "/", cwd);
    snprintf(files, sizeof files, "file://%s%sweb/good", cwd[0] == '/' ? "" : "/", cwd);
    updater_test(A.up, root, api, files);
    prefs_open_at(&A, PS_ABOUT);
    press_update();
    update_status st;
    for (Uint64 end = SDL_GetTicks() + 120000; SDL_GetTicks() < end;) {
        app_step(&A, 20);
        updater_get(A.up, &st);
        if (st.state == UP_DONE || st.state == UP_FAILED) break;
    }
    app_draw(&A);
    CHECK(st.state == UP_DONE && is("inst/" DATA, "new data"));
    CHECK(strstr(A.notified, "Tapes " NEW " is installed") && !A.quit);
    press_update();                                     /* Restart Tapes */
    CHECK(A.quit && A.restart);
    app_shutdown(&A);
    char want[1300], said[1300];
    snprintf(said, sizeof said, "%s/started", lib);
    snprintf(want, sizeof want, "--library %s --settings settings.txt", lib);
    for (int i = 0; i < 300 && size_of(said) <= 0; i++) SDL_Delay(100);
    SDL_Delay(100);
    CHECK(is(said, want));
    SDL_Delay(300);                                     /* it has ended: its file can go */
    remove_copy();
}

int main(int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "--version")) return 0;
    if (argc > 1 && !strcmp(argv[1], "--sleep")) {
        SDL_Delay(60000);
        return 0;
    }
    if (argc > 2 && !strcmp(argv[1], "--library")) {
        char p[1300], s[2600] = "";
        snprintf(p, sizeof p, "%s/started", argv[2]);
        for (int i = 1; i < argc; i++) snprintf(s + strlen(s), sizeof s - strlen(s), "%s%s", i > 1 ? " " : "", argv[i]);
        return SDL_SaveFile(p, s, strlen(s)) ? 0 : 1;
    }
    test_versions();
    test_answer();
    if (!update_tail()) {
        puts("no packages are made for this system: the rest is skipped");
        TEST_DONE();
    }
    if (testdir_enter("test_update") != 0) return 1;
    char dir[1024], *c = SDL_GetCurrentDirectory();
    CHECK(c && tc_exe_dir(dir, sizeof dir));
    snprintf(cwd, sizeof cwd, "%s", c ? c : "");        /* with a separator at the end */
    SDL_free(c);
    for (char *s = cwd; *s; s++)
        if (*s == '\\') *s = '/';
    snprintf(self_exe, sizeof self_exe, "%s" SELF, dir);
    make_release("good", 1, 1);
    make_release("damaged", 0, 0);
    make_release("broken", 0, 1);
    test_update();
    test_failures();
    test_app();
    testdir_leave();
    TEST_DONE();
}
