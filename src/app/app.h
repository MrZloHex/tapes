/* The application: window (or headless surface), renderer, library, player,
 * recorder, settings and the four views (Library, Record, Review, Dock). The app
 * draws the toolbar (view switch, the one transport, time display, status
 * chips, Preferences and Help), the level meter docked on the right and the
 * status bar; each view draws the space between. The interactive main loop, the
 * screenshot mode and the UI tests all drive it through app_step / app_draw. */
#ifndef APP_APP_H
#define APP_APP_H

#include <stddef.h>
#include <stdint.h>
#include <SDL3/SDL.h>

#include "dock.h"
#include "fakedock.h"
#include "jobs.h"
#include "libcare.h"
#include "library.h"
#include "live.h"
#include "models.h"
#include "update.h"
#include "player.h"
#include "recorder.h"
#include "layout.h"
#include "settings.h"
#include "specgram.h"
#include "splitter.h"
#include "transcribe.h"
#include "ui.h"

typedef struct app app;
struct rcv;

/* One line of a view's Help: a key (or "click", or a step number) and what it does. */
typedef struct { const char *key, *what; } help_row;

enum { TP_PREV, TP_PLAY, TP_STOP, TP_NEXT, TP_REC };

/* What the toolbar and the status bar show for a view. */
typedef struct {
    int nav_ok, play_ok;        /* previous / next and play do something here */
    int playing;                /* the play key shows pause */
    int rec_ready;              /* Record view, ready to record: the record key is lit */
    char tc_label[16], tc[32], tc_sub[64];
    char chip[32];
    int chip_k;                 /* K_* colour of the status LED */
    char status[200], status_sub[120];
} view_info;

/* A view. Mouse coordinates in events reach views already in logical pixels.
 * Optional callbacks may be NULL. */
typedef struct screen {
    const char *name;                                         /* "Library" */
    void *(*create)(app *a);
    void (*destroy)(app *a, void *st);
    void (*draw)(app *a, void *st, float x, float y, float w, float h);
    int (*event)(app *a, void *st, const SDL_Event *e);       /* 1 = consumed */
    void (*tick)(app *a, void *st);                           /* before each draw, optional */
    void (*changed)(app *a, void *st);                        /* library data changed, optional */
    void (*shown)(app *a, void *st, int on);                  /* view entered / left, optional */
    void (*info)(app *a, void *st, view_info *vi);
    void (*transport)(app *a, void *st, int action);          /* TP_* from the toolbar or keys */
    void (*choose)(app *a, void *st, int id, int arg, int index);   /* drop-down menu choice */
    void (*knob)(app *a, void *st, int id, int arg, float v, int reset);
    const help_row *help;                                     /* Help for this view */
    int n_help;
} screen;

enum { TAB_LIBRARY, TAB_RECORD, TAB_REVIEW, TAB_DOCK, TAB_COUNT };

/* An audio device as SDL lists it. */
typedef struct {
    SDL_AudioDeviceID id;
    char name[256];
    int is_default;
} app_input;
typedef app_input app_output;
#define APP_MAX_INPUTS 16

/* app hit ids; views use 100 and up */
enum {
    HIT_TAB = 1, HIT_TP, HIT_GEAR, HIT_HELP, HIT_GO_RECORD, HIT_GO_REVIEW,
    HIT_PREF_STYLE, HIT_PREF_SIZE, HIT_DIALOG_CLOSE, HIT_DIALOG,
    HIT_PREF_LIBRARY,           /* Change folder */
    HIT_PREF_BITS,              /* arg 0 = 24 bit, 1 = 16 bit */
    HIT_PREF_MODELS,            /* Open folder (the speech to text files) */
    HIT_PREF_RESET,             /* arg 0 = split and clean, 1 = all settings, 2 = layout */
    HIT_PREF_OUTPUT,            /* the Play through drop-down */
    HIT_PREF_INFO,              /* a folder shown, for its tooltip: arg 0 library, 1 speech files */
    HIT_PREF_SECTION,           /* a section in the side bar: arg PS_* (prefs.h) */
    HIT_PREF_DD,                /* a drop-down of Preferences: arg PD_* */
    HIT_PREF_KNOB,              /* a knob of Preferences: arg PK_* */
    HIT_PREF_ACT,               /* a key of Preferences: arg PA_* */
    HIT_PREF_MODEL,             /* the key of a row of the model list: arg the row */
    HIT_PREF_MODEL_ADD,         /* Add a model file... */
    HIT_FLASH_PORT,             /* Firmware update (flashdlg.h): the port's drop-down */
    HIT_FLASH_REFRESH,          /* list the ports again */
    HIT_FLASH_FILE,             /* Choose file... */
    HIT_FLASH_GO,               /* Flash (twice) / Cancel */
    HIT_FLASH_INFO,             /* only carries a tooltip */
    HIT_DOC_ACT,                /* Export as one document (docdlg.h): a key, arg DA_* */
    HIT_DOC_INFO,               /* only carries a tooltip */
    HIT_PREF_PICK = 5000,       /* a choice of Preferences: HIT_PREF_PICK + PC_*, arg the cell */
    HIT_DOC_PICK = 6000         /* a choice of Export as one document: HIT_DOC_PICK + DC_*, arg the cell */
};

