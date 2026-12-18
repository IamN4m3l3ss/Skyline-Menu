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
    const size_t n = a.bytes.size();
    size_t must = std::min(n, e.value("live", n));
#ifdef __linux__  // no shipped copy to compare with: the version of the game is right (Init), the running bytes must match
    const std::vector<uint8_t>& shipped = a.bytes;
    const bool readable = true;
#else
    std::vector<uint8_t> shipped(n);
    const bool readable = probe::PristineRead(at, shipped.data(), n);
#endif
    std::vector<uint8_t> live(must);
    if (!n || !readable || (must && !probe::Read(at, live.data(), must))) {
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
#ifdef __linux__
    struct AtEntry {  // hooks go to the entry there, unless somebody else has it
        Address& a;
        ~AtEntry() { a.skip = a.shared ? a.skip : 0; }
    } atEntry{a};
#endif
    if (std::equal(live.begin(), live.end(), a.bytes.begin()))
        return true;
    // Before our spot: the shipped bytes, or another mod's jump (E9 rel32, or FF 25 with the address behind it).
    const bool front = std::equal(live.begin(), live.begin() + a.skip, a.bytes.begin());
    a.shared = !front && (live[0] == 0xE9 || (live[0] == 0xFF && live[1] == 0x25));
    auto from = live.begin() + a.skip;
    auto expect = a.bytes.begin() + a.skip;
    // Our own jump from an earlier core: E9 rel32, then the shipped bytes; PengVIn fills the rest of the instruction it
    // cut with NOPs first (pengvin-loader mods/patches.rs, install: patch_bytes.resize(len, 0x90)).
    auto rest = from + 5;
    if (live.end() - from > 5)
        while (rest < live.end() && rest - from < 20 && *rest == 0x90 && *rest != *(expect + (rest - from)))
            ++rest;
    a.hooked = e.value("hook", false) && live.end() - from > 5 && *from == 0xE9 && std::equal(rest, live.end(), expect + (rest - from));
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
    const std::wstring dir = core::DbDir();
    std::vector<std::filesystem::path> files;
    std::error_code ec;
    const std::string start = core::Narrow(kind);
    for (auto it = std::filesystem::directory_iterator(core::Path(dir), ec); !ec && it != std::filesystem::directory_iterator(); it.increment(ec))
        if (it->path().extension() == ".json" && it->path().filename().string().rfind(start, 0) == 0)
            files.push_back(it->path());
    std::sort(files.begin(), files.end());
    if (files.empty()) {
        why = "no " + core::Narrow(kind) + " list in " + core::Narrow(dir.c_str());
        return {};
    }
    why = "no " + core::Narrow(kind) + " list for this version of the game";
    json found;
    for (const auto& file : files) {
        if (!found.is_null())
            break;
        try {
            std::ifstream f(file, std::ios::binary);
            json j = json::parse(f);
            if (std::stoul(j.at("build").at("timestamp").get<std::string>(), nullptr, 16) == time &&
                std::stoul(j.at("build").at("image_size").get<std::string>(), nullptr, 16) == size)
                found = std::move(j);
        } catch (const std::exception& e) {
            why = file.filename().string() + " is unreadable: " + e.what();
            LOG_W("addresses: %s", why.c_str());
        }
    }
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
