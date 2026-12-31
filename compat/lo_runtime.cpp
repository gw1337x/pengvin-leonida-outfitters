// Linux/PengVIn runtime bridge for WorldOutfits and Wardrobe Studio (plugin/):
// - Chained SIGSEGV/SIGBUS fault guard (LO_TRY / LO_EXCEPT) using SA_ONSTACK + preserved
//   sa_mask so PengVIn's exception router and write-watch faults remain intact.
// - Script fibers delegated to PengVIn's host.fibers() API (guarded stacks + TEB stack-bound
//   swapping on every switch), tracking per-fiber identity for GetCurrentFiber().
// - ViceHook nativeInit/nativePush64/nativeCall routed to PengVIn host->natives.invoke.
// - Native PengVIn UiKit implementation routed to PengVIn Overlay + Input + Gamepad APIs.
// - Minimal Linux shims for VirtualQuery (PengVIn ABI 1.6 regions.query), VirtualProtect, INI files, and detours.

#include "lo_bridge.h"
#include "lo_detour.h"
#include "main.h"
#include "uikit.h"
#include "windows.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <dlfcn.h>
#include <exception>
#include <fstream>
#include <link.h>
#include <mutex>
#include <string>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <unordered_map>
#include <vector>

extern void lo_worldoutfits_register_scripts(void);
extern "C" {
void lo_studio_register_scripts(void);
void lo_studio_on_shutdown(void);
bool lo_pause_row_install(void);
void lo_pause_row_remove(void);
void lo_studio_request_choicebox(void);
bool lo_studio_any_open(void);
}

