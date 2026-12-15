// First Person: the on-foot camera component keeps its view mode at +0x98 (0 third person, 2 first person), the
// previous at +0x9C, a one-shot override at +0xA4 (-1 none) and the requested mode at +0xA8 (-1 no request). Its
// per-frame update (vtable slot 5, title+0x42240E0) calls the view-mode switch (title+0xAA00F0, its only caller,
// at title+0x4224457) with the component in rcx; when the effective request differs from the current mode the switch
// runs the game's own switching (head hiding, aim, controls). Found by ChuangHoward902/first-person-native (MIT) and
// documented by Kerosene (MIT, ACDevkit) firstperson.cpp; checked here in the pristine image (2026-12-14): the switch's
// 32 bytes are unique, `cmp dword [rsi+0x98], 2` at +0x41, vtable title+0x65B7D70 slot 5 = the update.
// Skyline's way in: a loader pre-call hook on the switch. The handler checks the component's vtable and writes the
// request right before the switch reads it (no call-site patch, nothing to put back but the request).
// Off: request third person until the view has switched, then the game's own value again (-1 never switches back).
// (_SET_VIEW_MODE_FIRST_PERSON sets +0x98 directly through title+0x5711080 and skips the switching logic: not used.)
//
// Field of view: GET_GAMEPLAY_CAM_FOV reads [[title+0x99FECE8]+0x1D0] = the gameplay camera's frame (+0x180: matrix
// +0x00, position +0x30, FOV +0x50, near +0x54, far +0x58); the final rendered frame is a global at title+0xA02CF40
// (GET_FINAL_RENDERED_CAM_FOV reads its +0x50). Frames are copied by title+0x53AF8B0 (dst, src). Measured live
// (2026-12-14 19:56, a pre-call hook recording (dst, src) for 3 s): every frame the camera writes its own frame, then
// a worker copies it into a local on its stack and copies that local into the final frame. FOV: in the copy whose
// destination is the final frame, the source's FOV is scaled. The source is that fresh temporary, so nothing feeds
// back into the camera (no compounding) and every reader of the final frame sees the same FOV; aim zoom scales along.
#include "core/camera.h"

#include "core/core.h"
#include "core/gpu.h"
#include "core/probe.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>
#include <vector>

