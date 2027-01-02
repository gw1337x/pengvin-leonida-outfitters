//! Leonida Outfitters (unofficial PengVIn Linux port, v2.4.2, ABI v1.8).
//!
//! - Uses PengVIn ABI v1.8 `host.files().overlay` to mount locally built `pack/wardrobe000` and
//!   rebuilt archives (`common.rpf`, `data.rpf`, `script.rpf`) read-only without modifying the
//!   user's title folder on disk.
//! - On first launch (or when switching Pack Edition in Settings), automatically builds the local
//!   clothing pack offline via PengVIn ABI v1.4 `host.programs()` using the bundled Linux
//!   `bin/vicerpf` binary with a native progress dialog, then mounts overlays immediately in the
//!   same launch (zero manual terminal commands, zero restart).
//! - Uses PengVIn ABI v1.6 chained detours (`host.detours`) and `stage_patch` for `wsarchives`,
//!   the pause-menu Wardrobe Studio row, and the `WardrobeStudio` plugin hooks.
//! - Runs SirReborn's `WorldOutfits` and `WardrobeStudio` natively on Linux using PengVIn's
//!   `host.fibers()` API (with TEB stack-bound swapping) and GPU-composited `Overlay`.

mod archives;
mod autobuild;
mod bridge;
mod keybinds;
mod overlay;
mod pack;

use std::path::PathBuf;
use std::sync::Mutex;
use std::sync::atomic::{AtomicBool, Ordering};
use std::time::Duration;

use pengvin_mod::actions::{ActionId, KeyChord};
use pengvin_mod::config::ConfigId;
use pengvin_mod::overlay::Overlay;
use pengvin_mod::{Host, LogLevel, NativeMod, declare_mod};

use crate::archives::ActiveArchives;
use crate::autobuild::{AutoBuilder, WaitOutcome};
use crate::bridge::NativeBridge;
use crate::pack::{BuiltPack, EDITION_CHOICES, built_edition, discover_built_pack};

const SUPPORTED_TITLE_TIMESTAMP: u32 = 1_794_606_036;
const SUPPORTED_TITLE_IMAGE_SIZE: u32 = 0x0B06_D000;
const AUTO_BUILD_WAIT_TIMEOUT: Duration = Duration::from_secs(900);

/// Returns the `EDITION_CHOICES` index of the pack built last, also when it is from an older
/// version and must be rebuilt, so upgrading users with no saved `edition` setting keep their
/// edition. New installs default to index `0` (`immersive-menu`).
fn default_edition_index(built: Option<&str>) -> u32 {
    built
        .and_then(|b| EDITION_CHOICES.iter().position(|&e| e == b))
        .map_or(0, |idx| idx as u32)
}

