#include "render/gpu.h"

#include "render/blake3.h"
#include "core/core.h"
#include "game/addresses.h"
#include "menu/menu.h"
#include "game/probe.h"

#include <windows.h>

#include <d3d12.h>

#include <algorithm>
#include <atomic>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <thread>
#include <unordered_map>

using nlohmann::json;

namespace gpu {
namespace {

// ---- the command lists' method table (slots checked against d3d12.h with offsetof, 2026-12-15)
enum Slot { kClose, kReset, kClearState, kDraw, kDrawIndexed, kDispatch, kSetPso, kIndirect, kSetState1, kRays, kMesh,
            kOldBarrier, kTargets, kBarrier, kSlots };
constexpr int kIndex[kSlots] = {9, 10, 11, 12, 13, 14, 25, 59, 75, 76, 79, 26, 46, 80};
constexpr int kTableSize = 81;
void** g_table = nullptr;
void* g_orig[kSlots] = {};
bool g_hooked = false;

using List = ID3D12GraphicsCommandList;
template <class F>
F Orig(Slot s) {
    return reinterpret_cast<F>(g_orig[s]);
}

// Threads inside our hooks, counted per thread group so that recording threads don't share a cache line.
struct alignas(64) Counter {
    std::atomic<int> n{0};
};
Counter g_inside[64];
struct Inside {
    Counter& c = g_inside[(GetCurrentThreadId() >> 2) & 63];
    Inside() { c.n.fetch_add(1, std::memory_order_seq_cst); }
    ~Inside() { c.n.fetch_sub(1, std::memory_order_seq_cst); }
};

// ---- pipelines switched off: two tables, one live, so that readers never lock
struct OffTable {
    static constexpr uint32_t kSize = 4096;
    std::atomic<void*> at[kSize];
    std::atomic<int> count{0};
};
OffTable g_offTables[2];
std::atomic<OffTable*> g_off{&g_offTables[0]};
uint32_t HashPtr(const void* p) { return uint32_t((uint64_t(p) >> 4) * 0x9E3779B97F4A7C15ull >> 52); }
bool InTable(OffTable* t, void* pso) {
    if (!pso || !t->count.load(std::memory_order_relaxed))
        return false;
    for (uint32_t i = HashPtr(pso), n = 0; n < 64; ++n, i = (i + 1) % OffTable::kSize) {
        void* e = t->at[i].load(std::memory_order_relaxed);
        if (e == pso)
            return true;
        if (!e)
            return false;
    }
    return false;
}
bool IsOff(void* pso) { return InTable(g_off.load(std::memory_order_acquire), pso); }

// ---- the entity mask (the bodies Focus glows with): its pipelines are known by their shaders' names; whatever they
// drew into is copied on the same list, before the game's next barrier or target change (it is a render target there)
OffTable g_maskTable;  // only added to
std::atomic<bool> g_maskWant{false}, g_collect{false};
std::atomic<int> g_rtvAt{-1};  // where the D3D12 runtime's target view holds its resource
UINT g_rtvSize = 0;
struct MaskCopy {
    ID3D12Resource* tex = nullptr;
    D3D12_RESOURCE_DESC desc{};
    int target = 0;
    ID3D12Resource* from = nullptr;  // only compared: the game has several masks of one size
    uint64_t present = 0, copies = 0, seq = 0;
    uint32_t thread = 0;
};
std::mutex g_maskMutex;
std::atomic<uint64_t> g_maskSeq{0};
uint64_t g_maskWidth = 0;  // guarded: of the sharpest target, once per picture
MaskCopy g_maskCopies[12], g_detailCopy;

// The details picture: the game draws hair and held things only where they are in sight (with the scene's depth), and
// hidden people as bare bodies. So its mask draws are repeated into a picture of our own with an empty depth buffer:
// everything of everybody is in it. A list that draws the mask clears it, draws it and copies it, all by itself;
// chams.hlsl puts the two together.
OffTable g_redrawTable, g_otherTable;  // pipelines to repeat, and those known to be something else; only added to
std::atomic<int> g_dsvAt{-1};
UINT g_dsvSize = 0;
struct Detail {
    ID3D12Resource *color = nullptr, *aux = nullptr, *depth = nullptr;
    ID3D12DescriptorHeap *rtvs = nullptr, *dsvs = nullptr;            // 0-1 and 0: ours
    ID3D12DescriptorHeap *savedRtvs = nullptr, *savedDsvs = nullptr;  // the game's, two and one for each list
    uint64_t width = 0;
    uint32_t height = 0;
    bool failed = false, stencil = false;
};
Detail g_detail;  // made once, under g_maskMutex; read after g_detailReady
std::atomic<bool> g_detailReady{false}, g_newJobs{false};  // g_newJobs: the mask has a pipeline we haven't looked up
std::atomic<uint64_t> g_redrawn{0};
#if SKYLINE_DEBUG
struct MaskFlush {  // what was copied last, for gpu_mask
    ID3D12Resource* from;
    void *list, *pso;
    uint64_t present;
    uint32_t thread, width, draws;
    int target, format;
};
MaskFlush g_flushes[64];
uint64_t g_flushCount = 0;
#endif

// ---- recording
constexpr uint32_t kMarks = 1 << 16, kChunk = 64, kNone = ~0u;
enum Kind : uint8_t { kEnd, kDrawJob, kComputeJob, kRayJob };
struct Mark {
    void* pso;
    uint32_t next;   // the mark after it in its list, kNone while the list is open
    uint32_t calls;
    uint8_t kind, queue;
};
Mark g_marks[kMarks];
std::atomic<uint32_t> g_nextChunk{0};
std::atomic<uint32_t> g_lost{0}, g_lists{0}, g_unclosed{0};
std::atomic<bool> g_active{false};
std::atomic<uint64_t> g_calls{0}, g_skipped{0};
ID3D12QueryHeap* g_queries = nullptr;
ID3D12Resource* g_times = nullptr;  // readback, mapped for good
uint64_t* g_timesCpu = nullptr;

struct Rec {
    std::atomic<void*> list{nullptr};
    void* pso = nullptr;
    bool off = false, rec = false, rays = false;
    uint8_t type = 0;
    uint32_t cur = kNone;
    bool mask = false, maskTargets = false, dirty = false;
    bool redraw = false, pass = false, detail = false;  // repeat this pipeline; the mask's targets are set; ours has begun
    int targets = 0;
    uint32_t maskDraws = 0;
    ID3D12Resource* target[4] = {};
    uint32_t chunks[64];
    uint8_t used[64];
    int nchunks = 0;
};
constexpr uint32_t kRecs = 4096;
Rec g_recs[kRecs];

Rec* Find(void* list) {
    for (uint32_t i = HashPtr(list), n = 0; n < 256; ++n, i = (i + 1) % kRecs) {
        void* e = g_recs[i].list.load(std::memory_order_acquire);
        if (!e && g_recs[i].list.compare_exchange_strong(e, list))
            e = list;
        if (e == list)
            return &g_recs[i];
    }
    return nullptr;
}

std::mutex g_refMutex;
std::set<IUnknown*> g_refs;  // pipelines seen in a snapshot, kept alive so that their addresses stay theirs
std::atomic<void*> g_refSeen[4096];
void KeepAlive(void* pso) {
    std::atomic<void*>& e = g_refSeen[HashPtr(pso)];
    if (!pso || e.load(std::memory_order_relaxed) == pso)
        return;
    std::lock_guard<std::mutex> lock(g_refMutex);
    auto* u = static_cast<IUnknown*>(pso);
    if (g_refs.insert(u).second)
        u->AddRef();
    e.store(pso, std::memory_order_relaxed);
}

uint32_t NewMark(Rec* r) {
    if (!r->nchunks || r->used[r->nchunks - 1] == kChunk) {
        uint32_t c = r->nchunks < 64 ? g_nextChunk.fetch_add(1) : kNone;
        if (c >= kMarks / kChunk)
            return kNone;
        r->chunks[r->nchunks] = c, r->used[r->nchunks] = 0, r->nchunks++;
    }
    return r->chunks[r->nchunks - 1] * kChunk + r->used[r->nchunks - 1]++;
}

void AddMark(Rec* r, List* l, Kind kind) {
    uint32_t m = NewMark(r);
    if (m == kNone) {
        g_lost.fetch_add(1);
        return;
    }
    g_marks[m] = {kind == kEnd ? nullptr : r->pso, kNone, 0, uint8_t(kind), r->type};
    l->EndQuery(g_queries, D3D12_QUERY_TYPE_TIMESTAMP, m);
    if (r->cur != kNone)
        g_marks[r->cur].next = m;
    r->cur = m;
}

void FlushMask(Rec* r, List* l);

// Before a draw or dispatch. False: its pipeline is switched off, the call is dropped.
bool Work(List* l, Kind kind) {
    Rec* r = Find(l);
    g_calls.fetch_add(1, std::memory_order_relaxed);
    if (!r)
        return true;
    if (r->off) {
        g_skipped.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    if (kind == kDrawJob && (r->mask || r->maskTargets) && r->targets)
        r->maskTargets = r->dirty = true, r->maskDraws++;
    if (g_collect.load(std::memory_order_relaxed))
        KeepAlive(r->pso);
    if (r->rec) {
        if (r->cur == kNone || g_marks[r->cur].pso != r->pso) {
            KeepAlive(r->pso);
            AddMark(r, l, kind);
        }
        if (r->cur != kNone && g_marks[r->cur].pso == r->pso)
            g_marks[r->cur].calls++;
    }
    return true;
}

void SetPso(List* l, void* pso) {
    if (Rec* r = Find(l))
        r->pso = pso, r->off = IsOff(pso), r->mask = g_maskWant.load(std::memory_order_relaxed) && InTable(&g_maskTable, pso),
        r->redraw = g_maskWant.load(std::memory_order_relaxed) && InTable(&g_redrawTable, pso);
}

// After a draw of the mask: the same draw into the details picture, then the game's targets again.
template <class F>
void Again(List* l, F draw) {
    if (!g_maskWant.load(std::memory_order_relaxed) || !g_detailReady.load(std::memory_order_acquire))
        return;
    Rec* r = Find(l);
    if (!r || !r->pass)
        return;
    if (!r->redraw) {
        if (r->maskTargets && !InTable(&g_otherTable, r->pso))
            g_newJobs.store(true, std::memory_order_relaxed);
        return;
    }
    auto targets = Orig<void(STDMETHODCALLTYPE*)(List*, UINT, const D3D12_CPU_DESCRIPTOR_HANDLE*, BOOL, const D3D12_CPU_DESCRIPTOR_HANDLE*)>(kTargets);
    const SIZE_T at = SIZE_T(r - g_recs);
    D3D12_CPU_DESCRIPTOR_HANDLE rtv = g_detail.rtvs->GetCPUDescriptorHandleForHeapStart(), dsv = g_detail.dsvs->GetCPUDescriptorHandleForHeapStart();
    if (!r->detail) {  // the list's first one
        const float zero[4] = {};
        l->ClearDepthStencilView(dsv, g_detail.stencil ? D3D12_CLEAR_FLAG_DEPTH | D3D12_CLEAR_FLAG_STENCIL : D3D12_CLEAR_FLAG_DEPTH, 0, 0, 0, nullptr);  // far
        l->ClearRenderTargetView(rtv, zero, 0, nullptr);
        r->detail = true;
    }
    targets(l, 2, &rtv, TRUE, &dsv);
    draw();
    rtv = g_detail.savedRtvs->GetCPUDescriptorHandleForHeapStart(), dsv = g_detail.savedDsvs->GetCPUDescriptorHandleForHeapStart();
    rtv.ptr += at * 2 * g_rtvSize, dsv.ptr += at * g_dsvSize;
    targets(l, 2, &rtv, TRUE, &dsv);
    g_redrawn.fetch_add(1, std::memory_order_relaxed);
}

HRESULT STDMETHODCALLTYPE HkClose(List* l) {
    Inside in;
    Rec* r = Find(l);
    if (r && r->dirty)
        FlushMask(r, l);
    if (r && r->rec) {
        if (r->cur != kNone)
            AddMark(r, l, kEnd);
        for (int i = 0; i < r->nchunks; ++i)
            if (r->used[i])
                l->ResolveQueryData(g_queries, D3D12_QUERY_TYPE_TIMESTAMP, r->chunks[i] * kChunk, r->used[i], g_times,
                                    uint64_t(r->chunks[i]) * kChunk * 8);
        r->rec = false;
        g_unclosed.fetch_sub(1);
    }
    return Orig<HRESULT(STDMETHODCALLTYPE*)(List*)>(kClose)(l);
}
HRESULT STDMETHODCALLTYPE HkReset(List* l, ID3D12CommandAllocator* a, ID3D12PipelineState* p) {
    Inside in;
    HRESULT hr = Orig<HRESULT(STDMETHODCALLTYPE*)(List*, ID3D12CommandAllocator*, ID3D12PipelineState*)>(kReset)(l, a, p);
    if (Rec* r = Find(l)) {
        if (r->rec)
            g_unclosed.fetch_sub(1);
        r->mask = r->maskTargets = r->dirty = r->redraw = r->pass = r->detail = false, r->targets = 0;
        r->pso = p, r->off = IsOff(p), r->cur = kNone, r->nchunks = 0, r->rec = false;
        if (SUCCEEDED(hr) && g_active.load(std::memory_order_acquire)) {
            r->type = uint8_t(l->GetType());
            if (r->type == D3D12_COMMAND_LIST_TYPE_DIRECT || r->type == D3D12_COMMAND_LIST_TYPE_COMPUTE)
                r->rec = true, g_lists.fetch_add(1), g_unclosed.fetch_add(1);
        }
    }
    return hr;
}
void STDMETHODCALLTYPE HkClearState(List* l, ID3D12PipelineState* p) {
    Inside in;
    SetPso(l, p);
    Orig<void(STDMETHODCALLTYPE*)(List*, ID3D12PipelineState*)>(kClearState)(l, p);
}
void STDMETHODCALLTYPE HkDraw(List* l, UINT a, UINT b, UINT c, UINT d) {
    Inside in;
    auto draw = [&] { Orig<void(STDMETHODCALLTYPE*)(List*, UINT, UINT, UINT, UINT)>(kDraw)(l, a, b, c, d); };
    if (Work(l, kDrawJob))
        draw(), Again(l, draw);
}
void STDMETHODCALLTYPE HkDrawIndexed(List* l, UINT a, UINT b, UINT c, INT d, UINT e) {
    Inside in;
    auto draw = [&] { Orig<void(STDMETHODCALLTYPE*)(List*, UINT, UINT, UINT, INT, UINT)>(kDrawIndexed)(l, a, b, c, d, e); };
    if (Work(l, kDrawJob))
        draw(), Again(l, draw);
}
void STDMETHODCALLTYPE HkDispatch(List* l, UINT a, UINT b, UINT c) {
    Inside in;
    if (Work(l, kComputeJob))
        Orig<void(STDMETHODCALLTYPE*)(List*, UINT, UINT, UINT)>(kDispatch)(l, a, b, c);
}
void STDMETHODCALLTYPE HkMesh(List* l, UINT a, UINT b, UINT c) {
    Inside in;
    auto draw = [&] { Orig<void(STDMETHODCALLTYPE*)(List*, UINT, UINT, UINT)>(kMesh)(l, a, b, c); };
    if (Work(l, kDrawJob))
        draw(), Again(l, draw);
}
void STDMETHODCALLTYPE HkSetPso(List* l, ID3D12PipelineState* p) {
    Inside in;
    SetPso(l, p);
    Orig<void(STDMETHODCALLTYPE*)(List*, ID3D12PipelineState*)>(kSetPso)(l, p);
}
void STDMETHODCALLTYPE HkSetState1(List* l, ID3D12StateObject* p) {
    Inside in;
    SetPso(l, p);
    Orig<void(STDMETHODCALLTYPE*)(List*, ID3D12StateObject*)>(kSetState1)(l, p);
}
void STDMETHODCALLTYPE HkRays(List* l, const D3D12_DISPATCH_RAYS_DESC* d) {
    Inside in;
    if (Work(l, kRayJob))
        Orig<void(STDMETHODCALLTYPE*)(List*, const D3D12_DISPATCH_RAYS_DESC*)>(kRays)(l, d);
}
void STDMETHODCALLTYPE HkIndirect(List* l, ID3D12CommandSignature* s, UINT n, ID3D12Resource* a, UINT64 ao, ID3D12Resource* c,
                                  UINT64 co) {
    Inside in;
    auto draw = [&] {
        Orig<void(STDMETHODCALLTYPE*)(List*, ID3D12CommandSignature*, UINT, ID3D12Resource*, UINT64, ID3D12Resource*, UINT64)>(
            kIndirect)(l, s, n, a, ao, c, co);
    };
    if (Work(l, kDrawJob))  // draw or compute is told from the shaders' names
        draw(), Again(l, draw);
}
void STDMETHODCALLTYPE HkOldBarrier(List* l, UINT n, const D3D12_RESOURCE_BARRIER* b) {
    Inside in;
    if (g_maskWant.load(std::memory_order_relaxed))
        if (Rec* r = Find(l); r && r->dirty)
            FlushMask(r, l);
    Orig<void(STDMETHODCALLTYPE*)(List*, UINT, const D3D12_RESOURCE_BARRIER*)>(kOldBarrier)(l, n, b);
}
void STDMETHODCALLTYPE HkBarrier(List* l, UINT32 n, const void* groups) {
    Inside in;
    if (g_maskWant.load(std::memory_order_relaxed))
        if (Rec* r = Find(l); r && r->dirty)
            FlushMask(r, l);
    Orig<void(STDMETHODCALLTYPE*)(List*, UINT32, const void*)>(kBarrier)(l, n, groups);
}
void NotePass(Rec* r, const D3D12_CPU_DESCRIPTOR_HANDLE* h, BOOL range, const D3D12_CPU_DESCRIPTOR_HANDLE* depth);
void STDMETHODCALLTYPE HkTargets(List* l, UINT n, const D3D12_CPU_DESCRIPTOR_HANDLE* h, BOOL range,
                                 const D3D12_CPU_DESCRIPTOR_HANDLE* depth) {
    Inside in;
    int at = g_rtvAt.load(std::memory_order_acquire);
    if (Rec* r = g_maskWant.load(std::memory_order_relaxed) && at >= 0 ? Find(l) : nullptr) {
        if (r->dirty)
            FlushMask(r, l);
        r->maskTargets = r->pass = false;
        r->targets = 0;
        for (UINT i = 0; h && i < n && i < 4; ++i) {  // the host makes the views right before this call, on this thread
            SIZE_T p = range ? h[0].ptr + SIZE_T(i) * g_rtvSize : h[i].ptr;
            r->target[r->targets++] = *reinterpret_cast<ID3D12Resource**>(p + at);
        }
        if (n == 2 && h && depth && depth->ptr && r->target[0] && r->target[1] && g_redrawTable.count.load(std::memory_order_relaxed))
            NotePass(r, h, range, depth);
    }
    Orig<void(STDMETHODCALLTYPE*)(List*, UINT, const D3D12_CPU_DESCRIPTOR_HANDLE*, BOOL, const D3D12_CPU_DESCRIPTOR_HANDLE*)>(
        kTargets)(l, n, h, range, depth);
}
void* const kHooks[kSlots] = {
    reinterpret_cast<void*>(&HkClose),    reinterpret_cast<void*>(&HkReset),     reinterpret_cast<void*>(&HkClearState),
    reinterpret_cast<void*>(&HkDraw),     reinterpret_cast<void*>(&HkDrawIndexed), reinterpret_cast<void*>(&HkDispatch),
    reinterpret_cast<void*>(&HkSetPso),   reinterpret_cast<void*>(&HkIndirect),  reinterpret_cast<void*>(&HkSetState1),
    reinterpret_cast<void*>(&HkRays),     reinterpret_cast<void*>(&HkMesh),      reinterpret_cast<void*>(&HkOldBarrier),
    reinterpret_cast<void*>(&HkTargets),  reinterpret_cast<void*>(&HkBarrier)};

ID3D12Device* g_device = nullptr;
uint64_t g_frequency = 0;
uint64_t Presents();

ID3D12Resource* MakeTarget(uint64_t w, uint32_t h, DXGI_FORMAT f, bool depth) {
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC d{};
    d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    d.Width = w, d.Height = h, d.DepthOrArraySize = d.MipLevels = 1, d.Format = f, d.SampleDesc.Count = 1;
    d.Flags = depth ? D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL : D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    D3D12_CLEAR_VALUE cv{};
    cv.Format = f;
    ID3D12Resource* t = nullptr;
    g_device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, depth ? D3D12_RESOURCE_STATE_DEPTH_WRITE : D3D12_RESOURCE_STATE_RENDER_TARGET,
                                      &cv, __uuidof(ID3D12Resource), reinterpret_cast<void**>(&t));
    return t;
}
ID3D12DescriptorHeap* MakeHeap(D3D12_DESCRIPTOR_HEAP_TYPE type, UINT n) {
    D3D12_DESCRIPTOR_HEAP_DESC hd{};
    hd.Type = type, hd.NumDescriptors = n;
    ID3D12DescriptorHeap* h = nullptr;
    g_device->CreateDescriptorHeap(&hd, __uuidof(ID3D12DescriptorHeap), reinterpret_cast<void**>(&h));
    return h;
}

// Two targets and a depth buffer were set: are they the mask's? Then their views are kept (the host reuses the places) so
// that Again can set them back.
void NotePass(Rec* r, const D3D12_CPU_DESCRIPTOR_HANDLE* h, BOOL range, const D3D12_CPU_DESCRIPTOR_HANDLE* depth) {
    D3D12_RESOURCE_DESC a = r->target[0]->GetDesc();
    if (a.Format != DXGI_FORMAT_R8G8B8A8_UNORM || a.SampleDesc.Count != 1 || a.MipLevels != 1 || g_dsvAt < 0)
        return;
    D3D12_RESOURCE_DESC b = r->target[1]->GetDesc();
    if (b.Format != DXGI_FORMAT_R8G8_UNORM || b.Width != a.Width || b.Height != a.Height)
        return;
    auto* z = *reinterpret_cast<ID3D12Resource**>(depth->ptr + g_dsvAt.load());
    if (!z)
        return;
    if (!g_detailReady.load(std::memory_order_acquire)) {
        std::lock_guard<std::mutex> lock(g_maskMutex);
        Detail& d = g_detail;
        if (d.failed)
            return;
        if (!d.color) {
            D3D12_RESOURCE_DESC zd = z->GetDesc();
            DXGI_FORMAT f = zd.Format == DXGI_FORMAT_R32G8X24_TYPELESS || zd.Format == DXGI_FORMAT_D32_FLOAT_S8X24_UINT ? DXGI_FORMAT_D32_FLOAT_S8X24_UINT
                            : zd.Format == DXGI_FORMAT_R32_TYPELESS || zd.Format == DXGI_FORMAT_D32_FLOAT ? DXGI_FORMAT_D32_FLOAT
                            : zd.Format == DXGI_FORMAT_R24G8_TYPELESS || zd.Format == DXGI_FORMAT_D24_UNORM_S8_UINT ? DXGI_FORMAT_D24_UNORM_S8_UINT
                                                                                                                    : DXGI_FORMAT_UNKNOWN;
            if (f != DXGI_FORMAT_UNKNOWN) {
                d.color = MakeTarget(a.Width, a.Height, a.Format, false), d.aux = MakeTarget(a.Width, a.Height, b.Format, false);
                d.depth = MakeTarget(a.Width, a.Height, f, true);
                d.rtvs = MakeHeap(D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 2), d.dsvs = MakeHeap(D3D12_DESCRIPTOR_HEAP_TYPE_DSV, 1);
                d.savedRtvs = MakeHeap(D3D12_DESCRIPTOR_HEAP_TYPE_RTV, kRecs * 2), d.savedDsvs = MakeHeap(D3D12_DESCRIPTOR_HEAP_TYPE_DSV, kRecs);
            }
            d.failed = !d.color || !d.aux || !d.depth || !d.rtvs || !d.dsvs || !d.savedRtvs || !d.savedDsvs;
            LOG_I("gpu: details picture %llux%u, the game's depth format %d: %s", (unsigned long long)a.Width, a.Height, int(zd.Format), d.failed ? "not possible" : "ready");
            if (d.failed)
                return;
            D3D12_CPU_DESCRIPTOR_HANDLE v = d.rtvs->GetCPUDescriptorHandleForHeapStart();
            g_device->CreateRenderTargetView(d.color, nullptr, v);
            v.ptr += g_rtvSize;
            g_device->CreateRenderTargetView(d.aux, nullptr, v);
            g_device->CreateDepthStencilView(d.depth, nullptr, d.dsvs->GetCPUDescriptorHandleForHeapStart());
            d.stencil = f != DXGI_FORMAT_D32_FLOAT;
            d.width = a.Width, d.height = a.Height;
            g_detailReady.store(true, std::memory_order_release);
        }
    }
    if (a.Width != g_detail.width || a.Height != g_detail.height)
        return;  // another resolution since: no details until the core is loaded again
    SIZE_T at = SIZE_T(r - g_recs);
    D3D12_CPU_DESCRIPTOR_HANDLE rtv = g_detail.savedRtvs->GetCPUDescriptorHandleForHeapStart(), dsv = g_detail.savedDsvs->GetCPUDescriptorHandleForHeapStart();
    rtv.ptr += at * 2 * g_rtvSize, dsv.ptr += at * g_dsvSize;
    for (UINT i = 0; i < 2; ++i, rtv.ptr += g_rtvSize)
        g_device->CopyDescriptorsSimple(1, rtv, range ? D3D12_CPU_DESCRIPTOR_HANDLE{h[0].ptr + SIZE_T(i) * g_rtvSize} : h[i], D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    g_device->CopyDescriptorsSimple(1, dsv, *depth, D3D12_DESCRIPTOR_HEAP_TYPE_DSV);
    r->pass = true;
}

// The finished details picture beside the finished mask. g_maskMutex held.
void CopyDetail(List* l) {
    MaskCopy& c = g_detailCopy;
    if (!g_detailReady.load(std::memory_order_acquire))
        return;
    if (!c.tex) {
        D3D12_HEAP_PROPERTIES hp{};
        hp.Type = D3D12_HEAP_TYPE_DEFAULT;
        c.desc = g_detail.color->GetDesc(), c.desc.Flags = D3D12_RESOURCE_FLAG_NONE;
        if (FAILED(g_device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &c.desc, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                     __uuidof(ID3D12Resource), reinterpret_cast<void**>(&c.tex)))) {
            c.tex = nullptr;
            return;
        }
        c.target = -1;
    }
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition = {g_detail.color, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE};
    auto barrier = Orig<void(STDMETHODCALLTYPE*)(List*, UINT, const D3D12_RESOURCE_BARRIER*)>(kOldBarrier);
    barrier(l, 1, &b);
    l->CopyResource(c.tex, g_detail.color);
    std::swap(b.Transition.StateBefore, b.Transition.StateAfter);
    barrier(l, 1, &b);
    c.present = Presents(), c.copies++, c.seq = g_maskSeq.load(std::memory_order_relaxed), c.thread = GetCurrentThreadId();
}

void FlushMask(Rec* r, List* l) {
    r->dirty = false;
    std::lock_guard<std::mutex> lock(g_maskMutex);
    if (r->detail && r->pass)
        CopyDetail(l);
    for (int i = 0; i < r->targets; ++i) {
        ID3D12Resource* from = r->target[i];
        if (!from)
            continue;
        D3D12_RESOURCE_DESC d = from->GetDesc();
        if (d.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || d.SampleDesc.Count != 1)
            continue;
#if SKYLINE_DEBUG
        g_flushes[g_flushCount++ % 64] = {from, l, r->pso, Presents(), GetCurrentThreadId(), uint32_t(d.Width), r->maskDraws, i, int(d.Format)};
#endif
        // The copy of this very target; else a free one; else the same kind's that was not used for longest.
        MaskCopy *c = nullptr, *idle = nullptr;
        for (MaskCopy& e : g_maskCopies) {
            if (!e.tex) {
                c = &e;
                break;
            }
            if (e.target != i || e.desc.Width != d.Width || e.desc.Height != d.Height || e.desc.Format != d.Format ||
                e.desc.MipLevels != d.MipLevels || e.desc.DepthOrArraySize != d.DepthOrArraySize)
                continue;
            if (e.from == from) {
                c = &e;
                break;
            }
            if (!idle || e.present < idle->present)
                idle = &e;
        }
        if (idle && (!c || (!c->tex && idle->present + 8 < Presents())))
            c = idle;
        if (!c)
            continue;
        if (!c->tex) {
            D3D12_HEAP_PROPERTIES hp{};
            hp.Type = D3D12_HEAP_TYPE_DEFAULT;
            D3D12_RESOURCE_DESC own = d;
            own.Alignment = 0;
            own.Flags = D3D12_RESOURCE_FLAG_NONE;
            own.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
            if (FAILED(g_device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &own, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                         __uuidof(ID3D12Resource), reinterpret_cast<void**>(&c->tex)))) {
                c->tex = nullptr;
                continue;
            }
            c->desc = d, c->target = i;
            LOG_I("gpu: entity mask target %d of %d: %llux%u, format %d, %u mips, %u layers", i, r->targets,
                  (unsigned long long)d.Width, d.Height, int(d.Format), d.MipLevels, d.DepthOrArraySize);
        }
        D3D12_RESOURCE_BARRIER b{};
        b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b.Transition.pResource = from;
        b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        b.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
        b.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
        auto barrier = Orig<void(STDMETHODCALLTYPE*)(List*, UINT, const D3D12_RESOURCE_BARRIER*)>(kOldBarrier);
        barrier(l, 1, &b);
        l->CopyResource(c->tex, from);
        std::swap(b.Transition.StateBefore, b.Transition.StateAfter);
        barrier(l, 1, &b);
        c->from = from;
        c->present = Presents();
        c->thread = GetCurrentThreadId();
        // Which camera the picture was made with: the newest one at this moment or the one before it, depending on who
        // was faster (measured 2026-12-15 with tools/re/viewfit.py). Pictures follow each other one by one, so the
        // number counts up and is only held inside those two.
        if (i == 0 && d.Width >= g_maskWidth) {
            uint64_t newest = g_frameSeq.load(std::memory_order_relaxed), f = g_maskSeq.load(std::memory_order_relaxed) + 1;
            f = newest ? std::clamp(f, newest - 1, newest) : 0;
            g_maskWidth = d.Width;
            g_maskSeq.store(f, std::memory_order_relaxed);
        }
        c->seq = g_maskSeq.load(std::memory_order_relaxed);
        c->copies++;
    }
    r->maskDraws = 0;
}

// Throws with the reason. The table must be the D3D12 runtime's own (every entry points into d3d12core.dll).
void Install() {
    if (g_hooked)
        return;
    SkyGfxInfo info{};
    info.structSize = sizeof info;
    core::Host()->GetGfxInfo(&info);
    auto* queue = static_cast<ID3D12CommandQueue*>(info.queue);
    if (!queue || !(info.flags & 8))
        throw std::runtime_error("the game isn't drawing yet");
    if (!g_device && FAILED(queue->GetDevice(__uuidof(ID3D12Device), reinterpret_cast<void**>(&g_device))))
        throw std::runtime_error("no device");
    if (FAILED(queue->GetTimestampFrequency(&g_frequency)) || !g_frequency)
        throw std::runtime_error("the graphics queue has no timestamps");
    if (!g_queries) {
        D3D12_QUERY_HEAP_DESC qd{};
        qd.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
        qd.Count = kMarks;
        D3D12_HEAP_PROPERTIES hp{};
        hp.Type = D3D12_HEAP_TYPE_READBACK;
        D3D12_RESOURCE_DESC rd{};
        rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        rd.Width = kMarks * 8ull;
        rd.Height = rd.DepthOrArraySize = rd.MipLevels = 1;
        rd.SampleDesc.Count = 1;
        rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        if (FAILED(g_device->CreateQueryHeap(&qd, __uuidof(ID3D12QueryHeap), reinterpret_cast<void**>(&g_queries))) ||
            FAILED(g_device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                     __uuidof(ID3D12Resource), reinterpret_cast<void**>(&g_times))) ||
            FAILED(g_times->Map(0, nullptr, reinterpret_cast<void**>(&g_timesCpu))))
            throw std::runtime_error("can't make the timestamp buffers");
    }
    ID3D12CommandAllocator* alloc = nullptr;
    ID3D12GraphicsCommandList* list = nullptr;
    ID3D12GraphicsCommandList7* newest = nullptr;
    HRESULT hr = g_device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, __uuidof(ID3D12CommandAllocator),
                                                  reinterpret_cast<void**>(&alloc));
    if (SUCCEEDED(hr))
        hr = g_device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc, nullptr, __uuidof(ID3D12GraphicsCommandList),
                                         reinterpret_cast<void**>(&list));
    if (SUCCEEDED(hr))
        hr = list->QueryInterface(__uuidof(ID3D12GraphicsCommandList7), reinterpret_cast<void**>(&newest));
    bool same = SUCCEEDED(hr) && static_cast<void*>(newest) == static_cast<void*>(list);
    void** table = list ? *reinterpret_cast<void***>(list) : nullptr;
    if (list)
        list->Close();
    if (newest)
        newest->Release();
    if (list)
        list->Release();
    if (alloc)
        alloc->Release();
    if (!same)
        throw std::runtime_error("the command lists have another layout than expected");
    HMODULE core12 = GetModuleHandleW(L"d3d12core.dll");
    for (int i = 0; i < kSlots; ++i) {
        HMODULE owner = nullptr;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           static_cast<LPCWSTR>(table[kIndex[i]]), &owner);
        if (!core12 || owner != core12)
            throw std::runtime_error("the command lists' table is not d3d12core's own (slot " + std::to_string(kIndex[i]) + ")");
        g_orig[i] = table[kIndex[i]];
    }
    DWORD old = 0, ignored;
    if (!VirtualProtect(table, kTableSize * sizeof(void*), PAGE_READWRITE, &old))
        throw std::runtime_error("the command lists' table can't be written");
    g_table = table;
    for (int i = 0; i < kSlots; ++i)
        InterlockedExchangePointer(&table[kIndex[i]], kHooks[i]);
    VirtualProtect(table, kTableSize * sizeof(void*), old, &ignored);
    g_hooked = true;
    // Where a target view holds its resource: make one, look for the resource in it.
    {
        g_rtvSize = g_device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
        D3D12_DESCRIPTOR_HEAP_DESC hd{};
        hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
        hd.NumDescriptors = 1;
        ID3D12DescriptorHeap* heap = nullptr;
        ID3D12Resource* tex = nullptr;
        D3D12_HEAP_PROPERTIES hp{};
        hp.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC rd{};
        rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        rd.Width = rd.Height = 16;
        rd.DepthOrArraySize = rd.MipLevels = 1;
        rd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        rd.SampleDesc.Count = 1;
        rd.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
        if (SUCCEEDED(g_device->CreateDescriptorHeap(&hd, __uuidof(ID3D12DescriptorHeap), reinterpret_cast<void**>(&heap))) &&
            SUCCEEDED(g_device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_RENDER_TARGET, nullptr,
                                                        __uuidof(ID3D12Resource), reinterpret_cast<void**>(&tex)))) {
            D3D12_CPU_DESCRIPTOR_HANDLE h = heap->GetCPUDescriptorHandleForHeapStart();
            g_device->CreateRenderTargetView(tex, nullptr, h);
            uint64_t w[32] = {};
            if (g_rtvSize >= 8 && g_rtvSize <= sizeof w && probe::Read(h.ptr, w, g_rtvSize))
                for (UINT i = 0; i < g_rtvSize / 8; ++i)
                    if (w[i] == reinterpret_cast<uint64_t>(tex))
                        g_rtvAt = int(i * 8);
        }
        if (tex)
            tex->Release();
        if (heap)
            heap->Release();
        heap = nullptr, tex = nullptr;
        g_dsvSize = g_device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_DSV);
        hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV;
        rd.Format = DXGI_FORMAT_D32_FLOAT, rd.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
        if (SUCCEEDED(g_device->CreateDescriptorHeap(&hd, __uuidof(ID3D12DescriptorHeap), reinterpret_cast<void**>(&heap))) &&
            SUCCEEDED(g_device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_DEPTH_WRITE, nullptr,
                                                        __uuidof(ID3D12Resource), reinterpret_cast<void**>(&tex)))) {
            D3D12_CPU_DESCRIPTOR_HANDLE h = heap->GetCPUDescriptorHandleForHeapStart();
            g_device->CreateDepthStencilView(tex, nullptr, h);
            uint64_t w[32] = {};
            if (g_dsvSize >= 8 && g_dsvSize <= sizeof w && probe::Read(h.ptr, w, g_dsvSize))
                for (UINT i = 0; i < g_dsvSize / 8; ++i)
                    if (w[i] == reinterpret_cast<uint64_t>(tex))
                        g_dsvAt = int(i * 8);
        }
        if (tex)
            tex->Release();
        if (heap)
            heap->Release();
        LOG_I("gpu: target views are %u bytes, the resource is at %d", g_rtvSize, g_rtvAt.load());
    }
    uint64_t before = g_calls.load();
    for (int i = 0; i < 100 && g_calls.load() == before; ++i)
        Sleep(10);
    LOG_I("gpu: command lists hooked (table %p), %llu draws and dispatches seen so far", static_cast<void*>(table),
          (unsigned long long)(g_calls.load() - before));
    if (g_calls.load() == before)
        throw std::runtime_error("the game's draws don't pass through the hook");
}

