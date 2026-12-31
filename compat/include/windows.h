#pragma once
// Linux compatibility layer for worldoutfits/src and plugin/src under PengVIn ABI v1.8.

#include <csetjmp>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <cwchar>
#include <pthread.h>
#include <string>

typedef pthread_mutex_t SRWLOCK;
#define SRWLOCK_INIT PTHREAD_MUTEX_INITIALIZER
static inline void AcquireSRWLockExclusive(SRWLOCK *lock) { pthread_mutex_lock(lock); }
static inline void ReleaseSRWLockExclusive(SRWLOCK *lock) { pthread_mutex_unlock(lock); }

typedef void *HMODULE;
typedef void *HWND;
typedef void *HANDLE;
typedef void *LPVOID;
typedef const char *LPCSTR;
typedef const wchar_t *LPCWSTR;
typedef wchar_t *LPWSTR;
typedef uint32_t DWORD;
typedef uint64_t DWORD64;
typedef uint16_t WORD;
typedef uint8_t BYTE;
typedef int BOOL;
typedef int32_t LONG;
typedef int64_t LONG64;
typedef uint64_t ULONGLONG;
typedef int16_t SHORT;
typedef uint32_t UINT;
typedef size_t SIZE_T;

#ifndef TRUE
#define TRUE 1
#endif
#ifndef FALSE
#define FALSE 0
#endif

#define APIENTRY
#define WINAPI
#define __declspec(x)

#ifndef __fastcall
#define __fastcall __attribute__((ms_abi))
#endif
#define LO_MS_ABI __attribute__((ms_abi))

#define MAX_PATH 4096

#define INVALID_FILE_ATTRIBUTES ((DWORD)0xFFFFFFFFu)
#define FILE_ATTRIBUTE_DIRECTORY 0x10u
#define MOVEFILE_REPLACE_EXISTING 0x1u
#define CP_UTF8 65001u

#define MEM_COMMIT 0x1000u
#define MEM_RESERVE 0x2000u
#define MEM_FREE 0x10000u
#define PAGE_NOACCESS 0x01u
#define PAGE_READONLY 0x02u
#define PAGE_READWRITE 0x04u
#define PAGE_WRITECOPY 0x08u
#define PAGE_EXECUTE_READ 0x20u
#define PAGE_EXECUTE_READWRITE 0x40u
#define PAGE_EXECUTE_WRITECOPY 0x80u
#define PAGE_GUARD 0x100u

// Standard Windows VK_* constants
#ifndef VK_LBUTTON
#define VK_LBUTTON 0x01
#define VK_RBUTTON 0x02
#define VK_MBUTTON 0x04
#define VK_BACK 0x08
#define VK_TAB 0x09
#define VK_RETURN 0x0D
#define VK_SHIFT 0x10
#define VK_CONTROL 0x11
#define VK_MENU 0x12
#define VK_ESCAPE 0x1B
#define VK_SPACE 0x20
#define VK_PRIOR 0x21
#define VK_NEXT 0x22
#define VK_END 0x23
#define VK_HOME 0x24
#define VK_LEFT 0x25
#define VK_UP 0x26
#define VK_RIGHT 0x27
#define VK_DOWN 0x28
#define VK_INSERT 0x2D
#define VK_DELETE 0x2E
#define VK_LSHIFT 0xA0
#define VK_RSHIFT 0xA1
#define VK_LCONTROL 0xA2
#define VK_RCONTROL 0xA3
#define VK_LMENU 0xA4
#define VK_RMENU 0xA5
#endif

union LARGE_INTEGER {
    int64_t QuadPart;
};

struct MEMORY_BASIC_INFORMATION {
    void *BaseAddress;
    void *AllocationBase;
    DWORD AllocationProtect;
    SIZE_T RegionSize;
    DWORD State;
    DWORD Protect;
    DWORD Type;
};

