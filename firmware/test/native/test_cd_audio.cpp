// Tests for a disc's audio tracks: the track list from a CUE sheet
// (cue_sheet::listTracks), the CD player's commands (mmc), and playing
// (cd_audio), up to the PWM's levels.
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include "atapi_device.h"
#include "cd_audio.h"
#include "check.h"
#include "cue_sheet.h"
#include "mmc.h"

using namespace cd_audio;

namespace {

// Three tracks as Monkey Island's: data, its gap in the file, then audio.
const char* const SHEET =
    "FILE \"GAME.BIN\" BINARY\r\n"
    "  TRACK 01 MODE1/2352\r\n"
    "    INDEX 01 00:00:00\r\n"
    "  TRACK 02 AUDIO\r\n"
    "    INDEX 00 00:04:00\r\n"
    "    INDEX 01 00:06:00\r\n"
    "  TRACK 03 AUDIO\r\n"
    "    INDEX 01 00:10:00\r\n";
constexpr uint32_t FRAMES = 1000;

struct Disc3 {
    CdTrack list[CD_MAX_TRACKS];
    CdTracks tracks;
    Disc3() {
        const char* why = "";
        CHECK(cue_sheet::listTracks(SHEET, std::strlen(SHEET), uint64_t(FRAMES) * 2352, list, tracks, why));
    }
    mmc::Disc disc() const { return mmc::Disc{300, &tracks}; }
};

struct Run {
    mmc::Reply reply;
    std::vector<uint8_t> data;
};
Run run(std::initializer_list<uint8_t> bytes, const mmc::Disc& disc, mmc::State& st) {
    uint8_t packet[mmc::PACKET_BYTES] = {};
    unsigned i = 0;
    for (uint8_t b : bytes) packet[i++] = b;
    static uint8_t buf[mmc::MAX_REPLY];
    std::memset(buf, 0xEE, sizeof buf);
    Run r;
    r.reply = mmc::execute(packet, disc, st, buf, sizeof buf);
    if (r.reply.kind == mmc::Reply::Kind::Data) r.data.assign(buf, buf + r.reply.bytes);
    return r;
}
uint32_t be32(const std::vector<uint8_t>& d, size_t at) {
    return uint32_t(d[at]) << 24 | uint32_t(d[at + 1]) << 16 | uint32_t(d[at + 2]) << 8 | d[at + 3];
}
bool failedWith(const Run& r, const mmc::State& st, const mmc::Sense& s) {
    return r.reply.kind == mmc::Reply::Kind::Error && st.sense.key == s.key && st.sense.asc == s.asc;
}
bool isGood(const Run& r) { return r.reply.kind == mmc::Reply::Kind::Good; }

// A BIN whose every stereo sample says where it is: left the sample's number
// within 2^14, right its frame.
int16_t leftAt(uint64_t n) { return int16_t(n % 16384); }
struct Bin {
    unsigned reads = 0, fail = 0, largest = 0, unaligned = 0;
    bool operator()(uint64_t offset, void* data, size_t bytes) {
        ++reads;
        if (fail) {
            --fail;
            return false;
        }
        if (bytes > largest) largest = unsigned(bytes);
        if (offset % 512 && (offset + bytes) % 512) ++unaligned;
        CHECK(offset % 4 == 0 && bytes % 4 == 0 && bytes > 0);
        CHECK(offset + bytes <= uint64_t(FRAMES) * 2352);
        auto* p = static_cast<uint8_t*>(data);
        for (size_t i = 0; i < bytes; i += 4) {
            uint64_t n = (offset + i) / 4;
            int16_t s[2] = {leftAt(n), int16_t(n / 588)};
            std::memcpy(p + i, s, 4);
        }
        return true;
    }
};

struct Rig {
    Disc3 d;
    Link link;
    std::vector<uint32_t> ring = std::vector<uint32_t>(16384);  // 64 KB
    Player player{link, reinterpret_cast<uint8_t*>(ring.data()), 65536};
    Bin bin;
    std::vector<uint32_t> out;
    Rig() { player.setTracks(&d.tracks); }
    void render(size_t samples = 128) {
        out.resize(samples * OVERSAMPLE);
        player.render(out.data(), samples);
    }
    // As on the board: service each millisecond, a 128-sample block each 2.9.
    void ms(unsigned n, bool card = true) {
        for (unsigned i = 0; i < n; ++i) {
            if (card) player.service(bin);
            if (++since >= 3) {
                since = 0;
                render();
            }
        }
    }
    unsigned since = 0;
};

}  // namespace

TEST(cd_tracks_from_a_sheet) {
    Disc3 d;
    CHECK_EQ(d.tracks.count, 3);
    CHECK_EQ(d.tracks.lead_out, FRAMES);
    CHECK(!d.list[0].audio && d.list[1].audio && d.list[2].audio);
    CHECK_EQ(d.list[1].pregap, 300u);
    CHECK_EQ(d.list[1].stored, 300u);  // its gap is in the file
    CHECK_EQ(d.list[1].start, 450u);
    CHECK_EQ(d.list[1].offset, 300ull * 2352);
    CHECK_EQ(d.list[2].pregap, 750u);
    CHECK_EQ(d.list[2].start, 750u);
    CHECK_EQ(d.tracks.at(299), 0);
    CHECK_EQ(d.tracks.at(300), 1);
    CHECK_EQ(d.tracks.at(749), 1);
    CHECK_EQ(d.tracks.at(999), 2);
}

