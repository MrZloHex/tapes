/* tapes-cli: try the core on real WAV files. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <time.h>
#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#endif

#include "dsp.h"
#include "espflash.h"
#include "resample.h"
#include "speech.h"
#include "split.h"
#include "tcfile.h"
#include "wav.h"

static int usage(void)
{
    fputs("usage:\n"
          "  tapes-cli info in.wav\n"
          "  tapes-cli clean in.wav out.wav [--hiss N] [--hum 50|60] [--level] [--speed F]\n"
          "      [--hum-strength 0..100] [--target DB] [--lowcut HZ] [--highcut HZ] [--clarity DB]\n"
          "      [--click 0..100] [--gate DB]   (--hum-strength after --hum; --target also turns --level on)\n"
          "  tapes-cli split in.wav [--pause S] [--quieter DB] [--shortest S]\n"
          "  tapes-cli seed-demo <new-or-empty-dir>   (demo library for GUI development)\n"
          "  tapes-cli transcribe <model.bin> <in.wav> [--lang xx] [--vad FILE] [--threads N] [--cpu]\n"
          "      prints \"mm:ss  text\" lines and the language; --lang auto (default) detects it;\n"
          "      --threads defaults to the physical cores, at most 8; --cpu: on the processor\n"
          "      even where a graphics card is found.\n"
          "      The speech detector " TAPES_VAD_FILE " is looked for next to tapes-cli.\n"
          "  tapes-cli flash-dock <port> <tapes-dock-version.bin>\n"
          "      writes the dock's firmware through the board's COM socket (the USB-to-serial one),\n"
          "      as Firmware update in the Dock view does; prints what was sent and answered.\n",
          stderr);
    return 2;
}

int cmd_seed_demo(const char *root);   /* seed.c */

static int fail(const char *what, int rc)
{
    fprintf(stderr, "tapes-cli: %s: %s\n", what, tc_strerror(rc));
    return 1;
}

static int cmd_info(const char *path)
{
    float *x;
    int64_t n;
    int sr;
    int rc = wav_read(path, &x, &n, &sr);
    if (rc != TC_OK) return fail(path, rc);
    float peak, rms;
    dsp_level(x, n, &peak, &rms);
    printf("sample rate: %d Hz\nframes:      %lld\nduration:    %.2f s\n"
           "peak:        %.1f dBFS\nrms:         %.1f dBFS\nnoise floor: %.1f dBFS\n",
           sr, (long long)n, (double)n / sr, peak, rms, dsp_noise_floor_db(x, n, sr));
    free(x);
    return 0;
}

static int cmd_clean(int argc, char **argv)
{
    clean_settings s;
    clean_settings_default(&s);
    s.hiss_on = s.hum_on = s.level_on = s.speed_on = 0;
    for (int i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "--hiss") && i + 1 < argc) { s.hiss_on = 1; s.hiss_strength = atoi(argv[++i]); }
        else if (!strcmp(argv[i], "--hum") && i + 1 < argc) { s.hum_on = 1; s.hum_f0 = atoi(argv[++i]); }
        else if (!strcmp(argv[i], "--level")) s.level_on = 1;
        else if (!strcmp(argv[i], "--target") && i + 1 < argc) { s.level_on = 1; s.level_db = atof(argv[++i]); }
        else if (!strcmp(argv[i], "--hum-strength") && i + 1 < argc) s.hum_strength = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--lowcut") && i + 1 < argc) { s.lowcut_on = 1; s.lowcut_hz = atoi(argv[++i]); }
        else if (!strcmp(argv[i], "--highcut") && i + 1 < argc) { s.highcut_on = 1; s.highcut_hz = atoi(argv[++i]); }
        else if (!strcmp(argv[i], "--clarity") && i + 1 < argc) { s.clarity_on = 1; s.clarity_db = atof(argv[++i]); }
        else if (!strcmp(argv[i], "--click") && i + 1 < argc) { s.click_on = 1; s.click_strength = atoi(argv[++i]); }
        else if (!strcmp(argv[i], "--gate") && i + 1 < argc) { s.gate_on = 1; s.gate_db = atof(argv[++i]); }
        else if (!strcmp(argv[i], "--speed") && i + 1 < argc) { s.speed_on = 1; s.speed_coarse = atof(argv[++i]); }
        else return usage();
    }
    float *x, *y;
    int64_t n, m;
    int sr;
    if (!strcmp(argv[0], argv[1])) {        /* a failed write would leave neither */
        fprintf(stderr, "clean: the output must be another file than the input\n");
        return 2;
    }
    int rc = wav_read(argv[0], &x, &n, &sr);
    if (rc != TC_OK) return fail(argv[0], rc);
    rc = clean_apply(x, n, sr, &s, &y, &m);
    free(x);
    if (rc != TC_OK) return fail("clean", rc);
    rc = wav_write(argv[1], y, m, sr);
    if (rc != TC_OK) { free(y); return fail(argv[1], rc); }
    printf("wrote %s: %.2f s, noise floor %.1f dBFS\n", argv[1], (double)m / sr, dsp_noise_floor_db(y, m, sr));
    free(y);
    return 0;
}

