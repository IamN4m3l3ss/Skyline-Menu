// Probe implementation. Read-only: nothing here writes to the process.
#include "game/probe.h"

#include "core/core.h"
#include "version.h"

#include <windows.h>
#include <tlhelp32.h>
#ifdef __linux__
#include <link.h>
#include <unistd.h>
#endif

#include <Zydis/Zydis.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <mutex>
#include <stdexcept>
#include <thread>

namespace probe {

// ================================================================ basics
std::string Hex(uint64_t v) {
    char b[32];
    snprintf(b, sizeof(b), "0x%llX", (unsigned long long)v);
    return b;
}

std::string HexBytes(const uint8_t* p, size_t n) {
    std::string s;
    char b[4];
    for (size_t i = 0; i < n; i++) {
        snprintf(b, sizeof(b), i ? " %02X" : "%02X", p[i]);
        s += b;
    }
    return s;
}

static std::string Lower(std::string s) {
    for (char& c : s)
        c = char(tolower((unsigned char)c));
    return s;
}

bool Read(uintptr_t addr, void* out, size_t len) {
    SIZE_T got = 0;
    return len == 0 ||
           (ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<LPCVOID>(addr), out, len, &got) && got == len);
}

#ifdef __linux__
std::vector<Module> Modules() {  // PengVIn: the title (mapped by PengVIn, no file of its own) and the ELF libraries
    std::vector<Module> list;
    const SkyHostApi* h = core::Host();
    if (h->titleBase)
        list.push_back({"title", core::Narrow(h->titlePath), h->titleBase, h->titleSize, true});
    dl_iterate_phdr(
        [](dl_phdr_info* info, size_t, void* user) {
            uintptr_t lo = ~uintptr_t(0), hi = 0;
            for (int i = 0; i < info->dlpi_phnum; ++i)
                if (info->dlpi_phdr[i].p_type == PT_LOAD) {
                    const uintptr_t a = info->dlpi_addr + info->dlpi_phdr[i].p_vaddr;
                    lo = std::min(lo, a), hi = std::max(hi, a + info->dlpi_phdr[i].p_memsz);
                }
            if (hi > lo) {
                const std::string path = info->dlpi_name && *info->dlpi_name ? info->dlpi_name : "(main program)";
                static_cast<std::vector<Module>*>(user)->push_back(
                    {path.substr(path.find_last_of('/') + 1), path, lo, uint32_t(std::min<uintptr_t>(hi - lo, UINT32_MAX)), false});
            }
            return 0;
        },
        &list);
    std::sort(list.begin(), list.end(), [](const Module& a, const Module& b) { return a.base < b.base; });
    return list;
}

#else
std::vector<Module> Modules() {
    std::vector<Module> list;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, GetCurrentProcessId());
    if (snap == INVALID_HANDLE_VALUE)
        return list;
    MODULEENTRY32W me{};
    me.dwSize = sizeof(me);
    uintptr_t title = core::Host()->titleBase;
    if (Module32FirstW(snap, &me)) {
        do {
            Module m;
            m.name = core::Narrow(me.szModule);
            m.path = core::Narrow(me.szExePath);
            m.base = reinterpret_cast<uintptr_t>(me.modBaseAddr);
            m.size = me.modBaseSize;
            m.title = m.base == title && title;
            list.push_back(std::move(m));
        } while (Module32NextW(snap, &me));
    }
    CloseHandle(snap);
    std::sort(list.begin(), list.end(), [](const Module& a, const Module& b) { return a.base < b.base; });
    return list;
}

#endif

bool FindModule(const std::string& name, Module& out) {
    std::string want = Lower(name);
    for (auto& m : Modules()) {
        if ((want == "title" && m.title) || Lower(m.name) == want) {
            out = m;
            return true;
        }
    }
    return false;
}

bool Title(Module& out) { return FindModule("title", out); }

// Names addresses against one module snapshot (cheap for many addresses).
struct Namer {
    std::vector<Module> mods = Modules();
    const Module* Find(uintptr_t a) const {
        for (const auto& m : mods)
            if (a >= m.base && a < m.base + m.size)
                return &m;
        return nullptr;
    }
    std::string operator()(uintptr_t a) const {
        if (const Module* m = Find(a))
            return (m->title ? std::string("title") : m->name) + "+" + Hex(a - m->base);
        return Hex(a);
    }
};

std::string Describe(uintptr_t addr) { return Namer()(addr); }

uintptr_t ParseAddress(const std::string& textIn) {
    std::string text = textIn;
    text.erase(std::remove_if(text.begin(), text.end(), [](char c) { return isspace((unsigned char)c); }), text.end());
    if (text.empty())
        throw std::runtime_error("empty address");
    uintptr_t base = 0;
    std::string offs = text;
    size_t plus = text.find('+');
    if (plus != std::string::npos) {
        Module m;
        std::string mod = text.substr(0, plus);
        if (!FindModule(mod, m))
            throw std::runtime_error("module '" + mod + "' is not loaded (use 'title' for the game image)");
        base = m.base;
        offs = text.substr(plus + 1);
    }
    char* end = nullptr;
    unsigned long long v = strtoull(offs.c_str(), &end, 0);  // 0x.. hex, else decimal
    if (end == offs.c_str() || *end)
        throw std::runtime_error("can't parse address '" + textIn + "' (use title+0xRVA, module.dll+0x.., or 0x...)");
    return base + uintptr_t(v);
}

std::vector<int> ParsePattern(const std::string& text) {
    std::vector<int> p;
    size_t i = 0;
    while (i < text.size()) {
        if (isspace((unsigned char)text[i])) {
            i++;
            continue;
        }
        if (text[i] == '?') {
            p.push_back(-1);
            i += (i + 1 < text.size() && text[i + 1] == '?') ? 2 : 1;
            continue;
        }
        if (i + 1 >= text.size() || !isxdigit((unsigned char)text[i]) || !isxdigit((unsigned char)text[i + 1]))
            throw std::runtime_error("bad pattern near '" + text.substr(i, 4) + "' (use hex bytes and ?? wildcards)");
        p.push_back(int(strtoul(text.substr(i, 2).c_str(), nullptr, 16)));
        i += 2;
    }
    if (p.empty())
        throw std::runtime_error("empty pattern");
    if (std::all_of(p.begin(), p.end(), [](int v) { return v < 0; }))
        throw std::runtime_error("pattern is all wildcards");
    return p;
}

// ============================================================ PE headers
struct Pe {
    uintptr_t base = 0;
    uint32_t sizeOfImage = 0, timestamp = 0;
    uint64_t preferredBase = 0;
    IMAGE_DATA_DIRECTORY dirs[16]{};
    std::vector<IMAGE_SECTION_HEADER> sections;
    bool ok = false;
};

