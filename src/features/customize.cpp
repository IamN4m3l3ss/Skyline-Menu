#include "features/customize.h"

#include "core/core.h"
#include "features/garage.h"
#include "features/owned_cars.h"
#include "features/preview.h"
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

const char* const kGroups[] = {"Performance", "Body", "Wheels & Tires", "Lights", "Windows & Interior", "Police & Emergency", "Plates",
                               "Other", "Paint", "Rims", "Paint & Wraps", "Finishes"};
constexpr int kGroupCount = int(std::size(kGroups));
// From kPaint on: the sections of the Paint page.
enum { kPerformance, kBody, kWheels, kLights, kInterior, kPolice, kPlates, kOther, kPaint, kRimPaint, kWraps, kFinishes };

// Slots the file has no name for, or a misleading one. The game's own slot name is what is hashed.
struct OwnName {
    const char* slot;
    int group;
    const char* label;
};
const OwnName kOwnNames[] = {
    {"race_prep", kPerformance, "Suspension & Stance"},
    {"splitter", kBody, "Splitter"},
    {"skirt_splitter", kBody, "Skirt Splitters"},
    {"roof_spoiler", kBody, "Roof Spoiler"},
    {"diffuser", kBody, "Diffuser"},
    {"grill", kBody, "Grille"},
    {"skidplate", kBody, "Skid Plate"},
    {"wing_mirrors", kBody, "Mirrors"},
    {"roof_attachments", kBody, "Roof Rack"},
    {"roof_accessories", kBody, "Roof Accessories"},
    {"roof_scoops", kBody, "Roof Scoop"},
    {"aerial_mounts", kBody, "Aerial Mount"},
    {"truckbed_accessories", kBody, "Truck Bed"},
    {"bumper_f_canards", kBody, "Canards"},
    {"sidesteps", kBody, "Side Steps"},
    {"bonnet_catches", kBody, "Hood Catches"},
    {"bike_windshield", kBody, "Windshield"},
    {"bike_fairing_front", kBody, "Front Fairing"},
    {"bike_fairing_rear", kBody, "Rear Fairing"},
    {"bike_mudguard_f", kBody, "Front Mudguard"},
    {"bike_mudguard_r", kBody, "Rear Mudguard"},
    {"bike_handlebars", kBody, "Handlebars"},
    {"bike_handguards", kBody, "Handguards"},
    {"bike_forks", kBody, "Forks"},
    {"fuel_tank", kBody, "Fuel Tank"},
    {"sprocket", kBody, "Sprocket"},
    {"rims", kWheels, "Rims"},
    {"respray_wheel_brake_caliper", kRimPaint, "Brake Calipers"},
    {"manufacturer_wheel_paint_type", kRimPaint, "Rim Finish"},
    {"manufacturer_paint", kPaint, "Shop Color"},
    {"manufacturer_paint_type", kPaint, "Shop Finish"},
    {"respray_ext_bumper_f", kFinishes, "Front Bumper"},
    {"respray_ext_bumper_r", kFinishes, "Rear Bumper"},
    {"respray_ext_bonnet", kFinishes, "Hood"},
    {"respray_ext_mirrors", kFinishes, "Mirrors"},
    {"respray_ext_trim1", kFinishes, "Trim"},
    {"respray_ext_roof", kFinishes, "Roof"},
    {"respray_ext_spoiler_body", kFinishes, "Spoiler"},
    {"respray_ext_bedliner", kFinishes, "Bed Liner"},
    {"respray_eng_exh_tips", kFinishes, "Exhaust Tips"},
    {"respray_chs_frame", kFinishes, "Frame"},
    {"window_tints", kInterior, "Window Tint"},
    {"manufacturer_window_tints", kInterior, "Window Tint (Special)"},
    {"interior_rollcage", kInterior, "Roll Cage"},
    {"interior_shifter_head", kInterior, "Shifter"},
    {"respray_int_stitching", kInterior, "Stitching"},
    {"manufacturer_interior_layout_trim", kInterior, "Interior Trim"},
    {"plate_front_rear", kPlates, "Plate Design"},
    {"plate_base", kPlates, "Plate Frame"},
    {"plate_position", kPlates, "Plate Position"},
};
// The same, for slots known by their hash alone; named after what the shops sell in them.
struct OwnHash {
    uint32_t slot;
    int group;
    const char* label;
};
const OwnHash kOwnHashes[] = {
    {0xE3BFB1AC, kRimPaint, "Rim Color"},
    {0x9377C44B, kRimPaint, "Rim Paint Layout"},
    {0xD2D6ADDC, kFinishes, "All Trim"},
    {0x805D8F10, kWraps, "Livery"},
    {0x46268FEE, kWraps, "Second Livery"},
    {0xDBA01671, kLights, "Headlight Bulbs"},
    {0xD0FABDA3, kLights, "Headlight Tint (Special)"},
    {0x07E6C5F6, kInterior, "Interior Material"},
    {0x2E3ACCE1, kInterior, "Interior Material Layout"},
    {0x52B492A1, kLights, "Front Neon"},
    {0xD0A6F538, kLights, "Middle Neon"},
    {0x15CEB2AA, kLights, "Rear Neon"},
};

