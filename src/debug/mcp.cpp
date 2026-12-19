// In-game MCP server. Transport from Pilgrim/Ember : one connection at a time,
// HTTP/1.1 POST /mcp, JSON-RPC 2.0, JSON responses. Tools return structured JSON (as text and structuredContent).
#include "debug/mcp.h"

#include "core/core.h"
#include "game/natives.h"
#if SKYLINE_DEBUG
#include "features/chams.h"
#endif
#include "debug/nearby.h"
#include "features/esp.h"
#include "render/overlay.h"
#include "game/probe.h"
#include "game/script.h"
#if SKYLINE_DEBUG
#include "debug/watch.h"
#endif
#if SKYLINE_DEBUG
#include "render/gpu.h"
#endif
#include "version.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <vector>

using json = nlohmann::json;

#ifdef __linux__
namespace pvk {
std::string Tool(int mode, int frames, int keep, int cam);  // pengvin/vk.cpp
}
#endif

namespace mcp {

static std::atomic<bool> g_stop{false};
static std::thread g_thread;
static std::mutex g_sockMutex;
static SOCKET g_listen = INVALID_SOCKET;
static SOCKET g_client = INVALID_SOCKET;

#ifdef __linux__
static const int kSendFlags = MSG_NOSIGNAL;  // a closed client must not kill the game with SIGPIPE
static void RecvTimeout(SOCKET s, unsigned ms) {
    timeval t{long(ms / 1000), long(ms % 1000) * 1000};
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &t, sizeof t);
}
#else
static const int kSendFlags = 0;
static void RecvTimeout(SOCKET s, DWORD ms) { setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&ms), sizeof ms); }
#endif

#ifdef __linux__
// PengVIn gives the game a network of its own (loopback only), but the files are
// shared: the server is a Unix socket in the home folder, and tools/mcp-bridge.py makes it 127.0.0.1:<port> outside.
static std::string SockPath() { return core::HomeA() + "mcp.sock"; }
static std::string Url() { return "unix:" + SockPath() + " (tools/mcp-bridge.py -> http://127.0.0.1:" + std::to_string(core::g.mcpPort) + "/mcp)"; }
#else
static std::string Url() { return "http://127.0.0.1:" + std::to_string(core::g.mcpPort) + "/mcp"; }
#endif

// ----------------------------------------------------------------- tools
struct Tool {
    const char* name;
    const char* description;
    json schema;
    bool readOnly;
    json (*fn)(const json& args);
};

static uintptr_t Addr(const json& a, const char* key) {
    if (!a.contains(key))
        throw std::runtime_error(std::string("missing '") + key + "'");
    const json& v = a[key];
    if (v.is_number())
        return uintptr_t(v.get<uint64_t>());
    return probe::ParseAddress(v.get<std::string>());
}

static json Str(const char* d) { return {{"type", "string"}, {"description", d}}; }
static json Int(const char* d, int def) { return {{"type", "integer"}, {"description", d}, {"default", def}}; }
static json Bool(const char* d, bool def) { return {{"type", "boolean"}, {"description", d}, {"default", def}}; }
static json Obj(json props, std::vector<std::string> required = {}) {
    json s{{"type", "object"}, {"properties", props}, {"additionalProperties", false}};
    if (!required.empty())
        s["required"] = required;
    return s;
}

static json ToolLog(const json& a) {
    size_t n = std::clamp<size_t>(a.value("lines", 100), 1, 2000);
    std::string minLevel = a.value("min_level", "debug");
    int min = minLevel == "error" ? 3 : minLevel == "warn" ? 2 : minLevel == "info" ? 1 : 0;
    struct Ctx {
        std::vector<json> rows;
        int min;
    } ctx{{}, min};
    uint64_t last = core::Host()->LogRead(
        a.value("since_seq", uint64_t(0)),
        [](void* u, uint64_t seq, double t, int level, const char* text) {
            auto* c = static_cast<Ctx*>(u);
            if (level >= c->min)
                c->rows.push_back({{"seq", seq}, {"t", t}, {"level", level}, {"text", text}});
        },
        &ctx);
    json lines = json::array();
    size_t start = ctx.rows.size() > n ? ctx.rows.size() - n : 0;
    for (size_t i = start; i < ctx.rows.size(); i++)
        lines.push_back(ctx.rows[i]);
    return {{"last_seq", last}, {"lines", lines}};
}