enum BuildAttempt<B> {
    Succeeded,
    ContinueInBackground(B),
    Failed,
    Unavailable,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
struct RuntimePlan {
    start_world_outfits: bool,
    start_studio_runtime: bool,
    enable_studio_pages: bool,
}

/// Decides which native runtime components to start for a mounted pack.
///
/// The Wardrobe Studio runtime always starts whenever a pack is mounted — matching upstream's
/// `WardrobeStudio.asi` — because it runs pack-wide fixes (`payoutfix::tick()` for
/// `catalog_awards_sp`, `ownedindex`, `vest`, `takeoff`, `wornkits`, `tattoostudio`, etc.)
/// needed on every edition including plain `immersive` and when pause-menu pages are toggled off.
fn plan_runtime(
    meta: &crate::pack::PackMeta,
    wo_enabled: bool,
    has_places_file: bool,
    studio_pages_enabled: bool,
) -> RuntimePlan {
    RuntimePlan {
        start_world_outfits: wo_enabled && meta.has_world_outfits() && has_places_file,
        start_studio_runtime: true,
        enable_studio_pages: studio_pages_enabled && meta.has_studio_pages(),
    }
}

struct StartupResolution<B> {
    pack_to_mount: Option<BuiltPack>,
    auto_builder: Option<B>,
    startup_notice: Option<String>,
    built_just_now: bool,
}

fn resolve_startup_pack<B, Discover, RunBuild>(
    title_supported: bool,
    wanted_edition: &str,
    auto_build_enabled: bool,
    initial_discovered: Result<Option<BuiltPack>, String>,
    mut discover: Discover,
    run_build: RunBuild,
) -> StartupResolution<B>
where
    Discover: FnMut() -> Result<Option<BuiltPack>, String>,
    RunBuild: FnOnce(&Result<Option<BuiltPack>, String>) -> BuildAttempt<B>,
{
    if !title_supported {
        return StartupResolution {
            pack_to_mount: None,
            auto_builder: None,
            startup_notice: Some("Leonida Outfitters: unsupported title build".to_owned()),
            built_just_now: false,
        };
    }

    let needs_build = match &initial_discovered {
        Ok(Some(built)) => auto_build_enabled && built.meta.edition != wanted_edition,
        Ok(None) | Err(_) => true,
    };

    if !needs_build {
        return StartupResolution {
            pack_to_mount: initial_discovered.ok().flatten(),
            auto_builder: None,
            startup_notice: None,
            built_just_now: false,
        };
    }

    if !auto_build_enabled {
        return StartupResolution {
            pack_to_mount: None,
            auto_builder: None,
            startup_notice: Some(
                "Leonida Outfitters: run build-pack.py once (see README)".to_owned(),
            ),
            built_just_now: false,
        };
    }

    match run_build(&initial_discovered) {
        BuildAttempt::Succeeded => match discover() {
            Ok(Some(pack)) => StartupResolution {
                pack_to_mount: Some(pack),
                auto_builder: None,
                startup_notice: None,
                built_just_now: true,
            },
            Ok(None) | Err(_) => StartupResolution {
                pack_to_mount: None,
                auto_builder: None,
                startup_notice: Some(
                    "Leonida Outfitters: pack build failed (check mod log)".to_owned(),
                ),
                built_just_now: false,
            },
        },
        BuildAttempt::ContinueInBackground(builder) => StartupResolution {
            // Skip mounting while a background build may atomically swap `built/`.
            pack_to_mount: None,
            auto_builder: Some(builder),
            startup_notice: None,
            built_just_now: false,
        },
        BuildAttempt::Failed => {
            let fallback = discover().ok().flatten();
            let notice = match &fallback {
                Some(existing) => format!(
                    "Leonida Outfitters: {wanted_edition} build failed; using existing {} pack",
                    existing.meta.edition
                ),
                None => "Leonida Outfitters: pack build failed (check mod log)".to_owned(),
            };
            StartupResolution {
                pack_to_mount: fallback,
                auto_builder: None,
                startup_notice: Some(notice),
                built_just_now: false,
            }
        }
        BuildAttempt::Unavailable => {
            let fallback = discover().ok().flatten();
            let notice = match &fallback {
                Some(existing) => format!(
                    "Leonida Outfitters: auto-build unavailable; using existing {} pack",
                    existing.meta.edition
                ),
                None => "Leonida Outfitters: run build-pack.py once (see README)".to_owned(),
            };
            StartupResolution {
                pack_to_mount: fallback,
                auto_builder: None,
                startup_notice: Some(notice),
                built_just_now: false,
            }
        }
    }
}

unsafe extern "C" fn on_open_studio_action(_user: usize, _id: ActionId) {
    let _ = std::panic::catch_unwind(crate::bridge::trigger_choicebox_global);
}

struct RuntimeState {
    archives: Option<ActiveArchives>,
    bridge: Option<NativeBridge>,
    auto_builder: Option<AutoBuilder>,
    startup_notice: Option<String>,
    notice_shown: bool,
}

pub struct LeonidaOutfitters {
    host: Host,
    show_setup_toast_id: Option<ConfigId>,
    shutting_down: AtomicBool,
    state: Mutex<RuntimeState>,
}

impl LeonidaOutfitters {
    fn setting_bool(&self, id: Option<ConfigId>, default: bool) -> bool {
        id.map_or(default, |cid| self.host.config().get_bool(cid))
    }
}

impl NativeMod for LeonidaOutfitters {
    const HAS_OVERLAY: bool = true;
    const HAS_KEY_LISTENER: bool = true;

