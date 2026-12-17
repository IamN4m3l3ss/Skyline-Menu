#include "render/overlay.h"

#include "core/core.h"
#include "features/chams.h"
#include "features/features.h"
#include "render/chams_shader.h"
#include "render/gpu.h"
#include "menu/input.h"
#include "menu/menu.h"

#include <windows.h>
#include <bit>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <xinput.h>

#include <imgui.h>
#include <backends/imgui_impl_dx12.h>

#include "fonts/BarlowCondensedBold.h"
#include "fonts/BarlowCondensedSemiBold.h"
#include "fonts/BarlowMedium.h"
#include "fonts/BarlowSemiBold.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <deque>
#include <fstream>
#include <mutex>
#include <cstring>
#include <string>
#include <thread>

namespace overlay {
namespace {

using json = nlohmann::json;

// ------------------------------------------------------------------ state (render state under g_mutex)
std::mutex g_mutex;
bool g_hooked = false;
std::string g_why = "not started";
std::atomic<uint64_t> g_frames{0}, g_drawn{0};

constexpr UINT kMaxBuffers = 8;
constexpr UINT kSrvCount = 32;

struct Frame {
    ID3D12CommandAllocator* allocator = nullptr;
    ID3D12Resource* buffer = nullptr;
    D3D12_CPU_DESCRIPTOR_HANDLE rtv{};
    UINT64 fence = 0;
};

ID3D12Device* g_device = nullptr;
ID3D12CommandQueue* g_queue = nullptr;  // the host's graphics queue (AddRef'd)
ID3D12DescriptorHeap* g_rtvHeap = nullptr;
ID3D12DescriptorHeap* g_srvHeap = nullptr;
UINT g_srvInc = 0;
bool g_srvUsed[kSrvCount] = {};
ID3D12GraphicsCommandList* g_list = nullptr;
ID3D12Fence* g_fence = nullptr;
HANDLE g_fenceEvent = nullptr;
UINT64 g_fenceValue = 0;
Frame g_framesRes[kMaxBuffers];
UINT g_bufferCount = 0;
DXGI_FORMAT g_format = DXGI_FORMAT_UNKNOWN;
void* g_sc = nullptr;  // the swapchain the buffers belong to (not referenced)
UINT g_width = 0, g_height = 0;
bool g_buffersValid = false;
bool g_backendReady = false;
bool g_failed = false;  // a setup step failed: stay off (reason in g_why)
ImGuiContext* g_ctx = nullptr;
double g_lastTime = 0;

void Fail(const std::string& why) {
    g_failed = true;
    g_why = why;
    LOG_E("overlay: %s", why.c_str());
}

void SrvAlloc(ImGui_ImplDX12_InitInfo*, D3D12_CPU_DESCRIPTOR_HANDLE* cpu, D3D12_GPU_DESCRIPTOR_HANDLE* gpu) {
    for (UINT i = 0; i < kSrvCount; i++)
        if (!g_srvUsed[i]) {
            g_srvUsed[i] = true;
            cpu->ptr = g_srvHeap->GetCPUDescriptorHandleForHeapStart().ptr + SIZE_T(i) * g_srvInc;
            gpu->ptr = g_srvHeap->GetGPUDescriptorHandleForHeapStart().ptr + UINT64(i) * g_srvInc;
            return;
        }
    LOG_E("overlay: out of SRV descriptors");
    *cpu = g_srvHeap->GetCPUDescriptorHandleForHeapStart();
    *gpu = g_srvHeap->GetGPUDescriptorHandleForHeapStart();
}

void SrvFree(ImGui_ImplDX12_InitInfo*, D3D12_CPU_DESCRIPTOR_HANDLE cpu, D3D12_GPU_DESCRIPTOR_HANDLE) {
    UINT i = UINT((cpu.ptr - g_srvHeap->GetCPUDescriptorHandleForHeapStart().ptr) / g_srvInc);
    if (i < kSrvCount)
        g_srvUsed[i] = false;
}

void WaitFence(UINT64 v) {
    if (v && g_fence->GetCompletedValue() < v) {
        g_fence->SetEventOnCompletion(v, g_fenceEvent);
        if (WaitForSingleObject(g_fenceEvent, 2000) != WAIT_OBJECT_0)
            LOG_W("overlay: GPU fence %llu not reached after 2 s", (unsigned long long)v);
    }
}

void WaitIdle() {
    if (g_queue && g_fence) {
        g_queue->Signal(g_fence, ++g_fenceValue);
        WaitFence(g_fenceValue);
    }
}

void ReleaseBuffers() {
    for (auto& f : g_framesRes)
        if (f.buffer) {
            f.buffer->Release();
            f.buffer = nullptr;
        }
    g_buffersValid = false;
}

template <class T>
void SafeRelease(T*& p) {
    if (p) {
        p->Release();
        p = nullptr;
    }
}

// ---- chams: the game's entity mask, coloured over the finished picture
ID3D12RootSignature* g_chamsRoot = nullptr;
ID3D12PipelineState* g_chamsPso = nullptr;
ID3D12PipelineState* g_spotPso = nullptr;
ID3D12PipelineState* g_countPso = nullptr;  // counts the spots' pixels on bodies, writes nothing
ID3D12QueryHeap* g_counts = nullptr;        // kSpotCams for each back buffer
ID3D12Resource* g_countBuf = nullptr;       // the same, readable, mapped
const UINT64* g_countMem = nullptr;
bool g_counted[kMaxBuffers] = {};
constexpr UINT kMaxSpots = 20 * features::kSpotsPerPerson;  // a set; kSpotSets sets a frame
ID3D12Resource* g_spotBuf = nullptr;  // kMaxSpots for each back buffer, mapped
features::ChamSpot* g_spotMem = nullptr;
DXGI_FORMAT g_chamsFormat = DXGI_FORMAT_UNKNOWN;
bool g_chamsFailed = false;
struct MaskView {
    ID3D12Resource* tex = nullptr;
    D3D12_GPU_DESCRIPTOR_HANDLE gpu{};
};
MaskView g_maskViews[13];
std::atomic<uint64_t> g_chamsDrawn{0};

#if SKYLINE_DEBUG
// Research: the mask and the spots of one and the same drawn frame (MCP gpu_spots, tools/re/spotcheck.py).
struct Shot {
    std::atomic<int> state{0};  // 0 nothing, 1 asked for, 2 on the GPU, 3 ready
    ID3D12Resource* back = nullptr;
    UINT64 size = 0, fence = 0;
    UINT pitch = 0, width = 0, height = 0, count = 0;
    int cam = 0;  // the one that was drawn
    std::vector<features::ChamSpot> spots;
} g_shot;

void ShotStep(ID3D12Resource* mask, const features::ChamSpot* spots, UINT count) {  // the mask is in COPY_DEST again
    if (g_shot.state == 2 && g_fence->GetCompletedValue() >= g_shot.fence)
        g_shot.state = 3;
    if (g_shot.state != 1 || !count)
        return;
    D3D12_RESOURCE_DESC d = mask->GetDesc();
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};
    UINT64 total = 0;
    g_device->GetCopyableFootprints(&d, 0, 1, 0, &fp, nullptr, nullptr, &total);
    if (g_shot.size != total) {
        if (g_shot.back)
            WaitIdle();
        SafeRelease(g_shot.back);
        D3D12_HEAP_PROPERTIES hp{};
        hp.Type = D3D12_HEAP_TYPE_READBACK;
        D3D12_RESOURCE_DESC rd{};
        rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        rd.Width = total;
        rd.Height = rd.DepthOrArraySize = rd.MipLevels = 1;
        rd.SampleDesc.Count = 1;
        rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        g_shot.size = 0;
        if (FAILED(g_device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                     IID_PPV_ARGS(&g_shot.back))))
            return;
        g_shot.size = total;
    }
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = mask;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
    b.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
    g_list->ResourceBarrier(1, &b);
    D3D12_TEXTURE_COPY_LOCATION to{}, from{};
    to.pResource = g_shot.back, to.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, to.PlacedFootprint = fp;
    from.pResource = mask, from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    g_list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
    std::swap(b.Transition.StateBefore, b.Transition.StateAfter);
    g_list->ResourceBarrier(1, &b);
    g_shot.spots.assign(spots, spots + size_t(count) * features::kSpotSets);
    g_shot.pitch = fp.Footprint.RowPitch, g_shot.width = UINT(d.Width), g_shot.height = d.Height, g_shot.count = count;
    g_shot.cam = features::g_spotCam.load();
    g_shot.fence = g_fenceValue + 1;  // Render signals it right after this list
    g_shot.state = 2;
}
#endif

