#include "debug/watch.h"

#include <windows.h>
#include <tlhelp32.h>

#include <algorithm>
#include <atomic>
#include <memory>
#include <mutex>

namespace watch {
namespace {

constexpr int kMaxHits = 64;
Hit g_hits[kMaxHits];
std::atomic<uint32_t> g_next{0};
std::atomic<int> g_inside{0};
std::atomic<bool> g_on{false};
uint64_t g_addr[4];
std::atomic<uint64_t> g_seen[4];
int g_count = 0;

LONG CALLBACK OnException(EXCEPTION_POINTERS* e) {
    if (e->ExceptionRecord->ExceptionCode != EXCEPTION_SINGLE_STEP || !g_on.load(std::memory_order_acquire))
        return EXCEPTION_CONTINUE_SEARCH;
    g_inside.fetch_add(1);
    CONTEXT* c = e->ContextRecord;
    uint32_t n = g_next.fetch_add(1);
    if (n < kMaxHits) {
        Hit& h = g_hits[n];
        h.rip = c->Rip;
        h.thread = GetCurrentThreadId();
        h.slot = -1;
        for (int i = 0; i < g_count; ++i) {
            uint64_t now = *reinterpret_cast<volatile uint64_t*>(g_addr[i]), was = g_seen[i].exchange(now);
            if (now != was)
                h.slot = i, h.before = was, h.after = now;
        }
        const uint64_t r[16] = {c->Rax, c->Rcx, c->Rdx, c->Rbx, c->Rsp, c->Rbp, c->Rsi, c->Rdi,
                                c->R8,  c->R9,  c->R10, c->R11, c->R12, c->R13, c->R14, c->R15};
        std::copy(r, r + 16, h.regs);
        // the thread's own stack, up to its base
        auto base = reinterpret_cast<uint64_t>(reinterpret_cast<NT_TIB*>(NtCurrentTeb())->StackBase);
        for (int i = 0; i < 256; ++i) {
            uint64_t at = c->Rsp + i * 8;
            h.stack[i] = at >= c->Rsp && at + 8 <= base ? *reinterpret_cast<uint64_t*>(at) : 0;
        }
    }
    c->Dr6 = 0;
    g_inside.fetch_sub(1);
    return EXCEPTION_CONTINUE_EXECUTION;
}

std::vector<DWORD> Threads() {
    std::vector<DWORD> out;
    HANDLE s = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (s == INVALID_HANDLE_VALUE)
        return out;
    THREADENTRY32 t{};
    t.dwSize = sizeof t;
    for (BOOL ok = Thread32First(s, &t); ok; ok = Thread32Next(s, &t))
        if (t.th32OwnerProcessID == GetCurrentProcessId() && t.th32ThreadID != GetCurrentThreadId())
            out.push_back(t.th32ThreadID);
    CloseHandle(s);
    return out;
}

// 1 done, 0 the thread is gone, -1 failed. The caller allocates nothing between suspend and resume.
int SetDebug(DWORD id, const uint64_t* addrs, int count) {
    HANDLE t = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_SET_CONTEXT, FALSE, id);
    if (!t)
        return 0;
    if (SuspendThread(t) == DWORD(-1)) {
        CloseHandle(t);
        return 0;
    }
    alignas(16) CONTEXT c{};
    c.ContextFlags = CONTEXT_DEBUG_REGISTERS;
    bool ok = GetThreadContext(t, &c);
    if (ok) {
        c.Dr0 = count > 0 ? addrs[0] : 0;
        c.Dr1 = count > 1 ? addrs[1] : 0;
        c.Dr2 = count > 2 ? addrs[2] : 0;
        c.Dr3 = count > 3 ? addrs[3] : 0;
        c.Dr6 = 0;
        c.Dr7 = 0;
        for (int i = 0; i < count; ++i)
            c.Dr7 |= (1ull << (i * 2)) | (0x9ull << (16 + i * 4));  // local enable; write, 8 bytes
        c.ContextFlags = CONTEXT_DEBUG_REGISTERS;
        ok = SetThreadContext(t, &c);
    }
    ResumeThread(t);
    CloseHandle(t);
    return ok ? 1 : -1;
}

}  // namespace

Result Writes(const uint64_t* addrs, int count, int ms, int maxHits) {
    static std::mutex once;
    std::lock_guard<std::mutex> lock(once);
    Result r;
    g_count = std::clamp(count, 0, 4);
    for (int i = 0; i < g_count; ++i) {
        g_addr[i] = addrs[i];
        g_seen[i] = *reinterpret_cast<volatile uint64_t*>(addrs[i]);
    }
    g_next = 0;
    maxHits = std::clamp(maxHits, 1, kMaxHits);
    void* veh = AddVectoredExceptionHandler(1, OnException);
    if (!veh)
        return r;
    g_on.store(true, std::memory_order_release);
    std::vector<DWORD> ids = Threads(), armed;
    armed.reserve(ids.size());
    r.threads = int(ids.size());
    for (DWORD id : ids) {
        int s = SetDebug(id, g_addr, g_count);
        if (s > 0)
            armed.push_back(id);
        else if (s < 0)
            r.failed++;
    }
    r.armed = int(armed.size());
    for (ULONGLONG end = GetTickCount64() + ms; GetTickCount64() < end && int(g_next.load()) < maxHits;)
        Sleep(5);
    int stuck = 0;
    for (DWORD id : armed) {
        int s = SetDebug(id, nullptr, 0);
        for (int again = 0; s < 0 && again < 20; ++again)
            Sleep(5), s = SetDebug(id, nullptr, 0);
        s >= 0 ? r.cleared++ : stuck++;
    }
    r.clean = stuck == 0;
    Sleep(100);  // an exception raised just before its thread was cleared still finds the handler
    r.total = g_next.load();
    r.hits.assign(g_hits, g_hits + std::min<uint32_t>(r.total, kMaxHits));
    if (r.clean) {
        g_on.store(false, std::memory_order_release);
        while (g_inside.load())
            Sleep(1);
        RemoveVectoredExceptionHandler(veh);
    } else {
        // the handler has to stay: keep this module mapped for good
        HMODULE self;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN | GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                           reinterpret_cast<LPCWSTR>(&OnException), &self);
    }
    return r;
}

}  // namespace watch
