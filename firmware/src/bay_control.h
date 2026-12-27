// The control program's requests (docs/windows-control.md), on core 0: the
// CD-ROM's own packet command (mmc::OP_BAY) comes here from core 1 as a fetch
// for atapi::CONTROL_UNIT. Answered from RAM at once, whatever they start.
#pragma once

#include <cstdint>

namespace bay_control {

// `buffer` (512 bytes) holds the packet, and its data from byte 16; the answer
// goes over them. False: refused.
bool request(uint8_t* buffer);
// From loop(), once a millisecond: a step of reading the card's folder.
void service();

}  // namespace bay_control
