// Tests for the control program's side of the CD-ROM (docs/windows-control.md):
// the list of discs, and its commands from the host's registers to core 0
// and back.
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "atapi_device.h"
#include "check.h"
#include "disc_list.h"
#include "disc_titles.h"

using ata::Reg;

namespace {

struct Host {
    IdentifyInfo info{"CD", "1", "1", 4000, 3, NO_DMA};
    atapi::Device dev;
    cd_audio::Link link;
    std::vector<uint8_t> asked;  // the buffer core 0 got
    bool answer = true;

    explicit Host(uint8_t position = 0) : dev(info, position), position_(position) { dev.setAudio(&link, nullptr); }

    // Core 0: answers with what it was asked, changed, so a mix-up shows
    void core0() {
        ata::Fetch f;
        if (!dev.pendingFetch(f)) return;
        CHECK_EQ(f.unit, atapi::CONTROL_UNIT);
        auto* b = reinterpret_cast<uint8_t*>(f.buffer);
        asked.assign(b, b + 512);
        for (int i = 0; i < 512; ++i) b[i] = uint8_t(i ^ 0x5A);
        dev.fetchDone(f.id, answer);
    }
    void start(uint8_t function, uint8_t arg, uint16_t bytes, uint16_t limit = 0xFFFE) {
        const uint8_t p[12] = {mmc::OP_BAY, 'I', 'S', 'B', function, arg, 3, uint8_t(bytes >> 8), uint8_t(bytes)};
        dev.write(Reg::Device, position_ ? 0xB0 : 0xA0);
        dev.write(Reg::ErrorFeatures, 0);
        dev.write(Reg::LbaMid, uint8_t(limit));
        dev.write(Reg::LbaHigh, uint8_t(limit >> 8));
        dev.write(Reg::StatusCommand, atapi::CMD_PACKET);
        while (dev.commandQueued()) dev.runQueuedCommand();
        for (unsigned i = 0; i < 6; ++i) dev.write(Reg::Data, uint16_t(p[2 * i] | p[2 * i + 1] << 8));
        dev.runQueuedCommand();
    }
    uint8_t status() { return uint8_t(dev.read(Reg::StatusCommand)); }
    std::vector<uint8_t> readAll() {
        std::vector<uint8_t> v;
        while (status() & ata::ST_DRQ) {
            const unsigned n = unsigned(dev.read(Reg::LbaMid) | dev.read(Reg::LbaHigh) << 8);
            for (unsigned i = 0; i < n; i += 2) {
                const uint16_t w = dev.read(Reg::Data);
                v.push_back(uint8_t(w));
                v.push_back(uint8_t(w >> 8));
            }
        }
        return v;
    }
    uint8_t position_;
};

}  // namespace

TEST(bay_disc_list) {
    DiscList list;
    uint8_t page[DiscList::PAGE];
    list.page(0, page);
    CHECK_EQ(page[4], DiscList::NONE);
    list.start();
    CHECK(list.add("SAMMAX.CUE"));
    CHECK(list.add("Doom Shareware.iso"));
    CHECK(list.add("MONKEY.CUE"));
    CHECK(list.add("aladdin.ISO"));
    for (const char* no : {"MONKEY.BIN", "P200.IMG", "HDDSYNTH.INI", ".iso", ".hidden.iso", "caf?.iso", "iso", ""})
        CHECK(!list.add(no));
    CHECK(!list.add((std::string(61, 'x') + ".iso").c_str()));  // 65 characters
    CHECK(list.add((std::string(60, 'x') + ".iso").c_str()));   // 64
    CHECK(!list.has("MONKEY.CUE"));  // not until they're all in
    list.page(0, page);
    CHECK_EQ(page[0], 0);
    CHECK_EQ(page[4], DiscList::READING);
    list.finish(true);
    CHECK(list.has("MONKEY.CUE"));
    CHECK(!list.has("monkey.bin") && !list.has(""));
    list.page(0, page);
    CHECK_EQ(page[0], 5);
    CHECK_EQ(page[4], DiscList::READY);
    CHECK_EQ(page[5], 7);
    const char* const order[] = {"aladdin.ISO", "Doom Shareware.iso", "MONKEY.CUE", "SAMMAX.CUE"};
    for (int i = 0; i < 4; ++i) CHECK_STR(reinterpret_cast<char*>(page) + 16 + i * 66, order[i]);
    list.page(3, page);
    CHECK_STR(reinterpret_cast<char*>(page) + 16, "SAMMAX.CUE");
    CHECK_EQ(page[16 + 2 * 66], 0);
    list.page(65535, page);  // past the end
    CHECK_EQ(page[16], 0);
    // Full, in order, and read again
    list.start();
    char name[16];
    for (int i = 0; i < 300; ++i) {
        std::snprintf(name, sizeof name, "D%03d.ISO", (i * 7) % 300);
        CHECK_EQ(list.add(name), i < 256);
    }
    list.finish(true);
    for (uint16_t i = 1; i < list.count(); ++i) CHECK(std::strcmp(list.name(uint16_t(i - 1)), list.name(i)) < 0);
    list.start();
    list.finish(false);  // the card failed
    list.page(0, page);
    CHECK_EQ(page[0], 0);
    CHECK_EQ(page[4], DiscList::NO_CARD);
}

