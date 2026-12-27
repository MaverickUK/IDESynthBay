# Controlling the drive from Windows (design)

Status: **step 1 done** (0.37.0-dev.13). Windows 95 passes our commands through unchanged (`ISBPROBE.EXE`, 0.37.0-dev.14). **Steps 2 and 3 work on the Packard Bell** (0.37.0-dev.15), but for the volume slider's effect on music, not yet heard. Step 4, the settings, is next.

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
| 0 Hello | in | protocol version, firmware version, what this board can do |
| 1 Check | out | whether a known pattern arrives whole (`ISBPROBE.EXE`) |
| 2 Status | in | disc, audio state, volume, SD card, the last disc change's result |
| 3 List discs | in | names of `.ISO` and `.CUE` files, a page at a time |
| 4 Refresh | none | reads the card's folder again; List says when it's in |
| 5 Change disc | out | a name from the list, `tools`, or `none` to eject: console `M`'s steps |
| 6 Set volume | none | the master volume, 0-255, in the packet; on top of the one programs set |
| Get, set setting | in, out | the settings allowed below (not written yet) |

The layouts are in `src/mmc.h`, `src/bay_control.cpp` and `src/disc_list.h`.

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
- A disc change while a program has files open on D: confuses that program, as pulling a real disc would. The drive doesn't track locking (PREVENT REMOVAL), so the menu doesn't warn yet.

## The program

- Plain C and the Win32 API, no C runtime, built on the Mac with mingw-w64 (`-march=pentium`, subsystem 4.0), so it needs no DLLs beyond Windows 95's own. A script checks its imports against the DLLs from a Windows 95 disk.
- **Getting it onto the PC:** the tools disc, a small CD built into the firmware (`cdrom = tools`, console `M tools`).
- A DOS command-line version (change disc, volume) could follow, for games run outside Windows.

## Steps

1. Data-out for packets, MODE SELECT and the volume. **Done when** a program's own CD volume slider works on the Packard Bell.
2. The vendor command, tested on the Mac: unit tests, the simulator, and the USB adapter.
3. The tray program: discs, eject, volume, status. **Done when** a disc is changed from Windows and D: shows the new one.
4. Settings.

## Questions

None. Answered on the Packard Bell with 0.37.0-dev.14: Windows 95 passes data-out and vendor opcodes through ASPI unchanged, and Explorer notices a new disc by itself.