TEST(cd_tracks_gaps_left_out_and_cooked_data) {
    // 2,048-byte data, then a gap the file doesn't hold
    const char* text =
        "FILE \"A.BIN\" BINARY\n TRACK 01 MODE1/2048\n  INDEX 01 00:00:00\n TRACK 02 AUDIO\n  PREGAP 00:02:00\n"
        "  INDEX 01 00:04:00\n TRACK 03 AUDIO\n  INDEX 00 00:06:00\n  INDEX 01 00:07:00\n";
    CdTrack list[CD_MAX_TRACKS];
    CdTracks t;
    const char* why = "";
    CHECK(cue_sheet::listTracks(text, std::strlen(text), 300ull * 2048 + 400ull * 2352, list, t, why));
    CHECK_EQ(list[1].pregap, 300u);
    CHECK_EQ(list[1].stored, 450u);
    CHECK_EQ(list[1].start, 450u);
    CHECK_EQ(list[1].offset, 300ull * 2048);
    CHECK_EQ(list[2].pregap, 600u);
    CHECK_EQ(list[2].start, 675u);
    CHECK_EQ(list[2].offset, 300ull * 2048 + 150ull * 2352);
    CHECK_EQ(t.lead_out, 300u + 150 + 400);
}

TEST(cd_tracks_refusals) {
    CdTrack list[CD_MAX_TRACKS];
    CdTracks t;
    auto refused = [&](const std::string& s, uint64_t bytes = 1000 * 2352) {
        const char* why = nullptr;
        return !cue_sheet::listTracks(s.c_str(), s.size(), bytes, list, t, why) && why && t.count == 0;
    };
    const std::string one = "FILE \"A\" BINARY\nTRACK 01 MODE1/2352\nINDEX 01 00:00:00\n";
    CHECK(refused(one + "FILE \"B\" BINARY\nTRACK 02 AUDIO\nINDEX 01 00:00:00\n"));
    CHECK(refused(one + "TRACK 03 AUDIO\nINDEX 01 00:04:00\n"));
    CHECK(refused(one + "TRACK 02 AUDIO\n"));
    CHECK(refused(one + "TRACK 02 CDG\nINDEX 01 00:04:00\n"));
    CHECK(refused(one + "TRACK 02 AUDIO\nINDEX 01 00:04:00\nTRACK 03 AUDIO\nINDEX 01 00:03:00\n"));
    CHECK(refused(one + "TRACK 02 AUDIO\nINDEX 01 00:20:00\n"));  // past the file's end
    CHECK(refused(""));
}

TEST(cd_toc_lists_every_track) {
    Disc3 d;
    mmc::State st;
    Run r = run({mmc::OP_READ_TOC, 0, 0, 0, 0, 0, 0, 0x03, 0x24}, d.disc(), st);
    CHECK_EQ(r.data.size(), 4u + 4 * 8);
    CHECK_EQ(r.data[0] << 8 | r.data[1], 34);
    CHECK_EQ(r.data[2], 1);
    CHECK_EQ(r.data[3], 3);
    CHECK_EQ(r.data[5], 0x14);
    CHECK_EQ(r.data[13], 0x10);  // audio
    CHECK_EQ(r.data[14], 2);
    CHECK_EQ(be32(r.data, 16), 450u);
    CHECK_EQ(r.data[30], 0xAA);
    CHECK_EQ(r.data[29], 0x10);
    CHECK_EQ(be32(r.data, 32), 1000u);
    r = run({mmc::OP_READ_TOC, 2, 0, 0, 0, 0, 3, 0x03, 0x24}, d.disc(), st);  // from track 3, as MSF
    CHECK_EQ(r.data.size(), 4u + 2 * 8);
    CHECK_EQ(be32(r.data, 8), 0x00000C00u);  // 750 + 150 frames: 00:12:00
    CHECK(run({mmc::OP_READ_TOC, 0, 0, 0, 0, 0, 4, 0, 0xFF}, d.disc(), st).reply.kind == mmc::Reply::Kind::Error);
    r = run({mmc::OP_READ_TOC, 2, 2, 0, 0, 0, 0, 0x03, 0x24}, d.disc(), st);  // the full TOC
    CHECK_EQ(r.data.size(), 4u + 6 * 11);
    CHECK_EQ(r.data[4 + 11 + 8], 3);  // A1h: the last track
    // READ CAPACITY covers the disc; data reads stop where the data does
    r = run({mmc::OP_READ_CAPACITY}, d.disc(), st);
    CHECK_EQ(be32(r.data, 0), 999u);
    CHECK(run({mmc::OP_READ_10, 0, 0, 0, 1, 0x2B, 0, 0, 1}, d.disc(), st).reply.kind == mmc::Reply::Kind::Read);
    CHECK(failedWith(run({mmc::OP_READ_10, 0, 0, 0, 1, 0x2C, 0, 0, 1}, d.disc(), st), st, mmc::SENSE_WRONG_TRACK));
    CHECK(failedWith(run({mmc::OP_READ_10, 0, 0, 0, 3, 0xE8, 0, 0, 1}, d.disc(), st), st, mmc::SENSE_BAD_LBA));
}