static json ToolReload(const json&) {
    core::Host()->RequestReload("MCP reload_core");
    return {{"requested", true},
            {"note", "The core reloads on the loader's thread in a moment; this server restarts on the same port. "
                     "Call status afterwards and check core_file/core_reloads to verify it happened."}};
}

#if SKYLINE_DEBUG
static json WatchWritesTool(const json& a) {
    if (!core::g.mcpNativeCalls)
        throw std::runtime_error("native calls are off: set NativeCalls=1 in [MCP] of settings\\skyline.ini");
    uint64_t addr[4] = {};
    int n = 0;
    for (const json& v : a.at("addresses")) {
        if (n == 4)
            throw std::runtime_error("at most 4 addresses");
        uint64_t at = probe::ParseAddress(v.get<std::string>()), now = 0;
        if (at % 8 || !probe::Read(uintptr_t(at), &now, sizeof now))
            throw std::runtime_error("not aligned to 8 bytes or not readable: " + probe::Hex(at));
        addr[n++] = at;
    }
    if (!n)
        throw std::runtime_error("no address given");
    probe::Module t;
    if (!probe::Title(t))
        throw std::runtime_error("the title is not loaded");
    watch::Result r = watch::Writes(addr, n, std::clamp(a.value("ms", 5000), 50, 25000), a.value("max_hits", 8));
    auto name = [&](uint64_t v) {
        return v - t.base < t.size ? "title+" + probe::Hex(v - t.base) : probe::Hex(v);
    };
    json hits = json::array();
    for (const watch::Hit& h : r.hits) {
        json regs = json::array(), stack = json::array();
        for (uint64_t v : h.regs)
            regs.push_back(name(v));
        for (int i = 0; i < 256; ++i)
            if (h.stack[i] - t.base < t.size)
                stack.push_back({i * 8, name(h.stack[i])});
        hits.push_back({{"after", name(h.rip)}, {"thread", h.thread}, {"which", h.slot}, {"from", probe::Hex(h.before)},
                        {"to", probe::Hex(h.after)}, {"regs_rax_rcx_rdx_rbx_rsp_rbp_rsi_rdi_r8", regs}, {"stack", stack}});
    }
    core::Log(r.clean ? 1 : 2, "watch: %d address(es), %d of %d threads, %u write(s), %s", n, r.armed,
              r.threads, r.total, r.clean ? "all threads clear again" : "NOT all threads could be cleared");
    return {{"threads", r.threads}, {"armed", r.armed}, {"cleared", r.cleared}, {"clean", r.clean}, {"total", r.total}, {"hits", hits}};
}
#endif

