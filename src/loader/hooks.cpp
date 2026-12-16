// Pre-call hook engine. See hooks.h. Nothing here allocates, logs or does I/O while other threads are suspended.
#include "loader/hooks.h"

#include <windows.h>
#include <tlhelp32.h>

#include <Zydis/Zydis.h>

#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <vector>

namespace hooks {
namespace {

struct Slot {
    uintptr_t target = 0;
    uint32_t displaced = 0;  // whole instructions moved to the trampoline (>= 5)
    uint8_t original[32] = {};
    uint8_t* stub = nullptr;
    uint8_t* trampoline = nullptr;
    bool replace = false;  // a replace hook: fn is really a SkyReplaceFn
    std::atomic<SkyPreCallFn> fn{nullptr};
    std::atomic<void*> user{nullptr};
    std::atomic<int32_t> inflight{0};
    std::atomic<uint64_t> calls{0};
    char name[64] = {};
};

constexpr int kMaxSlots = 64;
constexpr size_t kSlotCode = 256;  // stub + trampoline per slot
Slot g_slots[kMaxSlots];
int g_count = 0;
std::mutex g_mutex;
uintptr_t g_imageBase = 0;
uint32_t g_imageSize = 0;
uint8_t* g_code = nullptr;  // kMaxSlots * kSlotCode bytes of RWX within rel32 reach of the image
void (*g_log)(int, const char*) = nullptr;

void Log(int level, const char* fmt, ...) {
    if (!g_log)
        return;
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    g_log(level, buf);
}

void Fail(char* err, uint32_t errLen, const char* fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (err && errLen)
        snprintf(err, errLen, "%s", buf);
}

}  // namespace

// Called by every stub (MS x64 ABI). inflight is raised before the handler is read, so a clear followed by a wait
// for inflight == 0 can't miss a thread that saw the old handler.
extern "C" void SkyPreCallDispatch(Slot* s, const SkyPreCallRegs* regs) {
    s->inflight.fetch_add(1, std::memory_order_seq_cst);
    SkyPreCallFn fn = s->fn.load(std::memory_order_seq_cst);
    if (fn) {
        s->calls.fetch_add(1, std::memory_order_relaxed);
        fn(s->user.load(std::memory_order_acquire), regs);
    }
    s->inflight.fetch_sub(1, std::memory_order_release);
}

// Replace stubs: true = return *ret to the caller instead of running the original.
extern "C" bool SkyReplaceDispatch(Slot* s, const SkyPreCallRegs* regs, uint64_t* ret) {
    s->inflight.fetch_add(1, std::memory_order_seq_cst);
    auto fn = reinterpret_cast<SkyReplaceFn>(s->fn.load(std::memory_order_seq_cst));
    bool handled = false;
    if (fn) {
        s->calls.fetch_add(1, std::memory_order_relaxed);
        handled = fn(s->user.load(std::memory_order_acquire), regs, ret);
    }
    s->inflight.fetch_sub(1, std::memory_order_release);
    return handled;
}

namespace {

// A free 64 KB-aligned region below (then above) the image, within reach of every byte of it.
uint8_t* AllocNear(uintptr_t base, uint32_t size, size_t bytes) {
    const uintptr_t reach = 0x70000000;  // < 2 GB minus the image, from either end
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    const uintptr_t gran = si.dwAllocationGranularity;
    for (int dir = 0; dir < 2; dir++) {
        uintptr_t a = dir == 0 ? (base - bytes) & ~(gran - 1) : (base + size + gran - 1) & ~(gran - 1);
        for (; dir == 0 ? a > base - reach : a < base + size + reach - bytes; a = dir == 0 ? a - gran : a + gran) {
            MEMORY_BASIC_INFORMATION mbi{};
            if (!VirtualQuery(reinterpret_cast<void*>(a), &mbi, sizeof(mbi)))
                continue;
            if (mbi.State != MEM_FREE || uintptr_t(mbi.BaseAddress) + mbi.RegionSize < a + bytes)
                continue;
            if (void* p = VirtualAlloc(reinterpret_cast<void*>(a), bytes, MEM_RESERVE | MEM_COMMIT,
                                       PAGE_EXECUTE_READWRITE))
                return static_cast<uint8_t*>(p);
        }
    }
    return nullptr;
}

struct Emit {
    uint8_t* p;
    void b(std::initializer_list<uint8_t> v) {
        for (uint8_t x : v)
            *p++ = x;
    }
    void q(uint64_t v) {
        memcpy(p, &v, 8);
        p += 8;
    }
};

// stub: save argument registers + xmm0-5, SkyPreCallDispatch(slot, &saved), restore, jmp [trampoline]
// Works at any stack alignment, so also inside a function. After the pushes: rdx = the saved registers = the old rsp, kept at
// [rsp+0x80]; [rsp+0x20..0x7F] xmm0-5.
void EmitStub(uint8_t* at, Slot* s, uintptr_t trampoline) {
    Emit e{at};
    e.b({0x51, 0x52, 0x41, 0x50, 0x41, 0x51, 0x41, 0x52, 0x41, 0x53, 0x50});  // push rcx rdx r8 r9 r10 r11 rax
    e.b({0x48, 0x89, 0xE2});                                                  // mov rdx, rsp
    e.b({0x48, 0x81, 0xEC, 0x90, 0x00, 0x00, 0x00});                          // sub rsp, 0x90
    e.b({0x48, 0x83, 0xE4, 0xF0});                                            // and rsp, -16
    e.b({0x48, 0x89, 0x94, 0x24, 0x80, 0x00, 0x00, 0x00});                    // mov [rsp+0x80], rdx
    const uint8_t xmmStore[6][5] = {{0x0F, 0x11, 0x44, 0x24, 0x20}, {0x0F, 0x11, 0x4C, 0x24, 0x30},
                                    {0x0F, 0x11, 0x54, 0x24, 0x40}, {0x0F, 0x11, 0x5C, 0x24, 0x50},
                                    {0x0F, 0x11, 0x64, 0x24, 0x60}, {0x0F, 0x11, 0x6C, 0x24, 0x70}};
    for (auto& ins : xmmStore)  // movups [rsp+0x20+16*i], xmm<i>
        e.b({ins[0], ins[1], ins[2], ins[3], ins[4]});
    e.b({0x48, 0xB9});  // mov rcx, slot
    e.q(reinterpret_cast<uint64_t>(s));
    e.b({0x48, 0xB8});  // mov rax, SkyPreCallDispatch
    e.q(reinterpret_cast<uint64_t>(&SkyPreCallDispatch));
    e.b({0xFF, 0xD0});      // call rax
    for (auto& ins : xmmStore)  // movups xmm<i>, [rsp+0x20+16*i]
        e.b({ins[0], 0x10, ins[2], ins[3], ins[4]});
    e.b({0x48, 0x8B, 0xA4, 0x24, 0x80, 0x00, 0x00, 0x00});                    // mov rsp, [rsp+0x80]
    e.b({0x58, 0x41, 0x5B, 0x41, 0x5A, 0x41, 0x59, 0x41, 0x58, 0x5A, 0x59});  // pop rax r11 r10 r9 r8 rdx rcx
    e.b({0xFF, 0x25, 0, 0, 0, 0});                                            // jmp [rip+0]
    e.q(trampoline);
}

// replace stub: as above with a return slot; al != 0 -> mov rax, [ret]; drop the saved registers; ret.
// Layout after the pushes and sub rsp, 0x90: [rsp+0x20..0x7F] xmm0-5, [rsp+0x80] ret, [rsp+0x90] the saved registers.
void EmitReplaceStub(uint8_t* at, Slot* s, uintptr_t trampoline) {
    Emit e{at};
    e.b({0x51, 0x52, 0x41, 0x50, 0x41, 0x51, 0x41, 0x52, 0x41, 0x53, 0x50});  // push rcx rdx r8 r9 r10 r11 rax
    e.b({0x48, 0x81, 0xEC, 0x90, 0x00, 0x00, 0x00});                          // sub rsp, 0x90 (rsp % 16 == 0)
    const uint8_t xmmStore[6][5] = {{0x0F, 0x11, 0x44, 0x24, 0x20}, {0x0F, 0x11, 0x4C, 0x24, 0x30},
                                    {0x0F, 0x11, 0x54, 0x24, 0x40}, {0x0F, 0x11, 0x5C, 0x24, 0x50},
                                    {0x0F, 0x11, 0x64, 0x24, 0x60}, {0x0F, 0x11, 0x6C, 0x24, 0x70}};
    for (auto& ins : xmmStore)
        e.b({ins[0], ins[1], ins[2], ins[3], ins[4]});
    e.b({0x48, 0xC7, 0x84, 0x24, 0x80, 0x00, 0x00, 0x00, 0, 0, 0, 0});  // mov qword [rsp+0x80], 0
    e.b({0x48, 0xB9});                                                  // mov rcx, slot
    e.q(reinterpret_cast<uint64_t>(s));
    e.b({0x48, 0x8D, 0x94, 0x24, 0x90, 0x00, 0x00, 0x00});  // lea rdx, [rsp+0x90] (the saved registers)
    e.b({0x4C, 0x8D, 0x84, 0x24, 0x80, 0x00, 0x00, 0x00});  // lea r8, [rsp+0x80] (ret)
    e.b({0x48, 0xB8});                                      // mov rax, SkyReplaceDispatch
    e.q(reinterpret_cast<uint64_t>(&SkyReplaceDispatch));
    e.b({0xFF, 0xD0});  // call rax
    e.b({0x84, 0xC0});  // test al, al (the movups below keep the flags)
    for (auto& ins : xmmStore)
        e.b({ins[0], 0x10, ins[2], ins[3], ins[4]});
    uint8_t* jnz = e.p;
    e.b({0x75, 0x00});                                                        // jnz handled
    e.b({0x48, 0x81, 0xC4, 0x90, 0x00, 0x00, 0x00});                          // add rsp, 0x90
    e.b({0x58, 0x41, 0x5B, 0x41, 0x5A, 0x41, 0x59, 0x41, 0x58, 0x5A, 0x59});  // pop rax r11 r10 r9 r8 rdx rcx
    e.b({0xFF, 0x25, 0, 0, 0, 0});                                            // jmp [rip+0]
    e.q(trampoline);
    jnz[1] = uint8_t(e.p - (jnz + 2));
    e.b({0x48, 0x8B, 0x84, 0x24, 0x80, 0x00, 0x00, 0x00});  // handled: mov rax, [rsp+0x80]
    e.b({0x48, 0x81, 0xC4, 0xC8, 0x00, 0x00, 0x00});        // add rsp, 0x90 + 7 * 8 (volatile registers: not restored)
    e.b({0xC3});                                            // ret
}

// Every thread of the process except this one, suspended. `out` must have capacity reserved: no allocation here.
void FreezeOthers(std::vector<HANDLE>& out) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE)
        return;
    const DWORD pid = GetCurrentProcessId(), self = GetCurrentThreadId();
    THREADENTRY32 te{sizeof(te)};
    for (BOOL more = Thread32First(snap, &te); more && out.size() < out.capacity(); more = Thread32Next(snap, &te)) {
        if (te.th32OwnerProcessID != pid || te.th32ThreadID == self)
            continue;
        HANDLE h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE,
                              te.th32ThreadID);
        if (!h)
            continue;
        if (SuspendThread(h) == DWORD(-1)) {
            CloseHandle(h);
            continue;
        }
        out.push_back(h);
    }
    CloseHandle(snap);
}

