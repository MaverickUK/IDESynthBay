// SynthWifi's requests on the Synth Link (wifi_link.h) and the discs it lists
// (disc_library.h), against a pretend drive.
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "check.h"
#include "disc_library.h"
#include "sentence.h"
#include "wifi_link.h"

namespace {

struct NoCase {  // as FAT's names are
    bool operator()(const std::string& a, const std::string& b) const { return strcasecmp(a.c_str(), b.c_str()) < 0; }
};

class FakeBay : public wifi_link::Bay {
public:
    void status(wifi_link::Status& out) const override {
        out.firmware = "9.9.9";
        out.disk = "WIN95.IMG";
        out.cd_unit = cd_unit;
        out.disc = disc.c_str();
        out.changing = changing;
        out.disc_note = note.c_str();
        out.card = true;
        out.audio = "stopped";
        out.volume = volume;
    }
    size_t settingCount() const override { return 2; }
    void setting(size_t i, wifi_link::Setting& out) const override {
        out.key = i ? "cd_volume" : "cdrom";
        std::snprintf(out.value, sizeof out.value, "%s", i ? std::to_string(volume).c_str() : start.c_str());
    }
    bool busy() const override { return in_use; }
    void relist() override {
        library_.clear();
        steps = 0;
        ++lists;
    }
    bool listStep() override {
        if (++steps < list_steps) return false;
        for (const auto& f : files) library_.add(f.first.c_str(), f.second.size(), true);
        for (const auto& f : files) library_.addBeside(f.first.c_str(), f.second.size(), 0x5B9F1234);
        return true;
    }
    const DiscLibrary& library() const override { return library_; }
    const char* readBeside(uint16_t i, DiscLibrary::Kind kind, uint32_t offset, uint8_t* out, uint32_t cap,
                           uint32_t& got) override {
        std::string name = library_.name(i);
        const std::string& f = files.at(name.substr(0, name.size() - 4) + (kind == DiscLibrary::Kind::Cover ? ".PNG" : ".TXT"));
        got = uint32_t(f.size() - offset < cap ? f.size() - offset : cap);
        std::memcpy(out, f.data() + offset, got);
        return nullptr;
    }
    const char* changeDisc(const char* name) override {
        disc = std::strcmp(name, "none") == 0 ? "" : name;
        return nullptr;
    }
    const char* set(const char* key, const char* value) override {
        if (std::strcmp(key, "cdrom") == 0) start = value;
        else if (std::strcmp(key, "cd_volume") == 0) volume = unsigned(atoi(value));
        else return "key";
        return nullptr;
    }
    int saved() const override { return save; }

    std::map<std::string, std::string, NoCase> files = {
        {"doom.iso", std::string(3000, 'x')}, {"DOOM.PNG", std::string(2000, 'p')}, {"Doom.txt", "title=Doom\n"},
        {"7GUEST.CUE", "FILE"}, {"7GUEST.BIN", std::string(5000, 'b')}, {"WIN95.IMG", "x"}, {"README.TXT", "x"}};
    int cd_unit = 1, save = 1;
    std::string disc = "doom.iso", start = "doom.iso", note;
    bool changing = false, in_use = false;
    unsigned volume = 80;
    int steps = 0, list_steps = 3, lists = 0;

private:
    DiscLibrary library_;
};

std::string sentence(const std::string& body) {
    char out[300];
    const size_t n = formatSentence(out, sizeof out, body.c_str());
    return std::string(out, n);
}

struct Wire {
    FakeBay bay;
    std::unique_ptr<wifi_link::Link> link{new wifi_link::Link(bay)};
    uint32_t now = 1000;

