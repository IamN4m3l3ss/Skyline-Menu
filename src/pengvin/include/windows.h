#pragma once
// The few Windows names the shared code uses, for the PengVIn build. Text is UTF-8 outside, wchar_t is 32 bit.
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cwchar>
#include <cwctype>

#define __fastcall __attribute__((ms_abi))  // the game's functions
#define WINAPI
#define CALLBACK

using BYTE = uint8_t;
using WORD = uint16_t;
using SHORT = int16_t;
using DWORD = uint32_t;
using BOOL = int;
using UINT = unsigned;
using SIZE_T = size_t;
using HANDLE = void*;
using HWND = void*;
using HMODULE = void*;
using LPCVOID = const void*;
using LPVOID = void*;
union LARGE_INTEGER {
    int64_t QuadPart;
};
#define TRUE 1
#define FALSE 0
#define MAX_PATH 260

// memory of this process: fails on a bad address instead of faulting
HANDLE GetCurrentProcess();
BOOL ReadProcessMemory(HANDLE, LPCVOID at, LPVOID out, SIZE_T n, SIZE_T* got);
BOOL WriteProcessMemory(HANDLE, LPVOID at, LPCVOID in, SIZE_T n, SIZE_T* put);
#define MEM_COMMIT 0x1000
#define MEM_RESERVE 0x2000
#define PAGE_READWRITE 0x04
#define PAGE_EXECUTE_READ 0x20
LPVOID VirtualAlloc(LPVOID, SIZE_T n, DWORD, DWORD protect);
BOOL VirtualProtect(LPVOID at, SIZE_T n, DWORD protect, DWORD* old);
inline BOOL FlushInstructionCache(HANDLE, LPCVOID, SIZE_T) { return TRUE; }

// threads and time
DWORD GetCurrentThreadId();
void Sleep(DWORD ms);
BOOL QueryPerformanceCounter(LARGE_INTEGER* t);
BOOL QueryPerformanceFrequency(LARGE_INTEGER* f);
HANDLE CreateEventW(void*, BOOL manual, BOOL set, const wchar_t*);  // manual reset only
BOOL SetEvent(HANDLE);
DWORD WaitForSingleObject(HANDLE, DWORD ms);
BOOL CloseHandle(HANDLE);
#define WAIT_OBJECT_0 0u
#define WAIT_TIMEOUT 258u

// text and files
#define CP_UTF8 65001
int WideCharToMultiByte(UINT, DWORD, const wchar_t* in, int n, char* out, int cap, const char*, BOOL*);
int MultiByteToWideChar(UINT, DWORD, const char* in, int n, wchar_t* out, int cap);
FILE* _wfopen(const wchar_t* path, const wchar_t* mode);  // backslashes are fine
#define MOVEFILE_REPLACE_EXISTING 1
#define MOVEFILE_WRITE_THROUGH 8
BOOL MoveFileExW(const wchar_t* from, const wchar_t* to, DWORD);
inline int _wcsicmp(const wchar_t* a, const wchar_t* b) { return wcscasecmp(a, b); }

