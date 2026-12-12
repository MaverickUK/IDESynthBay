# Write-back cache in the PSRAM (rev 0.4)

Branch `psram-cache`, 0.35.3-wb.3. The setting is `write_back = on` in `HDDSYNTH.INI` and is **off by default**. The code is `firmware/src/write_back.h` (pure C++, host-tested in `test/native/test_write_back.cpp`) and `firmware/src/write_back_drive.*` (the drive's side).

## Why

On rev 0.4 the card reads faster than any host can take its data (17.2 MB/s a sector at a time; see [performance.md](performance.md), item 5), so a read cache would gain little. Writes are different:

- The card writes at most 8.9 MB/s, but multiword DMA brings data into RAM at 13.5 MB/s.
- The card sometimes stalls: single WRITE DMAs of 24 sectors took 32 and 107 ms on 11 Dec, against about 3 ms usually.

The host waits for each of those writes. With write-back, a written sector goes into the PSRAM and the host is told at once that it's written. The card gets the sector a moment later, in runs of up to 32 sectors.

## The risk, and why it's off

A sector the host has been told is written may be only in the PSRAM for up to about a second. If the power goes off (the PC switched off) or the card is pulled in that time, the sector is lost, and the file system on the image may be left inconsistent.

That trade-off is the owner's to decide ([pcb-bom.md](pcb-bom.md), open question 6; [rev04-plan.md](rev04-plan.md)), so the setting stays off by default. Real drives with a write cache carry the same risk, which is why operating systems send FLUSH CACHE before power-off, and the cache honours it.

## How it works

`write_back::Disk` is a `BlockSource` in front of device 0's `ImageDisk`, on core 0. Core 1 and the bus code don't change: core 1 never touches the PSRAM.

- **Write:** the sector goes into a free slot in the PSRAM and is acknowledged at once. A sector written again while it's still cached is overwritten in its slot.
- **Read:** the cache is checked first, so the host always reads what it wrote. The cache holds only sectors not yet on the card; it is not a read cache.
- **Order:** the slots are a ring in the order the sectors were first written. An index (a hash table, open addressing) finds a sector's slot by LBA.
- **Draining:** `housekeeping()` calls `service()` once a millisecond. It writes the oldest sector, with the sectors after it in the ring whose LBAs follow on (up to 32), in one card write (`BlockSource::writeRun`; `ImageDisk` makes it one `writeAt`). It drains when:
  - the host has neither read nor written for 50 ms, or
  - the oldest cached write is 1 s old, so a host that never goes quiet still has its writes on the card within about a second. The exception is a host streaming past a full cache (below): then only a quiet host drains it.
- **A full cache:** a write that finds it full goes straight to the card, as with no cache. That's safe, because the sector isn't cached, so no older copy of it is waiting. During a long copy the cache therefore holds the copy's first 2 MB until the host goes quiet, which can be longer than a second. Two other ways were tried and were slower (12 Dec, below):
  - **wb.1** made the write wait while the oldest run went out. The host then waited for both the copy out of the PSRAM and the card's write, with no overlap.
  - **wb.2** went straight through when full, but kept draining by age during the stream. Each run drained broke into the card's sequential writing.
- **FLUSH CACHE** writes everything cached, then syncs the file. So does every write when the host has turned the drive's write cache off (SET FEATURES 82h): that makes every write carry the flush flag, which empties the cache.
- **The firmware's own restarts** (`!`, `J`, `T`, `P`, `b`, and the restart after a card is put back) flush first and print `WRITEBACK flushed N sectors in M ms`, or `WRITEBACK LOST N sectors` if the card refuses them.
- **Card errors:** a run the card refuses stays cached and is tried again every 500 ms; reads still find it. `WRITEBACK card refused lba=...` is printed when that starts, and `WRITEBACK card takes writes again` when it ends. If the cache is full and the card refuses, the new write goes straight to the card and the host sees the error.
- **A different card put in:** `media_watch` fails every write to a changed card, so cached sectors are never written onto another card. They are lost at the next restart.

## Sizes

- 4,096 slots: 2 MB of the PSRAM's 8 MB, uncached (`XIP_NOCACHE_NOALLOC`, so the flash's code isn't evicted from the XIP cache).
- About 64 KB of heap, taken at boot only when the cache is on: the slots' LBAs and times (32 KB), the index (16 KB) and a 16 KB buffer for a run on its way to the card. With an image served, the heap has about 270 KB free; the cache isn't started if less than 80 KB is.
- While the cache is on, the PSRAM pattern test (`Q`) refuses to run, since it would overwrite the cached sectors.

## Where it applies

- PCB rev 0.4 with its PSRAM found (`s`: `psram=8192K`).
- Device 0's image, or `HDDBENCH.IMG` (`J`). It does not apply to the test disk, the welcome disk, a CD-ROM's disc or device 1.

`S` prints `CONFIG write_back: on, ...`, or why not (`no PSRAM`, `no RAM`, `not an image`). `s` shows `write_back=`, and while it's on:

| Field | Meaning |
|---|---|
| `wb_dirty` | Sectors waiting for the card now |
| `wb_max` | The most that have waited at once |
| `wb_oldest_ms` | How long the oldest has waited |
| `wb_cached` | Writes taken into the cache |
| `wb_rewrites` | Writes to a sector that was still cached |
| `wb_hits` | Reads answered from the cache |
| `wb_written` | Sectors written to the card |
| `wb_runs` | The card writes they took |
| `wb_through` | Writes sent straight to the card because the cache was full |
| `wb_errors` | Runs the card refused |

## Measured (12 Dec 2026, rev 0.4, `HDDBENCH.IMG`, multiword DMA through the JMicron on the Mac)

The 48 MB and 2 MB writes are unique data, each written in 1 MB writes and read back and checked; all read back right, with no card errors.

| Test | Cache off | wb.1 | wb.2 | wb.3 |
|---|---|---|---|---|
| 48 MB sustained write | 7.90-8.06 MB/s | 4.37 | 6.31-6.40 | **8.01-8.09** |
| 2 MB burst write (fits the cache) | 7.74 | 13.84 | 13.86 | **13.62** |
| `-m speed` sequential write (it rewrites the same 256 sectors) | 5.99-7.19 | 13.21-13.34 | 12.94 | 13.20 |
| `-m speed` sequential read | 11.11-11.22 | 11.17-11.18 | 11.11 | 11.20 |

The first burst after each replug ran at about 0.75 MB/s whether the cache was on or off: a rig artefact, left out of the table.

So bursts of up to 2 MB are written at the bus's speed (13.5 MB/s by DMA into RAM), and long copies run as fast as without the cache. The `-m speed` write figure flatters the cache: it rewrites a small area, which the cache absorbs.

## Tested so far

- Native tests: read-your-writes, rewrites, draining on quiet and on age, no age drain while streaming past a full cache, a full cache written through, runs merged and cut at the ring's wrap, refused runs kept and retried, refusal with a full cache, writes past the end, `ImageDisk::writeRun` as one file write, and a randomised run (20 seeds, 20,000 steps each) against a map.
- All three builds. Core 1's code hasn't moved. Core 0's RAM block is 360 bytes longer at its end in wb.3 (the cache's read, write and lookup, and the PSRAM copy), so `.bss` starts 352 bytes later. Benchmarked on the test disk (reads as before) and recorded on 12 Dec.

## Still to do

1. On the board: a card soak with the cache on. (The new layout cost nothing on the test disk, reads 6.45-6.46 MB/s as before, and is recorded: [speed-log.md](speed-log.md).)
2. A decision on power loss before the default could change.
3. Possibly later: drain in smaller steps when the host is busy (a 32-sector run takes the card about 2 ms, during which core 0 serves no fetches); a time limit on the first 2 MB of a long copy; the cache for device 1.