// ---- names: pipeline -> the host's key for it (a String in the struct that holds the pipeline) -> the shaders' containers
struct Shader {
    std::string name;  // "PS_PedTextured"
};
std::mutex g_mutex;                              // the maps below, one snapshot at a time
std::map<std::string, std::string> g_names;      // shader hash -> name
std::unordered_map<void*, std::string> g_keys;   // pipeline -> key
std::set<std::string> g_offKeys;
std::atomic<bool> g_busy{false};
std::string g_lastFile, g_lastError;
std::thread g_worker;

bool Hex(const char* p, size_t n) {
    for (size_t i = 0; i < n; ++i)
        if (!((p[i] >= '0' && p[i] <= '9') || (p[i] >= 'a' && p[i] <= 'f')))
            return false;
    return true;
}

std::string EntryName(const std::vector<uint8_t>& c) {
    auto word = [](uint8_t ch) { return isalnum(ch) || ch == '_'; };
    for (size_t i = 0; i + 8 < c.size(); ++i) {
        if (c[i + 1] != 'S' || c[i + 2] != '_' || !strchr("VPCMHDGA", c[i]) || !c[i] || (i && word(c[i - 1])))
            continue;
        size_t e = i;
        while (e < c.size() && e - i < 200 && word(c[e]))
            ++e;
        if (e - i < 6 || e == c.size() || c[e])
            continue;
        std::string n(c.begin() + i, c.begin() + e);
        if (n.size() > 17 && n.ends_with("_Wrapped") && n[n.size() - 17] == '_' && Hex(&n[n.size() - 16], 8))
            n.resize(n.size() - 17);
        return n;
    }
    return "";
}

