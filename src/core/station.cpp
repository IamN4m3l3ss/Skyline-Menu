#include "core/station.h"

#include "core/core.h"
#include "core/probe.h"

#include <windows.h>

#include <atomic>
#include <cstring>
#include <vector>

namespace station {
namespace {

// Title RVAs (build b99f876b74d4a77f), byte-checked against the live image before any call (2026-12-14: all five
// match VISE's signatures, pristine and live).
constexpr uint32_t kManagerGlobal = 0xAB5CDF8;  // radio manager (audRadioAudioEntity*)
constexpr uint32_t kNativeLock = 0xAAD44E0;     // the lock every native handler takes
struct Fn {
    const char* name;
    uint32_t rva;
    const char* bytes;
};
const Fn kFns[] = {
    {"station alloc", 0x4F97130, "BA 10 00 00 00 E9 36 50 E0 FF"},  // (size): mov edx,16; jmp allocator
    {"station ctor", 0x1984410, "41 56 56 57 53 48 83 EC 38 C5 F8 29 74 24 20 48 89 D7 48 89 CE E8"},  // (st, desc)
    {"station init", 0x242ECB0, "41 57 41 56 41 54 56 57 55 53 48 81 EC 80 00 00 00 C5 F9 7F 7C 24 70 C5"},  // (st)
    {"lock", 0x4B40, "41 57 41 56 56 57 55 53 48 83 EC 28 8B 69 1C"},                        // (lock)
    {"unlock", 0x4D9DAB0, "48 8B 01 FF 49 10 75 2A 49 B8 00 00 00 00 FF FF"},               // (lock)
};
constexpr uint32_t kSlot = 20;           // WKTT (key 0x8AA15692 on 2026-12-14)
constexpr uint32_t kStockCount = 141, kStockUnlocked = 22;
constexpr size_t kTable = 0x40, kCount = 0x840, kUnlocked = 0x964;
constexpr size_t kStationSize = 0x660, kMeta = 0x360, kDescHead = 80;
// The station's settings record is variable-length (read in the title 2026-12-14 after the 22:01 crash: the station
// init's parser title+0xF3D620): 0x3C-byte head, u32 n1 at +0x3C, n1 x 12 bytes from +0x40; then u32 n2, n2 x 8
// bytes from align4(+4); then u32 n3, n3 x 12 bytes from align4(+4); the parser stores the total as the size. The
// v1/v2 blocks copied only 80 bytes, so the init read our text entry pointers as list counts (crashes 20:32-22:01).
constexpr size_t kDescMax = 0x1FC0;

// Our block: one page that is never freed (the game keeps the descriptor pointer for the life of the process, past
// any core unload). A reloaded core finds it again through the slot's station +0x360.
struct Block {
    char magic[8];         // "SKYRADIO"
    uintptr_t original;    // the stock station that was in the slot
    uintptr_t ours;        // our station object
    uint32_t slot;
    uint32_t key;
    uint32_t version;  // 3: the whole record + text entry (kText*), four pages; 2/0: older cores' blocks (unused)
    uint8_t pad[28];
    alignas(16) uint8_t desc[kDescMax];  // at +0x40: the whole settings record
};
static_assert(offsetof(Block, desc) == 0x40);

constexpr uint32_t kBlockVersion = 3;
// Text entry after the record (RW): {vtable, text}, the vtable, 8 string buffers used in turn (an old
// pointer stays valid for 7 more labels). Code in the second page (RX). Entry protocol read in the title
// (2026-12-14, caller title+0x375D280): entry->vtable[1](entry, 0, record) -> bool, text pointer at record +0x18;
// VISE (MIT) game_ui.cpp TextEntry does the same.
constexpr size_t kTextEntry = 0x2000, kTextNext = 0x2010, kTextVtable = 0x2100, kTextBufs = 0x2200, kTextBufSize = 0x100;
constexpr int kTextBufCount = 8;
constexpr size_t kCode = 0x3000, kBlockSize = 0x4000;
static_assert(kTextBufs + 8 * kTextBufSize <= kCode && sizeof(Block) <= kTextEntry);
// vtable[1]: mov rax,[rcx+8]; test rax,rax; jz f; test r8,r8; jz f; mov [r8+0x18],rax; mov al,1; ret; f: xor eax,eax; ret
const uint8_t kGetCode[] = {0x48, 0x8B, 0x41, 0x08, 0x48, 0x85, 0xC0, 0x74, 0x0C, 0x4D, 0x85, 0xC0, 0x74, 0x07,
                            0x49, 0x89, 0x40, 0x18, 0xB0, 0x01, 0xC3, 0x31, 0xC0, 0xC3};
const uint8_t kFalseCode[] = {0x31, 0xC0, 0xC3};  // the other slots: xor eax,eax; ret
// The text lookup (table*, hash, exact, out) -> entry*; 32 bytes: VISE's 16-byte prologue alone matches 1148 times in
// .text, 24+ bytes once (pristine, 2026-12-14).
constexpr uint32_t kTextLookup = 0x37580D0;
// Name by swapping (2026-12-14 22:1x): answering the lookup with our own entry left the wheel's label blank (owner),
// though the game's own name entries are the same simple class (vtable title+0x6501A20: +8 text pointer; WKTT's two
// entries found live). The real lookup also stores the pack handle the entry came from in its 4th argument, which the
// label object keeps and checks; ours didn't. So the real lookup runs, and the WKTT entry it finds (through the
// game's locked wrapper title+0xC3F5D0(handle*, hash, out) with the pack handle the wheel passed) gets our text
// pointer; the original goes back when the station comes out. Record in the block: entry, original text.
constexpr uint32_t kLookupLocked = 0xC3F5D0, kSimpleTextVtable = 0x6501A20;
const char kLookupLockedBytes[] =  // unique in .text with the rip/call displacements masked (pristine, 22:2x)
    "41 56 56 57 53 48 83 EC 28 4C 8D 35 ?? ?? ?? ?? 48 89 CB 4C 89 C6 89 D7 4C 89 F1 E8 ?? ?? ?? ?? 48 89 D9 89 FA "
    "45 31 C0 49 89 F1 E8";
constexpr size_t kSwapEntry = 0x2040, kSwapOriginal = 0x2048;
using LookupFn = uintptr_t(__fastcall*)(uint64_t* handle, uint32_t hash, void* out);
const char kTextLookupBytes[] =
    "41 57 41 56 41 55 41 54 56 57 55 53 48 83 EC 78 C5 F9 7F 74 24 60 4C 89 CE 44 89 C5 89 D3 48 89";

using AllocFn = void*(__fastcall*)(size_t);
using CtorFn = void(__fastcall*)(void*, void*);
using InitFn = void(__fastcall*)(void*);
using LockFn = void(__fastcall*)(void*);

int g_checked = 0;  // 0 not yet, 1 ok, -1 failed
std::string g_why;
uintptr_t g_base = 0;

template <class T>
bool Rd(uintptr_t a, T& v) {
    return probe::Read(a, &v, sizeof v);
}

uintptr_t Manager() {
    uintptr_t m = 0;
    return g_base && Rd(g_base + kManagerGlobal, m) ? m : 0;
}

// The slot's station, if it is ours: its block.
Block* OurBlock(uintptr_t m) {
    uintptr_t st = 0, meta = 0;
    if (!m || !Rd(m + kTable + kSlot * 8, st) || !st || !Rd(st + kMeta, meta) || !meta)
        return nullptr;
    uintptr_t page = meta & ~uintptr_t(0xFFF);
    char magic[8] = {};
    if (meta != page + 0x40 || !probe::Read(page, magic, 8) || std::memcmp(magic, "SKYRADIO", 8) != 0)
        return nullptr;
    auto* b = reinterpret_cast<Block*>(page);
    return b->ours == st ? b : nullptr;
}

// The stock layout VISE documented, read back before every write.
bool LayoutOk(uintptr_t m, std::string& why) {
    uint32_t count = 0, unlocked = 0;
    if (!Rd(m + kCount, count) || !Rd(m + kUnlocked, unlocked)) {
        why = "radio manager unreadable";
        return false;
    }
    if (count != kStockCount || unlocked != kStockUnlocked) {
        why = "station table is not the stock layout (count " + std::to_string(count) + ", unlocked " +
              std::to_string(unlocked) + ")";
        return false;
    }
    return true;
}

// Hot path state for the hook handler (set on the script thread by Key()).
std::atomic<uint32_t> g_watchKey{0};      // our station's key (also while not published, for the lookup count)
std::atomic<uintptr_t> g_serveEntry{0};   // our text entry while published, else 0
std::atomic<bool> g_nameOn{true};         // menu "Station Name"
std::atomic<uint64_t> g_lookups{0}, g_served{0};
std::atomic<uint64_t> g_packHandle{0};  // the pack handle the last lookup of our key came with
int32_t g_textSlot = -1;
bool g_textHooked = false;

bool OnTextLookup(void*, const SkyPreCallRegs* r, uint64_t* ret) {
    uint32_t k = g_watchKey.load(std::memory_order_relaxed);
    if (!k || uint32_t(r->rdx) != k)
        return false;
    g_lookups.fetch_add(1, std::memory_order_relaxed);
    uint64_t h = 0;
    if (r->rcx && probe::Read(r->rcx, &h, sizeof h) && h)
        g_packHandle.store(h, std::memory_order_relaxed);
    (void)ret;
    return false;  // the game's own lookup always runs (see kLookupLocked)
}

uintptr_t TextEntryOf(Block* b) {
    if (!b || b->version != kBlockVersion)
        return 0;
    uintptr_t e = reinterpret_cast<uintptr_t>(b) + kTextEntry;
    return reinterpret_cast<std::atomic<uintptr_t>*>(e + 8)->load(std::memory_order_acquire) ? e : 0;
}

void UpdateServe(Block* b) {
    if (b)
        g_watchKey.store(b->key, std::memory_order_relaxed);
    g_serveEntry.store(TextEntryOf(b), std::memory_order_release);
}

void Lock() { reinterpret_cast<LockFn>(g_base + kFns[3].rva)(reinterpret_cast<void*>(g_base + kNativeLock)); }
void Unlock() { reinterpret_cast<LockFn>(g_base + kFns[4].rva)(reinterpret_cast<void*>(g_base + kNativeLock)); }

}  // namespace

bool Check(std::string& why) {
    if (g_checked) {
        why = g_why;
        return g_checked > 0;
    }
    probe::Module t;
    if (!probe::Title(t)) {
        why = "title image not found";
        return false;  // try again later
    }
    g_base = t.base;
    for (const Fn& f : kFns) {
        std::vector<int> pat = probe::ParsePattern(f.bytes);
        std::vector<uint8_t> live(pat.size());
        if (!probe::Read(g_base + f.rva, live.data(), live.size())) {
            g_why = std::string(f.name) + " unreadable";
            g_checked = -1;
            break;
        }
        for (size_t i = 0; i < pat.size(); i++)
            if (pat[i] >= 0 && live[i] != uint8_t(pat[i])) {
                g_why = std::string(f.name) + " bytes differ at title+" + probe::Hex(f.rva + i);
                g_checked = -1;
                break;
            }
        if (g_checked < 0)
            break;
    }
    if (g_checked == 0)
        g_checked = 1;
    if (g_checked < 0)
        LOG_W("station: UNAVAILABLE: %s", g_why.c_str());
    why = g_why;
    return g_checked > 0;
}

// The record's size, measured as the game's parser does; 0 if unreadable or implausible.
size_t RecordSize(uintptr_t meta) {
    auto u32 = [](uintptr_t a, uint32_t& v) { return probe::Read(a, &v, 4); };
    auto align4 = [](uintptr_t a) { return (a + 3) & ~uintptr_t(3); };
    uint32_t n1 = 0, n2 = 0, n3 = 0;
    if (!u32(meta + 0x3C, n1) || n1 > 0x100)
        return 0;
    uintptr_t p = meta + 0x40 + uintptr_t(n1) * 12;
    if (!u32(p, n2) || n2 > 0x100)
        return 0;
    uintptr_t q = n2 ? align4(p + 4) + uintptr_t(n2) * 8 : p + 4;
    if (!u32(q, n3) || n3 > 0x100)
        return 0;
    uintptr_t end = n3 ? align4(q + 4) + uintptr_t(n3) * 12 : q + 4;
    return end - meta;
}

void SetNameOn(bool on) { g_nameOn = on; }

namespace {
bool WriteU64(uintptr_t a, uint64_t v) {
    SIZE_T n = 0;
    uint64_t back = 0;
    return WriteProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(a), &v, 8, &n) && n == 8 &&
           probe::Read(a, &back, 8) && back == v;
}
bool InBlock(Block* b, uintptr_t p) {
    auto base = reinterpret_cast<uintptr_t>(b);
    return p >= base + kTextBufs && p < base + kTextBufs + kTextBufCount * kTextBufSize;
}
// Put WKTT's own text back if the entry still holds one of our strings. Script thread.
void Unswap(Block* b) {
    if (!b || b->version != kBlockVersion)
        return;
    auto base = reinterpret_cast<uintptr_t>(b);
    auto& entry = *reinterpret_cast<uintptr_t*>(base + kSwapEntry);
    auto& original = *reinterpret_cast<uintptr_t*>(base + kSwapOriginal);
    if (!entry)
        return;
    uintptr_t vt = 0, text = 0;
    if (probe::Read(entry, &vt, 8) && vt == g_base + kSimpleTextVtable && probe::Read(entry + 8, &text, 8) &&
        InBlock(b, text)) {
        if (WriteU64(entry + 8, original))
            LOG_I("station: name entry %p back to the game's text", reinterpret_cast<void*>(entry));
        else
            LOG_W("station: name entry %p: write back failed", reinterpret_cast<void*>(entry));
    }
    entry = original = 0;
}
}  // namespace

