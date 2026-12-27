// CD audio out: the PWM slice, its DMA channel, the CD player and the test tone.
#include "audio_out.h"

#include <Arduino.h>
#include <malloc.h>
#include <new>

#include <hardware/dma.h>
#include <hardware/gpio.h>
#include <hardware/irq.h>
#include <hardware/pwm.h>

#include "audio_tone.h"
#include "board.h"
#include "config.h"
#include "sd_card.h"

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

void startSlice(uint32_t wrap) {
    s_slice = pwm_gpio_to_slice_num(cfg::PIN_AUDIO_L);  // slice 10: A is left, B is right
    pwm_config p = pwm_get_default_config();
    pwm_config_set_wrap(&p, uint16_t(wrap - 1));
    pwm_init(s_slice, &p, false);
    pwm_hw->slice[s_slice].cc = 0;
    pwm_set_enabled(s_slice, true);
    gpio_set_function(cfg::PIN_AUDIO_L, GPIO_FUNC_PWM);
    gpio_set_function(cfg::PIN_AUDIO_R, GPIO_FUNC_PWM);
}

// ---- The CD player -------------------------------------------------------------
//
// The output starts at the first PLAY and then stays on, silent between tracks,
// until the disc goes: starting and stopping it moves its resting level.

// The PWM's ring, in blocks: the DMA channel starts itself again after each
// block, with an interrupt, which refills the blocks it has played. Four of
// 2.9 ms: the interrupt may be 8 ms late before anything is heard.
constexpr unsigned CD_RING_BITS = 13;
constexpr size_t CD_WORDS = (1u << CD_RING_BITS) / 4;
constexpr size_t CD_BLOCKS = 4, CD_BLOCK_WORDS = CD_WORDS / CD_BLOCKS;
constexpr unsigned CD_IRQ = 2;  // DMA_IRQ_2: nothing else uses it
// The samples' ring: 0.37 s, the longest the card may keep it waiting. Half
// that if the heap can't give it.
constexpr size_t CD_BUFFER = 65536;

cd_audio::Link s_link;
const CdTracks* s_tracks = nullptr;
struct Output {
    cd_audio::Player player;
    size_t buffer_bytes;
    uint8_t* buffer;
    uint32_t* words;
    unsigned next;  // the block to refill next: the interrupt's
    Output(uint8_t* b, size_t n, uint32_t* w) : player(s_link, b, n), buffer_bytes(n), buffer(b), words(w), next(0) {}
};
Output* s_out = nullptr;
int s_cd_dma = -1;
volatile uint32_t s_render_max_us = 0;
uint32_t s_plays = 0;

void refill() {
    dma_irqn_acknowledge_channel(CD_IRQ, uint(s_cd_dma));
    const uint32_t started = time_us_32();
    const unsigned playing =
        unsigned((dma_hw->ch[s_cd_dma].read_addr - uint32_t(uintptr_t(s_out->words))) / (CD_BLOCK_WORDS * 4)) % CD_BLOCKS;
    while (s_out->next != playing) {
        s_out->player.render(s_out->words + s_out->next * CD_BLOCK_WORDS, CD_BLOCK_WORDS / cd_audio::OVERSAMPLE);
        s_out->next = (s_out->next + 1) % CD_BLOCKS;
    }
    const uint32_t us = time_us_32() - started;
    if (us > s_render_max_us) s_render_max_us = us;
}

bool startOutput() {
    if (s_out) return true;
    size_t bytes = CD_BUFFER;
    auto* buffer = static_cast<uint8_t*>(malloc(bytes));
    if (!buffer) buffer = static_cast<uint8_t*>(malloc(bytes /= 2));
    auto* words = static_cast<uint32_t*>(memalign(1u << CD_RING_BITS, 1u << CD_RING_BITS));
    void* place = malloc(sizeof(Output));
    s_cd_dma = buffer && words && place ? dma_claim_unused_channel(false) : -1;
    if (s_cd_dma < 0) {
        free(buffer);
        free(words);
        free(place);
        return false;
    }
    memset(words, 0, 1u << CD_RING_BITS);
    s_out = new (place) Output(buffer, bytes, words);
    s_out->player.setTracks(s_tracks);
    startSlice(uint32_t(cd_audio::PWM_STEPS));
    dma_channel_config c = dma_channel_get_default_config(uint(s_cd_dma));
    channel_config_set_transfer_data_size(&c, DMA_SIZE_32);
    channel_config_set_read_increment(&c, true);
    channel_config_set_write_increment(&c, false);
    channel_config_set_ring(&c, false, CD_RING_BITS);
    channel_config_set_dreq(&c, pwm_get_dreq(s_slice));
    dma_irqn_set_channel_enabled(CD_IRQ, uint(s_cd_dma), true);
    irq_set_exclusive_handler(dma_get_irq_num(CD_IRQ), refill);
    irq_set_priority(dma_get_irq_num(CD_IRQ), 0xC0);  // after USB's
    irq_set_enabled(dma_get_irq_num(CD_IRQ), true);
    dma_channel_configure(uint(s_cd_dma), &c, &pwm_hw->slice[s_slice].cc, words,
                          dma_encode_transfer_count_with_self_trigger(CD_BLOCK_WORDS), true);
    return true;
}

void stopOutput() {
    if (!s_out) return;
    irq_set_enabled(dma_get_irq_num(CD_IRQ), false);
    irq_remove_handler(dma_get_irq_num(CD_IRQ), refill);
    dma_irqn_set_channel_enabled(CD_IRQ, uint(s_cd_dma), false);
    dma_channel_cleanup(uint(s_cd_dma));
    dma_channel_unclaim(uint(s_cd_dma));
    s_cd_dma = -1;
    free(s_out->words);
    free(s_out->buffer);
    s_out->~Output();
    free(s_out);
    s_out = nullptr;
    ramp(uint32_t(cd_audio::CENTRE), 0);
    pwm_set_enabled(s_slice, false);
}

