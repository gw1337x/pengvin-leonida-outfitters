//! ABI v1.8 read-only archive overlays and the five `wsarchives` title hooks:
//! 1. Archive signature check bypass (`RVA 0x8EC200`, `sete dl` -> `xor dl, dl; nop`)
//! 2. Add-on pack group runner (`RVA 0x2756D90`) — runs `GROUP_STARTUP` + `GROUP_DEFAULT` on
//!    `wardrobe000` immediately before `story000` runs `GROUP_DEFAULT` (once per boot).
//! 3. Item-database catalog keep-active (`RVA 0x58A5DF0`) — refuses `story000`'s overwrite of an
//!    active `wardrobe000` catalog.
//! 4. Award binder (`RVA 0x1EB6880`) — clears duplicate modifier links before binding so payouts
//!    stay stock even with two item-database copies.
//! 5. Unlock save writer (`RVA 0x2B26290`) — skips `0x80` transient entries and packs active
//!    unlocks across the 4 save pages of 15,000 (up to 60,000 saved unlocks) so large tables
//!    exceeding 60,000 total entries do not waste save slots on transient items.

use std::panic::catch_unwind;
use std::sync::OnceLock;
use std::sync::atomic::{AtomicBool, AtomicU32, AtomicU64, AtomicUsize, Ordering};

use pengvin_mod::detours::{DetourDesc, HOOK_OK};
use pengvin_mod::{Host, LogLevel};

use crate::pack::BuiltPack;

pub const TITLE_BUILD_1_0_2_1_TIMESTAMP: u32 = 1_794_606_036;
pub const TITLE_BUILD_1_0_2_1_IMAGE_SIZE: u32 = 0x0B06_D000;

const RVA_SIG_CHECK: usize = 0x008E_C200;
const SIG_CHECK_ORIG: [u8; 9] = [0x8A, 0x42, 0x08, 0xA8, 0x01, 0x0F, 0x94, 0xC2, 0xE9];
const SIG_CHECK_OFF: [u8; 9] = [0x8A, 0x42, 0x08, 0xA8, 0x01, 0x30, 0xD2, 0x90, 0xE9];
const SIG_PATCH_EXPECTED: [u8; 3] = [0x0F, 0x94, 0xC2];
const SIG_PATCH_NEW: [u8; 3] = [0x30, 0xD2, 0x90];

const RVA_RUN_GROUP: usize = 0x0275_6D90;
// Exact 7-byte instruction boundary (`push rsi; push rdi; push rbx; sub rsp, 0x20`) for
// PengVIn's chained detour relocator; the following instruction (`48 8B 05 disp32`) is RIP-relative.
const RUN_GROUP_HEAD: [u8; 7] = [0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x20];

const RVA_SET_CATALOG: usize = 0x058A_5DF0;
const SET_CATALOG_HEAD: [u8; 14] = [
    0x41, 0x57, 0x41, 0x56, 0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0x02,
];

const RVA_BIND_AWARDS: usize = 0x01EB_6880;
const BIND_AWARDS_HEAD: [u8; 19] = [
    0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57, 0x55, 0x53, 0x48, 0x81, 0xEC, 0xA8,
    0x00, 0x00, 0x00,
];

const RVA_SAVE_UNLOCKS: usize = 0x02B2_6290;
const SAVE_UNLOCKS_HEAD: [u8; 12] = [
    0x41, 0x57, 0x41, 0x56, 0x41, 0x54, 0x56, 0x57, 0x55, 0x53, 0x31, 0xF6,
];
const UNLOCK_PAGE_CAPACITY: u32 = 15_000;
const UNLOCK_PAGES: u32 = 4;

unsafe extern "C" {
    fn lo_ensure_fault_guard();
    fn lo_empty_award_links(root: *mut u8) -> i32;
    fn lo_fill_unlock_page(table: *mut u8, page: u8, ids: *mut u8, flags: *mut u8) -> i32;
}

const PACK_STORY000: u32 = 0x5B5E_EFFE;
const PACK_WARDROBE000: u32 = 0xCCFC_931A;
const GROUP_STARTUP: u32 = 0x5BF6_578F;
const GROUP_DEFAULT: u32 = 0x22AD_50C6;

const PREFIX_OURS: &str = "wardrobe000:/data/itemdatabase/";
const PREFIX_GAME: &str = "story000:/data/itemdatabase/";

static ARCHIVE_HOST: OnceLock<Host> = OnceLock::new();
static ORIG_RUN_GROUP: AtomicUsize = AtomicUsize::new(0);
static ORIG_SET_CATALOG: AtomicUsize = AtomicUsize::new(0);
static ORIG_BIND_AWARDS: AtomicUsize = AtomicUsize::new(0);
static ORIG_SAVE_UNLOCKS: AtomicUsize = AtomicUsize::new(0);
static ADDON_RAN: AtomicBool = AtomicBool::new(false);
static GROUP_LOGS: AtomicU32 = AtomicU32::new(0);
static UNLOCK_LOGS: AtomicU32 = AtomicU32::new(0);

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum SigCheckState {
    NeedsPatch,
    AlreadyOff,
    Unknown,
}

