// The activity light (the board's LED and, on PCB rev 0.4, the PC case's disk
// light by DASP#) for each device on its own, for `activity_light = primary`
// or `secondary`: a CD-ROM drive as device 1 is polled by Windows all the
// time, and a real one doesn't blink the hard disk's light. Pure C++,
// host-tested; core 0 only (main.cpp's updateLed).
#pragma once

#include <cstdint>

namespace activity_light {

// Whose commands light it.
enum class Setting : uint8_t { Both, Primary, Secondary };

// The commands device 0 and device 1 have started so far, and whether each
// has one running.
struct Counts {
    uint32_t starts[2] = {0, 0};
    bool running[2] = {false, false};
};

// Lit while a device's command runs, and for at least `min_ms` after any starts.
// All zero to begin with, so it adds nothing to .data (which would move .bss:
// scripts/check_core1_layout.py).
class Light {
public:
    // Once a millisecond or so. Both devices are followed whatever the
    // setting, so a change of it tells at once.
    void update(const Counts& c, uint32_t now_ms, uint32_t min_ms) {
        for (int i = 0; i < 2; ++i) {
            Device& d = devices_[i];
            if (c.starts[i] != d.seen || c.running[i]) {
                d.seen = c.starts[i];
                d.since_ms = now_ms;
                d.on = true;
            } else if (d.on && now_ms - d.since_ms >= min_ms) {
                d.on = false;
            }
        }
    }
    bool lit(Setting s) const {
        return (s != Setting::Secondary && devices_[0].on) || (s != Setting::Primary && devices_[1].on);
    }

private:
    struct Device {
        uint32_t seen = 0, since_ms = 0;
        bool on = false;
    };
    Device devices_[2];
};

}  // namespace activity_light
