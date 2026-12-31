# Leonida Outfitters

Wear what the NPCs wear in single-player story mode: **24,000+ clothing pieces**, **3,100 full outfits**, **2,800+ salon looks**, **1,500+ tattoos**, **230 handcrafted pieces**, and a custom **13-room flagship store in Decor District** — ported natively to Linux for PengVIn from **Leonida Outfitters v2.4.1** by **SirReborn**.

## Highlights

- **Thirteen Rooms in Decor District:** Walk straight through the front door. Every room carries its own style, the back vault is open, and our own stitched green-hide and brass **Paragon** is parked outside while the **Sanchez** sits on the lift in the race room.
- **NPC Clothes & Outfits:** 24,000+ pieces and 3,100 full outfits for Jason and Lucia — reviewed by hand, properly named with colours, re-sorted into clean categories, camera-fixed, and tagged with a small pink corner so you can tell added pieces from the title's own.
- **Made by Us (230 pieces):** 86 cowboy hats in straw and felt, 23 pairs of cowboy boots, 8 belt buckles, custom watches, and 111 nail designs.
- **Salon & Tattoo Parlor:** 2,800+ hair, beard, makeup, nail, contact lens, and piercing looks plus 1,500+ tattoos, with separate makeup slots, contact lens colours, and **Remove All Tattoos**.
- **The Details:** A **Clothes** tab on the weapon wheel to slip pieces on and off anywhere, pistols sitting inside worn shoulder holsters, **Wear Styles** (tucked, open, rolled), **Take Off All**, **Saved Outfits**, 537 world outfit spots to discover, and a furnished photo studio.

## Pick Your Edition

Switch editions anytime in **Settings → PengVIn → Mods → Leonida Outfitters**:

- **Immersive + Pause Menu** *(default)* — 60+ stores, salons, tattoo parlors, the Decor District store, 537 world outfit spots, plus the pause-menu pages at store prices.
- **Wardrobe Studio** — Free catalog in the pause menu wherever you stand, with its own furnished studio.
- **Immersive** — Stores, the Decor District store, salons, tattoo parlors, and 537 world outfit spots (no pause-menu pages).

## First-Launch Setup

No title files are distributed. When you click **Play** for the first time (or after changing your edition), a progress window appears while Leonida Outfitters builds your local clothing pack, Decor District store, and vehicles offline from your own title folder (~3–7 minutes). Your title folder on disk is never modified — everything mounts read-only through PengVIn.

Click **Continue in Background** if you want to play right away; the mod will activate automatically on your next launch once the build finishes.

## Controls & Tips

- **Pause → Leonida Outfitters** *(or bind a hotkey in PengVIn Settings)* opens Clothes, Salon, and Tattoo Parlor.
- **Up / Down** in Clothes changes a piece's **Wear Style** when it has more than one.
- **Hold Take Off All** in Clothes undresses down to underwear; **Hold Remove All Tattoos** clears all tattoos at once.
- **Left / Right mouse button** zooms in and out in Clothes, Salon, and Tattoo Parlor; press **H** at nails to switch hands or feet.
- **Weapon Wheel → Clothes** toggles worn pieces on the fly.
- **E / gamepad interact** picks up outfits at any of the 537 world outfit locations.

## Compatibility & Notes

- **Title version:** Built for story mode build `1.0.2.1`.
- **Save safety:** Includes v2.4.1 unlock repair for saves affected by earlier 2.2.0–2.3.3 releases.
- **Kerosene:** If outfits keep reverting, turn off **Keep It On** under *Player → Model Changer → Wear Their Look*.
- **Overknees:** Currently incompatible due to shared model/decoration slot collisions.
- **Credits & bug reports:** Copyright © 2026 SirReborn ([upstream](https://github.com/SirReborn/leonida-outfitters); see [LICENSE](LICENSE) and [TERMS.md](TERMS.md)). Unofficial PengVIn port maintained with author permission ([upstream #11](https://github.com/SirReborn/leonida-outfitters/issues/11)). Please report Linux / PengVIn issues to [pengvin-community-mods](https://git.gtahub.st/pengvin-community/pengvin-community-mods), not upstream.

## Building from Source (Optional)

Prebuilt releases bundle everything needed for 1-click setup (`bin/vicerpf`, `bin/wssign`, and a portable Python runtime). If you compile from source instead, you can also run the pack builder manually:

```bash
python3 ~/.local/share/PengVIn/mods/leonida-outfitters/scripts/build-pack.py \
  --title-dir /path/to/your/title/folder \
  --edition immersive-menu
```

Source builds require Python 3.10+ with `python3-pil` and `python3-numpy` (for the Decor District store and vehicles), plus `git` and `cargo`. Per upstream's request, the public repository carries stubs for the five private data tables (`plugin/src/*.inc`); prebuilt releases include the author-provided tables.
