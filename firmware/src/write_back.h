// A write-back cache in front of a disk (docs/write-back.md): writes are kept
// in a sector store (rev 0.4's PSRAM) and acknowledged at once, then written
// to the disk underneath later, oldest first, in runs. Core 0 only. Pure C++:
// host-tested in test/native/test_write_back.cpp.
//
// The cache holds only sectors not yet written to the disk ("dirty"); it is
// not a read cache. Reads look in it first, so the host always reads back
// what it wrote.
//
// Its slots are a ring in the order sectors were first written: the oldest
// at head_, the next free at the tail. A sector written again while still in
// the cache is overwritten in its slot, keeping its place (so it goes out no
// later than it would have). An index from LBA to slot (open addressing,
// linear probing) finds them.
//
// service() (on a quiet host or an old head) drains a sector at a time while
// the disk says it can take one without waiting (writeReady), so a stall
// never holds core 0. flush() writes runs (drainRun: the head and the slots
// after it whose LBAs follow on, up to the staging buffer's size, in one call
// to the disk's writeRun), waiting as long as it takes. A write that finds
// the cache full goes straight to the disk.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

#include "block_source.h"
#include "core1_ram.h"

namespace write_back {

// Where the cached sectors' data lives: slot n holds one sector.
class SectorStore {
public:
    virtual ~SectorStore() = default;
    virtual void put(uint32_t slot, const uint16_t words[256]) = 0;
    virtual void get(uint32_t slot, uint16_t words[256]) = 0;
};

// When to drain without being asked.
struct Policy {
    // The host has neither read nor written for this long: a gap between its
    // commands. 50 ms (wb.1-wb.4) was never reached by a host writing at a
    // steady pace (64 KB every 22 ms, a retro PC's 3 MB/s), so the cache
    // filled once and then every write went to the card (12 Dec 2026). A
    // long copy's gaps (about 0.6 ms between commands) stay under it.
    uint32_t quiet_ms = 3;
    // Sectors written to the disk per service() call at most (32: about 2 ms
    // of the card's time, during which core 0 serves no fetches).
    uint32_t drain_sectors = 32;
    // Only in the host's pauses (or by age). Tried in 0.37.0-dev.3 and
    // undone: draining up to 8 sectors a call while the host was busy, once
    // half full. It didn't help at 6 MB/s (core 0's time, not the drain
    // rule, is the limit there: docs/write-back.md) and cost RAM's bursts
    // (192 KB at 10.3 MB/s, against 13.2).
    uint32_t max_age_ms = 1000; // or the oldest cached write is this old
};

// RAM the cache needs besides the store, from the caller (the drive takes it
// from the heap, only when the cache is on).
struct Memory {
    uint32_t slots;           // sectors the store holds, at most 32,768
    uint32_t* slot_lba;       // slots entries
    uint32_t* slot_ms;        // slots entries: when each was first written
    uint16_t* index;          // indexSize(slots) entries
    uint16_t* staging;        // run_max * 256 words: a run on its way to the disk
    uint32_t run_max;         // sectors per run
};
// The index's size: a power of two, at least twice the slots.
inline uint32_t indexSize(uint32_t slots) {
    uint32_t n = 1;
    while (n < 2 * slots) n <<= 1;
    return n;
}
// Bytes of RAM a cache of `slots`, with runs of `run_max`, needs.
inline size_t ramBytes(uint32_t slots, uint32_t run_max) {
    return slots * 8u + indexSize(slots) * 2u + run_max * 512u;
}

class Disk : public BlockSource {
public:
    Disk(BlockSource& base, SectorStore& store, const Memory& mem, Policy policy = {})
        : base_(base), store_(store), mem_(mem), policy_(policy), mask_(indexSize(mem.slots) - 1) {
        std::memset(mem_.index, 0, indexSize(mem_.slots) * sizeof(uint16_t));
    }

    uint32_t sectors() const override { return base_.sectors(); }

    CORE0_RAM bool read(uint32_t lba, uint16_t words[256]) override {
        ++accesses_;
        int32_t slot = find(lba);
        if (slot < 0) return base_.read(lba, words);
        store_.get(uint32_t(slot), words);
        ++read_hits_;
        return true;
    }