// keys
enum : int {
    VK_LBUTTON = 0x01, VK_BACK = 0x08, VK_TAB = 0x09, VK_RETURN = 0x0D, VK_SHIFT = 0x10, VK_CONTROL = 0x11, VK_MENU = 0x12,
    VK_PAUSE = 0x13, VK_CAPITAL = 0x14, VK_ESCAPE = 0x1B, VK_SPACE = 0x20, VK_PRIOR = 0x21, VK_NEXT = 0x22, VK_END = 0x23,
    VK_HOME = 0x24, VK_LEFT = 0x25, VK_UP = 0x26, VK_RIGHT = 0x27, VK_DOWN = 0x28, VK_INSERT = 0x2D, VK_DELETE = 0x2E,
    VK_NUMPAD0 = 0x60, VK_NUMPAD2 = 0x62, VK_NUMPAD4 = 0x64, VK_NUMPAD5 = 0x65, VK_NUMPAD6 = 0x66, VK_NUMPAD8 = 0x68,
    VK_NUMPAD9 = 0x69, VK_MULTIPLY = 0x6A, VK_ADD = 0x6B, VK_SUBTRACT = 0x6D, VK_DECIMAL = 0x6E, VK_DIVIDE = 0x6F,
    VK_F1 = 0x70, VK_F3 = 0x72, VK_F4 = 0x73, VK_F8 = 0x77, VK_F9 = 0x78, VK_F10 = 0x79, VK_F12 = 0x7B, VK_F24 = 0x87,
    VK_SCROLL = 0x91, VK_LSHIFT = 0xA0, VK_RSHIFT = 0xA1, VK_LCONTROL = 0xA2, VK_RCONTROL = 0xA3, VK_LMENU = 0xA4,
    VK_RMENU = 0xA5, VK_OEM_1 = 0xBA, VK_OEM_PLUS = 0xBB, VK_OEM_COMMA = 0xBC, VK_OEM_MINUS = 0xBD, VK_OEM_PERIOD = 0xBE,
    VK_OEM_2 = 0xBF, VK_OEM_3 = 0xC0, VK_OEM_4 = 0xDB, VK_OEM_5 = 0xDC, VK_OEM_6 = 0xDD, VK_OEM_7 = 0xDE
};

// ------------------------------------------------------------------ research tools (PengVIn dev build, compat_debug.cpp)
using LONG = int32_t;
using ULONG = uint32_t;
using DWORD64 = uint64_t;
using ULONGLONG = uint64_t;
using LPCWSTR = const wchar_t*;
using LPWSTR = wchar_t*;
#define INVALID_HANDLE_VALUE (reinterpret_cast<HANDLE>(intptr_t(-1)))

#define IMAGE_DOS_SIGNATURE 0x5A4D
#define IMAGE_NT_SIGNATURE 0x00004550
#define IMAGE_NT_OPTIONAL_HDR64_MAGIC 0x20B
#define IMAGE_DIRECTORY_ENTRY_EXPORT 0
#define IMAGE_DIRECTORY_ENTRY_EXCEPTION 3
#define IMAGE_DIRECTORY_ENTRY_BASERELOC 5
#define IMAGE_SCN_MEM_DISCARDABLE 0x02000000
#define IMAGE_SCN_MEM_EXECUTE 0x20000000
#define IMAGE_SCN_MEM_READ 0x40000000
#define IMAGE_SCN_MEM_WRITE 0x80000000
#define IMAGE_REL_BASED_DIR64 10
#define UNW_FLAG_EHANDLER 1
#define UNW_FLAG_UHANDLER 2
#define UNW_FLAG_CHAININFO 4
struct IMAGE_DOS_HEADER {
    WORD e_magic, e_cblp, e_cp, e_crlc, e_cparhdr, e_minalloc, e_maxalloc, e_ss, e_sp, e_csum, e_ip, e_cs, e_lfarlc, e_ovno;
    WORD e_res[4], e_oemid, e_oeminfo, e_res2[10];
    LONG e_lfanew;
};
struct IMAGE_FILE_HEADER {
    WORD Machine, NumberOfSections;
    DWORD TimeDateStamp, PointerToSymbolTable, NumberOfSymbols;
    WORD SizeOfOptionalHeader, Characteristics;
};
struct IMAGE_DATA_DIRECTORY {
    DWORD VirtualAddress, Size;
};
struct IMAGE_OPTIONAL_HEADER64 {
    WORD Magic;
    BYTE MajorLinkerVersion, MinorLinkerVersion;
    DWORD SizeOfCode, SizeOfInitializedData, SizeOfUninitializedData, AddressOfEntryPoint, BaseOfCode;
    ULONGLONG ImageBase;
    DWORD SectionAlignment, FileAlignment;
    WORD MajorOperatingSystemVersion, MinorOperatingSystemVersion, MajorImageVersion, MinorImageVersion, MajorSubsystemVersion,
        MinorSubsystemVersion;
    DWORD Win32VersionValue, SizeOfImage, SizeOfHeaders, CheckSum;
    WORD Subsystem, DllCharacteristics;
    ULONGLONG SizeOfStackReserve, SizeOfStackCommit, SizeOfHeapReserve, SizeOfHeapCommit;
    DWORD LoaderFlags, NumberOfRvaAndSizes;
    IMAGE_DATA_DIRECTORY DataDirectory[16];
};
struct IMAGE_NT_HEADERS64 {
    DWORD Signature;
    IMAGE_FILE_HEADER FileHeader;
    IMAGE_OPTIONAL_HEADER64 OptionalHeader;
};
struct IMAGE_SECTION_HEADER {
    BYTE Name[8];
    union {
        DWORD PhysicalAddress, VirtualSize;
    } Misc;
    DWORD VirtualAddress, SizeOfRawData, PointerToRawData, PointerToRelocations, PointerToLinenumbers;
    WORD NumberOfRelocations, NumberOfLinenumbers;
    DWORD Characteristics;
};
#define IMAGE_FIRST_SECTION(nt)                                                                                         \
    (reinterpret_cast<IMAGE_SECTION_HEADER*>(reinterpret_cast<uint8_t*>(&(nt)->OptionalHeader) +                       \
                                             (nt)->FileHeader.SizeOfOptionalHeader))
