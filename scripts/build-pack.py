#!/usr/bin/env python3
"""Linux pack builder for Leonida Outfitters (PengVIn ABI 1.8).

Runs SirReborn's unmodified `setup/setup.py` (and `setup/icons.py` for editions
with pause-menu pages) on Linux using native Linux builds of `vicerpf` (MIT,
pinned commit 144a3d80cf8a8468e50ae70cc5b759322af81def +
`setup/tools/vicerpf/wardrobe-studio.patch`) and `wssign` (for the Decor
District store, its two vehicles, the furnished studio room, store signage,
backpacks, and street bags), building into a staging directory and atomically
swapping into `<data_dir>/built/` without touching the title folder or mod
install directory on disk.
"""

from __future__ import annotations

import argparse
import datetime
import errno
import hashlib
import importlib.util
import json
import os
import shlex
import shutil
import signal
import subprocess
import sys
import tempfile
import time
from pathlib import Path

VICERPF_REPO = "https://github.com/0x000NULL/vicerpf.git"
VICERPF_REV = "144a3d80cf8a8468e50ae70cc5b759322af81def"
PACK_VERSION = "2.4.2"
SUPPORTED_EDITIONS = ("immersive", "wardrobe-studio", "immersive-menu")
WSSIGN_TOOLS = ("storesign", "bagmodels", "npcbags", "studio")


def vicerpf_cache_path(data_dir: Path, patch_path: Path) -> Path:
    patch_tag = "nopatch"
    if patch_path.is_file():
        patch_tag = hashlib.sha256(patch_path.read_bytes()).hexdigest()[:8]
    return data_dir / "bin" / f"vicerpf-{VICERPF_REV[:10]}-{patch_tag}"


def wssign_cache_path(data_dir: Path, wssign_src: Path) -> Path:
    h = hashlib.sha256()
    if wssign_src.is_dir():
        for p in sorted(wssign_src.rglob("*")):
            if "target" in p.relative_to(wssign_src).parts or not p.is_file():
                continue
            if p.suffix == ".rs" or p.name in ("Cargo.toml", "Cargo.lock"):
                h.update(p.relative_to(wssign_src).as_posix().encode("utf-8"))
                h.update(b"\0")
                h.update(p.read_bytes())
                h.update(b"\0")
    return data_dir / "bin" / f"wssign-{h.hexdigest()[:10]}"


def ensure_executable_copy(src: Path, dst: Path) -> Path:
    if os.access(src, os.X_OK):
        return src
    dst.parent.mkdir(parents=True, exist_ok=True)
    tmp_dst = dst.with_suffix(".tmp")
    shutil.copy2(src, tmp_dst)
    tmp_dst.chmod(0o755)
    tmp_dst.replace(dst)
    return dst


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
        return ensure_executable_copy(bundled, bin_path.parent / "vicerpf-bundled")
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


def ensure_wssign(mod_dir: Path, data_dir: Path, explicit: str | None) -> Path | None:
    if explicit:
        p = Path(explicit).expanduser().resolve()
        if not p.is_file():
            raise SystemExit(f"error: --wssign not found: {p}")
        return p
    env_p = os.environ.get("WSSIGN")
    if env_p:
        p = Path(env_p).expanduser().resolve()
        if not p.is_file():
            raise SystemExit(f"error: WSSIGN env path not found: {p}")
        return p
    bundled = mod_dir / "bin" / "wssign"
    if bundled.is_file():
        return ensure_executable_copy(bundled, data_dir / "bin" / "wssign-bundled")

    wssign_src = mod_dir / "wssign"
    bin_path = wssign_cache_path(data_dir, wssign_src)
    if bin_path.is_file() and os.access(bin_path, os.X_OK):
        return bin_path

    if not (wssign_src / "Cargo.toml").is_file() or not shutil.which("cargo"):
        return None

    print("Building Linux wssign (store, vehicles, studio room, signage, bags)...")
    bin_path.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="lo-wssign-") as tmp:
        target_dir = Path(tmp) / "target"
        res = subprocess.run(
            ["cargo", "build", "--release", "--locked", "--target-dir", str(target_dir)],
            cwd=str(wssign_src),
        )
        if res.returncode != 0:
            print("warning: could not build wssign; continuing without optional store / studio room / signage / bag archives")
            return None
        built = target_dir / "release" / "wssign"
        if not built.is_file():
            return None
        tmp_dst = bin_path.with_suffix(".tmp")
        shutil.copy2(built, tmp_dst)
        tmp_dst.chmod(0o755)
        tmp_dst.replace(bin_path)
    print(f"Cached Linux wssign at {bin_path}")
    return bin_path


