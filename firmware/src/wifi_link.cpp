#include "wifi_link.h"

#include <cstdarg>
#include <cstdio>
#include <cstring>

#include "sentence.h"

namespace wifi_link {

namespace {

constexpr uint32_t INFO_CHUNK = 100;   // escaped characters of a value in one sentence
constexpr uint32_t COVER_LINE = 96;    // bytes of cover a sentence: 128 in base64
constexpr uint32_t COVER_PIECE = 1152; // and a reply: 12 sentences
constexpr uint32_t ACK_ROOM = 40;      // kept for the $SBK at the end
constexpr size_t BODY_MAX = 176;       // the longest sentence: $SBF with a 64-character name, or a $SBB

// `in` without what a sentence can't hold: `,`, `*`, `$` and controls become `_`.
struct Clean {
    explicit Clean(const char* in) {
        size_t i = 0;
        for (; in[i] && i + 1 < sizeof text; ++i) {
            const char c = in[i];
            text[i] = c == ',' || c == '*' || c == '$' || c < 0x20 || c > 0x7E ? '_' : c;
        }
        text[i] = '\0';
    }
    char text[72];
};

struct Tag {
    explicit Tag(const DiscLibrary::Beside& b) {
        if (b.size) std::snprintf(text, sizeof text, "%lx.%lx", (unsigned long)b.size, (unsigned long)b.stamp);
        else std::strcpy(text, "-");
    }
    char text[20];
};

uint32_t hash(uint32_t h, const char* s) {  // FNV-1a
    for (; *s; ++s) h = (h ^ uint8_t(*s)) * 16777619u;
    return (h ^ 0xFF) * 16777619u;
}
constexpr uint32_t HASH_START = 2166136261u;

// A byte as it goes in an INFO value: itself, or %XX for the sentence's own
// characters, `%`, controls and anything past ASCII.
size_t escapeByte(uint8_t c, char* out) {
    if (c < 0x20 || c >= 0x7F || c == ',' || c == '*' || c == '$' || c == '%') {
        std::snprintf(out, 4, "%%%02X", c);
        return 3;
    }
    out[0] = char(c);
    return 1;
}

void base64(const uint8_t* in, uint32_t n, char* out) {
    static const char ABC[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    for (uint32_t i = 0; i < n; i += 3) {
        const uint32_t v = uint32_t(in[i]) << 16 | (i + 1 < n ? uint32_t(in[i + 1]) << 8 : 0) | (i + 2 < n ? in[i + 2] : 0);
        *out++ = ABC[v >> 18 & 63];
        *out++ = ABC[v >> 12 & 63];
        *out++ = i + 1 < n ? ABC[v >> 6 & 63] : '=';
        *out++ = i + 2 < n ? ABC[v & 63] : '=';
    }
    *out = '\0';
}

}  // namespace

// A request's fields.
struct Link::Request {
    Field f[8];
    size_t count = 0;

