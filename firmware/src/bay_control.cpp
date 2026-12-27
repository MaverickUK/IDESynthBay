#include "bay_control.h"

#include <cstring>

#include "audio_out.h"
#include "disc_change.h"
#include "disc_list.h"
#include "mmc.h"
#include "sd_card.h"

namespace bay_control {
namespace {

DiscList s_list;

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

}  // namespace

bool request(uint8_t* b) {
    const uint8_t function = b[4];
    switch (function) {
        case mmc::BAY_STATUS:
            status(b);
            return true;
        case mmc::BAY_LIST:
            s_list.page(uint16_t(b[5] << 8 | b[6]), b);
            return true;
        case mmc::BAY_REFRESH:
            if (s_list.state() == DiscList::READING) return true;
            s_list.start();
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
        default:
            return false;
    }
}

void service() {
    if (s_list.state() != DiscList::READING) return;
    char name[DiscList::NAME];
    const int r = sd_card::listNext(name, sizeof name);
    if (r > 0)
        s_list.add(name);
    else
        s_list.finish(r == 0);
}

}  // namespace bay_control