def python_has_store_deps(py_exe: Path) -> bool:
    if not py_exe.is_file() or not os.access(py_exe, os.X_OK):
        return False
    try:
        res = subprocess.run(
            [str(py_exe), "-I", "-B", "-c", "import PIL, numpy"],
            stdin=subprocess.DEVNULL,
            capture_output=True,
            timeout=15,
        )
    except (OSError, subprocess.SubprocessError):
        return False
    return res.returncode == 0


def find_store_python(mod_dir: Path, explicit: str | None) -> Path | None:
    if explicit:
        p = Path(explicit).expanduser().resolve()
        if not python_has_store_deps(p):
            raise SystemExit(
                f"error: --store-python {p} is missing or cannot import PIL and numpy"
            )
        return p
    bundled = mod_dir / "bin" / "py" / "bin" / "python3"
    if python_has_store_deps(bundled):
        return bundled
    current = Path(sys.executable)
    if python_has_store_deps(current):
        return current
    return None


def write_linux_store_build_wrapper(
    dst_path: Path, upstream_store_build: Path, store_python: Path
) -> None:
    """Write a POSIX wrapper for upstream `tools/leonidastore/store_build.py`.

    - Strips Windows-only `creationflags` from `subprocess.Popen` inside both
      `store_build.py` itself and every child script it spawns via `W/py/python.exe`.
    - Replaces `store_build.python()` (which copies Windows `python.exe`) with a small
      shell wrapper + `sitecustomize.py` pointing at `store_python`.
    - Restores `+x` on `wssign.exe` copies made via `shutil.copyfile`.
    """
    wrapper = f"""#!/usr/bin/env python3
import os, shlex, shutil, subprocess, sys
from pathlib import Path

UPSTREAM = {str(upstream_store_build)!r}
STORE_PYTHON = {str(store_python)!r}

if os.name != "nt":
    _orig_popen = subprocess.Popen.__init__
    def _popen_init(self, *args, **kwargs):
        kwargs.pop("creationflags", None)
        return _orig_popen(self, *args, **kwargs)
    subprocess.Popen.__init__ = _popen_init

    _orig_copyfile = shutil.copyfile
    def _copyfile(src, dst, *args, **kwargs):
        out = _orig_copyfile(src, dst, *args, **kwargs)
        if str(dst).endswith("wssign.exe"):
            os.chmod(dst, 0o755)
        return out
    shutil.copyfile = _copyfile

ns = {{"__name__": "upstream_store_build", "__file__": os.path.abspath(__file__)}}
with open(UPSTREAM, "r", encoding="utf-8") as _f:
    exec(compile(_f.read(), os.path.abspath(__file__), "exec"), ns)

if os.name != "nt":
    def _linux_python():
        py_dir = Path(ns["W"]) / "py"
        site_dir = py_dir / "site"
        site_dir.mkdir(parents=True, exist_ok=True)
        (site_dir / "sitecustomize.py").write_text(
            "import glob as _g, os, subprocess, sys\\n"
            "if os.name != 'nt':\\n"
            "    _orig_popen = subprocess.Popen.__init__\\n"
            "    def _popen_init(self, *args, **kwargs):\\n"
            "        kwargs.pop('creationflags', None)\\n"
            "        return _orig_popen(self, *args, **kwargs)\\n"
            "    subprocess.Popen.__init__ = _popen_init\\n"
            "_a = [x for x in sys.orig_argv[1:] if not x.startswith('-')]\\n"
            "if _a and _a[0].endswith('.py'):\\n"
            "    sys.path.insert(0, os.path.dirname(os.path.abspath(_a[0])))\\n"
            f"_roots = ({{ns['W']!r}}, {{ns['G']!r}})\\n"
            "_go = _g.glob\\n"
            "def _glob(p, *a, **k):\\n"
            "    if isinstance(p, str):\\n"
            "        pn = p.replace('\\\\\\\\', '/')\\n"
            "        for r in _roots:\\n"
            "            rn = r.replace('\\\\\\\\', '/').rstrip('/')\\n"
            "            if rn and (pn == rn or pn.startswith(rn + '/')):\\n"
            "                p = _g.escape(p[:len(rn)]) + p[len(rn):]\\n"
            "                break\\n"
            "    return _go(p, *a, **k)\\n"
            "_g.glob = _glob\\n",
            encoding="utf-8",
        )
        py_exe = Path(ns["PY"])
        py_exe.write_text(
            "#!/bin/sh\\n"
            f"export PYTHONPATH={{shlex.quote(str(site_dir))}}${{{{PYTHONPATH:+:$PYTHONPATH}}}}\\n"
            f"exec {{shlex.quote(STORE_PYTHON)}} -B -X utf8 \\"$@\\"\\n",
            encoding="utf-8",
        )
        py_exe.chmod(0o755)

    _sections = {{
        "hall", "activity", "race", "stock", "work", "vault", "rooms",
        "western", "cabin", "shoes", "hats", "checkout", "costumes",
    }}
    _section_parents = (
        "m/tree/visit-3/site/sections",
        "m/tree/visit-3/detail",
        "m/tree/visit-3/site/lead/layer",
        "a/store-team-1/visit-3/detail",
    )

    def _norm_rel(rel):
        rel = rel.replace("\\\\", "/")
        for pref in _section_parents:
            p = pref + "/"
            if rel.startswith(p):
                rest = rel[len(p):]
                seg, sep, tail = rest.partition("/")
                if seg in _sections:
                    return p + seg.upper() + sep + tail
        return rel

    _orig_unpack = ns["unpack"]
    def _linux_unpack():
        _orig_unpack()
        import re as _re
        w_root = ns["W"].rstrip("/")
        # Upstream kit/ stores the 13 store section subdirectories lowercase on disk, while
        # scripts and JSON files reference them uppercase (Windows NTFS is case-insensitive).
        for parent_rel in _section_parents:
            parent = os.path.join(w_root, parent_rel)
            if not os.path.isdir(parent):
                continue
            for name in list(os.listdir(parent)):
                if name in _sections:
                    src_d = os.path.join(parent, name)
                    dst_d = os.path.join(parent, name.upper())
                    if os.path.isdir(src_d) and not os.path.exists(dst_d):
                        os.rename(src_d, dst_d)
        real_map = {{}}
        for r, ds, fs in os.walk(w_root):
            for name in ds + fs:
                rel = os.path.relpath(os.path.join(r, name), w_root).replace("\\\\", "/")
                real_map[rel.lower()] = rel
        pat = _re.compile(_re.escape(w_root) + r'''/([^"'\\s\\r\\n,;\\)\\]]+)''')
        for r, _, fs in os.walk(w_root):
            for name in fs:
                if not name.endswith((".json", ".tsv", ".py", ".txt")):
                    continue
                p = os.path.join(r, name)
                with open(p, encoding="utf-8", errors="replace") as fh:
                    txt = fh.read()
                if w_root not in txt:
                    continue
                changed = False
                def _fix(m):
                    nonlocal changed
                    rel = m.group(1).replace("\\\\", "/").rstrip("/")
                    actual = real_map.get(rel.lower())
                    if actual and actual != rel:
                        changed = True
                        return w_root + "/" + actual + ("/" if m.group(1).endswith("/") else "")
                    return m.group(0)
                new_txt = pat.sub(_fix, txt)
                if changed:
                    with open(p, "w", encoding="utf-8", newline="") as fh:
                        fh.write(new_txt)
    ns["unpack"] = _linux_unpack

    ns["python"] = _linux_python
    ns["quiet"] = lambda: None

    _orig_get = ns["get"]
    def _linux_get(line):
        parts = line.rstrip("\\r\\n").split("\\t", 1)
        if len(parts) == 2:
            line = _norm_rel(parts[0]) + "\\t" + parts[1] + "\\n"
        return _orig_get(line)
    ns["get"] = _linux_get

    _orig_pic = ns["pic"]
    def _linux_pic(item):
        key, dsts = item
        return _orig_pic((key, [_norm_rel(d) for d in dsts]))
    ns["pic"] = _linux_pic

if __name__ == "__main__":
    try:
        ns["main"]()
    except OSError as e:
        ns["stop"](e)
"""
    dst_path.write_text(wrapper, encoding="utf-8")
    dst_path.chmod(0o755)


