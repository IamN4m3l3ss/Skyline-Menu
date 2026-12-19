// The menu's picture through PengVIn's drawing calls, and its keys and buttons.
#include "render/overlay.h"

#include "core/core.h"
#include "features/features.h"
#include "pengvin/host.h"
#include "menu/input.h"
#include "menu/menu.h"
#include "render/gpu.h"

#include "fonts/BarlowCondensedBold.h"
#include "fonts/BarlowCondensedSemiBold.h"
#include "fonts/BarlowMedium.h"
#include "fonts/BarlowSemiBold.h"
#include <imgui.h>
#include <windows.h>
#include <xinput.h>

#include <algorithm>
#include <atomic>
#include <mutex>
#include <vector>

namespace pvk {  // pengvin/vk.cpp
void Chams(bool on);
void Stop();
uint64_t MaskAge();
bool GuiSubmit(const ImDrawData* d, float w, float h);  // true: the card draws the overlay (PengVIn's CPU drawing is left out)
void GuiTexture(uint32_t id, uint32_t w, uint32_t h, uint32_t x, uint32_t y, uint32_t rw, uint32_t rh, const uint8_t* px,
                size_t pitch, bool destroy);
}  // namespace pvk

namespace gpu {  // snapshots are D3D12 only; chams: pengvin/vk.cpp (dev core so far)
std::atomic<uint64_t> g_frameSeq{0};
void WantMask(bool on) { pvk::Chams(on); }
uint64_t MaskAge() { return pvk::MaskAge(); }
bool MaskPaused() { return false; }
void Shutdown() { pvk::Stop(); }
}  // namespace gpu

