/* realpath (same_device) is XSI: the build asks for plain POSIX only, and without
 * this glibc hides it unless the optimizer's fortify headers happen to declare it */
#if !defined(_WIN32) && !defined(_XOPEN_SOURCE)
#define _XOPEN_SOURCE 700
#endif
/* CRTSCTS (hardware flow control, cleared below: left on, writes stall on some adapters) is not
 * POSIX either: glibc shows it only with the default (BSD and SVID) names */
#if !defined(_WIN32) && !defined(_DEFAULT_SOURCE)
#define _DEFAULT_SOURCE
#endif

#include "serial.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LINE_MAX_BYTES 512

struct serial;

#if defined(_WIN32)
/* ---------------------------------------------------------------- Windows */
#include <windows.h>
#include <cfgmgr32.h>

#include "dockname.h"

struct serial {
    HANDLE h;
    char buf[LINE_MAX_BYTES * 2];
    size_t len;
    int dtr, rts;                       /* the levels set last (the raw port) */
};

serial *serial_open(const char *path, char *err, size_t errcap)
{
    char full[SERIAL_PATH + 8];
    /* COM10 and up need the \\.\ prefix; it is fine for all */
    if (strncmp(path, "\\\\.\\", 4)) snprintf(full, sizeof full, "\\\\.\\%s", path);
    else snprintf(full, sizeof full, "%s", path);
    HANDLE h = CreateFileA(full, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        if (err) snprintf(err, errcap, "cannot open %s (error %lu)", path, (unsigned long)GetLastError());
        return NULL;
    }
    DCB dcb;
    memset(&dcb, 0, sizeof dcb);
    dcb.DCBlength = sizeof dcb;
    if (GetCommState(h, &dcb)) {
        dcb.BaudRate = CBR_115200;
        dcb.ByteSize = 8;
        dcb.Parity = NOPARITY;
        dcb.StopBits = ONESTOPBIT;
        dcb.fBinary = TRUE;
        dcb.fParity = FALSE;
        dcb.fOutxCtsFlow = FALSE;
        dcb.fOutxDsrFlow = FALSE;
        dcb.fDtrControl = DTR_CONTROL_ENABLE;      /* the dock answers only while DTR is high */
        dcb.fRtsControl = RTS_CONTROL_ENABLE;
        dcb.fOutX = FALSE;
        dcb.fInX = FALSE;
        dcb.fNull = FALSE;
        dcb.fAbortOnError = FALSE;
        SetCommState(h, &dcb);
    }
    serial *s = calloc(1, sizeof *s);
    if (!s) {
        CloseHandle(h);
        if (err) snprintf(err, errcap, "out of memory");
        return NULL;
    }
    s->h = h;
    PurgeComm(h, PURGE_RXCLEAR | PURGE_TXCLEAR);
    return s;
}

void serial_close(serial *s)
{
    if (!s) return;
    CloseHandle(s->h);      /* DTR drops: the dock stops the recorder */
    free(s);
}

int serial_write(serial *s, const char *data, size_t n, int timeout_ms)
{
    COMMTIMEOUTS to;
    memset(&to, 0, sizeof to);
    to.WriteTotalTimeoutConstant = (DWORD)timeout_ms;
    SetCommTimeouts(s->h, &to);
    size_t done = 0;
    while (done < n) {
        DWORD w = 0;
        if (!WriteFile(s->h, data + done, (DWORD)(n - done), &w, NULL) || w == 0) return -1;
        done += w;
    }
    return 0;
}

void serial_flush_input(serial *s)
{
    s->len = 0;
    PurgeComm(s->h, PURGE_RXCLEAR);
}

/* ---- raw bytes and the modem lines (the ESP32's loader) ---- */

