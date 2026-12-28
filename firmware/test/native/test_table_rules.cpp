// Host-side tests for table_rules: the register table's busy hold and which
// writes read back (docs/register-table.md).
#include "bus_sample.h"
#include "check.h"
#include "table_rules.h"

using table_rules::BusyHold;
using table_rules::HotStay;
using table_rules::readsBack;

TEST(test_table_hold_lasts_its_time) {
    BusyHold h;
    CHECK(!h.holding(0, 10));  // nothing to hold for yet
    h.start(100);
    CHECK(h.holding(100, 10));
    CHECK(h.holding(109, 10));
    CHECK(!h.holding(110, 10));
    CHECK(!h.holding(105, 10));  // over is over
}

TEST(test_table_hold_restarts_and_wraps) {
    BusyHold h;
    h.start(0xFFFFFFFCu);  // the microsecond timer wraps every 71 minutes
    CHECK(h.holding(0xFFFFFFFFu, 10));
    CHECK(h.holding(5, 10));
    CHECK(!h.holding(6, 10));
    h.start(20);
    h.start(25);  // the next block's end
    CHECK(h.holding(34, 10));
    CHECK(!h.holding(35, 10));
}

TEST(test_table_reads_back_only_the_task_file) {
    // CS0# low and CS1# high (bit 20), DA2-0 in bits 16-18, the value in DD0-7
    for (unsigned da = 0; da < 8; ++da) {
        const uint32_t command_block = (16u + da) << 16 | 0x55;
        CHECK_EQ(readsBack(command_block), da >= 2 && da <= 6 ? da : 0u);
        const uint32_t control_block = (8u + da) << 16 | 0x55;
        CHECK_EQ(readsBack(control_block), 0u);
        CHECK_EQ(readsBack((24u + da) << 16 | 0x55), 0u);  // no chip select
    }
    // The bits above the address (LED, DIOR#) don't matter
    CHECK_EQ(readsBack(20u << 16 | 0x55 | 3u << 21), 4u);
}

// The channel's last word goes in after `count + spares - 8` of the host's
// reads: never before the first, and for a short block, at its last.
TEST(test_table_stream_never_ends_before_the_host_reads) {
    for (uint32_t count = 1; count <= 256; ++count) {
        const uint32_t reads_first = count + table_rules::spareWords(count) - table_rules::FIFO_WORDS;
        CHECK(reads_first >= 1 && reads_first <= count);
        if (count <= table_rules::FIFO_WORDS) CHECK_EQ(reads_first, count);
    }
}

// A host that writes Device every `period` cycles until Status changes, which
// takes a whole pass of core 1's loop after it has taken a write. Returns the
// cycles until then, or 0 if it hadn't after 100 ms. The interrupt comes first
// whenever a write has arrived; 200 MHz. It costs INTERRUPT cycles and EACH for
// every write it goes over: the new ones, or with `rescan` (dev.22) all that the
// loop hasn't taken. The loop takes one in TAKE. The costs are estimates.
static uint32_t cyclesUntilSelected(uint32_t budget, uint32_t period, bool rescan) {
    constexpr uint32_t HOT = 2000, INTERRUPT = 60, EACH = 10, TAKE = 60, PASS = 1000, LIMIT = 20'000'000;
    uint32_t waiting = 0, fresh = 0, take = 0;
    HotStay hot;
    hot.setup(HOT, budget);
    bool pending = false, inside = false, taken = false;
    uint32_t entry = 0, pass = 0;
    for (uint32_t now = 0; now < LIMIT; ++now) {
        const bool write = now % period == 0;
        waiting += write;
        fresh += write;
        if (inside) {
            if (entry) {
                --entry;
                pending |= write;
                if (!entry) hot.begin(now);
            } else if (write) {
                hot.wrote(now);
                fresh = 0;
            } else if (!hot.staying(now)) {
                hot.end(now);
                inside = false;
            }
            continue;
        }
        pending |= write;
        if (pending) {
            pending = false;
            inside = true;
            entry = INTERRUPT + EACH * (rescan ? waiting : fresh);
            fresh = 0;
            continue;
        }
        if (pass == 0 && waiting) {
            if (++take == TAKE) {
                take = 0;
                --waiting;
            }
            continue;
        }
        if (pass == 0) {
            hot.caughtUp();  // every write so far is the device's
            taken = true;
        }
        if (++pass == PASS) {
            if (taken) return now;
            pass = 0;
        }
    }
    return 0;
}

// The Packard Bell's BIOS, 28 Dec 2026: with no limit the drive never answered.
TEST(test_table_hot_stay_lets_the_loop_run) {
    CHECK_EQ(cyclesUntilSelected(~0u, 400, false), 0u);  // dev.21: frozen
    CHECK_EQ(cyclesUntilSelected(10'000, 300, true), 0u);  // dev.22: starved (its ring's wrap let the PC go on, in up to 1 s)
    for (uint32_t period = 250; period <= 4000; period += 50) {
        const uint32_t cycles = cyclesUntilSelected(10'000, period, false);
        CHECK(cycles > 0 && cycles < 40'000);  // within 200 us
    }
}

// What the stay is for (an Amiga 1200): the next write within the time finds it.
TEST(test_table_hot_stay_waits_for_the_next_write) {
    HotStay hot;
    hot.setup(2000, 10'000);
    uint32_t now = ~0u - 1500;  // wraps
    hot.begin(now);
    for (int i = 0; i < 7; ++i) {
        now += 1200;
        CHECK(hot.staying(now));
        hot.wrote(now);
    }
    CHECK(!hot.staying(now + 2000));  // nothing more
    hot.end(now + 2000);
    hot.begin(now + 2100);
    CHECK(!hot.staying(now + 2100));  // all used: the loop's turn
    hot.end(now + 2100);
    hot.caughtUp();
    hot.begin(now + 2200);
    CHECK(hot.staying(now + 2300));
}

void run_table_rules_tests() {
    RUN(test_table_hot_stay_lets_the_loop_run);
    RUN(test_table_hot_stay_waits_for_the_next_write);
    RUN(test_table_stream_never_ends_before_the_host_reads);
    RUN(test_table_hold_lasts_its_time);
    RUN(test_table_hold_restarts_and_wraps);
    RUN(test_table_reads_back_only_the_task_file);
}
