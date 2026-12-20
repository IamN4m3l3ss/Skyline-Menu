#include "radio/station.h"

#include "core/core.h"
#include "game/addresses.h"
#include "game/mem.h"
#include "radio/station_icon.h"


#include <sys/mman.h>

#include <atomic>
#include <cstring>
#include <deque>
#include <vector>

namespace station {
namespace {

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
// Name by swapping (2026-12-14 22:1x): answering the lookup with our own entry left the wheel's label blank (owner),
// though the game's own name entries are the same simple class (vtable title+0x6501A20: +8 text pointer; WKTT's two
// entries found live). The real lookup also stores the pack handle the entry came from in its 4th argument, which the
// label object keeps and checks; ours didn't. So the real lookup runs, and the WKTT entry it finds (through the
// game's locked wrapper title+0xC3F5D0(handle*, hash, out) with the pack handle the wheel passed) gets our text
// pointer; the original goes back when the station comes out. Record in the block: entry, original text.
constexpr size_t kSwapEntry = 0x2040, kSwapOriginal = 0x2048, kIconAt = 0x2050;  // kIconAt: our texture
using LookupFn = uintptr_t(GAMECALL*)(uint64_t* handle, uint32_t hash, void* out);
using AllocFn = void*(GAMECALL*)(size_t);
using CtorFn = void(GAMECALL*)(void*, void*);
using InitFn = void(GAMECALL*)(void*);
using LockFn = void(GAMECALL*)(void*);

int g_checked = 0;  // 0 not yet, 1 ok, -1 failed
std::string g_why;

template <class T>
bool Rd(uintptr_t a, T& v) {
    return mem::Read(a, &v, sizeof v);
}

uintptr_t Manager() {
    uintptr_t m = 0;
    return g_checked > 0 && Rd(addr::radio_manager.at, m) ? m : 0;
}

// The slot's station, if it is ours: its block.
Block* OurBlock(uintptr_t m) {
    uintptr_t st = 0, meta = 0;
    if (!m || !Rd(m + kTable + kSlot * 8, st) || !st || !Rd(st + kMeta, meta) || !meta)
        return nullptr;
    uintptr_t page = meta & ~uintptr_t(0xFFF);
    char magic[8] = {};
    if (meta != page + 0x40 || !mem::Read(page, magic, 8) || std::memcmp(magic, "SKYRADIO", 8) != 0)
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

// The game's own lookup always runs (see SwapName); this only notes which pack the wheel asks.
void OnTextLookup(void*, host::Regs* r) {
    uint32_t k = g_watchKey.load(std::memory_order_relaxed);
    if (!k || uint32_t(r->rdx) != k)
        return;
    g_lookups.fetch_add(1, std::memory_order_relaxed);
    uint64_t h = 0;
    if (r->rcx && mem::Read(r->rcx, &h, sizeof h) && h)
        g_packHandle.store(h, std::memory_order_relaxed);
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

void Lock() { addr::lock_enter.as<LockFn>()(addr::native_lock.as<void*>()); }
void Unlock() { addr::lock_leave.as<LockFn>()(addr::native_lock.as<void*>()); }

}  // namespace

bool Check(std::string& why) {
    if (!g_checked) {
        g_checked = addr::Need({&addr::station_alloc, &addr::station_construct, &addr::station_init, &addr::lock_enter,
                                &addr::lock_leave, &addr::native_lock, &addr::radio_manager}, g_why)
                        ? 1
                        : -1;
        if (g_checked < 0)
            LOG_W("station: UNAVAILABLE: %s", g_why.c_str());
    }
    why = g_why;
    return g_checked > 0;
}

// The record's size, measured as the game's parser does; 0 if unreadable or implausible.
size_t RecordSize(uintptr_t meta) {
    auto u32 = [](uintptr_t a, uint32_t& v) { return mem::Read(a, &v, 4); };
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
    uint64_t back = 0;
    return mem::Write(a, &v, 8) && mem::Read(a, &back, 8) && back == v;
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
    if (mem::Read(entry, &vt, 8) && vt == addr::simple_text_vtable.at && mem::Read(entry + 8, &text, 8) &&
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
    Block* b = OurBlock(Manager());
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
    mem::Read(base + kTextEntry + 8, &ours, 8);
    if (!InBlock(b, ours)) {
        why = "no label set";
        return false;
    }
    auto& entry = *reinterpret_cast<uintptr_t*>(base + kSwapEntry);
    auto& original = *reinterpret_cast<uintptr_t*>(base + kSwapOriginal);
    uintptr_t vt = 0, text = 0;
    if (entry) {  // already swapped: keep it current (a new label, or the game wrote its own back)
        if (mem::Read(entry, &vt, 8) && vt == addr::simple_text_vtable.at && mem::Read(entry + 8, &text, 8)) {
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
    if (!addr::Need({&addr::text_lookup_locked, &addr::simple_text_vtable}, why))
        return false;
    uint64_t h = handle;
    uintptr_t e = addr::text_lookup_locked.as<LookupFn>()(&h, b->key, nullptr);
    if (!e || !mem::Read(e, &vt, 8) || vt != addr::simple_text_vtable.at || !mem::Read(e + 8, &text, 8) || !text) {
        why = "the game's name entry isn't the simple kind";
        LOG_W("station: name entry %p vtable %p text %p", reinterpret_cast<void*>(e), reinterpret_cast<void*>(vt),
              reinterpret_cast<void*>(text));
        return false;
    }
    char old[32] = {};
    mem::Read(text, old, sizeof old - 1);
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

bool Published() { return OurBlock(Manager()); }

// Our record must be the 80-byte head with zeros after it, up to where its lists end.
bool Outdated() {
    Block* b = OurBlock(Manager());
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
    Block* b = OurBlock(Manager());
    UpdateServe(b);
    return b ? b->key : 0;
}

bool HookText(std::string& why) {
    if (g_textHooked)
        return true;
    if (!Check(why))
        return false;
    const int32_t slot = core::Hook(addr::text_lookup, "text lookup", OnTextLookup, nullptr, why);
    if (slot < 0)
        return false;
    g_textSlot = slot;
    g_textHooked = true;
    LOG_I("station: text lookup hooked (slot %d)", slot);
    return true;
}

void SetLabel(const std::string& utf8) {
    Block* b = OurBlock(Manager());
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

// ---- the picture. The wheel asks the game for a picture by its key (title+0x4037A10 looks the texture up and wraps it
// for the menu renderer); for WKTT's we wrap our own texture, made once with the game's own routine and never released.
// After VISE (MIT) core/src/game_ui.cpp, which showed both in the running game; WKTT's picture key read from the
// station list in memory (tools/re/stationlist.py).
namespace {
constexpr uint32_t kWktt = 0x8AA15692;
constexpr uint64_t kWkttIcon = 0x1F5A153C36033D58, kOurIcon = 0x534B594C494E4531;  // ours: only so that caches can't mix them up
std::atomic<uintptr_t> g_icon{0}, g_iconShown{0};
std::atomic<uint64_t> g_iconAsked{0};
int32_t g_iconSlot = -1;
std::string g_iconWhy;

// Answers the wheel's call for WKTT's picture itself (skip): our texture, wrapped by the game's own routine.
void OnImage(void*, host::Regs* r) {
    uintptr_t tex = r->r8 == kWkttIcon ? g_iconShown.load(std::memory_order_acquire) : 0;
    if (!tex || !r->rcx || !r->rdx || !r->r9)
        return;
    uintptr_t renderer = 0;
    uint32_t flags = 0;
    alignas(16) float rect[4];
    if (!mem::Read(r->rcx + 0x18, &renderer, 8) || !renderer || !mem::Read(r->rdx + 0x10, &flags, 4) ||
        !mem::Read(r->r9, rect, sizeof rect))
        return;
    using WrapFn = uintptr_t(GAMECALL*)(uintptr_t, uintptr_t, uint32_t, uint32_t, uint32_t, uint64_t, const float*);
    uintptr_t image = addr::image_wrap.as<WrapFn>()(renderer, tex, 0, flags, 0x3FFFFF, kOurIcon, rect);
    if (!image)
        return;
    g_iconAsked.fetch_add(1, std::memory_order_relaxed);
    r->rax = image;
    r->skip = 1;
}

std::deque<uintptr_t> g_covers;  // script thread: textures of the last songs

uintptr_t MakeTexture(const std::vector<uint8_t>& px);
uintptr_t MakeIcon() {  // the S logo (station_icon.h)
    std::vector<uint8_t> px;
    px.reserve(kIconSize * kIconSize * 4);
    for (size_t i = 0; i + 1 < sizeof kIconRuns; i += 2)
        for (int n = kIconRuns[i]; n; n--)
            px.insert(px.end(), kIconColours[kIconRuns[i + 1]], kIconColours[kIconRuns[i + 1]] + 4);
    return MakeTexture(px);
}
uintptr_t MakeTexture(const std::vector<uint8_t>& px) {  // kIconSize squared RGBA; we are its first holder
    if (px.size() != kIconSize * kIconSize * 4)
        return 0;
    struct Desc {  // the game reads 14 bytes
        uint16_t width, height, mips = 1;
        uint8_t kind = 1, format = 0x1C /* RGBA8 */, a = 0xFF, b = 0, c = 1, d = 0, e = 0, f = 0, pad[2] = {};
    } desc{uint16_t(kIconSize), uint16_t(kIconSize)};
    static_assert(sizeof(Desc) == 16);
    struct Source {
        const void* pixels;
        uint64_t size, zero[3] = {};
    } source{px.data(), px.size()};
    alignas(16) uint8_t extra[0x30] = {};
    using CreateFn = void*(GAMECALL*)(uint64_t, const Desc*, uint32_t, uint32_t, const Source*, uint32_t, uint8_t, void*,
                                        uint64_t, void*);
    Lock();
    void* t = addr::texture_create.as<CreateFn>()(0, &desc, 0, 2, &source, 8, 0, extra, 0, nullptr);
    Unlock();
    return reinterpret_cast<uintptr_t>(t);
}
}  // namespace

bool ShowIcon(std::string& why) {
    Block* b = OurBlock(Manager());
    if (!b || b->version != kBlockVersion || b->key != kWktt) {
        g_iconShown.store(0, std::memory_order_release);
        return true;
    }
    if (g_iconShown.load(std::memory_order_relaxed))
        return true;
    if (!g_iconWhy.empty()) {
        why = g_iconWhy;
        return false;
    }
    auto fail = [&](std::string w) {
        why = g_iconWhy = std::move(w);
        return false;
    };
    if (std::string w; !addr::Need({&addr::image_resolve, &addr::image_wrap, &addr::texture_create, &addr::texture_release}, w))
        return fail(w);
    if (g_iconSlot < 0) {
        std::string w;
        const int32_t slot = core::Hook(addr::image_resolve, "menu picture", OnImage, nullptr, w);
        if (slot < 0)
            return fail(w);
        g_iconSlot = slot;
    }
    auto& kept = *reinterpret_cast<uintptr_t*>(reinterpret_cast<uintptr_t>(b) + kIconAt);  // made by a core before this one
    if (!g_icon)
        g_icon = kept ? kept : MakeIcon();
    if (!g_icon)
        return fail("the game made no texture");
    kept = g_icon;
    g_iconShown.store(g_icon, std::memory_order_release);
    LOG_I("station: picture ready (texture %p, hook slot %d)", reinterpret_cast<void*>(g_icon.load()), g_iconSlot);
    return true;
}

bool SetCover(const std::vector<uint8_t>& px) {
    if (!g_iconShown.load(std::memory_order_relaxed))
        return false;
    uintptr_t t = px.empty() ? 0 : MakeTexture(px);
    g_iconShown.store(t ? t : g_icon.load(), std::memory_order_release);
    if (t)
        g_covers.push_back(t);
    // An old one is let go four songs later, so never while the wheel is just being given it; pictures already handed
    // out hold it themselves.
    while (g_covers.size() > 4) {
        Lock();
        addr::texture_release.as<void(GAMECALL*)(uintptr_t)>()(g_covers.front());
        Unlock();
        g_covers.pop_front();
    }
    return true;
}

uint64_t IconAsked() { return g_iconAsked.load(std::memory_order_relaxed); }

void Shutdown() {
    g_iconShown.store(0, std::memory_order_release);
    core::Unhook(g_iconSlot);  // waits until the handler isn't running
    // The name swap stays across a core unload, as the station does: our text lives in the never-freed block, and
    // the next core finds the swap record there.
    core::Unhook(g_textSlot);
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
        !mem::Read(meta, desc, sizeof desc)) {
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
    void* mapped = mmap(nullptr, kBlockSize, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);  // never unmapped
    auto* b = mapped == MAP_FAILED ? nullptr : static_cast<Block*>(mapped);
    if (!b) {
        why = "out of memory";
        return false;
    }
    {  // text entry: code into the second page, then read+execute only
        auto base = reinterpret_cast<uintptr_t>(b);
        auto* code = reinterpret_cast<uint8_t*>(base + kCode);
        std::memcpy(code, kGetCode, sizeof kGetCode);
        std::memcpy(code + 0x20, kFalseCode, sizeof kFalseCode);
        if (mprotect(code, 0x1000, PROT_READ | PROT_EXEC) != 0) {
            why = "mprotect failed";
            return false;  // the pages stay (nothing points at them)
        }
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
    void* st = addr::station_alloc.as<AllocFn>()(kStationSize);
    if (st) {
        addr::station_construct.as<CtorFn>()(st, b->desc);
        addr::station_init.as<InitFn>()(st);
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
        g_serveEntry.store(0, std::memory_order_release);  // the stock station's name and picture again
        g_iconShown.store(0, std::memory_order_release);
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
