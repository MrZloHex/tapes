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

/* The ports that identify themselves as the dock, most likely first. A port
 * that does not is never opened here (an Arduino or a printer must not get
 * a PING, nor have its DTR raised, which can reset it):
 *   Linux   /dev/serial/by-id/ *Tapes*, and the /dev/ttyACM* whose USB device
 *           (sysfs idVendor/idProduct/product/manufacturer) is named "Tapes"
 *   macOS   none by itself (the name /dev/cu.usbmodem* says nothing about what
 *           it is): only a port the user names
 *   Windows the COM ports of USB devices VID_1209&PID_0001 (registry, Enum\USB)
 * Returns how many were stored (at most max). */
size_t serial_candidates(char (*out)[SERIAL_PATH], size_t max);

/* Every serial port the system lists, by name only: none is opened (Preferences' list to choose
 * the dock's port from). dev_dir: where the device nodes are ("/dev" when NULL; Windows: the
 * registry, dev_dir unused). Returns how many were stored (at most max). */
size_t serial_list_ports(const char *dev_dir, char (*out)[SERIAL_PATH], size_t max);

/* The text for "searched": what serial_candidates looks at on this system. */
const char *serial_search_text(void);

#endif
