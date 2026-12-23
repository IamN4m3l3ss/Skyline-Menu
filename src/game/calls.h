#pragma once
// Calling natives from the script thread: handles, arguments, the player, positions.
#include "game/native_list.h"
#include "game/natives.h"

#include <atomic>
#include <bit>
#include <cstdint>
#include <functional>
#include <string_view>

namespace features {

struct Handle {
    uint64_t lo = 0, hi = 0;
    bool operator==(const Handle&) const = default;
    explicit operator bool() const { return lo || hi; }
};

struct Args {
    uint64_t s[32] = {};
    int n = 0;
    Args& h(Handle v) { return put(v.lo).put(v.hi); }
    Args& i(int64_t v) { return put(uint64_t(v)); }
    Args& b(bool v) { return put(v ? 1 : 0); }
    Args& f(float v) { return put(std::bit_cast<uint32_t>(v)); }
    Args& v3(float x, float y, float z) {
        return put(uint64_t(std::bit_cast<uint32_t>(x)) | uint64_t(std::bit_cast<uint32_t>(y)) << 32)
            .put(std::bit_cast<uint32_t>(z));
    }
    Args& p(const void* ptr) { return put(reinterpret_cast<uint64_t>(ptr)); }
    Args& put(uint64_t v) {
        if (n < 32)
            s[n++] = v;
        return *this;
    }
};

inline std::atomic<int> g_refused{0};

// Script thread only. A result buffer smaller than 16 slots doesn't compile (natives::Results).
bool Call(const Nat& nat, const Args& a, natives::Results r);
bool Call(const Nat& nat, const Args& a = {});
int CallInt(const Nat& nat, const Args& a = {}, int dflt = 0);
float CallFloat(const Nat& nat, const Args& a = {}, float dflt = 0);
Handle CallHandle(const Nat& nat, const Args& a = {});
bool Exists(Handle e);
Handle PlayerPed();

inline std::atomic<bool> g_inVehicle{false};  // every frame, for the overlay's input filter

// The vehicle the player is in (or entering), or a null handle.
Handle PlayerVehicle(Handle ped);
uint32_t Joaat(std::string_view s);

// Queue work for the script thread from a menu callback.
void Post(std::function<void()> fn);

// The game frame the features run in.
inline std::atomic<int> g_frame{-1};
// Script thread: seconds the game has run. Stands still while it is paused or loading, so a timeout on it doesn't run out there.
inline double g_playTime = 0;

bool EntityPos(Handle e, float& x, float& y, float& z);
uint64_t EntityModel(Handle e);

struct V3 { float x = 0, y = 0, z = 0; };

bool CallV3(const Nat& nat, const Args& a, V3& v);
float Dist(const V3& a, const V3& b);

}  // namespace features
