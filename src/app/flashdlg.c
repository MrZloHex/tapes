/* Firmware update: see flashdlg.h. */
#include "flashdlg.h"
#include "totape.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common.h"
#include "dockname.h"
#include "espflash.h"
#include "instr.h"
#include "md5.h"
#include "record_screen.h"
#include "serial.h"

#define NPORTS 16
#define PAD 14
#define LABEL_W 78              /* the column of the section names */
#define ROW_H 30
#define LOG_ROW 16
#define FOOT_H 26
#define ASK_MS 5000
#define LET_GO_MS 4000          /* the longest wait for the dock thread to let go of its port */

enum { ASK_NONE, ASK_FLASH, ASK_STOP };

typedef struct flashdlg {
    /* the serial ports by name (a job lists them; none is opened) */
    char ports[NPORTS][SERIAL_PATH];
    int n_ports, ports_state;           /* 0 not listed, 1 listing, 2 listed */
    char tapes[NPORTS][SERIAL_PATH];    /* those that name themselves the dock (serial_candidates): its USB socket */
    int n_tapes;
    char port[SERIAL_PATH];             /* the one chosen, "" none */
    /* the file */
    char file[1100];                    /* "" none chosen */
    uint8_t *data;                      /* its bytes, when it is one for the dock */
    espf_image im;                      /* what it is, or why it is refused */
    /* the flash */
    int waiting;                        /* Flash pressed twice: waiting for the dock thread to let go of its port */
    Uint64 wait_since;
    espflash *fl;                       /* under way (NULL: none) */
    espf_status st;                     /* its last status (kept after it ended) */
    int ran;                            /* a flash ran in this dialog: its stages, log and result show */
    espf_stage last_run;                /* the stage it was in last before it ended */
    Uint64 t_start, t_end;
    char dock_had[32];                  /* the dock's firmware when Flash was pressed ("" no dock) */
    int ask;                            /* ASK_*: Flash or Stop pressed once */
    Uint64 ask_until;
    char note[300];                     /* why Flash was refused, "" none */
    int demo;                           /* a screenshot's flash: nothing runs */
} flashdlg;

static flashdlg *get(app *a)
{
    if (!a->flash) a->flash = calloc(1, sizeof(flashdlg));
    return a->flash;
}

static int running(const flashdlg *s)
{
    return s->fl || s->waiting || (s->demo && s->st.stage < ESPF_DONE);
}

/* A name that tells of a USB-to-serial bridge (CP210x, CH34x and the like): a COM socket, likely. */
static int looks_bridge(const char *p)
{
    static const char *const k[] = { "ttyUSB", "usbserial", "SLAB", "CP210", "CH34", "1a86", "wch", "UART", "FTDI" };
    for (size_t i = 0; i < sizeof k / sizeof *k; i++)
        if (SDL_strcasestr(p, k[i])) return 1;
    return 0;
}

/* The port the dock is connected on now, "" none. */
static void dock_port(app *a, char *out, size_t cap)
{
    out[0] = 0;
    if (!a->dock) return;
    static dock_status ds;
    dock_get(a->dock, &ds);
    if (ds.connected) snprintf(out, cap, "%s", ds.port);
}

/* Is this the dock's own USB socket (the port it is connected on, or one that names itself the
 * dock: by its path, /dev/serial/by-id/usb-Tapes_Tapes_Dock_..., or as serial_candidates finds the
 * dock by its USB names), by any of its names? Flashing goes through the board's COM socket instead. */
static int dock_socket(app *a, const flashdlg *s, const char *port)
{
    char dp[SERIAL_PATH];
    dock_port(a, dp, sizeof dp);
    if (dp[0] && serial_same_port(port, dp)) return 1;
    if (dockname_has(port)) return 1;
    for (int i = 0; i < s->n_tapes; i++)
        if (serial_same_port(port, s->tapes[i])) return 1;
    return 0;
}

/* ---- the ports, listed by name in a job ---- */

typedef struct {
    char dir[256];
    char ports[NPORTS][SERIAL_PATH];
    int n;
    char tapes[NPORTS][SERIAL_PATH];
    int n_tapes;
} port_job;

static void ports_run(void *d)
{
    port_job *j = d;
    j->n = (int)serial_list_ports(j->dir[0] ? j->dir : NULL, j->ports, NPORTS);
    j->n_tapes = (int)serial_candidates(j->tapes, NPORTS);      /* by their USB names: none opened */
}

static void ports_done(void *ctx, void *d)
{
    app *a = ctx;
    port_job *j = d;
    flashdlg *s = a ? a->flash : NULL;
    if (s) {
        memcpy(s->ports, j->ports, sizeof s->ports);
        s->n_ports = j->n;
        memcpy(s->tapes, j->tapes, sizeof s->tapes);
        s->n_tapes = j->n_tapes;
        s->ports_state = 2;
        /* none chosen yet and one bridge among them (not the dock's own port): that one */
        if (!s->port[0]) {
            int pick = -1, n = 0;
            for (int i = 0; i < s->n_ports; i++)
                if (looks_bridge(s->ports[i]) && !dock_socket(a, s, s->ports[i])) {
                    pick = i;
                    n++;
                }
            if (n == 1) snprintf(s->port, sizeof s->port, "%s", s->ports[pick]);
        }
    }
    free(j);
}

static void list_ports(app *a, flashdlg *s)
{
    if (s->ports_state == 1) return;
    port_job *j = calloc(1, sizeof *j);
    if (!j) return;
    snprintf(j->dir, sizeof j->dir, "%s", a->serial_dev_dir);
    s->ports_state = 1;
    if (!jobs_submit(a->jobs, ports_run, ports_done, j)) s->ports_state = 0;
}