static Pe ReadPe(uintptr_t base) {
    Pe pe;
    pe.base = base;
    uint8_t hdr[0x1000];
    if (!Read(base, hdr, sizeof(hdr)))
        return pe;
    auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(hdr);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0 || dos->e_lfanew > 0xE00)
        return pe;
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(hdr + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE || nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC)
        return pe;
    pe.sizeOfImage = nt->OptionalHeader.SizeOfImage;
    pe.timestamp = nt->FileHeader.TimeDateStamp;
    pe.preferredBase = nt->OptionalHeader.ImageBase;
    memcpy(pe.dirs, nt->OptionalHeader.DataDirectory, sizeof(pe.dirs));
    auto* sec = IMAGE_FIRST_SECTION(nt);
    for (int i = 0; i < nt->FileHeader.NumberOfSections; i++) {
        if (reinterpret_cast<uint8_t*>(sec + i + 1) > hdr + sizeof(hdr))
            break;
        pe.sections.push_back(sec[i]);
    }
    pe.ok = true;
    return pe;
}

static std::string SecName(const IMAGE_SECTION_HEADER& s) {
    char n[9] = {};
    memcpy(n, s.Name, 8);
    return n;
}

static uint32_t SecSize(const IMAGE_SECTION_HEADER& s) { return s.Misc.VirtualSize ? s.Misc.VirtualSize : s.SizeOfRawData; }

static bool Executable(const IMAGE_SECTION_HEADER& s) { return (s.Characteristics & IMAGE_SCN_MEM_EXECUTE) != 0; }

static Module RequireModule(const std::string& name) {
    Module m;
    if (!FindModule(name.empty() ? "title" : name, m))
        throw std::runtime_error(name.empty() || Lower(name) == "title"
                                     ? "the title image is not loaded (yet)"
                                     : "module '" + name + "' is not loaded");
    return m;
}

// Image pages stay committed for the module's lifetime, so after this check direct reads are safe. Rejects
// anything that is not committed, readable image memory (guard/no-access pages included).
static bool ImageReadable(uintptr_t a, size_t n) {
    uintptr_t end = a + n;
    while (a < end) {
        MEMORY_BASIC_INFORMATION mbi;
        if (!VirtualQuery(reinterpret_cast<LPCVOID>(a), &mbi, sizeof(mbi)))
            return false;
        DWORD p = mbi.Protect & 0xFF;
        if (mbi.State != MEM_COMMIT || mbi.Type != MEM_IMAGE || (mbi.Protect & PAGE_GUARD) || p == PAGE_NOACCESS ||
            p == PAGE_EXECUTE)
            return false;
        a = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
    }
    return true;
}

// ========================================================= pristine image
// the host maps the title from its prepared copy on disk and only then patches code in memory, so the file holds the
// title's code as shipped. Reads are by RVA, with base relocations re-applied for the actual load address.
class Pristine {
public:
    bool Open() {
        std::lock_guard<std::mutex> lock(mu_);
        if (file_ != INVALID_HANDLE_VALUE)
            return true;
        const SkyHostApi* h = core::Host();
        if (!h->titleBase || !h->titlePath)
            return false;
        HANDLE f = CreateFileW(h->titlePath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               nullptr, OPEN_EXISTING, 0, nullptr);
        if (f == INVALID_HANDLE_VALUE)
            return false;
        // Section table of the file (raw offsets).
        uint8_t hdr[0x1000];
        DWORD got = 0;
        if (!ReadFile(f, hdr, sizeof(hdr), &got, nullptr) || got != sizeof(hdr)) {
            CloseHandle(f);
            return false;
        }
        auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(hdr);
        auto* nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(hdr + dos->e_lfanew);
        auto* sec = IMAGE_FIRST_SECTION(nt);
        for (int i = 0; i < nt->FileHeader.NumberOfSections; i++)
            fileSecs_.push_back(sec[i]);
        filePreferred_ = nt->OptionalHeader.ImageBase;
        delta_ = int64_t(h->titleBase) - int64_t(filePreferred_);
        // DIR64 relocations from the live image (same table as the file's).
        Pe pe = ReadPe(h->titleBase);
        const auto& rd = pe.dirs[IMAGE_DIRECTORY_ENTRY_BASERELOC];
        if (delta_ && rd.VirtualAddress && rd.Size) {
            std::vector<uint8_t> rel(rd.Size);
            if (Read(h->titleBase + rd.VirtualAddress, rel.data(), rel.size())) {
                size_t off = 0;
                while (off + 8 <= rel.size()) {
                    auto* blk = reinterpret_cast<IMAGE_BASE_RELOCATION*>(rel.data() + off);
                    if (blk->SizeOfBlock < 8 || off + blk->SizeOfBlock > rel.size())
                        break;
                    auto* e = reinterpret_cast<uint16_t*>(blk + 1);
                    size_t n = (blk->SizeOfBlock - 8) / 2;
                    for (size_t i = 0; i < n; i++)
                        if ((e[i] >> 12) == IMAGE_REL_BASED_DIR64)
                            relocs_.push_back(blk->VirtualAddress + (e[i] & 0xFFF));
                    off += blk->SizeOfBlock;
                }
                std::sort(relocs_.begin(), relocs_.end());
            }
        }
        file_ = f;
        return true;
    }

    void Close() {
        std::lock_guard<std::mutex> lock(mu_);
        if (file_ != INVALID_HANDLE_VALUE)
            CloseHandle(file_);
        file_ = INVALID_HANDLE_VALUE;
        fileSecs_.clear();
        relocs_.clear();
    }

    int64_t Delta() const { return delta_; }
    uint64_t FilePreferredBase() const { return filePreferred_; }

