// The drive behind SynthWifi's requests (wifi_link.h): the CD-ROM's disc
// (disc_change), the settings the control program may change too
// (host_settings), and the discs on the card with their covers and infos.
// Core 0 only; link.cpp moves the bytes. Its memory (6 KB, and 1.4 KB for
// every 16 discs) comes from the heap at SynthWifi's first request.
#pragma once

#include <cstdint>

namespace bay_wifi {

void take(char c, uint32_t now_ms);  // a byte that came in on the link
void service(uint32_t now_ms);       // once a millisecond
// What's to be sent on the link: `n` bytes, and that some of them were.
const char* pending(uint32_t& n);
void sent(uint32_t n);
// SynthWifi is on the link: $HDA and $HDE stay off it.
bool talking(uint32_t now_ms);
// For `s`: " wifi=<requests>/<changes announced>"
void printStats();

}  // namespace bay_wifi