TEST(cd_toc_of_99_tracks_fits) {
    CdTrack list[CD_MAX_TRACKS];
    for (unsigned i = 0; i < CD_MAX_TRACKS; ++i) list[i].start = list[i].pregap = list[i].stored = i * 100;
    CdTracks t{9900, 99, list};
    mmc::State st;
    Run r = run({mmc::OP_READ_TOC, 0, 0, 0, 0, 0, 0, 0x03, 0x24}, mmc::Disc{100, &t}, st);
    CHECK_EQ(r.data.size(), 804u);
    CHECK_EQ(be32(r.data, 800), 9900u);
}

TEST(cd_audio_commands_without_an_output) {
    Disc3 d;
    mmc::State st;
    CHECK(failedWith(run({mmc::OP_READ_SUB_CHANNEL, 2, 0x40, 1, 0, 0, 0, 0, 16}, d.disc(), st), st, mmc::SENSE_BAD_OPCODE));
    CHECK(failedWith(run({mmc::OP_PLAY_AUDIO_MSF, 0, 0, 0, 8, 0, 0, 9, 0}, d.disc(), st), st, mmc::SENSE_BAD_OPCODE));
}

TEST(cd_audio_commands) {
    Rig rig;
    mmc::State st;
    st.audio = &rig.link;
    const mmc::Disc disc = rig.d.disc();
    auto sub = [&](uint8_t msf = 2) { return run({mmc::OP_READ_SUB_CHANNEL, msf, 0x40, 1, 0, 0, 0, 0, 16}, disc, st).data; };
    CHECK_EQ(sub().size(), 16u);
    CHECK_EQ(sub()[1], NONE);
    CHECK_EQ(sub()[3], 12);
    CHECK(failedWith(run({mmc::OP_PAUSE_RESUME}, disc, st), st, mmc::SENSE_BAD_SEQUENCE));
    // Refused: data, past the end, not a time
    CHECK(failedWith(run({mmc::OP_PLAY_AUDIO_10, 0, 0, 0, 0, 0, 0, 0, 10}, disc, st), st, mmc::SENSE_WRONG_TRACK));
    CHECK(failedWith(run({mmc::OP_PLAY_AUDIO_10, 0, 0, 0, 3, 0xE8, 0, 0, 10}, disc, st), st, mmc::SENSE_BAD_LBA));
    CHECK(failedWith(run({mmc::OP_PLAY_AUDIO_MSF, 0, 0, 0, 60, 0, 1, 0, 0}, disc, st), st, mmc::SENSE_BAD_FIELD));
    CHECK(failedWith(run({mmc::OP_PLAY_AUDIO_MSF, 0, 0, 0, 9, 0, 0, 8, 0}, disc, st), st, mmc::SENSE_BAD_FIELD));
    CHECK_EQ(sub()[1], NONE);
    // Track 2, 00:08:00 to 00:12:00. Before core 0 has seen it, it already shows as playing.
    CHECK(isGood(run({mmc::OP_PLAY_AUDIO_MSF, 0, 0, 0, 8, 0, 0, 12, 0}, disc, st)));
    std::vector<uint8_t> s = sub();
    CHECK_EQ(s[1], PLAYING);
    CHECK_EQ(s[5], 0x10);
    CHECK_EQ(s[6], 2);
    CHECK_EQ(s[7], 1);
    CHECK_EQ(be32(s, 8), 0x00000800u);
    CHECK_EQ(be32(s, 12), 0u);
    rig.ms(1000);
    s = sub();
    CHECK_EQ(s[1], PLAYING);
    CHECK_EQ(be32(s, 12) >> 8, 0u);  // under a second into the track...
    CHECK(s[15] > 60);               // ...but most of one
    CHECK(isGood(run({mmc::OP_PAUSE_RESUME}, disc, st)));
    CHECK_EQ(sub()[1], PAUSED);
    rig.ms(20);
    const uint32_t held = be32(sub(0), 8);
    rig.ms(500);
    CHECK_EQ(sub()[1], PAUSED);
    CHECK_EQ(be32(sub(0), 8), held);
    CHECK(isGood(run({mmc::OP_PAUSE_RESUME, 0, 0, 0, 0, 0, 0, 0, 1}, disc, st)));
    CHECK_EQ(sub()[1], PLAYING);
    rig.ms(500);
    CHECK(be32(sub(0), 8) > held + 30);
    CHECK_EQ(rig.player.underruns(), 0u);
    // Data reads leave it playing; a seek ends it, there
    CHECK(run({mmc::OP_READ_10, 0, 0, 0, 0, 5, 0, 0, 1}, disc, st).reply.kind == mmc::Reply::Kind::Read);
    CHECK_EQ(sub()[1], PLAYING);
    CHECK(isGood(run({mmc::OP_SEEK_10, 0, 0, 0, 1, 0x90}, disc, st)));  // 400: track 2's gap
    CHECK_EQ(sub()[1], NONE);
    rig.ms(50);
    s = sub(0);
    CHECK_EQ(s[1], NONE);
    CHECK_EQ(s[6], 2);
    CHECK_EQ(s[7], 0);
    CHECK_EQ(be32(s, 8), 400u);
    CHECK_EQ(int32_t(be32(s, 12)), -50);
    CHECK(rig.player.stopped());
    // From here (FF:FF:FF), then STOP
    CHECK(isGood(run({mmc::OP_PLAY_AUDIO_MSF, 0, 0, 0xFF, 0xFF, 0xFF, 0, 12, 0}, disc, st)));
    rig.ms(300);
    CHECK_EQ(sub()[1], PLAYING);
    CHECK_EQ(rig.player.start(), 400u);
    CHECK(isGood(run({mmc::OP_STOP_PLAY_SCAN}, disc, st)));
    CHECK_EQ(sub()[1], NONE);
    rig.ms(20);
    CHECK_EQ(sub()[1], NONE);
    CHECK(rig.player.stopped());
    // A reset ends it too, and a disc change
    CHECK(isGood(run({mmc::OP_PLAY_AUDIO_10, 0, 0, 0, 2, 0xEE, 0, 0, 200}, disc, st)));
    rig.ms(200);
    mmc::powerOn(st, disc);
    rig.ms(20);
    CHECK(rig.player.stopped());
    CHECK_EQ(rig.link.status(), NONE);
}

