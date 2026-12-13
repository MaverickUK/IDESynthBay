#!/usr/bin/env python3
# Write-back comparison (docs/write-back.md, "Measurements"): on the Mac,
# with HDDBENCH.IMG served (console J) and the adapter's raw disk owned by
# you. It writes only inside the scratch image (its first 64 MB). Usage:
#   HDDPRO_DISK=disk4 [WB_PACES=3,6] python3 scripts/write_back_bench.py LABEL
# Prints the bursts' speed, each paced write's time, the long copy's speed,
# and checks everything reads back.
import os, sys, time, hashlib, statistics
dev = '/dev/r' + os.environ.get('HDDPRO_DISK', 'disk4')
tag = sys.argv[1]
def pattern(off, n, seed):
    out = bytearray()
    for s in range(off // 512, (off + n) // 512):
        out += hashlib.sha256(f'{seed}:{s}'.encode()).digest() * 16
    return bytes(out)
fd = os.open(dev, os.O_RDWR)
def check(start, blocks, label):
    bad = sum(os.pread(fd, len(b), start + i * len(b)) != b for i, b in enumerate(blocks))
    print(f'  {label}: read back {"ok" if not bad else f"{bad} blocks WRONG"}')
# 0. a throwaway write: the first write after a replug is slow on this rig
os.pwrite(fd, pattern(4 << 20, 1 << 20, tag + 'w'), 4 << 20); time.sleep(1)
# 1. bursts of 192 KB, 0.5 s apart (the cache drains between)
start, rates, blocks = 6 << 20, [], []
for k in range(10):
    b = pattern(start + k * (192 << 10), 192 << 10, tag + 'b'); blocks.append(b)
    t = time.perf_counter(); os.pwrite(fd, b, start + k * (192 << 10)); dt = time.perf_counter() - t
    rates.append(len(b) / dt / 1e6); time.sleep(0.5)
print(f'{tag} burst 192 KB: median {statistics.median(rates):.2f} MB/s, min {min(rates):.2f}, max {max(rates):.2f}')
check(start, blocks, 'bursts')
# 2. paced: 64 KB writes for 24 MB at each pace in WB_PACES (MB/s; default
# 3, about the Evesham's PIO pace), each write timed
for pace in [float(x) for x in os.environ.get('WB_PACES', '3').split(',')]:
    start, chunk, n, period = 10 << 20, 64 << 10, 384, (64 << 10) / (pace * 1e6)
    blocks = [pattern(start + i * chunk, chunk, tag + f'p{pace}') for i in range(n)]
    lat, t0 = [], time.perf_counter()
    for i, b in enumerate(blocks):
        while time.perf_counter() < t0 + i * period: pass
        t = time.perf_counter(); os.pwrite(fd, b, start + i * chunk); lat.append((time.perf_counter() - t) * 1000)
    lat.sort()
    print(f'{tag} paced {pace:g} MB/s, 64 KB writes: median {lat[n//2]:.1f} ms, 99th {lat[int(n*.99)]:.1f}, worst {lat[-1]:.1f}; '
          f'{sum(x > 10 for x in lat)} over 10 ms, {sum(x > 20 for x in lat)} over 20 ms')
    time.sleep(1); check(start, blocks, 'paced')
# 3. a long copy: 48 MB in 1 MB writes
start, chunk, size = 36 << 20, 1 << 20, 28 << 20  # within the 67 MB image, past the others
blocks = [pattern(start + i * chunk, chunk, tag + 's') for i in range(size // chunk)]
t = time.perf_counter()
for i, b in enumerate(blocks): os.pwrite(fd, b, start + i * chunk)
dt = time.perf_counter() - t
print(f'{tag} long copy 28 MB: {size / dt / 1e6:.2f} MB/s')
time.sleep(1.5); check(start, blocks, 'long copy')
os.close(fd)
