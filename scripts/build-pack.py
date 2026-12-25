#!/usr/bin/env python3
"""Linux pack builder for Leonida Outfitters (PengVIn ABI 1.8).

Runs SirReborn's unmodified `setup/setup.py` (and `setup/icons.py` for editions
with pause-menu pages) on Linux using a native Linux build of `vicerpf` (MIT,
pinned commit 144a3d80cf8a8468e50ae70cc5b759322af81def +
`setup/tools/vicerpf/wardrobe-studio.patch`), building into a staging directory
and atomically swapping into `<data_dir>/built/` without touching the title
folder on disk.
"""

from __future__ import annotations

import argparse
import datetime
import hashlib
import importlib.util
import json
import os
import shutil
import signal
import subprocess
import sys
import tempfile
from pathlib import Path

VICERPF_REPO = "https://github.com/0x000NULL/vicerpf.git"
VICERPF_REV = "144a3d80cf8a8468e50ae70cc5b759322af81def"
PACK_VERSION = "2.2.0"
SUPPORTED_EDITIONS = ("immersive", "wardrobe-studio", "immersive-menu")


def vicerpf_cache_path(data_dir: Path, patch_path: Path) -> Path:
    patch_tag = "nopatch"
    if patch_path.is_file():
        patch_tag = hashlib.sha256(patch_path.read_bytes()).hexdigest()[:8]
    return data_dir / "bin" / f"vicerpf-{VICERPF_REV[:10]}-{patch_tag}"


def ensure_vicerpf(mod_dir: Path, bin_path: Path, patch_path: Path, explicit: str | None) -> Path:
    if explicit:
        p = Path(explicit).expanduser().resolve()
        if not p.is_file():
            raise SystemExit(f"error: --vicerpf not found: {p}")
        return p
    env_p = os.environ.get("VICERPF")
    if env_p:
        p = Path(env_p).expanduser().resolve()
        if not p.is_file():
            raise SystemExit(f"error: VICERPF env path not found: {p}")
        return p
    bundled = mod_dir / "bin" / "vicerpf"
    if bundled.is_file():
        if os.access(bundled, os.X_OK):
            return bundled
        bin_path.parent.mkdir(parents=True, exist_ok=True)
        local_copy = bin_path.parent / "vicerpf-bundled"
        tmp_dst = local_copy.with_suffix(".tmp")
        shutil.copy2(bundled, tmp_dst)
        tmp_dst.chmod(0o755)
        tmp_dst.replace(local_copy)
        return local_copy
    if bin_path.is_file() and os.access(bin_path, os.X_OK):
        return bin_path

    if not patch_path.is_file():
        raise SystemExit(
            f"error: missing {patch_path}. Ensure the release assets are installed."
        )
    for tool in ("git", "cargo"):
        if not shutil.which(tool):
            raise SystemExit(
                f"error: `{tool}` is required to build the Linux vicerpf tool once "
                "(or pass --vicerpf /path/to/vicerpf)."
            )

    print(f"Building Linux vicerpf ({VICERPF_REV[:10]} + wardrobe-studio.patch)...")
    bin_path.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="lo-vicerpf-") as tmp:
        src = Path(tmp) / "vicerpf"
        subprocess.run(
            ["git", "clone", "--filter=blob:none", "--no-checkout", VICERPF_REPO, str(src)],
            check=True,
        )
        subprocess.run(["git", "-C", str(src), "checkout", VICERPF_REV], check=True)
        subprocess.run(["git", "-C", str(src), "apply", str(patch_path)], check=True)
        subprocess.run(
            ["cargo", "build", "--release", "--locked"],
            cwd=str(src),
            check=True,
        )
        built = src / "target" / "release" / "vicerpf"
        if not built.is_file():
            raise SystemExit(f"error: expected binary not produced at {built}")
        tmp_dst = bin_path.with_suffix(".tmp")
        shutil.copy2(built, tmp_dst)
        tmp_dst.chmod(0o755)
        tmp_dst.replace(bin_path)
    print(f"Cached Linux vicerpf at {bin_path}")
    return bin_path


