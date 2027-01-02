//! Discovers and validates a locally built Leonida Outfitters pack inside `host.data_dir()`.

use std::fs;
use std::path::{Path, PathBuf};

use serde::Deserialize;

pub const EXPECTED_PACK_VERSION: &str = "2.4.2";
pub const SUPPORTED_EDITIONS: &[&str] = &["immersive", "wardrobe-studio", "immersive-menu"];
/// Config dropdown order (`0` = default `immersive-menu`).
pub const EDITION_CHOICES: &[&str] = &["immersive-menu", "wardrobe-studio", "immersive"];

/// Returns a locally available `vicerpf` binary (bundled in `<mod_dir>/bin/vicerpf` or cached in
/// `<data_dir>/bin/vicerpf-*`) so offline auto-building can run without `git`/`cargo`/network.
pub fn find_local_vicerpf(mod_dir: &Path, data_dir: &Path) -> Option<PathBuf> {
    let bundled = mod_dir.join("bin").join("vicerpf");
    if bundled.is_file() {
        return Some(bundled);
    }
    let bin_dir = data_dir.join("bin");
    if let Ok(entries) = fs::read_dir(&bin_dir) {
        let mut candidates: Vec<PathBuf> = entries
            .flatten()
            .map(|e| e.path())
            .filter(|p| {
                p.is_file()
                    && p.file_name()
                        .and_then(|n| n.to_str())
                        .is_some_and(|n| n.starts_with("vicerpf-"))
            })
            .collect();
        candidates.sort();
        if let Some(found) = candidates.pop() {
            return Some(found);
        }
    }
    None
}

/// Parses an upstream `setup.py` step header such as `"== 10. stores: ..."` into `(step, title)`.
pub fn parse_build_step(line: &str) -> Option<(u32, &str)> {
    let rest = line.trim().strip_prefix("==")?.trim();
    let (num_str, title) = rest.split_once('.')?;
    let step: u32 = num_str.trim().parse().ok()?;
    Some((step, title.trim()))
}

#[derive(Debug, Clone, Deserialize)]
pub struct PackMeta {
    pub version: String,
    pub edition: String,
    #[allow(dead_code)]
    #[serde(default)]
    pub built_at: String,
}

impl PackMeta {
    pub fn has_world_outfits(&self) -> bool {
        matches!(self.edition.as_str(), "immersive" | "immersive-menu")
    }