bool SwapName(bool on, std::string& why) {
    Block* b = g_base ? OurBlock(Manager()) : nullptr;
    if (!b || b->version != kBlockVersion) {
        why = "not published";
        return false;
    }
    if (!on || !g_nameOn.load()) {
        Unswap(b);
        return true;
    }
    auto base = reinterpret_cast<uintptr_t>(b);
    uintptr_t ours = 0;
    probe::Read(base + kTextEntry + 8, &ours, 8);
    if (!InBlock(b, ours)) {
        why = "no label set";
        return false;
    }
    auto& entry = *reinterpret_cast<uintptr_t*>(base + kSwapEntry);
    auto& original = *reinterpret_cast<uintptr_t*>(base + kSwapOriginal);
    uintptr_t vt = 0, text = 0;
    if (entry) {  // already swapped: keep it current (a new label, or the game wrote its own back)
        if (probe::Read(entry, &vt, 8) && vt == g_base + kSimpleTextVtable && probe::Read(entry + 8, &text, 8)) {
            if (text == ours)
                return true;
            if (InBlock(b, text) || text == original)
                return WriteU64(entry + 8, ours) || (why = "write failed", false);
        }
        entry = original = 0;  // the entry is gone or reused: find it again
    }
    uint64_t handle = g_packHandle.load();
    if (!handle) {
        why = "the wheel hasn't asked for the name yet";
        return false;
    }
    static int checked = 0;  // the wrapper's bytes, once
    if (!checked) {
        std::vector<int> pat = probe::ParsePattern(kLookupLockedBytes);
        std::vector<uint8_t> live(pat.size()), shipped(pat.size());
        checked = probe::Read(g_base + kLookupLocked, live.data(), live.size()) &&
                          probe::PristineRead(g_base + kLookupLocked, shipped.data(), shipped.size())
                      ? 1
                      : -1;
        for (size_t i = 0; checked > 0 && i < pat.size(); i++)
            if (pat[i] >= 0 && (live[i] != uint8_t(pat[i]) || shipped[i] != uint8_t(pat[i])))
                checked = -1;
        LOG_I("station: name lookup wrapper title+%s %s", probe::Hex(kLookupLocked).c_str(),
              checked > 0 ? "matches" : "DIFFERS: name UNAVAILABLE");
    }
    if (checked < 0) {
        why = "the game's text lookup isn't the expected code";
        return false;
    }
    uint64_t h = handle;
    uintptr_t e = reinterpret_cast<LookupFn>(g_base + kLookupLocked)(&h, b->key, nullptr);
    if (!e || !probe::Read(e, &vt, 8) || vt != g_base + kSimpleTextVtable || !probe::Read(e + 8, &text, 8) || !text) {
        why = "the game's name entry isn't the simple kind";
        LOG_W("station: name entry %p vtable %p text %p", reinterpret_cast<void*>(e), reinterpret_cast<void*>(vt),
              reinterpret_cast<void*>(text));
        return false;
    }
    char old[32] = {};
    probe::Read(text, old, sizeof old - 1);
    entry = e;
    original = text;
    if (!WriteU64(e + 8, ours)) {
        entry = original = 0;
        why = "write failed";
        return false;
    }
    LOG_I("station: name entry %p (was \"%s\") now shows our label", reinterpret_cast<void*>(e), old);
    return true;
}

