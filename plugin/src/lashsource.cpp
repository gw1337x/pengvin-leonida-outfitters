// Wardrobe Studio: a full face make-up does not bring Lucia's own brows and lashes onto Jason. All rights reserved.

#include "lashsource.h"

#include <atomic>
#include <cstring>

#include "config.h"
#include "facekeep.h"
#include "lo_hook.h"

namespace lashsource {
namespace {
constexpr uint32_t kImageSize = 0x0B06D000u;
constexpr uint64_t kStrip = 0x5B76850;
constexpr uint64_t kAsked = 0x3E8F25F;
constexpr uint64_t kListOf = 0x1143140;
constexpr uint64_t kSetOf = 0x1143180;
constexpr uint64_t kKit = 0x65FB0;
constexpr uint64_t kOutfit = 0x3E479A0;
constexpr uint8_t kStripGame[] = {0x41, 0x57, 0x41, 0x56, 0x41, 0x54, 0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x38};
constexpr size_t kWhole = 6;  // push r15; push r14; push r12
constexpr uint8_t kAskedGame[] = {0xE8, 0xB1, 0xAB, 0x00, 0x00};
constexpr uint8_t kListOfGame[] = {0x56, 0x57, 0x48, 0x83, 0xEC, 0x28, 0x48, 0x8D, 0x3D};
constexpr uint8_t kSetOfGame[] = {0x41, 0x56, 0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x28, 0x48, 0x89, 0xCE, 0x44, 0x89, 0xC1};
constexpr uint8_t kKitGame[] = {0x0F, 0xB6, 0xC1, 0x48, 0x8D, 0x0C, 0x40, 0xC1, 0xE1, 0x04, 0x48, 0x03, 0x0D};
constexpr uint32_t kBaseLook = 0x3DB5F65Au;
constexpr uint32_t kMost = 1024;

struct Item { uint32_t item, style; };
struct List { uint32_t room, count; const Item* item; };
using Strip = void (LO_MS_ABI *)(uint32_t set, bool ownBack, uint64_t ped);
Strip g_game = nullptr;
lohook::Hook g_hook{"Lucia's lashes on Jason"};
uint64_t g_base = 0;
std::atomic<bool> g_jason{false};
enum Answer { kLeft, kHerLook, kNotAll, kHersInIt, kUnread, kAnswers };
constexpr const char* kSays[kAnswers] = {"his own brows and lashes stay on, Lucia's are not added", "as the game does it: this is Lucia's stored look",
    "as the game does it: the look has no brows or no lashes of its own", "as the game does it: the look has Lucia's in it already", "as the game does it: the look cannot be read"};
std::atomic<int> g_count[kAnswers];

struct Seen { bool brows = false, lashes = false, hers = false; };
void note(uint32_t item, Seen& s) {
    const uint64_t kit = reinterpret_cast<uint64_t (LO_MS_ABI *)(uint32_t, uint32_t)>(g_base + kKit)(0, item);
    const uint32_t cat = kit ? *reinterpret_cast<const uint32_t*>(kit + 0x18) : 0;
    s.brows = s.brows || cat == facekeep::kCats[0];
    s.lashes = s.lashes || cat == facekeep::kCats[1];
    for (int i = 0; i < facekeep::kKinds; ++i) s.hers = s.hers || facekeep::hers(true, i, item);
}
Answer look(uint32_t set) {
    volatile int ans = kUnread;
    LO_TRY {
        uint32_t stored = ~0u;
        reinterpret_cast<void (LO_MS_ABI *)(uint32_t*, uint32_t, uint32_t)>(g_base + kSetOf)(&stored, ws::kLucia, kBaseLook);
        if (stored == set) return kHerLook;
        const List* l = reinterpret_cast<const List* (LO_MS_ABI *)(uint32_t)>(g_base + kListOf)(set);
        if (!l || !l->item || l->count > kMost) return kUnread;
        Seen s;
        for (uint32_t i = 0; i < l->count; ++i) {
            const uint32_t item = l->item[i].item;
            note(item, s);
            const uint64_t outfit = reinterpret_cast<uint64_t (LO_MS_ABI *)(uint32_t, uint32_t)>(g_base + kOutfit)(0, item);
            if (!outfit) continue;
            const uint32_t n = *reinterpret_cast<const uint32_t*>(outfit + 0x3C);
            const Item* in = *reinterpret_cast<const Item* const*>(outfit + 0x40);
            for (uint32_t k = 0; in && k < n && k < kMost; ++k) note(in[k].item, s);
        }
        ans = s.hers ? kHersInIt : s.brows && s.lashes ? kLeft : kNotAll;
    } LO_EXCEPT {
        ans = kUnread;
    } LO_END_TRY;
    return static_cast<Answer>(ans);
}

void LO_MS_ABI onStrip(uint32_t set, bool ownBack, uint64_t ped) {
    const uint64_t from = reinterpret_cast<uint64_t>(__builtin_return_address(0));
    perf::Scope perfScope(perf::kHookLashes);
    if (ownBack && !ped && from == g_base + kAsked && g_jason.load(std::memory_order_relaxed)) {
        const Answer a = look(set);
        g_count[a].fetch_add(1, std::memory_order_relaxed);
        if (a == kLeft) ownBack = false;
    }
    perf::game(perf::kHookLashes, g_game, set, ownBack, ped);
}

void hook() {
    g_base = reinterpret_cast<uint64_t>(getGameBase());
    if (getGameVersion() != ws::kGameBuild || lo_title_image_size() < kImageSize) return;
    static constexpr uint8_t kOutfitGame[] = {0x0F, 0xB6, 0xC1, 0x48, 0x8D, 0x0C, 0x40, 0xC1, 0xE1, 0x04, 0x48, 0x03, 0x0D};
    const auto is = [](uint64_t rva, const auto& code) { return lohook::isGame(g_base + rva, code, sizeof code); };
    const char* why = nullptr;
    if (!is(kStrip, kStripGame) || !is(kAsked - sizeof kAskedGame, kAskedGame) || !is(kListOf, kListOfGame) ||
        !is(kSetOf, kSetOfGame) || !is(kKit, kKitGame) || !is(kOutfit, kOutfitGame))
        why = "the game's code is not as expected";
    if (!why) why = lohook::on(g_hook, g_base + kStrip, kStripGame, sizeof kStripGame, kWhole, &onStrip, &g_game);
    ws::log("face: full face make-up on Jason without Lucia's brows and lashes: %s%s",
            why ? "NOT on, they are taken off again afterwards: " : "on", why ? why : "");
}
}

void tick() {
    static bool tried = false;
    if (!tried) {
        if (!getGameBase()) return;
        tried = true;
        if (cfg::ownLashes) hook();
        else ws::log("face: full face make-up on Jason without Lucia's brows and lashes: switched off in WardrobeStudio.ini");
        return;
    }
    if (!g_hook.enabled) return;
    static uint64_t next = 0;
    const uint64_t now = GetTickCount64();
    if (now < next) return;
    next = now + 200;
    g_jason.store(ws::who(ws::me()) == "Jason", std::memory_order_relaxed);
    static int told[kAnswers], lines = 0;
    for (int i = 0; i < kAnswers; ++i) {
        const int n = g_count[i].load(std::memory_order_relaxed);
        if (n == told[i] || lines >= 40) continue;
        ++lines;
        ws::log("face: full face make-up while Jason is played, %d times: %s", n - told[i], kSays[i]);
        told[i] = n;
    }
}

void onUnload(bool processExit) {
    if (processExit) return;
    g_jason = false;
    lohook::remove(g_hook);
}
}
