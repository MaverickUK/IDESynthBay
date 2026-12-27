// Host-side tests for audio_tone: the CD audio test tone's loop of samples.
#include "audio_tone.h"
#include "check.h"

using namespace audio_tone;

static uint32_t left(uint32_t w) { return w & 0xFFFF; }
static uint32_t right(uint32_t w) { return w >> 16; }

TEST(test_audio_tone_one_channel_at_a_time) {
    uint32_t w[512];
    fill(w, 512, 1, 0);
    CHECK_EQ(left(w[0]), SILENCE);
    CHECK_EQ(left(w[128]), SILENCE + LEVEL);  // a quarter of a cycle
    CHECK_EQ(left(w[384]), SILENCE - LEVEL);
    for (uint32_t v : w) CHECK_EQ(right(v), SILENCE);
    fill(w, 512, 0, 2);
    CHECK_EQ(right(w[64]), SILENCE + LEVEL);  // twice the pitch
    CHECK_EQ(right(w[192]), SILENCE - LEVEL);
    for (uint32_t v : w) CHECK_EQ(left(v), SILENCE);
}

TEST(test_audio_tone_loops_without_a_step) {
    uint32_t w[512];
    fill(w, 512, 1, 2);
    for (size_t i = 0; i < 512; ++i) {
        const int a = int(left(w[i])), b = int(left(w[(i + 1) % 512]));
        const int c = int(right(w[i])), d = int(right(w[(i + 1) % 512]));
        CHECK(std::abs(b - a) <= 4);  // the steepest a full cycle in 512 gets: 256 * 2 pi / 512
        CHECK(std::abs(d - c) <= 7);
        CHECK(left(w[i]) < PWM_STEPS && right(w[i]) < PWM_STEPS);
    }
}

void run_audio_tone_tests() {
    RUN(test_audio_tone_one_channel_at_a_time);
    RUN(test_audio_tone_loops_without_a_step);
}
