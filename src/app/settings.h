/* Small key=value text file with the user's settings. Unknown keys are ignored,
 * so older and newer versions can share the file. */
#ifndef APP_SETTINGS_H
#define APP_SETTINGS_H

#include <stdint.h>

#include "layout.h"
#include "wav.h"

#define SETTINGS_RECENT 3
/* written as version= in the file; a file without it is from before 1 and may still
 * hold the old defaults that loading moves on (a pause of 2 s) */
#define SETTINGS_VERSION 1
#define SETTINGS_SPEEDS 8
#define SETTINGS_GPU_READY 8

/* Starting values of the Review view's Split and Clean panels ("Keep as
 * starting values"); every new side starts with them. */
typedef struct {
    double pause_s;             /* pause length that splits notes, 0.5..10 */
    double quiet_db;            /* quiet below: this far under the speech level, -60..-10 dB */
    int trim;                   /* trim silence at both ends */
    int one_note;               /* do not cut: the side stays one note */
    double shortest_s;          /* a stretch of sound shorter than this joins its neighbour, 0..30 s */
} split_start;

typedef struct {
    int hiss, strength;         /* tape hiss off/on, 0..100 */
    int hum, hum_hz;            /* mains hum off/on, 50 or 60 (0 = as detected) */
    int even;                   /* even out the volume */
    /* the later steps (ranges: CLEAN_* in dsp.h); off, and the value they start with when switched on */
    double level_db;            /* volume target of "even out" */
    int hum_strength;           /* how fully the hum is taken out */
    int lowcut, lowcut_hz;      /* rumble */
    int highcut, highcut_hz;    /* hiss above the voice */
    int clarity;                /* voice clarity */
    double clarity_db;
    int click, click_strength;  /* click and pop removal */
    int gate;                   /* quiet between words */
    double gate_db;
    int auto_on;                /* Auto (clean_auto in dsp.h): each side measured, the values above unused */
} clean_start;

typedef struct {
    int style;                  /* STYLE_* (theme.h) */
    int size;                   /* interface size: 0 normal, 1 bigger, 2 biggest */
    int win_w, win_h;           /* logical window size, 0 = default */
    int volume;                 /* 0..100 */
    char root[1024];            /* last library root, "" = none */
    /* last played notes of that library, newest first */
    int n_recent;
    int64_t recent_id[SETTINGS_RECENT];
    int64_t recent_at[SETTINGS_RECENT];   /* Unix seconds */
    /* recording */
    char input[256];            /* chosen recording device by name, "" = the default; the dock's sound is not kept
                                   here: Record takes it by itself while it is plugged in (app_refresh_inputs) */
    int input_dock_skip;        /* another input was chosen while the dock's sound was there: Record stays on it
                                   until the dock's sound goes away and comes again */
    char output[256];           /* chosen playback device by name, "" = the default */
    int live_text;              /* Record: draft speech to text while recording */
    int rec_autostop;           /* stop after rec_autostop_s of silence */
    int rec_autostop_s;         /* that silence, SET_AUTOSTOP_MIN..SET_AUTOSTOP_MAX seconds (30) */
    int disk_warn_min;          /* recording: warn when the disk holds less than this many minutes (10) */
    int rec_autosave;           /* a side that ended by itself is saved by itself, with Review's starting values (0) */
    int notify;                 /* the system's notifications: a side is done, something needs a hand (1) */
    int rec_speakers;           /* listen to the input: 0 off, 1 while recording, 2 always */
    int rec_wait;               /* start when the sound begins */
    int rec_channel;            /* side of a stereo input: REC_CH_* (0 auto, 1 left, 2 right, 3 both) */
    int rec_bits;               /* new original recordings: 24 or 16 bit */
    int rec_slow;               /* the recorder's speed switch was last at 1.2 cm/s */
    char dock_port[256];        /* a serial port to try for the dock besides those that name themselves (macOS: the only way); "" none */
    /* transcription */
    char model_path[1024];      /* chosen whisper model file, "" = look for one */
    char language[16];          /* "auto" or a whisper language code */
    int tr_after_save;          /* Review: speech to text after saving */
    int save_format;            /* Review's Format: a saved side's original as AF_* (wav.h) */
    int save_value[AF_COUNT];   /* each format's setting (store.h): FLAC level, MP3/Opus kbps */
    int save_keep_full;         /* MP3, Opus: the WAV stays the original, the file goes beside it */
    split_start split;
    clean_start clean;
    lay_state layout[LAY_VIEWS];    /* where the borders between panels were dragged, per view */
    /* what Review's editor and the Library's Note panel show: SET_VIEW_* (WAVE, SPECTRUM, BOTH) */
    int view_review, view_library;
    /* Preferences */
    int time_fmt;               /* SET_TIME_*: how lengths and positions read past an hour */
    int reduce_motion;          /* no turning jog wheel or reels, no running bars */
    int tr_threads;             /* whisper's threads for speech to text, 0 = as many as the cores (at most 8) */
    int unsure_pct;             /* a word whose least sure piece whisper gives under this % is marked (50) */
    int gpu_off;                /* speech to text on the CPU only (0: Auto, the graphics card where it helps) */
    int spec_cmap;              /* the spectrogram's colours: SPEC_CMAP_* (spectro.h) */
    int spec_range_db;          /* how far under the top the colours reach, dB (84) */
    int ask_delete;             /* the Library asks once before deleting a note or a tape */
    /* Export (the Library's): the sound as AF_* with each format's setting, the texts beside it,
     * the file names and the folder */
    int export_format;
    int export_value[AF_COUNT];
    int export_txt, export_srt, export_vtt;
    int export_ask;             /* 1: choose the folder each time (export_dir where it starts); 0: straight there */
    char export_name[128];      /* the name pattern (textout.h), "{n} - {title}" */
    char export_dir[1024];      /* "" none */
    int export_doc;             /* Export as one document: TEXTOUT_DOC_* (textout.h) */
    /* and what its dialog puts in it (textout_doc_opts): the lines' times, the details line, the tags,
     * the Recorded field, the Notes field, the notes without text ("(no text)"; 0 left out); a line
     * for each segment or paragraphs (TEXTOUT_LINES, _PARAS); the proposed titles; the notes as listed
     * or by tape (TEXTOUT_AS_LISTED, _TAPE_ORDER) */
    int doc_times, doc_details, doc_tags, doc_recorded, doc_notes, doc_empty;
    int doc_layout, doc_proposed, doc_order;
    int export_proposed;        /* 1: an untitled note's proposed title in the file names (documents: doc_proposed) */
    /* the dock */
    int dock_auto;              /* look for the dock by itself (0: only after Search or Connect) */
    int dock_autoctl;           /* Auto control on Record's Deck: Record presses PLAY on the recorder, a pause
                                 * and the end of the recording STOP (0) */
    int dock_hear_s;            /* Copy whole tape: nothing heard this long after PLAY ends it (120) */
    int dock_margin_pct;        /* and it ends past the side's length and this much more (10 %) ... */
    int dock_margin_min_s;      /* ... at least this much more (120 s) */
    int totape_level_db;        /* Copy to tape: the level to tape, dB (SET_TOTAPE_LEVEL_DEF) */
    int totape_header;          /* Copy to tape writes a tape header first (1) */
    int totape_leadin_s;        /* Copy to tape: the silence after REC, before the sound, seconds (2) */
    /* library care */
    int backup_auto;            /* SET_BACKUP_*: copies of tapes.db by themselves */
    int backup_keep;            /* the newest this many backups stay (5) */
    int backup_audio;           /* Back up now and the daily one copy the sound files too */
    /* measured transcription speed per model file name and device (app_speed_key: "ggml-base.bin"
     * on the CPU, "ggml-base.bin@<GPU>" on a graphics card): audio and wall seconds of the notes
     * done, older runs counting half each time a new one is added */
    int n_speed;
    struct { char model[256]; double audio_s, wall_s; } speed[SETTINGS_SPEEDS];
    /* the models a graphics card has been prepared for (its shaders built, once: the first run there takes up
     * to a minute before it shows progress), by app_speed_key ("ggml-base.bin@<GPU>"), the newest first */
    int n_gpu_ready;
    char gpu_ready[SETTINGS_GPU_READY][256];
} settings;

