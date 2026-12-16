#pragma once
// The menu overlay: draws the menu (menu.h) with Dear ImGui into the host's swapchain back buffer from the loader's
// Present hook (gfx.cpp), on the host's graphics queue. Its own input thread reads the keyboard (while the game window
// has focus) and XInput pads, and has the loader hide the menu's keys and buttons from the host while the menu is open.
#include <nlohmann/json.hpp>

#include <string>
#include <vector>

namespace overlay {

bool Init();      // never fatal
void Shutdown();  // unhooks (waits for a running Present), releases GPU objects, stops the input thread
nlohmann::json Status();
nlohmann::json SpotShot();  // debug: the mask and the weak spots of one drawn frame
nlohmann::json Inject(const std::vector<std::string>& keys);  // MCP: queue menu keys, wait for them

}  // namespace overlay