TEST(cd_audio_mode_pages) {
    Rig rig;
    mmc::State st;
    st.audio = &rig.link;
    Run r = run({mmc::OP_MODE_SENSE_10, 0, 0x0E, 0, 0, 0, 0, 0, 0xFF}, rig.d.disc(), st);
    CHECK_EQ(r.data.size(), 24u);
    CHECK_EQ(r.data[2], 0x03);  // a data and audio CD
    CHECK_EQ(r.data[8], 0x0E);
    CHECK_EQ(r.data[9], 14);
    CHECK_EQ(r.data[17], 0xFF);
    r = run({mmc::OP_MODE_SENSE_10, 0, 0x2A, 0, 0, 0, 0, 0, 0xFF}, rig.d.disc(), st);
    CHECK_EQ(r.data[12], 0x01);  // plays audio
    st.audio = nullptr;
    r = run({mmc::OP_MODE_SENSE_10, 0, 0x2A, 0, 0, 0, 0, 0, 0xFF}, rig.d.disc(), st);
    CHECK_EQ(r.data[12], 0);
}

namespace {
// MODE SELECT(10)'s data with page 0Eh: the header, then the page.
std::vector<uint8_t> volumeList(uint8_t from_l, uint8_t l, uint8_t from_r, uint8_t r) {
    std::vector<uint8_t> v(24);
    v[8] = 0x0E;
    v[9] = 14;
    v[10] = 4;
    v[16] = from_l;
    v[17] = l;
    v[18] = from_r;
    v[19] = r;
    return v;
}
}  // namespace

