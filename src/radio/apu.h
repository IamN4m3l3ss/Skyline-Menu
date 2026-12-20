#pragma once
// The game's decoded audio (PengVIn's APU taps: every Opus packet the emulated audio processor decodes, per stream id,
// editable before the game mixes it). Research first: which stream carries the car radio.
#include <cstdint>
#include <string>

namespace apu {

void Start();
void Stop();  // unregisters and waits until no call is inside our tap
// Streams decoded in the last `seconds`: id, channels, frames a second, level (dB). JSON text.
std::string Streams(double seconds);
void Mute(int64_t stream);  // -1 = none: that stream's samples are zeroed (to find out what it is)

}  // namespace apu