serial *serial_open_raw(const char *path, int baud, int *busy, char *err, size_t errcap)
{
    char full[SERIAL_PATH + 8];
    if (busy) *busy = 0;
    if (strncmp(path, "\\\\.\\", 4)) snprintf(full, sizeof full, "\\\\.\\%s", path);
    else snprintf(full, sizeof full, "%s", path);
    HANDLE h = CreateFileA(full, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        DWORD e = GetLastError();
        if (busy) *busy = e == ERROR_ACCESS_DENIED || e == ERROR_SHARING_VIOLATION;
        if (err) snprintf(err, errcap, "cannot open %s (error %lu%s)", path, (unsigned long)e, e == ERROR_ACCESS_DENIED ? ": in use" : "");
        return NULL;
    }
    DCB dcb;
    memset(&dcb, 0, sizeof dcb);
    dcb.DCBlength = sizeof dcb;
    if (!GetCommState(h, &dcb)) {
        if (err) snprintf(err, errcap, "%s is not a serial port (error %lu)", path, (unsigned long)GetLastError());
        CloseHandle(h);
        return NULL;
    }
    dcb.BaudRate = (DWORD)baud;
    dcb.ByteSize = 8;
    dcb.Parity = NOPARITY;
    dcb.StopBits = ONESTOPBIT;
    dcb.fBinary = TRUE;
    dcb.fParity = FALSE;
    dcb.fOutxCtsFlow = FALSE;
    dcb.fOutxDsrFlow = FALSE;
    dcb.fDsrSensitivity = FALSE;
    dcb.fDtrControl = DTR_CONTROL_DISABLE;      /* both low, as esptool (pyserial) opens it: no reset */
    dcb.fRtsControl = RTS_CONTROL_DISABLE;
    dcb.fOutX = FALSE;
    dcb.fInX = FALSE;
    dcb.fNull = FALSE;
    dcb.fAbortOnError = FALSE;
    if (!SetCommState(h, &dcb)) {
        if (err) snprintf(err, errcap, "cannot set up %s (error %lu)", path, (unsigned long)GetLastError());
        CloseHandle(h);
        return NULL;
    }
    serial *s = calloc(1, sizeof *s);
    if (!s) {
        CloseHandle(h);
        if (err) snprintf(err, errcap, "out of memory");
        return NULL;
    }
    s->h = h;
    s->dtr = s->rts = 0;
    PurgeComm(h, PURGE_RXCLEAR | PURGE_TXCLEAR);
    return s;
}

int serial_read(serial *s, void *buf, size_t cap, int timeout_ms)
{
    if (s->len) {                               /* what a line read left */
        size_t n = s->len < cap ? s->len : cap;
        memcpy(buf, s->buf, n);
        memmove(s->buf, s->buf + n, s->len - n);
        s->len -= n;
        return (int)n;
    }
    COMMTIMEOUTS to;
    memset(&to, 0, sizeof to);
    to.ReadIntervalTimeout = MAXDWORD;          /* returns at once when bytes are there, */
    to.ReadTotalTimeoutMultiplier = MAXDWORD;   /* else waits for the first one */
    to.ReadTotalTimeoutConstant = (DWORD)(timeout_ms < 1 ? 1 : timeout_ms);
    SetCommTimeouts(s->h, &to);
    DWORD got = 0;
    if (!ReadFile(s->h, buf, (DWORD)cap, &got, NULL)) return SERIAL_GONE;
    return got ? (int)got : SERIAL_TIMEOUT;
}

int serial_set_baud(serial *s, int baud)
{
    DCB dcb;
    memset(&dcb, 0, sizeof dcb);
    dcb.DCBlength = sizeof dcb;
    if (!GetCommState(s->h, &dcb)) return -1;
    dcb.BaudRate = (DWORD)baud;
    /* GetCommState still has the lines as they were opened (EscapeCommFunction does not change the
     * DCB): set them as they are now, or SetCommState would raise them again and reset the chip */
    dcb.fDtrControl = s->dtr ? DTR_CONTROL_ENABLE : DTR_CONTROL_DISABLE;
    dcb.fRtsControl = s->rts ? RTS_CONTROL_ENABLE : RTS_CONTROL_DISABLE;
    return SetCommState(s->h, &dcb) ? 0 : -1;
}

int serial_set_dtr(serial *s, int on)
{
    if (!EscapeCommFunction(s->h, on ? SETDTR : CLRDTR)) return -1;
    s->dtr = on != 0;
    return 0;
}

int serial_set_rts(serial *s, int on)
{
    if (!EscapeCommFunction(s->h, on ? SETRTS : CLRRTS)) return -1;
    s->rts = on != 0;
    /* adapters on usbser.sys send the new RTS only with a change of DTR: DTR set again as it is (esptool) */
    EscapeCommFunction(s->h, s->dtr ? SETDTR : CLRDTR);
    return 0;
}

int serial_set_dtr_rts(serial *s, int dtr, int rts)
{
    DCB dcb;
    memset(&dcb, 0, sizeof dcb);
    dcb.DCBlength = sizeof dcb;
    if (!GetCommState(s->h, &dcb)) return -1;
    dcb.fDtrControl = dtr ? DTR_CONTROL_ENABLE : DTR_CONTROL_DISABLE;
    dcb.fRtsControl = rts ? RTS_CONTROL_ENABLE : RTS_CONTROL_DISABLE;
    if (!SetCommState(s->h, &dcb)) return -1;
    s->dtr = dtr != 0;
    s->rts = rts != 0;
    return 0;
}