TEST(cd_mode_select_sets_the_volume) {
    Rig rig;
    mmc::State st;
    st.audio = &rig.link;
    const mmc::Disc disc = rig.d.disc();
    const uint8_t p10[12] = {mmc::OP_MODE_SELECT_10, 0x10, 0, 0, 0, 0, 0, 0, 24};
    Run r = run({mmc::OP_MODE_SELECT_10, 0x10, 0, 0, 0, 0, 0, 0, 24}, disc, st);
    CHECK(r.reply.kind == mmc::Reply::Kind::Take);
    CHECK_EQ(r.reply.bytes, 24);
    auto send = [&](const std::vector<uint8_t>& v) { return mmc::parameters(p10, v.data(), v.size(), st).kind; };
    CHECK(send(volumeList(1, 100, 2, 50)) == mmc::Reply::Kind::Good);
    CHECK_EQ(rig.link.volume().left, 100);
    CHECK_EQ(rig.link.volume().right, 50);
    // MODE SENSE: current, changeable, default
    r = run({mmc::OP_MODE_SENSE_10, 0, 0x0E, 0, 0, 0, 0, 0, 0xFF}, disc, st);
    CHECK_EQ(r.data.size(), 24u);
    CHECK_EQ(r.data[16], 1);
    CHECK_EQ(r.data[17], 100);
    CHECK_EQ(r.data[18], 2);
    CHECK_EQ(r.data[19], 50);
    // What MODE SENSE gives goes back as it is, as drivers do
    CHECK(send(r.data) == mmc::Reply::Kind::Good);
    CHECK_EQ(rig.link.volume().right, 50);
    r = run({mmc::OP_MODE_SENSE_10, 0, 0x4E, 0, 0, 0, 0, 0, 0xFF}, disc, st);
    CHECK_EQ(r.data[17], 0xFF);
    CHECK_EQ(r.data[16], 0x03);
    r = run({mmc::OP_MODE_SENSE_10, 0, 0x8E, 0, 0, 0, 0, 0, 0xFF}, disc, st);
    CHECK_EQ(r.data[17], 0xFF);
    CHECK_EQ(r.data[16], 1);
    // Refused, changing nothing: another page, a list cut short, saving, too long
    std::vector<uint8_t> bad = volumeList(1, 7, 2, 7);
    bad[8] = 0x2A;
    CHECK(send(bad) == mmc::Reply::Kind::Error);
    CHECK_EQ(st.sense.asc, 0x26);
    bad = volumeList(1, 7, 2, 7);
    for (size_t n = 1; n < 24; ++n) {
        if (n == 8) continue;  // a header alone is right
        CHECK(mmc::parameters(p10, bad.data(), n, st).kind == mmc::Reply::Kind::Error);
        CHECK_EQ(st.sense.asc, 0x1A);
    }
    bad[6] = 0xFF;  // descriptors longer than the list
    CHECK(send(bad) == mmc::Reply::Kind::Error);
    CHECK(run({mmc::OP_MODE_SELECT_10, 0x11, 0, 0, 0, 0, 0, 0, 24}, disc, st).reply.kind == mmc::Reply::Kind::Error);
    CHECK(run({mmc::OP_MODE_SELECT_10, 0x10, 0, 0, 0, 0, 0, 2, 0}, disc, st).reply.kind == mmc::Reply::Kind::Error);
    CHECK(isGood(run({mmc::OP_MODE_SELECT_10, 0x10}, disc, st)));
    CHECK_EQ(rig.link.volume().left, 100);
    // MODE SELECT(6), with a block descriptor
    const uint8_t p6[12] = {mmc::OP_MODE_SELECT_6, 0x10, 0, 0, 28};
    std::vector<uint8_t> six(28);
    six[3] = 8;
    const std::vector<uint8_t> page = volumeList(3, 9, 0, 8);
    std::memcpy(&six[12], &page[8], 16);
    CHECK(run({mmc::OP_MODE_SELECT_6, 0x10, 0, 0, 28}, disc, st).reply.kind == mmc::Reply::Kind::Take);
    CHECK(mmc::parameters(p6, six.data(), six.size(), st).kind == mmc::Reply::Kind::Good);
    CHECK_EQ(rig.link.volume().left_from, 3);
    CHECK_EQ(rig.link.volume().right_from, 0);
    // A reset: full volume again
    mmc::powerOn(st, disc);
    CHECK_EQ(rig.link.packedVolume(), FULL_VOLUME);
    CHECK_EQ(Volume{}.pack(), FULL_VOLUME);
}

// The same through the drive's registers: whole, in small blocks, by DMA, cut short.
TEST(cd_mode_select_through_the_drive) {
    for (int way = 0; way < 4; ++way) {
        const uint16_t limit = way == 1 ? 10 : 0xFFFE;
        const bool dma = way == 2, table = way == 3;
        const IdentifyInfo info{"CD", "1", "1", 1200, 3, uint8_t(dma ? 2 : NO_DMA)};
        atapi::Device dev(info);
        Link link;
        dev.setAudio(&link, nullptr);
        using ata::Reg;
        auto start = [&](uint8_t op, uint8_t length) {
            const uint8_t p[12] = {op, 0x10, 0, 0, 0, 0, 0, 0, length};
            dev.write(Reg::Device, 0xA0);
            dev.write(Reg::ErrorFeatures, dma ? 1 : 0);
            dev.write(Reg::LbaMid, uint8_t(limit));
            dev.write(Reg::LbaHigh, uint8_t(limit >> 8));
            dev.write(Reg::StatusCommand, atapi::CMD_PACKET);
            while (dev.commandQueued()) dev.runQueuedCommand();
            for (unsigned i = 0; i < 6; ++i) dev.write(Reg::Data, uint16_t(p[2 * i] | p[2 * i + 1] << 8));
            CHECK(dev.commandQueued());
            dev.runQueuedCommand();
        };
        start(mmc::OP_TEST_UNIT_READY, 0);  // the unit attention
        const std::vector<uint8_t> v = volumeList(1, 80, 2, 81);
        start(mmc::OP_MODE_SELECT_10, 24);
        CHECK(!dev.idle());
        size_t at = 0;
        unsigned blocks = 0;
        while (at < v.size()) {
            ++blocks;
            CHECK_EQ(dev.read(Reg::AltStatusDevCtrl), ata::ST_DRDY | ata::ST_DRQ);
            CHECK_EQ(dev.read(Reg::SectorCount), 0);  // data, from the host
            CHECK_EQ(dev.intrq(), !dma);
            if (dma) {
                ata::DmaBurst b;
                uint16_t* dest;
                uint16_t left;
                CHECK(!dev.dataOutRemaining(dest, left));
                CHECK(dev.dmaBurstReady(b));
                CHECK(b.from == nullptr);
                CHECK_EQ(b.count, 12);
                std::memcpy(b.to, v.data(), 24);
                at += 24;
                dev.dmaBurstDone();
            } else if (table) {
                uint16_t* dest;
                uint16_t left;
                CHECK(dev.dataOutRemaining(dest, left));
                CHECK_EQ(left, 12);
                std::memcpy(dest, v.data(), 24);
                at += 24;
                dev.consumeRead(Reg::StatusCommand);
                dev.consumeDataOut(left);
            } else {
                const unsigned n = unsigned(dev.read(Reg::LbaMid) | dev.read(Reg::LbaHigh) << 8);
                CHECK(n <= limit && n > 0);
                CHECK(dev.transferring());
                dev.read(Reg::StatusCommand);
                for (unsigned i = 0; i < n; i += 2, at += 2) dev.write(Reg::Data, uint16_t(v[at] | v[at + 1] << 8));
            }
            CHECK(dev.read(Reg::AltStatusDevCtrl) & ata::ST_BSY);
            CHECK(!dev.intrq());
            CHECK(dev.commandQueued());
            dev.runQueuedCommand();
        }
        CHECK_EQ(blocks, way == 1 ? 3u : 1u);
        CHECK(dev.intrq());
        CHECK_EQ(dev.read(Reg::SectorCount), atapi::IR_COD | atapi::IR_IO);
        CHECK_EQ(dev.read(Reg::StatusCommand), ata::ST_DRDY);
        CHECK(dev.idle());
        CHECK_EQ(link.volume().left, 80);
        CHECK_EQ(link.volume().right, 81);
        // Given up half way: a new command, a reset. Nothing changes, and the drive goes on.
        start(mmc::OP_MODE_SELECT_10, 24);
        if (!dma) dev.write(Reg::Data, 0xFFFF);
        start(mmc::OP_TEST_UNIT_READY, 0);
        CHECK_EQ(dev.read(Reg::StatusCommand), ata::ST_DRDY);
        start(mmc::OP_MODE_SELECT_10, 24);
        dev.write(Reg::AltStatusDevCtrl, ata::DC_SRST);
        dev.write(Reg::AltStatusDevCtrl, 0);
        CHECK(dev.idle());
        CHECK_EQ(link.volume().left, 80);
        start(mmc::OP_MODE_SELECT_10, 7);  // too short for its header, and an odd length
        if (dma) {
            ata::DmaBurst b;
            CHECK(dev.dmaBurstReady(b));
            dev.dmaBurstDone();
        } else {
            for (int i = 0; i < 4; ++i) dev.write(Reg::Data, 0);
        }
        dev.runQueuedCommand();
        CHECK_EQ(dev.read(Reg::StatusCommand), ata::ST_DRDY | ata::ST_ERR);
    }
}

