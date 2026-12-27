// Host-side tests for cable_handshake: device 1's half of ATA's reset
// handshake on DASP# and PDIAG#, beside a real device 0 (docs/cable-sharing.md).
#include "cable_handshake.h"
#include "check.h"

using cable_handshake::Device1;

TEST(test_handshake_idle_until_a_reset) {
    Device1 h;
    h.tick(5000);
    CHECK(!h.dasp());
    CHECK(!h.pdiag());
}

// RESET#: DASP# at once (device 0 looks for it within 450 ms), PDIAG# once
// our diagnostics have passed, a millisecond later; both held until our
// first command.
TEST(test_handshake_reset_announces_device_1) {
    Device1 h;
    h.hardReset(100);
    h.tick(100);
    CHECK(h.dasp());
    CHECK(!h.pdiag());
    h.tick(101);
    CHECK(h.dasp());
    CHECK(h.pdiag());
    h.tick(5000);  // device 0 still waiting: both stay
    CHECK(h.dasp());
    CHECK(h.pdiag());
    h.command();  // the host's first command to device 1
    h.tick(5001);
    CHECK(!h.dasp());
    CHECK(!h.pdiag());
}

// Nobody sends device 1 a command: both lines go after ATA's limits, so the
// activity light has DASP# back.
TEST(test_handshake_lines_time_out) {
    Device1 h;
    h.hardReset(0);
    h.tick(1);
    h.tick(cable_handshake::DASP_MAX_MS - 1);
    CHECK(h.dasp());
    h.tick(cable_handshake::DASP_MAX_MS);
    CHECK(!h.dasp());
    CHECK(h.pdiag());
    h.tick(cable_handshake::PDIAG_MAX_MS);
    CHECK(!h.pdiag());
}

// SRST or EXECUTE DEVICE DIAGNOSTIC: PDIAG# released and asserted again,
// DASP# left as it was.
TEST(test_handshake_soft_reset_redoes_pdiag_only) {
    Device1 h;
    h.hardReset(0);
    h.tick(1);
    h.command();
    h.softReset(200);
    h.tick(200);
    CHECK(!h.pdiag());
    CHECK(!h.dasp());
    h.tick(201);
    CHECK(h.pdiag());
    CHECK(!h.dasp());
}

// The diagnostic counts as a command and as a soft reset; core 0 applies the
// command first, so PDIAG# comes back for device 0 to see.
TEST(test_handshake_diagnostic_after_power_on) {
    Device1 h;
    h.hardReset(0);
    h.tick(1);
    h.command();       // EXECUTE DEVICE DIAGNOSTIC's start
    h.softReset(50);   // and its reset
    h.tick(51);
    CHECK(h.pdiag());
    CHECK(!h.dasp());
}

// A RESET# in the middle of everything starts again from the top, and the
// timeout counts from the new one.
TEST(test_handshake_second_reset_starts_over) {
    Device1 h;
    h.hardReset(0);
    h.tick(1);
    h.command();
    h.hardReset(29000);
    h.tick(29001);
    CHECK(h.dasp());
    CHECK(h.pdiag());
    h.tick(30500);  // 30 s after the first reset, 1.5 s after this one
    CHECK(h.dasp());
}

// millis() wraps after 49 days: the timing still holds.
TEST(test_handshake_across_the_clock_wrap) {
    Device1 h;
    h.hardReset(0xFFFFFFF0u);
    h.tick(0xFFFFFFF1u);
    CHECK(h.pdiag());
    h.tick(100);
    CHECK(h.dasp());
}

void runCableHandshakeTests() {
    RUN(test_handshake_idle_until_a_reset);
    RUN(test_handshake_reset_announces_device_1);
    RUN(test_handshake_lines_time_out);
    RUN(test_handshake_soft_reset_redoes_pdiag_only);
    RUN(test_handshake_diagnostic_after_power_on);
    RUN(test_handshake_second_reset_starts_over);
    RUN(test_handshake_across_the_clock_wrap);
}
