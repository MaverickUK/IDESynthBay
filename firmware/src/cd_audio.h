// Playing a disc's audio tracks (docs/atapi.md, CD audio). Pure C++, host-tested.
//
//   Link       what the host asked for (core 1: PLAY, PAUSE, STOP...) and how
//              far it has got (core 0), without either core waiting
//   Upsampler  44.1 kHz samples to the PWM's levels, four for each
//   Player     core 0: reads ahead from the image into a ring; its interrupt
//              turns the ring into PWM levels
//
// The hardware (PWM, DMA, the interrupt) is audio_out's.
#pragma once

#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>

#include "cd_tracks.h"

#if defined(__ARM_FEATURE_DSP)
#include <arm_acle.h>
#endif

namespace cd_audio {

// READ SUB-CHANNEL's audio status codes.
enum Status : uint8_t { PLAYING = 0x11, PAUSED = 0x12, COMPLETED = 0x13, FAILED = 0x14, NONE = 0x15 };

enum class Mode : uint8_t { Stop, Play, Pause };

// The whole of what the host wants, not a step towards it: core 0 may miss a
// PLAY that a PAUSE followed at once, and still does the right thing.
struct Request {
    uint32_t generation;  // new for each PLAY and SEEK
    uint32_t start, end;  // frames; `end` isn't played
    Mode mode;
};

// The audio control mode page's ports: which of the disc's channels each
// output plays (bit 0 left, bit 1 right; both: their average; none: silence),
// and how loud (255: as on the disc).
struct Volume {
    uint8_t left_from = 1, left = 255, right_from = 2, right = 255;
    __attribute__((always_inline)) uint32_t pack() const {
        return uint32_t(left_from) | uint32_t(left) << 8 | uint32_t(right_from) << 16 | uint32_t(right) << 24;
    }
    __attribute__((always_inline)) static Volume unpack(uint32_t v) {
        return Volume{uint8_t(v), uint8_t(v >> 8), uint8_t(v >> 16), uint8_t(v >> 24)};
    }
};
constexpr uint32_t FULL_VOLUME = 1u | 255u << 8 | 2u << 16 | 255u << 24;  // Volume{}.pack()

class Link {
public:
    // Set by core 1, taken at once by the player's interrupt.
    __attribute__((always_inline)) void setVolume(const Volume& v) { volume_.store(v.pack(), relaxed); }
    // On top of that, for both sides: the control program's. A reset leaves it.
    __attribute__((always_inline)) void setMaster(uint8_t v) { master_.store(v, relaxed); }
    __attribute__((always_inline)) uint8_t master() const { return uint8_t(master_.load(relaxed)); }
    __attribute__((always_inline)) uint32_t packedVolume() const { return volume_.load(relaxed); }
    __attribute__((always_inline)) Volume volume() const { return Volume::unpack(packedVolume()); }

    // ---- Core 1 (always inlined: an out-of-line copy would be in flash) ----

    __attribute__((always_inline)) void play(uint32_t start, uint32_t end) { post(Mode::Play, start, end, true, PLAYING, start); }
    // Stopped, the pickup at `lba`: SEEK, and a disc change (0).
    __attribute__((always_inline)) void seek(uint32_t lba) { post(Mode::Stop, lba, lba, true, NONE, lba); }
    __attribute__((always_inline)) void stop() {
        uint32_t at = position();
        post(Mode::Stop, start_.load(relaxed), end_.load(relaxed), false, NONE, at);
    }
    // False if nothing is playing (or paused, for resume): the command's error.
    __attribute__((always_inline)) bool pause() {
        Status s = status();
        if (s == PAUSED) return true;
        if (s != PLAYING) return false;
        uint32_t at = position();
        post(Mode::Pause, start_.load(relaxed), end_.load(relaxed), false, PAUSED, at);
        return true;
    }
    __attribute__((always_inline)) bool resume() {
        Status s = status();
        if (s == PLAYING) return true;
        if (s != PAUSED) return false;
        uint32_t at = position();
        post(Mode::Play, start_.load(relaxed), end_.load(relaxed), false, PLAYING, at);
        return true;
    }
    // Core 0's report once it has the latest request; until then, what that asked for.
    __attribute__((always_inline)) Status status() const {
        uint32_t r = report_.load(relaxed);
        return current(r) ? Status(0x10 | ((r >> 20) & 7)) : expected_;
    }
    __attribute__((always_inline)) uint32_t position() const {
        uint32_t r = report_.load(relaxed);
        return current(r) ? r & 0xFFFFF : expected_at_;
    }

