// Core side of the PengVIn host: what the core needs from PengVIn directly, and the overlay entry points.
#include "pengvin/host.h"

#include "core/core.h"

#include <string>

// compat.cpp: ReadProcessMemory / WriteProcessMemory go through these once the host is known.
extern bool (*g_pvRead)(uintptr_t, uint8_t*, size_t);
extern bool (*g_pvWrite)(uintptr_t, const uint8_t*, size_t);

namespace {
const pengvin::Host* g_pv = nullptr;
std::wstring g_db;
}  // namespace

namespace script {
uintptr_t HostTls() { return g_pv->memory.titleTls(); }
}  // namespace script

namespace core {
std::wstring DbDir() { return g_db; }
}  // namespace core

void SkylinePengvinAttach(const pengvin::Host* host) {
    g_pv = host;
    g_pvRead = host->memory.read;
    g_pvWrite = host->memory.write;
    g_db = core::Widen(std::string(host->modDir.data, host->modDir.len)) + L"/db/";
    overlay::g_focused = host->input.focused;
}

const SkyPvOverlay* SkylinePengvinOverlay() {
    static const SkyPvOverlay kOverlay{overlay::Draw, overlay::OnKey, overlay::OnMouse, overlay::OnPad, overlay::Canvases};
    return &kOverlay;
}
