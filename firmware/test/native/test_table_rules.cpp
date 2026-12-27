// Host-side tests for table_rules: the register table's busy hold and which
// writes read back (docs/register-table.md).
#include "bus_sample.h"
#include "check.h"
#include "table_rules.h"

using table_rules::BusyHold;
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

void run_table_rules_tests() {
    RUN(test_table_stream_never_ends_before_the_host_reads);
    RUN(test_table_hold_lasts_its_time);
    RUN(test_table_hold_restarts_and_wraps);
    RUN(test_table_reads_back_only_the_task_file);
}