#define APP_TOOLBAR 44
#define APP_GAP 5               /* around and between the panels of a view */
#define APP_STATUS 22
#define APP_MIN_W 640           /* the smallest window everything is laid out for */
#define APP_MIN_H 480
#define APP_MIN_SCALE 0.5f      /* a window smaller than that is drawn smaller, down to this scale */

typedef struct {
    const char *library;        /* --library, NULL = settings or <Documents>/Tapes */
    const char *settings_path;  /* NULL = <pref path>/settings.txt */
    int headless;               /* software renderer into a surface, no window */
    int width, height;          /* logical size, 0 = settings or 1440 x 900 */
    float scale;                /* headless: device pixels per logical pixel (0 = 1) */
    int style;                  /* -1 = settings */
    int size;                   /* interface size 0..2, -1 = settings */
    int save_settings;          /* write settings back on changes and at exit */
    int virtual_input;          /* never open a capture device: audio only through
                                   recorder_feed (tests, screenshots) */
    const char *model;          /* --model: whisper model file, NULL = settings or search */
    const char *dock_port;      /* --dock-port: a serial port to try for the dock besides those that name themselves
                                   (the settings' dock_port does the same); NULL none */
    int fake_dock;              /* --fake-dock: a pseudo-terminal that plays the dock (POSIX) */
    const char *serial_dev_dir; /* where Firmware update lists the serial ports (tests: a folder of their own);
                                   NULL: the system's (/dev) */
    const char *fake_outputs;   /* --fake-outputs: the playback devices are these names, as fake_inputs (Copy to
                                   tape plays to the dock's among them only on SDL's dummy driver) */
    const char *fake_inputs;    /* --fake-inputs: the recording devices are these names (separated by ';', the
                                   first the system default) instead of SDL's, and none is opened (virtual_input);
                                   NULL: SDL's (tests, screenshots) */
    int missing_library;        /* the library folder kept in the settings is not there: 0 ask (headless: quit,
                                   never waits), else what the answer would be (APP_MISSING_*; tests) */
    const char *missing_library_dir;    /* APP_MISSING_CHOOSE: the folder the dialog would return */
} app_options;

/* The answers when the library folder kept in the settings is missing (moved, renamed, a drive not
 * connected). app_init returns 1 (not -1) when the answer was to quit. */
enum { APP_MISSING_ASK, APP_MISSING_CHOOSE, APP_MISSING_CREATE, APP_MISSING_QUIT };

typedef struct {
    int64_t id;
    unsigned serial;            /* which request made it (app_peaks): a job for a deleted note fills nothing */
    int ready;                  /* 0 computing, 1 ready, -1 failed */
    float mini[24];
    float full[PLAYER_PEAKS];
} app_peak_entry;

enum { DLG_NONE, DLG_HELP, DLG_PREFS, DLG_FLASH /* Firmware update (flashdlg.h) */,
       DLG_DOC /* Export as one document (docdlg.h) */ };

/* Library care (care.h): the one job under way, its progress, and what the last ones found. */
enum { CARE_NONE, CARE_USAGE, CARE_BACKUP, CARE_CHECK };
typedef struct {
    int busy;                   /* CARE_* under way */
    volatile int64_t done, total;   /* its progress: bytes (backup) or rows (check); the job writes them */
    volatile int stop;          /* set as the app ends */
    int last;                   /* CARE_* that msg is about */
    char msg[300];              /* what the last backup or check came to */
    int msg_k;                  /* K_* */
    libcare_report rep;         /* the last check */
    int have_rep;
    libcare_usage use;          /* the last look at the disk */
    int have_use;
    Uint64 use_at;
    Uint64 next_auto;           /* when to see again whether a daily backup is due */
} app_care;

