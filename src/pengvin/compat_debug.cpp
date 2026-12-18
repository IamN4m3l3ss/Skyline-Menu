// The Windows calls of the research tools (game/probe.cpp, debug/mcp.cpp, core settings), for the PengVIn dev build.
#include <windows.h>

#include "core/core.h"

#include <fcntl.h>
#include <sys/random.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>

namespace {

std::string Utf8(const wchar_t* w) {
    std::string s;
    for (; w && *w; ++w) {
        const uint32_t c = uint32_t(*w);
        if (c < 0x80)
            s += char(c);
        else if (c < 0x800)
            s += char(0xC0 | c >> 6), s += char(0x80 | (c & 0x3F));
        else if (c < 0x10000)
            s += char(0xE0 | c >> 12), s += char(0x80 | (c >> 6 & 0x3F)), s += char(0x80 | (c & 0x3F));
        else
            s += char(0xF0 | c >> 18), s += char(0x80 | (c >> 12 & 0x3F)), s += char(0x80 | (c >> 6 & 0x3F)), s += char(0x80 | (c & 0x3F));
    }
    return s;
}
std::string FilePath(const wchar_t* w) {  // our paths use backslashes everywhere
    std::string s = Utf8(w);
    std::replace(s.begin(), s.end(), '\\', '/');
    return s;
}

// ------------------------------------------------------------------ memory map
struct Region {
    uintptr_t lo, hi;
    DWORD protect, type;
};
std::mutex g_mapMutex;
std::vector<Region> g_map;
std::chrono::steady_clock::time_point g_mapTime;

DWORD Protect(const char* p) {
    const bool r = p[0] == 'r', w = p[1] == 'w', x = p[2] == 'x';
    if (!r && !w && !x)
        return PAGE_NOACCESS;
    if (x)
        return w ? PAGE_EXECUTE_READWRITE : r ? PAGE_EXECUTE_READ : PAGE_EXECUTE;
    return w ? PAGE_READWRITE : PAGE_READONLY;
}

// /proc/self/maps, read again when older than a second (a scan asks for every region).
void Refresh() {
    const auto now = std::chrono::steady_clock::now();
    if (!g_map.empty() && now - g_mapTime < std::chrono::seconds(1))
        return;
    g_map.clear();
    std::ifstream f("/proc/self/maps");
    const SkyHostApi* h = core::Host();
    const uintptr_t tlo = h ? h->titleBase : 0, thi = h ? tlo + h->titleSize : 0;
    for (std::string line; std::getline(f, line);) {
        unsigned long long lo = 0, hi = 0, off = 0, inode = 0;
        char perms[8] = {}, dev[16] = {};
        int name = 0;
        if (sscanf(line.c_str(), "%llx-%llx %7s %llx %15s %llu %n", &lo, &hi, perms, &off, dev, &inode, &name) < 6)
            continue;
        const char* path = name > 0 && size_t(name) < line.size() ? line.c_str() + name : "";
        const DWORD type = *path == '/' && strstr(path, ".so") ? MEM_IMAGE : inode ? MEM_MAPPED : MEM_PRIVATE;
        // The title (mapped by PengVIn, maybe merged with its neighbours in this list) counts as an image.
        const uintptr_t a = std::clamp<uintptr_t>(tlo, lo, hi), b = std::clamp<uintptr_t>(thi, lo, hi);
        if (!tlo || a == b) {
            g_map.push_back({uintptr_t(lo), uintptr_t(hi), Protect(perms), type});
            continue;
        }
        if (lo < a)
            g_map.push_back({uintptr_t(lo), a, Protect(perms), type});
        g_map.push_back({a, b, Protect(perms), MEM_IMAGE});
        if (b < hi)
            g_map.push_back({b, uintptr_t(hi), Protect(perms), type});
    }
    g_mapTime = now;
}

}  // namespace

SIZE_T VirtualQuery(LPCVOID at, MEMORY_BASIC_INFORMATION* out, SIZE_T n) {
    if (n < sizeof *out)
        return 0;
    const uintptr_t a = uintptr_t(at) & ~uintptr_t(0xFFF);
    std::lock_guard lock(g_mapMutex);
    Refresh();
    auto it = std::upper_bound(g_map.begin(), g_map.end(), a, [](uintptr_t v, const Region& r) { return v < r.hi; });
    *out = {};
    out->BaseAddress = reinterpret_cast<void*>(a);
    if (it == g_map.end()) {  // past the last mapping
        if (a >= 0x7FFFFFFFF000ull)
            return 0;
        out->RegionSize = 0x7FFFFFFFF000ull - a, out->State = MEM_FREE, out->Protect = PAGE_NOACCESS;
    } else if (a < it->lo) {  // a gap
        out->RegionSize = it->lo - a, out->State = MEM_FREE, out->Protect = PAGE_NOACCESS;
    } else {
        out->BaseAddress = reinterpret_cast<void*>(it->lo);
        out->AllocationBase = out->BaseAddress;
        out->RegionSize = it->hi - it->lo;
        out->State = MEM_COMMIT;
        out->Protect = out->AllocationProtect = it->protect;
        out->Type = it->type;
    }
    return sizeof *out;
}

