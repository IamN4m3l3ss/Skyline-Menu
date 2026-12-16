#pragma once
// Research tools for the MCP server: what is near the player, and what it is made of.
#include <nlohmann/json.hpp>

namespace features {

nlohmann::json NearbyVehiclesTool();
nlohmann::json NearbyPedsTool();
nlohmann::json DeleteVehicleTool(const nlohmann::json& args);  // the player's nearby vehicles (runs natives)

}  // namespace features
