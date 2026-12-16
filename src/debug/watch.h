#pragma once
// Research tool: which code writes to an address (hardware write breakpoints, DR0-DR3, on every thread of the
// process). Nothing in the title's code is changed. Off unless an MCP call starts it, and it ends by itself.
#include <cstddef>
#include <cstdint>
#include <vector>

namespace watch {

struct Hit {
    uint64_t rip;        // the instruction after the write
    uint32_t thread;
    int slot;            // which address (its value differs from the last one seen), -1 unknown
    uint64_t before, after;
    uint64_t regs[16];   // rax rcx rdx rbx rsp rbp rsi rdi r8-r15
    uint64_t stack[256];
};

struct Result {
    int threads = 0, armed = 0, cleared = 0, failed = 0;
    bool clean = false;  // every thread that was armed is clear again
    uint32_t total = 0;  // hits, also those not kept
    std::vector<Hit> hits;
};

// Watches 8-byte aligned addresses (at most 4) for up to ms milliseconds, or until maxHits were seen; blocks the calling
// thread, which is not watched. New threads that start meanwhile are not watched either.
Result Writes(const uint64_t* addrs, int count, int ms, int maxHits);

}  // namespace watch