/* ---- the file ---- */

int flashdlg_set_file(app *a, const char *path)
{
    flashdlg *s = get(a);
    if (!s || !path) return -1;
    if (running(s)) {
        app_notice(a, K_ORANGE, 6000, "the firmware file stays: a flash is under way");
        return -1;
    }
    free(s->data);
    s->data = NULL;
    snprintf(s->file, sizeof s->file, "%s", path);
    int rc = espf_load(path, &s->data, &s->im);
    s->ask = ASK_NONE;
    s->note[0] = 0;
    s->ran = 0;                         /* the last flash's result was about another file */
    s->demo = 0;
    return rc;
}

static void SDLCALL file_chosen(void *ud, const char *const *list, int filter)
{
    app *a = ud;
    (void)filter;
    if (!list || !list[0]) return;      /* cancelled or failed */
    SDL_Event e;
    SDL_zero(e);
    e.type = a->ev_flash_file;
    e.user.data1 = SDL_strdup(list[0]);
    if (!SDL_PushEvent(&e)) SDL_free(e.user.data1);
}

static void choose_file(app *a)
{
    static const SDL_DialogFileFilter filters[2] = { { "Dock firmware (tapes-dock-*.bin)", "bin" }, { "All files", "*" } };
    if (a->win) SDL_ShowOpenFileDialog(file_chosen, a, a->win, filters, 2, NULL, false);
}

void flashdlg_set_port(app *a, const char *port)
{
    flashdlg *s = get(a);
    if (s && !running(s)) snprintf(s->port, sizeof s->port, "%s", port ? port : "");
}

/* ---- the flash ---- */

static void wake(void *ctx)
{
    app *a = ctx;
    SDL_Event e;
    SDL_zero(e);
    e.type = a->ev_wake;
    SDL_PushEvent(&e);
}

/* Why Flash cannot start now, NULL if it can. */
static const char *refused(app *a, flashdlg *s)
{
    static char why[300];
    if (!s->port[0]) return "Choose the port first: the board's COM socket.";
    if (!s->file[0]) return "Choose the firmware file first (tapes-dock-<version>.bin).";
    if (!s->data) {
        snprintf(why, sizeof why, "This file is refused: %s.", s->im.why);
        return why;
    }
    if (dock_socket(a, s, s->port))
        return "This is the dock's USB socket (sound and commands); flashing goes through the board's COM socket.";
    if (app_recording(a)) return "A recording is running: flashing restarts the dock. Stop the recording first.";
    if (totape_running(a)) return "Copy to tape is running: flashing restarts the dock. Cancel it first.";
    int cs = a->n_screens > TAB_RECORD ? (int)record_dock_copy_state(a) : CT_IDLE;
    if (cs != CT_IDLE && cs != CT_DONE && cs != CT_CANCELLED && cs != CT_FAILED)
        return "Copy whole tape is running: flashing restarts the dock. Cancel the copy first.";
    return NULL;
}

/* The flash itself, once the dock thread holds no port. */
static void begin_flash(app *a, flashdlg *s)
{
    s->waiting = 0;
    espf_options o;
    memset(&o, 0, sizeof o);
    o.on_change = wake;
    o.ctx = a;
    char err[240];
    s->fl = espflash_start(s->port, s->data, s->im.size, &o, err, sizeof err);
    if (!s->fl) {
        if (a->dock) dock_pause(a->dock, NULL);
        snprintf(s->note, sizeof s->note, "Cannot start: %s.", err);
        return;
    }
    s->ran = 1;
    s->demo = 0;
    s->last_run = ESPF_OPENING;
    s->t_start = SDL_GetTicks();
    s->t_end = 0;
    s->note[0] = 0;
    espflash_get(s->fl, &s->st);
}

/* Flash pressed twice: the dock thread is asked to let go of every port (it may be inside a STOP or
 * a search, and the ports are opened exclusively); the flash begins once it says it holds none. */
static void start(app *a, flashdlg *s)
{
    dock_status ds;
    memset(&ds, 0, sizeof ds);
    if (a->dock) dock_get(a->dock, &ds);
    snprintf(s->dock_had, sizeof s->dock_had, "%s", ds.connected ? ds.version : "");
    s->note[0] = 0;
    if (!a->dock) {
        begin_flash(a, s);
        return;
    }
    dock_pause(a->dock, "the dock's firmware is being updated");
    s->waiting = 1;
    s->wait_since = SDL_GetTicks();
    app_wake_in(a, 20);
}

/* Each step: the dock letting go, the flash's status; once it has ended, the dock is looked for again. */
static void poll(app *a, flashdlg *s)
{
    if (s->waiting) {
        static dock_status ds;
        dock_get(a->dock, &ds);
        if ((ds.paused && !ds.connected) || SDL_GetTicks() - s->wait_since >= LET_GO_MS) begin_flash(a, s);
        else app_wake_in(a, 20);
    }
    if (!s->fl) return;
    espflash_get(s->fl, &s->st);
    if (s->st.stage > ESPF_IDLE && s->st.stage < ESPF_DONE) s->last_run = s->st.stage;
    if (!espflash_finished(s->fl)) return;
    espflash_destroy(s->fl);
    s->fl = NULL;
    s->t_end = SDL_GetTicks();
    s->ask = ASK_NONE;
    if (a->dock) {
        dock_pause(a->dock, NULL);
        dock_log_event(a->dock, s->st.stage == ESPF_DONE ? "firmware written" : "firmware not written", s->st.message);
    }
    if (s->st.stage == ESPF_DONE) app_notice(a, K_GREEN, 10000, "the dock's firmware %s is written and checked", s->im.version);
    else app_notice(a, s->st.stage == ESPF_CANCELLED ? K_ORANGE : K_RED, 15000, "firmware update: %s", s->st.message);
}