    // Pristine bytes for [rva, rva+n) as they would be in memory at the current base.
    bool ReadRva(uint32_t rva, uint8_t* out, size_t n) {
        if (!Open())
            return false;
        std::lock_guard<std::mutex> lock(mu_);
        // read with 8 bytes of margin each side so relocated qwords straddling the edges can be fixed up
        uint32_t lo = rva >= 8 ? rva - 8 : 0;
        size_t total = (rva - lo) + n + 8;
        buf_.assign(total, 0);
        size_t done = 0;
        while (done < total) {
            uint32_t r = lo + uint32_t(done);
            const IMAGE_SECTION_HEADER* s = nullptr;
            uint32_t nextSec = UINT32_MAX;
            for (const auto& fs : fileSecs_) {
                if (r >= fs.VirtualAddress && r < fs.VirtualAddress + std::max(fs.Misc.VirtualSize, fs.SizeOfRawData))
                    s = &fs;
                else if (fs.VirtualAddress > r)
                    nextSec = std::min<uint32_t>(nextSec, fs.VirtualAddress);
            }
            if (!s) {
                // headers (file offset == rva) or a gap between sections (zero)
                size_t chunk = std::min<size_t>(total - done, nextSec == UINT32_MAX ? total - done : nextSec - r);
                if (fileSecs_.empty() || r < fileSecs_.front().VirtualAddress) {
                    OVERLAPPED ov{};
                    ov.Offset = r;
                    DWORD got = 0;
                    ReadFile(file_, buf_.data() + done, DWORD(chunk), &got, &ov);
                }
                done += chunk;
                continue;
            }
            uint32_t inSec = r - s->VirtualAddress;
            size_t secLeft = std::max(s->Misc.VirtualSize, s->SizeOfRawData) - inSec;
            size_t chunk = std::min(total - done, secLeft);
            if (inSec < s->SizeOfRawData) {
                size_t raw = std::min<size_t>(chunk, s->SizeOfRawData - inSec);
                OVERLAPPED ov{};
                uint64_t off = uint64_t(s->PointerToRawData) + inSec;
                ov.Offset = DWORD(off);
                ov.OffsetHigh = DWORD(off >> 32);
                DWORD got = 0;
                if (!ReadFile(file_, buf_.data() + done, DWORD(raw), &got, &ov) || got != raw)
                    return false;
            }  // beyond raw data: zero fill (already zero)
            done += chunk;
        }
        if (delta_) {
            auto it = std::lower_bound(relocs_.begin(), relocs_.end(), lo);
            for (; it != relocs_.end() && *it < lo + total; ++it) {
                size_t at = *it - lo;
                if (at + 8 > total)
                    break;
                uint64_t v;
                memcpy(&v, buf_.data() + at, 8);
                v += uint64_t(delta_);
                memcpy(buf_.data() + at, &v, 8);
            }
        }
        memcpy(out, buf_.data() + (rva - lo), n);
        return true;
    }

private:
    std::mutex mu_;
    HANDLE file_ = INVALID_HANDLE_VALUE;
    std::vector<IMAGE_SECTION_HEADER> fileSecs_;
    std::vector<uint32_t> relocs_;
    std::vector<uint8_t> buf_;
    int64_t delta_ = 0;
    uint64_t filePreferred_ = 0;
};
static Pristine g_pristine;

bool PristineRead(uintptr_t addr, void* out, size_t n) {
    const SkyHostApi* h = core::Host();
    if (!h->titleBase || addr < h->titleBase || addr + n > h->titleBase + h->titleSize || !g_pristine.Open())
        return false;
    return g_pristine.ReadRva(uint32_t(addr - h->titleBase), static_cast<uint8_t*>(out), n);
}

// ================================================================ zydis
struct Dis {
    ZydisDecoder dec;
    ZydisFormatter fmt;
    Dis() {
        ZydisDecoderInit(&dec, ZYDIS_MACHINE_MODE_LONG_64, ZYDIS_STACK_WIDTH_64);
        ZydisFormatterInit(&fmt, ZYDIS_FORMATTER_STYLE_INTEL);
    }
    bool Decode(const uint8_t* p, size_t n, ZydisDecodedInstruction& ins, ZydisDecodedOperand* ops) const {
        return ZYAN_SUCCESS(ZydisDecoderDecodeFull(&dec, p, n, &ins, ops));
    }
    std::string Text(const ZydisDecodedInstruction& ins, const ZydisDecodedOperand* ops, uintptr_t at) const {
        char buf[256];
        if (!ZYAN_SUCCESS(ZydisFormatterFormatInstruction(&fmt, &ins, ops, ins.operand_count_visible, buf, sizeof(buf),
                                                          at, nullptr)))
            return "?";
        return buf;
    }
};

// Absolute target of a relative branch / RIP-relative memory operand, if any. kind: "call", "jmp", "jcc", "lea",
// "read", "write"
static bool RefOf(const ZydisDecodedInstruction& ins, const ZydisDecodedOperand* ops, uintptr_t at, uint64_t& target,
                  const char*& kind) {
    for (int i = 0; i < ins.operand_count; i++) {
        const ZydisDecodedOperand& o = ops[i];
        bool rel = o.type == ZYDIS_OPERAND_TYPE_IMMEDIATE && o.imm.is_relative;
        bool rip = o.type == ZYDIS_OPERAND_TYPE_MEMORY && o.mem.base == ZYDIS_REGISTER_RIP;
        if (!rel && !rip)
            continue;
        if (!ZYAN_SUCCESS(ZydisCalcAbsoluteAddress(&ins, &o, at, &target)))
            continue;
        if (rel) {
            kind = ins.meta.category == ZYDIS_CATEGORY_CALL       ? "call"
                   : ins.meta.category == ZYDIS_CATEGORY_COND_BR  ? "jcc"
                   : ins.meta.category == ZYDIS_CATEGORY_UNCOND_BR ? "jmp"
                                                                   : "rel";
        } else if (ins.mnemonic == ZYDIS_MNEMONIC_LEA) {
            kind = "lea";
        } else if (ins.meta.category == ZYDIS_CATEGORY_CALL) {
            kind = "call_ptr";
        } else if (ins.meta.category == ZYDIS_CATEGORY_UNCOND_BR) {
            kind = "jmp_ptr";
        } else {
            kind = (o.actions & ZYDIS_OPERAND_ACTION_MASK_WRITE) ? "write" : "read";
        }
        return true;
    }
    return false;
}

// ============================================================ functions
// .pdata of a loaded image (RUNTIME_FUNCTION array), read directly (image memory).
static bool PdataOf(uintptr_t base, const RUNTIME_FUNCTION*& table, size_t& count) {
    Pe pe = ReadPe(base);
    const auto& d = pe.dirs[IMAGE_DIRECTORY_ENTRY_EXCEPTION];
    if (!pe.ok || !d.VirtualAddress || d.Size < sizeof(RUNTIME_FUNCTION) ||
        !ImageReadable(base + d.VirtualAddress, d.Size))
        return false;
    table = reinterpret_cast<const RUNTIME_FUNCTION*>(base + d.VirtualAddress);
    count = d.Size / sizeof(RUNTIME_FUNCTION);
    return true;
}

