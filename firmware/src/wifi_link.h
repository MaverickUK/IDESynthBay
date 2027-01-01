// SynthWifi on the Synth Link (docs/synthwifi.md): the wires that carry
// $HDA and $HDE to an IDE Synth (activity_link.h) go to a SynthWifi instead,
// whose web pages change the CD-ROM's disc and a few settings. Pure C++,
// host-tested (test_wifi_link.cpp); link.cpp feeds it the UART and
// bay_wifi.cpp is the drive behind it.
//
// SynthWifi sends one request a line, `$SBQ,1,STATUS*CS`, and waits for the
// reply before the next. $SBQ asks, $SBC changes:
//   SBQ,1,STATUS          one $SBV,1,<key>,<value> per value
//   SBQ,1,FILES[,<from>]  $SBF,1,<index>,<count>,<name>,<KB>,C,<beside>,
//                         <cover tag>,<info tag> per disc from <from>, as many
//                         as fit. Beside: C if the card has its cover
//                         (GAME.PNG for GAME.CUE), M its info (GAME.TXT), CM
//                         or -. A tag is the file's size and date in hex,
//                         <size>.<stamp>, or -
//   SBQ,1,SETTINGS        $SBS,1,<key>,<next>,<now> per setting SET changes
//   SBQ,1,INFO,<name>     $SBI,1,<key>,<value> per key=value line of the
//                         disc's .TXT, values %-escaped, a long one in
//                         several sentences; then $SBK,1,INFO,OK,
//   SBQ,1,COVER,<name>,<offset>  $SBB,1,<offset>,<size>,<base64> per 96 bytes
//                         of its .PNG, as many as fit; then $SBK,1,COVER,OK,
//   SBC,1,DISC,<name>     a disc on the card, `tools`, or `none`
//   SBC,1,SET,<key>,<value>  into HDDSYNTH.INI, and used at once
// A change answers $SBK,1,<what>,OK, or $SBK,1,<what>,ERR,<reason>. All but
// the names are the FDD Synth Duo's own ($FDQ...), so SynthWifi's code for
// the two is one.
//
// Unasked, once SynthWifi has spoken: $SBE,1,<key>,<value> for each of
// STATUS's values that changes, and $SBE,1,settings,changed. (bay_wifi.cpp
// sends $SBE,1,started,<firmware> once as the board starts, so a page left
// open asks again.)
//
// Nothing here waits: a request that needs the card listed, or a setting
// saved, is held (`service`) and answered when that's done.
#pragma once

#include <cstddef>
#include <cstdint>

#include "disc_library.h"

namespace wifi_link {

struct Status {
    const char* firmware = "";
    const char* disk = "";      // what the hard disk serves
    int cd_unit = -1;           // the CD-ROM is device 0 or 1; -1: there's none
    const char* disc = "";      // in it, or on its way in; "" for none
    bool changing = false;
    const char* disc_note = "";  // why the last disc couldn't be used
    bool card = false;
    const char* audio = "";     // CD audio: playing, paused, stopped; "" if this board plays none
    unsigned track = 0, tracks = 0;
    unsigned volume = 0;        // 0-100
};

struct Setting {
    const char* key;
    char value[72];
};

// The drive. What can fail returns nullptr when done (or started), or why not.
class Bay {
public:
    virtual void status(Status& out) const = 0;
    virtual size_t settingCount() const = 0;
    virtual void setting(size_t i, Setting& out) const = 0;
    // Whether the PC is using a drive: a cover or info waits.
    virtual bool busy() const = 0;
    // A step of listing the card into library(), once a millisecond: true
    // when it's done. relist() starts it again.
    virtual void relist() = 0;
    virtual bool listStep() = 0;
    virtual const DiscLibrary& library() const = 0;
    virtual const char* readBeside(uint16_t disc, DiscLibrary::Kind kind, uint32_t offset, uint8_t* out, uint32_t cap,
                                   uint32_t& got) = 0;
    virtual const char* changeDisc(const char* name) = 0;
    // Starts saving it; saved() then says how that went: -1 not finished, 0 failed, 1 saved.
    virtual const char* set(const char* key, const char* value) = 0;
    virtual int saved() const = 0;

protected:
    ~Bay() = default;
};

class Link {
public:
    static constexpr uint32_t REQUEST_MAX = 160;  // (not LINE_MAX: a macro in macOS's <limits.h>)
    static constexpr uint32_t REPLY_MAX = 2048;
    static constexpr uint32_t WATCH_MS = 250;
    static constexpr uint32_t HOLD_MS = 900;      // SynthWifi waits 1,200 ms for a reply to start
    static constexpr uint32_t RELIST_MS = 10000;  // the card is listed again when asked this long after
    static constexpr uint32_t QUIET_MS = 60000;
    static constexpr size_t KEYS_MAX = 16;

    explicit Link(Bay& bay) : bay_(bay) {}

    void take(char c, uint32_t now_ms);  // a byte from the UART
    void service(uint32_t now_ms);       // once a millisecond: a held request, and what changed

    const char* pending(uint32_t& n) const {
        n = len_ - at_;
        return out_ + at_;
    }
    void sent(uint32_t n);
    bool sending() const { return at_ < len_; }
    // SynthWifi is there: heard within QUIET_MS. $HDA and $HDE stay off the wire.
    bool talking(uint32_t now_ms) const { return requests_ && now_ms - heard_ms_ < QUIET_MS; }

    uint32_t requests() const { return requests_; }
    uint32_t events() const { return events_; }

private:
    struct Request;

    // Answers request_, or returns false: not yet (the card is being listed, a setting saved).
    bool answer(uint32_t now_ms);
    void status();
    void files(uint32_t from);
    void settings();
    void info(const Request& q);
    void cover(const Request& q);
    bool beside(const Request& q, const char* what, DiscLibrary::Kind kind, uint16_t& disc);
    void ack(const char* what, const char* reason);
    bool add(const char* body);
    bool addf(const char* fmt, ...) __attribute__((format(printf, 2, 3)));
    void value(const char* key, const char* v);
    void watch();

    Bay& bay_;
    char line_[REQUEST_MAX + 1] = {};
    uint32_t line_len_ = 0;
    bool too_long_ = false;
    char out_[REPLY_MAX];
    uint32_t len_ = 0, at_ = 0, room_ = REPLY_MAX;
    uint8_t bytes_[1536];  // a piece of a cover, or an info's text
    char request_[REQUEST_MAX + 1] = {};  // the one being answered
    uint32_t request_len_ = 0;         // 0: none
    uint32_t request_ms_ = 0;          // when it came
    bool saving_ = false;              // it's a SET, and the file is being written
    bool listed_ = false, listing_ = false;
    uint32_t listed_ms_ = 0;
    uint32_t requests_ = 0, events_ = 0, heard_ms_ = 0;
    // What watch() last saw, by its hash: STATUS's values in their order, then the settings.
    bool watching_ = false;   // seen_ holds something
    bool comparing_ = false;  // value() announces changes, instead of replying
    uint32_t watched_ms_ = 0;
    uint32_t seen_[KEYS_MAX] = {}, seen_settings_ = 0;
    size_t key_ = 0;
};

}  // namespace wifi_link
