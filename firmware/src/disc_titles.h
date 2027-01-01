// The discs' full names, for the control program's menu
// (docs/windows-control.md): the `title=` line of the .TXT beside a disc
// (docs/synthwifi.md), found as its folder is read. Pure C++, host-tested;
// bay_control fills it. Only what's found takes heap: the .TXT's name less
// its extension and the title, one after the other.
#pragma once

#include <strings.h>

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>

#include "disc_list.h"

class DiscTitles {
public:
    static constexpr size_t TEXT = 1536;       // what is read of a .TXT
    static constexpr size_t TITLE = 65;        // a title of up to 64 bytes, and its NUL
    static constexpr size_t GROW = 1024;
    static constexpr size_t MAX = 32 * 1024;   // 256 of the longest

    DiscTitles() = default;
    DiscTitles(const DiscTitles&) = delete;
    DiscTitles& operator=(const DiscTitles&) = delete;
    ~DiscTitles() { std::free(text_); }

    void clear() { used_ = 0; }
    bool any() const { return used_ != 0; }
    // Heap that add() may ask for at once: the old and the new, while it copies.
    size_t growth() const { return room_ + GROW; }

    static bool isInfo(const char* name) {
        const size_t n = std::strlen(name);
        return n >= 5 && n <= 64 && name[0] != '.' && strcasecmp(name + n - 4, ".txt") == 0;
    }

    // The title in a .TXT's first `n` bytes: its first `title=` line, cut to
    // 64 bytes at a whole UTF-8 character. False if it has none.
    static bool find(const char* text, size_t n, char (&out)[TITLE]) {
        out[0] = '\0';
        if (n >= 3 && std::memcmp(text, "\xEF\xBB\xBF", 3) == 0) text += 3, n -= 3;  // Notepad's mark
        for (size_t at = 0; at < n;) {
            size_t a = at, b = at;
            while (b < n && text[b] != '\n') ++b;
            at = b + 1;
            while (a < b && space(text[a])) ++a;
            if (b - a < 5 || strncasecmp(text + a, "title", 5) != 0) continue;
            a += 5;
            while (a < b && space(text[a])) ++a;
            if (a == b || text[a] != '=') continue;
            ++a;
            while (a < b && space(text[a])) ++a;
            while (b > a && space(text[b - 1])) --b;
            size_t len = b - a;
            if (len >= TITLE) {
                len = TITLE - 1;
                while (len && (text[a + len] & 0xC0) == 0x80) --len;
                while (len && space(text[a + len - 1])) --len;
            }
            for (size_t i = 0; i < len; ++i) out[i] = space(text[a + i]) ? ' ' : text[a + i];
            out[len] = '\0';
            return len != 0;
        }
        return false;
    }

    // Keeps the title in .TXT file `name`, if it has one. `may_grow`: whether
    // there's heap to spare for growth().
    void add(const char* name, const char* text, size_t n, bool may_grow) {
        char title[TITLE];
        if (!isInfo(name) || !find(text, n, title)) return;
        const size_t stem = std::strlen(name) - 4, title_size = std::strlen(title) + 1;
        const size_t need = stem + 1 + title_size;
        if (used_ + need > room_) {
            if (!may_grow || room_ + GROW > MAX) return;
            auto* bigger = static_cast<char*>(std::realloc(text_, room_ + GROW));
            if (!bigger) return;
            text_ = bigger;
            room_ += GROW;
        }
        std::memcpy(text_ + used_, name, stem);
        text_[used_ + stem] = '\0';
        std::memcpy(text_ + used_ + stem + 1, title, title_size);
        used_ += need;
    }

    // Disc `name`'s title, or "".
    const char* of(const char* name) const {
        const size_t n = std::strlen(name);
        for (size_t at = 0; at < used_;) {
            const size_t stem = std::strlen(text_ + at);
            const char* title = text_ + at + stem + 1;
            if (n == stem + 4 && strncasecmp(text_ + at, name, stem) == 0) return title;
            at += stem + 1 + std::strlen(title) + 1;
        }
        return "";
    }

    // DiscList::page's 512 bytes, with each disc's title in place of its name.
    void page(const DiscList& list, uint16_t first, uint8_t* out) const {
        list.page(first, out);
        for (uint16_t i = 0; i < DiscList::PER_PAGE; ++i) {
            char* entry = reinterpret_cast<char*>(out) + DiscList::HEADER + i * DiscList::NAME;
            const char* title = entry[0] ? of(entry) : "";
            std::memset(entry, 0, DiscList::NAME);
            std::memcpy(entry, title, std::strlen(title));
        }
    }

private:
    static bool space(char c) { return static_cast<unsigned char>(c) <= ' '; }

    char* text_ = nullptr;
    size_t room_ = 0, used_ = 0;
};
