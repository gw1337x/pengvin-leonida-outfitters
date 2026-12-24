// Wardrobe Studio: executable jump stub within unsigned 32-bit RVA above the title image. All rights reserved.
// Uses an immutable 12-byte RX thunk jumping through an atomic target pointer so re-aiming on
// unload requires zero mprotect / W+X transitions.
#pragma once
#include <windows.h>

#include <atomic>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <sys/mman.h>
#include <vector>

namespace nearpage {
constexpr uint64_t kStep = 0x10000;
constexpr uint64_t kReach = 0x100000000ull;

struct Slot {
    uint64_t entry = 0;
    std::atomic<void*> target{nullptr};
};

inline std::mutex& slotLock() {
    static std::mutex m;
    return m;
}
inline std::vector<Slot*>& slots() {
    static std::vector<Slot*> v;
    return v;
}

inline uint64_t make(uint64_t base, uint64_t imageSize, void* to) {
    auto* slot = new Slot{};
    slot->target.store(to, std::memory_order_release);
    const uint64_t targetAddr = reinterpret_cast<uint64_t>(&slot->target);
    // movabs rax, &slot->target ; jmp qword ptr [rax]
    uint8_t code[12] = {0x48, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0x20};
    memcpy(code + 2, &targetAddr, 8);

    uint64_t entry = 0;
    // Fast path: PengVIn's own near-stub allocator (accept only if above `base` within u32 RVA).
    const uint64_t hostStub = lo_alloc_near_stub(code, sizeof code);
    if (hostStub > base && hostStub - base <= 0xFFFFFFFFull) {
        entry = hostStub;
    }

    // Fallback: walk PengVIn's memory regions across the full unsigned 32-bit RVA window (bounded).
    if (!entry) {
        uint64_t at = (base + imageSize + kStep - 1) & ~(kStep - 1);
        const uint64_t end = base + kReach - kStep;
        int regionSteps = 0, mapTries = 0;
        while (at < end && regionSteps++ < 512 && mapTries < 32) {
            MEMORY_BASIC_INFORMATION m{};
            if (!VirtualQuery(reinterpret_cast<const void*>(at), &m, sizeof m) || !m.RegionSize) break;
            const uint64_t over = reinterpret_cast<uint64_t>(m.BaseAddress) + m.RegionSize;
            if (m.State == MEM_FREE && at + kStep <= over) {
                ++mapTries;
                void* p = mmap(reinterpret_cast<void*>(at), 0x1000, PROT_READ | PROT_WRITE,
                               MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
                if (p != MAP_FAILED) {
                    memcpy(p, code, sizeof code);
                    if (mprotect(p, 0x1000, PROT_READ | PROT_EXEC) == 0) {
                        entry = reinterpret_cast<uint64_t>(p);
                        break;
                    }
                    munmap(p, 0x1000);
                    break;
                }
                at += kStep;
            } else {
                const uint64_t next = (over + kStep - 1) & ~(kStep - 1);
                if (next <= at) break;
                at = next;
            }
        }
    }

    if (!entry) {
        delete slot;
        return 0;
    }
    slot->entry = entry;
    {
        std::lock_guard<std::mutex> lock(slotLock());
        slots().push_back(slot);
    }
    return entry;
}

inline bool aim(uint64_t entry, void* to) {
    if (!entry) return false;
    std::lock_guard<std::mutex> lock(slotLock());
    for (Slot* s : slots()) {
        if (s->entry == entry) {
            s->target.store(to, std::memory_order_release);
            return true;
        }
    }
    return false;
}
}
