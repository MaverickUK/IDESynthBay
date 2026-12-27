// CD audio out on PCB rev 0.4 (docs/rev04-plan.md 5): PWM on GPIO 44 (left)
// and 45 (right), through the board's filters to the 4-pin header (L, G, G, R)
// and the sound card's CD input. For now only the test tone (console `a`).
// Core 0 only; a DMA channel feeds the PWM, so nothing here is timed.
#pragma once

namespace audio_out {

// Console `a`: the test tone on or off. Left alone (381 Hz), right alone
// (763 Hz, an octave higher), then both, 2 s each, round and round, off by
// itself after 5 minutes. Nothing on other boards than rev 0.4.
void toggleTone();
// From loop(): the tone's next step when it's due.
void service();

}  // namespace audio_out
