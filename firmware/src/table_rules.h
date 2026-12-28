// Two rules of the register table (docs/register-table.md), apart from its
// PIO and DMA so the native tests can check them. Pure C++; core 1, inlined.
#pragma once

#include <cstdint>

namespace table_rules {

// ---- Busy for a while after every command and block ------------------------------
//
// A host may read Status straight after a block's last word, and then wait for
// the interrupt that says the next block is ready. That read clears INTRQ. A
// real drive is still busy then, so it clears nothing; ours, with the next
// sectors already in RAM, could be ready within a microsecond, and the read
// cleared the new interrupt before the PC had taken it: both then waited for
// good (the Packard Bell, 27 Dec 2026: READ MULTIPLE stopped after one block).
// cfg::DATA_OUT_BSY_US is the same rule for blocks the host writes.
class BusyHold {
public:
    __attribute__((always_inline)) void start(uint32_t now_us) {
        since_us_ = now_us;
        on_ = true;
    }
    // Whether Status must still show BSY.
    __attribute__((always_inline)) bool holding(uint32_t now_us, uint32_t hold_us) {
        if (on_ && now_us - since_us_ >= hold_us) on_ = false;
        return on_;
    }

private:
    uint32_t since_us_ = 0;
    bool on_ = false;
};

// ---- Spare words after a data-in block -------------------------------------------
//
// The stream's DMA channel ends, and writes BSY to Status, once its last word
// is in D's 8-word FIFO: with one spare word after the block, 7 words before
// the host has read it all, when it no longer looks at Status. A block of 7
// words or fewer fitted whole, so BSY replaced DRQ before the host had read
// anything: Windows 95 found BSY at the interrupt and reset the CD-ROM for
// every 14-byte REQUEST SENSE (27 Dec 2026). A short block gets a FIFO's worth
// of spares, so the channel ends as the host takes its last word.
constexpr uint32_t FIFO_WORDS = 8;
__attribute__((always_inline)) constexpr uint32_t spareWords(uint32_t count) { return count <= FIFO_WORDS ? FIFO_WORDS : 1; }

// ---- A register written and read straight back -----------------------------------
//
// The table answers from what core 1 last published, a pass of its loop behind
// the host's writes. A host that writes a register and reads it back at once
// (OAKCDROM.SYS writes 55h to LBA Mid and drops the drive if it reads anything
// else, 27 Dec 2026) must see what it wrote, so an interrupt puts these
// writes in the table as they arrive.
//
// Which register a write sample (ide_table_write.pio's W) sets that reads back
// as written: 2-6 (Sector Count to Device), else 0. Not Error (written as
// Features), Status (written as Command), the data or the control block.
__attribute__((always_inline)) constexpr unsigned readsBack(uint32_t sample) {
    const unsigned address = (sample >> 16) & 0x1F;  // DA2-0, CS0#, CS1#: 16-23 is the command block
    return address >= 18 && address <= 22 ? address - 16 : 0;
}

// ---- How long that interrupt may stay --------------------------------------------
//
// After a register write it stays for the next, `hot` cycles after the last one.
// Only core 1's loop gives the device the writes and shows its Status, so a host
// that writes Device again and again until Status changes kept the interrupt
// there, and the loop out, for good: the Packard Bell's BIOS does, going from the
// CD-ROM to C: (28 Dec 2026: 32 s pauses at start-up, and MS-DOS frozen). So all
// its stays together get `budget` cycles, until the loop has taken every write.
// The interrupt uses begin, wrote, staying and end; the loop only caughtUp, one
// store, which the interrupt can't split.
class HotStay {
public:
    void setup(uint32_t hot, uint32_t budget) {
        hot_ = hot;
        budget_ = left_ = budget;
    }
    __attribute__((always_inline)) void caughtUp() { left_ = budget_; }
    __attribute__((always_inline)) void begin(uint32_t now) { began_ = last_ = now; }
    __attribute__((always_inline)) void wrote(uint32_t now) { last_ = now; }
    __attribute__((always_inline)) bool staying(uint32_t now) const { return now - last_ < hot_ && now - began_ < left_; }
    __attribute__((always_inline)) void end(uint32_t now) {
        const uint32_t used = now - began_;
        left_ = used < left_ ? left_ - used : 0;
    }

private:
    uint32_t hot_ = 0, budget_ = 0;
    volatile uint32_t left_ = 0;
    uint32_t began_ = 0, last_ = 0;
};

// ---- Sharing the cable with a real drive -------------------------------------------
//
// Which device the host has selected, from its writes as they arrive, so the
// table can go quiet before the real drive's first read (docs/cable-sharing.md).
// As the device model has it: Device's DEV bit, and device 0 after EXECUTE
// DEVICE DIAGNOSTIC or SRST released.
class CableSelection {
public:
    static constexpr uint8_t NONE = 2;  // `ours`: nothing of ours answers
    void setup(uint8_t ours) {
        ours_ = ours;
        srst_ = false;
        external_ = ours != 0;  // device 0 is selected at power-on
    }
    __attribute__((always_inline)) void wrote(uint32_t sample) {
        const unsigned address = (sample >> 16) & 0x1F;  // DA2-0, CS0#, CS1#
        if (address == 22) {
            select((sample >> 4) & 1);
        } else if (address == 23) {
            if ((sample & 0xFF) == 0x90) select(0);
        } else if (address == 14) {
            const bool srst = sample & 4;
            if (srst_ && !srst) select(0);
            srst_ = srst;
        }
    }
    // At once, for the interrupt's first step: whether `sample` is a Device write
    // that selects the real drive. `other` is others(): the bits a Device write
    // to it has, address and DEV (with nothing of ours, device 0's; device 1's
    // needn't be quick then, as the table never answers).
    static constexpr uint32_t DEVICE_BITS = 0x1Fu << 16 | 0x10;
    uint32_t others() const { return 22u << 16 | (ours_ == 0 ? 0x10u : 0u); }
    uint32_t mine() const { return ours_ == NONE ? ~0u : 22u << 16 | (ours_ == 0 ? 0u : 0x10u); }  // ~0: never matches
    __attribute__((always_inline)) static bool selects(uint32_t sample, uint32_t other) {
        return (sample & DEVICE_BITS) == other;
    }
    __attribute__((always_inline)) void set(bool external) { external_ = external; }
    __attribute__((always_inline)) bool external() const { return external_; }  // the real drive is selected

private:
    __attribute__((always_inline)) void select(uint8_t device) { external_ = device != ours_; }
    uint8_t ours_ = 0;
    bool srst_ = false;
    bool external_ = false;
};

}  // namespace table_rules
