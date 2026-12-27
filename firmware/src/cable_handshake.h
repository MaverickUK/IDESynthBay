// Device 1's half of ATA's reset handshake, for sharing the cable with a real
// device 0 (docs/cable-sharing.md). Pure C++, host-tested; core 0 runs it
// from housekeeping (millisecond timing) and drives DASP# and PDIAG# from it
// (board.cpp, open drain on PCB rev 0.4).
//
// After a power-on or a RESET#, device 0 looks for device 1 by DASP#: device
// 1 asserts it within 400 ms and holds it until it's sent its first command
// (or 30 s). Device 0 then waits for PDIAG#, which device 1 asserts once its
// own diagnostics have passed (ours always have), before it reports the
// result and clears BSY. A soft reset (SRST) or EXECUTE DEVICE DIAGNOSTIC
// runs the PDIAG# half only. A device 0 that never sees DASP# takes device 1
// for absent and answers for it, over us.
//
// Without a real device 0 the drive never runs this: with no handshake, a
// drive emulating both devices has nothing to tell itself.
#pragma once

#include <cstdint>

namespace cable_handshake {

constexpr uint32_t PDIAG_DELAY_MS = 1;    // our diagnostics have passed: PDIAG# a moment after the reset
constexpr uint32_t DASP_MAX_MS = 30000;   // DASP# released by then with no command (ATA: 31 s)
constexpr uint32_t PDIAG_MAX_MS = 31000;  // and PDIAG#

class Device1 {
public:
    // Power-on, or RESET# released: DASP# at once, PDIAG# released and
    // asserted again a millisecond later.
    void hardReset(uint32_t now_ms) {
        dasp_ = true;
        dasp_since_ = now_ms;
        restartPdiag(now_ms);
    }
    // SRST released, or EXECUTE DEVICE DIAGNOSTIC: PDIAG# again, DASP# as it was.
    void softReset(uint32_t now_ms) { restartPdiag(now_ms); }
    // A command to device 1 (ours), other than EXECUTE DEVICE DIAGNOSTIC:
    // device 0 has finished looking, so both lines go back. From then on
    // DASP# is the activity light's.
    void command() {
        dasp_ = false;
        pdiag_ = pdiag_pending_ = false;
    }
    void tick(uint32_t now_ms) {
        if (pdiag_pending_ && now_ms - pdiag_since_ >= PDIAG_DELAY_MS) {
            pdiag_pending_ = false;
            pdiag_ = true;
        }
        if (dasp_ && now_ms - dasp_since_ >= DASP_MAX_MS) dasp_ = false;
        if (pdiag_ && now_ms - pdiag_since_ >= PDIAG_MAX_MS) pdiag_ = false;
    }
    bool dasp() const { return dasp_; }    // hold DASP# low: device 1 is here
    bool pdiag() const { return pdiag_; }  // hold PDIAG# low: device 1 passed

private:
    void restartPdiag(uint32_t now_ms) {
        pdiag_ = false;
        pdiag_pending_ = true;
        pdiag_since_ = now_ms;
    }
    bool dasp_ = false;
    bool pdiag_ = false;
    bool pdiag_pending_ = false;
    uint32_t dasp_since_ = 0;
    uint32_t pdiag_since_ = 0;
};

}  // namespace cable_handshake
