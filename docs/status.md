# Status and testing

What works, the machines it has run on, and how fast it is. Back to the [README](../README.md).

## What works

A working IDE hard disk and CD-ROM drive, serving disk images and ISOs from a microSD card, on the IDE Synth Bay PCB and on the Olimex RP2350-PICO2-BB48 it was prototyped on. The latest release is on the [releases page](https://github.com/MaverickUK/IDESynthBay/releases).

- **It sets itself up:** by default the drive starts in its safest way of answering the bus, learns the PC it's in (an ISA card or not, a controller that waits for IORDY or not), and moves to the fastest way that PC can take, offering DMA once it knows the PC can use it. On the Athlon XP test PC, Windows 98 gets DMA on its first boot with no settings at all ([auto-bus.md](auto-bus.md)).
- **Transfer modes:** PIO 0-3 and multiword DMA 2, with block mode (READ/WRITE MULTIPLE, 8 sectors).
- **Settings:** few. `HDDSYNTH.INI` names the images ([settings.md](settings.md)); the geometry comes from the image's own partition table, so an image of an old drive boots with the BIOS on auto. Without a card it serves a small welcome disk.
- **Two drives on one cable:** a hard disk with a second disk, a folder or a CD-ROM drive (ISO, or a BIN/CUE's data track) as device 1 ([two-drives.md](two-drives.md), [atapi.md](atapi.md)).
- **The IDE Synth link:** the drive tells an [IDE Synth](https://github.com/MaverickUK/IDESynth) what it's doing and where the head goes, so the synth's seeks match the PC's. With `seek_timing = synth` the drive also runs at the pace of the drive the synth is playing, from a 1985 stepper to a 2005 7,200 rpm drive with its cache ([activity-link.md](activity-link.md)).
- **Checked on the cable:** the drive watches its own bus and checks every data word the host takes off it.
- **The SD card's high-speed mode** (the PCB): reads from the card twice as fast, on by default; it checks itself at every start and falls back by itself.

The listen-only build (`pio run -e bb48`) records every IDE register access it sees without driving any pin, for studying what a host does.

**Next:** PCB rev 0.4 (ordered: [pcb-rev04.md](pcb-rev04.md)), the Pentium 200 with the new defaults, and the Amiga's work merged. The full plan is in [plan.md](plan.md).

## Machines

| Machine | IDE controller | What ran | Result |
|---|---|---|---|
| USB-IDE adapters (JMicron; Innostor), from macOS and Windows | The adapter's | The rig's tests, partitioning and formatting, standby and wake; 10-hour soaks in PIO and DMA | Clean: 138 million sectors checked on the cable in the soaks, none bad |
| ICL HRA 386 (1992) | 16-bit ISA card, PIO 0 | MS-DOS 5 from a copy of its own disk; the benchmark and a soak; the CD-ROM as device 1 (7th Guest, Sam & Max) | Works, with `isa = on` and the IOCS16# wire |
| Pentium 200 | Intel PIIX, PIO 3 | Windows 95 from a copy of its own disk, with Windows' own disk driver | Works, with early answers (the PIIX ignores IORDY) |
| Evesham, Athlon XP 2000+ | On the motherboard, PIO 3 and DMA | MS-DOS and the benchmark; Doom from the CD-ROM; Windows 98 SE installed from its CD and run with DMA; the default settings learning the PC; the IDE Synth link | Works (Windows 98 needs `MaxPhysPage` with more than 512 MB of RAM) |
| Amiga 1200 | Gayle | Workbench from a whole CF card served as a split image; games from its second partition | Works on the development branch `amiga-1200` (register table, `iordy = off`); not yet released |

What each machine needed, and the dead ends: [retro-test.md](retro-test.md).

## Speeds

The best figures so far, in MB/s:

| Host | How | Read | Write |
|---|---|---|---|
| Evesham, MS-DOS benchmark | PIO 3, the data lane | **4.30** | 2.03 |
| Evesham, MS-DOS benchmark | PIO 3, early answers, block mode | 2.27 | 1.32 |
| ICL 386, MS-DOS benchmark | PIO 0, ISA card | 1.51 | 0.72 |
| USB-IDE adapter | PIO 3, the register table | 1.69 (Innostor: 2.40) | 1.78 (Innostor: 2.65) |
| USB-IDE adapter | Multiword DMA 2, an image on the card | 6.2-6.6 | 5.8-7.2 |
| USB-IDE adapter | Multiword DMA 2, the built-in test disk (RAM) | 7.70 | 13.9 |

Windows 98 SE on the Evesham, copying 200 MB from the CD-ROM to the hard disk:

| Mode | Time | Speed |
|---|---|---|
| PIO 3 | 4 min 20 s | 0.79 MB/s |
| Multiword DMA 2 | 1 min 16 s | 2.4 MB/s |
| Multiword DMA 2, the card in high-speed mode | **1 min 1 s** | **3.0 MB/s** |

Copying the `C:\WINDOWS` folder within C: (184 MB read and written), with the default settings (the drive learned the PC and offered DMA): 51 s, about 3.6 MB/s each way. With the IDE Synth's 2005 drive setting the pace (`seek_timing = synth`): 55 s, as that drive's cache allowed.

The SD card on its own (the PCB, 4-bit SDIO) reads 9.2 MB/s, or 17.7 in high-speed mode.

Through a USB adapter in PIO, the adapter sets the pace whatever the mode. The retro PCs' DOS figures come from the benchmark image, through the BIOS. Every measurement, with its setup: [speed-log.md](speed-log.md).

## The benchmark image

[tools/bench-image](../firmware/tools/bench-image) builds `DOSBENCH.IMG`, a 128 MB disk that boots FreeDOS and runs `HDDBENCH`: sequential and random reads and writes through the BIOS, a check of every sector it reads, and a soak. It runs the same way on any 386 or later, so results compare directly between machines.

## Known issues

Status reads can be held past ATA's 1,250 ns (all waited for by the hosts tried); the IORDY watchdog for ISA cards can release IORDY mid-read on a fast ISA host (the fix waits for PCB rev 0.4); macOS can't read a CD-ROM's whole device. The details are in [retro-test.md](retro-test.md), [atapi.md](atapi.md) and the [changelog](CHANGELOG.md).