// Minimal PE64 structs for read-only image header / .pdata inspection.
struct IMAGE_DOS_HEADER {
    uint16_t e_magic;
    uint16_t e_cblp;
    uint16_t e_cp;
    uint16_t e_crlc;
    uint16_t e_cparhdr;
    uint16_t e_minalloc;
    uint16_t e_maxalloc;
    uint16_t e_ss;
    uint16_t e_sp;
    uint16_t e_csum;
    uint16_t e_ip;
    uint16_t e_cs;
    uint16_t e_lfarlc;
    uint16_t e_ovno;
    uint16_t e_res[4];
    uint16_t e_oemid;
    uint16_t e_oeminfo;
    uint16_t e_res2[10];
    int32_t e_lfanew;
};

struct IMAGE_FILE_HEADER {
    uint16_t Machine;
    uint16_t NumberOfSections;
    uint32_t TimeDateStamp;
    uint32_t PointerToSymbolTable;
    uint32_t NumberOfSymbols;
    uint16_t SizeOfOptionalHeader;
    uint16_t Characteristics;
};

struct IMAGE_DATA_DIRECTORY {
    uint32_t VirtualAddress;
    uint32_t Size;
};

#define IMAGE_DIRECTORY_ENTRY_EXCEPTION 3

struct IMAGE_OPTIONAL_HEADER64 {
    uint16_t Magic;
    uint8_t MajorLinkerVersion;
    uint8_t MinorLinkerVersion;
    uint32_t SizeOfCode;
    uint32_t SizeOfInitializedData;
    uint32_t SizeOfUninitializedData;
    uint32_t AddressOfEntryPoint;
    uint32_t BaseOfCode;
    uint64_t ImageBase;
    uint32_t SectionAlignment;
    uint32_t FileAlignment;
    uint16_t MajorOperatingSystemVersion;
    uint16_t MinorOperatingSystemVersion;
    uint16_t MajorImageVersion;
    uint16_t MinorImageVersion;
    uint16_t MajorSubsystemVersion;
    uint16_t MinorSubsystemVersion;
    uint32_t Win32VersionValue;
    uint32_t SizeOfImage;
    uint32_t SizeOfHeaders;
    uint32_t CheckSum;
    uint16_t Subsystem;
    uint16_t DllCharacteristics;
    uint64_t SizeOfStackReserve;
    uint64_t SizeOfStackCommit;
    uint64_t SizeOfHeapReserve;
    uint64_t SizeOfHeapCommit;
    uint32_t LoaderFlags;
    uint32_t NumberOfRvaAndSizes;
    IMAGE_DATA_DIRECTORY DataDirectory[16];
};

struct IMAGE_NT_HEADERS64 {
    uint32_t Signature;
    IMAGE_FILE_HEADER FileHeader;
    IMAGE_OPTIONAL_HEADER64 OptionalHeader;
};

struct IMAGE_SECTION_HEADER {
    uint8_t Name[8];
    union {
        uint32_t PhysicalAddress;
        uint32_t VirtualSize;
    } Misc;
    uint32_t VirtualAddress;
    uint32_t SizeOfRawData;
    uint32_t PointerToRawData;
    uint32_t PointerToRelocations;
    uint32_t PointerToLinenumbers;
    uint16_t NumberOfRelocations;
    uint16_t NumberOfLinenumbers;
    uint32_t Characteristics;
};

struct RUNTIME_FUNCTION {
    uint32_t BeginAddress;
    uint32_t EndAddress;
    uint32_t UnwindData;
};

inline IMAGE_SECTION_HEADER *IMAGE_FIRST_SECTION(IMAGE_NT_HEADERS64 *nt) {
    return reinterpret_cast<IMAGE_SECTION_HEADER *>(
        reinterpret_cast<uint8_t *>(&nt->OptionalHeader) + nt->FileHeader.SizeOfOptionalHeader);
}

