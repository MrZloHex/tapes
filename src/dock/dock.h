/* The ESP32 dock on the recorder's REMOTE jack, as the program sees it: finds
 * its serial port (the dock answers PING with "OK TAPES-DOCK x.y.z"), keeps
 * it open, sends the transport commands (STOP, PLAY, REC, REVIEW) and a PING
 * every 1.5 s while anything is pressed, so the dock's watchdog (firmware/README.md)
 * knows the program is alive. Everything runs on one background thread: the
 * calls here only queue a command or copy the last status, and never wait for
 * the port. No SDL.
 *
 * The recorder gives no feedback. `pressed` is what the DOCK last pressed, not
 * what the tape is doing. */
#ifndef DOCK_DOCK_H
#define DOCK_DOCK_H

#include <stddef.h>

#include "docklog.h"
#include "serial.h"

typedef enum { DOCK_POS_UNKNOWN, DOCK_POS_STOP, DOCK_POS_PLAY, DOCK_POS_REC } dock_pos;
typedef enum { DOCK_CMD_STOP, DOCK_CMD_PLAY, DOCK_CMD_REC, DOCK_CMD_REVIEW_ON, DOCK_CMD_REVIEW_OFF,
               DOCK_CMD_REVIEW_MS /* arg = ms, 1..60000 */ } dock_cmd;

#define DOCK_REPLY_MS 500           /* longest wait for one reply */
#define DOCK_LEVEL_EVERY_MS 200     /* LEVEL? while the level is watched: five times a second, on a fixed
                                     * clock, so every quarter second of lv gets a reading */
#define DOCK_LEVEL_REPLY_MS 150     /* and its wait for the answer (a command queued meanwhile cuts it short) */
#define DOCK_CUT_SLICE_MS 5         /* a wait a command may cut short (LEVEL?, the keepalive) looks this often */

/* ---- the protocol (pure) ---- */

typedef struct {
    int ok;                         /* 1 "OK ...", 0 "ERR ..." */
    char text[120];                 /* the rest of the line after OK / ERR */
    char version[32];               /* "OK TAPES-DOCK 0.1.0": the version, else "" */
    int is_dock;                    /* it was the PING reply of a dock */
    dock_pos state;                 /* "OK STATE PLAY ...": DOCK_POS_UNKNOWN if the line has none */
    int has_review, review;         /* REVIEW=0|1 of STATE?, or the answer to REVIEW ON / OFF / <ms> */
    int review_ms;                  /* > 0 for "OK REVIEW <ms>" */
    int has_level;
    float level_db;                 /* "OK LEVEL -12.3" */
} dock_reply;

/* Parses one reply line. 0 if it is a reply (OK or ERR), -1 if it is not. */
int dock_parse_reply(const char *line, dock_reply *r);
/* The command line (without the line ending) for a command; "" for a bad one. */
void dock_command_line(dock_cmd c, int arg, char *out, size_t cap);
const char *dock_pos_name(dock_pos p);

/* ---- finding the dock ---- */

/* Opens each port in turn and sends PING; the first that answers with
 * "OK TAPES-DOCK" wins (each port gets at most 300 ms). Returns its index in paths, or -1. `tried` (may be
 * NULL) is how many paths were looked at. `quit` (may be NULL) is polled
 * between ports. */
int dock_find(const char *const *paths, size_t n, int reply_ms, char *version, size_t vcap, size_t *tried,
              const volatile int *quit);

/* ---- the dock ---- */

typedef struct {
    int connected;
    int paused;                     /* dock_pause: it has let go of every port and looks for none (set once the
                                       thread holds no port: a search under way has ended) */
    char paused_why[120];           /* set at once when asked */
    char port[SERIAL_PATH];         /* the port in use, or "" */
    char version[32];               /* firmware version, or "" */
    char searched[200];             /* where it looks while not connected */
    int pressed_known;
    dock_pos pressed;               /* what the dock last pressed (STOP / PLAY / REC) */
    int review;                     /* the dock holds REVIEW (it may have ended by itself: timed) */
    char error[160];                /* the last problem ("" none): ERR reply, no reply, port lost */
    char last_error[160];           /* the same, kept after things went well again (until the next one) */
    /* the dock's input level (LEVEL?), only while dock_watch_level asks for it */
    int has_level;                  /* level_db is fresh */
    float level_db;                 /* peak of the last 100 ms, dBFS (-120 silence) */
    int level_unsupported;          /* this dock's firmware answered LEVEL? with an error: not asked again */
    /* what became of the commands queued by dock_send (their tickets count up from 1) */
    long issued_seq;                /* the last ticket given */
    long done_seq;                 /* every ticket up to this one has been dealt with: acknowledged, or failed */
    long failed_seq;                /* the last ticket that failed (0 none): ERR, no reply, wrong state, port lost */
    long conn_seq;                  /* issued_seq when the dock was last found: the tickets after it are this link's */
    long n_failed;                  /* how many of this link's tickets failed (from 0 each time the dock is found) */
    char failed_text[160];
    long stop_failed_seq;           /* the last STOP ticket that failed (0 none), whatever failed after it */
    char stop_failed_text[160];
    unsigned long gen;              /* changes whenever anything above does */
    /* the link, measured by the dock thread (times in ms of its own clock: compare with at_ms) */
    long long at_ms;                /* when this snapshot was taken (dock_get) */
    long long connected_ms;         /* since when it is connected (0: not) */
    long long last_key_ms;          /* when the last command of dock_send went out (0: none yet) */
    long long last_reply_ms;        /* when the last answer of any kind came (0: none yet) */
    int reply_ms;                   /* the last answer's reply time, -1 none */
    int keepalive_ms;               /* PING every this long while anything is pressed */
    long level_asked, level_answered, level_missed;     /* LEVEL?: missed = no answer (not cut short) */
    dock_tring rt;                  /* reply times: per second, 2 minutes */
    dock_tring lv;                  /* the dock's level (LEVEL?): the highest per quarter second, 2 minutes */
    dock_log log;                   /* commands and replies, and Tapes' events */
    dock_fold f_ping, f_level, f_state;   /* the polls, folded: PING, LEVEL?, STATE? that said nothing new */
} dock_status;
#define DOCK_RT_SECS 120            /* rt: buckets of a second */
#define DOCK_LV_BUCKET_MS 250       /* lv: buckets of a quarter second ... */
#define DOCK_LV_N 480               /* ... 2 minutes of them */

