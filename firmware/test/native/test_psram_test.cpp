// Tests for the PSRAM pattern test (psram_test.h) against simulated chips
// with known faults.
#include <cstdint>
#include <vector>

#include "check.h"
#include "psram_test.h"

using psram_test::Error;
using psram_test::Runner;

// A chip: plain memory, optionally with one data bit stuck, or an address
// line stuck low (two words land on one), or writes that never arrive.
struct Chip {
    std::vector<uint32_t> cells;
    uint32_t stuck_high_bit = 0;  // a mask: these bits always read 1
    uint32_t dead_addr_bit = 0;   // a mask: this address bit is ignored
    bool writes_lost = false;

    explicit Chip(uint32_t words) : cells(words, 0) {}

    struct Ref {
        Chip& c;
        uint32_t i;
        operator uint32_t() const { return c.cells[i & ~c.dead_addr_bit] | c.stuck_high_bit; }
        Ref& operator=(uint32_t v) {
            if (!c.writes_lost) c.cells[i & ~c.dead_addr_bit] = v;
            return *this;
        }
    };
    Ref operator[](uint32_t i) { return Ref{*this, i}; }
};

static uint32_t runPasses(Runner& r, Chip& chip, uint32_t passes, std::vector<Error>* errs = nullptr) {
    uint32_t done = 0, calls = 0;
    while (done < passes) {
        if (r.step(chip, 100, [&](const Error& e) { if (errs) errs->push_back(e); })) ++done;
        if (++calls > 1000000) break;  // a stuck runner fails the test, not the run
    }
    return done;
}

TEST(test_psram_pattern_differs_by_word_and_pass) {
    // Every word in a pass distinct (so address faults show), and each word
    // different from the last pass (so a lost write shows).
    std::vector<uint32_t> seen;
    for (uint32_t i = 0; i < 4096; ++i) {
        CHECK(psram_test::pattern(i, 0) != psram_test::pattern(i, 1));
        CHECK(psram_test::pattern(i, 1) != psram_test::pattern(i, 2));
    }
    for (uint32_t i = 1; i < 4096; ++i) CHECK(psram_test::pattern(i, 3) != psram_test::pattern(i - 1, 3));
    // Pass 1 is pass 0's mix inverted: every bit seen both ways over two passes.
    CHECK_EQ(psram_test::pattern(5, 1), ~(5u * 0x9E3779B1u ^ 1u * 0x85EBCA77u));
}

TEST(test_psram_good_chip_passes) {
    Chip chip(1000);
    Runner r(1000);
    CHECK_EQ(runPasses(r, chip, 4), 4u);
    CHECK_EQ(r.passes(), 4u);
    CHECK_EQ(r.errors(), 0u);
    CHECK_EQ(r.lastPassErrors(), 0u);
}

TEST(test_psram_chunks_cover_every_word) {
    // 1000 words in chunks of 100: 10 steps to write, 10 to check.
    Chip chip(1000);
    Runner r(1000);
    int steps = 0;
    while (!r.step(chip, 100, [](const Error&) {})) ++steps;
    CHECK_EQ(steps, 19);
    // A last chunk shorter than the rest.
    Runner odd(1050);
    Chip chip2(1050);
    steps = 0;
    while (!odd.step(chip2, 100, [](const Error&) {})) ++steps;
    CHECK_EQ(steps, 21);
    CHECK_EQ(odd.errors(), 0u);
}

TEST(test_psram_stuck_data_bit_is_caught) {
    Chip chip(1000);
    chip.stuck_high_bit = 1u << 13;
    Runner r(1000);
    std::vector<Error> errs;
    runPasses(r, chip, 2, &errs);
    CHECK(r.errors() > 0);
    // Wherever it's caught, bit 13 is the difference.
    for (const Error& e : errs) CHECK_EQ(e.expected ^ e.got, 1u << 13);
}

TEST(test_psram_dead_address_line_is_caught) {
    // Address bit 4 ignored: words 16-31 land on 0-15, and so on.
    Chip chip(1024);
    chip.dead_addr_bit = 1u << 4;
    Runner r(1024);
    runPasses(r, chip, 1);
    CHECK(r.lastPassErrors() >= 512u);
}

TEST(test_psram_lost_writes_are_caught) {
    // The chip keeps whatever it had: a fresh chip of zeros fails, and so
    // would one holding the last pass's values.
    Chip chip(1000);
    chip.writes_lost = true;
    Runner r(1000);
    runPasses(r, chip, 1);
    CHECK(r.lastPassErrors() >= 999u);
}

void runPsramTestTests() {
    RUN(test_psram_pattern_differs_by_word_and_pass);
    RUN(test_psram_good_chip_passes);
    RUN(test_psram_chunks_cover_every_word);
    RUN(test_psram_stuck_data_bit_is_caught);
    RUN(test_psram_dead_address_line_is_caught);
    RUN(test_psram_lost_writes_are_caught);
}