pub fn classify_sig_check_bytes(bytes: &[u8; 9]) -> SigCheckState {
    if bytes == &SIG_CHECK_ORIG {
        SigCheckState::NeedsPatch
    } else if bytes == &SIG_CHECK_OFF {
        SigCheckState::AlreadyOff
    } else {
        SigCheckState::Unknown
    }
}

pub fn should_trigger_wardrobe_groups(pack: u32, group: u32) -> bool {
    pack == PACK_STORY000 && group == GROUP_DEFAULT
}

pub fn should_refuse_catalog_overwrite(
    take_away: bool,
    slot_file_nonzero: bool,
    load_file_nonzero: bool,
    active_path: &str,
    next_path: &str,
) -> bool {
    if take_away || !slot_file_nonzero || !load_file_nonzero {
        return false;
    }
    let Some(active_tail) = active_path.strip_prefix(PREFIX_OURS) else {
        return false;
    };
    let Some(next_tail) = next_path.strip_prefix(PREFIX_GAME) else {
        return false;
    };
    !active_tail.is_empty() && active_tail == next_tail
}

fn read_cstr(host: &Host, addr: usize, max_len: usize) -> Option<String> {
    if addr < 0x10000 || max_len == 0 {
        return None;
    }
    let mut buf = vec![0u8; max_len];
    // Read in small safe chunks or full buffer; guarded memory read fails cleanly if unreadable.
    if !host.memory().read(addr, &mut buf) {
        return None;
    }
    let end = buf.iter().position(|&b| b == 0).unwrap_or(buf.len());
    std::str::from_utf8(&buf[..end]).ok().map(|s| s.to_owned())
}

fn read_u8(host: &Host, addr: usize) -> Option<u8> {
    let mut b = [0u8; 1];
    host.memory().read(addr, &mut b).then_some(b[0])
}

fn read_u16(host: &Host, addr: usize) -> Option<u16> {
    let mut b = [0u8; 2];
    host.memory().read(addr, &mut b).then(|| u16::from_le_bytes(b))
}

fn read_u32(host: &Host, addr: usize) -> Option<u32> {
    let mut b = [0u8; 4];
    host.memory().read(addr, &mut b).then(|| u32::from_le_bytes(b))
}

fn read_u64(host: &Host, addr: usize) -> Option<u64> {
    let mut b = [0u8; 8];
    host.memory().read(addr, &mut b).then(|| u64::from_le_bytes(b))
}

fn log_pack_state(host: &Host, mgr: u64, when: &str) {
    let Some(cnt) = read_u32(host, (mgr as usize).wrapping_add(0xC)) else {
        host.log(LogLevel::Warn, &format!("packs: wardrobe000 {when}: pack list not readable"));
        return;
    };
    let Some(arr) = read_u64(host, (mgr as usize).wrapping_add(0x10)) else {
        host.log(LogLevel::Warn, &format!("packs: wardrobe000 {when}: pack array not readable"));
        return;
    };
    for i in 0..cnt.min(64) {
        let entry = (arr as usize).wrapping_add((i as usize) * 0x200);
        let Some(hash) = read_u32(host, entry.wrapping_add(0x140)) else {
            break;
        };
        if hash != PACK_WARDROBE000 {
            continue;
        }
        let flags = read_u8(host, entry.wrapping_add(0x1F8)).unwrap_or(0);
        let state = read_u32(host, entry.wrapping_add(0x1E0)).unwrap_or(0);
        let applied = read_u16(host, entry.wrapping_add(0x1F0)).unwrap_or(0);
        host.log(
            LogLevel::Info,
            &format!("packs: wardrobe000 {when}: flags {flags:02X} state {state} applied {applied}"),
        );
        return;
    }
    host.log(LogLevel::Info, &format!("packs: wardrobe000 {when}: not in the pack list"));
}

type RunGroupFn = unsafe extern "win64" fn(u64, u32, *mut u32) -> u8;
type SetCatalogFn = unsafe extern "win64" fn(*mut u8, *mut u8) -> u8;
type BindAwardsFn = unsafe extern "win64" fn(*mut u8);
type SaveUnlocksFn = unsafe extern "win64" fn(*mut u8, u8, *mut u8, *mut u8);

