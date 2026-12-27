# History

From a dev board on a breadboard to a PCB of its own. Back to the [README](../README.md).

## The names

It started as **HDD Synth Pro**: an HDD Synth that *is* the drive rather than one that listens to it. It became **IDE Synth Bay** once it served CD-ROM drives as well as hard disks. The firmware's own messages and file names keep the first name, so existing setups and tools keep working. The drive called itself `HDDSYNTH PROTO` until 0.37.0-dev.7, and `IDE Synth Bay` since.

The logo? "BAY" is meant to be an IDE cable, with pin 1 being red :)

## Prototyping

The proof of concept ran on an Olimex RP2350-PICO2-BB48, a dev board that brings out every GPIO line of the RP2350B, wired by hand to an IDE cable.

<img src="../media/prototype1.jpg" alt="The BB48 wired to an IDE cable">

<img src="../media/prototype2.jpg" alt="The prototype's wiring, close up">

On 24 October 2026 a computer took it for a real drive for the first time, through a USB-IDE adapter: macOS formatted it, and a file written to it read back.

<img src="../media/success1.jpg" alt="macOS Disk Utility erasing the HDDSYNTH PROTO drive">

<img src="../media/success2.jpg" alt="HELLO.TXT read back from the drive: Hello from HDDSynthPro, an RP2350 pretending to be an IDE drive">

From there it grew in thin slices ([plan.md](plan.md)): reads, writes, standby, DMA, a second drive, the CD-ROM, and then its own PCB ([pcb-bringup.md](pcb-bringup.md)).
