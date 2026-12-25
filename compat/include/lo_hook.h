#pragma once
// One link in PengVIn's detour chain for a title function. Stands in for upstream's MinHook + overhook.h pair:
// the host stacks several mods on one function itself, so there is no "covered by another mod" case here.

#include <cstring>

#include "lo_detour.h"
#include "windows.h"

namespace lohook {
struct Hook {
    const char *name;
    uint64_t handle = 0;
    bool enabled = false;
};

// True when the title's own code at `target` (whatever is hooked over it now) starts with `game`.
inline bool isGame(uint64_t target, const uint8_t *game, size_t n) {
    uint8_t own[32] = {};
    return n <= sizeof own && lo_original_bytes(target, own, n) && memcmp(own, game, n) == 0;
}

// Installs or switches on. `whole` is how many of the `n` bytes end on an instruction boundary (the host
// refuses a cut instruction). Null when it is on, else why not.
template <class Fn>
inline const char *on(Hook &h, uint64_t target, const uint8_t *game, size_t n, size_t whole, Fn detour, Fn *onward) {
    if (h.handle) {
        if (!h.enabled) h.enabled = lo_detour_set_enabled(h.handle, true);
        return h.enabled ? nullptr : "it could not be switched on again";
    }
    if (whole > n || !isGame(target, game, n)) return "its code is not as expected";
    static_assert(sizeof(Fn) == sizeof(uintptr_t));
    uint32_t st = 0;
    h.handle = lo_detour_install(target, game, whole, reinterpret_cast<const void *>(detour),
                                 reinterpret_cast<uintptr_t *>(onward), &st);
    h.enabled = h.handle != 0;
    return h.enabled ? nullptr : lo_hook_status_str(st);
}

inline bool off(Hook &h) {
    if (!h.enabled) return true;
    if (!lo_detour_set_enabled(h.handle, false)) return false;
    h.enabled = false;
    return true;
}

inline void remove(Hook &h) {
    if (h.handle) lo_detour_remove(h.handle);
    h.handle = 0;
    h.enabled = false;
}
}  // namespace lohook
