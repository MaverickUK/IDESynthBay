#!/bin/sh
# Builds the Windows 95 programs into windows/bin, which is committed, so the
# firmware builds without a Windows compiler. Needs mingw-w64
# (brew install mingw-w64). With a folder of DLLs from a Windows 95 disk as the
# argument, checks that every function they use is in them.
set -e
cd "$(dirname "$0")"
python3 make_icon.py
mkdir -p ../.pio/windows
i686-w64-mingw32-windres synthbay.rc -O coff -o ../.pio/windows/synthbay.o
for p in isbprobe synthbay; do
    resources=; [ $p = synthbay ] && resources=../.pio/windows/synthbay.o
    out="bin/$(echo $p | tr a-z A-Z).EXE"
    i686-w64-mingw32-gcc -std=c99 -Os -Wall -Wextra -march=pentium -mno-sse -ffreestanding -fno-stack-protector \
        -fno-asynchronous-unwind-tables -nostdlib -s $p.c aspi.c $resources -o "$out" \
        -Wl,--subsystem,windows:4.0 -Wl,--major-os-version,4 -Wl,--minor-os-version,0 \
        -Wl,--disable-dynamicbase -Wl,--disable-nxcompat -Wl,--no-insert-timestamp -Wl,-e,_start@0 \
        -lkernel32 -luser32 -lshell32 -lgdi32 -lcomctl32 -ladvapi32 -lgcc
    python3 check_imports.py "$out" ${1:+"$1"}
done