namespace {

lo_host_callbacks_t g_cb{};
std::string g_mod_dir;
std::string g_data_dir;
std::string g_key_binds;
std::string g_built_dir;
std::string g_places_path;
std::string g_state_path;
std::string g_edition;
bool g_runtime_ready = false;

// ---- Fault guard (SIGSEGV / SIGBUS) ---------------------------------------------------------
// Uses a lock-free per-TID slot table rather than `initial-exec` TLS so the `.so` never emits
// `DF_STATIC_TLS` (preventing glibc static-TLS exhaustion on `dlopen`), while remaining 100%
// async-signal-safe inside `on_fault`.
constexpr size_t kGuardSlots = 256;
struct GuardSlot {
    std::atomic<uint32_t> tid{0};
    std::atomic<LoGuard *> scope{nullptr};
    uint32_t disarms = 0;
};
GuardSlot g_guard_slots[kGuardSlots];
thread_local uint32_t g_last_code = 0;

static inline uint32_t guard_tid() {
    return static_cast<uint32_t>(syscall(SYS_gettid));
}

GuardSlot *find_guard_slot(uint32_t tid) {
    if (tid == 0) return nullptr;
    const size_t start = (tid * 2654435761u) & (kGuardSlots - 1);
    for (size_t i = 0; i < kGuardSlots; ++i) {
        GuardSlot &s = g_guard_slots[(start + i) & (kGuardSlots - 1)];
        if (s.tid.load(std::memory_order_acquire) == tid) return &s;
    }
    return nullptr;
}

GuardSlot *acquire_guard_slot(uint32_t tid) {
    if (tid == 0) return nullptr;
    if (GuardSlot *existing = find_guard_slot(tid)) return existing;
    const size_t start = (tid * 2654435761u) & (kGuardSlots - 1);
    for (size_t i = 0; i < kGuardSlots; ++i) {
        GuardSlot &s = g_guard_slots[(start + i) & (kGuardSlots - 1)];
        uint32_t expected = 0;
        if (s.tid.compare_exchange_strong(expected, tid, std::memory_order_acq_rel,
                                          std::memory_order_relaxed)) {
            s.scope.store(nullptr, std::memory_order_relaxed);
            s.disarms = 0;
            return &s;
        }
    }
    return nullptr;
}

struct CodeRange {
    uintptr_t lo;
    uintptr_t hi;
};
constexpr int kMaxRanges = 32;
CodeRange g_ranges[kMaxRanges];
int g_range_count = 0;
uintptr_t g_title_lo = 0;
uintptr_t g_title_hi = 0;
struct sigaction g_prev_sig[2];  // 0 = SIGSEGV, 1 = SIGBUS
bool g_sig_installed = false;

[[noreturn]] __attribute__((force_align_arg_pointer, noinline)) void resume_guard() {
    GuardSlot *s = find_guard_slot(guard_tid());
    LoGuard *g = s ? s->scope.load(std::memory_order_acquire) : nullptr;
    if (g) {
        g_last_code = g->code;
        siglongjmp(g->state, 1);
    }
    _exit(139);
}

bool in_guarded_code(uintptr_t pc) {
    if (pc >= g_title_lo && pc < g_title_hi) return true;
    for (int i = 0; i < g_range_count; ++i) {
        if (pc >= g_ranges[i].lo && pc < g_ranges[i].hi) return true;
    }
    return false;
}

bool should_catch(int sig, const siginfo_t *info, const ucontext_t *uc) {
    if (!info || !uc || info->si_code <= 0) return false;
    const bool is_write = (uc->uc_mcontext.gregs[REG_ERR] & 2) != 0;
    if (is_write &&
        ((sig == SIGSEGV && info->si_code == SEGV_ACCERR) ||
         (sig == SIGBUS && info->si_code == BUS_ADRERR))) {
        return false;
    }
    return in_guarded_code(static_cast<uintptr_t>(uc->uc_mcontext.gregs[REG_RIP]));
}

void chain_signal(int sig, siginfo_t *info, void *uc) {
    const struct sigaction &prev = g_prev_sig[sig == SIGBUS ? 1 : 0];
    if (prev.sa_flags & SA_SIGINFO) {
        void *fn = reinterpret_cast<void *>(prev.sa_sigaction);
        if (fn != reinterpret_cast<void *>(SIG_DFL) && fn != reinterpret_cast<void *>(SIG_IGN)) {
            prev.sa_sigaction(sig, info, uc);
            return;
        }
    } else if (prev.sa_handler != SIG_DFL && prev.sa_handler != SIG_IGN) {
        prev.sa_handler(sig);
        return;
    }
    struct sigaction dfl{};
    dfl.sa_handler = SIG_DFL;
    sigaction(sig, &dfl, nullptr);
    if (!info || info->si_code <= 0) raise(sig);
}

void on_fault(int sig, siginfo_t *info, void *ucv) {
    const int saved_errno = errno;
    auto *uc = static_cast<ucontext_t *>(ucv);
    GuardSlot *s = find_guard_slot(guard_tid());
    LoGuard *g = s ? s->scope.load(std::memory_order_acquire) : nullptr;
    if (g && g->armed && should_catch(sig, info, uc)) {
        g->armed = false;
        g->code = (sig == SIGSEGV) ? 0xC0000005u : 0xC0000006u;
        uc->uc_mcontext.gregs[REG_RIP] =
            static_cast<greg_t>(reinterpret_cast<uintptr_t>(&resume_guard));
        errno = saved_errno;
        return;
    }
    chain_signal(sig, info, ucv);
    errno = saved_errno;
}

int collect_ranges(struct dl_phdr_info *info, size_t, void *self_addr) {
    const char *name = info->dlpi_name ? info->dlpi_name : "";
    bool is_self = false;
    for (int i = 0; i < info->dlpi_phnum; ++i) {
        const auto &ph = info->dlpi_phdr[i];
        const uintptr_t lo = info->dlpi_addr + ph.p_vaddr;
        if (ph.p_type == PT_LOAD &&
            reinterpret_cast<uintptr_t>(self_addr) >= lo &&
            reinterpret_cast<uintptr_t>(self_addr) < lo + ph.p_memsz) {
            is_self = true;
        }
    }
    const bool is_runtime =
        strstr(name, "/libc.so") || strstr(name, "/libstdc++.so") ||
        strstr(name, "/libm.so") || strstr(name, "/libgcc_s.so");
    if (!is_self && !is_runtime) return 0;
    for (int i = 0; i < info->dlpi_phnum && g_range_count < kMaxRanges; ++i) {
        const auto &ph = info->dlpi_phdr[i];
        if (ph.p_type == PT_LOAD && (ph.p_flags & PF_X)) {
            const uintptr_t lo = info->dlpi_addr + ph.p_vaddr;
            g_ranges[g_range_count++] = {lo, lo + ph.p_memsz};
        }
    }
    return 0;
}

void install_signal_guard() {
    if (g_sig_installed) return;
    Dl_info self{};
    if (!dladdr(reinterpret_cast<void *>(&install_signal_guard), &self) || !self.dli_fname ||
        !dlopen(self.dli_fname, RTLD_NOW | RTLD_NOLOAD | RTLD_NODELETE)) {
        lo_log_line(1, "fault guard: library could not be pinned; LO_TRY faults are fatal");
        return;
    }
    g_range_count = 0;
    dl_iterate_phdr(collect_ranges, reinterpret_cast<void *>(&on_fault));
    const int signals[2] = {SIGSEGV, SIGBUS};
    for (int i = 0; i < 2; ++i) {
        struct sigaction prev{};
        if (sigaction(signals[i], nullptr, &prev) != 0) {
            lo_log_line(1, "fault guard: failed to query prior signal action");
            continue;
        }
        g_prev_sig[i] = prev;
        struct sigaction act{};
        act.sa_sigaction = on_fault;
        act.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_NODEFER | (prev.sa_flags & SA_RESTART);
        act.sa_mask = prev.sa_mask;
        if (sigaction(signals[i], &act, nullptr) != 0) {
            lo_log_line(1, "fault guard: failed to install signal handler");
        }
    }
    g_sig_installed = true;
}

struct ScopedDisarm {
    GuardSlot *slot = nullptr;
    LoGuard *saved = nullptr;
    ScopedDisarm() {
        GuardSlot *s = find_guard_slot(guard_tid());
        if (s) {
            LoGuard *cur = s->scope.load(std::memory_order_relaxed);
            if (cur != nullptr) {
                slot = s;
                ++slot->disarms;
                saved = slot->scope.exchange(nullptr, std::memory_order_acq_rel);
            }
        }
    }
    ~ScopedDisarm() {
        if (slot) {
            slot->scope.store(saved, std::memory_order_release);
            --slot->disarms;
            if (saved == nullptr && slot->disarms == 0) {
                slot->tid.store(0, std::memory_order_release);
            }
        }
    }
};

// ---- Native invocation state (script thread only) -------------------------------------------
constexpr size_t kMaxNativeArgs = 32;
constexpr size_t kMaxNativeResults = 16;
thread_local uint64_t g_native_hash = 0;
thread_local uint64_t g_native_args[kMaxNativeArgs];
thread_local size_t g_native_argc = 0;
thread_local uint64_t g_native_ret[kMaxNativeResults];

// ---- Host-managed script fibers (TEB stack-bound swapping handled by PengVIn) ---------------
constexpr int kMaxFibers = 32;
struct FiberSlot {
    uint64_t handle = 0;
    void (*entry)(void) = nullptr;
    int group = 0;  // 1 = WorldOutfits, 2 = WardrobeStudio
    bool is_studio_main = false;
};

FiberSlot g_fibers[kMaxFibers];
int g_fiber_count = 0;
int g_current_register_group = 0;
bool g_studio_main_assigned = false;
bool g_group_spawn_failed = false;

std::atomic<uintptr_t> g_active_fiber{0};
std::atomic<bool> g_active_is_studio_main{false};
std::atomic<uintptr_t> g_active_thread{0};

// Deliberately noinline + compiler barrier so GCC/Clang cannot hoist or cache
// the current OS thread identity across a stackful `fiber_wait()` yield that
// may resume on a different OS thread.
__attribute__((noinline)) uintptr_t current_thread_tag() {
    uintptr_t tag = static_cast<uintptr_t>(pthread_self());
    asm volatile("" : "+r"(tag) : : "memory");
    return tag;
}

inline void enter_active_fiber(uintptr_t fiber_id, bool is_main) {
    g_active_fiber.store(fiber_id, std::memory_order_relaxed);
    g_active_is_studio_main.store(is_main, std::memory_order_relaxed);
    g_active_thread.store(current_thread_tag(), std::memory_order_release);
}

inline void leave_active_fiber() {
    g_active_thread.store(0, std::memory_order_release);
    g_active_fiber.store(0, std::memory_order_relaxed);
    g_active_is_studio_main.store(false, std::memory_order_relaxed);
}

// Saves and clears active fiber identity before any host call that may yield the
// current stackful fiber (potentially running sibling fibers or resuming on a
// different OS thread), then restores it on scope exit with a fresh thread tag.
struct ScopedFiberYield {
    bool was_active = false;
    uintptr_t saved_fiber = 0;
    bool saved_studio_main = false;