// RAII fault guard replacing Windows SEH (__try / __except).
struct LoGuard;
extern "C" {
void lo_guard_push(LoGuard *g);
void lo_guard_pop(LoGuard *g);
uint32_t lo_guard_last_code(void);
uint64_t lo_monotonic_ms(void);
double lo_monotonic_sec(void);
uint64_t lo_monotonic_ns(void);
size_t lo_utf8_to_utf16le(const char *utf8, char16_t *out, size_t cap);
void lo_log_line(uint8_t level, const char *msg);
bool lo_mem_is_readable(uint64_t addr, size_t len);
bool lo_mem_read(uint64_t addr, void *out, size_t len);
bool lo_call_win64(uint64_t func, const uint64_t *args, size_t count, uint64_t *out_rax);
uint64_t lo_title_tls_block(void);
bool lo_original_bytes(uint64_t target, void *out, size_t len);
uint64_t lo_alloc_near_stub(const uint8_t *code, size_t len);
uint64_t lo_story_root(void);
bool lo_story_invoke_and_pin(
    uint64_t hash,
    const uint64_t *args,
    size_t argc,
    uint64_t pin_rva,
    uint64_t out_holder[4],
    uint64_t *out_task);
uint32_t lo_title_image_size(void);
const char *lo_mod_dir(void);
const char *lo_data_dir(void);
void lo_set_key_binds(const char *text);
const char *lo_key_binds(void);
const char *lo_built_dir(void);
const char *lo_places_path(void);
const char *lo_state_path(void);
const char *lo_edition(void);
bool lo_studio_pages_allowed(void);
bool lo_menu_open(void);
bool lo_is_key_down(uint8_t vk);
uint32_t lo_mouse_buttons(void);
bool lo_is_window_focused(void);
void *lo_current_fiber(void);
bool lo_is_studio_main_fiber(void);
uint32_t lo_current_tid(void);
uint32_t lo_current_pid(void);
SIZE_T lo_virtual_query(const void *addr, MEMORY_BASIC_INFORMATION *out, SIZE_T len);
BOOL lo_virtual_protect(void *addr, SIZE_T len, DWORD new_prot, DWORD *old_prot);
bool lo_ini_read_str(const char *path, const char *section, const char *key, const char *def,
                     char *out, size_t cap);
bool lo_ini_write_str(const char *path, const char *section, const char *key, const char *val);
bool lo_file_exists_utf8(const char *path);
bool lo_move_file_utf8(const char *src, const char *dst);
void lo_env_set(const char *name, const char *val);
size_t lo_env_get(const char *name, char *out, size_t cap);
}

struct LoGuard {
    sigjmp_buf state;
    LoGuard *prev = nullptr;
    volatile uint32_t code = 0;
    volatile bool armed = false;
    bool pushed = false;
    LoGuard() { lo_guard_push(this); }
    ~LoGuard() { lo_guard_pop(this); }
    LoGuard(const LoGuard &) = delete;
    LoGuard &operator=(const LoGuard &) = delete;
};

#define LO_TRY                                      \
    do {                                            \
        LoGuard _lo_guard;                          \
        if (sigsetjmp(_lo_guard.state, 1) == 0) {
#define LO_EXCEPT                                   \
            lo_guard_pop(&_lo_guard);               \
        } else {                                    \
            lo_guard_pop(&_lo_guard);
#define LO_END_TRY                                  \
        }                                           \
    } while (0)

inline DWORD GetExceptionCode() { return lo_guard_last_code(); }
inline uint64_t GetTickCount64() { return lo_monotonic_ms(); }
inline void *GetCurrentFiber() { return lo_current_fiber(); }
inline DWORD GetCurrentThreadId() { return lo_current_tid(); }
inline DWORD GetCurrentProcessId() { return lo_current_pid(); }
inline HANDLE GetCurrentProcess() { return reinterpret_cast<HANDLE>(uintptr_t(1)); }

