#include "features/teleport.h"

#include "core/core.h"
#include "game/calls.h"
#include "game/native_list.h"
#include "menu/menu.h"

#include <bit>
#include <cmath>
#include <cstdint>

namespace features {

// GET_GROUND_Z_AND_NORMAL_FOR_3D_COORD(Vector3, float* z, Vector3* normal): the helper stores z with vmovss (one
// float, read in the pristine image); the normal needs a 16-byte aligned buffer (VISE).
static bool GroundAt(float x, float y, float probeZ, float& z) {
    alignas(16) float gz[4] = {}, nrm[4] = {};
    uint64_t r[16] = {};
    if (!Call(N_GET_GROUND_Z, Args().v3(x, y, probeZ).p(gz).p(nrm), r) || (r[0] & 0xFF) == 0)
        return false;
    if (!std::isfinite(gz[0]) || gz[0] < -150.0f || gz[0] > 3000.0f)
        return false;
    z = gz[0];
    return true;
}

static void SetCoords(Handle e, float x, float y, float z, float heading) {
    Call(N_SET_COORDS_HEADING, Args().h(e).v3(x, y, z).f(heading).b(false).b(false).f(0.0f));
}

void TeleportStart(Handle ped) {
    if (!(CallInt(N_IS_WAYPOINT_ACTIVE) & 0xFF)) {
        menu::Notify("No waypoint set");
        return;
    }
    uint64_t r[16] = {};
    if (!Call(N_GET_WAYPOINT_COORDS, {}, r)) {
        menu::Notify("Waypoint position unavailable");
        return;
    }
    Teleport t;
    t.x = std::bit_cast<float>(uint32_t(r[0]));
    t.y = std::bit_cast<float>(uint32_t(r[0] >> 32));
    t.wz = std::bit_cast<float>(uint32_t(r[1]));
    if (!std::isfinite(t.x) || !std::isfinite(t.y) || std::fabs(t.x) > 20000 || std::fabs(t.y) > 20000) {
        menu::Notify("Waypoint position looks wrong; not teleporting");
        LOG_W("features: waypoint (%g, %g, %g) rejected", double(t.x), double(t.y), double(t.wz));
        return;
    }
    Handle veh = PlayerVehicle(ped);
    t.inVehicle = bool(veh);
    t.known = std::isfinite(t.wz) && t.wz != 0 && t.wz > -100.0f && t.wz < 1500.0f;
    t.target = veh ? veh : ped;
    t.heading = CallFloat(N_GET_ENTITY_HEADING, Args().h(t.target));
    t.stage = 1;
    g_tp = t;
    LOG_I("features: teleport %s to waypoint (%.1f, %.1f, %.1f)", t.inVehicle ? "vehicle" : "player", double(t.x),
          double(t.y), double(t.wz));
    SetCoords(t.target, t.x, t.y, g_tp.Hold(), t.heading);
    LOG_I("features: teleport: held at %.1f, waiting for ground", double(g_tp.Hold()));
}

void TeleportStep() {
    Teleport& t = g_tp;
    t.frames++;
    if (!Exists(t.target)) {
        LOG_W("features: teleport target gone; stopped");
        t.stage = 0;
        return;
    }
    Call(N_REQUEST_COLLISION_AT_COORD, Args().v3(t.x, t.y, t.known ? t.wz : 0.0f));
    float z = 0;
    // From just above the waypoint (not onto a roof or bridge over it); from the sky when that finds nothing for 2 s.
    const bool high = !t.known || t.frames > 60;
    if (t.frames >= 10 && ((t.known && GroundAt(t.x, t.y, t.wz + 4.0f, z)) || (high && GroundAt(t.x, t.y, 1000.0f, z)))) {
        t.hits = (t.hits > 0 && std::fabs(z - t.lastZ) < 1.0f) ? t.hits + 1 : 1;
        t.lastZ = z;
    }
    bool found = t.hits >= 3;
    const int most = t.known ? 180 : 600;
    if (!found && t.frames <= most) {
        SetCoords(t.target, t.x, t.y, t.Hold(), t.heading);
        Call(N_SET_VELOCITY, Args().h(t.target).v3(0, 0, 0));
        return;
    }
    if (found || t.frames > most) {
        float dest = found ? z + (t.inVehicle ? 1.2f : 1.0f) : t.Hold();
        SetCoords(t.target, t.x, t.y, dest, t.heading);
        Call(N_SET_VELOCITY, Args().h(t.target).v3(0, 0, 0));
        LOG_I("features: teleported to (%.1f, %.1f, %.1f) after %d frames%s", double(t.x), double(t.y), double(dest),
              t.frames, found ? "" : " (ground not found: waypoint height)");
        menu::Notify(found ? "Teleported to waypoint" : "Teleported (ground not found: used the waypoint height)");
        t.stage = 0;
    }
}

}  // namespace features