static int take_line(serial *s, char *out, size_t cap)
{
    size_t i = 0;
    for (;;) {
        while (i < s->len && s->buf[i] != '\n' && s->buf[i] != '\r') i++;
        if (i >= s->len) return -1;
        if (i == 0) {                       /* an empty line: skip its ending */
            memmove(s->buf, s->buf + 1, --s->len);
            continue;
        }
        size_t n = i < cap - 1 ? i : cap - 1;
        memcpy(out, s->buf, n);
        out[n] = 0;
        memmove(s->buf, s->buf + i + 1, s->len - i - 1);
        s->len -= i + 1;
        return (int)n;
    }
}

int serial_read_line(serial *s, char *out, size_t cap, int timeout_ms)
{
    ULONGLONG end = GetTickCount64() + (ULONGLONG)(timeout_ms < 0 ? 0 : timeout_ms);
    for (;;) {
        int n = take_line(s, out, cap);
        if (n >= 0) return n;
        if (s->len >= sizeof s->buf - 1) s->len = 0;          /* no line ending in a long time: junk */
        ULONGLONG now = GetTickCount64();
        if (now >= end) return SERIAL_TIMEOUT;
        COMMTIMEOUTS to;
        memset(&to, 0, sizeof to);
        to.ReadIntervalTimeout = MAXDWORD;                    /* returns at once when bytes are there, */
        to.ReadTotalTimeoutMultiplier = MAXDWORD;             /* else waits for the first one */
        to.ReadTotalTimeoutConstant = (DWORD)(end - now);
        SetCommTimeouts(s->h, &to);
        DWORD got = 0;
        if (!ReadFile(s->h, s->buf + s->len, (DWORD)(sizeof s->buf - 1 - s->len), &got, NULL)) return SERIAL_GONE;
        s->len += got;
    }
}

/* DEVPKEY_Device_BusReportedDeviceDesc, {540b947e-8b40-45bc-a8a2-6a0b894cbda2} 4: what a USB device
 * or a function of it says it is (its iInterface or iProduct string; the registry's DeviceDesc and
 * FriendlyName are the driver's, "USB Serial Device"). Written out here so that no GUID has to be
 * defined (devpkey.h wants initguid.h first). */
static const DEVPROPKEY BUS_DESC = { { 0x540b947e, 0x8b40, 0x45bc, { 0xa8, 0xa2, 0x6a, 0x0b, 0x89, 0x4c, 0xbd, 0xa2 } }, 4 };

/* A registry string value of the key, as UTF-8 ("" when there is none). */
static void reg_text(HKEY k, const char *name, char *out, DWORD cap)
{
    DWORD l = cap - 1, type = 0;
    out[0] = 0;
    if (RegQueryValueExA(k, name, NULL, &type, (BYTE *)out, &l) != ERROR_SUCCESS || type != REG_SZ) {
        out[0] = 0;
        return;
    }
    out[l < cap ? l : cap - 1] = 0;
}

/* Does the device USB\<dev>\<inst>, plugged in now, or the device it is a function of, say it is the
 * dock ("Tapes Dock Remote", "Tapes Dock")? Only asks Windows what it was told when the device came;
 * nothing is opened. */
static int bus_says_dock(const char *dev, const char *inst)
{
    char id[300];
    snprintf(id, sizeof id, "USB\\%s\\%s", dev, inst);
    DEVINST dn;
    if (CM_Locate_DevNodeA(&dn, id, CM_LOCATE_DEVNODE_NORMAL) != CR_SUCCESS) return 0;  /* not plugged in */
    for (int up = 0; up < 2; up++) {
        WCHAR w[256];
        ULONG size = sizeof w;
        DEVPROPTYPE type = 0;
        if (CM_Get_DevNode_PropertyW(dn, &BUS_DESC, &type, (PBYTE)w, &size, 0) == CR_SUCCESS &&
            type == DEVPROP_TYPE_STRING) {
            char s[512];
            w[sizeof w / sizeof *w - 1] = 0;
            if (WideCharToMultiByte(CP_UTF8, 0, w, -1, s, (int)sizeof s, NULL, NULL) > 0 && dockname_has(s)) return 1;
        }
        DEVINST parent;
        if (up || CM_Get_Parent(&parent, dn, 0) != CR_SUCCESS) break;
        dn = parent;
    }
    return 0;
}

