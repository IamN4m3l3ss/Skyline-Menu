// Chams: the game's entity mask, copied on the card and coloured over the output picture.
//
// PengVIn draws the title through function tables in its own writable data (pengvin-gpu d3d12x/backend.rs VkFns in the
// static BACKEND). Its RADV build keeps its symbols, so each entry is found by the RADV function
// it holds, not by an offset, and RADV's other functions are called the same way PengVIn calls them: directly. Three
// entries are swapped while chams are on and put back when they go off or the core unloads.
//
// What the census found (2026-12-19): the bodies are drawn into a 2560x1440 RGBA8 + RG8
// pair (+ depth) a few times a frame, all in the GENERAL layout; when they are done the game's barrier on the RGBA8 image
// turns colour writes into shader reads. PengVIn's last command buffer of a frame draws the output (BGRA8, no depth) in
// one pass, then turns that image to PRESENT_SRC and ends. So:
// - copy: in a command buffer that drew bodies, at the first barrier on that image (or at its end), the image is copied
//   into a buffer of ours (vkCmdCopyImageToMemoryKHR, RADV saves and restores its own state for it);
// - colour: in the output command buffer, just before its PRESENT_SRC barrier, one full-screen pass of ours with our own
//   shader objects (chams.glsl reads the buffer by address: no descriptors). Nothing of PengVIn's follows in that
//   command buffer, so the state we set there disturbs nothing.
#include "core/keys.h"
#include "core/core.h"
#include "features/chams.h"
#include "gpu/vk.h"