void stop();

void serviceCd() {
    static uint32_t shown_volume = cd_audio::FULL_VOLUME;
    if (const uint32_t packed = s_link.packedVolume(); packed != shown_volume) {  // MODE SELECT, or a reset
        shown_volume = packed;
        const cd_audio::Volume v = cd_audio::Volume::unpack(packed);
        static const char* const FROM[] = {"muted", "left", "right", "both"};
        Serial.printf("AUDIO volume left=%u right=%u from=%s,%s\n", v.left, v.right, FROM[v.left_from & 3],
                      FROM[v.right_from & 3]);
    }
    if (!s_tracks) {  // nothing to play: requests are only stops
        cd_audio::Request r;
        if (s_link.take(r)) s_link.report(cd_audio::NONE, r.start);
        return;
    }
    if (!s_out) {
        if (!s_link.asked()) return;
        if (s_words) stop();  // the tone gives way
        if (!startOutput()) {
            cd_audio::Request r;
            if (!s_link.take(r)) return;
            const bool play = r.mode != cd_audio::Mode::Stop;
            s_link.report(play ? cd_audio::FAILED : cd_audio::NONE, r.start);
            if (play) Serial.println("# audio: no memory or DMA channel free");
            return;
        }
    }
    s_out->player.service([](uint64_t offset, void* data, size_t bytes) { return sd_card::readAudio(offset, data, bytes); });
    // What it's doing, a line at each change
    static uint8_t shown = cd_audio::NONE;
    static uint32_t shown_start = 0;
    const cd_audio::Player& p = s_out->player;
    if (p.status() == shown && (shown != cd_audio::PLAYING || p.start() == shown_start)) return;
    if (p.status() == cd_audio::PLAYING && !p.running()) return;  // once it has begun
    shown = p.status();
    shown_start = p.start();
    if (shown == cd_audio::PLAYING) {
        ++s_plays;
        Serial.printf("AUDIO playing track %u from %lu, %lu-%lu\n", s_tracks->at(p.position()) + 1u,
                      (unsigned long)p.position(), (unsigned long)p.start(), (unsigned long)p.end());
    } else {
        Serial.printf("AUDIO %s at %lu underruns=%lu\n",
                      shown == cd_audio::PAUSED      ? "paused"
                      : shown == cd_audio::COMPLETED ? "finished"
                      : shown == cd_audio::FAILED    ? "failed"
                                                     : "stopped",
                      (unsigned long)p.position(), (unsigned long)p.underruns());
    }
}

// ---- The test tone --------------------------------------------------------------

void start() {
    s_words = static_cast<uint32_t*>(memalign(1u << RING_BITS, 1u << RING_BITS));
    s_dma = s_words ? dma_claim_unused_channel(false) : -1;
    if (s_dma < 0) {
        free(s_words);
        s_words = nullptr;
        Serial.println("# audio: no memory or DMA channel free");
        return;
    }
    startSlice(audio_tone::PWM_STEPS);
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
    if (s_words) {
        stop();
    } else if (s_out && !s_out->player.stopped()) {
        Serial.println("# audio: a disc is playing");
    } else {
        stopOutput();
        start();
    }
}

cd_audio::Link* link() { return board::rev04() ? &s_link : nullptr; }

void playNext() {
    if (!s_tracks) {
        Serial.println("# audio: no disc with audio tracks (or not PCB rev 0.4)");
        return;
    }
    static unsigned track = 0;
    for (unsigned i = 0; i < s_tracks->count; ++i) {
        track = track % s_tracks->count + 1;
        if (!s_tracks->track[track - 1].audio) continue;
        s_link.play(s_tracks->track[track - 1].start,
                    track < s_tracks->count ? s_tracks->track[track].pregap : s_tracks->lead_out);
        return;
    }
}

Playing playing() {
    const uint8_t status = s_link.reported();
    const bool on = s_out && s_tracks && (status == cd_audio::PLAYING || status == cd_audio::PAUSED);
    return Playing{board::rev04(), status, uint8_t(on ? s_tracks->at(s_out->player.position()) + 1 : 0),
                   uint8_t(s_tracks ? s_tracks->count : 0), s_link.master()};
}

void stopPlaying() { s_link.stop(); }

void setDisc(const CdTracks* tracks) {
    stopOutput();
    s_tracks = tracks;
}

void printStats() {
    if (!board::rev04()) return;
    const cd_audio::Status status = s_link.reported();
    const cd_audio::Volume v = s_link.volume();
    Serial.printf(" audio=%02x audio_tracks=%u audio_plays=%lu audio_volume=%u/%u", unsigned(status),
                  s_tracks ? s_tracks->count : 0u, (unsigned long)s_plays, v.left, v.right);
    if (!s_out) return;
    const cd_audio::Player& p = s_out->player;
    Serial.printf(" audio_at=%lu audio_underruns=%lu audio_read_errors=%lu audio_lowest=%ld/%lu audio_irq_us=%lu",
                  (unsigned long)p.position(), (unsigned long)p.underruns(), (unsigned long)p.readErrors(),
                  long(p.lowest() == 0xFFFFFFFF ? -1 : long(p.lowest())), (unsigned long)s_out->buffer_bytes,
                  (unsigned long)s_render_max_us);
}

void service() {
    if (board::rev04()) serviceCd();
    if (!s_words) return;
    const uint32_t now = millis();
    if (now - s_started_ms >= TONE_MS)
        stop();
    else if (now - s_step_ms >= STEP_MS)
        play((s_step + 1) % STEP_COUNT);
}

}  // namespace audio_out