void Thaw(std::vector<HANDLE>& hs) {
    for (HANDLE h : hs) {
        ResumeThread(h);
        CloseHandle(h);
    }
    hs.clear();
}

bool AnyRipIn(const std::vector<HANDLE>& hs, uintptr_t lo, uintptr_t hi) {
    for (HANDLE h : hs) {
        alignas(16) CONTEXT ctx;
        memset(&ctx, 0, sizeof(ctx));
        ctx.ContextFlags = CONTEXT_CONTROL;
        if (GetThreadContext(h, &ctx) && ctx.Rip >= lo && ctx.Rip < hi)  // also waits until it has stopped
            return true;
    }
    return false;
}

int CountThreads() {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    int n = 0;
    THREADENTRY32 te{sizeof(te)};
    for (BOOL more = Thread32First(snap, &te); more; more = Thread32Next(snap, &te))
        n += te.th32OwnerProcessID == GetCurrentProcessId();
    CloseHandle(snap);
    return n;
}

}  // namespace

void Init(uintptr_t imageBase, uint32_t imageSize, void (*log)(int, const char*)) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_imageBase = imageBase;
    g_imageSize = imageSize;
    g_log = log;
}

static int32_t Install(bool replace, uintptr_t target, const uint8_t* expected, uint32_t len, const char* name,
                       char* err, uint32_t errLen) {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (!g_imageBase || target < g_imageBase || target + len > g_imageBase + g_imageSize)
        return Fail(err, errLen, "target 0x%llX is not inside the title image", (unsigned long long)target), -1;
    if (!expected || len < 5 || len > 32)
        return Fail(err, errLen, "expected bytes must be 5..32 long"), -1;
    for (int i = 0; i < g_count; i++)
        if (g_slots[i].target == target) {
            if (g_slots[i].replace != replace)
                return Fail(err, errLen, "0x%llX already has a %s hook", (unsigned long long)target,
                            g_slots[i].replace ? "replace" : "pre-call"),
                       -1;
            return i;
        }
    if (g_count == kMaxSlots)
        return Fail(err, errLen, "no free hook slot (%d in use)", kMaxSlots), -1;

    // 1. The live bytes are the ones the caller verified.
    uint8_t live[32];
    SIZE_T got = 0;
    if (!ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(target), live, len, &got) || got != len)
        return Fail(err, errLen, "target 0x%llX is not readable", (unsigned long long)target), -1;
    if (memcmp(live, expected, len) != 0)
        return Fail(err, errLen, "bytes at 0x%llX differ from the expected ones (patched or another build)",
                    (unsigned long long)target),
               -1;

    // 2. Whole instructions covering >= 5 bytes, none of them position-dependent.
    ZydisDecoder dec;
    ZydisDecoderInit(&dec, ZYDIS_MACHINE_MODE_LONG_64, ZYDIS_STACK_WIDTH_64);
    uint32_t displaced = 0;
    while (displaced < 5) {
        ZydisDecodedInstruction ins;
        ZydisDecodedOperand ops[ZYDIS_MAX_OPERAND_COUNT];
        if (!ZYAN_SUCCESS(ZydisDecoderDecodeFull(&dec, live + displaced, len - displaced, &ins, ops)))
            return Fail(err, errLen, "can't decode the instruction at +%u (give more expected bytes)", displaced), -1;
        if (ins.attributes & ZYDIS_ATTRIB_IS_RELATIVE)
            return Fail(err, errLen, "the instruction at +%u is RIP-relative or a relative branch (not relocated yet)",
                        displaced),
                   -1;
        if (ins.meta.category == ZYDIS_CATEGORY_RET || ins.meta.category == ZYDIS_CATEGORY_UNCOND_BR ||
            ins.meta.category == ZYDIS_CATEGORY_INTERRUPT || ins.meta.category == ZYDIS_CATEGORY_CALL)
            return Fail(err, errLen, "the instruction at +%u is a branch/ret/int3 (refused)", displaced), -1;
        displaced += ins.length;
    }

    // 3. Code memory (first use).
    if (!g_code) {
        g_code = AllocNear(g_imageBase, g_imageSize, kMaxSlots * kSlotCode);
        if (!g_code)
            return Fail(err, errLen, "no free memory within rel32 reach of the image"), -1;
        memset(g_code, 0xCC, kMaxSlots * kSlotCode);
        Log(0, "hooks: code memory at 0x%llX", (unsigned long long)(uintptr_t)g_code);
    }
    Slot& s = g_slots[g_count];
    uint8_t* code = g_code + size_t(g_count) * kSlotCode;
    int64_t rel = int64_t(uintptr_t(code)) - int64_t(target + 5);
    if (rel < INT32_MIN || rel > INT32_MAX)
        return Fail(err, errLen, "hook code out of rel32 reach of the target"), -1;
    s.target = target;
    s.displaced = displaced;
    memcpy(s.original, live, len);
    snprintf(s.name, sizeof(s.name), "%s", name ? name : "");
    s.replace = replace;
    s.stub = code;
    s.trampoline = code + 192;  // stubs are < 192 bytes (replace ~190 is the larger); trampoline <= 32 + 14
    memcpy(s.trampoline, live, displaced);  // trampoline: displaced instructions, jmp [rip+0] target+displaced
    Emit t{s.trampoline + displaced};
    t.b({0xFF, 0x25, 0, 0, 0, 0});
    t.q(target + displaced);
    if (replace)
        EmitReplaceStub(s.stub, &s, uintptr_t(s.trampoline));
    else
        EmitStub(s.stub, &s, uintptr_t(s.trampoline));
    FlushInstructionCache(GetCurrentProcess(), code, kSlotCode);

    // 4. Write the entry jump with every other thread stopped and none of them inside the displaced bytes.
    uint8_t jmp[5] = {0xE9};
    int32_t rel32 = int32_t(rel);
    memcpy(jmp + 1, &rel32, 4);
    DWORD oldProt = 0;
    if (!VirtualProtect(reinterpret_cast<void*>(target), 5, PAGE_EXECUTE_READWRITE, &oldProt))
        return Fail(err, errLen, "VirtualProtect failed (error %lu)", GetLastError()), -1;
    std::vector<HANDLE> frozen;
    frozen.reserve(size_t(CountThreads()) + 64);
    bool written = false;
    int attempts = 0;
    for (; attempts < 200 && !written; attempts++) {
        FreezeOthers(frozen);
        if (!AnyRipIn(frozen, target, target + displaced)) {
            memcpy(reinterpret_cast<void*>(target), jmp, 5);
            FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(target), 5);
            written = true;
        }
        Thaw(frozen);
        if (!written)
            Sleep(1);
    }
    DWORD ignored;
    VirtualProtect(reinterpret_cast<void*>(target), 5, oldProt, &ignored);
    if (!written)
        return Fail(err, errLen, "a thread was always inside the bytes to patch (200 attempts)"), -1;

    // 5. Read back.
    uint8_t back[5];
    if (!ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(target), back, 5, &got) ||
        memcmp(back, jmp, 5) != 0)
        return Fail(err, errLen, "read-back after writing the jump differs"), -1;
    Log(1, "hooks: %s hook '%s' at 0x%llX (%u bytes displaced, stub 0x%llX, %d attempt%s)",
        replace ? "replace" : "pre-call", s.name, (unsigned long long)target, displaced,
        (unsigned long long)(uintptr_t)s.stub, attempts, attempts == 1 ? "" : "s");
    return g_count++;
}

