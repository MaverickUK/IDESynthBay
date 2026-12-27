// Changing the CD-ROM's disc at run time (disks.cpp): console `M`, and the
// control program (bay_control). Core 0 only.
#pragma once

#include <cstdint>

namespace disc_change {

// A disc on the card, `tools`, `test` or `none`. False: no CD-ROM drive, or a
// change is under way already. It then goes on by itself.
bool start(const char* name);

struct Report {
    bool changing;
    uint8_t result;    // the last change: 0 none yet, 1 done, 2 the disc couldn't be used (the drive is empty)
    const char* name;  // the disc in the drive, "" for none; while changing, the one to come
    const char* note;  // with result 2: why
};
Report report();

}  // namespace disc_change