struct SlotName {
    int group = kOther;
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

// Some names carry the game's text marks: "10~case_lower~s~case_end~ Rims".
std::string Plain(const std::string& s) {
    std::string out;
    bool mark = false;
    for (char c : s)
        if (c == '~')
            mark = !mark;
        else if (!mark)
            out += c;
    return out;
}

void LoadNames() {
    std::ifstream in(core::Db("vehicle-parts").replace_extension(".txt"));
    for (std::string l; std::getline(in, l);) {
        const std::vector<std::string> f = Split(l, '|');
        if (f[0] == "P" && f.size() >= 3) {
            if (g_partNames.emplace(FromHex(f[1]), Plain(f[2])).second)
                g_partList.push_back(FromHex(f[1]));
        } else if (f[0] == "S" && f.size() >= 4) {
            SlotName s{kOther, f[3]};
            for (int i = 0; i < kGroupCount; ++i)
                if (f[2] == kGroups[i])
                    s.group = i;
            g_slotNames[FromHex(f[1])] = s;
        }
    }
    const bool read = !g_slotNames.empty();
    for (const OwnName& o : kOwnNames)
        g_slotNames[Joaat(o.slot)] = {o.group, o.label};
    for (const OwnHash& o : kOwnHashes)
        g_slotNames[o.slot] = {o.group, o.label};
    if (!read)
        LOG_W("features: customize: db/vehicle-parts.txt is missing: parts have no names");
    else
        LOG_I("features: customize: %zu slot names, %zu part names", g_slotNames.size(), g_partNames.size());
}

// The order on a page; a slot that isn't here comes after these, by name.
const char* const kOrder[] = {
    "Engine", "Transmission", "Induction", "Nitrous / Boost", "Air Intakes", "Suspension & Stance",
    "Front Bumper", "Rear Bumper", "Splitter", "Canards", "Side Skirts", "Skirt Splitters", "Side Steps", "Diffuser", "Hood",
    "Hood Catches", "Grille", "Fenders", "Mirrors", "Roof", "Roof Scoop", "Roof Spoiler", "Roof Rack", "Spoiler", "Trunk", "Exhaust",
    "Exhaust Flames",
    "Rims", "Tires", "Tires (Rear)",
    "Headlights", "Headlight Bulbs", "Headlight Tint", "Headlight Tint (Special)", "Tail Light Tint", "Front Neon", "Middle Neon",
    "Rear Neon",
    "Window Tint", "Window Tint (Special)", "Interior Colorway", "Interior Layout", "Interior Material", "Interior Material Layout",
    "Interior Trim", "Stitching", "Seats", "Steering Wheel", "Shifter", "Roll Cage",
    "Plate Design", "Plate Frame", "Plate Position", "Plate Text", "Plate Style",
    "Shop Color", "Shop Finish", "Rim Color", "Rim Finish", "Rim Paint Layout", "Brake Calipers", "Livery", "Second Livery", "Sun Strip",
    "All Trim"};
size_t Order(const std::string& label) {
    return size_t(std::find_if(std::begin(kOrder), std::end(kOrder), [&](const char* o) { return label == o; }) - std::begin(kOrder));
}

std::string SlotLabel(uint32_t slot) {
    auto it = g_slotNames.find(slot);
    return it != g_slotNames.end() ? it->second.name : "Slot " + mem::Hex(slot);
}
int GroupOf(uint32_t slot) {
    auto it = g_slotNames.find(slot);
    return it != g_slotNames.end() ? it->second.group : kOther;
}

// ---- the car: read on the script thread, shown from this copy

struct Slot {
    uint32_t hash = 0, now = 0, stock = 0;  // the part in it, and the one it had when first seen; 0 = empty
    std::vector<uint32_t> parts;            // what the game's shops sell for this car
    bool Sold(uint32_t part) const { return std::find(parts.begin(), parts.end(), part) != parts.end(); }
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
std::vector<Fit> g_queue;  // script thread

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
// A set in its slot: the game fits the parts it is made of, elsewhere, and leaves the slot itself empty.
struct Set {
    uint32_t part = 0;
    std::vector<uint32_t> on, off;  // the parts it brought, and the ones that made way
};
struct Known {
    Handle veh;
    std::vector<uint32_t> first;
    std::unordered_map<uint32_t, uint32_t> stock;  // slot -> part, when first read
    std::unordered_map<uint32_t, Set> sets;        // slot -> the set put on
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
    g_known.emplace_back().veh = veh;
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

// What the game's shops sell for the vehicle in one slot. Without the shop types the game lists every part that fits the
// slot, the insides of its sets included (19,108 on a Furia; the shops sell 2,621 of those).
bool SoldParts(Handle veh, uint32_t slot, std::vector<uint32_t>& out) {
    constexpr uint32_t kTypes = 44;
    struct alignas(16) {
        uint32_t head[10] = {0, 0, kTypes, kTypes, 4};
        uint32_t type[kTypes];
    } shops;
    static_assert(offsetof(decltype(shops), type) == 0x28);
    for (uint32_t i = 0; i < kTypes; ++i)
        shops.type[i] = i;
    alignas(16) uint64_t list[2] = {};
    return Call(N_MOD_ITEMS_FOR_SLOT, Args().h(veh).i(int64_t(slot)).p(&shops).p(list)) && ReadArray(list[0], out);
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
        const bool fresh = k.stock.empty();
        size_t parts = 0;
        for (uint32_t s : slots) {
            Slot m;
            m.hash = s;
            m.now = InSlot(veh, s);
            if (fresh)
                k.stock[s] = m.now;
            m.stock = k.stock[s];
            if (auto set = k.sets.find(s); set != k.sets.end())
                m.now = set->second.part;
            if (!SoldParts(veh, s, m.parts) || m.parts.empty())
                continue;
            if (!g_slotNames.count(s) && std::none_of(m.parts.begin(), m.parts.end(), [](uint32_t p) { return g_partNames.count(p); }))
                continue;  // neither it nor its parts have a name
            parts += m.parts.size();
            car.slots.push_back(std::move(m));
        }
        std::sort(car.slots.begin(), car.slots.end(), [](const Slot& a, const Slot& b) {
            const std::string x = SlotLabel(a.hash), y = SlotLabel(b.hash);
            const size_t i = Order(x), j = Order(y);
            return i != j ? i < j : x < y;
        });
        for (PaintSlot& p : g_paint) {
            uint32_t rgb = 0;
            const bool has = PaintOf(InSlot(veh, p.slot), rgb);  // empty: the car has no such colour, and takes none
            if (has)
                p.colour.v = 0xFF000000u | rgb;
            p.last = p.colour.get();
            p.has = has;
        }
        LOG_I("features: customize: %s, %zu of %zu slots, %zu parts in the shops, %zu fitted; changes are kept in %s",
              VehByJoaat(f.model) >= 0 ? g_vehs[size_t(VehByJoaat(f.model))].name.c_str() : "unknown model", car.slots.size(), slots.size(), parts,
              f.parts.size(), k.saved ? "My Cars" : k.record ? ("record " + mem::Hex(k.record)).c_str() : "the car only");
    }
    std::lock_guard lock(g_mu);
    g_car = std::move(car);
}

// What is in the slot off, the new part on; the game does it a little later, so the car is read back, for up to 3 seconds.
struct Check {
    Handle veh;
    uint32_t slot, part;
    double at, last;
    int batch;
    bool set = false;                            // the game made other parts of it
    std::vector<uint32_t> before, brings, goes;  // the car without this part, what is to come on, what is to come off
};
std::vector<Check> g_checks;
struct Batch {
    int id = 0, total = 0, left = 0, ok = 0;
    std::string what;
} g_batch;

void Changed(Handle veh, double wait) { Knows(veh).saveAt = core::Now() + wait; }

bool In(const std::vector<uint32_t>& v, uint32_t x) { return std::find(v.begin(), v.end(), x) != v.end(); }

uint32_t SlotOf(uint32_t part) { return uint32_t(CallInt(N_MOD_ITEM_SLOT, Args().i(int64_t(part)))); }

void FitPart(Handle veh, uint32_t slot, uint32_t part, int batch = 0) {
    auto off = [&](uint32_t p) { Call(N_REMOVE_MOD_ITEM, Args().h(veh).i(int64_t(p))); };
    auto on = [&](uint32_t p) { Call(N_ADD_MOD_ITEM, Args().h(veh).i(int64_t(p))); };
    Known& k = Knows(veh);
    Check c{veh, slot, part, core::Now() + 0.15, core::Now() + 3, batch, false, {}, {}, {}};
    Fitted f;
    if (ReadFitted(veh, f))
        c.before = f.parts;
    std::vector<uint32_t> waited, back;
    Set old;
    if (auto it = k.sets.find(slot); it != k.sets.end()) {
        old = std::move(it->second);
        k.sets.erase(it);
        for (uint32_t p : old.off)  // what made way for it returns, unless another part sits there by now
            if (const uint32_t cur = InSlot(veh, SlotOf(p)); !In(c.before, p) && (!cur || In(old.on, cur)))
                back.push_back(p);
        std::erase_if(old.on, [&](uint32_t p) { return !In(f.parts, p); });
        std::erase_if(c.before, [&](uint32_t p) { return In(old.on, p); });
        c.before.insert(c.before.end(), back.begin(), back.end());
        for (uint32_t p : old.on)
            off(p);
    } else if (const uint32_t cur = InSlot(veh, slot); cur && cur != part)
        off(cur);
    const bool read = ReadWaiting(veh, false, waited);
    if (part)
        on(part);
    if (read && ReadWaiting(veh, false, c.brings))
        std::erase_if(c.brings, [&](uint32_t p) { return In(waited, p); });
    if (!ReadWaiting(veh, true, c.goes))
        c.goes.clear();
    // Two sets can share a part: adding it takes it off the list of parts to go.
    std::vector<uint32_t> taken;
    for (uint32_t p : c.brings)
        taken.push_back(SlotOf(p));
    bool shared = false;
    for (uint32_t p : old.on)
        if (!In(c.goes, p))
            taken.push_back(SlotOf(p)), shared = true;
    c.set = part && !In(c.brings, part) && (!c.brings.empty() || shared);
    for (uint32_t p : back)
        if (!In(taken, SlotOf(p)))
            on(p), c.brings.push_back(p);
    g_checks.push_back(std::move(c));
    Changed(veh, 1.5);
}

void CheckStep(double now) {
    for (size_t i = 0; i < g_checks.size();) {
        if (now < g_checks[i].at) {
            ++i;
            continue;
        }
        const Check c = g_checks[i];
        bool ok = false;
        Fitted f;
        if (Exists(c.veh) && VehHasMods(c.veh) && ReadFitted(c.veh, f)) {
            uint32_t cur = InSlot(c.veh, c.slot);
            ok = std::all_of(c.brings.begin(), c.brings.end(), [&](uint32_t p) { return In(f.parts, p); }) &&
                 std::none_of(c.goes.begin(), c.goes.end(), [&](uint32_t p) { return In(f.parts, p); }) && cur == (c.set ? 0 : c.part);
            if (!ok && now < c.last) {
                g_checks[i++].at = now + 0.1;
                continue;
            }
            if (ok && c.set) {
                cur = c.part;
                Set s{c.part, {}, {}};
                for (uint32_t p : f.parts)
                    if (!In(c.before, p))
                        s.on.push_back(p);
                for (uint32_t p : c.before)
                    if (!In(f.parts, p))
                        s.off.push_back(p);
                LOG_I("features: customize: %s: a set of %zu parts, %zu made way", SlotLabel(c.slot).c_str(), s.on.size(), s.off.size());
                Knows(c.veh).sets[c.slot] = std::move(s);
            }
            if (!ok)
                LOG_W("features: customize: %s: wanted %s (%zu parts), the slot holds %s", SlotLabel(c.slot).c_str(),
                      mem::Hex(c.part).c_str(), c.brings.size(), mem::Hex(cur).c_str());
            std::lock_guard lock(g_mu);
            if (g_car.veh == c.veh)
                for (Slot& s : g_car.slots)
                    if (s.hash == c.slot)
                        s.now = cur;
        }
        g_checks.erase(g_checks.begin() + long(i));
        if (c.batch && c.batch == g_batch.id) {
            g_batch.ok += ok;
            if (--g_batch.left == 0)
                menu::Notify(g_batch.what + ": " + std::to_string(g_batch.ok) + " of " + std::to_string(g_batch.total) + " parts");
        } else if (!ok && Exists(c.veh))
            menu::Notify("This car doesn't take it");
        menu::Refresh();
    }
}

// The upgrade of a slot: the highest "Stage N" or "Level N", else a turbo or an intake for a slot with nothing in it.
// 0: nothing here is better than something else (a stance, a tire), so nothing is picked.
uint32_t Best(const Slot& s) {
    uint32_t pick = 0;
    int top = 0;
    for (uint32_t p : s.parts) {
        auto it = g_partNames.find(p);
        if (it == g_partNames.end())
            continue;
        for (const char* w : {"Stage ", "Level "})
            if (const size_t at = it->second.find(w); at != std::string::npos)
                if (const int rank = std::atoi(it->second.c_str() + at + std::strlen(w)); rank > top)
                    top = rank, pick = p;
        if (!top && !s.now && (it->second == "Turbo Upgrade" || it->second == "Full Intake Upgrade"))
            pick = p;
    }
    return pick;
}

void Upgrade(Handle ped) {
    std::vector<Fit> todo;
    Handle veh;
    {
        std::lock_guard lock(g_mu);
        veh = g_car.veh;
        for (const Slot& s : g_car.slots)
            if (GroupOf(s.hash) == kPerformance)
                if (const uint32_t b = Best(s); b && b != s.now)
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
    bool preview = false;  // no message, nothing kept
};
std::vector<Restore> g_restores;

void QueueRestore(Handle veh, std::vector<uint32_t> want, const std::string& what, double wait) {
    std::erase_if(g_restores, [&](const Restore& r) { return r.veh == veh; });
    Knows(veh).sets.clear();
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
            LOG_I("features: customize: %s: %zu parts wanted, %zu too many, %zu missing after %d rounds",
                  r.what.c_str(), r.want.size(), off, on, r.pass);
            if (!r.preview)
                menu::Notify(off || on ? r.what + ": " + std::to_string(off + on) + " parts differ" : r.what + ": done");
            if (r.pass && !r.preview)
                Changed(r.veh, 0.5);
            if (!r.preview)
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
    return unnamed ? "Option " + std::to_string(++*unnamed) : "Other";
}

bool IsPaint(uint32_t slot) {
    return std::any_of(std::begin(g_paint), std::end(g_paint), [&](const PaintSlot& p) { return p.slot == slot; });
}

// The slots of a group; g_mu held.
void AddSlots(menu::Page& p, int group, int slotPage) {
    for (const Slot& s : g_car.slots) {
        if (GroupOf(s.hash) != group || IsPaint(s.hash))
            continue;
        menu::Item it = Row(SlotLabel(s.hash), [h = s.hash] { g_slot = h; });
        it.kind = menu::Kind::Submenu;
        it.page = slotPage;
        it.right = [now = !s.now ? "" : s.now == s.stock && !s.Sold(s.now) ? "Factory" : PartLabel(s.now)] { return now; };
        p.items.push_back(std::move(it));
    }
}

void FillGroup(menu::Page& p, int slotPage) {
    p.title = kGroups[g_group];
    p.items.clear();
    std::lock_guard lock(g_mu);
    AddSlots(p, g_group, slotPage);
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
        // Empty only where the car came with nothing, or with something a shop put there: never without its rims.
        const int group = GroupOf(slot);
        if (!s.stock || (s.Sold(s.stock) && (group == kPerformance || group == kBody || group == kWraps || group == kLights)))
            add(0, "None");
        else if (!s.Sold(s.stock))
            add(s.stock, "Factory");
        if (s.now && s.now != s.stock && !s.Sold(s.now))
            add(s.now, PartLabel(s.now));
        int unnamed = 0;
        for (uint32_t part : s.parts)
            add(part, PartLabel(part, &unnamed));
    }
    if (p.items.empty())
        p.items.push_back(Row("Nothing here"));
}

void FillPaint(menu::Page& p, int slotPage) {
    p.items.clear();
    g_paintWanted = true;
    auto divider = [&](const char* label) {
        menu::Item it = Row(label);
        it.kind = menu::Kind::Divider;
        p.items.push_back(std::move(it));
    };
    divider("Any Color");
    if (!g_paintReady)
        p.items.push_back(Row("Loading..."));
    for (PaintSlot& s : g_paint) {
        if (!s.has || !g_paintReady)
            continue;
        menu::Item it = Row(s.name);
        it.kind = menu::Kind::Colour;
        it.colour = &s.colour;
        it.noSave = true;
        p.items.push_back(std::move(it));
    }
    if (p.items.size() == 1)
        p.items.clear();
    std::lock_guard lock(g_mu);
    constexpr const char* kSections[] = {"Shop Paint", "Rims", "Wraps & Stickers", "Finishes"};
    for (int i = 0; i < 4; ++i) {
        const size_t was = p.items.size();
        divider(kSections[i]);
        AddSlots(p, kPaint + i, slotPage);
        if (p.items.size() == was + 1)
            p.items.pop_back();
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
    for (int g = 0; g < kPaint; ++g) {
        const auto n = std::count_if(g_car.slots.begin(), g_car.slots.end(),
                                     [&](const Slot& s) { return GroupOf(s.hash) == g && !IsPaint(s.hash); });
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
        if (const int idx = VehByJoaat(c.model); idx >= 0)
            it.onHover = HoverPreview(idx, -1, -1, 0, c.id);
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
                     Missing({&N_MOD_SLOTS, &N_MOD_ITEMS_FOR_SLOT, &N_GET_MOD_ITEM_IN_SLOT, &N_ADD_MOD_ITEM, &N_REMOVE_MOD_ITEM}), top)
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
    menu::SetOnEnter(paint, [slot](menu::Page& p) { FillPaint(p, slot); });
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

void DressPreview(Handle veh, int savedCar) {
    std::lock_guard lock(g_mu);
    if (const SavedCar* c = FindSaved(savedCar); c && !c->parts.empty())
        g_restores.push_back({veh, c->parts, "preview " + c->name, core::Now() + 0.1, 0, true});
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
    for (const Fit& f : fits) {  // one at a time: the last choice for a slot counts
        std::erase_if(g_queue, [&](const Fit& q) { return q.slot == f.slot; });
        g_queue.push_back(f);
    }
    while (!g_queue.empty() && g_checks.empty() && g_restores.empty()) {
        const Fit f = g_queue.front();
        g_queue.erase(g_queue.begin());
        Handle shown;
        {
            std::lock_guard lock(g_mu);
            shown = g_car.veh;
        }
        const Handle veh = PlayerVehicle(ped);
        if (!veh || !(veh == shown) || !VehHasMods(veh)) {
            menu::Notify("Get in the vehicle you opened this for");
            g_queue.clear();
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
