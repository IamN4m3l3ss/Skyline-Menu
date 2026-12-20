#include "features/chams.h"

#include <algorithm>
#include <mutex>

#include "core/core.h"
#include "game/addresses.h"
#include "features/esp.h"
#include "game/calls.h"
#include "game/native_list.h"
#include "game/peds.h"
#include "game/mem.h"
#include "game/script.h"
#include "game/title.h"
#include "gpu/vk.h"


#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace features {

using json = nlohmann::json;

// The game draws the entity mask only while somebody asks for it: title+0x32A8860(on, bit) keeps the askers' bits at
// title+0x8528167 and the switch at +0x8528161. Focus is bit 1; 2, 4, 8, 0x10, 0x20 and 0x40 are used too, 0x80 by
// nobody (all 14 callers read 2026-12-15), so that one is ours.
static bool (GAMECALL* g_maskPassFn)(bool on, uint8_t bit) = nullptr;

// What the mask natives call (entity, 6 channels, weight, with attached things, with parent, same type only, filter).
// The natives always pass weight 0; Focus gives the ped it shows through walls 0.5 (read live 2026-12-15 20:33).
static void (GAMECALL* g_maskSetFn)(uint64_t ent, const float* channels, float weight, bool, bool, bool, void*) = nullptr;

static std::atomic<uint64_t> g_maskOwned[96];  // entities
alignas(16) static float g_maskChan[96][8];
static std::atomic<float> g_glowWeight{0.5f};      // and the channels we gave each (PengVIn: written over Focus's)
static std::atomic<uint32_t> g_maskThread{0}, g_maskOwnedCount{0};

// Focus writes every ped's mask values itself, which made our marks flicker: the game's own calls for the peds we mark
// write our channels (rdx) and our weight (xmm2) instead.
static void OnMaskPre(void*, host::Regs* r) {
    uint32_t n = g_maskOwnedCount.load(std::memory_order_acquire);
    if (!n || core::ThreadId() == g_maskThread.load(std::memory_order_relaxed))
        return;
    for (uint32_t i = 0; i < n && i < 96; ++i)
        if (g_maskOwned[i].load(std::memory_order_relaxed) == r->rcx) {
            r->rdx = reinterpret_cast<uint64_t>(g_maskChan[i]);
            r->SetF(2, g_glowWeight.load(std::memory_order_relaxed));
            g_maskDropped.fetch_add(1, std::memory_order_relaxed);
            return;
        }
}

void LocateMaskPass() {
    std::string why;
    if (!addr::Need({&addr::entity_mask_pass, &addr::entity_mask_bits}, why)) {
        LOG_W("features: entity mask switch unavailable: %s", why.c_str());
        return;
    }
    g_maskPassFn = addr::entity_mask_pass.as<bool (GAMECALL*)(bool, uint8_t)>();
    uint8_t bits = 0;
    g_maskPass = mem::Read(addr::entity_mask_bits.at, &bits, 1) && (bits & 0x80);  // left on by a core before this one
    const addr::Address& set = addr::entity_mask_set;
    if (!set) {
        LOG_W("features: entity mask values unavailable: %s", set.why.c_str());
        return;
    }
    std::string err;
    g_maskSlot = core::Hook(set, "entity mask setter", OnMaskPre, nullptr, err);
    if (g_maskSlot < 0)
        LOG_W("features: entity mask setter not hooked (chams will flicker in Focus): %s", err.c_str());
    if (g_maskSlot >= 0)
        LOG_I("features: entity mask setter hooked (slot %d)", g_maskSlot);
    g_maskSetFn = set.as<decltype(g_maskSetFn)>();
}

// Script thread.
static void MaskPass(bool on) {
    if (!g_maskPassFn || on == g_maskPass)
        return;
    g_maskPassFn(on, 0x80);
    g_maskPass = on;
    LOG_I("features: entity mask pass %s", on ? "on" : "off");
}

constexpr int kByHealth = 1;

// code: who or how healthy, read back by chams.hlsl as the share of channel 3 in channels 1 + 3: 0 other, 0.08 threat,
// 0.16 fighting the player, 0.24 downed, 0.32..1 health from none to full; below 0 = not marked. The larger of the two is
// always full, so the mask's value itself says what is in sight: parts behind something hold 1 - weight of it (measured
// 2026-12-15, tools/re/weighttest.py), and nothing at weight 0.
constexpr float kCodeOther = 0, kCodeThreat = 0.08f, kCodeHostile = 0.16f, kCodeDowned = 0.24f, kCodeHealth = 0.32f;



static void Channels(float code, float* ch) {
    const float c[8] = {0xBF / 255.0f, code < 0 ? 0.0f : (1 - code) / std::max(code, 1 - code), 0x59 / 255.0f, code < 0 ? 0.0f : code / std::max(code, 1 - code), 0, 0, 0, 0};
    memcpy(ch, c, sizeof c);
}

static uint64_t GlowMark(Handle h, float code) {
    alignas(16) Handle ref = h;
    uint64_t ent = Exists(h) ? g_pedEntityFn(&ref) : 0;
    if (!ent)
        return 0;
    g_maskThread.store(core::ThreadId(), std::memory_order_relaxed);
    // Channels 0 and 2 are what the game gives everybody; 1 and 3 are 0 there: ours.
    alignas(16) float ch[8];
    Channels(code, ch);
    g_maskSetFn(ent, ch, code >= 0 ? g_glowWeight.load(std::memory_order_relaxed) : 0.0f, true, false, true, nullptr);  // not whoever they hang on
    g_maskThread.store(0, std::memory_order_relaxed);
    return ent;
}