/* The COM ports of USB devices (Enum\USB\<dev>\<instance>\Device Parameters, PortName) that are the
 * dock: the dock's VID/PID (the pid.codes test PID, the firmware's default) or a name that says
 * "Tapes Dock" (the registry's FriendlyName or DeviceDesc, or what the device itself reported), so that
 * the dock with an ID of its own is found too. Nothing is opened. */
size_t serial_candidates(char (*out)[SERIAL_PATH], size_t max)
{
    size_t n = 0;
    HKEY usb;
    if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, "SYSTEM\\CurrentControlSet\\Enum\\USB", 0, KEY_READ, &usb) != ERROR_SUCCESS) return 0;
    for (DWORD i = 0; n < max; i++) {
        char dev[128];
        DWORD dl = sizeof dev;
        if (RegEnumKeyExA(usb, i, dev, &dl, NULL, NULL, NULL, NULL) != ERROR_SUCCESS) break;
        int our_id = _strnicmp(dev, "VID_1209&PID_0001", 17) == 0;
        HKEY dk;
        if (RegOpenKeyExA(usb, dev, 0, KEY_READ, &dk) != ERROR_SUCCESS) continue;
        for (DWORD j = 0; n < max; j++) {
            char inst[128];
            DWORD il = sizeof inst;
            if (RegEnumKeyExA(dk, j, inst, &il, NULL, NULL, NULL, NULL) != ERROR_SUCCESS) break;
            char sub[300], port[64];
            snprintf(sub, sizeof sub, "%s\\Device Parameters", inst);
            HKEY pk;
            if (RegOpenKeyExA(dk, sub, 0, KEY_READ, &pk) != ERROR_SUCCESS) continue;
            reg_text(pk, "PortName", port, (DWORD)sizeof port);
            RegCloseKey(pk);
            if (!port[0]) continue;                     /* not a serial port */
            int ours = our_id;
            if (!ours) {
                HKEY ik;
                if (RegOpenKeyExA(dk, inst, 0, KEY_READ, &ik) == ERROR_SUCCESS) {
                    char name[512];
                    reg_text(ik, "FriendlyName", name, (DWORD)sizeof name);
                    ours = dockname_has(name);
                    if (!ours) {
                        reg_text(ik, "DeviceDesc", name, (DWORD)sizeof name);     /* "@usb.inf,...;USB Serial Device" */
                        ours = dockname_has(name);
                    }
                    RegCloseKey(ik);
                }
            }
            if (!ours) ours = bus_says_dock(dev, inst);
            if (!ours) continue;
            int dup = 0;
            for (size_t k = 0; k < n; k++) dup |= !_stricmp(out[k], port);
            if (!dup) snprintf(out[n++], SERIAL_PATH, "%s", port);
        }
        RegCloseKey(dk);
    }
    RegCloseKey(usb);
    return n;
}

const char *serial_search_text(void) { return "COM ports of USB devices VID_1209&PID_0001 or named Tapes Dock"; }

int serial_same_port(const char *a, const char *b)
{
    if (!strncmp(a, "\\\\.\\", 4)) a += 4;
    if (!strncmp(b, "\\\\.\\", 4)) b += 4;
    return a[0] && !_stricmp(a, b);
}

/* Every COM port the system has (HARDWARE\DEVICEMAP\SERIALCOMM), from the registry: none is opened. */
size_t serial_list_ports(const char *dev_dir, char (*out)[SERIAL_PATH], size_t max)
{
    (void)dev_dir;
    size_t n = 0;
    HKEY k;
    if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, "HARDWARE\\DEVICEMAP\\SERIALCOMM", 0, KEY_READ, &k) != ERROR_SUCCESS) return 0;
    for (DWORD i = 0; n < max; i++) {
        char name[256], port[64];
        DWORD nl = sizeof name, pl = sizeof port - 1, type = 0;
        LONG r = RegEnumValueA(k, i, name, &nl, NULL, &type, (BYTE *)port, &pl);
        if (r == ERROR_NO_MORE_ITEMS) break;
        if (r != ERROR_SUCCESS || type != REG_SZ) continue;
        port[pl < sizeof port ? pl : sizeof port - 1] = 0;
        int dup = 0;
        for (size_t j = 0; j < n; j++) dup |= !strcmp(out[j], port);
        if (!dup && port[0]) snprintf(out[n++], SERIAL_PATH, "%s", port);
    }
    RegCloseKey(k);
    return n;
}

#else
/* ---------------------------------------------------------- Linux, macOS */
#if defined(__APPLE__)
#include "serial_mac.h"
#endif
#include <errno.h>
#include <fcntl.h>
#include <glob.h>
#include <limits.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

