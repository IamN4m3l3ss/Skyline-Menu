// A car the player owns is a row in the player's inventory; the row names a record in the game's list of stored vehicles
// (parts, plate, paint, condition), and the save holds both. The game's own scripts write a changed car back with
// _UPDATE_KEPT_VEHICLE_STATE(vehicle, record id, detailed): the same is done here.
//
// Read from the code and checked against the running game on 2026-12-23 (dev/tools/ownedcars.py): all ten car rows named
// a record in the list and an item "vehiclespec_<model>_base_spec_item".
#include "features/owned_cars.h"

#include "core/core.h"
#include "features/garage.h"
#include "features/money.h"
#include "features/vehicle_list.h"
#include "features/vehicle_parts.h"
#include "game/mem.h"
#include "game/native_list.h"
#include "game/title.h"

#include <algorithm>
#include <cstring>
#include <vector>

namespace features {

// The rows of an inventory: storage +0x60 = how many groups, +0x68 = the groups; a group is 16 marks (high bit = empty)
// and 16 entries of 24 bytes {guid, row*} (the game's own lookup, title+0x5416470).
static bool Rows(uint64_t inventory, std::vector<uint64_t>& out) {
    constexpr uint32_t kGroup = 0x190;
    uint64_t storage = 0, groups = 0;
    uint32_t n = 0;
    if (!inventory || !Rd(inventory + 0x10, storage) || !storage || !Rd(storage + 0x60, n) || !Rd(storage + 0x68, groups) || !groups ||
        n > 4096)
        return false;
    std::vector<uint8_t> b(size_t(n) * kGroup);
    if (n && !mem::Read(uintptr_t(groups), b.data(), b.size()))
        return false;
    for (uint32_t g = 0; g < n; ++g)
        for (uint32_t i = 0; i < 16; ++i)
            if (b[g * kGroup + i] < 0x80) {
                uint64_t row = 0;
                std::memcpy(&row, &b[g * kGroup + 0x10 + i * 0x18 + 0x10], 8);
                if (row)
                    out.push_back(row);
            }
    return true;
}

// A row: +0x30 the row it is in (a garage), +0x38 its item, whose hash is at +8. Vehicle rows: +0x68 the record's id.
static uint32_t ItemOf(uint64_t row) {
    uint64_t def = 0;
    uint32_t item = 0;
    return row && Rd(row + 0x38, def) && def && Rd(def + 8, item) ? item : 0;
}

OwnedCar FindOwned(Handle veh) {
    Fitted live;
    if (!g_money)
        return {0, "your garage can't be read"};
    if (!ReadFitted(veh, live))
        return VehHasMods(veh) ? OwnedCar{0, "its parts can't be read"} : OwnedCar{};
    const int idx = VehByJoaat(live.model);
    if (idx < 0)
        return {};
    const uint32_t item = Joaat("vehiclespec_" + g_vehs[size_t(idx)].model + "_base_spec_item");
    std::vector<uint64_t> rows;
    if (!Rows(PlayerInventory(), rows))
        return {0, "your garage can't be read"};
    const std::vector<PvEntry> records = ReadStoredStates();
    // A car in a garage isn't the one being driven: a copy of it can carry its plate.
    static const uint32_t out[] = {Joaat("vehicle_storage_personal"), Joaat("vehicle_storage_pool"),
                                   Joaat("vehicle_storage_exclusive")};
    std::vector<const PvEntry*> mine;
    for (uint64_t row : rows) {
        uint64_t parent = 0;
        uint32_t id = 0;
        if (ItemOf(row) != item || !Rd(row + 0x30, parent) || !Rd(row + 0x68, id) || !id)
            continue;
        if (const uint32_t in = ItemOf(parent); std::find(std::begin(out), std::end(out), in) == std::end(out))
            continue;
        if (records.empty())
            return {0, "your stored vehicles can't be read"};
        for (const PvEntry& e : records)
            if (e.id == id && e.model == live.model && std::find(mine.begin(), mine.end(), &e) == mine.end())
                mine.push_back(&e);
    }
    if (mine.empty())
        return {};
    // Another car of the same model on the street has another plate.
    const std::string plate = PlateOf(veh);
    if (plate.empty())
        return {0, "its plate can't be read"};
    const PvEntry* found = nullptr;
    for (const PvEntry* e : mine)
        if (e->plate == plate) {
            if (found)
                return {0, "two of your cars have this plate"};
            found = e;
        }
    LOG_I("features: customize: %s, plate [%s]: %zu of your cars of this model are out, %s", g_vehs[size_t(idx)].name.c_str(),
          plate.c_str(), mine.size(), found ? ("this is record " + mem::Hex(found->id)).c_str() : "none with this plate");
    return found ? OwnedCar{found->id, {}} : OwnedCar{};
}

OwnedSave SaveOwned(Handle veh, uint32_t record) {
    if (!N_UPDATE_KEPT_STATE.n || !N_STATE_DETAILED.n)
        return {"this game version can't do it"};
    if (const OwnedCar o = FindOwned(veh); o.record != record)  // again: minutes can have passed
        return {o.why.empty() ? "it isn't the same car any more" : o.why};
    Fitted live;
    if (!ReadFitted(veh, live) || live.parts.empty())
        return {"the car's parts can't be read"};
    const std::vector<uint32_t> before = StoredParts(record);
    uint64_t r[natives::kResults] = {};
    if (!Call(N_STATE_DETAILED, Args().i(int64_t(record)), r))
        return {"the game's record can't be read"};
    const bool detailed = r[0] & 0xFF;
    const bool took = CallInt(N_UPDATE_KEPT_STATE, Args().h(veh).i(int64_t(record)).b(detailed)) & 0xFF;
    std::vector<uint32_t> after = StoredParts(record);
    const bool read = ReadFitted(veh, live) && !after.empty();
    std::sort(after.begin(), after.end());
    std::sort(live.parts.begin(), live.parts.end());
    const bool same = took && read && after == live.parts;
    LOG_I("features: customize: record %s: %zu parts before, %zu now, the car has %zu: %s", mem::Hex(record).c_str(), before.size(),
          after.size(), live.parts.size(), same ? "the same as the car" : took ? "NOT the same" : "refused by the game");
    return {same ? "" : !took ? "the game refused" : read ? "the game's record doesn't match the car" : "the record can't be checked", true, took};
}

}  // namespace features
