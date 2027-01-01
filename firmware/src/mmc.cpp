#include "mmc.h"

#include "core1_ram.h"
#include "version.h"

namespace mmc {

namespace {

// Big-endian fields, as SCSI packs them.
CORE1_RAM_CD uint16_t be16(const uint8_t* p) { return uint16_t(p[0] << 8 | p[1]); }
CORE1_RAM_CD uint32_t be32(const uint8_t* p) {
    return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3];
}

// A reply being built: bytes past `size` are counted but not stored, so a
// reply cut by the allocation length still reports its full length.
struct Out {
    uint8_t* p;
    size_t size;
    size_t n = 0;
    CORE1_RAM_CD void u8(uint8_t v) {
        if (n < size) p[n] = v;
        ++n;
    }
    CORE1_RAM_CD void u16(uint16_t v) {
        u8(uint8_t(v >> 8));
        u8(uint8_t(v));
    }
    CORE1_RAM_CD void u32(uint32_t v) {
        u16(uint16_t(v >> 16));
        u16(uint16_t(v));
    }
    CORE1_RAM_CD void zeros(unsigned count) {
        for (unsigned i = 0; i < count; ++i) u8(0);
    }
    // A space-padded ASCII field, `width` bytes.
    CORE1_RAM_CD void text(const char* s, unsigned width) {
        for (unsigned i = 0; i < width; ++i) u8(*s ? uint8_t(*s++) : uint8_t(' '));
    }
    // Fills in a length field written earlier as a placeholder.
    CORE1_RAM_CD void set16(size_t at, uint16_t v) {
        if (at + 1 < size) {
            p[at] = uint8_t(v >> 8);
            p[at + 1] = uint8_t(v);
        }
    }
    CORE1_RAM_CD void set32(size_t at, uint32_t v) {
        set16(at, uint16_t(v >> 16));
        set16(at + 2, uint16_t(v));
    }
};

CORE1_RAM_CD Reply good(State& st) {
    st.sense = SENSE_NONE;
    return Reply{Reply::Kind::Good, 0, 0, 0};
}

CORE1_RAM_CD Reply error(State& st, const Sense& s) {
    st.sense = s;
    return Reply{Reply::Kind::Error, 0, 0, 0};
}

// `out`'s reply, cut to the host's allocation length.
CORE1_RAM_CD Reply data(State& st, const Out& out, uint32_t allocation) {
    st.sense = SENSE_NONE;
    uint32_t n = out.n < out.size ? uint32_t(out.n) : uint32_t(out.size);
    if (n > allocation) n = allocation;
    return Reply{Reply::Kind::Data, uint16_t(n), 0, 0};
}

// A TOC address: LBA, or MSF (00h, M, S, F) when the host asks for it.
CORE1_RAM_CD void address(Out& out, uint32_t lba, bool msf) {
    if (!msf) {
        out.u32(lba);
        return;
    }
    uint8_t m, s, f;
    toMsf(lba, m, s, f);
    out.u8(0);
    out.u8(m);
    out.u8(s);
    out.u8(f);
}

constexpr uint8_t DATA_TRACK = 0x14;   // ADR 1 (position), control 4 (a data track)
constexpr uint8_t AUDIO_TRACK = 0x10;  // control 0: two channels, no copying, no pre-emphasis
constexpr uint8_t LEAD_OUT = 0xAA;

// The disc's tracks: the list's, or the one data track. `n` from 1.
CORE1_RAM_CD uint8_t trackCount(const Disc& d) { return d.tracks ? d.tracks->count : 1; }
CORE1_RAM_CD uint8_t control(const Disc& d, uint8_t n) {
    return d.tracks && d.tracks->track[n - 1].audio ? AUDIO_TRACK : DATA_TRACK;
}
CORE1_RAM_CD uint32_t trackStart(const Disc& d, uint8_t n) { return d.tracks ? d.tracks->track[n - 1].start : 0; }
CORE1_RAM_CD uint32_t leadOut(const Disc& d) { return d.tracks ? d.tracks->lead_out : d.frames; }

// One entry of the full TOC (READ TOC format 2): `point` at P-MSF.
CORE1_RAM_CD void tocPoint(Out& out, uint8_t ctl, uint8_t point, uint8_t pm, uint8_t ps, uint8_t pf) {
    out.u8(1);  // session
    out.u8(ctl);
    out.u8(0);  // TNO: the lead-in
    out.u8(point);
    out.zeros(4);  // running time in the lead-in, and a zero byte
    out.u8(pm);
    out.u8(ps);
    out.u8(pf);
}

// A GET CONFIGURATION feature's header, if the host asked for it (rt 0: all
// from `start`, 1: the current ones from `start`, 2: only `start`): its code,
// persistent and current bits, and its payload's length. True if written, so
// the caller writes the payload.
CORE1_RAM_CD bool feature(Out& out, uint8_t rt, uint16_t start, uint16_t code, bool persistent, bool current,
                       uint8_t length) {
    bool wanted = rt == 2 ? code == start : code >= start && (rt == 0 || current);
    if (!wanted) return false;
    out.u16(code);
    out.u8(uint8_t((persistent ? 0x02 : 0) | (current ? 0x01 : 0)));  // version 0
    out.u8(length);
    return true;
}

CORE1_RAM_CD Reply readToc(const uint8_t* c, const Disc& disc, State& st, Out& out) {
    if (!disc.frames) return error(st, SENSE_NO_MEDIUM);
    bool msf = (c[1] & 0x02) != 0;
    uint8_t format = c[2] & 0x0F;
    if (format == 0) format = uint8_t(c[9] >> 6);  // older hosts (SFF-8020) put it in the control byte
    const uint8_t track = c[6], last = trackCount(disc);
    out.u16(0);  // length, below
    out.u8(1);   // first track, or session
    out.u8(format == 0 ? last : 1);
    switch (format) {
        case 0:  // the TOC: the tracks from `track` on, then the lead-out
            if (track > last && track != LEAD_OUT) return error(st, SENSE_BAD_FIELD);
            for (unsigned n = track ? track : 1; n <= last; ++n) {
                out.u8(0);
                out.u8(control(disc, uint8_t(n)));
                out.u8(uint8_t(n));
                out.u8(0);
                address(out, trackStart(disc, uint8_t(n)), msf);
            }
            out.u8(0);
            out.u8(control(disc, last));
            out.u8(LEAD_OUT);
            out.u8(0);
            address(out, leadOut(disc), msf);
            break;
        case 1:  // session information: one session, its first track at frame 0
            out.u8(0);
            out.u8(control(disc, 1));
            out.u8(1);
            out.u8(0);
            address(out, 0, msf);
            break;
        case 2: {  // the full TOC, as the lead-in holds it: points A0h, A1h, A2h and the tracks
            uint8_t m, s, f;
            toMsf(leadOut(disc), m, s, f);
            tocPoint(out, control(disc, 1), 0xA0, 1, 0x00, 0);  // first track 1, disc type 00h (CD-DA or CD-ROM)
            tocPoint(out, control(disc, last), 0xA1, last, 0, 0);
            tocPoint(out, control(disc, last), 0xA2, m, s, f);  // the lead-out's start
            for (unsigned n = 1; n <= last; ++n) {
                toMsf(trackStart(disc, uint8_t(n)), m, s, f);
                tocPoint(out, control(disc, uint8_t(n)), uint8_t(n), m, s, f);
            }
            break;
        }
        default:
            return error(st, SENSE_BAD_FIELD);
    }
    out.set16(0, uint16_t(out.n - 2));
    return data(st, out, be16(c + 7));
}

// READ SUB-CHANNEL: whether audio is playing, and where the disc is.
CORE1_RAM_CD Reply readSubChannel(const uint8_t* c, const Disc& disc, State& st, Out& out) {
    if (!disc.frames) return error(st, SENSE_NO_MEDIUM);
    const bool msf = (c[1] & 0x02) != 0;
    out.u8(0);
    out.u8(st.audio->status());
    out.u16(0);  // length, below
    if (c[2] & 0x40) {  // with the Q sub-channel's data
        switch (c[3]) {
            case 1: {  // the current position
                uint32_t at = st.audio->position();
                if (at >= leadOut(disc)) at = leadOut(disc) - 1;
                const uint8_t n = uint8_t(disc.tracks ? disc.tracks->at(at) + 1 : 1);
                const uint32_t start = trackStart(disc, n);
                out.u8(1);
                out.u8(control(disc, n));
                out.u8(n);
                out.u8(at < start ? 0 : 1);  // index 0 is the pregap
                address(out, at, msf);
                if (msf) {
                    uint32_t rel = at < start ? start - at : at - start;  // the pregap counts down
                    out.u8(0);
                    out.u8(uint8_t(rel / (75 * 60)));
                    out.u8(uint8_t(rel / 75 % 60));
                    out.u8(uint8_t(rel % 75));
                } else {
                    out.u32(at - start);
                }
                break;
            }
            case 2:  // the disc's catalogue number: none
                out.u8(2);
                out.zeros(19);
                break;
            case 3:  // a track's ISRC: none
                if (c[6] < 1 || c[6] > trackCount(disc)) return error(st, SENSE_BAD_FIELD);
                out.u8(3);
                out.u8(control(disc, c[6]));
                out.u8(c[6]);
                out.zeros(17);
                break;
            default:
                return error(st, SENSE_BAD_FIELD);
        }
    }
    out.set16(2, uint16_t(out.n - 4));
    return data(st, out, be16(c + 7));
}

constexpr uint32_t FROM_HERE = 0xFFFFFFFF;  // PLAY AUDIO's start: where the disc is now

CORE1_RAM_CD Reply playAudio(const Disc& disc, State& st, uint32_t start, uint32_t end) {
    if (!disc.frames) return error(st, SENSE_NO_MEDIUM);
    if (start >= leadOut(disc)) return error(st, SENSE_BAD_LBA);
    if (end > leadOut(disc)) end = leadOut(disc);
    if (end <= start) return good(st);  // nothing to play isn't an error, and changes nothing
    if (!disc.tracks) return error(st, SENSE_WRONG_TRACK);
    uint8_t i = disc.tracks->at(start);
    if (!disc.tracks->track[i].audio) return error(st, SENSE_WRONG_TRACK);
    for (++i; i < disc.tracks->count; ++i)  // up to any data track after it
        if (!disc.tracks->track[i].audio && end > disc.tracks->track[i].pregap) end = disc.tracks->track[i].pregap;
    st.audio->play(start, end);
    return good(st);
}

// PLAY AUDIO MSF's addresses: the disc's, whose frame 0 is 00:02:00.
CORE1_RAM_CD bool fromMsf(const uint8_t* p, uint32_t& lba) {
    if (p[1] > 59 || p[2] > 74) return false;
    uint32_t x = (uint32_t(p[0]) * 60 + p[1]) * 75 + p[2];
    lba = x < 150 ? 0 : x - 150;
    return true;
}

// MODE SELECT: the pages come from the host next, for parameters().
CORE1_RAM_CD Reply modeSelect(const uint8_t* c, State& st) {
    const uint32_t n = c[0] == OP_MODE_SELECT_6 ? c[4] : be16(c + 7);
    if ((c[1] & 0x01) || n > MAX_PARAMETERS) return error(st, SENSE_BAD_FIELD);  // nothing is saved
    if (!n) return good(st);
    return Reply{Reply::Kind::Take, uint16_t(n), 0, 0};
}

// OP_BAY, but for BAY_HELLO.
CORE1_RAM_CD Reply bay(const uint8_t* c, State& st) {
    const uint16_t n = be16(c + 7);
    st.sense = SENSE_NONE;
    if (c[4] == BAY_CHECK) {
        if (!n) return good(st);
        if (n <= MAX_PARAMETERS) return Reply{Reply::Kind::Take, n, 0, 0};
    } else if (c[4] == BAY_DISC) {
        if (n && n <= 64) return Reply{Reply::Kind::Take, n, 0, 0};
    } else if (c[4] == BAY_STATUS) {
        if (n) return Reply{Reply::Kind::Ask, n < BAY_STATUS_BYTES ? n : BAY_STATUS_BYTES, 0, 0};
    } else if (c[4] == BAY_LIST || c[4] == BAY_TITLES) {
        if (n) return Reply{Reply::Kind::Ask, n < BAY_LIST_BYTES ? n : BAY_LIST_BYTES, 0, 0};
    } else if (c[4] == BAY_SETTINGS) {
        if (n) return Reply{Reply::Kind::Ask, n < BAY_SETTINGS_BYTES ? n : BAY_SETTINGS_BYTES, 0, 0};
    } else if (c[4] == BAY_SET) {
        if (n && n <= BAY_SET_BYTES) return Reply{Reply::Kind::Take, n, 0, 0};
    } else if (c[4] == BAY_REFRESH) {
        return Reply{Reply::Kind::Ask, 0, 0, 0};
    } else if (c[4] == BAY_VOLUME && st.audio) {
        st.audio->setMaster(c[5]);
        return good(st);
    }
    return error(st, SENSE_BAD_FIELD);
}

// The audio commands, for a drive that plays. False: not one of them.
CORE1_RAM_CD bool audioCommand(const uint8_t* c, const Disc& disc, State& st, Out& out, Reply& r) {
    switch (c[0]) {
        case OP_READ_SUB_CHANNEL:
            r = readSubChannel(c, disc, st, out);
            return true;
        case OP_PLAY_AUDIO_10:
        case OP_PLAY_AUDIO_12: {
            uint32_t start = be32(c + 2), n = c[0] == OP_PLAY_AUDIO_10 ? be16(c + 7) : be32(c + 6);
            if (start == FROM_HERE) start = st.audio->position();
            r = playAudio(disc, st, start, n > 0xFFFFFFFF - start ? 0xFFFFFFFF : start + n);
            return true;
        }
        case OP_PLAY_AUDIO_MSF: {
            uint32_t start = 0, end = 0;
            const bool here = c[3] == 0xFF && c[4] == 0xFF && c[5] == 0xFF;
            if (here) start = st.audio->position();
            if ((!here && !fromMsf(c + 3, start)) || !fromMsf(c + 6, end) || end < start)
                r = error(st, SENSE_BAD_FIELD);
            else
                r = playAudio(disc, st, start, end);
            return true;
        }
        case OP_PAUSE_RESUME:
            if (!disc.frames)
                r = error(st, SENSE_NO_MEDIUM);
            else
                r = ((c[8] & 0x01) ? st.audio->resume() : st.audio->pause()) ? good(st) : error(st, SENSE_BAD_SEQUENCE);
            return true;
        case OP_MODE_SELECT_6:
        case OP_MODE_SELECT_10:
            r = modeSelect(c, st);
            return true;
        case OP_STOP_PLAY_SCAN:
            st.audio->stop();
            r = good(st);
            return true;
        default:
            return false;
    }
}

// GET CONFIGURATION's features: the CD-ROM profile, and what a read-only
// drive with a tray implies.
CORE1_RAM_CD Reply getConfiguration(const uint8_t* c, const Disc& disc, State& st, Out& out) {
    uint8_t rt = c[1] & 0x03;  // 0: all features, 1: the current ones, 2: just one
    uint16_t start = be16(c + 2);
    if (rt == 3) return error(st, SENSE_BAD_FIELD);
    bool present = disc.frames != 0;
    out.u32(0);  // length, below
    out.u16(0);
    out.u16(present ? 0x0008 : 0x0000);  // current profile: CD-ROM, or none without a disc
    if (feature(out, rt, start, 0x0000, true, true, 4)) {  // profile list: just CD-ROM
        out.u16(0x0008);
        out.u8(present ? 0x01 : 0x00);
        out.u8(0);
    }
    if (feature(out, rt, start, 0x0001, true, true, 4)) out.u32(0x00000002);  // core: the ATAPI interface
    if (feature(out, rt, start, 0x0003, true, true, 4)) {                     // removable medium
        out.u8(0x29);  // a tray, eject, lock
        out.zeros(3);
    }
    if (feature(out, rt, start, 0x0010, false, present, 8)) {  // random readable
        out.u32(FRAME_BYTES);
        out.u16(1);  // blocking
        out.zeros(2);
    }
    if (feature(out, rt, start, 0x001E, false, present, 4)) out.zeros(4);  // CD read
    out.set32(0, uint32_t(out.n - 4));
    return data(st, out, be16(c + 7));
}

CORE1_RAM_CD Reply getEventStatus(const uint8_t* c, const Disc& disc, State& st, Out& out) {
    if (!(c[1] & 0x01)) return error(st, SENSE_BAD_FIELD);  // polled only: no asynchronous events
    constexpr uint8_t MEDIA_CLASS = 0x10;
    if (c[4] & MEDIA_CLASS) {
        out.u16(6);
        out.u8(0x04);  // a media event
        out.u8(MEDIA_CLASS);
        out.u8(st.media_event);  // new media, removal, or no change
        st.media_event = MEDIA_NO_CHANGE;
        out.u8(disc.frames ? 0x02 : 0x00);   // media present; the tray closed
        out.zeros(2);
    } else {
        out.u16(2);
        out.u8(0x80);  // no event available
        out.u8(MEDIA_CLASS);
    }
    return data(st, out, be16(c + 7));
}

CORE1_RAM_CD Reply modeSense(const uint8_t* c, const Disc& disc, State& st, Out& out, bool six) {
    uint8_t pc = uint8_t(c[2] >> 6);  // 0 current, 1 changeable, 2 default, 3 saved
    uint8_t page = c[2] & 0x3F;
    if (pc == 3) return error(st, SENSE_NO_SAVING);
    if (page != 0x01 && page != 0x2A && page != 0x3F && !(page == 0x0E && st.audio)) return error(st, SENSE_BAD_FIELD);
    // A 120 mm CD, data or data and audio, or no disc with the tray closed
    uint8_t medium = !disc.frames ? 0x70 : trackCount(disc) > 1 ? 0x03 : 0x01;
    if (six) {
        out.u8(0);  // length, below
        out.u8(medium);
        out.zeros(2);  // device-specific; no block descriptors
    } else {
        out.u16(0);
        out.u8(medium);
        out.zeros(5);
    }
    bool changeable = pc == 1;  // nothing is
    if (page == 0x01 || page == 0x3F) {  // read error recovery
        out.u8(0x01);
        out.u8(6);
        out.u8(0);
        out.u8(changeable ? 0 : 5);  // read retry count
        out.zeros(4);
    }
    if (st.audio && (page == 0x0E || page == 0x3F)) {  // audio control
        out.u8(0x0E);
        out.u8(14);
        out.u8(changeable ? 0 : 0x04);  // PLAY AUDIO finishes as soon as it has started
        out.zeros(3);
        out.u16(changeable ? 0 : 75);
        // The outputs, left and right: what each plays, and its volume
        const cd_audio::Volume v = pc == 0 ? st.audio->volume() : cd_audio::Volume{};
        out.u8(changeable ? 0x03 : v.left_from);
        out.u8(changeable ? 0xFF : v.left);
        out.u8(changeable ? 0x03 : v.right_from);
        out.u8(changeable ? 0xFF : v.right);
        out.zeros(4);
    }
    if (page == 0x2A || page == 0x3F) {  // CD capabilities and mechanical status
        constexpr uint16_t SPEED_KBS = 1411;  // about 8x, what the SD card gives
        out.u8(0x2A);
        out.u8(20);
        out.zeros(2);  // reads CD-ROM only, writes nothing
        out.u8(st.audio && !changeable ? 0x01 : 0);  // plays audio
        out.u8(0);  // no digital audio (READ CD)
        out.u8(changeable ? 0 : 0x29);  // a tray, eject, lock
        const bool plays = st.audio && !changeable;
        out.u8(plays ? 0x03 : 0);             // each side's volume and muting is its own
        out.u16(changeable ? 0 : SPEED_KBS);  // maximum read speed
        out.u16(plays ? 256 : 0);             // volume levels
        out.u16(0);                           // buffer size
        out.u16(changeable ? 0 : SPEED_KBS);  // current read speed
        out.zeros(6);
    }
    if (six)
        out.p[0] = uint8_t(out.n - 1);
    else
        out.set16(0, uint16_t(out.n - 2));
    return data(st, out, six ? c[4] : be16(c + 7));
}

CORE1_RAM_CD Reply inquiry(const uint8_t* c, State& st, Out& out) {
    if ((c[1] & 0x01) || c[2]) return error(st, SENSE_BAD_FIELD);  // no vital product data pages
    out.u8(0x05);  // a CD-ROM device
    out.u8(0x80);  // removable
    out.u8(0x00);
    out.u8(0x32);  // ATAPI version 3, response format 2
    out.u8(31);    // the rest's length
    out.zeros(3);
    out.text("IDESynth", 8);
    out.text("Bay CD-ROM", 16);
    out.text(FIRMWARE_VERSION, 4);
    return data(st, out, be16(c + 3));
}

// The frames from `lba` exist, or the packet fails: no disc, or out of range.
CORE1_RAM_CD bool inRange(const Disc& disc, State& st, uint32_t lba, uint32_t frames, Reply& failed) {
    if (!disc.frames) {
        failed = error(st, SENSE_NO_MEDIUM);
        return false;
    }
    if (lba >= disc.frames || frames > disc.frames - lba) {
        // On the disc, but past the data: an audio track
        const uint32_t end = leadOut(disc);
        failed = error(st, lba < end && frames <= end - lba ? SENSE_WRONG_TRACK : SENSE_BAD_LBA);
        return false;
    }
    return true;
}

}  // namespace