namespace overlay {
namespace {

// ------------------------------------------------------------------ input
std::atomic<bool> g_down[256], g_tapped[256];  // tapped: went down since the input thread last looked
bool g_seen[256];                              // input thread: held this round
std::atomic<uint8_t> g_blocked[256];
std::atomic<uint32_t> g_pads[8];  // XInput buttons, bit 16: a trigger
std::atomic<uint16_t> g_blockPad{0};
std::atomic<bool> g_blockTriggers{false}, g_eatClicks{false};

constexpr struct {
    uint32_t theirs, xinput;
} kButtons[] = {{pengvin::kMenu, XINPUT_GAMEPAD_START},        {pengvin::kView, XINPUT_GAMEPAD_BACK},
                {pengvin::kA, XINPUT_GAMEPAD_A},               {pengvin::kB, XINPUT_GAMEPAD_B},
                {pengvin::kX, XINPUT_GAMEPAD_X},               {pengvin::kY, XINPUT_GAMEPAD_Y},
                {pengvin::kUp, XINPUT_GAMEPAD_DPAD_UP},        {pengvin::kDown, XINPUT_GAMEPAD_DPAD_DOWN},
                {pengvin::kLeft, XINPUT_GAMEPAD_DPAD_LEFT},    {pengvin::kRight, XINPUT_GAMEPAD_DPAD_RIGHT},
                {pengvin::kLB, XINPUT_GAMEPAD_LEFT_SHOULDER},  {pengvin::kRB, XINPUT_GAMEPAD_RIGHT_SHOULDER},
                {pengvin::kLS, XINPUT_GAMEPAD_LEFT_THUMB},     {pengvin::kRS, XINPUT_GAMEPAD_RIGHT_THUMB}};

bool Focused() { return !g_focused || g_focused(); }

void Poll(double) {
    const bool focus = Focused();
    for (int vk = 0; vk < 256; ++vk) {
        if (!focus)
            g_down[vk] = false;  // its release goes to another window
        const bool tapped = g_tapped[vk].exchange(false);
        g_seen[vk] = focus && (g_down[vk] || tapped);
    }
}
bool KeyDown(int vk) { return vk >= 0 && vk < 256 && g_seen[vk]; }
void ReadPads(double, uint16_t& buttons, bool& trigger) {
    for (auto& p : g_pads) {
        const uint32_t v = p.load(std::memory_order_relaxed);
        buttons |= uint16_t(v), trigger |= (v >> 16) != 0;
    }
}
void Block(const uint8_t* keys, uint16_t buttons, bool triggers, bool hold, bool focus) {
    for (int vk = 0; vk < 256; ++vk)
        g_blocked[vk].store(keys[vk], std::memory_order_relaxed);
    g_blockPad = buttons, g_blockTriggers = triggers, g_eatClicks = hold && focus;
}

// ------------------------------------------------------------------ picture
std::mutex g_mutex;  // Draw against Shutdown
bool g_on = false;
ImGuiContext* g_ctx = nullptr;
double g_last = 0;
std::vector<pengvin::Vertex> g_vertices;
std::vector<uint32_t> g_indices;

void Setup() {
    IMGUI_CHECKVERSION();
    g_ctx = ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = io.LogFilename = nullptr;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures | ImGuiBackendFlags_RendererHasVtxOffset;
    ImGui::GetPlatformIO().Renderer_TextureMaxWidth = ImGui::GetPlatformIO().Renderer_TextureMaxHeight = pengvin::kMaxCanvas;
    ImFontConfig cfg;
    cfg.OversampleH = 2;
    auto add = [&](const unsigned char* data, unsigned size) {
        return io.Fonts->AddFontFromMemoryCompressedTTF(data, int(size), 20.0f, &cfg);
    };
    ImFont* body = add(BarlowMedium_compressed_data, BarlowMedium_compressed_size);
    ImFont* bold = add(BarlowSemiBold_compressed_data, BarlowSemiBold_compressed_size);
    ImFont* title = add(BarlowCondensedBold_compressed_data, BarlowCondensedBold_compressed_size);
    ImFont* heading = add(BarlowCondensedSemiBold_compressed_data, BarlowCondensedSemiBold_compressed_size);
    menu::SetFonts(body, bold, title, heading);
}

void UpdateTexture(const pengvin::Surface& s, ImTextureData& t) {
    if (t.Status == ImTextureStatus_WantCreate) {
        const uint32_t id = s.canvasCreate(s.ctx, uint32_t(t.Width), uint32_t(t.Height));
        if (!id || s.canvasUpdate(s.ctx, id, static_cast<uint8_t*>(t.GetPixels()), size_t(t.GetSizeInBytes()), uint32_t(t.GetPitch())) < 0)
            LOG_E("overlay: no canvas of %d x %d for the fonts", t.Width, t.Height);
        t.SetTexID(id);
        t.SetStatus(ImTextureStatus_OK);
        pvk::GuiTexture(id, uint32_t(t.Width), uint32_t(t.Height), 0, 0, uint32_t(t.Width), uint32_t(t.Height),
                        static_cast<const uint8_t*>(t.GetPixels()), size_t(t.GetPitch()), false);
    } else if (t.Status == ImTextureStatus_WantUpdates) {
        const ImTextureRect& r = t.UpdateRect;
        const size_t pitch = size_t(t.GetPitch());
        s.canvasUpdateRect(s.ctx, uint32_t(t.TexID), r.x, r.y, r.w, r.h, static_cast<uint8_t*>(t.GetPixelsAt(r.x, r.y)),
                           pitch * (r.h - 1) + size_t(r.w) * 4, uint32_t(pitch));
        pvk::GuiTexture(uint32_t(t.TexID), uint32_t(t.Width), uint32_t(t.Height), r.x, r.y, r.w, r.h,
                        static_cast<const uint8_t*>(t.GetPixelsAt(r.x, r.y)), pitch, false);
        t.SetStatus(ImTextureStatus_OK);
    } else if (t.Status == ImTextureStatus_WantDestroy && t.UnusedFrames > 0) {
        s.canvasDestroy(s.ctx, uint32_t(t.TexID));
        pvk::GuiTexture(uint32_t(t.TexID), 0, 0, 0, 0, 0, 0, nullptr, 0, true);
        t.SetTexID(ImTextureID_Invalid);
        t.SetStatus(ImTextureStatus_Destroyed);
    }
}

void DrawList(const pengvin::Surface& s, const ImDrawList& list) {
    for (const ImDrawCmd& cmd : list.CmdBuffer) {
        if (cmd.UserCallback || !cmd.ElemCount || cmd.ClipRect.z <= cmd.ClipRect.x || cmd.ClipRect.w <= cmd.ClipRect.y)
            continue;
        s.pushClip(s.ctx, cmd.ClipRect.x, cmd.ClipRect.y, cmd.ClipRect.z - cmd.ClipRect.x, cmd.ClipRect.w - cmd.ClipRect.y);
        // Only the command's own vertices, in pieces the host takes.
        for (unsigned done = 0; done < cmd.ElemCount;) {
            const unsigned n = std::min<unsigned>(cmd.ElemCount - done, 65535);  // whole triangles
            const ImDrawIdx* idx = list.IdxBuffer.Data + cmd.IdxOffset + done;
            const auto [lo, hi] = std::minmax_element(idx, idx + n);
            const unsigned first = *lo, count = *hi - first + 1;
            g_indices.resize(n);
            for (unsigned i = 0; i < n; ++i)
                g_indices[i] = idx[i] - first;
            g_vertices.resize(count);
            for (unsigned i = 0; i < count; ++i) {
                const ImDrawVert& v = list.VtxBuffer[int(cmd.VtxOffset + first + i)];
                const ImVec4 c = ImGui::ColorConvertU32ToFloat4(v.col);
                g_vertices[i] = {v.pos.x, v.pos.y, v.uv.x, v.uv.y, c.x, c.y, c.z, c.w};
            }
            s.drawMesh(s.ctx, uint32_t(cmd.GetTexID()), g_vertices.data(), count, g_indices.data(), n);
            done += n;
        }
        s.popClip(s.ctx);
    }
}

}  // namespace

bool OnKey(uintptr_t, uint8_t vk, bool down, uint16_t, uint8_t) {
    auto set = [&](int k) {
        g_down[k] = down;
        if (down)
            g_tapped[k] = true;
    };
    set(vk);
    if (vk >= VK_LSHIFT && vk <= VK_RMENU)
        set(VK_SHIFT + (vk - VK_LSHIFT) / 2);
    return down && g_blocked[vk].load(std::memory_order_relaxed);
}

bool OnMouse(uintptr_t, uint8_t buttons, int32_t, int32_t, int32_t wheel) { return g_eatClicks && (buttons || wheel); }

uint32_t OnPad(uintptr_t, uint32_t slot, bool connected, pengvin::Pad* pad) {
    if (slot >= std::size(g_pads))
        return 0;
    if (!connected || !pad)
        return g_pads[slot] = 0;
    uint32_t mine = 0, eat = 0;
    const uint16_t block = g_blockPad;
    for (auto& b : kButtons) {
        mine |= pad->buttons & b.theirs ? b.xinput : 0;
        eat |= block & b.xinput ? b.theirs : 0;
    }
    g_pads[slot] = mine | (pad->lt > 0.03f || pad->rt > 0.03f ? 0x10000u : 0);
    if (g_blockTriggers)
        pad->lt = pad->rt = 0;
    return eat;
}

std::atomic<uint64_t> g_frames{0}, g_drawn{0};
// Cost of our drawing per frame, menu closed [0] / open [1] (research: fps drop with the menu open, 2026-12-19)
std::atomic<uint64_t> g_costUs[2]{}, g_costFrames[2]{}, g_uploads[2]{}, g_uploadBytes[2]{}, g_verts[2]{};

void Draw(const pengvin::Surface& s) {
    g_frames.fetch_add(1, std::memory_order_relaxed);
    const double t0 = core::Host()->Now();
    std::lock_guard lock(g_mutex);
    if (!g_on || s.width < 1 || s.height < 1)
        return;
    if (!g_ctx)
        Setup();
    ImGui::SetCurrentContext(g_ctx);
    const double now = core::Host()->Now();
    const float dt = g_last > 0 ? float(std::clamp(now - g_last, 1e-4, 0.25)) : 1.0f / 60;
    g_last = now;
    menu::Update(input::Take(), now, dt);
    input::SetOpen(menu::Open());
    if (!menu::WantsDraw() && !features::WantsOverlay()) {
        pvk::GuiSubmit(nullptr, s.width, s.height);  // nothing: the card stops drawing the last frame
        return;
    }
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(s.width, s.height);
    io.DeltaTime = dt;
    ImGui::NewFrame();
    features::DrawOverlay(ImGui::GetBackgroundDrawList(), s.width, s.height, now);
    menu::Draw(ImGui::GetForegroundDrawList(), s.width, s.height, now, dt);
    ImGui::Render();
    const ImDrawData* data = ImGui::GetDrawData();
    const int open = menu::Open() ? 1 : 0;
    if (data->Textures)
        for (ImTextureData* t : *data->Textures)
            if (t->Status != ImTextureStatus_OK) {
                g_uploads[open].fetch_add(1, std::memory_order_relaxed);
                g_uploadBytes[open].fetch_add(uint64_t(t->Status == ImTextureStatus_WantUpdates ? t->UpdateRect.w * t->UpdateRect.h * 4
                                                                                              : t->GetSizeInBytes()),
                                              std::memory_order_relaxed);
                UpdateTexture(s, *t);
            }
    // On the card when it can (PengVIn rasterises mod drawing on the CPU: the menu halved the frame rate)
    if (!pvk::GuiSubmit(data, s.width, s.height))
        for (const ImDrawList* list : data->CmdLists)
            DrawList(s, *list);
    g_verts[open].fetch_add(uint64_t(data->TotalVtxCount), std::memory_order_relaxed);
    g_costUs[open].fetch_add(uint64_t((core::Host()->Now() - t0) * 1e6), std::memory_order_relaxed);
    g_costFrames[open].fetch_add(1, std::memory_order_relaxed);
    g_drawn.fetch_add(1, std::memory_order_relaxed);
}

#if SKYLINE_MCP
nlohmann::json Status() {
    return {{"host", "PengVIn"},
            {"ready", g_ctx != nullptr},
            {"presents_seen", g_frames.load()},
            {"frames_drawn", g_drawn.load()},
            {"cost", [] {
                 nlohmann::json c = nlohmann::json::object();
                 for (int i = 0; i < 2; ++i) {
                     const uint64_t n = std::max<uint64_t>(1, g_costFrames[i].exchange(0));
                     c[i ? "menu_open" : "menu_closed"] = {{"frames", n}, {"us_per_frame", g_costUs[i].exchange(0) / n},
                                                           {"uploads", g_uploads[i].exchange(0)}, {"upload_kb", g_uploadBytes[i].exchange(0) / 1024},
                                                           {"verts_per_frame", g_verts[i].exchange(0) / n}};
                 }
                 return c;
             }()},
            {"menu_open", menu::Open()},
            {"menu", menu::State()},
            {"features", features::Status()}};
}

nlohmann::json Inject(const std::vector<std::string>& keys) {
    const uint64_t start = g_frames.load();
    input::Inject(keys);
    for (int i = 0; i < 300 && input::Injected(); i++)  // one per drawn frame
        Sleep(10);
    nlohmann::json j = Status();
    j["frames_waited"] = g_frames.load() - start;
    return j;
}
#endif

bool Init() {
    input::Start({Poll, Focused, KeyDown, ReadPads, Block});
    {
        std::lock_guard lock(g_mutex);
        g_on = true;
    }
    LOG_I("overlay: menu on %s or %s", menu::HotkeyName(menu::kHotkeyKey | uint32_t(menu::OpenKey())).c_str(),
          menu::HotkeyName(menu::kHotkeyPad | menu::OpenPad()).c_str());
    return true;
}

void Shutdown() {
    input::Stop();
    std::lock_guard lock(g_mutex);
    g_on = false;
}

size_t Canvases(uint32_t* out, size_t cap) {
    std::lock_guard lock(g_mutex);
    size_t n = 0;
    if (g_ctx) {
        ImGui::SetCurrentContext(g_ctx);
        for (ImTextureData* t : ImGui::GetPlatformIO().Textures)
            if (t->TexID != ImTextureID_Invalid && n < cap)
                out[n++] = uint32_t(t->TexID);
    }
    return n;
}

}  // namespace overlay