bool Published() { return g_base && OurBlock(Manager()); }

// Our record must be the 80-byte head with zeros after it, up to where its lists end.
bool Outdated() {
    Block* b = g_base ? OurBlock(Manager()) : nullptr;
    if (!b)
        return false;
    size_t size = RecordSize(reinterpret_cast<uintptr_t>(b->desc));
    if (size < kDescHead || size > kDescMax)
        return true;
    for (size_t i = kDescHead; i < size; i++)
        if (b->desc[i])
            return true;
    return false;
}

uint32_t Key() {
    Block* b = g_base ? OurBlock(Manager()) : nullptr;
    UpdateServe(b);
    return b ? b->key : 0;
}

bool HookText(std::string& why) {
    if (g_textHooked)
        return true;
    if (!Check(why))
        return false;
    const SkyHostApi* h = core::Host();
    if (!SKY_HOST_HAS(h, HookReplace) || !SKY_HOST_HAS(h, HookSetReplace)) {
        why = "the running loader has no replace hooks (restart the game for the new loader)";
        return false;
    }
    std::vector<int> pat = probe::ParsePattern(kTextLookupBytes);
    std::vector<uint8_t> want(pat.size()), live(pat.size());
    for (size_t i = 0; i < pat.size(); i++)
        want[i] = uint8_t(pat[i]);
    // The loader compares the live bytes itself; also catch a hook already ours (a reloaded core: e9 at the entry).
    char err[256] = {};
    int32_t slot = h->HookReplace(g_base + kTextLookup, want.data(), uint32_t(want.size()), "text lookup", err,
                                  sizeof err);
    if (slot < 0) {
        why = std::string("text lookup: ") + err;
        return false;
    }
    if (!h->HookSetReplace(slot, OnTextLookup, nullptr)) {
        why = "text lookup: handler not set";
        return false;
    }
    if (!probe::Read(g_base + kTextLookup, live.data(), 1) || live[0] != 0xE9) {
        why = "text lookup: no jump at the entry after hooking";
        return false;
    }
    g_textSlot = slot;
    g_textHooked = true;
    LOG_I("station: text lookup hooked (title+%s, slot %d)", probe::Hex(kTextLookup).c_str(), slot);
    return true;
}