static void press_flash(app *a, flashdlg *s)
{
    Uint64 now = SDL_GetTicks();
    int asked = now < s->ask_until;
    if (s->demo) return;
    if (s->waiting) {                           /* nothing opened yet: stops at once */
        s->waiting = 0;
        s->ask = ASK_NONE;
        dock_pause(a->dock, NULL);
        snprintf(s->note, sizeof s->note, "Cancelled before anything was opened: the dock keeps its firmware.");
        return;
    }
    if (s->fl) {                                /* the key is Cancel now */
        if (s->st.writing_began && !(s->ask == ASK_STOP && asked)) {
            s->ask = ASK_STOP;                  /* it leaves the dock without firmware: asks once */
            s->ask_until = now + ASK_MS;
            app_wake_in(a, ASK_MS + 1);
            return;
        }
        s->ask = ASK_NONE;
        espflash_cancel(s->fl);
        return;
    }
    const char *why = refused(a, s);
    if (why) {
        snprintf(s->note, sizeof s->note, "%s", why);
        s->ask = ASK_NONE;
        return;
    }
    s->note[0] = 0;
    if (!(s->ask == ASK_FLASH && asked)) {
        s->ask = ASK_FLASH;
        s->ask_until = now + ASK_MS;
        app_wake_in(a, ASK_MS + 1);
        return;
    }
    s->ask = ASK_NONE;
    start(a, s);
}

int flashdlg_busy(const app *a)
{
    const flashdlg *s = a->flash;
    return s && (s->fl != NULL || s->waiting);
}

void flashdlg_tick(app *a)
{
    if (a->flash) poll(a, a->flash);
}

void flashdlg_open(app *a)
{
    flashdlg *s = get(a);
    if (!s) return;
    if (totape_running(a) && !running(s)) {
        app_notice(a, K_ORANGE, 6000, "Firmware update: Copy to tape is running (flashing restarts the dock): cancel it first");
        return;
    }
    if (!running(s)) {
        s->ports_state = 0;                     /* listed anew */
        s->note[0] = 0;
        s->ask = ASK_NONE;
    }
    if (a->dialog != DLG_FLASH) app_dialog(a, DLG_FLASH);
}

void flashdlg_free(app *a)
{
    flashdlg *s = a->flash;
    if (!s) return;
    if (s->fl || s->waiting) {
        if (s->fl) espflash_destroy(s->fl);     /* stops it: the dock needs another flash */
        if (a->dock) dock_pause(a->dock, NULL);
    }
    free(s->data);
    free(s);
    a->flash = NULL;
}

