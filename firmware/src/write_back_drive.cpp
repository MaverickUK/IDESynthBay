// The write-back cache on the drive: write_back_drive.h.
#include "write_back_drive.h"

#include <Arduino.h>

#include <cstdlib>
#include <new>

#include "heap_limit.h"
#include "psram.h"
#include "write_back.h"

namespace write_back_drive {

// 4,096 sectors (2 MB of the 8): enough for the host to write for a few
// hundred milliseconds at full speed while the card catches up. Runs of up to
// 32 sectors (16 KB) to the card, which it writes about as fast as 64 KB.
constexpr uint32_t SLOTS = 4096;
constexpr uint32_t RUN_MAX = 32;
// What the heap keeps free after the cache's RAM (Print::printf allocates).
constexpr size_t HEAP_KEEP = 16 * 1024;

// The sectors in the PSRAM's first 2 MB, uncached. Word by word, from RAM:
// memcpy is in flash, and this runs for every sector the host writes.
class PsramStore : public write_back::SectorStore {
public:
    explicit PsramStore(volatile uint32_t* base) : base_(base) {}
    CORE0_RAM void put(uint32_t slot, const uint16_t words[256]) override {
        volatile uint32_t* dst = base_ + slot * 128u;
        const uint32_t* src = reinterpret_cast<const uint32_t*>(words);
        for (uint32_t i = 0; i < 128; ++i) dst[i] = src[i];
    }
    CORE0_RAM void get(uint32_t slot, uint16_t words[256]) override {
        const volatile uint32_t* src = base_ + slot * 128u;
        uint32_t* dst = reinterpret_cast<uint32_t*>(words);
        for (uint32_t i = 0; i < 128; ++i) dst[i] = src[i];
    }

private:
    volatile uint32_t* base_;
};
// (Outside the anonymous namespace: its inline CORE0_RAM functions then go
// in the section as write_back.h's do, or GCC reports a section conflict.)

namespace {

write_back::Disk* s_disk = nullptr;
const char* s_state = "off";
bool s_was_failing = false;

}  // namespace

BlockSource* wrap(BlockSource& image, bool on) {
    if (!on) return &image;
    volatile uint32_t* base = psram::uncached();
    if (!base || psram::size() < SLOTS * 512u) {
        s_state = "no PSRAM";
        return &image;
    }
    size_t bytes = write_back::ramBytes(SLOTS, RUN_MAX);
    if (heapFree() < bytes + HEAP_KEEP) {
        s_state = "no RAM";
        return &image;
    }
    // Taken for good: the cache lasts until the next restart. All 4-byte
    // aligned (malloc's is, and each part is a multiple of 4 bytes).
    auto* ram = static_cast<uint8_t*>(std::malloc(bytes));
    if (!ram) {
        s_state = "no RAM";
        return &image;
    }
    write_back::Memory mem{};
    mem.slots = SLOTS;
    mem.run_max = RUN_MAX;
    mem.slot_lba = reinterpret_cast<uint32_t*>(ram);
    mem.slot_ms = mem.slot_lba + SLOTS;
    mem.staging = reinterpret_cast<uint16_t*>(mem.slot_ms + SLOTS);
    mem.index = mem.staging + RUN_MAX * 256;
    static PsramStore store(base);
    static write_back::Disk disk(image, store, mem);
    s_disk = &disk;
    s_state = "on";
    psram::reserve("the write-back cache");
    return s_disk;
}

bool active() { return s_disk != nullptr; }
const char* state() { return s_state; }
void setState(const char* why) {
    if (!s_disk) s_state = why;
}

void service() {
    if (!s_disk) return;
    if (!s_disk->service(millis())) return;
    if (s_disk->failing() != s_was_failing) {
        s_was_failing = s_disk->failing();
        if (s_was_failing)
            Serial.printf("WRITEBACK card refused lba=%lu: %lu sectors kept, retried every %lu ms\n",
                          (unsigned long)s_disk->firstErrorLba(), (unsigned long)s_disk->cachedNow(),
                          (unsigned long)write_back::Disk::RETRY_MS);
        else
            Serial.printf("WRITEBACK card takes writes again: %lu sectors waiting\n", (unsigned long)s_disk->cachedNow());
    }
}

void flushNow() {
    if (!s_disk || !s_disk->cachedNow()) return;
    uint32_t waiting = s_disk->cachedNow();
    uint32_t start = millis();
    bool ok = s_disk->flush();
    if (ok)
        Serial.printf("WRITEBACK flushed %lu sectors in %lu ms\n", (unsigned long)waiting, (unsigned long)(millis() - start));
    else
        Serial.printf("WRITEBACK LOST %lu sectors: the card refused them\n", (unsigned long)s_disk->cachedNow());
    Serial.flush();
}

void printStats() {
    Serial.printf(" write_back=%s", s_state);
    if (!s_disk) return;
    Serial.printf(" wb_dirty=%lu wb_max=%lu wb_oldest_ms=%lu wb_cached=%lu wb_rewrites=%lu wb_hits=%lu",
                  (unsigned long)s_disk->cachedNow(), (unsigned long)s_disk->maxCached(),
                  (unsigned long)s_disk->oldestAgeMs(), (unsigned long)s_disk->cached(),
                  (unsigned long)s_disk->rewrites(), (unsigned long)s_disk->readHits());
    Serial.printf(" wb_written=%lu wb_runs=%lu wb_full_waits=%lu wb_through=%lu wb_errors=%lu",
                  (unsigned long)s_disk->written(), (unsigned long)s_disk->runs(),
                  (unsigned long)s_disk->fullWaits(), (unsigned long)s_disk->throughWrites(),
                  (unsigned long)s_disk->errors());
}

}  // namespace write_back_drive