json FunctionInfo(uintptr_t addr) {
    DWORD64 imageBase = 0;
    PRUNTIME_FUNCTION rf = RtlLookupFunctionEntry(DWORD64(addr), &imageBase, nullptr);
    json j{{"address", Hex(addr)}, {"where", Describe(addr)}};
    if (!rf) {
        j["function"] = nullptr;
        j["note"] = "no unwind entry covers this address (leaf code, data, or not in an image with .pdata)";
        return j;
    }
    auto range = [&](const RUNTIME_FUNCTION& f) {
        return json{{"begin", Describe(uintptr_t(imageBase + f.BeginAddress))},
                    {"end", Describe(uintptr_t(imageBase + f.EndAddress))},
                    {"begin_abs", Hex(imageBase + f.BeginAddress)},
                    {"size", f.EndAddress - f.BeginAddress}};
    };
    j["function"] = range(*rf);
    RUNTIME_FUNCTION cur = *rf;
    for (int depth = 0; depth < 8; depth++) {
        uint8_t ui[4];
        if (!Read(uintptr_t(imageBase + cur.UnwindData), ui, 4))
            break;
        uint8_t flags = ui[0] >> 3;
        if (depth == 0) {
            json f = json::array();
            if (flags & UNW_FLAG_EHANDLER)
                f.push_back("EHANDLER");
            if (flags & UNW_FLAG_UHANDLER)
                f.push_back("UHANDLER");
            if (flags & UNW_FLAG_CHAININFO)
                f.push_back("CHAININFO");
            static const char* regs[] = {"none", "rcx", "rdx", "rbx", "rsp", "rbp", "rsi", "rdi",
                                         "r8",   "r9",  "r10", "r11", "r12", "r13", "r14", "r15"};
            j["unwind"] = {{"version", ui[0] & 7},
                           {"flags", f},
                           {"prolog_size", ui[1]},
                           {"unwind_codes", ui[2]},
                           {"frame_register", regs[ui[3] & 15]},
                           {"frame_offset", (ui[3] >> 4) * 16}};
        }
        if (!(flags & UNW_FLAG_CHAININFO))
            break;
        // chained: a RUNTIME_FUNCTION follows the (even-padded) unwind code array
        size_t codes = (ui[2] + 1) & ~1u;
        RUNTIME_FUNCTION parent;
        if (!Read(uintptr_t(imageBase + cur.UnwindData + 4 + codes * 2), &parent, sizeof(parent)))
            break;
        cur = parent;
        j["primary_function"] = range(cur);
    }
    return j;
}

// Start of the function (from .pdata, following chains) containing addr, or 0.
static uintptr_t FunctionStart(uintptr_t addr) {
    DWORD64 imageBase = 0;
    PRUNTIME_FUNCTION rf = RtlLookupFunctionEntry(DWORD64(addr), &imageBase, nullptr);
    if (!rf)
        return 0;
    RUNTIME_FUNCTION cur = *rf;
    for (int depth = 0; depth < 8; depth++) {
        uint8_t ui[4];
        if (!Read(uintptr_t(imageBase + cur.UnwindData), ui, 4) || !((ui[0] >> 3) & UNW_FLAG_CHAININFO))
            break;
        size_t codes = (ui[2] + 1) & ~1u;
        if (!Read(uintptr_t(imageBase + cur.UnwindData + 4 + codes * 2), &cur, sizeof(cur)))
            break;
    }
    return uintptr_t(imageBase + cur.BeginAddress);
}

// =============================================================== status
void TitleIdentity(uint32_t& timestamp, uint32_t& imageSize) {
    timestamp = imageSize = 0;
    const SkyHostApi* h = core::Host();
    if (!h->titleBase)
        return;
    Pe pe = ReadPe(h->titleBase);
    if (!pe.ok)
        return;
    timestamp = pe.timestamp;
    imageSize = pe.sizeOfImage;
}

void Init() { LOG_I("probe ready (title %s)", core::Host()->titleBase ? Describe(core::Host()->titleBase).c_str() : "not found"); }
void Shutdown() { g_pristine.Close(); }

json Status() {
    const SkyHostApi* h = core::Host();
    json j;
    j["skyline"] = {{"version", SKYLINE_VERSION},
                    {"core_file", h->coreFile},
                    {"core_reloads", h->reloadCount},
                    {"loader_version", h->loaderVersion},
                    {"loader_build", h->loaderBuild},
                    {"home", core::HomeA()},
                    {"uptime_s", h->Now()}};
#ifdef __linux__
    char exe[4096] = {};
    j["process"] = {{"pid", GetCurrentProcessId()}, {"exe", readlink("/proc/self/exe", exe, sizeof exe - 1) > 0 ? exe : ""}};
#else
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    j["process"] = {{"pid", GetCurrentProcessId()}, {"exe", core::Narrow(exe)}};
#endif
    if (h->titleBase) {
        Pe pe = ReadPe(h->titleBase);
        // The system rewrites ImageBase in the mapped header when it relocates: the file has the real preference.
        uint64_t preferred = g_pristine.Open() ? g_pristine.FilePreferredBase() : pe.preferredBase;
        std::string path = core::Narrow(h->titlePath);
        std::string file = path.substr(path.find_last_of("\\/") + 1);
        std::string key;
        if (file.find("-image-") != std::string::npos)
            key = file.substr(file.find("-image-") + 7, file.find('.') - file.find("-image-") - 7);
        j["title"] = {{"base", Hex(h->titleBase)},
                      {"size", Hex(h->titleSize)},
                      {"preferred_base", Hex(preferred)},
                      {"relocated", preferred != h->titleBase},
                      {"timestamp", Hex(pe.timestamp)},
                      {"mapped_file", path},
                      {"build_key", key}};
    } else {
        j["title"] = nullptr;
    }
    return j;
}

json ModulesJson(const std::string& filter) {
    json arr = json::array();
    std::string f = Lower(filter);
    for (const auto& m : Modules()) {
        if (!f.empty() && Lower(m.name).find(f) == std::string::npos && !(m.title && f == "title"))
            continue;
        arr.push_back({{"name", m.name}, {"base", Hex(m.base)}, {"size", Hex(m.size)}, {"path", m.path}, {"title", m.title}});
    }
    return arr;
}

json Sections(const std::string& module) {
    Module m = RequireModule(module);
    Pe pe = ReadPe(m.base);
    if (!pe.ok)
        throw std::runtime_error("can't read PE headers of " + m.name);
    json arr = json::array();
    for (const auto& s : pe.sections) {
        uint32_t c = s.Characteristics;
        std::string perm = std::string(c & IMAGE_SCN_MEM_READ ? "r" : "-") + (c & IMAGE_SCN_MEM_WRITE ? "w" : "-") +
                           (c & IMAGE_SCN_MEM_EXECUTE ? "x" : "-");
        arr.push_back({{"name", SecName(s)},
                       {"rva", Hex(s.VirtualAddress)},
                       {"start", Hex(m.base + s.VirtualAddress)},
                       {"size", Hex(SecSize(s))},
                       {"perm", perm}});
    }
    return {{"module", m.title ? "title" : m.name}, {"base", Hex(m.base)}, {"sections", arr}};
}

static std::string ProtStr(DWORD p) {
    std::string s;
    switch (p & 0xFF) {
        case PAGE_NOACCESS: s = "---"; break;
        case PAGE_READONLY: s = "r--"; break;
        case PAGE_READWRITE: s = "rw-"; break;
        case PAGE_WRITECOPY: s = "rc-"; break;
        case PAGE_EXECUTE: s = "--x"; break;
        case PAGE_EXECUTE_READ: s = "r-x"; break;
        case PAGE_EXECUTE_READWRITE: s = "rwx"; break;
        case PAGE_EXECUTE_WRITECOPY: s = "rcx"; break;
        default: s = "?"; break;
    }
    if (p & PAGE_GUARD)
        s += "+guard";
    return s;
}

