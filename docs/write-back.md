# Write-back cache: design and findings

On `main` since 0.37.0-dev.1; draining that doesn't wait for the card is 0.37.0-dev.4 (branch `async-card-writes`). Measured on 12-13 Dec 2026 on the first rev 0.4 board. The setting is `write_back = on` in `HDDSYNTH.INI`, **off by default**. The code is `firmware/src/write_back.h` (pure C++, host-tested in `test/native/test_write_back.cpp`) and `firmware/src/write_back_drive.*` (the drive's side).

## Summary

- **Is the PSRAM worth fitting for a write cache? No.** A cache in the RP2350's own RAM (208 KB) did as well as 2 MB in the PSRAM on every test. That held with draining that waits for the card (12 Dec) and with draining that doesn't (13 Dec). Neither size helped a fast host; that's limited by core 0's time, and the PSRAM's slower copies use more of it.
- **What the cache in RAM gains (0.37.0-dev.4, draining that doesn't wait for the card):**
  - **The card's stalls are hidden from a host writing at a retro PC's pace.** At 3 MB/s, every 64 KB write took under 8 ms, against 10 over 20 ms (worst 74 ms) with no cache. The card stalled about 200-300 times a run, and the host never saw it.
  - **Bursts** up to the cache's size go at the bus's speed: 13.2-13.5 MB/s by DMA through the USB adapter, against 8.7 without.
- **What it doesn't gain:**
  - **Long copies** run at the card's speed, about 8 MB/s, cache or not.
  - **Hosts writing near the card's speed** (6 MB/s steady) see more slow writes with any cache than without (14-21 over 20 ms, against 7). Core 0 copies each sector in and out of the cache and feeds the card itself (the SDIO driver uses no DMA), and at that pace the copies use up the time the card needs. Retro PCs write well below it: the Evesham 2.0-3.6 MB/s.
- **Suggested for the next board:** keep the PSRAM's footprint, but leave the part off unless something else needs it (the HDD Synth's samples when its code merges in). The firmware copes with no chip (`psram=none`). The cache in RAM works on rev 0.3 boards too.
- **The owner's plan (28 Dec 2026): drop the PSRAM on the next hardware revision.** That frees GPIO 47. Still to settle then: whether to keep the empty footprint, for the HDD Synth's samples or a large folder disk's tables ([two-drives.md](two-drives.md)). Write caching doesn't depend on it.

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
- **Draining:** `housekeeping()` calls `service()` once a millisecond. It writes the oldest sectors one at a time, up to 32 a call, each only if the card can take it now (`BlockSource::writeReady`). Over SDIO that means DAT0 goes high within 1 ms. The driver returns once the card has taken a sector and waits for it to finish at the start of the next write, so a normal write's busy time (tens of µs) passes, while a stall (30-110 ms) stops the drain until the next call. Meanwhile the host's writes go on into the cache. Consecutive sectors keep the card's multi-block write open, so writing one at a time costs the card nothing. It drains when:
  - the host has neither read nor written for 3 ms, which is a gap between its commands; or
  - the oldest cached write is 1 s old, so a host that never pauses still has its writes on the card within about a second. The exception is a host streaming past a full cache (below): then only a pause drains it.
- **A full cache:** a write that finds it full goes straight to the card, as with no cache. That's safe because the sector isn't cached, so no older copy of it is waiting. During a long copy the cache therefore holds the first part of the copy until the host pauses, which can be longer than a second.
- **FLUSH CACHE** writes everything cached in runs of up to 32 (`BlockSource::writeRun`), waiting out any stall, then syncs the file. So does every write when the host has turned the drive's write cache off (SET FEATURES 82h), because that makes every write carry the flush flag.
- **The firmware's own restarts** (`!`, `J`, `T`, `P`, `b`, and the restart after a card is put back) flush first. Console `G` flushes too, since it writes the bench image directly. Each prints `WRITEBACK flushed N sectors in M ms`, or `WRITEBACK LOST N sectors` if the card refuses them.
- **Card errors:** a run the card refuses stays cached and is tried again every 500 ms, and reads still find it. `WRITEBACK card refused lba=...` is printed when that starts, and `WRITEBACK card takes writes again` when it ends. If the cache is full and the card refuses, the new write goes straight to the card and the host sees the error.
- **A different card put in:** `media_watch` fails every write to a changed card, so cached sectors are never written onto another card. They are lost at the next restart.

### How the design got there (wb.1 to 0.37.0-dev.4)

Each step was found by measuring the one before:

