#pragma once
// The game's memory, through PengVIn's guarded reads and writes: a bad address fails, it never faults.
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace mem {

bool Read(uintptr_t at, void* out, size_t n);
bool Write(uintptr_t at, const void* in, size_t n);  // data only, never code
template <class T> bool Rd(uintptr_t a, T& v) { return a >= 0x10000 && Read(a, &v, sizeof v); }
template <class T> bool Wr(uintptr_t a, const T& v) { return a >= 0x10000 && Write(a, &v, sizeof v); }

// "48 8B ?? 05" matches the bytes at `at`. Throws std::invalid_argument on a bad pattern.
bool Match(uintptr_t at, const char* pattern);
std::vector<int> ParsePattern(const std::string& text);  // -1 for ??
// Every place in the game image the pattern matches (up to cap); how many there are in all.
size_t FindAll(const std::string& pattern, std::vector<uintptr_t>& out, size_t cap = 16);
uintptr_t RelTarget(uintptr_t dispAt, uintptr_t next);  // the target of a rel32 at dispAt, the instruction ending at next

bool InTitle(uintptr_t a);
std::string Describe(uintptr_t a);  // "title+0x1234" or "0x..."
std::string Hex(uint64_t v);
std::string HexBytes(const uint8_t* p, size_t n);

}  // namespace mem