inline BOOL QueryPerformanceFrequency(LARGE_INTEGER *f) {
    if (f) f->QuadPart = 1000000000LL;
    return TRUE;
}
inline BOOL QueryPerformanceCounter(LARGE_INTEGER *t) {
    if (t) t->QuadPart = static_cast<int64_t>(lo_monotonic_ns());
    return TRUE;
}

inline uint64_t __readgsqword(uint32_t offset) {
    uint64_t v = 0;
    asm volatile("movq %%gs:(%1), %0" : "=r"(v) : "r"(static_cast<uint64_t>(offset)));
    return v;
}

inline uint64_t __rdtsc() {
    uint32_t lo = 0, hi = 0;
    asm volatile("rdtsc" : "=a"(lo), "=d"(hi));
    return (static_cast<uint64_t>(hi) << 32) | lo;
}

inline char InterlockedExchange8(volatile char *target, char value) {
    return __atomic_exchange_n(target, value, __ATOMIC_SEQ_CST);
}
inline SHORT InterlockedExchange16(volatile SHORT *target, SHORT value) {
    return __atomic_exchange_n(target, value, __ATOMIC_SEQ_CST);
}
inline LONG InterlockedExchange(volatile LONG *target, LONG value) {
    return __atomic_exchange_n(target, value, __ATOMIC_SEQ_CST);
}
inline LONG64 InterlockedExchange64(volatile LONG64 *target, LONG64 value) {
    return __atomic_exchange_n(target, value, __ATOMIC_SEQ_CST);
}
inline unsigned char _InterlockedCompareExchange128(
    volatile long long *dst, long long high, long long low, long long *comparand) {
    unsigned char ok = 0;
    asm volatile(
        "lock cmpxchg16b %1\n\t"
        "sete %0"
        : "=q"(ok), "+m"(*reinterpret_cast<volatile __int128 *>(dst)),
          "+a"(comparand[0]), "+d"(comparand[1])
        : "b"(low), "c"(high)
        : "cc", "memory");
    return ok;
}

inline SIZE_T VirtualQuery(const void *addr, MEMORY_BASIC_INFORMATION *out, SIZE_T len) {
    return lo_virtual_query(addr, out, len);
}
inline BOOL VirtualProtect(void *addr, SIZE_T len, DWORD new_prot, DWORD *old_prot) {
    return lo_virtual_protect(addr, len, new_prot, old_prot);
}
inline BOOL FlushInstructionCache(HANDLE, const void *, SIZE_T) { return TRUE; }

inline SHORT GetAsyncKeyState(int vk) {
    if (vk == VK_LBUTTON) return (lo_mouse_buttons() & 1u) ? static_cast<SHORT>(0x8000) : 0;
    if (vk == VK_RBUTTON) return (lo_mouse_buttons() & 2u) ? static_cast<SHORT>(0x8000) : 0;
    if (vk == VK_MBUTTON) return (lo_mouse_buttons() & 4u) ? static_cast<SHORT>(0x8000) : 0;
    if (vk < 0 || vk > 255) return 0;
    return lo_is_key_down(static_cast<uint8_t>(vk)) ? static_cast<SHORT>(0x8000) : 0;
}

inline HWND GetForegroundWindow() {
    return lo_is_window_focused() ? reinterpret_cast<HWND>(uintptr_t(1)) : nullptr;
}
inline DWORD GetWindowThreadProcessId(HWND h, DWORD *pid) {
    if (pid) *pid = h ? lo_current_pid() : 0;
    return h ? lo_current_tid() : 0;
}
inline BOOL IsWindowVisible(HWND h) { return h != nullptr ? TRUE : FALSE; }
inline DWORD GetEnvironmentVariableW(LPCWSTR, LPWSTR, DWORD) { return 0; }
inline BOOL SetEnvironmentVariableA(LPCSTR name, LPCSTR val) {
    lo_env_set(name, val);
    return TRUE;
}
inline DWORD GetEnvironmentVariableA(LPCSTR name, char *buf, DWORD cap) {
    return static_cast<DWORD>(lo_env_get(name, buf, cap));
}
#define _SH_DENYNO 0x40
#ifndef sscanf_s
#define sscanf_s sscanf
#endif

