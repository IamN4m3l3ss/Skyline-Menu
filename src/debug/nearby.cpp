#include "debug/nearby.h"

#include "core/core.h"
#include "features/spawner.h"
#include "features/vehicle_create.h"
#include "game/calls.h"
#include "game/native_list.h"
#include "game/peds.h"
#include "game/probe.h"
#include "game/script.h"
#include "game/title.h"

#include <nlohmann/json.hpp>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace features {

using json = nlohmann::json;

// Research: nearby people with their entity and the parts of their render container (entity +0x28: list at +0x18,
// count +0x1C, array +0x20, part type +0x10; read live 2026-12-13). Only reads.
json NearbyPedsTool() {
    if (!core::g.mcpNativeCalls)
        throw std::runtime_error("native calls are off: set NativeCalls=1 in [MCP] of settings\\skyline.ini");
    if (!g_pedEntityFn)
        throw std::runtime_error("the entity lookup is not available on this build");
    json list = json::array();
    std::string err;
    bool ok = script::Run(
        [&] {
            Handle me = PlayerPed();
            std::vector<Handle> hs;
            NearbyOf(me, hs, 96);
            V3 mine{}, c{};
            CallV3(N_GET_ENTITY_COORDS, Args().h(me).b(true), mine);
            for (Handle h : hs) {
                alignas(16) uint64_t raw[2] = {h.lo, h.hi};
                uint64_t ent = 0, box = 0, arr = 0;
                uint32_t n = 0;
                if (!(CallInt(N_DOES_ENTITY_EXIST, Args().h(h)) & 0xFF) || !(ent = g_pedEntityFn(raw)) ||
                    !CallV3(N_GET_ENTITY_COORDS, Args().h(h).b(true), c))
                    continue;
                json parts = json::object();
                if (Rd(ent + 0x28, box) && Rd(box + 0x1C, n) && Rd(box + 0x20, arr) && n < 64)
                    for (uint32_t i = 0; i < n; ++i) {
                        uint64_t p = 0;
                        uint32_t type = 0;
                        if (Rd(arr + i * 8ull, p) && Rd(p + 0x10, type))
                            parts[std::to_string(type)] = probe::Hex(p);
                    }
                list.push_back({{"entity", probe::Hex(ent)}, {"distance", Dist(mine, c)}, {"parts", parts}});
            }
        },
        3000, err);
    if (!ok)
        throw std::runtime_error(err);
    return {{"peds", list}};
}

json NearbyVehiclesTool() {
    if (!core::g.mcpNativeCalls)
        throw std::runtime_error("native calls are off: set NativeCalls=1 in [MCP] of settings\\skyline.ini");
    json out;
    std::string err;
    bool ok = script::Run(
        [&] {
            Handle ped = PlayerPed();
            uint64_t arr = 0, count = 0;
            std::vector<Handle> hs = NearbyVehicles(ped, &arr, &count);
            out["array"] = probe::Hex(arr);
            out["count"] = count;
            uint64_t raw[40] = {};
            json rj = json::array();
            if (arr >= 0x10000 && probe::Read(uintptr_t(arr), raw, sizeof raw))
                for (uint64_t q : raw)
                    rj.push_back(probe::Hex(q));
            out["raw_qwords"] = rj;
            json list = json::array();
            float px = 0, py = 0, pz = 0;
            EntityPos(ped, px, py, pz);
            for (Handle h : hs) {
                float x = 0, y = 0, z = 0;
                EntityPos(h, x, y, z);
                char buf[64];
                snprintf(buf, sizeof buf, "h:0x%016llX:0x%016llX", (unsigned long long)h.lo, (unsigned long long)h.hi);
                list.push_back({{"handle", buf},
                                {"model", probe::Hex(EntityModel(h))},
                                {"population_type", CallInt(N_GET_ENTITY_POPULATION_TYPE, Args().h(h), -1)},
                                {"mission_entity", bool(CallInt(N_IS_ENTITY_A_MISSION_ENTITY, Args().h(h)) & 0xFF)},
                                {"is_last_spawned", h == g_lastSpawned},
                                {"distance", std::sqrt((x - px) * (x - px) + (y - py) * (y - py) + (z - pz) * (z - pz))}});
            }
            out["vehicles"] = list;
        },
        3000, err);
    if (!ok)
        out["error"] = err;
    return out;
}

json DeleteVehicleTool(const json& a) {
    if (!core::g.mcpNativeCalls)
        throw std::runtime_error("native calls are off: set NativeCalls=1 in [MCP] of settings\\skyline.ini");
    std::string hs = a.value("handle", "");
    unsigned long long lo = 0, hi = 0;
    if (sscanf(hs.c_str(), "h:0x%llX:0x%llX", &lo, &hi) != 2 || !lo)
        throw std::runtime_error("handle must look like h:0x...:0x... (from vehicles_nearby)");
    json out;
    std::string err;
    bool ok = script::Run(
        [&] {
            Handle v{lo, hi};
            Handle ped = PlayerPed();
            if (!Exists(v)) {
                out["result"] = "no such vehicle";
                return;
            }
            if (PlayerVehicle(ped) == v) {
                out["result"] = "refused: the player is in this vehicle";
                return;
            }
            float px, py, pz, x, y, z;
            if (!EntityPos(ped, px, py, pz) || !EntityPos(v, x, y, z) ||
                (x - px) * (x - px) + (y - py) * (y - py) > 100.0f * 100.0f) {
                out["result"] = "refused: not within 100 m of the player";
                return;
            }
            out["model"] = probe::Hex(EntityModel(v));
            DeleteVehicle(v);
            out["delete_requested"] = true;
            out["note"] = "the game removes it at the end of the frame; check vehicles_nearby (a warning is logged if "
                          "it still exists 10 frames later)";
            LOG_I("features: MCP delete_vehicle %s", hs.c_str());
        },
        3000, err);
    if (!ok)
        out["error"] = err;
    return out;
}

}  // namespace features
