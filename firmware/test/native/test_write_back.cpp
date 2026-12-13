// Tests for the write-back cache (write_back.h) over an in-memory disk that
// records what reaches it and can be told to refuse writes.
#include <cstdint>
#include <cstring>
#include <map>
#include <random>
#include <vector>

#include "block_source.h"
#include "check.h"
#include "write_back.h"

namespace {

// A disk of `n` sectors in RAM; each sector's word 0 holds its tag.
struct MemDisk : BlockSource {
    std::vector<uint16_t> data;
    uint32_t n;
    bool refuse = false;
    bool busy = false;  // writeReady() false: a stall
    uint32_t single_writes = 0, flushes = 0;
    std::vector<std::pair<uint32_t, uint32_t>> runs;  // (lba, count) per writeRun

    explicit MemDisk(uint32_t sectors) : data(size_t(sectors) * 256, 0), n(sectors) {}
    uint32_t sectors() const override { return n; }
    bool read(uint32_t lba, uint16_t w[256]) override {
        if (lba >= n) return false;
        std::memcpy(w, &data[size_t(lba) * 256], 512);
        return true;
    }
    bool write(uint32_t lba, const uint16_t w[256]) override {
        if (refuse || lba >= n) return false;
        ++single_writes;
        std::memcpy(&data[size_t(lba) * 256], w, 512);
        return true;
    }
    bool writeRun(uint32_t lba, uint32_t count, const uint16_t* w) override {
        if (refuse || lba + count > n) return false;
        runs.push_back({lba, count});
        std::memcpy(&data[size_t(lba) * 256], w, size_t(count) * 512);
        return true;
    }
    bool flush() override {
        ++flushes;
        return !refuse;
    }
    bool writeReady() override { return !busy; }
    uint16_t tag(uint32_t lba) const { return data[size_t(lba) * 256]; }
};

struct VecStore : write_back::SectorStore {
    std::vector<uint16_t> d;
    explicit VecStore(uint32_t slots) : d(size_t(slots) * 256) {}
    void put(uint32_t s, const uint16_t w[256]) override { std::memcpy(&d[size_t(s) * 256], w, 512); }
    void get(uint32_t s, uint16_t w[256]) override { std::memcpy(w, &d[size_t(s) * 256], 512); }
};

// A cache with its RAM, over `disk`.
struct Rig {
    MemDisk disk;
    VecStore store;
    std::vector<uint32_t> lba, ms;
    std::vector<uint16_t> index, staging;
    write_back::Disk wb;

    static write_back::Memory mem(Rig& r, uint32_t slots, uint32_t run_max) {
        r.lba.resize(slots);
        r.ms.resize(slots);
        r.index.resize(write_back::indexSize(slots));
        r.staging.resize(size_t(run_max) * 256);
        return {slots, r.lba.data(), r.ms.data(), r.index.data(), r.staging.data(), run_max};
    }
    Rig(uint32_t sectors, uint32_t slots, uint32_t run_max = 32, write_back::Policy p = {})
        : disk(sectors), store(slots), wb(disk, store, mem(*this, slots, run_max), p) {}

    bool put(uint32_t lba, uint16_t tag) {
        uint16_t w[256] = {};
        w[0] = tag;
        w[255] = uint16_t(~tag);
        return wb.write(lba, w);
    }
    uint16_t get(uint32_t lba) {
        uint16_t w[256] = {};
        if (!wb.read(lba, w)) return 0xDEAD;
        return w[0];
    }
};

}  // namespace

TEST(test_wb_reads_back_writes_before_the_disk_has_them) {
    Rig r(1000, 16);
    CHECK(r.put(10, 0x1111));
    CHECK(r.put(11, 0x2222));
    CHECK_EQ(r.disk.tag(10), 0);  // not yet on the disk
    CHECK_EQ(r.get(10), 0x1111);
    CHECK_EQ(r.get(11), 0x2222);
    CHECK_EQ(r.get(12), 0);  // never written: the disk's own
    CHECK_EQ(r.wb.cachedNow(), 2u);
    CHECK_EQ(r.wb.readHits(), 2u);
}

TEST(test_wb_rewrite_keeps_one_slot) {
    Rig r(1000, 16);
    r.put(5, 1);
    r.put(5, 2);
    r.put(5, 3);
    CHECK_EQ(r.wb.cachedNow(), 1u);
    CHECK_EQ(r.wb.rewrites(), 2u);
    CHECK_EQ(r.get(5), 3);
    CHECK(r.wb.flush());
    CHECK_EQ(r.disk.tag(5), 3);
    CHECK_EQ(r.wb.written(), 1u);
}

