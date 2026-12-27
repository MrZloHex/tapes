/* The dock by its names (dockname.h): its sound device as SDL names it on each system, the names that
 * are not it, its serial port by path, and the USB device with the test ID found in a sysfs tree of
 * the test's own (Linux). No SDL, no device: strings and files only. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if !defined(_WIN32)
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "dockname.h"
#include "testutil.h"

static void names(void)
{
    /* the dock's recording device, as each backend names it */
    static const char *const yes[] = {
        "Tapes Dock Mono",                      /* PipeWire, PulseAudio: product + profile */
        "Tapes Dock Analog Stereo",
        "Tapes Dock Analog Mono",
        "Tapes Dock:USB Audio",                 /* SDL's ALSA backend: card:pcm */
        "Line (Tapes Dock)",                    /* Windows: terminal type (device) */
        "Line (2- Tapes Dock)",
        "Microphone (Tapes Dock)",
        "Line (Tapes Dock Audio)",              /* named after the audio control interface instead */
        "Tapes Dock",                           /* macOS */
        "TAPES DOCK",
        "tapes dock mono",
    };
    for (size_t i = 0; i < sizeof yes / sizeof *yes; i++) {
        if (!dockname_audio(yes[i], 0)) printf("not taken for the dock: %s\n", yes[i]);
        CHECK(dockname_audio(yes[i], 0));
        CHECK(dockname_audio(yes[i], 1));
    }
    /* not the dock */
    static const char *const no[] = {
        "Tapes Dockyard Speaker",
        "MyTapes Dock",
        "Tapes",
        "Dock",
        "Tapes Docking Station Mono",
        "Built-in Audio Analog Stereo",
        "Monitor of Tapes Dock Mono",           /* what the dock's OUT plays, not its input */
        "monitor of Line (Tapes Dock)",
        "USB PnP Sound Device Mono",
        "Tape Dock",
        "TapesDock",
        "",
    };
    for (size_t i = 0; i < sizeof no / sizeof *no; i++) {
        if (dockname_audio(no[i], 1)) printf("taken for the dock: %s\n", no[i]);
        CHECK(!dockname_audio(no[i], 1));
    }
    CHECK(!dockname_audio(NULL, 1));
    CHECK(!dockname_has(NULL));
    /* the USB ID database's name of 1209:0001 (PipeWire, PulseAudio) only while such a device named
     * the dock is plugged in */
    CHECK(!dockname_audio("pid.codes Test PID Mono", 0));
    CHECK(dockname_audio("pid.codes Test PID Mono", 1));
    CHECK(dockname_audio("pid.codes Test PID Analog Stereo", 1));
    CHECK(!dockname_audio("Monitor of pid.codes Test PID Mono", 1));
    CHECK(!dockname_audio("pid.codes Mono", 1));
    /* the serial port by its path (Firmware update's "the dock's USB socket", Linux by-id) */
    CHECK(dockname_has("/dev/serial/by-id/usb-Tapes_Tapes_Dock_A1B2C3D4E5F6-if03"));
    CHECK(dockname_has("Tapes Dock Remote"));
    CHECK(dockname_has("tapes-dock"));
    CHECK(!dockname_has("/dev/serial/by-id/usb-Silicon_Labs_CP2102N_USB_to_UART_Bridge_Controller_0001-if00-port0"));
    CHECK(!dockname_has("/dev/ttyACM0"));
    CHECK(!dockname_has("COM3"));
    CHECK(!dockname_has("/dev/serial/by-id/usb-Tapes_Tapes_Dockyard_1-if00"));
}

#if !defined(_WIN32) && !defined(__APPLE__)
static void put(const char *dir, const char *name, const char *text)
{
    char p[512];
    snprintf(p, sizeof p, "%s/%s", dir, name);
    FILE *f = fopen(p, "w");
    if (!f) {
        printf("cannot write %s\n", p);
        g_failures++;
        return;
    }
    fputs(text, f);
    fclose(f);
}

/* A USB device in the fake sysfs tree (NULL product: none). */
static void usb_dev(const char *root, const char *name, const char *vid, const char *pid, const char *product)
{
    char d[512];
    snprintf(d, sizeof d, "%s/bus/usb/devices/%s", root, name);
    mkdir(d, 0755);
    put(d, "idVendor", vid);
    put(d, "idProduct", pid);
    if (product) put(d, "product", product);
}

static void rm_tree(const char *path)
{
    DIR *d = opendir(path);
    if (d) {
        struct dirent *e;
        while ((e = readdir(d)) != NULL) {
            if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
            char p[700];
            snprintf(p, sizeof p, "%s/%s", path, e->d_name);
            rm_tree(p);
        }
        closedir(d);
        rmdir(path);
    } else remove(path);
}

static void sysfs(void)
{
    char root[256], d[512];
    snprintf(root, sizeof root, "test_dockname_sys.%ld", (long)getpid());
    rm_tree(root);
    mkdir(root, 0755);
    snprintf(d, sizeof d, "%s/bus", root);
    mkdir(d, 0755);
    snprintf(d, sizeof d, "%s/bus/usb", root);
    mkdir(d, 0755);
    snprintf(d, sizeof d, "%s/bus/usb/devices", root);
    mkdir(d, 0755);
    CHECK(!dockname_test_id_present(root));             /* no devices */
    usb_dev(root, "usb1", "1d6b", "0002", "xHCI Host Controller\n");
    usb_dev(root, "1-1", "10c4", "ea60", "CP2102N USB to UART Bridge Controller\n");
    usb_dev(root, "1-2", "1209", "0001", "Someone's Gadget\n");     /* the test ID, another device */
    snprintf(d, sizeof d, "%s/bus/usb/devices/1-1:1.0", root);      /* an interface: no IDs */
    mkdir(d, 0755);
    CHECK(!dockname_test_id_present(root));
    usb_dev(root, "1-3", "1234", "5678", "Tapes Dock\n");            /* the name, another ID: not this fallback */
    CHECK(!dockname_test_id_present(root));
    usb_dev(root, "1-4", "1209", "0001", "Tapes Dock\n");
    CHECK(dockname_test_id_present(root));
    rm_tree(root);
    CHECK(!dockname_test_id_present(root));             /* gone */
    CHECK(!dockname_test_id_present("/nonexistent-sys-tree"));
}
#endif

int main(void)
{
    names();
#if !defined(_WIN32) && !defined(__APPLE__)
    sysfs();
#endif
    TEST_DONE();
}
