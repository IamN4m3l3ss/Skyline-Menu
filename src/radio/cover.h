#pragma once
// The cover picture of a music file: the one inside it (FLAC, MP3), else cover / folder / front .jpg or .png beside it.
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace radio {

constexpr int kCoverSize = 256;
// kCoverSize squared RGBA with rounded corners; empty if there is none.
std::vector<uint8_t> LoadCover(const std::filesystem::path& song);
// Title and artist: the file's tags (MP3 ID3v2 TIT2 / TPE1, FLAC TITLE / ARTIST), else its name ("NN. Artist - Title").
struct Tags {
    std::string title, artist;
};
Tags LoadTags(const std::filesystem::path& song);
// A PNG / JPG (up to 4096 x 4096) as RGBA, scaled down to what PengVIn can show (pengvin::kMaxCanvas).
bool DecodeImage(const std::filesystem::path& file, std::vector<uint8_t>& rgba, int& w, int& h);

}  // namespace radio