static int cmd_split(int argc, char **argv)
{
    split_params p;
    split_params_default(&p);
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--pause") && i + 1 < argc) p.pause_longer_than_s = atof(argv[++i]);
        else if (!strcmp(argv[i], "--quieter") && i + 1 < argc) p.quieter_than_db = atof(argv[++i]);
        else if (!strcmp(argv[i], "--shortest") && i + 1 < argc) p.shortest_note_s = atof(argv[++i]);
        else return usage();
    }
    float *x;
    int64_t n, count;
    int sr;
    split_note *notes;
    int rc = wav_read(argv[0], &x, &n, &sr);
    if (rc != TC_OK) return fail(argv[0], rc);
    rc = split_notes(x, n, sr, &p, &notes, &count);
    free(x);
    if (rc != TC_OK) return fail("split", rc);
    for (int64_t i = 0; i < count; i++) {
        double a = (double)notes[i].start_frame / sr, b = (double)notes[i].end_frame / sr;
        printf("note %lld: %8.2f s - %8.2f s  (%.2f s)\n", (long long)(i + 1), a, b, b - a);
    }
    if (count == 0) puts("no notes found");
    free(notes);
    return 0;
}

/* The directory this program lives in, with a trailing separator ("" if unknown). */
static void exe_dir(const char *argv0, char *out, size_t cap)
{
    if (tc_exe_dir(out, cap)) return;
    snprintf(out, cap, "%s", argv0 ? argv0 : "");      /* the platform did not say */
    char *slash = NULL;
    for (char *p = out; *p; p++)
        if (*p == '/' || *p == '\\') slash = p;
    if (slash) slash[1] = 0;
    else out[0] = 0;
}
static void print_segment(void *ud, const speech_seg *s)
{
    (void)ud;
    long long t = s->t0_ms / 1000;
    printf("%02lld:%02lld  %s\n", t / 60, t % 60, s->text);
    fflush(stdout);
}

static double now_s(void)
{
    struct timespec ts;
    timespec_get(&ts, TIME_UTC);
    return (double)ts.tv_sec + ts.tv_nsec / 1e9;
}

static int cmd_transcribe(int argc, char **argv, const char *argv0)
{
    const char *lang = "auto", *vad = NULL;
    int threads = speech_threads();
    for (int i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "--lang") && i + 1 < argc) lang = argv[++i];
        else if (!strcmp(argv[i], "--vad") && i + 1 < argc) vad = argv[++i];
        else if (!strcmp(argv[i], "--cpu")) speech_gpu_set(SPEECH_GPU_OFF);    /* the driver stays unopened */
        else if (!strcmp(argv[i], "--threads") && i + 1 < argc) {
            threads = atoi(argv[++i]);
            if (threads < 1 || threads > 64) return usage();
        }
        else return usage();
    }
    char vad_path[1400];
    if (!vad) {
        char dir[1100];
        exe_dir(argv0, dir, sizeof dir);
        tc_resource(dir, TAPES_VAD_FILE, 0, vad_path, sizeof vad_path);   /* any package layout */
        vad = vad_path;
    }
    double t0 = now_s();
    float *pcm;
    int64_t n;
    int rc = resample_wav_16k(argv[1], 0, -1, &pcm, &n, NULL, NULL);
    if (rc != TC_OK) return fail(argv[1], rc);
    double t_read = now_s() - t0;
    char err[400];
    speech_model *m = speech_load(argv[0], err, sizeof err);
    if (!m) {
        free(pcm);
        fprintf(stderr, "tapes-cli: %s\n", err);
        return 1;
    }
    double t_load = now_s() - t0 - t_read;
    speech_cb cb = { NULL, print_segment, NULL, NULL, 0, NULL };
    speech_seg *segs;
    size_t ns;
    char used[16];
    double t1 = now_s();
    rc = speech_run(m, pcm, n, lang, vad, threads, &cb, &segs, &ns, used, sizeof used, err, sizeof err);
    double t_run = now_s() - t1;
    char device[200];
    snprintf(device, sizeof device, "%s", speech_model_device(m));
    free(pcm);
    speech_free(m);
    if (rc != SPEECH_OK) {
        fprintf(stderr, "tapes-cli: %s\n", err);
        return 1;
    }
    speech_segs_free(segs, ns);
    int auto_lang = !strcmp(lang, "auto");
    printf("language: %s%s\n", used[0] ? used : "none (no speech found)",
           auto_lang && used[0] ? " (detected)" : "");
    double audio = (double)n / SPEECH_RATE;
    fprintf(stderr, "%.1f s of audio: read %.2f s, model load %.2f s, transcription %.2f s "
            "(%.1f s of audio per second, %d threads, on %s)\n",
            audio, t_read, t_load, t_run, t_run > 0 ? audio / t_run : 0.0, threads, device);
    return 0;
}