int SpotSet(int cam) { return cam * features::kSpotShifts + features::kSpotUsual; }

// Which camera's spots lie on the bodies, from the counts this back buffer's last list left (the GPU is done with it).
// Another one takes over after being better for 6 pictures in a row, averaged over about 10.
void PickCamera(UINT frame) {
    static double mean[features::kSpotCams] = {};
    static int streak = 0, rival = -1;
    if (!g_counted[frame] || !g_countMem)
        return;
    g_counted[frame] = false;
    int best = 0;
    for (int c = 0; c < features::kSpotCams; ++c) {
        mean[c] = mean[c] * 0.9 + double(g_countMem[frame * features::kSpotCams + UINT(c)]) * 0.1;
        if (mean[c] > mean[best])
            best = c;
    }
    const int now = features::g_spotCam.load(std::memory_order_relaxed);
    if (best == now || mean[best] < mean[now] * 1.03 + 4) {
        streak = 0;
        return;
    }
    streak = best == rival ? streak + 1 : 1, rival = best;
    if (streak < 6)
        return;
    streak = 0;
    features::g_spotCam.store(best, std::memory_order_relaxed);
#if SKYLINE_DEBUG
    LOG_I("overlay: weak spots: camera %+d -> %+d (pixels on bodies %.0f %.0f %.0f)", now - 1, best - 1, mean[0], mean[1], mean[2]);
#endif
}