TEST(test_wb_drains_when_quiet) {
    Rig r(1000, 16);
    r.wb.service(0);
    r.put(1, 7);
    CHECK(!r.wb.service(10));  // the host just wrote
    CHECK(!r.wb.service(12));  // 2 ms since it was seen writing
    CHECK(r.wb.service(13));   // 3 ms: a gap between commands
    CHECK_EQ(r.disk.tag(1), 7);
    CHECK_EQ(r.wb.cachedNow(), 0u);
    CHECK(!r.wb.service(200));  // nothing left
}

TEST(test_wb_drains_on_age_while_busy) {
    Rig r(1000, 64);
    r.wb.service(0);
    r.put(100, 1);  // stamped at 0
    // The host keeps reading: never quiet.
    for (uint32_t t = 1; t < 1000; ++t) {
        r.get(500);
        CHECK(!r.wb.service(t));
    }
    r.get(500);
    CHECK(r.wb.service(1000));
    CHECK_EQ(r.disk.tag(100), 1);
}

TEST(test_wb_no_age_drain_while_streaming_past_a_full_cache) {
    Rig r(100000, 4);
    r.wb.service(0);
    for (uint32_t i = 0; i < 4; ++i) r.put(i * 10, 1);  // full, stamped at 0
    uint32_t lba = 1000;
    for (uint32_t t = 1; t <= 2000; ++t) {
        r.put(lba++, 2);  // straight to the disk
        CHECK(!r.wb.service(t));  // never quiet, and streaming: no drain by age
    }
    CHECK_EQ(r.wb.cachedNow(), 4u);
    r.get(5);  // the stream stops; the host only reads
    CHECK(r.wb.service(2001));  // old, and not streaming now
    CHECK_EQ(r.wb.written(), 4u);
}

TEST(test_wb_drains_a_bounded_number_per_call) {
    write_back::Policy p;
    p.drain_sectors = 5;
    Rig r(1000, 64, 32, p);
    r.wb.service(0);
    for (uint32_t i = 0; i < 12; ++i) r.put(100 + i, uint16_t(i + 1));
    r.wb.service(1);
    CHECK(r.wb.service(10));
    CHECK_EQ(r.wb.written(), 5u);  // oldest first
    CHECK_EQ(r.disk.tag(104), 5);
    CHECK_EQ(r.disk.tag(105), 0);
    CHECK(r.wb.service(11));
    CHECK(r.wb.service(12));
    CHECK_EQ(r.wb.cachedNow(), 0u);
    CHECK(!r.wb.service(13));
}

TEST(test_wb_stops_draining_while_the_disk_is_busy) {
    Rig r(1000, 64);
    r.wb.service(0);
    for (uint32_t i = 0; i < 10; ++i) r.put(200 + i, uint16_t(i + 1));
    r.wb.service(1);
    r.disk.busy = true;  // a stall
    CHECK(!r.wb.service(10));
    CHECK_EQ(r.wb.written(), 0u);
    CHECK_EQ(r.wb.busy(), 1u);
    CHECK(!r.wb.failing());  // busy isn't an error
    CHECK(r.put(300, 77));  // the host's writes go on into the cache
    CHECK_EQ(r.get(300), 77);
    r.wb.service(11);
    r.disk.busy = false;
    CHECK(r.wb.service(20));
    CHECK_EQ(r.wb.cachedNow(), 0u);
    for (uint32_t i = 0; i < 10; ++i) CHECK_EQ(r.disk.tag(200 + i), uint16_t(i + 1));
    CHECK_EQ(r.disk.tag(300), 77);
}

TEST(test_wb_flush_waits_out_a_busy_disk) {
    // flush() must empty the cache whatever writeReady says: the disk
    // itself waits (as the card's driver does).
    Rig r(1000, 16);
    r.put(1, 1);
    r.put(2, 2);
    r.disk.busy = true;
    CHECK(r.wb.flush());
    CHECK_EQ(r.disk.tag(2), 2);
}

