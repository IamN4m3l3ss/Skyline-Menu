// Chams on PengVIn (dev core so far): the game's entity mask, copied on the card and coloured over the output picture.
//
// PengVIn draws the title through function tables in its own writable data (pengvin-gpu d3d12x/backend.rs VkFns in the
// static BACKEND; tools/re/pv_vktable.py). Its RADV build keeps its symbols, so each entry is found by the RADV function
// it holds, not by an offset, and RADV's other functions are called the same way PengVIn calls them: directly. Three
// entries are swapped while chams are on and put back when they go off or the core unloads.
//
// What the census found (2026-12-19, docs/experiments/pengvin-census): the bodies are drawn into a 2560x1440 RGBA8 + RG8
// pair (+ depth) a few times a frame, all in the GENERAL layout; when they are done the game's barrier on the RGBA8 image
// turns colour writes into shader reads. PengVIn's last command buffer of a frame draws the output (BGRA8, no depth) in
// one pass, then turns that image to PRESENT_SRC and ends. So:
// - copy: in a command buffer that drew bodies, at the first barrier on that image (or at its end), the image is copied
//   into a buffer of ours (vkCmdCopyImageToMemoryKHR, RADV saves and restores its own state for it);
// - colour: in the output command buffer, just before its PRESENT_SRC barrier, one full-screen pass of ours with our own
//   shader objects (chams.glsl reads the buffer by address: no descriptors). Nothing of PengVIn's follows in that
//   command buffer, so the state we set there disturbs nothing.
#include "core/core.h"
#include "features/chams.h"
#include "render/gpu.h"

#include <imgui.h>

#if SKYLINE_MCP
#include "pengvin/chams_spv.h"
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

namespace pvk {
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

struct View {
    VkImageView view = VK_NULL_HANDLE;
    VkImage image = VK_NULL_HANDLE;
    VkFormat format = VK_FORMAT_UNDEFINED;
    uint32_t w = 0, h = 0;
};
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
    bool ok = false, failed = false;
} g_res;
std::mutex g_resMu;

bool MakeRes(VkDevice dev, uint32_t w, uint32_t h, std::string& why) {
    Res r;
    r.dev = dev, r.w = w, r.h = h;
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size = VkDeviceSize(w) * h * 4;
    bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    for (int k = 0; k <= kBufs; ++k) {
        bi.size = k == kSpotBuf ? kMaxSpots * 16 : VkDeviceSize(w) * h * 4;
        if (F.createBuffer(dev, &bi, nullptr, &r.buf[k]) != VK_SUCCESS)
            return why = "CreateBuffer failed", false;  // (made ones are left: freeing is never done, see Stop)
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
    r.ok = true;
    g_res = r;
    LOG_I("vk: chams buffers %d x %ux%u, shaders made", kRing, w, h);
    return true;
}

[[maybe_unused]] void FreeRes() {
    std::lock_guard lk(g_resMu);
    if (!g_res.ok)
        return;
    for (VkShaderEXT s : g_res.shaders)
        F.destroyShader(g_res.dev, s, nullptr);
    F.destroyLayout(g_res.dev, g_res.layout, nullptr);
    F.destroyShader(g_res.dev, g_res.resolve, nullptr);
    for (VkShaderEXT s : g_res.spot)
        F.destroyShader(g_res.dev, s, nullptr);
    F.destroyLayout(g_res.dev, g_res.resolveLayout, nullptr);
    for (int k = 0; k <= kBufs; ++k)
        F.destroyBuffer(g_res.dev, g_res.buf[k], nullptr), F.freeMemory(g_res.dev, g_res.mem[k], nullptr);
    g_res = Res{};
}

int64_t NowMsEarly() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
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

// ------------------------------------------------------------------ the menu / HUD on the card
// PengVIn rasterises what mods draw on the CPU, triangle by triangle: with the menu open that cost ~half the frame rate
// (owner 2026-12-19, 60 -> 30 fps, our own drawing 0.3 ms). Here the overlay's ImGui draw data is drawn by our own
// shaders (gui.glsl) in the output command buffer, next to chams. Textures are mirrored into card buffers.
struct GuiPush {  // gui.glsl P
    VkDeviceAddress vtx, idx, tex;
    float sx, sy;
    uint32_t tw, th;
};
static_assert(sizeof(GuiPush) == 40);
constexpr int kGuiRing = 3;
constexpr VkDeviceSize kGuiVtxBytes = 4u << 20, kGuiIdxBytes = 2u << 20;

struct Buf {
    VkBuffer buf = VK_NULL_HANDLE;
    VkDeviceMemory mem = VK_NULL_HANDLE;
    VkDeviceAddress addr = 0;
};
bool MakeBuf(VkDevice dev, VkDeviceSize size, Buf& b, std::string& why) {
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size = size;
    bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    if (F.createBuffer(dev, &bi, nullptr, &b.buf) != VK_SUCCESS)
        return why = "CreateBuffer failed", false;
    VkMemoryRequirements req{};
    F.bufferRequirements(dev, b.buf, &req);
    VkMemoryAllocateFlagsInfo flags{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO};
    flags.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &flags};
    ai.allocationSize = req.size;
    ai.memoryTypeIndex = req.memoryTypeBits ? uint32_t(__builtin_ctz(req.memoryTypeBits)) : 0;
    if (VkResult r = F.allocateMemory(dev, &ai, nullptr, &b.mem); r != VK_SUCCESS)
        return why = "AllocateMemory failed (" + std::to_string(int(r)) + ")", false;
    VkBindBufferMemoryInfo bind{VK_STRUCTURE_TYPE_BIND_BUFFER_MEMORY_INFO};
    bind.buffer = b.buf, bind.memory = b.mem;
    F.bindBufferMemory2(dev, 1, &bind);
    VkBufferDeviceAddressInfo bai{VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO};
    bai.buffer = b.buf;
    b.addr = F.bufferAddress(dev, &bai);
    return b.addr || (why = "no buffer address", false);
}