def stage_setup_view(
    setup_dir: Path,
    work_dir: Path,
    wssign_bin: Path,
    store_python: Path | None = None,
) -> Path:
    """Create a lightweight staged copy of setup/tools inside work_dir with native Linux
    `wssign` placed at `<tool>/wssign.exe` (and `signtrial.exe` / `vehpack.exe` for
    `leonidacars`) so upstream scripts run unmodified without writing into `mod_dir`.
    """
    view = work_dir / "_setup_view"
    tools_dst = view / "tools"
    if view.exists():
        shutil.rmtree(view)
    tools_dst.mkdir(parents=True, exist_ok=True)

    src_tools = setup_dir / "tools"
    if src_tools.is_dir():
        for entry in src_tools.iterdir():
            dst = tools_dst / entry.name
            if entry.is_dir() and entry.name in WSSIGN_TOOLS:
                shutil.copytree(
                    entry,
                    dst,
                    ignore=shutil.ignore_patterns("wssign.exe", "__pycache__", "*.pyc"),
                )
                ws_exe = dst / "wssign.exe"
                if ws_exe.exists():
                    ws_exe.unlink()
                shutil.copy2(wssign_bin, ws_exe)
                ws_exe.chmod(0o755)
            elif entry.is_dir() and entry.name == "leonidastore":
                dst.mkdir(parents=True, exist_ok=True)
                for child in entry.iterdir():
                    if child.name in ("wssign.exe", "pkg", "store_build.py", "__pycache__"):
                        continue
                    (dst / child.name).symlink_to(child)
                ws_exe = dst / "wssign.exe"
                shutil.copy2(wssign_bin, ws_exe)
                ws_exe.chmod(0o755)
                upstream_sb = entry / "store_build.py"
                if upstream_sb.is_file() and store_python is not None:
                    write_linux_store_build_wrapper(
                        dst / "store_build.py", upstream_sb, store_python
                    )
                elif upstream_sb.is_file():
                    (dst / "store_build.py").symlink_to(upstream_sb)
            elif entry.is_dir() and entry.name == "leonidacars":
                dst.mkdir(parents=True, exist_ok=True)
                for child in entry.iterdir():
                    if child.name in ("signtrial.exe", "vehpack.exe", "__pycache__"):
                        continue
                    (dst / child.name).symlink_to(child)
                for bin_name in ("signtrial.exe", "vehpack.exe"):
                    exe = dst / bin_name
                    shutil.copy2(wssign_bin, exe)
                    exe.chmod(0o755)
            elif entry.is_dir() and entry.name == "topmodels":
                shutil.copytree(
                    entry,
                    dst,
                    ignore=shutil.ignore_patterns("__pycache__", "*.pyc"),
                )
            else:
                dst.symlink_to(entry)

    for extra in ("recipe", "supported.json", "merge.py", "icons.py", "addons.py"):
        src = setup_dir / extra
        if src.exists():
            (view / extra).symlink_to(src)
    return view