typedef struct {
    const char *const *ports;       /* these ports only (tests, --fake-dock); NULL: the ports that name themselves */
    size_t n_ports;
    const char *extra_port;         /* a port the user named, tried as well as those (the only way to a dock that
                                       does not name itself, and on macOS); NULL none */
    int rescan_ms;                  /* between searches while not connected; 0 = 2000 */
    int keepalive_ms;               /* PING while not stopped; 0 = 1500 */
    int reply_ms;                   /* 0 = DOCK_REPLY_MS */
    int offline;                    /* never opens a port: only says where it would look (screenshots) */
    void (*on_change)(void *ctx);   /* the status changed (called on the dock thread) */
    void *ctx;
} dock_options;

typedef struct dock dock;

dock *dock_create(const dock_options *o);
/* Presses STOP on the dock, closes the port and ends the thread. */
void dock_destroy(dock *d);
void dock_get(dock *d, dock_status *out);
/* Queues a command and returns its ticket (> 0), or -1 if no dock is connected or the queue is
 * full. STOP goes first and throws away what was waiting (those tickets fail). The command counts as
 * done when the dock answered with the matching state (PLAY: "OK STATE PLAY" ...); STOP is tried
 * up to three times and then checked with STATE?. See done_seq / failed_seq in the status. */
long dock_send(dock *d, dock_cmd c, int arg);
/* Writes one of Tapes' own events into the dock log ("copy started", detail "Tape 01 · side A"). */
void dock_log_event(dock *d, const char *what, const char *detail);
/* While the dock's firmware is updated (espflash.h): presses STOP, lets go of the port and looks for
 * no port at all (the board is reset into its loader and back, and a port the user named may be the
 * very one being flashed). why: said in the status (paused_why); NULL looks again at once. */
void dock_pause(dock *d, const char *why);
/* Searches again now instead of at the next rescan (a no-op while connected). */
void dock_rescan(dock *d);
/* Asks the dock for its input level (LEVEL?) every DOCK_LEVEL_EVERY_MS while on, and only when nothing
 * else waits: commands, the keepalive and STATE? go first, and a command queued while LEVEL? waits for
 * its answer cuts that wait short. A LEVEL? that gets no answer is no failure of the dock (it does not
 * count towards losing it, and sets no error); three in a row pause the asking for 2 s. Off: has_level 0.
 * The keepalive's PING and STATE? give way to a command the same way (and are asked again later).
 * An answer to an exchange cut short that comes later is taken for that exchange's, not the
 * command's: an old firmware's "ERR unknown command" to LEVEL? does not fail the next command. */
void dock_watch_level(dock *d, int on);

/* ---- REC asks every time ---- */

typedef struct { long long armed_until; } dock_rec_guard;
#define DOCK_REC_CONFIRM_MS 5000
/* A press of the REC button: returns 1 when it confirms an earlier press
 * (send REC), 0 when it only arms it (ask the user). */
int dock_rec_press(dock_rec_guard *g, long long now_ms);
int dock_rec_armed(const dock_rec_guard *g, long long now_ms);
void dock_rec_disarm(dock_rec_guard *g);

/* ---- rewinding ---- */

/* The L400's counter counts turns of the reel that REVIEW drives, and REVIEW winds a constant number
 * of counts a second wherever the tape is, after a moment before the reel turns. Measured 2026-12-26
 * on an L400 with a 60 min cassette (XB60); other cassette lengths were not measured. The counter
 * shows 000..999, wraps both ways and goes to 000 when the lid is opened: it says how far the tape is
 * from its start only if the lid was opened and closed with the tape there. */
#define DOCK_REW_COUNTS_S 2.70      /* counts REVIEW winds back in a second */
#define DOCK_REW_DELAY_S 0.84       /* from REVIEW to the first count */
#define DOCK_REW_SHORT 1            /* the rewind ends this many counts (3 s of tape each) before 000:
                                     * REVIEW held past the start makes the recorder turn round and play
                                     * the other side */
#define DOCK_REW_SIDE30 708         /* the counter at the end of a side of 30 minutes */
#define DOCK_COUNTER_MAX 999

/* Milliseconds REVIEW is held to wind back from this counter to DOCK_REW_SHORT before 000; 0 when
 * there is nothing to rewind (the counter is at 000 or that close to it). */
int dock_rewind_ms(int counter);
/* The largest counter a side of this cassette (15, 30 or 45 minutes at 2.4 cm/s) can believably
 * show: its end and a margin. 30 minutes is measured; 15 and 45 are estimates. */
int dock_counter_max(int cassette_minutes);
/* Seconds REVIEW is held to wind a whole side back, from its end: measured for a side of 30 minutes,
 * in proportion to the length for the others (an estimate). The speed switch does not change it: the
 * rewind goes over the same tape. */
int dock_auto_rewind_s(int cassette_minutes);

#endif
