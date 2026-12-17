#pragma once
// The parts of PengVIn's mod interface (version 1) this build uses, written from its documented layout. What we don't use
// is a gap of the right size; the asserts at the end hold the offsets.
#include <cstddef>
#include <cstdint>

namespace pengvin {

struct Text {
    const char* data;
    size_t len;
};

struct Pad {
    uint32_t buttons;  // kPad* below
    float lt, rt, lx, ly, rx, ry;
};
enum : uint32_t {
    kMenu = 1 << 0, kView = 1 << 1, kA = 1 << 2, kB = 1 << 3, kX = 1 << 4, kY = 1 << 5, kUp = 1 << 6, kDown = 1 << 7,
    kLeft = 1 << 8, kRight = 1 << 9, kLB = 1 << 10, kRB = 1 << 11, kLS = 1 << 12, kRS = 1 << 13
};

struct Vertex {
    float x, y, u, v, r, g, b, a;
};

struct Surface {  // drawing, valid during the overlay callback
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

struct Host {
    uint32_t abi, size;
    uintptr_t titleBase;
    uint32_t titleSize, titleTime;
    Text modId, dataDir;
    uintptr_t ctx;
    void (*log)(uintptr_t ctx, uint8_t level, Text msg);  // 0 error, 1 warning, 2 info, 3 debug
    void (*toast)(uintptr_t ctx, Text msg, uint32_t ms);
    void* actions[2];
    void* config[14];
    void* natives[5];
    struct {
        bool (*read)(uintptr_t at, uint8_t* out, size_t n);
        bool (*write)(uintptr_t at, const uint8_t* in, size_t n);
        void* gap[3];
        uintptr_t (*titleTls)();  // this thread's block of the title's thread-local data
        uint32_t (*tid)();
    } memory;
    struct {
        uintptr_t ctx;
        void* gap[3];
        // Puts a jump to `detour` (Win64 code) at the function `target`; expected may be null. *original is set first.
        bool (*detour)(uintptr_t ctx, uintptr_t target, const uint8_t* expected, size_t n, uintptr_t detour, uintptr_t* original);
        void* gap2[2];
        uintptr_t (*code)(const uint8_t* bytes, size_t n);  // an executable copy
    } hooks;
    struct {
        uintptr_t ctx;
        void* gap[7];
        bool (*focused)();
    } input;
    void* audio[22];
    void* events[4];
    void* world[7];
    Text modDir;
    void* actionsExt[4];
    struct {
        uintptr_t ctx;
        void* gap[2];
        // Called before a script thread runs; true: also for the other ones this frame.
        uint64_t (*observeScripts)(uintptr_t ctx, bool (*fn)(uintptr_t user, uintptr_t thread, uint32_t frame), uintptr_t user);
    } memoryExt;
};

struct Callbacks {
    uint32_t size;
    uintptr_t user;
    void (*tick)(uintptr_t user, uint32_t frame, double dt, bool ready);
    void (*overlay)(uintptr_t user, const Surface* s);
    bool (*key)(uintptr_t user, uint8_t vk, bool down, uint16_t repeats, uint8_t mods);  // true: the game doesn't get it
    bool (*mouse)(uintptr_t user, uint8_t buttons, int32_t dx, int32_t dy, int32_t wheel);
    uint32_t (*gamepad)(uintptr_t user, uint32_t slot, bool connected, Pad* pad);  // the buttons the game doesn't get
    void (*shutdown)(uintptr_t user);
};

static_assert(offsetof(Host, log) == 64 && offsetof(Host, memory) == 248 && offsetof(Host, hooks) == 304 && offsetof(Host, input) == 368 &&
              offsetof(Host, modDir) == 704 && offsetof(Host, memoryExt) == 752);
static_assert(offsetof(Surface, drawMesh) == 200 && sizeof(Callbacks) == 64 && sizeof(Pad) == 28 && sizeof(Vertex) == 32);

}  // namespace pengvin
