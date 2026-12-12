# Write-back cache: design and findings

Branch `ram-cache` (0.35.3-wb.5, from `psram-cache`). Measured on 12 Dec 2026 on the first rev 0.4 board. The setting is `write_back = on` in `HDDSYNTH.INI`, **off by default**. The code is `firmware/src/write_back.h` (pure C++, host-tested in `test/native/test_write_back.cpp`) and `firmware/src/write_back_drive.*` (the drive's side).

## Summary

- **Is the PSRAM worth fitting for a write cache? Not on today's evidence.** A cache in the RP2350's own RAM (208 KB) measured the same as the 2 MB one in the PSRAM on every test (table below).
- **What a cache gains.**
  - **Bursts** up to the cache's size are written at the bus's speed: 13.1-13.5 MB/s by DMA through the USB adapter, against 8.6 without.
  - **Writes at a retro PC's steady pace** (3 MB/s) take 4.9 ms each at the median instead of 7.5, and the worst waits are shorter (42-47 ms against 72.5).
- **What a cache doesn't gain.**
  - **Long copies** run at the card's speed, about 8 MB/s, cache or not. No cache can beat the card over a copy bigger than itself.
  - **Retro PCs' throughput:** the Evesham writes 2.0-3.6 MB/s, below the card's 8, so the card was never what limited it.
- **What would make the PSRAM pay: card writes that don't block.** The card's occasional stalls (30-110 ms) still reach the host with any cache. The SDIO driver waits for each write to finish on core 0, so a stall in the middle of a drain holds up the host's next write however much room the cache has. With writes that don't block, the cache could keep taking the host's writes during a stall:
  - at 3 MB/s, a 100 ms stall is 300 KB, more than the RAM cache's 208 KB;
  - at 13.5 MB/s (DMA through the adapter) it's 1.35 MB.

  Then size starts to matter, and 2 MB would cover what 208 KB can't. That's a driver change not yet tried.
- **Suggested for the next board:** keep the PSRAM's footprint, but leave the part off unless something needs it (writes that don't block, or the HDD Synth's samples when its code merges in). The firmware already copes with no chip (`psram=none`).

## Why a write cache

On rev 0.4 the card reads faster than any host can take its data: 17.2 MB/s a sector at a time ([performance.md](performance.md), item 5). So a read cache would gain little. Writes are different:

- **Speed:** the card writes at most about 8.9 MB/s, but multiword DMA brings data into RAM at 13.5 MB/s.
- **Stalls:** the card sometimes pauses. Single WRITE DMAs of 24 sectors took 32 and 107 ms on 11 Dec, against about 3 ms usually.

With write-back, a written sector goes into the cache and the host is told at once that it's written. The card gets it a moment later, in runs of up to 32 sectors.

## The risk, and why it's off

A sector the host has been told is written may exist only in the cache for a while. If the power goes off or the card is pulled in that time, the sector is lost, and the file system on the image may be left inconsistent. Usually that's well under a second. During a long copy it can be longer (see *A full cache* below).

That trade-off is the owner's to decide ([pcb-bom.md](pcb-bom.md), open question 6; [rev04-plan.md](rev04-plan.md)), so the setting stays off by default. Real drives with a write cache carry the same risk, which is why operating systems send FLUSH CACHE before power-off. The cache honours it. A smaller cache in RAM puts less at risk than 2 MB in the PSRAM.

## How it works

`write_back::Disk` is a `BlockSource` in front of device 0's `ImageDisk`, on core 0. Core 1 and the bus code don't change, and core 1 never touches the PSRAM.

- **Write:** the sector goes into a free slot and is acknowledged at once. A sector written again while it's still cached is overwritten in its slot.
- **Read:** the cache is checked first, so the host always reads what it wrote. The cache holds only sectors not yet on the card; it is not a read cache.
- **Order:** the slots are a ring in the order the sectors were first written. An index (a hash table, open addressing) finds a sector's slot by its LBA.
- **Draining:** `housekeeping()` calls `service()` once a millisecond. It writes the oldest sector together with the sectors after it in the ring whose LBAs follow on (up to 32), as one card write (`BlockSource::writeRun`, which `ImageDisk` makes one `writeAt`). It drains when:
  - the host has neither read nor written for 3 ms, which is a gap between its commands; or
  - the oldest cached write is 1 s old, so a host that never pauses still has its writes on the card within about a second. The exception is a host streaming past a full cache (below): then only a pause drains it.
- **A full cache:** a write that finds it full goes straight to the card, as with no cache. That's safe because the sector isn't cached, so no older copy of it is waiting. During a long copy the cache therefore holds the first part of the copy until the host pauses, which can be longer than a second.
- **FLUSH CACHE** writes everything cached, then syncs the file. So does every write when the host has turned the drive's write cache off (SET FEATURES 82h), because that makes every write carry the flush flag.
- **The firmware's own restarts** (`!`, `J`, `T`, `P`, `b`, and the restart after a card is put back) flush first. Console `G` flushes too, since it writes the bench image directly. Each prints `WRITEBACK flushed N sectors in M ms`, or `WRITEBACK LOST N sectors` if the card refuses them.
- **Card errors:** a run the card refuses stays cached and is tried again every 500 ms, and reads still find it. `WRITEBACK card refused lba=...` is printed when that starts, and `WRITEBACK card takes writes again` when it ends. If the cache is full and the card refuses, the new write goes straight to the card and the host sees the error.
- **A different card put in:** `media_watch` fails every write to a changed card, so cached sectors are never written onto another card. They are lost at the next restart.

### How the design got there (wb.1 to wb.5)

Each step was found by measuring the one before:

| Version | Change | Why |
|---|---|---|
| wb.1 | A full cache made the write wait while the oldest run went out | The first design. Long copies fell to 4.37 MB/s, from 8 without the cache: the host waited for both the copy out of the cache and the card's write, with no overlap |
| wb.2 | A full cache sends the write straight to the card | The card writes one sector while the host sends the next (write-behind), as with no cache. Long copies 6.3-6.4 MB/s |
| wb.3 | No drain by age while the host streams past a full cache | Each run drained by age broke into the card's sequential writing. Long copies 8.0-8.1 MB/s, the same as without the cache |
| wb.4 | The cache in RAM by default; `write_back_psram = on` for the PSRAM | To see whether the PSRAM's size is worth its cost |
| wb.5 | Drain after 3 ms with no reads or writes, not 50 | A host writing at a steady pace (64 KB every 22 ms) never left 50 ms, so the cache filled once and then every write went to the card. Median paced write 7.5 to 4.9 ms |

## Sizes and settings

- **In RAM (`write_back = on`, any board):** as many sectors as the heap can spare, up to 512 (256 KB), keeping 32 KB of heap free. It's taken after device 1 is chosen, so a folder's list gets its RAM first. With an image served and no folder that's 416 sectors (208 KB), leaving about 39 KB of heap. Below 64 sectors it doesn't start (`no RAM`).
- **In the PSRAM (`write_back_psram = on` as well, rev 0.4):** 4,096 sectors, 2 MB of the 8, uncached (`XIP_NOCACHE_NOALLOC`, so the flash's code isn't evicted from the XIP cache), plus 64 KB of heap for the bookkeeping. While it's on, the PSRAM pattern test (`Q`) refuses to run, since it would overwrite the cached sectors.
- **Both:** a 16 KB buffer for a run on its way to the card. It applies to device 0's image or `HDDBENCH.IMG` (`J`), never the test disk, the welcome disk, a CD-ROM's disc or device 1.

`S` prints `CONFIG write_back: on, device 0's image cached in RAM (208 KB, 416 sectors)`, or why not (`no PSRAM`, `no RAM`, `not an image`). `s` shows `write_back=`, and while it's on:

| Field | Meaning |
|---|---|
| `wb_where`, `wb_slots` | `ram` or `psram`, and how many sectors it holds |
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

## Measurements (12 Dec 2026)

All on rev 0.4, `HDDBENCH.IMG` (the scratch image), multiword DMA 2 through the JMicron on the Mac. Every write was unique data, read back and checked afterwards; all read back right, with no card errors or card losses. The first write after each replug is slow on this rig whatever the firmware (about 0.75 MB/s), so each run starts with a throwaway write.

### RAM against PSRAM against none (wb.5)

From `firmware/scripts/write_back_bench.py`, which runs, in order:
- ten 192 KB bursts, 0.5 s apart;
- 384 writes of 64 KB, one every 21.8 ms (3 MB/s, about the Evesham's pace), each timed;
- a 28 MB copy in 1 MB writes.

One run each.

| | Cache off | RAM, 208 KB | PSRAM, 2 MB |
|---|---|---|---|
| 192 KB bursts, median | 8.61 MB/s (slowest 3.53) | **13.50** (13.29) | **13.11** (12.91) |
| Paced 64 KB writes, median | 7.5 ms | **4.9** | **4.9** |
| Paced, 99th percentile | 60.8 ms | 27.0 | 34.7 |
| Paced, worst | 72.5 ms | 42.0 | 46.6 |
| Paced, writes over 20 ms (of 384) | 8 | 6 | 5 |
| 28 MB copy | 8.14 MB/s | 8.06 | 8.32 |

- The two caches are the same within one run's noise.
- The slow writes left with either cache are card stalls during a drain. The driver (`sdio_card.cpp`, `isBusy()`) waits for the card to finish each write on core 0, so the fetch for the host's next write waits too.
- At 4.9 ms the median is the bus's time for 64 KB (13.4 MB/s). Without the cache it is the card's (8.7 MB/s).

### The PSRAM design's steps (wb.1 to wb.3)

From a simpler script: a 2 MB burst and a 48 MB copy in 1 MB writes, and the rig's `-m speed`. "Cache off" is the same build with `write_back = off`.

| Test | Cache off | wb.1 | wb.2 | wb.3 |
|---|---|---|---|---|
| 48 MB copy | 7.90-8.06 MB/s | 4.37 | 6.31-6.40 | **8.01-8.09** |
| 2 MB burst (fits the cache) | 7.74 | 13.84 | 13.86 | **13.62** |
| `-m speed` sequential write | 5.99-7.19 | 13.21-13.34 | 12.94 | 13.20 |
| `-m speed` sequential read | 11.11-11.22 | 11.17-11.18 | 11.11 | 11.20 |

`-m speed`'s write figure flatters any cache: it rewrites the same 256 sectors, which the cache absorbs (96,768 of 99,072 writes were rewrites).

### Layout

Core 1's code hasn't moved. Core 0's RAM block is 360 bytes longer (the cache's read, write and lookup, and the copy into the store), so `.bss` starts 352 bytes later. On the test disk, reads were 6.45-6.46 MB/s as before; the layout is recorded ([speed-log.md](speed-log.md)).

## Tests

- **Native tests (13):**
  - read-your-writes and rewrites;
  - draining on a pause and on age, but not by age while streaming past a full cache;
  - a full cache written through;
  - runs merged, and cut at the ring's wrap;
  - refused runs kept and retried, and refusal with a full cache;
  - writes past the end;
  - `ImageDisk::writeRun` as one file write;
  - a randomised run against a map (20 seeds, 20,000 steps each).
- **Builds and checks:** all three builds; `check_core1_ram.py`; the layout check.

## Still to do

1. **Writes that don't block:** start a card write and return, then check `isBusy()` from `housekeeping()` while the cache keeps taking the host's writes. This is what would hide the card's stalls, and where the PSRAM's size would count. It's a change to the SDIO driver (`sdio_card.cpp`) and to how `ImageDisk` writes through SdFat. Measure the paced test again after it.
2. **A card soak with the cache on**, RAM first.
3. **Power loss:** decide before any default changes.
4. **A retro PC:** the Evesham with `write_back = on` (RAM), to see whether Windows 98's writes feel the difference.
5. **Possibly:**
   - drain in smaller steps while the host is busy (a 32-sector run takes the card about 2 ms, during which core 0 serves no fetches);
   - a time limit on how long the start of a long copy can wait;
   - the cache for device 1.