struct serial {
    int fd;
    char buf[LINE_MAX_BYTES * 2];
    size_t len;
};

static long long now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long long)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

serial *serial_open(const char *path, char *err, size_t errcap)
{
    int fd = open(path, O_RDWR | O_NOCTTY | O_NONBLOCK);
    if (fd < 0) {
        if (err) snprintf(err, errcap, "cannot open %s: %s", path, strerror(errno));
        return NULL;
    }
    struct termios t;
    if (tcgetattr(fd, &t) != 0) {
        if (err) snprintf(err, errcap, "%s is not a serial port: %s", path, strerror(errno));
        close(fd);
        return NULL;
    }
    t.c_iflag &= (tcflag_t)~(IGNBRK | BRKINT | PARMRK | ISTRIP | INLCR | IGNCR | ICRNL | IXON | IXOFF);
    t.c_oflag &= (tcflag_t)~OPOST;
    t.c_lflag &= (tcflag_t)~(ECHO | ECHONL | ICANON | ISIG | IEXTEN);
    t.c_cflag &= (tcflag_t)~(CSIZE | PARENB);
    t.c_cflag |= CS8 | HUPCL;           /* closing the port drops DTR: the dock stops the recorder */
    t.c_cflag |= CLOCAL | CREAD;
#ifdef CRTSCTS
    t.c_cflag &= (tcflag_t)~CRTSCTS;
#endif
    t.c_cflag &= (tcflag_t)~(CSTOPB | PARENB);
    t.c_cc[VMIN] = 0;
    t.c_cc[VTIME] = 0;
    cfsetispeed(&t, B115200);
    cfsetospeed(&t, B115200);
    if (tcsetattr(fd, TCSANOW, &t) != 0) {
        if (err) snprintf(err, errcap, "cannot set up %s: %s", path, strerror(errno));
        close(fd);
        return NULL;
    }
#ifdef TIOCEXCL
    ioctl(fd, TIOCEXCL);                /* nobody else opens it while we have it (best effort) */
#endif
#ifdef TIOCMBIS
    int dtr = TIOCM_DTR | TIOCM_RTS;    /* opening raises them; make sure: the dock answers only with DTR high */
    ioctl(fd, TIOCMBIS, &dtr);
#endif
    tcflush(fd, TCIOFLUSH);
    serial *s = calloc(1, sizeof *s);
    if (!s) {
        close(fd);
        if (err) snprintf(err, errcap, "out of memory");
        return NULL;
    }
    s->fd = fd;
    return s;
}

void serial_close(serial *s)
{
    if (!s) return;
#ifdef TIOCNXCL
    ioctl(s->fd, TIOCNXCL);             /* the exclusive flag outlives the open file on some ttys */
#endif
    close(s->fd);                       /* DTR drops: the dock stops the recorder */
    free(s);
}

int serial_write(serial *s, const char *data, size_t n, int timeout_ms)
{
    long long end = now_ms() + timeout_ms;
    size_t done = 0;
    while (done < n) {
        ssize_t w = write(s->fd, data + done, n - done);
        if (w > 0) {
            done += (size_t)w;
            continue;
        }
        if (w < 0 && errno != EAGAIN && errno != EINTR) return -1;
        long long left = end - now_ms();
        if (left <= 0) return -1;
        struct pollfd p = { s->fd, POLLOUT, 0 };
        if (poll(&p, 1, (int)left) < 0 && errno != EINTR) return -1;
        if (p.revents & (POLLERR | POLLHUP | POLLNVAL)) return -1;
    }
    return 0;
}

void serial_flush_input(serial *s)
{
    s->len = 0;
    tcflush(s->fd, TCIFLUSH);
}

static int take_line(serial *s, char *out, size_t cap)
{
    for (;;) {
        size_t i = 0;
        while (i < s->len && s->buf[i] != '\n' && s->buf[i] != '\r') i++;
        if (i >= s->len) return -1;
        if (i == 0) {                       /* an empty line (or the second half of \r\n) */
            memmove(s->buf, s->buf + 1, --s->len);
            continue;
        }
        size_t n = i < cap - 1 ? i : cap - 1;
        memcpy(out, s->buf, n);
        out[n] = 0;
        memmove(s->buf, s->buf + i + 1, s->len - i - 1);
        s->len -= i + 1;
        return (int)n;
    }
}

