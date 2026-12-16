#include "features/vehicle_list.h"

#include "core/core.h"
#include "game/calls.h"
#include "game/native_list.h"

#include <windows.h>

#include <nlohmann/json.hpp>

#include <atomic>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace features {

using json = nlohmann::json;

static std::vector<std::atomic<int16_t>> g_vehCls;  // index into g_vehClasses the game's model type puts it in, -1 = catalog

const std::string& VehClass(size_t i) {
    int c = i < g_vehCls.size() ? g_vehCls[i].load(std::memory_order_relaxed) : -1;
    return c >= 0 && c < int(g_vehClasses.size()) ? g_vehClasses[c].first : g_vehs[i].cls;
}

bool LoadVehicles(std::string& why) {
    std::wstring path = std::wstring(core::Host()->home) + L"db\\vehicles.json";
    std::string text;
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f != INVALID_HANDLE_VALUE) {
        LARGE_INTEGER sz{};
        GetFileSizeEx(f, &sz);
        text.resize(size_t(sz.QuadPart));
        DWORD got = 0;
        if (!ReadFile(f, text.data(), DWORD(text.size()), &got, nullptr) || got != text.size())
            text.clear();
        CloseHandle(f);
    }
    if (text.empty()) {
        why = "no vehicle list at " + core::Narrow(path.c_str()) + " (run tools/deploy.sh)";
        return false;
    }
    try {
        json db = json::parse(text);
        for (auto& c : db.at("classes"))
            g_vehClasses.emplace_back(c.at("id").get<std::string>(), c.at("label").get<std::string>());
        for (auto& v : db.at("vehicles")) {
            VehDef d;
            d.model = v.at("model").get<std::string>();
            d.name = v.at("name").get<std::string>();
            d.cls = v.at("class").get<std::string>();
            d.hash = std::stoull(v.at("hash").get<std::string>(), nullptr, 16);
            d.special = v.value("special", false);
            g_vehs.push_back(std::move(d));
        }
    } catch (const std::exception& e) {
        why = std::string("vehicle list unreadable: ") + e.what();
        g_vehs.clear();
        g_vehClasses.clear();
        return false;
    }
    g_vehState = std::vector<std::atomic<int8_t>>(g_vehs.size());
    g_vehCls = std::vector<std::atomic<int16_t>>(g_vehs.size());
    for (auto& c : g_vehCls)
        c.store(-1);
    return true;
}

// Script thread: check a few catalog models per frame against the game's model registry.
void CheckVehicleModels() {
    size_t i = g_vehChecked.load(std::memory_order_relaxed);
    for (size_t n = 0; n < 16 && i < g_vehs.size(); ++n, ++i) {
        uint64_t h = g_vehs[i].hash;
        bool ok = (CallInt(N_IS_MODEL_VALID, Args().put(h)) & 0xFF) && (CallInt(N_IS_MODEL_A_VEHICLE, Args().put(h)) & 0xFF);
        g_vehState[i].store(ok ? 1 : -1, std::memory_order_relaxed);
    }
    if (i == g_vehs.size() && g_vehChecked.load() != i) {
        size_t ok = 0;
        for (auto& st : g_vehState)
            ok += st.load() == 1;
        LOG_I("features: vehicle list checked: %zu of %zu models are in the game", ok, g_vehs.size());
    }
    g_vehChecked.store(i, std::memory_order_relaxed);
}

}  // namespace features
