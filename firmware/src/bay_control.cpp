#include "bay_control.h"

#include <cstring>

#include "audio_out.h"
#include "disc_change.h"
#include "disc_list.h"
#include "disc_titles.h"
#include "heap_limit.h"
#include "host_settings.h"
#include "mmc.h"
#include "sd_card.h"

namespace bay_control {
namespace {

constexpr size_t HEAP_LEFT = 16 * 1024;  // for the rest of the firmware: titles are only nice to have

DiscList s_list;
DiscTitles s_titles;

// STATUS's answer (mmc::BAY_STATUS_BYTES), little-endian
void status(uint8_t* out) {
    std::memset(out, 0, mmc::BAY_STATUS_BYTES);
    const disc_change::Report r = disc_change::report();
    out[0] = mmc::BAY_PROTOCOL;
    out[1] = r.changing;
    out[2] = r.result;
    out[3] = sd_card::mounted() && sd_card::media().usable();
    const audio_out::Playing p = audio_out::playing();
    out[4] = p.available;
    out[5] = p.status;
    out[6] = p.track;
    out[7] = p.tracks;
    out[8] = p.master;
    std::strncpy(reinterpret_cast<char*>(out) + 16, r.name, 65);
    std::strncpy(reinterpret_cast<char*>(out) + 84, r.note, mmc::BAY_STATUS_BYTES - 85);
}

// SETTINGS's answer (mmc::BAY_SETTINGS_BYTES)
void settings(uint8_t* out) {
    std::memset(out, 0, mmc::BAY_SETTINGS_BYTES);
    const host_settings::Report r = host_settings::report();
    out[0] = r.saving;
    out[1] = r.result;
    out[2] = r.cd_volume;
    out[3] = r.disc_counts;
    out[4] = uint8_t(r.activity_light + 1);  // 0 before 0.37.0-dev.17, which hadn't the setting
    out[5] = r.cd_unit;
    std::strncpy(reinterpret_cast<char*>(out) + 16, r.disc, 65);
    std::strncpy(reinterpret_cast<char*>(out) + 84, r.seek_timing, 16);
}

}  // namespace

bool request(uint8_t* b) {
    const uint8_t function = b[4];
    switch (function) {
        case mmc::BAY_STATUS:
            status(b);
            return true;
        case mmc::BAY_LIST:
            s_list.page(uint16_t(b[5] << 8 | b[6]), b);
            b[6] = s_list.state() == DiscList::READY && s_titles.any();
            return true;
        case mmc::BAY_TITLES:
            s_titles.page(s_list, uint16_t(b[5] << 8 | b[6]), b);
            return true;
        case mmc::BAY_REFRESH:
            if (s_list.state() == DiscList::READING) return true;
            s_list.start();
            s_titles.clear();
            if (!sd_card::listStart()) s_list.finish(false);
            return true;
        case mmc::BAY_DISC: {
            // A name from the list, or one of the two that need no card
            char name[65] = "";
            const unsigned n = unsigned(b[7] << 8 | b[8]);
            std::memcpy(name, b + 16, n < 64 ? n : 64);
            const bool built_in = std::strcmp(name, "none") == 0 || std::strcmp(name, "tools") == 0;
            return (built_in || s_list.has(name)) && disc_change::start(name);
        }
        case mmc::BAY_SETTINGS:
            settings(b);
            return true;
        case mmc::BAY_SET: {
            char line[mmc::BAY_SET_BYTES + 1] = "";
            const unsigned n = unsigned(b[7] << 8 | b[8]);
            std::memcpy(line, b + 16, n < mmc::BAY_SET_BYTES ? n : mmc::BAY_SET_BYTES);
            char* value = std::strchr(line, '=');
            if (!value) return false;
            *value++ = '\0';
            // A disc that's there: the drive would start empty without it
            if (std::strcmp(line, "cdrom") == 0 && std::strcmp(value, "tools") != 0 && !s_list.has(value)) return false;
            return host_settings::start(line, value);
        }
        default:
            return false;
    }
}

void service() {
    if (s_list.state() != DiscList::READING) return;
    char name[DiscList::NAME];
    static char text[DiscTitles::TEXT];
    size_t len;
    const int r = sd_card::listNext(name, sizeof name, text, sizeof text, len);
    if (r <= 0) {
        s_list.finish(r == 0);
        return;
    }
    s_list.add(name);
    if (len) s_titles.add(name, text, len, heapFree() >= HEAP_LEFT + s_titles.growth());
}

}  // namespace bay_control
