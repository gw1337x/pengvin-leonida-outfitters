#pragma once
// Thin C++ wrapper over PengVIn ABI v1.6 chained detours and staged patches (replaces MinHook + overhook.h).

#include <cstddef>
#include <cstdint>

extern "C" {
uint64_t lo_detour_install(
    uint64_t target,
    const uint8_t *expected,
    size_t expected_len,
    const void *detour,
    uintptr_t *out_original,
    uint32_t *out_status);
void lo_detour_remove(uint64_t handle);
bool lo_detour_set_enabled(uint64_t handle, bool enabled);
bool lo_stage_patch(
    uint64_t addr,
    const uint8_t *expected,
    size_t expected_len,
    const uint8_t *new_bytes,
    size_t new_len);
}

inline const char *lo_hook_status_str(uint32_t st) {
    switch (st) {
        case 0: return "OK";
        case 1: return "HOOK_INVALID";
        case 2: return "HOOK_BYTES_DIFFER";
        case 3: return "HOOK_UNSUPPORTED";
        case 4: return "HOOK_NO_MEMORY";
        case 5: return "HOOK_BUSY";
        case 6: return "HOOK_TAKEN";
        case 7: return "HOOK_NOT_FOUND";
        default: return "HOOK_UNKNOWN";
    }
}
