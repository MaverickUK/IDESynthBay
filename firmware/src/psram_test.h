// The PSRAM pattern test's logic (psram.cpp runs it on the chip; host-tested
// in test/native/test_psram_test.cpp). Free of Arduino and SDK headers.
//
// Each pass writes every word, then reads every word back and checks it, a
// chunk at a time so core 0 can serve the drive between chunks. A word's
// value depends on its index and the pass:
//   - index * an odd constant is different for every word, so an address line
//     stuck or shorted (two addresses landing on one word) reads back wrong;
//   - every other pass is inverted, so every bit is seen both 0 and 1;
//   - the pass number is mixed in, so a word that kept the last pass's value
//     (a write that never reached the chip) is caught.
#pragma once

#include <cstddef>
#include <cstdint>

namespace psram_test {

inline uint32_t pattern(uint32_t index, uint32_t pass) {
    uint32_t v = index * 0x9E3779B1u ^ pass * 0x85EBCA77u;
    return (pass & 1) ? ~v : v;
}

struct Error {
    uint32_t index;
    uint32_t expected;
    uint32_t got;
};

// Steps through passes over `words` words. Mem is anything indexable as
// uint32_t (a volatile pointer to the chip, or a vector in the host tests).
class Runner {
public:
    explicit Runner(uint32_t words) : words_(words) {}

    // One chunk of up to `chunk` words. Returns true when this call finished
    // a pass (writes and checks). Calls `onError` for each wrong word.
    template <typename Mem, typename OnError>
    bool step(Mem& mem, uint32_t chunk, OnError&& onError) {
        uint32_t end = next_ + chunk;
        if (end > words_) end = words_;
        if (!checking_) {
            for (uint32_t i = next_; i < end; ++i) mem[i] = pattern(i, pass_);
        } else {
            for (uint32_t i = next_; i < end; ++i) {
                uint32_t want = pattern(i, pass_);
                uint32_t got = mem[i];
                if (got != want) {
                    ++errors_;
                    ++pass_errors_;
                    onError(Error{i, want, got});
                }
            }
        }
        next_ = end;
        if (next_ < words_) return false;
        next_ = 0;
        if (!checking_) {
            checking_ = true;
            return false;
        }
        checking_ = false;
        last_pass_errors_ = pass_errors_;
        pass_errors_ = 0;
        ++pass_;
        return true;
    }

    uint32_t words() const { return words_; }
    uint32_t passes() const { return pass_; }             // passes finished
    uint32_t errors() const { return errors_; }           // wrong words, all passes
    uint32_t lastPassErrors() const { return last_pass_errors_; }
    uint32_t passErrors() const { return pass_errors_; }  // in the pass running
    bool checking() const { return checking_; }
    uint32_t position() const { return next_; }

private:
    uint32_t words_;
    uint32_t next_ = 0;
    uint32_t pass_ = 0;
    bool checking_ = false;
    uint32_t errors_ = 0;
    uint32_t pass_errors_ = 0;
    uint32_t last_pass_errors_ = 0;
};

}  // namespace psram_test
