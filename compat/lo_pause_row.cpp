// Native PengVIn Linux port of Wardrobe Studio's pause-menu row injection (from viserow/row.cpp).
// Hooks the title's UI layout parser (`0x4062610`) via PengVIn's ABI v1.6 chained detour API so
// data.rpf keeps the stock pause layout (zero conflicts with PengVIn's own pause rows or VISE).
// Clicking the inserted "Wardrobe Studio" row natively closes the pause menu (`exit_to_game`) and
// emits ScriptEventOp on channel `WARDROBE` (`OPEN`), caught by `plugin/src/pauseentry.cpp`.

#include "lo_detour.h"
#include "main.h"
#include "windows.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace {

constexpr uint32_t kGameBuild = 1794606036u;
constexpr uint64_t kParseRva = 0x4062610;
// Exact 9-byte instruction boundary (`push rbp; push r15; push r14; push r13; push r12`)
constexpr uint8_t kParsePrologue[9] = {0x55, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54};

constexpr uint64_t kCopyRva = 0x40786E0;
constexpr uint64_t kInsertAfterRva = 0x4FB59E0;
constexpr uint64_t kSetNameRva = 0x4FB5B70;
constexpr uint64_t kGrowTextRva = 0x5F02860;

constexpr uint8_t kCopyBytes[] = {
    0x41, 0x57, 0x41, 0x56, 0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x89, 0xCF, 0xB9, 0x68,
    0x00, 0x00, 0x00};
constexpr uint8_t kInsertBytes[] = {
    0x56, 0x57, 0x48, 0x83, 0xEC, 0x28, 0x48, 0x39, 0xCA, 0x74, 0x38, 0x48, 0x89, 0xD6, 0x48, 0x89,
    0xCF};
constexpr uint8_t kSetNameBytes[] = {
    0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x20, 0xF6, 0x41, 0x1A, 0x02, 0x48, 0x89, 0xD7, 0x48, 0x89,
    0xCE, 0x75, 0x4B};
constexpr uint8_t kGrowTextBytes[] = {
    0x41, 0x56, 0x56, 0x57, 0x55, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0x19, 0x44, 0x89, 0xC5,
    0x89, 0xD7, 0x48, 0x89, 0xCE, 0x85, 0xD2, 0x74, 0x27, 0x48, 0x63, 0xD7, 0xB9, 0x10, 0x00, 0x00};

constexpr uint32_t kTextLeaf = 0x200000;
constexpr char kSettingsName[] = "PREFAB_List_Item_Settings";
constexpr char kOurName[] = "PREFAB_List_Item_Wardrobe";
constexpr char kItemPrefix[] = "PREFAB_List_Item_";
constexpr char kSettingsLink[] = "to_settings";
constexpr char kCloseLink[] = "exit_to_game";

struct Element {
    const char *name;
    uint8_t a[0x10];
    uint32_t flags, b;
    uint8_t c[8];
    uint8_t *parent;
    uint8_t *next;
    uint8_t d[0x10];
    uint8_t *child;
    char *text;
    uint32_t len, room;
};
static_assert(sizeof(Element) == 0x60 && offsetof(Element, flags) == 0x18 &&
              offsetof(Element, parent) == 0x28 && offsetof(Element, child) == 0x48 &&
              offsetof(Element, len) == 0x58);

using ParseFn = void(LO_MS_ABI *)(void *parser, void *element, void *destination);
using CopyFn = uint8_t *(LO_MS_ABI *)(void *el);
using InsertAfterFn = void(LO_MS_ABI *)(void *el, void *before);
using SetNameFn = void(LO_MS_ABI *)(void *el, const char *name, bool copy_str);
using GrowTextFn = void(LO_MS_ABI *)(void *text_field, uint32_t room, uint32_t keep);

uint64_t g_base = 0;
uint64_t g_parse_handle = 0;
uintptr_t g_orig_parse = 0;
std::atomic<bool> g_live{false};
std::atomic<bool> g_off{false};

bool get_mem(const void *from, void *to, size_t n) {
    return from && lo_mem_read(reinterpret_cast<uint64_t>(from), to, n);
}
bool get_el(const void *at, Element &e) { return get_mem(at, &e, sizeof(e)); }