// Records the chams into g_list (its target is set already).
void DrawChams(UINT frame) {
    int format = 0;
    gpu::g_screenWidth.store(g_width, std::memory_order_relaxed);
    ID3D12Resource* mask = g_chamsFailed ? nullptr : gpu::MaskTexture(&format);
    if (!mask)
        return;
    if (!g_chamsPso || g_chamsFormat != g_format) {
        if (g_chamsPso)
            WaitIdle();
        SafeRelease(g_chamsPso);
        SafeRelease(g_spotPso);
        SafeRelease(g_countPso);
        D3D12_GRAPHICS_PIPELINE_STATE_DESC p{};
        p.VS = {kChamsVs, sizeof kChamsVs};
        p.PS = {kChamsPs, sizeof kChamsPs};
        D3D12_RENDER_TARGET_BLEND_DESC& b = p.BlendState.RenderTarget[0];
        b.BlendEnable = TRUE;
        b.SrcBlend = D3D12_BLEND_SRC_ALPHA, b.DestBlend = D3D12_BLEND_INV_SRC_ALPHA, b.BlendOp = D3D12_BLEND_OP_ADD;
        b.SrcBlendAlpha = D3D12_BLEND_ZERO, b.DestBlendAlpha = D3D12_BLEND_ONE, b.BlendOpAlpha = D3D12_BLEND_OP_ADD;
        b.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
        p.SampleMask = ~0u;
        p.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        p.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        p.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        p.NumRenderTargets = 1;
        p.RTVFormats[0] = g_format;
        p.SampleDesc.Count = 1;
        HRESULT hr = g_chamsRoot ? S_OK : g_device->CreateRootSignature(0, kChamsVs, sizeof kChamsVs, IID_PPV_ARGS(&g_chamsRoot));
        p.pRootSignature = g_chamsRoot;
        if (SUCCEEDED(hr))
            hr = g_device->CreateGraphicsPipelineState(&p, IID_PPV_ARGS(&g_chamsPso));
        p.VS = {kSpotVs, sizeof kSpotVs};
        p.PS = {kSpotPs, sizeof kSpotPs};
        if (SUCCEEDED(hr))
            hr = g_device->CreateGraphicsPipelineState(&p, IID_PPV_ARGS(&g_spotPso));
        p.PS = {kCountPs, sizeof kCountPs};
        b.RenderTargetWriteMask = 0;
        if (SUCCEEDED(hr))
            hr = g_device->CreateGraphicsPipelineState(&p, IID_PPV_ARGS(&g_countPso));
        if (SUCCEEDED(hr) && !g_countBuf) {
            D3D12_QUERY_HEAP_DESC qd{};
            qd.Type = D3D12_QUERY_HEAP_TYPE_OCCLUSION;
            qd.Count = UINT(features::kSpotCams * kMaxBuffers);
            hr = g_device->CreateQueryHeap(&qd, IID_PPV_ARGS(&g_counts));
            D3D12_HEAP_PROPERTIES hp{};
            hp.Type = D3D12_HEAP_TYPE_READBACK;
            D3D12_RESOURCE_DESC rd{};
            rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
            rd.Width = qd.Count * sizeof(UINT64);
            rd.Height = rd.DepthOrArraySize = rd.MipLevels = 1;
            rd.SampleDesc.Count = 1;
            rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
            if (SUCCEEDED(hr))
                hr = g_device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                       IID_PPV_ARGS(&g_countBuf));
            if (SUCCEEDED(hr))
                hr = g_countBuf->Map(0, nullptr, reinterpret_cast<void**>(const_cast<UINT64**>(&g_countMem)));
        }
        if (SUCCEEDED(hr) && !g_spotBuf) {
            D3D12_HEAP_PROPERTIES hp{};
            hp.Type = D3D12_HEAP_TYPE_UPLOAD;
            D3D12_RESOURCE_DESC rd{};
            rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
            rd.Width = sizeof(features::ChamSpot) * kMaxSpots * features::kSpotSets * std::size(g_framesRes);
            rd.Height = rd.DepthOrArraySize = rd.MipLevels = 1;
            rd.SampleDesc.Count = 1;
            rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
            hr = g_device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                   IID_PPV_ARGS(&g_spotBuf));
            if (SUCCEEDED(hr))
                hr = g_spotBuf->Map(0, nullptr, reinterpret_cast<void**>(&g_spotMem));
        }
        if (FAILED(hr)) {
            LOG_E("overlay: chams unavailable: the shader could not be made (%08lX)", (unsigned long)hr);
            g_chamsFailed = true;
            return;
        }
        g_chamsFormat = g_format;
    }
    auto view = [](ID3D12Resource* tex) -> MaskView* {
        for (MaskView& e : g_maskViews) {
            if (!e.tex) {
                D3D12_CPU_DESCRIPTOR_HANDLE cpu{};
                SrvAlloc(nullptr, &cpu, &e.gpu);
                g_device->CreateShaderResourceView(tex, nullptr, cpu);
                e.tex = tex;
            }
            if (e.tex == tex)
                return &e;
        }
        return nullptr;
    };
    ID3D12Resource* detail = gpu::DetailTexture();
    MaskView *v = view(mask), *w = detail ? view(detail) : v;
    if (!v || !w)
        return;
    D3D12_RESOURCE_BARRIER b[2]{};
    for (int i = 0; i < 2; ++i) {
        b[i].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b[i].Transition = {i ? detail : mask, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_COPY_DEST,
                           D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE};
    }
    g_list->ResourceBarrier(detail ? 2 : 1, b);
    D3D12_VIEWPORT vp{0, 0, float(g_width), float(g_height), 0, 1};
    D3D12_RECT sc{0, 0, LONG(g_width), LONG(g_height)};
    const features::ChamLook l = features::GetChamLook();
    const float s = float(g_height) / 1440.0f;  // sizes are meant for 1440p
    const float k[16] = {1.0f / float(g_width), 1.0f / float(g_height), l.fill, std::max(1.0f, l.edge * s),
                         l.other[0], l.other[1], l.other[2], l.edgeAlpha, l.threat[0], l.threat[1], l.threat[2], l.glow,
                         l.hostile[0], l.hostile[1], l.hostile[2], std::max(1.0f, l.glowSize * s)};
    PickCamera(frame);
    const UINT nspots = UINT(std::min<size_t>(features::ChamSpots(0).size(), kMaxSpots));
    const UINT first = frame * kMaxSpots * features::kSpotSets;
    for (int set = 0; set < features::kSpotSets && nspots; ++set)
        std::memcpy(g_spotMem + first + UINT(set) * nspots, features::ChamSpots(set).data(), nspots * sizeof(features::ChamSpot));
    g_list->RSSetViewports(1, &vp);
    g_list->RSSetScissorRects(1, &sc);
    g_list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    g_list->SetGraphicsRootSignature(g_chamsRoot);
    g_list->SetPipelineState(g_chamsPso);
    g_list->SetGraphicsRoot32BitConstants(0, 16, k, 0);
    g_list->SetGraphicsRoot32BitConstant(0, nspots, 16);
    const float more[15] = {l.spots, l.bySight ? 1.0f : 0.0f, 0, l.downed[0], l.downed[1], l.downed[2], float(SpotSet(features::g_spotCam.load(std::memory_order_relaxed))),
                            l.seen[0], l.seen[1], l.seen[2], 0, l.hidden[0], l.hidden[1], l.hidden[2], 0};
    g_list->SetGraphicsRoot32BitConstants(0, 15, more, 17);
    g_list->SetGraphicsRootShaderResourceView(2, g_spotBuf->GetGPUVirtualAddress() + first * sizeof(features::ChamSpot));
    g_list->SetGraphicsRootDescriptorTable(1, v->gpu);
    g_list->SetGraphicsRootDescriptorTable(3, w->gpu);
    g_list->DrawInstanced(3, 1, 0, 0);
    if (nspots) {
        g_list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
        const UINT q = frame * features::kSpotCams;
        g_list->SetPipelineState(g_countPso);
        for (int c = 0; c < features::kSpotCams; ++c) {
            g_list->SetGraphicsRoot32BitConstants(0, 1, std::array{float(SpotSet(c))}.data(), 23);
            g_list->BeginQuery(g_counts, D3D12_QUERY_TYPE_OCCLUSION, q + UINT(c));
            g_list->DrawInstanced(4, nspots, 0, 0);
            g_list->EndQuery(g_counts, D3D12_QUERY_TYPE_OCCLUSION, q + UINT(c));
        }
        g_list->ResolveQueryData(g_counts, D3D12_QUERY_TYPE_OCCLUSION, q, features::kSpotCams, g_countBuf, q * sizeof(UINT64));
        g_counted[frame] = true;
        g_list->SetGraphicsRoot32BitConstants(0, 1, more + 6, 23);
        g_list->SetPipelineState(g_spotPso);
        g_list->DrawInstanced(4, nspots, 0, 0);
    }
    for (auto& e : b)
        std::swap(e.Transition.StateBefore, e.Transition.StateAfter);
    g_list->ResourceBarrier(detail ? 2 : 1, b);