unsafe extern "win64" fn hk_run_group(mgr: u64, pack: u32, group: *mut u32) -> u8 {
    let orig_addr = ORIG_RUN_GROUP.load(Ordering::Acquire);
    if orig_addr == 0 {
        return 0;
    }
    let _ = catch_unwind(|| {
        let Some(host) = ARCHIVE_HOST.get() else {
            return;
        };
        let g = if !group.is_null() {
            read_u32(host, group as usize).unwrap_or(0)
        } else {
            0
        };
        if should_trigger_wardrobe_groups(pack, g)
            && ADDON_RAN
                .compare_exchange(false, true, Ordering::AcqRel, Ordering::Acquire)
                .is_ok()
        {
            log_pack_state(host, mgr, "before");
            let mut startup = GROUP_STARTUP;
            let startup_args = [mgr, u64::from(PACK_WARDROBE000), (&raw mut startup) as u64];
            let res_s = unsafe { host.memory().call_win64(orig_addr, &startup_args) };
            match res_s {
                Ok(rax) => host.log(
                    LogLevel::Info,
                    &format!(
                        "packs: before story000 GROUP_DEFAULT: ran GROUP_STARTUP on wardrobe000 = {}",
                        if (rax & 0xFF) != 0 { "pack found" } else { "pack not found" }
                    ),
                ),
                Err(sig) => host.log(
                    LogLevel::Error,
                    &format!("packs: GROUP_STARTUP on wardrobe000 faulted (signal {sig:?})"),
                ),
            }
            log_pack_state(host, mgr, "after STARTUP");

            let mut def = GROUP_DEFAULT;
            let def_args = [mgr, u64::from(PACK_WARDROBE000), (&raw mut def) as u64];
            let res_d = unsafe { host.memory().call_win64(orig_addr, &def_args) };
            match res_d {
                Ok(rax) => host.log(
                    LogLevel::Info,
                    &format!(
                        "packs: before story000 GROUP_DEFAULT: ran GROUP_DEFAULT on wardrobe000 = {}",
                        if (rax & 0xFF) != 0 { "pack found" } else { "pack not found" }
                    ),
                ),
                Err(sig) => host.log(
                    LogLevel::Error,
                    &format!("packs: GROUP_DEFAULT on wardrobe000 faulted (signal {sig:?})"),
                ),
            }
            log_pack_state(host, mgr, "after DEFAULT");
        }
    });

    let orig: RunGroupFn = unsafe { std::mem::transmute(orig_addr) };
    let r = unsafe { orig(mgr, pack, group) };

    let _ = catch_unwind(|| {
        if let Some(host) = ARCHIVE_HOST.get() {
            let g = if !group.is_null() {
                read_u32(host, group as usize).unwrap_or(0)
            } else {
                0
            };
            let ours = pack == PACK_WARDROBE000 || pack == PACK_STORY000;
            let count = GROUP_LOGS.load(Ordering::Relaxed);
            if count < 80 || (ours && count < 400) {
                GROUP_LOGS.fetch_add(1, Ordering::Relaxed);
                host.log(
                    LogLevel::Debug,
                    &format!("packs: run group {g:08X} on pack {pack:08X} = {}", u8::from(r != 0)),
                );
            }
        }
    });
    r
}

unsafe extern "win64" fn hk_set_catalog(slot: *mut u8, load: *mut u8) -> u8 {
    let orig_addr = ORIG_SET_CATALOG.load(Ordering::Acquire);
    if orig_addr == 0 {
        return 0;
    }
    let refused = catch_unwind(|| -> bool {
        let Some(host) = ARCHIVE_HOST.get() else {
            return false;
        };
        if slot.is_null() || load.is_null() {
            return false;
        }
        let mem = host.memory();
        let slot_addr = slot as usize;
        let load_addr = load as usize;
        let mut flags = [0u8; 2];
        if !mem.read(load_addr.wrapping_add(0xC24), &mut flags) {
            return false;
        }
        let take_away = (flags[0] & 1) != 0 || flags[1] != 0;
        let slot_file = read_u64(host, slot_addr.wrapping_add(0xC50)).unwrap_or(0);
        let load_file = read_u64(host, load_addr).unwrap_or(0);
        let Some(active) = read_cstr(host, slot_addr.wrapping_add(0x42), 128) else {
            return false;
        };
        let Some(next) = read_cstr(host, load_addr.wrapping_add(0x22), 128) else {
            return false;
        };
        if should_refuse_catalog_overwrite(take_away, slot_file != 0, load_file != 0, &active, &next)
        {
            host.log(LogLevel::Info, &format!("catalogs: kept {active}, refused {next}"));
            return true;
        }
        false
    })
    .unwrap_or(false);

    if refused {
        return 1;
    }

    let orig: SetCatalogFn = unsafe { std::mem::transmute(orig_addr) };
    unsafe { orig(slot, load) }
}

unsafe extern "win64" fn hk_bind_awards(root: *mut u8) {
    let orig_addr = ORIG_BIND_AWARDS.load(Ordering::Acquire);
    if orig_addr == 0 {
        return;
    }
    let emptied = if root.is_null() {
        0
    } else {
        unsafe { lo_empty_award_links(root) }
    };
    let orig: BindAwardsFn = unsafe { std::mem::transmute(orig_addr) };
    unsafe { orig(root) };
    let _ = catch_unwind(|| {
        if let Some(host) = ARCHIVE_HOST.get() {
            if emptied < 0 {
                host.log(LogLevel::Warn, "payouts: the award lists could not be read");
            } else {
                host.log(
                    LogLevel::Info,
                    &format!("payouts: modifiers linked, {emptied} list(s) emptied first"),
                );
            }
        }
    });
}

