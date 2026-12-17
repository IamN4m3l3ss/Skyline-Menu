// The part of game/probe.h the menu needs, without the research tools.
#include "game/probe.h"

#include "core/core.h"

#include <windows.h>

#include <stdexcept>

namespace probe {

void Init() {}
void Shutdown() {}

std::string Hex(uint64_t v) {
    char b[32];
    snprintf(b, sizeof b, "0x%llX", (unsigned long long)v);
    return b;
}

std::string HexBytes(const uint8_t* p, size_t n) {
    std::string s;
    char b[4];
    for (size_t i = 0; i < n; i++)
        snprintf(b, sizeof b, i ? " %02X" : "%02X", p[i]), s += b;
    return s;
}

bool Read(uintptr_t at, void* out, size_t len) {
    return len == 0 || ReadProcessMemory(nullptr, reinterpret_cast<LPCVOID>(at), out, len, nullptr);
}

bool Title(Module& out) {
    const SkyHostApi* h = core::Host();
    out = {"title", "", h->titleBase, h->titleSize, true};
    return h->titleBase != 0;
}

std::string Describe(uintptr_t at) {
    const SkyHostApi* h = core::Host();
    return at - h->titleBase < h->titleSize ? "title+" + Hex(at - h->titleBase) : Hex(at);
}

std::vector<int> ParsePattern(const std::string& text) {
    std::vector<int> p;
    for (size_t i = 0; i < text.size();) {
        if (isspace((unsigned char)text[i])) {
            i++;
        } else if (text[i] == '?') {
            p.push_back(-1);
            i += i + 1 < text.size() && text[i + 1] == '?' ? 2 : 1;
        } else if (i + 1 < text.size() && isxdigit((unsigned char)text[i]) && isxdigit((unsigned char)text[i + 1])) {
            p.push_back(int(strtoul(text.substr(i, 2).c_str(), nullptr, 16)));
            i += 2;
        } else {
            throw std::runtime_error("bad pattern near '" + text.substr(i, 4) + "'");
        }
    }
    return p;
}

// Asked before hooking: does code branch into the first bytes of a function? Found out with the Windows build for every
// hook; the addresses and their bytes belong to exactly that version of the game (addresses.cpp).
json XrefsTo(uintptr_t, uint32_t, size_t) { return {{"count", 0}}; }

void TitleIdentity(uint32_t& timestamp, uint32_t& imageSize) {
    timestamp = imageSize = 0;
    const uintptr_t base = core::Host()->titleBase;
    uint32_t pe = 0;
    if (base && Read(base + 0x3C, &pe, 4) && pe < 0x1000) {
        Read(base + pe + 8, &timestamp, 4);
        Read(base + pe + 0x50, &imageSize, 4);
    }
}

}  // namespace probe
