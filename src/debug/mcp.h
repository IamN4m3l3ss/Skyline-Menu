#pragma once
#include <string>

// In-game MCP server (Streamable HTTP, JSON responses) on 127.0.0.1:<port>/mcp, bearer token from
// <home>\settings\skyline.ini. Binds loopback only, rejects non-localhost Origins.
//   claude mcp add --transport http skyline http://127.0.0.1:27020/mcp --header "Authorization: Bearer <token>"
namespace mcp {

void Start();
void Stop();  // closes the sockets and joins the server thread

}  // namespace mcp