void SetLabel(const std::string& utf8) {
    Block* b = g_base ? OurBlock(Manager()) : nullptr;
    if (!b || b->version != kBlockVersion)
        return;
    auto base = reinterpret_cast<uintptr_t>(b);
    uint32_t& next = *reinterpret_cast<uint32_t*>(base + kTextNext);
    char* buf = reinterpret_cast<char*>(base + kTextBufs + (next % kTextBufCount) * kTextBufSize);
    size_t n = 0;
    for (unsigned char c : utf8)
        if (c >= 0x20 && c != 0x7F && n < kTextBufSize - 1)
            buf[n++] = char(c);
    buf[n] = 0;
    next++;
    reinterpret_cast<std::atomic<uintptr_t>*>(base + kTextEntry + 8)
        ->store(reinterpret_cast<uintptr_t>(buf), std::memory_order_release);
    UpdateServe(b);
}

void TextStats(uint64_t& lookups, uint64_t& served) {
    lookups = g_lookups.load();
    served = g_served.load();
}

void Shutdown() {
    // The name swap stays across a core unload, as the station does: our text lives in the never-freed block, and
    // the next core finds the swap record there.
    if (g_textHooked && g_textSlot >= 0)
        core::Host()->HookSetReplace(g_textSlot, nullptr, nullptr);
    g_textHooked = false;
    g_serveEntry = 0;
}

