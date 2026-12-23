#include "radio/station.h"

#include "core/core.h"
#include "game/addresses.h"
#include "game/mem.h"
#include "radio/station_icon.h"


#include <sys/mman.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <deque>
#include <mutex>
#include <vector>

namespace station {
namespace {

constexpr uint32_t kSlot = 20;           // WKTT (key 0x8AA15692 on 2026-12-14): where older cores put ours instead
// A station of our own since 2026-12-22, inserted after the unlocked ones (custom-radio / desktop-radio do the same; facts
// only, both GPL): a copy of a music station (its songs run into each other: a steady stream the audio tap writes over;
// WKTT's talk clips left gaps), with its own key. Its name and picture come from the radio manager's row of a station
// that is never on the wheel (rows: manager +0x8, count u16 +0x10, 0x18 bytes: station key, label text key, picture
// key), lent to our key while ours is in.
// The station ours is copied from: one 100-minute track (song 0x2028FD, 6009 s, voice +0xD8), no idents (2026-12-21;
// was VCRR 0xA7E557A1, 26 songs + DJ + ads: their overlapping clips carried our music twice).
constexpr uint32_t kTemplate = 0x2D31AB60;
constexpr uint32_t kDonor = 0xFD094486;     // the row older cores (block v3) lent; given back when such a block goes
constexpr uint32_t kOurKey = 0x534B5953;    // "SKYS": the station, and (v4) its own name-table row and label key
constexpr uint64_t kOurPicture = 0x534B594C494E4531;  // our row's picture key (answered by the image hook)
// Name table: rows at manager +0x8, count u16 +0x10, room u16 +0x12; 0x18 bytes each {station key, label key, picture key,
// 8 bytes 0}. Since v4 ours is a row of its own (custom-radio adds one the same way, facts only): other radio mods'
// stations and rows stay untouched, and nothing of the game's is renamed.
constexpr size_t kRows = 0x8, kRowCount = 0x10, kRowRoom = 0x12, kRowSize = 0x18, kChanged = 0x978;  // kChanged: 1 = list changed
constexpr uint32_t kStockCount = 141, kStockUnlocked = 22, kTableMax = 256;  // the list holds at most 256 (+0x40..+0x840)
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
    uint32_t label;    // own station (key kOurKey): the lent row's label text key
    uint64_t icon;     // and its picture key
    uintptr_t row;     // and the row
    uint8_t pad[4];
    alignas(16) uint8_t desc[kDescMax];  // at +0x40: the whole settings record
};
static_assert(offsetof(Block, desc) == 0x40 && offsetof(Block, row) == 0x30);

constexpr uint32_t kBlockVersion = 6;  // 6, 5: picture alias in the file index (taken out, 2026-12-22); 4: own name row + name entry; 3: lent a row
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

// A station's block, if the station is ours.
Block* BlockOf(uintptr_t st) {
    uintptr_t meta = 0;
    if (!st || !Rd(st + kMeta, meta) || !meta)
        return nullptr;
    uintptr_t page = meta & ~uintptr_t(0xFFF);
    char magic[8] = {};
    if (meta != page + 0x40 || !mem::Read(page, magic, 8) || std::memcmp(magic, "SKYRADIO", 8) != 0)
        return nullptr;
    auto* b = reinterpret_cast<Block*>(page);
    return b->ours == st ? b : nullptr;
}

// Our station in the table (own entry, or an older core's in WKTT's slot): its block.
Block* OurBlock(uintptr_t m) {
    static std::atomic<uint32_t> hint{kSlot};
    uint32_t n = 0;
    if (!m || !Rd(m + kCount, n) || !n || n > kTableMax)
        return nullptr;
    uintptr_t st = 0;
    if (uint32_t h = hint.load(std::memory_order_relaxed); h < n && Rd(m + kTable + h * 8, st))
        if (Block* b = BlockOf(st))
            return b;
    uintptr_t table[kTableMax];
    if (!mem::Read(m + kTable, table, n * 8))
        return nullptr;
    for (uint32_t i = 0; i < n; i++)
        if (Block* b = BlockOf(table[i])) {
            hint = i;
            return b;
        }
    return nullptr;
}

// The layout VISE documented, read back before every write.
bool LayoutOk(uintptr_t m, std::string& why) {
    uint32_t count = 0, unlocked = 0;
    if (!Rd(m + kCount, count) || !Rd(m + kUnlocked, unlocked)) {
        why = "radio manager unreadable";
        return false;
    }
    // The stock stations, plus any other radio mods added (they go after the unlocked ones too), with room for ours.
    if (count < kStockCount || count + 1 > kTableMax || unlocked < kStockUnlocked || unlocked > count) {
        why = "station table has an unexpected layout (count " + std::to_string(count) + ", unlocked " +
              std::to_string(unlocked) + ")";
        return false;
    }
    return true;
}

// Hot path state for the hook handler (set on the script thread by Key()).
std::atomic<uint32_t> g_watchKey{0};      // our station's key (also while not published, for the lookup count)
std::atomic<uintptr_t> g_serveEntry{0};   // our text entry while published, else 0
std::atomic<uintptr_t> g_nameEntry{0};    // v4: our name entry while published and named, else 0
constexpr uint32_t kWkttLabel = 0x8AA15692;  // WKTT's label key: its lookup runs in place of ours
std::atomic<bool> g_nameOn{true};         // menu "Station Name"
std::atomic<uint64_t> g_lookups{0}, g_served{0};
std::atomic<uint64_t> g_packHandle{0};  // the pack handle the last lookup of our key came with
int32_t g_textSlot = -1;
bool g_textHooked = false;

// The game's own lookup always runs (see SwapName); this only notes which pack the wheel asks.
// ---- the song and artist lines (2026-12-20). The wheel script asks _FIND_ENTITY_RADIO_SONG_TEXT / _ARTIST_TEXT for the
// player's vehicle and looks the keys up through title+0x375D280 (entry->vtable[1] gives the text; no pack handle is
// handed back there). Our station has no track, so both answered 0 (text trace: key 0 from the wheel). While the
// player's radio is on our station, hooks on their work answer two keys of ours, and the text lookup answers those with
// entries of the game's simple class (vtable title+0x6501A20: +8 text) whose text is the song's title / artist.
constexpr uint32_t kSongKey = 0x5C1A5E01, kArtistKey = 0x5C1A5E02;
constexpr size_t kSongEntry = 0x2A00, kArtistEntry = 0x2A10, kLineNext = 0x2A20, kSongBufs = 0x2B00, kArtistBufs = 0x2D00;
// v4: the entry the wheel gets for our label key: the game's simple text class {vtable title+0x6501A20, text}.
constexpr size_t kNameEntry = 0x2A30;
static_assert(kNameEntry >= kLineNext + 4 && kNameEntry + 16 <= kSongBufs);
static_assert(kSongBufs >= kTextBufs + kTextBufCount * kTextBufSize && kArtistBufs + 2 * kTextBufSize <= kCode);
std::atomic<uintptr_t> g_lineBlock{0};  // our block while the lines are answered (0: never)
std::atomic<uint64_t> g_vehLo{0}, g_vehHi{0};  // the player's vehicle (script thread writes)
std::atomic<uint64_t> g_linesAsked{0};
int32_t g_songSlot = -1, g_artistSlot = -1;

uintptr_t LineEntry(uintptr_t b, uint32_t key) { return b + (key == kSongKey ? kSongEntry : kArtistEntry); }

// On the script thread, inside the native (its lock held). user = our key for this line.
void OnLineText(void* user, host::Regs* r) {
    const uintptr_t b = g_lineBlock.load(std::memory_order_acquire);
    if (!b || !r->rcx)
        return;
    uint64_t h[2] = {};
    if (!mem::Read(r->rcx, h, sizeof h) || h[0] != g_vehLo.load(std::memory_order_relaxed) ||
        h[1] != g_vehHi.load(std::memory_order_relaxed))
        return;
    uintptr_t m = 0, text = 0;
    if (!Rd(addr::radio_manager.at, m) || !m)  // the station-hash routine reads it unchecked
        return;
    uint32_t hash = 0;
    addr::player_station_hash.as<void(GAMECALL*)(uint32_t*)>()(&hash);
    const uint32_t key = uint32_t(reinterpret_cast<uintptr_t>(user));
    if (hash != reinterpret_cast<const Block*>(b)->key || !Rd(LineEntry(b, key) + 8, text) || !text)
        return;
    g_linesAsked.fetch_add(1, std::memory_order_relaxed);
    r->rax = key;
    r->skip = 1;
}

#if SKYLINE_DEV
// Text trace (dev tool text_trace): every key looked up, by caller, while it runs. Fixed table, no allocation in the hook.
struct TraceRow {
    uint32_t key;
    uint64_t ret, handle, count;
    uint64_t up[3];  // the next game-code return addresses on the stack (scan, may include stale slots)
};
std::atomic<bool> g_trace{false};
std::mutex g_traceMu;
TraceRow g_rows[1024];
size_t g_rowCount = 0;
uint64_t g_traceDropped = 0;
void TraceLookup(const host::Regs* r) {
    uint64_t ret = 0, handle = 0, up[3] = {};
    mem::Read(r->rsp, &ret, 8);
    if (r->rcx)
        mem::Read(r->rcx, &handle, 8);
    uint64_t stack[64] = {};
    if (mem::Read(r->rsp + 8, stack, sizeof stack)) {
        const uint64_t lo = core::TitleBase() + 0x1000, hi = core::TitleBase() + 0x5B00000;  // .text (95.2 MB)
        size_t n = 0;
        for (uint64_t v : stack)
            if (v >= lo && v < hi && n < 3)
                up[n++] = v;
    }
    std::lock_guard lk(g_traceMu);
    for (size_t i = 0; i < g_rowCount; ++i)
        if (g_rows[i].key == uint32_t(r->rdx) && g_rows[i].ret == ret && g_rows[i].up[0] == up[0]) {
            g_rows[i].count++;
            return;
        }
    if (g_rowCount == std::size(g_rows))
        return void(g_traceDropped++);
    g_rows[g_rowCount++] = {uint32_t(r->rdx), ret, handle, 1, {up[0], up[1], up[2]}};
}
#endif

void OnTextLookup(void*, host::Regs* r) {
#if SKYLINE_DEV
    if (g_trace.load(std::memory_order_relaxed))
        TraceLookup(r);
#endif
    if (const uint32_t asked = uint32_t(r->rdx); (asked == kSongKey || asked == kArtistKey) && !r->r9) {
        const uintptr_t b = g_lineBlock.load(std::memory_order_acquire);
        uintptr_t vt = 0, text = 0;
        if (b && Rd(LineEntry(b, asked), vt) && vt == addr::simple_text_vtable.at && Rd(LineEntry(b, asked) + 8, text) && text) {
            r->rax = LineEntry(b, asked);
            r->skip = 1;
        }
        return;
    }
    uint32_t k = g_watchKey.load(std::memory_order_relaxed);
    if (!k || uint32_t(r->rdx) != k)
        return;
    g_lookups.fetch_add(1, std::memory_order_relaxed);
    uint64_t h = 0;
    if (r->rcx && mem::Read(r->rcx, &h, sizeof h) && h)
        g_packHandle.store(h, std::memory_order_relaxed);
    // v4: our own label. The real lookup runs for WKTT's label with the same arguments, so it writes what it writes (the
    // pack handle the wheel's label object keeps and checks: answering alone left the name blank, 2026-12-14); the wheel
    // then gets our entry of the same simple class. (Nubston Radio Manager hands over its name the same way.)
    const uintptr_t name = g_nameEntry.load(std::memory_order_acquire);
    if (!name)
        return;
    using RealFn = uintptr_t(GAMECALL*)(uintptr_t, uint32_t, uint64_t, uint64_t);
    const uintptr_t real = addr::text_lookup.as<RealFn>()(r->rcx, kWkttLabel, r->r8, r->r9);  // through our hook again: passes
    uintptr_t vt = 0;
    if (!real || !Rd(real, vt) || vt != addr::simple_text_vtable.at)
        return;  // not the kind we can stand in for: the game answers (no name rather than a wrong one)
    g_served.fetch_add(1, std::memory_order_relaxed);
    r->rax = name;
    r->skip = 1;
}

uintptr_t TextEntryOf(Block* b) {
    if (!b || b->version != kBlockVersion)
        return 0;
    uintptr_t e = reinterpret_cast<uintptr_t>(b) + kTextEntry;
    return reinterpret_cast<std::atomic<uintptr_t>*>(e + 8)->load(std::memory_order_acquire) ? e : 0;
}

void UpdateServe(Block* b) {
    if (b)
        g_watchKey.store(b->key == kOurKey ? b->label : b->key, std::memory_order_relaxed);
    g_serveEntry.store(TextEntryOf(b), std::memory_order_release);
    uintptr_t name = 0, text = 0;
    if (b && b->version == kBlockVersion && addr::simple_text_vtable.at) {
        name = reinterpret_cast<uintptr_t>(b) + kNameEntry;
        if (!Rd(name + 8, text) || !text)
            name = 0;
    }
    g_nameEntry.store(name, std::memory_order_release);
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
    if (!on || !g_nameOn.load() || b->row == 0) {  // v4 (no lent row): the name is served, nothing of the game's swapped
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
    uintptr_t e = addr::text_lookup_locked.as<LookupFn>()(&h, b->key == kOurKey ? b->label : b->key, nullptr);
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
// Full record: the station's lists stay, so the game streams the stock station's audio for it (2026-12-22: written
// over with ours through the audio tap, apu.cpp). Head only: empty lists, silent (the stock audio doesn't play).
static std::atomic<bool> g_fullRecord{false};
void SetFullRecord(bool on) { g_fullRecord = on; }

bool Outdated() {
    Block* b = OurBlock(Manager());
    if (!b)
        return false;
    size_t size = RecordSize(reinterpret_cast<uintptr_t>(b->desc));
    if (size < kDescHead || size > kDescMax || b->key != kOurKey)  // an older core's (in WKTT's slot)
        return true;
    if (b->version != kBlockVersion)  // v3: lent the donor's row
        return true;
    if (g_fullRecord.load()) {  // ours: one song, empty n2 / n3 (0x54 bytes); else an older copy
        uint32_t n1 = 0, n2 = 1, n3 = 1;
        std::memcpy(&n1, b->desc + 0x3C, 4);
        if (n1 == 0 || n1 > 0x100)
            return true;
        std::memcpy(&n2, b->desc + 0x40 + n1 * 12, 4);
        std::memcpy(&n3, b->desc + 0x44 + n1 * 12, 4);
        if (n2 != 0 || n3 != 0)
            return true;
        uintptr_t meta = 0;  // copied from another template station (an older core's VCRR copy)
        uint32_t tplKey = 0, tplTrack = 0, ourTrack = 0;
        std::memcpy(&ourTrack, b->desc + 0x40, 4);
        if (b->original && mem::Read(b->original + kMeta, &meta, 8) && meta && mem::Read(meta + 8, &tplKey, 4) &&
            mem::Read(meta + 0x40, &tplTrack, 4))
            return tplKey != kTemplate || tplTrack != ourTrack;
        return false;
    }
    bool tail = false;  // head only: nothing after the head
    for (size_t i = kDescHead; i < size && !tail; i++)
        tail = b->desc[i] != 0;
    return tail;
}

uintptr_t Object() {
    Block* b = OurBlock(Manager());
    return b ? b->ours : 0;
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
        if (c >= 0x20 && c != 0x7F && c != '~' && n < kTextBufSize - 1)  // ~ starts the game's markup
            buf[n++] = char(c);
    buf[n] = 0;
    next++;
    reinterpret_cast<std::atomic<uintptr_t>*>(base + kTextEntry + 8)
        ->store(reinterpret_cast<uintptr_t>(buf), std::memory_order_release);
    if (addr::simple_text_vtable.at) {
        *reinterpret_cast<uintptr_t*>(base + kNameEntry) = addr::simple_text_vtable.at;
        reinterpret_cast<std::atomic<uintptr_t>*>(base + kNameEntry + 8)
            ->store(reinterpret_cast<uintptr_t>(buf), std::memory_order_release);
    }
    UpdateServe(b);
}

void TextStats(uint64_t& lookups, uint64_t& served) {
    lookups = g_lookups.load();
    served = g_served.load();
}

uint64_t WkttPicture(uintptr_t m);

// ---- the picture's size (2026-12-22). The wheel's picture element takes its size from title+0x15BE960 (out float[2], key):
// key -> the game's file index -> the file's texture slot; loaded: its width and height, else 0 x 0, and a 0 x 0 picture is
// never drawn (traced live: called 20 times for our key with the wheel open, and image_resolve never). For our key we pass
// WKTT's picture key on (rdx rewritten): the game answers with that picture's size, and the image hook below draws ours.
// Nothing is written into the game's data: an alias in the file index (the first way) was also read by the streaming code
// (title+0x3E42470 asks for our key too), and the game crashed in its streaming lists while it was there.
namespace {
std::atomic<uint64_t> g_sizeAs{0};  // WKTT's picture key
int32_t g_sizeSlot = -1;
}  // namespace
void OnImageSize(void*, host::Regs* r);

// ---- the picture. The wheel asks the game for a picture by its key (title+0x4037A10 looks the texture up and wraps it
// for the menu renderer); for WKTT's we wrap our own texture, made once with the game's own routine and never released.
// After VISE (MIT) core/src/game_ui.cpp, which showed both in the running game; WKTT's picture key read from the
// station list in memory (tools/re/stationlist.py).
namespace {
constexpr uint32_t kWktt = 0x8AA15692;
constexpr uint64_t kWkttIcon = 0x1F5A153C36033D58, kOurIcon = 0x534B594C494E4531;  // ours: only so that caches can't mix them up
std::atomic<uintptr_t> g_icon{0}, g_iconShown{0};
std::atomic<uint64_t> g_iconKey{0};  // the lent row's picture key
std::atomic<uint64_t> g_iconAsked{0};
int32_t g_iconSlot = -1;
std::string g_iconWhy;

// Answers the wheel's call for WKTT's picture itself (skip): our texture, wrapped by the game's own routine.
void OnImage(void*, host::Regs* r) {
    const uint64_t want = g_iconKey.load(std::memory_order_relaxed);
    uintptr_t tex = want && r->r8 == want ? g_iconShown.load(std::memory_order_acquire) : 0;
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

void OnImageSize(void*, host::Regs* r) {
    const uint64_t as = g_sizeAs.load(std::memory_order_relaxed), want = g_iconKey.load(std::memory_order_relaxed);
    if (as && want && r->rdx == want && g_iconShown.load(std::memory_order_relaxed))
        r->rdx = as;
}

bool ShowIcon(std::string& why) {
    Block* b = OurBlock(Manager());
    if (!b || b->version != kBlockVersion || b->key != kOurKey || !b->icon) {
        g_iconShown.store(0, std::memory_order_release);
        return true;
    }
    g_iconKey.store(b->icon, std::memory_order_relaxed);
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
    if (const uint64_t wp = WkttPicture(Manager()))
        g_sizeAs.store(wp, std::memory_order_relaxed);
    if (g_sizeSlot < 0) {
        std::string w;
        if (!addr::Need({&addr::image_size}, w) || (g_sizeSlot = core::Hook(addr::image_size, "picture size", OnImageSize, nullptr, w)) < 0)
            return fail(w);
    }
    auto& kept = *reinterpret_cast<uintptr_t*>(reinterpret_cast<uintptr_t>(b) + kIconAt);  // made by a core before this one
    if (!g_icon)
        g_icon = kept ? kept : MakeIcon();
    if (!g_icon)
        return fail("the game made no texture");
    kept = g_icon;
    g_iconShown.store(g_icon, std::memory_order_release);
    LOG_I("station: picture ready (texture %p, hook slots %d / %d, size of %016llX)", reinterpret_cast<void*>(g_icon.load()), g_iconSlot,
          g_sizeSlot, (unsigned long long)g_sizeAs.load());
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

#if SKYLINE_DEV
// Index trace (dev tool index_trace): who looks a key up in the game's file index (file_index_find_locked), with the
// next game return addresses. Pre-call hook, only while tracing; reads only.
std::atomic<uint64_t> g_ixKey{0};
std::mutex g_ixMu;
struct IxRow {
    uint64_t ret, up[4], count;
} g_ix[64];
size_t g_ixN = 0;
std::atomic<uint64_t> g_ixAll{0};
int32_t g_ixSlot = -1;
void OnIndexFind(void*, host::Regs* r) {
    g_ixAll++;
    if (r->rcx != g_ixKey.load(std::memory_order_relaxed))
        return;
    uint64_t ret = 0, up[4] = {}, stack[48] = {};
    mem::Read(r->rsp, &ret, 8);
    if (mem::Read(r->rsp + 8, stack, sizeof stack)) {
        const uint64_t lo = core::TitleBase() + 0x1000, hi = core::TitleBase() + 0x5B00000;
        size_t n = 0;
        for (uint64_t v : stack)
            if (v >= lo && v < hi && n < 4)
                up[n++] = v;
    }
    std::lock_guard lk(g_ixMu);
    for (size_t i = 0; i < g_ixN; ++i)
        if (g_ix[i].ret == ret && g_ix[i].up[0] == up[0]) {
            g_ix[i].count++;
            return;
        }
    if (g_ixN < std::size(g_ix))
        g_ix[g_ixN++] = {ret, {up[0], up[1], up[2], up[3]}, 1};
}
std::string IndexTrace(uint64_t key, bool start) {
    if (start) {
        if (g_ixSlot < 0) {
            std::string why;
            g_ixSlot = core::Hook(addr::file_index_find_locked, "file index lookup (trace)", OnIndexFind, nullptr, why);
            if (g_ixSlot < 0)
                return "not hooked: " + why;
        }
        std::lock_guard lk(g_ixMu);
        g_ixN = 0, g_ixAll = 0;
        g_ixKey.store(key ? key : g_iconKey.load());
        char t[96];
        std::snprintf(t, sizeof t, "tracing lookups of %016llX", (unsigned long long)g_ixKey.load());
        return t;
    }
    core::Unhook(g_ixSlot);
    std::lock_guard lk(g_ixMu);
    const uint64_t b = core::TitleBase();
    auto rel = [b](uint64_t v) { return (unsigned long long)(v ? v - b : 0); };
    std::string out = std::to_string(g_ixAll.load()) + " lookups in all, " + std::to_string(g_ixN) + " callers of the key\n";
    for (size_t i = 0; i < g_ixN; ++i) {
        char line[200];
        std::snprintf(line, sizeof line, "x%llu ret title+0x%llX up 0x%llX 0x%llX 0x%llX 0x%llX\n", (unsigned long long)g_ix[i].count,
                      rel(g_ix[i].ret), rel(g_ix[i].up[0]), rel(g_ix[i].up[1]), rel(g_ix[i].up[2]), rel(g_ix[i].up[3]));
        out += line;
    }
    return out;
}

std::string TextTrace(bool start) {
    if (start) {
        std::lock_guard lk(g_traceMu);
        g_rowCount = 0, g_traceDropped = 0;
        g_trace.store(true);
        return "tracing";
    }
    g_trace.store(false);
    std::vector<TraceRow> rows;
    uint64_t dropped;
    {
        std::lock_guard lk(g_traceMu);
        rows.assign(g_rows, g_rows + g_rowCount), dropped = g_traceDropped;
    }
    std::string out = std::to_string(rows.size()) + " key/caller pairs (" + std::to_string(dropped) + " dropped)\n";
    const bool canResolve = addr::text_lookup_locked.at && addr::simple_text_vtable.at;
    for (const TraceRow& t : rows) {  // script thread (tools call this through script::Run)
        char line[512], text[96] = {};
        uintptr_t e = 0, vt = 0, p = 0;
        if (canResolve && t.handle) {
            uint64_t h = t.handle;
            e = addr::text_lookup_locked.as<LookupFn>()(&h, t.key, nullptr);
            if (e && mem::Read(e, &vt, 8) && vt == addr::simple_text_vtable.at && mem::Read(e + 8, &p, 8) && p)
                mem::Read(p, text, sizeof text - 1);
        }
        for (char& c : text)
            if (c && (c < 0x20 || c == '"'))
                c = '?';
        const uint64_t b = core::TitleBase();
        auto rel = [b](uint64_t v) { return (unsigned long long)(v ? v - b : 0); };
        snprintf(line, sizeof line, "%08X x%llu from title+0x%llX < 0x%llX < 0x%llX < 0x%llX entry %s \"%s\"\n", t.key,
                 (unsigned long long)t.count, rel(t.ret), rel(t.up[0]), rel(t.up[1]), rel(t.up[2]),
                 !e ? "none" : vt == addr::simple_text_vtable.at ? "simple" : "other", text);
        out += line;
    }
    return out;
}
#endif

bool HookLines(std::string& why) {
    if (g_songSlot >= 0 && g_artistSlot >= 0)
        return true;
    if (!Check(why) || !addr::Need({&addr::radio_song_text, &addr::radio_artist_text, &addr::player_station_hash,
                                    &addr::radio_manager, &addr::simple_text_vtable},
                                   why))
        return false;
    if (g_songSlot < 0)
        g_songSlot = core::Hook(addr::radio_song_text, "radio song text", OnLineText,
                                reinterpret_cast<void*>(uintptr_t(kSongKey)), why);
    if (g_songSlot >= 0 && g_artistSlot < 0)
        g_artistSlot = core::Hook(addr::radio_artist_text, "radio artist text", OnLineText,
                                  reinterpret_cast<void*>(uintptr_t(kArtistKey)), why);
    if (g_songSlot < 0 || g_artistSlot < 0)
        return false;
    LOG_I("station: song and artist lines hooked (slots %d, %d)", g_songSlot, g_artistSlot);
    return true;
}

void SetPlayerVehicle(uint64_t lo, uint64_t hi) {
    g_vehLo.store(lo, std::memory_order_relaxed);
    g_vehHi.store(hi, std::memory_order_relaxed);
}

void SetLines(const std::string& title, const std::string& artist) {
    Block* b = OurBlock(Manager());
    if (!b || b->version != kBlockVersion || g_songSlot < 0 || g_artistSlot < 0 || !addr::simple_text_vtable.at) {
        g_lineBlock.store(0, std::memory_order_release);
        return;
    }
    const auto base = reinterpret_cast<uintptr_t>(b);
    uint32_t& next = *reinterpret_cast<uint32_t*>(base + kLineNext);
    next++;  // the other of two buffers: a pointer handed out a moment ago stays valid
    auto put = [&](size_t entry, size_t bufs, const std::string& utf8) {
        char* buf = reinterpret_cast<char*>(base + bufs + (next % 2) * kTextBufSize);
        size_t n = 0;
        for (unsigned char c : utf8)
            if (c >= 0x20 && c != 0x7F && c != '~' && n < kTextBufSize - 1)  // ~ starts the game's markup
                buf[n++] = char(c);
        buf[n] = 0;
        *reinterpret_cast<uintptr_t*>(base + entry) = addr::simple_text_vtable.at;
        reinterpret_cast<std::atomic<uintptr_t>*>(base + entry + 8)->store(reinterpret_cast<uintptr_t>(buf), std::memory_order_release);
    };
    put(kSongEntry, kSongBufs, title);
    put(kArtistEntry, kArtistBufs, artist);
    g_lineBlock.store(base, std::memory_order_release);
}

uint64_t LinesAsked() { return g_linesAsked.load(std::memory_order_relaxed); }

void Shutdown() {
    g_lineBlock.store(0, std::memory_order_release);
    core::Unhook(g_songSlot);
    core::Unhook(g_artistSlot);
    g_iconShown.store(0, std::memory_order_release);
    core::Unhook(g_iconSlot);  // waits until the handler isn't running
    core::Unhook(g_sizeSlot);
    // The name swap stays across a core unload, as the station does: our text lives in the never-freed block, and
    // the next core finds the swap record there.
    core::Unhook(g_textSlot);
    g_textHooked = false;
    g_serveEntry = 0;
}

// WKTT's picture key, from its row in the name table.
uint64_t WkttPicture(uintptr_t m) {
    uintptr_t rows = 0;
    uint16_t n = 0;
    if (!Rd(m + kRows, rows) || !rows || !Rd(m + kRowCount, n) || n > 1024)
        return 0;
    for (uint16_t i = 0; i < n; i++) {
        uint32_t key = 0;
        uint64_t pic = 0;
        if (Rd(rows + i * kRowSize, key) && key == 0x8AA15692 && Rd(rows + i * kRowSize + 8, pic))
            return pic;
    }
    return 0;
}

// Our row in the name table (native lock held): added at the end, in a bigger table from the game's allocator when it is
// full (the old one stays: the game or another mod may still read it). An existing row of ours is brought up to date.
bool AddRow(uintptr_t m, uint32_t label, uint64_t icon, std::string& why) {
    uintptr_t rows = 0;
    uint16_t n = 0, room = 0;
    if (!Rd(m + kRows, rows) || !rows || !Rd(m + kRowCount, n) || !Rd(m + kRowRoom, room) || !n || room < n || n > 1024)
        return why = "station name table unreadable", false;
    uint8_t row[kRowSize] = {};
    std::memcpy(row, &kOurKey, 4), std::memcpy(row + 4, &label, 4), std::memcpy(row + 8, &icon, 8);
    for (uint16_t i = 0; i < n; i++) {
        uint32_t key = 0;
        if (Rd(rows + i * kRowSize, key) && key == kOurKey)
            return mem::Write(rows + i * kRowSize, row, sizeof row) || (why = "name row write failed", false);
    }
    if (room > n) {
        if (!mem::Write(rows + n * kRowSize, row, sizeof row))
            return why = "name row write failed", false;
        *reinterpret_cast<uint16_t*>(m + kRowCount) = uint16_t(n + 1);
        return true;
    }
    const uint16_t bigger = uint16_t(n + 8);
    auto* t = static_cast<uint8_t*>(addr::station_alloc.as<AllocFn>()(size_t(bigger) * kRowSize));
    if (!t)
        return why = "no memory for a bigger name table", false;
    std::memset(t, 0, size_t(bigger) * kRowSize);
    if (!mem::Read(rows, t, size_t(n) * kRowSize))
        return why = "station name table unreadable", false;
    std::memcpy(t + size_t(n) * kRowSize, row, sizeof row);
    *reinterpret_cast<uintptr_t*>(m + kRows) = reinterpret_cast<uintptr_t>(t);
    *reinterpret_cast<uint16_t*>(m + kRowRoom) = bigger;
    *reinterpret_cast<uint16_t*>(m + kRowCount) = uint16_t(n + 1);
    LOG_I("station: name table moved to %p (%u rows, room for %u)", static_cast<void*>(t), n + 1, bigger);
    return true;
}
// Takes our row out again (native lock held); the rows after it move up.
void RemoveRow(uintptr_t m) {
    uintptr_t rows = 0;
    uint16_t n = 0;
    if (!Rd(m + kRows, rows) || !rows || !Rd(m + kRowCount, n) || !n || n > 1024)
        return;
    for (uint16_t i = 0; i < n; i++) {
        uint32_t key = 0;
        if (!Rd(rows + i * kRowSize, key) || key != kOurKey)
            continue;
        auto* t = reinterpret_cast<uint8_t*>(rows);
        std::memmove(t + i * kRowSize, t + (i + 1) * kRowSize, size_t(n - i - 1) * kRowSize);
        std::memset(t + (n - 1) * kRowSize, 0, kRowSize);
        *reinterpret_cast<uint16_t*>(m + kRowCount) = uint16_t(n - 1);
        return;
    }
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
    uint32_t count = 0, unlocked = 0;
    uintptr_t table[kTableMax] = {};
    if (!Rd(m + kCount, count) || !Rd(m + kUnlocked, unlocked) || !mem::Read(m + kTable, table, count * 8)) {
        why = "station table unreadable";
        return false;
    }
    // The template (on the wheel), the highest wheel order, and our key free.
    uintptr_t tpl = 0, meta = 0;
    uint32_t maxOrder = 0;
    for (uint32_t i = 0; i < count; i++) {
        uintptr_t md = 0;
        uint32_t key = 0, order = 0;
        if (!table[i] || !Rd(table[i] + kMeta, md) || !md || !Rd(md + 8, key) || !Rd(md + 12, order)) {
            why = "station " + std::to_string(i) + " unreadable";
            return false;
        }
        if (key == kOurKey) {
            why = "our key is taken by station " + std::to_string(i);
            return false;
        }
        if (i < unlocked) {
            maxOrder = std::max(maxOrder, order);
            if (key == kTemplate)
                tpl = table[i], meta = md;
        }
    }
    if (!tpl) {
        why = "the template station is not on the wheel";
        return false;
    }
    {  // the name table must be readable before anything is built
        uintptr_t rows = 0;
        uint16_t n = 0, room = 0;
        if (!Rd(m + kRows, rows) || !rows || !Rd(m + kRowCount, n) || !Rd(m + kRowRoom, room) || !n || room < n || n > 1024) {
            why = "station name table unreadable";
            return false;
        }
    }
    if (!addr::Need({&addr::simple_text_vtable, &addr::text_lookup}, why))
        return false;
    const uint32_t label = kOurKey;
    // Our own picture key: the wheel learns its size from the size hook (OnImageSize) and gets the picture from OnImage.
    const uint64_t icon = kOurPicture;
    uint8_t desc[kDescHead] = {};
    if (!mem::Read(meta, desc, sizeof desc)) {
        why = "the template station's record is unreadable";
        return false;
    }
    size_t size = RecordSize(meta);
    if (size < kDescHead || size > kDescMax) {
        why = "the template station's record has an unexpected layout (size " + std::to_string(size) + ")";
        return false;
    }
    uint32_t flags = 0;
    std::memcpy(&flags, desc + 1, 4);
    if (desc[0] != 0x10 || (flags & 0x3C)) {  // a visible broadcast station (VISE's check)
        why = "the template station is not a visible broadcast station";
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
    b->original = tpl;
    b->key = kOurKey;
    b->label = label, b->icon = icon, b->row = 0;  // v4: no lent row
    // Full record: the template's track streams for ours (written over through the audio tap). Head only: silent.
    std::memcpy(b->desc, desc, sizeof desc);
    if (g_fullRecord.load() && !mem::Read(meta, b->desc, size)) {
        why = "the template station's record is unreadable";
        return false;  // the pages stay (nothing points at them)
    }
    if (g_fullRecord.load()) {
        // Songs only: no DJ links (n2), no ads / jingles (n3) (2026-12-22, owner's "one long track"; with ONE song the
        // game played nothing at all, 23:58). Layout as RecordSize reads it.
        uint32_t n1 = 0, zero = 0;
        std::memcpy(&n1, b->desc + 0x3C, 4);
        const size_t lists = 0x40 + size_t(n1) * 12;
        std::memset(b->desc + lists, 0, kDescMax - lists);
        std::memcpy(b->desc + lists, &zero, 4);      // n2
        std::memcpy(b->desc + lists + 4, &zero, 4);  // n3
        size = lists + 8;
    }
    const uint32_t key = kOurKey, order = maxOrder + 1000, ourFlags = flags & ~0x3Cu;
    std::memcpy(b->desc + 1, &ourFlags, 4);
    std::memcpy(b->desc + 8, &key, 4);
    std::memcpy(b->desc + 12, &order, 4);
    size_t ours = RecordSize(reinterpret_cast<uintptr_t>(b->desc));
    if (ours < kDescHead || ours > kDescMax - 16 || (g_fullRecord.load() && ours != size)) {
        why = "our record would have an unexpected layout (size " + std::to_string(ours) + ")";
        return false;  // the pages stay (nothing points at them)
    }
    size = ours;

    // All under the native lock, as VISE does (the initializer advances a shared random state, title+0xAB7EF38):
    // build the station, check nothing changed while we read, then insert it after the unlocked stations (only hidden
    // stations move up one) and lend it the row.
    bool inserted = false;
    Lock();
    void* st = addr::station_alloc.as<AllocFn>()(kStationSize);
    if (st) {
        addr::station_construct.as<CtorFn>()(st, b->desc);
        addr::station_init.as<InitFn>()(st);
        b->ours = reinterpret_cast<uintptr_t>(st);
        uint32_t c2 = 0, u2 = 0;
        uintptr_t now[kTableMax] = {};
        if (Manager() == m && Rd(m + kCount, c2) && c2 == count && Rd(m + kUnlocked, u2) && u2 == unlocked &&
            mem::Read(m + kTable, now, count * 8) && std::memcmp(now, table, count * 8) == 0) {
            if (!AddRow(m, label, icon, why)) {
                // nothing written to the list yet
            } else {
                auto* t = reinterpret_cast<uintptr_t*>(m + kTable);
                for (uint32_t i = count; i > unlocked; i--)
                    t[i] = t[i - 1];
                t[unlocked] = b->ours;
                *reinterpret_cast<uint32_t*>(m + kCount) = count + 1;
                *reinterpret_cast<uint32_t*>(m + kUnlocked) = unlocked + 1;
                *reinterpret_cast<uint8_t*>(m + kChanged) = 1;
                b->slot = unlocked;
                inserted = true;
            }
        } else {
            why = "the station list changed while building the station";
        }
    }
    Unlock();
    if (!st) {
        why = "game allocator returned null";
        return false;  // the page stays (a few bytes): nothing points at it
    }
    if (!inserted)
        return false;  // our station object is left unused (the game allocator owns it)
    LOG_I("station: Skyline Station %p at %u (wheel %u -> %u, %u stations, %u added by other mods), copy of %08X %p, key 0x%08X, "
          "own name row (label 0x%08X, picture 0x%016llX), record %zu bytes",
          st, unlocked, unlocked, unlocked + 1, count + 1, count - kStockCount, kTemplate, reinterpret_cast<void*>(tpl), kOurKey,
          label, (unsigned long long)icon, size);
    return true;
}

// A station unlocked after ours (a Waink QR code, a save applied late) can leave ours past the unlocked ones, off the wheel:
// it goes back to the end of the unlocked ones. True when it moved.
bool KeepOnWheel() {
    const uintptr_t m = Manager();
    Block* b = OurBlock(m);
    if (!b || b->key != kOurKey)
        return false;
    bool moved = false;
    uint32_t at = 0, count = 0, unlocked = 0;
    Lock();
    if (Manager() == m && Rd(m + kCount, count) && Rd(m + kUnlocked, unlocked) && count <= kTableMax && unlocked < count) {
        auto* t = reinterpret_cast<uintptr_t*>(m + kTable);
        for (at = 0; at < count && t[at] != b->ours; at++) {
        }
        if (at < count && at >= unlocked) {
            for (uint32_t i = at; i > unlocked; i--)
                t[i] = t[i - 1];
            t[unlocked] = b->ours;
            *reinterpret_cast<uint32_t*>(m + kUnlocked) = unlocked + 1;
            *reinterpret_cast<uint8_t*>(m + kChanged) = 1;
            b->slot = unlocked;
            moved = true;
        }
    }
    Unlock();
    if (moved)
        LOG_I("station: ours was at %u, past the %u unlocked stations (one unlocked after ours?): back on the wheel at %u", at,
              unlocked, unlocked);
    return moved;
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
    uint32_t count = 0, unlocked = 0;
    uintptr_t cur = 0;
    if (Manager() == m && b->key != kOurKey) {  // an older core's: back into WKTT's slot
        if (Rd(m + kTable + b->slot * 8, cur) && cur == b->ours) {
            *reinterpret_cast<uintptr_t*>(m + kTable + b->slot * 8) = b->original;
            ok = true;
        }
    } else if (Manager() == m && Rd(m + kCount, count) && count > 1 && count <= kTableMax && Rd(m + kUnlocked, unlocked)) {
        auto* t = reinterpret_cast<uintptr_t*>(m + kTable);
        uint32_t at = count;
        for (uint32_t i = 0; i < count; i++)
            if (t[i] == b->ours)
                at = i;
        if (at < count) {
            for (uint32_t i = at; i + 1 < count; i++)
                t[i] = t[i + 1];
            t[count - 1] = 0;
            *reinterpret_cast<uint32_t*>(m + kCount) = count - 1;
            if (at < unlocked)
                *reinterpret_cast<uint32_t*>(m + kUnlocked) = unlocked - 1;
            uint32_t rowKey = 0;
            if (b->row && Rd(b->row, rowKey) && rowKey == kOurKey)  // v3: the lent row back to its station
                *reinterpret_cast<uint32_t*>(b->row) = kDonor;
            if (!b->row)
                RemoveRow(m);
            *reinterpret_cast<uint8_t*>(m + kChanged) = 1;
            ok = true;
        }
    }
    if (ok) {
        g_serveEntry.store(0, std::memory_order_release);  // the stock station's name and picture again
        g_nameEntry.store(0, std::memory_order_release);
        g_lineBlock.store(0, std::memory_order_release);
        g_iconShown.store(0, std::memory_order_release);
    }
    Unlock();
    if (!ok) {
        why = "our station is no longer in the list";
        return false;
    }
    // Our station object and block stay allocated: the player's radio may still point at the station.
    LOG_I("station: Skyline Station %p taken out of the list", reinterpret_cast<void*>(b->ours));
    return true;
}

}  // namespace station