void GlowClear() {
    g_maskOwnedCount.store(0, std::memory_order_release);
    for (const Handle& h : g_highlighted)
        GlowMark(h, -1);
    g_highlighted.clear();
    MaskPass(false);
    gpu::WantMask(false);
}

// The game's entity mask (what Focus glows with) for the peds the ESP shows (threats only with Threats Only): the mask
// pass and the through-wall weight. gpu.cpp copies it, the overlay colours it; Focus's own effect is not used (it tints
// the whole picture and its glow is faint and trails, owner 2026-12-15).
void GlowUpdate() {
    const bool people = g_esp.load(), animals = g_espAnimals.load();
    if ((!people && !animals) || g_espStyle.load() != kStyleChams || !g_maskSetFn || !g_maskPassFn || !g_pedEntityFn) {
        if (g_maskPass || !g_highlighted.empty())
            GlowClear();
        return;
    }
    MaskPass(!gpu::MaskPaused());
    bool threatsOnly = g_espHostileOnly.load();
    std::vector<Handle> want;
    std::vector<uint64_t> owned;
    std::vector<float> codes;
    for (const Tracked& p : g_tracked)
        if (p.animal > 0 ? animals : people && (!threatsOnly || p.hostile || p.threat)) {
            float code = p.downed ? kCodeDowned : p.hostile ? kCodeHostile : p.threat || p.animal > 0 ? kCodeThreat : kCodeOther;
            if (!p.downed && g_chamBy.load(std::memory_order_relaxed) == kByHealth) {
                int most = CallInt(N_GET_ENTITY_MAX_HEALTH, Args().h(p.h).b(false));
                float left = most > 0 ? float(CallInt(N_GET_ENTITY_HEALTH, Args().h(p.h))) / float(most) : 1.0f;
                code = kCodeHealth + (1 - kCodeHealth) * std::clamp(left, 0.0f, 1.0f);
            }
            want.push_back(p.h);
            if (uint64_t ent = GlowMark(p.h, code))
                owned.push_back(ent), codes.push_back(code);
        }
    if (owned.size() > 96)
        owned.resize(96);
    g_maskOwnedCount.store(std::min<uint32_t>(g_maskOwnedCount.load(), uint32_t(owned.size())), std::memory_order_release);
    for (size_t i = 0; i < owned.size(); ++i) {
        Channels(codes[i], g_maskChan[i]);
        g_maskOwned[i].store(owned[i], std::memory_order_relaxed);
    }
    g_maskOwnedCount.store(uint32_t(owned.size()), std::memory_order_release);
    for (const Handle& h : g_highlighted)
        if (std::find(want.begin(), want.end(), h) == want.end())
            GlowMark(h, -1);
    gpu::WantMask(true);
    g_highlighted = std::move(want);
}

constexpr float kChamRgb[10][3] = {{1, .13f, .13f}, {1, .55f, .1f}, {1, .88f, .15f}, {.2f, 1, .35f}, {.15f, .9f, 1},
                                  {.2f, .45f, 1},  {.65f, .35f, 1}, {1, .35f, .75f}, {.92f, .94f, 1}, {.5f, .5f, .56f}};

// Research: the entity mask of nearby people. channel < 0 reads only, 0-5 marks them, 6 takes the mark off.
const std::vector<ChamSpot>& ChamSpots(int set) { return g_spots[set]; }

static std::mutex g_spotsMu;
static std::vector<ChamSpot> g_spotsPub[kSpotSets];
void PublishSpots() {
    std::lock_guard lk(g_spotsMu);
    for (int i = 0; i < kSpotSets; ++i)
        g_spotsPub[i] = g_spots[i];
}
size_t CopySpots(int set, ChamSpot* out, size_t max) {
    if (set < 0 || set >= kSpotSets)
        return 0;
    std::lock_guard lk(g_spotsMu);
    const size_t n = std::min(max, g_spotsPub[set].size());
    std::copy_n(g_spotsPub[set].begin(), n, out);
    return n;
}

ChamLook GetChamLook() {
    ChamLook l;
    l.fill = float(g_chamFill.load()) / 100, l.glow = float(g_chamGlow.load()) / 100, l.glowSize = float(g_chamGlowSize.load());
    l.edge = float(g_chamEdge.load()), l.edgeAlpha = float(g_chamEdgeAlpha.load()) / 100;
    l.spots = float(g_chamSpots.load()) / 100;
    const std::pair<float*, int> colours[] = {{l.hostile, g_chamHostile.load()}, {l.threat, g_chamThreat.load()},
                                              {l.other, g_chamOther.load()},     {l.downed, g_chamDowned.load()},
                                              {l.seen, g_chamSeen.load()},       {l.hidden, g_chamHidden.load()}};
    for (auto& [to, c] : colours)
        std::memcpy(to, kChamRgb[std::clamp(c, 0, 9)], 12);
    l.bySight = g_chamBy.load() == 2;
    return l;
}


}  // namespace features