json MemoryMap(const std::string& module, bool executableOnly, size_t limit) {
    uintptr_t lo = 0, hi = uintptr_t(0x7FFFFFFFFFFF);
    if (!module.empty()) {
        Module m = RequireModule(module);
        lo = m.base;
        hi = m.base + m.size;
    }
    Namer namer;
    json arr = json::array();
    size_t total = 0;
    uintptr_t a = lo;
    while (a < hi) {
        MEMORY_BASIC_INFORMATION mbi;
        if (!VirtualQuery(reinterpret_cast<LPCVOID>(a), &mbi, sizeof(mbi)))
            break;
        uintptr_t start = reinterpret_cast<uintptr_t>(mbi.BaseAddress), size = mbi.RegionSize;
        a = start + size;
        if (mbi.State == MEM_FREE)
            continue;
        bool exec = mbi.State == MEM_COMMIT && (mbi.Protect & 0xF0);
        if (executableOnly && !exec)
            continue;
        total++;
        if (arr.size() >= limit)
            continue;
        const Module* mod = namer.Find(start);
        arr.push_back({{"start", Hex(start)},
                       {"end", Hex(start + size)},
                       {"size", Hex(size)},
                       {"state", mbi.State == MEM_COMMIT ? "commit" : "reserve"},
                       {"type", mbi.Type == MEM_IMAGE ? "image" : mbi.Type == MEM_MAPPED ? "mapped" : "private"},
                       {"protect", mbi.State == MEM_COMMIT ? ProtStr(mbi.Protect) : ""},
                       {"module", mod ? (mod->title ? "title" : mod->name) : ""}});
    }
    return {{"regions", arr}, {"total_matching", total}, {"truncated", total > arr.size()}};
}

json Exports(const std::string& module, const std::string& filter, size_t limit) {
    Module m = RequireModule(module);
    Pe pe = ReadPe(m.base);
    const auto& d = pe.dirs[IMAGE_DIRECTORY_ENTRY_EXPORT];
    json arr = json::array();
    size_t total = 0;
    if (pe.ok && d.VirtualAddress && d.Size) {
        IMAGE_EXPORT_DIRECTORY ed;
        if (Read(m.base + d.VirtualAddress, &ed, sizeof(ed))) {
            std::vector<uint32_t> names(ed.NumberOfNames), funcs(ed.NumberOfFunctions);
            std::vector<uint16_t> ords(ed.NumberOfNames);
            Read(m.base + ed.AddressOfNames, names.data(), names.size() * 4);
            Read(m.base + ed.AddressOfNameOrdinals, ords.data(), ords.size() * 2);
            Read(m.base + ed.AddressOfFunctions, funcs.data(), funcs.size() * 4);
            std::string f = Lower(filter);
            for (size_t i = 0; i < names.size(); i++) {
                char name[256] = {};
                Read(m.base + names[i], name, sizeof(name) - 1);
                if (!f.empty() && Lower(name).find(f) == std::string::npos)
                    continue;
                total++;
                if (arr.size() >= limit || ords[i] >= funcs.size())
                    continue;
                uint32_t rva = funcs[ords[i]];
                bool forwarded = rva >= d.VirtualAddress && rva < d.VirtualAddress + d.Size;
                arr.push_back({{"name", name},
                               {"ordinal", ed.Base + ords[i]},
                               {"rva", Hex(rva)},
                               {"address", Hex(m.base + rva)},
                               {"forwarded", forwarded}});
            }
        }
    }
    return {{"module", m.title ? "title" : m.name}, {"exports", arr}, {"total_matching", total}};
}

json ReadMemory(uintptr_t addr, size_t size, const std::string& format) {
    size = std::min<size_t>(size, 4096);
    std::vector<uint8_t> buf(size);
    if (!Read(addr, buf.data(), size))
        throw std::runtime_error("not readable: " + Hex(addr) + " .. +" + Hex(size));
    json j{{"address", Hex(addr)}, {"where", Describe(addr)}, {"size", size}, {"format", format}};
    json rows = json::array();
    if (format == "u64" || format == "pointer") {
        Namer namer;
        for (size_t i = 0; i + 8 <= size; i += 8) {
            uint64_t v;
            memcpy(&v, &buf[i], 8);
            json r{{"offset", Hex(i)}, {"value", Hex(v)}};
            if (format == "pointer")
                r["points_to"] = namer(uintptr_t(v));
            rows.push_back(r);
        }
    } else if (format == "i32" || format == "f32") {
        for (size_t i = 0; i + 4 <= size; i += 4) {
            if (format == "f32") {
                float v;
                memcpy(&v, &buf[i], 4);
                rows.push_back({{"offset", Hex(i)}, {"value", v}});
            } else {
                int32_t v;
                memcpy(&v, &buf[i], 4);
                rows.push_back({{"offset", Hex(i)}, {"value", v}});
            }
        }
    } else {
        for (size_t r = 0; r < size; r += 16) {
            size_t n = std::min<size_t>(16, size - r);
            std::string ascii;
            for (size_t i = 0; i < n; i++)
                ascii += (buf[r + i] >= 32 && buf[r + i] < 127) ? char(buf[r + i]) : '.';
            rows.push_back({{"offset", Hex(r)}, {"bytes", HexBytes(&buf[r], n)}, {"ascii", ascii}});
        }
    }
    j["rows"] = rows;
    return j;
}

json Disassemble(uintptr_t addr, int count, bool comparePristine) {
    count = std::clamp(count, 1, 400);
    std::vector<uint8_t> code(size_t(count) * 15);
    size_t got = code.size();
    while (got > 0 && !Read(addr, code.data(), got))
        got /= 2;
    if (!got)
        throw std::runtime_error("not readable: " + Hex(addr));
    const SkyHostApi* h = core::Host();
    bool inTitle = h->titleBase && addr >= h->titleBase && addr < h->titleBase + h->titleSize;
    std::vector<uint8_t> pristine;
    if (comparePristine && inTitle) {
        pristine.resize(got);
        if (!g_pristine.ReadRva(uint32_t(addr - h->titleBase), pristine.data(), got))
            pristine.clear();
    }
    Dis dis;
    Namer namer;
    json arr = json::array();
    size_t off = 0;
    for (int i = 0; i < count && off < got; i++) {
        ZydisDecodedInstruction ins;
        ZydisDecodedOperand ops[ZYDIS_MAX_OPERAND_COUNT];
        uintptr_t at = addr + off;
        if (!dis.Decode(code.data() + off, got - off, ins, ops)) {
            arr.push_back({{"address", namer(at)}, {"bytes", HexBytes(&code[off], 1)}, {"text", "(bad)"}});
            off += 1;
            continue;
        }
        json row{{"address", namer(at)}, {"abs", Hex(at)}, {"bytes", HexBytes(&code[off], ins.length)},
                 {"text", dis.Text(ins, ops, at)}};
        uint64_t target;
        const char* kind;
        if (RefOf(ins, ops, at, target, kind))
            row["ref"] = {{"kind", kind}, {"target", namer(uintptr_t(target))}};
        if (!pristine.empty() && memcmp(&pristine[off], &code[off], ins.length) != 0) {
            row["patched"] = true;
            row["pristine_bytes"] = HexBytes(&pristine[off], ins.length);
        }
        arr.push_back(row);
        off += ins.length;
    }
    json j{{"address", namer(addr)}, {"instructions", arr}};
    if (comparePristine && inTitle && pristine.empty())
        j["note"] = "pristine image not readable; no patch comparison";
    return j;
}

