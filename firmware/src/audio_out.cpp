// CD audio out: the PWM slice, its DMA channel and the test tone.
#include "audio_out.h"

#include <Arduino.h>
#include <malloc.h>

#include <hardware/dma.h>
#include <hardware/gpio.h>
#include <hardware/pwm.h>

#include "audio_tone.h"
#include "board.h"
#include "config.h"

namespace audio_out {
namespace {

constexpr unsigned RING_BITS = 11;  // bytes, as a power of two: the DMA's address wraps on it
constexpr size_t WORDS = (1u << RING_BITS) / 4;
constexpr uint32_t STEP_MS = 2000;
constexpr uint32_t TONE_MS = 5 * 60 * 1000;

struct Step {
    const char* name;
    unsigned left, right;  // sine cycles per loop of WORDS: 1 is 381 Hz
};
constexpr Step STEPS[] = {{"left (low)", 1, 0}, {"right (high)", 0, 2}, {"both", 1, 2}};
constexpr unsigned STEP_COUNT = sizeof STEPS / sizeof STEPS[0];

uint32_t* s_words = nullptr;  // on the heap while the tone plays, so .bss (and core 1's layout) stays put
int s_dma = -1;
unsigned s_slice = 0;
unsigned s_step = 0;
uint32_t s_started_ms = 0, s_step_ms = 0;

void play(unsigned step) {
    s_step = step;
    s_step_ms = millis();
    audio_tone::fill(s_words, WORDS, STEPS[step].left, STEPS[step].right);
    Serial.printf("AUDIO tone %s\n", STEPS[step].name);
}

// The outputs' resting level moved gently, through the header's capacitors:
// at once it would be a loud click.
void ramp(uint32_t from, uint32_t to) {
    const int step = from < to ? 1 : -1;
    for (uint32_t level = from; level != to; level += step) {
        pwm_hw->slice[s_slice].cc = audio_tone::frame(level, level);
        delayMicroseconds(50);
    }
}

void start() {
    s_words = static_cast<uint32_t*>(memalign(1u << RING_BITS, 1u << RING_BITS));
    s_dma = s_words ? dma_claim_unused_channel(false) : -1;
    if (s_dma < 0) {
        free(s_words);
        s_words = nullptr;
        Serial.println("# audio: no memory or DMA channel free");
        return;
    }
    s_slice = pwm_gpio_to_slice_num(cfg::PIN_AUDIO_L);  // slice 10: A is left, B is right
    pwm_config p = pwm_get_default_config();
    pwm_config_set_wrap(&p, audio_tone::PWM_STEPS - 1);
    pwm_init(s_slice, &p, false);
    pwm_hw->slice[s_slice].cc = 0;
    pwm_set_enabled(s_slice, true);
    gpio_set_function(cfg::PIN_AUDIO_L, GPIO_FUNC_PWM);
    gpio_set_function(cfg::PIN_AUDIO_R, GPIO_FUNC_PWM);
    ramp(0, audio_tone::SILENCE);

    s_started_ms = millis();
    play(0);
    // One word per PWM period, round the buffer for ever
    dma_channel_config c = dma_channel_get_default_config(uint(s_dma));
    channel_config_set_transfer_data_size(&c, DMA_SIZE_32);
    channel_config_set_read_increment(&c, true);
    channel_config_set_write_increment(&c, false);
    channel_config_set_ring(&c, false, RING_BITS);
    channel_config_set_dreq(&c, pwm_get_dreq(s_slice));
    dma_channel_configure(uint(s_dma), &c, &pwm_hw->slice[s_slice].cc, s_words, dma_encode_endless_transfer_count(), true);
}

void stop() {
    dma_channel_abort(uint(s_dma));
    dma_channel_unclaim(uint(s_dma));
    s_dma = -1;
    free(s_words);
    s_words = nullptr;
    ramp(audio_tone::SILENCE, 0);
    pwm_set_enabled(s_slice, false);
    Serial.println("AUDIO tone off");
}

}  // namespace

void toggleTone() {
    if (!board::rev04()) {
        Serial.println("# audio: only PCB rev 0.4 has the CD audio header");
        return;
    }
    if (s_words)
        stop();
    else
        start();
}

void service() {
    if (!s_words) return;
    const uint32_t now = millis();
    if (now - s_started_ms >= TONE_MS)
        stop();
    else if (now - s_step_ms >= STEP_MS)
        play((s_step + 1) % STEP_COUNT);
}

}  // namespace audio_out