    bool is(size_t i, const char* s) const { return i < count && f[i].is(s); }
    // Field `i` as a string, up to 71 characters; "" if there isn't one.
    struct Text {
        char s[72];
    };
    Text text(size_t i) const {
        Text t{};
        if (i < count && i < 8) std::memcpy(t.s, f[i].p, f[i].n < sizeof t.s - 1 ? f[i].n : sizeof t.s - 1);
        return t;
    }
    uint32_t number(size_t i) const {
        uint32_t v = 0;
        return i < count && i < 8 && f[i].toUint(v) ? v : 0;
    }
};

// ---- The line -----------------------------------------------------------------

void Link::take(char c, uint32_t now_ms) {
    if (c == '\r') return;
    if (c == '$') {  // a sentence starts here, whatever came before (another baud rate's noise)
        line_len_ = 0;
        too_long_ = false;
    }
    if (c != '\n') {
        if (line_len_ < REQUEST_MAX) line_[line_len_++] = c;
        else too_long_ = true;
        return;
    }
    const uint32_t n = too_long_ ? 0 : line_len_;
    line_len_ = 0;
    too_long_ = false;
    const char* body;
    size_t body_len;
    // Only $SBQ and $SBC: the IDE Synth's $HDM comes on the same wire
    if (!n || !sentenceBody(line_, n, body, body_len) || body_len < 4 ||
        (std::memcmp(body, "SBQ,", 4) != 0 && std::memcmp(body, "SBC,", 4) != 0))
        return;
    std::memcpy(request_, body, body_len);
    request_len_ = uint32_t(body_len);
    request_ms_ = heard_ms_ = now_ms;
    saving_ = false;
    ++requests_;
}

void Link::sent(uint32_t n) {
    at_ += n;
    if (at_ >= len_) at_ = len_ = 0;
}

void Link::service(uint32_t now_ms) {
    if (listing_ && bay_.listStep()) {
        listing_ = false;
        listed_ = true;
        listed_ms_ = now_ms;
    }
    if (sending()) return;
    len_ = at_ = 0;
    room_ = REPLY_MAX;
    if (request_len_) {
        if (answer(now_ms)) request_len_ = 0;
        return;
    }
    if (requests_ && now_ms - watched_ms_ >= WATCH_MS) {
        watched_ms_ = now_ms;
        watch();
    }
}

// ---- Replies ------------------------------------------------------------------

bool Link::add(const char* body) {
    const size_t n = formatSentence(out_ + len_, room_ - len_, body);
    len_ += uint32_t(n);
    return n != 0;
}

bool Link::addf(const char* fmt, ...) {
    char body[BODY_MAX];
    va_list args;
    va_start(args, fmt);
    const int n = std::vsnprintf(body, sizeof body, fmt, args);
    va_end(args);
    return n > 0 && size_t(n) < sizeof body && add(body);
}

void Link::ack(const char* what, const char* reason) {
    room_ = REPLY_MAX;
    if (reason) addf("SBK,1,%s,ERR,%s", what, reason);
    else addf("SBK,1,%s,OK,", what);
}

bool Link::answer(uint32_t now_ms) {
    Request q;
    q.count = splitFields(request_, request_len_, q.f, 8);
    if (q.count < 3 || !q.is(1, "1")) return ack("REQUEST", "invalid"), true;
    const Request::Text what_text = q.text(2);
    const Clean what(what_text.s);

    if (saving_) {  // a SET, begun
        const int saved = bay_.saved();
        if (saved < 0 && now_ms - request_ms_ < HOLD_MS) return false;
        saving_ = false;
        ack("SET", saved > 0 ? nullptr : saved < 0 ? "busy" : "notsaved");
        return true;
    }

    const bool ask = q.is(0, "SBQ");
    if (ask && q.is(2, "STATUS")) return status(), true;
    if (ask && q.is(2, "SETTINGS")) return settings(), true;

    const bool files_asked = ask && q.is(2, "FILES"), info_asked = ask && q.is(2, "INFO"),
               cover_asked = ask && q.is(2, "COVER"), disc = !ask && q.is(2, "DISC"), set = !ask && q.is(2, "SET");
    if (!files_asked && !info_asked && !cover_asked && !disc && !set) return ack(what.text, "unknown"), true;

    // The rest need the card's discs. Listed at the first of them, and again
    // when the whole list is asked for later: the card may have been changed.
    const bool old = files_asked && !q.number(3) && now_ms - listed_ms_ >= RELIST_MS;
    if (!listing_ && (!listed_ || old)) {
        listing_ = true;
        listed_ = false;
        bay_.relist();
    }
    if (listing_) {
        if (now_ms - request_ms_ < HOLD_MS) return false;
        return ack(what.text, "busy"), true;  // a card of very many files: SynthWifi asks again
    }

    if (files_asked) {
        files(q.number(3));
    } else if (info_asked) {
        info(q);
    } else if (cover_asked) {
        cover(q);
    } else if (disc) {
        const Request::Text name = q.text(3);
        const DiscLibrary& list = bay_.library();
        const uint16_t i = list.find(name.s);
        if (std::strcmp(name.s, "none") == 0 || std::strcmp(name.s, "tools") == 0) ack("DISC", bay_.changeDisc(name.s));
        else ack("DISC", i < list.count() ? bay_.changeDisc(list.name(i)) : "notfound");
    } else {
        const Request::Text key = q.text(3), v = q.text(4);
        const DiscLibrary& list = bay_.library();
        const char* value = v.s;
        if (std::strcmp(key.s, "cdrom") == 0 && std::strcmp(value, "tools") != 0) {
            // A disc that's there: the drive would start empty without it
            const uint16_t i = list.find(value);
            if (i == list.count()) return ack("SET", "notfound"), true;
            value = list.name(i);
        }
        if (!value[0]) return ack("SET", "value"), true;
        if (const char* why = bay_.set(key.s, value)) return ack("SET", why), true;
        saving_ = true;
        return false;
    }
    return true;
}

// One of STATUS's values: into the reply, or, while comparing, announced if
// it isn't what it was.
void Link::value(const char* key, const char* v) {
    const Clean clean(v[0] ? v : "-");
    if (!comparing_) {
        addf("SBV,1,%s,%s", key, clean.text);
        return;
    }
    if (key_ == KEYS_MAX) return;
    const uint32_t h = hash(HASH_START, clean.text);
    if (watching_ && h != seen_[key_] && addf("SBE,1,%s,%s", key, clean.text)) ++events_;
    seen_[key_++] = h;
}

void Link::status() {
    Status s;
    bay_.status(s);
    char n[12];
    value("firmware", s.firmware);
    value("link", "synthwifi");  // so the pages offer no IDE Synth: SynthWifi has its place
    value("device0", s.disk);
    value("cdrom", s.cd_unit < 0 ? "none" : s.cd_unit ? "device1" : "device0");
    value("disc", s.disc);
    value("disc_state", s.changing ? "changing" : s.disc_note[0] ? "failed" : "ready");
    value("disc_note", s.disc_note);
    value("card", s.card ? "ok" : "none");
    value("audio", s.audio);
    std::snprintf(n, sizeof n, "%u", s.track);
    value("track", s.track ? n : "");
    std::snprintf(n, sizeof n, "%u", s.tracks);
    value("tracks", s.tracks ? n : "");
    std::snprintf(n, sizeof n, "%u", s.volume);
    value("volume", n);
}

void Link::watch() {
    comparing_ = true;
    key_ = 0;
    status();
    comparing_ = false;
    uint32_t h = HASH_START;
    for (size_t i = 0; i < bay_.settingCount(); ++i) {
        Setting s;
        bay_.setting(i, s);
        h = hash(h, s.value);
    }
    if (watching_ && h != seen_settings_ && add("SBE,1,settings,changed")) ++events_;
    seen_settings_ = h;
    watching_ = true;
}

void Link::settings() {
    for (size_t i = 0; i < bay_.settingCount(); ++i) {
        Setting s;
        bay_.setting(i, s);
        const Clean v(s.value[0] ? s.value : "-");
        // Each is used as soon as it's saved, so next and now are one.
        addf("SBS,1,%s,%s,%s", s.key, v.text, v.text);
    }
}

void Link::files(uint32_t from) {
    const DiscLibrary& list = bay_.library();
    const unsigned count = list.count();
    if (from >= count) {
        addf("SBF,1,%u,%u,-,0,-", count, count);  // none from there
        return;
    }
    for (uint16_t i = uint16_t(from); i < count; ++i) {
        const DiscLibrary::Beside &cover = list.beside(i, DiscLibrary::Kind::Cover),
                                  &text = list.beside(i, DiscLibrary::Kind::Info);
        const char* has = cover.size ? text.size ? "CM" : "C" : text.size ? "M" : "-";
        if (!addf("SBF,1,%u,%u,%s,%lu,C,%s,%s,%s", unsigned(i), count, Clean(list.name(i)).text,
                  (unsigned long)list.kb(i), has, Tag(cover).text, Tag(text).text))
            break;
    }
}

bool Link::beside(const Request& q, const char* what, DiscLibrary::Kind kind, uint16_t& disc) {
    const DiscLibrary& list = bay_.library();
    disc = list.find(q.text(3).s);
    const char* why = disc == list.count()                ? "notfound"
                      : !list.beside(disc, kind).size ? "none"
                      : bay_.busy()                       ? "busy"
                                                          : nullptr;
    if (why) ack(what, why);
    return !why;
}

void Link::info(const Request& q) {
    uint16_t disc;
    if (!beside(q, "INFO", DiscLibrary::Kind::Info, disc)) return;
    uint32_t got = 0;
    if (const char* why = bay_.readBeside(disc, DiscLibrary::Kind::Info, 0, bytes_, sizeof bytes_, got))
        return ack("INFO", why);
    const char* text = reinterpret_cast<const char*>(bytes_);
    room_ = REPLY_MAX - ACK_ROOM;
    bool full = false;
    for (uint32_t at = 0; at < got && !full;) {
        // One line: key=value, both trimmed; `#` or `;` starts a comment line.
        uint32_t a = at, b = at;
        while (b < got && text[b] != '\n') ++b;
        at = b + 1;
        while (a < b && (text[a] == ' ' || text[a] == '\t')) ++a;
        while (b > a && (text[b - 1] == '\r' || text[b - 1] == ' ' || text[b - 1] == '\t')) --b;
        if (a == b || text[a] == '#' || text[a] == ';') continue;
        const void* eq = std::memchr(text + a, '=', b - a);
        if (!eq) continue;
        uint32_t k_end = uint32_t(static_cast<const char*>(eq) - text), v = k_end + 1;
        while (k_end > a && (text[k_end - 1] == ' ' || text[k_end - 1] == '\t')) --k_end;
        while (v < b && (text[v] == ' ' || text[v] == '\t')) ++v;
        char key[25] = "";
        bool ok = k_end > a && k_end - a < sizeof key;
        for (uint32_t c = a; ok && c < k_end; ++c) {
            const char ch = text[c] >= 'A' && text[c] <= 'Z' ? char(text[c] + 32) : text[c];
            ok = (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_' || ch == '-';
            key[c - a] = ch;
        }
        if (!ok) continue;
        // The value, escaped, in sentences of INFO_CHUNK characters or fewer.
        char chunk[INFO_CHUNK + 4];
        size_t n = 0;
        bool any = false;
        for (uint32_t c = v; c < b && !full; ++c) {
            char unit[4];
            const size_t u = escapeByte(uint8_t(text[c]), unit);
            if (n + u > INFO_CHUNK) {
                chunk[n] = '\0';
                full = !addf("SBI,1,%s,%s", key, chunk);
                any = true;
                n = 0;
            }
            std::memcpy(chunk + n, unit, u);
            n += u;
        }
        chunk[n] = '\0';
        if (!full && (n || !any)) full = !addf("SBI,1,%s,%s", key, chunk);
    }
    ack("INFO", nullptr);
}

void Link::cover(const Request& q) {
    uint16_t disc;
    if (!beside(q, "COVER", DiscLibrary::Kind::Cover, disc)) return;
    const uint32_t size = bay_.library().beside(disc, DiscLibrary::Kind::Cover).size, offset = q.number(4);
    if (offset >= size) {
        addf("SBB,1,%lu,%lu,", (unsigned long)size, (unsigned long)size);
        return ack("COVER", nullptr);
    }
    uint32_t want = size - offset, got = 0;
    if (want > COVER_PIECE) want = COVER_PIECE;
    if (const char* why = bay_.readBeside(disc, DiscLibrary::Kind::Cover, offset, bytes_, want, got))
        return ack("COVER", why);
    room_ = REPLY_MAX - ACK_ROOM;
    for (uint32_t at = 0; at < got; at += COVER_LINE) {
        char text[COVER_LINE / 3 * 4 + 1];
        base64(bytes_ + at, got - at < COVER_LINE ? got - at : COVER_LINE, text);
        if (!addf("SBB,1,%lu,%lu,%s", (unsigned long)(offset + at), (unsigned long)size, text)) break;
    }
    ack("COVER", nullptr);
}

}  // namespace wifi_link