// The game's memory cap (a cgroup set by the launcher) and what it uses of it, swap included.
// False when there is no cap or it can't be read.
bool MemoryLeft(double& leftGb, double& capGb) {
    auto file = [](const std::string& f) {
        std::ifstream in(core::Widen("Z:" + f).c_str(), std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(in), {});
    };
    std::string dir = file("/proc/self/cgroup");
    size_t at = dir.find("0::/");
    if (at == std::string::npos)
        return false;
    dir = "/sys/fs/cgroup" + dir.substr(at + 3, dir.find('\n', at) - at - 3) + "/";
    double cap = atof(file(dir + "memory.max").c_str()), swapCap = atof(file(dir + "memory.swap.max").c_str());
    std::string stat = "\n" + file(dir + "memory.stat");
    auto field = [&](const char* name) {
        size_t f = stat.find(std::string("\n") + name + " ");
        return f == std::string::npos ? 0.0 : atof(stat.c_str() + f + strlen(name) + 2);
    };
    double used = field("anon") + field("shmem") + atof(file(dir + "memory.swap.current").c_str());
    if (cap <= 0 || used <= 0)
        return false;
    capGb = (cap + swapCap) / 1e9, leftGb = capGb - used / 1e9;
    return true;
}

void NamesFile(bool save) {
    std::wstring f = std::wstring(core::Host()->home) + L"snapshots\\shader-names.tsv";
    if (save) {
        CreateDirectoryW((std::wstring(core::Host()->home) + L"snapshots").c_str(), nullptr);
        std::ofstream o(f.c_str(), std::ios::binary);
        for (auto& [h, n] : g_names)
            o << h << '\t' << n << '\n';
        return;
    }
    std::ifstream in(f.c_str(), std::ios::binary);
    for (std::string l; std::getline(in, l);)
        if (size_t t = l.find('\t'); t == 16 && Hex(l.data(), 16))
            g_names[l.substr(0, 16)] = l.substr(17);
}

