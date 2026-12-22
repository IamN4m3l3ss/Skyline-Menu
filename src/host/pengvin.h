#pragma once
// The parts of PengVIn's mod interface (version 1.4) Skyline uses, written from its documented layout. Parts we don't
// use are gaps of the right size; the asserts at the end hold every offset (measured from the host's own description).
#include <cstddef>
#include <cstdint>

namespace pengvin {

struct Text {  // UTF-8, no NUL needed
    const char* data;
    size_t len;
};

struct Pad {
    uint32_t buttons;  // kPad* below
    float lt, rt, lx, ly, rx, ry;
};
enum : uint32_t {
    kPadMenu = 1 << 0, kPadView = 1 << 1, kPadA = 1 << 2, kPadB = 1 << 3, kPadX = 1 << 4, kPadY = 1 << 5,
    kPadUp = 1 << 6, kPadDown = 1 << 7, kPadLeft = 1 << 8, kPadRight = 1 << 9, kPadLB = 1 << 10, kPadRB = 1 << 11,
    kPadLS = 1 << 12, kPadRS = 1 << 13
};

struct Vertex {
    float x, y, u, v, r, g, b, a;
};

// Drawing, valid during the overlay callback. Mod drawing is put on the screen by the card (PengVIn 3ede4a7 on).
struct Surface {
    uint32_t size;
    uintptr_t ctx;
    float width, height;  // of the shown picture, in pixels
    void* gap1[6];        // rect, outline, line, text, measure, image
    void (*pushClip)(uintptr_t ctx, float x, float y, float w, float h);
    void (*popClip)(uintptr_t ctx);
    uint32_t (*canvasCreate)(uintptr_t ctx, uint32_t w, uint32_t h);  // 0: refused
    int32_t (*canvasUpdate)(uintptr_t ctx, uint32_t id, const uint8_t* rgba, size_t bytes, uint32_t stride);
    void* gap2;  // canvas_draw
    void (*canvasDestroy)(uintptr_t ctx, uint32_t id);
    void* gap3[5];  // image_add, image_release, image_*_memory
    int32_t (*canvasUpdateRect)(uintptr_t ctx, uint32_t id, uint32_t x, uint32_t y, uint32_t w, uint32_t h, const uint8_t* rgba,
                                size_t bytes, uint32_t stride);
    void* gap4[4];  // canvas_draw_add, circle, triangle, rect_gradient
    void (*drawMesh)(uintptr_t ctx, uint32_t canvas, const Vertex* v, size_t vertices, const uint32_t* i, size_t indices);
};
constexpr size_t kMaxVertices = 65536, kMaxIndices = 262144;
constexpr int kMaxCanvas = 2048;

using ScriptObserver = bool (*)(uintptr_t user, uintptr_t thread, uint32_t frame);  // true: also the other threads this frame

// Mod interface 1.6 (detour chains, memory regions).
struct Region {
    uint32_t size = sizeof(Region);
    uint32_t owner;  // RegionOwner*, 0 free
    uintptr_t base, allocationBase;
    uint64_t regionSize;
    uint32_t state, protect, allocationProtect, kind;  // Win32 values (MEM_*, PAGE_*)
};
constexpr uint32_t kRegionTitle = 1, kRegionImage = 2, kRegionHost = 3;  // the title's reservations; images, libraries; other
constexpr uint32_t kMemCommit = 0x1000;
struct DetourDesc {
    uint32_t size = sizeof(DetourDesc), flags = 0;
    uintptr_t target;
    const uint8_t* expected;  // null, or 5..32 bytes the function starts with
    size_t expectedLen;
    uintptr_t detour;
    uintptr_t* original;  // set before the detour goes live
};
constexpr uint32_t kHookOk = 0, kHookBytesDiffer = 2, kHookTaken = 6;

struct Host {
    uint32_t abi, size;
    uintptr_t titleBase;
    uint32_t titleSize, titleTime;  // SizeOfImage, PE TimeDateStamp
    Text modId, dataDir;
    uintptr_t ctx;
    void (*log)(uintptr_t ctx, uint8_t level, Text msg);  // 0 error, 1 warning, 2 info, 3 debug
    void (*toast)(uintptr_t ctx, Text msg, uint32_t ms);
    void* actions[2];
    void* config[14];
    struct {
        uint64_t (*resolve)(Text name);  // "NS::NAME" -> hash, 0 unknown
        bool (*exists)(uint64_t hash);
        // Script thread only; up to 32 argument cells, 16 result cells. Guarded: a fault returns false.
        bool (*invoke)(uint64_t hash, const uint64_t* args, size_t n, uint64_t* results, size_t cap);
        bool (*onScriptThread)();
        uintptr_t (*scriptThread)();  // the title's script thread being run, inside a tick
    } natives;
    struct {
        bool (*read)(uintptr_t at, uint8_t* out, size_t n);  // guarded
        bool (*write)(uintptr_t at, const uint8_t* in, size_t n);
        bool (*readable)(uintptr_t at, size_t n);
        void* gap[2];             // find_pattern, call_win64
        uintptr_t (*titleTls)();  // this thread's block of the title's thread-local data
        uint32_t (*tid)();
    } memory;
    struct {
        uintptr_t ctx;
        void* gap[3];  // stage_* (before the title starts only)
        // A jump to `detour` (Win64 code) at the function `target`, if its first bytes are `expected`; *original (the
        // moved first instructions, then back) is set before the jump is in place.
        bool (*detour)(uintptr_t ctx, uintptr_t target, const uint8_t* expected, size_t n, uintptr_t detour, uintptr_t* original);
        bool (*undetour)(uintptr_t ctx, uintptr_t target);
        void* gap2;                                         // trampoline_for
        uintptr_t (*nearCode)(const uint8_t* code, size_t n);  // executable copy within 2 GiB of the title
    } hooks;
    struct {
        uintptr_t ctx;
        void* gap[5];  // focus, block_title, is_key_down, pad_state, pad_vendor
        bool (*pointerPos)(float* x, float* y);              // the pointer in output pixels; false: not over the picture
        void (*setCursorVisible)(uintptr_t ctx, bool visible);  // show the system pointer (the game stops using the mouse)
        bool (*focused)();  // the game's window has the keyboard
    } input;
    void* audio[22];
    void* events[4];
    void* world[7];
    Text modDir;  // the folder the library was loaded from
    void* actionsExt[4];
    struct {
        uintptr_t ctx;
        void* gap[2];  // run_guarded, current_script_thread
        uint64_t (*observeScripts)(uintptr_t ctx, ScriptObserver fn, uintptr_t user);  // before each script thread runs
        bool (*unobserveScripts)(uintptr_t ctx, uint64_t id);
        void* gap2;  // patch_live
        void (*outputSize)(uintptr_t ctx, uint32_t* w, uint32_t* h);
    } memoryExt;
    void* gpuExt[16];
    void* fibers[4];
    void* draw2d[10];
    void* inputExt[7];
    struct {
        uintptr_t ctx;
        size_t (*count)(uintptr_t ctx);
        size_t (*nameOf)(uintptr_t ctx, uint64_t hash, uint8_t* out, size_t cap);
        // Up to cap matches of an IDA-style pattern ("48 8B ?? 05") in [start, start + len); returns how many there are.
        size_t (*findAll)(uintptr_t ctx, uintptr_t start, size_t len, Text pattern, uintptr_t* out, size_t cap);
    } nativesExt;
    // ---- mod interface 1.3 to 1.6: read only when size covers them (Has16)
    void* gap13[4];   // 1.3 texture layers
    void* gap14[6];   // 1.4 screens, programs
    void* registerCommand;  // 1.5
    Text titleDir;          // 1.6
    struct {                // 1.6 session (pengvin_session_api_t)
        uintptr_t ctx;
        void* requestExit;
        void* canvasRelease;
        size_t (*toTitlePath)(uintptr_t ctx, Text hostPath, uint8_t* out, size_t cap);  // a host path as the title opens it
        size_t (*toHostPath)(uintptr_t ctx, Text titlePath, uint8_t* out, size_t cap);
    } session;
    struct {
        uintptr_t ctx;
        // VirtualQuery over the whole process; owner says whose memory it is (RegionOwner*).
        bool (*query)(uintptr_t ctx, uintptr_t addr, Region* out);
    } regions;
    struct {
        uintptr_t ctx;
        // Detour chains: any number of mods on one function, the newest first; its original calls the one before.
        uint32_t (*install)(uintptr_t ctx, const DetourDesc* desc, uint64_t* handle);
        uint32_t (*remove)(uintptr_t ctx, uint64_t handle);
        uint32_t (*setEnabled)(uintptr_t ctx, uint64_t handle, bool enabled);
        void* setTargetEnabled;
    } detours;
    void* gap16[28];  // code, input_more, pause_menu, native_watch, keyboard, net, saves
    struct {
        uintptr_t ctx;
        // The title's own bytes as its executable holds them, whatever hooks sit there now.
        bool (*originalBytes)(uintptr_t ctx, uintptr_t target, uint8_t* out, size_t len);
    } detoursMore;
};
// The host's table holds the 1.6 parts used here (detour chains, memory regions, original bytes).
inline bool Has16(const Host* h) { return h->size >= offsetof(Host, detoursMore) + sizeof(Host::detoursMore); }

struct Callbacks {
    uint32_t size;
    uintptr_t user;
    void (*tick)(uintptr_t user, uint32_t frame, double dt, bool playerReady);  // on the script thread, once a frame
    void (*overlay)(uintptr_t user, const Surface* s);
    bool (*key)(uintptr_t user, uint8_t vk, bool down, uint16_t repeats, uint8_t mods);  // true: the game doesn't get it
    bool (*mouse)(uintptr_t user, uint8_t buttons, int32_t dx, int32_t dy, int32_t wheel);
    uint32_t (*gamepad)(uintptr_t user, uint32_t slot, bool connected, Pad* pad);  // the buttons the game doesn't get
    void (*shutdown)(uintptr_t user);
};

static_assert(offsetof(Host, ctx) == 56 && offsetof(Host, log) == 64 && offsetof(Host, natives) == 208 && offsetof(Host, memory) == 248 &&
              offsetof(Host, hooks) == 304 && offsetof(Host, input) == 368 && offsetof(Host, audio) == 440 && offsetof(Host, events) == 616 &&
              offsetof(Host, world) == 648 && offsetof(Host, modDir) == 704 && offsetof(Host, memoryExt) == 752 &&
              offsetof(Host, gpuExt) == 808 && offsetof(Host, fibers) == 936 && offsetof(Host, draw2d) == 968 &&
              offsetof(Host, inputExt) == 1048 && offsetof(Host, nativesExt) == 1104);
static_assert(offsetof(Host, hooks.detour) == 304 + 32 && offsetof(Host, hooks.undetour) == 304 + 40 && offsetof(Host, hooks.nearCode) == 304 + 56 &&
              offsetof(Host, input.focused) == 368 + 64 && offsetof(Host, input.pointerPos) == 368 + 48 &&
              offsetof(Host, input.setCursorVisible) == 368 + 56 && offsetof(Host, memoryExt.observeScripts) == 752 + 24 &&
              offsetof(Host, memoryExt.outputSize) == 752 + 48 && offsetof(Host, nativesExt.findAll) == 1104 + 24);
static_assert(offsetof(Host, session) == 1240 && offsetof(Host, regions) == 1280 && offsetof(Host, detours) == 1296 && offsetof(Host, detoursMore) == 1560 &&
              sizeof(Host) == 1576 && sizeof(Region) == 48 && sizeof(DetourDesc) == 48);
// What a 1.2 host's table covers (the oldest this Skyline runs on).
constexpr size_t kHostSize12 = offsetof(Host, gap13);
static_assert(offsetof(Surface, width) == 16 && offsetof(Surface, pushClip) == 72 && offsetof(Surface, canvasCreate) == 88 &&
              offsetof(Surface, canvasUpdate) == 96 && offsetof(Surface, canvasDestroy) == 112 && offsetof(Surface, canvasUpdateRect) == 160 &&
              offsetof(Surface, drawMesh) == 200);
static_assert(sizeof(Callbacks) == 64 && sizeof(Pad) == 28 && sizeof(Vertex) == 32);

}  // namespace pengvin