    // ---- Core 0 ------------------------------------------------------------

    // A request not yet taken. False too while core 1 is writing one: next time.
    bool take(Request& r) {
        uint32_t s = seq_.load(std::memory_order_acquire);
        if (s == taken_ || (s & 1)) return false;
        r = Request{generation_.load(relaxed), start_.load(relaxed), end_.load(relaxed), Mode(mode_.load(relaxed))};
        std::atomic_thread_fence(std::memory_order_acquire);
        if (seq_.load(relaxed) != s) return false;
        taken_ = s;
        return true;
    }
    // A request to play is waiting to be taken.
    bool asked() const {
        return seq_.load(std::memory_order_acquire) != taken_ && Mode(mode_.load(relaxed)) != Mode::Stop;
    }
    Status reported() const { return Status(0x10 | ((report_.load(relaxed) >> 20) & 7)); }
    // Answers the request taken last.
    void report(Status status, uint32_t at) {
        report_.store(tag(taken_) | uint32_t(status & 7) << 20 | (at & 0xFFFFF), relaxed);
    }

private:
    static constexpr std::memory_order relaxed = std::memory_order_relaxed;
    __attribute__((always_inline)) static uint32_t tag(uint32_t seq) { return (seq >> 1) << 23; }
    __attribute__((always_inline)) bool current(uint32_t r) const { return (r & 0xFF800000u) == tag(seq_.load(relaxed)); }
    __attribute__((always_inline)) void post(Mode mode, uint32_t start, uint32_t end, bool fresh, Status expected, uint32_t at) {
        expected_ = expected;
        expected_at_ = at;
        uint32_t s = seq_.load(relaxed);
        seq_.store(s + 1, relaxed);  // odd: being written
        std::atomic_thread_fence(std::memory_order_release);
        start_.store(start, relaxed);
        end_.store(end, relaxed);
        mode_.store(uint32_t(mode), relaxed);
        if (fresh) generation_.store(generation_.load(relaxed) + 1, relaxed);
        seq_.store(s + 2, std::memory_order_release);
    }

    std::atomic<uint32_t> seq_{0}, start_{0}, end_{0}, mode_{0}, generation_{0};
    std::atomic<uint32_t> volume_{FULL_VOLUME}, master_{255};
    std::atomic<uint32_t> report_{uint32_t(NONE & 7) << 20};
    Status expected_ = NONE;  // core 1's
    uint32_t expected_at_ = 0;
    uint32_t taken_ = 0;      // core 0's
};

constexpr uint32_t SAMPLE_RATE = 44100;
constexpr unsigned OVERSAMPLE = 4;
// 1,134 PWM steps of the 200 MHz clock: 176,367 Hz, four levels a sample,
// 0.02% slow (a third of a cent).
constexpr uint32_t PWM_CLOCK = 200000000;
constexpr int PWM_STEPS = int((PWM_CLOCK + SAMPLE_RATE * OVERSAMPLE / 2) / (SAMPLE_RATE * OVERSAMPLE));
constexpr int CENTRE = PWM_STEPS / 2;
// A full-scale sample's swing either way: 2 V peak to peak of the pin's 3.3,
// what a sound card's CD input takes.
constexpr int SWING = PWM_STEPS * 3 / 10;

// Each sample becomes four PWM levels through a 32-tap low-pass filter (a
// sample simply held would leave strong images above 22 kHz), and what
// rounding to a level loses is carried into the next (noise shaping: most of
// the rounding noise moves above hearing).
class Upsampler {
public:
    static constexpr unsigned TAPS = 8;  // per output phase

    Upsampler() {
        const double pi = 3.14159265358979323846;
        const unsigned n = TAPS * OVERSAMPLE;
        for (unsigned p = 0; p < OVERSAMPLE; ++p) {
            double c[TAPS], sum = 0;
            for (unsigned k = 0; k < TAPS; ++k) {
                double i = double(k * OVERSAMPLE + p);
                double x = (i - (n - 1) / 2.0) / OVERSAMPLE;
                double window = 0.54 - 0.46 * std::cos(2 * pi * (i + 0.5) / n);
                c[k] = std::sin(pi * x) / (pi * x) * window;  // x is never 0: n is even
                sum += c[k];
            }
            // Each phase adds up to 1, so a steady level stays steady.
            for (unsigned k = 0; k < TAPS; ++k) coefficient_[p][k] = int16_t(std::lround(c[k] / sum * 16384));
        }
    }