namespace camera {
namespace {

constexpr uint32_t kSwitchRva = 0xAA00F0, kVtableRva = 0x65B7D70;
const char kSwitchSig[] =
    "56 57 53 48 83 EC 20 48 89 CE 8B 89 A4 00 00 00 8B 9E A8 00 00 00 89 DA E8 B3 01 00 00 48 89 F1";
constexpr uint32_t kModeOff = 0x98, kRequestOff = 0xA8;
constexpr int kFirst = 2, kThird = 0;

constexpr uint32_t kCopyRva = 0x53AF8B0, kFinalFrameRva = 0xA02CF40;
const char kCopySig[] =  // 56+ bytes unique in .text (32 match 75 times)
    "48 83 EC 78 C5 78 29 64 24 60 C5 78 29 5C 24 50 C5 78 29 54 24 40 C5 78 29 4C 24 30 C5 78 29 44 "
    "24 20 C5 F8 29 7C 24 10 C5 F8 29 34 24 C5 F8 28 42 30 C5 D8 57 E4 C4 E2 79 18 2D 59 76 C1 00 C5";

uintptr_t g_base = 0;
int g_state = 0;  // 0 not yet, 1 hooked, -1 unavailable
std::string g_why;
int32_t g_switchSlot = -1, g_copySlot = -1;
uintptr_t g_vtable = 0;

// Shared with the hook handler (the game's camera thread).
std::atomic<bool> g_want{false}, g_inVehicles{false}, g_paused{false};
std::atomic<uintptr_t> g_comp{0};
std::atomic<bool> g_applied{false}, g_restoring{false};
std::atomic<int> g_saved{-1}, g_restoreFrames{0}, g_mode{-1};
std::atomic<uint64_t> g_switchCalls{0};

void OnSwitch(void*, const SkyPreCallRegs* r) {
    uintptr_t c = r->rcx;
    uintptr_t vt = 0;
    if (!c || !probe::Read(c, &vt, sizeof vt) || vt != g_vtable)
        return;
    g_switchCalls.fetch_add(1, std::memory_order_relaxed);
    if (g_comp.load(std::memory_order_relaxed) != c) {  // a new component (new character, death, a loaded save)
        g_comp = c;
        g_applied = false;
        g_restoring = false;
    }
    auto* req = reinterpret_cast<volatile int32_t*>(c + kRequestOff);
    int mode = *reinterpret_cast<volatile int32_t*>(c + kModeOff);
    g_mode.store(mode, std::memory_order_relaxed);
    bool want = g_want.load(std::memory_order_relaxed) && !g_paused.load(std::memory_order_relaxed);
    if (want) {
        if (!g_applied) {
            int cur = *req;
            g_saved = cur == kFirst ? -1 : cur;
            g_applied = true;
        }
        g_restoring = false;
        *req = kFirst;
    } else if (g_applied) {
        int saved = g_saved.load();
        int to = saved >= 0 && saved != kFirst ? saved : kThird;
        if (*req == kFirst)
            *req = to;
        g_applied = false;
        g_restoring = to != saved;
        g_restoreFrames = 240;
    } else if (g_restoring) {
        if (mode != kFirst || g_restoreFrames.fetch_sub(1) <= 0) {
            if (*req == kThird)
                *req = g_saved.load();
            g_restoring = false;
        }
    }
}

// --- field of view: scale on the copy into the final frame (game's camera / render worker threads).
std::atomic<float> g_fovScale[kFovViews] = {1.0f, 1.0f, 1.0f, 1.0f};
std::atomic<bool> g_inVehicle{false};
uintptr_t g_final = 0;  // set before the handler

std::mutex g_viewMutex;
View g_views[64];

void KeepView(uintptr_t frame) {
    std::lock_guard<std::mutex> lock(g_viewMutex);
    uint64_t seq = gpu::g_frameSeq.load(std::memory_order_relaxed) + 1;
    View& v = g_views[seq % 64];
    std::memcpy(v.m, reinterpret_cast<const void*>(frame), sizeof v.m);
    v.fov = *reinterpret_cast<const float*>(frame + 0x50);
    v.seq = seq;
    gpu::g_frameSeq.store(seq, std::memory_order_release);
}

void ScaleFov(const SkyPreCallRegs* r);

void OnCopy(void*, const SkyPreCallRegs* r) {
    if (r->rcx != g_final || !r->rdx)
        return;
    ScaleFov(r);
    KeepView(r->rdx);
}

void ScaleFov(const SkyPreCallRegs* r) {
    // Which view (owner, 2026-12-14: one value each for first / third person, on foot / in vehicles). First person =
    // the on-foot camera component in mode 2.
    bool fp = g_mode.load(std::memory_order_relaxed) == kFirst;
    bool veh = g_inVehicle.load(std::memory_order_relaxed);
    float k = g_fovScale[fp ? (veh ? kFpVehicle : kFpFoot) : (veh ? kTpVehicle : kTpFoot)].load(std::memory_order_relaxed);
    if (k == 1.0f)
        return;
    auto* fov = reinterpret_cast<volatile float*>(r->rdx + 0x50);
    float f = *fov;
    if (f > 1.0f && f < 170.0f)
        *fov = std::clamp(f * k, 5.0f, 150.0f);
}

bool SigOk(uintptr_t at, const char* sig, bool& rehook, std::string& why) {
    std::vector<int> pat = probe::ParsePattern(sig);
    std::vector<uint8_t> shipped(pat.size()), live(pat.size());
    if (!probe::PristineRead(at, shipped.data(), shipped.size()) || !probe::Read(at, live.data(), live.size())) {
        why = "bytes unreadable";
        return false;
    }
    for (size_t i = 0; i < pat.size(); i++)
        if (pat[i] >= 0 && shipped[i] != uint8_t(pat[i])) {
            why = "shipped bytes differ from the expected ones";
            return false;
        }
    rehook = live[0] == 0xE9 && std::memcmp(live.data() + 5, shipped.data() + 5, live.size() - 5) == 0;
    if (!rehook && std::memcmp(live.data(), shipped.data(), live.size()) != 0) {
        why = "live bytes differ from the shipped ones (patched by someone else?)";
        return false;
    }
    return true;
}

int32_t Hook(uint32_t rva, const char* sig, const char* name, SkyPreCallFn fn, std::string& why) {
    const SkyHostApi* h = core::Host();
    bool rehook = false;
    if (!SigOk(g_base + rva, sig, rehook, why)) {
        why = std::string(name) + ": " + why;
        return -1;
    }
    std::vector<int> pat = probe::ParsePattern(sig);
    std::vector<uint8_t> shipped(pat.size());
    probe::PristineRead(g_base + rva, shipped.data(), shipped.size());
    char err[256] = {};
    int32_t slot = h->HookPreCall(g_base + rva, shipped.data(), 32, name, err, sizeof err);
    if (slot < 0 || !h->HookSetHandler(slot, fn, nullptr)) {
        why = std::string(name) + ": " + (slot < 0 ? err : "handler not set");
        return -1;
    }
    return slot;
}

bool Ready(double now) {
    if (g_state)
        return g_state > 0;
    const SkyHostApi* h = core::Host();
    if (!SKY_HOST_HAS(h, HookPreCall) || !SKY_HOST_HAS(h, HookSetHandler)) {
        g_why = "the running loader has no hook support";
        g_state = -1;
        return false;
    }
    probe::Module t;
    if (!probe::Title(t)) {
        g_why = "title image not found";
        return false;  // try again
    }
    g_base = t.base;
    g_vtable = g_base + kVtableRva;
    // The switch's only caller is the component's update, slot 5 of the vtable (read live).
    uintptr_t slot5 = 0;
    if (!probe::Read(g_vtable + 5 * 8, &slot5, 8) || slot5 != g_base + 0x42240E0) {
        g_why = "the camera component's vtable is not the expected one";
        g_state = -1;
        LOG_W("camera: first person UNAVAILABLE: %s", g_why.c_str());
        return false;
    }
    std::string why;
    g_switchSlot = Hook(kSwitchRva, kSwitchSig, "view-mode switch", OnSwitch, why);
    if (g_switchSlot < 0) {
        g_why = why;
        g_state = -1;
        LOG_W("camera: first person UNAVAILABLE: %s", g_why.c_str());
        return false;
    }
    g_state = 1;
    LOG_I("camera: view-mode switch hooked (slot %d)", g_switchSlot);
    g_final = g_base + kFinalFrameRva;
    g_copySlot = Hook(kCopyRva, kCopySig, "camera frame copy", OnCopy, why);
    if (g_copySlot < 0)
        LOG_W("camera: field of view UNAVAILABLE: %s", why.c_str());
    else
        LOG_I("camera: frame copy hooked (slot %d)", g_copySlot);
    return true;
}

}  // namespace

void SetFirstPerson(bool on) { g_want = on; }
void SetFov(FovView view, int degrees) {
    if (view >= 0 && view < kFovViews)
        g_fovScale[view] = degrees > 0 ? std::clamp(degrees, 20, 120) / 50.0f : 1.0f;
}
void SetFirstPersonInVehicles(bool on) { g_inVehicles = on; }

bool ViewAt(uint64_t seq, View& out) {
    std::lock_guard<std::mutex> lock(g_viewMutex);
    const View& v = g_views[seq % 64];
    if (!seq || v.seq != seq)
        return false;
    out = v;
    return std::isfinite(v.fov) && v.fov > 1 && v.fov < 170;
}

bool InFirstPerson() { return g_mode.load(std::memory_order_relaxed) == kFirst; }

std::string FirstPersonStatus() {
    if (g_state < 0)
        return "Unavailable: " + g_why;
    if (!g_want)
        return "Off";
    if (g_paused)
        return "Paused (in a vehicle)";
    if (!g_comp)
        return "Finding the camera...";
    return g_mode.load() == kFirst ? "First person" : "Switching...";
}

void Tick(bool inVehicle, double now) {
    if (!Ready(now))
        return;
    g_paused = inVehicle && !g_inVehicles.load();
    g_inVehicle = inVehicle;
    static int lastMode = -2;
    static uintptr_t lastComp = 0;
    int m = g_mode.load();
    uintptr_t c = g_comp.load();
    if (m != lastMode || c != lastComp) {
        LOG_I("camera: view mode %d (%s) on component %p, first person %s", m,
              m == kFirst ? "first person" : m == kThird ? "third person" : "?", reinterpret_cast<void*>(c),
              g_want.load() ? (g_paused.load() ? "paused" : "on") : "off");
        lastMode = m;
        lastComp = c;
    }
}

void Shutdown() {
    const SkyHostApi* h = core::Host();
    if (g_copySlot >= 0)
        h->HookSetHandler(g_copySlot, nullptr, nullptr);
    if (g_switchSlot >= 0) {
        h->HookSetHandler(g_switchSlot, nullptr, nullptr);  // waits until the handler isn't running
        uintptr_t c = g_comp.load(), vt = 0;
        if (g_applied && c && probe::Read(c, &vt, 8) && vt == g_vtable) {
            // Third person requested: the switch runs the game's own switching back. Left at 0 (not -1), as -1 would
            // never switch back; the next core puts the game's value back when it turns first person off.
            int32_t to = g_saved.load() >= 0 && g_saved.load() != kFirst ? g_saved.load() : kThird;
            *reinterpret_cast<volatile int32_t*>(c + kRequestOff) = to;
            LOG_I("camera: first person off for the unload (request %d)", to);
        }
    }
    g_applied = false;
    g_comp = 0;
}

}  // namespace camera
