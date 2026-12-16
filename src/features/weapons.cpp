#include "features/weapons.h"

#include "core/core.h"
#include "game/calls.h"
#include "game/native_list.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>

namespace features {

static double g_nextShot = 0;

uint32_t CurrentWeapon(Handle ped) {
    alignas(16) uint64_t out[2] = {};
    if (!Call(N_GET_CURRENT_WEAPON, Args().h(ped).p(out).i(0).b(false)))
        return 0;
    return uint32_t(out[0]);
}

// Where the crosshair is: a line probe along the camera's view, ignoring the player.
static bool AimHit(Handle ped, float& x, float& y, float& z, Handle& ent) {
    uint64_t c[16] = {}, r[16] = {};
    if (!Call(N_CAM_COORD, Args(), c) || !Call(N_CAM_ROT, Args().i(2), r))
        return false;
    float cx = std::bit_cast<float>(uint32_t(c[0])), cy = std::bit_cast<float>(uint32_t(c[0] >> 32)),
          cz = std::bit_cast<float>(uint32_t(c[1]));
    float pitch = std::bit_cast<float>(uint32_t(r[0])), yaw = std::bit_cast<float>(uint32_t(r[1]));
    if (!std::isfinite(cx + cy + cz + pitch + yaw))
        return false;
    float dx = -std::sin(yaw) * std::cos(pitch), dy = std::cos(yaw) * std::cos(pitch), dz = std::sin(pitch);
    int id = CallInt(N_LOS_PROBE, Args().v3(cx, cy, cz).v3(cx + dx * 1000, cy + dy * 1000, cz + dz * 1000).i(-1).h(ped).i(7));
    alignas(16) uint64_t hit[2] = {}, end[2] = {}, normal[2] = {}, e[2] = {};
    uint32_t st = uint32_t(CallInt(N_SHAPE_RESULT, Args().i(id).p(hit).p(end).p(normal).p(e).b(false)));
    if (st != 2 || !(hit[0] & 0xFF))
        return false;
    x = std::bit_cast<float>(uint32_t(end[0]));
    y = std::bit_cast<float>(uint32_t(end[0] >> 32));
    z = std::bit_cast<float>(uint32_t(end[1]));
    ent = Handle{e[0], e[1]};
    return std::isfinite(x + y + z);
}

void ShotStep(Handle ped) {
    bool expl = g_explosiveRounds.load(std::memory_order_relaxed), one = g_oneHit.load(std::memory_order_relaxed);
    if (!expl && !one)
        return;
    double now = core::Host()->Now();
    if (now < g_nextShot || !(CallInt(N_IS_PED_SHOOTING, Args().h(ped)) & 0xFF))
        return;
    g_nextShot = now + 0.08;
    float x, y, z;
    Handle e;
    if (!AimHit(ped, x, y, z, e))
        return;
    if (one && e && !(e == ped) && (CallInt(N_IS_ENTITY_A_PED, Args().h(e)) & 0xFF))
        Call(N_SET_ENTITY_HEALTH, Args().h(e).i(0).h(ped).b(false).b(false));
    if (expl) {
        float px, py, pz, size = std::clamp(g_explosionSize.load(), 0.1f, 10.0f);
        if (!EntityPos(ped, px, py, pz))
            return;
        float d2 = (x - px) * (x - px) + (y - py) * (y - py) + (z - pz) * (z - pz);
        if (d2 < 9.0f * std::max(1.0f, size))
            return;  // never right next to you (a shot into a wall at arm's length)
        Call(N_ADD_EXPLOSION, Args().v3(x, y, z).i(g_explosionType.load()).f(size).b(true).b(false).f(1.0f));
    }
}

}  // namespace features
