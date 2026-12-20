#include "game/mem.h"

#include "core/core.h"

#include <cstdio>
#include <stdexcept>

namespace mem {

bool Read(uintptr_t at, void* out, size_t n) {
    return at >= 0x10000 && core::Pv().memory.read(at, static_cast<uint8_t*>(out), n);
}

bool Write(uintptr_t at, const void* in, size_t n) {
    return at >= 0x10000 && core::Pv().memory.write(at, static_cast<const uint8_t*>(in), n);
}

std::vector<int> ParsePattern(const std::string& text) {
    std::vector<int> out;
    for (size_t i = 0; i < text.size();) {
        if (text[i] == ' ') {
            ++i;
            continue;
        }
        if (text[i] == '?') {
            out.push_back(-1);
            i += i + 1 < text.size() && text[i + 1] == '?' ? 2 : 1;
            continue;
        }
        if (i + 1 >= text.size() || !isxdigit(uint8_t(text[i])) || !isxdigit(uint8_t(text[i + 1])))
            throw std::invalid_argument("bad byte pattern: " + text);
        out.push_back(std::stoi(text.substr(i, 2), nullptr, 16));
        i += 2;
    }
    return out;
}

bool Match(uintptr_t at, const char* pattern) {
    const std::vector<int> p = ParsePattern(pattern);
    std::vector<uint8_t> live(p.size());
    if (!Read(at, live.data(), live.size()))
        return false;
    for (size_t i = 0; i < p.size(); ++i)
        if (p[i] >= 0 && live[i] != p[i])
            return false;
    return true;
}

size_t FindAll(const std::string& pattern, std::vector<uintptr_t>& out, size_t cap) {
    const pengvin::Host& pv = core::Pv();
    out.assign(cap, 0);
    const size_t n = pv.nativesExt.findAll(pv.nativesExt.ctx, core::TitleBase(), core::TitleSize(), {pattern.data(), pattern.size()},
                                           out.data(), cap);
    out.resize(std::min(n, cap));
    return n;
}

uintptr_t RelTarget(uintptr_t dispAt, uintptr_t next) {
    int32_t rel = 0;
    return Read(dispAt, &rel, 4) ? next + intptr_t(rel) : 0;
}

bool InTitle(uintptr_t a) { return a >= core::TitleBase() && a < core::TitleBase() + core::TitleSize(); }

std::string Hex(uint64_t v) {
    char b[24];
    std::snprintf(b, sizeof b, "0x%llx", (unsigned long long)v);
    return b;
}

std::string Describe(uintptr_t a) { return InTitle(a) ? "title+" + Hex(a - core::TitleBase()) : Hex(a); }

std::string HexBytes(const uint8_t* p, size_t n) {
    std::string s;
    char b[4];
    for (size_t i = 0; i < n; ++i) {
        std::snprintf(b, sizeof b, i ? " %02X" : "%02X", p[i]);
        s += b;
    }
    return s;
}

}  // namespace mem