    CORE0_RAM bool write(uint32_t lba, const uint16_t words[256]) override {
        ++accesses_;
        if (lba >= sectors()) return false;
        int32_t slot = find(lba);
        if (slot >= 0) {  // still in the cache: overwrite it where it is
            store_.put(uint32_t(slot), words);
            ++rewrites_;
            return true;
        }
        // Full: this sector straight to the disk, as with no cache. Safe, as
        // it isn't cached (nothing older of it waits), and for a long stream
        // much faster than making room: the disk then writes while the host
        // sends the next sector (write-behind), where draining a run first
        // made the host wait for the copy out of the store and the disk's
        // write both (48 MB sequential: 4.4 MB/s against 7.9 uncached, 12
        // Dec 2026). What's cached goes out when the host is quiet or by age.
        if (count_ == mem_.slots) return writeThrough(lba, words);
        uint32_t tail = (head_ + count_) % mem_.slots;
        store_.put(tail, words);
        mem_.slot_lba[tail] = lba;
        mem_.slot_ms[tail] = now_ms_;
        insert(lba, tail);
        ++count_;
        ++cached_;
        if (count_ > max_count_) max_count_ = count_;
        return true;
    }

    // Everything cached to the disk, then the disk's own flush. False, and
    // what's left kept, if the disk refuses a write.
    bool flush() override {
        while (count_)
            if (!drainRun()) return false;
        return base_.flush();
    }

    // From the drive's housekeeping, about once a millisecond: drains one run
    // if the host has gone quiet or the oldest write is old enough. Returns
    // true if it tried (whether or not the disk took it).
    bool service(uint32_t now_ms) {
        now_ms_ = now_ms;
        if (accesses_ != seen_accesses_) {
            seen_accesses_ = accesses_;
            last_access_ms_ = now_ms;
        }
        // Writes going straight to the disk since the last call: the host is
        // streaming past a full cache. Then only a quiet host drains it: a
        // run drained by age in the middle broke the disk's sequential
        // writing (48 MB: 6.3 MB/s against 7.9 uncached, 12 Dec 2026), so
        // the oldest writes can wait longer than max_age_ms meanwhile.
        bool streaming = through_ != seen_through_;
        seen_through_ = through_;
        if (!count_) return false;
        bool quiet = uint32_t(now_ms - last_access_ms_) >= policy_.quiet_ms;
        bool old = !streaming && uint32_t(now_ms - mem_.slot_ms[head_]) >= policy_.max_age_ms;
        if (!quiet && !old) return false;
        const uint32_t most = policy_.drain_sectors;
        // After a refusal, try again only now and then: the card may be out.
        if (failing_ && uint32_t(now_ms - last_failure_ms_) < RETRY_MS) return false;
        // A sector at a time, while the disk can take one without waiting:
        // in a stall, nothing here waits on it, so the host's writes go on
        // into the cache (wb.5 drained a run at a time and waited out any
        // stall in the middle, holding the host's next write up behind it).
        // Consecutive sectors keep the card's multi-block write open, so
        // this costs the card nothing against one write of the run.
        uint32_t n = 0;
        while (count_ && n < most) {
            if (!base_.writeReady()) {
                ++busy_;
                break;
            }
            if (!drainOne()) return true;
            ++n;
        }
        return n > 0;
    }

    // Writes the oldest cached sector to the disk. False if it refused.
    bool drainOne() {
        const uint32_t lba = mem_.slot_lba[head_];
        store_.get(head_, mem_.staging);
        if (!base_.write(lba, mem_.staging)) {
            noteFailure(lba);
            return false;
        }
        failing_ = false;
        remove(lba);
        head_ = (head_ + 1) % mem_.slots;
        --count_;
        ++written_;
        return true;
    }

    // Writes the run at the head to the disk: the head's sector and those
    // after it in the ring whose LBAs follow on. False if the disk refused
    // it (the run stays cached) or there was nothing to write.
    bool drainRun() {
        if (!count_) return false;
        const uint32_t lba0 = mem_.slot_lba[head_];
        uint32_t n = 0;
        while (n < mem_.run_max && n < count_) {
            uint32_t slot = (head_ + n) % mem_.slots;
            if (n && (slot == 0 || mem_.slot_lba[slot] != lba0 + n)) break;  // a wrap, or not the next LBA
            store_.get(slot, mem_.staging + size_t(n) * 256);
            ++n;
        }
        if (!base_.writeRun(lba0, n, mem_.staging)) {
            noteFailure(lba0);
            return false;
        }
        failing_ = false;
        for (uint32_t i = 0; i < n; ++i) remove(lba0 + i);
        head_ = (head_ + n) % mem_.slots;
        count_ -= n;
        written_ += n;
        ++runs_;
        return true;
    }

