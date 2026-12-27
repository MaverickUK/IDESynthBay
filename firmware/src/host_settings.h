// The settings the control program in Windows may change
// (docs/windows-control.md), saved in HDDSYNTH.INI and used from then on
// (disks.cpp). Core 0 only.
#pragma once

#include <cstdint>

namespace host_settings {

// True if it will be saved, by service(); the report says how that went.
// False: another is being saved. drive_config::setFromHost() decides what's allowed.
bool start(const char* key, const char* value);
void service();  // from loop(), once a millisecond

struct Report {
    bool saving;
    uint8_t result;           // the last one: 0 none yet, 1 saved, 2 not
    uint8_t cd_volume;        // 0-100
    bool disc_counts;         // `cdrom` says which disc is in at power-on (device1 or device0 = cdrom)
    const char* disc;         // `cdrom`
    const char* seek_timing;
    uint8_t activity_light;   // activity_light::Setting
    uint8_t cd_unit;          // the CD-ROM drive is device 0 or 1
};
Report report();

}  // namespace host_settings