struct GuiRes {
    VkDevice dev = VK_NULL_HANDLE;
    Buf vtx[kGuiRing], idx[kGuiRing];
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkShaderEXT shaders[2] = {};
    bool ok = false, failed = false;
} g_gui;

bool MakeGui(VkDevice dev, std::string& why) {
    GuiRes r;
    r.dev = dev;
    for (int i = 0; i < kGuiRing; ++i)
        if (!MakeBuf(dev, kGuiVtxBytes, r.vtx[i], why) || !MakeBuf(dev, kGuiIdxBytes, r.idx[i], why))
            return false;
    VkPushConstantRange range{VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(GuiPush)};
    VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    li.pushConstantRangeCount = 1, li.pPushConstantRanges = &range;
    VkResult vr = F.createLayout(dev, &li, nullptr, &r.layout);
    VkShaderCreateInfoEXT si[2] = {{VK_STRUCTURE_TYPE_SHADER_CREATE_INFO_EXT}, {VK_STRUCTURE_TYPE_SHADER_CREATE_INFO_EXT}};
    for (int i = 0; i < 2; ++i) {
        si[i].flags = VK_SHADER_CREATE_LINK_STAGE_BIT_EXT;
        si[i].stage = i ? VK_SHADER_STAGE_FRAGMENT_BIT : VK_SHADER_STAGE_VERTEX_BIT;
        si[i].nextStage = i ? 0 : VK_SHADER_STAGE_FRAGMENT_BIT;
        si[i].codeType = VK_SHADER_CODE_TYPE_SPIRV_EXT;
        si[i].codeSize = i ? sizeof kPvGuiFs : sizeof kPvGuiVs;
        si[i].pCode = i ? static_cast<const void*>(kPvGuiFs) : static_cast<const void*>(kPvGuiVs);
        si[i].pName = "main";
        si[i].pushConstantRangeCount = 1, si[i].pPushConstantRanges = &range;
    }
    VkResult sr = vr == VK_SUCCESS ? F.createShaders(dev, 2, si, nullptr, r.shaders) : vr;
    if (sr != VK_SUCCESS)
        return why = "GUI shaders failed (" + std::to_string(int(sr)) + ")", false;
    r.ok = true;
    g_gui = r;
    LOG_I("vk: menu drawing on the card ready (%d x %llu KiB buffers)", kGuiRing, (unsigned long long)((kGuiVtxBytes + kGuiIdxBytes) >> 10));
    return true;
}

