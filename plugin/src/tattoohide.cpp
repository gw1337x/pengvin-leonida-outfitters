// Wardrobe Studio: worn tattoos that the tile in focus will replace are hidden on the page's body. All rights reserved.
#include "tattoohide.h"

#include <algorithm>
#include <cstring>
#include <map>
#include <mutex>
#include <set>
#include <vector>

#include "lo_detour.h"
#include "config.h"
#include "tattooreplace.h"

namespace tattoohide {
namespace {
constexpr uint32_t kCopy = 0x3EB83C0, kKinds = 0x3EB1D10, kTakeOut = 0x3E99F20  , kSetOf = 0x1143140  ;
constexpr uint8_t kCopyGame[] = {0x56, 0x57, 0x48, 0x83, 0xEC, 0x38, 0x89, 0xD6, 0x66, 0x83, 0xFE, 0xFF}, kKindsGame[] = {0x55, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x28},
                  kTakeOutGame[] = {0x89, 0xC8, 0x66, 0x83, 0xF8, 0xFF, 0x74, 0x0D, 0x85, 0xD2, 0x74, 0x09}, kSetOfGame[] = {0x56, 0x57, 0x48, 0x83, 0xEC, 0x28, 0x48, 0x8D, 0x3D};
constexpr uint8_t kCopyPrologue[6] = {0x56, 0x57, 0x48, 0x83, 0xEC, 0x38};
constexpr uint8_t kKindsPrologue[9] = {0x55, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54};
constexpr uint64_t kWearing = 0xB9548C32BD16DC09ull  ;
constexpr uint64_t kTogether = 100  , kSettled = 1200  ;
constexpr uint32_t kMostKits = 512;

using Copy = uint64_t (LO_MS_ABI *)(const void*, uint32_t);
using Kinds = uint64_t (LO_MS_ABI *)(uint64_t, void*, void*);
uintptr_t g_copyOrig = 0;
uintptr_t g_kindsOrig = 0;
uint64_t g_copyHandle = 0;
uint64_t g_kindsHandle = 0;

struct Tile { std::vector<uint32_t> hidden; size_t worn = 0; bool built = false, had = false, told = false; };
std::mutex g_lock;
bool g_on = false;
struct { DWORD thread = 0; uint32_t set = 0; uint64_t at = 0; std::vector<uint32_t> worn; } g_last;
std::set<uint32_t> g_new;
std::map<uint32_t, std::vector<uint32_t>> g_rows;
std::map<uint32_t, Tile> g_tiles;
bool g_failed = false;
uint32_t g_focus = 0;
uint64_t g_since = 0;

uint64_t at(uint32_t rva) { return reinterpret_cast<uint64_t>(getGameBase()) + rva; }
bool is(uint32_t rva, const uint8_t* bytes, size_t n) {
    uint8_t buf[32] = {};
    if (n <= sizeof buf && lo_original_bytes(at(rva), buf, n)) {
        return memcmp(buf, bytes, n) == 0;
    }
    bool ok = false;
    LO_TRY {
        ok = memcmp(reinterpret_cast<const void*>(at(rva)), bytes, n) == 0;
    } LO_EXCEPT {
        ok = false;
    } LO_END_TRY;
    return ok;
}

int kits(uint32_t set, uint32_t* out) {
    volatile int res = -1;
    LO_TRY {
        const uint64_t o = reinterpret_cast<uint64_t (LO_MS_ABI *)(uint32_t)>(at(kSetOf))(set);
        if (o) {
            const uint32_t n = *reinterpret_cast<const uint32_t*>(o + 4);
            const uint64_t* p = *reinterpret_cast<const uint64_t* const*>(o + 8);
            if (n <= kMostKits && (!n || p)) {
                for (uint32_t i = 0; i < n; ++i) out[i] = uint32_t(p[i]);
                res = int(n);
            }
        }
    } LO_EXCEPT {
        res = -1;
    } LO_END_TRY;
    return res;
}
bool takeOut(uint32_t set, uint32_t kit) {
    bool res = false;
    LO_TRY {
        res = (reinterpret_cast<uint64_t (LO_MS_ABI *)(uint32_t, uint32_t)>(at(kTakeOut))(set, kit) & 0xFF) != 0;
    } LO_EXCEPT {
        res = false;
    } LO_END_TRY;
    return res;
}

void copied(uint32_t set) {
    {
        std::lock_guard<std::mutex> l(g_lock);
        if (!g_on || g_failed) return;
    }
    uint32_t all[kMostKits];
    const int n = kits(set, all);
    std::vector<uint32_t> worn;
    for (int i = 0; i < n; ++i)
        if (tattooreplace::known(all[i])) worn.push_back(all[i]);
    std::lock_guard<std::mutex> l(g_lock);
    g_last.thread = n >= 0 ? GetCurrentThreadId() : 0;
    g_last.set = set;
    g_last.at = ws::now();
    g_last.worn = std::move(worn);
}
void asked(uint32_t kit) {
    uint32_t set = 0;
    std::vector<uint32_t> out;
    {
        std::lock_guard<std::mutex> l(g_lock);
        if (!g_on || g_failed || !g_last.thread || g_last.thread != GetCurrentThreadId()) return;
        g_last.thread = 0;
        if (ws::now() - g_last.at > kTogether || !tattooreplace::known(kit)) return;
        const std::vector<uint32_t>& worn = g_last.worn;
        const bool has = std::find(worn.begin(), worn.end(), kit) != worn.end();
        if (!has) g_new.insert(kit);
        set = g_last.set;
        if (g_new.count(kit))
            for (const uint32_t w : worn) {
                if (w == kit) continue;
                auto r = g_rows.find(w);
                if (r == g_rows.end()) {
                    r = g_rows.emplace(w, tattooreplace::around(w)).first;
                    std::sort(r->second.begin(), r->second.end());
                }
                if (std::binary_search(r->second.begin(), r->second.end(), kit)) out.push_back(w);
            }
        Tile& t = g_tiles[kit];
        if (t.hidden != out || t.had != (has && !g_new.count(kit))) t.told = false;
        t.hidden = out;
        t.worn = worn.size();
        t.built = true;
        t.had = has && !g_new.count(kit);
    }
    for (const uint32_t w : out)
        if (!takeOut(set, w)) return stop("a worn one could not be taken out of the look");
}

uint64_t LO_MS_ABI onCopy(const void* ped, uint32_t set) {
    {
        std::lock_guard<std::mutex> l(g_lock);
        g_last.thread = 0;
    }
    const uintptr_t orig = __atomic_load_n(&g_copyOrig, __ATOMIC_ACQUIRE);
    const uint64_t r = orig ? reinterpret_cast<Copy>(orig)(ped, set) : 0;
    if (r & 0xFF) copied(set);
    return r;
}
uint64_t LO_MS_ABI onKinds(uint64_t kit, void* category, void* list) {
    asked(uint32_t(kit));
    const uintptr_t orig = __atomic_load_n(&g_kindsOrig, __ATOMIC_ACQUIRE);
    return orig ? reinterpret_cast<Kinds>(orig)(kit, category, list) : 0;
}

bool hook(bool on) {
    bool ok = true;
    if (g_copyHandle) ok = lo_detour_set_enabled(g_copyHandle, on) && ok;
    if (g_kindsHandle) ok = lo_detour_set_enabled(g_kindsHandle, on) && ok;
    return !on || (ok && g_copyHandle && g_kindsHandle);
}
const char* prepare() {
    if (!getGameBase()) return "no game";
    const bool known = is(kCopy, kCopyGame, sizeof kCopyGame) && is(kKinds, kKindsGame, sizeof kKindsGame)
                       && is(kTakeOut, kTakeOutGame, sizeof kTakeOutGame) && is(kSetOf, kSetOfGame, sizeof kSetOfGame);
    if (!known) return "the game's code is not as expected";
    if (!g_copyHandle) {
        uint32_t st = 0;
        g_copyHandle = lo_detour_install(at(kCopy), kCopyPrologue, sizeof kCopyPrologue, reinterpret_cast<const void*>(&onCopy), &g_copyOrig, &st);
        if (!g_copyHandle) return "a function could not be hooked";
    }
    if (!g_kindsHandle) {
        uint32_t st = 0;
        g_kindsHandle = lo_detour_install(at(kKinds), kKindsPrologue, sizeof kKindsPrologue, reinterpret_cast<const void*>(&onKinds), &g_kindsOrig, &st);
        if (!g_kindsHandle) return "a function could not be hooked";
    }
    return hook(true) ? nullptr : "the hooks did not go on";
}
void clear() {
    g_on = g_failed = false;
    g_last.thread = 0;
    g_new.clear();
    g_rows.clear();
    g_tiles.clear();
    g_focus = 0;
}
}

void on() {
    if (!cfg::tattooReplace) return;
    off();
    if (const char* why = prepare()) {
        hook(false);
        return ws::log("tattoo preview: off, %s: the page shows what the game shows", why);
    }
    std::lock_guard<std::mutex> l(g_lock);
    g_on = true;
    ws::detail("tattoo preview: on, worn ones that a tile replaces are hidden while it is in focus");
}
void stop(const char* why) {
    std::lock_guard<std::mutex> l(g_lock);
    if (g_on && !g_failed) ws::log("tattoo preview: %s: nothing more is hidden in this visit", why);
    g_failed = true;
}
void off() {
    {
        std::lock_guard<std::mutex> l(g_lock);
        clear();
    }
    if (!hook(false)) ws::log("tattoo preview: the hooks did not come off, they only pass calls on");
}
void unload() {
    off();
    if (g_copyHandle) {
        lo_detour_remove(g_copyHandle);
        g_copyHandle = 0;
    }
    if (g_kindsHandle) {
        lo_detour_remove(g_kindsHandle);
        g_kindsHandle = 0;
    }
}
void tick(uint32_t focus, bool stands, const Ped& body) {
    Tile t;
    {
        std::lock_guard<std::mutex> l(g_lock);
        if (!g_on || g_failed) return;
        if (!stands) focus = 0;
        if (focus != g_focus) g_focus = focus, g_since = ws::now();
        if (!focus || ws::now() - g_since < kSettled || !tattooreplace::known(focus)) return;
        Tile& x = g_tiles[focus];
        if (x.told) return;
        x.told = true;
        t = x;
    }
    if (!t.built) return ws::log("tattoo preview: %08X: its look was not seen being made, nothing hidden", focus);
    if (t.had) return ws::detail("tattoo preview: %08X is worn already, nothing hidden", focus);
    if (t.hidden.empty()) return ws::detail("tattoo preview: %08X covers none of the %zu worn", focus, t.worn);
    std::string s, still;
    const bool there = ws::exists(body);
    for (const uint32_t w : t.hidden) {
        s += ws::fmt(" %08X", w);
        if (there && vh::invoke<bool>(kWearing, body, w)) still += ws::fmt(" %08X", w);
    }
    (there && still.empty() ? ws::detail : ws::log)("tattoo preview: %08X hides %zu of %zu worn:%s; on the page's body: %s", focus, t.hidden.size(), t.worn, s.c_str(), !there ? "no body found" : still.empty() ? "all gone" : ("STILL" + still).c_str());
}
}
