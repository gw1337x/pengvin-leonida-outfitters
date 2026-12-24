//! Leonida Outfitters (unofficial PengVIn Linux port, v2.1.1, ABI v1.8).
//!
//! - Uses PengVIn ABI v1.8 `host.files().overlay` to mount locally built `pack/wardrobe000` and
//!   rebuilt archives (`common.rpf`, `data.rpf`, `script.rpf`) read-only without modifying the
//!   user's title folder on disk.
//! - Uses PengVIn ABI v1.6 chained detours (`host.detours`) and `stage_patch` for `wsarchives`,
//!   the pause-menu Wardrobe Studio row, and the `WardrobeStudio` plugin hooks.
//! - Runs SirReborn's `WorldOutfits` and `WardrobeStudio` natively on Linux using PengVIn's
//!   `host.fibers()` API (with TEB stack-bound swapping) and GPU-composited `Overlay`.

mod archives;
mod bridge;
mod overlay;
mod pack;

use std::path::PathBuf;
use std::sync::Mutex;
use std::sync::atomic::{AtomicBool, Ordering};

use pengvin_mod::actions::{ActionId, KeyChord};
use pengvin_mod::config::ConfigId;
use pengvin_mod::overlay::Overlay;
use pengvin_mod::{Host, LogLevel, NativeMod, declare_mod};

use crate::archives::ActiveArchives;
use crate::bridge::NativeBridge;
use crate::pack::discover_built_pack;

unsafe extern "C" fn on_open_studio_action(_user: usize, _id: ActionId) {
    let _ = std::panic::catch_unwind(crate::bridge::trigger_choicebox_global);
}

struct RuntimeState {
    archives: Option<ActiveArchives>,
    bridge: Option<NativeBridge>,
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
            "Show a toast on startup if the locally built clothing pack is not ready yet.",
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
        let studio_enabled = studio_pages_id.is_none_or(|cid| cfg.get_bool(cid));
        let wo_enabled = world_outfits_id.is_none_or(|cid| cfg.get_bool(cid));

        let data_dir = PathBuf::from(host.data_dir());
        let mod_dir = PathBuf::from(host.mod_dir());

        let mut archives = None;
        let mut bridge = None;
        let mut startup_notice = None;

        match discover_built_pack(&data_dir, &mod_dir) {
            Ok(None) => {
                let msg = format!(
                    "Leonida Outfitters: no built pack in {}/built — run scripts/build-pack.py once to build archives locally",
                    data_dir.display()
                );
                host.log(LogLevel::Warn, &msg);
                startup_notice = Some(
                    "Leonida Outfitters: run scripts/build-pack.py once to build clothing archives"
                        .to_owned(),
                );
            }
            Err(err) => {
                host.log(LogLevel::Error, &format!("Leonida Outfitters: {err}"));
                startup_notice = Some(format!("Leonida Outfitters: {err}"));
            }
            Ok(Some(built)) => {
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
        }

        Ok(Self {
            host,
            show_setup_toast_id,
            shutting_down: AtomicBool::new(false),
            state: Mutex::new(RuntimeState {
                archives,
                bridge,
                startup_notice,
                notice_shown: false,
            }),
        })
    }

    fn tick(&self, _frame: u32, _dt_sec: f64, player_ready: bool) {
        if self.shutting_down.load(Ordering::Acquire) {
            return;
        }
        let Ok(mut st) = self.state.lock() else {
            return;
        };
        if player_ready && !st.notice_shown {
            st.notice_shown = true;
            if self.setting_bool(self.show_setup_toast_id, true)
                && let Some(ref notice) = st.startup_notice
            {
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
