/* macOS: the serial ports of USB devices that name themselves "Tapes", from the system's registry of
 * devices (IOKit). A file of its own: the system's headers need more than the plain POSIX names that
 * serial.c asks for. Nothing is opened. */
#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE
#endif

#include "serial_mac.h"

#include <string.h>

#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/serial/IOSerialKeys.h>

/* Is the text of this property, of the port or of the nearest device above it that has one, a name with
 * "Tapes" in it? */
static int named_tapes(io_object_t port, CFStringRef key)
{
    CFTypeRef v = IORegistryEntrySearchCFProperty(port, kIOServicePlane, key, kCFAllocatorDefault,
                                                  kIORegistryIterateRecursively | kIORegistryIterateParents);
    if (!v) return 0;
    char s[256];
    int yes = CFGetTypeID(v) == CFStringGetTypeID() &&
              CFStringGetCString((CFStringRef)v, s, (CFIndex)sizeof s, kCFStringEncodingUTF8) && strstr(s, "Tapes") != NULL;
    CFRelease(v);
    return yes;
}

size_t serial_mac_tapes(char (*out)[SERIAL_PATH], size_t max)
{
    size_t n = 0;
    CFMutableDictionaryRef want = IOServiceMatching(kIOSerialBSDServiceValue);
    io_iterator_t it = 0;
    /* 0: the default port (its name changed in macOS 12); want is released by the call */
    if (!want || IOServiceGetMatchingServices(0, want, &it) != KERN_SUCCESS) return 0;
    io_object_t port;
    while ((port = IOIteratorNext(it)) != 0) {
        /* the product, then the maker, each under the name older and newer systems give it */
        if (n < max && (named_tapes(port, CFSTR("USB Product Name")) || named_tapes(port, CFSTR("kUSBProductString")) ||
                        named_tapes(port, CFSTR("USB Vendor Name")) || named_tapes(port, CFSTR("kUSBVendorString")))) {
            /* /dev/cu.*, the call-out side: opening tty.* would wait for a carrier */
            CFTypeRef path = IORegistryEntryCreateCFProperty(port, CFSTR(kIOCalloutDeviceKey), kCFAllocatorDefault, 0);
            if (path) {
                if (CFGetTypeID(path) == CFStringGetTypeID() &&
                    CFStringGetCString((CFStringRef)path, out[n], SERIAL_PATH, kCFStringEncodingUTF8) && out[n][0])
                    n++;
                CFRelease(path);
            }
        }
        IOObjectRelease(port);
    }
    IOObjectRelease(it);
    return n;
}