    ScopedFiberYield() {
        was_active =
            (g_active_thread.load(std::memory_order_acquire) == current_thread_tag());
        if (was_active) {
            saved_fiber = g_active_fiber.load(std::memory_order_relaxed);
            saved_studio_main = g_active_is_studio_main.load(std::memory_order_relaxed);
            leave_active_fiber();
        }
    }

    ~ScopedFiberYield() {
        if (was_active) enter_active_fiber(saved_fiber, saved_studio_main);
    }
};

void lo_fiber_trampoline(uintptr_t user) {
    const int idx = static_cast<int>(user);
    if (idx < 0 || idx >= kMaxFibers) return;
    auto entry = g_fibers[idx].entry;
    if (!entry) return;
    enter_active_fiber(static_cast<uintptr_t>(idx + 1), g_fibers[idx].is_studio_main);
    try {
        entry();
    } catch (const std::exception &e) {
        std::string msg = std::string("leonida-outfitters: uncaught C++ exception: ") + e.what();
        lo_log_line(0, msg.c_str());
    } catch (...) {
        lo_log_line(0, "leonida-outfitters: uncaught unknown C++ exception");
    }
    leave_active_fiber();
}

void cancel_fiber_group(int group) {
    for (int i = 0; i < g_fiber_count; ++i) {
        if (g_fibers[i].group == group && g_fibers[i].handle != 0) {
            if (g_cb.fiber_cancel) g_cb.fiber_cancel(g_fibers[i].handle);
            g_fibers[i] = FiberSlot{};
        }
    }
}

// ---- Keyboard handler list ------------------------------------------------------------------
std::mutex g_kb_lock;
std::vector<KeyboardHandler> g_kb_handlers;

// ---- UiKit menu arbitration -----------------------------------------------------------------
struct UiMenu {
    int id = 0;
    std::string name;
    uint32_t flags = 0;
    int state = UI_MENU_CLOSED;
};
std::mutex g_menu_lock;
std::vector<UiMenu> g_menus;

// ---- INI helper -----------------------------------------------------------------------------
std::mutex g_ini_lock;
std::mutex g_env_lock;
std::unordered_map<std::string, std::string> g_env_store;

std::string trim_copy(const std::string &s) {
    size_t a = 0;
    while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    size_t b = s.size();
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

bool ieq(const std::string &a, const std::string &b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) !=
            std::tolower(static_cast<unsigned char>(b[i]))) {
            return false;
        }
    }
    return true;
}

bool g_wo_running = false;
bool g_studio_running = false;
std::atomic<bool> g_studio_pages_allowed{false};
bool g_pause_row_active = false;

}  // namespace