    fn init(host: Host) -> Result<Self, String> {
        let data_dir = PathBuf::from(host.data_dir());
        let mod_dir = PathBuf::from(host.mod_dir());

        // Inspect any existing built pack BEFORE registering `edition` so upgrading users
        // without a saved `edition` setting keep their existing edition by default.
        let initial_discovered = discover_built_pack(&data_dir, &mod_dir);
        let default_edition_idx = default_edition_index(built_edition(&data_dir).as_deref());

        let cfg = host.config();
        let edition_id = cfg.register_choice(
            "edition",
            "Pack Edition",
            "Clothing pack edition to build automatically (takes effect on next launch).",
            EDITION_CHOICES,
            default_edition_idx,
            None,
            0,
        );
        let auto_build_id = cfg.register_bool(
            "auto_build",
            "Auto-build clothing pack",
            "Automatically build the local clothing pack offline on first launch or when switching editions.",
            true,
            None,
            0,
        );
        let studio_pages_id = cfg.register_bool(
            "studio_pages",
            "Wardrobe Studio Pages",
            "Enable the pause-menu Wardrobe Studio row and wardrobe/salon/tattoo pages (takes effect at startup; requires wardrobe-studio or immersive-menu pack; runtime fixes such as payout repair stay active even when off).",
            true,
            None,
            0,
        );
        let world_outfits_id = cfg.register_bool(
            "world_outfits",
            "World Outfits (Immersive)",
            "Enable the 537 world outfit pickup locations across the map (takes effect at startup; requires immersive or immersive-menu pack).",
            true,
            None,
            1,
        );
        let show_setup_toast_id = cfg.register_bool(
            "show_setup_toast",
            "Show pack setup notice",
            "Show startup and background build progress toasts when the local clothing pack is being prepared.",
            true,
            None,
            2,
        );

        let _ = host
            .actions()
            .action("open_wardrobe_studio", "Open Wardrobe Studio")
            .description(
                "Opens the Wardrobe Studio choice box (Clothes / Salon / Tattoo Parlor) directly.",
            )
            .default_key(KeyChord::UNBOUND)
            .on_trigger(on_open_studio_action, 0);

        // Read startup-only switches once (avoids mid-scene fiber freezes).
        let wanted_edition = edition_id
            .and_then(|cid| EDITION_CHOICES.get(cfg.get_choice(cid) as usize).copied())
            .unwrap_or(EDITION_CHOICES[default_edition_idx as usize]);
        let auto_build_enabled = auto_build_id.is_none_or(|cid| cfg.get_bool(cid));
        let studio_enabled = studio_pages_id.is_none_or(|cid| cfg.get_bool(cid));
        let wo_enabled = world_outfits_id.is_none_or(|cid| cfg.get_bool(cid));

        let mut archives = None;
        let mut bridge = None;

        let title_supported = host.title_timestamp() == SUPPORTED_TITLE_TIMESTAMP
            && host.title_image_size() >= SUPPORTED_TITLE_IMAGE_SIZE;

        if !title_supported {
            let msg = format!(
                "unsupported title build (timestamp {}, image_size {:#X}; expected 1.0.2.1)",
                host.title_timestamp(),
                host.title_image_size()
            );
            host.log(LogLevel::Error, &format!("Leonida Outfitters: {msg}"));
        } else if !auto_build_enabled && matches!(&initial_discovered, Ok(None) | Err(_)) {
            let why = match &initial_discovered {
                Err(e) => e.clone(),
                Ok(_) => format!(
                    "no built pack in {}/built — run scripts/build-pack.py once",
                    data_dir.display()
                ),
            };
            host.log(
                LogLevel::Warn,
                &format!("Leonida Outfitters: {why} (auto_build disabled)"),
            );
        }

        let StartupResolution {
            pack_to_mount,
            auto_builder,
            mut startup_notice,
            built_just_now,
        } = resolve_startup_pack(
            title_supported,
            wanted_edition,
            auto_build_enabled,
            initial_discovered,
            || discover_built_pack(&data_dir, &mod_dir),
            |initial| {
                if let Err(err) = initial {
                    host.log(
                        LogLevel::Warn,
                        &format!("Leonida Outfitters: existing pack invalid ({err}); rebuilding"),
                    );
                }
                match AutoBuilder::start(&host, &mod_dir, &data_dir, wanted_edition) {
                    Ok(builder) => {
                        host.log(
                            LogLevel::Info,
                            &format!(
                                "Leonida Outfitters: preparing {wanted_edition} pack into {}/built (~3-7 min, once)",
                                data_dir.display()
                            ),
                        );
                        match builder.wait_with_progress(&host, AUTO_BUILD_WAIT_TIMEOUT) {
                            WaitOutcome::Succeeded => BuildAttempt::Succeeded,
                            WaitOutcome::ContinueInBackground => {
                                BuildAttempt::ContinueInBackground(builder)
                            }
                            WaitOutcome::Failed => BuildAttempt::Failed,
                        }
                    }
                    Err(err) => {
                        host.log(
                            LogLevel::Warn,
                            &format!(
                                "Leonida Outfitters: automatic pack build unavailable ({err}); run scripts/build-pack.py once"
                            ),
                        );
                        BuildAttempt::Unavailable
                    }
                }
            },
        );

        // Mount either the freshly built pack or a valid existing pack (never during a
        // background build that could swap `built/` under live overlays).
        if let Some(built) = pack_to_mount {
            host.log(
                LogLevel::Info,
                &format!(
                    "Leonida Outfitters: found built pack (v{}, {}, {} overlay(s)) in {}",
                    built.meta.version,
                    built.meta.edition,
                    built.overlays.len(),
                    built.root.display()
                ),
            );
            match ActiveArchives::install(&host, &built) {
                Ok(active) => {
                    archives = Some(active);
                    let plan = plan_runtime(
                        &built.meta,
                        wo_enabled,
                        built.places_file.is_some(),
                        studio_enabled,
                    );
                    if wo_enabled && built.meta.has_world_outfits() && built.places_file.is_none()
                    {
                        host.log(
                            LogLevel::Warn,
                            "Leonida Outfitters: WorldOutfits_places.txt not found; world outfit spots inactive",
                        );
                    }
                    if plan.start_world_outfits || plan.start_studio_runtime {
                        let state_path = data_dir.join("WorldOutfits.state");
                        bridge::set_key_binds(&keybinds::active());
                        match NativeBridge::init(
                            &host,
                            &mod_dir,
                            &data_dir,
                            &built.root,
                            built.places_file.as_deref(),
                            &state_path,
                            &built.meta.edition,
                            plan.start_world_outfits,
                            plan.start_studio_runtime,
                            plan.enable_studio_pages,
                        ) {
                            Ok(nb) => {
                                host.log(
                                    LogLevel::Info,
                                    &format!(
                                        "Leonida Outfitters: runtime started (edition={}, studio={}, pages={}, world_outfits={}, tattoo_overlaps={}, salon_looks={})",
                                        built.meta.edition,
                                        nb.studio_active(),
                                        nb.pages_active(),
                                        nb.world_outfits_active(),
                                        crate::bridge::tattoo_overlap_count(),
                                        crate::bridge::salon_looks_count()
                                    ),
                                );
                                bridge = Some(nb);
                                if built_just_now {
                                    startup_notice = Some(if plan.enable_studio_pages {
                                        "Leonida Outfitters ready! Open Pause > Leonida Outfitters."
                                            .to_owned()
                                    } else {
                                        "Leonida Outfitters ready!".to_owned()
                                    });
                                }
                            }
                            Err(err) => {
                                host.log(
                                    LogLevel::Error,
                                    &format!("Leonida Outfitters: runtime init failed: {err}"),
                                );
                            }
                        }
                    }
                }
                Err(err) => {
                    host.log(
                        LogLevel::Error,
                        &format!("Leonida Outfitters: archive overlay/hooks disabled: {err}"),
                    );
                    startup_notice = Some(format!("Leonida Outfitters inactive: {err}"));
                }
            }
        }

        Ok(Self {
            host,
            show_setup_toast_id,
            shutting_down: AtomicBool::new(false),
            state: Mutex::new(RuntimeState {
                archives,
                bridge,
                auto_builder,
                startup_notice,
                notice_shown: false,
            }),
        })
    }

