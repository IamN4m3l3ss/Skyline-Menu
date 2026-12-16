#include "game/addresses.h"

#include "core/core.h"
#include "game/probe.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <fstream>
#include <iterator>
#include <unordered_map>

namespace addr {
namespace {

using json = nlohmann::json;

bool Check(Address& a, uintptr_t at, const json& e) {
    if (e.value("data", false))
        return true;
    for (int b : probe::ParsePattern(e.at("bytes").get<std::string>()))
        a.bytes.push_back(uint8_t(b));
    const size_t n = a.bytes.size(), must = std::min(n, e.value("live", n));
    std::vector<uint8_t> shipped(n), live(must);
    if (!n || !probe::PristineRead(at, shipped.data(), n) || (must && !probe::Read(at, live.data(), must))) {
        a.why = std::string(a.name) + ": can't read " + probe::Describe(at);
        return false;
    }
    if (shipped != a.bytes) {
        a.why = std::string(a.name) + ": other code than expected at " + probe::Describe(at);
        return false;
    }
    a.skip = e.value("hook_at", 0u);
    if (a.skip >= must)
        a.skip = 0;
    if (std::equal(live.begin(), live.end(), a.bytes.begin()))
        return true;
    // Before our spot: the shipped bytes, or another mod's jump (E9 rel32, or FF 25 with the address behind it).
    const bool front = std::equal(live.begin(), live.begin() + a.skip, a.bytes.begin());
    a.shared = !front && (live[0] == 0xE9 || (live[0] == 0xFF && live[1] == 0x25));
    auto from = live.begin() + a.skip;
    auto expect = a.bytes.begin() + a.skip;
    a.hooked = e.value("hook", false) && live.end() - from > 5 && *from == 0xE9 && std::equal(from + 5, live.end(), expect + 5);
    const bool ok = (front || a.shared) && (a.hooked || std::equal(from, live.end(), expect));
    if (!ok)
        a.why = std::string(a.name) + ": " + probe::Describe(at) + " was changed by something else";
    else if (a.shared)
        LOG_I("addresses: %s: another mod hooks it too, ours goes after its jump", a.name);
    return ok;
}

}  // namespace

json ListForThisGame(const wchar_t* kind, std::string& why) {
    uint32_t time = 0, size = 0;
    probe::TitleIdentity(time, size);
    const std::wstring dir = std::wstring(core::Host()->home) + L"db\\";
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW((dir + kind + L"*.json").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) {
        why = "no " + core::Narrow(kind) + " list in " + core::Narrow(dir.c_str());
        return {};
    }
    why = "no " + core::Narrow(kind) + " list for this version of the game";
    json found;
    do {
        try {
            std::ifstream f((dir + fd.cFileName).c_str(), std::ios::binary);
            json j = json::parse(f);
            if (std::stoul(j.at("build").at("timestamp").get<std::string>(), nullptr, 16) == time &&
                std::stoul(j.at("build").at("image_size").get<std::string>(), nullptr, 16) == size)
                found = std::move(j);
        } catch (const std::exception& e) {
            why = core::Narrow(fd.cFileName) + " is unreadable: " + e.what();
            LOG_W("addresses: %s", why.c_str());
        }
    } while (found.is_null() && FindNextFileW(h, &fd));
    FindClose(h);
    return found;
}

bool Init() {
    std::string why;
    probe::Module t;
    json list = probe::Title(t) ? ListForThisGame(L"addresses", why) : json();
    if (!t.base)
        why = "the game image was not found";
    std::unordered_map<std::string, const json*> byName;
    if (!list.is_null())
        for (const json& e : list.at("addresses"))
            byName[e.value("name", "")] = &e;
    int good = 0, all = 0;
    std::string missing;
    for (Address* a = Address::first; a; a = a->next) {
        ++all;
        a->at = 0, a->skip = 0, a->hooked = a->shared = false, a->bytes.clear();
        auto it = byName.find(a->name);
        if (it == byName.end()) {
            a->why = list.is_null() ? why : std::string(a->name) + " is not in the address list";
            missing += std::string(" ") + a->name;
            continue;
        }
        try {
            const uint32_t rva = uint32_t(std::stoul(it->second->at("rva").get<std::string>(), nullptr, 16));
            if (!rva || rva >= t.size)
                a->why = std::string(a->name) + ": address outside the game";
            else if (Check(*a, t.base + rva, *it->second))
                a->at = t.base + rva, a->why.clear(), ++good;
        } catch (const std::exception& x) {
            a->why = std::string(a->name) + ": " + x.what();
        }
        if (!a->at)
            LOG_W("addresses: %s", a->why.c_str());
    }
    if (list.is_null())
        LOG_W("addresses: %s", why.c_str());
    else
        LOG_I("addresses: %d of %d checked and in place", good, all);
    if (!list.is_null() && !missing.empty())
        LOG_W("addresses: not in the list:%s", missing.c_str());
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
