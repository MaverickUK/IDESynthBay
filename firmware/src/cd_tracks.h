// A CD's tracks, as the drive reports them (mmc) and plays them (cd_audio).
// Addresses are the disc's frames as LBAs: 0 is 00:02:00. Pure C++.
#pragma once

#include <cstdint>

constexpr uint32_t CD_AUDIO_FRAME_BYTES = 2352;  // 588 stereo samples, 1/75 s
constexpr unsigned CD_MAX_TRACKS = 99;

struct CdTrack {
    uint32_t start = 0;   // INDEX 01: what the table of contents gives
    uint32_t pregap = 0;  // where the track before it ends (INDEX 00); `start` if there's no gap
    uint32_t stored = 0;  // the first frame in the image file: after `pregap`, with a gap the file leaves out (PREGAP)
    uint64_t offset = 0;  // frame `stored`'s byte in the image file
    uint16_t stride = 0;  // bytes per frame there
    bool audio = false;
};

// Track n is track[n - 1]. Core 0 fills one in while no disc is in the drive;
// both cores then only read it until that disc has been taken out again.
struct CdTracks {
    uint32_t lead_out = 0;  // the frame after the last track
    uint8_t count = 0;
    const CdTrack* track = nullptr;

    // The track `lba` is in, its pregap included (count > 0).
    __attribute__((always_inline)) uint8_t at(uint32_t lba) const {
        uint8_t i = 0;
        while (i + 1 < count && lba >= track[i + 1].pregap) ++i;
        return i;
    }
};
