#include "features/wardrobe.h"

#include "core/core.h"
#include "game/addresses.h"
#include "game/calls.h"
#include "game/native_list.h"
#include "game/probe.h"
#include "game/title.h"
#include "menu/menu.h"
#include "menu/pages.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace features {

// Pieces go on the live ped through the game's own MetaPed loader, the path Kerosene (MIT, ACDevkit) metaped.cpp
// documents (credit there to nvianin, GitHub issue #1); every routine byte-checked here (2026-12-14, 32 bytes each,
// unique in the pristine image, see kWr):
//   BuildItemKey(u8 key[12], item, gender, pack) -> key; key[0..3] == item when the body has that piece; key[10] = 0x0F
//   (every LOD). IsResident(key) -> bool. Request(out, key, 0, aligned float pos[4], Delegate*, Delegate*) with empty
//   delegates (out == key: taken). Then INVENTORY::_APPLY_INVENTORY_ITEM_TO_PED(ped, key 0-7, key 8-11, true): handler
//   read offline (title+0x3EB8F90): key checked (title+0x369730), ped resolved and null-checked, equip result checked.
//   Taking off: RemoveMetaPedItem title+0x19E50C0(ecs, item, 0) (Kerosene removeItem). PED::_REMOVE_OUTFIT_KIT_FROM_PED
//   is not used: it left pieces on (2026-12-14). Keys for pieces the builder doesn't know are written by hand (WrKey).
// Worn pieces: MetaPed object = title+0xFE83B0(ecs [ped+0x9C]); components: count +0x160, blocks of 3 at +0x168,
// entry (i%3)*0x28, entry+0 definition (+0x50 item, +0x54 category = joaat of its name), entry+8 a record holding the
// record (it does NOT hold the piece's key on this build, read live). Outfits: see Costumes().
// Not saved: the game dresses the character again from the wardrobe on interiors, cutscenes and respawns.
using WrKeyFn = uint8_t*(__fastcall*)(uint8_t*, uint32_t, uint32_t, uint32_t);

using WrResidentFn = uint8_t(__fastcall*)(const uint8_t*);

struct WrDelegate {
    const void* ctx;
    uint64_t invoke, copy, destroy;
};

using WrRequestFn = void*(__fastcall*)(uint8_t*, const uint8_t*, uint32_t, const float*, const WrDelegate*,
                                       const WrDelegate*);

using WrResolveFn = uintptr_t(__fastcall*)(const void*);
using WrMetaFn = uintptr_t(__fastcall*)(uint32_t);

using WrRemoveItemFn = void(__fastcall*)(uint32_t, uint32_t, uint32_t);
constexpr uint32_t kPackBase = 0x44E21C90, kPackLaced = 0x1E2F0834;

struct WrPiece {
    uint32_t item, pack;
};

struct Costume {
    const char* who;  // "Jason" / "Lucia": the body the pieces are made for
    const char* name;
    std::vector<WrPiece> pieces;
};

