#include "game/calls.h"

#include "core/core.h"
#include "game/native_list.h"
#include "game/natives.h"
#include "game/script.h"
#include "menu/menu.h"

#include <bit>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <functional>
#include <string_view>
#include <utility>

namespace features {

bool Call(const Nat& nat, const Args& a, natives::Results r) {
    if (!nat.n)
        return false;
    if (nat.n->args >= 0 && nat.n->args != a.n) {
        if (g_refused.fetch_add(1) < 20)
            LOG_E("features: %s takes %d slots, the feature passed %d: not called", nat.name, nat.n->args, a.n);
        return false;
    }
    return natives::Invoke(*nat.n, a.s, a.n, r);
}
bool Call(const Nat& nat, const Args& a) {
    uint64_t r[natives::kResults];
    return Call(nat, a, r);
}

int CallInt(const Nat& nat, const Args& a, int dflt) {
    uint64_t r[16] = {};
    return Call(nat, a, r) ? int32_t(uint32_t(r[0])) : dflt;
}

float CallFloat(const Nat& nat, const Args& a, float dflt) {
    uint64_t r[16] = {};
    return Call(nat, a, r) ? std::bit_cast<float>(uint32_t(r[0])) : dflt;
}

Handle CallHandle(const Nat& nat, const Args& a) {
    uint64_t r[16] = {};
    return Call(nat, a, r) ? Handle{r[0], r[1]} : Handle{};
}

bool Exists(Handle e) { return e && (CallInt(N_DOES_ENTITY_EXIST, Args().h(e)) & 0xFF) != 0; }
Handle PlayerPed() { return CallHandle(N_PLAYER_PED_ID); }

// The vehicle the player is in (or entering), or a null handle.
Handle PlayerVehicle(Handle ped) {
    if (!ped)
        return {};
    Handle v = CallHandle(N_GET_VEHICLE_PED_IS_USING, Args().h(ped).b(false));
    return Exists(v) ? v : Handle{};
}

uint32_t Joaat(std::string_view s) {
    uint32_t h = 0;
    for (char c : s) {
        h += uint8_t(std::tolower(uint8_t(c)));
        h += h << 10;
        h ^= h >> 6;
    }
    h += h << 3;
    h ^= h >> 11;
    h += h << 15;
    return h;
}

// Queue work for the script thread from a menu callback.
void Post(std::function<void()> fn) {
    if (!script::Post(std::move(fn)))
        menu::Notify("Game script thread not available");
}

bool EntityPos(Handle e, float& x, float& y, float& z) {
    uint64_t r[16] = {};
    if (!Call(N_GET_ENTITY_COORDS, Args().h(e).b(true), r))
        return false;
    x = std::bit_cast<float>(uint32_t(r[0]));
    y = std::bit_cast<float>(uint32_t(r[0] >> 32));
    z = std::bit_cast<float>(uint32_t(r[1]));
    return std::isfinite(x) && std::isfinite(y) && std::isfinite(z);
}

uint64_t EntityModel(Handle e) {
    uint64_t r[16] = {};
    return Call(N_GET_ENTITY_MODEL, Args().h(e), r) ? r[0] : 0;
}

bool CallV3(const Nat& nat, const Args& a, V3& v) {
    uint64_t r[16] = {};
    if (!Call(nat, a, r))
        return false;
    v = V3{std::bit_cast<float>(uint32_t(r[0])), std::bit_cast<float>(uint32_t(r[0] >> 32)),
           std::bit_cast<float>(uint32_t(r[1]))};
    return std::isfinite(v.x + v.y + v.z);
}

float Dist(const V3& a, const V3& b) { return std::sqrt((a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y) + (a.z - b.z) * (a.z - b.z)); }

}  // namespace features