struct app {
    /* platform */
    SDL_Window *win;
    SDL_Renderer *ren;
    SDL_Surface *surface;       /* headless target */
    fonts *fonts;
    ui ui;
    lay_frame lay;              /* the panel splits of the last frame and the drag in progress */
    float base_scale;           /* the display's: device pixels per logical pixel at Normal */
    float scale;                /* base_scale times the interface size */
    float lw, lh;               /* logical size of the last frame */
    Uint32 ev_wake;             /* user event: background work finished */
    Uint32 ev_folder;           /* user event: folder chosen, data1 = SDL_strdup'd path */
    Uint32 ev_file;             /* user event: WAV file chosen, data1 = SDL_strdup'd path */
    Uint32 ev_totape_file;      /* user event: Copy to tape's file chosen, data1 = SDL_strdup'd path */
    Uint32 ev_library;          /* user event: library folder chosen, data1 = SDL_strdup'd path */
    Uint32 ev_export_dir;       /* user event: Preferences' export folder chosen, data1 = SDL_strdup'd path */
    Uint32 ev_model_file;       /* user event: a model file chosen to add, data1 = SDL_strdup'd path */
    Uint32 ev_flash_file;       /* user event: a firmware file chosen (Firmware update), data1 = SDL_strdup'd path */
    Uint64 wake_at;             /* views may ask for a redraw at this tick (0 = none) */
    int text_input;
    int quit;
    SDL_AtomicInt stopping;     /* set as the app shuts down: long jobs end early */
    int dialog;                 /* DLG_*: Help or Preferences over the view */
    int pref_confirm;           /* Preferences: a Reset key clicked once (1 + its arg), 0 none */
    Uint64 pref_confirm_until;
    int pref_section;           /* Preferences: the section shown, PS_* (prefs.h) */
    char pref_model_ask[256];   /* Preferences: Delete clicked once for this model file (with pref_confirm) */
    unsigned notice_gen, dialog_notice_gen;   /* notices so far; at the dialog's opening */
    unsigned gpu_fail_seen;     /* speech_gpu_failures shown so far */
    int gpu_find_sent;          /* app_gpu_find: the graphics card is being (or was) looked for */
    float dlg_scroll, dlg_max;  /* a dialog taller than the window: how far it is scrolled, and the most it can be */

    /* data */
    lib *lib;
    char root[1024];
    settings set;
    char settings_path[1024];
    int save_settings;
    jobs *jobs;
    specgram *spec;             /* the spectrograms' tiles (Review, the Library's Note panel); NULL: none */
    app_peak_entry *peaks;
    size_t n_peaks, cap_peaks;
    unsigned peaks_serial;
    int64_t disk_free;          /* bytes free in the library folder, -1 unknown */
    int64_t disk_total;         /* the size of its disk, -1 unknown */
    Uint64 disk_at;

    /* playback: note ids snapshotted from a list when playback starts */
    player *pl;
    int64_t *queue;
    size_t queue_n, queue_i;
    lib_note now;               /* the note in the player (valid if has_now) */
    int has_now;
    char now_tape[256];
    int now_cleaned;            /* version in the player */
    int prefer_cleaned;         /* play the cleaned version when a note has one */