// The title's .pdata: binary search, as Windows does for a loaded image.
PRUNTIME_FUNCTION RtlLookupFunctionEntry(DWORD64 pc, DWORD64* imageBase, void*) {
    const SkyHostApi* h = core::Host();
    if (!h || !h->titleBase || pc < h->titleBase || pc >= h->titleBase + h->titleSize)
        return nullptr;
    const uintptr_t base = h->titleBase;
    auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    const IMAGE_DATA_DIRECTORY& d = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION];
    auto* table = reinterpret_cast<RUNTIME_FUNCTION*>(base + d.VirtualAddress);
    const size_t count = d.Size / sizeof(RUNTIME_FUNCTION);
    const DWORD rva = DWORD(pc - base);
    size_t lo = 0, hi = count;
    while (lo < hi) {
        const size_t mid = (lo + hi) / 2;
        if (rva < table[mid].BeginAddress)
            hi = mid;
        else if (rva >= table[mid].EndAddress)
            lo = mid + 1;
        else
            return *imageBase = base, &table[mid];
    }
    return nullptr;
}

// ------------------------------------------------------------------ files
HANDLE CreateFileW(LPCWSTR path, DWORD, DWORD, void*, DWORD, DWORD, HANDLE) {
    const int fd = open(FilePath(path).c_str(), O_RDONLY | O_CLOEXEC);
    return fd < 0 ? INVALID_HANDLE_VALUE : reinterpret_cast<HANDLE>(uintptr_t(fd) << 1 | 1);
}

BOOL ReadFile(HANDLE f, void* out, DWORD n, DWORD* got, OVERLAPPED* at) {
    const int fd = int(uintptr_t(f) >> 1);
    const ssize_t r = at ? pread(fd, out, n, off_t(uint64_t(at->OffsetHigh) << 32 | at->Offset)) : read(fd, out, n);
    if (got)
        *got = r > 0 ? DWORD(r) : 0;
    return r >= 0;
}

DWORD GetCurrentProcessId() { return DWORD(getpid()); }

int rand_s(unsigned* out) { return getrandom(out, sizeof *out, 0) == sizeof *out ? 0 : 1; }

// ------------------------------------------------------------------ ini files (the few keys core.cpp keeps)
namespace {
std::vector<std::string> Lines(const std::string& file) {
    std::vector<std::string> v;
    std::ifstream f(file);
    for (std::string l; std::getline(f, l);)
        v.push_back(l.size() && l.back() == '\r' ? l.substr(0, l.size() - 1) : l);
    return v;
}
// Index of the key's line in [section] (or -1), and where the section ends (or -1 when there is none).
int Find(const std::vector<std::string>& v, const std::string& sec, const std::string& key, int& end) {
    bool in = false;
    end = -1;
    for (int i = 0; i < int(v.size()); ++i) {
        const std::string& l = v[i];
        if (!l.empty() && l[0] == '[') {
            if (in)
                return -1;
            in = strcasecmp(l.substr(1, l.find(']') - 1).c_str(), sec.c_str()) == 0;
            if (in)
                end = int(v.size());
            continue;
        }
        if (in) {
            end = i + 1;
            const size_t eq = l.find('=');
            if (eq != std::string::npos && strcasecmp(l.substr(0, eq).c_str(), key.c_str()) == 0)
                return i;
        }
    }
    return -1;
}
}  // namespace

DWORD GetPrivateProfileStringW(LPCWSTR section, LPCWSTR key, LPCWSTR def, LPWSTR out, DWORD cap, LPCWSTR file) {
    const auto v = Lines(FilePath(file));
    int end;
    const int i = Find(v, Utf8(section), Utf8(key), end);
    std::wstring w = i < 0 ? std::wstring(def ? def : L"") : core::Widen(v[i].substr(v[i].find('=') + 1));
    if (!cap)
        return 0;
    w.resize(std::min<size_t>(w.size(), cap - 1));
    wcscpy(out, w.c_str());
    return DWORD(w.size());
}

BOOL WritePrivateProfileStringW(LPCWSTR section, LPCWSTR key, LPCWSTR value, LPCWSTR file) {
    const std::string path = FilePath(file), sec = Utf8(section), k = Utf8(key), line = k + "=" + Utf8(value);
    auto v = Lines(path);
    int end;
    const int i = Find(v, sec, k, end);
    if (i >= 0)
        v[i] = line;
    else if (end >= 0)
        v.insert(v.begin() + end, line);
    else
        v.push_back("[" + sec + "]"), v.push_back(line);
    std::ofstream f(path + ".new", std::ios::trunc);
    for (const auto& l : v)
        f << l << "\n";
    f.close();
    return f && rename((path + ".new").c_str(), path.c_str()) == 0;
}
