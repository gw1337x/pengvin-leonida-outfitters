// Wardrobe Studio: a way from a script's native call to our code, at a 32-bit offset above the image's start. All rights reserved.
// PengVIn keeps the memory above the title for itself and places near stubs below it, out of reach of the unsigned
// offset. So the entry is a jump in the unused bytes between two of the title's functions, on to a near stub. The stub
// jumps through an atomic pointer: aiming it elsewhere on unload writes no code.
#pragma once
#include <windows.h>

#include <atomic>
#include <cstdint>
#include <cstring>

#include "lo_detour.h"

namespace nearpage {
constexpr size_t kJump = 5;

struct Entry {
    uint64_t at = 0;
    uint8_t jump[kJump] = {};
    std::atomic<void*> target{nullptr};
    // The jump is staged while mods load and written before the title starts: true once it is there.
    bool stands() const { return at && memcmp(reinterpret_cast<const void*>(at), jump, kJump) == 0; }
    void aim(void* to) { target.store(to, std::memory_order_release); }
};

// Only while mods load. `gap` holds at least kJump bytes of 0xCC. `e` must live as long as the process.
inline bool make(Entry& e, uint64_t gap, void* to) {
    // Looked at first: a near stub can't be given back.
    constexpr uint8_t kUnused[kJump] = {0xCC, 0xCC, 0xCC, 0xCC, 0xCC};
    uint8_t now[kJump] = {};
    if (!lo_original_bytes(gap, now, kJump) || memcmp(now, kUnused, kJump) != 0) return false;
    e.aim(to);
    const uint64_t through = reinterpret_cast<uint64_t>(&e.target);
    uint8_t code[12] = {0x48, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0x20};  // mov rax, &target; jmp [rax]
    memcpy(code + 2, &through, 8);
    const uint64_t stub = lo_alloc_near_stub(code, sizeof code);
    const int64_t far = int64_t(stub - (gap + kJump));
    if (!stub || far != int32_t(far)) return false;
    const int32_t rel = int32_t(far);
    e.jump[0] = 0xE9;
    memcpy(e.jump + 1, &rel, 4);
    if (!lo_stage_patch(gap, kUnused, kJump, e.jump, kJump)) return false;
    e.at = gap;
    return true;
}
}