    pub fn has_studio_pages(&self) -> bool {
        matches!(self.edition.as_str(), "wardrobe-studio" | "immersive-menu")
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct OverlayEntry {
    /// Target path relative to the title directory (e.g. `common.rpf`, `pack/wardrobe000`).
    pub target: String,
    /// Absolute source file or directory inside `<data_dir>/built/`.
    pub source: PathBuf,
    pub is_dir: bool,
}

#[derive(Debug, Clone)]
pub struct BuiltPack {
    pub root: PathBuf,
    pub meta: PackMeta,
    pub overlays: Vec<OverlayEntry>,
    pub places_file: Option<PathBuf>,
}

const KNOWN_RPF_FILES: &[&str] = &["common.rpf", "data.rpf", "script.rpf"];

fn ensure_no_symlinks(path: &Path) -> Result<(), String> {
    let md = fs::symlink_metadata(path)
        .map_err(|e| format!("failed to inspect {}: {e}", path.display()))?;
    if md.file_type().is_symlink() {
        return Err(format!("refusing symlink in built pack: {}", path.display()));
    }
    if md.is_dir() {
        let entries = fs::read_dir(path)
            .map_err(|e| format!("failed to read directory {}: {e}", path.display()))?;
        for entry in entries {
            let entry = entry.map_err(|e| format!("failed to enumerate {}: {e}", path.display()))?;
            ensure_no_symlinks(&entry.path())?;
        }
    }
    Ok(())
}

fn dir_has_any_file(path: &Path) -> Result<bool, String> {
    let entries = fs::read_dir(path)
        .map_err(|e| format!("failed to read directory {}: {e}", path.display()))?;
    for entry in entries {
        let entry = entry.map_err(|e| format!("failed to enumerate {}: {e}", path.display()))?;
        let p = entry.path();
        let md = fs::symlink_metadata(&p)
            .map_err(|e| format!("failed to inspect {}: {e}", p.display()))?;
        if md.file_type().is_symlink() {
            return Err(format!("refusing symlink in built pack: {}", p.display()));
        }
        if md.is_file() {
            return Ok(true);
        }
        if md.is_dir() && dir_has_any_file(&p)? {
            return Ok(true);
        }
    }
    Ok(false)
}

/// The edition of the pack in `<data_dir>/built/`, whatever version built it. Only says what the
/// player had: [`discover_built_pack`] decides whether the pack can be used.
pub fn built_edition(data_dir: &Path) -> Option<String> {
    let marker = fs::read_to_string(data_dir.join("built/.pengvin-pack.json")).ok()?;
    let meta: PackMeta = serde_json::from_str(&marker).ok()?;
    SUPPORTED_EDITIONS
        .contains(&meta.edition.as_str())
        .then_some(meta.edition)
}

/// Validates `<data_dir>/built/` and collects all overlay entries (rebuilt RPFs +
/// `pack/wardrobe000`) plus `WorldOutfits_places.txt` (preferring `<data_dir>/built/mods/` over
/// `<mod_dir>/data/`).
///
/// Requires a valid `.pengvin-pack.json` marker matching [`EXPECTED_PACK_VERSION`] and one of
/// [`SUPPORTED_EDITIONS`] so a partial or outdated build is never mounted.
pub fn discover_built_pack(data_dir: &Path, mod_dir: &Path) -> Result<Option<BuiltPack>, String> {
    let built = data_dir.join("built");
    if !built.exists() {
        return Ok(None);
    }

    let marker_path = built.join(".pengvin-pack.json");
    let marker_str = fs::read_to_string(&marker_path).map_err(|_| {
        format!(
            "missing completion marker {} (re-run scripts/build-pack.py)",
            marker_path.display()
        )
    })?;
    let meta: PackMeta = serde_json::from_str(&marker_str)
        .map_err(|e| format!("invalid {}: {e}", marker_path.display()))?;
    if meta.version != EXPECTED_PACK_VERSION {
        return Err(format!(
            "built pack version '{}' does not match expected '{}' (re-run scripts/build-pack.py)",
            meta.version, EXPECTED_PACK_VERSION
        ));
    }
    if !SUPPORTED_EDITIONS.contains(&meta.edition.as_str()) {
        return Err(format!(
            "built pack edition '{}' is not supported (expected one of: {})",
            meta.edition,
            SUPPORTED_EDITIONS.join(", ")
        ));
    }

    let wardrobe_dir = built.join("pack").join("wardrobe000");
    let rpf_dir = built.join("mods").join("rpf");
    if !wardrobe_dir.is_dir() || !rpf_dir.is_dir() {
        return Err(format!(
            "incomplete built pack in {} (expected pack/wardrobe000 and mods/rpf); re-run scripts/build-pack.py",
            built.display()
        ));
    }

    ensure_no_symlinks(&wardrobe_dir)?;
    if !dir_has_any_file(&wardrobe_dir)? {
        return Err(format!(
            "built pack directory {} is empty; re-run scripts/build-pack.py",
            wardrobe_dir.display()
        ));
    }

    let mut overlays = Vec::new();
    for &name in KNOWN_RPF_FILES {
        let p = rpf_dir.join(name);
        if p.exists() {
            ensure_no_symlinks(&p)?;
            if !p.is_file() {
                return Err(format!("expected regular file at {}", p.display()));
            }
            overlays.push(OverlayEntry {
                target: name.to_owned(),
                source: p,
                is_dir: false,
            });
        }
    }

    let has_common = overlays.iter().any(|o| o.target == "common.rpf");
    let has_data = overlays.iter().any(|o| o.target == "data.rpf");
    if !has_common || !has_data {
        return Err(format!(
            "built pack in {} is missing common.rpf or data.rpf; re-run scripts/build-pack.py",
            rpf_dir.display()
        ));
    }

    overlays.push(OverlayEntry {
        target: "pack/wardrobe000".to_owned(),
        source: wardrobe_dir,
        is_dir: true,
    });

    let built_places = built.join("mods").join("WorldOutfits_places.txt");
    let mod_places = mod_dir.join("data").join("WorldOutfits_places.txt");
    let places_file = if built_places.is_file() {
        Some(built_places)
    } else if mod_places.is_file() {
        Some(mod_places)
    } else {
        None
    };

    Ok(Some(BuiltPack {
        root: built,
        meta,
        overlays,
        places_file,
    }))
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::os::unix::fs::symlink;
    use std::time::{SystemTime, UNIX_EPOCH};

    fn temp_dir(tag: &str) -> PathBuf {
        let nonce = SystemTime::now()
            .duration_since(UNIX_EPOCH)
            .unwrap()
            .as_nanos();
        let p = std::env::temp_dir().join(format!(
            "lo-pack-test-{tag}-{}-{nonce}",
            std::process::id()
        ));
        fs::create_dir_all(&p).unwrap();
        p
    }

    #[test]
    fn missing_built_dir_returns_none() {
        let data = temp_dir("missing-data");
        let modd = temp_dir("missing-mod");
        assert!(discover_built_pack(&data, &modd).unwrap().is_none());
        let _ = fs::remove_dir_all(data);
        let _ = fs::remove_dir_all(modd);
    }

    #[test]
    fn missing_marker_refuses_partial_pack() {
        let data = temp_dir("nomarker-data");
        let modd = temp_dir("nomarker-mod");
        let built = data.join("built");
        fs::create_dir_all(built.join("pack/wardrobe000")).unwrap();
        fs::create_dir_all(built.join("mods/rpf")).unwrap();
        fs::write(built.join("pack/wardrobe000/a.rpf"), b"x").unwrap();
        fs::write(built.join("mods/rpf/common.rpf"), b"y").unwrap();

        let err = discover_built_pack(&data, &modd).unwrap_err();
        assert!(err.contains("completion marker"), "unexpected error: {err}");

        let _ = fs::remove_dir_all(data);
        let _ = fs::remove_dir_all(modd);
    }

    #[test]
    fn wrong_version_or_edition_marker_is_refused() {
        let data = temp_dir("badver-data");
        let modd = temp_dir("badver-mod");
        let built = data.join("built");
        fs::create_dir_all(&built).unwrap();
        fs::write(
            built.join(".pengvin-pack.json"),
            br#"{"version":"2.0.0","edition":"immersive"}"#,
        )
        .unwrap();
        let err = discover_built_pack(&data, &modd).unwrap_err();
        assert!(err.contains("version"), "unexpected error: {err}");

        fs::write(
            built.join(".pengvin-pack.json"),
            br#"{"version":"2.4.2","edition":"unknown-edition"}"#,
        )
        .unwrap();
        let err2 = discover_built_pack(&data, &modd).unwrap_err();
        assert!(err2.contains("edition"), "unexpected error: {err2}");

        let _ = fs::remove_dir_all(data);
        let _ = fs::remove_dir_all(modd);
    }

    #[test]
    fn valid_editions_report_module_flags_and_overlays() {
        for (edition, want_wo, want_studio) in [
            ("immersive", true, false),
            ("wardrobe-studio", false, true),
            ("immersive-menu", true, true),
        ] {
            let data = temp_dir(&format!("ed-{edition}-data"));
            let modd = temp_dir(&format!("ed-{edition}-mod"));
            let built = data.join("built");
            fs::create_dir_all(built.join("pack/wardrobe000/data")).unwrap();
            fs::create_dir_all(built.join("mods/rpf")).unwrap();
            fs::create_dir_all(modd.join("data")).unwrap();
            fs::write(built.join("pack/wardrobe000/data/catalog.rpf"), b"rpf").unwrap();
            fs::write(built.join("mods/rpf/common.rpf"), b"common").unwrap();
            fs::write(built.join("mods/rpf/data.rpf"), b"data").unwrap();
            fs::write(built.join("mods/rpf/script.rpf"), b"script").unwrap();
            fs::write(
                built.join(".pengvin-pack.json"),
                format!(r#"{{"version":"2.4.2","edition":"{edition}"}}"#),
            )
            .unwrap();
            fs::write(modd.join("data/WorldOutfits_places.txt"), b"spot\n").unwrap();

            let pack = discover_built_pack(&data, &modd).unwrap().unwrap();
            let targets: Vec<&str> = pack.overlays.iter().map(|o| o.target.as_str()).collect();
            assert_eq!(
                targets,
                vec!["common.rpf", "data.rpf", "script.rpf", "pack/wardrobe000"]
            );
            assert_eq!(pack.meta.has_world_outfits(), want_wo);
            assert_eq!(pack.meta.has_studio_pages(), want_studio);

            let _ = fs::remove_dir_all(data);
            let _ = fs::remove_dir_all(modd);
        }
    }

    #[test]
    fn symlink_in_pack_is_refused() {
        let data = temp_dir("sym-data");
        let modd = temp_dir("sym-mod");
        let built = data.join("built");
        fs::create_dir_all(built.join("pack/wardrobe000")).unwrap();
        fs::create_dir_all(built.join("mods/rpf")).unwrap();
        fs::write(
            built.join(".pengvin-pack.json"),
            br#"{"version":"2.4.2","edition":"immersive"}"#,
        )
        .unwrap();
        fs::write(built.join("pack/wardrobe000/a.rpf"), b"x").unwrap();
        symlink("/etc/hosts", built.join("mods/rpf/common.rpf")).unwrap();

        let err = discover_built_pack(&data, &modd).unwrap_err();
        assert!(err.contains("symlink"), "unexpected error: {err}");

        let _ = fs::remove_dir_all(data);
        let _ = fs::remove_dir_all(modd);
    }

    #[test]
    fn build_pack_script_registers_module_and_swaps_atomically() {
        let script = PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("scripts/build-pack.py");
        assert!(script.is_file(), "missing {}", script.display());
        let scratch = temp_dir("build-pack-smoke");

        let py_code = r#"
import importlib.util, pathlib, subprocess, sys
script = pathlib.Path(sys.argv[1])
scratch = pathlib.Path(sys.argv[2])

spec = importlib.util.spec_from_file_location("build_pack_test", str(script))
bp = importlib.util.module_from_spec(spec)
sys.modules[spec.name] = bp
spec.loader.exec_module(bp)

fake_setup = scratch / "setup.py"
fake_setup.write_text(
    "import os, sys\n"
    "SELF_OK = sys.modules[__name__] is not None\n"
    "def cnf(mods): return os.path.isfile(os.path.join(os.path.dirname(os.path.abspath(mods)), 'cnf.exe'))\n",
    encoding="utf-8",
)
loaded = bp.load_upstream_setup(fake_setup)
assert loaded.SELF_OK is True
assert sys.modules["setup"] is loaded
assert loaded.cnf(None) is False
assert loaded.cnf(str(scratch)) is False

dest = scratch / "built"
dest.mkdir()
(dest / "old.txt").write_text("old", encoding="utf-8")
staging = scratch / "built.staging"
staging.mkdir()
(staging / "new.txt").write_text("new", encoding="utf-8")
bp.atomic_swap_dir(staging, dest)
assert (dest / "new.txt").read_text(encoding="utf-8") == "new"
assert not (dest / "old.txt").exists()
assert not staging.exists()
assert not (scratch / "built.old").exists()

assert bp.SUPPORTED_EDITIONS == ("immersive", "wardrobe-studio", "immersive-menu")
res = subprocess.run(
    [sys.executable, str(script), "--title-dir", str(scratch), "--edition", "studio"],
    capture_output=True,
    text=True,
)
assert res.returncode != 0
assert "invalid choice" in res.stderr
"#;

        let out = std::process::Command::new("python3")
            .args(["-B", "-c", py_code])
            .arg(&script)
            .arg(&scratch)
            .output()
            .expect("python3 should be available to smoke-test build-pack.py");
        let _ = fs::remove_dir_all(&scratch);
        assert!(
            out.status.success(),
            "build-pack.py smoke test failed:\nstdout: {}\nstderr: {}",
            String::from_utf8_lossy(&out.stdout),
            String::from_utf8_lossy(&out.stderr)
        );
    }

    #[test]
    fn find_local_vicerpf_prefers_bundled_binary_and_script_uses_it_offline() {
        let modd = temp_dir("vp-mod");
        let data = temp_dir("vp-data");
        assert!(find_local_vicerpf(&modd, &data).is_none());

        fs::create_dir_all(data.join("bin")).unwrap();
        let cached = data.join("bin/vicerpf-144a3d80cf-12345678");
        fs::write(&cached, b"cached").unwrap();
        assert_eq!(find_local_vicerpf(&modd, &data), Some(cached.clone()));

        fs::create_dir_all(modd.join("bin")).unwrap();
        let bundled = modd.join("bin/vicerpf");
        fs::write(&bundled, b"bundled").unwrap();
        assert_eq!(find_local_vicerpf(&modd, &data), Some(bundled.clone()));

        // Verify scripts/build-pack.py ensure_vicerpf picks bundled binary even when non-executable
        // (copies to data_dir/bin/vicerpf-bundled with 0755) without needing git or cargo.
        let script = PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("scripts/build-pack.py");
        let py = r#"
import importlib.util, os, pathlib, sys
script, modd, data = pathlib.Path(sys.argv[1]), pathlib.Path(sys.argv[2]), pathlib.Path(sys.argv[3])
spec = importlib.util.spec_from_file_location("bp_vp", str(script))
bp = importlib.util.module_from_spec(spec)
sys.modules[spec.name] = bp
spec.loader.exec_module(bp)
os.environ["PATH"] = ""
got = bp.ensure_vicerpf(modd, data / "bin" / "vicerpf-cache", modd / "missing.patch", None)
assert got.is_file() and os.access(got, os.X_OK), f"not executable: {got}"
"#;
        let out = std::process::Command::new("python3")
            .args(["-B", "-c", py])
            .arg(&script)
            .arg(&modd)
            .arg(&data)
            .output()
            .expect("python3 available");
        let _ = fs::remove_dir_all(&modd);
        let _ = fs::remove_dir_all(&data);
        assert!(
            out.status.success(),
            "bundled vicerpf test failed: {}",
            String::from_utf8_lossy(&out.stderr)
        );
    }

    #[test]
    fn stage_setup_view_places_native_wssign_without_touching_mod_dir() {
        let modd = temp_dir("ws-mod");
        let work = temp_dir("ws-work");
        fs::create_dir_all(modd.join("setup/tools/studio/data")).unwrap();
        fs::create_dir_all(modd.join("setup/tools/storesign/recipe")).unwrap();
        fs::create_dir_all(modd.join("setup/tools/leonidastore/kit")).unwrap();
        fs::create_dir_all(modd.join("setup/tools/leonidastore/pkg")).unwrap();
        fs::create_dir_all(modd.join("setup/tools/leonidacars/recipe")).unwrap();
        fs::create_dir_all(modd.join("setup/tools/topmodels")).unwrap();
        fs::create_dir_all(modd.join("setup/tools/psinw")).unwrap();
        fs::write(modd.join("setup/tools/studio/studio_add.py"), b"# studio\n").unwrap();
        fs::write(modd.join("setup/tools/storesign/sign_build.py"), b"# sign\n").unwrap();
        fs::write(modd.join("setup/tools/leonidastore/store_build.py"), b"# store\n").unwrap();
        fs::write(modd.join("setup/tools/leonidastore/pkg/win.pyd"), b"win").unwrap();
        fs::write(modd.join("setup/tools/leonidacars/cars.py"), b"# cars\n").unwrap();
        fs::write(modd.join("setup/tools/topmodels/top_build.py"), b"# tops\n").unwrap();
        let fake_ws = modd.join("bin/wssign");
        fs::create_dir_all(fake_ws.parent().unwrap()).unwrap();
        fs::write(&fake_ws, b"#!/bin/sh\nexit 0\n").unwrap();

        let script = PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("scripts/build-pack.py");
        let py = r#"
import importlib.util, os, pathlib, sys
script, modd, work = pathlib.Path(sys.argv[1]), pathlib.Path(sys.argv[2]), pathlib.Path(sys.argv[3])
spec = importlib.util.spec_from_file_location("bp_ws", str(script))
bp = importlib.util.module_from_spec(spec)
sys.modules[spec.name] = bp
spec.loader.exec_module(bp)

os.environ["PATH"] = ""
ws = bp.ensure_wssign(modd, work, None)
assert ws is not None and ws.is_file() and os.access(ws, os.X_OK)
view = bp.stage_setup_view(modd / "setup", work, ws, pathlib.Path(sys.executable))
for d in ("studio", "storesign", "leonidastore"):
    exe = view / "tools" / d / "wssign.exe"
    assert exe.is_file() and os.access(exe, os.X_OK), f"missing {exe}"
    assert not (modd / "setup" / "tools" / d / "wssign.exe").exists(), "mod_dir modified!"
assert not (view / "tools" / "leonidastore" / "pkg").exists(), "Windows pkg/ must not be staged!"
assert (view / "tools" / "leonidastore" / "store_build.py").is_file()
compile((view / "tools" / "leonidastore" / "store_build.py").read_text(encoding="utf-8"), "store_build.py", "exec")
for bin_name in ("signtrial.exe", "vehpack.exe"):
    exe = view / "tools" / "leonidacars" / bin_name
    assert exe.is_file() and os.access(exe, os.X_OK), f"missing {exe}"
assert (view / "tools" / "topmodels" / "top_build.py").is_file() and not (view / "tools" / "topmodels").is_symlink()
assert (view / "tools" / "psinw").is_symlink()
"#;
        let out = std::process::Command::new("python3")
            .args(["-B", "-c", py])
            .arg(&script)
            .arg(&modd)
            .arg(&work)
            .output()
            .expect("python3 available");
        let _ = fs::remove_dir_all(&modd);
        let _ = fs::remove_dir_all(&work);
        assert!(
            out.status.success(),
            "wssign staging test failed: {}",
            String::from_utf8_lossy(&out.stderr)
        );
    }

    #[test]
    fn no_wssign_fallback_sets_no_sign_and_disables_one_pass() {
        let scratch = temp_dir("no-wssign-fallback");
        let script = PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("scripts/build-pack.py");
        let py = r#"
import importlib.util, json, pathlib, sys, types
script, scratch = pathlib.Path(sys.argv[1]), pathlib.Path(sys.argv[2])
spec = importlib.util.spec_from_file_location("bp_nows", str(script))
bp = importlib.util.module_from_spec(spec)
sys.modules[spec.name] = bp
spec.loader.exec_module(bp)

fake_setup = types.SimpleNamespace(STORE_SIGN="A", LEAVE_OUT=set())
bp.apply_no_wssign_fallback(fake_setup)
assert fake_setup.STORE_SIGN == ""
assert {"new_store", "store_cars"}.issubset(fake_setup.LEAVE_OUT)

c = types.SimpleNamespace(B=lambda name: str(scratch / name))
fake_setup.start_ours(c)
assert c.ours is None
assert c.no_sign is False
assert fake_setup.one_pass(c, str(scratch)) is False

fake_setup.bag_models(c, str(scratch))
fake_setup.npc_bags(c, str(scratch))
fake_setup.models_whole(c, str(scratch))
fake_setup.watch_models(c, str(scratch))
fake_setup.top_models(c, str(scratch))
fake_setup.studio_room(c, str(scratch))
for name in ("bag_models.json", "npc_bags.json", "watch_models.json", "top_models.json", "studio_room.json"):
    assert json.loads((scratch / name).read_text(encoding="utf-8")) == {"data": 0, "common": 0}
"#;
        let out = std::process::Command::new("python3")
            .args(["-B", "-c", py])
            .arg(&script)
            .arg(&scratch)
            .output()
            .expect("python3 available");
        let _ = fs::remove_dir_all(&scratch);
        assert!(
            out.status.success(),
            "no-wssign fallback test failed: {}",
            String::from_utf8_lossy(&out.stderr)
        );
    }

    #[test]
    fn parse_build_step_recognizes_setup_headings() {
        assert_eq!(
            parse_build_step("== 10. stores: racks, prices, names"),
            Some((10, "stores: racks, prices, names"))
        );
        assert_eq!(parse_build_step("== 1. read the game files"), Some((1, "read the game files")));
        assert_eq!(parse_build_step("  not a heading"), None);
    }

    #[test]
    fn mod_toml_uses_only_valid_pengvin_manifest_fields() {
        let path = PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("mod.toml");
        let raw = fs::read_to_string(&path).expect("mod.toml should be readable");
        const ALLOWED: &[&str] = &[
            "name",
            "version",
            "author",
            "description",
            "library",
            "requires",
            "network",
            "enabled",
            "abi",
        ];
        let mut saw_library = false;
        let mut saw_enabled_false = false;
        for line in raw.lines() {
            let trimmed = line.trim();
            if trimmed.is_empty() || trimmed.starts_with('#') {
                continue;
            }
            let (key, val) = trimmed
                .split_once('=')
                .unwrap_or_else(|| panic!("invalid mod.toml line: {trimmed}"));
            let key = key.trim();
            assert!(
                ALLOWED.contains(&key),
                "unexpected mod.toml key '{key}' (PengVIn uses deny_unknown_fields)"
            );
            if key == "library" {
                saw_library = true;
            }
            if key == "enabled" && val.trim() == "false" {
                saw_enabled_false = true;
            }
        }
        assert!(saw_library, "mod.toml missing library");
        assert!(saw_enabled_false, "mod.toml should ship with enabled = false");
    }

    #[test]
    fn repo_tattoooverlap_inc_stays_public_stub() {
        let path = PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("plugin/src/tattoooverlap.inc");
        let raw = fs::read_to_string(&path).expect("public tattoooverlap.inc stub should exist");
        assert!(
            raw.contains("kTattoos = 1") && raw.contains("kPairCount = 0") && raw.lines().count() <= 8,
            "plugin/src/tattoooverlap.inc in git MUST remain the public 4-line stub (private table may only be injected at build time via LEONIDA_TATTOOOVERLAP_INC)"
        );
    }

    #[test]
    fn repo_salon_and_kind_lists_stay_public_stubs() {
        let dir = PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("plugin/src");
        let slots = fs::read_to_string(dir.join("salonslots.inc")).expect("salonslots.inc stub");
        assert!(
            slots.contains("kItems[] = {{0, 0}};") && slots.lines().count() <= 20,
            "plugin/src/salonslots.inc in git MUST remain the public stub (LEONIDA_SALONSLOTS_INC)"
        );
        let kinds = fs::read_to_string(dir.join("wearkinds.inc")).expect("wearkinds.inc stub");
        assert!(
            kinds.contains("{0, 0},") && kinds.lines().count() <= 3,
            "plugin/src/wearkinds.inc in git MUST remain the public stub (LEONIDA_WEARKINDS_INC)"
        );
        let eyes = fs::read_to_string(dir.join("eyerows.inc")).expect("eyerows.inc stub");
        assert!(
            eyes.contains("0xF536874Bu") && eyes.lines().count() <= 4,
            "plugin/src/eyerows.inc in git MUST remain the public stub (LEONIDA_EYEROWS_INC)"
        );
        let section = fs::read_to_string(dir.join("sectionbytes.inc")).expect("sectionbytes.inc stub");
        assert!(
            section.contains("With zeros nothing fits") && !section.contains("kRest"),
            "plugin/src/sectionbytes.inc in git MUST remain the public stub (LEONIDA_SECTIONBYTES_INC)"
        );
        let salon_looks = fs::read_to_string(dir.join("salonlooks.inc")).expect("salonlooks.inc stub");
        let salon_lines: Vec<&str> = salon_looks.lines().collect();
        assert!(
            salon_lines.len() == 2 && salon_lines[1].trim() == "0x00000000,",
            "plugin/src/salonlooks.inc in git MUST remain the public 2-line stub (LEONIDA_SALONLOOKS_INC)"
        );
        // Every C++ source including a private table MUST use angle brackets `<...>` so
        // `-I OUT_DIR/private_inc` wins ahead of `plugin/src/`.
        for entry in fs::read_dir(&dir).expect("read plugin/src") {
            let path = entry.expect("dir entry").path();
            if !path.is_file() {
                continue;
            }
            let raw = fs::read_to_string(&path).expect("read plugin/src file");
            for inc in [
                "tattoooverlap.inc",
                "salonslots.inc",
                "wearkinds.inc",
                "eyerows.inc",
                "sectionbytes.inc",
                "salonlooks.inc",
            ] {
                let bad = format!("#include \"{inc}\"");
                assert!(
                    !raw.contains(&bad),
                    "{} uses quoted {bad}; use angle brackets `#include <{inc}>` so private table injection works",
                    path.display()
                );
            }
        }
    }

    #[test]
    fn an_older_pack_still_tells_its_edition() {
        let dir = std::env::temp_dir().join(format!("lo-old-edition-{}", std::process::id()));
        let _ = fs::remove_dir_all(&dir);
        assert_eq!(built_edition(&dir), None);
        fs::create_dir_all(dir.join("built")).unwrap();
        let marker = dir.join("built/.pengvin-pack.json");
        fs::write(&marker, br#"{"version":"2.1.1","edition":"wardrobe-studio"}"#).unwrap();
        assert_eq!(built_edition(&dir).as_deref(), Some("wardrobe-studio"));
        assert!(discover_built_pack(&dir, &dir).is_err());
        fs::write(&marker, br#"{"version":"2.1.1","edition":"other"}"#).unwrap();
        assert_eq!(built_edition(&dir), None);
        let _ = fs::remove_dir_all(&dir);
    }
}