#if SKYLINE_DEBUG
    ShotStep(mask, g_spotMem + first, nspots);
#endif
    if (g_chamsDrawn.fetch_add(1, std::memory_order_relaxed) == 0)
        LOG_I("overlay: chams drawn over the picture");
}

bool InitBackend() {
    ImGui_ImplDX12_InitInfo info;
    info.Device = g_device;
    info.CommandQueue = g_queue;
    info.NumFramesInFlight = int(std::max<UINT>(g_bufferCount, 2));
    info.RTVFormat = g_format;
    info.DSVFormat = DXGI_FORMAT_UNKNOWN;
    info.SrvDescriptorHeap = g_srvHeap;
    info.SrvDescriptorAllocFn = SrvAlloc;
    info.SrvDescriptorFreeFn = SrvFree;
    g_backendReady = ImGui_ImplDX12_Init(&info);
    if (!g_backendReady)
        Fail("ImGui DX12 backend init failed");
    return g_backendReady;
}

bool CreateBuffers(IDXGISwapChain3* sc) {
    DXGI_SWAP_CHAIN_DESC1 d{};
    if (FAILED(sc->GetDesc1(&d)))
        return false;
    if (d.BufferCount > kMaxBuffers) {
        Fail("swapchain has " + std::to_string(d.BufferCount) + " buffers (max " + std::to_string(kMaxBuffers) + ")");
        return false;
    }
    if (d.Format != g_format && g_backendReady) {
        LOG_I("overlay: back buffer format %d -> %d, rebuilding the pipeline", int(g_format), int(d.Format));
        WaitIdle();
        ImGui_ImplDX12_Shutdown();
        g_backendReady = false;
        std::fill(std::begin(g_srvUsed), std::end(g_srvUsed), false);
        std::fill(std::begin(g_maskViews), std::end(g_maskViews), MaskView{});
    }
    g_format = d.Format;
    g_bufferCount = d.BufferCount;
    g_width = d.Width;
    g_height = d.Height;
    if (!g_backendReady && !InitBackend())
        return false;
    UINT inc = g_device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    D3D12_CPU_DESCRIPTOR_HANDLE h = g_rtvHeap->GetCPUDescriptorHandleForHeapStart();
    for (UINT i = 0; i < g_bufferCount; i++) {
        g_framesRes[i].rtv = h;
        h.ptr += inc;
        if (FAILED(sc->GetBuffer(i, IID_PPV_ARGS(&g_framesRes[i].buffer)))) {
            LOG_E("overlay: GetBuffer(%u) failed", i);
            ReleaseBuffers();
            return false;
        }
        g_device->CreateRenderTargetView(g_framesRes[i].buffer, nullptr, g_framesRes[i].rtv);
    }
    g_sc = sc;
    g_buffersValid = true;
    LOG_I("overlay: drawing into %ux%u, %u buffers, format %d", g_width, g_height, g_bufferCount, int(g_format));
    return true;
}

void LoadFonts() {
    ImGuiIO& io = ImGui::GetIO();
    ImFontConfig cfg;
    cfg.OversampleH = 2;
    auto add = [&](const unsigned char* data, unsigned size) {
        return io.Fonts->AddFontFromMemoryCompressedTTF(data, int(size), 20.0f, &cfg);
    };
    ImFont* body = add(BarlowMedium_compressed_data, BarlowMedium_compressed_size);
    ImFont* bold = add(BarlowSemiBold_compressed_data, BarlowSemiBold_compressed_size);
    ImFont* title = add(BarlowCondensedBold_compressed_data, BarlowCondensedBold_compressed_size);
    ImFont* heading = add(BarlowCondensedSemiBold_compressed_data, BarlowCondensedSemiBold_compressed_size);
    menu::SetFonts(body, bold, title, heading);
}