CORE1_RAM_CD void powerOn(State& state, const Disc& disc) {
    state.sense = SENSE_NONE;
    state.unit_attention = true;
    state.attention = SENSE_POWER_ON;
    state.media_event = disc.frames ? MEDIA_NEW : MEDIA_NO_CHANGE;
    if (state.audio) {
        state.audio->seek(0);
        state.audio->setVolume(cd_audio::Volume{});
    }
}

CORE1_RAM_CD void discChanged(State& state, const Disc& disc) {
    if (state.audio) state.audio->seek(0);
    if (disc.frames) {
        state.unit_attention = true;
        state.attention = SENSE_MEDIUM_CHANGED;
        state.media_event = MEDIA_NEW;
    } else {
        state.unit_attention = false;  // nothing to read: NOT READY says so
        state.media_event = MEDIA_REMOVED;
    }
}

CORE1_RAM_CD void toMsf(uint32_t lba, uint8_t& m, uint8_t& s, uint8_t& f) {
    uint32_t x = lba + 150;  // the 2 s pregap, at 75 frames a second
    f = uint8_t(x % 75);
    s = uint8_t(x / 75 % 60);
    m = uint8_t(x / (75 * 60));
}

CORE1_RAM_CD uint32_t readLength(const uint8_t* c) {
    if (c[0] == OP_READ_10) return be16(c + 7);
    if (c[0] == OP_READ_12) return be32(c + 6);
    return 0;
}