TEST(bay_title_line) {
    char t[DiscTitles::TITLE];
    const auto find = [&t](const std::string& s) { return DiscTitles::find(s.data(), s.size(), t); };
    CHECK(find("title=Doom\n"));
    CHECK_STR(t, "Doom");
    CHECK(find("\xEF\xBB\xBF Title = The 7th Guest \t\r\nyear=1993\r\n"));
    CHECK_STR(t, "The 7th Guest");
    CHECK(find("# title=no\n;title=no\nsubtitle=no\ntitles=no\ntitle\ndescription=title=no\ntitle=a=b, c"));
    CHECK_STR(t, "a=b, c");
    CHECK(find("title=A\tB"));
    CHECK_STR(t, "A B");
    for (const char* no : {"", "\n\n", "title", "title=", "title= \r\ntitle=late", "year=1993", "titl"}) {
        CHECK(!find(no));
        CHECK_STR(t, "");
    }
    // Cut to 64 bytes, never through a character
    CHECK(find("title=" + std::string(64, 'x')));
    CHECK_EQ(std::strlen(t), 64u);
    CHECK(find("title=" + std::string(70, 'x')));
    CHECK_EQ(std::strlen(t), 64u);
    CHECK(find("title=" + std::string(63, 'x') + "\xC3\xA9" "clair"));
    CHECK_STR(t, std::string(63, 'x').c_str());
    CHECK(find("title=" + std::string(62, 'x') + "\xC3\xA9" "clair"));
    CHECK_EQ(std::strlen(t), 64u);
}

TEST(bay_disc_titles) {
    DiscList list;
    DiscTitles titles;
    const auto add = [&titles](const char* name, const std::string& text, bool room = true) {
        titles.add(name, text.data(), text.size(), room);
    };
    list.start();
    add("doom.txt", "title=Doom");  // before its disc, in another case
    for (const char* name : {"DOOM.CUE", "DOOM.ISO", "DOOM2.ISO", "GUEST.ISO"}) list.add(name);
    CHECK(titles.any());
    add("GUEST.TXT", "title=The 7th Guest");
    add("DOOM2.TXT", "year=1994");
    add("README.DOC", "title=no");
    list.finish(true);
    CHECK_STR(titles.of("DOOM.ISO"), "Doom");
    CHECK_STR(titles.of("DOOM.CUE"), "Doom");
    CHECK_STR(titles.of("DOOM2.ISO"), "");
    CHECK_STR(titles.of("README.ISO"), "");
    uint8_t names[DiscList::PAGE], page[DiscList::PAGE];
    list.page(1, names);
    titles.page(list, 1, page);
    CHECK(std::memcmp(names, page, DiscList::HEADER) == 0);
    const char* const want[] = {"Doom", "", "The 7th Guest", ""};
    for (int i = 0; i < 4; ++i) CHECK_STR(reinterpret_cast<char*>(page) + 16 + i * 66, want[i]);
    CHECK_EQ(page[16 + 5], 0);  // nothing left of the name
    titles.page(list, 65535, page);
    CHECK_EQ(page[16], 0);
    // Read again; with no heap to spare, only what there's room for already
    titles.clear();
    CHECK(!titles.any());
    CHECK_STR(titles.of("DOOM.ISO"), "");
    char name[16];
    for (int i = 0; i < 100; ++i) {
        std::snprintf(name, sizeof name, "D%03d.TXT", i);
        add(name, "title=Disc number " + std::to_string(i), false);
    }
    CHECK_STR(titles.of("D000.ISO"), "Disc number 0");
    CHECK_STR(titles.of("D099.ISO"), "");
    // 256 of the longest
    titles.clear();
    for (int i = 0; i < 300; ++i) {
        const std::string n = std::string(57, 'n') + std::to_string(100 + i);
        add((n + ".TXT").c_str(), "title=" + std::string(61, 't') + std::to_string(100 + i));
    }
    CHECK_EQ(std::strlen(titles.of((std::string(57, 'n') + "355.ISO").c_str())), 64u);
}