enum { SET_VIEW_WAVE, SET_VIEW_SPECTRUM, SET_VIEW_BOTH };
enum { SET_TIME_MMSS, SET_TIME_HMS };          /* "62:03" or "1:02:03" */
#define SET_AUTOSTOP_MIN 5
#define SET_AUTOSTOP_MAX 600
#define SET_DISK_WARN_MAX 240
#define SET_THREADS_MAX 64
#define SET_UNSURE_MIN 5
#define SET_UNSURE_MAX 95
enum { SET_BACKUP_OFF, SET_BACKUP_QUIT, SET_BACKUP_DAILY };
#define SET_TOTAPE_LEVEL_MIN (-30)  /* the level to tape, dB: the DAC's full scale is about 21 mV at the MIC jack */
#define SET_TOTAPE_LEVEL_MAX 0
#define SET_TOTAPE_LEVEL_DEF (-6)
#define SET_LEADIN_MIN 1
#define SET_LEADIN_MAX 10
#define SET_HEAR_MIN 10
#define SET_HEAR_MAX 3600
#define SET_MARGIN_MAX 100
#define SET_MARGIN_MIN_MAX 3600
#define SET_KEEP_MAX 100
#define SET_RANGE_MIN 36
#define SET_RANGE_MAX 144

void settings_default(settings *s);
void split_start_default(split_start *s);
void clean_start_default(clean_start *c);
/* Preferences' Reset: the Split and Clean starting values, or every setting,
 * back to what a fresh install has; the library folder and its recent notes
 * stay. */
void settings_reset_split_clean(settings *s);
/* The Clean starting values as a preset of Review: CLEAN_PRESET_OFF, _LIGHT, _STRONG or _AUTO (dsp.h),
 * or -1 (Custom: kept from Review by hand); and set to one (the mains frequency, hum_hz, stays). */
int settings_clean_preset(const clean_start *c);
void settings_set_clean_preset(clean_start *c, int preset);
void settings_reset_all(settings *s);
/* Preferences' Reset layout: every view's panels back to their default sizes. */
void settings_reset_layout(settings *s);
/* Missing file: defaults and 0; returns -1 only for a file that cannot be read. */
int settings_load(settings *s, const char *path);
int settings_save(const settings *s, const char *path);
/* Moves id to the front of the recent list. */
void settings_add_recent(settings *s, int64_t id, int64_t at);
/* Adds one finished note to the model's speed record (the least recently
 * measured model drops out when there are too many). */
void settings_add_speed(settings *s, const char *model, double audio_s, double wall_s);
/* Audio seconds transcribed per second with this model; 0 if never measured. */
double settings_speed(const settings *s, const char *model);
/* The graphics card has been prepared for this model@device (or it has a speed record there): 1. */
int settings_gpu_ready(const settings *s, const char *key);
/* Keeps that it has (the one prepared longest ago drops out when there are too many). */
void settings_add_gpu_ready(settings *s, const char *key);

/* One document's titles: the dialog's last choice, else as Preferences' Proposed titles says. */
static inline int settings_doc_proposed(const settings *s)
{
    return s->doc_proposed < 0 ? s->export_proposed != 0 : s->doc_proposed != 0;
}

#endif