extern "C" {

void lo_guard_push(LoGuard *g) {
    GuardSlot *s = acquire_guard_slot(guard_tid());
    g->prev = s ? s->scope.load(std::memory_order_relaxed) : nullptr;
    g->code = 0;
    g->armed = (s != nullptr);
    g->pushed = (s != nullptr);
    if (s) s->scope.store(g, std::memory_order_release);
}

void lo_guard_pop(LoGuard *g) {
    g->armed = false;
    if (g->pushed) {
        g->pushed = false;
        if (GuardSlot *s = find_guard_slot(guard_tid())) {
            s->scope.store(g->prev, std::memory_order_release);
            if (g->prev == nullptr && s->disarms == 0) {
                s->tid.store(0, std::memory_order_release);
            }
        }
    }
}

uint32_t lo_guard_last_code(void) { return g_last_code; }

uint64_t lo_monotonic_ms(void) {
    struct timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<uint64_t>(ts.tv_sec) * 1000ull +
           static_cast<uint64_t>(ts.tv_nsec) / 1000000ull;
}

uint64_t lo_monotonic_ns(void) {
    struct timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<uint64_t>(ts.tv_sec) * 1000000000ull + static_cast<uint64_t>(ts.tv_nsec);
}

double lo_monotonic_sec(void) {
    struct timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<double>(ts.tv_sec) + static_cast<double>(ts.tv_nsec) * 1e-9;
}

size_t lo_utf8_to_utf16le(const char *utf8, char16_t *out, size_t cap) {
    if (!utf8 || !out || cap == 0) return 0;
    size_t written = 0;
    const auto *p = reinterpret_cast<const uint8_t *>(utf8);
    while (*p) {
        uint32_t cp = 0;
        if (*p < 0x80) {
            cp = *p++;
        } else if ((*p & 0xE0) == 0xC0) {
            if ((p[1] & 0xC0) != 0x80) return 0;
            cp = ((p[0] & 0x1Fu) << 6) | (p[1] & 0x3Fu);
            if (cp < 0x80) return 0;
            p += 2;
        } else if ((*p & 0xF0) == 0xE0) {
            if ((p[1] & 0xC0) != 0x80 || (p[2] & 0xC0) != 0x80) return 0;
            cp = ((p[0] & 0x0Fu) << 12) | ((p[1] & 0x3Fu) << 6) | (p[2] & 0x3Fu);
            if (cp < 0x800 || (cp >= 0xD800 && cp <= 0xDFFF)) return 0;
            p += 3;
        } else if ((*p & 0xF8) == 0xF0) {
            if ((p[1] & 0xC0) != 0x80 || (p[2] & 0xC0) != 0x80 || (p[3] & 0xC0) != 0x80) return 0;
            cp = ((p[0] & 0x07u) << 18) | ((p[1] & 0x3Fu) << 12) | ((p[2] & 0x3Fu) << 6) |
                 (p[3] & 0x3Fu);
            if (cp < 0x10000 || cp > 0x10FFFF) return 0;
            p += 4;
        } else {
            return 0;
        }

        if (cp <= 0xFFFF) {
            if (written + 1 >= cap) break;
            out[written++] = static_cast<char16_t>(cp);
        } else {
            if (written + 2 >= cap) break;
            cp -= 0x10000;
            out[written++] = static_cast<char16_t>(0xD800u | (cp >> 10));
            out[written++] = static_cast<char16_t>(0xDC00u | (cp & 0x3FFu));
        }
    }
    out[written] = 0;
    return written + 1;
}

void lo_log_line(uint8_t level, const char *msg) {
    if (!msg || !g_cb.log) return;
    ScopedDisarm disarm;
    g_cb.log(level, msg, strlen(msg));
}

bool lo_mem_is_readable(uint64_t addr, size_t len) {
    if (!g_cb.mem_is_readable) return false;
    ScopedDisarm disarm;
    return g_cb.mem_is_readable(static_cast<uintptr_t>(addr), len);
}

bool lo_mem_read(uint64_t addr, void *out, size_t len) {
    if (!g_cb.mem_read || !out) return false;
    ScopedDisarm disarm;
    return g_cb.mem_read(static_cast<uintptr_t>(addr), static_cast<uint8_t *>(out), len);
}

bool lo_call_win64(uint64_t func, const uint64_t *args, size_t count, uint64_t *out_rax) {
    if (!g_cb.mem_call_win64 || func == 0) return false;
    ScopedDisarm disarm;
    uint64_t rax = 0;
    uint32_t sig = 0;
    const bool ok = g_cb.mem_call_win64(static_cast<uintptr_t>(func), args, count, &rax, &sig);
    if (out_rax) *out_rax = rax;
    return ok && sig == 0;
}

uint64_t lo_title_tls_block(void) {
    if (!g_cb.title_tls_block) return 0;
    ScopedDisarm disarm;
    return static_cast<uint64_t>(g_cb.title_tls_block());
}

bool lo_original_bytes(uint64_t target, void *out, size_t len) {
    if (!out || len == 0) return false;
    ScopedDisarm disarm;
    if (g_cb.original_bytes &&
        g_cb.original_bytes(static_cast<uintptr_t>(target), static_cast<uint8_t *>(out), len)) {
        return true;
    }
    return g_cb.mem_read &&
           g_cb.mem_read(static_cast<uintptr_t>(target), static_cast<uint8_t *>(out), len);
}

uint64_t lo_alloc_near_stub(const uint8_t *code, size_t len) {
    if (!g_cb.alloc_near_stub || !code || len == 0) return 0;
    ScopedDisarm disarm;
    return static_cast<uint64_t>(g_cb.alloc_near_stub(code, len));
}

uint64_t lo_story_root(void) {
    if (!g_cb.story_root) return 0;
    ScopedDisarm disarm;
    return g_cb.story_root();
}

bool lo_story_invoke_and_pin(
    uint64_t hash,
    const uint64_t *args,
    size_t argc,
    uint64_t pin_rva,
    uint64_t out_holder[4],
    uint64_t *out_task) {
    if (!g_cb.story_invoke_and_pin) return false;
    ScopedFiberYield yield_guard;
    ScopedDisarm disarm;
    return g_cb.story_invoke_and_pin(hash, args, argc, pin_rva, out_holder, out_task);
}

uint32_t lo_title_image_size(void) { return g_cb.title_image_size; }
const char *lo_mod_dir(void) { return g_mod_dir.c_str(); }
const char *lo_data_dir(void) { return g_data_dir.c_str(); }
// "ACTION = Key" lines, empty for the built-in keys. Set once, before any script runs.
void lo_set_key_binds(const char *text) { g_key_binds = text ? text : ""; }
const char *lo_key_binds(void) { return g_key_binds.c_str(); }
const char *lo_built_dir(void) { return g_built_dir.c_str(); }
const char *lo_places_path(void) { return g_places_path.c_str(); }
const char *lo_state_path(void) { return g_state_path.c_str(); }
const char *lo_edition(void) { return g_edition.c_str(); }
bool lo_studio_pages_allowed(void) { return g_studio_pages_allowed.load(std::memory_order_acquire); }
bool lo_menu_open(void) { return g_cb.menu_open ? g_cb.menu_open() : false; }
bool lo_is_key_down(uint8_t vk) { return g_cb.is_key_down ? g_cb.is_key_down(vk) : false; }
uint32_t lo_mouse_buttons(void) { return g_cb.mouse_buttons ? g_cb.mouse_buttons() : 0; }
bool lo_is_window_focused(void) { return g_cb.is_window_focused ? g_cb.is_window_focused() : true; }
void *lo_current_fiber(void) {
    if (g_active_thread.load(std::memory_order_acquire) != current_thread_tag()) return nullptr;
    return reinterpret_cast<void *>(g_active_fiber.load(std::memory_order_relaxed));
}
bool lo_is_studio_main_fiber(void) {
    if (g_active_thread.load(std::memory_order_acquire) != current_thread_tag()) return false;
    return g_active_is_studio_main.load(std::memory_order_relaxed);
}
uint32_t lo_current_tid(void) { return static_cast<uint32_t>(syscall(SYS_gettid)); }
uint32_t lo_current_pid(void) { return static_cast<uint32_t>(getpid()); }

SIZE_T lo_virtual_query(const void *addr, MEMORY_BASIC_INFORMATION *out, SIZE_T len) {
    if (!out || len < sizeof(MEMORY_BASIC_INFORMATION)) return 0;
    ScopedDisarm disarm;
    memset(out, 0, sizeof(*out));
    const uintptr_t target = reinterpret_cast<uintptr_t>(addr);
    if (g_cb.virtual_query) {
        uintptr_t base = 0, alloc_base = 0;
        uint32_t alloc_prot = 0, state = 0, prot = 0, kind = 0;
        size_t region_size = 0;
        if (!g_cb.virtual_query(
                target, &base, &alloc_base, &alloc_prot, &region_size, &state, &prot, &kind)) {
            return 0;
        }
        out->BaseAddress = reinterpret_cast<void *>(base);
        out->AllocationBase = reinterpret_cast<void *>(alloc_base);
        out->AllocationProtect = alloc_prot;
        out->RegionSize = region_size;
        out->State = state;
        out->Protect = prot;
        out->Type = kind;
        return sizeof(MEMORY_BASIC_INFORMATION);
    }
    FILE *f = fopen("/proc/self/maps", "r");
    if (!f) return 0;
    char line[512];
    uintptr_t prev_end = 0;
    uintptr_t alloc_base = 0;
    SIZE_T result = 0;
    while (fgets(line, sizeof(line), f)) {
        unsigned long long lo = 0, hi = 0;
        char perms[8] = {};
        if (sscanf(line, "%llx-%llx %7s", &lo, &hi, perms) != 3) continue;
        if (lo != prev_end) alloc_base = static_cast<uintptr_t>(lo);
        prev_end = static_cast<uintptr_t>(hi);
        if (target >= lo && target < hi) {
            out->BaseAddress = reinterpret_cast<void *>(static_cast<uintptr_t>(lo));
            out->AllocationBase = reinterpret_cast<void *>(alloc_base);
            out->RegionSize = static_cast<SIZE_T>(hi - lo);
            out->State = MEM_COMMIT;
            DWORD prot = PAGE_NOACCESS;
            const bool r = perms[0] == 'r';
            const bool w = perms[1] == 'w';
            const bool x = perms[2] == 'x';
            if (x && w) prot = PAGE_EXECUTE_READWRITE;
            else if (x && r) prot = PAGE_EXECUTE_READ;
            else if (w && r) prot = PAGE_READWRITE;
            else if (r) prot = PAGE_READONLY;
            out->Protect = prot;
            out->AllocationProtect = prot;
            result = sizeof(MEMORY_BASIC_INFORMATION);
            break;
        }
    }
    fclose(f);
    return result;
}

BOOL lo_virtual_protect(void *addr, SIZE_T len, DWORD new_prot, DWORD *old_prot) {
    if (!addr || len == 0) return FALSE;
    ScopedDisarm disarm;
    if (old_prot) {
        MEMORY_BASIC_INFORMATION mi{};
        if (lo_virtual_query(addr, &mi, sizeof(mi))) *old_prot = mi.Protect;
        else *old_prot = PAGE_READWRITE;
    }
    int prot = PROT_NONE;
    if (new_prot == PAGE_READONLY) prot = PROT_READ;
    else if (new_prot == PAGE_READWRITE || new_prot == PAGE_WRITECOPY) prot = PROT_READ | PROT_WRITE;
    else if (new_prot == PAGE_EXECUTE_READ) prot = PROT_READ | PROT_EXEC;
    else if (new_prot == PAGE_EXECUTE_READWRITE || new_prot == PAGE_EXECUTE_WRITECOPY)
        prot = PROT_READ | PROT_WRITE | PROT_EXEC;
    const size_t page = static_cast<size_t>(sysconf(_SC_PAGESIZE));
    const uintptr_t start = reinterpret_cast<uintptr_t>(addr) & ~(page - 1);
    const uintptr_t end = (reinterpret_cast<uintptr_t>(addr) + len + page - 1) & ~(page - 1);
    return mprotect(reinterpret_cast<void *>(start), end - start, prot) == 0 ? TRUE : FALSE;
}

bool lo_ini_read_str(const char *path, const char *section, const char *key, const char *def,
                     char *out, size_t cap) {
    if (!out || cap == 0) return false;
    ScopedDisarm disarm;
    std::lock_guard<std::mutex> lock(g_ini_lock);
    std::string fallback = def ? def : "";
    auto copy_out = [&](const std::string &v) {
        const size_t n = std::min(v.size(), cap - 1);
        memcpy(out, v.data(), n);
        out[n] = '\0';
    };
    if (!path || !section || !key) {
        copy_out(fallback);
        return false;
    }
    std::ifstream in(path);
    if (!in) {
        copy_out(fallback);
        return false;
    }
    std::string line, cur_sec;
    while (std::getline(in, line)) {
        std::string t = trim_copy(line);
        if (t.empty() || t[0] == ';' || t[0] == '#') continue;
        if (t.front() == '[' && t.back() == ']') {
            cur_sec = trim_copy(t.substr(1, t.size() - 2));
            continue;
        }
        if (!ieq(cur_sec, section)) continue;
        const size_t eq = t.find('=');
        if (eq == std::string::npos) continue;
        if (ieq(trim_copy(t.substr(0, eq)), key)) {
            std::string val = trim_copy(t.substr(eq + 1));
            const size_t semi = val.find(';');
            if (semi != std::string::npos) val = trim_copy(val.substr(0, semi));
            copy_out(val);
            return true;
        }
    }
    copy_out(fallback);
    return false;
}

bool lo_ini_write_str(const char *path, const char *section, const char *key, const char *val) {
    if (!path || !section || !key) return false;
    ScopedDisarm disarm;
    std::lock_guard<std::mutex> lock(g_ini_lock);
    std::vector<std::string> lines;
    {
        std::ifstream in(path);
        std::string line;
        while (std::getline(in, line)) lines.push_back(line);
    }
    bool found_sec = false, updated = false;
    std::string cur_sec;
    size_t insert_at = lines.size();
    for (size_t i = 0; i < lines.size(); ++i) {
        std::string t = trim_copy(lines[i]);
        if (!t.empty() && t.front() == '[' && t.back() == ']') {
            if (found_sec && !updated) {
                insert_at = i;
                break;
            }
            cur_sec = trim_copy(t.substr(1, t.size() - 2));
            if (ieq(cur_sec, section)) {
                found_sec = true;
                insert_at = i + 1;
            }
            continue;
        }
        if (found_sec) {
            insert_at = i + 1;
            if (!t.empty() && t[0] != ';' && t[0] != '#') {
                const size_t eq = t.find('=');
                if (eq != std::string::npos && ieq(trim_copy(t.substr(0, eq)), key)) {
                    lines[i] = std::string(key) + " = " + (val ? val : "");
                    updated = true;
                    break;
                }
            }
        }
    }
    if (!updated) {
        if (!found_sec) {
            if (!lines.empty() && !trim_copy(lines.back()).empty()) lines.emplace_back("");
            lines.push_back(std::string("[") + section + "]");
            lines.push_back(std::string(key) + " = " + (val ? val : ""));
        } else {
            lines.insert(lines.begin() + static_cast<std::ptrdiff_t>(insert_at),
                         std::string(key) + " = " + (val ? val : ""));
        }
    }
    std::string tmp = std::string(path) + ".tmp";
    {
        std::ofstream out(tmp, std::ios::trunc);
        if (!out) return false;
        for (const auto &l : lines) out << l << '\n';
    }
    return rename(tmp.c_str(), path) == 0;
}

bool lo_file_exists_utf8(const char *path) {
    if (!path || !*path) return false;
    struct stat st{};
    return stat(path, &st) == 0;
}

bool lo_move_file_utf8(const char *src, const char *dst) {
    if (!src || !dst) return false;
    return rename(src, dst) == 0;
}

// ---- Detours, staged patches, pause menu ----------------------------------------------------
uint64_t lo_detour_install(
    uint64_t target,
    const uint8_t *expected,
    size_t expected_len,
    const void *detour,
    uintptr_t *out_original,
    uint32_t *out_status) {
    if (!g_cb.detour_install) {
        if (out_status) *out_status = 1;
        return 0;
    }
    ScopedDisarm disarm;
    return g_cb.detour_install(
        static_cast<uintptr_t>(target),
        expected,
        expected_len,
        reinterpret_cast<uintptr_t>(detour),
        out_original,
        out_status);
}

void lo_detour_remove(uint64_t handle) {
    if (!g_cb.detour_remove || handle == 0) return;
    ScopedDisarm disarm;
    g_cb.detour_remove(handle);
}

bool lo_detour_set_enabled(uint64_t handle, bool enabled) {
    if (!g_cb.detour_set_enabled || handle == 0) return false;
    ScopedDisarm disarm;
    return g_cb.detour_set_enabled(handle, enabled);
}

bool lo_stage_patch(
    uint64_t addr,
    const uint8_t *expected,
    size_t expected_len,
    const uint8_t *new_bytes,
    size_t new_len) {
    if (!g_cb.stage_patch) return false;
    ScopedDisarm disarm;
    return g_cb.stage_patch(
        static_cast<uintptr_t>(addr), expected, expected_len, new_bytes, new_len);
}

// ---- ViceHook Native / Script API -----------------------------------------------------------
void nativeInit(uint64_t hash) {
    g_native_hash = hash;
    g_native_argc = 0;
}

void nativePush64(uint64_t val) {
    if (g_native_argc < kMaxNativeArgs) {
        g_native_args[g_native_argc++] = val;
    }
}

uint64_t *nativeCall(void) {
    memset(g_native_ret, 0, sizeof(g_native_ret));
    const size_t argc = g_native_argc;
    g_native_argc = 0;
    bool ok = false;
    if (g_cb.native_invoke && g_native_hash != 0) {
        ScopedDisarm disarm;
        ok = g_cb.native_invoke(
            g_native_hash,
            g_native_args,
            argc,
            g_native_ret,
            kMaxNativeResults);
    }
    if (!ok) {
        GuardSlot *s = find_guard_slot(guard_tid());
        LoGuard *g = s ? s->scope.load(std::memory_order_acquire) : nullptr;
        if (g && g->armed) {
            g->armed = false;
            g->code = 0xC0000005u;
            g_last_code = g->code;
            siglongjmp(g->state, 1);
        }
    }
    return g_native_ret;
}

bool nativeExists(uint64_t hash) {
    if (!g_cb.native_exists) return false;
    ScopedDisarm disarm;
    return g_cb.native_exists(hash);
}

void scriptWait(DWORD ms) {
    if (!g_cb.fiber_wait) return;
    const uint32_t clamped = ms < 60000u ? ms : 60000u;
    ScopedFiberYield yield_guard;
    ScopedDisarm disarm;
    g_cb.fiber_wait(static_cast<double>(clamped));
}

void *getGameBase(void) { return reinterpret_cast<void *>(g_cb.title_base); }
uint32_t getGameVersion(void) { return g_cb.title_timestamp; }
uint32_t getHookVersion(void) { return 0x001D00u; }
void logLine(const char *utf8) { lo_log_line(2, utf8); }

void keyboardHandlerRegister(KeyboardHandler handler) {
    if (!handler) return;
    std::lock_guard<std::mutex> lock(g_kb_lock);
    if (std::find(g_kb_handlers.begin(), g_kb_handlers.end(), handler) == g_kb_handlers.end()) {
        g_kb_handlers.push_back(handler);
    }
}

void keyboardHandlerUnregister(KeyboardHandler handler) {
    std::lock_guard<std::mutex> lock(g_kb_lock);
    g_kb_handlers.erase(std::remove(g_kb_handlers.begin(), g_kb_handlers.end(), handler),
                        g_kb_handlers.end());
}

void lo_register_script(void (*entry)(void)) {
    if (!entry || !g_cb.fiber_spawn || g_fiber_count >= kMaxFibers) {
        g_group_spawn_failed = true;
        return;
    }
    const int idx = g_fiber_count;
    g_fibers[idx].entry = entry;
    g_fibers[idx].group = g_current_register_group;
    g_fibers[idx].is_studio_main =
        (g_current_register_group == 2 && !g_studio_main_assigned);
    if (g_fibers[idx].is_studio_main) g_studio_main_assigned = true;

    ScopedDisarm disarm;
    const uint64_t handle =
        g_cb.fiber_spawn(lo_fiber_trampoline, static_cast<uintptr_t>(idx));
    if (handle != 0) {
        g_fibers[idx].handle = handle;
        g_fiber_count++;
    } else {
        g_fibers[idx] = FiberSlot{};
        g_group_spawn_failed = true;
        lo_log_line(0, "leonida-outfitters: host refused to spawn script fiber");
    }
}

extern "C" void lo_register_group_fiber(void (*entry)(void), int group) {
    const int prev = g_current_register_group;
    g_current_register_group = group;
    lo_register_script(entry);
    g_current_register_group = prev;
}

void scriptRegister(HMODULE, void (*main)(void)) { lo_register_script(main); }
void scriptUnregister(HMODULE) {}

// ---- Native PengVIn UiKit implementation ----------------------------------------------------
uint32_t uiVersion(void) { return 0x010102u; }
const char *uiVersionString(void) { return "1.1.2-pengvin"; }

void uiFrame(void) {
    if (lo_is_studio_main_fiber() && g_cb.ui_frame_commit) {
        ScopedDisarm disarm;
        g_cb.ui_frame_commit();
    }
}

void uiDrawRect(float x, float y, float w, float h, uint32_t rgba) {
    if (g_cb.ui_draw_rect) g_cb.ui_draw_rect(x, y, w, h, 0.f, rgba);
}
void uiDrawRoundRect(float x, float y, float w, float h, float radius, uint32_t rgba) {
    if (g_cb.ui_draw_rect) g_cb.ui_draw_rect(x, y, w, h, radius, rgba);
}
void uiDrawRoundRectOutline(float x, float y, float w, float h, float radius, float thickness, uint32_t rgba) {
    if (g_cb.ui_draw_outline) g_cb.ui_draw_outline(x, y, w, h, radius, thickness, rgba);
}
void uiDrawGradient(float x, float y, float w, float h, float, uint32_t from, uint32_t to, float angleDegrees) {
    if (g_cb.ui_draw_gradient) g_cb.ui_draw_gradient(x, y, w, h, from, to, angleDegrees);
}
void uiDrawCircle(float cx, float cy, float radius, float thickness, uint32_t rgba) {
    if (g_cb.ui_draw_circle) g_cb.ui_draw_circle(cx, cy, radius, thickness, rgba);
}
void uiDrawLine(float x1, float y1, float x2, float y2, float thickness, uint32_t rgba) {
    if (g_cb.ui_draw_line) g_cb.ui_draw_line(x1, y1, x2, y2, thickness, rgba);
}
void uiDrawPolygon(const float *, int, uint32_t) {}
void uiDrawShadow(float x, float y, float w, float h, float radius, float, uint32_t rgba) {
    if (g_cb.ui_draw_rect) g_cb.ui_draw_rect(x, y, w, h, radius, rgba);
}
void uiDrawText(const char *utf8, float x, float y, float size, uint32_t rgba, int align) {
    if (g_cb.ui_draw_text && utf8) g_cb.ui_draw_text(utf8, x, y, size, rgba, align);
}
void uiDrawTextEx(const char *utf8, float x, float y, float size, uint32_t rgba, int align,
                  const char *, int, int, float maxWidth) {
    if (!g_cb.ui_draw_text || !utf8) return;
    const bool clip = maxWidth > 0.f && g_cb.ui_push_clip && g_cb.ui_pop_clip;
    if (clip) {
        const float cx = align == 1 ? (x - maxWidth * 0.5f) : (align == 2 ? (x - maxWidth) : x);
        g_cb.ui_push_clip(cx, 0.f, maxWidth, 1.f);
    }
    g_cb.ui_draw_text(utf8, x, y, size, rgba, align);
    if (clip) g_cb.ui_pop_clip();
}
void uiDrawTextOutline(const char *utf8, float x, float y, float size, float, uint32_t,
                       uint32_t fill, int align, const char *, int, int, int) {
    if (g_cb.ui_draw_text && utf8) g_cb.ui_draw_text(utf8, x, y, size, fill, align);
}
void uiPushTransform(float, float, float, float) {}
void uiPopTransform(void) {}
void uiPushClip(float x, float y, float w, float h, float) {
    if (g_cb.ui_push_clip) g_cb.ui_push_clip(x, y, w, h);
}
void uiPopClip(void) {
    if (g_cb.ui_pop_clip) g_cb.ui_pop_clip();
}
int uiCreateTexture(const char *utf8Path) {
    if (!g_cb.ui_create_texture || !utf8Path) return -1;
    ScopedDisarm disarm;
    return g_cb.ui_create_texture(utf8Path);
}
void uiFreeTexture(int texture) {
    if (g_cb.ui_free_texture) g_cb.ui_free_texture(texture);
}
void uiDrawImage(int texture, float x, float y, float w, float h, float opacity) {
    if (g_cb.ui_draw_image) g_cb.ui_draw_image(texture, x, y, w, h, opacity);
}
void uiDrawImageEx(int texture, float x, float y, float w, float h, float opacity, float) {
    if (g_cb.ui_draw_image) g_cb.ui_draw_image(texture, x, y, w, h, opacity);
}
float uiMeasureText(const char *utf8, float size, const char *, int, int) {
    if (!g_cb.ui_measure_text || !utf8) return 0.f;
    return g_cb.ui_measure_text(utf8, size);
}
BOOL uiLoadFont(const char *) { return FALSE; }
void uiGetOverlaySize(int *width, int *height) {
    int32_t w = 0, h = 0;
    if (g_cb.ui_get_size) g_cb.ui_get_size(&w, &h);
    if (width) *width = w;
    if (height) *height = h;
}
HWND uiOverlayWindow(void) {
    int32_t w = 0, h = 0;
    if (g_cb.ui_get_size) g_cb.ui_get_size(&w, &h);
    return (w > 0 && h > 0) ? reinterpret_cast<HWND>(uintptr_t(1)) : nullptr;
}
void uiBlockGameInput(uint32_t what) {
    if (g_cb.block_input) g_cb.block_input(what);
}
void uiBlockGameKey(int vk) {
    if (g_cb.block_key && vk >= 0 && vk <= 255) g_cb.block_key(static_cast<uint8_t>(vk));
}
void uiBlockGamePad(uint32_t buttons) {
    if (g_cb.block_input && buttons != 0) g_cb.block_input(4u);  // BLOCK_ALL_PAD
}
int uiKeyDown(int vk) {
    if (!lo_is_window_focused()) return 0;
    if (vk < 0 || vk > 255) return 0;
    return lo_is_key_down(static_cast<uint8_t>(vk)) ? 1 : 0;
}
BOOL uiGetPadState(UiPadState *out) {
    if (!out || !g_cb.pad_state) return FALSE;
    lo_pad_state_t p{};
    if (!g_cb.pad_state(&p)) return FALSE;
    out->buttons = p.buttons;
    out->leftTrigger = p.left_trigger;
    out->rightTrigger = p.right_trigger;
    out->lx = p.lx;
    out->ly = p.ly;
    out->rx = p.rx;
    out->ry = p.ry;
    return TRUE;
}
int uiGetPadKind(void) { return g_cb.pad_kind ? g_cb.pad_kind() : 0; }

int uiMenuRegister(const char *name, uint32_t flags) {
    if (!name || !*name) return 0;
    std::lock_guard<std::mutex> lock(g_menu_lock);
    for (auto &m : g_menus) {
        if (m.name == name) {
            m.flags = flags;
            return m.id;
        }
    }
    const int id = static_cast<int>(g_menus.size()) + 1;
    g_menus.push_back({id, name, flags, UI_MENU_CLOSED});
    return id;
}

int uiMenuOpen(int id) {
    std::lock_guard<std::mutex> lock(g_menu_lock);
    for (auto &m : g_menus) {
        if (m.id == id) {
            m.state = UI_MENU_ACTIVE;
            return 1;
        }
    }
    return 0;
}

void uiMenuClose(int id) {
    std::lock_guard<std::mutex> lock(g_menu_lock);
    for (auto &m : g_menus) {
        if (m.id == id) m.state = UI_MENU_CLOSED;
    }
}

int uiMenuState(int id) {
    std::lock_guard<std::mutex> lock(g_menu_lock);
    for (const auto &m : g_menus) {
        if (m.id == id) return m.state;
    }
    return UI_MENU_CLOSED;
}

int uiScreenOwner(char *name, int size) {
    std::lock_guard<std::mutex> lock(g_menu_lock);
    for (const auto &m : g_menus) {
        if (m.state == UI_MENU_ACTIVE) {
            if (name && size > 0) snprintf(name, static_cast<size_t>(size), "%s", m.name.c_str());
            return m.id;
        }
    }
    return 0;
}

int uiMenuNotice(int, char *, int) { return 0; }

// ---- Lifecycle ------------------------------------------------------------------------------
bool lo_runtime_init(const lo_host_callbacks_t *cb) {
    if (!cb || !cb->fiber_spawn || !cb->fiber_wait) return false;
    g_cb = *cb;
    g_mod_dir = cb->mod_dir ? cb->mod_dir : "";
    g_data_dir = cb->data_dir ? cb->data_dir : "";
    g_built_dir = cb->built_dir ? cb->built_dir : "";
    g_places_path = cb->places_path ? cb->places_path : "";
    g_state_path = cb->state_path ? cb->state_path : "";
    g_edition = cb->edition ? cb->edition : "";
    g_title_lo = cb->title_base;
    g_title_hi = cb->title_base + static_cast<uintptr_t>(cb->title_image_size);
    if (!g_wo_running && !g_studio_running) {
        g_fiber_count = 0;
        g_studio_main_assigned = false;
    }
    install_signal_guard();
    g_runtime_ready = true;
    return true;
}

bool lo_worldoutfits_start(void) {
    if (!g_runtime_ready || g_wo_running) return false;
    g_current_register_group = 1;
    g_group_spawn_failed = false;
    const int before = g_fiber_count;
    lo_worldoutfits_register_scripts();
    g_current_register_group = 0;
    if (g_group_spawn_failed || g_fiber_count == before) {
        cancel_fiber_group(1);
        return false;
    }
    g_wo_running = true;
    return true;
}

void lo_worldoutfits_stop(void) {
    if (!g_wo_running) return;
    cancel_fiber_group(1);
    g_wo_running = false;
}

bool lo_studio_start(bool enable_pages) {
    if (!g_runtime_ready || g_studio_running) return false;
    g_studio_pages_allowed.store(enable_pages, std::memory_order_release);
    if (enable_pages) {
        g_pause_row_active = lo_pause_row_install();
    }
    g_current_register_group = 2;
    g_studio_main_assigned = false;
    g_group_spawn_failed = false;
    const int before = g_fiber_count;
    lo_studio_register_scripts();
    g_current_register_group = 0;
    if (g_group_spawn_failed || g_fiber_count == before) {
        cancel_fiber_group(2);
        if (g_pause_row_active) {
            lo_pause_row_remove();
            g_pause_row_active = false;
        }
        g_studio_pages_allowed.store(false, std::memory_order_release);
        return false;
    }
    g_studio_running = true;
    return true;
}

void lo_studio_stop(void) {
    if (!g_studio_running) return;
    cancel_fiber_group(2);
    lo_studio_on_shutdown();
    if (g_pause_row_active) {
        lo_pause_row_remove();
        g_pause_row_active = false;
    }
    g_studio_pages_allowed.store(false, std::memory_order_release);
    g_studio_running = false;
}

void lo_studio_on_key(uint8_t vk, bool down) {
    std::vector<KeyboardHandler> copy;
    {
        std::lock_guard<std::mutex> lock(g_kb_lock);
        copy = g_kb_handlers;
    }
    for (auto fn : copy) {
        if (fn) fn(vk, 0, 0, FALSE, FALSE, FALSE, down ? FALSE : TRUE);
    }
}

void lo_studio_trigger_choicebox(void) {
    if (g_studio_running && g_studio_pages_allowed.load(std::memory_order_acquire)) {
        lo_studio_request_choicebox();
    }
}

bool lo_studio_is_open(void) {
    return g_studio_running && lo_studio_any_open();
}

void lo_env_set(const char *name, const char *val) {
    if (!name || !*name) return;
    std::lock_guard<std::mutex> lock(g_env_lock);
    if (!val) {
        g_env_store.erase(name);
    } else {
        g_env_store[name] = val;
    }
}

size_t lo_env_get(const char *name, char *out, size_t cap) {
    if (!name || !*name || !out || cap == 0) return 0;
    std::lock_guard<std::mutex> lock(g_env_lock);
    auto it = g_env_store.find(name);
    if (it == g_env_store.end()) {
        out[0] = '\0';
        return 0;
    }
    const std::string &v = it->second;
    if (v.size() >= cap) {
        out[0] = '\0';
        return v.size() + 1;
    }
    memcpy(out, v.data(), v.size() + 1);
    return v.size();
}

void lo_ensure_fault_guard(void) {
    install_signal_guard();
}

int lo_empty_award_links(uint8_t *root) {
    if (!root) return 0;
    volatile int emptied = 0;
    LO_TRY {
        uint8_t *awards = *reinterpret_cast<uint8_t **>(root + 0x18);
        const uint16_t count = *reinterpret_cast<uint16_t *>(root + 0x20);
        for (uint32_t a = 0; awards && a < count; ++a) {
            uint8_t *award = awards + static_cast<size_t>(a) * 0x70;
            uint8_t *rows = *reinterpret_cast<uint8_t **>(award + 0x20);
            const uint16_t n = *reinterpret_cast<uint16_t *>(award + 0x28);
            for (uint32_t i = 0; rows && i < n; ++i) {
                uint32_t *links = reinterpret_cast<uint32_t *>(rows + static_cast<size_t>(i) * 0x30 + 0x24);
                if (*links != 0) {
                    *links = 0;
                    emptied = emptied + 1;
                }
            }
        }
    } LO_EXCEPT {
        emptied = -1;
    } LO_END_TRY;
    return emptied;
}

int lo_fill_unlock_page(uint8_t *table, uint8_t page, uint8_t *ids, uint8_t *flags) {
    if (!table || !ids || !flags) return -1;
    constexpr uint32_t kUnlockPage = 15000;
    volatile int result = -1;
    LO_TRY {
        const uint32_t size = *reinterpret_cast<uint32_t *>(table);
        uint8_t *e = *reinterpret_cast<uint8_t **>(table + 8);
        const uint32_t from = static_cast<uint32_t>(page) * kUnlockPage;
        uint32_t saved = 0, n = 0;
        bool ok = true;
        for (uint32_t i = 0; e && i < size; ++i, e += 0x10) {
            const uint32_t id = *reinterpret_cast<uint32_t *>(e);
            if (!id) continue;
            uint8_t *flag_ptr = *reinterpret_cast<uint8_t **>(e + 8);
            if (!flag_ptr) {
                ok = false;
                break;
            }
            const uint8_t flag = *flag_ptr;
            if (flag & 0x80) continue;
            if (saved >= from && n < kUnlockPage) {
                memcpy(ids + static_cast<size_t>(n) * 4, &id, sizeof(id));
                flags[n++] = flag;
            }
            ++saved;
        }
        if (ok) {
            memcpy(ids + static_cast<size_t>(kUnlockPage) * 4, &n, sizeof(n));
            memcpy(flags + static_cast<size_t>(kUnlockPage), &n, sizeof(n));
            result = static_cast<int>(saved);
        }
    } LO_EXCEPT {
        result = -1;
    } LO_END_TRY;
    return result;
}

}  // extern "C"