static const std::vector<Tool>& Tools() {
    static const std::vector<Tool> tools = {
        {"status",
         "Skyline, process and title-image status: versions, core file and reload count, title base/size/"
         "preferred base, the mapped (pristine) file and its build key.",
         Obj({}), true, [](const json&) { return probe::Status(); }},
        {"modules", "Loaded modules (name, base, size, path). The game image is flagged title=true.",
         Obj({{"filter", Str("substring of the module name, or 'title'")}}), true,
         [](const json& a) { return probe::ModulesJson(a.value("filter", "")); }},
        {"sections", "PE sections of a module (default the title): name, rva, start, size, r/w/x.",
         Obj({{"module", Str("module file name or 'title' (default)")}}), true,
         [](const json& a) { return probe::Sections(a.value("module", "title")); }},
        {"memory_map",
         "Virtual memory regions from VirtualQuery (no memory is touched): start/end, commit/reserve, image/mapped/"
         "private, protection, owning module.",
         Obj({{"module", Str("only regions of this module ('title' or a file name); empty = whole process")},
              {"executable_only", Bool("only committed executable regions", false)},
              {"limit", Int("max regions returned", 300)}}),
         true,
         [](const json& a) {
             return probe::MemoryMap(a.value("module", ""), a.value("executable_only", false),
                                     std::clamp<size_t>(a.value("limit", 300), 1, 5000));
         }},
        {"exports", "Exported symbols of a module.",
         Obj({{"module", Str("module file name or 'title'")}, {"filter", Str("substring filter")},
              {"limit", Int("max results", 200)}},
             {"module"}),
         true,
         [](const json& a) {
             return probe::Exports(a.at("module").get<std::string>(), a.value("filter", ""),
                                   std::clamp<size_t>(a.value("limit", 200), 1, 20000));
         }},
        {"function_info",
         "Function boundaries and unwind summary from .pdata for an address (exact for the title: 299k entries). "
         "Follows chained unwind info to the primary function.",
         Obj({{"address", Str("title+0xRVA, module.dll+0x.., or absolute 0x...")}}, {"address"}), true,
         [](const json& a) { return probe::FunctionInfo(Addr(a, "address")); }},
        {"read_memory",
         "Read up to 4096 bytes (fault-safe: unreadable memory is an error, never a crash). Formats: hex, u64, "
         "pointer (u64 + what it points into), i32, f32.",
         Obj({{"address", Str("title+0xRVA, module.dll+0x.., or 0x...")}, {"size", Int("bytes (max 4096)", 64)},
              {"format", {{"type", "string"}, {"enum", {"hex", "u64", "pointer", "i32", "f32"}}, {"default", "hex"}}}},
             {"address"}),
         true,
         [](const json& a) {
             return probe::ReadMemory(Addr(a, "address"), a.value("size", 64), a.value("format", "hex"));
         }},
        {"dump_memory",
         "Copy a memory range (max 256 MiB) to <home>logs\\<name>.bin for offline diffing. Unreadable 4 KiB pages are "
         "written as zeros and counted.",
         Obj({{"address", Str("start address")}, {"size", Int("bytes", 4096)}, {"name", Str("file name (a-z0-9_-)")}},
             {"address", "size", "name"}),
         true,
         [](const json& a) -> json {
             uintptr_t at = Addr(a, "address");
             size_t size = std::min<size_t>(a.at("size").get<size_t>(), size_t(256) << 20);
             std::string name = a.at("name").get<std::string>();
             for (char c : name)
                 if (!(std::isalnum(uint8_t(c)) || c == '_' || c == '-'))
                     throw std::runtime_error("bad name");
             std::wstring path = std::wstring(core::Host()->home) + L"logs\\" + std::wstring(name.begin(), name.end()) + L".bin";
             FILE* f = _wfopen(path.c_str(), L"wb");
             if (!f)
                 throw std::runtime_error("cannot open the output file");
             std::vector<uint8_t> page(4096);
             size_t bad = 0;
             for (size_t o = 0; o < size; o += 4096) {
                 size_t n = std::min<size_t>(4096, size - o);
                 if (!probe::Read(at + o, page.data(), n)) {
                     std::fill(page.begin(), page.end(), 0);
                     bad++;
                 }
                 fwrite(page.data(), 1, n, f);
             }
             fclose(f);
             return json{{"bytes", size}, {"unreadable_pages", bad}};
         }},
        {"disassemble",
         "Disassemble live code (Intel syntax) with branch/RIP-relative targets named. For title code, "
         "compare_pristine marks instructions whose bytes differ from the shipped image (patches).",
         Obj({{"address", Str("start address")}, {"count", Int("instructions (max 400)", 30)},
              {"compare_pristine", Bool("mark bytes that differ from the pristine title image", true)}},
             {"address"}),
         true,
         [](const json& a) {
             return probe::Disassemble(Addr(a, "address"), a.value("count", 30), a.value("compare_pristine", true));
         }},
        {"scan",
         "Byte-pattern (AOB) scan of a module's sections, e.g. '48 8B 05 ?? ?? ?? ?? E8'. Reports whether the "
         "match is unique and the containing function.",
         Obj({{"pattern", Str("hex bytes with ?? wildcards")}, {"module", Str("'title' (default) or a file name")},
              {"executable_only", Bool("only executable sections", true)}, {"max_results", Int("max matches", 20)}},
             {"pattern"}),
         true,
         [](const json& a) {
             return probe::Scan(a.value("module", "title"), a.at("pattern").get<std::string>(),
                                a.value("executable_only", true), a.value("max_results", 20));
         }},
        {"scan_memory",
         "Byte-pattern scan of committed readable memory outside images (heaps, script data), read safely. "
         "E.g. a little-endian dword: 'F2 79 43 2C'.",
         Obj({{"pattern", Str("hex bytes with ?? wildcards")}, {"max_results", Int("max matches", 100)},
              {"include_images", Bool("also scan mapped images", false)},
              {"alignment", Int("only offsets that are a multiple of this (1-16)", 1)}},
             {"pattern"}),
         true,
         [](const json& a) {
             return probe::ScanMemory(a.at("pattern").get<std::string>(), a.value("max_results", 100),
                                      a.value("include_images", false), a.value("alignment", 1));
         }},
        {"find_string",
         "Find a string in the title's data sections (ASCII or UTF-16LE). Combine with xrefs_to to find the code "
         "that uses it.",
         Obj({{"text", Str("text to find")}, {"utf16", Bool("search UTF-16LE instead of ASCII", false)},
              {"max_results", Int("max matches", 20)}},
             {"text"}),
         true,
         [](const json& a) {
             return probe::FindString(a.at("text").get<std::string>(), a.value("utf16", false),
                                      a.value("max_results", 20));
         }},
        {"xrefs_to",
         "Code in the title that references an address: relative calls/jumps and RIP-relative loads/stores/lea, "
         "found by decoding every .pdata function (~1 s, background-priority threads). size>1 matches a range "
         "(e.g. a struct or table).",
         Obj({{"address", Str("target address")}, {"size", Int("target range size in bytes", 1)},
              {"max_results", Int("max results", 200)}},
             {"address"}),
         true,
         [](const json& a) {
             return probe::XrefsTo(Addr(a, "address"), uint32_t(a.value("size", 1)), a.value("max_results", 200));
         }},
        {"patch_diff",
         "Every byte range of the title's executable code that differs from the pristine image on disk (the host's own "
         "patches, other mods, Skyline hooks), with what each jump redirects to.",
         Obj({{"max_ranges", Int("max ranges returned", 300)}}), true,
         [](const json& a) { return probe::PatchDiff(a.value("max_ranges", 300)); }},
        {"threads",
         "Threads of the game process with their exact RIP and a stack scan for return addresses (heuristic call "
         "chain): where each thread is running or blocked. Each thread is suspended for one GetThreadContext only.",
         Obj({{"max_frames", Int("max stack frames per thread", 24)},
              {"stack_bytes", Int("bytes of stack scanned per thread", 65536)}}),
         true,
         [](const json& a) {
             return probe::Threads(std::clamp<size_t>(a.value("max_frames", 24), 1, 200),
                                   std::clamp<size_t>(a.value("stack_bytes", 65536), 256, 1 << 20));
         }},
        {"natives_find",
         "Search the script natives of this build by name (e.g. 'PLAYER_PED', 'ENTITY::SET_ENTITY_COORDS'): hash, "
         "handler address, argument/return slot counts (handles and vectors take 2 slots) and the signature when known.",
         Obj({{"query", Str("substring of the name")}, {"limit", Int("max results", 50)}}, {"query"}), true,
         [](const json& a) {
             return natives::Search(a.at("query").get<std::string>(), std::clamp<size_t>(a.value("limit", 50), 1, 1000));
         }},
        {"script_status",
         "Whether Skyline runs on the game's script thread: the interpreter hook, how many ticks it saw (running ones "
         "are where natives can be called), the script thread id; natives database state.",
         Obj({}), true,
         [](const json&) {
             json j = script::Status();
             std::string why;
             j["natives"] = natives::Available(&why) ? json("loaded") : json(why);
             return j;
         }},
        {"native_call",
         "Call a script native on the game's script thread (runs game code: needs [MCP] NativeCalls=1). Args are "
         "slots: numbers (integers -> i64, decimals -> f32), true/false, or typed strings 'i:-1' 'u:0x10' 'f:1.5' "
         "'b:1' 'h:<lo>:<hi>' (16-byte handle, 2 slots) 'v3:x,y,z' (2 slots) 's:text' 'out:16' (zeroed out-parameter buffer, returned as qwords and f32) 'mem:<hex bytes>' (a buffer filled with those bytes, e.g. a struct; returned the same way). The slot count must match the "
         "database unless force=true. Returns the raw result slots plus i32/f32/bool/handle/v3 views.",
         Obj({{"native", Str("name (PLAYER::PLAYER_PED_ID or PLAYER_PED_ID) or 0x hash")},
              {"args", {{"type", "array"}, {"description", "argument values (see above)"}, {"items", json::object()}}},
              {"return_slots", Int("result slots to show (default: from the database)", 2)},
              {"force", Bool("allow a slot count different from the database", false)},
              {"timeout_ms", Int("wait for a script tick at most this long", 3000)}},
             {"native"}),
         false, natives::CallTool},
        {"peds_nearby",
         "Nearby people: entity address, distance and the parts of their render container (type -> address). Runs "
         "natives on the script thread (needs [MCP] NativeCalls=1); changes nothing.",
         Obj({}), false, [](const json&) { return features::NearbyPedsTool(); }},
#ifdef __linux__
        {"pv_chams",
         "PengVIn chams: mode 0 copies every write into a mask image, 1 bodies passes only, 2 bodies + passes with depth, "
         "3 only full-screen passes without depth; -1 only reads. avg 1-4 = masks averaged; keep 0-95 = resolve history %; cam 0-2 = weak spots' camera (older, named, newer). Returns counts since the last call.",
         Obj({{"mode", Int("-1 read, 0-3 set", -1)}, {"avg", Int("1-4 masks averaged, 0 keep", 0)},
              {"keep", Int("0-95 resolve history %, -1 keep", -1)}, {"cam", Int("0-2 spot camera, -1 keep", -1)}}), false,
         [](const json& a) {
             return json{{"text", ::pvk::Tool(a.value("mode", -1), a.value("avg", 0), a.value("keep", -1), a.value("cam", -1))}};
         }},
#endif
#if SKYLINE_DEBUG
        {"ped_mask",
         "Research: the entity mask (Focus glow) of nearby people. channel -1 only reads, 0-5 marks them, 6 takes the "
         "mark off, 7 / 8 switch the mask pass on / off. Values: channels 0-3 as one dword, 4-5 as one word, weight.",
         Obj({{"channel", Int("-1 read, 0-5 mark, 6 remove, 7 pass on, 8 pass off", -1)},
              {"strength", {{"type", "number"}, {"description", "0..1"}}},
              {"distance", {{"type", "number"}, {"description", "metres"}}}}),
         false, [](const json& a) {
             return features::PedMaskTool(a.value("channel", -1), a.value("strength", 1.0f), a.value("distance", 60.0f));
         }},
        {"gpu_snapshot",
         "Take a GPU snapshot: every pipeline the next frames use, by shader name, with calls and GPU time. Returns at "
         "once; gpu_status says when it is saved (JSON in <home>\\snapshots).",
         Obj({}), false, [](const json&) { gpu::RequestSnapshot(); return gpu::Status(); }},
        {"gpu_spots", "Research: the entity mask and the weak spots of one drawn frame, as <home>\\snapshots\\spots.raw and spots.bin.",
         Obj({}), false, [](const json&) { return overlay::SpotShot(); }},
        {"gpu_mask", "Research: copy the entity mask (want=true/false) and write what was copied to <home>\\snapshots\\mask-N.raw.",
         Obj({{"want", Bool("copy it every frame", true)}}), false, [](const json& a) {
             gpu::WantMask(a.value("want", true));
             json views = features::ViewDebug(), out = gpu::DumpMask();
             out["views"] = features::ViewDebug(), out["views_before"] = std::move(views);
             return out;
         }},
        {"gpu_status", "GPU snapshot tool: busy, last file, pipelines switched off.", Obj({}), true,
         [](const json&) { return gpu::Status(); }},
        {"gpu_off",
         "Switch exactly these pipelines off (their draws and dispatches are dropped); an empty list turns all on again.",
         Obj({{"keys", {{"type", "array"}, {"description", "pipeline keys from a snapshot"}, {"items", json::object()}}}}, {"keys"}),
         false, [](const json& a) { return gpu::SetOff(a.at("keys").get<std::vector<std::string>>()); }},
        {"watch_writes",
         "Which code writes to up to 4 addresses (8 bytes each, aligned): hardware write breakpoints on every thread "
         "for up to ms milliseconds. Answers when max_hits were seen or the time is over. Title addresses as RVAs.",
         Obj({{"addresses", {{"type", "array"}, {"description", "hex addresses"}, {"items", json::object()}}},
              {"ms", Int("how long, at most 25000", 5000)},
              {"max_hits", Int("stop after this many, at most 64", 8)}},
             {"addresses"}),
         false, WatchWritesTool},
#endif
        {"vehicles_nearby",
         "The player's nearby vehicles as the game lists them (PED::GET_PED_NEARBY_VEHICLES): handles, model hashes, "
         "distances. Runs natives on the script thread (needs [MCP] NativeCalls=1); changes nothing.",
         Obj({}), false, [](const json&) { return features::NearbyVehiclesTool(); }},
        {"delete_vehicle",
         "Delete one vehicle by handle (from vehicles_nearby) with VEHICLE::DELETE_VEHICLE. Refuses the vehicle the "
         "player is in and vehicles more than 100 m away. Needs [MCP] NativeCalls=1.",
         Obj({{"handle", Str("h:0x...:0x... from vehicles_nearby")}}, {"handle"}), true,
         [](const json& a) { return features::DeleteVehicleTool(a); }},
        {"overlay_status",
         "The in-game menu overlay: Present hook, D3D12 setup, back buffer, frames drawn, menu state (page, selected "
         "item), input source counters.",
         Obj({}), true, [](const json&) { return overlay::Status(); }},
        {"menu_input",
         "Press menu keys as the player would (the same path as F4/arrows/Enter/Backspace): opens, navigates and "
         "activates items, which can change the game. Keys apply one per frame, in order.",
         Obj({{"keys",
               {{"type", "array"},
                {"description", "sequence of: toggle, up, down, left, right, select, back, tab_left, tab_right, or \"type:<digits>\" "
                                "while a number field is being typed"},
                {"items", {{"type", "string"}}}}}},
             {"keys"}),
         false, [](const json& a) { return overlay::Inject(a.at("keys").get<std::vector<std::string>>()); }},
        {"log_tail", "Skyline's log (owned by the loader, survives core reloads).",
         Obj({{"lines", Int("last N lines", 100)},
              {"min_level", {{"type", "string"}, {"enum", {"debug", "info", "warn", "error"}}, {"default", "debug"}}},
              {"since_seq", Int("only lines after this sequence number", 0)}}),
         true, ToolLog},
        {"reload_core",
         "Reload skyline.core.dll from <home>\\skyline.core.dll (deploy a new build there first). Modifies the "
         "framework, not the game.",
         Obj({}), false, ToolReload},
    };
    return tools;
}

