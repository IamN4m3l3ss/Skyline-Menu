#include "core/natives.h"

#include "core/core.h"
#include "core/probe.h"
#include "core/script.h"

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <bit>
#include <cstring>
#include <memory>
#include <sstream>
#include <unordered_map>
#include <vector>

namespace natives {
namespace {

std::vector<Native> g_all;
std::unordered_map<std::string, size_t> g_byName;  // full and short (after ::) upper-case names
std::unordered_map<uint64_t, size_t> g_byHash;
std::string g_why = "not initialised";
uintptr_t g_base = 0;
uint32_t g_size = 0;

struct Frame {
    uint64_t* args;
    uint64_t* results;
    int32_t argCount;
    int32_t pad;
};
using Handler = void (*)(Frame*);

std::string Upper(std::string s) {
    for (auto& c : s)
        c = char(toupper(static_cast<unsigned char>(c)));
    return s;
}

}  // namespace

bool Init() {
    g_all.clear();
    g_byName.clear();
    g_byHash.clear();
    const SkyHostApi* h = core::Host();
    uint32_t ts = 0, size = 0;
    probe::TitleIdentity(ts, size);
    std::wstring path = std::wstring(h->home) + L"db\\natives-1.0.2.1.json";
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
        g_why = "no native database at " + core::Narrow(path.c_str()) + " (run tools/deploy.sh)";
        LOG_W("natives: %s", g_why.c_str());
        return false;
    }
    json db;
    try {
        db = json::parse(text);
    } catch (const std::exception& e) {
        g_why = std::string("native database unreadable: ") + e.what();
        LOG_W("natives: %s", g_why.c_str());
        return false;
    }
    uint32_t wantTs = std::stoul(db["build"]["timestamp"].get<std::string>(), nullptr, 16);
    uint32_t wantSize = std::stoul(db["build"]["image_size"].get<std::string>(), nullptr, 16);
    if (ts != wantTs || size != wantSize) {
        char buf[200];
        snprintf(buf, sizeof(buf), "the running title (timestamp 0x%X, size 0x%X) is not build %s (0x%X, 0x%X)", ts,
                 size, db["build"]["version"].get<std::string>().c_str(), wantTs, wantSize);
        g_why = buf;
        LOG_W("natives: %s", g_why.c_str());
        return false;
    }
    g_base = h->titleBase;
    g_size = h->titleSize;
    for (const auto& e : db["natives"]) {
        Native n;
        n.name = e["name"].get<std::string>();
        n.hash = std::stoull(e["hash"].get<std::string>(), nullptr, 16);
        n.rva = uint32_t(std::stoul(e["rva"].get<std::string>(), nullptr, 16));
        n.args = e.value("args", -1);
        n.returns = e.value("returns", -1);
        n.sig = e.value("sig", "");
        if (n.rva == 0 || n.rva >= g_size)
            continue;
        size_t i = g_all.size();
        g_all.push_back(std::move(n));
        const Native& r = g_all.back();
        g_byName[Upper(r.name)] = i;
        size_t c = r.name.find("::");
        if (c != std::string::npos)
            g_byName.emplace(Upper(r.name.substr(c + 2)), i);  // short name, first wins
        g_byHash[r.hash] = i;
    }
    g_why.clear();
    LOG_I("natives: %zu natives of build %s", g_all.size(), db["build"]["version"].get<std::string>().c_str());
    return true;
}

bool Available(std::string* why) {
    if (why)
        *why = g_why;
    return !g_all.empty();
}

const Native* Find(const std::string& key) {
    if (key.size() > 2 && key[0] == '0' && (key[1] == 'x' || key[1] == 'X')) {
        auto it = g_byHash.find(std::stoull(key, nullptr, 16));
        return it == g_byHash.end() ? nullptr : &g_all[it->second];
    }
    auto it = g_byName.find(Upper(key));
    return it == g_byName.end() ? nullptr : &g_all[it->second];
}

bool Invoke(const Native& n, const uint64_t* args, int argCount, uint64_t* results) {
    if (g_all.empty() || argCount < 0 || argCount > 32 || n.rva >= g_size)
        return false;
    alignas(32) uint64_t a[32] = {};
    alignas(32) uint64_t r[16] = {};
    memcpy(a, args, size_t(argCount) * 8);
    Frame fr{a, r, argCount, 0};
    reinterpret_cast<Handler>(g_base + n.rva)(&fr);
    memcpy(results, r, 8 * 8);
    return true;
}

