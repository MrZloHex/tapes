#!/usr/bin/env python3
"""Draws the Tapes icon and writes assets/icon/ (PNG sizes, tapes.ico, tapes.icns).

The icon is the cassette mark from the header (src/ui/ui.c, ui_tape_mark: a
22 x 14 frame two pixels thick with two 2 x 2 reels) in the TRUSS colours:
amber #FFAF00 on #222222, inside the window's amber border. It is pixel art on
an integer grid, so every size is drawn on its own rather than scaled.

Only the Python standard library is used. The outputs are committed, so a build
never needs this script; run it again only when the design changes:

    python3 tools/make_icons.py
"""
import os
import struct
import sys
import zlib

AMBER = (0xFF, 0xAF, 0x00, 0xFF)
GROUND = (0x22, 0x22, 0x22, 0xFF)
FRAME = (0x4E, 0x4E, 0x4E, 0xFF)

PNG_SIZES = [16, 24, 32, 48, 64, 128, 256, 512, 1024]
ICO_SIZES = [16, 24, 32, 48, 64, 128, 256]
# ICNS types that hold PNG data, with their pixel sizes
ICNS_TYPES = [(b"icp4", 16), (b"icp5", 32), (b"icp6", 64), (b"ic07", 128), (b"ic08", 256),
              (b"ic09", 512), (b"ic10", 1024), (b"ic11", 32), (b"ic12", 64), (b"ic13", 256),
              (b"ic14", 512)]


def draw(n):
    """RGBA rows of the n x n icon."""
    px = [[GROUND] * n for _ in range(n)]

    def rect(x, y, w, h, c):
        for j in range(max(0, y), min(n, y + h)):
            row = px[j]
            for i in range(max(0, x), min(n, x + w)):
                row[i] = c

    def frame(x, y, w, h, t, c):
        rect(x, y, w, t, c)
        rect(x, y + h - t, w, t, c)
        rect(x, y, t, h, c)
        rect(x + w - t, y, t, h, c)

    # the window's border: two pixels from 32 px up, one below
    b = 1 if n < 32 else max(2, n // 64)
    frame(0, 0, n, n, b, AMBER)

    if n < 24:
        # too small for the 22 x 14 grid: the same idea, one pixel thick
        w, h = n - 6, (n - 6) * 2 // 3
        x, y = 3, (n - h) // 2
        frame(x, y, w, h, 1, AMBER)
        d = 2
        rect(x + w // 4 - 1 + 1, y + (h - d) // 2, d, d, AMBER)
        rect(x + w - w // 4 - 1 - 1, y + (h - d) // 2, d, d, AMBER)
        return px

    # the mark on its own grid: unit u pixels per mark pixel, about 70 % wide
    u = max(1, int(n * 0.70) // 22)
    w, h = 22 * u, 14 * u
    x, y = (n - w) // 2, (n - h) // 2
    frame(x, y, w, h, 2 * u, AMBER)
    rect(x + 6 * u, y + 6 * u, 2 * u, 2 * u, AMBER)
    rect(x + 14 * u, y + 6 * u, 2 * u, 2 * u, AMBER)
    # a quiet tape window between the reels, as on the cassette drawings
    if u >= 4:
        rect(x + 9 * u, y + 6 * u + u // 2, 4 * u, u, FRAME)
    return px


def png(px):
    n = len(px)
    raw = b"".join(b"\x00" + b"".join(bytes(c) for c in row) for row in px)

    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data) & 0xFFFFFFFF)

    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", n, n, 8, 6, 0, 0, 0)) +
            chunk(b"IDAT", zlib.compress(raw, 9)) + chunk(b"IEND", b""))


def ico(images):
    """images: [(size, png bytes)]; PNG entries (Windows Vista and later)."""
    head = struct.pack("<HHH", 0, 1, len(images))
    offset = 6 + 16 * len(images)
    dirs, data = b"", b""
    for size, blob in images:
        s = 0 if size >= 256 else size
        dirs += struct.pack("<BBBBHHII", s, s, 0, 0, 1, 32, len(blob), offset + len(data))
        data += blob
    return head + dirs + data


def icns(entries):
    body = b"".join(kind + struct.pack(">I", 8 + len(blob)) + blob for kind, blob in entries)
    return b"icns" + struct.pack(">I", 8 + len(body)) + body


def main():
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    out = os.path.join(root, "assets", "icon")
    os.makedirs(out, exist_ok=True)
    pngs = {n: png(draw(n)) for n in sorted(set(PNG_SIZES + ICO_SIZES + [s for _, s in ICNS_TYPES]))}
    for n in PNG_SIZES:
        with open(os.path.join(out, "tapes-%d.png" % n), "wb") as f:
            f.write(pngs[n])
    with open(os.path.join(out, "tapes.ico"), "wb") as f:
        f.write(ico([(n, pngs[n]) for n in ICO_SIZES]))
    with open(os.path.join(out, "tapes.icns"), "wb") as f:
        f.write(icns([(kind, pngs[n]) for kind, n in ICNS_TYPES]))
    print("wrote %d PNGs, tapes.ico and tapes.icns to %s" % (len(PNG_SIZES), out))
    return 0


if __name__ == "__main__":
    sys.exit(main())