TEST(test_wb_merges_consecutive_sectors_into_runs) {
    Rig r(1000, 64, 8);
    for (uint32_t i = 0; i < 20; ++i) r.put(200 + i, uint16_t(i + 1));
    r.put(50, 99);
    CHECK(r.wb.flush());
    // 8 + 8 + 4 for the 20 in order, then 1.
    CHECK_EQ(r.disk.runs.size(), size_t(4));
    CHECK_EQ(r.disk.runs[0].first, 200u);
    CHECK_EQ(r.disk.runs[0].second, 8u);
    CHECK_EQ(r.disk.runs[2].second, 4u);
    CHECK_EQ(r.disk.runs[3].first, 50u);
    for (uint32_t i = 0; i < 20; ++i) CHECK_EQ(r.disk.tag(200 + i), uint16_t(i + 1));
    CHECK_EQ(r.disk.tag(50), 99);
    CHECK_EQ(r.disk.flushes, 1u);
    CHECK_EQ(r.wb.runs(), 4u);
}

TEST(test_wb_full_cache_writes_through) {
    Rig r(1000, 4, 2);
    for (uint32_t i = 0; i < 4; ++i) r.put(i * 10, uint16_t(i + 1));  // none consecutive
    CHECK_EQ(r.wb.cachedNow(), 4u);
    CHECK(r.put(77, 5));  // full: straight to the disk
    CHECK_EQ(r.wb.throughWrites(), 1u);
    CHECK_EQ(r.disk.tag(77), 5);
    CHECK_EQ(r.disk.tag(0), 0);  // the cached ones still wait
    CHECK_EQ(r.wb.cachedNow(), 4u);
    CHECK_EQ(r.get(77), 5);
    CHECK(r.put(10, 22));  // a cached sector is still rewritten in its slot, full or not
    CHECK_EQ(r.get(10), 22);
    CHECK_EQ(r.wb.throughWrites(), 1u);
    CHECK(r.wb.flush());
    for (uint32_t i = 0; i < 4; ++i) CHECK_EQ(r.disk.tag(i * 10), uint16_t(i == 1 ? 22 : i + 1));
    CHECK_EQ(r.disk.tag(77), 5);
}

TEST(test_wb_ring_wraps_and_runs_stop_at_the_wrap) {
    Rig r(1000, 4, 8);
    r.put(1, 1);
    r.put(2, 2);
    r.put(3, 3);
    CHECK(r.wb.drainRun());  // 1-3 in one run; head at slot 3
    CHECK_EQ(r.disk.runs.back().second, 3u);
    r.put(10, 10);  // slot 3
    r.put(11, 11);  // slot 0: past the wrap
    r.put(12, 12);  // slot 1
    CHECK(r.wb.drainRun());
    CHECK_EQ(r.disk.runs.back().first, 10u);
    CHECK_EQ(r.disk.runs.back().second, 1u);  // the staging copy stops at the wrap
    CHECK(r.wb.drainRun());
    CHECK_EQ(r.disk.runs.back().first, 11u);
    CHECK_EQ(r.disk.runs.back().second, 2u);
    for (uint32_t l : {1u, 2u, 3u, 10u, 11u, 12u}) CHECK_EQ(r.disk.tag(l), uint16_t(l));
}

TEST(test_wb_refused_writes_stay_cached_and_retry) {
    Rig r(1000, 8);
    r.wb.service(0);
    r.put(3, 33);
    r.wb.service(1);  // service() notices the host's accesses on its next call
    r.disk.refuse = true;
    CHECK(r.wb.service(100));  // tried, refused
    CHECK_EQ(r.wb.errors(), 1u);
    CHECK(r.wb.failing());
    CHECK_EQ(r.wb.firstErrorLba(), 3u);
    CHECK_EQ(r.wb.cachedNow(), 1u);
    CHECK_EQ(r.get(3), 33);  // still read back
    CHECK(!r.wb.flush());
    CHECK(!r.wb.service(200));  // waits RETRY_MS after a refusal
    r.disk.refuse = false;
    CHECK(r.wb.service(100 + write_back::Disk::RETRY_MS));
    CHECK(!r.wb.failing());
    CHECK_EQ(r.disk.tag(3), 33);
}

TEST(test_wb_full_and_refused_writes_through) {
    Rig r(1000, 2, 1);
    r.put(1, 1);
    r.put(2, 2);
    r.disk.refuse = true;
    CHECK(!r.put(3, 3));  // no room, the disk refuses: the host sees the error
    r.disk.refuse = false;
    CHECK_EQ(r.wb.throughWrites(), 1u);
    CHECK(r.put(4, 4));  // still full: straight to the disk
    CHECK_EQ(r.disk.tag(4), 4);
    CHECK(r.wb.flush());
    CHECK_EQ(r.disk.tag(1), 1);
    CHECK_EQ(r.disk.tag(2), 2);
    CHECK_EQ(r.disk.tag(4), 4);
}