bool Setup(ID3D12CommandQueue* queue) {
    if (FAILED(queue->GetDevice(IID_PPV_ARGS(&g_device)))) {
        Fail("the swapchain's queue has no device");
        return false;
    }
    D3D12_COMMAND_QUEUE_DESC qd = queue->GetDesc();
    if (qd.Type != D3D12_COMMAND_LIST_TYPE_DIRECT) {
        Fail("the swapchain's queue is not a direct queue (type " + std::to_string(int(qd.Type)) + ")");
        return false;
    }
    queue->AddRef();
    g_queue = queue;
    D3D12_DESCRIPTOR_HEAP_DESC rd{};
    rd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    rd.NumDescriptors = kMaxBuffers;
    D3D12_DESCRIPTOR_HEAP_DESC sd{};
    sd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    sd.NumDescriptors = kSrvCount;
    sd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    if (FAILED(g_device->CreateDescriptorHeap(&rd, IID_PPV_ARGS(&g_rtvHeap))) ||
        FAILED(g_device->CreateDescriptorHeap(&sd, IID_PPV_ARGS(&g_srvHeap)))) {
        Fail("CreateDescriptorHeap failed");
        return false;
    }
    g_srvInc = g_device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    for (auto& f : g_framesRes)
        if (FAILED(g_device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&f.allocator)))) {
            Fail("CreateCommandAllocator failed");
            return false;
        }
    if (FAILED(g_device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, g_framesRes[0].allocator, nullptr,
                                           IID_PPV_ARGS(&g_list))) ||
        FAILED(g_list->Close())) {
        Fail("CreateCommandList failed");
        return false;
    }
    if (FAILED(g_device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&g_fence)))) {
        Fail("CreateFence failed");
        return false;
    }
    g_fenceEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);

    IMGUI_CHECKVERSION();
    g_ctx = ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;
    LoadFonts();
    LOG_I("overlay: D3D12 ready on queue %p (device %p)", (void*)queue, (void*)g_device);
    return true;
}

void TearDown() {
    WaitIdle();
    if (g_ctx) {
        ImGui::SetCurrentContext(g_ctx);
        if (g_backendReady)
            ImGui_ImplDX12_Shutdown();
        ImGui::DestroyContext(g_ctx);
        g_ctx = nullptr;
    }
    g_backendReady = false;
    ReleaseBuffers();
    for (auto& f : g_framesRes)
        SafeRelease(f.allocator);
    SafeRelease(g_list);
    SafeRelease(g_fence);
    SafeRelease(g_chamsPso);
    SafeRelease(g_spotPso);
    SafeRelease(g_countPso);
    SafeRelease(g_counts);
    SafeRelease(g_countBuf);
    g_countMem = nullptr;
    SafeRelease(g_chamsRoot);
    SafeRelease(g_spotBuf);
#if SKYLINE_DEBUG
    SafeRelease(g_shot.back);
    g_shot.size = 0, g_shot.state = 0;
#endif
    g_spotMem = nullptr;
    std::fill(std::begin(g_maskViews), std::end(g_maskViews), MaskView{});
    SafeRelease(g_rtvHeap);
    SafeRelease(g_srvHeap);
    SafeRelease(g_queue);
    SafeRelease(g_device);
    if (g_fenceEvent)
        CloseHandle(g_fenceEvent);
    g_fenceEvent = nullptr;
    std::fill(std::begin(g_srvUsed), std::end(g_srvUsed), false);
    g_sc = nullptr;
}

// ------------------------------------------------------------------ keeping input from the game
using XInputGetStateFn = DWORD(WINAPI*)(DWORD, XINPUT_STATE*);

// The host also latches mouse buttons and the wheel from window messages, past GetAsyncKeyState. A thread message hook
// turns those into WM_NULL while the menu is open; button releases pass.
std::atomic<bool> g_eatClicks{false};
std::atomic<uint64_t> g_clicksEaten{0};
HHOOK g_msgHook = nullptr;   // input thread, then Shutdown
HWND g_msgWnd = nullptr;
DWORD g_msgThread = 0;

LRESULT CALLBACK GetMessageHook(int code, WPARAM wp, LPARAM lp) {
    if (code == HC_ACTION && wp == PM_REMOVE && g_eatClicks.load(std::memory_order_relaxed)) {
        MSG* m = reinterpret_cast<MSG*>(lp);
        switch (m->message) {
        case WM_LBUTTONDOWN: case WM_RBUTTONDOWN: case WM_MBUTTONDOWN: case WM_XBUTTONDOWN:
        case WM_LBUTTONDBLCLK: case WM_RBUTTONDBLCLK: case WM_MBUTTONDBLCLK: case WM_XBUTTONDBLCLK:
        case WM_MOUSEWHEEL: case WM_MOUSEHWHEEL:
            m->message = WM_NULL;
            g_clicksEaten.fetch_add(1, std::memory_order_relaxed);
        }
    }
    return CallNextHookEx(nullptr, code, wp, lp);
}

// The host reads pads through SDL3.dll (beside the host), past XInputGetState. SDL's exports are `jmp [table]`
// (48 FF 25 rel32, SDL 3.4.20): our filters take the place of two table entries, no code is changed.
std::atomic<uint32_t> g_padMask{0};      // XINPUT buttons held back
std::atomic<bool> g_padTrig{false};      // triggers held back
std::atomic<int> g_sdlInside{0};
std::atomic<uint64_t> g_padHeldBack{0};
using SdlButtonFn = bool (*)(void*, int);
using SdlAxisFn = int16_t (*)(void*, int);
struct SdlEntry {
    const char* name;
    void* ours;
    void** slot = nullptr;
    std::atomic<void*> real{nullptr};
};
extern SdlEntry g_sdl[2];

bool SdlButton(void* pad, int button) {
    g_sdlInside.fetch_add(1);
    bool v = reinterpret_cast<SdlButtonFn>(g_sdl[0].real.load())(pad, button);
    static constexpr WORD bits[] = {XINPUT_GAMEPAD_A, XINPUT_GAMEPAD_B, XINPUT_GAMEPAD_X, XINPUT_GAMEPAD_Y,
                                    XINPUT_GAMEPAD_BACK, 0, XINPUT_GAMEPAD_START, XINPUT_GAMEPAD_LEFT_THUMB,
                                    XINPUT_GAMEPAD_RIGHT_THUMB, XINPUT_GAMEPAD_LEFT_SHOULDER,
                                    XINPUT_GAMEPAD_RIGHT_SHOULDER, XINPUT_GAMEPAD_DPAD_UP, XINPUT_GAMEPAD_DPAD_DOWN,
                                    XINPUT_GAMEPAD_DPAD_LEFT, XINPUT_GAMEPAD_DPAD_RIGHT};  // SDL_GamepadButton order
    if (v && button >= 0 && button < int(std::size(bits)) && (g_padMask.load(std::memory_order_relaxed) & bits[button]))
        v = false, g_padHeldBack.fetch_add(1, std::memory_order_relaxed);
    g_sdlInside.fetch_sub(1);
    return v;
}