def apply_linux_store_hooks(
    setup, store_python: Path, active_groups: list, sigterm_state: dict[str, bool]
) -> None:
    """Adapt upstream `start_store` / `store_stop` for Linux:
    - Uses `store_python` (bundled portable Python or system Python with PIL + numpy).
    - Removes the Windows-only 120-char MAX_PATH restriction on the work folder.
    - Runs `store_build.py` in its own POSIX session so cancellation kills all descendant steps,
      even if the session leader already exited or a descendant ignores SIGTERM.
    """

    def _start_store(c):
        c.store, c.store_job = False, None
        setup.STORE_OFF.clear()
        os.environ["WS_NO_NEW_STORE"] = "1"
        if not c.stores or "new_store" in setup.LEAVE_OUT or not os.path.isdir(setup.STORE_DIR):
            return
        w = os.path.join(c.work, "s")
        shutil.rmtree(w, ignore_errors=True)
        os.makedirs(w)
        free = shutil.disk_usage(c.work).free / 1e9
        if free < setup.STORE_GB:
            return setup.store_note(
                f"{free:.1f} GB free, {setup.STORE_GB} needed",
                f"there was not enough disk space for it ({setup.STORE_GB:.0f} GB)",
            )
        try:
            sigterm_state["defer"] = True
            try:
                with open(os.path.join(w, "store.log"), "w", encoding="utf-8") as f:
                    proc = subprocess.Popen(
                        [
                            str(store_python),
                            "-I",
                            "-X",
                            "utf8",
                            "-B",
                            os.path.join(setup.STORE_DIR, "store_build.py"),
                            setup.VICERPF,
                            os.path.join(setup.HERE, "tools", "studio", "wssign.exe"),
                            c.game,
                            os.path.join(w, "w"),
                            os.path.join(w, "o"),
                        ],
                        stdin=subprocess.DEVNULL,
                        stdout=f,
                        stderr=f,
                        env={
                            **os.environ,
                            "PYTHONDONTWRITEBYTECODE": "1",
                            **({"STORE_GENTLE": "1"} if setup.GENTLE else {}),
                        },
                        start_new_session=True,
                    )
                    active_groups.append((proc.pid, proc))
                    c.store_job = proc
            finally:
                sigterm_state["defer"] = False
                if sigterm_state["pending"]:
                    raise SystemExit("STOPPED: interrupted by SIGTERM")
            if setup.GENTLE:
                c.store_job.wait(3600)
        except (OSError, subprocess.TimeoutExpired) as e:
            setup.store_stop(c)
            setup.store_note(e, "it could not be made")

    def _store_stop(c):
        p = getattr(c, "store_job", None)
        c.store_job = None
        if p is None:
            return
        terminate_process_group(p.pid, p)

    setup.start_store = _start_store
    setup.store_stop = _store_stop