void flashdlg_demo(app *a, int percent)
{
    flashdlg *s = get(a);
    if (!s || s->fl || s->waiting) return;
    if (!s->data) {                             /* no file given: the one the screenshots show */
        memset(&s->im, 0, sizeof s->im);
        s->im.kind = ESPF_MERGED;
        s->im.size = 400688;
        snprintf(s->im.version, sizeof s->im.version, "0.3.4");
        snprintf(s->im.project, sizeof s->im.project, ESPF_PROJECT);
        s->im.range[0].size = 0x9000;
        s->im.range[1].off = s->im.range[1].addr = 0x10000;
        s->im.range[1].size = (uint32_t)s->im.size - 0x10000;
        s->im.n_ranges = 2;
        s->im.write_size = 0x9000 + s->im.size - 0x10000;
        snprintf(s->im.layout, sizeof s->im.layout, "bootloader and partition table at 0x0, app at 0x10000; settings in NVS kept");
        snprintf(s->file, sizeof s->file, "tapes-dock-0.3.4.bin");
    }
    if (!s->port[0]) snprintf(s->port, sizeof s->port, "%s", "/dev/ttyUSB0");
    s->demo = 1;
    s->ran = 1;
    espf_status *st = &s->st;
    memset(st, 0, sizeof *st);
    if (percent < 0) percent = 0;
    if (percent > 100) percent = 100;
    /* the screenshot shows the last range (the app) being written, the ones before it done */
    const espf_range *last = &s->im.range[s->im.n_ranges - 1];
    size_t before = s->im.write_size - last->size;
    st->total = s->im.write_size;
    st->done = (size_t)((double)st->total * percent / 100);
    if (st->done < before + ESPF_BLOCK) st->done = before + ESPF_BLOCK;
    if (st->done > st->total) st->done = st->total;
    size_t in_last = st->done - before;
    in_last -= in_last % ESPF_BLOCK;
    st->done = before + in_last;
    st->stage = ESPF_WRITING;
    st->baud = 460800;
    st->chip_id = ESPF_CHIP_S3;
    st->writing_began = 1;
    st->lines_ok = 1;
    s->last_run = ESPF_WRITING;
    snprintf(st->message, sizeof st->message, "Writing %d %%" DOT "%lu of %lu KB at 460800 baud",
             (int)(100 * st->done / (st->total ? st->total : 1)), (unsigned long)(st->done / 1024),
             (unsigned long)((st->total + 512) / 1024));
    int n = 0;
    long long t = 0;
#define DEMO_LINE(ms, k, ...) do { if (n < ESPF_LOG) { t += (ms); st->log[n].t_ms = t; st->log[n].kind = (k); \
        snprintf(st->log[n].text, sizeof st->log[n].text, __VA_ARGS__); n++; } } while (0)
    DEMO_LINE(0, ESPF_L_INFO, "%s: firmware %s, %s, %lu bytes at 0x%05X", s->port, s->im.version,
              s->im.kind == ESPF_MERGED ? "whole image" : "app only", (unsigned long)s->im.size, (unsigned)s->im.addr);
    DEMO_LINE(312, ESPF_L_INFO, "reset into the loader (both lines at once, 50 ms)");
    DEMO_LINE(28, ESPF_L_ANSWER, "boot log: boot:0x0 (waiting for download)");
    DEMO_LINE(12, ESPF_L_ANSWER, "SYNC: the ROM loader answers");
    DEMO_LINE(9, ESPF_L_SENT, "GET_SECURITY_INFO");
    DEMO_LINE(3, ESPF_L_ANSWER, "chip: ESP32-S3 (id 9)");
    DEMO_LINE(2, ESPF_L_SENT, "CHANGE_BAUDRATE 460800");
    DEMO_LINE(55, ESPF_L_ANSWER, "now at 460800 baud");
    DEMO_LINE(2, ESPF_L_SENT, "SPI_ATTACH");
    DEMO_LINE(2, ESPF_L_SENT, "SPI_SET_PARAMS 8 MB");
    DEMO_LINE(1, ESPF_L_INFO, "writes %s", s->im.layout);
    for (int i = 0; i < s->im.n_ranges; i++) {
        const espf_range *r = &s->im.range[i];
        unsigned len = (r->size + 3) & ~3u, blocks = (len + ESPF_BLOCK - 1) / ESPF_BLOCK;
        int is_last = i == s->im.n_ranges - 1;
        unsigned sent = is_last ? (unsigned)(in_last / ESPF_BLOCK) : blocks;
        DEMO_LINE(2, ESPF_L_SENT, "FLASH_BEGIN 0x%05X, %u bytes, %u blocks", (unsigned)r->addr, len, blocks);
        DEMO_LINE(len / 100, ESPF_L_ANSWER, "erased in %.1f s", len / 100000.0);
        DEMO_LINE(sent * 23, ESPF_L_SENT, "FLASH_DATA %u of %u at 0x%05X", sent, blocks,
                  (unsigned)(r->addr + (sent ? sent - 1 : 0) * ESPF_BLOCK));
        if (is_last) break;
        DEMO_LINE(1, ESPF_L_ANSWER, "wrote %u bytes at 0x%05X in %.1f s (%.0f kbit/s)", len, (unsigned)r->addr, blocks * 0.023,
                  len * 8 / (blocks * 0.023) / 1000);
        DEMO_LINE(2, ESPF_L_SENT, "SPI_FLASH_MD5 0x%05X, %u bytes", (unsigned)r->addr, len);
        char hex[33] = "";
        if (s->data) md5_of(s->data + r->off, len, hex);       /* the file's own (a file of a multiple of 4) */
        DEMO_LINE(40, ESPF_L_ANSWER, "MD5%s%s: the same as the file's", hex[0] ? " " : "", hex);
    }
#undef DEMO_LINE
    st->n_log = n;
    st->log_total = n;
    s->t_start = SDL_GetTicks() - (Uint64)t;
    s->t_end = 0;
    if (a->dialog != DLG_FLASH) app_dialog(a, DLG_FLASH);
}

/* ---- drawing ---- */

static ui_font f_note(void) { return ui_f(T_SANS, 11); }

/* A section's name in the left column, and a hairline over it (but for the first). */
static void section(ui *u, float x, float y, float w, const char *name, int rule)
{
    if (rule) ui_rect(u, x - PAD + 1, y - 9, w + 2 * PAD - 2, 1, UK(u, K_ROWLINE));
    ui_label(u, x, y + ROW_H / 2, name, UK(u, K_HEAD));
}

/* "the dock has 0.3.2 on /dev/ttyACM0", or what it is like without one. */
static void dock_line(app *a, flashdlg *s, char *out, size_t cap, int *k)
{
    dock_status ds;
    memset(&ds, 0, sizeof ds);
    if (a->dock) dock_get(a->dock, &ds);
    *k = K_DIM;
    if (running(s)) {
        if (s->dock_had[0] || s->demo) snprintf(out, cap, "The dock had %s; it is let go of while it is flashed", s->demo ? "0.3.2" : s->dock_had);
        else snprintf(out, cap, "No dock was connected: the board is flashed as it is");
    } else if (ds.connected) {
        snprintf(out, cap, "The dock has %s" DOT "on %s", ds.version[0] ? ds.version : "?", ds.port);
        *k = s->data && !strcmp(ds.version, s->im.version) ? K_GREEN : K_TEXT;
        if (s->data && !strcmp(ds.version, s->im.version)) {
            size_t l = strlen(out);
            snprintf(out + l, cap - l, DOT "the same as the file's");
        }
    } else if (s->ran && s->st.stage == ESPF_DONE) {
        snprintf(out, cap, "Waiting for the dock to come back on its USB socket" ELLIPSIS);
    } else {
        snprintf(out, cap, "No dock connected: a blank or broken board can be flashed as well");
    }
}

/* The stages as a row of cells, each with its LED: done green, the one under way lit, where it
 * ended red (failed) or orange (cancelled). */
