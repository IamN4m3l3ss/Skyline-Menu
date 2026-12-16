#pragma once
// Relationship and criminal profiles.
#include <atomic>
#include <cstdint>

namespace features {

inline std::atomic<int> g_relValue{50};
inline std::atomic<bool> g_relLock{false};

uintptr_t StoryObject();

// Kerosene src/relationship.cpp (MIT; method from oakboat/gta6master, MIT): widen the story range and clear the
// "no changes" byte, set, put both back at once (the value stays), then the matching grade.
bool RelSet(int v, bool quiet);
void RelStep(double now);

inline const char* const kStoryName[2] = {"Jason", "Lucia"};
inline const char* const kProfileName[5] = {"Professional", "Hardened", "Violent", "Psycho", "Irredeemable"};
inline std::atomic<int> g_profilePick[2] = {0, 0};  // Jason, Lucia
inline std::atomic<bool> g_profileLock{false};
inline int g_profileLocked[2] = {-1, -1};

int ProfileOf(int who);
bool ProfileSet(int who, int pick, bool quiet);
void ProfileStep(double now);

}  // namespace features