// -------------------------------------------------------------- JSON-RPC
static json Handle(const json& req, bool& isNotification) {
    isNotification = !req.contains("id");
    std::string method = req.value("method", "");
    json id = req.contains("id") ? req["id"] : json();
    auto ok = [&](json result) { return json{{"jsonrpc", "2.0"}, {"id", id}, {"result", result}}; };
    auto fail = [&](int code, const std::string& msg) {
        return json{{"jsonrpc", "2.0"}, {"id", id}, {"error", {{"code", code}, {"message", msg}}}};
    };
    if (method == "initialize") {
        std::string ver = req.value("params", json::object()).value("protocolVersion", "2025-06-18");
        return ok({{"protocolVersion", ver},
                   {"capabilities", {{"tools", {{"listChanged", false}}}}},
                   {"serverInfo", {{"name", "skyline"}, {"version", SKYLINE_VERSION}}},
                   {"instructions",
                    "Live, read-only inspection of the game (Skyline probe). Addresses: "
                    "'title+0xRVA' (the game image, base changes per run), 'module.dll+0x..', or absolute '0x...'. "
                    "Results name addresses as title+0xRVA. Start with status."}});
    }
    if (method == "ping")
        return ok(json::object());
    if (method == "tools/list") {
        json arr = json::array();
        for (const auto& t : Tools())
            arr.push_back({{"name", t.name},
                           {"description", t.description},
                           {"inputSchema", t.schema},
                           {"annotations", {{"readOnlyHint", t.readOnly}, {"destructiveHint", false}}}});
        return ok({{"tools", arr}});
    }
    if (method == "tools/call") {
        json params = req.value("params", json::object());
        std::string name = params.value("name", "");
        json args = params.value("arguments", json::object());
        if (args.is_null())
            args = json::object();
        for (const auto& t : Tools()) {
            if (name != t.name)
                continue;
            try {
                if (!t.readOnly)
                    LOG_I("MCP %s %s", t.name, args.dump().c_str());
                json r = t.fn(args);
                json result{{"content", {{{"type", "text"}, {"text", r.dump(1)}}}}, {"isError", false}};
                if (r.is_object())
                    result["structuredContent"] = r;
                return ok(result);
            } catch (const std::exception& e) {
                return ok({{"content", {{{"type", "text"}, {"text", std::string("error: ") + e.what()}}}},
                           {"isError", true}});
            }
        }
        return fail(-32602, "unknown tool " + name);
    }
    if (isNotification)
        return json();
    return fail(-32601, "method not found: " + method);
}

