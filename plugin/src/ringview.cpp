// Wardrobe Studio: a ring worn on the left hand is shown by the left-hand camera. All rights reserved.

#include "ringview.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <iterator>

#include "common.h"
#include "config.h"
#include "nearpage.h"
#include "scriptcode.h"

namespace ringview {
namespace {
constexpr uint32_t kImageSize = 0x0B06D000u;
constexpr uint32_t kItemInfo = 0x03E8CF10u, kGap = 0x03E8CF0Au;  // six unused bytes before the function
constexpr uint32_t kRings = 0x1385E609u, kRingsLeft = 0xAB3A2BBDu;
constexpr uint32_t kLeft[] = {
#include "ringhand.inc"
};
constexpr bool sorted() {
    for (size_t i = 1; i < std::size(kLeft); i++) if (kLeft[i - 1] >= kLeft[i]) return false;
    return true;
}
static_assert(std::size(kLeft) == 137 && sorted());

scriptcode::Patch g_call{0x058160, 4, {0xD5, 0x3F, 0x2F, 0x99}};
static_assert(scriptcode::operand(0x10, 0) == 0xD5 && scriptcode::operand(0xCF, 1) == 0x3F && scriptcode::operand(0xE8, 2) == 0x2F &&
              scriptcode::operand(0x03, 3) == 0x99);

using Native = void (LO_MS_ABI *)(void*);
Native g_game = nullptr;
// Never freed: the stub in the title reads its target until the process ends.
nearpage::Entry& g_entry = *new nearpage::Entry;
uint8_t g_ours[4] = {};
bool g_off = false;
const char* g_why = "the way to it was not written into the title";
int g_told = 0;
std::atomic<int> g_inside{0};
std::atomic<uint32_t> g_shown{0};

void LO_MS_ABI onInfo(void* call) {
    g_inside++;
    volatile uint32_t item = 0;
    uint8_t* volatile info = nullptr;
    LO_TRY {
        const auto* const* c = static_cast<const uint64_t* const*>(call);
        if (static_cast<const int32_t*>(call)[4] == 3) item = uint32_t(c[0][0]), info = reinterpret_cast<uint8_t*>(c[0][1]);
    } LO_EXCEPT { info = nullptr; } LO_END_TRY;
    g_game(call);
    if (info && std::binary_search(std::begin(kLeft), std::end(kLeft), item)) {
        LO_TRY {
            if (static_cast<uint64_t**>(call)[1][0] & 0xFF) {
                uint32_t cls;
                memcpy(&cls, info + 4, 4);
                if (cls == kRings) {
                    memcpy(info + 4, &kRingsLeft, 4);
                    g_shown.store(item, std::memory_order_relaxed);
                }
            }
        } LO_EXCEPT {} LO_END_TRY;
    }
    g_inside--;
}

bool ready() {
    static bool known = false;
    if (g_off || known) return known;
    if (!g_entry.stands()) {
        g_off = true;
        ws::log("ring camera: NOT on: %s", g_why);
        return false;
    }
    const uint32_t handler = uint32_t(g_entry.at - reinterpret_cast<uint64_t>(getGameBase()));
    for (int i = 0; i < 4; i++) g_ours[i] = scriptcode::operand(uint8_t(handler >> (8 * i)), i);
    return known = true;
}
}

void early() {
    const uint64_t base = reinterpret_cast<uint64_t>(getGameBase());
    if (!base) return;
    const auto nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(base + reinterpret_cast<IMAGE_DOS_HEADER*>(base)->e_lfanew);
    if (getGameVersion() != ws::kGameBuild || nt->OptionalHeader.SizeOfImage != kImageSize) {
        g_why = "not game build 1.0.2.1";
        return;
    }
    g_game = reinterpret_cast<Native>(base + kItemInfo);
    if (!nearpage::make(g_entry, base + kGap, reinterpret_cast<void*>(&onInfo))) g_why = "no way to it from the title's code";
}

void tick() {
    if (!cfg::ringCamera) return;
    static uint64_t next = 0;
    static uint32_t told = 0;
    if (const uint32_t item = g_shown.load(std::memory_order_relaxed); item != told) {
        if (!told) ws::log("ring camera: %08X is shown on the left hand", item);
        else ws::detail("ring camera: %08X is shown on the left hand", item);
        told = item;
    }
    if (ws::now() < next || !ready()) return;
    const uint64_t program = scriptcode::shared();
    if (!program) {
        static const uint64_t since = ws::now();
        if (!g_told && ws::now() - since > 15000) {
            ws::log("ring camera: NOT on yet, the wardrobe script is not found");
            g_told = 3;
        }
        return;
    }
    next = ws::now() + 1000;
    if (g_call.on && !scriptcode::isGame(program, g_call)) {
        scriptcode::Patch ours = g_call;
        memcpy(ours.game, g_call.ours, sizeof ours.game);
        if (!scriptcode::isGame(program, ours) && g_told != 2) {
            g_told = 2;
            ws::log("ring camera: another mod has changed the same place since: left alone");
        }
        return;
    }
    const bool ok = scriptcode::put(program, g_call, g_ours);
    if (g_told != (ok ? 1 : 2)) {
        if (ok) ws::log("ring camera: on, %d rings on the left hand", int(std::size(kLeft)));
        else ws::log("ring camera: NOT on, the script is not as expected");
    }
    g_told = ok ? 1 : 2;
}

void onUnload(bool processExit) {
    if (processExit || !g_entry.at) return;
    if (g_call.on) ws::log("ring camera: unload: the game's call %s", scriptcode::restoreOurs(scriptcode::shared(), g_call) ? "put back" : "NOT put back");
    g_entry.aim(reinterpret_cast<void*>(g_game));
    Sleep(5);
    for (int i = 0; i < 200 && g_inside.load(); i++) Sleep(1);
}
}