static void draw_stages(ui *u, const flashdlg *s, float x, float y, float w)
{
    static const char *const name[6] = { "RESET", "SYNC", "ERASE", "WRITE", "VERIFY", "BOOT" };
    static const char *const tip[6] = {
        "DTR and RTS put the ESP32 into its ROM loader (the board's auto-reset circuit)",
        "SYNC, the chip's id, the faster speed, the flash's pins and size",
        "FLASH_BEGIN: the ROM erases the part of the flash the file goes into",
        "FLASH_DATA: the file in blocks of 1 KB",
        "SPI_FLASH_MD5: the ESP32 reads back what it wrote, against the file's MD5",
        "An RTS pulse: the new firmware starts",
    };
    int cur = -1, end = 0;
    espf_stage st = s->st.stage;
    if (s->ran) {
        espf_stage at = st >= ESPF_DONE ? s->last_run : st;
        cur = at == ESPF_RESETTING ? 0 : at == ESPF_CONNECTING ? 1 : at == ESPF_ERASING ? 2 : at == ESPF_WRITING ? 3
            : at == ESPF_CHECKING ? 4 : at == ESPF_RESTARTING ? 5 : -1;
        if (st == ESPF_DONE) cur = 6;
        end = st == ESPF_FAILED ? 1 : st == ESPF_CANCELLED ? 2 : 0;
    }
    float gap = 3, cw = (w - 5 * gap) / 6;
    ui_font f = { T_SEMI, 1, 10, 0.06f };
    for (int i = 0; i < 6; i++) {
        float cx = x + i * (cw + gap);
        int done = i < cur, now = i == cur;
        uint32_t led = done ? UK(u, K_GREEN) : now ? (end == 1 ? UK(u, K_RED) : end == 2 ? UK(u, K_ORANGE) : UK(u, K_ACCENT))
                     : UK(u, K_LEDOFF);
        ui_box(u, cx, y, cw, ROW_H, 3, now ? UK(u, K_KEY) : UK(u, K_WELL), UK(u, K_EDGE));
        ui_led(u, cx + 10, y + ROW_H / 2, done || now, led, 1);
        ui_str_fit(u, f, cx + 20, y + ROW_H / 2, cw - 24, name[i], done || now ? UK(u, K_TEXT) : UK(u, K_DIM));
        ui_hit(u, cx, y, cw, ROW_H, HIT_FLASH_INFO, i);
        ui_tip(u, tip[i]);
    }
}

/* A reading: its name small over its value. */
static void reading(ui *u, float x, float y, float w, const char *name, const char *value, uint32_t c)
{
    ui_str(u, ui_f(T_SANS, 9.5f), x, y + 6, name, UK(u, K_FAINT));
    ui_str_fit(u, ui_f(T_MONO, 12.5f), x, y + 21, w - 8, value, c);
}

static void fmt_secs(char *out, size_t cap, double secs)
{
    long t = (long)secs;
    snprintf(out, cap, "%ld:%02ld", t / 60, t % 60);
}

/* The log of the flash: the newest lines that fit in rows. */
static void draw_log(ui *u, const flashdlg *s, float x, float y, float w, int rows)
{
    float h = rows * LOG_ROW + 8;
    ui_box(u, x, y, w, h, 3, UK(u, K_ROOT), UK(u, K_EDGE));
    ui_clip(u, x + 1, y + 1, w - 2, h - 2);
    ui_font mf = ui_f(T_MONO, 11.5f);
    float cy = y + 4 + LOG_ROW / 2.0f;
    const espf_status *st = &s->st;
    if (!s->ran || !st->n_log) {
        ui_str(u, f_note(), x + 10, cy, "nothing yet: what Tapes sends and what the ESP32's loader answers shows here",
               UK(u, K_DIM));
        ui_unclip(u);
        return;
    }
    float c_t = ui_str_w(u, mf, "+00.00") + 10, c_m = 16;
    int first = st->n_log > rows ? st->n_log - rows : 0;
    for (int i = first; i < st->n_log; i++) {
        const espf_line *l = &st->log[i];
        char t[24];
        snprintf(t, sizeof t, "+%.2f", (double)l->t_ms / 1000);
        ui_str_r(u, mf, x + 8 + c_t - 10, cy, t, UK(u, K_FAINT));
        const char *mark = l->kind == ESPF_L_SENT ? "\xE2\x86\x92" : l->kind == ESPF_L_ANSWER ? "\xE2\x86\x90"
                         : l->kind == ESPF_L_ERROR ? "!" : "\xC2\xB7";
        uint32_t mc = l->kind == ESPF_L_SENT ? in_cyan(u) : l->kind == ESPF_L_ANSWER ? UK(u, K_GREEN)
                    : l->kind == ESPF_L_ERROR ? UK(u, K_RED) : UK(u, K_DIM);
        ui_str_c(u, mf, x + 8 + c_t + 4, cy, mark, mc);
        uint32_t tc = l->kind == ESPF_L_ERROR ? UK(u, K_RED) : l->kind == ESPF_L_INFO ? UK(u, K_DIM) : UK(u, K_TEXT);
        ui_str_fit(u, mf, x + 8 + c_t + c_m, cy, w - 16 - c_t - c_m, l->text, tc);
        cy += LOG_ROW;
    }
    ui_unclip(u);
}