// The game's own outfits (its outfit slots and one of its looks), pieces and states from Save Garage's research (GPL-3,
// NotHGM, engine/outfitdata.py OUTFITS; facts only). Pieces for Jason's body and Lucia's are different items. Rows
// marked tested there were worn on a PS5 from a save; the rest are the game's data, not tested.
static const std::vector<Costume>& Costumes() {
    static const std::vector<Costume> c = {
        {"Jason", "Mascot", {{0xB6F2DA7A, kPackBase}, {0xECD49679, kPackBase}, {0x6DF7E091, kPackBase},
                             {0x37D14207, kPackLaced}, {0x918A3C27, kPackBase}}},
        {"Jason", "Costume Party", {{0x72909E34, kPackBase}, {0xFC317D49, kPackBase}, {0xBDFB6B05, kPackBase},
                                    {0xB01FDA7C, kPackBase}, {0xBB95C020, kPackBase}, {0x8175868D, 0x9A169951},
                                    {0xE8B80B13, kPackBase}}},
        {"Jason", "Dirt Bike", {{0x62C270C5, kPackBase}, {0x9845448E, kPackBase}, {0x8C81E84D, kPackBase},
                                {0x7A223A03, kPackBase}, {0xEC51037D, 0x7374B376}, {0x53A416EA, 0x30F6AE8B},
                                {0x49CB59BE, kPackBase}, {0x870B4320, kPackBase}}},
        {"Jason", "Football", {{0xC392ADD1, kPackBase}, {0x844E9513, kPackBase}, {0x8B7B1911, kPackBase},
                               {0x37936B80, kPackBase}, {0x0308EDF7, kPackBase}, {0xB5AB595B, kPackLaced}}},
        {"Jason", "Jumpsuit", {{0xFE635241, kPackBase}, {0x1AD5FDEA, kPackBase}, {0x44DEC54B, kPackBase},
                               {0xF9EA65E1, kPackBase}}},
        {"Jason", "Officer XXX", {{0x7714CE5E, kPackBase}, {0xE49462F2, kPackLaced}, {0xC8D69F59, kPackBase},
                                  {0xD2933533, kPackBase}}},
        {"Jason", "Soldier", {{0x6B6E1203, 0x89D84801}, {0x404D9E19, 0x1465A09B}, {0x89174C8C, kPackBase},
                              {0x82C4094B, kPackBase}, {0x975DF912, 0xCF0F312F}, {0x54C397B0, 0xFA6FCBE5},
                              {0xA66D06E4, kPackLaced}, {0x960AC1F8, kPackBase}}},
        {"Jason", "SWAT", {{0x5599FB5B, kPackBase}, {0xF6343F87, kPackBase}, {0x7824CA27, kPackBase},
                           {0x4EFA7DCE, kPackBase}, {0xFFFC9516, 0x3B218482}, {0xC3CFB786, 0xEB7FF01D}}},
        {"Jason", "Police", {{0xC8D69F59, kPackBase}, {0x03B49E0F, 0xF4FA40F6}, {0xCF058940, kPackLaced},
                             {0xE928138C, kPackBase}, {0x24323A74, kPackBase}, {0x7714CE5E, kPackBase}}},
        {"Jason", "Diver", {{0xD28A15AB, kPackBase}, {0x8459F6C8, kPackBase}, {0xAD72FB7E, kPackBase},
                            {0x04FE4273, kPackBase}, {0xF8B8A182, kPackBase}, {0x3CA5F7B6, kPackBase},
                            {0x0211D64C, kPackBase}}},
        {"Lucia", "Bunny Pyjamas (Overnight Charges)", {{0x6539DB49, kPackBase}, {0x4F4A1246, kPackBase},
                                                        {0xEB09BC87, kPackBase}, {0x12510F45, kPackBase},
                                                        {0x0DB60FAF, kPackBase}}},
        {"Lucia", "Colossus", {{0x8175868D, 0x9A169951}, {0xBDFB6B05, kPackBase}, {0xBB95C020, kPackBase},
                               {0xB01FDA7C, kPackBase}, {0x72909E34, kPackBase}, {0x5FBC5B9F, kPackBase},
                               {0xE91B96F1, kPackBase}}},
        {"Lucia", "Dirt Bike", {{0xDBDE4A3F, 0x9C783318}, {0x83CAB552, kPackBase}, {0x1B3F8F56, kPackBase},
                                {0x57083A58, kPackBase}, {0x18B2F3A2, 0x64FD3727}, {0xD047460F, kPackBase},
                                {0x7E7B7381, kPackBase}, {0xEA8316AE, kPackBase}}},
        {"Lucia", "Lingerie", {{0x3EFA68A5, kPackBase}, {0x270B4A67, kPackBase}}},
        {"Lucia", "Stripper", {{0x5FBC5B9F, kPackBase}, {0xF00D49E6, kPackBase}, {0x5981B546, kPackBase},
                               {0xFE941CCF, kPackBase}, {0x11A1BDCF, kPackBase}, {0x8F0F8625, kPackBase}}},
        {"Lucia", "Jumpsuit", {{0x4F4A1246, kPackBase}, {0x245E8B26, kPackBase}, {0x06ACD848, kPackBase},
                               {0xF402DE5F, kPackBase}, {0xDB6FFE03, kPackBase}}},
        {"Lucia", "Coming Home", {{0xF0DED209, 0x8B3A54BC}, {0xE99AEAD9, kPackBase}, {0x024729FC, kPackBase},
                                  {0xE6C064F9, kPackBase}, {0xDEF65190, kPackBase}}},
        {"Lucia", "Police", {{0x72E81543, kPackBase}, {0xA1F3E038, kPackBase}, {0x24FA27F3, kPackBase},
                             {0xBC6FEC64, kPackBase}, {0x013863AC, kPackBase}, {0xBC3515B9, kPackBase},
                             {0xCCFFCEEF, kPackBase}}},
        {"Lucia", "Diver", {{0x74C5E395, kPackBase}, {0x115B0A2F, kPackBase}, {0x1F0413A1, kPackBase},
                            {0xF7016E22, kPackBase}, {0x6A1347BD, kPackBase}, {0xF6D46238, kPackBase}}},
    };
    return c;
}