// What a pass writes down. All of it lies in one block of fixed size that the pass leaves out: in ordinary heap memory
// the pass read its own list of hits, took the pipelines in it for new hits, and grew until the game was killed for
// its memory (2026-12-15 20:04 and 20:10; tests/gpu-test shows it with the old code).
struct Scratch {
    static constexpr size_t kPart = 1 << 20, kHits = 1 << 18, kFound = 1 << 18;
    struct Hit {
        uint64_t at, notPso;  // the pipeline's address inverted: never a hit itself
    };
    struct Block {
        uint64_t part[kPart / 8];
        Hit hits[kHits];
        uint64_t found[kFound];
    };
    Block* b = static_cast<Block*>(VirtualAlloc(nullptr, sizeof(Block), MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    size_t hits = 0, found = 0;
    bool full = false;
    Scratch() {
        if (!b)
            throw std::runtime_error("no memory for the search");
    }
    ~Scratch() { VirtualFree(b, 0, MEM_RELEASE); }
    Scratch(const Scratch&) = delete;
    Scratch& operator=(const Scratch&) = delete;
};

// One pass over the process's memory (read safely): where `wanted` pipelines are pointed to and, if asked, every
// shader container ("DXBC"). Allocates nothing while it runs.
void Pass(const std::set<void*>& wanted, Scratch& out, bool containers) {
    uint64_t lo = wanted.empty() ? ~0ull : uint64_t(*wanted.begin()), hi = wanted.empty() ? 0 : uint64_t(*wanted.rbegin());
    constexpr size_t kPart = Scratch::kPart;
    uint64_t* buf = out.b->part;
    const uintptr_t own = reinterpret_cast<uintptr_t>(out.b), ownEnd = own + sizeof(Scratch::Block);
    out.hits = out.found = 0;
    MEMORY_BASIC_INFORMATION mi;
    for (uintptr_t a = 0x10000; a < 0x7FFFFFFF0000ull && !core::Stopping();) {
        if (!VirtualQuery(reinterpret_cast<void*>(a), &mi, sizeof mi))
            break;
        uintptr_t base = reinterpret_cast<uintptr_t>(mi.BaseAddress), end = base + mi.RegionSize;
        a = end;
        if (mi.State != MEM_COMMIT || (mi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) || !(mi.Protect & 0xEE) || mi.Type == MEM_IMAGE)
            continue;
        if (base < ownEnd && end > own)
            continue;
        for (uintptr_t c = base; c < end && !core::Stopping(); c += kPart) {
            size_t n = std::min<size_t>(kPart, end - c) / 8;
            if (!probe::Read(c, buf, n * 8))
                continue;
            for (size_t i = 0; i < n; ++i) {
                uint64_t q = buf[i];
                if (q >= lo && q <= hi && wanted.count(reinterpret_cast<void*>(q))) {
                    if (out.hits < Scratch::kHits)
                        out.b->hits[out.hits++] = {c + i * 8, ~q};
                    else
                        out.full = true;
                }
                if (containers && (uint32_t(q) == 0x43425844 || uint32_t(q >> 32) == 0x43425844)) {
                    if (out.found < Scratch::kFound)
                        out.b->found[out.found++] = c + i * 8 + (uint32_t(q) == 0x43425844 ? 0 : 4);
                    else
                        out.full = true;
                }
            }
        }
    }
}

// True when there were more pointers than fit: asking again finds more.
bool Resolve(const std::set<void*>& psos) {
    std::set<void*> missing;
    for (void* p : psos)
        if (p && !g_keys.count(p))
            missing.insert(p);
    if (missing.empty())
        return false;
    if (g_names.empty())
        NamesFile(false);
    double left = 0, cap = 0;
    if (MemoryLeft(left, cap)) {
        LOG_I("gpu: %.1f of %.1f GB left under the game's memory cap", left, cap);
        if (left < 1.5)
            throw std::runtime_error("the game is almost out of memory");
    }
    Scratch scratch;
    bool first = g_names.empty();
    Pass(missing, scratch, first);
    std::map<void*, std::pair<int, std::string>> best;  // the key nearest to the pointer
    std::map<void*, std::pair<int, std::vector<std::string>>> lists;
    for (size_t n = 0; n < scratch.hits; ++n) {
        uintptr_t at = scratch.b->hits[n].at;
        void* pso = reinterpret_cast<void*>(~scratch.b->hits[n].notPso);
        uint64_t s[128] = {};
        if (!probe::Read(at - 512, s, sizeof s))
            continue;
        for (int i = 0; i + 1 < 128; ++i) {  // Vec<Arc<Shader>>: pointer, length; a Shader holds its hash as a String
            uint64_t len = s[i + 1], e[4];
            if (len < 1 || len > 4 || s[i] < 0x10000 || s[i] >> 47 || s[i] % 8 || !probe::Read(s[i], e, len * 8))
                continue;
            std::vector<std::string> hs;
            for (uint64_t k = 0; k < len; ++k) {
                uint64_t o[16];
                char t[16];
                if (e[k] < 0x10000 || e[k] >> 47 || e[k] % 8 || !probe::Read(e[k], o, sizeof o))
                    break;
                for (int j = 0; j + 1 < 16; ++j)
                    if (o[j + 1] == 16 && o[j] >= 0x10000 && !(o[j] >> 47) && probe::Read(o[j], t, 16) && Hex(t, 16)) {
                        hs.emplace_back(t, 16);
                        break;
                    }
            }
            int d = std::abs(i - 64);
            if (hs.size() == len)
                if (auto it = lists.find(pso); it == lists.end() || d < it->second.first)
                    lists[pso] = {d, hs};
        }
        for (int i = 0; i + 1 < 128; ++i) {  // a Rust String holds its pointer, then its length
            uint64_t len = s[i + 1];
            char t[192];
            if (len < 32 || len > 160 || len % 16 || s[i] < 0x10000 || s[i] >> 47 || !probe::Read(s[i], t, len) || !Hex(t, len))
                continue;
            int d = std::abs(i - 64);
            auto it = best.find(pso);
            if (it == best.end() || d < it->second.first)
                best[pso] = {d, std::string(t, len)};
        }
    }
    bool unknown = false;
    for (auto& [pso, k] : best) {
        g_keys[pso] = k.second;
    }
    for (auto& [pso, l] : lists) {
        std::string joined;  // the same shaders with another state are one job: what the page names and switches
        for (const std::string& h : l.second)
            joined += h, unknown |= !g_names.count(h);
        if (joined.size() == 16)
            joined += "0000000000000000";
        g_keys[pso] = joined;
    }
    size_t hits = scratch.hits;
    if (unknown && !first)
        Pass({}, scratch, true);
    size_t before = g_names.size();
    std::vector<uint8_t> c;
    for (size_t k = 0; k < scratch.found; ++k) {
        uintptr_t at = scratch.b->found[k];
        uint32_t h[8];
        if (core::Stopping() || !probe::Read(at, h, sizeof h) || h[5] != 1 || h[6] < 0x100 || h[6] > 0x400000 || h[7] > 64)
            continue;
        c.resize(h[6]);
        if (!probe::Read(at, c.data(), c.size()))
            continue;
        std::string n = EntryName(c);
        uint8_t d[32];
        blake3::Hash(c.data(), c.size(), d);
        char t[17];
        for (int i = 0; i < 8; ++i)
            snprintf(t + i * 2, 3, "%02x", d[i]);
        g_names.emplace(t, n);
    }
    if (scratch.found)
        for (auto& [pso, l] : lists)
            for (const std::string& h : l.second)
                g_names.emplace(h, "");
    if (g_names.size() != before)
        NamesFile(true);
    LOG_I("gpu: %zu new pipelines: shaders found for %zu, a label for %zu, %zu shader names known (%zu pointers, %zu containers read%s)", missing.size(), lists.size(), best.size(),
          g_names.size(), hits, scratch.found, scratch.full ? "; more than fit" : "");
    return scratch.full;
}

#if SKYLINE_DEBUG
void ApplyOff() {  // g_mutex held
    OffTable* t = g_off.load() == &g_offTables[0] ? &g_offTables[1] : &g_offTables[0];
    for (auto& e : t->at)
        e.store(nullptr, std::memory_order_relaxed);
    int n = 0;
    for (auto& [pso, key] : g_keys)
        if (g_offKeys.count(key))
            for (uint32_t i = HashPtr(pso), k = 0; k < 64; ++k, i = (i + 1) % OffTable::kSize)
                if (!t->at[i].load(std::memory_order_relaxed)) {
                    t->at[i].store(pso, std::memory_order_relaxed), ++n;
                    break;
                }
    t->count.store(n, std::memory_order_relaxed);
    g_off.store(t, std::memory_order_release);
}
#endif

uint64_t Presents() {
    SkyGfxInfo info{};
    info.structSize = sizeof info;
    core::Host()->GetGfxInfo(&info);
    return info.presents;
}

#if SKYLINE_DEBUG
void Snapshot() {
    std::lock_guard<std::mutex> lock(g_mutex);
    Install();
    constexpr uint64_t kFrames = 6;
    memset(g_timesCpu, 0, kMarks * 8ull);
    g_nextChunk = 0, g_lost = 0, g_lists = 0, g_unclosed = 0;
    uint64_t skipped = g_skipped.load();
    float scale = 1;
    if (addr::time_scale)
        probe::Read(addr::time_scale.at, &scale, sizeof scale);
    LARGE_INTEGER f, t0, t1;
    QueryPerformanceFrequency(&f);
    auto wait = [](uint64_t until, int ms) {
        for (int i = 0; i < ms && Presents() < until && !core::Stopping(); ++i)
            Sleep(1);
        return Presents() >= until;
    };
    uint64_t p0 = Presents();
    if (!wait(p0 + 1, 3000))
        throw std::runtime_error("the game isn't drawing");
    p0 = Presents();
    QueryPerformanceCounter(&t0);
    g_active.store(true, std::memory_order_release);
    bool drew = wait(p0 + kFrames, 8000);
    g_active.store(false, std::memory_order_release);
    QueryPerformanceCounter(&t1);
    uint64_t frames = Presents() - p0;
    if (!drew || !frames)
        throw std::runtime_error("the game stopped drawing");
    wait(p0 + frames + 12, 3000);  // the lists are closed and have run
    Sleep(100);

    struct Job {
        double ms = 0;
        uint64_t calls = 0;
        uint8_t kind = 0;
    };
    std::map<std::pair<void*, uint8_t>, Job> jobs;
    double busy[2] = {};
    uint32_t used = std::min(g_nextChunk.load() * kChunk, kMarks), untimed = 0;
    std::set<void*> psos;
    for (uint32_t i = 0; i < used; ++i) {
        const Mark& m = g_marks[i];
        if (g_timesCpu[i] == 0 || m.kind == kEnd || m.next == kNone || m.next >= kMarks)
            continue;
        uint64_t a = g_timesCpu[i], b = g_timesCpu[m.next];
        if (b < a) {
            ++untimed;
            continue;
        }
        double ms = double(b - a) * 1000.0 / double(g_frequency);
        Job& j = jobs[{m.pso, m.queue}];
        j.ms += ms, j.calls += m.calls, j.kind = m.kind;
        busy[m.queue == D3D12_COMMAND_LIST_TYPE_COMPUTE] += ms;
        psos.insert(m.pso);
    }
    psos.erase(nullptr);
    Resolve(psos);
    ApplyOff();

    struct Out {
        Job j;
        int pipelines = 0;
    };
    std::map<std::pair<std::string, uint8_t>, Out> merged;
    for (auto& [id, j] : jobs) {
        auto k = g_keys.find(id.first);
        Out& o = merged[{k == g_keys.end() ? "" : k->second, id.second}];
        o.j.ms += j.ms, o.j.calls += j.calls, o.j.kind = std::max(o.j.kind, j.kind), o.pipelines++;
    }
    json list = json::array();
    for (auto& [id, o] : merged) {
        json shaders = json::array();
        for (size_t i = 0; i < id.first.size(); i += 16) {
            std::string h = id.first.substr(i, 16);
            if (auto n = g_names.find(h); n != g_names.end() && !n->second.empty())
                shaders.push_back({{"hash", h}, {"name", n->second}});
        }
        list.push_back({{"key", id.first},
                        {"queue", id.second == D3D12_COMMAND_LIST_TYPE_COMPUTE ? "compute" : "graphics"},
                        {"ms", o.j.ms / double(frames)},
                        {"calls", double(o.j.calls) / double(frames)},
                        {"rays", o.j.kind == kRayJob},
                        {"pipelines", o.pipelines},
                        {"shaders", shaders}});
    }
    SYSTEMTIME st;
    GetLocalTime(&st);
    char name[64], when[32];
    snprintf(name, sizeof name, "gpu-%04d%02d%02d-%02d%02d%02d.json", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    snprintf(when, sizeof when, "%02d:%02d:%02d", st.wHour, st.wMinute, st.wSecond);
    json out = {{"time", when},
                {"frames", frames},
                {"frame_ms", double(t1.QuadPart - t0.QuadPart) * 1000.0 / double(f.QuadPart) / double(frames)},
                {"graphics_ms", busy[0] / double(frames)},
                {"compute_ms", busy[1] / double(frames)},
                {"focus", scale > 0.3f && scale < 0.45f},
                {"lists", g_lists.load()},
                {"lost", g_lost.load()},
                {"untimed", untimed},
                {"skipped", g_skipped.load() - skipped},
                {"off", g_offKeys},
                {"jobs", list}};
    std::ofstream((std::wstring(core::Host()->home) + L"snapshots\\" + core::Widen(name)).c_str(), std::ios::binary) << out.dump();
    g_lastFile = name;
    LOG_I("gpu: snapshot %s: %llu frames, %.1f ms a frame, graphics %.1f ms, compute %.1f ms, %zu jobs, %u lists, %u marks, %u lost%s",
          name, (unsigned long long)frames, out["frame_ms"].get<double>(), busy[0] / double(frames), busy[1] / double(frames),
          list.size(), g_lists.load(), used, g_lost.load(), out["focus"].get<bool>() ? ", in Focus" : "");
}
#endif

}  // namespace

namespace {
// Finds the mask's pipelines among those the game draws with now. Worker thread.
void FindMask() {
    std::lock_guard<std::mutex> lock(g_mutex);
    Install();
    if (g_rtvAt < 0)
        throw std::runtime_error("the target views have another layout than expected");
    uint64_t p0 = Presents();
    g_collect = true;
    for (int i = 0; i < 3000 && Presents() < p0 + 8 && !core::Stopping(); ++i)
        Sleep(1);
    g_collect = false;
    std::set<void*> psos;
    {
        std::lock_guard<std::mutex> refs(g_refMutex);
        psos.insert(g_refs.begin(), g_refs.end());
    }
    for (int i = 0; i < 4 && Resolve(psos) && !core::Stopping(); ++i) {
    }
    // The last one makes the finished full-size mask from the small one (with the game's own upscaling); without it the
    // bodies are drawn in full size too. MaskTexture takes the largest.
    static const std::set<std::string> kNames = {"PS_PedEntityMaskD", "PS_PedEntityMask", "PS_SmhPedEntityMask", "PS_TAA2_UpscaleEntityMask"};
    static const std::set<std::string> kAgain = {"PS_PedEntityMaskD", "PS_PedEntityMask", "PS_SmhPedEntityMask", "PS_EntityMask", "PS_TwoLayerEntityMask"};
    for (auto& [pso, key] : g_keys) {
        bool yes = false;
        for (size_t at = 0; at + 16 <= key.size(); at += 16)
            if (auto it = g_names.find(key.substr(at, 16)); it != g_names.end())
                yes |= kAgain.count(it->second) > 0;
        if (OffTable* t = yes ? &g_redrawTable : &g_otherTable; !InTable(t, pso))
            for (uint32_t i = HashPtr(pso), k = 0; k < 64; ++k, i = (i + 1) % OffTable::kSize)
                if (!t->at[i].load(std::memory_order_relaxed)) {
                    t->at[i].store(pso, std::memory_order_relaxed), t->count.fetch_add(1, std::memory_order_release);
                    break;
                }
    }
    static std::unordered_map<void*, int> nameless;  // two searches without a name: not asked for again
    for (void* pso : psos)
        if (!g_keys.count(pso) && ++nameless[pso] == 2)
            for (uint32_t i = HashPtr(pso), k = 0; k < 64; ++k, i = (i + 1) % OffTable::kSize)
                if (!g_otherTable.at[i].load(std::memory_order_relaxed)) {
                    g_otherTable.at[i].store(pso, std::memory_order_relaxed), g_otherTable.count.fetch_add(1, std::memory_order_release);
                    break;
                }
    int n = 0;
    for (auto& [pso, key] : g_keys)
        for (size_t at = 0; at + 16 <= key.size(); at += 16)
            if (auto it = g_names.find(key.substr(at, 16)); it != g_names.end() && kNames.count(it->second) && !InTable(&g_maskTable, pso)) {
                for (uint32_t i = HashPtr(pso), k = 0; k < 64; ++k, i = (i + 1) % OffTable::kSize)
                    if (!g_maskTable.at[i].load(std::memory_order_relaxed)) {
                        g_maskTable.at[i].store(pso, std::memory_order_relaxed), ++n;
                        break;
                    }
                break;
            }
    g_maskTable.count.fetch_add(n, std::memory_order_release);
    LOG_I("gpu: %d new entity mask pipelines, %d in all, %d to repeat", n, g_maskTable.count.load(), g_redrawTable.count.load());
}
}  // namespace

std::atomic<uint32_t> g_screenWidth{0};

// A mask of the screen's size came in lately.
static bool SharpMask() {
    const uint64_t now = Presents();
    std::lock_guard<std::mutex> lock(g_maskMutex);
    for (const MaskCopy& c : g_maskCopies)
        if (c.tex && c.target == 0 && now - c.present < 60 && c.desc.Width >= g_screenWidth.load(std::memory_order_relaxed))
            return true;
    return false;
}

// Any thread, often: starts the search for the mask's pipelines when it is needed, and again while there is no mask of
// the screen's size: in the pause menu the game doesn't run the step that makes it, so a search then misses it
// (2026-12-16: small shaky chams, nobody behind cover). Ever rarer, for hosts that never make one.
void WantMask(bool on) {
    g_maskWant.store(on, std::memory_order_relaxed);
    static std::atomic<uint64_t> next{0};
    uint64_t now = GetTickCount64();
    if (!on || core::Stopping() || now < next.load() || (SharpMask() && !g_newJobs.exchange(false)))
        return;
    if (g_busy.exchange(true))
        return;
    static std::atomic<uint32_t> tries{0};
    next = now + 10000ull * std::min(1 + tries.fetch_add(1) / 3, 30u);
    if (g_worker.joinable())
        g_worker.join();
    g_worker = std::thread([] {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        try {
            FindMask();
        } catch (const std::exception& e) {
            LOG_W("gpu: entity mask: %s", e.what());
        }
        g_collect = false;
        g_busy = false;
    });
}

// Presents since the last copy of the mask; huge when there is none.
bool MaskPaused() { return false; }

uint64_t MaskAge() {
    std::lock_guard<std::mutex> lock(g_maskMutex);
    uint64_t last = 0;
    for (MaskCopy& c : g_maskCopies)
        last = std::max(last, c.present);
    return last ? Presents() - last : ~0ull;
}

std::atomic<uint64_t> g_frameSeq{0};
uint64_t MaskSeq() { return g_maskSeq.load(std::memory_order_relaxed); }

ID3D12Resource* MaskTexture(int* format) {
    if (!g_maskWant.load(std::memory_order_relaxed))
        return nullptr;
    uint64_t now = Presents();
    std::lock_guard<std::mutex> lock(g_maskMutex);
    MaskCopy* best = nullptr;
    for (MaskCopy& c : g_maskCopies)
        if (c.tex && c.target == 0 && c.desc.Format == DXGI_FORMAT_R8G8B8A8_UNORM && now - c.present < 4 &&
            (!best || c.desc.Width > best->desc.Width || (c.desc.Width == best->desc.Width && c.present > best->present)))
            best = &c;
    if (!best)
        return nullptr;
    *format = int(best->desc.Format);
    return best->tex;
}

ID3D12Resource* DetailTexture() {
    std::lock_guard<std::mutex> lock(g_maskMutex);
    return g_maskWant.load(std::memory_order_relaxed) && g_detailCopy.tex && Presents() - g_detailCopy.present < 4 ? g_detailCopy.tex : nullptr;
}

#if SKYLINE_DEBUG
json DumpMask() {
    std::lock_guard<std::mutex> lock(g_maskMutex);
    SkyGfxInfo info{};
    info.structSize = sizeof info;
    core::Host()->GetGfxInfo(&info);
    auto* queue = static_cast<ID3D12CommandQueue*>(info.queue);
    json out = json::array();
    for (int k = 0; k <= int(std::size(g_maskCopies)); ++k) {  // the last one: the details
        MaskCopy& c = k < int(std::size(g_maskCopies)) ? g_maskCopies[k] : g_detailCopy;
        if (!c.tex || !queue)
            continue;
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};
        UINT64 total = 0;
        g_device->GetCopyableFootprints(&c.desc, 0, 1, 0, &fp, nullptr, nullptr, &total);
        ID3D12Resource* back = nullptr;
        ID3D12CommandAllocator* alloc = nullptr;
        ID3D12GraphicsCommandList* list = nullptr;
        ID3D12Fence* fence = nullptr;
        D3D12_HEAP_PROPERTIES hp{};
        hp.Type = D3D12_HEAP_TYPE_READBACK;
        D3D12_RESOURCE_DESC rd{};
        rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        rd.Width = total;
        rd.Height = rd.DepthOrArraySize = rd.MipLevels = 1;
        rd.SampleDesc.Count = 1;
        rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        if (SUCCEEDED(g_device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                        __uuidof(ID3D12Resource), reinterpret_cast<void**>(&back))) &&
            SUCCEEDED(g_device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, __uuidof(ID3D12CommandAllocator),
                                                       reinterpret_cast<void**>(&alloc))) &&
            SUCCEEDED(g_device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc, nullptr,
                                                  __uuidof(ID3D12GraphicsCommandList), reinterpret_cast<void**>(&list))) &&
            SUCCEEDED(g_device->CreateFence(0, D3D12_FENCE_FLAG_NONE, __uuidof(ID3D12Fence), reinterpret_cast<void**>(&fence)))) {
            D3D12_RESOURCE_BARRIER b{};
            b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            b.Transition.pResource = c.tex;
            b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
            b.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
            b.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
            list->ResourceBarrier(1, &b);
            D3D12_TEXTURE_COPY_LOCATION to{}, from{};
            to.pResource = back, to.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, to.PlacedFootprint = fp;
            from.pResource = c.tex, from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
            std::swap(b.Transition.StateBefore, b.Transition.StateAfter);
            list->ResourceBarrier(1, &b);
            list->Close();
            ID3D12CommandList* run[] = {list};
            queue->ExecuteCommandLists(1, run);
            queue->Signal(fence, 1);
            for (int i = 0; i < 3000 && fence->GetCompletedValue() < 1; ++i)
                Sleep(1);
            void* p = nullptr;
            if (fence->GetCompletedValue() >= 1 && SUCCEEDED(back->Map(0, nullptr, &p))) {
                std::string name = "mask-" + std::to_string(k) + ".raw";
                std::ofstream((std::wstring(core::Host()->home) + L"snapshots\\" + core::Widen(name)).c_str(), std::ios::binary)
                    .write(static_cast<const char*>(p), std::streamsize(total));
                back->Unmap(0, nullptr);
                char src[24];
                snprintf(src, sizeof src, "%p", static_cast<void*>(c.from));
                out.push_back({{"file", name}, {"from", src}, {"target", c.target}, {"width", c.desc.Width}, {"height", c.desc.Height},
                               {"pitch", fp.Footprint.RowPitch}, {"format", int(c.desc.Format)}, {"copies", c.copies},
                               {"seq", c.seq}, {"seq_now", g_frameSeq.load()}, {"thread", c.thread}, {"age", Presents() - c.present}});
            }
            if (fence->GetCompletedValue() < 1)
                continue;  // still in use: left alive
        }
        for (IUnknown* u : std::initializer_list<IUnknown*>{list, alloc, fence, back})
            if (u)
                u->Release();
    }
    json flushes = json::array();
    for (uint64_t n = std::min<uint64_t>(g_flushCount, 24), i = g_flushCount - n; i < g_flushCount; ++i) {
        const MaskFlush& f = g_flushes[i % 64];
        char s[160];
        snprintf(s, sizeof s, "present %llu from %p t%d %u f%d list %p thread %u draws %u", (unsigned long long)f.present,
                 static_cast<void*>(f.from), f.target, f.width, f.format, f.list, f.thread, f.draws);
        std::string last;
        if (!g_busy)
            if (auto k = g_keys.find(f.pso); k != g_keys.end())
                for (size_t at = 0; at + 16 <= k->second.size(); at += 16)
                    if (auto m = g_names.find(k->second.substr(at, 16)); m != g_names.end())
                        last += " " + m->second;
        flushes.push_back(s + last);
    }
    return {{"flushes", flushes}, {"copies", out}, {"pipelines", g_maskTable.count.load()}, {"repeat", g_redrawTable.count.load()}, {"redrawn", g_redrawn.load()}, {"busy", g_busy.load()}};
}
#endif