CORE1_RAM_CD Reply execute(const uint8_t* c, const Disc& disc, State& st, uint8_t* buffer, size_t size) {
    Out out{buffer, size};
    uint8_t op = c[0];
    // MMC: the first four report no unit attention, so a host can always ask
    // what the drive is and what happened.
    bool attention_exempt = op == OP_INQUIRY || op == OP_REQUEST_SENSE || op == OP_GET_CONFIGURATION ||
                            op == OP_GET_EVENT_STATUS ||
                            // Ours too: the control program mustn't take the news of a
                            // disc change before Windows has it.
                            (op == OP_BAY && c[1] == 'I' && c[2] == 'S' && c[3] == 'B');
    if (st.unit_attention && !attention_exempt) {
        st.unit_attention = false;
        return error(st, st.attention);
    }
    Reply failed{};
    switch (op) {
        case OP_TEST_UNIT_READY:
            return disc.frames ? good(st) : error(st, SENSE_NO_MEDIUM);
        case OP_REQUEST_SENSE: {
            Sense s = st.unit_attention ? st.attention : st.sense;
            st.unit_attention = false;
            out.u8(0x70);  // current error, fixed format
            out.u8(0);
            out.u8(s.key);
            out.zeros(4);  // information
            out.u8(10);    // the rest's length
            out.zeros(4);  // command-specific information
            out.u8(s.asc);
            out.u8(s.ascq);
            out.zeros(4);
            return data(st, out, c[4]);  // and the sense is cleared
        }
        case OP_INQUIRY:
            return inquiry(c, st, out);
        case OP_START_STOP_UNIT:   // eject and load do nothing yet
            if (st.audio && !(c[4] & 0x01)) st.audio->stop();
            return good(st);
        case OP_PREVENT_ALLOW:     // nor does locking the tray
        case OP_SET_CD_SPEED:      // the card sets the speed
            return good(st);
        case OP_READ_CAPACITY:
            if (!disc.frames) return error(st, SENSE_NO_MEDIUM);
            out.u32(leadOut(disc) - 1);  // the last frame's address, audio or not
            out.u32(FRAME_BYTES);
            return data(st, out, 8);
        case OP_READ_10:
        case OP_READ_12: {
            uint32_t lba = be32(c + 2);
            uint32_t frames = readLength(c);
            if (frames == 0) return disc.frames ? good(st) : error(st, SENSE_NO_MEDIUM);
            if (!inRange(disc, st, lba, frames, failed)) return failed;
            st.sense = SENSE_NONE;
            return Reply{Reply::Kind::Read, 0, lba, frames};
        }
        case OP_SEEK_10:  // ends any play, as the pickup moves
            if (!inRange(Disc{leadOut(disc)}, st, be32(c + 2), 1, failed)) return failed;
            if (st.audio) st.audio->seek(be32(c + 2));
            return good(st);
        case OP_VERIFY_10: {  // the image can't hold a bad frame, so a range check is the job
            uint32_t frames = be16(c + 7);
            if (frames == 0) return disc.frames ? good(st) : error(st, SENSE_NO_MEDIUM);
            return inRange(disc, st, be32(c + 2), frames, failed) ? good(st) : failed;
        }
        case OP_READ_TOC:
            return readToc(c, disc, st, out);
        case OP_BAY:
            if (c[1] != 'I' || c[2] != 'S' || c[3] != 'B') return error(st, SENSE_BAD_OPCODE);
            if (c[4] == BAY_HELLO) {
                out.text("ISB", 3);
                out.u8(BAY_PROTOCOL);
                out.zeros(4);
                out.text(FIRMWARE_VERSION, 24);
                return data(st, out, be16(c + 7));
            }
            return bay(c, st);
        case OP_GET_CONFIGURATION:
            return getConfiguration(c, disc, st, out);
        case OP_GET_EVENT_STATUS:
            return getEventStatus(c, disc, st, out);
        case OP_MODE_SENSE_6:
            return modeSense(c, disc, st, out, true);
        case OP_MODE_SENSE_10:
            return modeSense(c, disc, st, out, false);
        default: {
            Reply r;
            if (st.audio && audioCommand(c, disc, st, out, r)) return r;
            return error(st, SENSE_BAD_OPCODE);
        }
    }
}

