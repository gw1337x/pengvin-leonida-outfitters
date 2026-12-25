#include "ownedindex.h"

#include "common.h"
#include "config.h"
#include "lo_detour.h"
#include "ownedindex_core.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace ownedindex {
namespace {
using FindChildFn = uint64_t (LO_MS_ABI *)(uint64_t children, uint64_t n, uint32_t item, uint32_t slot);
using FindItemFn = uint64_t (LO_MS_ABI *)(uint64_t list, uint64_t inv, uint32_t* id, uint32_t item, const uint64_t* parent, uint32_t slot);
using RoomFn = int64_t (LO_MS_ABI *)(const uint64_t* self, const uint64_t* key, uint64_t view, uint8_t* flag);
using ItemOfIdFn = uint64_t (LO_MS_ABI *)(uint64_t items, const uint64_t* guid);
using LimitFn = int32_t (LO_MS_ABI *)(uint64_t table, uint32_t classItem, uint32_t slot, uint64_t def);
using PendingFn = uint8_t (LO_MS_ABI *)(uint64_t view, uint64_t guid, const uint64_t* key);

struct Hook {
    const char* name;
    uint32_t rva;
    uint8_t expect[8];
    size_t expect_len;
    const void* detour;
    uintptr_t orig = 0;
    uint64_t handle = 0;
};

uint64_t LO_MS_ABI hkFindChild(uint64_t, uint64_t, uint32_t, uint32_t);
uint64_t LO_MS_ABI hkFindItem(uint64_t, uint64_t, uint32_t*, uint32_t, const uint64_t*, uint32_t);
int64_t LO_MS_ABI hkRoom(const uint64_t*, const uint64_t*, uint64_t, uint8_t*);

// Exact verified instruction-boundary prologues for title build 1.0.2.1:
// - 0x2EB6CA0: 5 bytes (`push rsi; push rdi; test dx, dx`) before `je +0x6d`
// - 0x0C16380: 8 bytes (`push r15; push r14; push r13; push r12`)
// - 0x08F7C00: 8 bytes (`push r15; push r14; push r13; push r12`)
Hook g_hook[] = {
    {"piece in a slot", 0x2EB6CA0, {0x56, 0x57, 0x66, 0x85, 0xD2, 0, 0, 0}, 5, reinterpret_cast<const void*>(&hkFindChild)},
    {"piece of a parent", 0x0C16380, {0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54}, 8, reinterpret_cast<const void*>(&hkFindItem)},
    {"room in a slot", 0x08F7C00, {0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54}, 8, reinterpret_cast<const void*>(&hkRoom)},
};
constexpr uint32_t kItemOfId = 0x5416470, kLimit = 0x08F7EC0, kPending = 0x1FE50C0;
constexpr uint32_t kLimitTable = 0xABB6920, kNoItem = 0x671A1D0;
constexpr int kOff = 0, kOn = 1;
constexpr uint32_t kCheckEvery = 1024;
constexpr uint32_t kBusyAsks = 200;

uint64_t g_base = 0;
int g_mode = kOn;
std::atomic<bool> g_use{false}, g_bad{false};
std::atomic<uint32_t> g_frame{0};
std::atomic_flag g_lock = ATOMIC_FLAG_INIT;

Index g_index;
uint32_t g_indexFrame = 0, g_answers = 0;
struct Count { uint32_t asks = 0, fast = 0; uint64_t tsc = 0; };
struct Frame { Count c[3]; uint32_t biggest = 0, checked = 0, wrong = 0; };
Frame g_now;
char g_wrong[200] = {};

struct Guard {
    bool mine;
    Guard() : mine(!g_lock.test_and_set(std::memory_order_acquire)) {}
    ~Guard() { if (mine) g_lock.clear(std::memory_order_release); }
};
struct Timer {
    Count& c;
    uint64_t t0 = __rdtsc();
    explicit Timer(Count& count) : c(count) { c.asks++; }
    ~Timer() { c.tsc += __rdtsc() - t0; }
};

bool indexed(uint64_t children, uint32_t n) {
    g_now.biggest = std::max(g_now.biggest, n);
    if (!g_use.load(std::memory_order_relaxed)) return false;
    const uint32_t frame = g_frame.load(std::memory_order_relaxed);
    if (frame != g_indexFrame) g_index.drop(), g_indexFrame = frame;
    return g_index.ready(children, n);
}
bool checkThis() { return ++g_answers % kCheckEvery == 0; }
void compare(const char* name, uint32_t item, uint32_t slot, uint64_t ours, uint64_t game) {
    g_now.checked++;
    if (ours == game) return;
    g_now.wrong++;
    g_use = false, g_bad = true;
    snprintf(g_wrong, sizeof g_wrong, "%s, item %08X slot %08X: index %llX, game %llX", name, item, slot,
             static_cast<unsigned long long>(ours), static_cast<unsigned long long>(game));
}

uint64_t LO_MS_ABI hkFindChild(uint64_t children, uint64_t n64, uint32_t item, uint32_t slot) {
    const auto orig = reinterpret_cast<FindChildFn>(g_hook[0].orig);
    const uint32_t n = n64 & 0xFFFF;
    if (n < kMinChildren) return perf::game(perf::kHookChild, orig, children, n64, item, slot);
    perf::Scope perfScope(perf::kOwnedBuild);
    Guard guard;
    if (!guard.mine) return perf::game(perf::kOwnedBuild, orig, children, n64, item, slot);
    Timer timer(g_now.c[0]);
    if (!indexed(children, n)) return perf::game(perf::kOwnedBuild, orig, children, n64, item, slot);
    g_now.c[0].fast++;
    const uint64_t found = g_index.find(item, slot);
    if (!checkThis()) return found;
    const uint64_t game = perf::game(perf::kOwnedBuild, orig, children, n64, item, slot);
    compare(g_hook[0].name, item, slot, found, game);
    return game;
}

uint64_t LO_MS_ABI hkFindItem(uint64_t list, uint64_t inv, uint32_t* id, uint32_t item, const uint64_t* parent, uint32_t slot) {
    const auto orig = reinterpret_cast<FindItemFn>(g_hook[1].orig);
    if (!item || !parent || !parent[0] || !parent[1]) return perf::game(perf::kHookParent, orig, list, inv, id, item, parent, slot);
    const uint64_t p = reinterpret_cast<ItemOfIdFn>(g_base + kItemOfId)(list, parent);
    const uint32_t n = p ? *reinterpret_cast<const uint16_t*>(p + 0x10) : 0;
    const uint64_t root = rd64(list + 0x70);

    if (n < kMinChildren || !root || (rd64(root + 0x20) == rd64(p + 0x20) && rd64(root + 0x28) == rd64(p + 0x28)))
        return perf::game(perf::kHookParent, orig, list, inv, id, item, parent, slot);
    perf::Scope perfScope(perf::kOwnedBuild);
    Guard guard;
    if (!guard.mine) return perf::game(perf::kOwnedBuild, orig, list, inv, id, item, parent, slot);
    Timer timer(g_now.c[1]);
    if (!indexed(rd64(p + 8), n)) return perf::game(perf::kOwnedBuild, orig, list, inv, id, item, parent, slot);
    g_now.c[1].fast++;
    const uint64_t found = g_index.find(item, slot);
    if (!checkThis()) return found;
    const uint64_t game = perf::game(perf::kOwnedBuild, orig, list, inv, id, item, parent, slot);
    compare(g_hook[1].name, item, slot, found, game);
    return game;
}

int64_t LO_MS_ABI hkRoom(const uint64_t* self, const uint64_t* key, uint64_t view, uint8_t* flag) {
    const auto orig = reinterpret_cast<RoomFn>(g_hook[2].orig);
    if (!key[0] || !key[1]) return perf::game(perf::kHookRoom, orig, self, key, view, flag);
    const uint64_t p = reinterpret_cast<ItemOfIdFn>(g_base + kItemOfId)(rd64(rd64(view + 0x48) + 0x10), key);
    const uint32_t n = p ? *reinterpret_cast<const uint16_t*>(p + 0x10) : 0;
    if (n < kMinChildren) return perf::game(perf::kHookRoom, orig, self, key, view, flag);
    perf::Scope perfScope(perf::kOwnedBuild);
    Guard guard;
    if (!guard.mine) return perf::game(perf::kOwnedBuild, orig, self, key, view, flag);
    Timer timer(g_now.c[2]);
    const uint32_t item = static_cast<uint32_t>(key[2]), slot = static_cast<uint32_t>(key[2] >> 32);
    if (!indexed(rd64(p + 8), n) ||
        reinterpret_cast<LimitFn>(g_base + kLimit)(g_base + kLimitTable, g_index.itemOf(p), slot, 0) != -1)
        return perf::game(perf::kOwnedBuild, orig, self, key, view, flag);
    g_now.c[2].fast++;
    int64_t found = -1;
    for (uint32_t at = g_index.first(item); at != kNone && found; at = g_index.after(at, item)) {
        const uint64_t c = g_index.child(at);
        if (slotOf(c) != slot || (rd64(c + 0x20) == self[0] && rd64(c + 0x28) == self[1])) continue;
        const uint64_t up = rd64(c + 0x30);
        if (!up || rd64(up + 0x20) != key[0] || rd64(up + 0x28) != key[1]) continue;
        if (reinterpret_cast<PendingFn>(g_base + kPending)(view, c + 0x20, key)) continue;
        found = 0;
    }
    if (checkThis()) {
        const int64_t game = perf::game(perf::kOwnedBuild, orig, self, key, view, flag);
        compare(g_hook[2].name, item, slot, static_cast<uint64_t>(found), static_cast<uint64_t>(game));
        return game;
    }
    *flag = 1;
    return found;
}

double qpcMs() {
    LARGE_INTEGER f, t;
    QueryPerformanceFrequency(&f), QueryPerformanceCounter(&t);
    return double(t.QuadPart) * 1000.0 / double(f.QuadPart);
}

bool g_started = false;
bool g_any_hooked = false;

void start() {
    g_started = true;
    wchar_t text[16] = {};
    GetPrivateProfileStringW(L"Store", L"owned_index", L"1", text, 16, (ws::moduleDir() + L"WardrobeStudio.ini").c_str());
    g_mode = text[0] == L'0' ? kOff : kOn;
    g_base = reinterpret_cast<uint64_t>(getGameBase());
    if (!g_base || getGameVersion() != ws::kGameBuild) return;
    g_index.noItem = rd32(g_base + kNoItem);
    int n = 0;
    for (Hook& h : g_hook) {
        uint32_t st = 0;
        h.handle = lo_detour_install(g_base + h.rva, h.expect, h.expect_len, h.detour, &h.orig, &st);
        if (h.handle) n++;
        else ws::log("owned index: %s: not hooked (%s)", h.name, lo_hook_status_str(st));
    }
    g_any_hooked = n > 0;
    g_use = g_mode == kOn && g_any_hooked;
    ws::log("owned index: %d of 3 searches hooked, %s", n, g_mode == kOn ? "on" : "off ([Store] owned_index = 0)");
}

double g_qpc0 = 0, g_lastTick = 0, g_lastBusy = 0;
uint64_t g_tsc0 = 0;
bool g_busySince = false, g_saidBad = false;
struct Sum { uint32_t frames = 0, asks = 0, fast = 0, checked = 0, biggest = 0; double ms = 0, worst = 0; } g_sum;
}

