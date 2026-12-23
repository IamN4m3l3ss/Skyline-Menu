#include "features/teleport.h"

#include "core/core.h"
#include "game/calls.h"
#include "game/native_list.h"
#include "menu/menu.h"

#include <bit>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <vector>
#include <cmath>
#include <cstdint>

namespace features {

// GET_GROUND_Z_AND_NORMAL_FOR_3D_COORD(Vector3, float* z, Vector3* normal): the helper stores z with vmovss (one
// float, read in the pristine image); the normal needs a 16-byte aligned buffer (VISE).
std::mutex g_placesMutex;
std::vector<Place> g_places;
Place g_back;
bool g_haveBack = false;

static std::filesystem::path PlacesFile() { return core::Home() / "settings" / "places.ini"; }

// settings/places.ini: one "name|x|y|z|heading" per line.
void LoadPlaces() {
    std::ifstream in(PlacesFile());
    std::vector<Place> out;
    for (std::string line; std::getline(in, line);) {
        Place p;
        char name[128] = {};
        if (std::sscanf(line.c_str(), "%127[^|]|%f|%f|%f|%f", name, &p.x, &p.y, &p.z, &p.heading) == 5 &&
            std::isfinite(p.x + p.y + p.z + p.heading)) {
            p.name = name;
            out.push_back(p);
        }
    }
    std::lock_guard lock(g_placesMutex);
    g_places = std::move(out);
}

static void SavePlaces() {
    std::vector<Place> copy;
    {
        std::lock_guard lock(g_placesMutex);
        copy = g_places;
    }
    std::error_code ec;
    std::filesystem::create_directories(PlacesFile().parent_path(), ec);
    const std::filesystem::path tmp = PlacesFile().string() + ".tmp";
    {
        std::ofstream out(tmp, std::ios::trunc);
        for (const Place& p : copy)
            out << p.name << '|' << p.x << '|' << p.y << '|' << p.z << '|' << p.heading << '\n';
        if (!out)
            return;
    }
    std::filesystem::rename(tmp, PlacesFile(), ec);
}

void SavePlaceHere(Handle ped) {
    const Handle veh = PlayerVehicle(ped), e = veh ? veh : ped;
    Place p;
    if (!EntityPos(e, p.x, p.y, p.z))
        return;
    p.heading = CallFloat(N_GET_ENTITY_HEADING, Args().h(e));
    {
        std::lock_guard lock(g_placesMutex);
        int n = int(g_places.size()) + 1;
        for (bool taken = true; taken; ++n) {
            taken = false;
            for (const Place& q : g_places)
                taken |= q.name == "Place " + std::to_string(n);
            if (!taken)
                p.name = "Place " + std::to_string(n);
        }
        g_places.push_back(p);
    }
    SavePlaces();
    LOG_I("features: saved %s at (%.1f, %.1f, %.1f)", p.name.c_str(), double(p.x), double(p.y), double(p.z));
    menu::Notify("Saved " + p.name);
    menu::Refresh();
}

void RemovePlace(size_t i) {
    std::string name;
    {
        std::lock_guard lock(g_placesMutex);
        if (i >= g_places.size())
            return;
        name = g_places[i].name;
        g_places.erase(g_places.begin() + long(i));
    }
    SavePlaces();
    menu::Notify("Removed " + name);
}

bool GroundAt(float x, float y, float probeZ, float& z) {
    alignas(16) float gz[4] = {}, nrm[4] = {};
    uint64_t r[16] = {};
    if (!Call(N_GET_GROUND_Z, Args().v3(x, y, probeZ).p(gz).p(nrm), r) || (r[0] & 0xFF) == 0)
        return false;
    if (!std::isfinite(gz[0]) || gz[0] < -150.0f || gz[0] > 3000.0f)
        return false;
    z = gz[0];
    return true;
}

static void SetCoords(Handle e, float x, float y, float z, float heading) {
    Call(N_SET_COORDS_HEADING, Args().h(e).v3(x, y, z).f(heading).b(false).b(false).f(0.0f));
}

void TeleportStart(Handle ped) {
    if (!(CallInt(N_IS_WAYPOINT_ACTIVE) & 0xFF)) {
        menu::Notify("No waypoint set");
        return;
    }
    uint64_t r[16] = {};
    if (!Call(N_GET_WAYPOINT_COORDS, {}, r)) {
        menu::Notify("Waypoint position unavailable");
        return;
    }
    const float x = std::bit_cast<float>(uint32_t(r[0])), y = std::bit_cast<float>(uint32_t(r[0] >> 32)),
                z = std::bit_cast<float>(uint32_t(r[1]));
    TeleportTo(ped, x, y, z, false, "waypoint");
}

void TeleportTo(Handle ped, float x, float y, float z, bool exact, const std::string& what) {
    Teleport t;
    t.x = x;
    t.y = y;
    t.wz = exact ? z - 1.0f : z;
    if (!std::isfinite(t.x) || !std::isfinite(t.y) || std::fabs(t.x) > 20000 || std::fabs(t.y) > 20000) {
        menu::Notify("Position looks wrong; not teleporting");
        LOG_W("features: %s (%g, %g, %g) rejected", what.c_str(), double(t.x), double(t.y), double(z));
        return;
    }
    Handle veh = PlayerVehicle(ped);
    t.inVehicle = bool(veh);
    t.known = std::isfinite(t.wz) && t.wz != 0 && t.wz > -100.0f && t.wz < 1500.0f;
    t.exact = exact;
    t.exactZ = z;
    t.what = what;
    t.target = veh ? veh : ped;
    t.heading = CallFloat(N_GET_ENTITY_HEADING, Args().h(t.target));
    float bx, by, bz;
    if (EntityPos(t.target, bx, by, bz)) {
        std::lock_guard lock(g_placesMutex);
        g_back = {"", bx, by, bz, t.heading};
        g_haveBack = true;
    }
    t.stage = 1;
    g_tp = t;
    LOG_I("features: teleport %s to %s (%.1f, %.1f, %.1f)", t.inVehicle ? "vehicle" : "player", what.c_str(), double(t.x),
          double(t.y), double(z));
    SetCoords(t.target, t.x, t.y, g_tp.Hold(), t.heading);
    LOG_I("features: teleport: held at %.1f, waiting for ground", double(g_tp.Hold()));
}

void TeleportStep() {
    Teleport& t = g_tp;
    t.frames++;
    const double held = g_playTime - t.since;
    if (!Exists(t.target)) {
        LOG_W("features: teleport target gone; stopped");
        t.stage = 0;
        return;
    }
    Call(N_REQUEST_COLLISION_AT_COORD, Args().v3(t.x, t.y, t.known ? t.wz : 0.0f));
    float z = 0;
    // From just above the waypoint (not onto a roof or bridge over it); from the sky when that finds nothing for 2 s.
    const bool high = !t.known || held > 2;
    if (t.frames >= 10 && ((t.known && GroundAt(t.x, t.y, t.wz + 4.0f, z)) || (high && GroundAt(t.x, t.y, 1000.0f, z)))) {
        t.hits = (t.hits > 0 && std::fabs(z - t.lastZ) < 1.0f) ? t.hits + 1 : 1;
        t.lastZ = z;
    }
    bool found = t.hits >= 3;
    const double most = t.known ? 6 : 20;
    if (!found && held <= most) {
        SetCoords(t.target, t.x, t.y, t.Hold(), t.heading);
        Call(N_SET_VELOCITY, Args().h(t.target).v3(0, 0, 0));
        return;
    }
    {
        float dest = found ? z + (t.inVehicle ? 1.2f : 1.0f) : t.Hold();
        if (t.exact && (!found || std::fabs(z - t.wz) < 3.0f))
            dest = t.exactZ + (t.inVehicle ? 0.3f : 0.0f);  // the saved spot itself (an upper floor, a roof)
        SetCoords(t.target, t.x, t.y, dest, t.heading);
        Call(N_SET_VELOCITY, Args().h(t.target).v3(0, 0, 0));
        LOG_I("features: teleported to (%.1f, %.1f, %.1f) after %.1f s%s", double(t.x), double(t.y), double(dest),
              held, found ? "" : " (ground not found: waypoint height)");
        menu::Notify(found || t.exact ? "Teleported to " + t.what : "Teleported (ground not found yet)");
        t.stage = 0;
    }
}

}  // namespace features
