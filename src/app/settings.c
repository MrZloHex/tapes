#include "settings.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dsp.h"
#include "recorder.h"
#include "spectro.h"
#include "store.h"
#include "tcfile.h"
#include "textout.h"
#include "theme.h"
#include "wav.h"

void split_start_default(split_start *s)
{
    s->pause_s = 4.0;
    s->quiet_db = -30;
    s->trim = 1;
    s->one_note = 0;
    s->shortest_s = 5;          /* split_params_default */
}

void clean_start_default(clean_start *c)
{
    c->hiss = 1;
    c->strength = 30;           /* the Light preset (clean_preset in dsp.h) */
    c->hum = 1;
    c->hum_hz = 0;
    c->even = 1;
    c->level_db = CLEAN_LEVEL_DEF;
    c->hum_strength = CLEAN_HUM_DEF;
    c->lowcut = 0;
    c->lowcut_hz = CLEAN_LOWCUT_DEF;
    c->highcut = 0;
    c->highcut_hz = CLEAN_HIGHCUT_DEF;
    c->clarity = 0;
    c->clarity_db = CLEAN_CLARITY_DEF;
    c->click = 0;
    c->click_strength = CLEAN_CLICK_DEF;
    c->gate = 0;
    c->gate_db = CLEAN_GATE_DEF;
    c->auto_on = 0;
}

/* NaN or infinity (a hand-edited "nan") passes every comparison: lo then (the callers give
 * the default instead where they can) */
static double clampd(double v, double lo, double hi) { return !isfinite(v) || v < lo ? lo : v > hi ? hi : v; }

/* rec_channel in the file, in REC_CH_* order */
static const char *const CHANNELS[] = { "auto", "left", "right", "both" };
#define N_CHANNELS ((int)(sizeof CHANNELS / sizeof *CHANNELS))

/* view_review and view_library in the file, in SET_VIEW_* order */
static const char *const VIEWS[] = { "wave", "spectrum", "both" };

static int view_of(const char *v, int def)
{
    for (int i = 0; i < 3; i++)
        if (!strcmp(v, VIEWS[i])) return i;
    return def;
}

void settings_default(settings *s)
{
    memset(s, 0, sizeof *s);
    s->style = STYLE_DEFAULT;
    s->volume = 67;
    s->live_text = 1;
    split_start_default(&s->split);
    clean_start_default(&s->clean);
    s->rec_autostop = 1;
    s->rec_autosave = 0;                /* Review first, unless it is asked for */
    s->notify = 1;
    s->rec_speakers = 1;
    s->rec_bits = REC_BITS;
    snprintf(s->language, sizeof s->language, "auto");
    s->tr_after_save = 1;
    s->save_format = AF_WAV;
    for (int i = 0; i < store_count(); i++) {
        const store_codec *c = store_codec_at(i);
        s->save_value[c->format] = c->def;
    }
    s->save_keep_full = 1;
    s->view_review = SET_VIEW_BOTH;     /* the spectrogram with the waveform over it */
    s->view_library = SET_VIEW_BOTH;
    s->rec_autostop_s = REC_AUTOSTOP_S;
    s->disk_warn_min = 10;
    s->time_fmt = SET_TIME_MMSS;
    s->unsure_pct = 50;                 /* SPEECH_UNSURE_P */
    s->spec_cmap = SPEC_CMAP_TAPES;
    s->spec_range_db = (int)SPECTRO_RANGE_DB;
    s->ask_delete = 1;
    s->export_format = AF_WAV;
    for (int i = 0; i < store_count(); i++) {
        const store_codec *c = store_codec_at(i);
        s->export_value[c->format] = c->def;
    }
    s->export_txt = 1;                  /* the text beside the sound, as an export always had */
    s->export_ask = 1;
    snprintf(s->export_name, sizeof s->export_name, "%s", TEXTOUT_PATTERN_DEFAULT);
    s->export_doc = TEXTOUT_DOC_TXT;    /* opens anywhere */
    s->export_proposed = 0;             /* the titles as kept in the library */
    s->doc_times = s->doc_details = s->doc_tags = s->doc_recorded = s->doc_empty = 1;    /* the document as it */
    s->doc_notes = 0;                                                                   /* always was */
    s->doc_layout = TEXTOUT_LINES;
    s->doc_proposed = -1;               /* not chosen in the dialog yet: as export_proposed says */
    s->doc_order = TEXTOUT_AS_LISTED;
    s->dock_auto = 1;
    s->dock_autoctl = 0;                /* the recorder's keys are pressed only when asked to */
    s->dock_hear_s = 120;               /* CT_HEAR_MS */
    s->dock_margin_pct = 10;
    s->dock_margin_min_s = 120;
    s->totape_level_db = SET_TOTAPE_LEVEL_DEF;
    s->totape_header = 1;
    s->totape_leadin_s = 2;               /* TT_LEADIN_S */
    s->backup_keep = 5;
}

/* "export_mp3_kbps" for a format's "save_mp3_kbps" (NULL: it has no setting). */
static const char *export_key(const store_codec *c, char *out, size_t cap)
{
    if (!c->key || strncmp(c->key, "save_", 5)) return NULL;
    snprintf(out, cap, "export_%s", c->key + 5);
    return out;
}

