// Wardrobe Studio: keeps the answer a game script is waiting for while a step of ours runs. All rights reserved.
#pragma once
#include <windows.h>

#include <cstdint>
#include <cstring>

namespace keptanswer {
struct Call { const uint64_t* args; uint64_t* ret; int32_t argc, retc; };
struct Kept { uint64_t* at = nullptr; int32_t n = 0; uint64_t v[4] = {}; };
inline bool keep(const void* call, Kept* k) {
    volatile bool ok = false;
    LO_TRY {
        const auto* c = static_cast<const Call*>(call);
        if (c && c->retc >= 0 && c->retc <= 4 && (!c->retc || c->ret)) {
            for (int32_t i = 0; i < c->retc; ++i) k->v[i] = c->ret[i];
            k->at = c->ret;
            k->n = c->retc;
            ok = true;
        }
    } LO_EXCEPT {
        ok = false;
    } LO_END_TRY;
    return ok;
}
inline bool giveBack(const Kept& k) {
    volatile bool changed = false;
    LO_TRY {
        for (int32_t i = 0; i < k.n; ++i) {
            changed |= k.at[i] != k.v[i];
            k.at[i] = k.v[i];
        }
    } LO_EXCEPT {
        changed = false;
    } LO_END_TRY;
    return changed;
}
}