void tick() {
    if (!g_started) start(), g_qpc0 = qpcMs(), g_tsc0 = __rdtsc(), g_lastTick = g_qpc0;
    if (!g_any_hooked) return;
    const double t = qpcMs(), gap = t - g_lastTick;
    g_lastTick = t;
    Frame f;
    bool used = false, wrong = false;
    {
        Guard guard;
        if (!guard.mine) return;
        f = g_now, g_now = Frame{}, used = g_use.load();
        wrong = g_bad && !g_saidBad;
        g_frame.fetch_add(1, std::memory_order_relaxed);
    }
    if (wrong) g_saidBad = true, ws::log("owned index: OFF for this session, an answer differed from the title's: %s", g_wrong);
    const uint32_t asks = f.c[0].asks + f.c[1].asks + f.c[2].asks;
    if (asks >= kBusyAsks) {
        const double perMs = std::max(1.0, double(__rdtsc() - g_tsc0) / std::max(1.0, t - g_qpc0));
        const double ms = double(f.c[0].tsc + f.c[1].tsc + f.c[2].tsc) / perMs;
        if (cfg::details && gap >= 20.0)
            ws::log("owned index: %s | frame %.0f ms, of it %.1f ms searching %u owned pieces | slot %u x %.1f ms, parent %u x "
                    "%.1f ms, room %u x %.1f ms | from the index %u, checked %u, wrong %u", used ? "ON " : "OFF", gap, ms, f.biggest,
                    f.c[0].asks, double(f.c[0].tsc) / perMs, f.c[1].asks, double(f.c[1].tsc) / perMs, f.c[2].asks,
                    double(f.c[2].tsc) / perMs, f.c[0].fast + f.c[1].fast + f.c[2].fast, f.checked, f.wrong);
        g_sum.frames++, g_sum.asks += asks, g_sum.fast += f.c[0].fast + f.c[1].fast + f.c[2].fast, g_sum.checked += f.checked;
        g_sum.ms += ms, g_sum.worst = std::max(g_sum.worst, gap), g_sum.biggest = std::max(g_sum.biggest, f.biggest);
        g_lastBusy = t, g_busySince = true;
        return;
    }
    if (!g_busySince || t - g_lastBusy < 3000.0) return;
    g_busySince = false;
    if (cfg::details) ws::log("owned index: %s | SUM %u frames, %u searches of %u owned pieces in %.0f ms, longest frame %.0f ms | from the index "
            "%u, checked %u", used ? "ON " : "OFF", g_sum.frames, g_sum.asks, g_sum.biggest, g_sum.ms, g_sum.worst, g_sum.fast,
            g_sum.checked);
    g_sum = Sum{};
}

void onUnload(bool processExit) {
    if (processExit) return;
    g_use = false;
    for (Hook& h : g_hook) {
        if (h.handle) {
            lo_detour_remove(h.handle);
            h.handle = 0;
        }
    }
    g_any_hooked = false;
}
}
