#include "game/addresses.h"
#include "game/peds.h"

#include "core/core.h"
#include "game/calls.h"
#include "game/native_list.h"
#include "game/probe.h"
#include "game/title.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

namespace features {

static uintptr_t g_entMul = 0, g_entTab = 0, g_entPool = 0;

void LocateEsp() {
    std::string why;
    if (!addr::Need({&addr::ped_skeleton_lookup, &addr::ped_entity, &addr::ped_component_step, &addr::ped_component_slots,
                     &addr::ped_component_pool}, why)) {
        LOG_W("features: ESP bones unavailable: %s (entity positions only)", why.c_str());
        return;
    }
    g_pedEntityFn = addr::ped_entity.as<uint64_t (__fastcall*)(const void*)>();
    g_entMul = addr::ped_component_step.at;  // the globals the lookup reads
    g_entTab = addr::ped_component_slots.at;
    g_entPool = addr::ped_component_pool.at;
    g_skelCheck = true;
}

bool PedHasSkeleton(Handle ped) {
    if (!g_skelCheck)
        return false;
    alignas(16) Handle ref = ped;
    uint64_t ent = g_pedEntityFn(&ref), tab = 0, pool = 0, step = 0, base = 0, obj = 0, vt = 0;
    uint32_t h = 0, mul = 0;
    uint16_t slot = 0;
    if (!ent || !Rd(ent + 0x9C, h) || (h & 0x3E0000) != 0x60000 || !Rd(g_entMul, mul) || !Rd(g_entTab, tab) || !tab)
        return false;
    uint32_t idx = (h & 0x1FFFF) * mul + 0x14;
    if (!Rd(tab + uint64_t(idx) * 2, slot) || slot == 0xFFFF || !Rd(g_entPool, pool) || !pool ||
        !Rd(pool + 0x148, step) || !Rd(pool + 0x140, base))
        return false;
    uint64_t comp = slot * step + base;
    return Rd(comp + 8, obj) && (obj & ~0xFull) && Rd(obj & ~0xFull, vt) && vt;
}

bool BonePos(Handle ped, uint32_t bone, V3& v) {
    if (!PedHasSkeleton(ped))
        return false;
    return CallV3(N_BONE_COORDS, Args().h(ped).i(int32_t(bone)).v3(0, 0, 0), v) && (v.x || v.y || v.z);
}

bool ToScreen(const V3& w, float& sx, float& sy) {
    alignas(16) float x[4] = {}, y[4] = {};
    if (!(CallInt(N_WORLD_TO_SCREEN, Args().v3(w.x, w.y, w.z).p(x).p(y)) & 0xFF))
        return false;
    sx = x[0];
    sy = y[0];
    return std::isfinite(sx + sy) && sx >= -0.2f && sx <= 1.2f && sy >= -0.2f && sy <= 1.2f;
}

// Focus's heart spot (owner's screenshot 2026-12-13: left chest, about armpit height): from skel_spine3 a fifth of
// the shoulder width toward the left upper arm, a little toward the neck.
V3 HeartFrom(const V3& sp, const V3& neck, const V3& lua, const V3& rua) {
    return V3{sp.x + (lua.x - rua.x) * 0.22f + (neck.x - sp.x) * 0.1f,
              sp.y + (lua.y - rua.y) * 0.22f + (neck.y - sp.y) * 0.1f,
              sp.z + (lua.z - rua.z) * 0.22f + (neck.z - sp.z) * 0.1f};
}

// The points of one aim target: 1, or 2 for pairs (the side nearer the camera first).
int AimPoints(Handle ped, int which, const V3& cam, V3 out[2]) {
    auto bone = [&](const char* n, V3& v) { return BonePos(ped, Joaat(n), v); };
    auto pair = [&](const char* l, const char* r) {
        V3 a, b;
        bool ha = bone(l, a), hb = bone(r, b);
        if (ha && hb) {
            bool aFirst = Dist(a, cam) <= Dist(b, cam);
            out[0] = aFirst ? a : b;
            out[1] = aFirst ? b : a;
            return 2;
        }
        if (ha || hb)
            out[0] = ha ? a : b;
        return ha || hb ? 1 : 0;
    };
    switch (which) {
    case 1: {
        V3 sp, nk, lu, ru;
        if (!bone("skel_spine3", sp) || !bone("skel_neck1", nk) || !bone("skel_l_upperarm", lu) ||
            !bone("skel_r_upperarm", ru))
            return 0;
        out[0] = HeartFrom(sp, nk, lu, ru);
        return 1;
    }
    case 7: return pair("skel_l_foot", "skel_r_foot");
    case 2: return pair("skel_l_calf", "skel_r_calf");
    case 3: return pair("skel_l_forearm", "skel_r_forearm");
    case 4: return pair("skel_l_hand", "skel_r_hand");
    case 5: return bone("skel_spine3", out[0]) ? 1 : 0;
    case 6: return bone("skel_pelvis", out[0]) ? 1 : 0;
    default: return bone("skel_head", out[0]) ? 1 : 0;
    }
}

void NearbyOf(Handle who, std::vector<Handle>& out, size_t max) {
    alignas(16) uint64_t buf[8] = {};
    if (!Call(N_NEARBY_PEDS, Args().h(who).p(buf).i(-1)))
        return;
    uint64_t arr = buf[0], count = 0;
    if (!Rd(arr + 0x10, count) || count > 512)
        return;
    for (uint64_t i = 0; i < count && out.size() < max; ++i) {
        uint64_t e[2] = {};
        if (!probe::Read(uintptr_t(arr + 0x28 + i * 16), e, sizeof e))
            break;
        Handle h{e[0], e[1]};
        if (h && std::find(out.begin(), out.end(), h) == out.end())
            out.push_back(h);
    }
}

void RelRefresh(uint32_t playerGroup, double now) {
    g_rel.at = now;
    g_rel.player = playerGroup;
    g_rel.stance.clear();
    probe::Module t;
    uint64_t arr = 0;
    uint16_t count = 0;
    if (!probe::Title(t) || !Rd(addr::relationship_groups.at, arr) || !arr || !Rd(addr::relationship_group_count.at, count) || count > 400)
        return;
    std::vector<uint64_t> raw(count * 2ull);
    if (!count || !probe::Read(uintptr_t(arr), raw.data(), raw.size() * 8))
        return;
    uint16_t pidx = 0xFFFF;
    for (uint16_t i = 0; i < count; i++)
        if (uint32_t(raw[i * 2]) == playerGroup) {
            uint32_t name = 0;
            if (Rd(raw[i * 2 + 1] + 0x10, name) && name == playerGroup)
                Rd(raw[i * 2 + 1] + 0x146, pidx);
        }
    if (pidx >= 300)
        return;
    for (uint16_t i = 0; i < count; i++) {
        uint32_t h = uint32_t(raw[i * 2]), name = 0;
        uint8_t st = 0;
        if (raw[i * 2 + 1] && Rd(raw[i * 2 + 1] + 0x10, name) && name == h && Rd(raw[i * 2 + 1] + 0x14 + pidx, st))
            g_rel.stance.emplace_back(h, st);
    }
}

int StanceToPlayer(uint32_t group) {
    for (auto& [h, st] : g_rel.stance)
        if (h == group)
            return st;
    return -1;
}

bool PedAlive(Handle h) {
    return (CallInt(N_DOES_ENTITY_EXIST, Args().h(h)) & 0xFF) && (CallInt(N_IS_ENTITY_A_PED, Args().h(h)) & 0xFF) &&
           !(CallInt(N_DEAD_OR_DYING, Args().h(h).b(true)) & 0xFF);
}

// Jason or Lucia, whoever is being played: no ESP, no chams, no silent aim.
bool IsProtagonist(Handle ped) {
    if (!N_PERSCHAR_OF_PED.n || !N_PERSCHAR_HASH.n)
        return false;
    Handle pc = CallHandle(N_PERSCHAR_OF_PED, Args().h(ped));
    uint32_t id = pc ? uint32_t(CallInt(N_PERSCHAR_HASH, Args().h(pc))) : 0;
    return id == 0x072B3FF4u || id == 0xD058819Fu;
}

}  // namespace features
