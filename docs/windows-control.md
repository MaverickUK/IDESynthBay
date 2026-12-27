# Controlling the drive from Windows (design)

Status: **design, nothing built** (27 Dec 2026).

A small program in Windows 95's system tray that changes the CD image, sets the CD volume and changes settings on IDE Synth Bay, over the IDE cable. No USB, network or driver needed on the PC.

## What it does

- **Tray menu:** the disc images on the SD card, the one in the drive ticked; *Eject*; *Volume*; *Settings*; *Exit*.
- **Volume:** a slider for the CD audio, separate from the sound card's mixer.
- **Status:** the disc, the track playing, firmware version, SD card state.
- **Settings:** a chosen few from `HDDSYNTH.INI` (below).

## How it reaches the board

The CD-ROM drive is the way in: Windows 95 lets a program send packet commands to it through ASPI (`WNASPI32.DLL` and `APIX.VXD`, both on the Packard Bell's disk). So it needs `device1 = cdrom` (or `device0 = cdrom`); with no CD-ROM drive there's no control.

One vendor command, opcode D0h, with a signature in the packet, so nothing else's stray D0h is taken for it:

| Function | Data | Does |
|---|---|---|
| Hello | in | protocol version, firmware version, what this board can do |
| Status | in | disc, audio state, volume, the last request's result |
| List discs | in | names of `.ISO` and `.CUE` files, a page at a time |
| Change disc | out | a name from the list, or eject: console `M`'s steps |
| Set volume | out | 0-255 each side |
| Get, set setting | in, out | the settings allowed below |

Core 1 checks the signature and hands the command to core 0, showing BSY meanwhile, as for a sector fetch. Core 0 answers from RAM; slow work (listing the card, changing the disc, writing the settings file) starts there and Status reports when it's done, so the hard disk is never held up behind it.

### New in the firmware

- **Data from the host to the CD-ROM** (a packet's data-out phase), on all the bus programs. The drive has none today. MODE SELECT needs the same, and is how Windows and games set the CD volume (refused now), so it comes first and is useful alone.
- A volume in `cd_audio::Player`, ramped so changes don't click.
- The vendor command.

## Settings, and what can go wrong

The board is the PC's hard disk: a wrong setting can leave it unable to boot, with no way to undo it from Windows.

- **Offered:** the disc at power-on (`cdrom`), CD volume at power-on, seek timing. More once each has been judged safe.
- **Never offered:** `device0`, `device1`, `register_table`, `dma`, `isa` and other bus settings. Those stay with the card in a computer, or the USB console.
- The firmware enforces the list, not just the program.
- A disc change while a program has files open on D: confuses that program, as pulling a real disc would. The menu won't change discs while the drive is locked (PREVENT REMOVAL) without asking.

## The program

- Plain C and the Win32 API, no C runtime, built on the Mac with mingw-w64 (`-march=pentium`, subsystem 4.0), so it needs no DLLs beyond Windows 95's own. A script checks its imports against the DLLs from a Windows 95 disk.
- **Getting it onto the PC:** a small ISO on the SD card, served as a disc.
- A DOS command-line version (change disc, volume) could follow, for games run outside Windows.

## Steps

1. Data-out for packets, MODE SELECT and the volume. **Done when** a program's own CD volume slider works on the Packard Bell.
2. The vendor command, tested on the Mac: unit tests, the simulator, and the USB adapter.
3. The tray program: discs, eject, volume, status. **Done when** a disc is changed from Windows and D: shows the new one.
4. Settings.

## Open questions

- Whether Windows 95 passes data-out and vendor opcodes through ASPI to an ATAPI drive unchanged: a small test program first, before step 2.
- Whether Explorer notices the new disc by itself, or needs telling.