    fn tick(&self, _frame: u32, _dt_sec: f64, player_ready: bool) {
        if self.shutting_down.load(Ordering::Acquire) {
            return;
        }
        let show_toasts = self.setting_bool(self.show_setup_toast_id, true);
        let Ok(mut st) = self.state.lock() else {
            return;
        };
        if let Some(ref builder) = st.auto_builder {
            builder.drain(&self.host, player_ready, show_toasts);
        }
        if player_ready && !st.notice_shown {
            st.notice_shown = true;
            if show_toasts && let Some(ref notice) = st.startup_notice {
                self.host.toast(notice, 7000);
            }
        }
    }

    fn on_key(&self, vk: u8, down: bool, _scancode: u16, _modifiers: u8) -> bool {
        if !self.shutting_down.load(Ordering::Acquire)
            && let Ok(st) = self.state.lock()
            && let Some(ref b) = st.bridge
        {
            b.on_key(vk, down);
        }
        false
    }

    fn overlay(&self, ov: &Overlay) {
        if !self.shutting_down.load(Ordering::Acquire) {
            overlay::render(ov);
        }
    }

    fn shutdown(&self) {
        self.shutting_down.store(true, Ordering::Release);
        if let Ok(mut st) = self.state.lock() {
            if let Some(ref mut builder) = st.auto_builder {
                builder.stop();
            }
            if let Some(ref mut b) = st.bridge {
                b.shutdown();
            }
            if let Some(ref archives) = st.archives {
                archives.shutdown(&self.host);
            }
        }
        self.host
            .log(LogLevel::Info, "Leonida Outfitters shut down cleanly");
    }
}

declare_mod!(LeonidaOutfitters);

#[cfg(test)]
mod tests {
    use super::*;
    use crate::pack::{OverlayEntry, PackMeta};