    /* recording devices; the chosen one is inputs[input_sel] (-1 = none). A chosen
     * device that is not plugged in is input_missing (shown as "not plugged in"). */
    app_input inputs[APP_MAX_INPUTS];
    int n_inputs, input_sel;
    char input_missing[256];
    char input_name[256];       /* of the chosen device ("Tapes Dock" for the dock's sound), or "no input" */
    int input_ok;
    int virtual_input;
    /* the dock's sound (dockname.h): Record takes it by itself when it appears, unless another input was
     * chosen while it was there (set.input_dock_skip); not while the input is held (record_input_held):
     * then once it is free. When it goes, set.input is the input again. */
    int input_dock;             /* inputs[] index of the dock's sound, -1 none */
    int input_on_dock;          /* Record's input is the dock's sound */
    int input_dock_wait;        /* it is there and is to be taken once the input is free */
    int input_dock_left;        /* the input just went back from it (said already: Record's unplug notice is not) */
    char input_dock_raw[256];   /* its name in the system's list */
    int fake_in_on;             /* app_options.fake_inputs: these instead of SDL's list */
    int fake_in_n;
    char fake_in[APP_MAX_INPUTS][128];
    int fake_in_test_id;        /* with the fake list: a USB device 1209:0001 named "Tapes Dock" counts as there */
    /* playback devices, the same way */
    app_output outputs[APP_MAX_INPUTS];
    int n_outputs, output_sel;
    char output_missing[256];
    char output_name[256];
    /* the dock's playback device (its USB OUT: what Copy to tape plays to, and nothing else does) */
    int output_dock;            /* outputs[] index, -1 none */
    char output_dock_raw[256];  /* its name in the system's list */
    int fake_out_on;            /* app_options.fake_outputs: these instead of SDL's list (ids 2001 on) */
    int fake_out_n;
    char fake_out[APP_MAX_INPUTS][128];
    struct totape *totape;      /* Copy to tape (totape.h) */
    recorder *rec;
    dock *dock;                 /* the dock on the recorder's REMOTE jack (NULL: none looked for) */
    char dock_cli_port[256];    /* --dock-port */
    int dock_waiting;           /* "Connect automatically" off: not looking until asked */
    int dock_asked;             /* Search or Connect asked: it looks from now on */
    /* Preferences, Dock: the serial ports by name (a job lists them; none is opened) */
    char pref_ports[16][256];
    int pref_n_ports, pref_ports_state; /* 0 not listed, 1 listing, 2 listed */
    app_care care;
    void *pref_name;            /* Preferences, Export: the name pattern being typed (prefs.c; NULL: not) */
    fakedock *fake_dock;        /* --fake-dock */
    struct flashdlg *flash;     /* Firmware update: the dialog and its flash (flashdlg.c; NULL until first opened) */
    struct docdlg *doc;         /* Export as one document: its dialog (docdlg.c; NULL until first opened) */
    char serial_dev_dir[256];   /* app_options.serial_dev_dir, "" the system's */
    live *live;                 /* draft speech to text while recording */
    int quit_armed;             /* Ctrl+Q once while recording: the next one stops and quits */
    Uint64 quit_busy_until;     /* Ctrl+Q once while the library is being written to (a Save): the next one,
                                 * until then, quits */

    struct rcv *rcv;            /* after an unexpected stop: the library's marker, the background sync (recovery.h) */

    /* the side waiting for review (persisted in the library) */
    lib_pending pending;
    int has_pending;
    int pending_gen;            /* bumps whenever it changes */
    int64_t pending_saved;      /* the pending side is this side of the library, open in Review again
                                   (lib_side_reopen): its file is never removed with it; 0: a recording */
    /* files to delete that something still held open (Windows refuses then): retried (app_remove_later) */
    char doomed[4][1100];
    int n_doomed;
    Uint64 doomed_next;
    int n_waiting;              /* sides waiting for review, the pending one and one behind it (each frame) */

    /* transcription: the queue and the model it uses (model_path "" = none found) */
    transcriber *tr;
    char model_cli[1100];       /* --model */
    char model_path[1100];
    char model_dirs[2][1100];   /* where models are looked for: <library>/models, the program's */
    char vad_path[1100];
    models *models;             /* downloading or adding a model file (models.h) */
    updater *up;                /* a newer Tapes from GitHub, when asked (update.h) */
    int up_seen;                /* its state as last said, UP_* */
    int restart;                /* quitting to start again (after an update) */
    const char *re_args[9];     /* what it is started with again: --library and the like, NULL-terminated */

    /* notes measured in the background (app_measure), one at a time */
    int64_t meas_q[64];
    int meas_qn;
    int64_t meas_run;           /* the note being measured, 0 none */
    int meas_run_forgotten;     /* it was deleted meanwhile: its result is not saved */
    int64_t *meas_tried;        /* asked for in this run already (each note once) */
    size_t meas_ntried, meas_cap;

    /* one-line message in the status bar */
    char notice[300];
    int notice_k;               /* K_* colour */
    Uint64 notice_until;
    char notified[300];         /* the last system notification (app_notify), and how many there were */
    int n_notified;

    const screen *screens[TAB_COUNT];
    void *state[TAB_COUNT];
    int n_screens, cur;
};

int app_init(app *a, const app_options *o);   /* 0 on success, message on stderr; 1: the user chose to quit */
/* Switches views (calls shown); refused while a recording runs, but for between Record and
 * Dock (a copy of the dock records). 0 if switched. */