// ------------------------------------------------------------------ HTTP
static bool RecvAll(SOCKET s, std::string& head, std::string& body) {
    std::string data;
    char buf[8192];
    size_t headerEnd = std::string::npos, contentLength = 0;
    for (;;) {
        int n = recv(s, buf, sizeof(buf), 0);
        if (n <= 0)
            return false;
        data.append(buf, size_t(n));
        if (headerEnd == std::string::npos) {
            headerEnd = data.find("\r\n\r\n");
            if (headerEnd != std::string::npos) {
                head = data.substr(0, headerEnd);
                std::string lower = head;
                std::transform(lower.begin(), lower.end(), lower.begin(), ::tolower);
                size_t cl = lower.find("content-length:");
                if (cl != std::string::npos)
                    contentLength = std::stoul(lower.substr(cl + 15));
                if (contentLength > (1u << 20))
                    return false;
            }
        }
        if (headerEnd != std::string::npos && data.size() >= headerEnd + 4 + contentLength) {
            body = data.substr(headerEnd + 4, contentLength);
            return true;
        }
        if (data.size() > (2u << 20))
            return false;
    }
}

static std::string HeaderValue(const std::string& head, const char* name) {
    std::string lower = head;
    std::transform(lower.begin(), lower.end(), lower.begin(), ::tolower);
    std::string key = std::string("\r\n") + name + ":";
    size_t p = lower.find(key);
    if (p == std::string::npos)
        return "";
    p += key.size();
    size_t e = head.find("\r\n", p);
    std::string v = head.substr(p, e == std::string::npos ? std::string::npos : e - p);
    v.erase(0, v.find_first_not_of(" \t"));
    return v;
}

