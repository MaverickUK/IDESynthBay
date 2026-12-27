// CD audio out on PCB rev 0.4 (docs/rev04-plan.md 5): PWM on GPIO 44 (left)
// and 45 (right), through the board's filters to the 4-pin header (L, G, G, R)
// and the sound card's CD input. It plays the CD-ROM's audio tracks
// (cd_audio.h), or the test tone (console `a`).
// Core 0 only, but for link(). A DMA channel feeds the PWM from a small ring,
// and an interrupt on core 0 refills that from a deep one, which service()
// keeps filled from the card.
#pragma once

#include "cd_audio.h"

namespace audio_out {

// What the CD-ROM drive plays through, or nullptr on a board without the
// header (then it's a drive without audio, and discs show their data alone).
cd_audio::Link* link();
// The disc put in, with its BIN open (sd_card::openAudio), or nullptr for none:
// anything playing ends at once.
void setDisc(const CdTracks* tracks);

// Console `a`: the test tone on or off. Left alone (381 Hz), right alone
// (763 Hz, an octave higher), then both, 2 s each, round and round, off by
// itself after 5 minutes. Not while a disc's audio is playing, nor on other
// boards than rev 0.4.
void toggleTone();
// Console `n` and `N`: the disc's next audio track (the first after the last),
// and stop, to try the output with no host running. They stand in for core 1,
// which owns the link's asking side: not while the host plays audio.
void playNext();
void stopPlaying();
// For the control program: whether this board plays CDs, READ SUB-CHANNEL's
// audio status, the track (0: none), the disc's tracks and the master volume.
struct Playing {
    bool available;
    uint8_t status, track, tracks, master;
};
Playing playing();
// From loop(), once a millisecond: at most one chunk read from the card.
void service();
// For `s`: " audio=..."
void printStats();

}  // namespace audio_out