static const char *const BACKUPS[] = { "off", "quit", "daily" };

/* A whole number in lo..hi, else def. */
static int whole_in(const char *v, int lo, int hi, int def);

/* A whole decimal number (nothing else on the line), or -1. */
static int whole(const char *v)
{
    char *end;
    errno = 0;
    long n = strtol(v, &end, 10);
    return *v >= '0' && *v <= '9' && !*end && !errno && n >= 0 && n < 100000 ? (int)n : -1;
}

static int whole_in(const char *v, int lo, int hi, int def)
{
    int n = whole(v);
    return n >= lo && n <= hi ? n : def;
}

/* A fixed preset as starting values: what Review's preset sets, the hum as each side has it. */
static void preset_start(clean_start *c, int preset)
{
    clean_settings cs;
    clean_settings_default(&cs);
    clean_preset(&cs, preset, 50);
    c->hiss = cs.hiss_on;
    c->strength = cs.hiss_strength;
    c->hum = preset > CLEAN_PRESET_OFF;
    c->even = cs.level_on;
    c->level_db = cs.level_db;
    c->hum_strength = cs.hum_strength;
    c->lowcut = cs.lowcut_on;
    c->lowcut_hz = cs.lowcut_hz;
    c->highcut = cs.highcut_on;
    c->highcut_hz = cs.highcut_hz;
    c->clarity = cs.clarity_on;
    c->clarity_db = cs.clarity_db;
    c->click = cs.click_on;
    c->click_strength = cs.click_strength;
    c->gate = cs.gate_on;
    c->gate_db = cs.gate_db;
    c->auto_on = 0;
}

int settings_clean_preset(const clean_start *c)
{
    if (c->auto_on) return CLEAN_PRESET_AUTO;
    for (int p = 0; p < CLEAN_PRESETS; p++) {
        clean_start x = *c;
        preset_start(&x, p);
        /* a knob counts only where its tool is on, as Review compares them */
        int same = x.hiss == c->hiss && (!x.hiss || x.strength == c->strength) && x.hum == c->hum &&
                   (!x.hum || x.hum_strength == c->hum_strength) && x.even == c->even &&
                   (!x.even || fabs(x.level_db - c->level_db) < 1e-9) && x.lowcut == c->lowcut &&
                   (!x.lowcut || x.lowcut_hz == c->lowcut_hz) && x.highcut == c->highcut &&
                   (!x.highcut || x.highcut_hz == c->highcut_hz) && x.clarity == c->clarity &&
                   (!x.clarity || fabs(x.clarity_db - c->clarity_db) < 1e-9) && x.click == c->click &&
                   (!x.click || x.click_strength == c->click_strength) && x.gate == c->gate &&
                   (!x.gate || fabs(x.gate_db - c->gate_db) < 1e-9);
        if (same) return p;
    }
    return -1;
}

void settings_set_clean_preset(clean_start *c, int preset)
{
    if (preset == CLEAN_PRESET_AUTO) c->auto_on = 1;
    else if (preset >= 0 && preset < CLEAN_PRESETS) preset_start(c, preset);   /* the mains (hum_hz) stay */
}

void settings_reset_split_clean(settings *s)
{
    split_start_default(&s->split);
    clean_start_default(&s->clean);
}

void settings_reset_layout(settings *s)
{
    for (int v = 0; v < LAY_VIEWS; v++) lay_state_reset(&s->layout[v]);
}

void settings_reset_all(settings *s)
{
    char root[sizeof s->root];
    int n = s->n_recent;
    int64_t id[SETTINGS_RECENT], at[SETTINGS_RECENT];
    memcpy(root, s->root, sizeof root);
    memcpy(id, s->recent_id, sizeof id);
    memcpy(at, s->recent_at, sizeof at);
    settings_default(s);
    memcpy(s->root, root, sizeof root);
    memcpy(s->recent_id, id, sizeof id);
    memcpy(s->recent_at, at, sizeof at);
    s->n_recent = n;
}

static void trim_eol(char *line)
{
    size_t n = strlen(line);
    while (n && (line[n - 1] == '\n' || line[n - 1] == '\r')) line[--n] = 0;
}