bool named(const Element &e, const char *name) {
    char t[32];
    const size_t n = strlen(name) + 1;
    return n <= sizeof(t) && get_mem(e.name, t, n) && memcmp(t, name, n) == 0;
}

bool says(const Element &e, const char *text) {
    char t[64];
    const size_t n = strlen(text);
    if (!(e.flags & kTextLeaf) || e.len < n || e.len >= sizeof(t) || !get_mem(e.text, t, e.len))
        return false;
    return memcmp(t, text, n) == 0 && (e.len == n || t[n] == 0);
}

bool is_hex_digit(char c) {
    return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'F') || (c >= 'a' && c <= 'f');
}

bool match_pause_item_name(const char *bytes, size_t len) {
    constexpr size_t kPrefixLen = sizeof(kItemPrefix) - 1;  // 17: "PREFAB_List_Item_"
    if (!bytes || len < kPrefixLen) return false;
    if (memcmp(bytes, kItemPrefix, kPrefixLen) == 0) return true;
    for (size_t i = 0; i < 8; ++i) {
        if (!is_hex_digit(bytes[i])) return false;
    }
    return memcmp(bytes + 8, kItemPrefix + 8, kPrefixLen - 8) == 0;
}

bool is_pause_item_name(const Element &e) {
    constexpr size_t kPrefixLen = sizeof(kItemPrefix) - 1;
    char t[kPrefixLen];
    if (!(e.flags & kTextLeaf) || e.len < kPrefixLen || !get_mem(e.text, t, kPrefixLen))
        return false;
    return match_pause_item_name(t, kPrefixLen);
}

template <size_t N>
bool is_code(uint64_t rva, const uint8_t (&want)[N]) {
    uint8_t got[N];
    return lo_original_bytes(g_base + rva, got, N) && memcmp(got, want, N) == 0;
}

bool known_helpers() {
    return is_code(kCopyRva, kCopyBytes) && is_code(kInsertAfterRva, kInsertBytes) &&
           is_code(kSetNameRva, kSetNameBytes);
}

bool rewrite_in_place(uint8_t *at, const Element &e, const char *was, const char *now) {
    const size_t o = strlen(was), n = strlen(now);
    if (n > o || !says(e, was)) return false;
    char t[64] = {};
    memcpy(t, now, n);
    const uint32_t new_len = static_cast<uint32_t>(n + (e.len - o));
    bool ok = false;
    LO_TRY {
        auto *own = reinterpret_cast<Element *>(at);
        memcpy(own->text, t, e.len);
        own->len = new_len;
        own->room = new_len;
        ok = true;
    } LO_EXCEPT {
        ok = false;
    } LO_END_TRY;
    return ok;
}

bool set_text(uint8_t *at, const Element &e, const char *was, const char *now) {
    if (!says(e, was)) return false;
    const uint32_t len = static_cast<uint32_t>(strlen(now) + (e.len - strlen(was)));
    char t[64] = {};
    if (len >= sizeof(t)) return false;
    memcpy(t, now, strlen(now));
    bool ok = false;
    LO_TRY {
        auto *own = reinterpret_cast<Element *>(at);
        if (own->room < len + 1) {
            if (!is_code(kGrowTextRva, kGrowTextBytes)) {
                ok = false;
            } else {
                reinterpret_cast<GrowTextFn>(g_base + kGrowTextRva)(&own->text, len + 1, own->len);
                if (own->text && own->room >= len + 1) {
                    memcpy(own->text, t, len + 1);
                    own->len = len;
                    ok = true;
                }
            }
        } else {
            memcpy(own->text, t, len + 1);
            own->len = len;
            ok = true;
        }
    } LO_EXCEPT {
        ok = false;
    } LO_END_TRY;
    return ok;
}

uint8_t *name_of(const Element &row, Element &out) {
    int n = 0;
    for (uint8_t *c = row.child; c && n < 32 && get_el(c, out); c = out.next, ++n) {
        if ((out.flags & kTextLeaf) && named(out, "Name")) return c;
    }
    return nullptr;
}

uint8_t *child_named(const Element &e, const char *name, Element &out) {
    if (e.flags & kTextLeaf) return nullptr;
    int n = 0;
    for (uint8_t *c = e.child; c && n < 32 && get_el(c, out); c = out.next, ++n) {
        if (named(out, name)) return c;
    }
    return nullptr;
}

