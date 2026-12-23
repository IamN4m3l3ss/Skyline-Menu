#include "features/customize.h"

#include "core/core.h"
#include "features/garage.h"
#include "features/owned_cars.h"
#include "features/spawner.h"
#include "features/vehicle_list.h"
#include "features/vehicle_parts.h"
#include "game/mem.h"
#include "game/native_list.h"
#include "game/title.h"
#include "menu/menu.h"
#include "menu/pages.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <climits>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace features {
namespace {

// ---- names: db/vehicle-parts.txt (Kerosene's data, MIT). Read once at the start, then only read.

const char* const kGroups[] = {"Performance", "Body", "Wheels & Tires", "Paint & Wraps", "Lights",
                               "Windows & Interior", "Police & Emergency", "Plates", "Advanced"};
constexpr int kGroupCount = int(std::size(kGroups)), kPerformance = 0, kWheels = 2, kAdvanced = kGroupCount - 1;

struct SlotName {
    int group = kAdvanced;
    std::string name;
};
std::unordered_map<uint32_t, SlotName> g_slotNames;
std::unordered_map<uint32_t, std::string> g_partNames;
std::vector<uint32_t> g_partList;  // in the file's order: the paint search walks it

uint32_t FromHex(const std::string& s) { return uint32_t(std::strtoul(s.c_str(), nullptr, 16)); }

std::vector<std::string> Split(const std::string& s, char at) {
    std::vector<std::string> out;
    size_t a = 0;
    for (size_t b; (b = s.find(at, a)) != std::string::npos; a = b + 1)
        out.push_back(s.substr(a, b - a));
    out.push_back(s.substr(a));
    return out;
}

void LoadNames() {
    std::ifstream in(core::Db("vehicle-parts").replace_extension(".txt"));
    for (std::string l; std::getline(in, l);) {
        const std::vector<std::string> f = Split(l, '|');
        if (f[0] == "P" && f.size() >= 3) {
            if (g_partNames.emplace(FromHex(f[1]), f[2]).second)
                g_partList.push_back(FromHex(f[1]));
        } else if (f[0] == "S" && f.size() >= 4) {
            SlotName s{kAdvanced, f[3]};
            for (int i = 0; i < kGroupCount; ++i)
                if (f[2] == kGroups[i])
                    s.group = i;
            g_slotNames[FromHex(f[1])] = s;
        }
    }
    if (g_slotNames.empty())
        LOG_W("features: customize: db/vehicle-parts.txt is missing: parts have no names");
    else
        LOG_I("features: customize: %zu slot names, %zu part names", g_slotNames.size(), g_partNames.size());
}

std::string SlotLabel(uint32_t slot) {
    auto it = g_slotNames.find(slot);
    return it != g_slotNames.end() ? it->second.name : "Slot " + mem::Hex(slot);
}
int GroupOf(uint32_t slot) {
    auto it = g_slotNames.find(slot);
    return it != g_slotNames.end() ? it->second.group : kAdvanced;
}

// ---- the car: read on the script thread, shown from this copy

struct Slot {
    uint32_t hash = 0, now = 0;  // now: the part in it, 0 = empty
    std::vector<uint32_t> parts;
};
enum class Kept { No, Garage, MyCars };
struct Car {
    bool read = false;
    std::string why;  // nothing to change: why
    Handle veh;
    Kept kept = Kept::No;
    std::string keptWhy;
    std::vector<Slot> slots;
};
std::mutex g_mu;  // g_car, g_saved
Car g_car;
std::atomic<bool> g_read{false}, g_upgrade{false}, g_undo{false};
std::atomic<int> g_group{0};
std::atomic<uint32_t> g_slot{0};

struct Fit {
    uint32_t slot = 0, part = 0;  // part 0: take off what is in it
};
std::mutex g_fitMu;
std::vector<Fit> g_fits;

// Paint colours, one per paint slot; the picker changes them, the step fits the nearest of the game's paints.
struct PaintSlot {
    uint32_t slot;
    const char* name;
    menu::Colour colour{0xFF808080, false};
    std::atomic<bool> has{false};
    uint32_t last = 0;  // script thread: the colour already on the car
};
PaintSlot g_paint[] = {{0xFDB508CB, "Primary"}, {0x96853611, "Secondary"}, {0x5A3D8325, "Pearlescent"},
                       {0xE2A9482F, "Fourth"}, {0xCA4430C4, "Fifth"}};
struct Paint {
    uint32_t part, slot, rgb;  // rgb: 0xBBGGRR
};
std::vector<Paint> g_paints;  // script thread
size_t g_paintAt = 0;         // how much of g_partList was asked
std::atomic<bool> g_paintWanted{false}, g_paintReady{false};
double g_paintNext = 0;

// ---- My Cars: settings/cars.ini, "id|name|model|part,part,..." (hashes in hex)

struct SavedCar {
    int id = 0;
    std::string name;
    uint32_t model = 0;
    std::vector<uint32_t> parts;
};
std::vector<SavedCar> g_saved;
std::atomic<int> g_savedSel{0};
enum { kReqNone, kReqSave, kReqSpawn, kReqPutOn, kReqReplace, kReqDelete };
std::atomic<int> g_savedReq{kReqNone};

std::filesystem::path CarsFile() { return core::Home() / "settings" / "cars.ini"; }

void LoadCars() {
    std::ifstream in(CarsFile());
    std::lock_guard lock(g_mu);
    for (std::string l; std::getline(in, l);) {
        const std::vector<std::string> f = Split(l, '|');
        SavedCar c;
        if (f.size() < 4 || (c.id = std::atoi(f[0].c_str())) <= 0 || !(c.model = FromHex(f[2])))
            continue;
        c.name = f[1];
        for (const std::string& p : Split(f[3], ','))
            if (const uint32_t h = FromHex(p))
                c.parts.push_back(h);
        g_saved.push_back(std::move(c));
    }
}

bool WriteCars() {  // g_mu held
    std::error_code ec;
    std::filesystem::create_directories(CarsFile().parent_path(), ec);
    const std::filesystem::path tmp = CarsFile().string() + ".tmp";
    {
        std::ofstream out(tmp, std::ios::trunc);
        for (const SavedCar& c : g_saved) {
            out << c.id << '|' << c.name << '|' << mem::Hex(c.model) << '|';
            for (size_t i = 0; i < c.parts.size(); ++i)
                out << (i ? "," : "") << mem::Hex(c.parts[i]);
            out << '\n';
        }
        out.flush();
        if (!out)
            return false;
    }
    std::filesystem::rename(tmp, CarsFile(), ec);
    return !ec;
}

SavedCar* FindSaved(int id) {  // g_mu held
    for (SavedCar& c : g_saved)
        if (c.id == id)
            return &c;
    return nullptr;
}

// ---- script thread

// What is known of the cars met lately: as they were first (Undo), and where their changes are kept.
struct Known {
    Handle veh;
    std::vector<uint32_t> first;
    bool ours = false;    // Skyline made it: never one of the player's own, whatever its plate says
    int saved = 0;        // its My Cars entry
    uint32_t record = 0;  // the game's record of it
    double saveAt = 0;    // changed: when to keep it
};
std::vector<Known> g_known;

Known& Knows(Handle veh) {
    for (Known& k : g_known)
        if (k.veh == veh)
            return k;
    if (g_known.size() >= 32) {  // the oldest that is gone, else the oldest
        auto it = std::find_if(g_known.begin(), g_known.end(), [](const Known& k) { return !Exists(k.veh); });
        g_known.erase(it != g_known.end() ? it : g_known.begin());
    }
    g_known.push_back({veh, {}});
    return g_known.back();
}

uint32_t InSlot(Handle veh, uint32_t slot) {
    const uint32_t v = uint32_t(CallInt(N_GET_MOD_ITEM_IN_SLOT, Args().h(veh).i(int64_t(slot))));
    return v == 0xFFFFFFFFu ? 0 : v;
}

// A game array a native filled: how many at +0x08, element size at +0x10, elements from +0x28.
bool ReadArray(uint64_t arr, std::vector<uint32_t>& out) {
    uint32_t count = 0, size = 0;
    out.clear();
    if (!arr || !Rd(arr + 8, count) || !Rd(arr + 0x10, size) || size != 4 || count > 8192)
        return false;
    out.resize(count);
    return !count || mem::Read(uintptr_t(arr + 0x28), out.data(), count * 4ull);
}

bool PaintOf(uint32_t part, uint32_t& rgb) {
    alignas(16) int32_t r = 0, g = 0, b = 0;
    if (!part || !(CallInt(N_PAINT_RGB, Args().i(int64_t(part)).p(&r).p(&g).p(&b)) & 0xFF))
        return false;
    auto c = [](int32_t v) { return uint32_t(std::clamp(v, 0, 255)); };
    rgb = c(r) | c(g) << 8 | c(b) << 16;
    return true;
}

const Paint* Nearest(uint32_t slot, uint32_t rgb) {
    const Paint* best = nullptr;
    int64_t top = INT64_MAX;
    for (const Paint& p : g_paints) {
        if (p.slot != slot)
            continue;
        int64_t d = 0;
        for (int s = 0; s < 24; s += 8) {
            const int64_t x = int64_t(p.rgb >> s & 0xFF) - int64_t(rgb >> s & 0xFF);
            d += x * x;
        }
        if (d < top)
            top = d, best = &p;
    }
    return best;
}

void ReadCar(Handle ped) {
    Car car;
    car.read = true;
    const Handle veh = PlayerVehicle(ped);
    Fitted f;
    alignas(16) uint64_t arr[2] = {};
    std::vector<uint32_t> slots;
    if (!veh)
        car.why = "Get in a vehicle";
    else if (!VehHasMods(veh) || !ReadFitted(veh, f))
        car.why = "This vehicle takes no parts";
    else if (!Call(N_MOD_SLOTS, Args().h(veh).p(arr)) || !ReadArray(arr[0], slots) || slots.empty())
        car.why = "The game lists no parts for this vehicle";
    else {
        car.veh = veh;
        Known& k = Knows(veh);
        if (k.first.empty())
            k.first = f.parts;
        if (!k.ours && !k.record) {
            const OwnedCar o = FindOwned(veh);
            k.record = o.record;
            car.keptWhy = o.why;
        }
        car.kept = k.saved ? Kept::MyCars : k.record ? Kept::Garage : Kept::No;
        size_t parts = 0;
        for (uint32_t s : slots) {
            Slot m;
            m.hash = s;
            alignas(16) uint64_t list[2] = {};
            if (Call(N_MOD_ITEMS_IN_SLOT, Args().h(veh).i(int64_t(s)).p(list)))
                ReadArray(list[0], m.parts);
            m.now = InSlot(veh, s);
            if (m.now && std::find(m.parts.begin(), m.parts.end(), m.now) == m.parts.end())
                m.parts.insert(m.parts.begin(), m.now);
            parts += m.parts.size();
            car.slots.push_back(std::move(m));
        }
        for (PaintSlot& p : g_paint) {
            uint32_t rgb = 0;
            const bool has = std::find(slots.begin(), slots.end(), p.slot) != slots.end();
            if (has && PaintOf(InSlot(veh, p.slot), rgb))
                p.colour.v = 0xFF000000u | rgb;
            p.last = p.colour.get();
            p.has = has;
        }
        LOG_I("features: customize: %s, %zu slots, %zu parts to choose from, %zu fitted; changes are kept in %s",
              VehByJoaat(f.model) >= 0 ? g_vehs[size_t(VehByJoaat(f.model))].name.c_str() : "unknown model", slots.size(), parts,
              f.parts.size(), k.saved ? "My Cars" : k.record ? ("record " + mem::Hex(k.record)).c_str() : "the car only");
    }
    std::lock_guard lock(g_mu);
    g_car = std::move(car);
}

// The mod shop's way: what is in the slot off, the new part on; the game takes the old one off a little later, so the
// slot is read back after half a second.
struct Check {
    Handle veh;
    uint32_t slot, part;
    double at;
    int batch;
};
std::vector<Check> g_checks;
struct Batch {
    int id = 0, total = 0, left = 0, ok = 0;
    std::string what;
} g_batch;

void Changed(Handle veh, double wait) { Knows(veh).saveAt = core::Now() + wait; }

void FitPart(Handle veh, uint32_t slot, uint32_t part, int batch = 0) {
    if (const uint32_t cur = InSlot(veh, slot); cur && cur != part)
        Call(N_REMOVE_MOD_ITEM, Args().h(veh).i(int64_t(cur)));
    if (part)
        Call(N_ADD_MOD_ITEM, Args().h(veh).i(int64_t(part)));
    std::erase_if(g_checks, [&](const Check& c) { return c.veh == veh && c.slot == slot && !c.batch; });
    g_checks.push_back({veh, slot, part, core::Now() + 0.5, batch});
    Changed(veh, 1.5);
}

void CheckStep(double now) {
    for (size_t i = 0; i < g_checks.size();) {
        const Check c = g_checks[i];
        if (now < c.at) {
            ++i;
            continue;
        }
        g_checks.erase(g_checks.begin() + long(i));
        bool ok = false;
        if (Exists(c.veh) && VehHasMods(c.veh)) {
            const uint32_t cur = InSlot(c.veh, c.slot);
            ok = cur == c.part;
            if (!ok)
                LOG_W("features: customize: %s: wanted %s, the slot holds %s", SlotLabel(c.slot).c_str(), mem::Hex(c.part).c_str(),
                      mem::Hex(cur).c_str());
            std::lock_guard lock(g_mu);
            if (g_car.veh == c.veh)
                for (Slot& s : g_car.slots)
                    if (s.hash == c.slot)
                        s.now = cur;
        }
        if (c.batch && c.batch == g_batch.id) {
            g_batch.ok += ok;
            if (--g_batch.left == 0)
                menu::Notify(g_batch.what + ": " + std::to_string(g_batch.ok) + " of " + std::to_string(g_batch.total) + " parts");
        } else if (!ok)
            menu::Notify("The part didn't go on");
        menu::Refresh();
    }
}

// The best part of a slot: the highest "Stage N" / "Level N" / "Tier N", else the last one the game lists.
uint32_t Best(const std::vector<uint32_t>& parts) {
    uint32_t pick = parts.empty() ? 0 : parts.back();
    int top = -1;
    for (uint32_t p : parts) {
        auto it = g_partNames.find(p);
        std::string n = it != g_partNames.end() ? it->second : "";
        std::transform(n.begin(), n.end(), n.begin(), [](unsigned char c) { return char(std::tolower(c)); });
        for (const char* w : {"stage ", "level ", "tier "})
            if (const size_t at = n.find(w); at != std::string::npos)
                if (const int rank = std::atoi(n.c_str() + at + std::strlen(w)); rank > top)
                    top = rank, pick = p;
    }
    return pick;
}

void Upgrade(Handle ped) {
    // not nitrous (fired with a button), weight, drivetrain or pro builds (whole looks): Kerosene's choice
    static const uint32_t skip[] = {Joaat("boost"), Joaat("weight"), Joaat("drive"), Joaat("probuild_presets")};
    std::vector<Fit> todo;
    Handle veh;
    {
        std::lock_guard lock(g_mu);
        veh = g_car.veh;
        for (const Slot& s : g_car.slots)
            if (GroupOf(s.hash) == kPerformance && !s.parts.empty() && std::find(std::begin(skip), std::end(skip), s.hash) == std::end(skip))
                if (const uint32_t b = Best(s.parts); b != s.now)
                    todo.push_back({s.hash, b});
    }
    if (!veh || !(veh == PlayerVehicle(ped)) || !VehHasMods(veh))
        return menu::Notify("Get in a vehicle");
    if (todo.empty())
        return menu::Notify("Already fully upgraded");
    g_batch = {g_batch.id + 1, int(todo.size()), int(todo.size()), 0, "Full Upgrade"};
    for (const Fit& f : todo)
        FitPart(veh, f.slot, f.part, g_batch.id);
}

// Makes a car's parts exactly `want`: what it has too much comes off, what is missing goes on. Fitting one part can bring
// or take others along, so it looks again after half a second, a few times.
struct Restore {
    Handle veh;
    std::vector<uint32_t> want;
    std::string what;
    double at = 0;
    int pass = 0;
};
std::vector<Restore> g_restores;

void QueueRestore(Handle veh, std::vector<uint32_t> want, const std::string& what, double wait) {
    std::erase_if(g_restores, [&](const Restore& r) { return r.veh == veh; });
    if (!want.empty())
        g_restores.push_back({veh, std::move(want), what, core::Now() + wait});
}

void RestoreStep(double now) {
    for (size_t i = 0; i < g_restores.size();) {
        Restore& r = g_restores[i];
        if (now < r.at) {
            ++i;
            continue;
        }
        Fitted f;
        const bool here = Exists(r.veh) && VehHasMods(r.veh) && ReadFitted(r.veh, f);
        size_t off = 0, on = 0;
        const bool last = r.pass >= 4;
        if (here) {
            for (uint32_t p : f.parts)
                if (std::find(r.want.begin(), r.want.end(), p) == r.want.end()) {
                    ++off;
                    if (!last)
                        Call(N_REMOVE_MOD_ITEM, Args().h(r.veh).i(int64_t(p)));
                }
            for (uint32_t p : r.want)
                if (std::find(f.parts.begin(), f.parts.end(), p) == f.parts.end()) {
                    ++on;
                    if (!last)
                        Call(N_ADD_MOD_ITEM, Args().h(r.veh).i(int64_t(p)));
                }
        }
        if (here && (off || on) && !last) {
            ++r.pass;
            r.at = now + 0.5;
            ++i;
            continue;
        }
        if (here) {
            LOG_I("features: customize: %s: %zu parts wanted, %zu too many, %zu missing after %d rounds", r.what.c_str(), r.want.size(),
                  off, on, r.pass);
            menu::Notify(off || on ? r.what + ": " + std::to_string(off + on) + " parts differ" : r.what + ": done");
            if (r.pass)
                Changed(r.veh, 0.5);
            g_read = true;
        }
        g_restores.erase(g_restores.begin() + long(i));
    }
}

void PaintStep(Handle ped, double now) {
    if (g_paintWanted && !g_paintReady) {
        // Every part with a name is asked once whether it is a paint, and for which slot; a little per frame.
        const double start = core::Now();
        while (g_paintAt < g_partList.size() && core::Now() - start < 0.0015) {
            const uint32_t part = g_partList[g_paintAt++];
            uint32_t rgb = 0;
            if (PaintOf(part, rgb))
                g_paints.push_back({part, uint32_t(CallInt(N_MOD_ITEM_SLOT, Args().i(int64_t(part)))), rgb});
        }
        if (g_paintAt < g_partList.size())
            return;
        std::string per;
        for (const PaintSlot& p : g_paint)
            per += std::string(per.empty() ? "" : ", ") + p.name + " " +
                   std::to_string(std::count_if(g_paints.begin(), g_paints.end(), [&](const Paint& x) { return x.slot == p.slot; }));
        LOG_I("features: customize: %zu paints (%s)", g_paints.size(), per.c_str());
        g_paintReady = true;
        menu::Refresh();
    }
    if (!g_paintReady || now < g_paintNext)
        return;
    Handle veh;
    {
        std::lock_guard lock(g_mu);
        veh = g_car.veh;
    }
    for (PaintSlot& p : g_paint) {
        const uint32_t want = p.colour.get();
        if (want == p.last || !p.has)
            continue;
        p.last = want;
        g_paintNext = now + 0.15;  // while the picker moves
        const Paint* paint = Nearest(p.slot, want);
        if (paint && veh && veh == PlayerVehicle(ped) && VehHasMods(veh) && InSlot(veh, p.slot) != paint->part)
            FitPart(veh, p.slot, paint->part);
    }
}

// A changed car, once it has been left alone for a moment.
void KeepStep(double now) {
    for (Known& k : g_known) {
        if (!k.saveAt || now < k.saveAt)
            continue;
        if (std::any_of(g_checks.begin(), g_checks.end(), [&](const Check& c) { return c.veh == k.veh; }) ||
            std::any_of(g_restores.begin(), g_restores.end(), [&](const Restore& r) { return r.veh == k.veh; }))
            continue;
        k.saveAt = 0;
        Fitted f;
        if (!Exists(k.veh) || !ReadFitted(k.veh, f))
            continue;
        if (k.saved) {
            std::lock_guard lock(g_mu);
            if (SavedCar* c = FindSaved(k.saved); c && c->model == f.model) {
                c->parts = f.parts;
                menu::Notify(WriteCars() ? "Saved to My Cars" : "Couldn't write cars.ini");
            }
        } else if (k.record) {
            const std::string why = SaveOwned(k.veh, k.record);
            menu::Notify(why.empty() ? "Saved to your garage" : "Not saved to your garage: " + why);
        }
    }
}

void SavedStep(Handle ped) {
    const int req = g_savedReq.exchange(kReqNone), id = g_savedSel;
    if (req == kReqNone)
        return;
    SavedCar car;
    {
        std::lock_guard lock(g_mu);
        if (const SavedCar* c = FindSaved(id))
            car = *c;
    }
    if (req != kReqSave && !car.id)
        return;
    const Handle veh = PlayerVehicle(ped);
    if (req == kReqSpawn) {
        if (const int idx = VehByJoaat(car.model); idx < 0)
            menu::Notify("Unknown model");
        else
            SpawnStart(ped, idx, 0, id);
        return;
    }
    if (req == kReqDelete) {
        std::lock_guard lock(g_mu);
        std::erase_if(g_saved, [&](const SavedCar& c) { return c.id == id; });
        for (Known& k : g_known)
            if (k.saved == id)
                k.saved = 0;
        menu::Notify(WriteCars() ? "Deleted " + car.name : "Couldn't write cars.ini");
        return menu::Refresh();
    }
    Fitted f;
    if (!veh || !ReadFitted(veh, f) || VehByJoaat(f.model) < 0)
        return menu::Notify("Get in a vehicle");
    if (req == kReqPutOn) {
        if (f.model != car.model)
            return menu::Notify("This is another model");
        Known& k = Knows(veh);
        if (k.first.empty())
            k.first = f.parts;
        if (!k.ours && !k.record)
            k.record = FindOwned(veh).record;
        return QueueRestore(veh, car.parts, car.name, 0);
    }
    std::lock_guard lock(g_mu);
    if (req == kReqReplace) {
        if (SavedCar* c = FindSaved(id)) {
            if (c->model != f.model)
                return menu::Notify("This is another model");
            c->parts = f.parts;
        }
    } else {
        car = {1, g_vehs[size_t(VehByJoaat(f.model))].name, f.model, f.parts};
        int same = 0;
        for (const SavedCar& c : g_saved) {
            car.id = std::max(car.id, c.id + 1);
            same += c.model == f.model;
        }
        if (same)
            car.name += " " + std::to_string(same + 1);
        g_saved.push_back(car);
    }
    menu::Notify(WriteCars() ? "Saved " + car.name : "Couldn't write cars.ini");
    menu::Refresh();
}

// ---- pages (render thread)

menu::Item Row(std::string label, std::function<void()> action = [] {}) {
    menu::Item it;
    it.label = std::move(label);
    it.action = std::move(action);
    it.noHotkey = true;
    return it;
}

// What a part is called; the ones the game's files have no name for are numbered on their page.
std::string PartLabel(uint32_t part, int* unnamed = nullptr) {
    if (!part)
        return "None";
    if (auto it = g_partNames.find(part); it != g_partNames.end())
        return it->second;
    return unnamed ? "Factory " + std::to_string(++*unnamed) : "Factory";
}

bool IsPaint(uint32_t slot) {
    return std::any_of(std::begin(g_paint), std::end(g_paint), [&](const PaintSlot& p) { return p.slot == slot; });
}

void FillGroup(menu::Page& p, int slotPage) {
    const int group = g_group;
    p.title = kGroups[group];
    p.items.clear();
    std::lock_guard lock(g_mu);
    for (const Slot& s : g_car.slots) {
        if (GroupOf(s.hash) != group || s.parts.empty() || IsPaint(s.hash))
            continue;
        menu::Item it = Row(SlotLabel(s.hash), [h = s.hash] { g_slot = h; });
        it.kind = menu::Kind::Submenu;
        it.page = slotPage;
        it.right = [now = PartLabel(s.now)] { return now; };
        p.items.push_back(std::move(it));
    }
    if (p.items.empty())
        p.items.push_back(Row("Nothing here"));
}

void FillSlot(menu::Page& p) {
    const uint32_t slot = g_slot;
    p.title = SlotLabel(slot);
    p.items.clear();
    std::lock_guard lock(g_mu);
    for (const Slot& s : g_car.slots) {
        if (s.hash != slot)
            continue;
        auto add = [&](uint32_t part, std::string label) {
            menu::Item it = Row(std::move(label), [slot, part] {
                std::lock_guard fits(g_fitMu);
                g_fits.push_back({slot, part});
            });
            if (part == s.now)
                it.right = [] { return std::string("Fitted"); };
            p.items.push_back(std::move(it));
        };
        const int group = GroupOf(slot);
        if (!s.now || (group != kPerformance && group != kWheels))  // a car keeps its engine and wheels
            add(0, "None");
        int unnamed = 0;
        for (uint32_t part : s.parts)
            add(part, PartLabel(part, &unnamed));
    }
    if (p.items.empty())
        p.items.push_back(Row("Nothing here"));
}

void FillPaint(menu::Page& p) {
    p.items.clear();
    g_paintWanted = true;
    if (!g_paintReady)
        return p.items.push_back(Row("Loading paints..."));
    for (PaintSlot& s : g_paint) {
        if (!s.has)
            continue;
        menu::Item it = Row(s.name);
        it.kind = menu::Kind::Colour;
        it.colour = &s.colour;
        it.noSave = true;
        p.items.push_back(std::move(it));
    }
    if (p.items.empty())
        p.items.push_back(Row("Nothing here"));
}

void FillCustomize(menu::Page& p, int groupPage, int paintPage) {
    p.items.clear();
    std::lock_guard lock(g_mu);
    if (!g_car.read || !g_car.why.empty())
        return p.items.push_back(Row(g_car.read ? g_car.why : "Loading..."));
    menu::Item kept = Row("Saved In");
    kept.right = [k = g_car.kept] { return std::string(k == Kept::Garage ? "Your garage" : k == Kept::MyCars ? "My Cars" : "Not your car"); };
    kept.desc = !g_car.keptWhy.empty() ? "Not sure: " + g_car.keptWhy : g_car.kept == Kept::No ? "Kept if you register it" : "";
    p.items.push_back(std::move(kept));
    p.items.push_back(Row("Full Upgrade", [] { g_upgrade = true; }));
    p.items.push_back(Row("Undo Changes", [] { g_undo = true; }));
    menu::Item paint = Row("Paint");
    paint.kind = menu::Kind::Submenu;
    paint.page = paintPage;
    p.items.push_back(std::move(paint));
    for (int g = 0; g < kGroupCount; ++g) {
        const auto n = std::count_if(g_car.slots.begin(), g_car.slots.end(),
                                     [&](const Slot& s) { return GroupOf(s.hash) == g && !s.parts.empty() && !IsPaint(s.hash); });
        if (!n)
            continue;
        menu::Item it = Row(kGroups[g], [g] { g_group = g; });
        it.kind = menu::Kind::Submenu;
        it.page = groupPage;
        it.right = [n] { return std::to_string(n); };
        p.items.push_back(std::move(it));
    }
}

void FillMyCars(menu::Page& p, int carPage) {
    p.items.clear();
    p.items.push_back(Row("Save This Car", [] { g_savedReq = kReqSave; }));
    std::lock_guard lock(g_mu);
    for (const SavedCar& c : g_saved) {
        menu::Item it = Row(c.name, [id = c.id] { g_savedSel = id; });
        it.kind = menu::Kind::Submenu;
        it.page = carPage;
        p.items.push_back(std::move(it));
    }
}

void FillMyCar(menu::Page& p) {
    p.items.clear();
    std::lock_guard lock(g_mu);
    const SavedCar* c = FindSaved(g_savedSel);
    p.title = c ? c->name : "My Car";
    if (!c)
        return p.items.push_back(Row("Deleted"));
    p.items.push_back(Row("Spawn", [] { g_savedReq = kReqSpawn; }));
    p.items.push_back(Row("Put On This Car", [] { g_savedReq = kReqPutOn; }));
    p.items.push_back(Row("Replace With This Car", [] { g_savedReq = kReqReplace; }));
    p.items.push_back(Row("Delete", [] { g_savedReq = kReqDelete; }));
}

}  // namespace

