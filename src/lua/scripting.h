#pragma once
// Lua scripts (Lua 5.4, third_party/lua): <home>/scripts/*.lua, each in its own state, reloaded when the file changes.
// They add speedometer styles. API: LUA.md.
#include <imgui.h>

namespace lua {

void BuildMenu(int page);                          // build time: the page that lists the scripts
void Tick();                                       // script thread, every frame: loads / reloads, draws the picked style
void Draw(ImDrawList* dl, float w, float h);       // render thread: what the style drew last
bool WantsOverlay();
void Shutdown();                                   // core unload (script thread gone)

}  // namespace lua