// Clothing taken off before a costume goes on (the game adds a piece next to what is there). Body, hair, underwear,
// jewellery and bags stay. Category names after the game's settings category table (Kerosene's list); with their
// alt / proxy layers.
static const char* const kWrClothes[] = {"shirts",   "tshirts", "tanktops", "sweatshirts", "hoodies", "jackets", "coats",
                                  "vests",    "gilets",  "dress",    "costume",     "cycling", "pants",   "shorts",
                                  "skirts",   "shoes",   "boots",    "socks",       "gloves",  "hats",    "helmets",
                                  "masks",    "shades",  "goggles",  "headphones",  "bandanas", "armortorso",
                                  "armorarm", "armorleg"};

static bool WrIsClothes(uint32_t cat) {
    static std::vector<uint32_t> v;
    if (v.empty())
        for (const char* n : kWrClothes)
            for (const char* pre : {"", "alt", "proxy"})
                v.push_back(Joaat(std::string(pre) + n));
    return std::find(v.begin(), v.end(), cat) != v.end();
}

static int g_wrChecked = 0;  // script thread: 0 not yet, 1 ok, -1 failed
static std::string g_wrWhy;

static bool WrCheck(std::string& why) {
    if (!g_wrChecked) {
        bool ok = addr::Need({&addr::ped_entity, &addr::clothing_key, &addr::clothing_loaded, &addr::clothing_request,
                              &addr::metaped_object, &addr::clothing_remove}, g_wrWhy);
        if (ok && !N_APPLY_ITEM.n) {
            g_wrWhy = "clothing natives missing";
            ok = false;
        }
        g_wrChecked = ok ? 1 : -1;
        if (!ok)
            LOG_W("features: wardrobe UNAVAILABLE: %s", g_wrWhy.c_str());
    }
    why = g_wrWhy;
    return g_wrChecked > 0;
}

static uintptr_t WrPedObject(Handle ped) {
    alignas(16) uint64_t ref[2] = {ped.lo, ped.hi};
    return ped ? addr::ped_entity.as<WrResolveFn>()(ref) : 0;
}

// The gender value the game builds this body's keys with (Kerosene: model info +0x264 neither 0 nor 0xF6A70676).
static bool WrGender(uintptr_t pedObj, uint32_t& gender) {
    uint64_t mi = 0;
    uint32_t h = 0;
    if (!Rd(pedObj + 0x20, mi) || !Rd(mi + 0x264, h))
        return false;
    gender = h != 0 && h != 0xF6A70676u ? 1u : 0u;
    return true;
}

struct WrWorn {
    uint32_t item = 0, cat = 0;
    uint8_t key[12] = {};
    bool hasKey = false;
};

static bool WrReadWorn(uintptr_t pedObj, std::vector<WrWorn>& out) {
    out.clear();
    uint32_t ecs = 0;
    if (!Rd(pedObj + 0x9C, ecs))
        return false;
    uintptr_t meta = addr::metaped_object.as<WrMetaFn>()(ecs);
    uint32_t count = 0;
    if (!meta || !Rd(meta + 0x160, count) || count > 512)
        return false;
    for (uint32_t i = 0; i < count; i++) {
        uint64_t block = 0, def = 0, rec = 0;
        if (!Rd(meta + 0x168 + uint64_t(i / 3) * 8, block) || !Rd(block + (i % 3) * 0x28, def) ||
            !Rd(block + (i % 3) * 0x28 + 8, rec))
            return false;
        WrWorn w;
        if (!Rd(def + 0x50, w.item) || !Rd(def + 0x54, w.cat))
            return false;
        uint8_t buf[0x20 + 12];
        if (w.item && rec && probe::Read(rec, buf, sizeof buf))
            for (uint32_t o = 0; o <= 0x20; o += 4) {
                uint32_t it = 0;
                std::memcpy(&it, buf + o, 4);
                if (it == w.item && buf[o + 11] == 0xFF) {
                    std::memcpy(w.key, buf + o, 12);
                    w.hasKey = true;
                    break;
                }
            }
        out.push_back(w);
    }
    return true;
}