json Search(const std::string& query, size_t limit) {
    std::string q = Upper(query);
    json out = json::array();
    size_t total = 0;
    for (const auto& n : g_all) {
        if (Upper(n.name).find(q) == std::string::npos)
            continue;
        if (++total > limit)
            continue;
        char h[24];
        snprintf(h, sizeof(h), "0x%016llX", (unsigned long long)n.hash);
        json e{{"name", n.name}, {"hash", h}, {"handler", probe::Describe(g_base + n.rva)}};
        if (n.args >= 0)
            e["arg_slots"] = n.args, e["return_slots"] = n.returns;
        if (!n.sig.empty())
            e["sig"] = n.sig;
        out.push_back(e);
    }
    json j{{"natives", out}, {"total", total}, {"truncated", total > limit}};
    if (g_all.empty())
        j["unavailable"] = g_why;
    return j;
}

// ---------------------------------------------------------------- native_call
namespace {

uint32_t F32(double v) { return std::bit_cast<uint32_t>(float(v)); }

// One JSON argument -> slots. Numbers: integers as i64, others as f32. Strings: "i:-1" "u:0x10" "f:1.5" "b:true"
// "h:<lo>:<hi>" (or "h:<32 hex digits>") "v3:x,y,z" "s:text" (pointer to a NUL-terminated copy) "out:<bytes>"
// (pointer to a zeroed buffer of up to 256 bytes, returned after the call: for out-parameters) "mem:<hex bytes>" (the
// same, filled with those bytes: struct arguments such as stat ids).
using OutBuf = std::vector<uint8_t>;
void PushArg(const json& v, std::vector<uint64_t>& slots, std::vector<std::unique_ptr<std::string>>& keep,
             std::vector<std::unique_ptr<OutBuf>>& outs) {
    if (v.is_boolean()) {
        slots.push_back(v.get<bool>() ? 1 : 0);
        return;
    }
    if (v.is_number_integer()) {
        slots.push_back(uint64_t(v.get<int64_t>()));
        return;
    }
    if (v.is_number()) {
        slots.push_back(F32(v.get<double>()));
        return;
    }
    if (!v.is_string())
        throw std::runtime_error("argument " + v.dump() + ": use a number, bool or typed string");
    std::string s = v.get<std::string>();
    size_t c = s.find(':');
    if (c == std::string::npos)
        throw std::runtime_error("argument '" + s + "' has no type prefix (i: u: f: b: h: v3: s: out:)");
    std::string t = s.substr(0, c), x = s.substr(c + 1);
    if (t == "i")
        slots.push_back(uint64_t(std::stoll(x, nullptr, 0)));
    else if (t == "u")
        slots.push_back(std::stoull(x, nullptr, 0));
    else if (t == "f")
        slots.push_back(F32(std::stod(x)));
    else if (t == "b")
        slots.push_back(x == "1" || x == "true" ? 1 : 0);
    else if (t == "h") {
        size_t c2 = x.find(':');
        if (c2 != std::string::npos) {
            slots.push_back(std::stoull(x.substr(0, c2), nullptr, 16));
            slots.push_back(std::stoull(x.substr(c2 + 1), nullptr, 16));
        } else {
            if (x.rfind("0x", 0) == 0)
                x = x.substr(2);
            if (x.size() != 32)
                throw std::runtime_error("handle '" + s + "': give h:<lo>:<hi> or 32 hex digits (hi first)");
            slots.push_back(std::stoull(x.substr(16), nullptr, 16));
            slots.push_back(std::stoull(x.substr(0, 16), nullptr, 16));
        }
    } else if (t == "v3") {
        float f[3];
        std::stringstream ss(x);
        std::string part;
        for (int i = 0; i < 3; i++) {
            if (!std::getline(ss, part, ','))
                throw std::runtime_error("vector '" + s + "': give v3:x,y,z");
            f[i] = std::stof(part);
        }
        slots.push_back(uint64_t(std::bit_cast<uint32_t>(f[0])) | (uint64_t(std::bit_cast<uint32_t>(f[1])) << 32));
        slots.push_back(std::bit_cast<uint32_t>(f[2]));
    } else if (t == "s") {
        keep.push_back(std::make_unique<std::string>(x));
        slots.push_back(reinterpret_cast<uint64_t>(keep.back()->c_str()));
    } else if (t == "mem") {  // "mem:F2794320 00000000": a buffer filled with these bytes, returned like out:
        std::string hex;
        for (char ch : x)
            if (std::isxdigit(static_cast<unsigned char>(ch)))
                hex += ch;
        if (hex.empty() || hex.size() % 2 || hex.size() > 512)
            throw std::runtime_error("mem buffer '" + s + "': 1..256 bytes of hex");
        auto buf = std::make_unique<OutBuf>(std::max<size_t>(16, (hex.size() / 2 + 15) & ~size_t(15)), 0);
        for (size_t i = 0; i < hex.size(); i += 2)
            (*buf)[i / 2] = uint8_t(std::stoul(hex.substr(i, 2), nullptr, 16));
        outs.push_back(std::move(buf));
        slots.push_back(reinterpret_cast<uint64_t>(outs.back()->data()));
    } else if (t == "out") {
        size_t n = std::stoul(x, nullptr, 0);
        if (n == 0 || n > 256)
            throw std::runtime_error("out buffer '" + s + "': 1..256 bytes");
        outs.push_back(std::make_unique<OutBuf>((n + 15) & ~size_t(15), 0));
        slots.push_back(reinterpret_cast<uint64_t>(outs.back()->data()));
    } else {
        throw std::runtime_error("unknown argument type '" + t + "'");
    }
}

std::string Hex64(uint64_t v) {
    char b[24];
    snprintf(b, sizeof(b), "0x%016llX", (unsigned long long)v);
    return b;
}

}  // namespace

