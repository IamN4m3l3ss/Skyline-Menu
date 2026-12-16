#pragma once
// Camera features: First Person (the game's own first-person view, which the game ships but doesn't offer) and the
// gameplay field of view. Script thread unless noted.
#include <cstdint>
#include <string>

namespace camera {

void Tick(bool inVehicle, double now);  // script thread, every frame: hooks installed lazily, state applied
void Shutdown();                         // first person back off, handlers cleared

void SetFirstPerson(bool on);    // any thread
void SetFirstPersonInVehicles(bool on);
// Field of view per view: 0 = the game's, else degrees (the game uses about 50; aiming zoom scales along).
enum FovView { kFpFoot, kFpVehicle, kTpFoot, kTpVehicle, kFovViews };
void SetFov(FovView view, int degrees);
bool InFirstPerson();          // any thread: the view is first person now (mode 2)
// The final cameras of the last frames, numbered by gpu::g_frameSeq (any thread). Positions are relative to a moving
// origin that snaps to multiples of 32 m (checked against the game's own projection, 2026-12-15).
struct View {
    float m[16];  // rows: right, forward, up, position
    float fov;    // vertical degrees
    uint64_t seq = 0;
};
bool ViewAt(uint64_t seq, View& out);
// Another counter that goes up once a frame (game frames, shown pictures), put into camera numbers. Which camera is the
// newest at that moment differs by one from frame to frame (threads), so the usual difference is used, and it only
// changes when another one has clearly taken over (a frame was left out somewhere). One thread each.
class InStep {
public:
    uint64_t operator()(uint64_t count);

private:
    int64_t diff_[128] = {};
    uint64_t n_ = 0;
    int64_t usual_ = 0;
};
std::string FirstPersonStatus();  // any thread: "Off", "First person", "Switching...", or why not

}  // namespace camera
