// The discs on the SD card, for SynthWifi's pages (wifi_link.h): .ISO and
// .CUE files in alphabetical order, each with its size, and the size and
// date of the cover (GAME.PNG) and info (GAME.TXT) beside it, if any. Pure
// C++, host-tested. Its memory comes from the heap as discs are added, so a
// drive with no SynthWifi never pays for it.
#pragma once

#include <strings.h>

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <type_traits>

#include "disc_list.h"

class DiscLibrary {
public:
    static constexpr size_t NAME = DiscList::NAME;
    static constexpr uint16_t MAX = 256;  // discs; 22 KB
    static constexpr uint16_t GROW = 16;  // 1.4 KB at a time

    static constexpr size_t BYTES_EACH = 88;

    // A file beside a disc. `size` 0: none. `stamp`: its FAT modify date and
    // time (date << 16 | time), so a page can tell a changed one.
    struct Beside {
        uint32_t size = 0;
        uint32_t stamp = 0;
    };
    enum class Kind : uint8_t { Cover, Info };

    ~DiscLibrary() { std::free(discs_); }

    void clear() { count_ = 0; }
    uint16_t count() const { return count_; }
    const char* name(uint16_t i) const { return discs_[i].name; }
    uint32_t kb(uint16_t i) const { return discs_[i].kb; }
    const Beside& beside(uint16_t i, Kind kind) const { return kind == Kind::Cover ? discs_[i].cover : discs_[i].info; }
    // Where `name` is, whatever the case; count() if it isn't.
    uint16_t find(const char* name) const {
        uint16_t i = 0;
        while (i < count_ && strcasecmp(discs_[i].name, name) != 0) ++i;
        return i;
    }

    // `may_grow`: whether there's heap to spare for GROW more. False if it
    // isn't a disc, or there's no room.
    bool add(const char* name, uint64_t bytes, bool may_grow) {
        if (!DiscList::isDisc(name) || count_ == MAX) return false;
        if (count_ == room_) {
            auto* bigger = may_grow ? static_cast<Disc*>(std::realloc(discs_, (room_ + GROW) * sizeof(Disc))) : nullptr;
            if (!bigger) return false;
            discs_ = bigger;
            room_ = uint16_t(room_ + GROW);
        }
        uint16_t at = count_;
        while (at && strcasecmp(name, discs_[at - 1].name) < 0) --at;
        std::memmove(&discs_[at + 1], &discs_[at], (count_ - at) * sizeof(Disc));
        discs_[at] = Disc{};
        std::strcpy(discs_[at].name, name);
        discs_[at].kb = uint32_t((bytes + 1023) / 1024);
        ++count_;
        return true;
    }

    // Records a .PNG or .TXT for every disc of the same name less its
    // extension; a .BIN is a .CUE's size (the sheet itself is a few hundred
    // bytes). Call once the discs are added.
    void addBeside(const char* name, uint64_t bytes, uint32_t stamp) {
        const size_t n = std::strlen(name);
        if (n < 5 || !bytes || bytes > 0xFFFFFFFFu) return;
        const bool cover = strcasecmp(name + n - 4, ".png") == 0;
        const bool bin = strcasecmp(name + n - 4, ".bin") == 0;
        if (!cover && !bin && strcasecmp(name + n - 4, ".txt") != 0) return;
        for (uint16_t i = 0; i < count_; ++i) {
            Disc& d = discs_[i];
            if (std::strlen(d.name) != n || strncasecmp(d.name, name, n - 4) != 0) continue;
            if (bin) {
                if (strcasecmp(d.name + n - 4, ".cue") == 0) d.kb = uint32_t((bytes + 1023) / 1024);
                continue;
            }
            (cover ? d.cover : d.info) = Beside{uint32_t(bytes), stamp};
        }
    }

private:
    struct Disc {
        char name[NAME] = "";
        uint32_t kb = 0;
        Beside cover, info;
    };
    static_assert(sizeof(Disc) == BYTES_EACH, "");
    static_assert(std::is_trivially_copyable<Disc>::value, "moved with memmove and realloc");

    Disc* discs_ = nullptr;
    uint16_t room_ = 0, count_ = 0;
};
