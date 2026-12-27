#!/usr/bin/env python3
"""Draws the control program's icon, isbtray.ico: a CD half out of a drive's
bay, in Windows 95's 16 colours, 16 and 32 pixels wide. Run by build.sh."""
from __future__ import annotations

import os
import struct

BLACK, TEAL, GREY, SILVER, GREEN, WHITE, CLEAR = 0, 6, 8, 7, 10, 15, -1
PALETTE = [(0, 0, 0), (128, 0, 0), (0, 128, 0), (128, 128, 0), (0, 0, 128), (128, 0, 128), (0, 128, 128),
           (192, 192, 192), (128, 128, 128), (255, 0, 0), (0, 255, 0), (255, 255, 0), (0, 0, 255), (255, 0, 255),
           (0, 255, 255), (255, 255, 255)]


def draw(n: int) -> list[list[int]]:
    p = [[CLEAR] * n for _ in range(n)]
    c, r, top = (n - 1) / 2, n * 0.44, n * 9 // 16
    for y in range(top):  # the disc, its lower half in the bay
        for x in range(n):
            dx, dy = x - c, y - (r + 0.5)
            d = (dx * dx + dy * dy) ** 0.5
            if d <= r:
                p[y][x] = BLACK if d > r - 1 else CLEAR if d < n * 0.07 else GREY if d < n * 0.07 + 1 else \
                    WHITE if dx * dy > 0 and abs(dx) < 1.8 * abs(dy) and abs(dy) < 1.8 * abs(dx) else \
                    14 if dx * dy < 0 and abs(abs(dx) - abs(dy)) < n * 0.08 else SILVER
    for y in range(top, n):  # the drive's front
        for x in range(n):
            edge = y in (top, n - 1) or x in (0, n - 1)
            p[y][x] = BLACK if edge else WHITE if y == top + 1 or x == 1 else GREY if y == n - 2 or x == n - 2 else SILVER
    u = n // 16
    for x in range(3 * u, n - 3 * u):  # its slot
        for y in range(top + 2 * u, top + 3 * u):
            p[y][x] = BLACK
    for y in range(top + 4 * u, top + 5 * u):  # its light
        for x in range(n - 5 * u, n - 3 * u):
            p[y][x] = GREEN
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
with open(os.path.join(os.path.dirname(os.path.abspath(__file__)), "isbtray.ico"), "wb") as f:
    f.write(ico + b"".join(d for _, d in images))