int app_set_tab(app *a, int tab);
int app_recording(app *a);                    /* armed, recording or paused */
void app_refresh_inputs(app *a);
void app_choose_input(app *a, int index);     /* remembers it in the settings */
/* Record's input becomes the dock's sound (the Dock view's Use it, or choosing it in From); refused while
 * recording. 0 if it is. */
int app_use_dock_input(app *a);
/* Tests and screenshots: the recording devices are these names (separated by ';', the first the system
 * default; ids 1001 on) instead of SDL's list; NULL: SDL's again. Listed anew at once. */
void app_set_fake_inputs(app *a, const char *names);
void app_refresh_outputs(app *a);
void app_choose_output(app *a, int index);    /* playback and play-through; remembered */
/* Tests and screenshots: the playback devices are these names (as app_set_fake_inputs; ids 2001 on); NULL:
 * SDL's again. */
void app_set_fake_outputs(app *a, const char *names);
/* The SDL device to play to the dock's output (Copy to tape): 0 and *dev, or -1 and why (it is not there;
 * a fake list plays only on SDL's dummy driver, never on a real device). */
int app_dock_output(app *a, SDL_AudioDeviceID *dev, char *why, size_t cap);
void app_pending_reload(app *a);              /* after the pending side changed */
const char *app_pending_says(const app *a);   /* why nothing can be recorded or imported while one is pending */
void app_notice(app *a, int k, Uint32 ms, const char *fmt, ...);
const char *app_notice_text(app *a);          /* NULL when none or expired */
/* The system's notification (notify.h), for what happens while nobody looks at the window: a side is
 * done, a copy ended, something needs a hand (bad). Off with settings.notify; headless it is only kept
 * (a->notified). It goes with app_notice, not instead of it. */
void app_notify(app *a, int bad, const char *fmt, ...);
void app_save_settings(app *a);
/* The Update key (Preferences, About): looks for a newer Tapes and installs it; while that runs, stops it;
 * once it is in, starts Tapes again (refused, and why said, while something is at work). */
void app_update_key(app *a);
void app_update_page(app *a);                 /* the download page, in the browser */
void app_shutdown(app *a);
/* Waits up to timeout_ms for events (-1: as long as nothing needs updating),
 * handles them, ticks and draws one frame. Returns 0 once the app quits. */
int app_step(app *a, int timeout_ms);
void app_handle_event(app *a, SDL_Event *e);
void app_draw(app *a);
int app_busy(app *a);                         /* background loads or jobs pending */
int app_save_bmp(app *a, const char *path);
/* Preferences: style (STYLE_*) and interface size (0 normal, 1 bigger, 2 biggest);
 * both apply at once and are kept in the settings. */
void app_set_style(app *a, int style);
void app_set_size(app *a, int size);
/* Preferences: bits per sample (16 or 24) of new original recordings. The
 * resets put the Split and Clean starting values, or every setting but the
 * library folder and its recent notes, back to a fresh install's (and apply
 * them at once). All three are refused while recording (-1, with a notice). */
int app_set_rec_bits(app *a, int bits);
int app_reset_split_clean(app *a);
int app_reset_all(app *a);
/* Hands the settings that subsystems keep a copy of to them again: the time format, the auto-stop's
 * silence, whisper's threads and its unsure threshold, the spectrogram's look. */
void app_apply_settings(app *a);
/* Preferences: every view's panels back to their default sizes (not refused while
 * recording: it touches nothing of the recording). */
void app_reset_layout(app *a);
/* Preferences: opens the folder the speech to text files are read from in the
 * file manager, creating it if needed (not headless). 0 on success. */
int app_open_models_folder(app *a);
/* Shows a file or folder in the system's program for it (not headless). 0 on success. */
int app_open_path(app *a, const char *path);
/* Refused while recording: a notice "what: a recording is running"; 1 if refused. */
int app_recording_refuses(app *a, const char *what);
/* Shows Help or Preferences (DLG_*), or closes the one that is open when asked for it again. */
void app_dialog(app *a, int which);
void app_quit_request(app *a);                /* Ctrl+Q: asks again while recording */
/* The keys with Ctrl (Cmd) that work anywhere, a dialog open or not: Q, + - 0 (Size), comma.
 * 1 = it was one of them and is done. */
