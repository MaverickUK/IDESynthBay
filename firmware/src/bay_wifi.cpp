#include "bay_wifi.h"

#include <Arduino.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <new>

#include "version.h"

#if FIRMWARE_SLICE != 0

// main_state.h's, then this file's own
#include "activity.h"
#include "activity_link.h"
#include "ata_device.h"
#include "auto_bus.h"
#include "block_source.h"
#include "bus_observer.h"
#include "bus_sample.h"
#include "command_history.h"
#include "core1_ram.h"
#include "fetch_mailbox.h"
#include "hdcd_device.h"
#include "ide_bus.h"
#include "ide_table.h"
#include "pio_plan.h"
#include "spsc_ring.h"
#include "trace_format.h"
#include "audio_out.h"
#include "cd_audio.h"
#include "disc_change.h"
#include "drive_config.h"
#include "heap_limit.h"
#include "host_settings.h"
#include "main_state.h"
#include "sd_card.h"
#include "sentence.h"
#include "wifi_link.h"

namespace bay_wifi {
namespace {

constexpr size_t HEAP_LEFT = 16 * 1024;  // for the rest of the firmware

class RealBay final : public wifi_link::Bay {
public:
    void status(wifi_link::Status& out) const override {
        const disc_change::Report disc = disc_change::report();
        const host_settings::Report set = host_settings::report();
        const audio_out::Playing audio = audio_out::playing();
        out.firmware = FIRMWARE_VERSION;
        out.disk = g_device0_cdrom ? "" : strcmp(g_disk_name, "image") == 0 ? g_image_name : g_disk_name;
        out.cd_unit = g_device0_cdrom ? 0 : g_device1_cdrom ? 1 : -1;
        out.disc = disc.name;
        out.changing = disc.changing;
        out.disc_note = !disc.changing && disc.result == 2 ? disc.note[0] ? disc.note : "it couldn't be used" : "";
        out.card = sd_card::mounted() && sd_card::media().usable();
        if (audio.available)
            out.audio = audio.status == cd_audio::PLAYING ? "playing" : audio.status == cd_audio::PAUSED ? "paused" : "stopped";
        out.track = audio.track;
        out.tracks = audio.tracks;
        out.volume = set.cd_volume;
    }

    size_t settingCount() const override { return sizeof KEYS / sizeof KEYS[0]; }
    void setting(size_t i, wifi_link::Setting& out) const override {
        const host_settings::Report r = host_settings::report();
        out.key = KEYS[i];
        if (i == 0) std::snprintf(out.value, sizeof out.value, "%s", r.disc);
        else if (i == 1) std::snprintf(out.value, sizeof out.value, "%u", unsigned(r.cd_volume));
        else if (i == 2) std::snprintf(out.value, sizeof out.value, "%s", r.seek_timing);
        else std::snprintf(out.value, sizeof out.value, "%s", drive_config::lightName(activity_light::Setting(r.activity_light)));
    }

    bool busy() const override { return g_busy; }

    // Twice through the folder: the discs, then what's beside them.
    void relist() override {
        library_.clear();
        pass_ = sd_card::libraryStart() ? 1 : 0;
    }
    bool listStep() override {
        if (!pass_) return true;
        char name[DiscLibrary::NAME];
        uint64_t bytes = 0;
        uint32_t stamp = 0;
        const int r = sd_card::libraryNext(name, sizeof name, bytes, stamp);
        if (r > 0) {
            if (!name[0]) return false;
            // Room for a longer list: made as a copy, so the whole of it again
            const size_t more = (library_.count() + DiscLibrary::GROW) * DiscLibrary::BYTES_EACH;
            if (pass_ == 1) library_.add(name, bytes, heapFree() >= HEAP_LEFT + more);
            else library_.addBeside(name, bytes, stamp);
            return false;
        }
        pass_ = r == 0 && pass_ == 1 && sd_card::libraryStart() ? 2 : 0;
        return !pass_;
    }
    const DiscLibrary& library() const override { return library_; }

