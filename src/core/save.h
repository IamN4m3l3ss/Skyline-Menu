#pragma once
// Small files of ours (settings): written beside the file first, so a failed write leaves the old one.
#include <filesystem>
#include <fstream>
#include <string>

namespace core {

inline bool SaveText(const std::filesystem::path& file, const std::string& text) {
    std::error_code ec;
    std::filesystem::create_directories(file.parent_path(), ec);
    const std::filesystem::path tmp = file.string() + ".tmp";
    std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
    out << text;
    out.close();  // the last of it is only written here
    if (!out)
        return false;
    std::filesystem::rename(tmp, file, ec);
    return !ec;
}

}  // namespace core
