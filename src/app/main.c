/* tapes: the microcassette archive GUI. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>

#include "app.h"
#include "flashdlg.h"
#include "prefs.h"
#include "library_screen.h"
#include "record_screen.h"
#include "review_screen.h"
#include "textout.h"
#include "totape.h"
#include "dock_screen.h"

static int usage(void)
{
    fputs("usage: tapes [--version] [--library DIR] [--settings FILE] [--size WxH] [--style NAME] [--ui-size N]\n"
          "             [--tab library|record|review|dock] [--import FILE] [--model FILE.bin]\n"
          "             [--screenshot OUT.bmp [--scale F] [--select-tape N|all] [--select-note N]\n"
          "              [--pick-notes FIRST-LAST]\n"
          "              [--search TEXT] [--playing-at SECONDS] [--feed-demo SECONDS [--listen]]\n"
          "              [--feed-wav FILE.wav] [--feed-end] [--dock-demo idle|copy|rec] [--dock-counter N]\n"
          "             [--fake-dock] [--dock-port PATH] [--fake-inputs NAME;NAME...] [--fake-outputs NAME;NAME...]\n"
          "              [--totape-demo idle|copy] [--totape-file FILE]\n"
          "              [--cleaned] [--review-zoom TIMES[@SECONDS]] [--transcribing-demo PERCENT [--gpu-first-demo]]\n"
          "              [--menu NAME] [--help-overlay]\n"
          "              [--preferences [SECTION] [--reset-asking 0|1]] [--dialog-scroll PX] [--tip]\n"
          "              [--downloading-demo PERCENT] [--update-demo PERCENT] [--firmware-dialog [FILE]] [--flash-demo PERCENT]\n"
          "              [--doc-dialog [txt|md|rtf|srt]]]\n"
          "--size is the logical window size; a screenshot is size x scale x interface\n"
          "size pixels. --style (studio, light, deck, classic, l400) and --ui-size\n"
          "(0 normal, 1 bigger, 2 biggest) apply to this run only; without them the\n"
          "ones chosen in Preferences are used.\n"
          "--dock-port PATH tries that serial port for the dock as well as the ports that call\n"
          "themselves Tapes (the setting dock_port= does the same; on macOS it is the only way).\n"
          "--fake-dock plays the recorder dock on a pseudo-terminal (POSIX), so the Dock view works\n"
          "without hardware; with --screenshot, --dock-demo puts the dock in a state: idle (some\n"
          "switches ticked), copy (Copy whole tape recording), rec (REC asked once); --dock-counter says\n"
          "what the recorder's counter shows (0..999).\n"
          "--fake-inputs lists these recording devices instead of the system's (the first is the\n"
          "default); none is opened (\"Tapes Dock Mono\" plays the dock's sound). --fake-outputs does the\n"
          "same for the playback devices (Copy to tape plays to the dock's among them only on SDL's dummy\n"
          "audio driver). With --screenshot, --totape-demo shows Copy to tape on the Dock view: idle (what\n"
          "the Library has chosen, ready) or copy (writing, in the sound; nothing plays); --totape-file\n"
          "chooses a sound file for it.\n"
          "--import copies an audio file (WAV, FLAC, MP3, Opus, M4A) in as a side for the\n"
          "chosen tape and opens Review.\n"
          "--model is the whisper model (ggml-*.bin) for this run; without it the one\n"
          "chosen with Quality is used, else the best one in <library>/models or models/\n"
          "beside the program.\n"
          "--screenshot renders one frame headless and exits (works with\n"
          "SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy). It never opens a sound input;\n"
          "--feed-demo records that many seconds of synthetic speech on Record (the\n"
          "recording is deleted at exit; with --listen it only monitors); --feed-wav\n"
          "records a WAV file instead, at -6 dB (repeated for --feed-demo SECONDS, else\n"
          "once) and lets the live text keep up, printing its speed; --feed-end adds\n"
          "the silence that ends a side; --cleaned shows Review with Cleaned on;\n"
          "--review-zoom zooms Review's waveform in that many times (as far as it goes), around\n"
          "the line put at SECONDS into the side;\n"
          "--transcribing-demo shows the selected note as being\n"
          "turned into text (no model runs), with --gpu-first-demo as a model's first run on a graphics\n"
          "card, before it shows progress; --menu opens a drop-down of the view\n"
          "(language, quality, output, input, channel; save or format: Review's Save\n"
          "options panel; tape, note, move:\n"
          "Library's right-click menus);\n"
          "--help-overlay and --preferences\n"
          "open those (--preferences SECTION: general, audio, clean, speech, export, dock, library,\n"
          "display, safety, keyboard or about; --reset-asking: a Reset key of Preferences clicked once, 0 split\n"
          "and clean, 1 all settings); --tip shows the tooltip of the play key;\n"
          "--downloading-demo shows ggml-small-q5_1.bin as being downloaded at PERCENT (nothing\n"
          "is downloaded, nothing runs); --update-demo shows an update of Tapes at PERCENT (0 none yet, 100\n"
          "installed; nothing runs) on Preferences, About; --firmware-dialog opens Firmware update (with FILE chosen),\n"
          "--flash-demo shows it writing the dock's firmware at PERCENT (no port is opened);\n"
          "--doc-dialog opens Export as one document for the notes listed (or picked), in that format\n"
          "(for this run; without it the one chosen last).\n", stderr);
    return 2;
}

int main(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "--version")) {      /* an update tries the new program with it (update.h) */
        puts("Tapes " TAPES_VERSION);
        return 0;
    }
    app_options o;
    memset(&o, 0, sizeof o);
    o.save_settings = 1;
    o.style = -1;
    o.size = -1;
    const char *shot = NULL, *search = NULL, *menu = NULL;
    int tape = -1, note = 0, pick0 = 0, pick1 = 0;
    double playing_at = -1, feed = 0, rv_line = -1;
    double rv_zoom = 0;
    const char *import = NULL, *feed_wav = NULL, *dock_demo = NULL, *totape_demo_name = NULL, *totape_file = NULL;
    int feed_end = 0, dock_counter = -1;
    float dlg_scroll = 0;
    int up_demo = -1, dl_demo = -1, fw_dialog = 0, flash_demo = -1, doc_dialog = 0, doc_format = -1;
    const char *fw_file = NULL;
    int gpu_first = 0;
    int tab = -1, cleaned = 0, listen = 0, tr_demo = -1, help = 0, prefs = 0, tip = 0, asking = -1, pref_sec = -1;
    for (int i = 1; i < argc; i++) {
        const char *k = argv[i], *v = i + 1 < argc ? argv[i + 1] : NULL;
        if (!strcmp(k, "--library") && v) { o.library = v; i++; }
        else if (!strcmp(k, "--settings") && v) { o.settings_path = v; i++; }
        else if (!strcmp(k, "--size") && v) {
            if (sscanf(v, "%dx%d", &o.width, &o.height) != 2 || o.width < 200 || o.height < 200) return usage();
            i++;
        } else if (!strcmp(k, "--scale") && v) {
            o.scale = (float)atof(v);
            if (o.scale < 1 || o.scale > 4) return usage();
            i++;
        } else if (!strcmp(k, "--style") && v) {
            o.style = theme_find(v);
            if (o.style < 0) return usage();
            i++;
        } else if (!strcmp(k, "--ui-size") && v) {
            o.size = atoi(v);
            if (o.size < 0 || o.size > 2) return usage();
            i++;
        }
        else if (!strcmp(k, "--screenshot") && v) { shot = v; i++; }
        else if (!strcmp(k, "--select-tape") && v) { tape = !strcmp(v, "all") ? 0 : atoi(v); i++; }
        else if (!strcmp(k, "--select-note") && v) { note = atoi(v); i++; }
        else if (!strcmp(k, "--pick-notes") && v) {
            if (sscanf(v, "%d-%d", &pick0, &pick1) != 2) return usage();
            i++;
        }
        else if (!strcmp(k, "--search") && v) { search = v; i++; }
        else if (!strcmp(k, "--playing-at") && v) { playing_at = atof(v); i++; }
        else if (!strcmp(k, "--feed-demo") && v) { feed = atof(v); i++; }
        else if (!strcmp(k, "--feed-wav") && v) { feed_wav = v; i++; }
        else if (!strcmp(k, "--feed-end")) feed_end = 1;
        else if (!strcmp(k, "--fake-dock")) o.fake_dock = 1;
        else if (!strcmp(k, "--fake-inputs") && v) { o.fake_inputs = v; i++; }
        else if (!strcmp(k, "--fake-outputs") && v) { o.fake_outputs = v; i++; }
        else if (!strcmp(k, "--totape-file") && v) { totape_file = v; i++; }
        else if (!strcmp(k, "--totape-demo") && v) {
            totape_demo_name = v;
            if (strcmp(v, "idle") && strcmp(v, "copy")) return usage();
            i++;
        }
        else if (!strcmp(k, "--dock-port") && v) {
            o.dock_port = v;
            i++;
        }
        else if (!strcmp(k, "--dock-demo") && v) {
            dock_demo = v;
            if (strcmp(v, "idle") && strcmp(v, "copy") && strcmp(v, "rec")) return usage();
            i++;
        }
        else if (!strcmp(k, "--dock-counter") && v) {
            dock_counter = atoi(v);
            if (dock_counter < 0 || dock_counter > 999) return usage();
            i++;
        }
        else if (!strcmp(k, "--import") && v) { import = v; i++; }
        else if (!strcmp(k, "--cleaned")) cleaned = 1;
        else if (!strcmp(k, "--review-zoom") && v) {
            rv_zoom = atof(v);
            const char *at = strchr(v, '@');
            if (at) rv_line = atof(at + 1);
            i++;
        }
        else if (!strcmp(k, "--listen")) listen = 1;
        else if (!strcmp(k, "--model") && v) { o.model = v; i++; }
        else if (!strcmp(k, "--transcribing-demo") && v) {
            tr_demo = atoi(v);
            if (tr_demo < 0 || tr_demo > 100) return usage();
            i++;
        }
        else if (!strcmp(k, "--gpu-first-demo")) gpu_first = 1;
        else if (!strcmp(k, "--downloading-demo") && v) {
            dl_demo = atoi(v);
            if (dl_demo < 0 || dl_demo > 100) return usage();
            i++;
        }
        else if (!strcmp(k, "--update-demo") && v) {
            up_demo = atoi(v);
            if (up_demo < 0 || up_demo > 100) return usage();
            i++;
        }
        else if (!strcmp(k, "--firmware-dialog")) {
            fw_dialog = 1;
            if (v && strncmp(v, "--", 2)) {             /* the file chosen in it */
                fw_file = v;
                i++;
            }
        }
        else if (!strcmp(k, "--flash-demo") && v) {
            flash_demo = atoi(v);
            if (flash_demo < 0 || flash_demo > 100) return usage();
            i++;
        }
        else if (!strcmp(k, "--doc-dialog")) {
            doc_dialog = 1;
            if (v && strncmp(v, "--", 2)) {             /* its format */
                for (int f = 0; f < TEXTOUT_DOC_COUNT; f++)
                    if (!strcmp(v, textout_doc_ext(f) + 1)) doc_format = f;
                if (doc_format < 0) return usage();
                i++;
            }
        }
        else if (!strcmp(k, "--menu") && v) { menu = v; i++; }
        else if (!strcmp(k, "--help-overlay")) help = 1;
        else if (!strcmp(k, "--preferences")) {
            prefs = 1;
            if (v && strncmp(v, "--", 2)) {             /* a section to open it at */
                pref_sec = prefs_section_find(v);
                if (pref_sec < 0) return usage();
                i++;
            }
        }
        else if (!strcmp(k, "--reset-asking") && v) {
            asking = atoi(v);
            if (asking < 0 || asking > 1) return usage();
            i++;
        }
        else if (!strcmp(k, "--tip")) tip = 1;
        else if (!strcmp(k, "--dialog-scroll") && v) { dlg_scroll = (float)atof(v); i++; }
        else if (!strcmp(k, "--tab") && v) {
            tab = !strcmp(v, "library") ? TAB_LIBRARY : !strcmp(v, "record") ? TAB_RECORD
                : !strcmp(v, "review") ? TAB_REVIEW : !strcmp(v, "dock") ? TAB_DOCK : -2;
            if (tab == -2) return usage();
            i++;
        }
        else return usage();
    }

    app a;
    if (shot) {
        o.headless = 1;
        o.save_settings = 0;               /* a screenshot never changes the user's settings */
        o.virtual_input = 1;               /* nor listens to a microphone */
    } else {
        o.scale = 0;
    }
    int init = app_init(&a, &o);
    if (init != 0) {
        app_shutdown(&a);
        return init > 0 ? 0 : 1;            /* 1: the user chose to quit (a library folder missing) */
    }
    /* the tape for Record (and imports): the Nth in the list */
    if (tape > 0) {
        lib_tape *t;
        size_t nt;
        if (lib_tapes_list(a.lib, &t, &nt) == TC_OK) {
            if ((size_t)tape <= nt) record_select(&a, t[tape - 1].id, 0, 0);
            lib_tapes_free(t, nt);
        }
    }
    if (tab >= 0) app_set_tab(&a, tab);
    if (import) record_import(&a, import);
    if (!shot) {
        while (app_step(&a, -1)) {}
        app_shutdown(&a);
        return 0;
    }

    /* screenshot: script the state, wait for background work, render one frame */
    Uint64 deadline = SDL_GetTicks() + 120000;
    if (tab == TAB_LIBRARY || tab < 0) {
        if (tape >= 0 || note > 0 || search) library_select(&a, tape, note, search);
        if (pick0 > 0 && pick1 > 0) library_pick(&a, pick0, pick1);
        if (playing_at >= 0) library_play_selected(&a, playing_at);
        if (tr_demo >= 0) library_demo_transcribing(&a, tr_demo);
        if (tr_demo >= 0 && gpu_first && a.tr)       /* the model's first run on a card, nothing through yet */
            tr_demo_device(a.tr, a.model_path[0] ? path_name(a.model_path) : "ggml-base.bin", "Graphics card (Vulkan)", 0);
    }
    int fed = 0;
    if ((feed > 0 || feed_wav) && (listen || record_start(&a) == 0)) {
        fed = 1;
        if (!feed_wav) record_feed_demo(&a, feed);
        else if (record_feed_wav(&a, feed_wav, feed) != 0) fprintf(stderr, "tapes: cannot read %s\n", feed_wav);
        else if (a.live && a.set.live_text) {
            live_status ls;
            live_get_status(a.live, &ls);
            if (ls.state == LIVE_FAILED) fprintf(stderr, "live text: %s\n", live_error(a.live));
            else if (ls.state == LIVE_NO_MODEL) fprintf(stderr, "live text: no quick model\n");
            else fprintf(stderr, "live text: %.1f s of audio in %d lines, real-time factor %.2f, %.1f s left out\n",
                         ls.pieces_s, ls.lines, ls.rtf, ls.skipped_s);
        }
        if (feed_end) record_feed_end(&a);
    }
    if (dock_demo) {
        int rc = record_dock_demo(&a, dock_demo);
        if (rc < 0) fprintf(stderr, "tapes: no dock to show (--fake-dock needs a POSIX system)\n");
        else if (rc > 0) fed = 1;
    }
    if (dock_counter >= 0) record_dock_set_counter(&a, dock_counter);
    if (totape_demo_name || totape_file) {
        /* what is copied: the file, else what the Library has chosen (the first tape's notes) */
        if (totape_file) totape_set_file(&a, totape_file);
        else if (a.n_screens > TAB_LIBRARY) {
            lib_tape *tv;
            size_t nt;
            if (lib_tapes_list(a.lib, &tv, &nt) == TC_OK) {
                if (nt) library_copy_to_tape(&a, tv[nt > 1 ? 1 : 0].id);
                lib_tapes_free(tv, nt);
            }
        }
        app_set_tab(&a, TAB_DOCK);
        for (Uint64 end = SDL_GetTicks() + 5000; SDL_GetTicks() < end;) {    /* the dock, and the sound measured */
            dock_status st;
            totape_view tv;
            totape_view_get(&a, &tv);
            if (a.dock) dock_get(a.dock, &st);
            if (a.dock && st.connected && tv.source_s >= 0) break;
            app_step(&a, 20);
        }
        record_dock_switch(&a, RSW_REMOTE, 1);          /* MAN · REMOTE said to be on REMOTE */
        dock_show_totape(&a);                           /* its tab, where the window shows tabs (laid out by now) */
        if (totape_demo_name && totape_demo(&a, totape_demo_name) != 0)
            fprintf(stderr, "tapes: no dock to show (--fake-dock needs a POSIX system)\n");
    }
    app_draw(&a);                         /* requests the waveforms of the visible notes */
    while ((app_busy(&a) || review_working(&a)) && SDL_GetTicks() < deadline) app_step(&a, 20);
    if (a.cur == TAB_REVIEW && review_ready(&a)) {
        if (note > 0) review_select(&a, note - 1);
        if (cleaned) review_set_cleaned(&a, 1);
        if (rv_zoom > 1 || rv_line >= 0) review_zoom_at(&a, rv_zoom > 1 ? rv_zoom : 1, rv_line);
        app_draw(&a);
        while ((app_busy(&a) || review_working(&a)) && SDL_GetTicks() < deadline) app_step(&a, 20);
    }
    if (playing_at >= 0 && a.cur == TAB_LIBRARY) app_seek(&a, playing_at);   /* exactly that second */
    app_draw(&a);                         /* lays out what a menu hangs from */
    if (menu) {
        int ok = a.cur == TAB_LIBRARY ? library_open_menu(&a, menu)
               : a.cur == TAB_RECORD ? record_open_menu(&a, menu)
               : a.cur == TAB_REVIEW ? review_open_menu(&a, menu) : 0;
        if (!ok) fprintf(stderr, "tapes: no menu \"%s\" on this view\n", menu);
    }
    a.dialog = help ? DLG_HELP : prefs ? DLG_PREFS : DLG_NONE;
    if (pref_sec >= 0) a.pref_section = pref_sec;
    a.dlg_scroll = dlg_scroll;            /* a dialog taller than the window, scrolled */
    if (prefs && asking >= 0) {
        a.pref_confirm = asking + 1;
        a.pref_confirm_until = SDL_GetTicks() + 60000;
    }
    if (prefs) {
        /* what a section looks at in the background (the library's storage, the serial ports by name) */
        app_draw(&a);
        while (app_busy(&a) && SDL_GetTicks() < deadline) app_step(&a, 20);
    }
    if (up_demo >= 0 && a.up)
        updater_demo(a.up, !up_demo ? UP_IDLE : up_demo == 100 ? UP_DONE : UP_DOWNLOADING, "1.2.5", 380000LL * up_demo, 38000000);
    if (dl_demo >= 0) {
        const mdl_entry *e = mdl_find("ggml-small-q5_1.bin");
        if (e) models_demo(a.models, e->file, (e->size * dl_demo + 99) / 100);
    }
    if (fw_dialog || flash_demo >= 0) {
        /* Firmware update: the ports listed by name (none opened), the file looked at */
        if (fw_file && flashdlg_set_file(&a, fw_file) != 0) fprintf(stderr, "tapes: %s is not a firmware for the dock\n", fw_file);
        flashdlg_open(&a);
        app_draw(&a);
        while (app_busy(&a) && SDL_GetTicks() < deadline) app_step(&a, 20);
        if (flash_demo >= 0) flashdlg_demo(&a, flash_demo);
    }
    if (doc_dialog && a.cur == TAB_LIBRARY) {
        if (doc_format >= 0) a.set.export_doc = doc_format;     /* this run only: a screenshot saves no settings */
        library_doc_dialog(&a, 0);
        if (a.dialog != DLG_DOC) fprintf(stderr, "tapes: no notes for Export as one document\n");
    }
    if (tip) app_show_tip(&a, HIT_TP, TP_PLAY);
    app_draw(&a);
    int rc = app_save_bmp(&a, shot);
    if (rc != 0) fprintf(stderr, "tapes: cannot write %s: %s\n", shot, SDL_GetError());
    if (fed) record_discard(&a);
    app_shutdown(&a);
    return rc ? 1 : 0;
}