CORE1_RAM_CD Reply parameters(const uint8_t* c, const uint8_t* d, size_t n, State& st) {
    if (c[0] == OP_BAY) {
        if (c[4] == BAY_DISC || c[4] == BAY_SET) return Reply{Reply::Kind::Ask, 0, 0, 0};
        // BAY_CHECK
        for (size_t i = 0; i < n; ++i)
            if (d[i] != uint8_t(i * 7 + 3)) return error(st, SENSE_BAD_PARAMETER);
        return good(st);
    }
    // The mode parameter header, any block descriptors (nothing in them to
    // change), then the pages: only audio control's can be set.
    const bool six = c[0] == OP_MODE_SELECT_6;
    size_t at = six ? 4 : 8;
    if (n < at) return error(st, SENSE_LIST_LENGTH);
    at += six ? d[3] : be16(d + 6);
    if (at > n) return error(st, SENSE_LIST_LENGTH);
    bool set = false;
    cd_audio::Volume v;
    while (at < n) {
        if (n - at < 2 || size_t(d[at + 1]) + 2 > n - at) return error(st, SENSE_LIST_LENGTH);
        const uint8_t* p = d + at;
        if ((p[0] & 0x3F) != 0x0E || p[1] != 14) return error(st, SENSE_BAD_PARAMETER);
        v.left_from = p[8] & 0x03;
        v.left = p[9];
        v.right_from = p[10] & 0x03;
        v.right = p[11];
        set = true;
        at += size_t(p[1]) + 2;
    }
    if (set) st.audio->setVolume(v);  // only once all of it was right
    return good(st);
}