    fn fake_pack(edition: &str) -> BuiltPack {
        BuiltPack {
            root: PathBuf::from("/tmp/fake-built"),
            meta: PackMeta {
                version: "2.4.2".to_owned(),
                edition: edition.to_owned(),
                built_at: "2027-01-01T00:00:00Z".to_owned(),
            },
            overlays: vec![OverlayEntry {
                target: "pack/wardrobe000".to_owned(),
                source: PathBuf::from("/tmp/fake-built/pack/wardrobe000"),
                is_dir: true,
            }],
            places_file: None,
        }
    }

    #[test]
    fn default_edition_index_preserves_existing_pack_edition() {
        assert_eq!(default_edition_index(None), 0);
        assert_eq!(default_edition_index(Some("unknown-edition")), 0);
        assert_eq!(default_edition_index(Some("immersive-menu")), 0);
        assert_eq!(default_edition_index(Some("wardrobe-studio")), 1);
        assert_eq!(default_edition_index(Some("immersive")), 2);
    }

    #[test]
    fn upgrading_user_with_existing_edition_mounts_without_rebuilding() {
        let initial = Ok(Some(fake_pack("wardrobe-studio")));
        let default_idx = default_edition_index(Some("wardrobe-studio"));
        assert_eq!(EDITION_CHOICES[default_idx as usize], "wardrobe-studio");

        let mut build_called = false;
        let res = resolve_startup_pack::<(), _, _>(
            true,
            EDITION_CHOICES[default_idx as usize],
            true,
            initial,
            || Ok(Some(fake_pack("wardrobe-studio"))),
            |_| {
                build_called = true;
                BuildAttempt::Succeeded
            },
        );
        assert!(!build_called);
        assert_eq!(
            res.pack_to_mount.as_ref().map(|p| p.meta.edition.as_str()),
            Some("wardrobe-studio")
        );
        assert!(res.startup_notice.is_none());
        assert!(res.auto_builder.is_none());
        assert!(!res.built_just_now);
    }

    #[test]
    fn failed_edition_switch_still_mounts_existing_valid_pack_with_notice() {
        let res = resolve_startup_pack::<(), _, _>(
            true,
            "immersive-menu",
            true,
            Ok(Some(fake_pack("wardrobe-studio"))),
            || Ok(Some(fake_pack("wardrobe-studio"))),
            |_| BuildAttempt::Failed,
        );
        assert_eq!(
            res.pack_to_mount.as_ref().map(|p| p.meta.edition.as_str()),
            Some("wardrobe-studio")
        );
        let notice = res.startup_notice.as_deref().unwrap_or("");
        assert!(notice.contains("immersive-menu"));
        assert!(notice.contains("wardrobe-studio"));
        assert!(res.auto_builder.is_none());
    }