// Textures (ImGui's font atlas etc.), keyed by the overlay's texture id; updates queued by the overlay thread.
struct GuiTex {
    Buf b;
    uint32_t w = 0, h = 0;
};
struct TexUpload {
    uint32_t id, w, h, x, y, rw, rh;  // texture size; the rect
    bool destroy = false;
    std::vector<uint8_t> px;           // rw * rh * 4, rows packed
};
std::mutex g_texMu;
std::vector<TexUpload> g_texQueue;
std::unordered_map<uint32_t, GuiTex> g_texs;  // render (output command buffer) thread only

// One frame of the overlay: shapes in one vertex / index array (indices already offset), commands with clip + texture.
struct GuiCmd {
    float clip[4];
    uint32_t tex, first, count;
};
struct GuiFrame {
    std::vector<float> vtx;  // 5 words a vertex (the colour's bits in the 5th)
    std::vector<uint32_t> idx;
    std::vector<GuiCmd> cmds;
    float w = 0, h = 0;
};
std::mutex g_frameMu;
GuiFrame g_guiFrame;            // the newest
std::atomic<int64_t> g_guiSubmitMs{0}, g_guiDrawnMs{0};
std::atomic<bool> g_guiWant{false};
std::atomic<uint64_t> g_guiDraws{0};

void UploadRows(VkCommandBuffer cb, VkBuffer dst, VkDeviceSize at, const uint8_t* src, VkDeviceSize n) {
    for (VkDeviceSize done = 0; done < n;) {  // vkCmdUpdateBuffer: at most 64 KiB, multiples of 4
        const VkDeviceSize k = std::min<VkDeviceSize>(n - done, 65536);
        F.updateBuffer(cb, dst, at + done, k, src + done);
        done += k;
    }
}