void set_icons(uint8_t *at, int depth, int &budget, int &changed) {
    Element e;
    for (int n = 0; at && n < 64 && --budget > 0 && get_el(at, e); at = e.next, ++n) {
        if (e.flags & kTextLeaf) {
            if (named(e, "Texture")) {
                changed += rewrite_in_place(at, e, "index_settings", "index_retail") ||
                           rewrite_in_place(at, e, "index_settings_focus", "index_retail_focus");
            }
        } else if (depth < 10) {
            set_icons(e.child, depth + 1, budget, changed);
        }
    }
}

void set_link(uint8_t *at, int depth, int &budget, int &changed) {
    Element e;
    for (int n = 0; at && n < 64 && --budget > 0 && get_el(at, e); at = e.next, ++n) {
        if (e.flags & kTextLeaf) {
            if (named(e, "Link")) changed += set_text(at, e, kSettingsLink, kCloseLink);
        } else if (depth < 10) {
            set_link(e.child, depth + 1, budget, changed);
        }
    }
}

uint8_t *find_click(uint8_t *at, int depth, int &budget, Element &out) {
    Element flow, link;
    for (int n = 0; at && n < 64 && --budget > 0 && get_el(at, out); ++n) {
        uint8_t *const next = out.next;
        uint8_t *const child = (out.flags & kTextLeaf) ? nullptr : out.child;
        if (child_named(out, "FlowOp", flow) && child_named(flow, "Link", link) &&
            says(link, kSettingsLink)) {
            return at;
        }
        if (child && depth < 10) {
            if (uint8_t *hit = find_click(child, depth + 1, budget, out)) return hit;
        }
        at = next;
    }
    return nullptr;
}

uint8_t *find_label(uint8_t *at, int depth, int &budget, Element &out) {
    for (int n = 0; at && n < 64 && --budget > 0 && get_el(at, out); ++n) {
        uint8_t *const next = out.next;
        if (out.flags & kTextLeaf) {
            if (named(out, "Text") && says(out, "PM_INDX_SET")) return at;
        } else if (depth < 10) {
            if (uint8_t *hit = find_label(out.child, depth + 1, budget, out)) return hit;
        }
        at = next;
    }
    return nullptr;
}

const char *make_event(uint8_t *parts) {
    int budget = 1500;
    Element e, op, click, param;
    if (!find_click(parts, 0, budget, click) || !child_named(click, "ScriptEventOp", op) ||
        child_named(op, "HashParameter", e)) {
        return "event";
    }
    uint8_t *const channel = child_named(op, "EventChannel", e);
    if (!channel || !says(e, "0")) return "channel";
    uint8_t *const open = reinterpret_cast<CopyFn>(g_base + kCopyRva)(channel);
    if (!open || !get_el(open, param) || !set_text(open, param, "0", "OPEN")) return "parameter";
    reinterpret_cast<SetNameFn>(g_base + kSetNameRva)(open, "HashParameter", true);
    reinterpret_cast<InsertAfterFn>(g_base + kInsertAfterRva)(open, channel);
    return set_text(channel, e, "0", "WARDROBE") ? nullptr : "channel text";
}

const char *make_own_row(uint8_t *settings, uint8_t *insert_after) {
    const char *err = nullptr;
    LO_TRY {
        uint8_t *const row = reinterpret_cast<CopyFn>(g_base + kCopyRva)(settings);
        Element r, e;
        if (!row || !get_el(row, r)) {
            err = "no copy";
        } else {
            uint8_t *at = name_of(r, e);
            if (!at || !set_text(at, e, kSettingsName, kOurName)) {
                err = "name";
            } else {
                int budget = 1500, icons = 0;
                set_icons(r.child, 0, budget, icons);
                if (icons != 2) {
                    err = "icon";
                } else {
                    budget = 1500;
                    at = find_label(r.child, 0, budget, e);
                    if (!at || !set_text(at, e, "PM_INDX_SET", "Leonida Outfitters")) {
                        err = "label";
                    } else {
                        reinterpret_cast<SetNameFn>(g_base + kSetNameRva)(at, "RawText", true);
                        err = make_event(r.child);
                        if (!err) {
                            int links = 0;
                            budget = 1500;
                            set_link(r.child, 0, budget, links);
                            if (links != 1) {
                                err = "link";
                            } else {
                                reinterpret_cast<InsertAfterFn>(g_base + kInsertAfterRva)(row, insert_after);
                            }
                        }
                    }
                }
            }
        }
    } LO_EXCEPT {
        err = "fault";
    } LO_END_TRY;
    return err;
}