TEST(cd_bay_command) {
    mmc::State st;  // with or without audio, or a disc
    const mmc::Disc none{0};
    Run r = run({mmc::OP_BAY, 'I', 'S', 'B', mmc::BAY_HELLO, 0, 0, 0, 32}, none, st);
    CHECK_EQ(r.data.size(), 32u);
    CHECK(std::memcmp(r.data.data(), "ISB\1\0\0\0\0000.", 10) == 0);
    CHECK(failedWith(run({mmc::OP_BAY}, none, st), st, mmc::SENSE_BAD_OPCODE));
    CHECK(failedWith(run({mmc::OP_BAY, 'I', 'S', 'B', 99}, none, st), st, mmc::SENSE_BAD_FIELD));
    CHECK(failedWith(run({mmc::OP_BAY, 'I', 'S', 'B', mmc::BAY_CHECK, 0, 0, 1, 1}, none, st), st, mmc::SENSE_BAD_FIELD));
    r = run({mmc::OP_BAY, 'I', 'S', 'B', mmc::BAY_CHECK, 0, 0, 0, 64}, none, st);
    CHECK(r.reply.kind == mmc::Reply::Kind::Take);
    CHECK_EQ(r.reply.bytes, 64);
    const uint8_t p[12] = {mmc::OP_BAY, 'I', 'S', 'B', mmc::BAY_CHECK, 0, 0, 0, 64};
    uint8_t d[64];
    for (unsigned i = 0; i < 64; ++i) d[i] = uint8_t(i * 7 + 3);
    CHECK(mmc::parameters(p, d, 64, st).kind == mmc::Reply::Kind::Good);
    d[63] ^= 1;
    CHECK(mmc::parameters(p, d, 64, st).kind == mmc::Reply::Kind::Error);
    CHECK_EQ(st.sense.asc, 0x26);
}

