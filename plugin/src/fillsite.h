#pragma once
// Where and how nofill.cpp stands in the title's look fill (0x2772770 + 0x40 = 0x27727B0).
// Keeps the first 16 bytes of 0x2772770 untouched for VISE / Kerosene prologue checks.
// On Linux/PengVIn: uses mmap + PengVIn ABI 1.6 chained detour with exact 6-byte prologue
// (`mov eax, [rbp+0x98]`), invoking our `LO_MS_ABI` `Flags` callback with Win64 register ABI.
#include <windows.h>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <sys/mman.h>

namespace fillsite {
constexpr uint64_t kFill = 0x2772770, kSite = kFill + 0x40;

// Exact 6-byte instruction boundary: `mov eax, [rbp+0x98]`
constexpr uint8_t kSitePrologue[6] = {0x8B, 0x85, 0x98, 0x00, 0x00, 0x00};

using Flags = uint32_t (LO_MS_ABI *)(uint64_t ped, const void* item, uint32_t flags, uint64_t from);

struct Stub {
    uint8_t* code = nullptr;
    uintptr_t* onward = nullptr;
    volatile LONG64* flags = nullptr;
    uint8_t* same = nullptr;
};

inline bool build(Stub& s, Flags f) {
    void* raw = mmap(nullptr, 0x2000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (raw == MAP_FAILED) return false;
    auto* page = static_cast<uint8_t*>(raw);
    uint8_t *data = page + 0x1000, *p = page;
    auto put = [&](std::initializer_list<uint8_t> b) { for (uint8_t x : b) *p++ = x; };
    auto rel = [&](const uint8_t* to) { const int32_t v = int32_t(to - (p + 4)); memcpy(p, &v, 4); p += 4; };
    // Preserve volatile registers used by the title around kSite, call Win64 `f(rsi, r8, [rbp+0x98], [rbp+0x68])`,
    // write returned eax back into [rbp+0x98], restore registers, and jump to PengVIn's detour trampoline.
    // Note: also preserve rax, r10, r11, and align rsp to 16 bytes before `call`.
    put({0x50, 0x51, 0x52, 0x41, 0x50, 0x41, 0x51, 0x41, 0x52, 0x41, 0x53});  // 11 pushes (88B; if rsp%16==0 -> 8)
    put({0x48, 0x83, 0xEC, 0x28});                                          // sub rsp, 0x28 (32B shadow + 8B align)
    put({0x48, 0x89, 0xF1});                                                // mov rcx, rsi  (ped)
    put({0x4C, 0x89, 0xC2});                                                // mov rdx, r8   (item)
    put({0x44, 0x8B, 0x85, 0x98, 0x00, 0x00, 0x00});                        // mov r8d, [rbp+0x98] (flags)
    put({0x4C, 0x8B, 0x4D, 0x68});                                          // mov r9, [rbp+0x68]  (caller)
    put({0xFF, 0x15}); rel(data);                                           // call [rip+data]
    put({0x89, 0x85, 0x98, 0x00, 0x00, 0x00});                              // mov [rbp+0x98], eax
    put({0x48, 0x83, 0xC4, 0x28});                                          // add rsp, 0x28
    put({0x41, 0x5B, 0x41, 0x5A, 0x41, 0x59, 0x41, 0x58, 0x5A, 0x59, 0x58});
    put({0xFF, 0x25}); rel(data + 8);                                       // jmp [rip+data+8] (orig trampoline)
    s.same = p;
    put({0x44, 0x89, 0xC0, 0xC3});                                          // mov eax, r8d; ret (passthrough)
    memcpy(data, &f, 8);
    if (mprotect(page, 0x1000, PROT_READ | PROT_EXEC) != 0) {
        munmap(page, 0x2000);
        return false;
    }
    s.code = page;
    s.flags = reinterpret_cast<volatile LONG64*>(data);
    s.onward = reinterpret_cast<uintptr_t*>(data + 8);
    return true;
}
inline void letGo(const Stub& s) { if (s.flags) InterlockedExchange64(s.flags, reinterpret_cast<LONG64>(s.same)); }
}