int16_t SdlAxis(void* pad, int axis) {
    g_sdlInside.fetch_add(1);
    int16_t v = reinterpret_cast<SdlAxisFn>(g_sdl[1].real.load())(pad, axis);
    if (v && (axis == 4 || axis == 5) && g_padTrig.load(std::memory_order_relaxed))  // left, right trigger
        v = 0, g_padHeldBack.fetch_add(1, std::memory_order_relaxed);
    g_sdlInside.fetch_sub(1);
    return v;
}

SdlEntry g_sdl[2] = {{"SDL_GetGamepadButton", reinterpret_cast<void*>(&SdlButton)},
                     {"SDL_GetGamepadAxis", reinterpret_cast<void*>(&SdlAxis)}};

void HookSdl() {
    HMODULE m = GetModuleHandleW(L"SDL3.dll");
    if (!m)
        return;  // pads come from XInput: the loader's filter has them
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS*>(reinterpret_cast<char*>(m) + reinterpret_cast<IMAGE_DOS_HEADER*>(m)->e_lfanew);
    const uintptr_t lo = uintptr_t(m), hi = lo + nt->OptionalHeader.SizeOfImage;
    auto in = [&](uintptr_t p) { return p >= lo && p + 8 <= hi; };
    for (SdlEntry& e : g_sdl) {  // both check out or neither is touched
        auto* c = reinterpret_cast<const uint8_t*>(GetProcAddress(m, e.name));
        int32_t rel = 0;
        if (c && c[0] == 0x48 && c[1] == 0xFF && c[2] == 0x25)
            std::memcpy(&rel, c + 3, 4);
        uintptr_t slot = rel ? uintptr_t(c) + 7 + rel : 0;
        if (!slot || !in(slot) || (slot & 7) || !in(*reinterpret_cast<uintptr_t*>(slot))) {
            LOG_W("overlay: %s is not the jump expected: pad buttons reach the game with the menu open", e.name);
            return;
        }
        e.slot = reinterpret_cast<void**>(slot);
    }
    for (SdlEntry& e : g_sdl) {
        e.real = *e.slot;
        InterlockedExchangePointer(e.slot, e.ours);
    }
    LOG_I("overlay: pad buttons from SDL3.dll are held back while the menu is open");
}

void PinSelf(const char* why) {  // code of ours may still run: this core must never be unmapped
    HMODULE self = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                       reinterpret_cast<LPCWSTR>(&PinSelf), &self);
    LOG_W("overlay: %s; this core stays in memory", why);
}

void UnhookSdl() {
    bool any = false, foreign = false;
    for (SdlEntry& e : g_sdl)
        if (e.real.load()) {
            any = true;
            foreign |= InterlockedCompareExchangePointer(e.slot, e.real.load(), e.ours) != e.ours;
        }
    if (!any)
        return;
    Sleep(100);  // the host's SDL thread asks every 1 ms: a call that had just read the old pointer is through
    for (int i = 0; i < 200 && g_sdlInside.load(); i++)
        Sleep(10);
    if (foreign || g_sdlInside.load())
        PinSelf("the pad filter is still in use");
}

void HookMessages() {  // menu opened: make sure the hook is on the thread of the game's window
    HWND w = GetForegroundWindow();
    DWORD pid = 0, tid = w ? GetWindowThreadProcessId(w, &pid) : 0;
    if (!tid || pid != GetCurrentProcessId() || g_msgThread)
        return;
    g_msgHook = SetWindowsHookExW(WH_GETMESSAGE, GetMessageHook, nullptr, tid);
    if (g_msgHook)
        g_msgWnd = w, g_msgThread = tid, LOG_I("overlay: mouse buttons are held back while the menu is open");
    else
        g_msgThread = ~0u, LOG_W("overlay: no message hook (error %lu): clicks reach the game with the menu open",
                                 GetLastError());
}

void UnhookMessages() {
    g_eatClicks = false;
    if (!g_msgHook)
        return;
    UnhookWindowsHookEx(g_msgHook);
    g_msgHook = nullptr;
    // The window's thread may be about to run the hook: it has passed it once it answers a message. Otherwise this
    // core must never be unmapped.
    DWORD_PTR res = 0;
    if (IsWindow(g_msgWnd) && !SendMessageTimeoutW(g_msgWnd, WM_NULL, 0, 0, SMTO_NORMAL, 3000, &res))
        PinSelf("the game window did not answer");
    g_msgWnd = nullptr, g_msgThread = 0;
}

bool Focused() {
    HWND fg = GetForegroundWindow();
    DWORD pid = 0;
    if (fg)
        GetWindowThreadProcessId(fg, &pid);
    return pid == GetCurrentProcessId();
}

// VISE's own menu is loaded: its keys (vise-menu-settings.json beside it; Insert and RB + D-pad left if there is none) stay
// its own, ours move. True once it was found.
bool MakeRoomForVise() {
    HMODULE m = GetModuleHandleW(L"vise-menu.asi");
    if (!m)
        return false;
    int key = VK_INSERT, combo = 0;
    bool pad = true;
    wchar_t path[MAX_PATH * 2] = {};
    const DWORD n = GetModuleFileNameW(m, path, MAX_PATH * 2);
    if (wchar_t* slash = n && n < MAX_PATH * 2 ? wcsrchr(path, L'\\') : nullptr) {
        slash[1] = 0;
        std::ifstream f((std::wstring(path) + L"vise-menu-settings.json").c_str(), std::ios::binary);
        if (json j = json::parse(f, nullptr, false); j.is_object()) {
            auto num = [&](const char* k, int& v) { if (j.contains(k) && j[k].is_number()) v = j[k].get<int>(); };
            num("toggle_vk", key), num("gamepad_combo", combo);
            if (j.contains("gamepad_enabled") && j["gamepad_enabled"].is_boolean())
                pad = j["gamepad_enabled"].get<bool>();
        }
    }
    static constexpr uint16_t kCombos[] = {0x0204, 0x1200, 0x0104, 0x0108};  // RB + left, RB + A, LB + left, LB + right
    const bool moved = menu::MoveOpen({key, key == VK_F4 ? VK_INSERT : key}, pad ? kCombos[combo >= 0 && combo < 4 ? combo : 0] : 0);
    const std::string open = menu::HotkeyName(menu::kHotkeyKey | uint32_t(menu::OpenKey())) + " or " + menu::HotkeyName(menu::kHotkeyPad | menu::OpenPad());
    LOG_I("overlay: VISE's menu is on too (%s%s); ours opens with %s%s", menu::HotkeyName(menu::kHotkeyKey | uint32_t(key)).c_str(),
          pad ? ", pad" : "", open.c_str(), moved ? " now" : "");
    if (moved)
        menu::NotifyInGame("VISE's menu is on too. Skyline now opens with " + open);
    return true;
}