def _pgid_alive(pgid: int) -> bool:
    try:
        os.killpg(pgid, 0)
        return True
    except ProcessLookupError:
        return False
    except PermissionError:
        return True
    except OSError as exc:
        return exc.errno != errno.ESRCH


def terminate_process_group(pgid: int, leader: subprocess.Popen | None = None, grace_sec: float = 5.0) -> None:
    """Terminate an entire POSIX process group, including descendants surviving leader exit or SIGTERM."""
    if pgid <= 1:
        return
    try:
        os.killpg(pgid, signal.SIGTERM)
    except ProcessLookupError:
        pass
    except OSError:
        pass

    deadline = time.monotonic() + grace_sec
    while time.monotonic() < deadline:
        if leader is not None and leader.poll() is None:
            try:
                leader.wait(timeout=0.1)
            except subprocess.TimeoutExpired:
                pass
        if not _pgid_alive(pgid):
            break
        time.sleep(0.1)

    if _pgid_alive(pgid):
        try:
            os.killpg(pgid, signal.SIGKILL)
        except OSError:
            pass
    if leader is not None and leader.poll() is None:
        try:
            leader.kill()
            leader.wait(timeout=5)
        except (OSError, subprocess.SubprocessError):
            pass


def apply_no_wssign_fallback(setup) -> None:
    """Configure upstream setup.py to skip optional wssign-built archives cleanly."""
    setup.STORE_SIGN = ""
    setup.LEAVE_OUT.update(("new_store", "store_cars"))

    def _start_ours_noop(c):
        c.ours = None
        c.no_sign = False

    setup.start_ours = _start_ours_noop
    setup.one_pass = lambda _c, _m: False
    setup.bag_models = lambda c, _m: Path(c.B("bag_models.json")).write_text(
        json.dumps({"data": 0, "common": 0}), encoding="utf-8"
    )
    setup.npc_bags = lambda c, _m: Path(c.B("npc_bags.json")).write_text(
        json.dumps({"data": 0, "common": 0}), encoding="utf-8"
    )
    setup.models_whole = lambda _c, _m: None
    setup.watch_models = lambda c, _m: Path(c.B("watch_models.json")).write_text(
        json.dumps({"data": 0, "common": 0}), encoding="utf-8"
    )
    setup.top_models = lambda c, _m: Path(c.B("top_models.json")).write_text(
        json.dumps({"data": 0, "common": 0}), encoding="utf-8"
    )
    setup.studio_room = lambda c, _m: Path(c.B("studio_room.json")).write_text(
        json.dumps({"data": 0, "common": 0}), encoding="utf-8"
    )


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
    # Upstream 2.4.2 calls cnf(c.mods) unconditionally in step_pack(); PengVIn builds pass
    # mods=None and never target Windows CNF 2.
    mod.cnf = lambda _mods=None: False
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
        description="Build Leonida Outfitters v2.4.2 archives locally for PengVIn ABI 1.8 overlay."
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
        "--wssign",
        default=None,
        help="Optional path to an already-built Linux wssign binary.",
    )
    ap.add_argument(
        "--store-python",
        default=None,
        help="Optional path to a Python 3 binary with Pillow (PIL) and NumPy for building the Decor District store.",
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
    wssign_bin = ensure_wssign(mod_dir, data_dir, args.wssign)
    store_python = find_store_python(mod_dir, args.store_python)

    if staging_dir.exists():
        shutil.rmtree(staging_dir)
    staging_dir.mkdir(parents=True, exist_ok=True)
    work_dir.mkdir(parents=True, exist_ok=True)

    # Run SirReborn's unmodified setup.py build with VICERPF pointing to the Linux binary.
    os.environ["PYTHONDONTWRITEBYTECODE"] = "1"
    sys.dont_write_bytecode = True
    setup = load_upstream_setup(setup_py)
    setup.VICERPF = str(vicerpf_bin)
    active_groups: list[tuple[int, subprocess.Popen]] = []
    sigterm_state = {"defer": False, "pending": False}

    if wssign_bin is not None:
        setup_view = stage_setup_view(setup_py.parent, work_dir, wssign_bin, store_python)
        setup.HERE = str(setup_view)
        setup.SIGN_TOOLS = str(setup_view / "tools" / "storesign")
        setup.TOPS_DIR = str(setup_view / "tools" / "topmodels")
        setup.STORE_DIR = str(setup_view / "tools" / "leonidastore")
        setup.CARS_DIR = str(setup_view / "tools" / "leonidacars")
        has_store_assets = (setup_py.parent / "tools" / "leonidastore" / "store_build.py").is_file()
        if has_store_assets and store_python is not None:
            apply_linux_store_hooks(setup, store_python, active_groups, sigterm_state)
        else:
            if has_store_assets and store_python is None:
                print(
                    "warning: Pillow (PIL) and NumPy are unavailable; leaving out the Decor District store and its two vehicles "
                    "(install the prebuilt release or python3-pil + python3-numpy to include them)",
                    flush=True,
                )
            setup.LEAVE_OUT.update(("new_store", "store_cars"))
    else:
        # Fallback when wssign is unavailable: skip optional store, vehicles, store signage, bags,
        # watches, and studio room (the plugin falls back to its own prop-built room cleanly).
        apply_no_wssign_fallback(setup)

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

    def cleanup_jobs() -> None:
        for pgid, proc in list(active_groups):
            terminate_process_group(pgid, proc)
        active_groups.clear()

    def on_sigterm(_signum, _frame):
        # Defer blocking process-group cleanup to the try/except/finally block, and never
        # interrupt the spawn-to-registration critical section.
        if sigterm_state["defer"]:
            sigterm_state["pending"] = True
            return
        raise SystemExit("STOPPED: interrupted by SIGTERM")

    signal.signal(signal.SIGTERM, on_sigterm)

    def cleanup_failed_staging() -> None:
        cleanup_jobs()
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
    finally:
        cleanup_jobs()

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