// =============================================================== search
static void SearchRange(const uint8_t* p, size_t n, uintptr_t va, const std::vector<int>& pat, size_t maxResults,
                        std::vector<uintptr_t>& out) {
    size_t anchor = 0;
    while (pat[anchor] < 0)
        anchor++;
    uint8_t first = uint8_t(pat[anchor]);
    if (n < pat.size())
        return;
    size_t last = n - pat.size();
    size_t i = 0;
    while (i <= last && out.size() < maxResults) {
        const void* hit = memchr(p + i + anchor, first, last - i + 1);
        if (!hit)
            break;
        i = size_t(static_cast<const uint8_t*>(hit) - p) - anchor;
        bool ok = true;
        for (size_t k = 0; k < pat.size() && ok; k++)
            ok = pat[k] < 0 || p[i + k] == uint8_t(pat[k]);
        if (ok)
            out.push_back(va + i);
        i++;
    }
}

json Scan(const std::string& module, const std::string& pattern, bool executableOnly, size_t maxResults) {
    Module m = RequireModule(module);
    std::vector<int> pat = ParsePattern(pattern);
    maxResults = std::clamp<size_t>(maxResults, 1, 1000);
    Pe pe = ReadPe(m.base);
    std::vector<uintptr_t> hits;
    std::vector<std::string> skipped;
    for (const auto& s : pe.sections) {
        if (executableOnly && !Executable(s))
            continue;
        if (!(s.Characteristics & IMAGE_SCN_MEM_READ) || (s.Characteristics & IMAGE_SCN_MEM_DISCARDABLE))
            continue;
        uintptr_t start = m.base + s.VirtualAddress;
        size_t size = SecSize(s);
        if (!ImageReadable(start, size)) {
            skipped.push_back(SecName(s));
            continue;
        }
        SearchRange(reinterpret_cast<const uint8_t*>(start), size, start, pat, maxResults, hits);
        if (hits.size() >= maxResults)
            break;
    }
    Namer namer;
    json arr = json::array();
    for (uintptr_t h : hits) {
        json r{{"address", namer(h)}, {"abs", Hex(h)}};
        if (uintptr_t f = FunctionStart(h))
            r["function"] = namer(f);
        arr.push_back(r);
    }
    json j{{"module", m.title ? "title" : m.name}, {"pattern_length", pat.size()}, {"matches", arr},
           {"count", arr.size()}, {"unique", arr.size() == 1}, {"truncated", hits.size() >= maxResults}};
    if (!skipped.empty())
        j["skipped_sections"] = skipped;
    return j;
}

json ScanMemory(const std::string& pattern, size_t maxResults, bool includeImages, size_t alignment) {
    std::vector<int> pat = ParsePattern(pattern);
    if (pat.empty())
        throw std::runtime_error("empty pattern");
    maxResults = std::clamp<size_t>(maxResults, 1, 5000);
    alignment = std::clamp<size_t>(alignment, 1, 16);
    std::vector<uintptr_t> hits;
    size_t regions = 0, bytes = 0;
    constexpr size_t kChunk = 1 << 20;
    std::vector<uint8_t> buf(kChunk + pat.size());
    MEMORY_BASIC_INFORMATION mi;
    for (uintptr_t a = 0x10000; a < 0x7FFFFFFF0000ull && hits.size() < maxResults;) {
        if (!VirtualQuery(reinterpret_cast<void*>(a), &mi, sizeof mi))
            break;
        uintptr_t base = reinterpret_cast<uintptr_t>(mi.BaseAddress), end = base + mi.RegionSize;
        a = end;
        if (mi.State != MEM_COMMIT || (mi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) || !(mi.Protect & 0xEE))
            continue;
        if (!includeImages && mi.Type == MEM_IMAGE)
            continue;
        regions++;
        for (uintptr_t c = base; c < end && hits.size() < maxResults; c += kChunk) {
            size_t n = std::min<size_t>(kChunk + pat.size() - 1, end - c);
            if (!Read(c, buf.data(), n))
                continue;
            bytes += std::min(n, kChunk);
            for (size_t i = 0; i + pat.size() <= n && i < kChunk; i += alignment) {
                bool ok = true;
                for (size_t k = 0; ok && k < pat.size(); k++)
                    ok = pat[k] < 0 || buf[i + k] == uint8_t(pat[k]);
                if (ok) {
                    hits.push_back(c + i);
                    if (hits.size() >= maxResults)
                        break;
                }
            }
        }
    }
    json arr = json::array();
    for (uintptr_t h : hits)
        arr.push_back(Describe(h));
    return json{{"matches", arr}, {"count", arr.size()}, {"truncated", hits.size() >= maxResults},
                {"regions", regions}, {"mib_scanned", bytes >> 20}};
}

json FindString(const std::string& text, bool utf16, size_t maxResults) {
    if (text.empty())
        throw std::runtime_error("empty text");
    Module m = RequireModule("title");
    maxResults = std::clamp<size_t>(maxResults, 1, 500);
    std::vector<int> pat;
    for (unsigned char c : text) {
        pat.push_back(c);
        if (utf16)
            pat.push_back(0);
    }
    Pe pe = ReadPe(m.base);
    std::vector<uintptr_t> hits;
    for (const auto& s : pe.sections) {
        if (Executable(s) || !(s.Characteristics & IMAGE_SCN_MEM_READ) || (s.Characteristics & IMAGE_SCN_MEM_DISCARDABLE))
            continue;
        uintptr_t start = m.base + s.VirtualAddress;
        if (ImageReadable(start, SecSize(s)))
            SearchRange(reinterpret_cast<const uint8_t*>(start), SecSize(s), start, pat, maxResults, hits);
    }
    json arr = json::array();
    for (uintptr_t h : hits) {
        char preview[97] = {};
        if (utf16) {
            wchar_t w[49] = {};
            Read(h, w, 96);
            for (int i = 0; i < 48 && w[i]; i++)
                preview[i] = w[i] < 128 && w[i] >= 32 ? char(w[i]) : '.';
        } else {
            Read(h, preview, 96);
            for (char& c : preview)
                if (c && (unsigned char)c < 32)
                    c = '.';
        }
        arr.push_back({{"address", Describe(h)}, {"abs", Hex(h)}, {"preview", preview}});
    }
    return {{"text", text}, {"utf16", utf16}, {"matches", arr}, {"truncated", hits.size() >= maxResults}};
}