    // A millisecond of the drive's loop: what it sent, a FIFO's 32 bytes at most.
    std::string tick() {
        ++now;
        link->service(now);
        uint32_t n;
        const char* p = link->pending(n);
        if (n > 32) n = 32;
        std::string out(p, n);
        if (n) link->sent(n);
        return out;
    }
    std::string run(uint32_t ms) {
        std::string out;
        while (ms--) out += tick();
        return out;
    }
    void send(const std::string& body) {
        for (char c : "\r\n" + sentence(body)) if (c) link->take(c, now);
    }
    // The bodies of the reply's sentences.
    std::vector<std::string> ask(const std::string& body) {
        send(body);
        std::string text;
        for (int i = 0; i < 1100 && (text.empty() || link->sending()); ++i) text += tick();
        std::vector<std::string> lines;
        for (size_t at = 0, end; (end = text.find("\r\n", at)) != std::string::npos; at = end + 2) {
            const char* b;
            size_t n;
            CHECK(sentenceBody(text.data() + at, end - at, b, n));
            lines.emplace_back(b, n);
        }
        return lines;
    }
    std::string first(const std::string& body) {
        const auto lines = ask(body);
        return lines.empty() ? "" : lines[0];
    }
};

void test_wifi_library() {
    DiscLibrary l;
    CHECK(l.add("b.iso", 1025, true));
    CHECK(l.add("A.CUE", 100, true));
    CHECK(!l.add("HARD.IMG", 100, true));
    CHECK(!l.add(".hidden.iso", 100, true));
    CHECK_EQ(l.count(), 2);
    CHECK_STR(l.name(0), "A.CUE");
    CHECK_EQ(l.kb(1), 2u);
    CHECK_EQ(l.find("B.ISO"), 1);
    CHECK_EQ(l.find("C.ISO"), 2);
    l.addBeside("a.bin", 700 * 1024, 7);  // the CUE's own data
    CHECK_EQ(l.kb(0), 700u);
    l.addBeside("B.png", 9, 7);
    CHECK_EQ(l.beside(1, DiscLibrary::Kind::Cover).size, 9u);
    CHECK_EQ(l.beside(1, DiscLibrary::Kind::Info).size, 0u);
    CHECK_EQ(l.beside(0, DiscLibrary::Kind::Cover).size, 0u);
    // Past what it first made room for, and with none to spare.
    for (int i = 0; i < 14; ++i) CHECK(l.add(("X" + std::to_string(i) + ".ISO").c_str(), 1, true));
    CHECK(!l.add("ONE_MORE.ISO", 1, false));
    CHECK(l.add("ONE_MORE.ISO", 1, true));
    CHECK_EQ(l.beside(l.find("b.iso"), DiscLibrary::Kind::Cover).size, 9u);  // moved whole
}

void test_wifi_status_and_changes() {
    Wire w;
    CHECK(w.run(300).empty());  // nothing until it's spoken to
    CHECK(!w.link->talking(w.now));
    const auto s = w.ask("SBQ,1,STATUS");
    CHECK_EQ(s.size(), 12u);
    CHECK_STR(s[0], "SBV,1,firmware,9.9.9");
    CHECK_STR(s[1], "SBV,1,link,synthwifi");
    CHECK_STR(s[3], "SBV,1,cdrom,device1");
    CHECK_STR(s[4], "SBV,1,disc,doom.iso");
    CHECK(w.link->talking(w.now));
    w.run(600);
    CHECK(w.run(600).empty());  // nothing has changed
    w.bay.disc = "";
    w.bay.changing = true;
    CHECK_STR(w.run(300), sentence("SBE,1,disc,-") + sentence("SBE,1,disc_state,changing"));
    w.bay.changing = false;
    w.bay.note = "not found, it says";
    CHECK_STR(w.run(300), sentence("SBE,1,disc_state,failed") + sentence("SBE,1,disc_note,not found_ it says"));
    w.bay.start = "7GUEST.CUE";
    CHECK_STR(w.run(300), sentence("SBE,1,settings,changed"));
    w.run(61000);
    CHECK(!w.link->talking(w.now));  // a synth may be there now
}

void test_wifi_files() {
    Wire w;
    auto f = w.ask("SBQ,1,FILES");
    CHECK_EQ(f.size(), 2u);
    CHECK_STR(f[0], "SBF,1,0,2,7GUEST.CUE,5,C,-,-,-");
    CHECK_STR(f[1], "SBF,1,1,2,doom.iso,3,C,CM,7d0.5b9f1234,b.5b9f1234");
    CHECK_STR(w.first("SBQ,1,FILES,1"), f[1]);
    CHECK_STR(w.first("SBQ,1,FILES,2"), "SBF,1,2,2,-,0,-");
    CHECK_EQ(w.bay.lists, 1);
    w.run(10000);
    w.ask("SBQ,1,FILES");
    CHECK_EQ(w.bay.lists, 2);  // the card may have been changed
    // More than a reply holds: the rest is asked for.
    for (int i = 10; i < 60; ++i) w.bay.files["A LONGER NAME FOR A DISC " + std::to_string(i) + ".ISO"] = "x";
    w.run(10000);
    f = w.ask("SBQ,1,FILES");
    CHECK(f.size() > 20 && f.size() < 52);
    const auto rest = w.ask("SBQ,1,FILES," + std::to_string(f.size()));
    CHECK_EQ(rest[0].find("SBF,1," + std::to_string(f.size()) + ",52,"), 0u);
    // A card that takes too long: ask again.
    w.bay.list_steps = 1500;
    w.run(10000);
    CHECK_STR(w.first("SBQ,1,FILES"), "SBK,1,FILES,ERR,busy");
    CHECK_EQ(w.ask("SBQ,1,FILES").size(), f.size());
    CHECK_EQ(w.bay.lists, 4);
}

void test_wifi_info_and_cover() {
    Wire w;
    w.bay.files["Doom.txt"] = "# a comment\r\nTitle = Doom, the CD\r\nnot a line\ndescription=" + std::string(150, 'd') + "\nbad key!=x\nyear=1993";
    auto r = w.ask("SBQ,1,INFO,DOOM.ISO");
    CHECK_EQ(r.size(), 5u);
    CHECK_STR(r[0], "SBI,1,title,Doom%2C the CD");
    CHECK_STR(r[1], "SBI,1,description," + std::string(100, 'd'));
    CHECK_STR(r[2], "SBI,1,description," + std::string(50, 'd'));
    CHECK_STR(r[3], "SBI,1,year,1993");
    CHECK_STR(r[4], "SBK,1,INFO,OK,");
    r = w.ask("SBQ,1,COVER,doom.iso,0");
    CHECK_EQ(r.size(), 13u);
    CHECK_EQ(r[0].find("SBB,1,0,2000,cHBw"), 0u);
    CHECK_EQ(r[11].find("SBB,1,1056,2000,"), 0u);
    r = w.ask("SBQ,1,COVER,doom.iso,1152");
    CHECK_EQ(r.size(), 10u);  // 848 bytes
    CHECK_STR(w.first("SBQ,1,COVER,doom.iso,2000"), "SBB,1,2000,2000,");
    CHECK_STR(w.first("SBQ,1,COVER,7GUEST.CUE,0"), "SBK,1,COVER,ERR,none");
    CHECK_STR(w.first("SBQ,1,INFO,NONE.ISO"), "SBK,1,INFO,ERR,notfound");
    w.bay.in_use = true;
    CHECK_STR(w.first("SBQ,1,COVER,doom.iso,0"), "SBK,1,COVER,ERR,busy");
    // All escapes: cut short, still acknowledged.
    w.bay.in_use = false;
    w.bay.files["Doom.txt"] = "title=" + std::string(1500, ',');
    r = w.ask("SBQ,1,INFO,DOOM.ISO");
    CHECK(r.size() > 10);
    CHECK_STR(r.back(), "SBK,1,INFO,OK,");
}

void test_wifi_changes_the_drive() {
    Wire w;
    CHECK_STR(w.first("SBC,1,DISC,7guest.cue"), "SBK,1,DISC,OK,");
    CHECK_STR(w.bay.disc, "7GUEST.CUE");  // as the card has it
    CHECK_STR(w.first("SBC,1,DISC,tools"), "SBK,1,DISC,OK,");
    CHECK_STR(w.first("SBC,1,DISC,none"), "SBK,1,DISC,OK,");
    CHECK_STR(w.bay.disc, "");
    CHECK_STR(w.first("SBC,1,DISC,NOT_THERE.ISO"), "SBK,1,DISC,ERR,notfound");
    CHECK_STR(w.first("SBC,1,DISC"), "SBK,1,DISC,ERR,notfound");
    CHECK_STR(w.first("SBC,1,SET,cd_volume,40"), "SBK,1,SET,OK,");
    CHECK_EQ(w.bay.volume, 40u);
    CHECK_STR(w.first("SBC,1,SET,cdrom,DOOM.ISO"), "SBK,1,SET,OK,");
    CHECK_STR(w.bay.start, "doom.iso");
    CHECK_STR(w.first("SBC,1,SET,cdrom,NOT_THERE.ISO"), "SBK,1,SET,ERR,notfound");
    CHECK_STR(w.first("SBC,1,SET,cdrom,"), "SBK,1,SET,ERR,notfound");
    CHECK_STR(w.first("SBC,1,SET,cd_volume,"), "SBK,1,SET,ERR,value");
    CHECK_STR(w.first("SBC,1,SET,device0,WIN95.IMG"), "SBK,1,SET,ERR,key");
    // Answered once the file is written, or when that has failed.
    w.bay.save = -1;
    w.send("SBC,1,SET,cd_volume,50");
    CHECK(w.run(100).empty());
    w.bay.save = 0;
    CHECK_STR(w.run(5), sentence("SBK,1,SET,ERR,notsaved"));
    CHECK_STR(w.first("SBQ,1,PACKS"), "SBK,1,PACKS,ERR,unknown");
    CHECK_STR(w.first("SBQ,1"), "SBK,1,REQUEST,ERR,invalid");
    CHECK_STR(w.first("SBQ,2,STATUS"), "SBK,1,REQUEST,ERR,invalid");
}

void test_wifi_ignores_the_rest() {
    Wire w;
    for (char c : std::string("noise\xFF\xFE $HDM,2,-*00\r\n") + sentence("HDM,2,-") + "$SBQ,1,STATUS*00\r\n" + "$" +
                      std::string(400, 'S') + "\r\n")
        w.link->take(c, w.now);
    CHECK(w.run(300).empty());
    CHECK_EQ(w.link->requests(), 0u);
    // Noise from another baud rate, with no line end, before a request.
    for (char c : std::string("\x80\x00\xF8", 3)) w.link->take(c, w.now);
    CHECK_STR(w.first("SBC,1,DISC,none"), "SBK,1,DISC,OK,");
    // A request while a change is being announced waits for it.
    w.run(300);
    w.bay.disc = "doom.iso";
    std::string out;
    while (out.empty()) out = w.tick();
    w.send("SBC,1,DISC,tools");
    out += w.run(20);
    CHECK_STR(out, sentence("SBE,1,disc,doom.iso") + sentence("SBK,1,DISC,OK,"));
}

}  // namespace

void run_wifi_link_tests() {
    test_wifi_library();
    test_wifi_status_and_changes();
    test_wifi_files();
    test_wifi_info_and_cover();
    test_wifi_changes_the_drive();
    test_wifi_ignores_the_rest();
}
