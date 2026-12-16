// The mod loader: one small DLL in the game folder that the game loads by itself, because it has the name of a DLL the
// game needs (Bink, the video player). It passes every Bink call on to the real one, renamed <name>Hooked.dll, and
// loads every .dll and .asi in <game folder>\mods\, in the order of their names. Log: mods\modloader.log.
//
// It knows nothing about the game's version or about what started the game. Two rules keep it that way:
//  - no C runtime and no imports but GetModuleFileNameW and Bink itself: some hosts map the game's DLLs on their own
//    and stand in for system functions. The real ones come from kernel32, found through the process's module list, so
//    mods are loaded by Windows' own loader like any other DLL;
//  - the Bink functions are plain jumps (made from <name>.txt by CMake), so arguments don't matter.
#include <windows.h>
#include <winternl.h>

namespace {

// ------------------------------------------------------------ system functions
struct {
    decltype(&::LoadLibraryExW) LoadLibraryExW;
    decltype(&::GetLastError) GetLastError;
    decltype(&::FindFirstFileW) FindFirstFileW;
    decltype(&::FindNextFileW) FindNextFileW;
    decltype(&::FindClose) FindClose;
    decltype(&::CreateFileW) CreateFileW;
    decltype(&::WriteFile) WriteFile;
    decltype(&::CloseHandle) CloseHandle;
    decltype(&::CreateDirectoryW) CreateDirectoryW;
    decltype(&::GetLocalTime) GetLocalTime;
    decltype(&::GetCurrentProcessId) GetCurrentProcessId;
    decltype(&::CreateMutexW) CreateMutexW;
} k;

wchar_t Lower(wchar_t c) { return c >= L'A' && c <= L'Z' ? wchar_t(c + 32) : c; }

int Compare(const wchar_t* a, const wchar_t* b) {  // ignores case
    while (*a && Lower(*a) == Lower(*b))
        ++a, ++b;
    return int(Lower(*a)) - int(Lower(*b));
}

bool Same(const char* a, const char* b) {
    while (*a && *a == *b)
        ++a, ++b;
    return *a == *b;
}

BYTE* FindKernel32() {
    auto* list = &NtCurrentTeb()->ProcessEnvironmentBlock->Ldr->InMemoryOrderModuleList;
    for (LIST_ENTRY* e = list->Flink; e != list; e = e->Flink) {
        auto* m = CONTAINING_RECORD(e, LDR_DATA_TABLE_ENTRY, InMemoryOrderLinks);
        const UNICODE_STRING& path = m->FullDllName;
        int n = path.Length / 2, start = n;
        while (start > 0 && path.Buffer[start - 1] != L'\\')
            --start;
        const wchar_t* want = L"kernel32.dll";
        int i = 0;
        while (start + i < n && want[i] && Lower(path.Buffer[start + i]) == want[i])
            ++i;
        if (start + i == n && !want[i])
            return static_cast<BYTE*>(m->DllBase);
    }
    return nullptr;
}

void* Export(BYTE* base, const char* name) {
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(base + reinterpret_cast<IMAGE_DOS_HEADER*>(base)->e_lfanew);
    const auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
    auto* exp = reinterpret_cast<IMAGE_EXPORT_DIRECTORY*>(base + dir.VirtualAddress);
    auto* names = reinterpret_cast<DWORD*>(base + exp->AddressOfNames);
    auto* ordinals = reinterpret_cast<WORD*>(base + exp->AddressOfNameOrdinals);
    auto* functions = reinterpret_cast<DWORD*>(base + exp->AddressOfFunctions);
    for (DWORD i = 0; i < exp->NumberOfNames; ++i)
        if (Same(reinterpret_cast<char*>(base + names[i]), name)) {
            DWORD at = functions[ordinals[i]];
            bool forwarded = at >= dir.VirtualAddress && at < dir.VirtualAddress + dir.Size;
            return forwarded ? nullptr : base + at;
        }
    return nullptr;
}

bool FindFunctions() {
    BYTE* kernel32 = FindKernel32();
    if (!kernel32)
        return false;
    auto get = reinterpret_cast<decltype(&::GetProcAddress)>(Export(kernel32, "GetProcAddress"));
    if (!get)
        return false;
    bool ok = true;
#define GET(name) ok &= (k.name = reinterpret_cast<decltype(k.name)>(get(HMODULE(kernel32), #name))) != nullptr
    GET(LoadLibraryExW), GET(GetLastError), GET(FindFirstFileW), GET(FindNextFileW), GET(FindClose), GET(CreateFileW);
    GET(WriteFile), GET(CloseHandle), GET(CreateDirectoryW), GET(GetLocalTime), GET(GetCurrentProcessId);
    GET(CreateMutexW);
#undef GET
    return ok;
}

// ------------------------------------------------------------------------ text
template <class C, int N>
struct Text {  // always ends in 0; too much is cut off
    C at[N];
    int n;
    void Set(const wchar_t* s) { n = 0, Add(s); }
    template <class S>
    void Add(const S* s) {
        for (; *s && n < N - 1; ++s)
            at[n++] = C(sizeof(C) == 1 && unsigned(*s) > 126 ? '?' : *s);
        at[n] = 0;
    }
    void Number(unsigned v, int digits = 1) {
        char d[12], *p = d + 11;
        *p = 0;
        for (; v || digits > 0; v /= 10, --digits)
            *--p = char('0' + v % 10);
        Add(p);
    }
};

// Not on the stack: big stack frames need a C runtime function
Text<wchar_t, 1024> g_mods, g_path;
Text<char, 1024> g_line;
HANDLE g_log = INVALID_HANDLE_VALUE;

void Write() {
    g_line.Add("\r\n");
    DWORD written;
    if (g_log != INVALID_HANDLE_VALUE)
        k.WriteFile(g_log, g_line.at, DWORD(g_line.n), &written, nullptr);
}

void Begin() {
    SYSTEMTIME t;
    k.GetLocalTime(&t);
    g_line.n = 0;
    g_line.Number(t.wHour, 2), g_line.Add(":"), g_line.Number(t.wMinute, 2), g_line.Add(":"), g_line.Number(t.wSecond, 2);
    g_line.Add("  ");
}

// ------------------------------------------------------------------------ mods
constexpr int kMaxMods = 256, kMaxName = 128;
wchar_t g_names[kMaxMods][kMaxName];
WIN32_FIND_DATAW g_found;

bool IsMod(const wchar_t* name) {
    int n = 0;
    while (name[n])
        ++n;
    return n > 4 && n < kMaxName && (Compare(name + n - 4, L".dll") == 0 || Compare(name + n - 4, L".asi") == 0);
}

int ListMods() {
    g_path.Set(g_mods.at), g_path.Add(L"*");
    HANDLE h = k.FindFirstFileW(g_path.at, &g_found);
    if (h == INVALID_HANDLE_VALUE)
        return 0;
    int count = 0;
    do {
        if ((g_found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || !IsMod(g_found.cFileName) || count == kMaxMods)
            continue;
        int at = count++;  // sorted in
        while (at > 0 && Compare(g_names[at - 1], g_found.cFileName) > 0) {
            for (int i = 0; i < kMaxName; ++i)
                g_names[at][i] = g_names[at - 1][i];
            --at;
        }
        int i = 0;
        for (; g_found.cFileName[i]; ++i)
            g_names[at][i] = g_found.cFileName[i];
        g_names[at][i] = 0;
    } while (k.FindNextFileW(h, &g_found));
    k.FindClose(h);
    return count;
}

// One loader per process, whatever name it has been given.
bool First() {
    g_path.Set(L"Local\\SkylineModLoader-"), g_path.Number(k.GetCurrentProcessId());
    HANDLE m = k.CreateMutexW(nullptr, FALSE, g_path.at);
    return m && k.GetLastError() != ERROR_ALREADY_EXISTS;
}

void Run(HMODULE self) {
    if (!FindFunctions() || !First())
        return;
    DWORD n = GetModuleFileNameW(self, g_mods.at, 1000);
    if (!n || n >= 1000)
        return;
    while (n > 0 && g_mods.at[n - 1] != L'\\' && g_mods.at[n - 1] != L'/')
        --n;
    g_mods.at[n] = 0, g_mods.n = int(n);
    g_mods.Add(L"mods\\");
    k.CreateDirectoryW(g_mods.at, nullptr);
    g_path.Set(g_mods.at), g_path.Add(L"modloader.log");
    g_log = k.CreateFileW(g_path.at, GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);

    int count = ListMods();
    Begin(), g_line.Number(unsigned(count)), g_line.Add(count == 1 ? " mod in " : " mods in "), g_line.Add(g_mods.at), Write();
    for (int i = 0; i < count; ++i) {
        Begin(), g_line.Add("loading "), g_line.Add(g_names[i]), Write();  // before: a mod that crashes is the last line
        g_path.Set(g_mods.at), g_path.Add(g_names[i]);
        HMODULE m = k.LoadLibraryExW(g_path.at, nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        DWORD error = k.GetLastError();
        Begin();
        if (m)
            g_line.Add("loaded  "), g_line.Add(g_names[i]);
        else
            g_line.Add("FAILED  "), g_line.Add(g_names[i]), g_line.Add(" (Windows error "), g_line.Number(error), g_line.Add(")");
        Write();
    }
    if (g_log != INVALID_HANDLE_VALUE)
        k.CloseHandle(g_log);
}

}  // namespace

// The entry point itself (no C runtime). Never fails: the game needs this DLL for its videos.
extern "C" BOOL WINAPI Entry(HINSTANCE self, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH)
        Run(self);
    return TRUE;
}
