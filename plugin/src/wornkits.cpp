// Wardrobe Studio: the clothing page hands worn pieces on in the wear style that was chosen for them. All rights reserved.

#include "wornkits.h"

#include <atomic>
#include <cstring>

#include "lo_hook.h"

#include "clotheswheel.h"
#include "nativeshop.h"
#include "scriptcode.h"
#include "takeoff.h"

namespace wornkits {
namespace {
constexpr uint64_t kNative = 0x3E85540;
constexpr uint8_t kNativeGame[] = {0x56, 0x57, 0x48, 0x83, 0xEC, 0x38, 0x83, 0x79, 0x10, 0x00};
constexpr uint32_t kCalls[] = {0x5E381D, 0x5E4B3B};
constexpr uint32_t kFilter = 0x7E47FE;
constexpr uint32_t kUndies = 0x768BC00A, kPants = 0x1D4C528A, kShorts = 0x917311A8;
constexpr int kMost = 512;
struct Kit { uint32_t kit, style, category, flags; };
constexpr size_t kWhole = 10;
using NativeFn = void (LO_MS_ABI *)(void*);
NativeFn g_game = nullptr;
lohook::Hook g_hook{"worn pieces for the page"};
std::atomic<bool> g_off{false};
std::atomic<WheelAnswer> g_wheel{nullptr};
std::atomic<int> g_changed{0};
std::atomic<uint32_t> g_last[3]{};

std::atomic<uint32_t> g_under{0};

uint32_t callOf(uint64_t thread) {
    const uint64_t frame = thread ? *reinterpret_cast<const uint64_t*>(thread + 0x48) : 0;
    if (frame < 0x10000) return 0;
    const uint64_t at = *reinterpret_cast<const uint64_t*>(frame), program = *reinterpret_cast<const uint64_t*>(frame + 8);
    if (program < 0x10000 || *reinterpret_cast<const uint32_t*>(program + 0x10) != scriptcode::kShared) return 0;
    const uint64_t code = *reinterpret_cast<const uint64_t*>(program + 0xE8);
    for (const uint32_t c : kCalls) if (at == code + c) return c;
    return at == code + kFilter ? kFilter : 0;
}
void chosen(const Ped& ped, uint64_t array) {
    if (!array) return;
    const uint32_t n = *reinterpret_cast<const uint32_t*>(array + 8);
    if (n > uint32_t(kMost) || *reinterpret_cast<const uint32_t*>(array + 0x10) != sizeof(Kit)) return;
    auto* k = reinterpret_cast<Kit*>(array + 0x28);
    for (uint32_t i = 0; i < n; ++i) {
        const uint32_t style = takeoff::wornStyle(ped, k[i].kit);
        if (!style || style == k[i].style) continue;
        g_last[0] = k[i].kit, g_last[1] = k[i].style, g_last[2] = style;
        k[i].style = style;
        ++g_changed;
    }
}
void withoutUnderwear(uint64_t array) {
    if (!array) return;
    const uint32_t n = *reinterpret_cast<const uint32_t*>(array + 8);
    if (n > uint32_t(kMost) || *reinterpret_cast<const uint32_t*>(array + 0x10) != sizeof(Kit)) return;
    auto* k = reinterpret_cast<Kit*>(array + 0x28);
    bool over = false;
    for (uint32_t i = 0; i < n; ++i) over |= k[i].category == kPants || k[i].category == kShorts;
    if (!over) return;
    for (uint32_t i = 0; i < n; ++i)
        if (k[i].category == kUndies && k[i].kit) g_under = k[i].kit, k[i].kit = 0;
}
void LO_MS_ABI onNative(void* call) {
    Ped ped{};
    volatile bool ours = false, filter = false;
    WheelAnswer volatile wheel = nullptr;
    LO_TRY {
        if (!g_off.load(std::memory_order_relaxed)) {
            const uint64_t thread = nativeshop::scriptThread();
            const uint32_t at = callOf(thread);
            filter = at == kFilter && nativeshop::styleChosen();
            ours = at && at != kFilter;
            if (const WheelAnswer to = g_wheel.load(std::memory_order_acquire); to && !ours && clotheswheel::standsAt(thread, clotheswheel::kAsks)) wheel = to;
            if (ours || wheel) memcpy(&ped, static_cast<uint64_t**>(call)[0], sizeof ped);
        }
    } LO_EXCEPT { ours = false; filter = false; wheel = nullptr; } LO_END_TRY;
    perf::game(perf::kHookWornPieces, g_game, call);
    if (const WheelAnswer w = wheel) {
        LO_TRY { w(ped, static_cast<uint64_t**>(call)[1][0]); } LO_EXCEPT {} LO_END_TRY;
        return;
    }
    if (filter) {
        LO_TRY { withoutUnderwear(static_cast<uint64_t**>(call)[1][0]); } LO_EXCEPT {} LO_END_TRY;
        return;
    }
    if (!ours) return;
    LO_TRY { chosen(ped, static_cast<uint64_t**>(call)[1][0]); } LO_EXCEPT {} LO_END_TRY;
}

void hook() {
    const uint64_t base = reinterpret_cast<uint64_t>(getGameBase());
    const char* why = lohook::on(g_hook, base + kNative, kNativeGame, sizeof kNativeGame, kWhole, &onNative, &g_game);
    ws::log("worn pieces for the page: the chosen wear style is handed on: %s%s", why ? "NOT on: " : "on", why ? why : "");
}
}

void tick() {
    static bool tried = false;
    if (!tried) {
        if (!getGameBase()) return;
        tried = true;
        if (getGameVersion() == ws::kGameBuild) hook();
        return;
    }
    static uint32_t underTold = 0;
    if (const uint32_t u = g_under.load(); u != underTold) underTold = u, ws::log("wear style: underwear %08X under the trousers no longer holds a style back", u);
    static int told = 0;
    const int n = g_changed.load();
    if (n == told) return;
    if (told < 40) ws::log("worn pieces for the page: %d handed on in the chosen style, last %08X: %08X, not %08X", n - told, g_last[0].load(), g_last[2].load(), g_last[1].load());
    told = n;
}

void onWheel(WheelAnswer to) { g_wheel.store(to, std::memory_order_release); }
bool on() { return g_hook.enabled; }

void onUnload(bool processExit) {
    if (processExit) return;
    g_off = true;
    lohook::remove(g_hook);
}
}