// Decodes every .pdata range of the title on a few low-priority threads and collects instructions whose relative
// branch or RIP-relative operand lands in [target, target+size).
json XrefsTo(uintptr_t target, uint32_t size, size_t maxResults) {
    Module m = RequireModule("title");
    const RUNTIME_FUNCTION* table = nullptr;
    size_t count = 0;
    if (!PdataOf(m.base, table, count))
        throw std::runtime_error("title .pdata not readable");
    size = std::max<uint32_t>(size, 1);
    maxResults = std::clamp<size_t>(maxResults, 1, 2000);
    auto t0 = std::chrono::steady_clock::now();
    unsigned threads = std::clamp(std::thread::hardware_concurrency() / 2, 1u, 8u);
    struct Hit {
        uintptr_t at;
        const char* kind;
    };
    std::vector<std::vector<Hit>> found(threads);
    std::atomic<size_t> total{0}, decoded{0};
    std::atomic<bool> enough{false};
    auto work = [&](unsigned t) {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        ZydisDecoder dec;
        ZydisDecoderInit(&dec, ZYDIS_MACHINE_MODE_LONG_64, ZYDIS_STACK_WIDTH_64);
        size_t mine = 0;
        for (size_t i = t; i < count && !enough.load(std::memory_order_relaxed) && !core::Stopping(); i += threads) {
            uintptr_t b = m.base + table[i].BeginAddress, e = m.base + table[i].EndAddress;
            if (e <= b || e - b > 0x1000000 || e > m.base + m.size)
                continue;
            const uint8_t* p = reinterpret_cast<const uint8_t*>(b);
            size_t off = 0, len = e - b;
            ZydisDecodedInstruction ins;
            ZydisDecodedOperand ops[ZYDIS_MAX_OPERAND_COUNT];
            while (off < len) {
                if (!ZYAN_SUCCESS(ZydisDecoderDecodeFull(&dec, p + off, len - off, &ins, ops))) {
                    off++;
                    continue;
                }
                mine++;
                uint64_t tgt;
                const char* kind;
                if (RefOf(ins, ops, b + off, tgt, kind) && tgt >= target && tgt < uint64_t(target) + size) {
                    found[t].push_back({b + off, kind});
                    if (total.fetch_add(1) + 1 >= maxResults)
                        enough = true;
                }
                off += ins.length;
            }
        }
        decoded += mine;
    };
    // the title's .text is image memory: checked once, then read directly
    Pe pe = ReadPe(m.base);
    for (const auto& s : pe.sections)
        if (Executable(s) && !ImageReadable(m.base + s.VirtualAddress, SecSize(s)))
            throw std::runtime_error("title section " + SecName(s) + " not readable");
    std::vector<std::thread> pool;
    for (unsigned t = 0; t < threads; t++)
        pool.emplace_back(work, t);
    for (auto& th : pool)
        th.join();
    std::vector<Hit> all;
    for (auto& v : found)
        all.insert(all.end(), v.begin(), v.end());
    std::sort(all.begin(), all.end(), [](const Hit& a, const Hit& b) { return a.at < b.at; });
    if (all.size() > maxResults)
        all.resize(maxResults);
    Dis dis;
    Namer namer;
    json arr = json::array();
    for (const Hit& h : all) {
        uint8_t code[15];
        std::string text = "?";
        ZydisDecodedInstruction ins;
        ZydisDecodedOperand ops[ZYDIS_MAX_OPERAND_COUNT];
        if (Read(h.at, code, sizeof(code)) && dis.Decode(code, sizeof(code), ins, ops))
            text = dis.Text(ins, ops, h.at);
        json r{{"address", namer(h.at)}, {"kind", h.kind}, {"text", text}};
        if (uintptr_t f = FunctionStart(h.at))
            r["function"] = namer(f);
        arr.push_back(r);
    }
    double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    return {{"target", namer(target)},
            {"size", size},
            {"xrefs", arr},
            {"count", arr.size()},
            {"truncated", enough.load()},
            {"functions_scanned", count},
            {"instructions_decoded", decoded.load()},
            {"ms", int(ms)},
            {"note", "direct refs only (relative branches, RIP-relative operands); indirect calls through "
                     "__guard_dispatch_icall / vtables are not resolved"}};
}

// Live executable sections of the title vs the pristine image: what the host, other mods and Skyline changed.
json PatchDiff(size_t maxRanges) {
    Module m = RequireModule("title");
    if (!g_pristine.Open())
        throw std::runtime_error("pristine image not readable (" + core::Narrow(core::Host()->titlePath) + ")");
    maxRanges = std::clamp<size_t>(maxRanges, 1, 2000);
    Pe pe = ReadPe(m.base);
    struct Range {
        uint32_t rva, len;
    };
    std::vector<Range> ranges;
    size_t bytesDiff = 0, bytesCompared = 0;
    constexpr size_t kChunk = 4 << 20;
    std::vector<uint8_t> file(kChunk);
    for (const auto& s : pe.sections) {
        if (!Executable(s))
            continue;
        uintptr_t start = m.base + s.VirtualAddress;
        size_t size = SecSize(s);
        if (!ImageReadable(start, size))
            continue;
        for (size_t off = 0; off < size; off += kChunk) {
            size_t n = std::min(kChunk, size - off);
            if (!g_pristine.ReadRva(uint32_t(s.VirtualAddress + off), file.data(), n))
                throw std::runtime_error("reading the pristine image failed at " + Hex(s.VirtualAddress + off));
            const uint8_t* live = reinterpret_cast<const uint8_t*>(start + off);
            bytesCompared += n;
            if (memcmp(live, file.data(), n) == 0)
                continue;
            for (size_t i = 0; i < n; i++) {
                if (live[i] == file[i])
                    continue;
                bytesDiff++;
                uint32_t rva = uint32_t(s.VirtualAddress + off + i);
                if (!ranges.empty() && rva <= ranges.back().rva + ranges.back().len + 8)
                    ranges.back().len = rva - ranges.back().rva + 1;
                else
                    ranges.push_back({rva, 1});
            }
        }
    }
    Dis dis;
    Namer namer;
    json arr = json::array();
    for (size_t i = 0; i < ranges.size() && i < maxRanges; i++) {
        const Range& r = ranges[i];
        uintptr_t at = m.base + r.rva;
        size_t show = std::min<size_t>(r.len, 32);
        uint8_t liveB[32], fileB[32];
        Read(at, liveB, show);
        g_pristine.ReadRva(r.rva, fileB, show);
        json e{{"address", namer(at)}, {"length", r.len}, {"live", HexBytes(liveB, show)},
               {"pristine", HexBytes(fileB, show)}};
        uint8_t code[15];
        ZydisDecodedInstruction ins;
        ZydisDecodedOperand ops[ZYDIS_MAX_OPERAND_COUNT];
        if (Read(at, code, sizeof(code)) && dis.Decode(code, sizeof(code), ins, ops)) {
            e["live_instruction"] = dis.Text(ins, ops, at);
            uint64_t tgt;
            const char* kind;
            if (RefOf(ins, ops, at, tgt, kind) && (kind == std::string("jmp") || kind == std::string("call"))) {
                const Module* tm = namer.Find(uintptr_t(tgt));
                e["redirects_to"] = namer(uintptr_t(tgt));
                e["redirect_owner"] = tm ? (tm->title ? "title" : tm->name) : "private memory (runtime thunk/relay)";
            }
        }
        if (uintptr_t f = FunctionStart(at)) {
            e["function"] = namer(f);
            e["at_function_entry"] = f == at;
        }
        arr.push_back(e);
    }
    return {{"pristine_file", core::Narrow(core::Host()->titlePath)},
            {"relocation_delta", Hex(uint64_t(g_pristine.Delta()))},
            {"bytes_compared", bytesCompared},
            {"bytes_different", bytesDiff},
            {"ranges_total", ranges.size()},
            {"ranges", arr},
            {"truncated", ranges.size() > arr.size()}};
}