struct IMAGE_EXPORT_DIRECTORY {
    DWORD Characteristics, TimeDateStamp;
    WORD MajorVersion, MinorVersion;
    DWORD Name, Base, NumberOfFunctions, NumberOfNames, AddressOfFunctions, AddressOfNames, AddressOfNameOrdinals;
};
struct IMAGE_BASE_RELOCATION {
    DWORD VirtualAddress, SizeOfBlock;
};
struct RUNTIME_FUNCTION {
    DWORD BeginAddress, EndAddress, UnwindData;
};
using PRUNTIME_FUNCTION = RUNTIME_FUNCTION*;
static_assert(sizeof(IMAGE_NT_HEADERS64) == 264 && sizeof(IMAGE_SECTION_HEADER) == 40 && sizeof(IMAGE_DOS_HEADER) == 64);
PRUNTIME_FUNCTION RtlLookupFunctionEntry(DWORD64 pc, DWORD64* imageBase, void*);  // the title's .pdata only

#define MEM_FREE 0x10000
#define MEM_PRIVATE 0x20000
#define MEM_MAPPED 0x40000
#define MEM_IMAGE 0x1000000
#define PAGE_NOACCESS 0x01
#define PAGE_READONLY 0x02
#define PAGE_WRITECOPY 0x08
#define PAGE_EXECUTE 0x10
#define PAGE_EXECUTE_READWRITE 0x40
#define PAGE_EXECUTE_WRITECOPY 0x80
#define PAGE_GUARD 0x100
struct MEMORY_BASIC_INFORMATION {
    void* BaseAddress;
    void* AllocationBase;
    DWORD AllocationProtect;
    WORD PartitionId;
    SIZE_T RegionSize;
    DWORD State, Protect, Type;
};
SIZE_T VirtualQuery(LPCVOID at, MEMORY_BASIC_INFORMATION* out, SIZE_T n);  // from /proc/self/maps

#define GENERIC_READ 0x80000000u
#define FILE_SHARE_READ 1
#define FILE_SHARE_WRITE 2
#define FILE_SHARE_DELETE 4
#define OPEN_EXISTING 3
struct OVERLAPPED {
    uintptr_t Internal, InternalHigh;
    DWORD Offset, OffsetHigh;
    HANDLE hEvent;
};
HANDLE CreateFileW(LPCWSTR path, DWORD, DWORD, void*, DWORD, DWORD, HANDLE);  // reading only
BOOL ReadFile(HANDLE f, void* out, DWORD n, DWORD* got, OVERLAPPED* at);   // at: pread at that offset
DWORD GetCurrentProcessId();
DWORD GetPrivateProfileStringW(LPCWSTR section, LPCWSTR key, LPCWSTR def, LPWSTR out, DWORD cap, LPCWSTR file);
BOOL WritePrivateProfileStringW(LPCWSTR section, LPCWSTR key, LPCWSTR value, LPCWSTR file);
int rand_s(unsigned* out);
#define THREAD_PRIORITY_BELOW_NORMAL (-1)
inline HANDLE GetCurrentThread() { return nullptr; }
inline BOOL SetThreadPriority(HANDLE, int) { return TRUE; }  // scans run at normal priority there