void flashdlg_draw(app *a)
{
    ui *u = &a->ui;
    flashdlg *s = get(a);
    if (!s) return;
    if (s->ports_state == 0 && !running(s)) list_ports(a, s);
    Uint64 now = SDL_GetTicks();
    if (s->ask && now >= s->ask_until) s->ask = ASK_NONE;
    int run = running(s);

    /* the height: the fixed parts and the log as long as there is room (4 to 12 lines; none in a very
     * small window) */
    float fixed = UI_STRIP + 10 + (ROW_H + 6 + 30) + 18 + (ROW_H + 6 + 30) + 18 + (ROW_H + 8 + 16 + 8 + 30 + 6 + 30) + 18 + 20 + 8 +
                  FOOT_H;
    float room = a->lh - 40 - fixed;
    int rows = (int)((room - 8) / LOG_ROW);
    if (rows > 12) rows = 12;
    if (rows < 3) rows = 0;
    float w = fminf(a->lw - 24, 780), h = fixed + (rows ? rows * LOG_ROW + 8 : -28);
    float x = roundf((a->lw - w) / 2), y = roundf((a->lh - h) / 2);
    if (y < 4) y = 4;
    ui_shade sh = { 16, 48, 0.6f, 0x000000 };
    ui_shadow(u, x, y, w, h, u->t->r_panel, &sh);
    float top = ui_panel(u, x, y, w, h, "Firmware update" DOT "dock", NULL);
    ui_hit(u, x, y, w, h, HIT_DIALOG, 0);
    if (!run) ui_hb(u, x + w - 8, y + UI_STRIP / 2, "Close", UK(u, K_ACCENT), HIT_DIALOG_CLOSE, 0);
    else ui_str_r(u, in_cap(), x + w - 10, y + UI_STRIP / 2, "flashing: stays open until it ends", UK(u, K_ORANGE));

    float lx = x + PAD, cx = lx + LABEL_W, cw = x + w - PAD - cx, cy = top + 10;
    ui_font nf = f_note();
    char line[400];
    int k;

    /* Port */
    section(u, lx, cy, w - 2 * PAD, "Port", 0);
    {
        float kw = ui_key_w(u, "Refresh");
        char val[SERIAL_PATH + 40];
        if (s->port[0]) snprintf(val, sizeof val, "%s", s->port);
        else snprintf(val, sizeof val, "%s", s->ports_state == 2 && !s->n_ports ? "no serial port here" : "Choose the port");
        ui_dd(u, cx, cy, cw - kw - 8, ROW_H, "Port", val, run ? 0 : HIT_FLASH_PORT, 0);
        ui_tip(u, "The serial ports by name: none is opened until Flash");
        ui_key(u, cx + cw - kw, cy, kw, ROW_H, "Refresh", KEY_PLAIN, run || s->ports_state == 1, HIT_FLASH_REFRESH, 0);
        ui_tip(u, "List the serial ports again (after plugging the board in)");
    }
    cy += ROW_H + 6;
    ui_str_fit(u, nf, cx, cy + 7, cw, "The board's COM socket (USB-to-serial), not the USB socket the dock uses for sound",
               UK(u, K_TEXT));
    if (s->ports_state == 2)
        snprintf(line, sizeof line, "%d serial port%s here" DOT "listed by name, none opened", s->n_ports, s->n_ports == 1 ? "" : "s");
    else snprintf(line, sizeof line, "listing the serial ports" ELLIPSIS);
    ui_str_fit(u, nf, cx, cy + 22, cw, line, UK(u, K_DIM));
    cy += 30 + 18;

    /* File */
    section(u, lx, cy, w - 2 * PAD, "File", 1);
    {
        float kw = ui_key_w(u, "Choose file" ELLIPSIS), fw = cw - kw - 8;
        ui_well(u, cx, cy, fw, ROW_H, 3, 0);
        if (s->file[0]) {
            ui_led(u, cx + 12, cy + ROW_H / 2, 1, s->data || s->demo ? UK(u, K_GREEN) : UK(u, K_RED), 1);
            ui_str_fit(u, ui_f(T_MONO, 12), cx + 24, cy + ROW_H / 2, fw - 32, path_name(s->file), UK(u, K_TEXT));
            ui_hit(u, cx, cy, fw, ROW_H, HIT_FLASH_INFO, 10);
            ui_tip(u, s->file);
        } else {
            ui_str_fit(u, ui_body(u), cx + 10, cy + ROW_H / 2, fw - 20, "No file chosen" DOT "or drop a .bin on the window",
                       UK(u, K_PLACEHOLDER));
        }
        ui_key(u, cx + cw - kw, cy, kw, ROW_H, "Choose file" ELLIPSIS, KEY_PLAIN, run, HIT_FLASH_FILE, 0);
        ui_tip(u, "The firmware file: tapes-dock-<version>.bin from the firmware's build");
    }
    cy += ROW_H + 6;
    if (!s->file[0]) {
        snprintf(line, sizeof line, "The file is tapes-dock-<version>.bin: bootloader, partitions and app in one");
        k = K_DIM;
    } else if (s->data || s->demo) {
        char kb[32];
        snprintf(kb, sizeof kb, "%lu KB", (unsigned long)((s->im.size + 512) / 1024));
        snprintf(line, sizeof line, "Tapes dock firmware %s" DOT "%s" DOT "%s", s->im.version, kb, espf_kind_text(s->im.kind));
        k = K_TEXT;
    } else {
        snprintf(line, sizeof line, "Refused: %s", s->im.why);
        k = K_RED;
    }
    ui_str_fit(u, k == K_TEXT ? ui_f(T_SEMI, 12) : nf, cx, cy + 7, cw, line, UK(u, k));
    if (k == K_RED) {
        ui_hit(u, cx, cy, cw, 14, HIT_FLASH_INFO, 11);
        ui_tip(u, s->im.why);
    }
    dock_line(a, s, line, sizeof line, &k);
    ui_str_fit(u, nf, cx, cy + 22, cw, line, UK(u, k));
    cy += 30 + 18;

    /* Flash: the key, the stages, the bar, the readings, what it came to */
    section(u, lx, cy, w - 2 * PAD, "Flash", 1);
    {
        const char *key;
        int kind = KEY_GO, dim = 0;
        if (run) {
            key = s->ask == ASK_STOP ? "Stop? Press again" : "Cancel";
            kind = s->ask == ASK_STOP ? KEY_REC : KEY_PLAIN;
            dim = s->demo;
        } else {
            key = s->ask == ASK_FLASH ? "Flash? Press again" : "Flash";
            kind = s->ask == ASK_FLASH ? KEY_REC : KEY_GO;
        }
        float kw = fmaxf(150, ui_key_w(u, "Flash? Press again"));
        ui_key(u, cx, cy, kw, ROW_H, key, kind, dim, HIT_FLASH_GO, 0);
        ui_tip(u, run ? "Stops the flash (while writing it asks first: the dock then has no working firmware)"
                      : "Writes the file into the dock's ESP32-S3: press twice");
        draw_stages(u, s, cx + kw + 10, cy, cw - kw - 10);
    }
    cy += ROW_H + 8;
    {
        /* the bar: the writing; hatched while the ROM erases */
        float frac = s->st.total ? (float)((double)s->st.done / (double)s->st.total) : 0;
        if (!s->ran) frac = 0;
        espf_stage st = s->st.stage;
        uint32_t c = st == ESPF_DONE ? UK(u, K_GREEN) : st == ESPF_FAILED ? UK(u, K_RED) : st == ESPF_CANCELLED ? UK(u, K_ORANGE)
                   : UK(u, K_ACCENT);
        float bw = cw - 52;
        ui_well(u, cx, cy, bw, 16, 3, 0);
        if (frac > 0) ui_rrect(u, cx + 2, cy + 2, fmaxf(4, (bw - 4) * fminf(frac, 1)), 12, 2, c);
        if (s->ran && st == ESPF_ERASING) ui_hatch(u, cx + 2, cy + 2, bw - 4, 12);
        for (int q = 1; q < 4; q++) ui_rect_a(u, cx + bw * q / 4, cy + 3, 1, 10, 0xFFFFFF, 0.10f);
        char pct[16];
        snprintf(pct, sizeof pct, s->ran ? "%d %%" : DASH, (int)(frac * 100));
        ui_str_r(u, ui_f(T_MONO, 12), cx + cw, cy + 8, pct, s->ran ? UK(u, K_TEXT) : UK(u, K_DIM));
        ui_hit(u, cx, cy, cw, 16, HIT_FLASH_INFO, 12);
        ui_tip(u, "How much of the file is written; hatched while the ESP32 erases");
    }
    cy += 16 + 8;
    {
        /* the readings */
        const espf_status *st = &s->st;
        float rw = cw / 4;
        char v[64];
        uint32_t on = UK(u, K_TEXT), off = UK(u, K_DIM);
        if (s->ran) snprintf(v, sizeof v, "%d baud", st->baud);
        else snprintf(v, sizeof v, DASH);
        reading(u, cx, cy, rw, "SPEED", v, s->ran ? on : off);
        char chip[32] = DASH;
        if (s->ran && st->chip_id >= 0) espf_chip_name(st->chip_id, chip, sizeof chip);
        reading(u, cx + rw, cy, rw, "CHIP", chip, s->ran && st->chip_id >= 0 ? (st->chip_id == ESPF_CHIP_S3 ? on : UK(u, K_RED)) : off);
        if (s->ran) snprintf(v, sizeof v, "%lu / %lu KB", (unsigned long)(st->done / 1024), (unsigned long)((st->total + 512) / 1024));
        else if (s->data) snprintf(v, sizeof v, "0 / %lu KB at 0x%05X", (unsigned long)((s->im.size + 512) / 1024), (unsigned)s->im.addr);
        else snprintf(v, sizeof v, DASH);
        reading(u, cx + 2 * rw, cy, rw, "WRITTEN", v, s->ran ? on : off);
        if (s->ran) {
            Uint64 t1 = s->t_end ? s->t_end : now;
            fmt_secs(v, sizeof v, (double)(t1 - s->t_start) / 1000);
            if (run) app_wake_in(a, 500);
        } else snprintf(v, sizeof v, DASH);
        reading(u, cx + 3 * rw, cy, rw, "TIME", v, s->ran ? on : off);
        for (int q = 1; q < 4; q++) ui_rect(u, cx + rw * q - 8, cy + 2, 1, 24, UK(u, K_ROWLINE));
    }
    cy += 30 + 6;
    {
        /* what it came to, what it is doing, or what it asks */
        const char *msg;
        int mk;
        if (s->ask == ASK_FLASH) {
            snprintf(line, sizeof line, "Writes firmware %s through %s (%s) and restarts the board: press Flash again",
                     s->im.version, path_name(s->port), s->im.layout);
            msg = line;
            mk = K_RED;
        } else if (s->ask == ASK_STOP) {
            msg = "Stopping now leaves the dock without working firmware until it is flashed again: press Stop again";
            mk = K_RED;
        } else if (s->waiting) {
            msg = "Waiting for the dock to let go of its port" ELLIPSIS;
            mk = K_ACCENT;
        } else if (s->note[0] && !run) {
            msg = s->note;
            mk = K_ORANGE;
        } else if (s->ran) {
            msg = s->st.message;
            espf_stage st = s->st.stage;
            mk = st == ESPF_DONE ? K_GREEN : st == ESPF_FAILED ? K_RED : st == ESPF_CANCELLED ? K_ORANGE : K_ACCENT;
        } else {
            if (s->data) snprintf(line, sizeof line, "Writes the %s. Flash asks twice; then the dock restarts by itself", s->im.layout);
            else snprintf(line, sizeof line, "Flash asks twice. It takes about half a minute; then the dock restarts by itself");
            msg = line;
            mk = K_DIM;
        }
        ui_font mf = mk == K_DIM ? nf : ui_f(T_SEMI, 12);
        ui_span sp[4];
        int nl = ui_wrap(u, mf, msg, cw, sp, 4);
        if (nl > 2) nl = 2;
        for (int l = 0; l < nl; l++) {
            if (l == 1 && ui_wrap(u, mf, msg, cw, sp, 4) > 2) ui_str_fit(u, mf, cx, cy + 7 + l * 15, cw, msg + sp[l].start, UK(u, mk));
            else ui_strn(u, mf, cx, cy + 7 + l * 15, msg + sp[l].start, sp[l].len, UK(u, mk));
        }
        if (mk != K_DIM) {
            ui_hit(u, cx, cy, cw, 30, HIT_FLASH_INFO, 13);
            ui_tip(u, msg);
        }
    }
    cy += 30 + 18;

    /* Log */
    if (rows) {
        section(u, lx, cy - 4, w - 2 * PAD, "Log", 1);
        ui_str(u, in_cap(), cx, cy + 6, "what Tapes sent and what the ESP32's ROM loader answered", UK(u, K_DIM));
        if (s->ran && s->st.lines_ok == 0)
            ui_str_r(u, in_cap(), cx + cw, cy + 6, "no DTR and RTS on this port", UK(u, K_ORANGE));
        cy += 20;
        draw_log(u, s, cx, cy, cw, rows);
    }

    /* the footer */
    float fy = y + h - 1 - FOOT_H;
    ui_rect(u, x + 1, fy, w - 2, FOOT_H, UK(u, K_BAR));
    ui_rect(u, x + 1, fy, w - 2, 1, UK(u, K_EDGE));
    const char *foot = run ? "Flashing" DOT "keep the cable in until it ends" DOT "Cancel stops it"
                           : "Esc closes" DOT "a .bin dropped on the window is taken as the file" DOT
                             "no answer: hold BOOT, tap RST, let go of BOOT";
    ui_str_fit(u, nf, x + 14, fy + FOOT_H / 2, w - 28, foot, UK(u, K_DIM));
}

