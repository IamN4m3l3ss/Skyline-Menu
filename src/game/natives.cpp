#include "game/natives.h"

#include "core/core.h"

#include <nlohmann/json.hpp>

#include <cctype>
#include <deque>
#include <fstream>
#include <mutex>
#include <unordered_map>

namespace natives {
namespace {

std::deque<Native> g_all;  // stable addresses: Find hands out pointers
std::unordered_map<std::string, const Native*> g_byName;  // full and short (after ::) upper-case names
std::unordered_map<uint64_t, const Native*> g_byHash;
std::mutex g_mutex;  // Find runs on the script thread, the menu and the dev tools

std::string Upper(std::string s) {
    for (char& c : s)
        c = char(std::toupper(uint8_t(c)));
    return s;
}

}  // namespace

bool Init() {
    std::lock_guard lock(g_mutex);
    g_all.clear(), g_byName.clear(), g_byHash.clear();
    const pengvin::Host& pv = core::Pv();
    nlohmann::json db;
    try {
        std::ifstream f(core::Db("natives"), std::ios::binary);
        db = nlohmann::json::parse(f);
    } catch (const std::exception& e) {
        LOG_W("natives: the native list can't be read (%s); no slot counts to check against", e.what());
    }
    size_t own = 0, other = 0, missing = 0;
    if (db.contains("natives"))
        for (const auto& e : db["natives"]) {
            Native n;
            n.name = e.at("name").get<std::string>();
            const uint64_t listed = std::stoull(e.at("hash").get<std::string>(), nullptr, 16);
            n.hash = pv.natives.resolve({n.name.data(), n.name.size()});
            n.rva = uint32_t(std::stoul(e.value("rva", std::string("0")), nullptr, 16));
            n.args = e.value("args", -1);
            n.returns = e.value("returns", -1);
            n.sig = e.value("sig", "");
            if (!n.hash) {  // PengVIn doesn't know the name: by our hash, if it has that handler
                ++missing;
                if (!pv.natives.exists(listed))
                    continue;
                n.hash = listed;
            }
            (n.hash == listed ? own : other)++;
            g_all.push_back(std::move(n));
            const Native* p = &g_all.back();
            g_byName[Upper(p->name)] = p;
            if (size_t c = p->name.find("::"); c != std::string::npos)
                g_byName.emplace(Upper(p->name.substr(c + 2)), p);  // short name, first wins
            g_byHash[p->hash] = p;
        }
    LOG_I("natives: %zu callable (%zu with our hash, %zu with another, %zu by our hash only)", g_all.size(), own, other, missing);
    return !g_all.empty();
}

const Native* Find(const std::string& key) {
    std::lock_guard lock(g_mutex);
    if (key.size() > 2 && key[0] == '0' && (key[1] == 'x' || key[1] == 'X')) {
        auto it = g_byHash.find(std::stoull(key, nullptr, 16));
        return it == g_byHash.end() ? nullptr : it->second;
    }
    auto it = g_byName.find(Upper(key));
    if (it != g_byName.end())
        return it->second;
    // Not in our list: PengVIn may still know it (no slot count then)
    const uint64_t h = core::Pv().natives.resolve({key.data(), key.size()});
    if (!h)
        return nullptr;
    g_all.push_back({key, h, 0, -1, -1, ""});
    g_byHash[h] = g_byName[Upper(key)] = &g_all.back();
    return &g_all.back();
}

bool Invoke(const Native& n, const uint64_t* args, int argCount, Results results) {
    return core::Pv().natives.invoke(n.hash, args, size_t(argCount), results.data(), results.size());
}

std::vector<Native> Search(const std::string& query, size_t limit, size_t& total) {
    const std::string q = Upper(query);
    std::vector<Native> out;
    total = 0;
    std::lock_guard lock(g_mutex);
    for (const Native& n : g_all)
        if (Upper(n.name).find(q) != std::string::npos && ++total <= limit)
            out.push_back(n);
    return out;
}

size_t Count() {
    std::lock_guard lock(g_mutex);
    return g_all.size();
}

}  // namespace natives