#if SKYLINE_DEBUG
void RequestSnapshot() {
    if (core::Stopping() || g_busy.exchange(true))
        return;
    if (g_worker.joinable())
        g_worker.join();
    g_worker = std::thread([] {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        CreateDirectoryW((std::wstring(core::Host()->home) + L"snapshots").c_str(), nullptr);
        std::string error;
        try {
            Snapshot();
        } catch (const std::exception& e) {
            error = e.what();
            LOG_W("gpu: snapshot failed: %s", e.what());
        }
        g_active = false;
        menu::Notify(error.empty() ? "Snapshot saved" : "Snapshot failed: " + error);
        {
            std::lock_guard<std::mutex> lock(g_mutex);
            g_lastError = error;
        }
        g_busy = false;
    });
}
#endif

#if SKYLINE_DEBUG
json Status() {
    json out = {{"busy", g_busy.load()}, {"hooked", g_hooked}, {"calls", g_calls.load()}, {"skipped", g_skipped.load()}};
    if (!g_busy) {
        std::lock_guard<std::mutex> lock(g_mutex);
        out["last"] = g_lastFile, out["error"] = g_lastError, out["off"] = g_offKeys, out["names"] = g_names.size();
    }
    return out;
}
#endif

#if SKYLINE_DEBUG
json SetOff(const std::vector<std::string>& keys) {
    if (g_busy)
        throw std::runtime_error("a snapshot is being taken");
    std::lock_guard<std::mutex> lock(g_mutex);
    g_offKeys.clear();
    for (const std::string& k : keys)
        if (k.size() >= 32 && Hex(k.data(), k.size()))
            g_offKeys.insert(k);
    ApplyOff();
    LOG_I("gpu: %zu job(s) switched off (%d pipelines)", g_offKeys.size(), g_off.load()->count.load());
    return {{"off", g_offKeys}, {"pipelines", g_off.load()->count.load()}};
}
#endif

