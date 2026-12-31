<p align="center">
  <img src="media/IDESynthBay_animated.gif" alt="IDE Synth Bay logo" width="360">
</p>

<h3 align="center">An IDE hard disk and CD-ROM drive for retro PCs, served from a microSD card.</h3>

<p align="center">
  <a href="https://github.com/MaverickUK/IDESynthBay/actions/workflows/build.yml"><img src="https://github.com/MaverickUK/IDESynthBay/actions/workflows/build.yml/badge.svg?branch=main" alt="Build and test"></a>
  <a href="https://github.com/MaverickUK/IDESynthBay/releases"><img src="https://img.shields.io/github/v/release/MaverickUK/IDESynthBay?include_prereleases&sort=semver" alt="Release"></a>
</p>

**Status:** working in real PCs, from a 1992 ICL 386 to an Athlon XP running Windows 98 with DMA and through USB-IDE adapters. It runs on its own PCB, waiting for rev 0.4 hardware to arrive. Formerly HDD Synth Pro. [Status and testing](docs/status.md).

<p align="center">
  <a href="https://www.youtube.com/watch?v=zfi9sqArZKw">
    <img src="https://img.youtube.com/vi/zfi9sqArZKw/maxresdefault.jpg" alt="IDE Synth Bay demonstration video" width="640">
  </a>
</p>

## Features

- **It is the drive:** an RP2350 connects over the IDE cable and emulates a hard drive(s) and/or optical drive through ISOs and BIN/CUEs from a microSD card. No mechanical drive needed.
- **Sets itself up:** it learns the PC it's in (an ISA card or PCI, a controller that waits for the drive or not) and moves to the fastest way that PC can take, DMA included. The geometry comes from the image, so the BIOS can stay on auto.
- **From the 386 to Windows 98:** PIO modes 0-3 and multiword DMA 2, two drives on one cable, CD-ROM discs swapped from the PC with [SynthMinder](https://github.com/MaverickUK/SynthMinder).
- **Sounds like the drive it replaces:** it tells an [IDE Synth](https://github.com/MaverickUK/IDESynth) exactly what it's doing and where the head goes and can even slow itself to run at the speed of a specific hard drive.

## How it works

![How the IDE Synth Bay works: one core of its RP2350 answers the PC over the IDE cable while the other fetches from disk images and CD-ROM discs on a microSD card. It starts with safe answers and moves to a fast lane and DMA once it has learned that the PC isn't using an ISA card and waits when asked; the ICL 386, Pentium 200 and Amiga 1200 are set by hand](docs/how-it-works.svg)

More detail: [how it learns the PC](docs/auto-bus.md), and [which settings suit which computer](docs/settings.md).

## Quick start

1. **Flash the firmware:** hold **BOOTSEL** while plugging the board into USB, then copy `.uf2` (or `-bb48-drive-` on the BB48 prototype) from the [latest release](https://github.com/MaverickUK/IDESynthBay/releases/latest) onto the `RP2350` drive.
2. **Make a card:** copy a disk image named `HDDSYNTH.IMG` to the root of a microSD card (FAT16, FAT32 or exFAT). An image is a raw copy of a whole hard disk. Without one, the drive serves a small welcome disk that explains the rest.
3. **Fit it:** plug it into the PC's IDE cable as you would a hard disk, with the PC off.
4. **Turn the PC on:** set the BIOS's drive type to auto, and the PC boots from the image. To add a CD-ROM drive or change anything else, edit `HDDSYNTH.INI` on the card ([settings](docs/settings.md)).

## Documentation

| Page | What it covers |
|---|---|
| [Settings](docs/settings.md) | `HDDSYNTH.INI`: the images, a second drive, the CD-ROM, and which settings suit which PC |
| [Status and testing](docs/status.md) | What works, every machine it has run on, speeds, known issues |
| [Retro PCs](docs/retro-test.md) | What each machine needed, and the dead ends |
| [Choosing the bus program](docs/auto-bus.md) | How the drive learns the PC and picks its fastest way of answering |
| [Two drives](docs/two-drives.md) and [the CD-ROM](docs/atapi.md) | Device 1, ISOs, BIN/CUE, swapping discs |
| [The IDE Synth link](docs/activity-link.md) | What the drive tells the synth, and seek timing |
| [SynthWifi](docs/synthwifi.md) | Changing discs and settings from a phone, with SynthWifi in the synth's place |
| [The PCB](docs/pcb.html) | The board, its bring-up and [rev 0.4](docs/pcb-rev04.md) |
| [Building and testing](docs/building.md) | The builds, the tests, the rig, and the deeper technical pages |
| [History](docs/history.md) | From a dev board on a breadboard to a PCB, and the names along the way |
| [Changelog](docs/CHANGELOG.md) | Every release, with its measurements |

## The Synth family

<p align="center">
  <img src="media/SynthFamily_readme_active_smooth.gif" alt="The Synth family: the FDD Synth Duo, the IDE Synth Bay and the IDE Synth on the hardware side, linked by the floppy cable, the IDE bus and the Synth Link; SynthMinder and GameMinder in DOS on the software side" width="720">
</p>

- [IDE Synth](https://github.com/MaverickUK/IDESynth): plays the sound of hard drives and optical drives, real drives sampled or modelled from physics, in step with the Bay
- **IDE Synth Bay** (this one): an IDE hard disk and CD-ROM drive served from a microSD card, telling the IDE Synth exactly what it does
- [FDD Synth Duo](https://github.com/MaverickUK/FDDSynthDuo): two floppy drives served from a microSD card, with real drive sounds
- [SynthMinder](https://github.com/MaverickUK/SynthMinder): the synth controller for DOS, changing discs, sound packs and the volume from the PC they're fitted to
- [GameMinder](https://github.com/MaverickUK/GameMinder): the games launcher for DOS, which browses, launches and keeps track of your DOS games

## Licence and credits

IDE Synth Bay is free software, under the [GNU General Public License, version 3](LICENSE), as is the [IDE Synth](https://github.com/MaverickUK/IDESynth)'s firmware. You can use, study, change and share it; if you share a changed version, it must be under the same licence, with its source.

The benchmark image's build downloads [FreeDOS](https://www.freedos.org/), which is GPL too; FreeDOS isn't stored in this repository.
