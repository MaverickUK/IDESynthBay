# Sharing the cable with a real drive: a design

**Status: steps 1-3 built, 13-14 Dec 2026 (0.37.0-dev.5 and dev.6, branch `cable-sharing`), host-tested and tried on the rig without a second drive; the register table can share too since dev.24 (28 Dec). On the Packard Bell with its own CD-ROM drive as device 1, both drives work, but single bits of our data are sometimes read wrong: unsolved, and set aside on 28 Dec. Start at [Where this stopped](#where-this-stopped-28-dec-2026).** See *Built so far* at the end. Plan item 4 in [rev04-plan.md](rev04-plan.md). It needs PCB rev 0.4, which wires DASP# (GPIO 32), PDIAG# (GPIO 33) and CSEL (GPIO 42).

## Why

The likely set-up in a real PC is the PC's own hard disk as device 0 and our CD-ROM drive as device 1, on the same cable. Or the other way round: our disk image as device 0, with the PC's own CD-ROM drive as device 1.

Today the drive answers for both devices. Without a device 1 configured, it plays an absent device 1 as ATA asks device 0 to: Status 00h, commands refused. A real drive on the same cable would fight it for the bus. Both would drive DD on the same reads, and both would answer IDENTIFY.

## What ATA asks of two devices on one cable

The exact times below are from memory of the ATA standards' reset and diagnostic protocols (ATA-4 to ATA-6). **Check each against the standard before building.**

| Signal or rule | What ATA asks |
|---|---|
| **Register writes** | Both devices latch every write to the command block. The Device register's DEV bit says which one acts on a command. |
| **Register reads, DD** | Only the selected device drives DD. |
| **INTRQ** | Driven only by the selected device; the other leaves it high-impedance. |
| **IORDY** | Only the selected device holds it. |
| **DMARQ** | Driven only by a device with a DMA transfer under way. |
| **IOCS16#** | Asserted for the data register. A real ATA drive and ours assert it for the same accesses, so it doesn't conflict. |
| **DASP#**, at power-on or hardware reset | Device 1 asserts it within 400 ms to say it's there. Device 0 samples it (around 450 ms) to learn whether device 1 exists. Device 1 releases it at its first command, or after about 30 s. After that, DASP# is each device's activity light, wired together. |
| **PDIAG#**, at any reset (hardware, SRST) and at EXECUTE DEVICE DIAGNOSTIC | Device 1 releases it, runs its diagnostics, then asserts it if they passed. Device 0 waits for it: up to about 31 s after a reset, about 6 s after the command. It then reports both results in its Error register (01h: both passed, or no device 1; 81h: device 1 failed). It must stay BSY until it has that answer. |
| **CSEL** (pin 28) | With cable select, the host grounds it. A cable-select cable leaves it open at the device 1 connector, so a drive set to cable select is device 0 where it's grounded and device 1 where it's open. On a plain 40-wire cable it's grounded at both connectors. |
| **Commands to both** | EXECUTE DEVICE DIAGNOSTIC runs on both devices whatever DEV says, as does SRST (Device Control). DEVICE RESET (08h) goes to the selected device only. |

## What the drive does today, line by line

| Line | Today | With a real drive on the cable |
|---|---|---|
| DD | Each read's answer carries a mask of the lines to drive (`ide_bus.cpp`'s `s_drive_for`). The drive's registers have all 16; addresses that aren't the drive's (an ISA card's floppy registers) have none. | Works as it is. With the other device selected, every register's mask is none. |
| INTRQ | `updateIntrq` drives it only when the device says so (`intrqDriven()`), which is already false while the absent device 1 is selected. | Works as it is, given a "not ours" state like the absent one. |
| DMARQ | Output enable forced off except during the drive's own DMA command (`ide_dma.cpp`). | Already right. |
| DMACK# | Read only during the drive's own DMA command. | Already right. |
| IOCS16# | `iocs16.pio` pulls it low whenever the data register is addressed. | Agrees with the real drive. |
| **IORDY** | Every bus program pulls it low at every chip select, and core 1 releases it after answering (about 1 µs). | **The main cost.** The other drive's accesses are held up until core 1 has answered "not mine" (below). |
| DASP# | Lit with the activity LED (`board::setActivity`). | Must not light as activity until the reset handshake is over. As device 1, it's asserted for the handshake. |
| PDIAG# | Only read (`p`). | Driven for the handshake as device 1, read as device 0. |
| CSEL | Only read (`p`). | Read at start-up to check, or choose, the drive's role. |