int settings_load(settings *s, const char *path)
{
    settings_default(s);
    FILE *f = tc_fopen(path, "rb");
    if (!f) return errno == ENOENT ? 0 : -1;
    char line[2048];
    int version = 0, old_pause = 0;
    while (fgets(line, sizeof line, f)) {
        size_t len = strlen(line);
        if (len == sizeof line - 1 && line[len - 1] != '\n') {
            /* longer than any setting: the rest of it is not a line of its own, and cut short
             * its value would be another one (a root= of another folder) */
            int c;
            while ((c = fgetc(f)) != EOF && c != '\n') {}
            if (!strncmp(line, "root=", 5))
                fprintf(stderr, "tapes: settings: the library folder is too long a path, not used\n");
            continue;
        }
        trim_eol(line);
        char *eq = strchr(line, '=');
        if (!eq || line[0] == '#') continue;
        *eq = 0;
        const char *k = line, *v = eq + 1;
        if (!strcmp(k, "version")) {
            version = atoi(v);
        } else if (!strcmp(k, "style")) {
            int st = theme_find(v);
            if (st >= 0) s->style = st;
        } else if (!strcmp(k, "size")) {
            int z = atoi(v);
            s->size = z < 0 ? 0 : z > 2 ? 2 : z;
        } else if (!strcmp(k, "output")) {
            snprintf(s->output, sizeof s->output, "%s", v);
        } else if (!strcmp(k, "live_text")) {
            s->live_text = atoi(v) != 0;
        } else if (!strcmp(k, "view_review")) {
            s->view_review = view_of(v, s->view_review);
        } else if (!strcmp(k, "view_library")) {
            s->view_library = view_of(v, s->view_library);
        } else if (!strcmp(k, "split")) {
            /* pause:quiet:trim:one_note */
            double ps, q;
            int tr, one;
            if (sscanf(v, "%lf:%lf:%d:%d", &ps, &q, &tr, &one) == 4) {
                split_start def;
                split_start_default(&def);
                s->split.pause_s = isfinite(ps) ? clampd(ps, 0.5, 10) : def.pause_s;
                s->split.quiet_db = isfinite(q) ? clampd(q, -60, -10) : def.quiet_db;
                old_pause = fabs(ps - 2.0) < 1e-6 && fabs(q + 30) < 1e-6;
                s->split.trim = tr != 0;
                s->split.one_note = one != 0;
            }
        } else if (!strcmp(k, "clean")) {
            /* hiss:strength:hum:hum_hz:even */
            int hi, st, hu, hz, ev;
            if (sscanf(v, "%d:%d:%d:%d:%d", &hi, &st, &hu, &hz, &ev) == 5) {
                s->clean.hiss = hi != 0;
                s->clean.strength = st < 0 ? 0 : st > 100 ? 100 : st;
                s->clean.hum = hu != 0;
                s->clean.hum_hz = hz == 50 || hz == 60 ? hz : 0;
                s->clean.even = ev != 0;
            }
        } else if (!strcmp(k, "clean_more")) {
            /* level_db:hum_strength:lowcut:lowcut_hz:highcut:highcut_hz:clarity:clarity_db:click:click_strength:gate:gate_db
             * (settings files from before it have no such line: the defaults stay) */
            double lv, cl, gt;
            int hs, lc, lh, hc, hh, ca, ck, cs, ga;
            if (sscanf(v, "%lf:%d:%d:%d:%d:%d:%d:%lf:%d:%d:%d:%lf", &lv, &hs, &lc, &lh, &hc, &hh, &ca, &cl, &ck,
                       &cs, &ga, &gt) == 12) {
                clean_start *c = &s->clean;
                c->level_db = isfinite(lv) ? clampd(lv, CLEAN_LEVEL_MIN, CLEAN_LEVEL_MAX) : CLEAN_LEVEL_DEF;
                c->hum_strength = (int)clampd(hs, CLEAN_HUM_MIN, CLEAN_HUM_MAX);
                c->lowcut = lc != 0;
                c->lowcut_hz = (int)clampd(lh, CLEAN_LOWCUT_MIN, CLEAN_LOWCUT_MAX);
                c->highcut = hc != 0;
                c->highcut_hz = (int)clampd(hh, CLEAN_HIGHCUT_MIN, CLEAN_HIGHCUT_MAX);
                c->clarity = ca != 0;
                c->clarity_db = isfinite(cl) ? clampd(cl, CLEAN_CLARITY_MIN, CLEAN_CLARITY_MAX) : CLEAN_CLARITY_DEF;
                c->click = ck != 0;
                c->click_strength = (int)clampd(cs, CLEAN_CLICK_MIN, CLEAN_CLICK_MAX);
                c->gate = ga != 0;
                c->gate_db = isfinite(gt) ? clampd(gt, CLEAN_GATE_MIN, CLEAN_GATE_MAX) : CLEAN_GATE_DEF;
            }
        } else if (!strcmp(k, "clean_auto")) {
            /* Auto chosen (files from before it have no such line: the knobs above) */
            s->clean.auto_on = !strcmp(v, "1");
        } else if (!strncmp(k, "layout_", 7)) {
            /* a view's panel proportions; anything that does not fit leaves the defaults */
            for (int vw = 0; vw < LAY_VIEWS; vw++)
                if (!strcmp(k, lay_view_key(vw))) lay_state_parse(&s->layout[vw], vw, v);
        } else if (!strncmp(k, "tabs_", 5)) {
            /* the tab chosen in each split of a view that turns into tabs when narrow */
            for (int vw = 0; vw < LAY_VIEWS; vw++)
                if (!strcmp(k, lay_tabs_key(vw))) lay_tabs_parse(&s->layout[vw], vw, v);
        } else if (!strcmp(k, "window")) {
            int w, h;
            if (sscanf(v, "%dx%d", &w, &h) == 2 && w > 0 && h > 0 && w < 20000 && h < 20000) {
                s->win_w = w;
                s->win_h = h;
            }
        } else if (!strcmp(k, "volume")) {
            int vol = atoi(v);
            s->volume = vol < 0 ? 0 : vol > 100 ? 100 : vol;
        } else if (!strcmp(k, "root")) {
            /* cut short it would name another folder: none, as if there were no line */
            if (strlen(v) < sizeof s->root) snprintf(s->root, sizeof s->root, "%s", v);
            else fprintf(stderr, "tapes: settings: the library folder is too long a path, not used\n");
        } else if (!strcmp(k, "input")) {
            snprintf(s->input, sizeof s->input, "%s", v);
        } else if (!strcmp(k, "input_dock")) {
            s->input_dock_skip = !strcmp(v, "skip");    /* "auto" (and files from before it: no line) */
        } else if (!strcmp(k, "rec_autostop")) {
            s->rec_autostop = atoi(v) != 0;
        } else if (!strcmp(k, "rec_autosave")) {
            s->rec_autosave = !strcmp(v, "1");                     /* anything but 1: off */
        } else if (!strcmp(k, "notify")) {
            s->notify = strcmp(v, "0") != 0;
        } else if (!strcmp(k, "rec_speakers")) {
            s->rec_speakers = atoi(v);          /* 1 was "on" before there were three */
            if (s->rec_speakers < 0 || s->rec_speakers > 2) s->rec_speakers = 1;
        } else if (!strcmp(k, "rec_wait")) {
            s->rec_wait = atoi(v) != 0;
        } else if (!strcmp(k, "rec_channel")) {
            s->rec_channel = 0;                     /* unknown: auto */
            for (int i = 0; i < N_CHANNELS; i++)
                if (!strcmp(v, CHANNELS[i])) s->rec_channel = i;
        } else if (!strcmp(k, "rec_slow")) {
            s->rec_slow = atoi(v) == 1;
        } else if (!strcmp(k, "dock_port")) {
            snprintf(s->dock_port, sizeof s->dock_port, "%s", v);
        } else if (!strcmp(k, "rec_bits")) {
            s->rec_bits = !strcmp(v, "16") ? 16 : REC_BITS;     /* anything else: the default */
        } else if (!strcmp(k, "model_path")) {
            snprintf(s->model_path, sizeof s->model_path, "%s", v);
        } else if (!strcmp(k, "language")) {
            snprintf(s->language, sizeof s->language, "%s", *v ? v : "auto");
        } else if (!strcmp(k, "transcribe_after_save")) {
            s->tr_after_save = atoi(v) != 0;
        } else if (!strcmp(k, "save_format")) {
            const store_codec *c = store_codec_by_id(v);
            s->save_format = c ? c->format : AF_WAV;                    /* anything else: WAV */
        } else if (!strcmp(k, "save_keep_full")) {
            s->save_keep_full = strcmp(v, "0") != 0;                   /* anything but 0: kept */
        } else if (!strncmp(k, "save_", 5)) {
            /* a format's setting: one of the values it offers, or its default */
            for (int i = 0; i < store_count(); i++) {
                const store_codec *c = store_codec_at(i);
                if (c->key && !strcmp(k, c->key)) s->save_value[c->format] = store_value(c, whole(v));
            }
        } else if (!strcmp(k, "split_shortest")) {
            /* the Shortest knob's starting value (files from before it: 5 s) */
            char *end;
            double v2 = strtod(v, &end);
            if (end != v && !*end && isfinite(v2)) s->split.shortest_s = clampd(round(v2), 0, 30);
        } else if (!strcmp(k, "rec_autostop_s")) {
            s->rec_autostop_s = whole_in(v, SET_AUTOSTOP_MIN, SET_AUTOSTOP_MAX, REC_AUTOSTOP_S);
        } else if (!strcmp(k, "disk_warn_min")) {
            s->disk_warn_min = whole_in(v, 1, SET_DISK_WARN_MAX, 10);
        } else if (!strcmp(k, "time_format")) {
            s->time_fmt = !strcmp(v, "hms") ? SET_TIME_HMS : SET_TIME_MMSS;
        } else if (!strcmp(k, "reduce_motion")) {
            s->reduce_motion = !strcmp(v, "1");
        } else if (!strcmp(k, "speech_threads")) {
            s->tr_threads = whole_in(v, 0, SET_THREADS_MAX, 0);
        } else if (!strcmp(k, "unsure_pct")) {
            s->unsure_pct = whole_in(v, SET_UNSURE_MIN, SET_UNSURE_MAX, 50);
        } else if (!strcmp(k, "speech_gpu")) {
            s->gpu_off = !strcmp(v, "off");                         /* anything else: auto */
        } else if (!strcmp(k, "spec_colours")) {
            int m = spectro_cmap_find(v);
            s->spec_cmap = m >= 0 ? m : SPEC_CMAP_TAPES;
        } else if (!strcmp(k, "spec_range")) {
            s->spec_range_db = whole_in(v, SET_RANGE_MIN, SET_RANGE_MAX, (int)SPECTRO_RANGE_DB);
        } else if (!strcmp(k, "ask_delete")) {
            s->ask_delete = strcmp(v, "0") != 0;                    /* anything but 0: asks */
        } else if (!strcmp(k, "export_format")) {
            const store_codec *c = store_codec_by_id(v);
            s->export_format = c ? c->format : AF_WAV;
        } else if (!strcmp(k, "export_txt") || !strcmp(k, "export_srt") || !strcmp(k, "export_vtt") ||
                   !strcmp(k, "export_ask")) {
            int *t = !strcmp(k, "export_txt") ? &s->export_txt : !strcmp(k, "export_srt") ? &s->export_srt
                   : !strcmp(k, "export_vtt") ? &s->export_vtt : &s->export_ask;
            if (!strcmp(v, "0") || !strcmp(v, "1")) *t = v[0] == '1';     /* anything else: the default */
        } else if (!strcmp(k, "export_name")) {
            /* a pattern with something in it, short enough to keep whole; else the default */
            const char *p = v;
            while (*p == ' ') p++;
            if (*p && strlen(v) < sizeof s->export_name) snprintf(s->export_name, sizeof s->export_name, "%s", v);
        } else if (!strcmp(k, "export_doc")) {
            s->export_doc = TEXTOUT_DOC_TXT;                        /* one not known: the default */
            for (int i = 0; i < TEXTOUT_DOC_COUNT; i++)
                if (!strcmp(v, textout_doc_ext(i) + 1)) s->export_doc = i;
        } else if (!strcmp(k, "export_proposed")) {
            s->export_proposed = !strcmp(v, "1");
        } else if (!strcmp(k, "export_doc_times") || !strcmp(k, "export_doc_details") || !strcmp(k, "export_doc_tags") ||
                   !strcmp(k, "export_doc_recorded") || !strcmp(k, "export_doc_notes") || !strcmp(k, "export_doc_empty")) {
            int *t = !strcmp(k, "export_doc_times") ? &s->doc_times : !strcmp(k, "export_doc_details") ? &s->doc_details
                   : !strcmp(k, "export_doc_tags") ? &s->doc_tags : !strcmp(k, "export_doc_recorded") ? &s->doc_recorded
                   : !strcmp(k, "export_doc_notes") ? &s->doc_notes : &s->doc_empty;
            if (!strcmp(v, "0") || !strcmp(v, "1")) *t = v[0] == '1';      /* anything else: the default stays */
        } else if (!strcmp(k, "export_doc_layout")) {
            s->doc_layout = !strcmp(v, "paragraphs") ? TEXTOUT_PARAS : TEXTOUT_LINES;
        } else if (!strcmp(k, "export_doc_titles")) {
            s->doc_proposed = !strcmp(v, "proposed") ? 1 : !strcmp(v, "kept") ? 0 : -1;
        } else if (!strcmp(k, "export_doc_order")) {
            s->doc_order = !strcmp(v, "tape") ? TEXTOUT_TAPE_ORDER : TEXTOUT_AS_LISTED;
        } else if (!strcmp(k, "export_dir")) {
            if (strlen(v) < sizeof s->export_dir) snprintf(s->export_dir, sizeof s->export_dir, "%s", v);
        } else if (!strncmp(k, "export_", 7)) {
            for (int i = 0; i < store_count(); i++) {
                const store_codec *c = store_codec_at(i);
                char ek[64];
                if (export_key(c, ek, sizeof ek) && !strcmp(k, ek)) s->export_value[c->format] = store_value(c, whole(v));
            }
        } else if (!strcmp(k, "dock_auto")) {
            s->dock_auto = strcmp(v, "0") != 0;                    /* anything but 0: looks by itself */
        } else if (!strcmp(k, "dock_autoctl")) {
            s->dock_autoctl = !strcmp(v, "1");                     /* anything but 1: off */
        } else if (!strcmp(k, "dock_hear_s")) {
            s->dock_hear_s = whole_in(v, SET_HEAR_MIN, SET_HEAR_MAX, 120);
        } else if (!strcmp(k, "dock_margin_pct")) {
            s->dock_margin_pct = whole_in(v, 0, SET_MARGIN_MAX, 10);
        } else if (!strcmp(k, "dock_margin_min_s")) {
            s->dock_margin_min_s = whole_in(v, 0, SET_MARGIN_MIN_MAX, 120);
        } else if (!strcmp(k, "totape_level_db")) {
            char *end;                          /* dB: at or below 0, so not a whole() */
            long db = strtol(v, &end, 10);
            s->totape_level_db = end != v && !*end && db >= SET_TOTAPE_LEVEL_MIN && db <= SET_TOTAPE_LEVEL_MAX
                                     ? (int)db : SET_TOTAPE_LEVEL_DEF;
        } else if (!strcmp(k, "totape_header")) {
            s->totape_header = atoi(v) != 0;
        } else if (!strcmp(k, "totape_leadin_s")) {
            s->totape_leadin_s = whole_in(v, SET_LEADIN_MIN, SET_LEADIN_MAX, 2);
        } else if (!strcmp(k, "backup_auto")) {
            s->backup_auto = SET_BACKUP_OFF;
            for (int i = 0; i < 3; i++)
                if (!strcmp(v, BACKUPS[i])) s->backup_auto = i;
        } else if (!strcmp(k, "backup_keep")) {
            s->backup_keep = whole_in(v, 1, SET_KEEP_MAX, 5);
        } else if (!strcmp(k, "backup_audio")) {
            s->backup_audio = !strcmp(v, "1");
        } else if (!strcmp(k, "gpu_ready")) {
            if (s->n_gpu_ready < SETTINGS_GPU_READY && v[0] && strlen(v) < sizeof s->gpu_ready[0])
                snprintf(s->gpu_ready[s->n_gpu_ready++], sizeof s->gpu_ready[0], "%s", v);
        } else if (!strcmp(k, "speed")) {
            /* audio:wall:model file name, "@device" after it on a GPU */
            double au, wa;
            int used = 0;
            if (s->n_speed < SETTINGS_SPEEDS && sscanf(v, "%lf:%lf:%n", &au, &wa, &used) == 2 && used > 0 &&
                v[used] && au > 0 && wa > 0 && au < 1e9 && wa < 1e9) {
                snprintf(s->speed[s->n_speed].model, sizeof s->speed[0].model, "%s", v + used);
                s->speed[s->n_speed].audio_s = au;
                s->speed[s->n_speed].wall_s = wa;
                s->n_speed++;
            }
        } else if (!strcmp(k, "recent")) {
            /* id@time,id@time,... */
            s->n_recent = 0;
            for (const char *p = v; *p && s->n_recent < SETTINGS_RECENT;) {
                long long id, at;
                if (sscanf(p, "%lld@%lld", &id, &at) == 2 && id > 0) {
                    s->recent_id[s->n_recent] = id;
                    s->recent_at[s->n_recent] = at;
                    s->n_recent++;
                }
                const char *c = strchr(p, ',');
                if (!c) break;
                p = c + 1;
            }
        }
    }
    /* the old default (a pause of 2 s) cut notes in continuous speech: a file from before
     * settings had a version (written by an older Tapes) that never left it takes the new
     * one. A file with a version chose 2 s itself and keeps it. */
    if (version < SETTINGS_VERSION && old_pause) s->split.pause_s = 4.0;
    /* a read error part way: what was read stays, but the caller must not write the file back */
    int rc = ferror(f) ? -1 : 0;
    fclose(f);
    return rc;
}

