#include "debug/tools.h"

#include "core/core.h"
#include "radio/apu.h"
#include "features/money.h"
#include "features/vehicle_create.h"
#include "game/calls.h"
#include "game/mem.h"
#include "game/native_list.h"
#include "game/natives.h"
#include "game/peds.h"
#include "game/script.h"
#include "gpu/vk.h"
#include "menu/overlay.h"
#include "radio/station.h"
#include "version.h"

#include <Zydis/Zydis.h>

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstring>
#include <fstream>
#include <memory>
#include <sstream>
#include <stdexcept>

using json = nlohmann::json;

namespace tools {
namespace {

json Str(const char* d) { return {{"type", "string"}, {"description", d}}; }
json Int(const char* d, int def) { return {{"type", "integer"}, {"description", d}, {"default", def}}; }
json Bool(const char* d, bool def) { return {{"type", "boolean"}, {"description", d}, {"default", def}}; }
json Obj(json props, std::vector<std::string> required = {}) {
    json s{{"type", "object"}, {"properties", std::move(props)}, {"additionalProperties", false}};
    if (!required.empty())
        s["required"] = required;
    return s;
}

// "title+0x1234", "0x7f..." or a number
uintptr_t Addr(const json& a, const char* key) {
    if (!a.contains(key))
        throw std::runtime_error(std::string("missing '") + key + "'");
    const json& v = a[key];
    if (v.is_number())
        return uintptr_t(v.get<uint64_t>());
    std::string s = v.get<std::string>();
    s.erase(std::remove(s.begin(), s.end(), ' '), s.end());
    if (s.rfind("title+", 0) == 0)
        return core::TitleBase() + uintptr_t(std::stoull(s.substr(6), nullptr, 16));
    return uintptr_t(std::stoull(s, nullptr, 16));
}

void NeedNativeCalls() {
    if (!g_nativeCalls)
        throw std::runtime_error("tools that run game code are off: NativeCalls=1 in [MCP] of settings/skyline.ini, then reload");
}

// Runs fn on the script thread; its results go through the shared state, so a late run (after a timeout) is harmless.
template <class T, class F> std::shared_ptr<T> OnScript(F fn, int timeoutMs = 3000) {
    auto state = std::make_shared<T>();
    std::string err;
    if (!script::Run([state, fn] { fn(*state); }, timeoutMs, err))
        throw std::runtime_error(err);
    return state;
}

// ------------------------------------------------------------------ status, log, reload
json Status(const json&) {
    const pengvin::Host& pv = core::Pv();
    return {{"skyline", SKYLINE_VERSION},
            {"core_file", core::L().coreFile},
            {"core_reloads", core::L().reloads},
            {"title_base", mem::Hex(core::TitleBase())},
            {"title_size", mem::Hex(core::TitleSize())},
            {"title_time", mem::Hex(pv.titleTime)},
            {"natives", natives::Count()},
            {"script", script::Describe()},
            {"home", core::Home().string()},
            {"native_calls", g_nativeCalls.load()}};
}

json LogTail(const json& a) {
    const size_t n = std::clamp<size_t>(a.value("lines", 100), 1, 2000);
    const std::string minLevel = a.value("min_level", "debug");
    struct Ctx {
        std::vector<json> rows;
        int min;
    } ctx{{}, minLevel == "error" ? 3 : minLevel == "warn" ? 2 : minLevel == "info" ? 1 : 0};
    const uint64_t last = core::L().logRead(
        a.value("since_seq", uint64_t(0)),
        [](void* u, uint64_t seq, double t, int level, const char* text) {
            auto* c = static_cast<Ctx*>(u);
            if (level >= c->min)
                c->rows.push_back({{"seq", seq}, {"t", t}, {"level", level}, {"text", text}});
        },
        &ctx);
    json lines = json::array();
    for (size_t i = ctx.rows.size() > n ? ctx.rows.size() - n : 0; i < ctx.rows.size(); ++i)
        lines.push_back(ctx.rows[i]);
    return {{"last_seq", last}, {"lines", lines}};
}

json Reload(const json&) {
    core::L().requestReload();
    return {{"requested", true}, {"note", "the loader reloads skyline.core.so in a moment; check status (core_reloads)"}};
}

// ------------------------------------------------------------------ memory
json ApuStreams(const json& a) {
    if (a.contains("mute"))
        apu::Mute(a["mute"].get<int64_t>());
    return json::parse(apu::Streams(a.value("seconds", 3.0)));
}

json ReadMemory(const json& a) {
    const uintptr_t at = Addr(a, "address");
    const size_t size = std::clamp<size_t>(a.value("size", 64), 1, 4096);
    const std::string format = a.value("format", "hex");
    std::vector<uint8_t> b(size);
    if (!mem::Read(at, b.data(), size))
        throw std::runtime_error("not readable: " + mem::Describe(at));
    json out{{"address", mem::Describe(at)}};
    if (format == "hex") {
        json rows = json::array();
        for (size_t o = 0; o < size; o += 16)
            rows.push_back(mem::Describe(at + o) + ": " + mem::HexBytes(b.data() + o, std::min<size_t>(16, size - o)));
        out["rows"] = rows;
    } else {
        json vals = json::array();
        const size_t step = format == "i32" || format == "f32" ? 4 : 8;
        for (size_t o = 0; o + step <= size; o += step) {
            if (format == "i32") {
                int32_t v;
                memcpy(&v, &b[o], 4), vals.push_back(v);
            } else if (format == "f32") {
                float v;
                memcpy(&v, &b[o], 4), vals.push_back(v);
            } else {
                uint64_t v;
                memcpy(&v, &b[o], 8);
                vals.push_back(format == "pointer" ? mem::Describe(uintptr_t(v)) : mem::Hex(v));
            }
        }
        out["values"] = vals;
    }
    return out;
}

json DumpMemory(const json& a) {
    const uintptr_t at = Addr(a, "address");
    const size_t size = std::min<size_t>(a.at("size").get<size_t>(), size_t(256) << 20);
    const std::string name = a.at("name").get<std::string>();
    for (char c : name)
        if (!(std::isalnum(uint8_t(c)) || c == '_' || c == '-'))
            throw std::runtime_error("bad name (a-z 0-9 _ -)");
    std::filesystem::create_directories(core::Home() / "logs");
    const std::filesystem::path path = core::Home() / "logs" / (name + ".bin");
    std::ofstream f(path, std::ios::binary);
    if (!f)
        throw std::runtime_error("cannot open " + path.string());
    std::vector<uint8_t> page(4096);
    size_t bad = 0;
    for (size_t o = 0; o < size; o += 4096) {
        const size_t n = std::min<size_t>(4096, size - o);
        if (!mem::Read(at + o, page.data(), n))
            std::fill(page.begin(), page.end(), 0), ++bad;
        f.write(reinterpret_cast<const char*>(page.data()), std::streamsize(n));
    }
    return {{"file", path.string()}, {"bytes", size}, {"unreadable_pages", bad}};
}

json Scan(const json& a) {
    std::vector<uintptr_t> hits;
    const size_t total = mem::FindAll(a.at("pattern").get<std::string>(), hits, std::clamp<size_t>(a.value("max_results", 20), 1, 1000));
    json list = json::array();
    for (uintptr_t h : hits)
        list.push_back(mem::Describe(h));
    return {{"matches", total}, {"unique", total == 1}, {"at", list}};
}

// Writable private memory outside the title (heaps, script data), in 1 MiB pieces. Our own piece buffer is left out
// (it holds copies of what was just read); at most 8 GiB looked at and max_results kept.
json ScanMemory(const json& a) {
    const std::vector<int> pat = mem::ParsePattern(a.at("pattern").get<std::string>());
    if (pat.empty())
        throw std::runtime_error("empty pattern");
    const size_t maxHits = std::clamp<size_t>(a.value("max_results", 100), 1, 1000);
    const size_t align = std::clamp<size_t>(a.value("alignment", 1), 1, 16);
    const bool gameHeap = a.value("game_heap", false);  // PengVIn: the game's memory is shared /dmabuf: mappings
    std::vector<uint8_t> buf((1u << 20) + pat.size());
    const uintptr_t own = reinterpret_cast<uintptr_t>(buf.data()), ownEnd = own + buf.size();
    std::vector<std::pair<uintptr_t, uintptr_t>> regions;
    {
        std::ifstream maps("/proc/self/maps");
        std::string line;
        while (std::getline(maps, line)) {
            unsigned long long lo, hi;
            char perms[5] = {};
            if (sscanf(line.c_str(), "%llx-%llx %4s", &lo, &hi, perms) != 3 || perms[0] != 'r' || perms[1] != 'w')
                continue;
            if (gameHeap) {
                if (perms[3] == 's' && line.find("/dmabuf:") != std::string::npos)
                    regions.push_back({uintptr_t(lo), uintptr_t(hi)});
                continue;
            }
            if (perms[3] != 'p')
                continue;
            if (line.find('/') != std::string::npos && line.find("[heap]") == std::string::npos && line.find("(deleted)") == std::string::npos)
                continue;  // file mappings (libraries' data)
            regions.push_back({uintptr_t(lo), uintptr_t(hi)});
        }
    }
    json list = json::array();
    size_t seen = 0, total = 0;
    for (auto [lo, hi] : regions) {
        for (uintptr_t at = lo; at < hi && seen < (size_t(8) << 30) && list.size() < maxHits; at += 1u << 20) {
            const size_t n = std::min<size_t>(hi - at, (1u << 20) + pat.size() - 1);
            if (at < ownEnd && at + n > own)
                continue;
            if (!mem::Read(at, buf.data(), n))
                continue;
            seen += n;
            for (size_t i = 0; i + pat.size() <= n && i < (1u << 20); i += align) {
                size_t k = 0;
                while (k < pat.size() && (pat[k] < 0 || buf[i + k] == uint8_t(pat[k])))
                    ++k;
                if (k == pat.size()) {
                    ++total;
                    if (list.size() < maxHits)
                        list.push_back(mem::Hex(at + i));
                }
            }
        }
    }
    return {{"matches", total}, {"at", list}, {"bytes_scanned", seen}, {"regions", regions.size()}};
}

json Disassemble(const json& a) {
    uintptr_t at = Addr(a, "address");
    const int count = std::clamp(a.value("count", 30), 1, 400);
    ZydisDecoder dec;
    ZydisFormatter fmt;
    ZydisDecoderInit(&dec, ZYDIS_MACHINE_MODE_LONG_64, ZYDIS_STACK_WIDTH_64);
    ZydisFormatterInit(&fmt, ZYDIS_FORMATTER_STYLE_INTEL);
    json out = json::array();
    for (int i = 0; i < count; ++i) {
        uint8_t b[16];
        size_t n = 16;
        while (n && !mem::Read(at, b, n))
            --n;
        if (!n)
            break;
        ZydisDecodedInstruction ins;
        ZydisDecodedOperand ops[ZYDIS_MAX_OPERAND_COUNT];
        if (!ZYAN_SUCCESS(ZydisDecoderDecodeFull(&dec, b, n, &ins, ops))) {
            out.push_back({{"at", mem::Describe(at)}, {"bytes", mem::HexBytes(b, 1)}, {"text", "(bad)"}});
            ++at;
            continue;
        }
        char text[256];
        if (!ZYAN_SUCCESS(ZydisFormatterFormatInstruction(&fmt, &ins, ops, ins.operand_count_visible, text, sizeof text, at, nullptr)))
            strcpy(text, "?");
        json row{{"at", mem::Describe(at)}, {"bytes", mem::HexBytes(b, ins.length)}, {"text", text}};
        for (int k = 0; k < ins.operand_count; ++k) {
            const ZydisDecodedOperand& o = ops[k];
            uint64_t target = 0;
            if (((o.type == ZYDIS_OPERAND_TYPE_IMMEDIATE && o.imm.is_relative) ||
                 (o.type == ZYDIS_OPERAND_TYPE_MEMORY && o.mem.base == ZYDIS_REGISTER_RIP)) &&
                ZYAN_SUCCESS(ZydisCalcAbsoluteAddress(&ins, &o, at, &target))) {
                row["target"] = mem::Describe(uintptr_t(target));
                break;
            }
        }
        out.push_back(std::move(row));
        at += ins.length;
    }
    return {{"instructions", out}};
}

// ------------------------------------------------------------------ natives

json NativesFind(const json& a) {
    size_t total = 0;
    json list = json::array();
    for (const natives::Native& n : natives::Search(a.at("query").get<std::string>(), std::clamp<size_t>(a.value("limit", 50), 1, 1000), total)) {
        json e{{"name", n.name}, {"hash", mem::Hex(n.hash)}};
        if (n.rva)
            e["handler"] = mem::Describe(core::TitleBase() + n.rva);
        if (n.args >= 0)
            e["arg_slots"] = n.args, e["return_slots"] = n.returns;
        if (!n.sig.empty())
            e["sig"] = n.sig;
        list.push_back(std::move(e));
    }
    return {{"natives", list}, {"total", total}};
}

using OutBuf = std::vector<uint8_t>;
uint32_t F32(double v) { return std::bit_cast<uint32_t>(float(v)); }

// One argument -> slots. Numbers: integers as i64, others as f32. Strings: "i:-1" "u:0x10" "f:1.5" "b:1" "h:<lo>:<hi>"
// "v3:x,y,z" "s:text" "out:<bytes>" (a zeroed buffer, returned) "mem:<hex bytes>" (a filled buffer, returned).
void PushArg(const json& v, std::vector<uint64_t>& slots, std::vector<std::shared_ptr<std::string>>& keep,
             std::vector<std::shared_ptr<OutBuf>>& outs) {
    if (v.is_boolean())
        return slots.push_back(v.get<bool>() ? 1 : 0);
    if (v.is_number_integer())
        return slots.push_back(uint64_t(v.get<int64_t>()));
    if (v.is_number())
        return slots.push_back(F32(v.get<double>()));
    if (!v.is_string())
        throw std::runtime_error("argument " + v.dump() + ": a number, bool or typed string");
    const std::string s = v.get<std::string>();
    const size_t c = s.find(':');
    if (c == std::string::npos)
        throw std::runtime_error("argument '" + s + "' has no type (i: u: f: b: h: v3: s: out: mem:)");
    const std::string t = s.substr(0, c);
    std::string x = s.substr(c + 1);
    if (t == "i")
        slots.push_back(uint64_t(std::stoll(x, nullptr, 0)));
    else if (t == "u")
        slots.push_back(std::stoull(x, nullptr, 0));
    else if (t == "f")
        slots.push_back(F32(std::stod(x)));
    else if (t == "b")
        slots.push_back(x == "1" || x == "true" ? 1 : 0);
    else if (t == "h") {
        const size_t c2 = x.find(':');
        if (c2 == std::string::npos)
            throw std::runtime_error("handle '" + s + "': h:<lo>:<hi>");
        slots.push_back(std::stoull(x.substr(0, c2), nullptr, 16));
        slots.push_back(std::stoull(x.substr(c2 + 1), nullptr, 16));
    } else if (t == "v3") {
        float f[3];
        std::stringstream ss(x);
        std::string part;
        for (float& fi : f) {
            if (!std::getline(ss, part, ','))
                throw std::runtime_error("vector '" + s + "': v3:x,y,z");
            fi = std::stof(part);
        }
        slots.push_back(uint64_t(std::bit_cast<uint32_t>(f[0])) | (uint64_t(std::bit_cast<uint32_t>(f[1])) << 32));
        slots.push_back(std::bit_cast<uint32_t>(f[2]));
    } else if (t == "s") {
        keep.push_back(std::make_shared<std::string>(x));
        slots.push_back(reinterpret_cast<uint64_t>(keep.back()->c_str()));
    } else if (t == "mem" || t == "out") {
        std::shared_ptr<OutBuf> buf;
        if (t == "out") {
            const size_t n = std::stoul(x, nullptr, 0);
            if (n == 0 || n > 256)
                throw std::runtime_error("out buffer '" + s + "': 1..256 bytes");
            buf = std::make_shared<OutBuf>((n + 15) & ~size_t(15), 0);
        } else {
            std::string hex;
            for (char ch : x)
                if (std::isxdigit(uint8_t(ch)))
                    hex += ch;
            if (hex.empty() || hex.size() % 2 || hex.size() > 512)
                throw std::runtime_error("mem buffer '" + s + "': 1..256 bytes of hex");
            buf = std::make_shared<OutBuf>(std::max<size_t>(16, (hex.size() / 2 + 15) & ~size_t(15)), 0);
            for (size_t i = 0; i < hex.size(); i += 2)
                (*buf)[i / 2] = uint8_t(std::stoul(hex.substr(i, 2), nullptr, 16));
        }
        outs.push_back(buf);
        slots.push_back(reinterpret_cast<uint64_t>(buf->data()));
    } else {
        throw std::runtime_error("unknown argument type '" + t + "'");
    }
}

json NativeCall(const json& a) {
    NeedNativeCalls();
    const natives::Native* found = natives::Find(a.at("native").get<std::string>());
    if (!found)
        throw std::runtime_error("unknown native " + a.at("native").get<std::string>() + " (natives_find)");
    const natives::Native n = *found;
    auto args = std::make_shared<std::vector<uint64_t>>();
    auto keep = std::make_shared<std::vector<std::shared_ptr<std::string>>>();
    auto outs = std::make_shared<std::vector<std::shared_ptr<OutBuf>>>();
    for (const json& v : a.value("args", json::array()))
        PushArg(v, *args, *keep, *outs);
    if (n.args >= 0 && int(args->size()) != n.args && !a.value("force", false))
        throw std::runtime_error(n.name + " takes " + std::to_string(n.args) + " argument slots, got " + std::to_string(args->size()) +
                                 " (handles and vectors take 2; force=true overrides)");
    if (args->size() > 32)
        throw std::runtime_error("more than 32 argument slots");
    const int nret = std::clamp(a.value("return_slots", n.returns >= 0 ? n.returns : 2), 0, 8);
    struct Out {
        uint64_t r[16] = {};
        bool ok = false;
        double ms = 0;
    };
    LOG_I("MCP native_call %s %s", n.name.c_str(), a.value("args", json::array()).dump().c_str());
    auto out = OnScript<Out>(
        [n, args, keep, outs](Out& o) {
            const auto t0 = std::chrono::steady_clock::now();
            o.ok = natives::Invoke(n, args->data(), int(args->size()), o.r);
            o.ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        },
        a.value("timeout_ms", 3000));
    if (!out->ok)
        throw std::runtime_error("the call was refused");
    json slots = json::array();
    for (int i = 0; i < nret; ++i)
        slots.push_back(mem::Hex(out->r[i]));
    json j{{"native", n.name}, {"result_slots", slots}, {"ms", out->ms}};
    if (!n.sig.empty())
        j["sig"] = n.sig;
    json views;
    if (nret >= 1)
        views["i32"] = int32_t(uint32_t(out->r[0])), views["f32"] = std::bit_cast<float>(uint32_t(out->r[0])), views["bool"] = uint32_t(out->r[0]) != 0;
    if (nret >= 2) {
        views["handle"] = "h:" + mem::Hex(out->r[0]) + ":" + mem::Hex(out->r[1]);
        views["v3"] = {std::bit_cast<float>(uint32_t(out->r[0])), std::bit_cast<float>(uint32_t(out->r[0] >> 32)), std::bit_cast<float>(uint32_t(out->r[1]))};
    }
    j["as"] = views;
    if (!outs->empty()) {
        json bufs = json::array();
        for (const auto& b : *outs) {
            json q = json::array(), f = json::array();
            for (size_t i = 0; i + 8 <= b->size(); i += 8) {
                uint64_t v;
                memcpy(&v, b->data() + i, 8), q.push_back(mem::Hex(v));
            }
            for (size_t i = 0; i + 4 <= b->size(); i += 4) {
                float v;
                memcpy(&v, b->data() + i, 4), f.push_back(v);
            }
            bufs.push_back({{"qwords", q}, {"f32", f}});
        }
        j["out"] = bufs;
    }
    return j;
}

// ------------------------------------------------------------------ the world around the player
using features::Handle;

json PedsNearby(const json&) {
    NeedNativeCalls();
    if (!features::g_pedEntityFn)
        throw std::runtime_error("the entity lookup is unavailable");
    auto st = OnScript<json>([](json& list) {
        list = json::array();
        const Handle me = features::PlayerPed();
        std::vector<Handle> hs;
        features::NearbyOf(me, hs, 96);
        float mx = 0, my = 0, mz = 0;
        features::EntityPos(me, mx, my, mz);
        for (Handle h : hs) {
            alignas(16) uint64_t raw[2] = {h.lo, h.hi};
            float x = 0, y = 0, z = 0;
            uint64_t ent = 0, box = 0, arr = 0;
            uint32_t n = 0;
            if (!features::Exists(h) || !(ent = features::g_pedEntityFn(raw)) || !features::EntityPos(h, x, y, z))
                continue;
            json parts = json::object();  // render container: entity +0x28, count +0x1C, array +0x20, part type +0x10
            if (mem::Rd(ent + 0x28, box) && mem::Rd(box + 0x1C, n) && mem::Rd(box + 0x20, arr) && n < 64)
                for (uint32_t i = 0; i < n; ++i) {
                    uint64_t p = 0;
                    uint32_t type = 0;
                    if (mem::Rd(arr + i * 8ull, p) && mem::Rd(p + 0x10, type))
                        parts[std::to_string(type)] = mem::Hex(p);
                }
            list.push_back({{"entity", mem::Hex(ent)}, {"distance", std::hypot(x - mx, y - my, z - mz)}, {"parts", parts}});
        }
    });
    return {{"peds", *st}};
}

json VehiclesNearby(const json&) {
    NeedNativeCalls();
    auto st = OnScript<json>([](json& list) {
        list = json::array();
        const Handle ped = features::PlayerPed();
        float px = 0, py = 0, pz = 0;
        features::EntityPos(ped, px, py, pz);
        for (Handle h : features::NearbyVehicles(ped)) {
            float x = 0, y = 0, z = 0;
            features::EntityPos(h, x, y, z);
            list.push_back({{"handle", "h:" + mem::Hex(h.lo) + ":" + mem::Hex(h.hi)},
                            {"model", mem::Hex(features::EntityModel(h))},
                            {"distance", std::hypot(x - px, y - py, z - pz)}});
        }
    });
    return {{"vehicles", *st}};
}

}  // namespace

const std::vector<Tool>& All() {
    static const std::vector<Tool> tools = {
        {"status", "Skyline's state: version, core file and reloads, title base/size, natives, the pinned game script.", Obj({}), true, Status},
        {"log_tail", "Skyline's log (kept by the loader, survives core reloads).",
         Obj({{"lines", Int("last N lines", 100)},
              {"min_level", {{"type", "string"}, {"enum", {"debug", "info", "warn", "error"}}, {"default", "debug"}}},
              {"since_seq", Int("only lines after this sequence number", 0)}}),
         true, LogTail},
        {"reload_core", "Load skyline.core.so again (deploy a new one first). Changes Skyline, not the game.", Obj({}), false, Reload},
        {"apu_streams", "The game's decoded audio streams of the last seconds (id, channels, frames a second, level). "
         "mute: a stream id whose samples are zeroed (-1 none).",
         Obj({{"seconds", Int("active within", 3)}, {"mute", Int("stream id, -1 = none", -1)}}), true, ApuStreams},
        {"read_memory", "Read up to 4096 bytes (unreadable memory is an error, never a crash). Formats: hex, u64, pointer, i32, f32.",
         Obj({{"address", Str("title+0xRVA or 0x...")}, {"size", Int("bytes (max 4096)", 64)},
              {"format", {{"type", "string"}, {"enum", {"hex", "u64", "pointer", "i32", "f32"}}, {"default", "hex"}}}},
             {"address"}),
         true, ReadMemory},
        {"dump_memory", "Copy up to 256 MiB to <home>/logs/<name>.bin (unreadable pages as zeros, counted).",
         Obj({{"address", Str("start")}, {"size", Int("bytes", 4096)}, {"name", Str("file name (a-z0-9_-)")}}, {"address", "size", "name"}),
         true, DumpMemory},
        {"disassemble", "Disassemble live code (Intel syntax), with branch and RIP-relative targets.",
         Obj({{"address", Str("start")}, {"count", Int("instructions (max 400)", 30)}}, {"address"}), true, Disassemble},
        {"scan", "Byte pattern in the title's code, e.g. '48 8B 05 ?? ?? ?? ?? E8': matches and whether it is unique.",
         Obj({{"pattern", Str("hex bytes, ?? = any")}, {"max_results", Int("max listed", 20)}}, {"pattern"}), true, Scan},
        {"scan_memory", "Byte pattern in writable private memory outside the title (heaps, script data).",
         Obj({{"pattern", Str("hex bytes, ?? = any")}, {"max_results", Int("max listed", 100)}, {"alignment", Int("1-16", 1)},
              {"game_heap", Bool("PengVIn: scan the game's own memory (/dmabuf: mappings) instead", false)}}, {"pattern"}),
         true, ScanMemory},
        {"natives_find", "Natives by name part: hash, handler, argument / result slot counts (handles and vectors take 2), signature.",
         Obj({{"query", Str("part of the name")}, {"limit", Int("max results", 50)}}, {"query"}), true, NativesFind},
        {"native_call",
         "Call a native on the script thread (runs game code: NativeCalls=1). Args: numbers (integers i64, decimals f32), "
         "true/false, or 'i:-1' 'u:0x10' 'f:1.5' 'b:1' 'h:<lo>:<hi>' 'v3:x,y,z' 's:text' 'out:16' 'mem:<hex>'. The slot count "
         "must match the list unless force=true.",
         Obj({{"native", Str("NS::NAME, NAME or 0x hash")},
              {"args", {{"type", "array"}, {"description", "arguments (see above)"}, {"items", json::object()}}},
              {"return_slots", Int("result slots shown (default: from the list)", 2)},
              {"force", Bool("allow another slot count", false)},
              {"timeout_ms", Int("wait for a script tick at most this long", 3000)}},
             {"native"}),
         false, NativeCall},
        {"peds_nearby", "Nearby people: entity, distance, render parts (NativeCalls=1; reads only).", Obj({}), false, PedsNearby},
        {"vehicles_nearby", "Nearby vehicles: handle, model, distance (NativeCalls=1; reads only).", Obj({}), false, VehiclesNearby},
        {"overlay_status", "The menu overlay: frames, menu state, input counts.", Obj({}), true, [](const json&) { return overlay::Status(); }},
        {"menu_input",
         "Press menu keys as the player would; one a frame, in order. Keys: toggle, up, down, left, right, select, back, "
         "tab_left, tab_right, type:<digits>.",
         Obj({{"keys", {{"type", "array"}, {"items", {{"type", "string"}}}}}}, {"keys"}), false,
         [](const json& a) { return overlay::Inject(a.at("keys").get<std::vector<std::string>>()); }},
        {"money_rec", "Money recorder: log the next `calls` inventory transfers / transactions / payments / money HUD updates "
                      "with their callers (0 = stop); returns the balances now.",
         Obj({{"calls", Int("0 stops", 300)}}), false,
         [](const json& a) {
             NeedNativeCalls();
             const int n = a.value("calls", 300);
             auto r = OnScript<std::string>([n](std::string& out) { out = features::MoneyRecArm(n); });
             return json{{"text", *r}};
         }},
        {"bank_add", "Start the bank's \"add\" job (the game's own deposit, in wallet-sized parts).",
         Obj({{"amount", Int("dollars", 20000)}}), false,
         [](const json& a) {
             NeedNativeCalls();
             const int64_t v = a.value("amount", 20000);
             auto r = OnScript<std::string>([v](std::string& out) { out = features::BankAddDev(v); });
             return json{{"text", *r}};
         }},
        {"money_inv", "The player's inventory object and its slots (read only).", Obj({}), false,
         [](const json&) {
             NeedNativeCalls();
             auto r = OnScript<std::string>([](std::string& out) { out = features::MoneyInvDump(); });
             return json{{"text", *r}};
         }},
        {"index_trace", "Who looks a 64-bit key up in the game's file index: start (key hex, empty = our picture key), then stop.",
         Obj({{"start", Bool("true: start, false: stop and list", true)}, {"key", Str("hex, optional")}}, {"start"}), false,
         [](const json& a) {
             const uint64_t key = std::strtoull(a.value("key", std::string("0")).c_str(), nullptr, 16);
             const bool start = a.value("start", false);
             return json{{"text", station::IndexTrace(key, start)}};
         }},
        {"text_trace", "Text lookups by key and caller (needs the station name hook): start, then stop to list them with their text.",
         Obj({{"start", Bool("true: start, false: stop and list", true)}}, {"start"}), false,
         [](const json& a) {
             if (a.value("start", false))
                 return json{{"text", station::TextTrace(true)}};
             NeedNativeCalls();
             auto r = OnScript<std::string>([](std::string& out) { out = station::TextTrace(false); }, 10000);
             return json{{"text", *r}};
         }},
        {"chams", "Chams copies: mode 3/4 (where the mask is copied), keep 0-95 (steadying %), cam 0-2 (weak spots' camera); "
                  "-1 keeps. Returns counts since the last call.",
         Obj({{"mode", Int("-1 keep, 0-4", -1)}, {"avg", Int("1-4 masks averaged, 0 keep", 0)},
              {"keep", Int("-1 keep, 0-95", -1)}, {"cam", Int("-1 keep, 0-2", -1)}}),
         false,
         [](const json& a) {
             return json{{"text", vk::Tool(a.value("mode", -1), a.value("avg", 0), a.value("keep", -1), a.value("cam", -1))}};
         }},
    };
    return tools;
}

}  // namespace tools