def load_upstream_setup(setup_py: Path):
    setup_dir = str(setup_py.parent)
    if setup_dir not in sys.path:
        sys.path.insert(0, setup_dir)
    spec = importlib.util.spec_from_file_location("setup", str(setup_py))
    if spec is None or spec.loader is None:
        raise SystemExit(f"error: could not load {setup_py}")
    mod = importlib.util.module_from_spec(spec)
    # Upstream setup.py reads sys.modules[__name__] during import, and icons.py imports `setup`.
    sys.modules[spec.name] = mod
    sys.modules["ws_upstream_setup"] = mod
    spec.loader.exec_module(mod)
    return mod


def collect_built_files(out_dir: Path) -> list[str]:
    files: list[str] = []
    for root, _, names in os.walk(out_dir):
        for name in sorted(names):
            p = Path(root) / name
            rel = p.relative_to(out_dir).as_posix()
            if rel.startswith("_work/") or rel == ".pengvin-pack.json":
                continue
            files.append(rel)
    return sorted(files)


def atomic_swap_dir(staging: Path, dest: Path) -> None:
    backup = dest.with_name(dest.name + ".old")
    if backup.exists():
        shutil.rmtree(backup)
    try:
        if dest.exists():
            dest.rename(backup)
        staging.rename(dest)
    except BaseException:
        if backup.exists() and not dest.exists():
            backup.rename(dest)
        raise
    if backup.exists():
        shutil.rmtree(backup, ignore_errors=True)


