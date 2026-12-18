// What include/windows.h declares.
#include <windows.h>

#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <unistd.h>

#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>

HANDLE GetCurrentProcess() { return nullptr; }

// PengVIn's guarded copies (set by host.cpp). The kernel's process_vm_readv refuses the title's memory there: the card
// driver maps it (VM_PFNMAP | VM_IO; PengVIn crates/pengvin-loader/src/title_read.rs).
bool (*g_pvRead)(uintptr_t, uint8_t*, size_t) = nullptr;
bool (*g_pvWrite)(uintptr_t, const uint8_t*, size_t) = nullptr;

BOOL ReadProcessMemory(HANDLE, LPCVOID at, LPVOID out, SIZE_T n, SIZE_T* got) {
    if (g_pvRead) {
        const bool ok = n == 0 || g_pvRead(uintptr_t(at), static_cast<uint8_t*>(out), n);
        if (got)
            *got = ok ? n : 0;
        return ok;
    }
    iovec to{out, n}, from{const_cast<void*>(at), n};
    const ssize_t r = process_vm_readv(getpid(), &to, 1, &from, 1, 0);
    if (got)
        *got = r > 0 ? size_t(r) : 0;
    return r == ssize_t(n);
}

BOOL WriteProcessMemory(HANDLE, LPVOID at, LPCVOID in, SIZE_T n, SIZE_T* put) {
    if (g_pvWrite) {
        const bool ok = n == 0 || g_pvWrite(uintptr_t(at), static_cast<const uint8_t*>(in), n);
        if (put)
            *put = ok ? n : 0;
        return ok;
    }
    iovec from{const_cast<void*>(in), n}, to{at, n};
    const ssize_t r = process_vm_writev(getpid(), &from, 1, &to, 1, 0);
    if (put)
        *put = r > 0 ? size_t(r) : 0;
    return r == ssize_t(n);
}

static int Prot(DWORD p) { return p == PAGE_EXECUTE_READ ? PROT_READ | PROT_EXEC : PROT_READ | PROT_WRITE; }

LPVOID VirtualAlloc(LPVOID, SIZE_T n, DWORD, DWORD protect) {
    void* p = mmap(nullptr, n, Prot(protect), MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    return p == MAP_FAILED ? nullptr : p;
}

BOOL VirtualProtect(LPVOID at, SIZE_T n, DWORD protect, DWORD* old) {
    if (old)
        *old = PAGE_READWRITE;
    return mprotect(at, n, Prot(protect)) == 0;
}

DWORD GetCurrentThreadId() { return DWORD(syscall(SYS_gettid)); }
void Sleep(DWORD ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }
BOOL QueryPerformanceCounter(LARGE_INTEGER* t) {
    t->QuadPart = std::chrono::steady_clock::now().time_since_epoch() / std::chrono::nanoseconds(1);
    return TRUE;
}
BOOL QueryPerformanceFrequency(LARGE_INTEGER* f) { return f->QuadPart = 1000000000, TRUE; }

namespace {
struct Event {
    std::mutex m;
    std::condition_variable cv;
    bool set = false;
};
}  // namespace
HANDLE CreateEventW(void*, BOOL, BOOL set, const wchar_t*) {
    auto* e = new Event;
    e->set = set;
    return e;
}
BOOL SetEvent(HANDLE h) {
    auto* e = static_cast<Event*>(h);
    std::lock_guard lk(e->m);
    e->set = true;
    e->cv.notify_all();
    return TRUE;
}
DWORD WaitForSingleObject(HANDLE h, DWORD ms) {
    auto* e = static_cast<Event*>(h);
    std::unique_lock lk(e->m);
    return e->cv.wait_for(lk, std::chrono::milliseconds(ms), [&] { return e->set; }) ? WAIT_OBJECT_0 : WAIT_TIMEOUT;
}
// Files (compat_debug.cpp) are odd numbers: fd << 1 | 1; events are heap pointers.
BOOL CloseHandle(HANDLE h) {
    if (uintptr_t(h) & 1)
        return close(int(uintptr_t(h) >> 1)) == 0;
    return delete static_cast<Event*>(h), TRUE;
}

// As Windows: n = -1 counts (and writes) the final 0 too; cap 0 only counts.
int WideCharToMultiByte(UINT, DWORD, const wchar_t* in, int n, char* out, int cap, const char*, BOOL*) {
    std::string s;
    const size_t len = n < 0 ? wcslen(in) + 1 : size_t(n);
    for (size_t i = 0; i < len; ++i) {
        uint32_t c = uint32_t(in[i]);
        if (c > 0x10FFFF || (c >= 0xD800 && c < 0xE000))
            c = 0xFFFD;
        if (c < 0x80)
            s += char(c);
        else if (c < 0x800)
            s += char(0xC0 | c >> 6), s += char(0x80 | (c & 63));
        else if (c < 0x10000)
            s += char(0xE0 | c >> 12), s += char(0x80 | ((c >> 6) & 63)), s += char(0x80 | (c & 63));
        else
            s += char(0xF0 | c >> 18), s += char(0x80 | ((c >> 12) & 63)), s += char(0x80 | ((c >> 6) & 63)), s += char(0x80 | (c & 63));
    }
    if (!cap)
        return int(s.size());
    if (s.size() > size_t(cap))
        return 0;
    s.copy(out, s.size());
    return int(s.size());
}

int MultiByteToWideChar(UINT, DWORD, const char* in, int n, wchar_t* out, int cap) {
    std::wstring w;
    const size_t len = n < 0 ? std::char_traits<char>::length(in) + 1 : size_t(n);
    for (size_t i = 0; i < len;) {
        const uint8_t c = uint8_t(in[i++]);
        int more = c >= 0xF0 && c < 0xF8 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
        uint32_t v = c < 0x80 ? c : more ? c & (0x3F >> more) : 0xFFFD;
        for (; more; --more) {
            if (i >= len || (uint8_t(in[i]) & 0xC0) != 0x80) {
                v = 0xFFFD;
                break;
            }
            v = v << 6 | (uint8_t(in[i++]) & 63);
        }
        w += wchar_t(v);
    }
    if (!cap)
        return int(w.size());
    if (w.size() > size_t(cap))
        return 0;
    w.copy(out, w.size());
    return int(w.size());
}

static std::string File(const wchar_t* w) {
    const int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    std::string s(size_t(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w, -1, s.data(), n, nullptr, nullptr);
    s.pop_back();
    for (char& c : s)
        if (c == '\\')
            c = '/';
    return s;
}

FILE* _wfopen(const wchar_t* path, const wchar_t* mode) { return fopen(File(path).c_str(), File(mode).c_str()); }
BOOL MoveFileExW(const wchar_t* from, const wchar_t* to, DWORD) { return rename(File(from).c_str(), File(to).c_str()) == 0; }
