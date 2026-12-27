// The CD audio test tone's samples (audio_out.h): one loop of PWM levels.
// Pure C++, host-tested.
#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>

namespace audio_tone {

constexpr uint32_t PWM_STEPS = 1024;     // 10 bits: 195.3 kHz from the 200 MHz clock
constexpr uint32_t SILENCE = PWM_STEPS / 2;
constexpr uint32_t LEVEL = PWM_STEPS / 4;  // half of full scale: 1.65 V peak to peak, about 0.6 V RMS

// One word per PWM period, as the slice's compare register takes them: the
// left level in the low half (channel A), the right in the high.
constexpr uint32_t frame(uint32_t left, uint32_t right) { return right << 16 | left; }

// Whole sine cycles over `count` words, so the loop has no step where it
// joins; 0 cycles is silence.
inline void fill(uint32_t* words, size_t count, unsigned left_cycles, unsigned right_cycles) {
    const double turn = 2.0 * 3.14159265358979323846 / double(count);
    for (size_t i = 0; i < count; ++i) {
        const long left = std::lround(LEVEL * std::sin(turn * double(i * left_cycles)));
        const long right = std::lround(LEVEL * std::sin(turn * double(i * right_cycles)));
        words[i] = frame(uint32_t(long(SILENCE) + left), uint32_t(long(SILENCE) + right));
    }
}

}  // namespace audio_tone
