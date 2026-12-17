#pragma once
// The cover picture of a music file: the one inside it (FLAC, MP3), else cover / folder / front .jpg or .png beside it.
#include <cstdint>
#include <filesystem>
#include <vector>

namespace radio {

constexpr int kCoverSize = 256;
// kCoverSize squared RGBA with rounded corners; empty if there is none.
std::vector<uint8_t> LoadCover(const std::filesystem::path& song);

}  // namespace radio
