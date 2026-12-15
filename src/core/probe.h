#pragma once
// The Probe: read-only inspection of the running process and the title image.
// All reads go through ReadProcessMemory(self): it fails cleanly instead of faulting, so it never trips LARP's
// vectored handlers (larp-gpu wcdemand/watch) and never commits pages of the title's on-demand heap.
#include <nlohmann/json.hpp>

#include <cstdint>
#include <string>
#include <vector>

namespace probe {

using json = nlohmann::json;

void Init();
void Shutdown();

struct Module {
    std::string name, path;
    uintptr_t base = 0;
    uint32_t size = 0;
    bool title = false;
};
std::vector<Module> Modules();
bool FindModule(const std::string& name, Module& out);  // "title" = the title image; else file name (case-insensitive)
bool Title(Module& out);

bool Read(uintptr_t addr, void* out, size_t len);
std::string Describe(uintptr_t addr);  // "title+0x1234", "ntdll.dll+0x10", or "0x..."
// "title+0x1234", "module.dll+0x10", "0x7ff..." / decimal; throws std::runtime_error on error
uintptr_t ParseAddress(const std::string& text);
std::string Hex(uint64_t v);
std::string HexBytes(const uint8_t* p, size_t n);

// Pattern "48 8B ?? 05", returns -1 for wildcards. Throws on bad syntax.
std::vector<int> ParsePattern(const std::string& text);

json Status();
json ModulesJson(const std::string& filter);
json Sections(const std::string& module);
json MemoryMap(const std::string& module, bool executableOnly, size_t limit);
json Exports(const std::string& module, const std::string& filter, size_t limit);
json FunctionInfo(uintptr_t addr);
json ReadMemory(uintptr_t addr, size_t size, const std::string& format);
json Disassemble(uintptr_t addr, int count, bool comparePristine);
json Scan(const std::string& module, const std::string& pattern, bool executableOnly, size_t maxResults);
json FindString(const std::string& text, bool utf16, size_t maxResults);
// Byte pattern in committed readable memory outside images (heaps, script data), read through ReadProcessMemory.
json ScanMemory(const std::string& pattern, size_t maxResults, bool includeImages, size_t alignment);
json XrefsTo(uintptr_t target, uint32_t size, size_t maxResults);
json PatchDiff(size_t maxRanges);
json Threads(size_t maxFrames, size_t stackBytes);

// Bytes of the title as shipped (LARP's prepared copy on disk, relocated to the live base). addr is absolute.
bool PristineRead(uintptr_t addr, void* out, size_t n);
// The title's COFF timestamp and SizeOfImage from its live headers (0 if unreadable).
void TitleIdentity(uint32_t& timestamp, uint32_t& imageSize);

}  // namespace probe
