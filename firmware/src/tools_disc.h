// The tools disc: the Windows programs that come with the drive, as a CD built
// into the firmware (scripts/embed_tools.py), so they need no SD card and
// always match it. `cdrom = tools`, or console `M tools`.
#pragma once

#include <cstring>

#include "block_source.h"
#include "tools_iso.h"

class ToolsDisc : public BlockSource {
public:
    // At least 4 s, the shortest a CD's track may be; zeros after the image
    uint32_t sectors() const override { return tools_iso::SECTORS > 1200 ? tools_iso::SECTORS : 1200; }
    bool read(uint32_t lba, uint16_t words[256]) override {
        if (lba >= sectors()) return false;
        if (lba < tools_iso::FIRST_SECTOR || lba >= tools_iso::SECTORS)
            std::memset(words, 0, 512);
        else
            std::memcpy(words, tools_iso::WORDS + (lba - tools_iso::FIRST_SECTOR) * 128, 512);
        return true;
    }
};