TEST(bay_commands_reach_core_0) {
    for (uint8_t position : {0, 1}) {
        Host h(position);
        // Status, though the power-on unit attention is still to be told...
        h.start(mmc::BAY_STATUS, 0, 128);
        CHECK(h.dev.status() & ata::ST_BSY);
        CHECK(!h.dev.idle());
        h.core0();
        CHECK(h.dev.intrq());
        std::vector<uint8_t> v = h.readAll();
        CHECK_EQ(v.size(), 128u);
        for (size_t i = 0; i < v.size(); ++i) CHECK_EQ(v[i], uint8_t(i ^ 0x5A));
        CHECK_EQ(h.asked[0], mmc::OP_BAY);
        CHECK_EQ(h.asked[4], mmc::BAY_STATUS);
        CHECK(h.dev.idle());
        // A page of the list, in small blocks
        h.start(mmc::BAY_LIST, 2, 512, 100);
        h.core0();
        CHECK_EQ(h.readAll().size(), 512u);
        CHECK_EQ(h.asked[5], 2);
        CHECK_EQ(h.asked[6], 3);
        // ...and of the titles
        h.start(mmc::BAY_TITLES, 2, 512);
        h.core0();
        CHECK_EQ(h.readAll().size(), 512u);
        CHECK_EQ(h.asked[4], mmc::BAY_TITLES);
        CHECK_EQ(h.asked[6], 3);
        // No data
        h.start(mmc::BAY_REFRESH, 0, 0);
        h.core0();
        CHECK_EQ(h.status(), ata::ST_DRDY);
        // A name, from the host; refused, then taken
        for (bool ok : {false, true}) {
            h.answer = ok;
            h.start(mmc::BAY_DISC, 0, 12);
            const char name[13] = "MONKEY.CUE\0";
            CHECK(h.status() & ata::ST_DRQ);
            for (int i = 0; i < 12; i += 2) h.dev.write(Reg::Data, uint16_t(uint8_t(name[i]) | uint8_t(name[i + 1]) << 8));
            h.dev.runQueuedCommand();
            h.core0();
            CHECK_EQ(h.status(), ok ? ata::ST_DRDY : ata::ST_DRDY | ata::ST_ERR);
            CHECK_STR(reinterpret_cast<char*>(&h.asked[16]), "MONKEY.CUE");
            CHECK_EQ(h.asked[8], 12);
        }
        // ...which the next other command still tells
        h.dev.write(Reg::Device, position ? 0xB0 : 0xA0);
        h.dev.write(Reg::StatusCommand, atapi::CMD_PACKET);
        while (h.dev.commandQueued()) h.dev.runQueuedCommand();
        for (int i = 0; i < 6; ++i) h.dev.write(Reg::Data, 0);  // TEST UNIT READY
        h.dev.runQueuedCommand();
        CHECK_EQ(h.dev.sense().key, mmc::KEY_UNIT_ATTENTION);
        h.status();
        // The settings, and one to save
        h.answer = true;
        h.start(mmc::BAY_SETTINGS, 0, 128);
        h.core0();
        CHECK_EQ(h.readAll().size(), 128u);
        h.start(mmc::BAY_SET, 0, 14);
        for (const char* t = "cd_volume=70\0"; h.status() & ata::ST_DRQ; t += 2)
            h.dev.write(Reg::Data, uint16_t(uint8_t(t[0]) | uint8_t(t[1]) << 8));
        h.dev.runQueuedCommand();
        h.core0();
        CHECK_EQ(h.status(), ata::ST_DRDY);
        CHECK_STR(reinterpret_cast<char*>(&h.asked[16]), "cd_volume=70");
        h.start(mmc::BAY_SET, 0, 82);  // too long
        CHECK(h.status() & ata::ST_ERR);
        // Refused at once: too long a name, none, an unknown function
        for (uint16_t n : {0, 65}) {
            h.start(mmc::BAY_DISC, 0, n);
            CHECK(h.status() & ata::ST_ERR);
        }
        h.start(77, 0, 0);
        CHECK(h.status() & ata::ST_ERR);
        // The master volume, by core 1 alone
        h.start(mmc::BAY_VOLUME, 99, 0);
        CHECK_EQ(h.status(), ata::ST_DRDY);
        CHECK_EQ(h.link.master(), 99);
        // With the drive empty, to put a disc in again
        CHECK(h.dev.idle());
        h.dev.changeDisc(0);
        h.start(mmc::BAY_STATUS, 0, 128);
        h.core0();
        CHECK_EQ(h.readAll().size(), 128u);
        CHECK_EQ(h.status(), ata::ST_DRDY);
    }
}

TEST(bay_reset_while_core_0_answers) {
    Host h;
    h.start(mmc::BAY_LIST, 0, 512);
    ata::Fetch f;
    CHECK(h.dev.pendingFetch(f));
    h.dev.write(Reg::AltStatusDevCtrl, ata::DC_SRST);
    h.dev.write(Reg::AltStatusDevCtrl, 0);
    CHECK(h.dev.idle());
    h.dev.fetchDone(f.id, true);  // too late: nothing comes of it
    CHECK(h.dev.idle());
    CHECK(!(h.dev.status() & (ata::ST_DRQ | ata::ST_BSY)));
    h.start(mmc::BAY_STATUS, 0, 128);
    h.dev.fetchDone(f.id, true);
    CHECK(h.dev.status() & ata::ST_BSY);
    h.core0();
    CHECK_EQ(h.readAll().size(), 128u);
}

void run_bay_control_tests() {
    RUN(bay_disc_list);
    RUN(bay_title_line);
    RUN(bay_disc_titles);
    RUN(bay_commands_reach_core_0);
    RUN(bay_reset_while_core_0_answers);
}