int settings_save(const settings *s, const char *path)
{
    /* written beside it, then put in its place: a crash or a full disk while
     * writing leaves the old settings, never half a file */
    char tmp[1200];
    if (snprintf(tmp, sizeof tmp, "%s.part", path) >= (int)sizeof tmp) return -1;
    FILE *f = tc_fopen(tmp, "wb");
    if (!f) return -1;
    fprintf(f, "# tapes settings\nversion=%d\nstyle=%s\nsize=%d\nwindow=%dx%d\nvolume=%d\nroot=%s\nrecent=",
            SETTINGS_VERSION, theme_get(s->style)->key, s->size, s->win_w, s->win_h, s->volume, s->root);
    for (int i = 0; i < s->n_recent; i++)
        fprintf(f, "%s%lld@%lld", i ? "," : "", (long long)s->recent_id[i], (long long)s->recent_at[i]);
    fprintf(f, "\ninput=%s\ninput_dock=%s\noutput=%s\nrec_autostop=%d\nrec_speakers=%d\nrec_wait=%d\nrec_channel=%s\n"
            "rec_bits=%d\nlive_text=%d\nrec_slow=%d\ndock_port=%s\n",
            s->input, s->input_dock_skip ? "skip" : "auto", s->output, s->rec_autostop, s->rec_speakers, s->rec_wait,
            CHANNELS[s->rec_channel >= 0 && s->rec_channel < N_CHANNELS ? s->rec_channel : 0],
            s->rec_bits == 16 ? 16 : REC_BITS, s->live_text, s->rec_slow ? 1 : 0, s->dock_port);
    fprintf(f, "rec_autosave=%d\nnotify=%d\n", s->rec_autosave ? 1 : 0, s->notify ? 1 : 0);
    fprintf(f, "view_review=%s\nview_library=%s\n", VIEWS[s->view_review >= 0 && s->view_review < 3 ? s->view_review : 2],
            VIEWS[s->view_library >= 0 && s->view_library < 3 ? s->view_library : 2]);
    fprintf(f, "split=%.2f:%.1f:%d:%d\nclean=%d:%d:%d:%d:%d\n", s->split.pause_s, s->split.quiet_db, s->split.trim,
            s->split.one_note, s->clean.hiss, s->clean.strength, s->clean.hum, s->clean.hum_hz, s->clean.even);
    const clean_start *cm = &s->clean;
    fprintf(f, "clean_more=%.1f:%d:%d:%d:%d:%d:%d:%.1f:%d:%d:%d:%.1f\n", cm->level_db, cm->hum_strength, cm->lowcut,
            cm->lowcut_hz, cm->highcut, cm->highcut_hz, cm->clarity, cm->clarity_db, cm->click, cm->click_strength,
            cm->gate, cm->gate_db);
    fprintf(f, "clean_auto=%d\n", cm->auto_on ? 1 : 0);
    fprintf(f, "split_shortest=%.0f\n", isfinite(s->split.shortest_s) ? clampd(s->split.shortest_s, 0, 30) : 5.0);
    fprintf(f, "rec_autostop_s=%d\ndisk_warn_min=%d\ntime_format=%s\nreduce_motion=%d\nspeech_threads=%d\n"
            "unsure_pct=%d\nspec_colours=%s\nspec_range=%d\nask_delete=%d\n",
            s->rec_autostop_s >= SET_AUTOSTOP_MIN && s->rec_autostop_s <= SET_AUTOSTOP_MAX ? s->rec_autostop_s
                                                                                           : REC_AUTOSTOP_S,
            s->disk_warn_min >= 1 && s->disk_warn_min <= SET_DISK_WARN_MAX ? s->disk_warn_min : 10,
            s->time_fmt == SET_TIME_HMS ? "hms" : "mmss", s->reduce_motion ? 1 : 0,
            s->tr_threads >= 0 && s->tr_threads <= SET_THREADS_MAX ? s->tr_threads : 0,
            s->unsure_pct >= SET_UNSURE_MIN && s->unsure_pct <= SET_UNSURE_MAX ? s->unsure_pct : 50,
            spectro_cmap_key(s->spec_cmap),
            s->spec_range_db >= SET_RANGE_MIN && s->spec_range_db <= SET_RANGE_MAX ? s->spec_range_db
                                                                                   : (int)SPECTRO_RANGE_DB,
            s->ask_delete ? 1 : 0);
    fprintf(f, "speech_gpu=%s\n", s->gpu_off ? "off" : "auto");
    {
        const store_codec *ec = store_codec_of(s->export_format);
        fprintf(f, "export_format=%s\nexport_txt=%d\nexport_srt=%d\nexport_vtt=%d\nexport_ask=%d\nexport_name=%s\n"
                "export_dir=%s\n",
                ec ? ec->id : "wav", s->export_txt ? 1 : 0, s->export_srt ? 1 : 0, s->export_vtt ? 1 : 0,
                s->export_ask ? 1 : 0, s->export_name[0] ? s->export_name : TEXTOUT_PATTERN_DEFAULT, s->export_dir);
        fprintf(f, "export_doc=%s\nexport_proposed=%d\n",
                textout_doc_ext(s->export_doc >= 0 && s->export_doc < TEXTOUT_DOC_COUNT ? s->export_doc : 0) + 1,
                s->export_proposed ? 1 : 0);
        fprintf(f, "export_doc_times=%d\nexport_doc_details=%d\nexport_doc_tags=%d\nexport_doc_recorded=%d\n"
                "export_doc_notes=%d\nexport_doc_empty=%d\nexport_doc_layout=%s\nexport_doc_titles=%s\n"
                "export_doc_order=%s\n",
                s->doc_times ? 1 : 0, s->doc_details ? 1 : 0, s->doc_tags ? 1 : 0, s->doc_recorded ? 1 : 0,
                s->doc_notes ? 1 : 0, s->doc_empty ? 1 : 0, s->doc_layout == TEXTOUT_PARAS ? "paragraphs" : "lines",
                s->doc_proposed < 0 ? "auto" : s->doc_proposed ? "proposed" : "kept", s->doc_order == TEXTOUT_TAPE_ORDER ? "tape" : "listed");
        for (int i = 0; i < store_count(); i++) {
            const store_codec *c = store_codec_at(i);
            char ek[64];
            if (export_key(c, ek, sizeof ek)) fprintf(f, "%s=%d\n", ek, store_value(c, s->export_value[c->format]));
        }
        fprintf(f, "dock_auto=%d\ndock_autoctl=%d\ndock_hear_s=%d\ndock_margin_pct=%d\ndock_margin_min_s=%d\n",
                s->dock_auto ? 1 : 0, s->dock_autoctl ? 1 : 0,
                s->dock_hear_s >= SET_HEAR_MIN && s->dock_hear_s <= SET_HEAR_MAX ? s->dock_hear_s : 120,
                s->dock_margin_pct >= 0 && s->dock_margin_pct <= SET_MARGIN_MAX ? s->dock_margin_pct : 10,
                s->dock_margin_min_s >= 0 && s->dock_margin_min_s <= SET_MARGIN_MIN_MAX ? s->dock_margin_min_s : 120);
        fprintf(f, "totape_level_db=%d\ntotape_header=%d\ntotape_leadin_s=%d\n",
                s->totape_level_db >= SET_TOTAPE_LEVEL_MIN && s->totape_level_db <= SET_TOTAPE_LEVEL_MAX
                    ? s->totape_level_db : SET_TOTAPE_LEVEL_DEF,
                s->totape_header ? 1 : 0,
                s->totape_leadin_s >= SET_LEADIN_MIN && s->totape_leadin_s <= SET_LEADIN_MAX ? s->totape_leadin_s : 2);
        fprintf(f, "backup_auto=%s\nbackup_keep=%d\nbackup_audio=%d\n",
                BACKUPS[s->backup_auto >= 0 && s->backup_auto < 3 ? s->backup_auto : 0],
                s->backup_keep >= 1 && s->backup_keep <= SET_KEEP_MAX ? s->backup_keep : 5, s->backup_audio ? 1 : 0);
    }
    for (int v = 0; v < LAY_VIEWS; v++) {
        char lay[16 * LAY_SLOTS * LAY_SPLITS];
        if (lay_state_format(&s->layout[v], v, lay, sizeof lay)) fprintf(f, "%s=%s\n", lay_view_key(v), lay);
        if (lay_tabs_format(&s->layout[v], v, lay, sizeof lay)) fprintf(f, "%s=%s\n", lay_tabs_key(v), lay);
    }
    const store_codec *fmt = store_codec_of(s->save_format);
    fprintf(f, "model_path=%s\nlanguage=%s\ntranscribe_after_save=%d\nsave_format=%s\nsave_keep_full=%d\n",
            s->model_path, s->language, s->tr_after_save, fmt ? fmt->id : "wav", s->save_keep_full ? 1 : 0);
    for (int i = 0; i < store_count(); i++) {
        const store_codec *c = store_codec_at(i);
        if (c->key) fprintf(f, "%s=%d\n", c->key, store_value(c, s->save_value[c->format]));
    }
    for (int i = 0; i < s->n_speed; i++)
        fprintf(f, "speed=%.3f:%.3f:%s\n", s->speed[i].audio_s, s->speed[i].wall_s, s->speed[i].model);
    for (int i = 0; i < s->n_gpu_ready; i++) fprintf(f, "gpu_ready=%s\n", s->gpu_ready[i]);
    int rc = ferror(f) ? -1 : 0;
    if (fclose(f) != 0) rc = -1;
    if (rc == 0 && tc_rename(tmp, path) != 0) rc = -1;
    if (rc != 0) tc_remove(tmp);
    return rc;
}