int app_cmd_key(app *a, const SDL_Event *e);
int app_size_fits(app *a, int size);          /* the layout fits the window and the screen at it (Normal: always) */
float app_size_factor(int size);              /* 1, 1.15, 1.3 */
void app_text_input(app *a, int on);
void app_wake_in(app *a, Uint32 ms);          /* redraw after ms even without events */
/* Deletes a file, and its folder if that is left empty. Where something still holds the file open (a
 * job reading it: Windows refuses), it is tried again every 250 ms and once more at quit. */
void app_remove_later(app *a, const char *path);
/* Tests and screenshots: rests the mouse on hit (id, arg) of the last frame and
 * shows its tooltip at once. 0 if there is no such hit. */
int app_show_tip(app *a, int id, int arg);
void app_library_changed(app *a);             /* reload whatever shows library data */
void app_path(const app *a, const char *rel, char *out, size_t cap);   /* root/rel */
/* Free bytes in the library folder (cached for a few seconds), -1 if unknown. */
int64_t app_disk_free(app *a);
int64_t app_disk_total(app *a);               /* the size of that disk (the same cache), -1 if unknown */

/* ---- playback ---- */
void app_play(app *a, const int64_t *ids, size_t n, size_t index, double start_s);
/* Plays any audio (review); library playback lets go of the player. */
void app_play_src(app *a, const player_src *src);
void app_play_pause(app *a);
/* Lets go of the player when it holds the note (note_id) or any note of the tape
 * (tape_id; 0: none), before their files are removed. */
void app_play_drop(app *a, int64_t note_id, int64_t tape_id);
void app_stop(app *a);                        /* pauses and goes back to the start of the note */
void app_play_step(app *a, int dir);          /* previous / next in the queue */
void app_seek(app *a, double s);
void app_set_cleaned(app *a, int cleaned);    /* keeps the position */
void app_set_volume(app *a, int volume);
int64_t app_now_id(const app *a);             /* loaded note or 0 */
int app_now_running(app *a);                  /* playing or loading */
double app_now_pos(app *a);
double app_now_len(app *a);

/* Waveform of a note's original audio (24 or PLAYER_PEAKS columns); NULL until the
 * background job has computed it. */
const float *app_peaks(app *a, const lib_note *n, int full);

/* ---- measuring notes ---- */
/* Measures a note in the background as it is heard (its cleaned copy if it has one; and then its
 * original for the hum and clicks it had) and stores it with the note (lib_note_set_meas); the Library
 * is told (library_note_measured). Each note at most once per run; a note already measured is not
 * asked for. */
void app_measure(app *a, int64_t note_id);

/* ---- notes deleted ----
 * SQLite gives a deleted note's id to the next note made, so whatever the app keeps by note id
 * (waveforms, notes measured or being measured, the play queue, the recent notes) must forget it.
 * app_note_forgotten: after lib_note_delete succeeded. app_tape_delete: lib_tape_delete (paths
 * as there), the tape's notes forgotten only when it succeeded (when they could not be listed
 * first, whatever the app keeps of notes no longer there); its result. */
void app_note_forgotten(app *a, int64_t note_id);
int app_tape_delete(app *a, int64_t tape_id, lib_paths *paths);

/* ---- the dock ---- */
/* Looks for the dock anew with the settings of now (its port, Connect automatically); refused while a
 * recording or a copy runs (-1, with a notice). The dock lets go of the recorder (STOP) first. */
int app_dock_restart(app *a);
/* Search (the Dock view) and Connect (Preferences): looks now, also when it does not by itself. */
int app_dock_search(app *a);

/* ---- export ---- */
/* Preferences' Choose folder (not headless): the folder dialog, then app_set_export_dir. */
void app_choose_export_dir(app *a);
int app_set_export_dir(app *a, const char *dir);      /* "" none; kept in the settings; 0 on success */

/* ---- library folder ---- */
void app_choose_library(app *a);              /* folder dialog, then app_set_library (not headless) */
/* Why the library folder cannot change now ("a recording is running"), NULL if it can. */
const char *app_library_locked(app *a);
/* Opens (creating if needed) the library in dir and remembers it. Refused while
 * something still uses the current one (recording, a side waiting, transcription,
 * background work). 0 on success; otherwise a notice says why. */
int app_set_library(app *a, const char *dir);

/* ---- speech to text ---- */
/* Looks for the model again: --model, the settings' model_path, then
 * <library>/models and <program dir>/models. */