def main() -> None:
    mod_dir = Path(__file__).resolve().parent.parent
    default_data = Path.home() / ".local/share/PengVIn/mods/.pengvin/data/leonida-outfitters"

    ap = argparse.ArgumentParser(
        description="Build Leonida Outfitters v2.2.0 archives locally for PengVIn ABI 1.8 overlay."
    )
    ap.add_argument(
        "--title-dir",
        required=True,
        help="Path to the read-only title installation directory.",
    )
    ap.add_argument(
        "--data-dir",
        default=str(default_data),
        help="PengVIn mod data directory (default: ~/.local/share/PengVIn/mods/.pengvin/data/leonida-outfitters).",
    )
    ap.add_argument(
        "--edition",
        default="immersive-menu",
        choices=SUPPORTED_EDITIONS,
        help="Edition to build: immersive, wardrobe-studio, or immersive-menu (default).",
    )
    ap.add_argument(
        "--vicerpf",
        default=None,
        help="Optional path to an already-built patched Linux vicerpf binary.",
    )
    ap.add_argument(
        "--keep-work",
        action="store_true",
        help="Keep intermediate _work/ directory after building.",
    )
    ap.add_argument(
        "--changed-title",
        default="stop",
        choices=("stop", "merge"),
        help="If a title archive was modified on disk, stop (default) or merge.",
    )
    args = ap.parse_args()

    title_dir = Path(args.title_dir).expanduser().resolve()
    if not title_dir.is_dir():
        raise SystemExit(f"error: title directory does not exist: {title_dir}")

    setup_py = mod_dir / "setup" / "setup.py"
    if not setup_py.is_file():
        raise SystemExit(
            f"error: missing {setup_py}. Reinstall the mod via PengVIn's mod browser to fetch official release assets."
        )

    data_dir = Path(args.data_dir).expanduser().resolve()
    dest_dir = data_dir / "built"
    staging_dir = data_dir / "built.staging"
    work_dir = staging_dir / "_work"
    patch_path = mod_dir / "setup" / "tools" / "vicerpf" / "wardrobe-studio.patch"
    bin_path = vicerpf_cache_path(data_dir, patch_path)

    vicerpf_bin = ensure_vicerpf(mod_dir, bin_path, patch_path, args.vicerpf)

    # Run SirReborn's unmodified setup.py build with VICERPF pointing to the Linux binary.
    setup = load_upstream_setup(setup_py)
    setup.VICERPF = str(vicerpf_bin)

    # Skip optional Windows-only wssign.exe work (store signs, backpacks, street bags)
    # that setup.py builds and discards on Linux when wssign.exe is absent (~9s faster,
    # byte-identical output archives).
    setup.STORE_SIGN = ""
    setup.start_ours = lambda c: setattr(c, "ours", None)
    setup.bag_models = lambda c, _m: Path(c.B("bag_models.json")).write_text(
        json.dumps({"data": 0, "common": 0}), encoding="utf-8"
    )
    setup.npc_bags = lambda c, _m: Path(c.B("npc_bags.json")).write_text(
        json.dumps({"data": 0, "common": 0}), encoding="utf-8"
    )

    if staging_dir.exists():
        shutil.rmtree(staging_dir)
    staging_dir.mkdir(parents=True, exist_ok=True)

    setup.setup_subst(game=str(title_dir), mods=None, out=str(staging_dir), work=str(work_dir), src=None)
    staging_log = staging_dir / "setup.log"
    setup.log.open(str(staging_log), append=False)

    def ask_yes(q):
        if "changed" not in q.get("names", ()) or args.changed_title == "merge":
            return True
        setup.log("  " + " ".join(q.get("text", ())))
        setup.log("  To merge with modified title files, re-run with --changed-title merge")
        return False

    setup.merge.ASK = setup.merge.ask_options("", "stop")
    setup.merge.ASK_YES = ask_yes

    def on_sigterm(_signum, _frame):
        raise SystemExit("STOPPED: interrupted by SIGTERM")

    signal.signal(signal.SIGTERM, on_sigterm)

    def cleanup_failed_staging() -> None:
        if staging_log.is_file():
            try:
                shutil.copy2(staging_log, data_dir / "setup.log")
            except OSError:
                pass
        if not args.keep_work and staging_dir.exists():
            shutil.rmtree(staging_dir, ignore_errors=True)

    # Pass pause_rows="" so data.rpf keeps the stock pause layout (PengVIn + VISE stay intact);
    # the native mod injects the Wardrobe Studio row dynamically via ABI 1.6 detour chaining.
    try:
        setup.build(
            str(title_dir),
            str(staging_dir),
            str(work_dir),
            args.keep_work,
            mods=None,
            pause_rows="",
            skip=(),
            only=None,
            layer_row="off",
            edition=args.edition,
        )
        if args.edition in ("wardrobe-studio", "immersive-menu"):
            icons_py = mod_dir / "setup" / "icons.py"
            if icons_py.is_file():
                spec = importlib.util.spec_from_file_location("icons", str(icons_py))
                if spec and spec.loader:
                    icons_mod = importlib.util.module_from_spec(spec)
                    sys.modules["icons"] = icons_mod
                    spec.loader.exec_module(icons_mod)
                    icons_out = staging_dir / "mods" / "WardrobeStudio" / "icons"
                    icons_work = staging_dir / "_icons_work"
                    icons_mod.make(str(title_dir), str(icons_work), str(icons_out))
                    if not args.keep_work and icons_work.exists():
                        shutil.rmtree(icons_work, ignore_errors=True)
    except setup.Fail as exc:
        cleanup_failed_staging()
        msg = f"STOPPED: {exc}"
        if getattr(exc, "advice", None):
            msg += f"\n{exc.advice}"
        raise SystemExit(msg)
    except BaseException:
        cleanup_failed_staging()
        raise

    meta = {
        "version": PACK_VERSION,
        "edition": args.edition,
        "built_at": datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
        "files": collect_built_files(staging_dir),
    }
    meta_tmp = staging_dir / ".pengvin-pack.json.tmp"
    meta_tmp.write_text(json.dumps(meta, indent=2) + "\n", encoding="utf-8")
    meta_tmp.replace(staging_dir / ".pengvin-pack.json")

    atomic_swap_dir(staging_dir, dest_dir)
    print(f"Ready! Built pack ({args.edition}) at {dest_dir}", flush=True)


if __name__ == "__main__":
    main()