void GuiDraw(VkCommandBuffer cb, const View& out) {
    if (!g_guiWant.load(std::memory_order_relaxed) || NowMsEarly() - g_guiSubmitMs.load(std::memory_order_relaxed) > 300)
        return;
    VkDevice dev = At<VkDevice>(cb, kDevice);
    if (!g_gui.ok) {
        if (g_gui.failed)
            return;
        std::string why;
        if (!MakeGui(dev, why)) {
            g_gui.failed = true;
            LOG_W("vk: menu drawing on the card UNAVAILABLE: %s", why.c_str());
            return;
        }
    }
    if (g_gui.dev != dev)
        return;
    // textures first
    std::vector<TexUpload> ups;
    {
        std::lock_guard lk(g_texMu);
        ups.swap(g_texQueue);
    }
    bool uploaded = false;
    for (TexUpload& u : ups) {
        if (u.destroy) {
            g_texs.erase(u.id);  // its buffer is kept: recorded frames may still read it
            continue;
        }
        GuiTex& t = g_texs[u.id];
        if (!t.b.buf || t.w != u.w || t.h != u.h) {
            std::string why;
            t = GuiTex{};
            if (!MakeBuf(dev, VkDeviceSize(u.w) * u.h * 4, t.b, why)) {
                LOG_W("vk: menu texture %u (%ux%u): %s", u.id, u.w, u.h, why.c_str());
                g_texs.erase(u.id);
                continue;
            }
            t.w = u.w, t.h = u.h;
        }
        if (u.x == 0 && u.rw == u.w)  // whole rows: one run
            UploadRows(cb, t.b.buf, VkDeviceSize(u.y) * u.w * 4, u.px.data(), u.px.size());
        else
            for (uint32_t row = 0; row < u.rh; ++row)
                UploadRows(cb, t.b.buf, (VkDeviceSize(u.y + row) * u.w + u.x) * 4, u.px.data() + size_t(row) * u.rw * 4, VkDeviceSize(u.rw) * 4);
        uploaded = true;
    }
    GuiFrame f;
    {
        std::lock_guard lk(g_frameMu);
        f = g_guiFrame;  // copied: the overlay keeps replacing it
    }
    if (f.cmds.empty() || f.vtx.empty()) {
        if (uploaded)
            FullBarrier(cb);
        g_guiDrawnMs.store(NowMsEarly(), std::memory_order_relaxed);
        return;
    }
    const VkDeviceSize vb = f.vtx.size() * 4, ib = f.idx.size() * 4;
    if (vb > kGuiVtxBytes || ib > kGuiIdxBytes) {
        static bool said = false;
        if (!said)
            said = true, LOG_W("vk: menu frame too big for the card buffers (%llu / %llu bytes)", (unsigned long long)vb, (unsigned long long)ib);
        return;
    }
    static uint32_t ring = 0;
    const int slot = int(ring++ % kGuiRing);
    UploadRows(cb, g_gui.vtx[slot].buf, 0, reinterpret_cast<const uint8_t*>(f.vtx.data()), vb);
    UploadRows(cb, g_gui.idx[slot].buf, 0, reinterpret_cast<const uint8_t*>(f.idx.data()), ib);
    FullBarrier(cb);

    VkRenderingAttachmentInfo att{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    att.imageView = out.view, att.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    att.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
    ri.renderArea = {{0, 0}, {out.w, out.h}};
    ri.layerCount = 1, ri.colorAttachmentCount = 1, ri.pColorAttachments = &att;
    F.beginRendering(cb, &ri);
    SetDrawState(cb, out, g_gui.shaders);
    const float sx = out.w / std::max(1.0f, f.w), sy = out.h / std::max(1.0f, f.h);  // the overlay's size -> the output's
    GuiPush p{};
    p.vtx = g_gui.vtx[slot].addr, p.idx = g_gui.idx[slot].addr;
    p.sx = 2.0f / std::max(1.0f, f.w), p.sy = 2.0f / std::max(1.0f, f.h);
    for (const GuiCmd& c : f.cmds) {
        auto it = g_texs.find(c.tex);
        if (it == g_texs.end())
            continue;  // not uploaded yet
        const int32_t x0 = std::clamp(int32_t(c.clip[0] * sx), 0, int32_t(out.w)), y0 = std::clamp(int32_t(c.clip[1] * sy), 0, int32_t(out.h));
        const int32_t x1 = std::clamp(int32_t(std::ceil(c.clip[2] * sx)), 0, int32_t(out.w)),
                      y1 = std::clamp(int32_t(std::ceil(c.clip[3] * sy)), 0, int32_t(out.h));
        if (x1 <= x0 || y1 <= y0)
            continue;
        VkRect2D sc{{x0, y0}, {uint32_t(x1 - x0), uint32_t(y1 - y0)}};
        F.scissor(cb, 1, &sc);
        p.tex = it->second.b.addr, p.tw = it->second.w, p.th = it->second.h;
        F.pushConstants(cb, g_gui.layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof p, &p);
        F.draw(cb, c.count, 1, c.first, 0);
    }
    F.endRendering(cb);
    g_guiDrawnMs.store(NowMsEarly(), std::memory_order_relaxed);
    if (g_guiDraws.fetch_add(1, std::memory_order_relaxed) == 0)
        LOG_I("vk: first menu frame drawn on the card (%zu commands, %zu vertices)", f.cmds.size(), f.vtx.size() / 5);
}

// ------------------------------------------------------------------ hooks
std::atomic<int> g_inside{0};
struct Inside {
    Inside() { g_inside.fetch_add(1, std::memory_order_acquire); }
    ~Inside() { g_inside.fetch_sub(1, std::memory_order_release); }
};

// Which passes' results are copied (pv_chams mode): 0 every write into a mask image, 1 bodies passes only, 2 bodies +
// the ones with depth (hair), 3 only the later full-screen ones without depth (the game's resolve?).
// 4: as 3, but copied in the output command buffer right before our pass (GPU order = this frame's mask). Copies in
// the scene's buffers were picked by CPU recording order: when the next frame's scene was recorded before this frame's
// output, the slot read had not been written yet on the card (a mask 4 copies old: jumps, lag; owner 2026-12-19 21:xx).
std::atomic<int> g_mode{4};
std::atomic<uint64_t> g_kindCopies[3], g_lastKind[3], g_perShown[6];
std::atomic<int> g_sinceShown{0}, g_kindNow{-1};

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
int64_t g_resolveMs = 0;
std::atomic<uint64_t> g_copies{0}, g_draws{0};

int64_t NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// Mode 4: the scene only names the image; Colour copies it.
struct Late {
    VkImage image = VK_NULL_HANDLE;
    uint32_t w = 0, h = 0;
    int kind = -1;
    int64_t ms = 0;
};
std::mutex g_lateMu;
Late g_late;

void CopyNow(VkCommandBuffer cb, VkImage image, uint32_t w, uint32_t h, int kind);
void Copy(VkCommandBuffer cb, VkImage image, uint32_t w, uint32_t h, int kind) {
    if (g_mode.load(std::memory_order_relaxed) == 4) {
        std::lock_guard lk(g_lateMu);
        g_late = Late{image, w, h, kind, NowMs()};
        g_lastCopyMs.store(g_late.ms, std::memory_order_relaxed);
        return;
    }
    CopyNow(cb, image, w, h, kind);
}

void CopyNow(VkCommandBuffer cb, VkImage image, uint32_t w, uint32_t h, int kind) {
    VkDevice dev = At<VkDevice>(cb, kDevice);
    {
        std::lock_guard lk(g_resMu);
        if (!g_res.ok && !g_res.failed && g_on.load(std::memory_order_relaxed)) {
            std::string why;
            if (!MakeRes(dev, w, h, why)) {
                g_res.failed = true;
                LOG_W("vk: chams UNAVAILABLE: %s", why.c_str());
            }
        }
        if (!g_res.ok || g_res.dev != dev || g_res.w != w || g_res.h != h)
            return;
    }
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
    g_lastCopyMs.store(NowMs(), std::memory_order_relaxed);
    if (kind >= 0 && kind < 3)
        g_kindCopies[kind].fetch_add(1, std::memory_order_relaxed);
    g_kindNow.store(kind, std::memory_order_relaxed);
    g_sinceShown.fetch_add(1, std::memory_order_relaxed);
    if (g_copies.fetch_add(1, std::memory_order_relaxed) == 0)
        LOG_I("vk: first mask copy recorded (%ux%u)", w, h);
}

uint32_t Pack(const float c[3]) {
    auto b = [](float v) { return uint32_t(std::clamp(v, 0.0f, 1.0f) * 255 + 0.5f); };
    return b(c[0]) | b(c[1]) << 8 | b(c[2]) << 16 | 0xFFu << 24;
}

void Colour(VkCommandBuffer cb, const View& out) {
    if (g_mode.load(std::memory_order_relaxed) == 4) {
        Late late;
        {
            std::lock_guard lk(g_lateMu);
            late = g_late;
        }
        // Only an image the scene named in the last 250 ms (still alive: a resize / character switch makes new ones)
        if (!late.image || NowMs() - late.ms > 250)
            return;
        g_sinceShown.store(0, std::memory_order_relaxed);
        CopyNow(cb, late.image, late.w, late.h, late.kind);
    }
    Res r;
    {
        std::lock_guard lk(g_resMu);
        r = g_res;
    }
    if (!r.ok || r.dev != At<VkDevice>(cb, kDevice) || NowMs() - g_lastCopyMs.load(std::memory_order_relaxed) > 1000)
        return;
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

void VKAPI_CALL BeginRendering(VkCommandBuffer cb, const VkRenderingInfo* info) {
    Inside in;
    const bool chams = g_on.load(std::memory_order_relaxed), gui = g_guiWant.load(std::memory_order_relaxed);
    if ((chams || gui) && info && info->colorAttachmentCount) {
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
            Colour(cb, out);  // before the output turns into a picture to present
        if (out.view)
            GuiDraw(cb, out);  // the menu over everything
    }
    F.barrier2(cb, dep);
    if (copyFrom && g_on.load(std::memory_order_relaxed))
        Copy(cb, copyFrom, w, h, kind);  // copied as the game finishes writing it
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
            Copy(cb, st.bodies, st.bw, st.bh, st.kind);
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
std::vector<std::pair<uintptr_t*, uintptr_t>> g_swapped;  // entry, what was there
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
            g_swapped.push_back({at, *at});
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
    for (auto [at, orig] : g_swapped)
        __atomic_store_n(at, orig, __ATOMIC_RELEASE);
    g_swapped.clear();
    for (int i = 0; i < 200 && g_inside.load(std::memory_order_acquire); ++i)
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

// The hooks go in once (for chams or the menu) and stay until the core unloads.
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
            LOG_W("vk: chams and menu drawing on the card UNAVAILABLE: %s", why.c_str());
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
        LOG_W("vk: chams and menu drawing on the card UNAVAILABLE: %s", why.c_str());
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

// Overlay thread. Takes this frame's draw data (null = nothing to draw); true = the card drew the overlay within the last
// 0.3 s, so the caller leaves PengVIn's CPU drawing out.
bool GuiSubmit(const ImDrawData* d, float w, float h) {
    if (!EnsureHooked())
        return false;
    g_guiWant = true;
    GuiFrame f;
    f.w = w, f.h = h;
    if (d)
        for (const ImDrawList* list : d->CmdLists) {
            const uint32_t base = uint32_t(f.vtx.size() / 5), first = uint32_t(f.idx.size());
            for (const ImDrawVert& v : list->VtxBuffer) {
                uint32_t col = v.col;
                float c;
                memcpy(&c, &col, 4);
                f.vtx.insert(f.vtx.end(), {v.pos.x, v.pos.y, v.uv.x, v.uv.y, c});
            }
            for (ImDrawIdx i : list->IdxBuffer)
                f.idx.push_back(base + i);
            for (const ImDrawCmd& cmd : list->CmdBuffer) {
                if (cmd.UserCallback || !cmd.ElemCount)
                    continue;
                GuiCmd c{{cmd.ClipRect.x, cmd.ClipRect.y, cmd.ClipRect.z, cmd.ClipRect.w}, uint32_t(cmd.GetTexID()),
                         first + cmd.IdxOffset, cmd.ElemCount};
                // VtxOffset: indices are relative to it
                if (cmd.VtxOffset)
                    for (uint32_t k = 0; k < cmd.ElemCount; ++k)
                        f.idx[first + cmd.IdxOffset + k] += cmd.VtxOffset;
                f.cmds.push_back(c);
            }
        }
    {
        std::lock_guard lk(g_frameMu);
        g_guiFrame = std::move(f);
    }
    g_guiSubmitMs.store(NowMs(), std::memory_order_relaxed);
    return NowMs() - g_guiDrawnMs.load(std::memory_order_relaxed) < 300;
}

// Overlay thread: a texture made, changed (rect) or destroyed.
void GuiTexture(uint32_t id, uint32_t w, uint32_t h, uint32_t x, uint32_t y, uint32_t rw, uint32_t rh, const uint8_t* px,
                size_t pitch, bool destroy) {
    TexUpload u{id, w, h, x, y, rw, rh, destroy, {}};
    if (!destroy) {
        u.px.resize(size_t(rw) * rh * 4);
        for (uint32_t row = 0; row < rh; ++row)
            memcpy(u.px.data() + size_t(row) * rw * 4, px + size_t(row) * pitch, size_t(rw) * 4);
    }
    std::lock_guard lk(g_texMu);
    g_texQueue.push_back(std::move(u));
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
    g_guiWant = false;
    Unhook();
    // Our buffers and shaders are not freed: command buffers PengVIn recorded with our copy and pass may still be
    // submitted later (it can reuse batches; not seen to happen, a precaution). ~56 MB of card memory per core reload.
    if (g_res.ok)
        LOG_I("vk: chams buffer and shaders kept (still referenced by recorded frames)");
}

}  // namespace pvk
#else
namespace pvk {
void Chams(bool) {}
bool GuiSubmit(const ImDrawData*, float, float) { return false; }
void GuiTexture(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, const uint8_t*, size_t, bool) {}
void Stop() {}
std::string Tool(int, int, int, int) { return "dev core only"; }
uint64_t MaskAge() { return ~0ull; }
}  // namespace pvk
#endif
