/* Recording one tape side from an SDL recording device into a WAV file.
 *
 * Captured audio enters through recorder_feed: from SDL's capture thread, or
 * directly from tests and the screenshot mode with synthetic audio. All timing
 * (counter, meter hold, auto-stop, pre-roll) comes from sample counts at
 * REC_RATE, never from the clock; only the stall watchdog (no samples at all
 * for REC_STALL_MS) looks at the wall clock. recorder_feed never touches the
 * disk: samples go through a ring buffer to a writer thread that owns the file.
 *
 * The first REC_SETTLE frames after every open are recorded as they are but left
 * out of the meter, the peak hold, the clip flag and the start-on-sound check:
 * opening a device often produces one full-scale click.
 *
 * A device with two or more channels is captured in stereo (its first two
 * channels) and reduced to mono by the channel mode before anything else sees
 * it: meter, file, play-through and tap all get the reduced signal. The L400 is
 * mono, and its cable usually feeds one side of a stereo input. REC_CH_AUTO
 * uses one side when the other is at least REC_CH_DEAD_DB quieter (RMS over
 * the last REC_CH_WIN blocks), else both. While monitoring it follows the
 * input; in a recording the first block of sound (a peak over REC_SOUND_DB on
 * either side) decides, and that choice holds until the recording ends. Stereo
 * audio is handled in whole meter blocks, so it reaches the rest one block
 * (50 ms) later; the block that holds the first sound is reduced with the
 * choice it made. */
#ifndef AUDIO_RECORDER_H
#define AUDIO_RECORDER_H

#include <stdint.h>
#include <SDL3/SDL.h>

#define REC_RATE 48000
#define REC_BLOCK 2400              /* 50 ms: one meter reading */
#define REC_METER_MIN (-48)         /* meter scale in dBFS, one block per dB */
#define REC_LIMIT_DB (-4)           /* louder than this is too loud */
#define REC_HOLD_BLOCKS 30          /* peak hold: 1.5 s */
#define REC_TREND 120               /* LAST 60 S: columns of 0.5 s ... */
#define REC_TREND_BLOCKS 10         /* ... of 10 blocks each */
#define REC_SILENCE_DB (-50)        /* block RMS below this is silence */
#define REC_SOUND_DB (-40)          /* block peak above this is sound */
#define REC_AUTOSTOP_S 30           /* silence that ends a recording ... */
#define REC_TAIL_S 2                /* ... of which this much is kept */
#define REC_PREROLL (REC_RATE / 2)  /* kept before the first sound when waiting for it */
#define REC_SETTLE (REC_RATE * 3 / 10)  /* after a device opens: not metered (the open click) */
#define REC_STALL_MS 2000           /* open, but nothing arrived for this long: stalled */
#define REC_BITS 24                 /* the file: PCM, mono, REC_RATE, 24 bit unless set (16) */
#define REC_CH_WIN 20               /* Auto compares the last second (blocks) ... */
#define REC_CH_DEAD_DB 20           /* ... a side this much quieter is dead */
#define REC_CH_KEEP_DB 12           /* ... and a side in use is kept down to this */

#define REC_DC_HZ 5.0               /* a device's constant offset is taken out below this */

typedef enum { REC_OFF, REC_MONITORING, REC_ARMED, REC_RECORDING, REC_PAUSED } rec_state;

/* Takes a constant offset (DC) out of n samples in place, every stride-th one:
 * a first-order high-pass at REC_DC_HZ. Zero the state before a new input.
 * What a device delivers goes through it; recorder_feed and
 * recorder_feed_stereo take their samples as they are. */
typedef struct { double x1, y1; int primed; } rec_dc;
void rec_dc_block(rec_dc *d, float *x, int n, int stride);
/* Which channel of a stereo input is recorded (the setting's values too). */
typedef enum { REC_CH_AUTO, REC_CH_LEFT, REC_CH_RIGHT, REC_CH_BOTH, REC_CH_COUNT } rec_channel;

typedef struct {
    rec_state state;
    int64_t frames;             /* frames in the file so far: the counter */
    float level_db;             /* peak of the last block, dBFS */
    float hold_db;              /* highest block peak of the last 1.5 s */
    float rms_db;               /* loudness (RMS) of the last block, dBFS */
    int clipped;                /* a sample reached full scale since the recording began */
    int clips;                  /* meter blocks that reached full scale, since then */
    float peak_db;              /* loudest block peak since then (or since the open) */
    float avg_db;               /* average loudness of the sound of the last few seconds */
    float trend[REC_TREND];     /* peak dBFS per 0.5 s, oldest first */
    int heard;                  /* sound since the recording began (arms the auto-stop) */
    int64_t silent;             /* frames of the current silence while recording */
    int autostopped;            /* the auto-stop's silence after sound: stop and review */
    int failed;                 /* the file could not be written */
    int64_t dropped;            /* frames lost because the disk fell behind */
    int64_t fed;                /* frames received since monitoring began */
    int stalled;                /* open, but no samples for REC_STALL_MS */
    int channels;               /* of the open device: 2 stereo (or more), 1 mono, 0 none */
    int channel;                /* stereo: what is recorded, REC_CH_LEFT, _RIGHT or _BOTH */
    int channel_fixed;          /* Auto has chosen for this recording: it holds until the end */
    int64_t channel_at;         /* file frame where it chose */
    int64_t saved_frames;       /* the file's header says this many frames (it is brought up to date
                                   every 30 s while recording) */
    int drops;                  /* times the disk fell behind and frames were lost (dropped says how many) */
    int64_t backlog;            /* frames on their way to the file (taken in, not written yet) */
    int device_frames;          /* the device's buffer, frames (0: none, or not known) */
    int64_t blocks;             /* meter blocks measured since the open (recorder_blocks) */
} rec_status;