#include "gpu/chams_spv.h"
#include "game/mem.h"
#include <vulkan/vulkan_core.h>
#include <elf.h>
#include <fcntl.h>
#include <link.h>
#include <sys/stat.h>
#include <unistd.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace vk {
namespace {

// ------------------------------------------------------------------ RADV's functions by name
struct Lib {
    std::string path;
    uintptr_t base = 0;
    std::vector<std::pair<uintptr_t, uintptr_t>> rw;  // writable segments
};

int OnPhdr(dl_phdr_info* info, size_t, void* user) {
    auto* libs = static_cast<std::vector<Lib>*>(user);
    Lib l;
    l.path = info->dlpi_name ? info->dlpi_name : "", l.base = info->dlpi_addr;
    for (int i = 0; i < info->dlpi_phnum; ++i) {
        const auto& ph = info->dlpi_phdr[i];
        if (ph.p_type == PT_LOAD && (ph.p_flags & PF_W))
            l.rw.push_back({info->dlpi_addr + ph.p_vaddr, info->dlpi_addr + ph.p_vaddr + ph.p_memsz});
    }
    libs->push_back(std::move(l));
    return 0;
}

// Every function in the file's .symtab (static ones included) by name.
bool Symbols(const Lib& lib, std::unordered_map<std::string, uintptr_t>& out, std::string& why) {
    int fd = open(lib.path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return why = "can't open " + lib.path, false;
    struct stat st{};
    fstat(fd, &st);
    std::vector<uint8_t> f(size_t(st.st_size));
    bool ok = pread(fd, f.data(), f.size(), 0) == ssize_t(f.size());
    close(fd);
    if (!ok || f.size() < sizeof(Elf64_Ehdr))
        return why = "can't read " + lib.path, false;
    auto* eh = reinterpret_cast<const Elf64_Ehdr*>(f.data());
    if (memcmp(eh->e_ident, ELFMAG, SELFMAG) || eh->e_shoff + size_t(eh->e_shnum) * sizeof(Elf64_Shdr) > f.size())
        return why = "not an ELF file", false;
    auto* sh = reinterpret_cast<const Elf64_Shdr*>(f.data() + eh->e_shoff);
    for (int i = 0; i < eh->e_shnum; ++i) {
        if (sh[i].sh_type != SHT_SYMTAB || sh[i].sh_link >= eh->e_shnum)
            continue;
        const auto& str = sh[sh[i].sh_link];
        if (sh[i].sh_offset + sh[i].sh_size > f.size() || str.sh_offset + str.sh_size > f.size())
            return why = "symbol table out of the file", false;
        auto* sym = reinterpret_cast<const Elf64_Sym*>(f.data() + sh[i].sh_offset);
        for (size_t k = 0; k < sh[i].sh_size / sizeof(Elf64_Sym); ++k)
            if (ELF64_ST_TYPE(sym[k].st_info) == STT_FUNC && sym[k].st_name < str.sh_size && sym[k].st_value)
                out.emplace(reinterpret_cast<const char*>(f.data() + str.sh_offset + sym[k].st_name), lib.base + sym[k].st_value);
    }
    return !out.empty() || (why = "RADV has no symbol table", false);
}

std::unordered_map<std::string, uintptr_t> g_sym;

// radv_<name>, else mesa's common one (what RADV's own dispatch table would hold).
template <class F>
bool Get(F& fn, const char* name, std::string& missing) {
    for (const char* prefix : {"radv_", "vk_common_"}) {
        auto it = g_sym.find(std::string(prefix) + name);
        if (it != g_sym.end())
            return fn = reinterpret_cast<F>(it->second), true;
    }
    missing += std::string(" ") + name;
    return false;
}

struct Fns {
    PFN_vkCmdBeginRendering beginRendering;
    PFN_vkCmdEndRendering endRendering;
    PFN_vkCmdPipelineBarrier2 barrier2;
    PFN_vkEndCommandBuffer endCb;
    PFN_vkCmdCopyImageToMemoryKHR copyImageToMemory;
    PFN_vkCreateBuffer createBuffer;
    PFN_vkCreateImage createImage;
    PFN_vkDestroyImage destroyImage;
    PFN_vkGetImageMemoryRequirements imageRequirements;
    PFN_vkBindImageMemory bindImageMemory;
    PFN_vkCreateImageView createImageView;
    PFN_vkDestroyImageView destroyImageView;
    PFN_vkDestroyBuffer destroyBuffer;
    PFN_vkGetBufferMemoryRequirements bufferRequirements;
    PFN_vkAllocateMemory allocateMemory;
    PFN_vkFreeMemory freeMemory;
    PFN_vkBindBufferMemory2 bindBufferMemory2;
    PFN_vkGetBufferDeviceAddress bufferAddress;
    PFN_vkCreatePipelineLayout createLayout;
    PFN_vkDestroyPipelineLayout destroyLayout;
    PFN_vkCreateShadersEXT createShaders;
    PFN_vkDestroyShaderEXT destroyShader;
    PFN_vkCmdBindShadersEXT bindShaders;
    PFN_vkCmdPushConstants pushConstants;
    PFN_vkCmdDraw draw;
    PFN_vkCmdDispatch dispatch;
    PFN_vkCmdUpdateBuffer updateBuffer;
    PFN_vkCmdSetViewportWithCount viewport;
    PFN_vkCmdSetScissorWithCount scissor;
    PFN_vkCmdSetRasterizerDiscardEnable discard;
    PFN_vkCmdSetPolygonModeEXT polygonMode;
    PFN_vkCmdSetRasterizationSamplesEXT samples;
    PFN_vkCmdSetSampleMaskEXT sampleMask;
    PFN_vkCmdSetAlphaToCoverageEnableEXT alphaToCoverage;
    PFN_vkCmdSetAlphaToOneEnableEXT alphaToOne;
    PFN_vkCmdSetCullMode cull;
    PFN_vkCmdSetFrontFace frontFace;
    PFN_vkCmdSetDepthTestEnable depthTest;
    PFN_vkCmdSetDepthWriteEnable depthWrite;
    PFN_vkCmdSetDepthBoundsTestEnable depthBounds;
    PFN_vkCmdSetDepthBiasEnable depthBias;
    PFN_vkCmdSetStencilTestEnable stencil;
    PFN_vkCmdSetPrimitiveTopology topology;
    PFN_vkCmdSetPrimitiveRestartEnable restart;
    PFN_vkCmdSetVertexInputEXT vertexInput;
    PFN_vkCmdSetLogicOpEnableEXT logicOp;
    PFN_vkCmdSetColorBlendEnableEXT blendEnable;
    PFN_vkCmdSetColorBlendEquationEXT blendEquation;
    PFN_vkCmdSetColorWriteMaskEXT writeMask;
    PFN_vkCmdSetDepthClampEnableEXT depthClamp;
    PFN_vkCmdSetDepthClipEnableEXT depthClip;
    PFN_vkCmdSetConservativeRasterizationModeEXT conservative;
    PFN_vkCmdSetLineWidth lineWidth;
} F;

bool LoadFns(std::string& why) {
    std::string missing;
#define GET(f, n) Get(F.f, n, missing)
    GET(dispatch, "CmdDispatch");
    GET(updateBuffer, "CmdUpdateBuffer");
    GET(beginRendering, "CmdBeginRendering"), GET(endRendering, "CmdEndRendering"), GET(barrier2, "CmdPipelineBarrier2");
    GET(endCb, "EndCommandBuffer"), GET(copyImageToMemory, "CmdCopyImageToMemoryKHR"), GET(createBuffer, "CreateBuffer");
    GET(destroyBuffer, "DestroyBuffer"), GET(bufferRequirements, "GetBufferMemoryRequirements");
    GET(allocateMemory, "AllocateMemory"), GET(freeMemory, "FreeMemory"), GET(bindBufferMemory2, "BindBufferMemory2");
    GET(bufferAddress, "GetBufferDeviceAddress"), GET(createLayout, "CreatePipelineLayout");
    GET(destroyLayout, "DestroyPipelineLayout"), GET(createShaders, "CreateShadersEXT"), GET(destroyShader, "DestroyShaderEXT");
    GET(bindShaders, "CmdBindShadersEXT"), GET(pushConstants, "CmdPushConstants"), GET(draw, "CmdDraw");
    GET(viewport, "CmdSetViewportWithCount"), GET(scissor, "CmdSetScissorWithCount");
    GET(discard, "CmdSetRasterizerDiscardEnable"), GET(polygonMode, "CmdSetPolygonModeEXT");
    GET(samples, "CmdSetRasterizationSamplesEXT"), GET(sampleMask, "CmdSetSampleMaskEXT");
    GET(alphaToCoverage, "CmdSetAlphaToCoverageEnableEXT"), GET(alphaToOne, "CmdSetAlphaToOneEnableEXT");
    GET(cull, "CmdSetCullMode"), GET(frontFace, "CmdSetFrontFace"), GET(depthTest, "CmdSetDepthTestEnable");
    GET(depthWrite, "CmdSetDepthWriteEnable"), GET(depthBounds, "CmdSetDepthBoundsTestEnable");
    GET(depthBias, "CmdSetDepthBiasEnable"), GET(stencil, "CmdSetStencilTestEnable");
    GET(topology, "CmdSetPrimitiveTopology"), GET(restart, "CmdSetPrimitiveRestartEnable");
    GET(vertexInput, "CmdSetVertexInputEXT"), GET(logicOp, "CmdSetLogicOpEnableEXT");
    GET(blendEnable, "CmdSetColorBlendEnableEXT"), GET(blendEquation, "CmdSetColorBlendEquationEXT");
    GET(writeMask, "CmdSetColorWriteMaskEXT"), GET(depthClamp, "CmdSetDepthClampEnableEXT");
    GET(depthClip, "CmdSetDepthClipEnableEXT"), GET(conservative, "CmdSetConservativeRasterizationModeEXT");
    GET(lineWidth, "CmdSetLineWidth");
    GET(createImage, "CreateImage"), GET(destroyImage, "DestroyImage"), GET(imageRequirements, "GetImageMemoryRequirements");
    GET(bindImageMemory, "BindImageMemory"), GET(createImageView, "CreateImageView"), GET(destroyImageView, "DestroyImageView");
#undef GET
    if (!missing.empty())
        return why = "RADV lacks" + missing, false;
    return true;
}

// ------------------------------------------------------------------ mesa objects
// Offsets from PengVIn's mesa 26.3.1 build (offsetof against its own headers and compile flags, 2026-12-19). Handles
// point at the driver's objects, which start with mesa's: vk_object_base {type +8, device +16}; vk_image_view
// {image +72, format +84, extent +140}.
constexpr size_t kType = 8, kDevice = 16, kViewImage = 72, kViewFormat = 84, kViewExtent = 140;

template <class T>
T At(const void* p, size_t off) {
    T v;
    memcpy(&v, static_cast<const uint8_t*>(p) + off, sizeof v);
    return v;
}

// The same through the host's guarded read, for objects whose layout isn't known to be right yet.
template <class T>
bool TryAt(const void* p, size_t off, T& v) {
    return p && mem::Rd(reinterpret_cast<uintptr_t>(p) + off, v);
}

struct View {
    VkImageView view = VK_NULL_HANDLE;
    VkImage image = VK_NULL_HANDLE;
    VkFormat format = VK_FORMAT_UNDEFINED;
    uint32_t w = 0, h = 0;
};
// The offsets above are checked once, on the running driver, before anything is read through them (LayoutOk): a command
// buffer and its device must say what they are, and a view we make of a known image must read back as made. Any mesa
// that lays them out differently leaves chams off.
std::atomic<int> g_layout{0};  // 0 not checked, 1 checked, -1 differs
std::mutex g_layoutMu;

bool CheckLayout(VkCommandBuffer cb, std::string& why) {
    uint32_t type = 0;
    if (!TryAt(cb, kType, type) || type != VK_OBJECT_TYPE_COMMAND_BUFFER)
        return why = "a command buffer doesn't read as one", false;
    VkDevice dev = VK_NULL_HANDLE;
    if (!TryAt(cb, kDevice, dev) || !TryAt(dev, kType, type) || type != VK_OBJECT_TYPE_DEVICE)
        return why = "a command buffer's device doesn't read as one", false;
    constexpr uint32_t kW = 37, kH = 23;  // odd sizes: nothing else reads as them by chance
    VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ii.imageType = VK_IMAGE_TYPE_2D, ii.format = VK_FORMAT_R8G8_UNORM, ii.extent = {kW, kH, 1};
    ii.mipLevels = 1, ii.arrayLayers = 1, ii.samples = VK_SAMPLE_COUNT_1_BIT, ii.tiling = VK_IMAGE_TILING_OPTIMAL;
    ii.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, ii.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    bool ok = false;
    if (F.createImage(dev, &ii, nullptr, &image) != VK_SUCCESS) {
        why = "CreateImage failed";
    } else {
        VkMemoryRequirements req{};
        F.imageRequirements(dev, image, &req);
        VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        ai.allocationSize = req.size;
        ai.memoryTypeIndex = req.memoryTypeBits ? uint32_t(__builtin_ctz(req.memoryTypeBits)) : 0;
        VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vi.image = image, vi.viewType = VK_IMAGE_VIEW_TYPE_2D, vi.format = ii.format;
        vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        if (F.allocateMemory(dev, &ai, nullptr, &memory) != VK_SUCCESS || F.bindImageMemory(dev, image, memory, 0) != VK_SUCCESS ||
            F.createImageView(dev, &vi, nullptr, &view) != VK_SUCCESS) {
            why = "making a test view failed";
        } else {
            VkDevice viewDev = VK_NULL_HANDLE;
            VkImage viewImage = VK_NULL_HANDLE;
            VkFormat format = VK_FORMAT_UNDEFINED;
            uint32_t w = 0, h = 0;
            if (!TryAt(view, kType, type) || !TryAt(view, kDevice, viewDev) || !TryAt(view, kViewImage, viewImage) ||
                !TryAt(view, kViewFormat, format) || !TryAt(view, kViewExtent, w) || !TryAt(view, kViewExtent + 4, h))
                why = "an image view isn't readable";
            else if (type != VK_OBJECT_TYPE_IMAGE_VIEW || viewDev != dev || viewImage != image || format != ii.format || w != kW || h != kH)
                why = "an image view doesn't read back as made (type " + std::to_string(type) + ", format " +
                      std::to_string(int(format)) + ", " + std::to_string(w) + "x" + std::to_string(h) + ")";
            else
                ok = true;
        }
    }
    if (view)
        F.destroyImageView(dev, view, nullptr);
    if (image)
        F.destroyImage(dev, image, nullptr);
    if (memory)
        F.freeMemory(dev, memory, nullptr);
    return ok;
}
// True once the layout is known to be right on this driver; checks it the first time (recording thread, any).
bool LayoutOk(VkCommandBuffer cb) {
    if (int l = g_layout.load(std::memory_order_acquire); l)
        return l > 0;
    std::lock_guard lk(g_layoutMu);
    if (int l = g_layout.load(std::memory_order_relaxed); l)
        return l > 0;
    std::string why;
    const bool ok = CheckLayout(cb, why);
    g_layout.store(ok ? 1 : -1, std::memory_order_release);
    if (ok)
        LOG_I("vk: the driver's object layout checked (command buffer, device, image view)");
    else
        LOG_W("vk: chams UNAVAILABLE: the graphics driver lays out its objects differently than this Skyline knows: %s",
              why.c_str());
    return ok;
}

bool ReadView(VkImageView v, View& out) {
    if (!v || At<uint32_t>(v, kType) != VK_OBJECT_TYPE_IMAGE_VIEW)
        return false;
    out.view = v, out.image = At<VkImage>(v, kViewImage), out.format = At<VkFormat>(v, kViewFormat);
    out.w = At<uint32_t>(v, kViewExtent), out.h = At<uint32_t>(v, kViewExtent + 4);
    return true;
}

// ------------------------------------------------------------------ our resources
constexpr int kRing = 4;               // raw mask copies
constexpr int kBufs = kRing + 2;       // + two resolved (steadied) masks, ping-pong
constexpr int kSpotBuf = kBufs;        // + the weak spots (vkCmdUpdateBuffer: at most 64 KiB)
constexpr size_t kMaxSpots = 4096;     // 16 bytes each
struct ResolvePush {  // resolve.glsl P
    VkDeviceAddress cur[kRing], prev, outp;
    uint32_t w, h, n, pad;
    float keep;
    uint32_t fresh;
};
static_assert(sizeof(ResolvePush) == 72);
struct Push {  // chams.glsl P, std430
    VkDeviceAddress mask[kRing];
    uint32_t w, h;
    uint32_t frames, pad;
    VkDeviceAddress spots;
    uint32_t count;
    float bright;
    float sx, sy;
    float fill, edge, edgeAlpha, glow, glowSize, bySight;
    uint32_t other, threat, hostile, downed, sight, cover;
};
static_assert(sizeof(Push) == 120);

struct Res {
    VkDevice dev = VK_NULL_HANDLE;
    VkBuffer buf[kBufs + 1] = {};
    VkDeviceMemory mem[kBufs + 1] = {};
    VkDeviceAddress addr[kBufs + 1] = {};
    VkShaderEXT spot[2] = {};
    VkPipelineLayout resolveLayout = VK_NULL_HANDLE;
    VkShaderEXT resolve = VK_NULL_HANDLE;
    uint32_t w = 0, h = 0;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkShaderEXT shaders[2] = {};
    bool ok = false;
    bool scene = false;    // used in the scene's command buffers too (modes 0-3), which PengVIn may submit again
    uint32_t gen = 0;      // which one this is: what was steadied for another one doesn't count
    int64_t usedMs = 0;    // last recorded into a command buffer
    int64_t copiedMs = 0;  // last mask copied into it; 0: none yet, nothing to draw
} g_res;
std::vector<Res> g_oldRes;           // of earlier mask sizes, until nothing recorded can use them any more
Res g_noRes;                         // the size that could not be made at usedMs: not tried again for a while
std::mutex g_resMu;                  // the three above
std::atomic<int> g_sinceShown{0};    // copies since the last shown frame

int64_t NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

void FreeRes(Res& r) {
    for (VkShaderEXT s : {r.shaders[0], r.shaders[1], r.spot[0], r.spot[1], r.resolve})
        if (s)
            F.destroyShader(r.dev, s, nullptr);
    for (VkPipelineLayout l : {r.layout, r.resolveLayout})
        if (l)
            F.destroyLayout(r.dev, l, nullptr);
    for (int k = 0; k <= kBufs; ++k) {
        if (r.buf[k])
            F.destroyBuffer(r.dev, r.buf[k], nullptr);
        if (r.mem[k])
            F.freeMemory(r.dev, r.mem[k], nullptr);
    }
    r = Res{};
}

bool MakeRes(Res& r, VkDevice dev, uint32_t w, uint32_t h, std::string& why) {
    r.dev = dev, r.w = w, r.h = h;
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size = VkDeviceSize(w) * h * 4;
    bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    for (int k = 0; k <= kBufs; ++k) {
        bi.size = k == kSpotBuf ? kMaxSpots * 16 : VkDeviceSize(w) * h * 4;
        if (F.createBuffer(dev, &bi, nullptr, &r.buf[k]) != VK_SUCCESS)
            return why = "CreateBuffer failed", false;
        VkMemoryRequirements req{};
        F.bufferRequirements(dev, r.buf[k], &req);
        VkMemoryAllocateFlagsInfo flags{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO};
        flags.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
        VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &flags};
        ai.allocationSize = req.size;
        ai.memoryTypeIndex = req.memoryTypeBits ? uint32_t(__builtin_ctz(req.memoryTypeBits)) : 0;  // RADV: VRAM first
        VkResult ar = F.allocateMemory(dev, &ai, nullptr, &r.mem[k]);
        if (ar != VK_SUCCESS)
            return why = "AllocateMemory failed (" + std::to_string(int(ar)) + ")", false;
        VkBindBufferMemoryInfo bind{VK_STRUCTURE_TYPE_BIND_BUFFER_MEMORY_INFO};
        bind.buffer = r.buf[k], bind.memory = r.mem[k];
        F.bindBufferMemory2(dev, 1, &bind);
        VkBufferDeviceAddressInfo bai{VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO};
        bai.buffer = r.buf[k];
        r.addr[k] = F.bufferAddress(dev, &bai);
        if (!r.addr[k])
            return why = "no buffer address", false;
    }
    VkResult vr;
    VkPushConstantRange range{VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(Push)};
    VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    li.pushConstantRangeCount = 1, li.pPushConstantRanges = &range;
    vr = F.createLayout(dev, &li, nullptr, &r.layout);
    VkShaderCreateInfoEXT si[2] = {{VK_STRUCTURE_TYPE_SHADER_CREATE_INFO_EXT}, {VK_STRUCTURE_TYPE_SHADER_CREATE_INFO_EXT}};
    for (int i = 0; i < 2; ++i) {
        si[i].flags = VK_SHADER_CREATE_LINK_STAGE_BIT_EXT;
        si[i].stage = i ? VK_SHADER_STAGE_FRAGMENT_BIT : VK_SHADER_STAGE_VERTEX_BIT;
        si[i].nextStage = i ? 0 : VK_SHADER_STAGE_FRAGMENT_BIT;
        si[i].codeType = VK_SHADER_CODE_TYPE_SPIRV_EXT;
        si[i].codeSize = i ? sizeof kPvChamsFs : sizeof kPvChamsVs;
        si[i].pCode = i ? static_cast<const void*>(kPvChamsFs) : static_cast<const void*>(kPvChamsVs);
        si[i].pName = "main";
        si[i].pushConstantRangeCount = 1, si[i].pPushConstantRanges = &range;
    }
    VkResult sr = vr == VK_SUCCESS ? F.createShaders(dev, 2, si, nullptr, r.shaders) : vr;
    if (sr == VK_SUCCESS) {
        si[0].codeSize = sizeof kPvSpotVs, si[0].pCode = kPvSpotVs;
        si[1].codeSize = sizeof kPvSpotFs, si[1].pCode = kPvSpotFs;
        sr = F.createShaders(dev, 2, si, nullptr, r.spot);
    }
    VkPushConstantRange crange{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(ResolvePush)};
    VkPipelineLayoutCreateInfo cli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    cli.pushConstantRangeCount = 1, cli.pPushConstantRanges = &crange;
    if (sr == VK_SUCCESS)
        sr = F.createLayout(dev, &cli, nullptr, &r.resolveLayout);
    if (sr == VK_SUCCESS) {
        VkShaderCreateInfoEXT ci{VK_STRUCTURE_TYPE_SHADER_CREATE_INFO_EXT};
        ci.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        ci.codeType = VK_SHADER_CODE_TYPE_SPIRV_EXT;
        ci.codeSize = sizeof kPvResolveCs, ci.pCode = kPvResolveCs, ci.pName = "main";
        ci.pushConstantRangeCount = 1, ci.pPushConstantRanges = &crange;
        sr = F.createShaders(dev, 1, &ci, nullptr, &r.resolve);
    }
    if (vr != VK_SUCCESS || sr != VK_SUCCESS)
        return why = "pipeline layout / shaders failed (" + std::to_string(int(vr)) + ", " + std::to_string(int(sr)) + ")", false;
    LOG_I("vk: chams buffers %d x %ux%u, shaders made", kRing, w, h);
    return r.ok = true;
}

// g_res fits masks of this size, made or changed if needed (g_resMu held). The game's resolution can change while it runs;
// a mask of another size that only turns up in between doesn't count, so the size in use must have been gone for a moment.
bool UseRes(VkDevice dev, uint32_t w, uint32_t h, bool scene, bool make) {
    constexpr int64_t kGoneMs = 300, kFreeMs = 5000, kRetryMs = 10000;
    const int64_t now = NowMs();
    // The output's command buffer is recorded anew for every frame, so 5 s later the card is long done with the old ones.
    std::erase_if(g_oldRes, [&](Res& o) {
        if (o.scene || now - o.usedMs < kFreeMs)
            return false;
        if (o.dev == dev)  // of a device that is gone: nothing left to free
            LOG_I("vk: chams buffers of %ux%u freed", o.w, o.h), FreeRes(o), g_noRes = Res{};  // room again
        return true;
    });
    auto fits = [&](const Res& r) { return r.dev == dev && r.w == w && r.h == h; };
    if (!g_res.ok || !fits(g_res)) {
        if (!make || (fits(g_noRes) && now - g_noRes.usedMs < kRetryMs) || (g_res.ok && now - g_res.usedMs < kGoneMs))
            return false;
        auto back = std::find_if(g_oldRes.begin(), g_oldRes.end(), fits);
        if (back == g_oldRes.end() && g_oldRes.size() >= 2)
            return false;  // changed again and again: wait until an old one is freed (~90 MB each at 2560x1440)
        Res next;
        std::string why;
        if (back != g_oldRes.end()) {
            next = *back;
            g_oldRes.erase(back);
        } else if (!MakeRes(next, dev, w, h, why)) {
            if (!fits(g_noRes))
                LOG_W("vk: chams UNAVAILABLE at %ux%u: %s", w, h, why.c_str());
            FreeRes(next);
            g_noRes.dev = dev, g_noRes.w = w, g_noRes.h = h, g_noRes.usedMs = now;
            return false;
        }
        if (g_res.ok)
            g_oldRes.push_back(g_res);
        static uint32_t gen = 0;
        g_res = next, g_res.gen = ++gen, g_res.copiedMs = 0;
        g_sinceShown.store(0, std::memory_order_relaxed);
    }
    g_res.usedMs = now, g_res.scene |= scene;
    return true;
}

void FullBarrier(VkCommandBuffer cb) {
    VkMemoryBarrier2 mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    mb.srcStageMask = mb.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    mb.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
    VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dep.memoryBarrierCount = 1, dep.pMemoryBarriers = &mb;
    F.barrier2(cb, &dep);
}
// Everything a draw of ours needs set (shader objects: all of it is dynamic state), blending straight alpha, RGB only.
void SetDrawState(VkCommandBuffer cb, const View& out, const VkShaderEXT pair[2]) {
    const VkShaderStageFlagBits stages[] = {VK_SHADER_STAGE_VERTEX_BIT, VK_SHADER_STAGE_FRAGMENT_BIT,
                                            VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT, VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT,
                                            VK_SHADER_STAGE_GEOMETRY_BIT, VK_SHADER_STAGE_TASK_BIT_EXT, VK_SHADER_STAGE_MESH_BIT_EXT};
    const VkShaderEXT bound[] = {pair[0], pair[1], VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE};
    F.bindShaders(cb, 7, stages, bound);
    VkViewport vp{0, 0, float(out.w), float(out.h), 0, 1};
    VkRect2D sc{{0, 0}, {out.w, out.h}};
    F.viewport(cb, 1, &vp), F.scissor(cb, 1, &sc);
    F.discard(cb, VK_FALSE), F.polygonMode(cb, VK_POLYGON_MODE_FILL), F.samples(cb, VK_SAMPLE_COUNT_1_BIT);
    const VkSampleMask all = ~0u;
    F.sampleMask(cb, VK_SAMPLE_COUNT_1_BIT, &all);
    F.alphaToCoverage(cb, VK_FALSE), F.alphaToOne(cb, VK_FALSE);
    F.cull(cb, VK_CULL_MODE_NONE), F.frontFace(cb, VK_FRONT_FACE_COUNTER_CLOCKWISE);
    F.depthTest(cb, VK_FALSE), F.depthWrite(cb, VK_FALSE), F.depthBounds(cb, VK_FALSE), F.depthBias(cb, VK_FALSE);
    F.stencil(cb, VK_FALSE);
    F.topology(cb, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST), F.restart(cb, VK_FALSE);
    F.vertexInput(cb, 0, nullptr, 0, nullptr);
    F.logicOp(cb, VK_FALSE), F.depthClamp(cb, VK_FALSE), F.depthClip(cb, VK_TRUE);
    F.conservative(cb, VK_CONSERVATIVE_RASTERIZATION_MODE_DISABLED_EXT), F.lineWidth(cb, 1.0f);
    const VkBool32 blend = VK_TRUE;
    F.blendEnable(cb, 0, 1, &blend);
    VkColorBlendEquationEXT eq{VK_BLEND_FACTOR_SRC_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, VK_BLEND_OP_ADD,
                               VK_BLEND_FACTOR_ZERO,      VK_BLEND_FACTOR_ONE,                 VK_BLEND_OP_ADD};
    F.blendEquation(cb, 0, 1, &eq);
    const VkColorComponentFlags rgb = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT;
    F.writeMask(cb, 0, 1, &rgb);
}

// ------------------------------------------------------------------ hooks
std::atomic<int> g_inside{0};
struct Inside {
    Inside() { g_inside.fetch_add(1); }
    ~Inside() { g_inside.fetch_sub(1, std::memory_order_release); }
};

// Which passes' results are copied (pv_chams mode): 0 every write into a mask image, 1 bodies passes only, 2 bodies +
// the ones with depth (hair), 3 only the later full-screen ones without depth (the game's resolve?).
// 4: as 3, but copied in the output command buffer right before our pass (GPU order = this frame's mask). Copies in
// the scene's buffers were picked by CPU recording order: when the next frame's scene was recorded before this frame's
// output, the slot read had not been written yet on the card (a mask 4 copies old: jumps, lag; owner 2026-12-19 21:xx).
std::atomic<int> g_mode{4};
std::atomic<uint64_t> g_kindCopies[3], g_lastKind[3], g_perShown[6];
std::atomic<int> g_kindNow{-1};

struct CbState {
    int kind = -1;                    // of the last pass into it
    VkImage bodies = VK_NULL_HANDLE;  // drew bodies into it, not copied since
    uint32_t bw = 0, bh = 0;
    View out;  // the output pass's target
};
std::mutex g_cbMu;
std::unordered_map<VkCommandBuffer, CbState> g_cbs;
VkImage g_maskImages[4] = {};  // images bodies were drawn into: later passes into them (the game's resolve) count too
std::atomic<int> g_cbCount{0};
std::atomic<bool> g_on{false};
std::atomic<int64_t> g_lastCopyMs{0};
std::atomic<uint32_t> g_newest{0};  // copies made; the newest is in buffer g_newest % kRing
std::atomic<int> g_frames{1};       // raw masks averaged (pv_chams avg; trails behind moving people: off)
std::atomic<int> g_keep{60};        // resolve: history weight in percent (pv_chams keep; 0 = off)
uint32_t g_resolves = 0;            // resolved masks made (output command buffer thread only)
uint32_t g_resolvedFrom = ~0u;      // g_newest of the last resolve
uint32_t g_resolvedGen = 0;         // Res::gen the two above are of
int64_t g_resolveMs = 0;
std::atomic<uint64_t> g_copies{0}, g_draws{0};

// Mode 4: the scene only names the image; Colour copies it.
struct Late {
    VkImage image = VK_NULL_HANDLE;
    uint32_t w = 0, h = 0;
    int kind = -1;
    int64_t ms = 0;
};
std::mutex g_lateMu;
Late g_late;

bool CopyNow(VkCommandBuffer cb, VkImage image, uint32_t w, uint32_t h, int kind, bool scene);  // false: nothing copied
void Copy(VkCommandBuffer cb, VkImage image, uint32_t w, uint32_t h, int kind) {
    if (g_mode.load(std::memory_order_relaxed) == 4) {
        std::lock_guard lk(g_lateMu);
        g_late = Late{image, w, h, kind, NowMs()};
        return;
    }
    CopyNow(cb, image, w, h, kind, true);
}

bool CopyNow(VkCommandBuffer cb, VkImage image, uint32_t w, uint32_t h, int kind, bool scene) {
    std::lock_guard lk(g_resMu);  // to the end: the copy goes into the resources it was made for
    if (!UseRes(At<VkDevice>(cb, kDevice), w, h, scene, g_on.load(std::memory_order_relaxed)))
        return false;
    FullBarrier(cb);  // the bodies' writes before our read
    const uint32_t slot = g_newest.fetch_add(1, std::memory_order_relaxed) + 1;  // newest = slot % kRing
    VkDeviceMemoryImageCopyKHR region{VK_STRUCTURE_TYPE_DEVICE_MEMORY_IMAGE_COPY_KHR};
    region.addressRange = {g_res.addr[slot % kRing], VkDeviceSize(w) * h * 4};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
    region.imageExtent = {w, h, 1};
    VkCopyDeviceMemoryImageInfoKHR info{VK_STRUCTURE_TYPE_COPY_DEVICE_MEMORY_IMAGE_INFO_KHR};
    info.image = image, info.regionCount = 1, info.pRegions = &region;
    F.copyImageToMemory(cb, &info);
    FullBarrier(cb);  // and our read before whatever the game writes there next
    g_res.copiedMs = NowMs();
    g_lastCopyMs.store(g_res.copiedMs, std::memory_order_relaxed);
    if (kind >= 0 && kind < 3)
        g_kindCopies[kind].fetch_add(1, std::memory_order_relaxed);
    g_kindNow.store(kind, std::memory_order_relaxed);
    g_sinceShown.fetch_add(1, std::memory_order_relaxed);
    if (g_copies.fetch_add(1, std::memory_order_relaxed) == 0)
        LOG_I("vk: first mask copy recorded (%ux%u)", w, h);
    return true;
}

uint32_t Pack(const float c[3]) {
    auto b = [](float v) { return uint32_t(std::clamp(v, 0.0f, 1.0f) * 255 + 0.5f); };
    return b(c[0]) | b(c[1]) << 8 | b(c[2]) << 16 | 0xFFu << 24;
}

void Colour(VkCommandBuffer cb, const View& out) {
    const bool late4 = g_mode.load(std::memory_order_relaxed) == 4;
    if (late4) {
        Late late;
        {
            std::lock_guard lk(g_lateMu);
            late = g_late;
        }
        // Only an image the scene named in the last 250 ms (still alive: a resize / character switch makes new ones)
        if (!late.image || NowMs() - late.ms > 250)
            return;
        g_sinceShown.store(0, std::memory_order_relaxed);
        if (!CopyNow(cb, late.image, late.w, late.h, late.kind, false))
            return;  // the mask we have is an older one, of another size
    }
    Res r;
    {
        std::lock_guard lk(g_resMu);
        // Only a mask that was copied just now: after a size change there may be none for a moment (UseRes)
        if (!g_res.ok || g_res.dev != At<VkDevice>(cb, kDevice) || NowMs() - g_res.copiedMs > (late4 ? 250 : 1000))
            return;
        g_res.usedMs = NowMs();
        r = g_res;
    }
    if (r.gen != g_resolvedGen)
        g_resolvedGen = r.gen, g_resolves = 0, g_resolvedFrom = ~0u;
    const features::ChamLook l = features::GetChamLook();
    // Weak spots of the camera the picture is from (features::g_spotCam; pv_chams cam), into our buffer
    static features::ChamSpot spots[kMaxSpots];
    const int set = features::g_spotCam.load(std::memory_order_relaxed) * features::kSpotShifts + features::kSpotUsual;
    const size_t nspots = l.spots > 0 ? features::CopySpots(set, spots, kMaxSpots) : 0;
    if (nspots)
        F.updateBuffer(cb, r.buf[kSpotBuf], 0, nspots * sizeof *spots, spots);
    FullBarrier(cb);  // our copy before our read
    const uint32_t newest = g_newest.load(std::memory_order_relaxed);
    // The copies since the last shown frame are one frame's passes (2-3): combined, else parts flash (owner 20:15)
    const uint32_t passes = uint32_t(std::clamp(g_sinceShown.load(std::memory_order_relaxed), 1, kRing));
    const int keep = std::clamp(g_keep.load(std::memory_order_relaxed), 0, 95);
    VkDeviceAddress shown = r.addr[newest % kRing];
    if (keep > 0) {
        // Steady the mask: blend the newest copy with the last resolved one, history clamped to the copy's
        // neighbourhood (resolve.glsl). Only when a new copy came in; else the last result is shown again.
        if (newest != g_resolvedFrom) {
            const bool fresh = g_resolves == 0 || NowMs() - g_resolveMs > 500;
            ResolvePush rp{};
            for (int k = 0; k < kRing; ++k)
                rp.cur[k] = r.addr[(newest - k) % kRing];
            rp.prev = r.addr[kRing + ((g_resolves + 1) & 1)], rp.outp = r.addr[kRing + (g_resolves & 1)];
            rp.w = r.w, rp.h = r.h, rp.n = passes, rp.keep = keep / 100.0f, rp.fresh = fresh ? 1u : 0u;
            const VkShaderStageFlagBits cs = VK_SHADER_STAGE_COMPUTE_BIT;
            F.bindShaders(cb, 1, &cs, &r.resolve);
            F.pushConstants(cb, r.resolveLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof rp, &rp);
            F.dispatch(cb, (r.w + 7) / 8, (r.h + 7) / 8, 1);
            FullBarrier(cb);
            g_resolvedFrom = newest, g_resolveMs = NowMs();
            ++g_resolves;
        }
        shown = r.addr[kRing + ((g_resolves + 1) & 1)];  // the one written last
    }
    VkRenderingAttachmentInfo att{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    att.imageView = out.view, att.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    att.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
    ri.renderArea = {{0, 0}, {out.w, out.h}};
    ri.layerCount = 1, ri.colorAttachmentCount = 1, ri.pColorAttachments = &att;
    F.beginRendering(cb, &ri);
    SetDrawState(cb, out, r.shaders);
    Push p{};
    for (int k = 0; k < kRing; ++k)
        p.mask[k] = r.addr[(newest - k) % kRing];
    p.frames = std::min<uint32_t>(passes, uint32_t(std::max<uint64_t>(1, g_copies.load())));
    if (keep > 0)
        p.mask[0] = shown, p.frames = 1;
    p.w = r.w, p.h = r.h, p.sx = float(r.w) / float(out.w), p.sy = float(r.h) / float(out.h);
    p.fill = l.fill, p.edge = l.edge, p.edgeAlpha = l.edgeAlpha, p.glow = l.glow, p.glowSize = l.glowSize;
    p.bySight = l.bySight ? 1.0f : 0.0f;
    p.other = Pack(l.other), p.threat = Pack(l.threat), p.hostile = Pack(l.hostile), p.downed = Pack(l.downed);
    p.sight = Pack(l.seen), p.cover = Pack(l.hidden);
    F.pushConstants(cb, r.layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof p, &p);
    F.draw(cb, 3, 1, 0, 0);
    if (nspots) {
        p.spots = r.addr[kSpotBuf], p.count = uint32_t(nspots), p.bright = l.spots;
        const VkShaderStageFlagBits two[] = {VK_SHADER_STAGE_VERTEX_BIT, VK_SHADER_STAGE_FRAGMENT_BIT};
        F.bindShaders(cb, 2, two, r.spot);
        F.topology(cb, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP);
        F.pushConstants(cb, r.layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof p, &p);
        F.draw(cb, 4, uint32_t(nspots), 0, 0);
    }
    F.endRendering(cb);
    g_perShown[std::min(g_sinceShown.exchange(0, std::memory_order_relaxed), 5)].fetch_add(1, std::memory_order_relaxed);
    if (int k = g_kindNow.load(std::memory_order_relaxed); k >= 0 && k < 3)
        g_lastKind[k].fetch_add(1, std::memory_order_relaxed);
    if (g_draws.fetch_add(1, std::memory_order_relaxed) == 0)
        LOG_I("vk: first chams pass recorded on the output (%ux%u)", out.w, out.h);
}

void NotePass(VkCommandBuffer cb, const VkRenderingInfo* info) {
    const bool chams = g_on.load(std::memory_order_relaxed);
    if (chams && info && info->colorAttachmentCount && LayoutOk(cb)) {
        View a;
        if (ReadView(info->pColorAttachments[0].imageView, a)) {
            View b;
            bool bodies = chams && info->colorAttachmentCount == 2 && a.format == VK_FORMAT_R8G8B8A8_UNORM && info->pDepthAttachment &&
                          ReadView(info->pColorAttachments[1].imageView, b) && b.format == VK_FORMAT_R8G8_UNORM;
            bool output = info->colorAttachmentCount == 1 && a.format == VK_FORMAT_B8G8R8A8_UNORM &&
                          !(info->pDepthAttachment && info->pDepthAttachment->imageView) &&
                          info->pColorAttachments[0].imageLayout == VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            bool known = false;
            if (chams && !bodies && !output && a.format == VK_FORMAT_R8G8B8A8_UNORM) {
                std::lock_guard lk(g_cbMu);
                known = std::find(std::begin(g_maskImages), std::end(g_maskImages), a.image) != std::end(g_maskImages);
            }
            if (bodies || output || known) {
                std::lock_guard lk(g_cbMu);
                if (bodies && std::find(std::begin(g_maskImages), std::end(g_maskImages), a.image) == std::end(g_maskImages)) {
                    static int next = 0;
                    g_maskImages[next++ % 4] = a.image;
                }
                auto [it, made] = g_cbs.try_emplace(cb);
                if (made)
                    g_cbCount.fetch_add(1, std::memory_order_relaxed);
                const int kind = bodies ? 0 : info->pDepthAttachment && info->pDepthAttachment->imageView ? 1 : 2;
                const int mode = g_mode.load(std::memory_order_relaxed);
                const bool take = mode == 0 || (mode == 1 && kind == 0) || (mode == 2 && kind <= 1) || (mode >= 3 && kind == 2);
                if ((bodies || known) && take)  // copied after the last pass of the frame that writes it
                    it->second.bodies = a.image, it->second.bw = a.w, it->second.bh = a.h, it->second.kind = kind;
                else
                    it->second.out = a;
            }
        }
    }
}

void VKAPI_CALL BeginRendering(VkCommandBuffer cb, const VkRenderingInfo* info) {
    Inside in;
    core::Guard("chams: pass", [&] { NotePass(cb, info); });
    F.beginRendering(cb, info);
}

void VKAPI_CALL Barrier2(VkCommandBuffer cb, const VkDependencyInfo* dep) {
    Inside in;
    VkImage copyFrom = VK_NULL_HANDLE;
    uint32_t w = 0, h = 0;
    int kind = -1;
    if (g_cbCount.load(std::memory_order_relaxed) && dep && dep->imageMemoryBarrierCount) {
        View out;
        {
            std::lock_guard lk(g_cbMu);
            auto it = g_cbs.find(cb);
            if (it != g_cbs.end())
                for (uint32_t i = 0; i < dep->imageMemoryBarrierCount; ++i) {
                    const auto& b = dep->pImageMemoryBarriers[i];
                    if (it->second.bodies && b.image == it->second.bodies)
                        copyFrom = it->second.bodies, w = it->second.bw, h = it->second.bh, kind = it->second.kind,
                        it->second.bodies = VK_NULL_HANDLE;
                    if (it->second.out.image && b.image == it->second.out.image && b.newLayout == VK_IMAGE_LAYOUT_PRESENT_SRC_KHR)
                        out = it->second.out, it->second.out = View{};
                }
        }
        if (out.view && g_on.load(std::memory_order_relaxed))
            core::Guard("chams: colour", [&] { Colour(cb, out); });  // before the output turns into a picture to present
    }
    F.barrier2(cb, dep);
    if (copyFrom && g_on.load(std::memory_order_relaxed))
        core::Guard("chams: copy", [&] { Copy(cb, copyFrom, w, h, kind); });  // copied as the game finishes writing it
}

VkResult VKAPI_CALL EndCb(VkCommandBuffer cb) {
    Inside in;
    if (g_cbCount.load(std::memory_order_relaxed)) {
        CbState st;
        bool had = false;
        {
            std::lock_guard lk(g_cbMu);
            auto it = g_cbs.find(cb);
            if (it != g_cbs.end()) {
                st = it->second, had = true;
                g_cbs.erase(it);
                g_cbCount.fetch_sub(1, std::memory_order_relaxed);
            }
        }
        if (had && st.bodies && g_on.load(std::memory_order_relaxed))
            core::Guard("chams: copy", [&] { Copy(cb, st.bodies, st.bw, st.bh, st.kind); });
    }
    return F.endCb(cb);
}

// ------------------------------------------------------------------ the table
struct Slot {
    const char* radv;
    void* ours;
};
const Slot kSlots[] = {
    {"radv_CmdBeginRendering", reinterpret_cast<void*>(&BeginRendering)},
    {"radv_CmdPipelineBarrier2", reinterpret_cast<void*>(&Barrier2)},
    {"radv_EndCommandBuffer", reinterpret_cast<void*>(&EndCb)},
};
constexpr const char* kAnchor = "radv_CmdBindShadersEXT";
constexpr size_t kSpan = 0x400;  // the table is 95 entries; the slots are well within this of the anchor
struct Swapped {
    uintptr_t *at, orig, ours;
};
std::vector<Swapped> g_swapped;
std::mutex g_hookMu;
bool g_ready = false, g_failed = false;
bool g_stopped = false;  // the core is going: never hook again (its script tick may still ask)

bool Prepare(std::string& why) {
    std::vector<Lib> libs;
    dl_iterate_phdr(OnPhdr, &libs);
    const Lib* radv = nullptr;
    for (const Lib& l : libs)
        if (l.path.ends_with("/libvulkan_radeon.so"))
            radv = &l;
    if (!radv)
        return why = "RADV not loaded", false;
    if (!Symbols(*radv, g_sym, why) || !LoadFns(why))
        return false;
    for (const Slot& s : kSlots)
        if (!g_sym.count(s.radv))
            return why = std::string("RADV lacks ") + s.radv, false;
    return g_sym.count(kAnchor) || (why = std::string("RADV lacks ") + kAnchor, false);
}

bool Hook(std::string& why) {
    std::vector<Lib> libs;
    dl_iterate_phdr(OnPhdr, &libs);
    const Lib& exe = libs.front();
    const uintptr_t anchor = g_sym[kAnchor];
    std::vector<uintptr_t*> tables;
    for (auto [a, b] : exe.rw)
        for (uintptr_t p = (a + 7) & ~uintptr_t(7); p + 8 <= b; p += 8) {
            if (*reinterpret_cast<uintptr_t*>(p) != anchor)
                continue;
            bool all = true;
            for (const Slot& s : kSlots) {
                bool near = false;
                for (uintptr_t q = std::max(a, p - kSpan); q + 8 <= std::min(b, p + kSpan) && !near; q += 8)
                    near = *reinterpret_cast<uintptr_t*>(q) == g_sym[s.radv];
                all &= near;
            }
            if (all)
                tables.push_back(reinterpret_cast<uintptr_t*>(p));
        }
    if (tables.empty() || tables.size() > 4)
        return why = "found " + std::to_string(tables.size()) + " function tables, want 1 to 4", false;
    for (uintptr_t* table : tables)
        for (const Slot& s : kSlots) {
            uintptr_t* at = nullptr;  // the nearest one to this table's anchor
            for (ptrdiff_t d = 0; d < ptrdiff_t(kSpan / 8) && !at; ++d)
                for (uintptr_t* q : {table + d, table - d})
                    if (!at && *q == g_sym[s.radv])
                        at = q;
            g_swapped.push_back({at, *at, reinterpret_cast<uintptr_t>(s.ours)});
            __atomic_store_n(at, reinterpret_cast<uintptr_t>(s.ours), __ATOMIC_RELEASE);
            if (__atomic_load_n(at, __ATOMIC_ACQUIRE) != reinterpret_cast<uintptr_t>(s.ours))
                return why = std::string("entry ") + s.radv + " did not take", false;
        }
    LOG_I("vk: %zu entries swapped in %zu function table(s)", g_swapped.size(), tables.size());
    return true;
}

void Unhook() {
    if (g_swapped.empty())
        return;
    g_on = false;
    for (auto [at, orig, ours] : g_swapped) {
        uintptr_t was = ours;
        if (__atomic_compare_exchange_n(at, &was, orig, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST))  // before the counter is read, as in hooks.cpp
            continue;
        LOG_W("vk: another mod changed a table entry after us%s", SKYLINE_DEV ? ": put back anyway, this core is unloaded" : ", left as it is");
#if SKYLINE_DEV
        __atomic_store_n(at, orig, __ATOMIC_SEQ_CST);
#endif
    }
    g_swapped.clear();
    for (int i = 0; i < 200 && g_inside.load(); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    if (int n = g_inside.load())
        LOG_W("vk: %d calls still inside after unhooking", n);
    {
        std::lock_guard lk(g_cbMu);
        g_cbs.clear();
        g_cbCount = 0;
        std::fill(std::begin(g_maskImages), std::end(g_maskImages), VK_NULL_HANDLE);
    }
    LOG_I("vk: function tables restored (%llu mask copies, %llu chams passes)", (unsigned long long)g_copies.load(),
          (unsigned long long)g_draws.load());
}

}  // namespace

// The hooks go in once and stay until the core unloads.
bool EnsureHooked() {
    std::lock_guard lk(g_hookMu);
    if (g_stopped || g_failed)
        return false;
    if (!g_swapped.empty())
        return true;
    std::string why;
    if (!g_ready) {
        if (!Prepare(why)) {
            g_failed = true;
            LOG_W("vk: chams UNAVAILABLE: %s", why.c_str());
            return false;
        }
        g_ready = true;
    }
    static int64_t retryAt = 0;
    if (NowMs() < retryAt)
        return false;
    if (!Hook(why)) {
        Unhook();
        if (why.starts_with("found 0 ")) {  // PengVIn has not made its device yet
            retryAt = NowMs() + 5000;
            return false;
        }
        g_failed = true;
        LOG_W("vk: chams UNAVAILABLE: %s", why.c_str());
        return false;
    }
    return true;
}

void Chams(bool on) {
    if (on == g_on.load())
        return;
    if (!on) {
        g_on = false;
        return;
    }
    if (EnsureHooked())
        g_on = true;
}

// MCP pv_chams: mode >= 0 sets it; returns the counts since the last call.
uint64_t MaskAge() { return g_on.load() && NowMs() - g_lastCopyMs.load(std::memory_order_relaxed) < 250 ? 0 : ~0ull; }

std::string Tool(int mode, int frames, int keep, int cam) {
    if (cam >= 0 && cam < features::kSpotCams)
        features::g_spotCam = cam;
    if (keep >= 0 && keep <= 95)
        g_keep = keep;
    if (mode >= 0 && mode <= 4)
        g_mode = mode;
    if (frames >= 1 && frames <= kRing)
        g_frames = frames;
    auto take = [](std::atomic<uint64_t>& a) { return std::to_string(a.exchange(0)); };
    std::string s = "mode " + std::to_string(g_mode.load()) + ", averaging " + std::to_string(g_frames.load()) + ", keep " + std::to_string(g_keep.load()) + "%, spot camera " + std::to_string(features::g_spotCam.load()) + "; copies by kind (bodies, with depth, without): " +
                    take(g_kindCopies[0]) + " " + take(g_kindCopies[1]) + " " + take(g_kindCopies[2]) +
                    "; shown frames by copies since the last (0..5+):";
    for (auto& n : g_perShown)
        s += " " + take(n);
    s += "; kind of the newest copy when shown:";
    for (auto& n : g_lastKind)
        s += " " + take(n);
    return s;
}

void Stop() {
    std::lock_guard lk(g_hookMu);
    g_stopped = true;
    Unhook();
    // Our buffers and shaders are not freed here: command buffers PengVIn recorded with our copy and pass may still be
    // submitted later (it can reuse batches; not seen to happen, a precaution). ~56 MB of card memory per core reload.
    if (g_res.ok)
        LOG_I("vk: chams buffer and shaders kept (still referenced by recorded frames)");
}

}  // namespace vk