// ------------------------------------------------------------- threads
// Each thread is suspended only long enough for GetThreadContext (nothing allocates while it is suspended: it
// may hold the heap or loader lock). Its stack is then read with ReadProcessMemory and scanned for return
// addresses (a qword into a module, right after a call instruction): a heuristic call chain, newest first,
// meant for "where is this thread blocked". False positives are possible; RIP is exact.
#ifdef __linux__
json Threads(size_t, size_t) {  // a thread's registers need ptrace from outside the process
    throw std::runtime_error("threads: not available on PengVIn");
}
#else
static bool LooksLikeReturn(uintptr_t q) {
    uint8_t b[8];
    if (!Read(q - 8, b, 8))
        return false;
    auto ff2 = [&](int at) { return b[at] == 0xFF && ((b[at + 1] >> 3) & 7) == 2; };
    if (b[3] == 0xE8)  // call rel32
        return true;
    if (ff2(6) && (b[7] >> 6) == 3)  // call reg
        return true;
    if (ff2(2) && (b[3] & 0xC7) == 0x05)  // call [rip+disp32]
        return true;
    if (ff2(5) && (b[6] >> 6) == 1)  // call [reg+disp8]
        return true;
    if (ff2(4) && (b[5] >> 6) == 1 && (b[5] & 7) == 4)  // call [reg+sib+disp8]
        return true;
    if (ff2(2) && (b[3] >> 6) == 2)  // call [reg+disp32]
        return true;
    if (ff2(6) && (b[7] >> 6) == 0 && (b[7] & 7) != 4 && (b[7] & 7) != 5)  // call [reg]
        return true;
    return false;
}

json Threads(size_t maxFrames, size_t stackBytes) {
    struct T {
        DWORD tid;
        bool ok;
        DWORD suspendErr;
        uint64_t rip, rsp, rbp;
    };
    std::vector<T> ts;
    {
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
        if (snap == INVALID_HANDLE_VALUE)
            throw std::runtime_error("thread snapshot failed");
        THREADENTRY32 te{sizeof(te)};
        for (BOOL more = Thread32First(snap, &te); more; more = Thread32Next(snap, &te))
            if (te.th32OwnerProcessID == GetCurrentProcessId())
                ts.push_back({te.th32ThreadID, false, 0, 0, 0, 0});
        CloseHandle(snap);
    }
    const DWORD self = GetCurrentThreadId();
    for (auto& t : ts) {  // no allocation in this loop
        if (t.tid == self)
            continue;
        HANDLE h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, t.tid);
        if (!h) {
            t.suspendErr = GetLastError();
            continue;
        }
        alignas(16) CONTEXT ctx;
        memset(&ctx, 0, sizeof(ctx));
        ctx.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
        if (SuspendThread(h) != DWORD(-1)) {
            t.ok = GetThreadContext(h, &ctx) != 0;
            ResumeThread(h);
            t.rip = ctx.Rip, t.rsp = ctx.Rsp, t.rbp = ctx.Rbp;
        } else {
            t.suspendErr = GetLastError();
        }
        CloseHandle(h);
    }

    using GetDescFn = HRESULT(WINAPI*)(HANDLE, PWSTR*);
    auto getDesc = reinterpret_cast<GetDescFn>(
        reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "GetThreadDescription")));
    Namer name;
    json out = json::array();
    for (const auto& t : ts) {
        json j{{"tid", t.tid}};
        if (t.tid == self)
            j["note"] = "this MCP thread";
        if (HANDLE h = OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, t.tid)) {
            PWSTR d = nullptr;
            if (getDesc && SUCCEEDED(getDesc(h, &d)) && d) {
                if (*d)
                    j["name"] = core::Narrow(d);
                LocalFree(d);
            }
            CloseHandle(h);
        }
        if (!t.ok) {
            if (t.tid != self)
                j["error"] = "could not suspend/read context (error " + std::to_string(t.suspendErr) + ")";
            out.push_back(j);
            continue;
        }
        j["rip"] = name(t.rip);
        j["rsp"] = Hex(t.rsp);
        MEMORY_BASIC_INFORMATION mbi{};
        std::vector<uint64_t> stack;
        if (VirtualQuery(reinterpret_cast<void*>(t.rsp), &mbi, sizeof(mbi))) {
            uintptr_t end = uintptr_t(mbi.BaseAddress) + mbi.RegionSize;
            size_t n = std::min<size_t>(stackBytes, end - (t.rsp & ~7ull)) / 8;
            stack.resize(n);
            if (n && !Read(t.rsp & ~7ull, stack.data(), n * 8))
                stack.clear();
        }
        json frames = json::array();
        for (size_t i = 0; i < stack.size() && frames.size() < maxFrames; i++) {
            uint64_t q = stack[i];
            if (!name.Find(q) || !LooksLikeReturn(q))
                continue;
            frames.push_back({{"sp", "rsp+" + Hex(i * 8)}, {"ret", name(q)}});
        }
        j["stack_scan"] = frames;
        out.push_back(j);
    }
    return {{"threads", out},
            {"note", "rip is exact; stack_scan lists return-address candidates found on the stack (newest first), "
                     "a heuristic: stale entries from earlier calls can appear"}};
}

#endif

}  // namespace probe