// ------------------------------------------------------------------ where keys and buttons come from (input.h)
std::atomic<uint64_t> g_padSeen{0};
XInputGetStateFn g_getState = nullptr;

void PollMenus(double now) {
    static double next = 0;
    if (now >= next)  // it may be loaded after us
        next = MakeRoomForVise() ? 1e18 : now + 2.0;
}

bool KeyDown(int vk) { return GetAsyncKeyState(vk) < 0; }

void ReadPads(double now, uint16_t& pad, bool& trig) {
    static bool connected[4] = {};
    static double nextEmptyCheck = 0;
    if (!g_getState)
        return;
    bool checkEmpty = now >= nextEmptyCheck;  // an empty slot can take ~70 ms to answer: rarely
    if (checkEmpty)
        nextEmptyCheck = now + 1.0;
    for (DWORD i = 0; i < 4; i++) {
        if (!connected[i] && !checkEmpty)
            continue;
        XINPUT_STATE st{};
        connected[i] = g_getState(i, &st) == ERROR_SUCCESS;
        if (connected[i]) {
            pad |= st.Gamepad.wButtons;
            trig |= st.Gamepad.bLeftTrigger > 8 || st.Gamepad.bRightTrigger > 8;
            g_padSeen.fetch_add(1, std::memory_order_relaxed);
        }
    }
}

void Block(const uint8_t* keys, uint16_t mask, bool triggers, bool hold, bool focus) {
    if (hold && focus)
        HookMessages();
    g_eatClicks.store(hold, std::memory_order_relaxed);
    const SkyHostApi* h = core::Host();
    if (!SKY_HOST_HAS(h, SetInputBlock))
        return;
    h->SetInputBlock(keys, mask, triggers ? SKY_PAD_TRIGGERS : 0);
    g_padMask = mask, g_padTrig = triggers;
}

void StartInput() {
    HMODULE xi = LoadLibraryW(L"xinput1_4.dll");
    g_getState = xi ? reinterpret_cast<XInputGetStateFn>(GetProcAddress(xi, "XInputGetState")) : nullptr;
    if (!g_getState)
        LOG_W("overlay: XInputGetState not found; pad input off");
    input::Start({PollMenus, Focused, KeyDown, ReadPads, Block});
}

// ------------------------------------------------------------------ Present
void Render(IDXGISwapChain3* sc) {
    UINT idx = sc->GetCurrentBackBufferIndex();
    if (idx >= g_bufferCount || !g_framesRes[idx].buffer)
        return;
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(float(g_width), float(g_height));
    double now = core::Host()->Now();
    float dt = g_lastTime > 0 ? float(std::clamp(now - g_lastTime, 1e-4, 0.25)) : 1.0f / 60;
    io.DeltaTime = dt;

    ImGui_ImplDX12_NewFrame();
    ImGui::NewFrame();
    features::DrawOverlay(ImGui::GetBackgroundDrawList(), float(g_width), float(g_height), now);
    menu::Draw(ImGui::GetForegroundDrawList(), float(g_width), float(g_height), now, dt);
    ImGui::Render();

    Frame& f = g_framesRes[idx];
    WaitFence(f.fence);
    f.allocator->Reset();
    g_list->Reset(f.allocator, nullptr);
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = f.buffer;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
    b.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
    g_list->ResourceBarrier(1, &b);
    g_list->OMSetRenderTargets(1, &f.rtv, FALSE, nullptr);
    g_list->SetDescriptorHeaps(1, &g_srvHeap);
    DrawChams(UINT(idx));
    ImGui_ImplDX12_RenderDrawData(ImGui::GetDrawData(), g_list);
    std::swap(b.Transition.StateBefore, b.Transition.StateAfter);
    g_list->ResourceBarrier(1, &b);
    g_list->Close();
    ID3D12CommandList* lists[] = {g_list};
    g_queue->ExecuteCommandLists(1, lists);
    g_queue->Signal(g_fence, ++g_fenceValue);
    f.fence = g_fenceValue;
    g_drawn.fetch_add(1, std::memory_order_relaxed);
}

void OnPresent(void*, void* swapChain, void* queue) {
    g_frames.fetch_add(1, std::memory_order_relaxed);
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_failed || core::Stopping())
        return;
    double now = core::Host()->Now();
    if (!g_ctx) {
        if (!queue) {
            Fail("the swapchain was not made on a D3D12 queue the loader saw");
            return;
        }
        if (!Setup(static_cast<ID3D12CommandQueue*>(queue)))
            return;
    } else if (queue && queue != g_queue) {
        LOG_W("overlay: the swapchain's queue changed (%p -> %p); overlay off until the core reloads", (void*)g_queue,
              queue);
        Fail("swapchain queue changed");
        return;
    }
    ImGui::SetCurrentContext(g_ctx);

    menu::Update(input::Take(), now, g_lastTime > 0 ? float(std::clamp(now - g_lastTime, 1e-4, 0.25)) : 0.016f);
    input::SetOpen(menu::Open());
    if (!menu::WantsDraw() && !features::WantsOverlay()) {
        g_lastTime = now;
        return;
    }
    IDXGISwapChain3* sc = nullptr;
    if (FAILED(static_cast<IUnknown*>(swapChain)->QueryInterface(IID_PPV_ARGS(&sc))) || !sc) {
        Fail("the swapchain has no IDXGISwapChain3");
        return;
    }
    if (g_sc != swapChain) {
        WaitIdle();
        ReleaseBuffers();
    }
    if (g_buffersValid || CreateBuffers(sc))
        Render(sc);
    sc->Release();
    g_lastTime = now;
}