int32_t PreCall(uintptr_t target, const uint8_t* expected, uint32_t len, const char* name, char* err,
                uint32_t errLen) {
    return Install(false, target, expected, len, name, err, errLen);
}

int32_t Replace(uintptr_t target, const uint8_t* expected, uint32_t len, const char* name, char* err,
                uint32_t errLen) {
    return Install(true, target, expected, len, name, err, errLen);
}

static bool Drain(Slot& s, int timeoutMs) {
    for (int waited = 0; s.inflight.load(std::memory_order_acquire) != 0; waited++) {
        if (waited >= timeoutMs)
            return false;
        Sleep(1);
    }
    return true;
}

static bool Set(int32_t slot, bool replace, SkyPreCallFn fn, void* user) {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (slot < 0 || slot >= g_count || g_slots[slot].replace != replace)
        return false;
    Slot& s = g_slots[slot];
    s.fn.store(nullptr, std::memory_order_seq_cst);
    bool drained = Drain(s, 5000);
    if (!drained)
        Log(3, "hooks: '%s': a thread is still inside the old handler after 5 s", s.name);
    if (fn) {
        s.user.store(user, std::memory_order_release);
        s.fn.store(fn, std::memory_order_seq_cst);
    }
    return drained;
}

bool SetHandler(int32_t slot, SkyPreCallFn fn, void* user) { return Set(slot, false, fn, user); }

bool SetReplace(int32_t slot, SkyReplaceFn fn, void* user) {
    return Set(slot, true, reinterpret_cast<SkyPreCallFn>(fn), user);
}

bool ReleaseRange(uintptr_t lo, uintptr_t hi) {
    std::lock_guard<std::mutex> lock(g_mutex);
    bool ok = true;
    for (int i = 0; i < g_count; i++) {
        Slot& s = g_slots[i];
        uintptr_t f = reinterpret_cast<uintptr_t>(s.fn.load()), u = reinterpret_cast<uintptr_t>(s.user.load());
        bool owned = (f >= lo && f < hi) || (u >= lo && u < hi);
        if (!owned && !(s.fn.load() == nullptr && s.inflight.load() != 0))
            continue;
        if (owned)
            Log(2, "hooks: '%s' still had a handler in the unloading core; cleared", s.name);
        s.fn.store(nullptr, std::memory_order_seq_cst);
        if (!Drain(s, 5000)) {
            Log(3, "hooks: '%s': a thread is still inside a handler of the unloading core", s.name);
            ok = false;
        }
    }
    return ok;
}

}  // namespace hooks
