# Leonida Outfitters (Unofficial PengVIn Linux Port)

Unofficial native Linux port of **Leonida Outfitters v2.4.1** by **SirReborn**
([upstream repository](https://github.com/SirReborn/leonida-outfitters)) for
PengVIn native mod ABI **1.8**.

- **Author & copyright:** Copyright (c) 2026 SirReborn. All rights reserved;
  see [LICENSE](LICENSE) and [TERMS.md](TERMS.md). Ported and maintained for
  PengVIn with written permission in
  [SirReborn/leonida-outfitters#11](https://github.com/SirReborn/leonida-outfitters/issues/11).
- **Bug reports:** Report all Linux / PengVIn issues to
  [pengvin-community-mods](https://git.gtahub.st/pengvin-community/pengvin-community-mods),
  not upstream.
- **No re-hosted data:** Upstream `setup/recipe/`, `setup/tools/`,
  `WorldOutfits_places.txt`, and choice-box logo textures are fetched directly
  from SirReborn's official `v2.4.1` GitHub release zip (SHA-256 verified by
  PengVIn's mod browser).

## Features (v2.4.1 — All Editions)

- **Zero-touch ABI 1.8 archive overlays (`src/archives.rs`):** Mounts your
  locally built `pack/wardrobe000` and rebuilt `common.rpf` / `data.rpf` /
  `script.rpf` read-only via `host.files().overlay` — your title folder on disk
  is never modified.
- **Native archive hooks (`src/archives.rs`):** Ports all five `wsarchives`
  hooks to PengVIn's `stage_patch` + ABI 1.6 shared detour chains (`0x8EC200`,
  `0x2756D90`, `0x58A5DF0`, award binder `0x1EB6880` for stock payouts, and
  unlock save writer `0x2B26290` skipping `0x80` transient entries so the 4
  save pages (60,000 saved unlocks) are not wasted when the full unlock table
  exceeds 60,000 entries), gated on title build `1.0.2.1`.
- **Native Leonida Outfitters pages & runtime (`plugin/`, `compat/lo_pause_row.cpp`, `src/overlay.rs`):**
  - Inserts the **Leonida Outfitters** pause-menu row via ABI 1.6 chained detour
    on `0x4062610` (plus an optional rebindable PengVIn hotkey action
    `open_wardrobe_studio`).
  - Renders the choice box (Clothes / Salon / Tattoo Parlor) and toasts on
    PengVIn's GPU-composited `Overlay`.
  - Runs the native Wardrobe (with 4,000+ of the title's own clothes and Saved
    Outfits), Hair & Salon, and Tattoo Parlor pages inside the furnished studio
    room (built natively via Linux `wssign`, with prop-room fallback).
  - Includes the **13-room Decor District store** (with store staff, vault
    displays, and custom interiors), its **two custom vehicles** (Paragon out
    front and Sanchez on the lift), **unlock repair** for saves that dropped
    unlocks on 2.2.0–2.3.3, weapon-wheel **Clothes** page, pistols sitting in
    worn shoulder holsters, owned-index hooks, multi-piece takeoff, Take Off
    All, Remove All Tattoos, Wear Styles, collectible bulletproof vests,
    contact lenses, separate makeup slots, real-salon views and prompts,
    left-hand ring framing, right-click zoom-out, no-filler, body-hide, payout
    fix, free tattoo removal, tattoo overlap replacement, and cash-list sum
    guard.
- **Native WorldOutfits (`worldoutfits/`):** Runs all 537 world outfit pickup
  locations (lockers, racks, bags, boxes, trash cans, native prompts, popups,
  and outfit wear) natively on Linux, persisting state in `host.data_dir()`.
- **Linux pack builder (`scripts/build-pack.py`):** Uses native Linux `vicerpf`
  (MIT), `wssign` (extended with `keep`, `veh`, and `lists` subcommands), and
  bundled portable Linux Python 3.12 + Pillow + NumPy (or system `python3` with
  `PIL` + `numpy` for source builds) to run SirReborn's unmodified
  `setup/setup.py` locally against your read-only title folder into
  `<data_dir>/built/`, building the Decor District store and its two vehicles,
  cowboy hats, cowboy boots, belt buckles, watches, nail designs, holster
  pistols, furnished studio room, store signage, backpacks, street bags,
  picture lists, and `setup/icons.py`.

> **Note on the private tables:** Per SirReborn's request, this public source
> repository ships only stubs of `plugin/src/tattoooverlap.inc` (tattoos that
> cover each other), `salonslots.inc` (brows, lashes, makeup, contacts, freckles,
> and body hair that move to a slot of their own), `wearkinds.inc` (for the
> off-by-default setting `wear_anything`), `eyerows.inc` (contact lens colors),
> and `sectionbytes.inc` (script patches for the weapon-wheel Clothes page).
> Building from public source succeeds cleanly with those tables stubbed.
> Maintainers building the release binary can pass `LEONIDA_TATTOOOVERLAP_INC`,
> `LEONIDA_SALONSLOTS_INC`, `LEONIDA_WEARKINDS_INC`, `LEONIDA_EYEROWS_INC`, and
> `LEONIDA_SECTIONBYTES_INC` (absolute paths) at build time, without placing the
> files in the repository.
>
> **Left out of this port:**
> - Upstream's opt-in performance report (`[Log] perf`) and GitHub WinHTTP
>   update checker (updates are handled by PengVIn's mod browser; `mod.toml` has
>   `network = false`). All gameplay, store, vehicle, clothing, salon, tattoo,
>   and studio features from upstream v2.4.1 are included.

## Automatic First-Launch Setup (1-Click Prebuilt)

No title files are distributed. When installed via PengVIn's Mod Browser
(prebuilt release), **no manual terminal setup is required**:

1. Install and enable **Leonida Outfitters** in the PengVIn Launcher → **Mods** tab.
2. Click **Play**. On first launch (or after switching the **Pack Edition**
   setting in **Settings → PengVIn → Mods**), a progress window appears while
   the mod automatically builds your local clothing pack, Decor District store,
   and vehicles offline using its bundled Linux `bin/vicerpf`, `bin/wssign`,
   and portable `bin/py/` runtime (~2–4 min, never modifies your title folder on
   disk), and then launches straight into the title with Leonida Outfitters
   already active (no restart required).
3. If you click **Continue in Background**, the title launches immediately and
   notifies you once the pack finishes so it activates on your next launch.

Supported editions (configurable in **Settings → PengVIn → Mods → Leonida Outfitters**):
- `immersive-menu` *(default)* — 537 world outfit pickup spots + full store catalogs + pause-menu Leonida Outfitters pages
- `wardrobe-studio` — pause-menu Leonida Outfitters pages (Clothes / Salon / Tattoo Parlor)
- `immersive` — 537 world outfit pickup spots + 60+ stores, salons, and tattoo parlors (no pause-menu pages)

### Manual / Source-Build CLI (Optional)

If you compiled from source without the bundled `bin/vicerpf` binary (or prefer
building ahead of time from a terminal), run:

```bash
python3 ~/.local/share/PengVIn/mods/leonida-outfitters/scripts/build-pack.py \
  --title-dir /path/to/your/title/folder \
  --edition immersive-menu
```

Requirements for manual source-only builds without bundled `bin/vicerpf` / `bin/py`:
- Python 3.10+ (`python3-pil` and `python3-numpy` for building the Decor
  District store and its two vehicles)
- `git` and `cargo` (used once to build and cache the patched MIT `vicerpf`
  tool in `~/.local/share/PengVIn/mods/.pengvin/data/leonida-outfitters/bin/`,
  or pass `--vicerpf /path/to/vicerpf`).
- Targets title build `1.0.2.1` (`timestamp 1794606036`, image size `0x0B06D000`).
