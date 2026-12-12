// The write-back cache on the drive (docs/write-back.md): with
// `write_back = on` on PCB rev 0.4, device 0's image sits behind
// write_back::Disk (write_back.h), its sectors in the PSRAM. Core 0 only.
#pragma once

#include "block_source.h"

namespace write_back_drive {

// At boot, once device 0's image is open: the cache in front of `image` if
// `on` and the PSRAM is there (and the heap has its 64 KB), else `image`
// itself. Says why not in `why` (for `S`'s CONFIG line).
BlockSource* wrap(BlockSource& image, bool on);

// Whether it's in use, and why not ("off", "no PSRAM", "no RAM", "not an image").
bool active();
const char* state();
void setState(const char* why);

// From housekeeping(): drains a run when the host is quiet or the oldest
// write is old; prints a WRITEBACK line when the card refuses a run or takes
// them again.
void service();

// Everything cached onto the card: before the firmware restarts itself (`!`,
// `J`, `T`, `P`, `b`), and before `G` writes the bench image behind its
// back. Prints what was written, or what was lost.
void flushNow();

// For `s`: write_back, wb_dirty, wb_max, wb_cached, wb_rewrites, wb_hits,
// wb_written, wb_runs, wb_full_waits, wb_through, wb_errors.
void printStats();

}  // namespace write_back_drive
