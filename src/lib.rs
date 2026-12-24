//! Leonida Outfitters (unofficial PengVIn Linux port, v2.1.1, ABI v1.8).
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
use crate::pack::{EDITION_CHOICES, discover_built_pack};

const SUPPORTED_TITLE_TIMESTAMP: u32 = 1_794_606_036;
const SUPPORTED_TITLE_IMAGE_SIZE: u32 = 0x0B06_D000;
const AUTO_BUILD_WAIT_TIMEOUT: Duration = Duration::from_secs(180);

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
        let cfg = host.config();
        let edition_id = cfg.register_choice(
            "edition",
            "Pack Edition",
            "Clothing pack edition to build automatically (takes effect on next launch).",
            EDITION_CHOICES,
            0,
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
            "Enable the pause-menu Wardrobe Studio row and wardrobe/salon/tattoo pages (takes effect at startup; requires wardrobe-studio or immersive-menu pack).",
            true,
            None,
            0,
        );
        let world_outfits_id = cfg.register_bool(
            "world_outfits",
            "World Outfits (Immersive)",
            "Enable the 530 world outfit pickup locations across the map (takes effect at startup; requires immersive or immersive-menu pack).",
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
            .unwrap_or(EDITION_CHOICES[0]);
        let auto_build_enabled = auto_build_id.is_none_or(|cid| cfg.get_bool(cid));
        let studio_enabled = studio_pages_id.is_none_or(|cid| cfg.get_bool(cid));
        let wo_enabled = world_outfits_id.is_none_or(|cid| cfg.get_bool(cid));

        let data_dir = PathBuf::from(host.data_dir());
        let mod_dir = PathBuf::from(host.mod_dir());

        let mut archives = None;
        let mut bridge = None;
        let mut auto_builder = None;
        let mut startup_notice = None;
        let mut built_just_now = false;

        let title_supported = host.title_timestamp() == SUPPORTED_TITLE_TIMESTAMP
            && host.title_image_size() == SUPPORTED_TITLE_IMAGE_SIZE;

        let mut discovered = discover_built_pack(&data_dir, &mod_dir);
        let needs_build = match &discovered {
            Ok(Some(built)) => auto_build_enabled && built.meta.edition != wanted_edition,
            Ok(None) | Err(_) => true,
        };

        if needs_build {
            if !title_supported {
                let msg = format!(
                    "unsupported title build (timestamp {}, image_size {:#X}; expected 1.0.2.1)",
                    host.title_timestamp(),
                    host.title_image_size()
                );
                host.log(LogLevel::Error, &format!("Leonida Outfitters: {msg}"));
                startup_notice = Some("Leonida Outfitters: unsupported title build".to_owned());
            } else if auto_build_enabled {
                if let Err(ref err) = discovered {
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
                                "Leonida Outfitters: preparing {wanted_edition} pack into {}/built (~1 min, once)",
                                data_dir.display()
                            ),
                        );
                        match builder.wait_with_progress(&host, AUTO_BUILD_WAIT_TIMEOUT) {
                            WaitOutcome::Succeeded => {
                                built_just_now = true;
                                discovered = discover_built_pack(&data_dir, &mod_dir);
                            }
                            WaitOutcome::ContinueInBackground => {
                                auto_builder = Some(builder);
                            }
                            WaitOutcome::Failed => {
                                startup_notice = Some(
                                    "Leonida Outfitters: pack build failed (check mod log)"
                                        .to_owned(),
                                );
                            }
                        }
                    }
                    Err(err) => {
                        host.log(
                            LogLevel::Warn,
                            &format!(
                                "Leonida Outfitters: automatic pack build unavailable ({err}); run scripts/build-pack.py once"
                            ),
                        );
                        startup_notice = Some(
                            "Leonida Outfitters: run build-pack.py once (see README)".to_owned(),
                        );
                    }
                }
            } else {
                host.log(
                    LogLevel::Warn,
                    &format!(
                        "Leonida Outfitters: no built pack in {}/built (auto_build disabled) — run scripts/build-pack.py once",
                        data_dir.display()
                    ),
                );
                startup_notice =
                    Some("Leonida Outfitters: run build-pack.py once (see README)".to_owned());
            }
        }

        // Only mount the pack if no background swap is currently replacing `built/`.
        if auto_builder.is_none()
            && startup_notice.is_none()
            && let Ok(Some(built)) = discovered
        {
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
                    let start_wo = wo_enabled
                        && built.meta.has_world_outfits()
                        && built.places_file.is_some();
                    let start_studio = studio_enabled && built.meta.has_studio_pages();
                    if wo_enabled && built.meta.has_world_outfits() && built.places_file.is_none()
                    {
                        host.log(
                            LogLevel::Warn,
                            "Leonida Outfitters: WorldOutfits_places.txt not found; world outfit spots inactive",
                        );
                    }
                    if start_wo || start_studio {
                        let state_path = data_dir.join("WorldOutfits.state");
                        match NativeBridge::init(
                            &host,
                            &mod_dir,
                            &data_dir,
                            &built.root,
                            built.places_file.as_deref(),
                            &state_path,
                            &built.meta.edition,
                            start_wo,
                            start_studio,
                        ) {
                            Ok(nb) => {
                                host.log(
                                    LogLevel::Info,
                                    &format!(
                                        "Leonida Outfitters: runtime started (edition={}, studio={}, world_outfits={}, tattoo_overlaps={})",
                                        built.meta.edition,
                                        nb.studio_active(),
                                        nb.world_outfits_active(),
                                        crate::bridge::tattoo_overlap_count()
                                    ),
                                );
                                bridge = Some(nb);
                                if built_just_now {
                                    startup_notice = Some(
                                        "Leonida Outfitters ready! Open Pause > Wardrobe Studio."
                                            .to_owned(),
                                    );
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