### The bus programs

The plan guessed that early answers and the data lane might not be able to share at all, because they answer in PIO before core 1 sees the Device register. Reading them says otherwise:

- **`ide_bus` and early answers:** core 1 supplies every register read's answer, mask and all. With the other device selected, it answers with no lines driven. Early answers ask for the answer at the chip select, but DEV was written by an earlier access, so core 1 already knows.
- **The data lane** answers data reads without core 1. `ide_bus_data` raises PIO IRQ 4 and `ide_data_in` drives the next word only if it has one in its FIFO. It has words only during our own data-in block, which can only run while our device is selected. A data read for the other device then leaves IRQ 4 set with nothing waiting to drive. Core 1 restarts `ide_data_in` and clears IRQ 4 before each of our blocks, so a stale IRQ 4 can't put a word out at the wrong time. Register reads go to core 1, as in `ide_bus`. **The simulation found a fault here (fixed in dev.6):** once the host has read our block, `ide_data_in` has already taken the spare word the DMA channel adds and waits for the next data read with it. That read would be the real drive's, so both would drive DD for its first word. Core 1 now restarts `ide_data_in` when the real drive is selected (`syncSharing`); `test_data_lane_sim.py`'s `test_sharing_*` hold it.
- **The register table** answers from entries core 1 keeps, each with its own mask. Core 1 would have to rewrite all of them within 400 ns of a Device write. Its state machine D also paces the data register from a DMA-fed FIFO, and what it does on a data read with nothing queued isn't yet clear. ~~**Leave it out:** sharing turns the table off, as a CD-ROM already does.~~ Since dev.24 it's stopped instead ([below](#the-register-table-dev24)).
- **`ide_dma`** only runs during our own DMA commands.

So sharing works on `ide_bus`, early answers and the data lane, and `bus = auto` can keep switching between them. Its advisor watches the other drive's accesses as well as ours, which is what it needs: they're the same host.

### IORDY: what the other drive pays

Every program holds IORDY from the chip select until core 1 has answered. For the other drive's accesses that's pure delay:

- **Register reads and writes:** a microsecond each at today's pace. A command's protocol has a handful, so it hardly matters.
- **PIO data on the data lane:** not held. `ide_bus_data` raises IRQ 4 and releases IORDY about 40 ns later, without core 1, whoever's word it is (the simulation shows the real drive's data reads waiting under 200 ns). So with the lane, the bus `bus = auto` settles on for PCI hosts, the real drive's PIO transfers keep their speed.
- **PIO data on `ide_bus` and early answers:** the other drive's PIO transfers are slowed to our pace. A PIO mode 4 drive (16.7 MB/s on the bus) would drop to roughly 1-2 MB/s. That matters for DOS, which uses PIO.
- **DMA data** uses DMACK#, not the chip selects, so it isn't held at all. Windows 98 with DMA would barely notice.

Three ways to cut it, in order of effort:

1. **A fast path on core 1:** check "is the other device selected?" first, before anything else, and answer at once. That's perhaps 200-300 ns, so a PIO 4 drive might reach 4-6 MB/s. Cheap to try; measure it.
2. **Switch to a program that only listens** while the other device is selected. It would take every write (to see the Device register change back) and never touch IORDY or DD. `bus = auto` already swaps programs live from RAM between accesses (`switchProgram`), and the listen build's `ide_listen.pio` is close to it. The risk is the switch back: once the host selects us, `ide_bus` must be running again before its first read. ATA asks the host to wait 400 ns after a Device write before reading Status, but not every host does. Measure the switch time in `pio_sim` and on the board.
3. **Ask the PIO directly:** a PIO IRQ flag that core 1 sets when the other device is selected, tested at the chip select (`mov x, status` with the RP2350's IRQ status select). `ide_bus` has no free instructions, so this means rewriting it. Last resort.

Start with 1. Do 2 only if a real drive's PIO speed matters in practice.

## The design

### Settings

The roles follow the existing keys:

```ini
device0 = external     # a real drive is device 0: ours is device 1 only
device1 = cdrom        # our CD-ROM as device 1
```

or

```ini
device0 = DOS622.IMG   # our disk as device 0
device1 = external     # a real drive (e.g. the PC's CD-ROM) is device 1
```

- `external` means "a real drive is there: never answer for it". It can't be both.
- With neither set, nothing changes, so every proven set-up stays as it is.
- **CSEL** is read at start-up and checked against the role: `S` prints `CONFIG csel says device N` and a warning if they disagree. A later `role = csel` could take the role from it. The settings come first because a plain 40-wire cable grounds CSEL at both connectors, so it can't tell them apart there.

### The device model (pure C++, host-tested)

`ata::Device` and `hdcd::Device` get a **foreign unit**: a unit that's on the cable but isn't ours. It's like today's absent device 1, but quieter:

- **Reads:** nothing driven, not 00h. `peek()` gives a value, and the answer's mask says "drive none".
- **INTRQ:** never driven.
- **Commands:** none run (no BSY, no fetch, no error), except EXECUTE DEVICE DIAGNOSTIC, which runs on both.
- **Writes:** the task file is still latched, since both devices see every write. The Device register is how DEV comes back to us.
- **Resets:** SRST and RESET# still reset our own unit.

With the foreign unit as device 0 and ours as device 1, our device behaves as device 1. It no longer stands in for an absent device 1 or reports device 1's diagnostics.

### Core 1

- **Answers:** with the foreign unit selected, every read is answered with the "drive none" mask, as early as possible in the loop (the IORDY fast path above).
- **INTRQ:** follows `intrqDriven()`, already false for the foreign unit.
- **Events for core 0:** RESET# released, SRST released, and EXECUTE DEVICE DIAGNOSTIC seen. Each is posted with its time, as other events already are.

### The handshake (core 0, millisecond timing)

All of it is millisecond-scale, which core 0's housekeeping (once a millisecond) handles. Core 1 only reports the events.

**As device 1** (a real device 0):

1. **Power-on or RESET# released:** assert DASP# at once (well within 400 ms). Release PDIAG#. Our diagnostics have already passed, so assert PDIAG# a millisecond later. ATA asks device 1 to clear BSY before asserting PDIAG#, and we're never BSY that long.
2. **SRST:** the same, but without DASP#.
3. **EXECUTE DEVICE DIAGNOSTIC:** release PDIAG#, then assert it again a millisecond later.
4. **First command to device 1** (or about 30 s): release DASP#. From then on DASP# lights with activity. Release PDIAG# at the next command, as ATA asks.
5. **Activity:** the light never drives DASP# during steps 1-4.

**As device 0** (a real device 1):

1. **Power-on or RESET# released:** keep BSY set. At about 450 ms, read DASP#: low means device 1 is there.
2. **If device 1 is there,** wait for PDIAG#, up to 31 s. Then set the Error register (01h, or 81h if it never came) and clear BSY.
3. **If device 1 isn't there,** clear BSY. As now, the drive then answers for the absent device 1 with 00h, because the real drive isn't on the cable after all (unplugged).
4. **EXECUTE DEVICE DIAGNOSTIC:** the same wait for PDIAG#, up to about 6 s.
5. **Activity:** the light doesn't drive DASP# until step 1's sample has been taken.

Holding BSY for up to half a second after every reset is new for device 0. Today the drive comes up at once, which the USB adapter likes. Do device 1 first, which is the plan's target. Device 0 behind a real device 1 comes after, and needs its own look at what the hosts do meanwhile.

### What else must know

- **The bus observer** checks data on the cable against the generated disk, and IDENTIFY against ours. It must skip accesses while the foreign unit is selected: the other drive's sectors and IDENTIFY are its own.
- **The activity classifier, the link and seek timing** see only our commands already: core 1 reports only commands our device runs.
- **`iordy_timer`, `iordy_check` and `bus_timing`** see every access, the other drive's included. Keep their figures to ours, or report the other drive's apart: a held IORDY on its accesses is ours, by design.

## The real drive's own settings

- **Jumpers:** the real drive must be set to its role (master or slave), or to cable select with a cable-select cable.
- **"Slave present":** some drives from before ATA settled (Conner, older Western Digital) have a "slave present" jumper. They don't use DASP# to find device 1, so on those it must be set by hand.
- **A real device 0 that never looks for device 1** would answer device 1's reads itself (as an absent device 1), fighting ours on DD. The handshake exists to stop that. Rev 0.4's series resistors, once their values are chosen and they're fitted, would limit the current if it happened, but it would still be a fight.

## Testing

**1. Host tests**, extending `test_two_drives.cpp`'s virtual host:
- A scripted "real drive" as the other device on the same model bus, which fails the test whenever both devices drive DD for one read.
- A BIOS-style probe of both devices.
- EXECUTE DEVICE DIAGNOSTIC, SRST and RESET# with the handshake lines modelled.
- Each role.

**2. Simulation** (`pio_sim`): `ide_bus`, early answers and the data lane, each with accesses to the other device. Check that DD is never driven, and how long IORDY is held. Then the data lane's IRQ 4 left set by the other device's data read, followed by one of our blocks.

**3. The rig: the JMicron already has a second drive's connector on the same bus.** Its 44-pin header shares the bus with the 40-pin one, and a CF card works through it. So:
- A CF card (or a 2.5" drive) on the 44-pin header as device 0, and our drive on the 40-pin as device 1. Or the other way round, with the card jumpered as device 1, if the adapter allows.
- The JMicron showed a second device after a USB restart in the two-drives work (3 Nov), so both should appear as disks.
- Run reads and writes on both at once, with the bus observer, and the listen build in turn to record the handshake lines.
- The CF card is the owner's choice: use a spare.

**4. The Evesham:** its own disk as device 0, our CD-ROM as device 1. Doom runs from the CD while Windows uses the disk. The observer and `iordy_ignored` stay clean, and the disk's speed is measured with and without our drive on the cable.

**Done when:** as the plan says. The Evesham boots from its own disk with our CD-ROM as device 1 on the same cable, Doom runs from the CD, and the observer and `iordy_ignored` are clean. No change to speeds with sharing off.

## Order of work

1. **The foreign unit in the device model,** with the host tests. No change with sharing off.
2. **Core 1's "drive none" answers and the fast path.** Check the layout and speeds with sharing off, against the recorded ones.
3. **The handshake as device 1** on core 0, then the `device0 = external` setting.
4. **The rig** with a CF card on the 44-pin header.
5. **The Evesham** with its own disk.
6. **Later, if wanted:** device 0 behind a real device 1; the listen-program switch for the other drive's PIO speed; `role = csel`.

## Open questions

- **ATA's exact times:** DASP# and PDIAG# release, and device 0's BSY during the wait. Check them against ATA-5 or ATA-6's reset and diagnostic protocols.
- ~~**The data lane** with the other device's data reads, in simulation first.~~ Done in dev.6: a fault found and fixed (*The bus programs*).
- **How much the IORDY fast path saves** on a real PIO 4 drive, and whether that's enough.
- **Whether the JMicron** enumerates a real device 0 and our device 1 together, and in which order after a replug.

## Built so far (0.37.0-dev.5)

Steps 1-3 of the order above, tested on the host only. Nothing has been on a cable with a real drive yet.

- **Settings:** `device0 = external` or `device1 = external` (`drive_config::share()`).
  - With `device1 = external`, our disk or CD-ROM is device 0 as before, and device 1 is left out.
  - With `device0 = external`, an image named by `device1` is served as device 1, and a CD-ROM there stays device 1.
  - With nothing else named, the drive answers nothing, unless console `T` or `J` serves its disk as device 1 for the rig.
  - A folder can't be served alone. Both `external` turns sharing off, with a warning.
  - `S` prints `CONFIG sharing external=deviceN ours=disk0|disk1|cdrom0|cdrom1|none csel=... handshake_ms=...`. With `device0 = external` and an image named by `device1`, `CONFIG file` shows it as `device0=`: inside, the image moves to the device 0 slot and is served as device 1. It warns if CSEL says this drive is in the real drive's place (a plain cable always says device 0).
- **The device model:** `ata::Device::setExternal(self)` (self 0, 1 or `SELF_NONE`) and `hdcd::Device::setExternal()`. Each has `externalSelected()`.
  - With the real drive selected, nothing of ours runs a command (EXECUTE DEVICE DIAGNOSTIC still runs on both) or drives INTRQ. Task file writes are still latched.
  - Because a host may select the real drive while ours is busy, the selection follows Device writes even while BSY (the CD-ROM's too).
  - `softResets()` counts SRST releases and diagnostics for the handshake.
- **Core 1:** no check per read. With `ide_bus::setSharing(true)` (core 0 sets it before core 1 starts), core 1 rewrites its table of answer masks (`s_drive_for`) to all zeros while the real drive is selected, and back when ours is. It does this in `syncSharing()`, after a write, a command run or a reset, and only when sharing is on.
  - This covers `ide_bus`, early answers and the lane's register reads.
  - The bus observer isn't started. (The register table was turned off with sharing until dev.24.)
  - There's no IORDY fast path yet: the real drive's register accesses, and its data reads on `ide_bus` and early answers, wait for core 1's normal answer (step 2's "fast path" is still open). On the data lane its data reads aren't held.
  - **The lane (dev.6):** core 1 restarts `ide_data_in` when the real drive is selected, so the spare word it holds after our block can't go out on the real drive's first data read (above, *The bus programs*).
  - With sharing off, reads are as fast as before (6.51-6.53 MB/s against 6.44-6.45, [speed-log.md](speed-log.md)), once every `CORE1_RAM` function was aligned to 32 bytes. Without that, the new code moved the bus loop and DMA reads lost 2.5%.
- **The handshake as device 1** (`cable_handshake.h`, core 0's `serviceHandshake()` once a millisecond): it runs only with `device0 = external` and something of ours as device 1.
  - Core 1 counts RESET# releases (`g_reset_releases`). The device counts soft resets, and `g_command_starts` counts our commands.
  - After RESET#: DASP# at once, and PDIAG# 1 ms later. Both are held until our first command, or 30 s and 31 s.
  - After SRST or a diagnostic: PDIAG# again.
  - DASP# is the activity light's otherwise (`board::setPdiag`, open drain as DASP#).
  - At power-on the drive starts the handshake once core 0 has chosen its disk. If the PC released RESET# earlier than that, device 0 may already have looked for DASP# and found none. `S`'s sharing line gives `handshake_ms`, when that was, in ms from power-on (dev.6). On rev 0.4 (14 Dec): 98 ms after a restart with the test disk, 108 ms with an image from the card, both warm restarts; a cold power-on, with the card starting from off, is still to be measured, but has some 300 ms in hand.
- **On the board, without a second drive** (dev.6, 14 Dec): with `device0 = external`, `p` showed DASP# and PDIAG# asserted after start-up and both released about 30 s later, with no command from the host. With sharing off, speeds, slices 3-4 and a 20-minute soak were as dev.5's.
- **Not done:** device 0 behind a real device 1 (BSY held while sampling DASP#/PDIAG#), keeping `iordy_timer`/`iordy_check`/`bus_timing`'s figures to our own accesses, the IORDY fast path, and the rig with a real drive.

## The register table (dev.24)

The Packard Bell (a Pentium 200 with a PIIX) needs the table: it doesn't always wait for IORDY, and on early answers every start with Windows 95's own disk driver ended in corrupt files ([no-iordy.md](no-iordy.md)). So the table has to go quiet for the real drive, within the 400 ns ATA has the host wait after a Device write.

- **What drives the bus in table mode:** R0-R2 (the registers), D (IORDY at every register read, and DD at every data read, with junk outside a block), INTRQ (C's pin), and the busy Status the DMA writes after every Command, whoever it's for.
- **Going quiet:** `deviceWritten`, an interrupt of core 1's at every write, above all others. If the newest write selects the real drive, one store stops R0-R2 and D; then DD, IORDY and INTRQ are released. `publish` used to hold every interrupt off for over a microsecond: now only `writeArrived` (BASEPRI), as `deviceWritten` never touches the entries.
- **Coming back:** the entries are kept up to date all the while with our own drive's registers (`peekOurs`), and the state machines wait at their starts, so one store brings them back. Core 1's loop then drives INTRQ again.
- **What selects a device** (`table_rules::CableSelection`): Device's DEV bit, and device 0 after EXECUTE DEVICE DIAGNOSTIC or SRST. RESET# comes from core 1's loop (`syncSelection`), which has the last word once it has taken every write.
- **Time:** about 25 instructions to the store, some 270 ns with the interrupt's entry. Counted from the code, not measured.

**Not done:** as device 0 the drive still doesn't hold BSY after a reset while it looks for device 1 (DASP#, PDIAG#). A BIOS that asks device 1 as soon as device 0 is ready could find the real drive still busy.

## Where this stopped (28 Dec 2026)

For whoever picks this up: what was seen on the Packard Bell, what it does and doesn't show, and the next test.

**Don't start Windows with the two drives sharing the cable until the wrong bits below are explained.** Windows reads its own files the same way, and writes some of them back.

### The set-up
- The Packard Bell (Pentium 200, PIIX), PCB rev 0.4 (USB serial `43E893E2F823202C`) on 0.37.0-dev.24, branch `cable-sharing-table`.
- One ribbon: ours as device 0, the PC's own CD-ROM drive jumpered as slave. **Which connector each was on wasn't noted.**
- `device0 = P200NEW.IMG`, `device1 = external`, `register_table = on`, `iordy = on`, `isa = off`, `dma = off`.
- MS-DOS from the Windows 95 disk (F8, *Command prompt only*), with `OAKCDROM.SYS` and MSCDEX.

### What works
- The BIOS lists both drives. FreeDOS starts from `DOSBENCH.IMG` and HDDBENCH finishes: 3,018 commands, none failed.
- `DIR` of the disc, and a 61 MB file copied from it to C:.
- The whole MS-DOS session: 1,089,233 commands, none failed but the DEVICE RESET a hard disk refuses, one reset (power-on), no card dropouts.

### What doesn't: single wrong bits
`FC /B` on the 61 MB file, each run reading both files whole:

| Compared (first, second) | Run 1 | Run 2 | Run 3 |
|---|---|---|---|
| the disc, C:'s copy | `01CF4A66: 82 80` | none | `01CF4A66: 82 80`, `033233CA: 42 02` |
| C:'s copy, a second copy on C: | `033233CA: 02 42` | `033233CA: 02 42` | `01CF4A66: 82 80` |

**What this shows:**
- **The reads go wrong, not the stored files:** the same comparison gives different answers.
- **Our reads do:** the last three runs didn't read the disc at all.
- **The same two bytes each time,** in two copies at different places on the disk, so it isn't a spot on the card. The data around them seems to matter.
- **One bit is lost, 1 read as 0,** if the disc's values (82h and 42h, the same in every run) are right: DD1 in one, DD6 in the other. Both are in the middle of a sector (bytes 102 and 458, words 51 and 229), not at a block's edge, where a late hand-over between the drives would show.
- **It's rare:** 6 wrong bits in nine readings of the file, over a million sectors.

**What it doesn't show:**
- **Whether sharing causes it.** The same reads haven't been compared with the CD-ROM off the cable. Dev.23 on this PC had 0 bad in 13,021 and 20,226 sectors checked on the cable, too few to have found something this rare.
- **Whether the bit was wrong on the cable.** The observer's sector checks are off while sharing.
- Whether dev.24 differs from dev.23 here.

### A lead, not tested
Early answers drive DD0-15 at 8 mA, because on this same PC a line sometimes hadn't settled in time at 4 mA (0.23.13; there a 0 was read as 1). `ide_table.cpp` sets no drive strength, so the register table runs at the default, 4 mA, and the second drive adds load. Against it: stronger drive made the USB adapter's DMA noisier (0.17.1; [pcb-rev04.md](pcb-rev04.md) prefers damping, and the series resistors are still 0 ohms).

### Next, in this order
1. **The same comparison with the CD-ROM off the cable.** PC off, unplug the ribbon from the CD-ROM only, start in *Command prompt only*, then `FOR %A IN (1 2 3) DO FC /B C:\CDTEST\<file> C:\CDTEST\<second copy>`. No settings change, so only the cable differs. Both copies should still be in `C:\CDTEST`. Note which connector the board is on.
   - **Clean:** the second drive tips it over. Try the board on the ribbon's end connector, then DD's drive strength.
   - **Still wrong:** sharing isn't the cause, and this PC's normal use is affected too. Repeat on dev.23 with `device1 = none`.
2. **Look at the bytes around both places,** from the image on the card in the Mac: what the words before and after have in common.
3. **Let the observer check our sectors while only ours is being read,** to tell a bit wrong on the cable from one the PC read wrong.
4. Only when `FC` is clean over several runs: Windows, then the disc under Windows.
5. The owed checks through the USB adapter (speed with sharing off, then the recorded layout).

### Left as they are
- **The board and card are still set for sharing** with the Windows disk (above). To use the PC normally: CD-ROM off the ribbon, then `device1 = cdrom`, and dev.23.
- **Backup:** `P200NEW-20261228.IMG` in the Mac's `~/IDESynthBay-backups`, from before the first shared start with the Windows disk. SHA-256 `ec600511d0e7f34afeef6f9db71de7465c6d4cc3df5616565708fa1138441fe6`; its file system checked clean. The image on the card has only been used from MS-DOS since.
- **Logs** in `firmware/host/runs/` (not in git): `retro-20261228-p200-rev04-dev24-share-dosbench.log` and `...-share-dos-cdrom.log`.