    #[test]
    fn unavailable_autobuild_still_mounts_existing_valid_pack_with_notice() {
        let res = resolve_startup_pack::<(), _, _>(
            true,
            "immersive-menu",
            true,
            Ok(Some(fake_pack("wardrobe-studio"))),
            || Ok(Some(fake_pack("wardrobe-studio"))),
            |_| BuildAttempt::Unavailable,
        );
        assert_eq!(
            res.pack_to_mount.as_ref().map(|p| p.meta.edition.as_str()),
            Some("wardrobe-studio")
        );
        let notice = res.startup_notice.as_deref().unwrap_or("");
        assert!(notice.contains("auto-build unavailable"));
        assert!(notice.contains("wardrobe-studio"));
        assert!(res.auto_builder.is_none());
    }

    #[test]
    fn continue_in_background_skips_mounting_existing_pack() {
        let res = resolve_startup_pack(
            true,
            "immersive-menu",
            true,
            Ok(Some(fake_pack("wardrobe-studio"))),
            || Ok(Some(fake_pack("wardrobe-studio"))),
            |_| BuildAttempt::ContinueInBackground("bg-handle"),
        );
        assert!(res.pack_to_mount.is_none());
        assert_eq!(res.auto_builder, Some("bg-handle"));
        assert!(res.startup_notice.is_none());
    }

    #[test]
    fn unsupported_title_skips_build_and_mount() {
        let mut build_called = false;
        let res = resolve_startup_pack::<(), _, _>(
            false,
            "wardrobe-studio",
            true,
            Ok(Some(fake_pack("wardrobe-studio"))),
            || Ok(Some(fake_pack("wardrobe-studio"))),
            |_| {
                build_called = true;
                BuildAttempt::Succeeded
            },
        );
        assert!(!build_called);
        assert!(res.pack_to_mount.is_none());
        assert!(res.startup_notice.as_deref().unwrap_or("").contains("unsupported"));
    }

    #[test]
    fn runtime_plan_starts_studio_runtime_on_every_edition_and_gates_pages() {
        let meta = |edition: &str| PackMeta {
            version: "2.4.2".to_owned(),
            edition: edition.to_owned(),
            built_at: "2027-01-01T00:00:00Z".to_owned(),
        };

        // Plain `immersive`: studio runtime (payoutfix, ownedindex, etc.) MUST run, pages OFF.
        assert_eq!(
            plan_runtime(&meta("immersive"), true, true, true),
            RuntimePlan {
                start_world_outfits: true,
                start_studio_runtime: true,
                enable_studio_pages: false,
            }
        );

        // `immersive-menu` with pages toggled OFF: studio runtime MUST still run, pages OFF.
        assert_eq!(
            plan_runtime(&meta("immersive-menu"), true, true, false),
            RuntimePlan {
                start_world_outfits: true,
                start_studio_runtime: true,
                enable_studio_pages: false,
            }
        );

        // `immersive-menu` with pages ON: both runtime and pages ON.
        assert_eq!(
            plan_runtime(&meta("immersive-menu"), true, true, true),
            RuntimePlan {
                start_world_outfits: true,
                start_studio_runtime: true,
                enable_studio_pages: true,
            }
        );

        // `wardrobe-studio` with pages OFF: studio runtime MUST still run, pages OFF, no WO.
        assert_eq!(
            plan_runtime(&meta("wardrobe-studio"), true, true, false),
            RuntimePlan {
                start_world_outfits: false,
                start_studio_runtime: true,
                enable_studio_pages: false,
            }
        );

        // `wardrobe-studio` with pages ON: runtime + pages ON, no WO.
        assert_eq!(
            plan_runtime(&meta("wardrobe-studio"), true, true, true),
            RuntimePlan {
                start_world_outfits: false,
                start_studio_runtime: true,
                enable_studio_pages: true,
            }
        );
    }
}
