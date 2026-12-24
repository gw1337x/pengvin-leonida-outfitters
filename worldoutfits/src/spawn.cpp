// World outfits (Wardrobe Studio, Immersive version): makes and removes props. All rights reserved.
// The spawn, clothing and task code follows Kerosene (MIT License, Copyright (c) 2026 ACDevkit and the Kerosene contributors; see LICENSE-KEROSENE.txt).
#include "shared.h"

#ifdef _WIN32
#include <intrin.h>
#endif

namespace vspawn {
namespace {
constexpr uint32_t kBuild = 1794606036u;
constexpr uint64_t kPinRva = 0x381A110, kUnpinRva = 0x205D410;
constexpr uint64_t kVehicleTask = 0xB160382E3F59FF92ull, kPedTask = 0x50C400F33D4A0D55ull;
constexpr uint64_t kCreateVehicle = 0xE964952958DEF7B3ull, kCreatePed = 0x84FAC91ED5FE7B56ull;
constexpr int kMaxFrames = 300;
constexpr int kGiveFrames = 90;

uint64_t g_imgLo = 0, g_imgHi = 0;

bool readable(uint64_t p, size_t n) {
    return p >= 0x10000 && p + n >= p && lo_mem_is_readable(p, n);
}
uint64_t rd64(uint64_t p) {
    uint64_t v = 0;
    return (p >= 0x10000 && lo_mem_read(p, &v, sizeof v)) ? v : 0;
}
uint32_t rd32(uint64_t p) {
    uint32_t v = 0;
    return (p >= 0x10000 && lo_mem_read(p, &v, sizeof v)) ? v : 0;
}

bool imageRange() {
    if (g_imgHi) return true;
    uint64_t base = reinterpret_cast<uint64_t>(getGameBase());
    uint32_t size = lo_title_image_size();
    if (!base || !size) return false;
    g_imgLo = base;
    g_imgHi = base + size;
    return true;
}
bool inImage(uint64_t p) { return p >= g_imgLo && p < g_imgHi; }

uint64_t currentProgram() {
    if (!imageRange()) return 0;
    uint64_t blk = lo_title_tls_block();
    uint64_t ctx = blk ? rd64(blk + 0x1478) : 0;
    uint64_t vt = ctx ? rd64(ctx) : 0;
    uint64_t f4 = (vt && inImage(vt)) ? rd64(vt + 0x20) : 0;
    if (!f4 || !inImage(f4)) return 0;
    uint64_t prog = 0;
    const uint64_t args[1] = {ctx};
    if (!lo_call_win64(f4, args, 1, &prog) || !prog) return 0;
    uint32_t count = rd32(prog + 0x144);
    if (count > 0 && count <= 64 && readable(rd64(prog + 0x148), 24)) {
        return prog;
    }
    return 0;
}

uint32_t tokenFor(uint64_t prog, uint64_t typeHash) {
    static uint64_t cProg = 0, cHash = 0;
    static uint32_t cTok = 0;
    if (prog == cProg && typeHash == cHash) return cTok;
    uint64_t tab = rd64(prog + 0x148);
    uint32_t count = rd32(prog + 0x144);
    for (uint32_t i = 0; i < count && i < 64; ++i) {
        uint64_t e = tab + i * 24ull;
        if (!readable(e, 24)) break;
        uint64_t recs = rd64(rd64(e) + 0x30);
        uint32_t base = rd32(e + 0x10), end = rd32(e + 0x14);
        if (!recs || end <= base || end - base > 200000) continue;
        for (uint32_t first = base; first < end; first += 1024) {
            uint32_t n = std::min<uint32_t>(1024, end - first);
            uint64_t blk = recs + uint64_t(first - base) * 136;
            if (!readable(blk, size_t(n) * 136)) break;
            for (uint32_t t = 0; t < n; ++t)
                if (*reinterpret_cast<uint64_t*>(blk + uint64_t(t) * 136 + 0x10) == typeHash) {
                    cProg = prog, cHash = typeHash, cTok = first + t;
                    return cTok;
                }
        }
    }
    return 0;
}

uint64_t resolveStrong(uint32_t handle) {
    uint64_t blk = lo_title_tls_block();
    uint64_t heap = blk ? rd64(blk + 0x1470) : 0;
    if (!heap) return 0;
    uint64_t slots = rd64(heap + 0x1610);
    uint32_t stride = rd32(heap + 0x161C);
    if (!slots || !stride) return 0;
    return rd64(slots + uint64_t((handle >> 4) & 0xFFFFFF) * stride) & 0x00FFFFFFFFFFFFFFull;
}

bool finishPinned(uint64_t holder[4], Entity* out, const char* what, std::string* why) {
    *out = Entity{};
    uint32_t handle = uint32_t(holder[0]);
    if (!handle) { *why = "couldn't hold the task (pin gave no handle)"; return false; }
    for (int frame = 0; frame < kMaxFrames; ++frame) {
        uint64_t at = resolveStrong(handle);
        uint64_t q[8] = {};
        if (at && lo_mem_read(at, q, sizeof q)) {
            if (((q[2] >> 16) & 0xFF) == 5) {
                uint64_t err = q[4], a = q[5], b = q[6];
                const uint64_t unpinArgs[2] = {reinterpret_cast<uint64_t>(holder), 0};
                lo_call_win64(g_imgLo + kUnpinRva, unpinArgs, 2, nullptr);
                if (err) { *why = "the game refused it"; return false; }
                out->a = a;
                out->b = b;
                if (!out->valid()) { *why = "the task finished with no entity"; return false; }
                return true;
            }
        }
        WAIT(0);
    }

    *why = util::fmt("not done after %d frames", kMaxFrames);
    util::log("spawn: %s still running after %d frames (left pinned)", what, kMaxFrames);
    return false;
}

bool finish(uint64_t task, Entity* out, const char* what, std::string* why) {
    *out = Entity{};
    if (!readable(task, 0x40)) { *why = "the create native returned no task"; return false; }
    uint64_t holder[4] = {};
    const uint64_t pinArgs[2] = {reinterpret_cast<uint64_t>(holder), task};
    if (!lo_call_win64(g_imgLo + kPinRva, pinArgs, 2, nullptr)) {
        *why = "pin faulted";
        return false;
    }
    return finishPinned(holder, out, what, why);
}

bool spawnTask(uint64_t nativeHash, uint64_t* cells, size_t count, uint64_t typeHash,
               Entity* out, const char* what, const char* missingMsg, std::string* why) {
    uint64_t prog = currentProgram();
    uint32_t token = prog ? tokenFor(prog, typeHash) : 0;
    if (token) {
        cells[count - 1] = token;
        nativeInit(nativeHash);
        for (size_t i = 0; i < count; ++i) nativePush64(cells[i]);
        uint64_t task = nativeCall()[0];
        return finish(task, out, what, why);
    }
    uint64_t storyRoot = lo_story_root();
    token = storyRoot ? tokenFor(storyRoot, typeHash) : 0;
    if (!token) {
        *why = prog ? missingMsg : "no script program found on title TLS block";
        return false;
    }
    cells[count - 1] = token;
    uint64_t holder[4] = {};
    uint64_t task = 0;
    if (!lo_story_invoke_and_pin(nativeHash, cells, count, kPinRva, holder, &task) || !readable(task, 0x40)) {
        *why = "the create native returned no task";
        return false;
    }
    return finishPinned(holder, out, what, why);
}

bool ready(std::string* why) {
    if (getGameVersion() != kBuild) { *why = "only build 1.0.2.1 is known"; return false; }
    if (!imageRange()) { *why = "game image not found"; return false; }
    return true;
}
}

bool vehicle(uint64_t key, Vector3 pos, float heading, Vehicle* out, std::string* why) {
    std::string w;
    if (!why) why = &w;
    if (!ready(why)) return false;
    uint64_t cells[14] = {key, 0, 0, 0xFFFFFFFF00000000ull};
    memcpy(&cells[4], &pos, 12);
    memcpy(&cells[6], &heading, 4);
    cells[7] = 0x10100;
    cells[10] = 0xBF80000000000000ull;
    return spawnTask(kCreateVehicle, cells, 14, kVehicleTask, out, "vehicle",
                     "this script program has no vehicle task type", why);
}

bool ped(uint64_t key, Vector3 pos, float heading, Ped* out, std::string* why) {
    std::string w;
    if (!why) why = &w;
    if (!ready(why)) return false;
    uint64_t cells[14] = {key, 0, 0, 0, 1, 0, 1, 0, 0, static_cast<uint32_t>(-15793149), 1, 0, 0, 0};
    memcpy(&cells[1], &pos, 16);
    memcpy(&cells[3], &heading, 4);
    return spawnTask(kCreatePed, cells, 14, kPedTask, out, "ped",
                     "this script program has no ped task type", why);
}

bool object(uint64_t key, Vector3 pos, Object* out, std::string* why) {
    std::string w;
    if (!why) why = &w;
    if (!ready(why)) return false;
    uint64_t cells[11] = {key, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0};
    memcpy(&cells[1], &pos, 16);
    return spawnTask(0xB5D931480F975EE7ull, cells, 11, 0x5A67CA801EB43EC7ull, out, "object",
                     "this script program has no object task type", why);
}

bool giveItemRaw(const Ped& p, uint32_t item, uint64_t c3, uint64_t c4, uint64_t c5, std::string* why);
bool giveItem(const Ped& p, uint32_t item, int count, std::string* why) {
    return giveItemRaw(p, item, uint64_t(uint32_t(count)) | (0xFFFFFFFFull << 32), 0xE4DF46D5ull << 32, 1, why);
}
bool giveItemRaw(const Ped& p, uint32_t item, uint64_t c3, uint64_t c4, uint64_t c5, std::string* why) {
    std::string w;
    if (!why) why = &w;
    if (!ready(why)) return false;
    uint64_t prog = currentProgram();
    uint32_t token = prog ? tokenFor(prog, kVehicleTask) : 0;
    uint64_t cells[10] = {p.a, p.b, 0, 0, item, c3, c4, c5, 0, 0};
    uint64_t holder[4] = {};
    uint64_t task = 0;
    if (token) {
        cells[9] = token;
        nativeInit(0xF6B90B9A3B4F8493ull);
        for (uint64_t c : cells) nativePush64(c);
        task = nativeCall()[0];
        if (!readable(task, 0x40)) { *why = "no task came back"; return false; }
        const uint64_t pinArgs[2] = {reinterpret_cast<uint64_t>(holder), task};
        if (!lo_call_win64(g_imgLo + kPinRva, pinArgs, 2, nullptr)) { *why = "pin faulted"; return false; }
    } else {
        uint64_t storyRoot = lo_story_root();
        token = storyRoot ? tokenFor(storyRoot, kVehicleTask) : 0;
        if (!token) { *why = "no task type for the report"; return false; }
        cells[9] = token;
        if (!lo_story_invoke_and_pin(0xF6B90B9A3B4F8493ull, cells, 10, kPinRva, holder, &task) || !readable(task, 0x40)) {
            *why = "no task came back";
            return false;
        }
    }
    if (!uint32_t(holder[0])) return true;
    for (int frame = 0; frame < kGiveFrames; ++frame) {
        uint64_t at = resolveStrong(uint32_t(holder[0]));
        uint64_t q[8] = {};
        uint32_t st = (at && lo_mem_read(at, q, sizeof q)) ? uint32_t((q[2] >> 16) & 0xFF) : 0;
        if (frame < 2) util::log("give item %08X: frame %d status %u", item, frame, st);
        if (st >= 5) {
            const uint64_t unpinArgs[2] = {reinterpret_cast<uint64_t>(holder), 0};
            lo_call_win64(g_imgLo + kUnpinRva, unpinArgs, 2, nullptr);
            if (st != 5) *why = util::fmt("status %u", st);
            return st == 5;
        }
        WAIT(0);
    }
    *why = "still running";
    return true;
}

int slot() { return lo_title_tls_block() ? 0 : -1; }

}
