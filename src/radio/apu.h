#pragma once
// The game's decoded audio (PengVIn's APU taps: every Opus packet the emulated audio processor decodes, per stream id,
// editable before the game mixes it). Research first: which stream carries the car radio.
#include <cstdint>
#include <string>
#include <vector>

namespace apu {

void Start();
void Stop();  // unregisters and waits until no call is inside our tap
// Streams decoded in the last `seconds`: id, channels, frames a second, level (dB). JSON text.
std::string Streams(double seconds);
void Mute(int64_t stream);
bool Ready();  // the tap is in
// Script thread, every frame: the streams of the station with sound id `ours` (station +0x8; 0 = none) get our music
// (radio::ReadForGame); those of `stations` the EQ when it is on for all stations. Returns how many streams are ours.
size_t Scan(uint16_t ours, const std::vector<uint16_t>& stations);
void SetEq(float bassDb, float midDb, float trebleDb, bool allStations);  // all 0 = off
uint64_t Written();
uint64_t Repeats();  // frames of packets the game decoded again (given the same music again)  // frames of ours given to the game so far  // -1 = none: that stream's samples are zeroed (to find out what it is)

}  // namespace apu