/* One meter block (REC_BLOCK frames) as measured: what the level history, the loudness
 * meter and the pause marks are made of. */
typedef struct {
    float peak_db, rms_db;      /* SILENT_DB-like -200 for digital silence */
    float kms;                  /* K-weighted mean square (BS.1770, loudness.h) */
    float mean;                 /* mean of the samples (DC offset) */
    int64_t frame;              /* file frames when the block ended */
    int recorded;               /* it went into the file */
} rec_block;
#define REC_BLOCKS_KEPT 2400    /* blocks kept for recorder_blocks: 2 minutes */
#define REC_RECENT 16384        /* newest samples kept for recorder_recent */

typedef struct recorder recorder;

recorder *recorder_create(void);
void recorder_destroy(recorder *r);         /* stops (keeping the file) and closes */

/* Starts monitoring: meter and trend run, nothing is written. dev is an SDL
 * recording device, or 0 for none (audio then only comes from recorder_feed).
 * Returns 0, or -1 (see SDL_GetError). */
int recorder_open(recorder *r, SDL_AudioDeviceID dev);
void recorder_close(recorder *r);           /* back to REC_OFF; ends a recording first */
int recorder_is_device(const recorder *r, SDL_AudioDeviceID id);   /* id from a device event */

/* Captured mono float samples at REC_RATE. Thread-safe, never waits for the disk. */
void recorder_feed(recorder *r, const float *x, int64_t n);
/* Captured stereo frames (interleaved left, right) at REC_RATE, reduced to mono
 * by the channel mode. Thread-safe, never waits for the disk. */
void recorder_feed_stereo(recorder *r, const float *lr, int64_t frames);
/* REC_CH_*: which side of a stereo input is recorded. Kept over opens. */
void recorder_set_channel(recorder *r, int mode);

void recorder_set_autostop(recorder *r, int on);
/* The silence that ends a recording when the auto-stop is on, seconds (more than REC_TAIL_S; else
 * REC_AUTOSTOP_S, which it is until set). */
void recorder_set_autostop_s(recorder *r, int seconds);
/* Also play the captured audio on the output (volume 0..100). */
void recorder_set_playthrough(recorder *r, int on, int volume);
/* The output for play-through: an SDL playback device, 0 = the default. */
void recorder_set_output(recorder *r, SDL_AudioDeviceID dev);
/* Hands every sample written to the file to fn as well, with the file frame of
 * the first one, on the thread that feeds the recorder: fn must not wait. NULL:
 * none. (Live text.) */
typedef void (*rec_tap_fn)(void *ud, const float *x, int64_t n, int64_t frame);
void recorder_set_tap(recorder *r, rec_tap_fn fn, void *ud);

/* Bits per sample of the files recordings make from now on: 16 or 24 (anything
 * else: REC_BITS). A recording already running keeps its own. */
void recorder_set_bits(recorder *r, int bits);

/* Creates the WAV file (PCM of the set bits, mono, REC_RATE) and records; with wait_for_sound
 * it arms and starts at the first block louder than REC_SOUND_DB, keeping
 * REC_PREROLL frames from before it. Returns 0, or -1 if the file cannot be made. */
int recorder_start(recorder *r, const char *path, int wait_for_sound);
void recorder_pause(recorder *r, int paused);
/* Ends the recording, cuts an auto-stop's silence down to REC_TAIL_S and closes
 * the file; monitoring goes on. *frames = frames in the file. Returns 0, or -1 if
 * there was no recording or the file is incomplete (what was written is kept). */
int recorder_stop(recorder *r, int64_t *frames);

void recorder_status(recorder *r, rec_status *st);
/* The meter blocks from block number `from` on (counted from the open; rec_status.blocks is the
 * count so far), oldest first, at most max of them (the newest when there are more). Blocks older
 * than REC_BLOCKS_KEPT are gone. Returns how many were copied; *next is the number to ask from
 * next time. */
int recorder_blocks(recorder *r, int64_t from, rec_block *out, int max, int64_t *next);
/* The newest n samples taken in (n <= REC_RECENT), oldest first, for the analysers. Returns n, or 0
 * when fewer have come since the open. */
int recorder_recent(recorder *r, float *out, int n);
/* Replaces the clock of the stall watchdog (milliseconds; NULL = SDL_GetTicks).
 * For tests. */
void recorder_set_clock(recorder *r, Uint64 (*now)(void *ud), void *ud);
/* Frames fed but not yet handed to the file (for feeding faster than real time). */
int64_t recorder_backlog(recorder *r);

#endif