int serial_read_line(serial *s, char *out, size_t cap, int timeout_ms)
{
    long long end = now_ms() + (timeout_ms < 0 ? 0 : timeout_ms);
    for (;;) {
        int n = take_line(s, out, cap);
        if (n >= 0) return n;
        if (s->len >= sizeof s->buf - 1) s->len = 0;      /* no line ending in a long time: junk */
        long long left = end - now_ms();
        if (left < 0) left = 0;
        struct pollfd p = { s->fd, POLLIN, 0 };
        int r = poll(&p, 1, (int)left);
        if (r < 0) {
            if (errno == EINTR) continue;
            return SERIAL_GONE;
        }
        if (r == 0) return SERIAL_TIMEOUT;
        if (p.revents & POLLIN) {
            ssize_t g = read(s->fd, s->buf + s->len, sizeof s->buf - 1 - s->len);
            if (g > 0) s->len += (size_t)g;
            else if (g == 0 || (errno != EAGAIN && errno != EINTR)) return SERIAL_GONE;
        } else if (p.revents & (POLLERR | POLLHUP | POLLNVAL)) {
            return SERIAL_GONE;
        }
    }
}

/* ---- raw bytes and the modem lines (the ESP32's loader) ---- */

#if defined(__APPLE__) && !defined(IOSSIOSPEED) && defined(_IOW)
#define IOSSIOSPEED _IOW('T', 2, speed_t)       /* <IOKit/serial/ioss.h>: any speed, after tcsetattr */
#endif

/* The termios speed for baud, 0 when there is none (macOS has no 460800: IOSSIOSPEED). */
static speed_t speed_of(int baud)
{
    switch (baud) {
    case 115200: return B115200;
#ifdef B230400
    case 230400: return B230400;
#endif
#ifdef B460800
    case 460800: return B460800;
#endif
#ifdef B921600
    case 921600: return B921600;
#endif
    default: return 0;
    }
}

static int apply_baud(int fd, struct termios *t, int baud)
{
    speed_t sp = speed_of(baud);
#if defined(__APPLE__) && defined(IOSSIOSPEED)
    if (!sp) {
        cfsetispeed(t, B115200);
        cfsetospeed(t, B115200);
        if (tcsetattr(fd, TCSANOW, t) != 0) return -1;
        speed_t any = (speed_t)baud;
        return ioctl(fd, IOSSIOSPEED, &any) == 0 ? 0 : -1;
    }
#endif
    if (!sp) return -1;
    cfsetispeed(t, sp);
    cfsetospeed(t, sp);
    return tcsetattr(fd, TCSANOW, t) == 0 ? 0 : -1;
}

serial *serial_open_raw(const char *path, int baud, int *busy, char *err, size_t errcap)
{
    if (busy) *busy = 0;
    int fd = open(path, O_RDWR | O_NOCTTY | O_NONBLOCK);
    if (fd < 0) {
        if (busy) *busy = errno == EBUSY;
        if (err) snprintf(err, errcap, "cannot open %s: %s", path, strerror(errno));
        return NULL;
    }
    struct termios t;
    if (tcgetattr(fd, &t) != 0) {
        if (err) snprintf(err, errcap, "%s is not a serial port: %s", path, strerror(errno));
        close(fd);
        return NULL;
    }
    t.c_iflag &= (tcflag_t)~(IGNBRK | BRKINT | PARMRK | ISTRIP | INLCR | IGNCR | ICRNL | IXON | IXOFF);
#ifdef IXANY
    t.c_iflag &= (tcflag_t)~IXANY;
#endif
    t.c_oflag &= (tcflag_t)~OPOST;
    t.c_lflag &= (tcflag_t)~(ECHO | ECHONL | ICANON | ISIG | IEXTEN);
    t.c_cflag &= (tcflag_t)~(CSIZE | PARENB | CSTOPB);
    t.c_cflag |= CS8 | CLOCAL | CREAD;
#ifdef CRTSCTS
    t.c_cflag &= (tcflag_t)~CRTSCTS;
#endif
    t.c_cc[VMIN] = 0;
    t.c_cc[VTIME] = 0;
    if (apply_baud(fd, &t, baud) != 0) {
        if (err) snprintf(err, errcap, "cannot set up %s at %d baud: %s", path, baud, strerror(errno));
        close(fd);
        return NULL;
    }
#ifdef TIOCEXCL
    ioctl(fd, TIOCEXCL);                /* nobody else opens it while we have it (best effort) */
#endif
    tcflush(fd, TCIOFLUSH);
    serial *s = calloc(1, sizeof *s);
    if (!s) {
        close(fd);
        if (err) snprintf(err, errcap, "out of memory");
        return NULL;
    }
    s->fd = fd;
    return s;
}

