// The write-back cache on the drive (docs/write-back.md): with
// `write_back = on`, device 0's image sits behind write_back::Disk
// (write_back.h), its sectors in RAM (any board) or, with
// `write_back_psram = on`, in rev 0.4's PSRAM. Core 0 only.
#pragma once

#include "block_source.h"

namespace write_back_drive {

// At boot, once device 0's image is open and device 1 chosen: the cache in
// front of `image` if `on`, in the PSRAM if `in_psram` (and it's there),
// else in as much RAM as the heap can spare; else `image` itself, with the
// reason in state().
BlockSource* wrap(BlockSource& image, bool on, bool in_psram);
// `S`'s CONFIG write_back line.
void printConfig();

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

// For `s`: write_back, wb_where, wb_slots, wb_dirty, wb_max, wb_cached, wb_rewrites, wb_hits,
// wb_written, wb_runs, wb_through, wb_errors.
void printStats();

}  // namespace write_back_drive