TEST(cd_player_volume) {
    Rig rig;
    // A disc of one steady level, left 8000, right -4000
    auto steady = [](uint64_t, void* data, size_t bytes) {
        for (size_t i = 0; i < bytes; i += 4) {
            const int16_t s[2] = {8000, -4000};
            std::memcpy(static_cast<uint8_t*>(data) + i, s, 4);
        }
        return true;
    };
    int biggest_step = 0, last = CENTRE;
    auto play = [&](double& left, double& right) {
        double l = 0, r = 0;
        for (int i = 0; i < 40; ++i) {
            for (int k = 0; k < 3; ++k) rig.player.service(steady);
            rig.render();
            for (uint32_t w : rig.out) {
                const int v = int(w & 0xFFFF);
                if (std::abs(v - last) > biggest_step) biggest_step = std::abs(v - last);
                last = v;
                if (i >= 30) l += v - CENTRE, r += int(w >> 16) - CENTRE;
            }
        }
        left = l / (10 * 512) / SWING * 32768;
        right = r / (10 * 512) / SWING * 32768;
    };
    double l, r;
    rig.link.play(300, 1000);
    play(l, r);
    CHECK(std::fabs(l - 8000) < 5 && std::fabs(r + 4000) < 5);
    biggest_step = 0;
    rig.link.setVolume(Volume{1, 128, 2, 0});
    play(l, r);
    CHECK(std::fabs(l - 8000.0 * 129 / 256) < 5 && std::fabs(r) < 5);
    rig.link.setVolume(Volume{2, 255, 1, 255});  // swapped
    play(l, r);
    CHECK(std::fabs(l + 4000) < 5 && std::fabs(r - 8000) < 5);
    rig.link.setVolume(Volume{3, 255, 0, 255});  // both on the left, the right muted
    play(l, r);
    CHECK(std::fabs(l - 2000) < 5 && std::fabs(r) < 5);
    rig.link.setVolume(Volume{});
    play(l, r);
    CHECK(std::fabs(l - 8000) < 5 && std::fabs(r + 4000) < 5);
    rig.link.setMaster(64);  // the control program's, on top
    play(l, r);
    CHECK(std::fabs(l - 2000) < 5 && std::fabs(r + 1000) < 5);
    rig.link.setVolume(Volume{1, 128, 2, 0});
    play(l, r);
    CHECK(std::fabs(l - 8000.0 * 32 / 256) < 5 && std::fabs(r) < 5);
    rig.link.setVolume(Volume{});
    rig.link.setMaster(255);
    play(l, r);
    CHECK(std::fabs(l - 8000) < 5 && std::fabs(r + 4000) < 5);
    CHECK(biggest_step <= 3);  // of 1,134: no clicks
    CHECK_EQ(rig.player.underruns(), 0u);
}

// Every sample of a play reaches the PWM in order: with the filter taken out
// by comparing against the same samples pushed through one of our own.
TEST(cd_player_plays_every_sample) {
    Rig rig;
    rig.ms(60);  // the resting level comes up
    CHECK_EQ(rig.out.back(), uint32_t(CENTRE) << 16 | uint32_t(CENTRE));
    rig.link.play(740, 800);  // across tracks 2 and 3
    while (!rig.player.running()) rig.player.service(rig.bin);
    Upsampler expected;
    uint32_t want[OVERSAMPLE];
    const uint64_t first = 740ull * 588, total = 60ull * 588;
    uint64_t n = 0;
    bool same = true;
    while (n < total) {
        for (int i = 0; i < 3; ++i) rig.player.service(rig.bin);
        rig.render();
        for (size_t i = 0; i < 128; ++i, ++n) {
            int gain = n >= 63 ? 256 : int(n + 1) * 4;
            int16_t l = n < total ? int16_t(leftAt(first + n) * gain / 256) : 0;
            int16_t r = n < total ? int16_t(int((first + n) / 588) * gain / 256) : 0;
            expected.push(l, r, CENTRE, want);
            same &= std::memcmp(want, &rig.out[i * OVERSAMPLE], sizeof want) == 0;
        }
    }
    CHECK(same);
    rig.ms(10);
    CHECK_EQ(rig.link.status(), COMPLETED);
    CHECK_EQ(rig.link.position(), 800u);
    CHECK_EQ(rig.player.underruns(), 0u);
    CHECK_EQ(rig.bin.largest, unsigned(Player::CHUNK));
    CHECK(rig.bin.unaligned <= 2);  // whole card sectors, but at the ends and where the ring wraps
}

TEST(cd_player_rides_out_a_slow_card) {
    Rig rig;
    rig.link.play(300, 1000);
    rig.ms(500);
    CHECK(rig.player.running());
    rig.ms(300, false);  // nothing from the card for 0.3 s
    CHECK(rig.player.running());
    rig.ms(200);
    CHECK_EQ(rig.player.underruns(), 0u);
    rig.ms(600, false);  // longer than the ring lasts: silence, counted once, then on from there
    CHECK_EQ(rig.player.underruns(), 1u);
    const uint32_t at = rig.player.position();
    rig.ms(300);
    CHECK_EQ(rig.link.status(), PLAYING);
    CHECK(rig.player.position() > at);
    CHECK_EQ(rig.player.underruns(), 1u);
}

TEST(cd_player_read_errors) {
    Rig rig;
    rig.link.play(300, 1000);
    rig.bin.fail = 2;  // two in a row, then it reads
    rig.ms(300);
    CHECK_EQ(rig.link.status(), PLAYING);
    CHECK_EQ(rig.player.readErrors(), 2u);
    rig.bin.fail = 1000;
    rig.ms(300);
    CHECK_EQ(rig.link.status(), FAILED);
    CHECK(rig.player.stopped());
    rig.bin.fail = 0;  // and it can play again
    rig.link.play(300, 320);
    rig.ms(600);
    CHECK_EQ(rig.link.status(), COMPLETED);
}

TEST(cd_player_play_then_pause_at_once) {
    Rig rig;
    rig.link.play(450, 1000);
    CHECK(rig.link.pause());  // core 0 has seen neither
    rig.ms(200);
    CHECK_EQ(rig.link.status(), PAUSED);
    CHECK_EQ(rig.link.position(), 450u);
    CHECK(rig.link.resume());
    rig.ms(200);
    CHECK_EQ(rig.link.status(), PLAYING);
    rig.link.play(800, 1000);  // another track while one plays: from its start
    CHECK_EQ(rig.link.position(), 800u);
    rig.ms(100);
    CHECK(rig.link.position() >= 800);
    CHECK_EQ(rig.player.underruns(), 0u);
}