json CallTool(const json& a) {
    if (!core::g.mcpNativeCalls)
        throw std::runtime_error("native calls are off: set NativeCalls=1 in [MCP] of settings\\skyline.ini and "
                                 "reload the core");
    std::string why;
    if (!Available(&why))
        throw std::runtime_error("natives unavailable: " + why);
    const Native* n = Find(a.at("native").get<std::string>());
    if (!n)
        throw std::runtime_error("unknown native " + a.at("native").get<std::string>() + " (try natives_find)");
    std::vector<uint64_t> slots;
    std::vector<std::unique_ptr<std::string>> keep;
    std::vector<std::unique_ptr<OutBuf>> outBufs;
    for (const auto& v : a.value("args", json::array()))
        PushArg(v, slots, keep, outBufs);
    if (n->args >= 0 && int(slots.size()) != n->args && !a.value("force", false))
        throw std::runtime_error(n->name + " takes " + std::to_string(n->args) + " argument slots, got " +
                                 std::to_string(slots.size()) + " (handles and vectors take 2; force=true overrides)");
    if (slots.size() > 32)
        throw std::runtime_error("more than 32 argument slots");
    int nret = std::clamp(a.value("return_slots", n->returns >= 0 ? n->returns : 2), 0, 8);

    struct Out {
        uint64_t r[8] = {};
        bool ok = false;
        double ms = 0;
    };
    auto out = std::make_shared<Out>();
    auto args = std::make_shared<std::vector<uint64_t>>(slots);
    auto kept = std::make_shared<std::vector<std::unique_ptr<std::string>>>(std::move(keep));
    auto outs = std::make_shared<std::vector<std::unique_ptr<OutBuf>>>(std::move(outBufs));
    const Native native = *n;
    LOG_I("MCP native_call %s %s", native.name.c_str(), a.value("args", json::array()).dump().c_str());
    std::string err;
    if (!script::Run(
            [out, args, kept, outs, native] {
                LARGE_INTEGER f, t0, t1;
                QueryPerformanceFrequency(&f);
                QueryPerformanceCounter(&t0);
                out->ok = Invoke(native, args->data(), int(args->size()), out->r);
                QueryPerformanceCounter(&t1);
                out->ms = double(t1.QuadPart - t0.QuadPart) * 1000.0 / double(f.QuadPart);
            },
            a.value("timeout_ms", 3000), err))
        throw std::runtime_error(err);
    if (!out->ok)
        throw std::runtime_error("the call was refused");
    json slotsOut = json::array();
    for (int i = 0; i < nret; i++)
        slotsOut.push_back(Hex64(out->r[i]));
    json j{{"native", native.name}, {"result_slots", slotsOut}, {"ms", out->ms}};
    if (!native.sig.empty())
        j["sig"] = native.sig;
    json views;
    if (nret >= 1) {
        views["i32"] = int32_t(uint32_t(out->r[0]));
        views["f32"] = std::bit_cast<float>(uint32_t(out->r[0]));
        views["bool"] = uint32_t(out->r[0]) != 0;
    }
    if (nret >= 2) {
        views["handle"] = "h:" + Hex64(out->r[0]) + ":" + Hex64(out->r[1]);
        views["v3"] = {std::bit_cast<float>(uint32_t(out->r[0])), std::bit_cast<float>(uint32_t(out->r[0] >> 32)),
                       std::bit_cast<float>(uint32_t(out->r[1]))};
    }
    j["as"] = views;
    if (!outs->empty()) {
        json bufs = json::array();
        for (const auto& b : *outs) {
            json q = json::array(), f = json::array();
            for (size_t i = 0; i + 8 <= b->size(); i += 8) {
                uint64_t v;
                memcpy(&v, b->data() + i, 8);
                q.push_back(Hex64(v));
            }
            for (size_t i = 0; i + 4 <= b->size(); i += 4) {
                float v;
                memcpy(&v, b->data() + i, 4);
                f.push_back(v);
            }
            bufs.push_back({{"qwords", q}, {"f32", f}});
        }
        j["out"] = bufs;
    }
    return j;
}

}  // namespace natives
