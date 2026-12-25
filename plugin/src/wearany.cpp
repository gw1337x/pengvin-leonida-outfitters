// Wardrobe Studio: wear anything with anything. All rights reserved.

#include "wearany.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <iterator>

#include "lo_hook.h"
#include "common.h"
#include "config.h"
#include "perf.h"

namespace wearany {
namespace {
struct Kind { uint32_t group; uint8_t kind; };
constexpr Kind kKinds[] = {
#include <wearkinds.inc>
};
constexpr uint64_t kList = 0x2778000, kCollect = 0x2776D40, kLookPass = 0x2791BB0, kBuildPass = 0x27A7630, kRow = 0x3E49510;
constexpr uint64_t kFromFill = 0x2772820, kFromNative = 0x3EB1DDC;
constexpr uint8_t kListGame[] = {0x41, 0x57, 0x41, 0x56, 0x41, 0x54, 0x56, 0x57, 0x55, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x89, 0xD6, 0xE8},
                  kCollectGame[] = {0x41, 0x57, 0x41, 0x56, 0x41, 0x54, 0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x28, 0x89, 0xCB, 0x89, 0xD7, 0x31},
                  kLookGame[] = {0x55, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57, 0x53, 0xB8, 0x88, 0x60, 0x00, 0x00, 0xE8},
                  kBuildGame[] = {0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57, 0x55, 0x53, 0xB8, 0x48, 0x60, 0x00, 0x00, 0xE8},
                  kRowGame[] = {0x56, 0x0F, 0xB7, 0x05};

struct Row { uint32_t room, count; const uint32_t* list; };
struct Set { uint32_t room, count; uint32_t* slot; };
using ListFn = void (LO_MS_ABI *)(uint32_t, Set*);
using CollectFn = void (LO_MS_ABI *)(uint32_t, uint32_t, Set*);
using PassFn = void (LO_MS_ABI *)(uint64_t);
ListFn g_list = nullptr;
CollectFn g_collect = nullptr;
PassFn g_look = nullptr, g_build = nullptr;
lohook::Hook g_hooks[] = {{"wear anything: the take-off list"}, {"wear anything: a new piece"},
                          {"wear anything: the look pass"}, {"wear anything: the build pass"}};
uint64_t g_base = 0;
std::atomic<bool> g_off{false};
std::atomic<uint32_t> g_heads[16];
thread_local bool t_fill = false, t_on = false;

constexpr bool kListed = kKinds[0].group != 0;  // false: built with the public stub
uint64_t kinds(uint32_t group) {
    uint64_t bits = 0;
    for (auto* k = std::lower_bound(std::begin(kKinds), std::end(kKinds), group, [](const Kind& a, uint32_t g) { return a.group < g; });
         k != std::end(kKinds) && k->group == group; ++k) bits |= uint64_t(1) << k->kind;
    return bits;
}
static_assert([] { for (auto& k : kKinds) if (k.kind > 63) return false; return true; }());

bool put(Set* s, uint32_t v) {
    const uint32_t mask = s->room - 1;
    uint32_t i = v & mask;
    while (s->slot[i] && s->slot[i] != v) i = (i + 1) & mask;
    if (s->slot[i] == v) return true;
    s->slot[i] = v;
    s->count++;
    return true;
}

bool shortList(uint32_t group, Set* set) {
    perf::Scope perfScope(perf::kHookWearAny);
    const uint64_t mine = kinds(group);
    if (!mine) return false;
    const Row* row = reinterpret_cast<const Row* (LO_MS_ABI *)(uint32_t)>(g_base + kRow)(group);
    if (!row || !row->count) return true;
    if (!set->room || (set->room & (set->room - 1)) || set->count + row->count >= set->room / 2) return false;
    for (uint32_t i = 0; i < row->count; ++i) {
        const uint32_t v = row->list[i];
        if (!v) continue;
        const uint64_t theirs = kinds(v);
        if (!theirs || (theirs & mine)) put(set, v);
    }
    return true;
}
void LO_MS_ABI onList(uint32_t group, Set* set) {
    const uint64_t from = reinterpret_cast<uint64_t>(__builtin_return_address(0)) - g_base;
    if (g_off.load(std::memory_order_relaxed) || !(t_on || from == kFromNative) || !shortList(group, set)) g_list(group, set);
}

struct On {
    const bool was = t_on;
    explicit On(bool on) { t_on = on; }
    ~On() { t_on = was; }
};

void LO_MS_ABI onCollect(uint32_t kit, uint32_t style, Set* set) {
    const uint64_t from = reinterpret_cast<uint64_t>(__builtin_return_address(0)) - g_base;
    On on(from == kFromFill && t_fill);
    g_collect(kit, style, set);
}

bool hasLead(uint64_t pieces) {
    LO_TRY {
        const uint32_t n = *reinterpret_cast<const uint32_t*>(pieces);
        if (n > 1024) return false;
        for (uint32_t i = 0; i < n; ++i) {
            const uint64_t entry = *reinterpret_cast<const uint64_t*>(pieces + 8 + uint64_t(i >> 4) * 8) + uint64_t(i & 15) * 8;
            if (*reinterpret_cast<const uint8_t*>(entry) != 4) continue;
            const uint32_t kit = *reinterpret_cast<const uint32_t*>(entry + 4);
            for (const auto& h : g_heads) {
                const uint32_t id = h.load(std::memory_order_relaxed);
                if (!id) break;
                if (id == kit) return true;
            }
        }
    } LO_EXCEPT {} LO_END_TRY;
    return false;
}
bool leadIn(uint64_t pieces) {
    perf::Scope perfScope(perf::kHookWearAny);
    return hasLead(pieces);
}
void LO_MS_ABI onLook(uint64_t look) {
    On on(leadIn(look + 0x2D8));
    g_look(look);
}
void LO_MS_ABI onBuild(uint64_t pieces) {
    On on(leadIn(pieces));
    g_build(pieces);
}
}

void head(uint32_t kit) {
    if (!g_base || !kit) return;
    for (auto& h : g_heads) {
        uint32_t was = h.load(std::memory_order_relaxed);
        if (was == kit) return;
        if (!was && h.compare_exchange_strong(was, kit)) {
            ws::log("wear anything: head %08X known", kit);
            return;
        }
        if (was == kit) return;
    }
}
void fill(bool leadPiece) { t_fill = leadPiece; }

int install(uint64_t base) {
    if (!lohook::isGame(base + kRow, kRowGame, sizeof kRowGame) || !lohook::isGame(base + kList, kListGame, sizeof kListGame) ||
        !lohook::isGame(base + kCollect, kCollectGame, sizeof kCollectGame) || !lohook::isGame(base + kLookPass, kLookGame, sizeof kLookGame) ||
        !lohook::isGame(base + kBuildPass, kBuildGame, sizeof kBuildGame)) return 0;
    g_base = base;
    const char* why = lohook::on(g_hooks[0], base + kList, kListGame, sizeof kListGame, 8, &onList, &g_list);
    if (!why) why = lohook::on(g_hooks[1], base + kCollect, kCollectGame, sizeof kCollectGame, 8, &onCollect, &g_collect);
    if (!why) why = lohook::on(g_hooks[2], base + kLookPass, kLookGame, sizeof kLookGame, 9, &onLook, &g_look);
    if (!why) why = lohook::on(g_hooks[3], base + kBuildPass, kBuildGame, sizeof kBuildGame, 8, &onBuild, &g_build);
    if (!why) return 4;
    g_off = true;
    for (auto& h : g_hooks) lohook::remove(h);
    g_base = 0;
    return 0;
}

void tick() {
    static bool tried = false;
    if (tried || !getGameBase()) return;
    tried = true;
    if (!cfg::wearAnything) return;
    const char* why = getGameVersion() != ws::kGameBuild ? "not game build 1.0.2.1" : !cfg::noFiller ? "it needs no_filler = 1" : !kListed ? "this build does not have the list of kinds" : nullptr;
    if (!why && !install(reinterpret_cast<uint64_t>(getGameBase()))) why = "the game's code is not as expected";
    ws::log("wear anything: clothes of different kinds stay on together (wear_anything = 1): %s%s", why ? "NOT on: " : "on", why ? why : "");
}

void onUnload(bool processExit) {
    if (processExit || !g_base) return;
    g_off = true;
    for (auto& h : g_hooks) lohook::remove(h);
}
}
