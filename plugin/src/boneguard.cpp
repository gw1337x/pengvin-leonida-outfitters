// Wardrobe Studio: "has this bone?" for an object without a skeleton. All rights reserved.

#include "boneguard.h"

#include <atomic>
#include <cstring>
#include <windows.h>
#include "lo_hook.h"
#include "ui.h"

namespace boneguard {
namespace {
constexpr uint64_t kCheck = 0x4F9F6D0;
constexpr uint32_t kImageSize = 0x0B06D000u;
constexpr uint8_t kStart[] = {0x48, 0x83, 0xEC, 0x28, 0x4C, 0x8D, 0x44, 0x24, 0x24, 0xE8};
constexpr size_t kWhole = 9;
using Check = bool (LO_MS_ABI *)(void* skeleton, uint32_t bone);
Check g_game = nullptr;
lohook::Hook g_hook{"bone guard"};
std::atomic<long long> g_saved{0};
bool LO_MS_ABI answer(void* skeleton, uint32_t bone) {
    if (skeleton) return perf::game(perf::kHookBone, g_game, skeleton, bone);
    g_saved.fetch_add(1, std::memory_order_relaxed);
    return false;
}
}

long long saved() { return g_saved.load(); }

bool put(uint8_t* check) {
    const char* why = lohook::on(g_hook, reinterpret_cast<uint64_t>(check), kStart, sizeof kStart, kWhole, &answer, &g_game);
    ws::log("bone guard: %s%s", why ? "NOT on: " : "on: objects without a skeleton no longer crash the game", why ? why : "");
    return !why;
}

bool on() {
    static int state = -1;
    if (state >= 0) return state == 1;
    const auto base = reinterpret_cast<uint8_t*>(getGameBase());
    if (!base) return false;
    const auto nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(base + reinterpret_cast<IMAGE_DOS_HEADER*>(base)->e_lfanew);
    state = getGameVersion() == ws::kGameBuild && nt->OptionalHeader.SizeOfImage == kImageSize && put(base + kCheck);
    return state == 1;
}
void onUnload(bool processExit) {
    if (!processExit) lohook::remove(g_hook);
}
}