| Version | Change | Why |
|---|---|---|
| wb.1 | A full cache made the write wait while the oldest run went out | The first design. Long copies fell to 4.37 MB/s, from 8 without the cache: the host waited for both the copy out of the cache and the card's write, with no overlap |
| wb.2 | A full cache sends the write straight to the card | The card writes one sector while the host sends the next (write-behind), as with no cache. Long copies 6.3-6.4 MB/s |
| wb.3 | No drain by age while the host streams past a full cache | Each run drained by age broke into the card's sequential writing. Long copies 8.0-8.1 MB/s, the same as without the cache |
| wb.4 | The cache in RAM by default; `write_back_psram = on` for the PSRAM | To see whether the PSRAM's size is worth its cost |
| wb.5 | Drain after 3 ms with no reads or writes, not 50 | A host writing at a steady pace (64 KB every 22 ms) never left 50 ms, so the cache filled once and then every write went to the card. Median paced write 7.5 to 4.9 ms |
| 0.37.0-dev.2 | Drain a sector at a time, only while the card is ready (DAT0 high) | A stall in the middle of a drain held core 0, and so the host's next write. At 3 MB/s: 0 writes over 10 ms, against 6 over 20 ms |
| 0.37.0-dev.3 | Also drain up to 8 sectors a call while the host is busy, once the cache is half full | To keep up at 6 MB/s. It didn't (17 over 20 ms either way), and it cost RAM's bursts (10.3 MB/s against 13.2): undone |
| 0.37.0-dev.4 | dev.2's draining again | |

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
| `wb_busy` | Times draining stopped because the card was busy (a stall) |
| `wb_through` | Writes sent straight to the card because the cache was full |
| `wb_errors` | Runs the card refused |

## Measurements (12-13 Dec 2026)

All on rev 0.4, `HDDBENCH.IMG` (the scratch image), multiword DMA 2 through the JMicron on the Mac. Every write was unique data, read back and checked afterwards; all read back right, with no card errors or card losses. The first write after each replug is slow on this rig whatever the firmware (about 0.75 MB/s), so each run starts with a throwaway write.

### Draining that doesn't wait for the card (0.37.0-dev.2 to dev.4, 13 Dec)

The same script, with the paced writes at 3 and 6 MB/s (`WB_PACES=3,6`). One run each unless two are given.

| | Cache off | RAM, 208 KB | PSRAM, 2 MB |
|---|---|---|---|
| 192 KB bursts, median | 8.67 MB/s | **13.21-13.27** | **13.18** |
| 3 MB/s: median | 7.5 ms | **4.8-4.9** | **4.9** |
| 3 MB/s: worst | 74.4 ms | **6.6-7.9** | **6.8** |
| 3 MB/s: over 10 ms / over 20 ms (of 384) | 10 / 10 | **0 / 0** | **0 / 0** |
| 6 MB/s: median | 7.4 ms | 7.7 | 7.4 |
| 6 MB/s: worst | 70.4 ms | 61.1 | 133.9 |
| 6 MB/s: over 10 ms / over 20 ms | 8 / 7 | 73 / 21 | 50 / 14 |
| 28 MB copy | 8.18 MB/s | 7.81-7.90 | 8.50 |
| Drains stopped by a busy card (`wb_busy`) | | 191 (3 MB/s only), 507 | 342 |

- **At 3 MB/s the stalls are gone** with either cache, and the median write takes the bus's time, not the card's.
- **At 6 MB/s any cache fills and does worse than none.** Its median of 7.4-7.7 ms is the card's speed: the writes go straight through. Core 0 handles every sector serially: taking it from the host, copying it into the cache, copying it out, and feeding it to the card (the driver writes the PIO's FIFO from the CPU). The PSRAM's copies, at about 30 MB/s uncached, cost about 4 ms per 64 KB; with the card's 7.5 ms that's more than the 10.9 ms between a 6 MB/s host's writes. Draining while the host was busy (dev.3) didn't change it (PSRAM 17 over 20 ms, RAM 17).
- What would change it: the card fed by DMA, so core 0 is free while a sector goes out, and copies by DMA. That's a driver change with nothing on a retro PC to gain, which writes at half that pace.

### RAM against PSRAM against none (wb.5, draining that waits for the card)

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

- **Native tests (16):**
  - read-your-writes and rewrites;
  - draining on a pause and on age, but not by age while streaming past a full cache;
  - a full cache written through;
  - draining bounded per call, stopped while the disk is busy, and a flush that waits a busy disk out;
  - runs merged, and cut at the ring's wrap;
  - refused runs kept and retried, and refusal with a full cache;
  - writes past the end;
  - `ImageDisk::writeRun` as one file write;
  - a randomised run against a map (20 seeds, 20,000 steps each).
- **Builds and checks:** all three builds; `check_core1_ram.py`; the layout check.

## Still to do

1. **A card soak with the cache on**, in RAM.
2. **Power loss:** decide before any default changes.
3. **A retro PC:** the Evesham with `write_back = on`, to see whether Windows 98's writes feel the difference.
4. **Possibly:**
   - the card fed by DMA (frees core 0 during writes, for faster hosts and maybe more);
   - a time limit on how long the start of a long copy can wait;
   - the cache for device 1.