unsafe extern "win64" fn hk_save_unlocks(
    table: *mut u8,
    page: u8,
    ids: *mut u8,
    flags: *mut u8,
) {
    let orig_addr = ORIG_SAVE_UNLOCKS.load(Ordering::Acquire);
    let saved = if table.is_null() || ids.is_null() || flags.is_null() {
        -1
    } else {
        unsafe { lo_fill_unlock_page(table, page, ids, flags) }
    };
    if saved < 0 {
        if orig_addr != 0 {
            let orig: SaveUnlocksFn = unsafe { std::mem::transmute(orig_addr) };
            unsafe { orig(table, page, ids, flags) };
        }
        let _ = catch_unwind(|| {
            if let Some(host) = ARCHIVE_HOST.get() {
                host.log(
                    LogLevel::Warn,
                    &format!(
                        "unlocks: page {page}: the table could not be read, saved the title's way"
                    ),
                );
            }
        });
        return;
    }
    let _ = catch_unwind(|| {
        if page == 0
            && let Some(host) = ARCHIVE_HOST.get()
            && UNLOCK_LOGS.fetch_add(1, Ordering::Relaxed) < 20
        {
            let cap = UNLOCK_PAGE_CAPACITY * UNLOCK_PAGES;
            let over = if (saved as u32) > cap { ": TOO MANY" } else { "" };
            host.log(
                LogLevel::Info,
                &format!("unlocks: {saved} to save, room for {cap}{over}"),
            );
        }
    });
}

pub trait ArchiveHost {
    fn title_base(&self) -> usize;
    fn title_image_size(&self) -> u32;
    fn title_timestamp(&self) -> u32;
    fn log(&self, level: LogLevel, msg: &str);
    fn read_mem(&self, addr: usize, out: &mut [u8]) -> bool;
    fn overlay_file(&self, target: &str, source: &str) -> Option<u64>;
    fn remove_overlay(&self, handle: u64) -> bool;
    fn stage_patch(&self, addr: usize, expected: &[u8], new_bytes: &[u8]) -> bool;
    fn bind_runtime_host(&self);
    fn install_detour(
        &self,
        target: usize,
        expected: &[u8],
        detour: usize,
        out_original: *mut usize,
    ) -> Result<u64, u32>;
    fn remove_detour(&self, handle: u64);
}

impl ArchiveHost for Host {
    fn title_base(&self) -> usize {
        Host::title_base(self)
    }
    fn title_image_size(&self) -> u32 {
        Host::title_image_size(self)
    }
    fn title_timestamp(&self) -> u32 {
        Host::title_timestamp(self)
    }
    fn log(&self, level: LogLevel, msg: &str) {
        Host::log(self, level, msg);
    }
    fn read_mem(&self, addr: usize, out: &mut [u8]) -> bool {
        self.memory().read(addr, out)
    }
    fn overlay_file(&self, target: &str, source: &str) -> Option<u64> {
        self.files().overlay(target, source)
    }
    fn remove_overlay(&self, handle: u64) -> bool {
        self.files().remove(handle)
    }
    fn stage_patch(&self, addr: usize, expected: &[u8], new_bytes: &[u8]) -> bool {
        unsafe { self.hooks().stage_patch(addr, expected, new_bytes) }
    }
    fn bind_runtime_host(&self) {
        let _ = ARCHIVE_HOST.set(*self);
    }
    fn install_detour(
        &self,
        target: usize,
        expected: &[u8],
        detour: usize,
        out_original: *mut usize,
    ) -> Result<u64, u32> {
        let mut handle = 0u64;
        let desc = DetourDesc {
            size: DetourDesc::SIZE_V1_6,
            flags: 0,
            target,
            expected: expected.as_ptr(),
            expected_len: expected.len(),
            detour,
            out_original,
        };
        let st = unsafe { (self.raw().detours.install)(self.raw().detours.ctx, &desc, &mut handle) };
        if st == HOOK_OK { Ok(handle) } else { Err(st) }
    }
    fn remove_detour(&self, handle: u64) {
        unsafe { (self.raw().detours.remove)(self.raw().detours.ctx, handle) };
    }
}

pub struct ActiveArchives {
    overlay_handles: Vec<u64>,
    run_group_handle: AtomicU64,
    set_catalog_handle: AtomicU64,
    bind_awards_handle: AtomicU64,
    save_unlocks_handle: AtomicU64,
}

impl ActiveArchives {
    /// Installs ABI 1.8 file/folder overlays and the 5 archive hooks (4 detours + signature patch)
    /// on title build 1.0.2.1. Rolls back all overlays and hooks cleanly on any failure.
    pub fn install(host: &Host, pack: &BuiltPack) -> Result<Self, String> {
        Self::install_with(host, pack)
    }