static void nap_ms(int ms)
{
#ifdef _WIN32
    Sleep((DWORD)ms);
#else
    struct timespec t = { ms / 1000, (long)(ms % 1000) * 1000000L };
    nanosleep(&t, NULL);
#endif
}

/* The dock's firmware through the COM socket (espflash.h): the log as it comes, and the end. */
static int cmd_flash_dock(const char *port, const char *file)
{
    uint8_t *data;
    espf_image im;
    if (espf_load(file, &data, &im) != 0) {
        fprintf(stderr, "tapes-cli: %s: %s\n", file, im.why);
        return 1;
    }
    printf("%s: Tapes dock firmware %s, %lu KB, %s\n", file, im.version, (unsigned long)((im.size + 512) / 1024),
           espf_kind_text(im.kind));
    char err[240];
    espflash *f = espflash_start(port, data, im.size, NULL, err, sizeof err);
    free(data);
    if (!f) {
        fprintf(stderr, "tapes-cli: %s\n", err);
        return 1;
    }
    static espf_status st;
    long shown = 0;
    int last_pct = -1;
    for (;;) {
        int end = espflash_finished(f);
        espflash_get(f, &st);
        /* the lines not shown yet (the FLASH_DATA line is folded: shown as a percent instead) */
        long first = st.log_total - st.n_log;
        for (long i = shown > first ? shown : first; i < st.log_total; i++) {
            const espf_line *l = &st.log[i - first];
            if (!strncmp(l->text, "FLASH_DATA", 10) && i == st.log_total - 1 && !end) break;
            const char *mark = l->kind == ESPF_L_SENT ? "->" : l->kind == ESPF_L_ANSWER ? "<-" : l->kind == ESPF_L_ERROR ? "!!" : "  ";
            printf("%7.2f %s %s\n", (double)l->t_ms / 1000, mark, l->text);
            shown = i + 1;
        }
        int pct = st.total ? (int)(100 * st.done / st.total) : 0;
        if (st.stage == ESPF_WRITING && pct / 10 != last_pct / 10) {
            printf("        writing %d %%\n", pct);
            last_pct = pct;
        }
        fflush(stdout);
        if (end) break;
        nap_ms(100);
    }
    espflash_destroy(f);
    printf("%s\n", st.message);
    return st.stage == ESPF_DONE ? 0 : 1;
}

static int run(int argc, char **argv)
{
    if (argc >= 3 && !strcmp(argv[1], "info") && argc == 3) return cmd_info(argv[2]);
    if (argc >= 4 && !strcmp(argv[1], "clean")) return cmd_clean(argc - 2, argv + 2);
    if (argc >= 3 && !strcmp(argv[1], "split")) return cmd_split(argc - 2, argv + 2);
    if (argc == 3 && !strcmp(argv[1], "seed-demo")) return cmd_seed_demo(argv[2]);
    if (argc >= 4 && !strcmp(argv[1], "transcribe")) return cmd_transcribe(argc - 2, argv + 2, argv[0]);
    if (argc == 4 && !strcmp(argv[1], "flash-dock")) return cmd_flash_dock(argv[2], argv[3]);
    return usage();
}

#ifdef _WIN32
/* Windows hands main() its arguments in the ANSI code page: take the UTF-16
 * command line instead so file names in any script work, and print UTF-8. */
int main(void)
{
    SetConsoleOutputCP(CP_UTF8);
    int argc = 0;
    wchar_t **wargv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!wargv) return 1;
    char **argv = calloc((size_t)argc + 1, sizeof *argv);
    for (int i = 0; argv && i < argc; i++) {
        int n = WideCharToMultiByte(CP_UTF8, 0, wargv[i], -1, NULL, 0, NULL, NULL);
        argv[i] = n > 0 ? malloc((size_t)n) : NULL;
        if (!argv[i] || WideCharToMultiByte(CP_UTF8, 0, wargv[i], -1, argv[i], n, NULL, NULL) != n) {
            LocalFree(wargv);
            return 1;
        }
    }
    LocalFree(wargv);
    if (!argv) return 1;
    int rc = run(argc, argv);
    for (int i = 0; i < argc; i++) free(argv[i]);
    free(argv);
    return rc;
}
#else
int main(int argc, char **argv) { return run(argc, argv); }
#endif
