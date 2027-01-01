/* macOS only: serial_candidates' search (serial.h). */
#ifndef DOCK_SERIAL_MAC_H
#define DOCK_SERIAL_MAC_H

#include "serial.h"

/* The /dev/cu.* ports of USB devices whose product or maker is named "Tapes"; none is opened. Returns
 * how many were stored (at most max). */
size_t serial_mac_tapes(char (*out)[SERIAL_PATH], size_t max);

#endif