    // `bias`: the level silence sits at (CENTRE, once the output has settled).
    void push(int16_t left, int16_t right, int bias, uint32_t out[OVERSAMPLE]) {
        at_ = at_ ? at_ - 1 : TAPS - 1;
        // Twice, so the newest TAPS are always in a row from at_
        left_[at_] = left_[at_ + TAPS] = left;
        right_[at_] = right_[at_ + TAPS] = right;
        for (unsigned p = 0; p < OVERSAMPLE; ++p) {
            uint32_t l = level(left_ + at_, coefficient_[p], left_error_, bias);
            uint32_t r = level(right_ + at_, coefficient_[p], right_error_, bias);
            out[p] = r << 16 | l;  // the slice's compare register: channel A low
        }
    }

private:
    __attribute__((always_inline)) static uint32_t level(const int16_t* x, const int16_t* c, int32_t& error, int bias) {
        int32_t sum = 0;
#if defined(__ARM_FEATURE_DSP)
#pragma GCC unroll 4
        for (unsigned k = 0; k < TAPS; k += 2) {  // two taps an instruction
            int16x2_t a, b;
            std::memcpy(&a, x + k, 4);
            std::memcpy(&b, c + k, 4);
            sum = __smlad(a, b, sum);
        }
#else
        for (unsigned k = 0; k < TAPS; ++k) sum += x[k] * c[k];
#endif
        // Q14 samples to PWM steps in Q15
        int32_t v = (sum >> 14) * SWING + error;
        int32_t steps = (v + (1 << 14)) >> 15;
        error = v - steps * 32768;
        steps += bias;
        return uint32_t(steps < 0 ? 0 : steps > PWM_STEPS ? PWM_STEPS : steps);
    }

    int16_t coefficient_[OVERSAMPLE][TAPS];
    int16_t left_[2 * TAPS] = {}, right_[2 * TAPS] = {};
    unsigned at_ = 0;
    int32_t left_error_ = 0, right_error_ = 0;
};

// service() runs in core 0's loop, render() in an interrupt on the same core,
// which may come at any point of service() but is never interrupted by it.
class Player {
public:
    static constexpr size_t CHUNK = 4096;  // the most read at once: under 1 ms, so a disk read waiting isn't held up
    static constexpr size_t PREFILL = 16384;  // before it starts, or starts again after running dry: 93 ms

    // `ring`: `size` bytes, a power of two of at least 2 * PREFILL, 4-byte aligned.
    Player(Link& link, uint8_t* ring, size_t size) : link_(link), ring_(ring), size_(uint32_t(size)) {}

    // The disc put in; only with nothing playing (stopped(), or a new Player).
    void setTracks(const CdTracks* tracks) { tracks_ = tracks; }

    // One step: takes a request, reads at most one CHUNK by
    // `read(offset, dest, bytes)` (false: failed), reports where it is.
    // True if it read, and so took time.
    template <typename Read>
    bool service(Read&& read) {
        Request r;
        if (link_.take(r)) accept(r);
        bool did_read = false;
        if (phase_ == Phase::Restart && quiet_.load(relaxed)) restart();
        if (phase_ == Phase::Active) {
            did_read = fill(read);
            run();
        }
        report();
        return did_read;
    }