void settings_add_recent(settings *s, int64_t id, int64_t at)
{
    int64_t ids[SETTINGS_RECENT], ats[SETTINGS_RECENT];
    int n = 0;
    ids[n] = id;
    ats[n++] = at;
    for (int i = 0; i < s->n_recent && n < SETTINGS_RECENT; i++)
        if (s->recent_id[i] != id) {
            ids[n] = s->recent_id[i];
            ats[n++] = s->recent_at[i];
        }
    memcpy(s->recent_id, ids, sizeof ids);
    memcpy(s->recent_at, ats, sizeof ats);
    s->n_recent = n;
}

void settings_add_speed(settings *s, const char *model, double audio_s, double wall_s)
{
    if (!model || !model[0] || !(audio_s > 0) || !(wall_s > 0)) return;
    int i = 0;
    while (i < s->n_speed && strcmp(s->speed[i].model, model)) i++;
    double au = 0, wa = 0;
    if (i < s->n_speed) {
        au = s->speed[i].audio_s * 0.5;
        wa = s->speed[i].wall_s * 0.5;
    } else if (s->n_speed < SETTINGS_SPEEDS) {
        i = s->n_speed++;
    } else {
        i = SETTINGS_SPEEDS - 1;            /* the last one (least recently measured) goes */
    }
    /* the newest record first */
    memmove(&s->speed[1], &s->speed[0], (size_t)i * sizeof s->speed[0]);
    snprintf(s->speed[0].model, sizeof s->speed[0].model, "%s", model);
    s->speed[0].audio_s = au + audio_s;
    s->speed[0].wall_s = wa + wall_s;
}