void Shutdown() {
    if (g_worker.joinable())
        g_worker.join();
    if (!g_table)
        return;
    g_off.store(&g_offTables[0]);
    g_offTables[0].count = 0;
    g_maskWant = false;
    DWORD old = 0, ignored;
    bool clean = VirtualProtect(g_table, kTableSize * sizeof(void*), PAGE_READWRITE, &old);
    for (int i = 0; clean && i < kSlots; ++i)
        clean &= InterlockedCompareExchangePointer(&g_table[kIndex[i]], g_orig[i], kHooks[i]) == kHooks[i];
    if (old)
        VirtualProtect(g_table, kTableSize * sizeof(void*), old, &ignored);
    Sleep(250);  // a call that had just read the old pointer is through
    auto inside = [] {
        int n = 0;
        for (auto& c : g_inside)
            n += c.n.load(std::memory_order_seq_cst);
        return n;
    };
    for (int i = 0; i < 300 && inside(); ++i)
        Sleep(10);
    if (!clean || inside()) {
        HMODULE self;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN | GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                           reinterpret_cast<LPCWSTR>(&Shutdown), &self);
        LOG_W("gpu: the command list hook could not be taken out cleanly; this core stays in memory");
        return;
    }
    // The timestamp buffers and pipeline references are left to the process: lists that use them may still be queued.
    LOG_I("gpu: command list hook taken out");
}

}  // namespace gpu