static void Send(SOCKET s, int code, const char* status, const std::string& body) {
    std::string resp = "HTTP/1.1 " + std::to_string(code) + " " + status +
                       "\r\nContent-Type: application/json\r\nContent-Length: " + std::to_string(body.size()) +
                       "\r\nConnection: close\r\n\r\n" + body;
    send(s, resp.data(), int(resp.size()), kSendFlags);
}

static void Serve(SOCKET c) {
    std::string head, body;
    if (!RecvAll(c, head, body))
        return;
    std::string first = head.substr(0, head.find("\r\n"));
    std::string origin = HeaderValue(head, "origin");
    if (!origin.empty() && origin.find("://127.0.0.1") == std::string::npos &&
        origin.find("://localhost") == std::string::npos) {
        Send(c, 403, "Forbidden", R"({"error":"origin not allowed"})");
    } else if (HeaderValue(head, "authorization") != "Bearer " + core::g.mcpToken) {
        Send(c, 401, "Unauthorized", R"j({"error":"missing or wrong token (settings\\skyline.ini [MCP] Token)"})j");
    } else if (first.rfind("POST /mcp", 0) != 0) {
        Send(c, 405, "Method Not Allowed", R"({"error":"POST /mcp only"})");
    } else {
        try {
            json req = json::parse(body);
            json resp;
            bool any = false;
            if (req.is_array()) {
                resp = json::array();
                for (const auto& r : req) {
                    bool notif;
                    json one = Handle(r, notif);
                    if (!notif) {
                        resp.push_back(one);
                        any = true;
                    }
                }
            } else {
                bool notif;
                resp = Handle(req, notif);
                any = !notif;
            }
            if (any)
                Send(c, 200, "OK", resp.dump());
            else
                Send(c, 202, "Accepted", "");
        } catch (const std::exception& e) {
            json err = {{"jsonrpc", "2.0"}, {"id", nullptr}, {"error", {{"code", -32700}, {"message", e.what()}}}};
            Send(c, 400, "Bad Request", err.dump());
        }
    }
}