const char* name(uint8_t opcode) {
    switch (opcode) {
        case OP_TEST_UNIT_READY: return "TEST_UNIT_READY";
        case OP_REQUEST_SENSE: return "REQUEST_SENSE";
        case OP_INQUIRY: return "INQUIRY";
        case OP_MODE_SELECT_6: return "MODE_SELECT_6";
        case OP_MODE_SELECT_10: return "MODE_SELECT_10";
        case OP_MODE_SENSE_6: return "MODE_SENSE_6";
        case OP_START_STOP_UNIT: return "START_STOP";
        case OP_PREVENT_ALLOW: return "PREVENT_ALLOW";
        case OP_READ_CAPACITY: return "READ_CAPACITY";
        case OP_READ_10: return "READ_10";
        case OP_SEEK_10: return "SEEK_10";
        case OP_VERIFY_10: return "VERIFY_10";
        case OP_READ_SUB_CHANNEL: return "READ_SUBCH";
        case OP_READ_TOC: return "READ_TOC";
        case OP_PLAY_AUDIO_10: return "PLAY_AUDIO";
        case OP_PLAY_AUDIO_12: return "PLAY_AUDIO_12";
        case OP_PLAY_AUDIO_MSF: return "PLAY_MSF";
        case OP_PAUSE_RESUME: return "PAUSE_RESUME";
        case OP_STOP_PLAY_SCAN: return "STOP_PLAY";
        case OP_GET_CONFIGURATION: return "GET_CONFIG";
        case OP_GET_EVENT_STATUS: return "GET_EVENT";
        case OP_MODE_SENSE_10: return "MODE_SENSE_10";
        case OP_READ_12: return "READ_12";
        case OP_BAY: return "BAY";
        case OP_SET_CD_SPEED: return "SET_CD_SPEED";
        default: return "?";
    }
}

}  // namespace mmc
