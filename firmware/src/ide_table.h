// The register table (docs/register-table.md): a bus program that answers
// every read from values core 1 keeps in the PIO's FIFO registers, so no read
// waits for core 1. ide_table.pio (the read side, owning DD and IORDY) and
// ide_table_write.pio (the write side, beside bus_observer), with the DMA
// channels between them. Console `P t`. A hard disk, a
// CD-ROM or both, without DMA.
#pragma once

#include <Arduino.h>

#include <cstdint>

namespace ide_table {

// The bus pins, the read side's four state machines, the write side's three
// and their DMA channels. In place of ide_bus::begin(); INTRQ is set up as
// ide_bus leaves it (ide_bus::updateIntrq drives it). `iordy` false (`iordy =
// off`, an Amiga 1200): IORDY is never driven, only pulled up weakly.
void begin(bool iordy);

// Sharing the cable with a real drive (docs/cable-sharing.md): ours answers
// only as device `ours` (0, 1, or 2 for nothing). Before begin().
void share(uint8_t ours);
extern bool sharing_on;  // share()'s, for core 1's loop to test inline
// The write side's PIO block, claimed by begin() (pio_plan's table_write).
bool running();
// Once bus_observer has started: core 1 reads Status reads from its ring.
void attachObserver();

// ---- Core 1 ------------------------------------------------------------------

// The register image: what each read address answers, as R0-R2's entries
// hold it (bits 0-7 the value, 16-31 which DD lines to drive); publish adds
// each entry's address (bits 8-15).
// An entry's bits 16-31, which DD lines to drive: DD0-7 only. The registers are
// 8 bits, and a drive leaves DD8-15 to the host's pulls.
constexpr uint32_t DRIVE = 0x00FF0000;
struct Image {
    uint32_t error = 0, sector_count = 0, lba_low = 0, lba_mid = 0, lba_high = 0, device = 0, status = 0;
};
// Into the entries, Status (and Alternate Status) last, and as BSY while a
// busy write the DMA made isn't yet accounted for (the busy rule).
void publish(const Image& image);

// Sharing: the device model's view of the selection, once core 1 has given it
// every write (it knows of resets, which the interrupt doesn't). Returns true
// if ours has been selected since the last call: INTRQ is then to be driven
// again.
bool syncSelection(bool external);

// The next write from W's ring (the sample as ide_bus's write samples read).
bool popWrite(uint32_t& sample);
// bus_observer's ring, in order: its absolute position now, and whether a
// Status read (which acknowledges the interrupt) came at or after `since`.
uint32_t observerPosition();
bool statusReadSince(uint32_t since);

// C's busy write: armed for the next Command write. Core 1 re-arms it once
// it has taken that command from W's ring.
// Console V: off the bus until restart().
void stop();
void restart();
void armCommandBusy();
// As RESET# is released: writes from before it dropped, and C armed again if a
// glitch had set it off. Before the next publish.
void afterReset();
// INTRQ (R1 lowers it as Status is answered): set when the device's interrupt changes.
uint32_t intrqRises();  // times core 1 drove INTRQ high (tableIntrq calls setIntrq only on a change)
void setIntrq(bool asserted, bool driven);  // fired, and the command not yet taken

// A data-in block: the DMA stream into D's FIFO under way (its completion
// starts the busy write). Before publishing DRQ.
void startDataIn(const uint16_t* words, uint16_t count);
bool dataInActive();
bool dataInDone();   // the host has read the last word
void stopDataIn();   // done, or cut short

// A data-out block: WD's channel writes `count` words to `dest`, then the
// busy write. Before publishing DRQ.
void startDataOut(uint16_t* dest, uint16_t count);
bool dataOutActive();
bool dataOutDone();
void stopDataOut();

// For `s`: busy writes made, and blocks.
uint32_t blocksIn();
uint32_t blocksOut();
// Status reads that found the drive busy (hosts that check it straight after a
// block or a command, which the busy hold is for).
uint32_t busyStatusReads();
// Console `R`, core 0: the last writes and reads on the bus, and C.
void printState(Print& out);

}  // namespace ide_table
