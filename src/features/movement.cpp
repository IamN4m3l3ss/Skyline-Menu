#include "features/movement.h"

#include "core/core.h"
#include "features/player.h"
#include "features/speedo.h"
#include "features/vehicle.h"
#include "game/calls.h"
#include "game/native_list.h"
#include "features/teleport.h"
#include "menu/overlay.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>

namespace features {

// Every native here was read offline before use (handler and worker null-check the ped / vehicle).
// On foot GTA VI moves a ped by its animation, so speed and jumps are shaped with
// APPLY_FORCE_TO_ENTITY, after Kerosene's in-game measurements (MIT, src/player.cpp: Run Speed, Super Jump):
//  - SET_PED_MOVE_RATE_OVERRIDE is clamped to 1.15 by the game (read: title+0x4BE35C0 against [title+0x616264C]);
//  - on the ground SET_ENTITY_VELOCITY is overwritten by the animation the next frame; a relative force of type 1
//    adds about 0.8 m/s per unit for as long as it lasts;
//  - in a jump the game pulls the ped down about 3x gravity and soon ignores SET_ENTITY_VELOCITY, but a world force
//    still works (a push of 1 adds about 0.2 m/s in a frame).
// Nothing here freezes the player (FREEZE_ENTITY_POSITION leaves a script lock on the player: see teleport.h).

namespace {

bool Is(const Nat& n, Handle e) { return CallInt(n, Args().h(e)) & 0xFF; }
bool Dying(Handle p) { return CallInt(N_DEAD_OR_DYING, Args().h(p).b(true)) & 0xFF; }

bool CamAngles(float& pitch, float& yaw) {
    uint64_t r[16] = {};
    if (!Call(N_CAM_ROT, Args().i(2), r))
        return false;
    pitch = std::bit_cast<float>(uint32_t(r[0]));
    yaw = std::bit_cast<float>(uint32_t(r[1]));
    return std::isfinite(pitch + yaw);
}

V3 SpeedVector(Handle e) {  // world space
    V3 v;
    if (!CallV3(N_ENTITY_SPEED_VECTOR, Args().h(e).b(false), v) || !std::isfinite(v.x + v.y + v.z))
        return {};
    return v;
}

void SetVelocity(Handle e, float x, float y, float z) { Call(N_SET_VELOCITY, Args().h(e).v3(x, y, z)); }

// APPLY_FORCE_TO_ENTITY(entity, type 1, force, offset 0, bone 0, direction relative, ..., as Kerosene calls it)
void Push(Handle e, float x, float y, float z, bool relative) {
    Call(N_APPLY_FORCE, Args().h(e).i(1).v3(x, y, z).v3(0, 0, 0).i(0).b(relative).b(true).b(true).b(false).b(true));
}

void Invincible(Handle e, bool on) { Call(N_SET_ENTITY_INVINCIBLE, Args().h(e).b(on)); }

// ------------------------------------------------------------------ flying (noclip and vehicle fly)
// The flown entity has no collision (noclip only) and no gravity, and is put where we keep it every frame (noclip) or
// given the speed asked (vehicle fly). Released with collision and gravity back and no speed; it stays invincible
// until it lands (8 s at most), so a high exit doesn't kill.
struct Fly {
    bool on = false, noclip = false;
    Handle ent, ped;  // ped: you, when ent is your vehicle
    V3 pos, last;
    int frames = 0;
    bool logged = false;
    Handle landEnt, landPed;
    double landUntil = 0;  // g_playTime
};
Fly g_nc, g_vf;

void Grab(Fly& f, Handle e, Handle seated, bool noclip) {
    f.on = true;
    f.noclip = noclip;
    f.ent = e;
    f.ped = seated;
    f.frames = 0;
    EntityPos(e, f.pos.x, f.pos.y, f.pos.z);
    f.last = f.pos;
    if (noclip)
        Call(N_DISABLE_COLLISION, Args().h(e).b(false).b(false));
    Call(N_SET_HAS_GRAVITY, Args().h(e).b(false));
    Invincible(e, true);
    if (seated)
        Invincible(seated, true);
    LOG_I("features: %s on (%s)", noclip ? "noclip" : "vehicle fly", seated || !noclip ? "vehicle" : "on foot");
}

void Landed(Fly& f) {
    const Handle me = PlayerPed();
    const bool god = g_god.want.load(std::memory_order_relaxed), vehGod = g_vehGod.load(std::memory_order_relaxed);
    if (Exists(f.landEnt) && !(f.landEnt == me ? god : vehGod))
        Invincible(f.landEnt, false);
    if (Exists(f.landPed) && !god)
        Invincible(f.landPed, false);
    f.landEnt = f.landPed = {};
    f.landUntil = 0;
}

void LetGo(Fly& f) {
    if (Exists(f.ent)) {
        if (f.noclip)
            Call(N_DISABLE_COLLISION, Args().h(f.ent).b(true).b(false));
        Call(N_SET_HAS_GRAVITY, Args().h(f.ent).b(true));
        SetVelocity(f.ent, 0, 0, 0);
    }
    if (f.landUntil && !(f.landEnt == f.ent && f.landPed == f.ped))
        Landed(f);  // the one before, still falling: its protection would never be taken away
    // Again: what is let go now can be part of what has just landed.
    if (Exists(f.ent))
        Invincible(f.ent, true);
    if (Exists(f.ped))
        Invincible(f.ped, true);
    f.landEnt = f.ent;
    f.landPed = f.ped;
    f.landUntil = g_playTime + 8.0;
    LOG_I("features: %s off", f.noclip ? "noclip" : "vehicle fly");
    f.on = false;
    f.ent = f.ped = {};
}

void Landing(Fly& f) {
    if (!f.landUntil || (Exists(f.landEnt) && Is(N_IN_AIR, f.landEnt) && g_playTime < f.landUntil))
        return;
    Landed(f);
}

void NoclipStep(Handle ped, float dt, int frame) {
    Fly& f = g_nc;
    Landing(f);
    if (!g_noclip.load(std::memory_order_relaxed)) {
        if (f.on)
            LetGo(f);
        return;
    }
    if (Dying(ped)) {
        g_noclip = false;
        return;
    }
    const Handle veh = PlayerVehicle(ped), want = veh ? veh : ped;
    if (!f.on || !(f.ent == want) || !Exists(f.ent)) {
        if (f.on)
            LetGo(f);
        Grab(f, want, veh ? ped : Handle{}, true);
    }
    float pitch, yaw;
    if (!CamAngles(pitch, yaw))
        return;
    V3 at;
    EntityPos(f.ent, at.x, at.y, at.z);
    if (Dist(at, f.last) > 3.0f)
        f.pos = at;  // something else moved it (a teleport): carry on from there
    const overlay::Move m = overlay::MoveInput();
    const float v = std::clamp(g_noclipSpeed.load(), 1.0f, 200.0f) * (m.fast ? 4.0f : 1.0f) * (m.slow ? 0.25f : 1.0f) * dt;
    const float fx = -std::sin(yaw) * std::cos(pitch), fy = std::cos(yaw) * std::cos(pitch), fz = std::sin(pitch);
    const float rx = std::cos(yaw), ry = std::sin(yaw);
    f.pos.x += (fx * m.fwd + rx * m.side) * v;
    f.pos.y += (fy * m.fwd + ry * m.side) * v;
    f.pos.z += (fz * m.fwd + m.up) * v;
    Call(N_SET_COORDS_HEADING, Args().h(f.ent).v3(f.pos.x, f.pos.y, f.pos.z).f(yaw).b(false).b(false).f(0.0f));
    SetVelocity(f.ent, 0, 0, 0);
    EntityPos(f.ent, f.last.x, f.last.y, f.last.z);
    if (!f.logged && (m.fwd || m.side || m.up)) {
        f.logged = true;
        LOG_I("features: noclip: wanted (%.1f, %.1f, %.1f), now at (%.1f, %.1f, %.1f), was (%.1f, %.1f, %.1f)",
              double(f.pos.x), double(f.pos.y), double(f.pos.z), double(f.last.x), double(f.last.y), double(f.last.z),
              double(at.x), double(at.y), double(at.z));
    }
    if (++f.frames % 30 == 0) {  // the game's scripts can set these back
        Call(N_DISABLE_COLLISION, Args().h(f.ent).b(false).b(false));
        Call(N_SET_HAS_GRAVITY, Args().h(f.ent).b(false));
        Invincible(f.ent, true);
        if (f.ped)
            Invincible(f.ped, true);
    }
    (void)frame;
}

// Vehicle fly: the vehicle you're in keeps its collision, has no gravity, faces where the camera looks and goes
// at the speed asked; with nothing pressed it hovers in place.
void VehicleFlyStep(Handle ped) {
    Fly& f = g_vf;
    Landing(f);
    const Handle veh = g_vehFly.load(std::memory_order_relaxed) && !g_noclip.load(std::memory_order_relaxed)
                           ? PlayerVehicle(ped)
                           : Handle{};
    if (!veh) {
        if (f.on)
            LetGo(f);
        return;
    }
    if (!f.on || !(f.ent == veh) || !Exists(f.ent)) {
        if (f.on)
            LetGo(f);
        Grab(f, veh, ped, false);
    }
    float pitch, yaw;
    if (!CamAngles(pitch, yaw))
        return;
    const overlay::Move m = overlay::MoveInput();
    const float speed = std::clamp(g_flySpeed.load(), 5.0f, 300.0f) * (m.fast ? 2.5f : 1.0f) * (m.slow ? 0.3f : 1.0f);
    const float fx = -std::sin(yaw) * std::cos(pitch), fy = std::cos(yaw) * std::cos(pitch), fz = std::sin(pitch);
    const float rx = std::cos(yaw), ry = std::sin(yaw);
    const float vx = (fx * m.fwd + rx * m.side * 0.5f) * speed, vy = (fy * m.fwd + ry * m.side * 0.5f) * speed,
                vz = (fz * m.fwd + m.up * 0.5f) * speed;
    // Nose follows the camera's pitch only while going forward or back; level while hovering.
    Call(N_SET_ENTITY_ROTATION, Args().h(veh).v3(m.fwd != 0 ? pitch * 0.6f : 0.0f, 0, yaw).i(2).b(false));
    SetVelocity(veh, vx, vy, vz);
    if (++f.frames % 30 == 0) {
        Call(N_SET_HAS_GRAVITY, Args().h(veh).b(false));
        Invincible(veh, true);
    }
}

// ------------------------------------------------------------------ run and swim speed
struct Boost {
    Handle ped;
    float integ = 0, ramp = 0, groundSpeed = 0, sincePush = 99;
    bool told = false;
};
Boost g_run;

void RunStep(Handle ped, float dt) {
    const float mult = std::clamp(g_runSpeed.load(), 1.0f, 5.0f);
    Boost& b = g_run;
    if (!(b.ped == ped))
        b = Boost{ped};
    if (mult <= 1.001f) {
        if (b.ramp > 0 || b.sincePush < 99) {
            Call(N_MOVE_RATE, Args().h(ped).f(1.0f));
            b = Boost{ped};
        }
        return;
    }
    b.sincePush += dt;
    Call(N_MOVE_RATE, Args().h(ped).f(std::min(mult, 1.15f)));
    const V3 v = SpeedVector(ped);
    const float hs = std::hypot(v.x, v.y);
    const bool air = Is(N_IN_AIR, ped) || Is(N_PED_FALLING, ped) || Is(N_JUMPING, ped);
    if (air || !Is(N_ON_FOOT, ped) || Is(N_PED_RAGDOLL, ped) || Is(N_SWIMMING, ped) || Is(N_CLIMBING, ped) ||
        Is(N_VAULTING, ped) || g_nc.on) {
        b.integ = b.ramp = 0;
        // Just left the ground after a push: the push mustn't carry into the air (it adds up there).
        if (air && b.sincePush < 0.6f && hs > b.groundSpeed + 0.5f && hs > 0.1f) {
            const float k = b.groundSpeed / hs;
            SetVelocity(ped, v.x * k, v.y * k, v.z);
            if (!b.told)
                LOG_I("features: run speed: in the air at %.1f m/s, held to %.1f", double(hs), double(b.groundSpeed));
            b.told = true;
        }
        return;
    }
    b.told = false;
    b.groundSpeed = hs;
    const float base = Is(N_SPRINTING, ped) ? 7.0f : Is(N_RUNNING, ped) ? 4.5f : Is(N_WALKING, ped) ? 1.6f : 0.0f;
    if (base <= 0 || hs < 0.5f * base) {  // standing, stopping, or pushing into a wall
        b.integ = b.ramp = 0;
        return;
    }
    constexpr float kPerUnit = 0.8f, kMaxForce = 70.0f, kIntegral = 2.5f, kRamp = 0.3f;
    const float target = base * mult;
    b.groundSpeed = std::min(hs, target);
    const float ff = (target - base) / kPerUnit;
    b.integ = std::clamp(b.integ + kIntegral * (target - hs) * dt / kPerUnit, -ff, kMaxForce);
    b.ramp = std::min(1.0f, b.ramp + dt / kRamp);
    const float force = std::clamp((ff + b.integ) * b.ramp, 0.0f, kMaxForce);
    if (force <= 0)
        return;
    V3 fw;
    if (!CallV3(N_FORWARD_VECTOR, Args().h(ped), fw))
        return;
    // the way you're moving, in your own frame (x right, y forward)
    const float lx = (v.x * fw.y - v.y * fw.x) / hs, ly = (v.x * fw.x + v.y * fw.y) / hs;
    Push(ped, lx * force, ly * force, 0, true);
    b.sincePush = 0;
}

// Swimming: no measurements to go on (Kerosene has none), so a plain push the way you swim, in world space (up and
// down too under water), proportional to the extra speed asked; the speed is logged once to tune it.
double g_swimLog = 0;

void SwimStep(Handle ped, double now) {
    const float mult = std::clamp(g_swimSpeed.load(), 1.0f, 5.0f);
    if (mult <= 1.001f || !Is(N_SWIMMING, ped))
        return;
    const V3 v = SpeedVector(ped);
    const bool under = Is(N_UNDERWATER, ped);
    const float s = under ? std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z) : std::hypot(v.x, v.y);
    if (s < 0.4f)
        return;
    const float force = std::min(40.0f, (mult - 1.0f) * 2.5f);
    Push(ped, v.x / s * force, v.y / s * force, under ? v.z / s * force : 0, false);
    if (now > g_swimLog) {
        g_swimLog = now + 5;
        LOG_I("features: swim speed x%.1f: %.1f m/s%s", double(mult), double(s), under ? " under water" : "");
    }
}

// ------------------------------------------------------------------ super jump
struct Jump {
    Handle ped;
    bool active = false, lifted = false, carry = false, touched = false, readyAgain = false, havePrev = false;
    float inAir = 0, landed = 0, hx = 0, hy = 0, up = 0, flight = 0, ix = 0, iy = 0, iz = 0, topZ = 0;
    int blocked = 0;
    V3 last, prevV;
};
Jump g_jump;

void JumpProtect(Handle p, bool on) {
    const bool god = g_god.want.load(std::memory_order_relaxed);
    if (on || !god) {
        Invincible(p, on);
        Call(N_CAN_BE_DAMAGED, Args().h(p).b(!on));
    }
    if (on || !g_noRagdoll.want.load(std::memory_order_relaxed))
        Call(N_SET_PED_CAN_RAGDOLL, Args().h(p).b(!on));
}

void JumpEnd() {
    if (g_jump.active && Exists(g_jump.ped))
        JumpProtect(g_jump.ped, false);
    g_jump.active = g_jump.lifted = false;
}

void JumpStart(Jump& j, Handle p) {
    const Handle keep = j.ped;
    j = Jump{};
    j.ped = keep;
    j.active = true;
    EntityPos(p, j.last.x, j.last.y, j.last.z);
    j.topZ = j.last.z;
    JumpProtect(p, true);
}

void JumpStep(Handle p, float dt) {
    constexpr float kG = 9.81f, kLift = 0.12f, kSafeFall = 15.0f, kLand = 12.0f;
    constexpr float kP = 0.8f, kI = 2.0f, kIGround = 4.0f;  // push gains; pushes capped at 20
    Jump& j = g_jump;
    if (!(p == j.ped)) {
        JumpEnd();
        j = Jump{};
        j.ped = p;
    }
    if (!g_superJump.load(std::memory_order_relaxed)) {
        if (j.active)
            JumpEnd();
        return;
    }
    if (!j.active) {  // one native a frame until a jump starts
        if (!Is(N_JUMPING, p) || !Is(N_ON_FOOT, p) || Is(N_SWIMMING, p) || Is(N_CLIMBING, p) || Is(N_PED_RAGDOLL, p) ||
            g_nc.on)
            return;
        JumpStart(j, p);
    }
    if (g_nc.on || !Is(N_ON_FOOT, p) || Dying(p)) {
        JumpEnd();
        return;
    }
    const bool air = Is(N_IN_AIR, p) || Is(N_PED_FALLING, p);
    if (!j.lifted) {
        if (!air) {
            if (!Is(N_JUMPING, p))
                JumpEnd();  // never left the ground
            return;
        }
        j.inAir += dt;
        const V3 v = SpeedVector(p);
        const float up = std::sqrt(2.0f * kG * std::clamp(g_jumpHeight.load(), 1.0f, 100.0f));
        if (v.z < up)
            SetVelocity(p, v.x, v.y, up);
        if (std::hypot(v.x, v.y) > std::hypot(j.hx, j.hy))
            j.hx = v.x, j.hy = v.y;
        if (j.inAir >= kLift) {
            j.lifted = true;
            j.carry = std::hypot(j.hx, j.hy) > 0.5f;
            j.up = up;
            j.flight = 0;
            j.ix = j.iy = j.iz = 0;
            j.havePrev = false;
        }
        return;
    }
    V3 at;
    EntityPos(p, at.x, at.y, at.z);
    if (air && !j.touched) {
        j.landed = 0;
        j.topZ = std::max(j.topZ, at.z);
        V3 v = SpeedVector(p);
        j.flight += dt;
        if (j.carry) {
            const float want = std::hypot(j.hx, j.hy) * dt, moved = std::hypot(at.x - j.last.x, at.y - j.last.y);
            j.blocked = (want > 0.02f && moved < want / 3.0f) ? j.blocked + 1 : 0;
            if (j.blocked >= 6)
                j.carry = false;  // against a wall
        }
        V3 m = v;
        if (j.havePrev)
            m = {0.5f * (v.x + j.prevV.x), 0.5f * (v.y + j.prevV.y), 0.5f * (v.z + j.prevV.z)};
        j.prevV = v;
        j.havePrev = true;
        const float ex = j.carry ? j.hx - m.x : 0, ey = j.carry ? j.hy - m.y : 0;
        const float ez = v.z < -kSafeFall ? 0 : (j.up - kG * j.flight) - m.z;
        auto cap = [](float x) { return std::clamp(x, -20.0f, 20.0f); };
        j.ix = j.carry ? cap(j.ix + ex * dt) : 0;
        j.iy = j.carry ? cap(j.iy + ey * dt) : 0;
        j.iz = cap(j.iz + ez * dt);
        Push(p, cap(kP * ex + kIGround * j.ix), cap(kP * ey + kIGround * j.iy), cap(kP * ez + kI * j.iz), false);
        float gz = 0;  // falling fast: the last metres are slowed
        if (v.z < -kSafeFall && GroundAt(at.x, at.y, at.z + 1.0f, gz) && at.z - gz < std::max(4.0f, -v.z * 0.25f) &&
            at.z > gz - 1.0f)
            SetVelocity(p, v.x, v.y, -kLand);
        j.last = at;
        return;
    }
    j.last = at;
    if (air)
        return;  // a bounce after touchdown: still protected, nothing pushed
    j.touched = true;
    if (!Is(N_JUMPING, p))
        j.readyAgain = true;
    else if (j.readyAgain) {
        JumpStart(j, p);
        return;
    }
    if (j.landed == 0 && j.topZ - at.z >= 3.5f) {  // touchdown from high up: no high-fall flailing
        Call(N_CLEAR_TASKS_NOW, Args().h(p).b(false).b(false));
        SetVelocity(p, 0, 0, 0);
        j.topZ = at.z;
    }
    j.landed += dt;
    if (j.landed >= 1.0f)
        JumpEnd();
}

// ------------------------------------------------------------------ horn boost
void HornStep(Handle ped, float dt) {
    if (!g_hornBoost.load(std::memory_order_relaxed))
        return;
    const Handle veh = PlayerVehicle(ped);
    if (!veh || !Is(N_PRESSING_HORN, ped))
        return;
    const float speed = CallFloat(N_GET_ENTITY_SPEED, Args().h(veh));
    if (!std::isfinite(speed))
        return;
    const float top = std::clamp(g_hornTop.load(), 10.0f, 200.0f);
    if (speed >= top)
        return;
    const float next = std::min(speed + std::clamp(g_hornPower.load(), 5.0f, 100.0f) * dt, top);
    Call(N_SET_VEHICLE_FORWARD_SPEED, Args().h(veh).f(next).b(false));
}

// ------------------------------------------------------------------ drift
// SET_VEHICLE_REDUCE_GRIP only flips bit 5 of a vehicle part's flags (+0xFC, title+0x4A9C890) and changed nothing
// (owner, 2026-12-21). The first drift mode gave back sideways speed at the car's middle: it slid, but would not turn in
// and the rear grip still swung it straight (owner, 2026-12-22). Now both parts are pushes (APPLY_FORCE_TO_ENTITY,
// impulse, mass-relative = a speed change; its offset is a world direction from the entity's position, title+0x3C36D50
// read offline):
// Rear grip: the rear tyres take sideways speed from the rear axle each frame; of what they take, (100 - Rear Grip) % is
// given back as a push AT the rear axle, which both slides the tail and turns the car, like a looser rear tyre. A push at
// one axle barely moves the other axle sideways (a car's mass spread puts each axle near the other's centre of percussion),
// so the change measured at the rear axle is mostly the rear tyres' own work, and steering still turns the car.
// Drift Power: while sliding on the gas, Drift Power % of the speed the slide scrubs off is given back along the travel.
struct Drift {
    Handle veh;
    float rear = 0;   // rear axle sideways speed after last frame's push (m/s, + = right)
    float speed = 0;  // flat speed last frame
    bool have = false, bike = false;
    double logAt = 0;
    int pushes = 0;
    float given = 0, powered = 0, maxSlip = 0;
} g_dr;
constexpr float kRearAxle = 1.3f;  // m behind the entity's origin; most cars' rear axle

void ImpulseAt(Handle veh, float x, float y, float ox, float oy) {
    Call(N_APPLY_FORCE, Args().h(veh).i(1).v3(x, y, 0).v3(ox, oy, 0).i(0).b(false).b(false).b(true).b(false).b(false));
}

void DriftStep(Handle ped) {
    if (!g_drift.load(std::memory_order_relaxed)) {
        g_dr.have = false;
        return;
    }
    const Handle veh = PlayerVehicle(ped);
    V3 fw, rot;
    if (!veh || !N_FORWARD_VECTOR.n || !N_ENTITY_SPEED_VECTOR.n || !N_APPLY_FORCE.n || !N_ROTATION_VELOCITY.n ||
        Is(N_IN_AIR, veh) || !CallV3(N_FORWARD_VECTOR, Args().h(veh), fw) || !CallV3(N_ROTATION_VELOCITY, Args().h(veh), rot) ||
        !std::isfinite(rot.z)) {
        g_dr.have = false;
        return;
    }
    if (!(g_dr.veh == veh)) {
        g_dr = {};
        g_dr.veh = veh;
        g_dr.bike = N_IS_MODEL_A_BIKE.n && (CallInt(N_IS_MODEL_A_BIKE, Args().put(EntityModel(veh))) & 0xFF);
    }
    if (g_dr.bike)
        return;
    const V3 v = SpeedVector(veh);
    float fx = fw.x, fy = fw.y;
    const float fl = std::sqrt(fx * fx + fy * fy);
    if (fl < 0.5f) {  // nose up or down: not driving
        g_dr.have = false;
        return;
    }
    fx /= fl, fy /= fl;
    const float rx = fy, ry = -fx;  // right
    const float lat = v.x * rx + v.y * ry, along = v.x * fx + v.y * fy, speed = std::sqrt(v.x * v.x + v.y * v.y);
    // rear axle = origin - kRearAxle * forward; the spin (degrees/s, + = turning left) swings it to the right
    const float spin = rot.z * 0.01745329f;
    float rear = lat + kRearAxle * spin;
    const float slip = std::fabs(std::atan2(lat, std::fabs(along))) * 57.29578f;
    const float thr = EngineThrottle(veh);
    if (g_dr.have && speed > 5.0f) {
        const float loose = 1.0f - std::clamp(g_driftGrip.load(), 0, 100) / 100.0f;
        const float d = rear - g_dr.rear;
        // the tyres pulled the rear towards straight (not a crash: < 3 m/s a frame); none below 0.5 m/s sideways, all from 2 m/s
        if (loose > 0 && g_dr.rear * d < 0 && std::fabs(d) < 3.0f) {
            const float fade = std::clamp((std::fabs(g_dr.rear) - 0.5f) / 1.5f, 0.0f, 1.0f);
            const float give = -d * loose * fade;  // wanted change of the rear axle's sideways speed
            if (give != 0) {
                // a push u at the rear axle changes its sideways speed by about 2u (u itself + the turn it makes)
                const float u = give * 0.5f;
                ImpulseAt(veh, rx * u, ry * u, -fx * kRearAxle, -fy * kRearAxle);
                rear += give;
                g_dr.pushes++, g_dr.given += std::fabs(give);
            }
        }
        // speed lost while sliding on the gas: given back along the travel
        const float lost = g_dr.speed - speed, power = std::clamp(g_driftPower.load(), 0, 100) / 100.0f;
        if (power > 0 && thr > 0.2f && slip > 8.0f && lost > 0 && lost < 2.0f && speed > 0.1f) {
            const float k = lost * power / speed;
            ImpulseAt(veh, v.x * k, v.y * k, 0, 0);
            g_dr.powered += lost * power;
        }
        g_dr.maxSlip = std::max(g_dr.maxSlip, slip);
#if SKYLINE_DEV
        if (const double now = core::Now(); now - g_dr.logAt > 2.0 && g_dr.maxSlip > 8.0f) {  // test lines while sliding
            LOG_I("drift: slip up to %.0f deg, %d rear pushes (%.1f m/s), %.1f m/s speed given back, throttle %.2f, spin %.2f rad/s",
                  g_dr.maxSlip, g_dr.pushes, g_dr.given, g_dr.powered, thr, spin);
            g_dr.logAt = now, g_dr.pushes = 0, g_dr.given = g_dr.powered = g_dr.maxSlip = 0;
        }
#endif
    }
    g_dr.rear = rear, g_dr.speed = speed, g_dr.have = true;
}

// ------------------------------------------------------------------ density
// The *_THIS_FRAME setters store the value for the current frame only (title+0x3B6D4F0 / +0x3B6D520 / +0x95C720 /
// +0x95C760: plain stores into globals, some keep the lowest asked this frame), so they are set every frame.
void DensityStep() {
    const float ped = std::clamp(g_pedDensity.load() / 100.0f, 0.0f, 1.0f),
                veh = std::clamp(g_trafficDensity.load() / 100.0f, 0.0f, 1.0f);
    if (ped < 0.999f) {
        Call(N_PED_DENSITY, Args().f(ped));
        Call(N_SCENARIO_DENSITY, Args().f(ped));
    }
    if (veh < 0.999f) {
        Call(N_VEH_DENSITY, Args().f(veh));
        Call(N_RANDOM_VEH_DENSITY, Args().f(veh));
        Call(N_PARKED_DENSITY, Args().f(veh));
    }
}

double g_last = 0;

}  // namespace

void MovementStep(Handle ped, int frame) {
    const double now = core::Now();
    const float dt = g_last > 0 ? float(std::clamp(now - g_last, 0.0, 0.1)) : 1.0f / 30;
    g_last = now;
    NoclipStep(ped, dt, frame);
    VehicleFlyStep(ped);
    overlay::HoldMovement(g_nc.on || g_vf.on);
    RunStep(ped, dt);
    SwimStep(ped, now);
    JumpStep(ped, dt);
    HornStep(ped, dt);
    DriftStep(ped);
    DensityStep();
}

bool MovementActive() { return g_nc.on || g_vf.on || g_nc.landUntil || g_vf.landUntil || g_jump.active || g_run.ped; }

void MovementShutdown() {
    if (g_nc.on)
        LetGo(g_nc);
    if (g_vf.on)
        LetGo(g_vf);
    JumpEnd();
    if (g_run.ped && Exists(g_run.ped))
        Call(N_MOVE_RATE, Args().h(g_run.ped).f(1.0f));
    overlay::HoldMovement(false);
}

}  // namespace features
