/* Playback of one note at a time on an output device (the default unless chosen). Audio is loaded
 * into memory on a worker thread (the UI never waits), fed to an SDL audio stream
 * that resamples to the device rate and applies the volume. The position comes
 * from frames the stream has actually consumed. */
#ifndef AUDIO_PLAYER_H
#define AUDIO_PLAYER_H

#include <stdint.h>
#include <SDL3/SDL.h>

#define PLAYER_PEAKS 120      /* waveform columns computed for the loaded audio */

typedef enum { PL_IDLE, PL_LOADING, PL_PLAYING, PL_PAUSED, PL_ENDED, PL_ERROR } pl_state;

typedef struct {
    const char *path;          /* WAV file (UTF-8) */
    int64_t a, b;              /* frame range; b < 0 = whole file */
    double start_s;            /* where to start ... */
    double start_frac;         /* ... or, if >= 0, this fraction of the length */
    int paused;                /* load but do not start */
    double speed;              /* playback speed (see player_set_speed); 0 = 1 */
    int64_t tag;               /* caller's id, echoed by player_tag */
} player_src;

typedef struct player player;

/* wake_event: SDL event type pushed when a load finishes (0 = none). Never NULL
 * unless out of memory; without an output device loads end in PL_ERROR. */
player *player_create(Uint32 wake_event);
void player_destroy(player *p);

void player_load(player *p, const player_src *src);
void player_stop(player *p);                /* back to PL_IDLE */
/* Call once per frame: installs finished loads, detects the end of the audio. */
void player_update(player *p);

pl_state player_state(player *p);
int64_t player_tag(const player *p);
double player_pos(player *p);               /* seconds */
double player_len(const player *p);         /* seconds, 0 until loaded */
const float *player_peaks(const player *p); /* PLAYER_PEAKS columns, NULL until loaded */
const char *player_error(const player *p);

void player_pause(player *p, int paused);   /* PL_ENDED + unpause restarts from 0 */
void player_seek(player *p, double s);
void player_set_volume(player *p, int volume);   /* 0..100 */
/* While on, nothing the player plays is heard (gain 0; what plays is paused): Copy to tape records what
 * the dock's output gets, and that may be the system's default output too. */
void player_set_blocked(player *p, int on);
int player_blocked(const player *p);
/* Playback speed 0.5..2 (1 = as recorded), by resampling: the pitch goes with
 * it, as on a tape deck. Positions and lengths stay in seconds of the audio.
 * Every load starts at the speed it asks for (player_src.speed). */
void player_set_speed(player *p, double speed);
double player_speed(const player *p);
/* Moves playback to an SDL playback device (0 = the default), keeping the
 * position and the state. Returns 0, or -1 if it cannot be opened (playback
 * stays where it was). */
int player_set_device(player *p, SDL_AudioDeviceID dev);
/* Peak of what is heard now (the last 50 ms before the position, after the
 * volume), dBFS; -200 when nothing plays. */
float player_level_db(player *p);
/* The same window, as loudness (RMS) instead of the peak; -200 when nothing plays. */
float player_rms_db(player *p);
/* Short-term loudness (BS.1770, the last 3 s before the position, after the volume), LUFS;
 * -200 when nothing plays. */
float player_lufs_short(player *p);

#endif