void OnReset(void*) {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (!g_ctx)
        return;
    WaitIdle();
    ReleaseBuffers();
    g_sc = nullptr;
}

}  // namespace

bool Init() {
    const SkyHostApi* h = core::Host();
    if (!SKY_HOST_HAS(h, SetPresentHandler) || !SKY_HOST_HAS(h, GetGfxInfo)) {
        g_why = "the running loader has no Present hook (restart the game with the new skyline.dll)";
        LOG_W("overlay: %s", g_why.c_str());
        return false;
    }
    SkyGfxInfo gi{};
    gi.structSize = sizeof(gi);
    h->GetGfxInfo(&gi);
    LOG_I("overlay: loader gfx flags 0x%X (imports %s, factory %s, swapchain %s), %llu presents so far", gi.flags,
          gi.flags & 1 ? "ok" : "NO", gi.flags & 2 ? "hooked" : "no", gi.flags & 4 ? "hooked" : "no",
          (unsigned long long)gi.presents);
    HookSdl();
    StartInput();
    if (!h->SetPresentHandler(OnPresent, OnReset, nullptr)) {
        g_why = "could not set the Present handler";
        return false;
    }
    g_hooked = true;
    g_why.clear();
    LOG_I("overlay: menu on %s or %s", menu::HotkeyName(menu::kHotkeyKey | uint32_t(menu::OpenKey())).c_str(),
          menu::HotkeyName(menu::kHotkeyPad | menu::OpenPad()).c_str());
    return true;
}

void Shutdown() {
    const SkyHostApi* h = core::Host();
    input::Stop();
    UnhookMessages();
    UnhookSdl();
    if (g_hooked && !h->SetPresentHandler(nullptr, nullptr, nullptr)) {
        // A Present is stuck inside the handler: leave everything as it is (the loader keeps this core mapped).
        LOG_E("overlay: a Present is still inside the handler; GPU objects left alive");
        return;
    }
    g_hooked = false;
    std::lock_guard<std::mutex> lock(g_mutex);
    TearDown();
    menu::Clear();
}

json Inject(const std::vector<std::string>& keys) {
    if (!g_hooked)
        throw std::runtime_error("overlay not running: " + g_why);
    uint64_t start = g_frames.load();
    input::Inject(keys);
    // Wait until the render thread has taken them (one per presented frame).
    for (int i = 0; i < 300; i++) {
        if (!input::Injected())
            break;
        Sleep(10);
    }
    json j = Status();
    j["frames_waited"] = g_frames.load() - start;
    return j;
}

#if SKYLINE_DEBUG
nlohmann::json SpotShot() {  // <home>\snapshots\spots.raw (the mask) + spots.bin (kSpotSets * count spots)
    static std::mutex one;
    std::lock_guard<std::mutex> only(one);
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        if (g_shot.state != 2)
            g_shot.state = 1;
    }
    for (int i = 0; i < 100 && g_shot.state != 3; ++i)
        Sleep(10);
    std::lock_guard<std::mutex> lock(g_mutex);
    int none = 1;
    if (g_shot.state != 3) {
        g_shot.state.compare_exchange_strong(none, 0);
        return {{"error", "no spots drawn within a second"}};
    }
    g_shot.state = 0;
    void* p = nullptr;
    if (FAILED(g_shot.back->Map(0, nullptr, &p)))
        return {{"error", "can't read the copy"}};
    const std::wstring dir = std::wstring(core::Host()->home) + L"snapshots\\";
    std::ofstream((dir + L"spots.raw").c_str(), std::ios::binary).write(static_cast<const char*>(p), std::streamsize(g_shot.size));
    g_shot.back->Unmap(0, nullptr);
    std::ofstream((dir + L"spots.bin").c_str(), std::ios::binary)
        .write(reinterpret_cast<const char*>(g_shot.spots.data()), std::streamsize(g_shot.spots.size() * sizeof(features::ChamSpot)));
    return {{"width", g_shot.width}, {"height", g_shot.height}, {"pitch", g_shot.pitch}, {"count", g_shot.count},
            {"cams", features::kSpotCams}, {"shifts", features::kSpotShifts}, {"usual", features::kSpotUsual},
            {"per", features::kSpotsPerPerson}, {"cam", g_shot.cam}, {"screen", {g_width, g_height}}};
}
#endif

json Status() {
    std::lock_guard<std::mutex> lock(g_mutex);
    json j{{"hooked", g_hooked},
           {"ready", g_ctx != nullptr && !g_failed},
           {"presents_seen", g_frames.load()},
           {"frames_drawn", g_drawn.load()},
           {"menu_open", input::IsOpen()},
           {"clicks_held_back", g_clicksEaten.load()},
           {"pad_reads_held_back", g_padHeldBack.load()},
           {"pad_polls_with_pad", g_padSeen.load()},
           {"menu", menu::State()},
           {"features", features::Status()}};
    if (g_buffersValid)
        j["back_buffer"] = {{"width", g_width}, {"height", g_height}, {"buffers", g_bufferCount}, {"format", int(g_format)}};
    if (!g_why.empty())
        j["why"] = g_why;
    const SkyHostApi* h = core::Host();
    if (SKY_HOST_HAS(h, GetGfxInfo)) {
        SkyGfxInfo gi{};
        gi.structSize = sizeof(gi);
        h->GetGfxInfo(&gi);
        j["loader"] = {{"flags", gi.flags}, {"presents", gi.presents}};
    }
    return j;
}

}  // namespace overlay
