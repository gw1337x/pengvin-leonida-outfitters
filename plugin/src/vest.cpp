// Wardrobe Studio: a bulletproof vest stays on. All rights reserved.

#include "vest.h"

#include <atomic>
#include <cstring>
#include <mutex>

#include "lo_detour.h"
#include "lo_hook.h"
#include "pagecall.h"
#include "scriptcode.h"

#include "autoadd.h"
#include "common.h"
#include "config.h"
#include "nativeshop.h"
#include "takeoff.h"
#include "tattoostudio.h"
#include "vestfill.h"
#include "vestpress.h"
#include "wheelbutton.h"
#include "wheelstyle.h"

namespace vest {
namespace {
constexpr uint64_t INV_ID_FROM_PED = 0x5C09919CEC2DCB5Dull;
constexpr uint64_t INV_FIND_GUID_AT_SLOT = 0x1CBF7518D855D957ull;
constexpr uint64_t INV_CHILDREN_IN_SLOT = 0x60C53ABAFCC11B47ull;
constexpr uint64_t ACTIVE_OUTFIT = 0x191BF9A5317725A0ull;
constexpr uint64_t ACTIVATE_CONTEXT = 0xA2BD4F18E965537Bull;
constexpr uint64_t DEACTIVATE_CONTEXT = 0xEB6E2CA502645108ull;
constexpr uint64_t ADD_CHILD_CONTEXT = 0xB08642659114809Dull;
constexpr uint64_t CONTEXT_STATE = 0x5BCEDE49ECAADB25ull;
constexpr uint32_t kHomeArmourRule = 0x39E70AE4u;
constexpr uint32_t kVestCategory = 0xF8BB65BEu;
constexpr uint32_t kSlotArmour = 0x9FD13851u, kPedAppearance = 0x002F77D9u, kVestTag = 0x1868C65Du;
constexpr int kEmptyVestEvent = 0x33B2229E;

constexpr uint32_t kImageSize = 0x0B06D000u;
constexpr uint64_t kKitHasTag = 0x3E47C30;
constexpr uint64_t kResolve = 0x526E340;
constexpr uint64_t kMetaPed = 0xFE83B0;
constexpr uint64_t kSaveBranch = 0x28841E5;
constexpr uint8_t kBranchGame[6] = {0x0F, 0x84, 0x89, 0x00, 0x00, 0x00};

constexpr uint64_t kCopyWorn = 0x3E83710;
constexpr uint8_t kCopyWornGame[6] = {0x56, 0x57, 0x48, 0x83, 0xEC, 0x38};
constexpr uint32_t kGamemodes = 0x17CA1D94u, kTestAt = 0x2A0F85u, kTestBefore = 14;
constexpr uint8_t kAround[25] = {0x35, 0xF9, 0x75, 0x1A, 0x90, 0xB1, 0xB3, 0x85, 0x4B, 0x74, 0xE6, 0xC1, 0x6F,
                                 0xF2, 0x7A, 0x08, 0x4D, 0xD7, 0x25, 0xE3, 0x21, 0xA7, 0x5E, 0xA7, 0xB6};
constexpr uint8_t kTestOff[5] = {0xDD, 0x0B, 0x69, 0x19, 0xE0};

constexpr uint64_t kVestOff = 0x2B84920, kAfterHit = 0x4BBD515, kAfterLook = 0xFE0865;
constexpr uint8_t kVestOffGame[10] = {0xBA, 0xBE, 0x65, 0xBB, 0xF8, 0xE9, 0x96, 0x74, 0x3F, 0x00};
constexpr size_t kVestOffWhole = 5;  // mov edx, 0xF8BB65BE (before tail jmp)

constexpr uint64_t kLookEvery = 100, kSettle = 2000, kFillWindow = 20000, kRelease = 3000, kPageAfter = 5000;

struct alignas(16) Guid { uint64_t a = 0, b = 0; };
struct Seen {
    uint32_t vest = 0;
    int owned = -1;
    int interior = 0;
    uint32_t outfit = 0;
    bool operator==(const Seen&) const = default;
};

uint64_t g_base = 0;
bool g_patched = false;
std::once_flag g_once;
Ped g_ped{};
bool g_wasDead = false, g_havePed = false;
uint64_t g_nextLook = 0, g_fillFrom = 0, g_fillUntil = 0;
Seen g_seen;
float g_armour = 0;
int g_homeId = 0;
bool g_homeRefused = false;
int g_homeTries = 0;
uint64_t g_lastWorn = 0;
vestfill::PutOn g_putOn;
uint64_t g_pageAt = 0;

scriptcode::Patch g_wheel{0x6F30C, 4, {0x4C, 0x0E, 0xA1, 0x51}, {}, false, scriptcode::kGamemodes};
constexpr uint8_t kWheelVests[4] = {0x4C, 0xD1, 0x1C, 0x51};
struct Torso { uint32_t item = 0; bool real = false; };
Torso g_lastTorso[2];
wheelstyle::Kept g_kept[2];
bool g_keptRead = false;
int g_styledTold = 0;
uint32_t g_wheelTold = 0;
bool g_wheelBad = false;

bool kitHasTag(uint32_t item) {
    volatile bool res = false;
    LO_TRY {
        res = reinterpret_cast<bool (LO_MS_ABI *)(uint32_t, uint32_t, uint32_t)>(g_base + kKitHasTag)(item, kPedAppearance, kVestTag);
    } LO_EXCEPT { res = false; } LO_END_TRY;
    return res;
}

uint32_t wornVest(const Ped& p, Torso* torso = nullptr) {
    static_assert(sizeof(Ped) == 16);
    alignas(16) uint64_t handle[2];
    memcpy(handle, &p, sizeof handle);
    volatile uint32_t found = 0;
    LO_TRY {
        const uint64_t ped = reinterpret_cast<uint64_t (LO_MS_ABI *)(const void*)>(g_base + kResolve)(handle);
        if (ped) {
            const uint32_t ecs = *reinterpret_cast<const uint32_t*>(ped + 0x9C);
            const uint64_t meta = ecs ? reinterpret_cast<uint64_t (LO_MS_ABI *)(uint32_t)>(g_base + kMetaPed)(ecs) : 0;
            if (meta) {
                const uint32_t count = *reinterpret_cast<const uint32_t*>(meta + 0x160);
                if (count <= 512) {
                    for (uint32_t i = 0; i < count; i++) {
                        const uint64_t block = *reinterpret_cast<const uint64_t*>(meta + 0x168 + uint64_t(i / 3) * 8);
                        const uint64_t kit = *reinterpret_cast<const uint64_t*>(block + uint64_t(i % 3) * 0x28);
                        const uint32_t item = *reinterpret_cast<const uint32_t*>(kit + 0x50);
                        if (*reinterpret_cast<const uint32_t*>(kit + 0x54) != kVestCategory) continue;
                        const bool real = kitHasTag(item);
                        if (torso) *torso = {item, real};
                        if (real) {
                            found = item;
                            break;
                        }
                    }
                }
            }
        }
    } LO_EXCEPT { found = 0; } LO_END_TRY;
    return found;
}

int state(uint32_t context) { return vh::invoke<BOOL>(CONTEXT_STATE, context) != FALSE; }

void homeRuleOff() {
    if (g_homeRefused || (g_homeId && state(kHomeArmourRule))) return;
    const uint32_t own = ws::joaat("wardrobe_studio_keep_vest");
    const bool again = g_homeId != 0;
    if (g_homeId) vh::invoke<void>(DEACTIVATE_CONTEXT, g_homeId);
    g_homeId = vh::invoke<int>(ACTIVATE_CONTEXT, own);
    if (g_homeId && !state(kHomeArmourRule)) {
        vh::invoke<void>(DEACTIVATE_CONTEXT, g_homeId);
        vh::invoke<void>(ADD_CHILD_CONTEXT, own, kHomeArmourRule, 0);
        g_homeId = vh::invoke<int>(ACTIVATE_CONTEXT, own);
    }
    const bool held = g_homeId && state(kHomeArmourRule);
    if (held) g_homeTries = 0;
    else g_homeRefused = ++g_homeTries >= 5;
    ws::log("vest: home takes armour off: rule %s%s (id %d)", held ? "suspended" : "NOT suspended", again ? ", it had come back" : "", g_homeId);
}

void homeRuleOn(const char* why) {
    g_homeRefused = false;
    g_homeTries = 0;
    if (!g_homeId) return;
    vh::invoke<void>(DEACTIVATE_CONTEXT, g_homeId);
    g_homeId = 0;
    ws::log("vest: home rule back on (%s)", why);
}

void hookCopyWorn();
void hookVestOff();

void install() {
    const uint64_t base = reinterpret_cast<uint64_t>(getGameBase());
    if (!base) return;
    if (getGameVersion() != ws::kGameBuild || lo_title_image_size() < kImageSize) {
        if (getGameVersion() == ws::kGameBuild) ws::log("vest: off, the title image is not as expected");
        return;
    }
    g_base = base;
    uint8_t branch[6] = {};
    if (!lo_original_bytes(g_base + kSaveBranch, branch, sizeof branch) ||
        memcmp(branch, kBranchGame, sizeof kBranchGame) != 0) {
        ws::log("vest: the save code is not as expected, left alone: an empty vest is not saved");
    } else {
        constexpr uint8_t kExp[2] = {0x0F, 0x84};
        constexpr uint8_t kNew[2] = {0x90, 0xE9};
        g_patched = lo_stage_patch(g_base + kSaveBranch, kExp, 2, kNew, 2);
    }
    ws::log("vest: vests stay on (save change %s)", g_patched ? "in" : "NOT in");
    hookCopyWorn();
    hookVestOff();
}

bool ready() {
    if (!getGameBase()) return false;
    std::call_once(g_once, install);
    return g_base != 0;
}

using CopyWorn = void (LO_MS_ABI *)(void*);
uintptr_t g_copyWornOrig = 0;
uint64_t g_copyWornHandle = 0;
std::atomic<uint8_t*> g_test{nullptr};
std::atomic<bool> g_testByGame{false};
std::atomic<int> g_testNews{0};

bool swapTest(uint8_t* at, const uint8_t* from, const uint8_t* to) {
    auto* line = reinterpret_cast<uint8_t*>(reinterpret_cast<uint64_t>(at) & ~15ull);
    const size_t off = size_t(at - line);
    if (off + 5 > 16) return false;
    DWORD old = 0, ignored = 0;
    if (!VirtualProtect(line, 16, PAGE_READWRITE, &old)) return false;
    alignas(16) uint8_t is[16], want[16];
    memcpy(is, line, 16);
    bool ok = memcmp(is + off, from, 5) == 0;
    if (ok) {
        memcpy(want, is, 16);
        memcpy(want + off, to, 5);
        long long half[2];
        memcpy(half, want, 16);
        ok = _InterlockedCompareExchange128(reinterpret_cast<volatile long long*>(line), half[1], half[0],
                                            reinterpret_cast<long long*>(is)) != 0;
    }
    VirtualProtect(line, 16, old, &ignored);
    return ok;
}

uint64_t gamemodesOf(uint64_t program) {
    return program && *reinterpret_cast<const uint32_t*>(program + 0x10) == kGamemodes ? program : 0;
}

void testOffIn(uint64_t program) {
    LO_TRY {
        if (program && *reinterpret_cast<const uint32_t*>(program + 0xF8) >= kTestAt + 16) {
            auto* at = reinterpret_cast<uint8_t*>(*reinterpret_cast<const uint64_t*>(program + 0xE8) + kTestAt);
            if (memcmp(at, kTestOff, 5) == 0) { g_test = at; }
            else if (memcmp(at - kTestBefore, kAround, sizeof kAround) == 0 && swapTest(at, kAround + kTestBefore, kTestOff)) {
                g_test = at;
                g_testNews = 1;
            } else if (memcmp(at, kTestOff, 5) == 0) {
                g_test = at;
            } else {
                g_testNews = 2;
            }
        }
    } LO_EXCEPT { g_testNews = 2; } LO_END_TRY;
}

void respawnTestOff() {
    LO_TRY {
        const uint64_t thread = nativeshop::scriptThread();
        if (!thread) { g_testNews = 3; }
        else {
            const uint64_t frame = *reinterpret_cast<const uint64_t*>(thread + 0x48);
            const bool was = g_test.load() != nullptr;
            testOffIn(frame ? gamemodesOf(*reinterpret_cast<const uint64_t*>(frame + 8)) : 0);
            if (!was && g_test.load()) g_testByGame = true;
        }
    } LO_EXCEPT { g_testNews = 2; } LO_END_TRY;
}

void LO_MS_ABI onCopyWorn(void* call) {
    respawnTestOff();
    const uintptr_t orig = __atomic_load_n(&g_copyWornOrig, __ATOMIC_ACQUIRE);
    if (orig) reinterpret_cast<CopyWorn>(orig)(call);
}

void hookCopyWorn() {
    uint32_t st = 0;
    g_copyWornHandle = lo_detour_install(g_base + kCopyWorn, kCopyWornGame, sizeof kCopyWornGame,
                                         reinterpret_cast<const void*>(&onCopyWorn), &g_copyWornOrig, &st);
    ws::log("vest: respawn watch %s%s",
            g_copyWornHandle ? "on" : "NOT on: ", g_copyWornHandle ? "" : lo_hook_status_str(st));
}

using VestOff = void (LO_MS_ABI *)(void*);
VestOff g_vestOff = nullptr;
lohook::Hook g_offHook{"vest: the game's own take-off at 0 armour"};
std::atomic<uint64_t> g_keepPed{0};
std::atomic<uint32_t> g_stopped[3];
std::atomic<uint64_t> g_otherCaller{0};

__attribute__((noinline)) bool stays(const void* ped, uint64_t from) {
    perf::Scope perfScope(perf::kHookVestOff);
    if (!ped || reinterpret_cast<uint64_t>(ped) != g_keepPed.load(std::memory_order_acquire)) return false;
    const int which = from == g_base + kAfterHit ? 0 : from == g_base + kAfterLook ? 1 : 2;
    if (which == 2) g_otherCaller = from;
    g_stopped[which]++;
    return true;
}

void LO_MS_ABI onVestOff(void* ped) {
    if (!stays(ped, reinterpret_cast<uint64_t>(__builtin_return_address(0)))) g_vestOff(ped);
}

void hookVestOff() {
    const char* why = lohook::on(g_offHook, g_base + kVestOff, kVestOffGame, sizeof kVestOffGame, kVestOffWhole, &onVestOff, &g_vestOff);
    ws::log("vest: 0 armour takes the vest off: %s%s", why ? "NOT stopped: " : "stopped in the game's code", why ? why : "");
}

void tellStopped(float armourNow) {
    static bool told[3];
    static uint32_t before[3];
    for (int i = 0; i < 3; i++) {
        const uint32_t n = g_stopped[i].load();
        if (n == before[i]) continue;
        before[i] = n;
        if (told[i]) continue;
        told[i] = true;
        if (i == 2) ws::log("vest: KEPT ON: something else (from %llX, game at %llX) wanted it off", (unsigned long long)g_otherCaller.load(), (unsigned long long)g_base);
        else ws::log("vest: KEPT ON: armour used up, the game wanted the vest off (%s)", i == 0 ? "the hit that broke it, 4BBD4E0" : "the later look, FE0670");
    }
    if (armourNow > 0) told[0] = told[1] = told[2] = false;
}

void keepFor(const Ped* p) {
    volatile uint64_t ped = 0;
    if (p) {
        alignas(16) uint64_t handle[2];
        memcpy(handle, p, sizeof handle);
        LO_TRY { ped = reinterpret_cast<uint64_t (LO_MS_ABI *)(const void*)>(g_base + kResolve)(handle); } LO_EXCEPT { ped = 0; } LO_END_TRY;
    }
    g_keepPed.store(ped, std::memory_order_release);
}

Seen look(const Ped& p, Torso* torso) {
    Seen s;
    const uint64_t inv = (uint64_t)(int64_t)vh::invoke<int32_t>(INV_ID_FROM_PED, p);
    Guid wardrobe;
    s.vest = wornVest(p, torso);
    if (vh::invoke<bool>(INV_FIND_GUID_AT_SLOT, inv, (uint64_t)4, reinterpret_cast<uint64_t>(&wardrobe)))
        s.owned = vh::invoke<int32_t>(INV_CHILDREN_IN_SLOT, inv, reinterpret_cast<uint64_t>(&wardrobe), (uint64_t)kSlotArmour);
    s.interior = INTERIOR::GET_INTERIOR_FROM_ENTITY(p);
    const std::string name = ws::who(p);
    if (name != "Other")
        s.outfit = (uint32_t)vh::invoke<int32_t>(ACTIVE_OUTFIT, (uint64_t)(name == "Lucia" ? ws::kLucia : ws::kJason), (uint64_t)0);
    return s;
}

float armour(const Ped& p) {
    float sum = 0;
    for (int part = 0; part < 6; part++) sum += PED::VI_GET_PED_VITAL(p, part);
    return sum;
}

void fill(const Ped& p) {
    PED::_0x3A50383585BB93AA(p, int(ws::joaat("standard_player_armour")));
    for (int part = 0; part < 6; part++) {
        const float most = PED::VI_GET_PED_VITAL_MAX(p, part);
        if (most > 0) PED::VI_SET_PED_VITAL(p, most, part);
    }
}

int marked(const Ped& p, uint32_t vest) {
    if (!vest) return -1;
    unsigned slot = 0;
    takeoff::trueMarks(true);
    const int is = autoadd::markedWorn(vh::invoke<int32_t>(INV_ID_FROM_PED, p), vest, &slot);
    takeoff::trueMarks(false);
    return is == 1 && takeoff::vestOff(vest) ? 0 : is;
}

std::atomic<uint64_t> g_pressed{0};
vestpress::Watch g_press;
void onVestRecord(unsigned vest, bool worn) {
    if (g_pressed.load(std::memory_order_relaxed)) return;
    pagecall::Frame f[96];
    const uint64_t thread = nativeshop::scriptThread();
    const int n = thread ? pagecall::frames(thread, f, 96) : 0;
    for (int i = n - 1; i >= 0; --i)
        if (f[i].offset >= vestpress::kFrom && f[i].offset < vestpress::kTo && pagecall::f32(f[i].program + 0x10) == scriptcode::kShared) {
            uint64_t none = 0;
            g_pressed.compare_exchange_strong(none, vest | uint64_t(worn) << 32 | 1ull << 33);
            return;
        }
}
void endPress(const Ped& p, uint32_t body, float now) {
    if (!g_press.item) return;
    const int mark = marked(p, g_press.item);
    ws::log("vest: press on %08X: %s; armour %.0f (before %.0f), on the body %08X", g_press.item,
            vestpress::outcome(g_press, body, mark, now), now, g_press.armour, body);
    g_press.item = 0;
}
void tellPress(const Ped& p, uint64_t now, const Seen& s, float a, float before) {
    const uint64_t press = g_pressed.exchange(0);
    const uint32_t vest = uint32_t(press);
    if (press && !g_press.same(now, vest)) {
        endPress(p, s.vest, a);
        g_press.begin(now, vest, (press >> 32 & 1) != 0, before);
        ws::log("vest: press on %08X: owned, %s; armour %.0f, stored %.0f, on the body %08X, %d owned, %s", vest, g_press.worn ? "worn" : "not worn", before, PED::_0xF377EDDFD1720842(p, 1), s.vest, s.owned,
                nativeshop::busy() ? "our page" : "a store");
    } else if (g_press.over(now)) {
        endPress(p, s.vest, a);
    }
}

std::wstring keptFile() { return ws::moduleDir() + L"WardrobeStudio_vest.txt"; }
void keptRead() {
    if (g_keptRead) return;
    g_keptRead = true;
    FILE* f = _wfsopen(keptFile().c_str(), L"r", _SH_DENYNO);
    if (!f) return;
    wheelstyle::read(f, g_kept);
    fclose(f);
    for (int i = 0; i < 2; ++i) if (g_kept[i].item) g_lastTorso[i] = {g_kept[i].item, true};
}
void keep(int who, const wheelstyle::Kept& now) {
    if (g_kept[who] == now) return;
    g_kept[who] = now;
    FILE* f = _wfsopen(keptFile().c_str(), L"w", _SH_DENYNO);
    if (!f) return;
    wheelstyle::write(f, g_kept);
    fclose(f);
}
void wheelBack() {
    nativeshop::wheelStyle(0, 0);
    if (g_wheel.on) scriptcode::restoreOurs(scriptcode::gamemodes(), g_wheel);
}

wheelbutton::Is g_button = wheelbutton::Is::gone;
bool g_buttonStuck = false;
void buttonBack() {
    if (g_button == wheelbutton::Is::gone) return;
    const uint64_t program = scriptcode::gamemodes();
    if (program && !wheelbutton::back(program) && !g_buttonStuck) {
        g_buttonStuck = true;
        ws::log("vest: the wear state button on the wheel could NOT be taken out whole: another mod's bytes, left alone");
    }
    g_button = wheelbutton::Is::gone;
}
void buttonRule(const Ped& p, uint64_t now) {
    const std::string name = ws::who(p);
    if (name != "Jason" && name != "Lucia") { buttonBack(); return; }
    static uint64_t next = 0;
    if (now < next) return;
    next = now + 1000;
    using Is = wheelbutton::Is;
    const Is is = wheelbutton::step(scriptcode::gamemodes());
    if (is == Is::gone) return;
    if (is == Is::in) { if (g_button != Is::putIn) g_button = is; return; }
    if (is != g_button)
        ws::log("vest: wear state button on the wheel: %s", is == Is::putIn ? "in" : is == Is::foreign ? "the script is NOT as expected, left alone" : "could NOT be written, left out");
    g_button = is;
}

void wheelRule(const Ped& p, const Torso& torso) {
    const std::string name = ws::who(p);
    if (name != "Jason" && name != "Lucia") { wheelBack(); return; }
    const int who = name == "Lucia";
    keptRead();
    Torso& last = g_lastTorso[who];
    if (torso.item) last = torso;
    if (const int n = nativeshop::wheelStyled(); n != g_styledTold) {
        g_styledTold = n;
        ws::log("vest: the wheel put %08X on in the wear style it had (%08X), on the body now %08X", last.item, nativeshop::wheelSaid(), takeoff::wornStyle(p, last.item));
    }
    if (torso.item && torso.real) {
        static uint32_t toldItem = 0, toldStyle = 0;
        const uint32_t on = takeoff::wornStyle(p, torso.item);
        if (on && (torso.item != toldItem || on != toldStyle))
            ws::log("vest: on the body %08X in wear state %08X (remembered %08X), %llu ms", torso.item, on, g_kept[who].item == torso.item ? g_kept[who].style : 0u, static_cast<unsigned long long>(ws::now()));
        if (on) toldItem = torso.item, toldStyle = on;
    } else if (!torso.item) {
        static uint32_t toldOff = 0;
        if (g_kept[who].style != toldOff) ws::log("vest: off, wear state remembered for the wheel: %08X", g_kept[who].style);
        toldOff = g_kept[who].style;
    }
    if (torso.item && !torso.real) keep(who, {});
    if (torso.item && torso.real) {
        const uint32_t style = takeoff::wornStyle(p, torso.item);
        if (style) keep(who, {torso.item, style});
        else if (g_kept[who].item != torso.item) keep(who, {torso.item, 0});
    }
    if (!last.real || PED::_0xF377EDDFD1720842(p, 1) <= 0 || marked(p, last.item) < 0) { wheelBack(); return; }
    const uint64_t program = scriptcode::gamemodes();
    if (!program) return;
    const bool in = scriptcode::isGame(program, g_wheel) ? scriptcode::put(program, g_wheel, kWheelVests) : g_wheel.on;
    if (g_kept[who].item == last.item) nativeshop::wheelStyle(last.item, g_kept[who].style);
    if (in) {
        if (g_wheelTold != last.item) ws::log("vest: the wheel offers the vest worn last (%08X)", last.item);
        g_wheelTold = last.item;
    } else if (!g_wheelBad) {
        g_wheelBad = true;
        ws::log("vest: the wheel's script is NOT as expected, left alone: it offers the first owned vest");
    }
}

void allowFill(uint64_t now) {
    g_fillFrom = now + kSettle;
    g_fillUntil = now + kFillWindow;
}
}

void early() {
    if (GetPrivateProfileIntW(L"Vest", L"keep_worn", 1, (ws::moduleDir() + L"WardrobeStudio.ini").c_str()) != 0) {
        ready();
    }
}

void tick() {
    if (!cfg::keepVest || !ready()) { keepFor(nullptr); wheelBack(); buttonBack(); return; }
    takeoff::onVestRecord(&onVestRecord);
    static uint64_t nextTest = 0;
    if (g_copyWornHandle && ws::now() >= nextTest) {
        if (const uint64_t program = nativeshop::programOf(kGamemodes)) {
            testOffIn(program);
            nextTest = ws::now() + 1000;
        }
    }
    static int told = 0;
    if (const int news = g_testNews.exchange(0); news && (news != told || news == 1) && (told = news))
        ws::log("vest: respawn takes armour off: %s", news == 1 ? g_testByGame.exchange(false) ? "turned off in the script, on the game's own call" : "turned off in the script" : news == 2 ? "script NOT as expected, left alone" : "script thread NOT found");
    const Ped p = ws::me();
    if (!ws::exists(p)) { g_havePed = false; keepFor(nullptr); return; }
    keepFor(&p);

    _UNNAMED::_0xA695E3A53E47CFC5(p, kEmptyVestEvent);

    const uint64_t now = ws::now();
    buttonRule(p, now);
    const bool dead = ENTITY::IS_ENTITY_DEAD(p);
    if (!g_havePed || memcmp(&p, &g_ped, sizeof p) != 0) {
        ws::log("vest: new player character (%s)", ws::who(p).c_str());
        g_ped = p;
        g_havePed = true;
        g_seen = {};
        g_armour = 0;
        g_putOn.begin();
        g_press.item = 0;
        homeRuleOn("new character");
        allowFill(now);
    } else if (g_wasDead && !dead) {
        ws::log("vest: alive again");
        g_putOn.begin();
        allowFill(now);
    }
    if (dead && !g_wasDead) ws::log("vest: died with vest %08X, armour %.0f", g_seen.vest, armour(p));
    g_wasDead = dead;
    if (dead || now < g_nextLook) return;
    g_nextLook = now + kLookEvery;

    Torso torso;
    const Seen s = look(p, &torso);
    wheelRule(p, torso);
    const float a = armour(p);
    tellStopped(a);
    tellPress(p, now, s, a, g_armour);
    if (s.vest) {
        g_lastWorn = now;
        homeRuleOff();
    } else if (now - g_lastWorn > kRelease) {
        homeRuleOn("no vest worn");
    }
    if (!(s == g_seen) || (a > 0) != (g_armour > 0)) {
        ws::log("vest: %sworn %08X (%d owned), armour %.0f (before %.0f), stored %.0f, interior %d, outfit %08X",
                g_seen.vest && !s.vest ? "GONE: " : "", s.vest, s.owned, a, g_armour,
                PED::_0xF377EDDFD1720842(p, 1), s.interior, s.outfit);
        if (g_seen.vest && !s.vest && g_armour <= 0)
            ws::log("vest: it went at 0 armour (%s; stopped so far: hit %u, later look %u, other %u): by hand, or by a way we do not know",
                    g_offHook.enabled ? "our hook is in" : "our hook is NOT in", g_stopped[0].load(), g_stopped[1].load(), g_stopped[2].load());
        if (s.vest && s.vest != g_seen.vest) allowFill(now);
        g_seen = s;
    }
    g_armour = a;
    if (tattoostudio::menuUp()) g_pageAt = now;
    const bool page = g_pageAt && now - g_pageAt < kPageAfter;
    const int bodyMark = marked(p, s.vest);
    const bool put = g_putOn.step(now, s.vest, bodyMark, g_putOn.worn == s.vest ? bodyMark : marked(p, g_putOn.worn), page);
    if (put) {
        fill(p);
        ws::log("vest: put on %08X: filled, armour %.0f (before %.0f)", s.vest, armour(p), a);
    }
    if (page && s.vest && g_fillUntil) g_fillUntil = bodyMark == 1 ? 0 : now + kFillWindow;
    if (page) return;
    if (s.vest && a <= 0 && now >= g_fillFrom && now < g_fillUntil) {
        fill(p);
        g_fillUntil = 0;
        ws::log("vest: filled %08X, armour now %.0f", s.vest, armour(p));
    } else if (a > 0 && now >= g_fillFrom) {
        g_fillUntil = 0;
    }
}

void onUnload(bool processExit) {
    if (processExit) return;
    takeoff::onVestRecord(nullptr);
    wheelBack();
    buttonBack();
    g_keepPed = 0;
    if (g_offHook.enabled) {
        lohook::remove(g_offHook);
        ws::log("vest: unload: the take-off at 0 armour is the game's again");
    }
    if (g_copyWornHandle) {
        lo_detour_remove(g_copyWornHandle);
        g_copyWornHandle = 0;
    }
    if (uint8_t* at = g_test.exchange(nullptr)) {
        volatile bool back = false;
        LO_TRY { back = swapTest(at, kTestOff, kAround + kTestBefore); } LO_EXCEPT { back = false; } LO_END_TRY;
        ws::log("vest: unload: respawn test %s", back ? "put back" : "NOT put back");
    }
}
}