/* ---- events ---- */

static void open_ports(app *a, flashdlg *s, const ui_hitbox *h)
{
    ui *u = &a->ui;
    if (ui_menu_is_open(u, MENU_FLASH_PORT)) {
        ui_menu_close(u);
        return;
    }
    ui_menu_open(u, MENU_FLASH_PORT, 0, h->x, h->y, h->w, h->h, 0, 0);
    int listed = 0;
    for (int i = 0; i < s->n_ports; i++) {
        const char *info = dock_socket(a, s, s->ports[i]) ? "the dock's USB socket: not this one"
                         : looks_bridge(s->ports[i]) ? "USB to serial" : "";
        ui_menu_add(u, s->ports[i], info, !strcmp(s->ports[i], s->port));
        listed |= !strcmp(s->ports[i], s->port);
    }
    if (s->port[0] && !listed) ui_menu_add(u, s->port, "not here now", 1);
    if (!s->n_ports && !s->port[0]) ui_menu_add(u, "no serial port here", "plug the board's COM socket in, then Refresh", 0);
}

static void choose_port(flashdlg *s, int index)
{
    if (index >= 0 && index < s->n_ports) snprintf(s->port, sizeof s->port, "%s", s->ports[index]);
    s->ask = ASK_NONE;
    s->note[0] = 0;
}

