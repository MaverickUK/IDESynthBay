// The CD-ROM drive's packet commands (SCSI multimedia commands, MMC), for
// atapi::Device: a 12-byte command packet in, what to do about it out. Pure
// C++, host-tested; no bus or register knowledge, so each command is tested
// on its own (docs/atapi.md).
//
// The disc's first track is Mode 1 data, 2,048-byte frames from frame 0. With a
// track list (Disc::tracks) audio tracks follow it, and with State::audio the
// drive plays them (cd_audio.h). No raw sectors (READ CD), no writing.
//
// Runs on core 1 (atapi::Device runs a packet as its next job, like an ATA
// command), so it builds replies with plain loops into the caller's buffer:
// no allocation, no library calls.
#pragma once

#include <cstddef>
#include <cstdint>

#include "cd_audio.h"
#include "cd_tracks.h"

namespace mmc {

constexpr unsigned PACKET_BYTES = 12;
constexpr uint32_t FRAME_BYTES = 2048;

// Opcodes handled. Anything else is ILLEGAL REQUEST, "invalid command operation code".
constexpr uint8_t OP_TEST_UNIT_READY = 0x00;
constexpr uint8_t OP_REQUEST_SENSE = 0x03;
constexpr uint8_t OP_INQUIRY = 0x12;
constexpr uint8_t OP_MODE_SELECT_6 = 0x15;
constexpr uint8_t OP_MODE_SENSE_6 = 0x1A;
constexpr uint8_t OP_START_STOP_UNIT = 0x1B;
constexpr uint8_t OP_PREVENT_ALLOW = 0x1E;
constexpr uint8_t OP_READ_CAPACITY = 0x25;
constexpr uint8_t OP_READ_10 = 0x28;
constexpr uint8_t OP_SEEK_10 = 0x2B;
constexpr uint8_t OP_VERIFY_10 = 0x2F;
constexpr uint8_t OP_READ_SUB_CHANNEL = 0x42;
constexpr uint8_t OP_READ_TOC = 0x43;
constexpr uint8_t OP_PLAY_AUDIO_10 = 0x45;
constexpr uint8_t OP_GET_CONFIGURATION = 0x46;
constexpr uint8_t OP_PLAY_AUDIO_MSF = 0x47;
constexpr uint8_t OP_GET_EVENT_STATUS = 0x4A;
constexpr uint8_t OP_PAUSE_RESUME = 0x4B;
constexpr uint8_t OP_STOP_PLAY_SCAN = 0x4E;
constexpr uint8_t OP_MODE_SELECT_10 = 0x55;
constexpr uint8_t OP_MODE_SENSE_10 = 0x5A;
constexpr uint8_t OP_PLAY_AUDIO_12 = 0xA5;
constexpr uint8_t OP_READ_12 = 0xA8;
constexpr uint8_t OP_SET_CD_SPEED = 0xBB;
// IDE Synth Bay's own (docs/windows-control.md): D0h, "ISB", the function, and
// the data's length in bytes 7 and 8. Without "ISB" it's an unknown command.
constexpr uint8_t OP_BAY = 0xD0;
constexpr uint8_t BAY_HELLO = 0;  // in: "ISB", the protocol's version, 4 bytes of 0, the firmware's version (24)
constexpr uint8_t BAY_CHECK = 1;  // out: byte i is 7i + 3, or it fails: does the host's data arrive whole?
constexpr uint8_t BAY_STATUS = 2;   // in: BAY_STATUS_BYTES (bay_control.cpp)
constexpr uint8_t BAY_LIST = 3;     // in: 512 bytes, the discs from number (bytes 5 and 6) on (disc_list.h); byte 6: whether any has a title
constexpr uint8_t BAY_REFRESH = 4;  // reads the card's folder again; the list says when it's in
constexpr uint8_t BAY_DISC = 5;     // out: a disc's name from the list, "tools" or "none"
constexpr uint8_t BAY_VOLUME = 6;   // the master volume, byte 5
constexpr uint8_t BAY_SETTINGS = 7; // in: BAY_SETTINGS_BYTES (bay_control.cpp)
constexpr uint8_t BAY_SET = 8;      // out: "key=value", saved to HDDSYNTH.INI (drive_config::setFromHost)
constexpr uint8_t BAY_TITLES = 9;   // in: as BAY_LIST, with the discs' titles for their names (disc_titles.h)
constexpr uint16_t BAY_STATUS_BYTES = 128;
constexpr uint16_t BAY_SETTINGS_BYTES = 128;
constexpr uint16_t BAY_SET_BYTES = 80;
constexpr uint16_t BAY_LIST_BYTES = 512;
constexpr uint8_t BAY_PROTOCOL = 1;

// Sense data: what went wrong, for CHECK CONDITION and REQUEST SENSE.
struct Sense {
    uint8_t key;   // the top four bits of the Error register on CHECK CONDITION
    uint8_t asc;   // additional sense code
    uint8_t ascq;  // ...and its qualifier
};

constexpr uint8_t KEY_NO_SENSE = 0x0;
constexpr uint8_t KEY_NOT_READY = 0x2;
constexpr uint8_t KEY_MEDIUM_ERROR = 0x3;
constexpr uint8_t KEY_ILLEGAL_REQUEST = 0x5;
constexpr uint8_t KEY_UNIT_ATTENTION = 0x6;

constexpr Sense SENSE_NONE{KEY_NO_SENSE, 0x00, 0x00};
constexpr Sense SENSE_NO_MEDIUM{KEY_NOT_READY, 0x3A, 0x00};       // medium not present
constexpr Sense SENSE_READ_ERROR{KEY_MEDIUM_ERROR, 0x11, 0x00};   // unrecovered read error
constexpr Sense SENSE_BAD_OPCODE{KEY_ILLEGAL_REQUEST, 0x20, 0x00};  // invalid command operation code
constexpr Sense SENSE_BAD_LBA{KEY_ILLEGAL_REQUEST, 0x21, 0x00};     // logical block address out of range
constexpr Sense SENSE_BAD_FIELD{KEY_ILLEGAL_REQUEST, 0x24, 0x00};   // invalid field in the packet
constexpr Sense SENSE_LIST_LENGTH{KEY_ILLEGAL_REQUEST, 0x1A, 0x00};   // parameter list length error
constexpr Sense SENSE_BAD_PARAMETER{KEY_ILLEGAL_REQUEST, 0x26, 0x00};  // invalid field in the parameter list
constexpr Sense SENSE_BAD_SEQUENCE{KEY_ILLEGAL_REQUEST, 0x2C, 0x00};  // command sequence error: nothing to pause
constexpr Sense SENSE_WRONG_TRACK{KEY_ILLEGAL_REQUEST, 0x64, 0x00};   // illegal mode for this track
constexpr Sense SENSE_NO_SAVING{KEY_ILLEGAL_REQUEST, 0x39, 0x00};   // saving parameters not supported
constexpr Sense SENSE_POWER_ON{KEY_UNIT_ATTENTION, 0x29, 0x00};     // power on, reset or bus device reset
constexpr Sense SENSE_MEDIUM_CHANGED{KEY_UNIT_ATTENTION, 0x28, 0x00};  // not ready to ready: medium may have changed

// GET EVENT STATUS NOTIFICATION's media events.
constexpr uint8_t MEDIA_NO_CHANGE = 0x00;
constexpr uint8_t MEDIA_NEW = 0x02;
constexpr uint8_t MEDIA_REMOVED = 0x03;

// The disc in the drive: `frames` 2,048-byte frames of data, or 0 for no disc,
// and all its tracks if there's more than that one.
struct Disc {
    uint32_t frames;
    const CdTracks* tracks = nullptr;
};

// What the drive remembers between packets.
struct State {
    Sense sense = SENSE_NONE;        // the last command's, for REQUEST SENSE
    bool unit_attention = false;     // the next command (not INQUIRY or REQUEST SENSE) reports `attention`
    Sense attention = SENSE_POWER_ON;
    uint8_t media_event = MEDIA_NO_CHANGE;  // GET EVENT STATUS NOTIFICATION reports it once
    cd_audio::Link* audio = nullptr;  // plays audio tracks; nullptr: this drive has no audio output
};

// The drive after power-on or a hardware reset: a unit attention to report,
// and a new-media event if there's a disc.
void powerOn(State& state, const Disc& disc);
// A disc put in or taken out (`disc` as it is now): a disc put in raises a
// unit attention (medium may have changed) and a new-media event; one taken
// out a removal event, and commands then find no medium, as on a real drive.
void discChanged(State& state, const Disc& disc);

// What the device does with a packet.
struct Reply {
    enum class Kind : uint8_t {
        Good,   // done, no data
        Data,   // `bytes` bytes of reply in the caller's buffer, then done
        Read,   // `frames` frames from frame `lba`, then done
        Error,  // CHECK CONDITION with `state.sense`
        Take,   // `bytes` bytes from the host, for parameters()
        Ask,    // core 0 answers (bay_control), with `bytes` bytes, or none
    };
    Kind kind;
    uint16_t bytes;  // Data, Take
    uint32_t lba;    // Read
    uint32_t frames;
};

// The largest reply execute() builds; `buffer` must hold at least this. READ
// TOC's for 99 tracks (the full TOC's, format 2, is cut after 70).
constexpr size_t MAX_REPLY = 4 + 100 * 8;

// Runs one packet against `disc`. Data goes into `buffer` (`size` bytes,
// at least MAX_REPLY), cut to the packet's allocation length. Updates
// `state`: the sense data, and any unit attention or media event reported.
Reply execute(const uint8_t packet[PACKET_BYTES], const Disc& disc, State& state, uint8_t* buffer, size_t size);

// The most execute() asks for with Take.
constexpr size_t MAX_PARAMETERS = 256;

// Finishes a packet execute() answered with Take, once its `bytes` bytes are
// in `data`: Good, Error or Ask (core 0 gets them).
Reply parameters(const uint8_t packet[PACKET_BYTES], const uint8_t* data, size_t bytes, State& state);

// The frames a read covers, from its packet (READ(10), READ(12)): for the trace.
uint32_t readLength(const uint8_t packet[PACKET_BYTES]);

// A short name for the trace ("?" if not handled).
const char* name(uint8_t opcode);

// Frame `lba` as minutes, seconds and frames (MSF), counting the 2 s pregap
// as READ TOC does: frame 0 is 00:02:00.
void toMsf(uint32_t lba, uint8_t& m, uint8_t& s, uint8_t& f);

}  // namespace mmc
