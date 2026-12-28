# Rev 0.4: the plan from here (11 Dec 2026)

What rev 0.4's new hardware still needs, in the order to do it: the tests that need only the bench, and the firmware that needs writing. The board's design and why each part is there: [pcb-rev04.md](pcb-rev04.md). The first-day checklist, with what has passed: [pcb-bringup-rev04.md](pcb-bringup-rev04.md).

Work happens as before: one short branch per piece, merged to `main` when its tests pass and deleted; a `-dev.N` version and a CHANGELOG entry for each firmware change; the rules in [firmware/CLAUDE.md](../firmware/CLAUDE.md) throughout (*Rules that keep the bus safe*, *Core split*).

## Where it stands

The first board arrived on 11 Dec and runs branch `rev04-firmware` (0.35.3-dev.1: `board.*`, brought over from the HDD Synth Pro repository's branch of the same name).

| Rev 0.4 item | Firmware | Tested |
|---|---|---|
| Tells itself from rev 0.3 (SD_PWR#'s pull-down) | done | `board=rev0.4` |
| 3. The card's power switch (GPIO 43) | done: power cut once if SDIO won't start | a card stuck in SPI mode came back on SDIO (`card_power_cycles=1`); the rail not yet measured |
| 5. DASP# (GPIO 32), the case's disk light | done | lights the Packard Bell's case light with the board's LED (27 Dec) |
| 5. PDIAG# (33), CSEL (42) | read only, for `p` | `CSEL=0` on the adapter's cable, `PDIAG#=1` |
| 1. IOCS16# (GPIO 2) | done since 0.20.0 (`iocs16.pio`) | works on the ICL 386's ISA card with no added wire (28 Dec) |
| 4. Series resistors (0 Ω fitted) | none needed | not yet looked at with a scope |
| 2. The 44-pin header, 8. Molex and 44-pin power | none needed | Molex runs the board in the Packard Bell, alone and with USB, neither feeding the other (27 Dec); the 44-pin header runs the Amiga 1200, on its own power too (28 Dec) |
| 9. IORDY's backup pull-up (R53) | none needed | not yet |
| 7. PSRAM (GPIO 47) | set-up and pattern test (branch `psram`) | `psram=8192K`; the pattern test clean for an hour (870 passes) beside a card soak |
| 6. CD audio (GPIO 44-45) | done (branch `cd-audio`, 0.37.0-dev.11 to dev.16) | on the Pentium 200 with an AWE32, in Windows 95: Monkey Island's music, the volume, and music during a file copy from the same disc |

Through the JMicron on the Mac: slices 3-4 passed, multiword DMA's speeds as rev 0.3's (6.44 MB/s reads, 837 IOPS, 13.56 MB/s writes), and an hour's card soak over SDIO in high-speed mode: 0 wrong in 7.74 GB written and 11.67 GB read (CHANGELOG, 0.35.3-dev.1).

## 1. Finish the bench tests (no firmware)

From [pcb-bringup-rev04.md](pcb-bringup-rev04.md), what's left that needs only the bench:
- **The card's rail** with a meter or scope (step 3): 3.3 V with a card in; it falls during a power cycle; **near 0 V, not 1-2 V, while off** (else something feeds the card through its lines); how long it takes to fall below 0.5 V, to set `board::CARD_OFF_MS` (250 ms; 11-12 Dec: 50 ms still woke a stuck card, 2 of 2, so 250 has a five-fold margin at least). To make a power cycle on demand: a card put in after a boot with none runs over SPI; then `!`.
- **GPIO 2, 32, 33 and 42** for shorts to their neighbours with the meter (the solder-bridge test doesn't cover them).
- **R53:** header pin 27 reads 3.3 V with the cable out. Then **the second NS1081** (serial `0123456789ABCDE`), which never detected rev 0.3: if it detects rev 0.4, R53 was the fix (note it in [pcb-rev04.md](pcb-rev04.md), item 9).
- **The drive's tests not yet run:** slices 1-2 (from the Windows rig: they can't re-detect on the Mac), slice 5 and `-m card`, and `-m speed` in PIO on early answers and the data lane against rev 0.3's figures in [speed-log.md](speed-log.md).
- ~~**Power:** Molex alone, Molex with USB-C, and neither feeding the other (step 8).~~ Done, 27 Dec.
- **Done when:** every box in steps 1-6 and 8's power items is ticked, or has a note saying why not.

**Before the adapter goes on, serve the test disk (`T`) or `HDDBENCH.IMG` (`J`).** On 11 Dec the adapter went on while the drive served `ICL386.IMG`, and macOS wrote its hidden folders into it.

## 2. The ICL 386: IOCS16#, and the watchdog branch

The only test that needs the ICL 386, and the reason rev 0.4 wires IOCS16#.
- `pcb_drive` with `isa = on` serving `ICL386MB.IMG` through the 386's ISA card: MS-DOS 5 boots and runs, every data word right (without IOCS16# each word's high byte was wrong, 0.20.0).
- ~~Then branch `iordy-watchdog-strobes` (the watchdog that starts over at every strobe): it boots and runs as above.~~ Done, 28 Dec, as 0.37.0-dev.18. `iordy_early` was expected to be low and isn't (CHANGELOG).
- **Check `ICL386.IMG` first:** macOS wrote to it on 11 Dec (above). `DIR /A` on the 386 shows any new folders; a backup copy back onto the card is surest.
- DASP#: if the 386's case has an HDD LED on the motherboard, it should follow the drive (step 5).
- **Done when:** both boot clean, `iordy-watchdog-strobes` is merged, and CLAUDE.md's *Next* item 2 is struck off.

## 3. The PSRAM: prove it, then use it

8 MB (APS6404L) on the RP2350's second QSPI chip select, GPIO 47, sharing the flash's lines. The cheapest firmware to start, and what most of the speed work after this needs.

**Step one, a pattern test** (a branch of its own):
- Turn the PSRAM on at start-up (Arduino-Pico can, given the chip select: check its documentation for the build setting in the framework version `platformio.ini` uses).
- A console command that writes and reads back a pattern over all 8 MB (an address in each word, then its inverse), and reports the size found, MB/s each way, and any wrong word. `s`: `psram=8192K` or `psram=none`.
- Rev 0.3 and the BB48 have nothing on GPIO 47: turn it on only when `board::rev04()`, and leave the pin alone otherwise.
- **Done when:** the pattern passes on the board, repeated over an hour, with the card soak running beside it (both share the bus clock's time on core 0's side, not the QSPI pins: the card is on SDIO).

**Then the uses**, each a branch, each measured:
- ~~**A read cache for the card**~~: measured on 12 Dec, it would gain little. The card reads 17.2 MB/s a sector at a time in high-speed mode, faster than any host path even from RAM (DMA through the JMicron 6.45 MB/s; the Evesham's data lane 4.24). See [performance.md](performance.md), item 5. **Write-back** is the use that pays (the card writes at most 8.9 MB/s and stalls up to 107 ms), after the power-loss decision below.
- **Buffers for two drives and the CD-ROM**, and the folder disk's tables, out of the 520 KB of RAM.
- **Write-back caching** (12 Dec, branches `psram-cache` and `ram-cache`, `write_back = on`, off by default: [write-back.md](write-back.md)). **Finding:** a 208 KB cache in RAM measured the same as 2 MB in the PSRAM, before and after draining stopped waiting for the card (13 Dec, 0.37.0-dev.4): with it, the RAM cache hides the card's stalls from a host writing at 3 MB/s. The PSRAM isn't needed for write caching. On by default only after a decision on power loss ([pcb-bom.md](pcb-bom.md), open question 6): a PC switched off with writes still in PSRAM loses them.

**The rule:** PSRAM is behind the same QSPI interface and cache as the flash, so it stalls like flash. **Core 1 never touches it**, and nothing in `CORE1_RAM` or `CORE0_RAM` per-sector code may read it on a path the bus waits for, except through a copy made ahead of time. `check_core1_ram.py` checks only code: check PSRAM addresses by review. Benchmark reads after each step (`-m speed`, A-B-A).

## 4. Sharing the cable with a real drive (DASP#, PDIAG#, CSEL)

**Tried on the Packard Bell on 28 Dec (0.37.0-dev.24) and set aside with a fault open:** [where this stopped](cable-sharing.md#where-this-stopped-28-dec-2026).

Why it matters: the likely set-up in a real PC is the PC's own hard disk as device 0 and our CD-ROM as device 1. Today the drive answers for both devices, so a real drive on the same cable would fight it for the bus. The hardest piece, because it changes what core 1 and the bus programs do.

What ATA asks of two devices on one cable:
- **Answer as one device only.** The drive must not drive DD for the other device's register reads, nor drive INTRQ or hold IORDY for it; writes to the command block registers reach both, and the Device register says which one acts.
- **The handshake after a reset** (power-on, hardware or software reset): device 1 asserts DASP# within 400 ms to say it's there, and asserts PDIAG# when its diagnostics pass; device 0 waits up to 31 s for PDIAG#. EXECUTE DEVICE DIAGNOSTIC runs the same exchange.
- **CSEL:** with cable select, the cable's grounded pin 28 makes a device 0, an open one device 1.
- DASP# is also each device's activity light, after the handshake.

The plan:
- A setting, e.g. `share = on` (or `device = 0|1|csel`), with the default unchanged: answering for both devices is what every proven set-up uses.
- **Firmware design first, in a document**, as [one-build-per-board.md](one-build-per-board.md) was (**written 13 Dec: [cable-sharing.md](cable-sharing.md)**; the data lane and early answers can share after all, the register table can't, and IORDY held at the other drive's chip selects is the main cost): which bus programs can leave the other device's reads alone (`ide_bus` decides per access on core 1; early answers and the data lane answer in PIO before core 1 sees the Device register, so they may not be able to share at all; the register table neither), what it costs core 1 per access, and the handshake on core 0 or core 1.
- Simulation first (`pio_sim`, the host models), then the rig, then a retro PC with a real drive as device 0 and our CD-ROM as device 1, and the other way round.
- **Done when:** the Evesham (or the Pentium 200) boots from its own disk with our CD-ROM as device 1 on the same cable, Doom runs from the CD, and the observer and `iordy_ignored` are clean; no change to speeds with sharing off.

## 5. CD audio (PWM, GPIO 44-45)

A project of its own: BIN/CUE images' audio tracks, played to the sound card's CD input, for mixed-mode games' music.
- **Hardware first:** a test-tone build (a sine on each channel in turn) to check the header's order (L, G, G, R) against a real CD-ROM drive's audio cable, and the filter's output level.
- **The image:** `cue_sheet` keeps audio tracks today only to skip them; READ TOC must list them as audio.
- **The commands** (MMC): PLAY AUDIO(10) and MSF, PAUSE/RESUME, STOP PLAY/SCAN, READ SUB-CHANNEL's current position and audio status, and the state machine they share.
- **The samples:** 44.1 kHz, 16-bit stereo from the card (176 KB/s, core 0) to PWM slice 10 by DMA, 10 bits at about 195 kHz; a buffer deep enough to ride out the card and the data reads served meanwhile. No PIO state machine is free, and PWM needs none.
- **Done when:** a mixed-mode game's music plays through a sound card on a retro PC, with the game's data reads from the same disc still clean.

## Smaller items

- **The card's power switch when a card stops mid-run.** Today the power is cut only when a card won't start. A card that stops answering in use (a warm restart left one stuck with SdFat code 23) is restarted without a power cycle: try a power cycle there too, before calling it lost.
- **The series resistors (4):** with a scope on DD and the strobes during a DMA read burst, and on the Amiga, choose values (ATA's 22-33 Ω to start), fit them, and rerun the speed tests and a DMA soak.
- ~~**The 44-pin header and the Amiga 1200** (step 8), when at that machine.~~ Done, 28 Dec (0.37.0-dev.21), on the header's own power too.
- **Why this card soak ran faster than rev 0.3's** (2.1 MB/s writes and 3.2 reads, against 1.9 and 2.9 on 18 Nov): that run was from Windows on 0.35.0, this one from the Mac on 0.35.2. Short soaks with the same seed (`HDDPRO_SEED=1077978832`), A-B-A, 0.35.0's `pcb_drive` against this build on rev 0.4, would separate the firmware from the host and the card.

## Merging `rev04-firmware` (done)

**Merged on 12 Dec** as 0.37.0-dev.1, together with `psram`, `psram-cache` and `ram-cache` (branch `ram-cache` held them all), after the card and adapter checks passed. `0.36.0` stays free for branch `synthminder` in the HDD Synth Pro repository, if that comes over. Sharing the cable and CD audio come next, each on its own branch from `main`.