// Close after the client did, so TIME_WAIT lands on the client and the next core can bind the port at once.
static void DrainClient(SOCKET c) {
    RecvTimeout(c, 1500);
    char buf[512];
    int n;
    while (!g_stop && (n = recv(c, buf, sizeof(buf), 0)) > 0) {
    }
    if (n != 0 || g_stop) {
        linger l{1, 0};
        setsockopt(c, SOL_SOCKET, SO_LINGER, reinterpret_cast<const char*>(&l), sizeof(l));
    }
}

static void ServerThread() {
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        LOG_E("MCP: WSAStartup failed");
        return;
    }
    SOCKET s = INVALID_SOCKET;
    for (int attempt = 0; !g_stop; attempt++) {  // the previous core's socket may take a moment to go
#ifdef __linux__
        s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        sockaddr_un addr{};
        addr.sun_family = AF_UNIX;
        const std::string path = SockPath();
        snprintf(addr.sun_path, sizeof addr.sun_path, "%s", path.c_str());
        unlink(path.c_str());  // an earlier core's or session's
        if (path.size() < sizeof addr.sun_path && bind(s, reinterpret_cast<sockaddr*>(&addr), sizeof addr) == 0 &&
            chmod(path.c_str(), 0600) == 0 && listen(s, 8) == 0)
            break;
#else
        s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(uint16_t(core::g.mcpPort));
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        BOOL excl = TRUE;
        setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&excl), sizeof(excl));
        if (bind(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0 && listen(s, 8) == 0)
            break;
#endif
        int err = WSAGetLastError();
        closesocket(s);
        s = INVALID_SOCKET;
        if (attempt == 0 || attempt == 60)
            LOG_W("MCP: can't listen on 127.0.0.1:%d yet (error %d), retrying", core::g.mcpPort, err);
        for (int i = 0; i < 5 && !g_stop; i++)
            Sleep(100);
    }
    if (s == INVALID_SOCKET) {
        WSACleanup();
        return;
    }
    {
        std::lock_guard<std::mutex> lock(g_sockMutex);
        g_listen = s;
    }
    LOG_I("MCP server listening on %s", Url().c_str());
    while (!g_stop) {
        SOCKET c = accept(s, nullptr, nullptr);
        if (c == INVALID_SOCKET) {
            if (g_stop)
                break;
            Sleep(10);
            continue;
        }
        {
            std::lock_guard<std::mutex> lock(g_sockMutex);
            g_client = c;
        }
        RecvTimeout(c, 5000);
        if (!g_stop)
            Serve(c);
        DrainClient(c);
        {
            std::lock_guard<std::mutex> lock(g_sockMutex);
            g_client = INVALID_SOCKET;
            closesocket(c);
        }
    }
    {
        std::lock_guard<std::mutex> lock(g_sockMutex);
        if (g_listen != INVALID_SOCKET)
            closesocket(g_listen);
        g_listen = INVALID_SOCKET;
    }
    WSACleanup();
    LOG_I("MCP server stopped");
}

void Start() {
    if (g_thread.joinable())
        return;
    g_stop = false;
    g_thread = std::thread(ServerThread);
}

void Stop() {
    if (!g_thread.joinable())
        return;
    g_stop = true;
    {
        std::lock_guard<std::mutex> lock(g_sockMutex);
        if (g_listen != INVALID_SOCKET) {
#ifdef __linux__
            shutdown(g_listen, SHUT_RDWR);  // close() alone doesn't wake a thread in accept() there
#endif
            closesocket(g_listen);
            g_listen = INVALID_SOCKET;
        }
        if (g_client != INVALID_SOCKET)
            shutdown(g_client, SD_BOTH);
    }
    g_thread.join();
}

}  // namespace mcp