    pub fn install_with<H: ArchiveHost>(host: &H, pack: &BuiltPack) -> Result<Self, String> {
        if host.title_timestamp() != TITLE_BUILD_1_0_2_1_TIMESTAMP
            || host.title_image_size() < TITLE_BUILD_1_0_2_1_IMAGE_SIZE
        {
            return Err(format!(
                "unsupported title build (timestamp {} / size 0x{:X}; expected {} / 0x{:X})",
                host.title_timestamp(),
                host.title_image_size(),
                TITLE_BUILD_1_0_2_1_TIMESTAMP,
                TITLE_BUILD_1_0_2_1_IMAGE_SIZE
            ));
        }

        let base = host.title_base();
        if base == 0 {
            return Err("title base address is 0".to_owned());
        }

        // 1. Verify signature check bytes BEFORE overlaying unsigned RPFs.
        let sig_addr = base + RVA_SIG_CHECK;
        let mut sig_bytes = [0u8; 9];
        if !host.read_mem(sig_addr, &mut sig_bytes) {
            return Err(format!("could not read archive signature check at 0x{sig_addr:X}"));
        }
        let sig_state = classify_sig_check_bytes(&sig_bytes);
        if sig_state == SigCheckState::Unknown {
            return Err(format!(
                "archive signature check bytes differ at +0x{RVA_SIG_CHECK:X}: refusing to overlay rebuilt archives"
            ));
        }

        // 2. Register ABI 1.8 read-only file/folder overlays (atomic rollback on any conflict).
        let mut overlay_handles = Vec::with_capacity(pack.overlays.len());
        for entry in &pack.overlays {
            let src_str = entry.source.to_string_lossy();
            let Some(handle) = host.overlay_file(&entry.target, &src_str) else {
                for &prev in overlay_handles.iter().rev() {
                    let _ = host.remove_overlay(prev);
                }
                return Err(format!(
                    "ABI 1.8 overlay failed for '{}' <- '{}' (another mod may already overlay it)",
                    entry.target, src_str
                ));
            };
            host.log(
                LogLevel::Info,
                &format!(
                    "archives: overlaid {} ({})",
                    entry.target,
                    if entry.is_dir { "dir" } else { "file" }
                ),
            );
            overlay_handles.push(handle);
        }

        let rollback_overlays = |handles: &[u64]| {
            for &prev in handles.iter().rev() {
                let _ = host.remove_overlay(prev);
            }
        };

        // 3. Install ABI 1.6 chained detours BEFORE staging the signature patch so any detour
        // failure leaves no staged patch behind.
        host.bind_runtime_host();
        unsafe { lo_ensure_fault_guard() };
        ADDON_RAN.store(false, Ordering::Release);
        GROUP_LOGS.store(0, Ordering::Relaxed);
        UNLOCK_LOGS.store(0, Ordering::Relaxed);

        let run_handle = match host.install_detour(
            base + RVA_RUN_GROUP,
            &RUN_GROUP_HEAD,
            hk_run_group as *const () as usize,
            ORIG_RUN_GROUP.as_ptr(),
        ) {
            Ok(h) => h,
            Err(st) => {
                rollback_overlays(&overlay_handles);
                return Err(format!("group runner detour install failed (status {st})"));
            }
        };
        host.log(LogLevel::Info, "packs: group runner detour installed (ABI 1.6 chain)");

        let cat_handle = match host.install_detour(
            base + RVA_SET_CATALOG,
            &SET_CATALOG_HEAD,
            hk_set_catalog as *const () as usize,
            ORIG_SET_CATALOG.as_ptr(),
        ) {
            Ok(h) => h,
            Err(st) => {
                host.remove_detour(run_handle);
                rollback_overlays(&overlay_handles);
                return Err(format!("catalog set-active detour install failed (status {st})"));
            }
        };
        host.log(LogLevel::Info, "catalogs: set-active detour installed (ABI 1.6 chain)");

        let bind_handle = match host.install_detour(
            base + RVA_BIND_AWARDS,
            &BIND_AWARDS_HEAD,
            hk_bind_awards as *const () as usize,
            ORIG_BIND_AWARDS.as_ptr(),
        ) {
            Ok(h) => h,
            Err(st) => {
                host.remove_detour(cat_handle);
                host.remove_detour(run_handle);
                rollback_overlays(&overlay_handles);
                return Err(format!("payouts binder detour install failed (status {st})"));
            }
        };
        host.log(LogLevel::Info, "payouts: binder detour installed (ABI 1.6 chain)");

        let unlocks_handle = match host.install_detour(
            base + RVA_SAVE_UNLOCKS,
            &SAVE_UNLOCKS_HEAD,
            hk_save_unlocks as *const () as usize,
            ORIG_SAVE_UNLOCKS.as_ptr(),
        ) {
            Ok(h) => h,
            Err(st) => {
                host.remove_detour(bind_handle);
                host.remove_detour(cat_handle);
                host.remove_detour(run_handle);
                rollback_overlays(&overlay_handles);
                return Err(format!("unlocks save writer detour install failed (status {st})"));
            }
        };
        host.log(LogLevel::Info, "unlocks: save writer detour installed (ABI 1.6 chain)");

        // 4. Patch signature check last (irreversible stage_patch) only once all overlays and
        // detours succeeded.
        match sig_state {
            SigCheckState::AlreadyOff => {
                host.log(LogLevel::Info, "archives: signature check already off");
            }
            SigCheckState::NeedsPatch => {
                if !host.stage_patch(sig_addr + 5, &SIG_PATCH_EXPECTED, &SIG_PATCH_NEW) {
                    host.remove_detour(unlocks_handle);
                    host.remove_detour(bind_handle);
                    host.remove_detour(cat_handle);
                    host.remove_detour(run_handle);
                    rollback_overlays(&overlay_handles);
                    return Err("stage_patch failed for archive signature check".to_owned());
                }
                host.log(
                    LogLevel::Info,
                    &format!("archives: signature check patched off at +0x{RVA_SIG_CHECK:X}"),
                );
            }
            SigCheckState::Unknown => unreachable!(),
        }

        Ok(Self {
            overlay_handles,
            run_group_handle: AtomicU64::new(run_handle),
            set_catalog_handle: AtomicU64::new(cat_handle),
            bind_awards_handle: AtomicU64::new(bind_handle),
            save_unlocks_handle: AtomicU64::new(unlocks_handle),
        })
    }