TEST(cd_player_gap_not_in_the_file) {
    CdTrack list[2];
    list[1] = CdTrack{150, 0, 150, 0, 2352, true};
    list[0].audio = true;
    CdTracks t{400, 1, list + 1};  // one track: 150 silent frames, then the file
    Rig rig;
    rig.player.setTracks(&t);
    rig.link.play(140, 160);
    unsigned n = 0;
    while (rig.link.status() != COMPLETED && ++n < 2000) rig.ms(1);
    CHECK(n < 2000);
    CHECK_EQ(rig.player.readErrors(), 0u);
    CHECK_EQ(rig.link.position(), 160u);
}

// The link between two threads: what's taken is always one whole request.
TEST(cd_link_two_threads) {
    Link link;
    std::atomic<bool> done{false};
    bool whole = true;
    uint32_t last = 0;
    std::thread reader([&] {
        while (true) {
            const bool end = done.load();
            Request r;
            if (link.take(r)) {
                whole &= r.end == r.start * 2 + 1 && r.start > last;
                last = r.start;
                link.report(PLAYING, r.start);
            } else if (end) {
                break;
            }
        }
    });
    for (uint32_t i = 1; i <= 200000; ++i) link.play(i, i * 2 + 1);
    done = true;
    reader.join();
    CHECK(whole);
    CHECK_EQ(last, 200000u);
    CHECK_EQ(link.position(), 200000u);
}

// The sound: a tone comes through at its level, and what isn't the tone stays
// low within hearing.
TEST(cd_upsampler_sound) {
    const double pi = 3.14159265358979323846;
    auto measure = [&](double hz, double level_db, double& gain_db, double& noise_db) {
        const size_t N = 44100 / 4;  // whole cycles for multiples of 4 Hz
        const double amp = 32767 * std::pow(10, level_db / 20);
        Upsampler up;
        std::vector<double> x(N * OVERSAMPLE);
        uint32_t w[OVERSAMPLE];
        for (size_t i = 0; i < N + 100; ++i) {
            up.push(int16_t(std::lround(amp * std::sin(2 * pi * hz * double(i) / 44100))), 0, CENTRE, w);
            for (unsigned p = 0; p < OVERSAMPLE; ++p) {
                CHECK((w[p] & 0xFFFF) <= uint32_t(PWM_STEPS) && (w[p] >> 16) == uint32_t(CENTRE));
                if (i >= 100) x[(i - 100) * OVERSAMPLE + p] = double(w[p] & 0xFFFF) - CENTRE;
            }
        }
        auto bin = [&](double f) {
            double re = 0, im = 0;
            for (size_t i = 0; i < x.size(); ++i) {
                double a = 2 * pi * f * double(i) / (44100.0 * OVERSAMPLE);
                re += x[i] * std::cos(a);
                im += x[i] * std::sin(a);
            }
            return 2 * std::hypot(re, im) / double(x.size());
        };
        const double tone = bin(hz);
        gain_db = 20 * std::log10(tone / (amp / 32768 * SWING));
        double noise = 0;  // every 100th of the 4 Hz bins up to 16 kHz
        unsigned bins = 0;
        for (double f = 212; f < 16000; f += 404, ++bins)
            if (std::fabs(f - hz) > 8) noise += bin(f) * bin(f);
        noise_db = 10 * std::log10(noise / bins * 4000) - 20 * std::log10(double(SWING));
    };
    double gain, noise;
    measure(1000, -1, gain, noise);
    std::printf("  1 kHz: gain %.2f dB, noise to 16 kHz %.1f dB below full scale\n", gain, -noise);
    CHECK(std::fabs(gain) < 0.2);
    CHECK(noise < -60);
    measure(12000, -6, gain, noise);
    std::printf("  12 kHz: gain %.2f dB, noise to 16 kHz %.1f dB below full scale\n", gain, -noise);
    CHECK(std::fabs(gain) < 2);
    CHECK(noise < -58);
}

void run_cd_audio_tests() {
    RUN(cd_tracks_from_a_sheet);
    RUN(cd_tracks_gaps_left_out_and_cooked_data);
    RUN(cd_tracks_refusals);
    RUN(cd_toc_lists_every_track);
    RUN(cd_toc_of_99_tracks_fits);
    RUN(cd_audio_commands_without_an_output);
    RUN(cd_audio_commands);
    RUN(cd_audio_mode_pages);
    RUN(cd_mode_select_sets_the_volume);
    RUN(cd_mode_select_through_the_drive);
    RUN(cd_bay_command);
    RUN(cd_player_volume);
    RUN(cd_player_plays_every_sample);
    RUN(cd_player_rides_out_a_slow_card);
    RUN(cd_player_read_errors);
    RUN(cd_player_play_then_pause_at_once);
    RUN(cd_player_gap_not_in_the_file);
    RUN(cd_link_two_threads);
    RUN(cd_upsampler_sound);
}
