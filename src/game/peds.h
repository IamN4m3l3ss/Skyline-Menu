#pragma once
// People: skeleton and bones, who is alive, downed, hostile, and who is near.
#include "game/calls.h"

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <utility>
#include <vector>

namespace features {

// GET_PED_BONE_COORDS goes entity -> title+0x4FA1050 (component slot 0x14 through the entity tables) -> [comp+8]
// without checks. The same lookup, done here with reads, must succeed before it is called.
inline bool g_skelCheck = false;
inline uint64_t (__fastcall* g_pedEntityFn)(const void*) = nullptr;

void LocateEsp();
bool PedHasSkeleton(Handle ped);
bool BonePos(Handle ped, uint32_t bone, V3& v);
bool ToScreen(const V3& w, float& sx, float& sy);

inline std::atomic<float> g_aspect{16.0f / 9.0f};

// Focus weak spots (owner): deadly = head and heart, downing = knees, elbows, hands. Heart has no bone: 30% of the
// way from skel_spine3 to skel_l_clavicle. Pairs: the side nearer the camera. Knee = the calf bone's origin, elbow =
// the forearm's (checked live 2026-12-13: all resolve; "skel_neck_1" does not).
inline const char* const kAimTargetNames[] = {"Head", "Heart", "Knees", "Elbows", "Hands", "Chest", "Pelvis", "Feet"};

// Focus's heart spot (owner's screenshot 2026-12-13: left chest, about armpit height): from skel_spine3 a fifth of
// the shoulder width toward the left upper arm, a little toward the neck.
V3 HeartFrom(const V3& sp, const V3& neck, const V3& lua, const V3& rua);

// The points of one aim target: 1, or 2 for pairs (the side nearer the camera first).
int AimPoints(Handle ped, int which, const V3& cam, V3 out[2]);

// Skeleton points (screen 0..1): the bones in kEspBones, then the heart and the two shoe points.
inline constexpr int kEspBoneCount = 22, kHeart = 22, kLShoe = 23, kRShoe = 24, kEspPoints = 25;

inline const char* const kEspBones[kEspBoneCount] = {
    "skel_head",       "skel_neck1",      "skel_spine3",     "skel_spine2",    "skel_spine1",    "skel_pelvis",
    "skel_l_clavicle", "skel_l_upperarm", "skel_l_forearm",  "skel_l_hand",    "skel_r_clavicle", "skel_r_upperarm",
    "skel_r_forearm",  "skel_r_hand",     "skel_l_thigh",    "skel_l_calf",    "skel_l_foot",    "skel_r_thigh",
    "skel_r_calf",     "skel_r_foot",     "skel_l_toe0",     "skel_r_toe0"};

inline constexpr int kEspLinks[][2] = {{0, 1},  {1, 2},   {2, 3},   {3, 4},   {4, 5},   {2, 6},   {6, 7},   {7, 8},
                                {8, 9},  {2, 10},  {10, 11}, {11, 12}, {12, 13}, {5, 14},  {14, 15}, {15, 16},
                                {16, 20}, {5, 17}, {17, 18}, {18, 19}, {19, 21}};

// Focus's spots: red = deadly (heart), yellow = downing (elbows, hands, knees, feet)
inline constexpr int kDeadlySpots[] = {kHeart};
inline constexpr int kDowningSpots[] = {8, 12, 9, 13, 15, 18, kLShoe, kRShoe};

void NearbyOf(Handle who, std::vector<Handle>& out, size_t max);

// Relationship groups (layout from VISE docs/re-deep/ped-spawning-population, checked live 21:50: 64 groups, every
// entry's +0x10 equals its hash): sorted array at [title+0x92DAFF0] of {u32 hash, pad, group*}, count u16 at
// title+0x92DAFF8; group +0x14 u8 relations[300] indexed by the other group's +0x146 index. 4 = dislike, 5 = hate
// (22 groups toward PLAYER at 21:50; CIV 0).
inline struct RelCache {
    double at = -100;
    uint32_t player = 0;
    std::vector<std::pair<uint32_t, uint8_t>> stance;  // group -> its stance toward the player's group
} g_rel;

void RelRefresh(uint32_t playerGroup, double now);
int StanceToPlayer(uint32_t group);
bool PedAlive(Handle h);

// Jason or Lucia, whoever is being played: no ESP, no chams, no silent aim.
bool IsProtagonist(Handle ped);

}  // namespace features
