/* A dock that is not there: a pseudo-terminal that answers the dock's command
 * protocol (firmware/README.md, "Command port"), for the tests and for
 * `tapes --fake-dock`. POSIX only: elsewhere fakedock_create returns NULL. */
#ifndef DOCK_FAKEDOCK_H
#define DOCK_FAKEDOCK_H

typedef struct fakedock fakedock;

typedef struct {
    int deaf;                   /* reads and never answers (a serial port of something else) */
    int reply_delay_ms;         /* before each reply */
    int watchdog_ms;            /* like the firmware: STOP when nothing was heard this long while not STOP; 0 off */
    const char *version;        /* "0.1.0" */
    const char *fail;           /* this command (upper case) is answered with "ERR relay fault" */
    int fail_first_stops;       /* the first n STOPs are answered "ERR relay fault" and not carried out */
    const char *slow;           /* this command is answered only after 800 ms (past the program's timeout) */
    int slow_ms;                /* ... or after this long (0: 800) */
    int old_firmware;           /* a firmware from before LEVEL?: "ERR unknown command" to it */
    const char *mute;           /* this command is never answered */
} fakedock_options;

fakedock *fakedock_create(const fakedock_options *o);
void fakedock_destroy(fakedock *f);
/* The port to open (the slave side of the pseudo-terminal). */
const char *fakedock_path(const fakedock *f);

/* What the program asked for, oldest first; returns how many there were in total. LEVEL? (asked
 * four times a second while the level is watched) is left out of it: only fakedock_count counts it.
 * The level it answers wanders between about -27 and -9 dBFS. */
int fakedock_commands(fakedock *f, char (*out)[48], int max);
int fakedock_count(fakedock *f, const char *cmd);          /* how many times this exact command came */
int fakedock_saw_rec(fakedock *f);                         /* REC was ever asked for */
/* The state the fake dock is in: "STOP", "PLAY" or "REC"; review 0/1. */
void fakedock_state(fakedock *f, char *name, int cap, int *review);
int fakedock_watchdog_fired(fakedock *f);
/* From now on this command (upper case, NULL none) is answered with "ERR relay fault". */
void fakedock_set_fail(fakedock *f, const char *cmd);
/* From now on this command (upper case, NULL none) is never answered. */
void fakedock_set_mute(fakedock *f, const char *cmd);
/* From now on this key (STOP, PLAY or REC; NULL none) is not pressed, and answered with the state the
 * dock holds as it is ("OK STATE STOP" to PLAY): an answer that is not the one asked for. */
void fakedock_set_ignore(fakedock *f, const char *cmd);

#endif
