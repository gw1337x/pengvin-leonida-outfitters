// Wardrobe Studio: the "Wardrobe Studio" row in the pause menu (+ optional PengVIn hotkey). All rights reserved.
#include "pauseentry.h"

#include <atomic>

#include "autoadd.h"
#include "choicebox.h"
#include "config.h"
#include "homewardrobe.h"
#include "nativeshop.h"
#include "salon.h"
#include "studio.h"

namespace pauseentry {

namespace {

constexpr uint64_t EVENTS_UI_IS_PENDING = 0x9C0D08DD9812A586ull;
constexpr uint64_t EVENTS_UI_POP_MESSAGE = 0x0B7137C67175DC96ull;
bool bool8(uint64_t cell) { return (cell & 0xFF) != 0; }

constexpr uint64_t DB_ADD_CONTAINER = 0x8717141B28246B54ull;
constexpr uint64_t DB_ADD_BOOL = 0xD1358F29436A2C51ull;
constexpr uint64_t DB_WRITE_BOOL = 0x6EFB988F547774B4ull;

uint32_t joaatCase(const char* s) {
    uint32_t h = 0;
    for (; *s; ++s) h += uint8_t(*s), h += h << 10, h ^= h >> 6;
    h += h << 3, h ^= h >> 11, h += h << 15;
    return h;
}

struct Ids { DWORD pid = 0; uint32_t container = 0, value = 0; };
Ids g_ids{};
int g_available = -1;
std::atomic<bool> g_hotkeyRequested{false};

void setAvailable(bool on) {
    if (g_available == int(on)) return;
    if (g_ids.pid != GetCurrentProcessId()) {
        g_ids.container = vh::invoke<uint32_t>(DB_ADD_CONTAINER, (uint64_t)0, (uint64_t)joaatCase("WardrobeStudio"));
        g_ids.value = vh::invoke<uint32_t>(DB_ADD_BOOL, (uint64_t)g_ids.container, (uint64_t)joaatCase("WardrobeAvailable"), (uint64_t)on);
        g_ids.pid = GetCurrentProcessId();
        ws::log("pause entry: UI value ScriptDatastoreRoot.WardrobeStudio.WardrobeAvailable made (container %08X, value %08X)",
                g_ids.container, g_ids.value);
    } else {
        vh::invoke<void>(DB_WRITE_BOOL, (uint64_t)g_ids.value, (uint64_t)on);
    }
    if (g_available != -1 || !on) ws::log("pause entry: Wardrobe row %s", on ? "available again" : "unavailable while pieces are added");
    g_available = int(on);
}

}  // namespace

void requestOpen() { g_hotkeyRequested.store(true, std::memory_order_release); }

void tick() {
    static const uint32_t kChannel = ws::joaat("WARDROBE");
    setAvailable(!autoadd::running());
    bool open = false;
    for (int i = 0; i < 8 && bool8(vh::invoke<uint64_t>(EVENTS_UI_IS_PENDING, kChannel)); i++) {
        vh::invoke<void>(EVENTS_UI_POP_MESSAGE, kChannel);
        open = true;
    }
    if (g_hotkeyRequested.exchange(false, std::memory_order_acq_rel)) open = true;
    if (!open) return;
    if (!cfg::pages) {
        ws::log("pause entry: row picked, but the pages are switched off in WardrobeStudio.ini: ignored");
        return;
    }
    if (nativeshop::busy() || homewardrobe::busy() || salon::busy() || studio::away()) {
        ws::log("pause entry: row picked while the shop page is being opened / is up, or on the way back: ignored");
        return;
    }
    if (autoadd::running()) {
        ws::log("pause entry: row picked while pieces are added (%d %%): not opened", autoadd::percent());
        ws::notify("Leonida Outfitters: Clothes open after adding (%d %%)", autoadd::percent());
        return;
    }
    choicebox::open();
}

}
