#pragma once
// What the game itself shows at the bottom right of the screen right now, and exactly where: its button prompts (DETONATE,
// RACE / DECLINE) and its cards (text messages, tips, calls). Prompts out in the world are drawn elsewhere and don't count.

namespace corner {

struct Box {
    float x0 = 0, y0 = 0, x1 = 0, y1 = 0;  // 0..1 of the picture's width / height
    bool operator==(const Box&) const = default;
};

bool Ready();        // the game's HUD is there; false: Shown says nothing
enum Kind { kButtons, kCards };
bool Shown(Kind kind, Box& b);  // false: nothing of that kind there

}  // namespace corner
