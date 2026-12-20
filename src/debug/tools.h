#pragma once
// Dev builds: the research tools the MCP server offers.
#include <nlohmann/json.hpp>

#include <atomic>
#include <vector>

namespace tools {

struct Tool {
    const char* name;
    const char* description;
    nlohmann::json schema;
    bool readOnly;
    nlohmann::json (*fn)(const nlohmann::json& args);
};
const std::vector<Tool>& All();

inline std::atomic<bool> g_nativeCalls{false};  // [MCP] NativeCalls=1: tools that run game code

}  // namespace tools