bool Publish(std::string& why) {
    if (!Check(why))
        return false;
    uintptr_t m = Manager();
    if (!m) {
        why = "radio not set up yet";
        return false;
    }
    if (OurBlock(m)) {
        why = "already published";
        return true;
    }
    if (!LayoutOk(m, why))
        return false;
    uintptr_t original = 0, meta = 0;
    uint8_t desc[kDescHead] = {};
    if (!Rd(m + kTable + kSlot * 8, original) || !original || !Rd(original + kMeta, meta) || !meta ||
        !probe::Read(meta, desc, sizeof desc)) {
        why = "slot station unreadable";
        return false;
    }
    size_t size = RecordSize(meta);
    if (size < kDescHead || size > kDescMax) {
        why = "slot station's record has an unexpected layout (size " + std::to_string(size) + ")";
        return false;
    }
    uint32_t flags = 0, key = 0;
    std::memcpy(&flags, desc + 1, 4);
    std::memcpy(&key, desc + 8, 4);
    if (desc[0] != 0x10 || (flags & 0x3C) || !key) {  // a visible broadcast station (VISE's check)
        why = "slot " + std::to_string(kSlot) + " is not a broadcast station";
        return false;
    }
    auto* b = static_cast<Block*>(VirtualAlloc(nullptr, kBlockSize, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    if (!b) {
        why = "out of memory";
        return false;
    }
    {  // text entry: code into the second page, then read+execute only
        auto base = reinterpret_cast<uintptr_t>(b);
        auto* code = reinterpret_cast<uint8_t*>(base + kCode);
        std::memcpy(code, kGetCode, sizeof kGetCode);
        std::memcpy(code + 0x20, kFalseCode, sizeof kFalseCode);
        DWORD old = 0;
        if (!VirtualProtect(code, 0x1000, PAGE_EXECUTE_READ, &old)) {
            why = "VirtualProtect failed";
            return false;  // the pages stay (nothing points at them)
        }
        FlushInstructionCache(GetCurrentProcess(), code, 0x1000);
        auto* vt = reinterpret_cast<uintptr_t*>(base + kTextVtable);
        for (int i = 0; i < 6; i++)
            vt[i] = reinterpret_cast<uintptr_t>(code) + (i == 1 ? 0 : 0x20);
        *reinterpret_cast<uintptr_t*>(base + kTextEntry) = reinterpret_cast<uintptr_t>(vt);
        b->version = kBlockVersion;  // text pointer (+8) stays 0 until SetLabel
    }
    std::memcpy(b->magic, "SKYRADIO", 8);
    b->original = original;
    b->slot = kSlot;
    b->key = key;
    // Only the 80-byte head, the rest of the record area left zero (as the 19:23 block that worked): the init then
    // finds empty lists after the head, and the stock station's audio (WKTT) doesn't play under ours. Copying the
    // whole record (22:05) played WKTT's audio underneath (owner).
    std::memcpy(b->desc, desc, sizeof desc);
    size_t ours = RecordSize(reinterpret_cast<uintptr_t>(b->desc));
    if (ours < kDescHead || ours > kDescMax - 16) {
        why = "our record would have an unexpected layout (size " + std::to_string(ours) + ")";
        return false;  // the pages stay (nothing points at them)
    }
    size = ours;

    // All under the native lock, as VISE does (the initializer advances a shared random state, title+0xAB7EF38):
    // build the station, check the slot still holds the station we read and the layout is unchanged, then swap.
    bool swapped = false;
    Lock();
    void* st = reinterpret_cast<AllocFn>(g_base + kFns[0].rva)(kStationSize);
    if (st) {
        reinterpret_cast<CtorFn>(g_base + kFns[1].rva)(st, b->desc);
        reinterpret_cast<InitFn>(g_base + kFns[2].rva)(st);
        b->ours = reinterpret_cast<uintptr_t>(st);
        uintptr_t cur = 0;
        if (Manager() == m && LayoutOk(m, why) && Rd(m + kTable + kSlot * 8, cur) && cur == original) {
            *reinterpret_cast<uintptr_t*>(m + kTable + kSlot * 8) = b->ours;
            swapped = true;
        }
    }
    Unlock();
    if (!st) {
        why = "game allocator returned null";
        return false;  // the page stays (a few bytes): nothing points at it
    }
    if (!swapped) {
        if (why.empty())
            why = "the slot changed while building the station";
        return false;  // our station object is left unused (the game allocator owns it)
    }
    LOG_I("station: Skyline station %p in slot %u (was %p, key 0x%08X), record (%zu bytes) at %p", st, kSlot,
          reinterpret_cast<void*>(original), key, size, static_cast<void*>(b->desc));
    return true;
}

bool Restore(std::string& why) {
    if (!Check(why))
        return false;
    uintptr_t m = Manager();
    Block* b = OurBlock(m);
    if (!b) {
        why = "not published";
        return true;
    }
    Unswap(b);
    bool ok = false;
    Lock();
    uintptr_t cur = 0;
    if (Manager() == m && Rd(m + kTable + b->slot * 8, cur) && cur == b->ours) {
        *reinterpret_cast<uintptr_t*>(m + kTable + b->slot * 8) = b->original;
        g_serveEntry.store(0, std::memory_order_release);  // the stock station's name again
        ok = true;
    }
    Unlock();
    if (!ok) {
        why = "the slot changed";
        return false;
    }
    // Our station object and block stay allocated: the player's radio may still point at the station.
    LOG_I("station: slot %u back to the stock station %p", b->slot, reinterpret_cast<void*>(b->original));
    return true;
}

}  // namespace station
