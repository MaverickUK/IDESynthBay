// The discs on the SD card, for the control program's menu
// (docs/windows-control.md): .ISO and .CUE files, in alphabetical order, given
// to it a page at a time. Pure C++, host-tested; bay_control fills it. Its
// memory comes from the heap as names are added.
#pragma once

#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <cstring>

class DiscList {
public:
    static constexpr size_t NAME = 66;     // a name of up to 64 characters, its NUL, and one to spare
    static constexpr uint16_t MAX = 256;   // discs; 17 KB
    static constexpr size_t PAGE = 512;
    static constexpr size_t HEADER = 16;
    static constexpr uint16_t PER_PAGE = (PAGE - HEADER) / NAME;
    enum State : uint8_t { NONE, READING, READY, NO_CARD };

    ~DiscList() { std::free(names_); }

    void start() {
        count_ = 0;
        state_ = READING;
    }
    void finish(bool ok) {
        state_ = ok ? READY : NO_CARD;
        if (!ok) count_ = 0;
        ++generation_;
    }
    State state() const { return state_; }
    uint16_t count() const { return count_; }
    const char* name(uint16_t i) const { return names_ + i * NAME; }

    static bool isDisc(const char* name) {
        const size_t n = std::strlen(name);
        // '?' is what a character that isn't ASCII reads as: such a name couldn't be opened again
        if (n < 5 || n > 64 || name[0] == '.' || std::strchr(name, '?')) return false;
        return compare(name + n - 4, ".iso") == 0 || compare(name + n - 4, ".cue") == 0;
    }

    // False if it isn't a disc, or there's no room.
    bool add(const char* name) {
        if (!isDisc(name) || count_ == MAX) return false;
        if (count_ == room_) {
            auto* bigger = static_cast<char*>(std::realloc(names_, (room_ + 32u) * NAME));
            if (!bigger) return false;
            names_ = bigger;
            room_ = uint16_t(room_ + 32);
        }
        uint16_t at = count_;
        while (at && compare(name, names_ + (at - 1) * NAME) < 0) --at;
        std::memmove(names_ + (at + 1) * NAME, names_ + at * NAME, (count_ - at) * NAME);
        std::memset(names_ + at * NAME, 0, NAME);
        std::strcpy(names_ + at * NAME, name);
        ++count_;
        return true;
    }

    // Whether it's one of them, once they're all in.
    bool has(const char* name) const {
        if (state_ != READY) return false;
        for (uint16_t i = 0; i < count_; ++i)
            if (std::strcmp(names_ + i * NAME, name) == 0) return true;
        return false;
    }

    // PAGE bytes: the count and generation (16-bit, low byte first), the state,
    // names per page, then the names from `first` on, NAME bytes each.
    void page(uint16_t first, uint8_t* out) const {
        std::memset(out, 0, PAGE);
        const uint16_t n = state_ == READY ? count_ : 0;
        out[0] = uint8_t(n);
        out[1] = uint8_t(n >> 8);
        out[2] = uint8_t(generation_);
        out[3] = uint8_t(generation_ >> 8);
        out[4] = state_;
        out[5] = uint8_t(PER_PAGE);
        for (uint16_t i = 0; i < PER_PAGE && first < n && i < n - first; ++i)
            std::memcpy(out + HEADER + i * NAME, names_ + (first + i) * NAME, NAME);
    }

private:
    static int compare(const char* a, const char* b) {  // whatever the case
        for (;; ++a, ++b) {
            const int x = std::tolower(static_cast<unsigned char>(*a)), y = std::tolower(static_cast<unsigned char>(*b));
            if (x != y || !x) return x - y;
        }
    }

    char* names_ = nullptr;
    uint16_t room_ = 0, count_ = 0, generation_ = 0;
    State state_ = NONE;
};
