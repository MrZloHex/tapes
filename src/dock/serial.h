/* A serial port, the same few calls on Linux, macOS (termios) and Windows
 * (Win32): open at 115200 8N1 raw, write, read a line with a timeout, and the
 * list of ports a Tapes dock may be on. No SDL: it runs on the dock thread. */
#ifndef DOCK_SERIAL_H
#define DOCK_SERIAL_H

#include <stddef.h>

typedef struct serial serial;

#define SERIAL_PATH 256

/* Opens path (a /dev node, or COMn on Windows). NULL on failure, with a
 * message in err. Input that was waiting is thrown away. */
serial *serial_open(const char *path, char *err, size_t errcap);
void serial_close(serial *s);

/* Writes all n bytes within timeout_ms. 0 on success, -1 on failure (the port
 * is gone or stuck). */
int serial_write(serial *s, const char *data, size_t n, int timeout_ms);

/* Reads one line (ended by \n, \r\n or \r; empty lines are skipped) into
 * out, without its ending. Returns its length (>= 0), SERIAL_TIMEOUT when no
 * whole line came in time, SERIAL_GONE when the port failed or was unplugged. */
#define SERIAL_TIMEOUT (-2)
#define SERIAL_GONE (-1)
int serial_read_line(serial *s, char *out, size_t cap, int timeout_ms);

/* Throws away what has been received and not read. */
void serial_flush_input(serial *s);

/* The ports a dock may be on, most likely first:
 *   Linux   /dev/serial/by-id/ *Tapes*, then /dev/ttyACM*
 *   macOS   /dev/cu.usbmodem*
 *   Windows the COM ports of the registry (HARDWARE\DEVICEMAP\SERIALCOMM)
 * Returns how many were stored (at most max). `named` (may be NULL) is set to
 * how many of the first ones are known to be the dock by their name (no need
 * to be careful probing them). */
size_t serial_candidates(char (*out)[SERIAL_PATH], size_t max, size_t *named);

/* The text for "searched": what serial_candidates looks at on this system. */
const char *serial_search_text(void);

#endif
