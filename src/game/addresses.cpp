#include "game/addresses.h"

#include "core/core.h"
#include "game/mem.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <fstream>
#include <unordered_map>

namespace addr {
namespace {

using json = nlohmann::json;

// The running bytes are the list's, or ours: the loader has its hook there (it checked the bytes when it put it in).
bool Check(Address& a, uintptr_t at, const json& e) {
    a.hook = e.value("hook", false);
    if (e.value("data", false))
        return true;
    for (int b : mem::ParsePattern(e.at("bytes").get<std::string>()))
        a.bytes.push_back(uint8_t(b));
    const size_t must = std::min(a.bytes.size(), e.value("live", a.bytes.size()));
    if (!must)
        return true;  // only its place is used (compared with a pointer), never its code
    std::vector<uint8_t> live(must);
    if (!mem::Read(at, live.data(), must)) {
        a.why = std::string(a.name) + ": can't read " + mem::Describe(at);
        return false;
    }
    if (std::equal(live.begin(), live.end(), a.bytes.begin()) || (a.hook && core::L().hooked(at)))
        return true;
    // Mod interface 1.6: other mods' hooks are links in a chain, so their jump may sit there. The title's own bytes (from its
    // file) tell whether it is the expected function; calls and our hook then go through the chain.
    const pengvin::Host& pv = core::Pv();
    if (pengvin::Has16(&pv) && pv.detoursMore.originalBytes(pv.detoursMore.ctx, at, live.data(), must) &&
        std::equal(live.begin(), live.end(), a.bytes.begin())) {
        LOG_I("addresses: %s: another mod has changed its first bytes (a hook); the title's own code is the expected one",
              a.name);
        return true;
    }
    a.why = std::string(a.name) + ": other code than expected at " + mem::Describe(at) + " (another game version, or another mod changed it)";
    return false;
}

}  // namespace

bool Init() {
    const pengvin::Host& pv = core::Pv();
    json list;
    std::string why;
    try {
        std::ifstream f(core::Db("addresses"), std::ios::binary);
        list = json::parse(f);
        if (std::stoul(list.at("build").at("timestamp").get<std::string>(), nullptr, 16) != pv.titleTime ||
            std::stoul(list.at("build").at("image_size").get<std::string>(), nullptr, 16) != pv.titleSize)
            why = "the address list is for another version of the game", list = nullptr;
    } catch (const std::exception& e) {
        why = std::string("the address list can't be read: ") + e.what(), list = nullptr;
    }
    std::unordered_map<std::string, const json*> byName;
    if (!list.is_null())
        for (const json& e : list.at("addresses"))
            byName[e.value("name", "")] = &e;
    int good = 0, all = 0;
    for (Address* a = Address::first; a; a = a->next) {
        ++all;
        a->at = 0, a->hook = false, a->bytes.clear();
        auto it = byName.find(a->name);
        if (it == byName.end()) {
            a->why = list.is_null() ? why : std::string(a->name) + " is not in the address list";
            continue;
        }
        try {
            const uint32_t rva = uint32_t(std::stoul(it->second->at("rva").get<std::string>(), nullptr, 16));
            if (!rva || rva >= pv.titleSize)
                a->why = std::string(a->name) + ": outside the game";
            else if (Check(*a, pv.titleBase + rva, *it->second))
                a->at = pv.titleBase + rva, a->why.clear(), ++good;
        } catch (const std::exception& x) {
            a->why = std::string(a->name) + ": " + x.what();
        }
        if (!a->at && !list.is_null())
            LOG_W("addresses: %s", a->why.c_str());
    }
    if (list.is_null())
        LOG_W("addresses: %s", why.c_str());
    else
        LOG_I("addresses: %d of %d checked and in place", good, all);
    return good == all;
}

bool Need(std::initializer_list<const Address*> all, std::string& why) {
    for (const Address* a : all)
        if (!a->at) {
            why = a->why;
            return false;
        }
    return true;
}

}  // namespace addr
