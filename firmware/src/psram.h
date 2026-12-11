// PCB rev 0.4's PSRAM (docs/pcb-rev04.md item 7, docs/rev04-plan.md 3): 8 MB
// of QSPI PSRAM (APS6404L) on the RP2350's second QSPI chip select, GPIO 47,
// sharing the flash's lines. Core 0 only.
//
// It sits behind the same QSPI interface and cache as the flash, so it stalls
// like flash: core 1 never touches it, and nothing the bus waits on reads it.
//
// For now only a pattern test (console `Q`): no data lives in it yet.
#pragma once

#include <cstddef>
#include <cstdint>

namespace psram {

// At start-up, after board::begin(). On rev 0.4 only: claims GPIO 47 as the
// QSPI's second chip select, reads the chip's ID and, if it answers, sets the
// interface's timing for it and makes it writable. Pauses core 1 and turns
// interrupts off for a few microseconds meanwhile (the flash can't be read
// while the interface is in direct mode). On other boards: nothing, GPIO 47
// is left alone.
void begin();

// Bytes found (0: none, or not rev 0.4); the ID bytes read (KGD 0x5D means
// the chip answered; EID gives the size).
size_t size();
uint8_t kgd();
uint8_t eid();
// "8192K", "none" (rev 0.4, no answer) or "off" (not rev 0.4).
void describe(char* out, size_t n);

// Console `Q`: starts the pattern test (after timing 1 MB each way), or stops
// it. Prints a PSRAM line each time.
void toggleTest();
// From housekeeping(): one chunk of the test, if it's running. About 4 KB,
// tens of microseconds, so the drive's fetches are served between.
void service();

// For `s`: psram, psram_test, psram_passes, psram_errors.
void printStats();

}  // namespace psram