    pub fn shutdown(&self, host: &Host) {
        self.shutdown_with(host);
    }

    pub fn shutdown_with<H: ArchiveHost>(&self, host: &H) {
        let unlocks_h = self.save_unlocks_handle.swap(0, Ordering::AcqRel);
        if unlocks_h != 0 {
            host.remove_detour(unlocks_h);
        }
        let bind_h = self.bind_awards_handle.swap(0, Ordering::AcqRel);
        if bind_h != 0 {
            host.remove_detour(bind_h);
        }
        let cat_h = self.set_catalog_handle.swap(0, Ordering::AcqRel);
        if cat_h != 0 {
            host.remove_detour(cat_h);
        }
        let run_h = self.run_group_handle.swap(0, Ordering::AcqRel);
        if run_h != 0 {
            host.remove_detour(run_h);
        }
        for &handle in self.overlay_handles.iter().rev() {
            let _ = host.remove_overlay(handle);
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn sig_check_classification() {
        assert_eq!(classify_sig_check_bytes(&SIG_CHECK_ORIG), SigCheckState::NeedsPatch);
        assert_eq!(classify_sig_check_bytes(&SIG_CHECK_OFF), SigCheckState::AlreadyOff);
        let mut bogus = SIG_CHECK_ORIG;
        bogus[5] = 0xCC;
        assert_eq!(classify_sig_check_bytes(&bogus), SigCheckState::Unknown);
    }

    #[test]
    fn group_trigger_matches_only_story000_default() {
        assert!(should_trigger_wardrobe_groups(PACK_STORY000, GROUP_DEFAULT));
        assert!(!should_trigger_wardrobe_groups(PACK_STORY000, GROUP_STARTUP));
        assert!(!should_trigger_wardrobe_groups(PACK_WARDROBE000, GROUP_DEFAULT));
    }

    #[test]
    fn catalog_refusal_blocks_matching_story000_only() {
        assert!(should_refuse_catalog_overwrite(
            false,
            true,
            true,
            "wardrobe000:/data/itemdatabase/catalog_shop_sp",
            "story000:/data/itemdatabase/catalog_shop_sp",
        ));
        // Different catalog file must not be refused.
        assert!(!should_refuse_catalog_overwrite(
            false,
            true,
            true,
            "wardrobe000:/data/itemdatabase/catalog_shop_sp",
            "story000:/data/itemdatabase/catalog_price_sp",
        ));
        // Teardown / unload must never be refused.
        assert!(!should_refuse_catalog_overwrite(
            true,
            true,
            true,
            "wardrobe000:/data/itemdatabase/catalog_shop_sp",
            "story000:/data/itemdatabase/catalog_shop_sp",
        ));
        // Inactive slot must not refuse.
        assert!(!should_refuse_catalog_overwrite(
            false,
            false,
            true,
            "wardrobe000:/data/itemdatabase/catalog_shop_sp",
            "story000:/data/itemdatabase/catalog_shop_sp",
        ));
    }

    // ---- Safe mock ArchiveHost tests exercising overlay + patch + detour install & rollback ----
    use std::cell::RefCell;
    use pengvin_mod::detours::HOOK_BUSY;

    struct MockHost {
        title_base: usize,
        title_size: u32,
        title_ts: u32,
        sig_bytes: RefCell<[u8; 9]>,
        overlays: RefCell<Vec<(u64, String)>>,
        next_overlay: RefCell<u64>,
        fail_overlay_at: Option<usize>,
        patched_sig: RefCell<bool>,
        detours: RefCell<Vec<(u64, usize)>>,
        next_detour: RefCell<u64>,
        fail_detour_at: Option<usize>,
    }

    impl MockHost {
        fn new(fail_overlay_at: Option<usize>, fail_detour_at: Option<usize>) -> (Self, BuiltPack) {
            let host = Self {
                title_base: 0x1_4000_0000,
                title_size: TITLE_BUILD_1_0_2_1_IMAGE_SIZE,
                title_ts: TITLE_BUILD_1_0_2_1_TIMESTAMP,
                sig_bytes: RefCell::new(SIG_CHECK_ORIG),
                overlays: RefCell::new(Vec::new()),
                next_overlay: RefCell::new(10),
                fail_overlay_at,
                patched_sig: RefCell::new(false),
                detours: RefCell::new(Vec::new()),
                next_detour: RefCell::new(100),
                fail_detour_at,
            };
            let pack = BuiltPack {
                root: std::path::PathBuf::from("/tmp/mock-built"),
                meta: crate::pack::PackMeta {
                    version: "2.4.0".to_owned(),
                    edition: "immersive".to_owned(),
                    built_at: String::new(),
                },
                overlays: vec![
                    crate::pack::OverlayEntry {
                        target: "common.rpf".to_owned(),
                        source: std::path::PathBuf::from("/tmp/mock-built/mods/rpf/common.rpf"),
                        is_dir: false,
                    },
                    crate::pack::OverlayEntry {
                        target: "pack/wardrobe000".to_owned(),
                        source: std::path::PathBuf::from("/tmp/mock-built/pack/wardrobe000"),
                        is_dir: true,
                    },
                ],
                places_file: None,
            };
            (host, pack)
        }
    }

    impl ArchiveHost for MockHost {
        fn title_base(&self) -> usize { self.title_base }
        fn title_image_size(&self) -> u32 { self.title_size }
        fn title_timestamp(&self) -> u32 { self.title_ts }
        fn log(&self, _level: LogLevel, _msg: &str) {}
        fn read_mem(&self, addr: usize, out: &mut [u8]) -> bool {
            if addr == self.title_base + RVA_SIG_CHECK && out.len() == 9 {
                out.copy_from_slice(&*self.sig_bytes.borrow());
                true
            } else {
                false
            }
        }
        fn overlay_file(&self, target: &str, _source: &str) -> Option<u64> {
            let mut ov = self.overlays.borrow_mut();
            if self.fail_overlay_at == Some(ov.len()) {
                return None;
            }
            let mut next = self.next_overlay.borrow_mut();
            let h = *next;
            *next += 1;
            ov.push((h, target.to_owned()));
            Some(h)
        }
        fn remove_overlay(&self, handle: u64) -> bool {
            let mut ov = self.overlays.borrow_mut();
            let before = ov.len();
            ov.retain(|(h, _)| *h != handle);
            ov.len() != before
        }
        fn stage_patch(&self, addr: usize, expected: &[u8], new_bytes: &[u8]) -> bool {
            if addr != self.title_base + RVA_SIG_CHECK + 5 || expected.len() != 3 || new_bytes.len() != 3 {
                return false;
            }
            let mut sb = self.sig_bytes.borrow_mut();
            if &sb[5..8] != expected {
                return false;
            }
            sb[5..8].copy_from_slice(new_bytes);
            *self.patched_sig.borrow_mut() = true;
            true
        }
        fn bind_runtime_host(&self) {}
        fn install_detour(
            &self,
            target: usize,
            _expected: &[u8],
            _detour: usize,
            _out_original: *mut usize,
        ) -> Result<u64, u32> {
            let mut dets = self.detours.borrow_mut();
            if self.fail_detour_at == Some(dets.len()) {
                return Err(HOOK_BUSY);
            }
            let mut next = self.next_detour.borrow_mut();
            let h = *next;
            *next += 1;
            dets.push((h, target));
            Ok(h)
        }
        fn remove_detour(&self, handle: u64) {
            self.detours.borrow_mut().retain(|(h, _)| *h != handle);
        }
    }

    #[test]
    fn install_and_shutdown_manages_overlays_patch_and_detours() {
        let (host, pack) = MockHost::new(None, None);
        let active = ActiveArchives::install_with(&host, &pack).unwrap();
        assert!(*host.patched_sig.borrow());
        assert_eq!(host.overlays.borrow().len(), 2);
        assert_eq!(host.detours.borrow().len(), 4);

        active.shutdown_with(&host);
        assert!(host.overlays.borrow().is_empty());
        assert!(host.detours.borrow().is_empty());
    }

    #[test]
    fn fourth_detour_failure_rolls_back_prior_detours_and_overlays() {
        let (host, pack) = MockHost::new(None, Some(3));
        let err = ActiveArchives::install_with(&host, &pack).err().unwrap();
        assert!(err.contains("unlocks save writer detour"));
        assert!(host.overlays.borrow().is_empty());
        assert!(host.detours.borrow().is_empty());
        assert!(!*host.patched_sig.borrow());
    }

    #[test]
    fn fill_unlock_page_skips_transient_bit_and_paginates_cleanly() {
        let mut flag_vals = [0x01u8, 0x80u8, 0x03u8, 0x81u8, 0x05u8];
        #[repr(C)]
        struct Entry {
            id: u32,
            _pad: u32,
            flag_ptr: *mut u8,
        }
        let mut entries = [
            Entry { id: 0x1111_0001, _pad: 0, flag_ptr: &raw mut flag_vals[0] },
            Entry { id: 0x1111_0002, _pad: 0, flag_ptr: &raw mut flag_vals[1] }, // 0x80 skipped
            Entry { id: 0, _pad: 0, flag_ptr: std::ptr::null_mut() },            // id==0 skipped
            Entry { id: 0x1111_0003, _pad: 0, flag_ptr: &raw mut flag_vals[2] },
            Entry { id: 0x1111_0004, _pad: 0, flag_ptr: &raw mut flag_vals[3] }, // 0x81 skipped
            Entry { id: 0x1111_0005, _pad: 0, flag_ptr: &raw mut flag_vals[4] },
        ];
        #[repr(C)]
        struct Table {
            size: u32,
            _pad: u32,
            entries: *mut Entry,
        }
        let mut table = Table {
            size: entries.len() as u32,
            _pad: 0,
            entries: entries.as_mut_ptr(),
        };
        let mut ids = vec![0u8; (UNLOCK_PAGE_CAPACITY as usize + 1) * 4];
        let mut flags = vec![0u8; UNLOCK_PAGE_CAPACITY as usize + 4];
        let saved = unsafe {
            lo_fill_unlock_page(
                (&raw mut table).cast(),
                0,
                ids.as_mut_ptr(),
                flags.as_mut_ptr(),
            )
        };
        assert_eq!(saved, 3);
        let id_count = u32::from_le_bytes(ids[60_000..60_004].try_into().unwrap());
        let flag_count = u32::from_le_bytes(flags[15_000..15_004].try_into().unwrap());
        assert_eq!(id_count, 3);
        assert_eq!(flag_count, 3);
        assert_eq!(u32::from_le_bytes(ids[0..4].try_into().unwrap()), 0x1111_0001);
        assert_eq!(u32::from_le_bytes(ids[4..8].try_into().unwrap()), 0x1111_0003);
        assert_eq!(u32::from_le_bytes(ids[8..12].try_into().unwrap()), 0x1111_0005);
        assert_eq!(&flags[0..3], &[0x01, 0x03, 0x05]);
    }

    #[test]
    fn fill_unlock_page_handles_all_transient_and_empty_tables() {
        let mut flag_vals = [0x80u8, 0x81u8];
        #[repr(C)]
        struct Entry {
            id: u32,
            _pad: u32,
            flag_ptr: *mut u8,
        }
        let mut entries = [
            Entry { id: 0, _pad: 0, flag_ptr: std::ptr::null_mut() },
            Entry { id: 0x2222_0001, _pad: 0, flag_ptr: &raw mut flag_vals[0] },
            Entry { id: 0x2222_0002, _pad: 0, flag_ptr: &raw mut flag_vals[1] },
        ];
        #[repr(C)]
        struct Table {
            size: u32,
            _pad: u32,
            entries: *mut Entry,
        }
        let mut table = Table {
            size: entries.len() as u32,
            _pad: 0,
            entries: entries.as_mut_ptr(),
        };
        let mut ids = vec![0xAAu8; (UNLOCK_PAGE_CAPACITY as usize + 1) * 4];
        let mut flags = vec![0xBBu8; UNLOCK_PAGE_CAPACITY as usize + 4];
        let saved = unsafe {
            lo_fill_unlock_page(
                (&raw mut table).cast(),
                0,
                ids.as_mut_ptr(),
                flags.as_mut_ptr(),
            )
        };
        assert_eq!(saved, 0);
        assert_eq!(u32::from_le_bytes(ids[60_000..60_004].try_into().unwrap()), 0);
        assert_eq!(u32::from_le_bytes(flags[15_000..15_004].try_into().unwrap()), 0);

        // Null flag_ptr on a non-zero id must fail cleanly with -1.
        entries[1].flag_ptr = std::ptr::null_mut();
        table.entries = entries.as_mut_ptr();
        let failed = unsafe {
            lo_fill_unlock_page(
                (&raw mut table).cast(),
                0,
                ids.as_mut_ptr(),
                flags.as_mut_ptr(),
            )
        };
        assert_eq!(failed, -1);
    }

    #[test]
    fn overlay_conflict_rolls_back_prior_overlays() {
        let (host, pack) = MockHost::new(Some(1), None);
        let err = ActiveArchives::install_with(&host, &pack).err().unwrap();
        assert!(err.contains("overlay failed"));
        assert!(host.overlays.borrow().is_empty());
        assert!(!*host.patched_sig.borrow());
        assert!(host.detours.borrow().is_empty());
    }

    #[test]
    fn second_detour_failure_rolls_back_first_detour_and_overlays() {
        let (host, pack) = MockHost::new(None, Some(1));
        let err = ActiveArchives::install_with(&host, &pack).err().unwrap();
        assert!(err.contains("catalog set-active detour"));
        assert!(host.overlays.borrow().is_empty());
        assert!(host.detours.borrow().is_empty());
        assert!(!*host.patched_sig.borrow());
    }

    #[test]
    fn unsupported_title_build_is_rejected_before_overlays() {
        let (mut host, pack) = MockHost::new(None, None);
        host.title_ts = 12345;
        let err = ActiveArchives::install_with(&host, &pack).err().unwrap();
        assert!(err.contains("unsupported title build"));
        assert!(host.overlays.borrow().is_empty());
        assert!(!*host.patched_sig.borrow());
    }
}