    // For `s`.
    uint32_t slots() const { return mem_.slots; }
    uint32_t cachedNow() const { return count_; }       // sectors waiting for the disk
    uint32_t maxCached() const { return max_count_; }
    uint32_t cached() const { return cached_; }         // writes taken into the cache
    uint32_t rewrites() const { return rewrites_; }     // writes to a sector still cached
    uint32_t readHits() const { return read_hits_; }    // reads answered from the cache
    uint32_t written() const { return written_; }       // sectors written to the disk
    uint32_t runs() const { return runs_; }             // runs written by flush()
    uint32_t busy() const { return busy_; }             // drains stopped: the disk was busy (a stall)
    uint32_t errors() const { return errors_; }         // runs the disk refused
    uint32_t throughWrites() const { return through_; } // written straight to the disk: the cache was full
    bool failing() const { return failing_; }
    uint32_t firstErrorLba() const { return first_error_lba_; }
    // How long the oldest cached write has waited, in ms (0 if none).
    uint32_t oldestAgeMs() const { return count_ ? uint32_t(now_ms_ - mem_.slot_ms[head_]) : 0; }

    static constexpr uint32_t RETRY_MS = 500;

private:
    static uint32_t hashOf(uint32_t lba) { return lba * 2654435761u; }

    // The slot holding `lba`, or -1.
    CORE0_RAM int32_t find(uint32_t lba) const {
        for (uint32_t i = hashOf(lba) & mask_;; i = (i + 1) & mask_) {
            uint16_t e = mem_.index[i];
            if (!e) return -1;
            if (mem_.slot_lba[e - 1] == lba) return int32_t(e - 1);
        }
    }

    CORE0_RAM void insert(uint32_t lba, uint32_t slot) {
        uint32_t i = hashOf(lba) & mask_;
        while (mem_.index[i]) i = (i + 1) & mask_;
        mem_.index[i] = uint16_t(slot + 1);
    }

    // Removes `lba` from the index, shifting back the entries after it that
    // would otherwise be cut off from their home (linear probing's deletion).
    void remove(uint32_t lba) {
        uint32_t i = hashOf(lba) & mask_;
        while (mem_.index[i] && mem_.slot_lba[mem_.index[i] - 1] != lba) i = (i + 1) & mask_;
        if (!mem_.index[i]) return;
        uint32_t hole = i;
        for (uint32_t j = (hole + 1) & mask_; mem_.index[j]; j = (j + 1) & mask_) {
            uint32_t home = hashOf(mem_.slot_lba[mem_.index[j] - 1]) & mask_;
            // Move j into the hole unless its home lies (cyclically) after the hole, up to j.
            bool home_after_hole = hole <= j ? (home > hole && home <= j) : (home > hole || home <= j);
            if (!home_after_hole) {
                mem_.index[hole] = mem_.index[j];
                hole = j;
            }
        }
        mem_.index[hole] = 0;
    }

    void noteFailure(uint32_t lba) {
        ++errors_;
        if (!failing_) first_error_lba_ = lba;
        failing_ = true;
        last_failure_ms_ = now_ms_;
    }

    // No room: this sector straight to the disk (it isn't cached, so nothing
    // older of it can be overtaken).
    CORE0_RAM bool writeThrough(uint32_t lba, const uint16_t words[256]) {
        ++through_;
        return base_.write(lba, words);
    }

    BlockSource& base_;
    SectorStore& store_;
    Memory mem_;
    Policy policy_;
    uint32_t mask_;
    uint32_t head_ = 0, count_ = 0;
    uint32_t now_ms_ = 0, last_access_ms_ = 0;
    uint32_t accesses_ = 0, seen_accesses_ = 0;
    bool failing_ = false;
    uint32_t last_failure_ms_ = 0, first_error_lba_ = 0;
    uint32_t max_count_ = 0, cached_ = 0, rewrites_ = 0, read_hits_ = 0, written_ = 0, runs_ = 0;
    uint32_t errors_ = 0, through_ = 0, seen_through_ = 0, busy_ = 0;
};

}  // namespace write_back