    const char* readBeside(uint16_t disc, DiscLibrary::Kind kind, uint32_t offset, uint8_t* out, uint32_t cap,
                           uint32_t& got) override {
        char name[DiscLibrary::NAME];  // FAT finds it in any case
        strcpy(name, library_.name(disc));
        strcpy(name + strlen(name) - 4, kind == DiscLibrary::Kind::Cover ? ".PNG" : ".TXT");
        const int n = sd_card::readAt(name, offset, out, cap);
        if (n < 0) return "card";
        got = uint32_t(n);
        return nullptr;
    }

    const char* changeDisc(const char* name) override {
        if (!g_device0_cdrom && !g_device1_cdrom) return "nocdrom";
        return disc_change::start(name) ? nullptr : "busy";
    }

    const char* set(const char* key, const char* value) override {
        bool known = false;
        for (const char* k : KEYS) known = known || strcmp(k, key) == 0;
        if (!known) return "key";
        return host_settings::start(key, value) ? nullptr : "busy";
    }
    int saved() const override {
        const host_settings::Report r = host_settings::report();
        return r.saving ? -1 : r.result == 1;
    }

private:
    // drive_config::setFromHost has the last word on these and their values
    static constexpr const char* KEYS[] = {"cdrom", "cd_volume", "seek_timing", "activity_light"};

    DiscLibrary library_;
    int pass_ = 0;
};

struct Service {
    RealBay bay;
    wifi_link::Link link{bay};
};
Service* s_service = nullptr;
bool s_no_room = false;

// Until there's a Service: the line so far, just long enough to know its
// first request ($SBQ,1,STATUS) by.
char s_first[24];
uint32_t s_first_len = 0;

// `$SBE,1,started,<firmware>`, said once, whether or not anyone is there: a
// page left open across a restart then asks for everything again. A synth
// ignores it.
char s_started[56];
uint32_t s_started_len = 0, s_started_at = 0;

void wake() {
    if (heapFree() >= HEAP_LEFT + sizeof(Service)) s_service = new (std::nothrow) Service;
    if (s_service || s_no_room) return;
    s_no_room = true;
    Serial.printf("# SynthWifi: %u bytes of memory needed, %u free; its requests go unanswered\n",
                  unsigned(HEAP_LEFT + sizeof(Service)), unsigned(heapFree()));
}

}  // namespace

void take(char c, uint32_t now_ms) {
    if (!s_service) {
        if (c == '$') s_first_len = 0;
        if (c != '\n') {
            if (s_first_len < sizeof s_first) s_first[s_first_len++] = c;
            return;
        }
        const bool wifi = s_first_len > 4 && (memcmp(s_first, "$SBQ", 4) == 0 || memcmp(s_first, "$SBC", 4) == 0);
        const uint32_t n = s_first_len;
        s_first_len = 0;
        if (!wifi) return;
        wake();
        if (!s_service) return;
        // One that's longer than this fails its checksum: SynthWifi asks again
        for (uint32_t i = 0; i < n; ++i) s_service->link.take(s_first[i], now_ms);
    }
    s_service->link.take(c, now_ms);
}

void service(uint32_t now_ms) {
    if (!s_started_len) {
        char body[48];
        std::snprintf(body, sizeof body, "SBE,1,started,%s", FIRMWARE_VERSION);
        s_started_len = uint32_t(formatSentence(s_started, sizeof s_started, body));
    }
    if (s_service && s_started_at == s_started_len) s_service->link.service(now_ms);
}

const char* pending(uint32_t& n) {
    n = s_started_len - s_started_at;
    if (n) return s_started + s_started_at;
    return s_service ? s_service->link.pending(n) : nullptr;
}

void sent(uint32_t n) {
    if (s_started_at < s_started_len) s_started_at += n;
    else if (s_service) s_service->link.sent(n);
}

bool talking(uint32_t now_ms) { return s_service && s_service->link.talking(now_ms); }

void printStats() {
    if (!s_service) Serial.print(" wifi=-");
    else Serial.printf(" wifi=%lu/%lu", (unsigned long)s_service->link.requests(), (unsigned long)s_service->link.events());
}

}  // namespace bay_wifi

#endif  // FIRMWARE_SLICE != 0