void app_model_refresh(app *a);
int app_has_model(const app *a);
void app_set_model(app *a, const char *path); /* remembered in the settings */
/* The models in the search directories, best first, plus the one in use if it is
 * elsewhere (free(*out)). */
int app_model_list(app *a, tr_model **out, int *n);
/* Quality: Quick (base), Balanced (small), Most careful (large). */
enum { Q_QUICK, Q_BALANCED, Q_CAREFUL, Q_COUNT };
int app_quality(const app *a);                /* of the model in use, -1 if none */
/* The best model file of a quality among the found ones; 0 if there is none. */
int app_quality_model(app *a, int quality, char *out, size_t cap);
int app_quality_of(const char *file_name);    /* Q_* or -1 */
/* The size of the file app_quality_model would pick, per quality; -1 = none. */
void app_quality_sizes(app *a, int64_t size[Q_COUNT]);
extern const char *const quality_names[Q_COUNT];
/* Measured speed of a model file (audio seconds per second) on the device it would run on now, 0 if never run. */
double app_model_speed(app *a, const char *path);
/* The key of a model's speed record: its file name on the CPU (as before the GPU), "name@device"
 * on a graphics card, so the two are measured apart. */
void app_speed_key(const char *model, const char *device, char *out, size_t cap);
/* A model's first run on a graphics card builds its shaders there (Vulkan: 13-54 s) before it shows any
 * progress. 1 while that is so: device a GPU, model@device never prepared before (settings_gpu_ready)
 * and whisper not through anything yet (worked 0). Once it has been, it is kept in the settings. */
#define APP_GPU_PREPARING "Preparing the graphics card, once, up to a minute"
int app_gpu_preparing(const app *a, const char *model, const char *device, int worked);
/* That for the note being turned into text (note_id 0: whichever is), and for live text. */
int app_tr_preparing(app *a, int64_t note_id);
int app_live_preparing(app *a);
/* Has the graphics card looked for in the background (once; not with the setting Off). */
void app_gpu_find(app *a);
/* "about 3× real time" / "not measured yet" */
void fmt_speed(char *out, size_t cap, double speed);
void app_set_language(app *a, const char *code);
/* Review's Format: what a saved side's original is stored as (AF_*, wav.h),
 * each format's setting (store.h; a value it does not offer: its default) and
 * whether MP3/Opus keep the WAV as the original; kept in the settings. */
void app_set_save_format(app *a, int format);
void app_set_save_value(app *a, int format, int value);
void app_set_save_keep_full(app *a, int on);
/* The model files (models.h), Preferences' list. Download: a model of the catalog from Hugging
 * Face into <library>/models (the one thing the app goes online for), refused when the disk has no
 * room. Add: a file the user has, copied there. Delete: a file there (not one beside the program).
 * Once one is in, the models are looked for again. 0 if started or done; else a notice says why. */
int app_model_download(app *a, const char *file);
int app_model_add(app *a, const char *path);
void app_model_choose_file(app *a);           /* the file dialog, then app_model_add (not headless) */
int app_model_delete(app *a, const char *file);
void app_model_cancel(app *a);
int app_model_page(app *a, const char *file); /* its page at Hugging Face in the browser (not headless) */
/* Queues a note (its cleaned version if it has one). 0 if queued. */
int app_transcribe(app *a, int64_t note_id);
int app_transcribe_cancel(app *a, int64_t note_id);

/* ---- formatting ---- */
void fmt_mmss(char *out, size_t cap, double seconds);     /* "03:42"; past an hour "62:03", or "1:02:03" */
void fmt_set_time_format(int f);                          /* SET_TIME_* (settings.h), for fmt_mmss */
void fmt_date(char *out, size_t cap, int64_t t);          /* "14 dec 2026" */
void fmt_size(char *out, size_t cap, int64_t bytes);      /* "466 MB", "1.6 GB" */
/* Shortens a UTF-8 string to at most cols characters with … in the middle. */
void fmt_middle(char *out, size_t cap, const char *s, int cols);
/* A folder for people: under the home folder without it ("Music/Tapes"). */
void fmt_folder(char *out, size_t cap, const char *path);
/* "14.3 GB free · about 28 hours" (of recording at the chosen quality) for
 * the library folder's disk, or "free space unknown". */
void app_free_text(app *a, char *out, size_t cap);
const char *path_name(const char *path);                  /* after the last separator */
double note_seconds(const lib_note *n);

#endif