// A piece's 12-byte key for this body. The game's key builder knows catalog items only (Kerosene wardrobe.cpp
// extraKey); for the rest the key is written the way the builder writes one (checked against its output live: item at
// +0, state at +4, then (gender << 4) | 1, 0x04, LOD mask, 0xFF). key[10] = 0x0F: every LOD. Whether the piece exists for this body is
// decided by loading it (an unknown key never becomes resident).
static std::array<uint8_t, 16> WrKey(uint32_t item, uint32_t pack, uint32_t gender, bool* built = nullptr) {
    alignas(16) std::array<uint8_t, 16> k{};
    addr::clothing_key.as<WrKeyFn>()(k.data(), item, gender, pack);
    uint32_t got = 0;
    std::memcpy(&got, k.data(), 4);
    if (built)
        *built = got == item;
    if (got != item) {
        k = {};
        std::memcpy(k.data(), &item, 4);
        std::memcpy(k.data() + 4, &pack, 4);
        k[8] = uint8_t((gender << 4) | 1);
        k[9] = 0x04;  // as the builder writes it (live 2026-12-14: 450F5112 901CE244 01040FFF for Lucia's socks)
        k[11] = 0xFF;
    }
    k[10] = 0x0F;
    return k;
}

// One job at a time: load every piece, and only when all loaded take off what it replaces and put it on.
struct WrJob {
    int stage = 0;  // 0 idle, 1 start, 2 loading, 3 taking off, 4 putting on
    std::string label;
    std::vector<WrPiece> pieces;
    std::vector<std::array<uint8_t, 16>> keys;
    std::vector<char> loaded;
    bool restore = false;  // putting the saved clothes back: what loads goes on
    bool loadOnly = false; // check: load the pieces, log, change nothing
    double t0 = 0, nextAsk = 0;
    int waitFrames = 0;
};

static WrJob g_wr;
static std::mutex g_wrMu;  // the menu queues, the script thread runs

// The clothes before the first outfit, as item ids (the worn components' records do not hold their keys, read live
// 2026-12-14). Put back with keys built again: each piece's default state (laces, hood).
static std::vector<WrPiece> g_wrSaved;  // script thread

static std::vector<uint32_t> g_wrAdded;  // script thread: items our outfits put on
static uint32_t g_wrSavedFor = 0;        // the ped's gender value + 1 the snapshot belongs to

static bool WrStart(WrJob j) {
    std::lock_guard lk(g_wrMu);
    if (g_wr.stage != 0)
        return false;
    j.stage = 1;
    g_wr = std::move(j);
    return true;
}

static void WrRemove(uintptr_t obj, uint32_t item) {
    uint32_t ecs = 0;
    if (item && Rd(obj + 0x9C, ecs) && ecs)
        addr::clothing_remove.as<WrRemoveItemFn>()(ecs, item, 0);
}