int serial_read(serial *s, void *buf, size_t cap, int timeout_ms)
{
    if (s->len) {                               /* what a line read left */
        size_t n = s->len < cap ? s->len : cap;
        memcpy(buf, s->buf, n);
        memmove(s->buf, s->buf + n, s->len - n);
        s->len -= n;
        return (int)n;
    }
    long long end = now_ms() + (timeout_ms < 0 ? 0 : timeout_ms);
    for (;;) {
        long long left = end - now_ms();
        if (left < 0) left = 0;
        struct pollfd p = { s->fd, POLLIN, 0 };
        int r = poll(&p, 1, (int)left);
        if (r < 0) {
            if (errno == EINTR) continue;
            return SERIAL_GONE;
        }
        if (r == 0) return SERIAL_TIMEOUT;
        if (p.revents & POLLIN) {
            ssize_t g = read(s->fd, buf, cap);
            if (g > 0) return (int)g;
            if (g == 0 || (errno != EAGAIN && errno != EINTR)) return SERIAL_GONE;
        } else if (p.revents & (POLLERR | POLLHUP | POLLNVAL)) {
            return SERIAL_GONE;
        }
    }
}

int serial_set_baud(serial *s, int baud)
{
    struct termios t;
    if (tcgetattr(s->fd, &t) != 0) return -1;
    return apply_baud(s->fd, &t, baud);
}

#if defined(TIOCMBIS) && defined(TIOCMBIC) && defined(TIOCMGET) && defined(TIOCMSET)
/* one line on (TIOCMBIS) or off (TIOCMBIC); a pseudo-terminal has none and says so */
static int modem_bit(serial *s, int bit, int on) { return ioctl(s->fd, on ? TIOCMBIS : TIOCMBIC, &bit) == 0 ? 0 : -1; }
int serial_set_dtr(serial *s, int on) { return modem_bit(s, TIOCM_DTR, on); }
int serial_set_rts(serial *s, int on) { return modem_bit(s, TIOCM_RTS, on); }

int serial_set_dtr_rts(serial *s, int dtr, int rts)
{
    int st = 0;
    if (ioctl(s->fd, TIOCMGET, &st) != 0) return -1;
    st = dtr ? st | TIOCM_DTR : st & ~TIOCM_DTR;
    st = rts ? st | TIOCM_RTS : st & ~TIOCM_RTS;
    return ioctl(s->fd, TIOCMSET, &st) == 0 ? 0 : -1;
}
#else
/* a system without the modem-line calls: never reset, only asked */
int serial_set_dtr(serial *s, int on) { (void)s; (void)on; return -1; }
int serial_set_rts(serial *s, int on) { (void)s; (void)on; return -1; }
int serial_set_dtr_rts(serial *s, int dtr, int rts) { (void)s; (void)dtr; (void)rts; return -1; }
#endif

/* The same device by another name (/dev/serial/by-id/... is a link to /dev/ttyACM0). */
static int same_device(const char *a, const char *b)
{
    char ra[PATH_MAX], rb[PATH_MAX];
    if (!realpath(a, ra) || !realpath(b, rb)) return !strcmp(a, b);
    return !strcmp(ra, rb);
}

int serial_same_port(const char *a, const char *b) { return a[0] && b[0] && same_device(a, b); }

#if !defined(__APPLE__)
static size_t add_glob(const char *pattern, char (*out)[SERIAL_PATH], size_t n, size_t max)
{
    glob_t g;
    if (glob(pattern, 0, NULL, &g) != 0) return n;
    for (size_t i = 0; i < g.gl_pathc && n < max; i++) {
        int dup = 0;
        for (size_t k = 0; k < n; k++)
            if (same_device(out[k], g.gl_pathv[i])) dup = 1;
        if (!dup) snprintf(out[n++], SERIAL_PATH, "%s", g.gl_pathv[i]);
    }
    globfree(&g);
    return n;
}

/* A one-line sysfs file without its line end. */
static int read_attr(const char *dir, const char *name, char *out, size_t cap)
{
    char path[PATH_MAX];
    snprintf(path, sizeof path, "%s/%s", dir, name);
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    out[0] = 0;
    if (!fgets(out, (int)cap, f)) out[0] = 0;
    fclose(f);
    out[strcspn(out, "\r\n")] = 0;
    return out[0] != 0;
}

