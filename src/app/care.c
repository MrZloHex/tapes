#include "care.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "tcfile.h"

typedef struct {
    int kind, with_audio, keep, automatic;
    char root[1024];
    libcare_progress pr;
    int rc;
    char made[1300], err[300];
    int pruned;
    int64_t made_bytes;
    libcare_report rep;
    libcare_usage use;
} care_job;

static void care_run(void *d)
{
    care_job *j = d;
    if (j->kind == CARE_BACKUP) {
        j->rc = libcare_backup(j->root, j->with_audio, (int64_t)time(NULL), &j->pr, j->made, sizeof j->made, j->err,
                               sizeof j->err);
        if (j->rc == TC_OK) j->pruned = libcare_prune(j->root, j->keep);
        libcare_usage_of(j->root, &j->use);
        FILE *f = j->rc == TC_OK ? tc_fopen(j->made, "rb") : NULL;
        if (f) {
            if (fseek(f, 0, SEEK_END) == 0) j->made_bytes = ftell(f);
            fclose(f);
        }
        if (j->with_audio) j->made_bytes += j->use.audio_bytes;
    } else if (j->kind == CARE_CHECK) {
        j->rc = libcare_check(j->root, &j->pr, &j->rep, j->err, sizeof j->err);
    } else {
        j->rc = libcare_usage_of(j->root, &j->use);
    }
}

static void care_done(void *ctx, void *d)
{
    app *a = ctx;
    care_job *j = d;
    if (a) {
        app_care *c = &a->care;
        c->busy = CARE_NONE;
        if (j->kind == CARE_USAGE || j->kind == CARE_BACKUP) {
            c->use = j->use;
            c->have_use = 1;
            c->use_at = SDL_GetTicks();
        }
        if (j->kind == CARE_BACKUP) {
            c->last = CARE_BACKUP;
            char sz[32];
            if (j->rc == TC_OK) {
                fmt_size(sz, sizeof sz, j->made_bytes);
                snprintf(c->msg, sizeof c->msg, "%s backup made: %s (%s%s)", j->automatic ? "daily" : "a", path_name(j->made),
                         sz, j->with_audio ? ", with the sound files" : "");
                c->msg_k = K_GREEN;
            } else {
                snprintf(c->msg, sizeof c->msg, "no backup: %.250s", j->err[0] ? j->err : tc_strerror(j->rc));
                c->msg_k = K_RED;
            }
            app_notice(a, c->msg_k, 8000, "%s", c->msg);
        } else if (j->kind == CARE_CHECK) {
            c->last = CARE_CHECK;
            if (j->rc == TC_OK) {
                c->rep = j->rep;
                c->have_rep = 1;
                int bad = !j->rep.db_ok || j->rep.missing_originals || j->rep.missing_cleaned;
                if (!bad)
                    snprintf(c->msg, sizeof c->msg, "the library is fine: the database checks out, and the sound of all %lld notes is there",
                             (long long)j->rep.notes);
                else if (!j->rep.db_ok)
                    snprintf(c->msg, sizeof c->msg, "the database has faults: restore a backup (see below)");
                else
                    snprintf(c->msg, sizeof c->msg, "%lld sound file%s missing (see below)",
                             (long long)(j->rep.missing_originals + j->rep.missing_cleaned),
                             j->rep.missing_originals + j->rep.missing_cleaned == 1 ? "" : "s");
                c->msg_k = bad ? K_ORANGE : K_GREEN;
            } else {
                snprintf(c->msg, sizeof c->msg, "the library could not be checked: %.250s", j->err[0] ? j->err : tc_strerror(j->rc));
                c->msg_k = K_RED;
            }
            app_notice(a, c->msg_k, 8000, "%s", c->msg);
        }
    }
    free(j);
}

static int start(app *a, int kind, int with_audio, int automatic)
{
    app_care *c = &a->care;
    if (c->busy) {
        if (kind != CARE_USAGE) app_notice(a, K_ORANGE, 5000, "wait a moment: the last one is still under way");
        return -1;
    }
    care_job *j = calloc(1, sizeof *j);
    if (!j) return -1;
    j->kind = kind;
    j->with_audio = with_audio;
    j->automatic = automatic;
    j->keep = a->set.backup_keep >= 1 && a->set.backup_keep <= SET_KEEP_MAX ? a->set.backup_keep : 5;
    snprintf(j->root, sizeof j->root, "%s", a->root);
    c->done = c->total = 0;
    c->stop = 0;
    j->pr.done = &c->done;
    j->pr.total = &c->total;
    j->pr.stop = &c->stop;
    c->busy = kind;
    if (!jobs_submit_lane(a->jobs, JOB_LANE_LIBRARY, care_run, care_done, j)) {   /* care_done(NULL, j) ran */
        c->busy = CARE_NONE;
        return -1;
    }
    return 0;
}

int care_usage(app *a) { return start(a, CARE_USAGE, 0, 0); }

int care_backup(app *a, int with_audio)
{
    if (app_recording(a)) {
        /* the database is in use for the side being recorded: a copy now would be one of a moment
         * that is over soon; after the side is better */
        app_notice(a, K_ORANGE, 6000, "the backup waits: a recording is running");
        return -1;
    }
    return start(a, CARE_BACKUP, with_audio, 0);
}

int care_check(app *a) { return start(a, CARE_CHECK, 0, 0); }

void care_tick(app *a)
{
    app_care *c = &a->care;
    if (a->set.backup_auto != SET_BACKUP_DAILY || !a->save_settings || !a->lib || c->busy || app_recording(a)) return;
    Uint64 now = SDL_GetTicks();
    if (now < c->next_auto) return;
    c->next_auto = now + 3600 * 1000;               /* the next look in an hour */
    if (libcare_due(a->root, SET_BACKUP_DAILY, (int64_t)time(NULL))) start(a, CARE_BACKUP, a->set.backup_audio, 1);
}

void care_quit(app *a)
{
    if (a->set.backup_auto != SET_BACKUP_QUIT || !a->save_settings || !a->lib) return;
    char made[1300], err[300];
    int keep = a->set.backup_keep >= 1 && a->set.backup_keep <= SET_KEEP_MAX ? a->set.backup_keep : 5;
    if (libcare_backup(a->root, 0, (int64_t)time(NULL), NULL, made, sizeof made, err, sizeof err) == TC_OK)
        libcare_prune(a->root, keep);
    else
        fprintf(stderr, "tapes: no backup on quit: %s\n", err);
}
