#pragma once
// Lua scripts (Lua 5.4, third_party/lua): <home>/scripts/*.lua, each in its own state, reloaded when the file changes.
// They call natives, read / write memory, add items to the Scripts tab and draw on screen. API: LUA.md.
#include <imgui.h>

namespace lua {

void BuildMenu(int tab);                           // build time: the Scripts tab and the pages scripts can fill
void Tick();                                       // script thread, every frame: loads / reloads, runs the scripts
void Draw(ImDrawList* dl, float w, float h);       // render thread: what the scripts drew last
bool WantsOverlay();
void Shutdown();                                   // core unload (script thread gone)

}  // namespace lua