    // The interrupt: the next `samples` samples, OVERSAMPLE words each.
    void render(uint32_t* words, size_t samples) {
        uint32_t tail = tail_.load(relaxed);
        const uint32_t head = head_.load(std::memory_order_acquire);
        bool on = run_.load(relaxed);
        if (const uint32_t v = link_.packedVolume(); v != volume_ || link_.master() != master_) setVolume(v);
        if (!on && !gain_ && bias_ == CENTRE && silent_ >= Upsampler::TAPS) {  // silence between tracks costs nothing
            for (size_t i = 0; i < samples * OVERSAMPLE; ++i) words[i] = uint32_t(CENTRE) << 16 | uint32_t(CENTRE);
            quiet_.store(true, relaxed);
            return;
        }
        for (size_t i = 0; i < samples; ++i, words += OVERSAMPLE) {
            if (bias_ < CENTRE) {  // the resting level comes up gently, or it's a loud click
                if (++bias_count_ == 2) {
                    bias_count_ = 0;
                    ++bias_;
                }
            }
            int32_t left = 0, right = 0;
            if ((on || gain_) && tail == head) {  // dry: the end, or the card didn't keep up
                if (on && !all_read_.load(relaxed)) underruns_.store(underruns_.load(relaxed) + 1, relaxed);
                on = false;
                gain_ = 0;
                run_.store(false, relaxed);
            } else if (on || gain_) {
                if (on)
                    gain_ = gain_ < FULL ? gain_ + FADE : FULL;
                else
                    gain_ -= FADE;
                int16_t s[2];
                std::memcpy(s, ring_ + (tail & (size_ - 1)), 4);  // little-endian, left first, as on the disc
                tail += 4;
                left = s[0] * gain_ / FULL;
                right = s[1] * gain_ / FULL;
                if (!as_recorded_) mix(left, right);
            }
            silent_ = left || right ? 0 : silent_ + 1;
            up_.push(int16_t(left), int16_t(right), bias_, words);
        }
        tail_.store(tail, std::memory_order_release);
        quiet_.store(gain_ == 0, relaxed);
        settled_.store(bias_ == CENTRE, relaxed);
    }

    bool running() const { return run_.load(relaxed); }
    // Nothing playing or about to: the disc may go.
    bool stopped() const { return phase_ == Phase::Idle && quiet_.load(relaxed); }
    Status status() const { return status_; }
    uint32_t position() const { return at_; }
    uint32_t start() const { return start_; }
    uint32_t end() const { return end_; }
    uint32_t underruns() const { return underruns_.load(relaxed); }
    uint32_t readErrors() const { return read_errors_; }
    uint32_t lowest() const { return lowest_; }  // the fewest bytes left in the ring while playing

private:
    // The new volume's four gains (each output from each channel), which mix() steps to.
    void setVolume(uint32_t packed) {
        volume_ = packed;
        master_ = link_.master();
        const Volume v = Volume::unpack(packed);
        const uint8_t from[2] = {v.left_from, v.right_from}, level[2] = {v.left, v.right};
        for (unsigned o = 0; o < 2; ++o) {
            const int full = (level[o] + (level[o] >> 7)) * (master_ + (master_ >> 7)) / 256;  // 255 is 256: as recorded
            for (unsigned c = 0; c < 2; ++c) target_[o][c] = !(from[o] & (1u << c)) ? 0 : (from[o] & 3) == 3 ? full / 2 : full;
        }
        as_recorded_ = false;
    }

    // One step a sample towards the volume asked for: at most 6 ms, no click.
    void mix(int32_t& left, int32_t& right) {
        bool there = true;
        for (unsigned o = 0; o < 2; ++o)
            for (unsigned c = 0; c < 2; ++c) {
                int& g = mix_[o][c];
                const int t = target_[o][c];
                if (g != t) {
                    g += g < t ? 1 : -1;
                    there = false;
                }
            }
        const int32_t l = left, r = right;
        left = (l * mix_[0][0] + r * mix_[0][1]) / FULL;
        right = (l * mix_[1][0] + r * mix_[1][1]) / FULL;
        as_recorded_ = there && volume_ == FULL_VOLUME && master_ == 255;
    }

    static constexpr std::memory_order relaxed = std::memory_order_relaxed;
    static constexpr int FULL = 256, FADE = 4;  // 64 samples, 1.5 ms: pausing doesn't click
    enum class Phase : uint8_t { Idle, Restart, Active };

    void accept(const Request& r) {
        mode_ = r.mode;
        if (r.generation != generation_) {
            generation_ = r.generation;
            run_.store(false, relaxed);
            at_ = next_start_ = r.start;
            next_end_ = r.end;
            phase_ = r.mode == Mode::Stop || !tracks_ ? Phase::Idle : Phase::Restart;
            status_ = phase_ == Phase::Idle ? (r.mode == Mode::Stop ? NONE : FAILED) : PLAYING;
        } else if (r.mode == Mode::Stop) {
            run_.store(false, relaxed);
            phase_ = Phase::Idle;
            status_ = NONE;
        }
        if (phase_ != Phase::Idle) status_ = mode_ == Mode::Pause ? PAUSED : PLAYING;
    }