// Narrow/wide string helpers (Linux wchar_t is UTF-32; files & INI paths are UTF-8).
inline std::string lo_wide_to_utf8(const wchar_t *ws) {
    if (!ws) return {};
    std::string out;
    for (; *ws; ++ws) {
        uint32_t cp = static_cast<uint32_t>(*ws);
        if (cp < 0x80) {
            out.push_back(static_cast<char>(cp));
        } else if (cp < 0x800) {
            out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else if (cp < 0x10000) {
            out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else if (cp <= 0x10FFFF) {
            out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        }
    }
    return out;
}

inline std::wstring lo_utf8_to_wide(const char *s) {
    if (!s) return {};
    std::wstring out;
    const auto *p = reinterpret_cast<const uint8_t *>(s);
    while (*p) {
        uint32_t cp = 0;
        if (*p < 0x80) {
            cp = *p++;
        } else if ((*p & 0xE0) == 0xC0 && p[1]) {
            cp = ((p[0] & 0x1Fu) << 6) | (p[1] & 0x3Fu);
            p += 2;
        } else if ((*p & 0xF0) == 0xE0 && p[1] && p[2]) {
            cp = ((p[0] & 0x0Fu) << 12) | ((p[1] & 0x3Fu) << 6) | (p[2] & 0x3Fu);
            p += 3;
        } else if ((*p & 0xF8) == 0xF0 && p[1] && p[2] && p[3]) {
            cp = ((p[0] & 0x07u) << 18) | ((p[1] & 0x3Fu) << 12) | ((p[2] & 0x3Fu) << 6) |
                 (p[3] & 0x3Fu);
            p += 4;
        } else {
            ++p;
            continue;
        }
        out.push_back(static_cast<wchar_t>(cp));
    }
    return out;
}

inline int WideCharToMultiByte(UINT, DWORD, LPCWSTR src, int, char *dst, int cap, const char *, BOOL *) {
    std::string u8 = lo_wide_to_utf8(src);
    if (!dst || cap <= 0) return static_cast<int>(u8.size() + 1);
    const size_t n = u8.size() < static_cast<size_t>(cap - 1) ? u8.size() : static_cast<size_t>(cap - 1);
    memcpy(dst, u8.data(), n);
    dst[n] = '\0';
    return static_cast<int>(n + 1);
}

inline int MultiByteToWideChar(UINT, DWORD, LPCSTR src, int, LPWSTR dst, int cap) {
    std::wstring ws = lo_utf8_to_wide(src);
    if (!dst || cap <= 0) return static_cast<int>(ws.size() + 1);
    const size_t n = ws.size() < static_cast<size_t>(cap - 1) ? ws.size() : static_cast<size_t>(cap - 1);
    memcpy(dst, ws.data(), n * sizeof(wchar_t));
    dst[n] = L'\0';
    return static_cast<int>(n + 1);
}

inline std::string lo_normalize_path(const std::wstring &wp) {
    std::string p = lo_wide_to_utf8(wp.c_str());
    for (char &c : p) {
        if (c == '\\') c = '/';
    }
    return p;
}

inline DWORD GetFileAttributesW(LPCWSTR path) {
    if (!path) return INVALID_FILE_ATTRIBUTES;
    std::string p = lo_normalize_path(path);
    return lo_file_exists_utf8(p.c_str()) ? 0x80u : INVALID_FILE_ATTRIBUTES;
}

inline BOOL MoveFileExW(LPCWSTR src, LPCWSTR dst, DWORD) {
    if (!src || !dst) return FALSE;
    return lo_move_file_utf8(lo_normalize_path(src).c_str(), lo_normalize_path(dst).c_str()) ? TRUE : FALSE;
}

inline BOOL DeleteFileW(LPCWSTR path) {
    if (!path) return FALSE;
    return std::remove(lo_normalize_path(path).c_str()) == 0 ? TRUE : FALSE;
}
inline int _wremove(LPCWSTR path) {
    if (!path) return -1;
    return std::remove(lo_normalize_path(path).c_str());
}

inline FILE *_wfopen(LPCWSTR path, LPCWSTR mode) {
    if (!path || !mode) return nullptr;
    return std::fopen(lo_normalize_path(path).c_str(), lo_wide_to_utf8(mode).c_str());
}
inline FILE *_wfsopen(LPCWSTR path, LPCWSTR mode, int) { return _wfopen(path, mode); }

inline int _stricmp(const char *a, const char *b) {
    if (!a || !b) return a == b ? 0 : (a ? 1 : -1);
    while (*a && *b) {
        int ca = (*a >= 'A' && *a <= 'Z') ? (*a | 0x20) : static_cast<unsigned char>(*a);
        int cb = (*b >= 'A' && *b <= 'Z') ? (*b | 0x20) : static_cast<unsigned char>(*b);
        if (ca != cb) return ca - cb;
        ++a;
        ++b;
    }
    return static_cast<unsigned char>(*a) - static_cast<unsigned char>(*b);
}

inline int _wtoi(const wchar_t *s) { return s ? static_cast<int>(wcstol(s, nullptr, 10)) : 0; }

inline void Sleep(DWORD ms) {
    struct timespec ts{};
    ts.tv_sec = ms / 1000u;
    ts.tv_nsec = static_cast<long>((ms % 1000u) * 1000000u);
    nanosleep(&ts, nullptr);
}

inline LONG InterlockedIncrement(volatile LONG *target) {
    return __atomic_add_fetch(target, 1, __ATOMIC_SEQ_CST);
}

inline LONG64 InterlockedCompareExchange64(volatile LONG64 *dst, LONG64 exch, LONG64 cmp) {
    LONG64 expected = cmp;
    __atomic_compare_exchange_n(dst, &expected, exch, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    return expected;
}

inline void *InterlockedExchangePointer(void *volatile *target, void *val) {
    return __atomic_exchange_n(target, val, __ATOMIC_SEQ_CST);
}

inline DWORD GetPrivateProfileStringW(LPCWSTR section, LPCWSTR key, LPCWSTR def, LPWSTR out, DWORD cap, LPCWSTR file) {
    if (!out || cap == 0) return 0;
    char buf[1024] = {};
    lo_ini_read_str(
        lo_normalize_path(file ? file : L"").c_str(),
        lo_wide_to_utf8(section).c_str(),
        lo_wide_to_utf8(key).c_str(),
        lo_wide_to_utf8(def).c_str(),
        buf,
        sizeof(buf));
    std::wstring ws = lo_utf8_to_wide(buf);
    const size_t n = ws.size() < static_cast<size_t>(cap - 1) ? ws.size() : static_cast<size_t>(cap - 1);
    memcpy(out, ws.data(), n * sizeof(wchar_t));
    out[n] = L'\0';
    return static_cast<DWORD>(n);
}

inline UINT GetPrivateProfileIntW(LPCWSTR section, LPCWSTR key, int def, LPCWSTR file) {
    wchar_t buf[64] = {};
    wchar_t dbuf[32] = {};
    swprintf(dbuf, 32, L"%d", def);
    GetPrivateProfileStringW(section, key, dbuf, buf, 64, file);
    return static_cast<UINT>(wcstol(buf, nullptr, 10));
}

inline BOOL WritePrivateProfileStringW(LPCWSTR section, LPCWSTR key, LPCWSTR val, LPCWSTR file) {
    if (!section || !key || !file) return TRUE;
    return lo_ini_write_str(
               lo_normalize_path(file).c_str(),
               lo_wide_to_utf8(section).c_str(),
               lo_wide_to_utf8(key).c_str(),
               val ? lo_wide_to_utf8(val).c_str() : "")
               ? TRUE
               : FALSE;
}
