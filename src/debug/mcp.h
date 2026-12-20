#pragma once
// Dev builds: the MCP server for research tools (a Unix socket in the home folder: PengVIn gives the game a network of
// its own; dev/tools/mcp-bridge.py makes it http://127.0.0.1:<port>/mcp outside).
namespace mcp {
void Start();
void Stop();
}  // namespace mcp