    void restart() {  // the interrupt is quiet: it leaves the ring alone
        start_ = next_start_;
        end_ = next_end_;
        total_ = (end_ - start_) * CD_AUDIO_FRAME_BYTES;
        head_.store(0, relaxed);
        tail_.store(0, relaxed);
        all_read_.store(total_ == 0, relaxed);
        failures_ = 0;
        phase_ = Phase::Active;
    }

    uint32_t level() const { return head_.load(relaxed) - tail_.load(std::memory_order_acquire); }

    template <typename Read>
    bool fill(Read&& read) {
        if (all_read_.load(relaxed)) return false;
        const uint32_t have = level(), head = head_.load(relaxed);
        if (run_.load(relaxed) && have < lowest_) lowest_ = have;
        if (size_ - have < CHUNK) return false;
        const uint32_t lba = start_ + head / CD_AUDIO_FRAME_BYTES, into = head % CD_AUDIO_FRAME_BYTES;
        const uint8_t i = tracks_->at(lba);
        const CdTrack& t = tracks_->track[i];
        const bool silent = lba < t.stored;  // a gap the file leaves out
        const uint32_t to = silent ? t.stored : i + 1 < tracks_->count ? tracks_->track[i + 1].pregap : tracks_->lead_out;
        uint32_t n = CHUNK;
        const uint64_t offset = silent ? 0 : t.offset + uint64_t(lba - t.stored) * CD_AUDIO_FRAME_BYTES + into;
        n -= uint32_t(offset % 512);  // then whole sectors, straight into the ring
        const uint32_t run_left = (to - lba) * CD_AUDIO_FRAME_BYTES - into;
        if (n > run_left) n = run_left;
        if (n > total_ - head) n = total_ - head;
        const uint32_t place = head & (size_ - 1);
        if (n > size_ - place) n = size_ - place;
        if (silent) {
            std::memset(ring_ + place, 0, n);
        } else if (!read(offset, ring_ + place, size_t(n))) {
            ++read_errors_;
            if (++failures_ >= 3) {
                run_.store(false, relaxed);
                phase_ = Phase::Idle;
                status_ = FAILED;
            }
            return true;
        }
        failures_ = 0;
        head_.store(head + n, std::memory_order_release);
        if (head + n == total_) all_read_.store(true, relaxed);
        return !silent;
    }

    void run() {
        if (phase_ != Phase::Active) return;
        if (mode_ != Mode::Play) {
            run_.store(false, relaxed);
            return;
        }
        if (run_.load(relaxed) || !quiet_.load(relaxed) || !settled_.load(relaxed)) return;
        const bool all = all_read_.load(relaxed);
        if (all && level() == 0) {
            phase_ = Phase::Idle;
            status_ = COMPLETED;
            at_ = end_;
        } else if (all || level() >= PREFILL) {
            run_.store(true, relaxed);
        }
    }

    void report() {
        if (phase_ == Phase::Active) {
            at_ = start_ + tail_.load(relaxed) / CD_AUDIO_FRAME_BYTES;
        }
        link_.report(status_, at_);
    }

    Link& link_;
    uint8_t* ring_;
    uint32_t size_;
    const CdTracks* tracks_ = nullptr;

    // service()'s
    Phase phase_ = Phase::Idle;
    Mode mode_ = Mode::Stop;
    Status status_ = NONE;
    uint32_t generation_ = 0;
    uint32_t next_start_ = 0, next_end_ = 0;
    uint32_t start_ = 0, end_ = 0, total_ = 0, at_ = 0;
    unsigned failures_ = 0;
    uint32_t read_errors_ = 0;
    uint32_t lowest_ = 0xFFFFFFFF;

    // Shared: bytes since the start, so head - tail is what the ring holds
    std::atomic<uint32_t> head_{0}, tail_{0};
    std::atomic<bool> run_{false}, all_read_{true}, quiet_{true}, settled_{false};
    std::atomic<uint32_t> underruns_{0};

    // render()'s
    Upsampler up_;
    int gain_ = 0;
    uint32_t volume_ = FULL_VOLUME;
    int master_ = 255;
    bool as_recorded_ = true;  // at full volume, nothing to work out
    int target_[2][2] = {{FULL, 0}, {0, FULL}}, mix_[2][2] = {{FULL, 0}, {0, FULL}};
    unsigned silent_ = 0;  // samples of silence pushed in a row
    int bias_ = 0;
    unsigned bias_count_ = 0;
};

}  // namespace cd_audio
