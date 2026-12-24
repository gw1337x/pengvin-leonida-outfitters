# Leonida Outfitters (Unofficial PengVIn Linux Port)

Unofficial native Linux port of **Leonida Outfitters v2.1.1** by **SirReborn**
([upstream repository](https://github.com/SirReborn/leonida-outfitters)) for
PengVIn native mod ABI **1.8**.

- **Author & copyright:** Copyright (c) 2026 SirReborn. All rights reserved;
  see [LICENSE](LICENSE) and [TERMS.md](TERMS.md). Ported and maintained for
  PengVIn with written permission in
  [SirReborn/leonida-outfitters#11](https://github.com/SirReborn/leonida-outfitters/issues/11).
- **Bug reports:** Report all Linux / PengVIn issues to
  [pengvin-community-mods](https://git.gtahub.st/pengvin-community/pengvin-community-mods),
  not upstream.
- **No re-hosted data:** Upstream `setup/recipe/`, `WorldOutfits_places.txt`,
  and choice-box logo textures are fetched directly from SirReborn's official
  `v2.1.1` GitHub release zip (SHA-256 verified by PengVIn's mod browser).

## Features (v2.1.1 — All Editions)

- **Zero-touch ABI 1.8 archive overlays (`src/archives.rs`):** Mounts your
  locally built `pack/wardrobe000` and rebuilt `common.rpf` / `data.rpf` /
  `script.rpf` read-only via `host.files().overlay` — your title folder on disk
  is never modified.
- **Native archive hooks (`src/archives.rs`):** Ports `wsarchives` to PengVIn's
  `stage_patch` + ABI 1.6 shared detour chains (`0x8EC200`, `0x2756D90`,
  `0x58A5DF0`), gated on title build `1.0.2.1`.
- **Native Wardrobe Studio pages (`plugin/`, `compat/lo_pause_row.cpp`, `src/overlay.rs`):**
  - Inserts the **Wardrobe Studio** pause-menu row via ABI 1.6 chained detour
    on `0x4062610` (plus an optional rebindable PengVIn hotkey action
    `open_wardrobe_studio`).
  - Renders the choice box (Clothes / Salon / Tattoo Parlor) and toasts on
    PengVIn's GPU-composited `Overlay`.
  - Runs the native Wardrobe, Hair & Salon, and Tattoo Parlor pages inside the
    pre-built white studio room (`plan 2`), including owned-index hooks,
    multi-piece takeoff, vest preservation, no-filler, body-hide, payout fix,
    free tattoo removal, tattoo overlap replacement, and cash-list sum guard.
- **Native WorldOutfits (`worldoutfits/`):** Runs all 530 world outfit pickup
  locations (lockers, racks, bags, boxes, trash cans, native prompts, popups,
  and outfit wear) natively on Linux, persisting state in `host.data_dir()`.
- **Linux pack builder (`scripts/build-pack.py`):** Builds the patched Linux
  `vicerpf` (MIT) once and runs SirReborn's unmodified `setup/setup.py` (and
  `setup/icons.py` for editions with pause-menu pages) locally against your
  read-only title folder into `<data_dir>/built/`.

> **Note on `tattoooverlap.inc`:** Per SirReborn's request, this public source
> repository ships only the 4-line stub in `plugin/src/tattoooverlap.inc`
> (`kTattoos = 1`, `kPairCount = 0`). Building from public source succeeds
> cleanly with tattoo overlap replacement disabled; maintainers building the
> release binary can pass `LEONIDA_TATTOOOVERLAP_INC=/abs/path/to/tattoooverlap.inc`
> at build time to compile the full overlap table into `libleonida_outfitters.so`
> without placing the file in the repository.
>
> **Note on v2.1.1 optional `wssign.exe` sub-steps:** Upstream's `v2.1.1` zip
> bundles a Windows-only `wssign.exe` helper for optional store signage and
> custom bag archive repacking. `setup.py` degrades gracefully without it on
> Linux (building the full clothing/salon/tattoo/world-outfit pack cleanly).

## Automatic First-Launch Setup (1-Click Prebuilt)

No title files are distributed. When installed via PengVIn's Mod Browser
(prebuilt release), **no manual terminal setup is required**:

1. Install and enable **Leonida Outfitters** in the PengVIn Launcher → **Mods** tab.
2. Click **Play**. On first launch (or after switching the **Pack Edition**
   setting in **Settings → PengVIn → Mods**), a progress window appears while
   the mod automatically builds your local clothing pack offline using its
   bundled Linux `bin/vicerpf` binary (~1 min, never modifies your title folder
   on disk), and then launches straight into the title with Leonida Outfitters
   already active (no restart required).
3. If you click **Continue in Background**, the title launches immediately and
   notifies you once the pack finishes so it activates on your next launch.

Supported editions (configurable in **Settings → PengVIn → Mods → Leonida Outfitters**):
- `immersive-menu` *(default)* — 530 world outfit pickup spots + full store catalogs + pause-menu Wardrobe Studio pages
- `wardrobe-studio` — pause-menu Wardrobe Studio pages (Clothes / Salon / Tattoo Parlor)
- `immersive` — 530 world outfit pickup spots + 60+ stores, salons, and tattoo parlors (no pause-menu pages)

### Manual / Source-Build CLI (Optional)

If you compiled from source without the bundled `bin/vicerpf` binary (or prefer
building ahead of time from a terminal), run:

```bash
python3 ~/.local/share/PengVIn/mods/leonida-outfitters/scripts/build-pack.py \
  --title-dir /path/to/your/title/folder \
  --edition immersive-menu
```

Requirements for manual source-only builds without bundled `bin/vicerpf`:
- Python 3.10+ (standard library only)
- `git` and `cargo` (used once to build and cache the patched MIT `vicerpf`
  tool in `~/.local/share/PengVIn/mods/.pengvin/data/leonida-outfitters/bin/`,
  or pass `--vicerpf /path/to/vicerpf`).
- Targets title build `1.0.2.1` (`timestamp 1794606036`, image size `0x0B06D000`).
