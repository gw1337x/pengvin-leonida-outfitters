// Wardrobe Studio: single-instance guard (in-process on PengVIn). All rights reserved.
#pragma once
#include <windows.h>
#include <atomic>

namespace instance {
inline std::atomic<bool> g_running{false};

inline bool running() { return g_running.load(std::memory_order_acquire); }
inline bool claim() {
    bool expected = false;
    return g_running.compare_exchange_strong(expected, true, std::memory_order_acq_rel);
}
inline void release() { g_running.store(false, std::memory_order_release); }
}