void WardrobeStep(Handle ped) {
    std::string why;
    if (g_wrChecked == 0 && WrCheck(why)) {  // once, so the log says early whether the wardrobe can work
        // the hand-written key against the builder's for a catalog item (Lucia's socks; computing only)
        bool built = false;
        auto a = WrKey(0x12510F45, kPackBase, 0, &built);
        auto b = a;
        b = {};
        uint32_t it = 0x12510F45, pk = kPackBase;
        std::memcpy(b.data(), &it, 4);
        std::memcpy(b.data() + 4, &pk, 4);
        b[8] = 0x01, b[9] = 0x04, b[10] = 0x0F, b[11] = 0xFF;
        auto hex = [](const std::array<uint8_t, 16>& k) {
            char t[40];
            snprintf(t, sizeof t, "%02X%02X%02X%02X %02X%02X%02X%02X %02X%02X%02X%02X", k[0], k[1], k[2], k[3], k[4],
                     k[5], k[6], k[7], k[8], k[9], k[10], k[11]);
            return std::string(t);
        };
        LOG_I("features: wardrobe: ready (key check: builder %s %s, hand-written %s %s)",
              built ? "built" : "did not build", hex(a).c_str(), hex(b).c_str(),
              a == b ? "matches" : "DIFFERS");
    }
    std::lock_guard lk(g_wrMu);
    if (g_wr.stage == 0 || !ped)
        return;
    auto fail = [&](const std::string& msg) {
        LOG_W("features: wardrobe: %s: %s", g_wr.label.c_str(), msg.c_str());
        menu::Notify(g_wr.label + ": " + msg);
        g_wr.stage = 0;
    };
    if (!WrCheck(why))
        return fail(why);
    uintptr_t obj = WrPedObject(ped);
    uint32_t gender = 0;
    if (!obj || !WrGender(obj, gender))
        return fail("your character can't be read");
    double now = core::Host()->Now();
    if (g_wr.stage == 1) {
        int builtCount = 0;
        g_wr.keys.clear();
        for (const WrPiece& p : g_wr.pieces) {
            bool built = false;
            g_wr.keys.push_back(WrKey(p.item, p.pack, gender, &built));
            builtCount += built;
        }
        if (g_wr.keys.empty())
            return fail("nothing to put on");
        LOG_I("features: wardrobe: %s: loading %zu pieces (%d keys from the game's builder, gender %u)",
              g_wr.label.c_str(), g_wr.keys.size(), builtCount, gender);
        g_wr.loaded.assign(g_wr.keys.size(), 0);
        g_wr.t0 = now;
        g_wr.nextAsk = 0;
        g_wr.stage = 2;
        return;
    }
    if (g_wr.stage == 2) {
        bool all = true;
        for (size_t i = 0; i < g_wr.keys.size(); i++)
            if (!g_wr.loaded[i]) {
                if (addr::clothing_loaded.as<WrResidentFn>()(g_wr.keys[i].data()))
                    g_wr.loaded[i] = 1;
                else
                    all = false;
            }
        if (!all && now - g_wr.t0 < 10.0) {
            if (now >= g_wr.nextAsk) {
                g_wr.nextAsk = now + 1.0;
                for (size_t i = 0; i < g_wr.keys.size(); i++)
                    if (!g_wr.loaded[i]) {
                        alignas(16) uint8_t out[16] = {};
                        alignas(16) float pos[4] = {};
                        alignas(16) WrDelegate none[2] = {};
                        addr::clothing_request.as<WrRequestFn>()(out, g_wr.keys[i].data(), 0, pos,
                                                                              &none[0], &none[1]);
                    }
            }
            return;
        }
        int missing = 0;
        std::string ids;
        for (size_t i = 0; i < g_wr.keys.size(); i++)
            if (!g_wr.loaded[i]) {
                missing++;
                char t[12];
                snprintf(t, sizeof t, " %08X", g_wr.pieces[i].item);
                ids += t;
            }
        LOG_I("features: wardrobe: %s: %zu of %zu loaded in %.1f s%s%s", g_wr.label.c_str(),
              g_wr.keys.size() - missing, g_wr.keys.size(), now - g_wr.t0, missing ? ", not:" : "", ids.c_str());
        if (g_wr.loadOnly) {
            g_wr.stage = 0;
            return;
        }
        if (missing && !g_wr.restore)  // whole or nothing: nothing has changed yet
            return fail(std::to_string(missing) + " of " + std::to_string(g_wr.keys.size()) +
                        " pieces didn't load for this body, nothing changed");
        g_wr.stage = 3;
        return;
    }
    if (g_wr.stage == 3) {
        // Take off: what an earlier outfit of ours put on, and (an outfit) every clothing piece.
        std::vector<WrWorn> worn;
        if (!WrReadWorn(obj, worn))
            return fail("what you wear can't be read");
        bool ourOn = false;
        for (const WrWorn& w : worn)
            ourOn |= std::find(g_wrAdded.begin(), g_wrAdded.end(), w.item) != g_wrAdded.end();
        if (!g_wr.restore && (!ourOn || g_wrSaved.empty() || g_wrSavedFor != gender + 1)) {
            // you are in your own clothes: they are what "Put My Clothes Back" puts back
            g_wrSaved.clear();
            std::string ids;
            for (const WrWorn& w : worn)
                if (WrIsClothes(w.cat) && w.item &&
                    std::none_of(g_wrSaved.begin(), g_wrSaved.end(), [&](auto& p) { return p.item == w.item; })) {
                    g_wrSaved.push_back({w.item, kPackBase});
                    char t[12];
                    snprintf(t, sizeof t, " %08X", w.item);
                    ids += t;
                }
            g_wrSavedFor = gender + 1;
            g_wrAdded.clear();
            LOG_I("features: wardrobe: your clothes saved (%zu):%s", g_wrSaved.size(), ids.c_str());
        }
        std::vector<uint32_t> off = g_wrAdded;
        for (const WrWorn& w : worn)
            if (WrIsClothes(w.cat) && w.item)
                off.push_back(w.item);
        std::sort(off.begin(), off.end());
        off.erase(std::unique(off.begin(), off.end()), off.end());
        for (uint32_t it : off)
            WrRemove(obj, it);
        g_wrAdded.clear();
        LOG_I("features: wardrobe: %s: %zu pieces taken off", g_wr.label.c_str(), off.size());
        g_wr.waitFrames = 3;  // the game applies removals over the next frames (Kerosene waits 3)
        g_wr.stage = 4;
        return;
    }
    if (g_wr.stage == 4 && --g_wr.waitFrames > 0)
        return;
    int on = 0, refused = 0;
    std::vector<uint32_t> items;
    for (size_t i = 0; i < g_wr.keys.size(); i++) {
        if (!g_wr.loaded[i])
            continue;
        uint64_t lo = 0;
        uint32_t hi = 0;
        std::memcpy(&lo, g_wr.keys[i].data(), 8);
        std::memcpy(&hi, g_wr.keys[i].data() + 8, 4);
        if (CallInt(N_APPLY_ITEM, Args().h(ped).put(lo).put(hi).b(true)) & 0xFF) {
            on++;
            items.push_back(g_wr.pieces[i].item);
            if (!g_wr.restore)
                g_wrAdded.push_back(g_wr.pieces[i].item);
        } else {
            refused++;
        }
    }
    // read back: which pieces are in the look now
    std::vector<WrWorn> worn;
    int inLook = 0;
    if (WrReadWorn(obj, worn))
        for (uint32_t it : items)
            inLook += std::any_of(worn.begin(), worn.end(), [&](const WrWorn& w) { return w.item == it; });
    LOG_I("features: wardrobe: %s: %d put on, %d refused, %d in the look now (%.1f s)", g_wr.label.c_str(), on,
          refused, inLook, now - g_wr.t0);
    menu::Notify(g_wr.label + (on ? ": on" : ": nothing went on") +
                 (refused ? " (" + std::to_string(refused) + " pieces refused)" : ""));
    g_wr.stage = 0;
}