double settings_speed(const settings *s, const char *model)
{
    for (int i = 0; model && i < s->n_speed; i++)
        if (!strcmp(s->speed[i].model, model)) return s->speed[i].audio_s / s->speed[i].wall_s;
    return 0;
}

int settings_gpu_ready(const settings *s, const char *key)
{
    if (!key || !key[0]) return 0;
    for (int i = 0; i < s->n_gpu_ready; i++)
        if (!strcmp(s->gpu_ready[i], key)) return 1;
    return settings_speed(s, key) > 0;          /* it has run there before this was kept */
}

void settings_add_gpu_ready(settings *s, const char *key)
{
    if (!key || !key[0] || strlen(key) >= sizeof s->gpu_ready[0] || strpbrk(key, "\r\n")) return;
    int i = 0;
    while (i < s->n_gpu_ready && strcmp(s->gpu_ready[i], key)) i++;
    if (i == s->n_gpu_ready) i = s->n_gpu_ready < SETTINGS_GPU_READY ? s->n_gpu_ready++ : SETTINGS_GPU_READY - 1;
    memmove(&s->gpu_ready[1], &s->gpu_ready[0], (size_t)i * sizeof s->gpu_ready[0]);    /* the newest first */
    snprintf(s->gpu_ready[0], sizeof s->gpu_ready[0], "%s", key);
}
