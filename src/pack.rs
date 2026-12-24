//! Discovers and validates a locally built Leonida Outfitters pack inside `host.data_dir()`.

use std::fs;
use std::path::{Path, PathBuf};

use serde::Deserialize;

pub const EXPECTED_PACK_VERSION: &str = "2.1.1";
pub const SUPPORTED_EDITIONS: &[&str] = &["immersive", "wardrobe-studio", "immersive-menu"];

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
            br#"{"version":"2.1.1","edition":"unknown-edition"}"#,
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
                format!(r#"{{"version":"2.1.1","edition":"{edition}"}}"#),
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
            br#"{"version":"2.1.1","edition":"immersive"}"#,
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
fake_setup.write_text("import sys\nSELF_OK = sys.modules[__name__] is not None\n", encoding="utf-8")
loaded = bp.load_upstream_setup(fake_setup)
assert loaded.SELF_OK is True
assert sys.modules["setup"] is loaded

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
}