void LoadCustomize() {
    LoadNames();
    LoadCars();
}

void BuildCustomizeMenu(int page) {
    const int top = menu::AddPage("Customize"), group = menu::AddPage("Parts"), slot = menu::AddPage("Part"), paint = menu::AddPage("Paint");
    menu::AddSubmenu(page, "Customize",
                     Missing({&N_MOD_SLOTS, &N_MOD_ITEMS_IN_SLOT, &N_GET_MOD_ITEM_IN_SLOT, &N_ADD_MOD_ITEM, &N_REMOVE_MOD_ITEM}), top)
        .action = [] {
            {
                std::lock_guard lock(g_mu);
                g_car = {};
            }
            g_read = true;
        };
    menu::SetOnEnter(top, [group, paint](menu::Page& p) { FillCustomize(p, group, paint); });
    menu::SetOnEnter(group, [slot](menu::Page& p) { FillGroup(p, slot); });
    menu::SetOnEnter(slot, FillSlot);
    menu::SetOnEnter(paint, FillPaint);
}

void BuildMyCarsMenu(int page) {
    const int cars = menu::AddPage("My Cars"), car = menu::AddPage("My Car");
    menu::AddSubmenu(page, "My Cars", "", cars).right = [] {
        std::lock_guard lock(g_mu);
        return std::to_string(g_saved.size());
    };
    menu::SetOnEnter(cars, [car](menu::Page& p) { FillMyCars(p, car); });
    menu::SetOnEnter(car, FillMyCar);
}