void insert_own_row(uint8_t *at) {
    Element list, r, name;
    if (g_off.load(std::memory_order_relaxed) || !get_el(at, list) || (list.flags & kTextLeaf) ||
        !named(list, "Children")) {
        return;
    }
    uint8_t *settings = nullptr;
    uint8_t *insert_after = nullptr;
    bool in_tail = false;
    int after_settings = 0;
    uint8_t *row = list.child;
    int count = 0;
    for (; row && count < 40 && get_el(row, r); row = r.next, ++count) {
        if (!name_of(r, name)) {
            if (settings) in_tail = false;
            continue;
        }
        if (says(name, kOurName)) return;
        if (!settings) {
            if (says(name, kSettingsName)) {
                settings = row;
                insert_after = row;
                in_tail = true;
            }
        } else if (in_tail) {
            if (is_pause_item_name(name)) {
                insert_after = row;
                ++after_settings;
            } else {
                in_tail = false;
            }
        }
    }
    if (!settings || count < 4) return;
    const char *bad =
        known_helpers() ? make_own_row(settings, insert_after) : "title helpers changed";
    if (bad) g_off.store(true, std::memory_order_relaxed);
    static std::atomic<int> told{0};
    if (bad || told.fetch_add(1, std::memory_order_relaxed) < 5) {
        char msg[160];
        if (bad) snprintf(msg, sizeof(msg), "WardrobeStudio pause row: NOT inserted (%s)", bad);
        else if (after_settings > 0)
            snprintf(msg, sizeof(msg),
                     "WardrobeStudio pause row: inserted after %d row(s) past Settings (%d entries)",
                     after_settings, count);
        else snprintf(msg, sizeof(msg), "WardrobeStudio pause row: inserted after Settings (%d entries)", count);
        lo_log_line(bad ? 1 : 2, msg);
    }
}

void LO_MS_ABI hk_parse(void *parser, void *element, void *destination) {
    if (element && g_live.load(std::memory_order_relaxed)) {
        insert_own_row(static_cast<uint8_t *>(element));
    }
    const uintptr_t orig = __atomic_load_n(&g_orig_parse, __ATOMIC_ACQUIRE);
    if (orig) reinterpret_cast<ParseFn>(orig)(parser, element, destination);
}

}  // namespace

extern "C" bool lo_pause_item_name_matches(const char *bytes, size_t len) {
    return match_pause_item_name(bytes, len);
}

extern "C" bool lo_pause_row_install(void) {
    if (g_parse_handle != 0) return true;
    g_base = reinterpret_cast<uint64_t>(getGameBase());
    if (!g_base || getGameVersion() != kGameBuild) return false;
    g_off.store(false, std::memory_order_relaxed);
    uint32_t st = 0;
    const uint64_t h = lo_detour_install(
        g_base + kParseRva,
        kParsePrologue,
        sizeof(kParsePrologue),
        reinterpret_cast<const void *>(&hk_parse),
        &g_orig_parse,
        &st);
    if (!h) {
        char msg[128];
        snprintf(msg, sizeof(msg), "WardrobeStudio pause row: parse detour failed (%s)",
                 lo_hook_status_str(st));
        lo_log_line(1, msg);
        return false;
    }
    g_parse_handle = h;
    g_live.store(true, std::memory_order_release);
    lo_log_line(2, "WardrobeStudio pause row: hooked layout parser (ABI 1.6 chain)");
    return true;
}

extern "C" void lo_pause_row_remove(void) {
    g_live.store(false, std::memory_order_release);
    if (g_parse_handle != 0) {
        lo_detour_remove(g_parse_handle);
        g_parse_handle = 0;
    }
    // Keep g_orig_parse valid for any in-flight title thread; PengVIn retains the trampoline.
}
