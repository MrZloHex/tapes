#include "serial.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LINE_MAX_BYTES 512

struct serial;

#if defined(_WIN32)
/* ---------------------------------------------------------------- Windows */
#include <windows.h>

struct serial {
    HANDLE h;
    char buf[LINE_MAX_BYTES * 2];
    size_t len;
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

size_t serial_candidates(char (*out)[SERIAL_PATH], size_t max, size_t *named)
{
    size_t n = 0;
    if (named) *named = 0;
    HKEY k;
    if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, "HARDWARE\\DEVICEMAP\\SERIALCOMM", 0, KEY_READ, &k) != ERROR_SUCCESS) return 0;
    for (DWORD i = 0; n < max; i++) {
        char name[128], data[64];
        DWORD nl = sizeof name, dl = sizeof data - 1, type = 0;
        if (RegEnumValueA(k, i, name, &nl, NULL, &type, (BYTE *)data, &dl) != ERROR_SUCCESS) break;
        if (type != REG_SZ) continue;
        data[dl < sizeof data ? dl : sizeof data - 1] = 0;
        if (!strncmp(name, "\\Device\\Serial", 14)) continue;      /* a real UART, not USB */
        snprintf(out[n++], SERIAL_PATH, "%s", data);
    }
    RegCloseKey(k);
    return n;
}

const char *serial_search_text(void) { return "the COM ports"; }

#else
/* ---------------------------------------------------------- Linux, macOS */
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
    t.c_cflag |= CS8;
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

/* The same device by another name (/dev/serial/by-id/... is a link to /dev/ttyACM0). */
static int same_device(const char *a, const char *b)
{
    char ra[PATH_MAX], rb[PATH_MAX];
    if (!realpath(a, ra) || !realpath(b, rb)) return !strcmp(a, b);
    return !strcmp(ra, rb);
}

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

size_t serial_candidates(char (*out)[SERIAL_PATH], size_t max, size_t *named)
{
    size_t n = 0;
#if defined(__APPLE__)
    n = add_glob("/dev/cu.usbmodem*", out, n, max);
    if (named) *named = 0;
#else
    n = add_glob("/dev/serial/by-id/*Tapes*", out, n, max);
    if (named) *named = n;
    n = add_glob("/dev/ttyACM*", out, n, max);
#endif
    return n;
}

const char *serial_search_text(void)
{
#if defined(__APPLE__)
    return "/dev/cu.usbmodem*";
#else
    return "/dev/serial/by-id/*Tapes*, /dev/ttyACM*";
#endif
}
#endif