void CarSpawned(Handle veh, int savedCar) {
    Known& k = Knows(veh);
    k.ours = true;
    std::lock_guard lock(g_mu);
    if (const SavedCar* c = FindSaved(savedCar)) {
        k.saved = savedCar;
        QueueRestore(veh, c->parts, c->name, 0.5);  // its own parts are fitted during the first frames
    }
}

void CustomizeStep(Handle ped) {
    const double now = core::Now();
    if (g_read.exchange(false)) {
        ReadCar(ped);
        menu::Refresh();
    }
    if (g_upgrade.exchange(false))
        Upgrade(ped);
    if (g_undo.exchange(false)) {
        const Handle veh = PlayerVehicle(ped);
        if (veh && VehHasMods(veh))
            QueueRestore(veh, Knows(veh).first, "Undo", 0);
    }
    std::vector<Fit> fits;
    {
        std::lock_guard lock(g_fitMu);
        fits.swap(g_fits);
    }
    for (const Fit& f : fits) {
        Handle shown;
        {
            std::lock_guard lock(g_mu);
            shown = g_car.veh;
        }
        const Handle veh = PlayerVehicle(ped);
        if (!veh || !(veh == shown) || !VehHasMods(veh)) {
            menu::Notify("Get in the vehicle you opened this for");
            break;
        }
        FitPart(veh, f.slot, f.part);
    }
    SavedStep(ped);
    PaintStep(ped, now);
    RestoreStep(now);
    CheckStep(now);
    KeepStep(now);
}

}  // namespace features
