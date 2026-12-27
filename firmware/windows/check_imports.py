#!/usr/bin/env python3
"""Lists what a Windows program imports and, given a folder of DLLs from a
Windows 95 disk, fails if any of it isn't in them.

Usage: check_imports.py PROGRAM.EXE [folder]
"""
from __future__ import annotations

import os
import struct
import sys


class Image:
    def __init__(self, path: str):
        with open(path, "rb") as f:
            self.d = f.read()
        pe = struct.unpack_from("<I", self.d, 0x3C)[0]
        assert self.d[pe:pe + 4] == b"PE\0\0", path
        sections, opt = struct.unpack_from("<H", self.d, pe + 6)[0], struct.unpack_from("<H", self.d, pe + 20)[0]
        self.subsystem = struct.unpack_from("<HH", self.d, pe + 24 + 48)
        self.dirs = [struct.unpack_from("<II", self.d, pe + 24 + 96 + 8 * i) for i in range(2)]
        self.sections = [struct.unpack_from("<IIII", self.d, pe + 24 + opt + 40 * i + 8) for i in range(sections)]

    def at(self, rva: int) -> int:
        for size, va, raw, where in self.sections:
            if va <= rva < va + max(size, raw):
                return where + rva - va
        raise ValueError(hex(rva))

    def u32(self, rva: int) -> int:
        return struct.unpack_from("<I", self.d, self.at(rva))[0]

    def text(self, rva: int) -> str:
        i = self.at(rva)
        return self.d[i:self.d.index(b"\0", i)].decode("latin1")

    def imports(self):
        i = self.dirs[1][0]
        while i and self.u32(i + 12):
            dll, names = self.text(self.u32(i + 12)), self.u32(i) or self.u32(i + 16)
            while self.u32(names):
                yield dll, self.text(self.u32(names) + 2)
                names += 4
            i += 20

    def exports(self) -> set[str]:
        e = self.dirs[0][0]
        return {self.text(self.u32(self.u32(e + 32) + 4 * n)) for n in range(self.u32(e + 24))}


def main() -> int:
    program = Image(sys.argv[1])
    wanted = list(program.imports())
    print(f"{sys.argv[1]}: {len(program.d)} bytes, Windows {program.subsystem[0]}.{program.subsystem[1]},",
          ", ".join(f"{d}:{n}" for d, n in wanted))
    if len(sys.argv) < 3:
        return 0
    have = {f.upper(): os.path.join(sys.argv[2], f) for f in os.listdir(sys.argv[2])}
    missing = [f"{d}:{n}" for d, n in wanted if d.upper() not in have or n not in Image(have[d.upper()]).exports()]
    print("  not in Windows 95: " + ", ".join(missing) if missing else "  all in Windows 95's DLLs")
    return 1 if missing else 0


if __name__ == "__main__":
    sys.exit(main())