void BuildWardrobeMenu(int page) {
    std::string na = Missing({&N_APPLY_ITEM});
    const char* cur = "";
    for (const Costume& c : Costumes()) {
        if (std::strcmp(cur, c.who) != 0) {
            cur = c.who;
            menu::AddDivider(page, std::string(c.who) + "'s Outfits");
        }
        std::string name = c.name, who = c.who;
        std::vector<WrPiece> pieces = c.pieces;
        menu::AddAction(page, name,
                        "Only for " + who + std::string() + na,
                        [name, who, pieces] {
                            Post([name, who, pieces] {
                                // Who you are: the game's persistent character of your ped (Jason 072B3FF4, Lucia
                                // D058819F). The +0x264 body value is not it (owner as Jason was refused, 2026-12-14).
                                Handle ped = PlayerPed();
                                uint32_t ch = 0;
                                if (ped && N_PERSCHAR_OF_PED.n && N_PERSCHAR_HASH.n)
                                    if (Handle pc = CallHandle(N_PERSCHAR_OF_PED, Args().h(ped)))
                                        ch = uint32_t(CallInt(N_PERSCHAR_HASH, Args().h(pc)));
                                uint32_t gender = 0, raw = 0;
                                uint64_t mi = 0;
                                std::string why;
                                uintptr_t obj = WrCheck(why) ? WrPedObject(ped) : 0;
                                if (obj)
                                    WrGender(obj, gender), Rd(obj + 0x20, mi), Rd(mi + 0x264, raw);
                                LOG_I("features: wardrobe: %s (%s's): you are %08X, body value %08X (gender %u)",
                                      name.c_str(), who.c_str(), ch, raw, gender);
                                const char* me = ch == 0x072B3FF4u ? "Jason" : ch == 0xD058819Fu ? "Lucia" : nullptr;
                                if (!me)
                                    return menu::Notify(name + ": can't tell whether you are Jason or Lucia");
                                if (who != me)
                                    return menu::Notify(name + " is " + who + "'s outfit (you are " + me + ")");
                                WrJob j;
                                j.label = name;
                                j.pieces = pieces;
                                if (!WrStart(j))
                                    menu::Notify("Still changing, wait a moment");
                            });
                        });
    }
    menu::AddDivider(page, "Back to Normal");
    menu::AddAction(page, "Put My Clothes Back", std::string() + na,
                    [] {
                        Post([] {
                            WrJob j;
                            j.label = "Your clothes";
                            j.pieces = g_wrSaved;
                            j.restore = true;
                            if (j.pieces.empty())
                                return menu::Notify("No clothes saved (no outfit put on since the last reload)");
                            if (!WrStart(j))
                                menu::Notify("Still changing, wait a moment");
                        });
                    });
}

}  // namespace features