TEST(test_wb_refuses_past_the_end) {
    Rig r(100, 8);
    CHECK(!r.put(100, 1));
    CHECK_EQ(r.wb.cachedNow(), 0u);
    CHECK_EQ(r.get(100), 0xDEAD);
}

TEST(test_wb_image_disk_writes_a_run_in_one_go) {
    struct File : ImageFile {
        std::vector<uint8_t> bytes = std::vector<uint8_t>(64 * 512);
        uint32_t writes = 0;
        uint64_t size() const override { return bytes.size(); }
        bool readAt(uint64_t o, void* d, size_t n) override {
            std::memcpy(d, &bytes[o], n);
            return true;
        }
        bool writeAt(uint64_t o, const void* d, size_t n) override {
            ++writes;
            std::memcpy(&bytes[o], d, n);
            return true;
        }
    } file;
    ImageDisk disk(file);
    std::vector<uint16_t> w(4 * 256);
    for (size_t i = 0; i < w.size(); ++i) w[i] = uint16_t(i);
    CHECK(disk.writeRun(10, 4, w.data()));
    CHECK_EQ(file.writes, 1u);
    uint16_t got[256];
    CHECK(disk.read(13, got));
    CHECK_EQ(got[0], uint16_t(3 * 256));
    CHECK(!disk.writeRun(62, 4, w.data()));  // past the end
}

TEST(test_wb_random_against_a_model) {
    // Random reads, writes, services and drains, with a small LBA range so
    // rewrites and collisions are common; every read must give what was
    // last written, and after a flush the disk must hold it all.
    for (uint32_t seed = 1; seed <= 20; ++seed) {
        std::mt19937 rng(seed);
        Rig r(4096, 37, 5, {5, 40});
        std::map<uint32_t, uint16_t> model;
        uint32_t now = 0;
        bool ok = true;
        for (int step = 0; step < 20000 && ok; ++step) {
            uint32_t op = rng() % 100;
            uint32_t lba = (rng() % 4 == 0) ? rng() % 4096 : 1000 + rng() % 80;
            if (op < 45) {
                uint16_t tag = uint16_t(rng() | 1);
                if (!r.put(lba, tag)) ok = false;
                model[lba] = tag;
            } else if (op < 85) {
                auto it = model.find(lba);
                uint16_t want = it == model.end() ? 0 : it->second;
                if (r.get(lba) != want) ok = false;
            } else if (op < 98) {
                now += rng() % 20;
                r.disk.busy = rng() % 4 == 0;
                r.wb.service(now);
                r.disk.busy = false;
            } else {
                r.wb.drainRun();
            }
            if (r.wb.cachedNow() > r.wb.slots()) ok = false;
        }
        CHECK(ok);
        CHECK(r.wb.flush());
        CHECK_EQ(r.wb.cachedNow(), 0u);
        bool all = true;
        for (auto& [lba, tag] : model)
            if (r.disk.tag(lba) != tag) all = false;
        CHECK(all);
        // Every index entry gone with the sectors.
        bool empty = true;
        for (uint16_t e : r.index)
            if (e) empty = false;
        CHECK(empty);
    }
}

void runWriteBackTests() {
    RUN(test_wb_reads_back_writes_before_the_disk_has_them);
    RUN(test_wb_rewrite_keeps_one_slot);
    RUN(test_wb_drains_when_quiet);
    RUN(test_wb_drains_on_age_while_busy);
    RUN(test_wb_no_age_drain_while_streaming_past_a_full_cache);
    RUN(test_wb_drains_a_bounded_number_per_call);
    RUN(test_wb_stops_draining_while_the_disk_is_busy);
    RUN(test_wb_flush_waits_out_a_busy_disk);
    RUN(test_wb_merges_consecutive_sectors_into_runs);
    RUN(test_wb_full_cache_writes_through);
    RUN(test_wb_ring_wraps_and_runs_stop_at_the_wrap);
    RUN(test_wb_refused_writes_stay_cached_and_retry);
    RUN(test_wb_full_and_refused_writes_through);
    RUN(test_wb_refuses_past_the_end);
    RUN(test_wb_image_disk_writes_a_run_in_one_go);
    RUN(test_wb_random_against_a_model);
}