static void close_dlg(app *a)
{
    if (a->dialog == DLG_FLASH && !flashdlg_busy(a)) app_dialog(a, DLG_FLASH);
}

static void click(app *a, flashdlg *s, const ui_hitbox *h)
{
    int id = h ? h->id : 0;
    if (s->ask && id != HIT_FLASH_GO) s->ask = ASK_NONE;      /* a click elsewhere takes the question back */
    switch (id) {
    case HIT_FLASH_PORT: if (!running(s)) open_ports(a, s, h); break;
    case HIT_FLASH_REFRESH: if (!running(s)) s->ports_state = 0; break;
    case HIT_FLASH_FILE: if (!running(s)) choose_file(a); break;
    case HIT_FLASH_GO: press_flash(a, s); break;
    case HIT_DIALOG_CLOSE: close_dlg(a); break;
    case HIT_DIALOG: case HIT_FLASH_INFO: break;
    default: if (!running(s)) close_dlg(a); break;              /* outside: closes, but not while flashing */
    }
}

int flashdlg_event(app *a, SDL_Event *e)
{
    ui *u = &a->ui;
    flashdlg *s = get(a);
    if (!s) return 0;
    if (u->menu.open) {
        int id, arg, idx;
        int m = ui_menu_event(u, e, &id, &arg, &idx);
        if (m == 2) {
            if (id == MENU_FLASH_PORT) choose_port(s, idx);
            return 1;
        }
        if (m) return 1;
    }
    switch (e->type) {
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
        if (e->button.button == SDL_BUTTON_LEFT) click(a, s, ui_hit_at(u, e->button.x, e->button.y));
        return 1;
    case SDL_EVENT_MOUSE_BUTTON_UP: case SDL_EVENT_MOUSE_WHEEL: case SDL_EVENT_TEXT_INPUT:
        return 1;
    case SDL_EVENT_KEY_DOWN:
        if (app_cmd_key(a, e)) return 1;                       /* Ctrl+Q, Ctrl +/-/0 as anywhere */
        if (e->key.key == SDLK_ESCAPE) {
            if (s->ask) s->ask = ASK_NONE;                      /* takes the question back */
            else close_dlg(a);
        }
        return 1;
    default:
        return 0;
    }
}