/* Is /dev/<tty> a port of a USB device that names itself "Tapes" (product or manufacturer string)? */
static int usb_named_tapes(const char *tty)
{
    char link[PATH_MAX], dir[PATH_MAX];
    snprintf(link, sizeof link, "/sys/class/tty/%s/device", tty);
    if (!realpath(link, dir)) return 0;
    for (int up = 0; up < 6; up++) {            /* the interface, then the USB device above it */
        char tmp[64];
        if (read_attr(dir, "idVendor", tmp, sizeof tmp)) {
            char prod[128] = "", mfg[128] = "";
            read_attr(dir, "product", prod, sizeof prod);
            read_attr(dir, "manufacturer", mfg, sizeof mfg);
            return strstr(prod, "Tapes") != NULL || strstr(mfg, "Tapes") != NULL;
        }
        char *sl = strrchr(dir, '/');
        if (!sl || sl == dir) break;
        *sl = 0;
    }
    return 0;
}
#endif

size_t serial_candidates(char (*out)[SERIAL_PATH], size_t max)
{
#if defined(__APPLE__)
    return serial_mac_tapes(out, max);
#else
    size_t n = 0;
    n = add_glob("/dev/serial/by-id/*Tapes*", out, n, max);
    glob_t g;
    if (glob("/dev/ttyACM*", 0, NULL, &g) == 0) {
        for (size_t i = 0; i < g.gl_pathc && n < max; i++) {
            const char *tty = strrchr(g.gl_pathv[i], '/');
            tty = tty ? tty + 1 : g.gl_pathv[i];
            int dup = 0;
            for (size_t k = 0; k < n; k++)
                if (same_device(out[k], g.gl_pathv[i])) dup = 1;
            if (!dup && usb_named_tapes(tty)) snprintf(out[n++], SERIAL_PATH, "%s", g.gl_pathv[i]);
        }
        globfree(&g);
    }
    return n;
#endif
}

const char *serial_search_text(void)
{
#if defined(__APPLE__)
    return "USB serial ports named Tapes";
#else
    return "/dev/serial/by-id/*Tapes*, USB serial ports named Tapes";
#endif
}

#include <dirent.h>

/* The serial ports under dev_dir by their names alone: none is opened, nothing is sent. Linux:
 * serial/by-id/<name> (USB devices by what they call themselves), ttyACM*, ttyUSB*; macOS: cu.*
 * (the call-out side, the one to open). Sorted. */
size_t serial_list_ports(const char *dev_dir, char (*out)[SERIAL_PATH], size_t max)
{
    size_t n = 0;
    char d[SERIAL_PATH];
    if (!dev_dir || !*dev_dir) dev_dir = "/dev";
#if !defined(__APPLE__)
    snprintf(d, sizeof d, "%s/serial/by-id", dev_dir);
    DIR *bi = opendir(d);
    if (bi) {
        struct dirent *e;
        while (n < max && (e = readdir(bi))) {
            if (e->d_name[0] == '.') continue;
            int k = snprintf(out[n], SERIAL_PATH, "%s/%s", d, e->d_name);
            if (k > 0 && k < SERIAL_PATH) n++;                  /* a name too long for a path: left out */
        }
        closedir(bi);
    }
    static const char *const pre[] = { "ttyACM", "ttyUSB" };
#else
    static const char *const pre[] = { "cu." };
#endif
    size_t first = n;
    DIR *dv = opendir(dev_dir);
    if (dv) {
        struct dirent *e;
        while (n < max && (e = readdir(dv))) {
            int ok = 0;
            for (size_t i = 0; i < sizeof pre / sizeof *pre; i++) ok |= !strncmp(e->d_name, pre[i], strlen(pre[i]));
            char p[SERIAL_PATH];
            int k = ok ? snprintf(p, sizeof p, "%s/%s", dev_dir, e->d_name) : -1;
            if (k <= 0 || k >= (int)sizeof p) continue;
            /* one a by-id name already stands for (the link points to it): once is enough */
            int dup = 0;
            for (size_t k = 0; k < first && !dup; k++) {
                char *r = realpath(out[k], NULL);
                dup = r && !strcmp(r, p);
                free(r);
            }
            if (!dup) snprintf(out[n++], SERIAL_PATH, "%s", p);
        }
        closedir(dv);
    }
    /* each group sorted by name */
    for (int g = 0; g < 2; g++) {
        size_t a = g ? first : 0, b = g ? n : first;
        for (size_t i = a + 1; i < b; i++)
            for (size_t j = i; j > a && strcmp(out[j - 1], out[j]) > 0; j--) {
                char t[SERIAL_PATH];
                memcpy(t, out[j], sizeof t);
                memcpy(out[j], out[j - 1], sizeof t);
                memcpy(out[j - 1], t, sizeof t);
            }
    }
    (void)d;
    return n;
}
#endif
