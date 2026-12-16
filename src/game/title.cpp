#include "game/title.h"

#include "game/probe.h"

#include <cstdint>
#include <string>
#include <vector>

namespace features {

bool Match(uintptr_t at, const char* pattern) {
    std::vector<int> p = probe::ParsePattern(pattern);
    std::vector<uint8_t> b(p.size());
    if (p.empty() || !probe::Read(at, b.data(), b.size()))
        return false;
    for (size_t i = 0; i < p.size(); ++i)
        if (p[i] >= 0 && b[i] != uint8_t(p[i]))
            return false;
    return true;
}

uintptr_t RelTarget(uintptr_t dispAt, uintptr_t next) {
    int32_t d = 0;
    return probe::Read(dispAt, &d, 4) ? uintptr_t(intptr_t(next) + d) : 0;
}

}  // namespace features
