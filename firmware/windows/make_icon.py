#!/usr/bin/env python3
"""Draws the control program's icon, synthbay.ico, after the project's logo
(media/IDESynthBay.png): the hard disk with a disc coming out from behind it.
Windows 95's 16 colours, 32 and 16 pixels wide. Run by build.sh."""
from __future__ import annotations

import os
import struct

BLACK, SILVER, GREY, WHITE, CLEAR = 0, 7, 8, 15, -1
PALETTE = [(0, 0, 0), (128, 0, 0), (0, 128, 0), (128, 128, 0), (0, 0, 128), (128, 0, 128), (0, 128, 128),
           (192, 192, 192), (128, 128, 128), (255, 0, 0), (0, 255, 0), (255, 255, 0), (0, 0, 255), (255, 0, 255),
           (0, 255, 255), (255, 255, 255)]
IDE = ["11.1111..1111",
       "11.11.11.11..",
       "11.11.11.1111",
       "11.11.11.11..",
       "11.11.11.11..",
       "11.1111..1111"]


def disc(p, cx, cy, r, hole, ring, x0, x1):
    """A disc's rings, in columns x0 to x1."""
    for y in range(len(p)):
        for x in range(max(x0, 0), min(x1, len(p))):
            dx, dy = x - cx, y - cy
            d = (dx * dx + dy * dy) ** 0.5
            if d < r:
                shine = dx * dy < 0 and abs(abs(dx) - abs(dy)) < r * 0.45  # the logo's lighter band
                p[y][x] = BLACK if d > r - 1.15 else WHITE if d < hole else BLACK if d < hole + ring else \
                    WHITE if shine else SILVER


def draw(n: int) -> list[list[int]]:
    p = [[CLEAR] * n for _ in range(n)]
    w, top, h = (23, 1, 30) if n == 32 else (11, 0, 16)  # the hard disk
    if n == 32:
        disc(p, 23.5, 11.5, 8.4, 1.6, 1.1, w, n)
    else:
        disc(p, 11, 5, 4.7, 0, 1.1, w, n)
    for y in range(top, top + h):
        for x in range(w):
            edge = y in (top, top + h - 1) or x in (0, w - 1)
            corner = y in (top, top + h - 1) and x in (0, w - 1)
            p[y][x] = CLEAR if corner else BLACK if edge else WHITE
    if n == 32:
        disc(p, 11, 11.5, 9, 2.1, 1.2, 1, w - 1)
        for y, row in enumerate(IDE):
            for x, c in enumerate(row):
                if c == "1":
                    p[23 + y][5 + x] = BLACK
    else:
        disc(p, 5, 5, 3.7, 0, 1.1, 1, w - 1)
        for x in range(2, 9):  # IDE is only a line at 16 pixels
            for y in (11, 12):
                p[y][x] = BLACK
    return p


def image(n: int) -> bytes:
    p = draw(n)
    out = struct.pack("<IiiHHIIiiII", 40, n, 2 * n, 1, 4, 0, 0, 0, 0, 16, 0)
    out += b"".join(bytes([b, g, r, 0]) for r, g, b in PALETTE)
    for row in reversed(p):
        out += bytes(max(row[x], 0) << 4 | max(row[x + 1], 0) for x in range(0, n, 2))
    for row in reversed(p):  # 1: see-through
        bits = int("".join("1" if v == CLEAR else "0" for v in row).ljust(32, "0"), 2)
        out += struct.pack(">I", bits)
    return out


images = [(n, image(n)) for n in (32, 16)]
where = 6 + 16 * len(images)
ico = struct.pack("<HHH", 0, 1, len(images))
for size, data in images:
    ico += struct.pack("<BBBBHHII", size, size, 16, 0, 1, 4, len(data), where)
    where += len(data)
with open(os.path.join(os.path.dirname(os.path.abspath(__file__)), "synthbay.ico"), "wb") as f:
    f.write(ico + b"".join(d for _, d in images))
