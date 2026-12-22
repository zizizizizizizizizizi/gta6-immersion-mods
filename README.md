# GTA VI Mod Pack (VODKA + VISE v0.9.0+)

Curated, save-safe, zero-DX12-hook mod pack for GTA VI (`1.0.2.1`) running on `skuza-oss/vodka` + `letilav0/VISE` (`v0.9.0+`; tested on `v0.9.7`).

Every file is SHA-256 verified in [`manifest.json`](manifest.json), with zero shader-cache invalidation and a safe 1-command installer/updater that never overwrites saves, `vodka.exe`, `cache/`, custom radio music, or personal Modmee character presets.

> **For AI agents & automated installers:** Read [`INSTALL-GUIDE.md`](INSTALL-GUIDE.md) and [`manifest.json`](manifest.json) for the exact install, update, preserve-list, and verification workflow.
> **Custom Radio song ideas:** See [`CUSTOM-RADIO-RECOMMENDED-SONGS.md`](CUSTOM-RADIO-RECOMMENDED-SONGS.md) for a curated 92-song, station-mapped list verified absent from GTA VI (bring your own audio files; no copyrighted music is shipped).
> **Want the companion third-party mods too (VISE, ExtendedShops, RunAnywhere, Simple Camera VI, No Filter)?** See [`RECOMMENDED-UPSTREAM-MODS.md`](RECOMMENDED-UPSTREAM-MODS.md) for official upstream links, tested versions, and conflict-free configs.

## Prerequisites

You need an existing working GTA VI (`1.0.2.1`) installation on VODKA with **VISE `v0.9.0+`** installed (including `vise-luau.asi` AND VISE's `scripts/lib/prompt_hub.luau` + `prompt_helpers.luau` in `bin/scripts/lib/` for the PromptHub Luau mods):

- VISE releases: <https://github.com/letilav0/VISE/releases>
- Recommended `bin/vise.ini`: `enable_overlay = false` (keeps Streamline / DLSS-FG / Reflex clean).

## Included Mods (14)

| ID | Mod | Version | Hotkeys / Controls | What It Does |
|---|---|---|---|---|
| `modmee` | **Modmee Character Editor *(Patched)*** | `v0.36.4+bugfix8` | **`F3`** / **`RB + D-Pad Right`** | Live character/body/hair/wardrobe editor (`WS_EX_LAYERED`, zero DX12 hooks). Includes 4 custom patches on top of upstream `v0.36.4`: full body/armpit/leg/pubic/fine hair categories + hair colours, Jason lower-torso vs. pubic hair split, Wardrobe `No clothes (Naked)` support, Lucia/Jason custom body persistence through sleep/pyjamas & showers, 3rd-person camera restore, and hotkeys moved off VODKA's `F5`–`F10`. |
| `no_cig_damage` | **No Cigarette Damage** | `2.1.0` | *(automatic)* | Refunds small smoking HP drain ticks without touching combat, vehicle, fire, fall, or external-attacker damage. |
| `shower_cam_unlock` | **Shower 360° Orbit Camera** | `4.2.0` | **`F2`** / **`Home`** / **`LB + D-Pad Down`** / **`LB + D-Pad Left`** | Smooth 360° safehouse & gym shower orbit camera with 5-ray wall-collision stopping, fixed radian 180° turn, and heartbeat sync with `gym_showers` (`RS` orbit, `LB+RY` zoom, `LB+LY` height, `LB+D-Pad Left` / `Home` 180° turn, `LB+D-Pad Down` / `F2` manual indoor toggle). |
| `gym_showers` | **Gym Bathroom Showers** | `1.1.0` | *(PromptHub)* | Interactive gym, club, and beach showers: detects showerhead fixtures/stalls, spawns 3D water/steam PTFX & spatialized shower audio (`shower_loop.wav`), cleans dirt/blood/sweat while ramping wetness, syncs with `shower_cam_unlock`, and exits cleanly on movement, damage, combat, mission, cutscene, or unload. |
| `unlock_bathrooms` | **Unlock Gender-Gated Bathrooms** | `1.1.0` | *(automatic)* | Opens gender-gated public gym and venue restrooms for both Jason and Lucia while strictly excluding mission, cutscene, and private/safehouse doors, restoring original door states on mission entry or unload. |
| `world_seating` | **World Seating** | `1.1.0` | *(PromptHub)* | Adds sitting prompts across 242 verified cafe/patio chair, armchair, barstool, bench, sofa, and beach lounger props with LOS/occupancy checks, automatic Partner Auto-Sit, and clean stand-up on movement, aiming, damage, wanted level, mission, or unload. |
| `motel_sleep` | **Motel, Hotel & Safehouse Sleeping** | `1.1.0` | *(PromptHub)* | Runtime-only +8h rest across 27 motels/hotels (`$25` verified fee), 14 safehouses (free), indoor beds, and settled bench/chair naps (cooperating with `world_seating`), with cross-tick fade-revocation safety and zero save-file mutations. |
| `aggressive_drive_cam` | **Aggressive Vehicle Camera Follow** | `1.1.0` | *(automatic, tunable `.ini`)* | Strengthens low-speed cornering vehicle auto-center camera follow while yielding cleanly to manual look, reverse, drive-by aiming, first-person, Photo Mode, SimpleCamera, cutscenes, and VODKA `F8` (zero hook conflict). |
| `custom_radio` | **Custom Radio Songs** | `1.1.0` | *(automatic, drop-in folders)* | Drop your own `.mp3`/`.flac`/`.m4a`/`.wav` tracks into `vise-mods/custom-radio/stations/<station>/` (survives VODKA `bin/` swaps) for native 3D car-radio mixing, lock-free 48 kHz streaming, vanilla DJ banter preservation, automatic `Artist - Title` Radio Wheel HUD display, per-track `tracks.ini` loudness normalization, and 100% untouched pass-through when folders are empty. See [`CUSTOM-RADIO-RECOMMENDED-SONGS.md`](CUSTOM-RADIO-RECOMMENDED-SONGS.md). |
| `cutscene_photo_cam` | **Cutscene Photo Mode Free Camera** | `2.4.0` | **`End`** | Unlocks Photo Mode during cutscenes & cinematics, preserves exact pose, upright roll & FOV (zero jump/zoom/roll), and matches GTA VI's native Photo Mode axes & smooth damped sensitivity (`RT/LT` or `E/Q` forward/back, `Left Stick Y` or `W/S` up/down, `Left Stick X` or `A/D` strafe). |
| `innocent_bystander` | **Innocent Bystander Police Blame Fix** | `1.1.0` | **`PageDown`** | Prevents police from blaming you for nearby ambient NPC violence or self-defense while leaving real player-initiated crimes and missions untouched. |
| `snappy_menus` | **Snappy / Fast Menus** | `2.3.0` | **`ScrollLock`** | Truly instant 1–2 frame Pause open (all 9 sub-screens), Pause ↔ Map switches, shop transitions, 1 ms menu blur, and 8-frame Scaleform fast-forward while strictly excluding loading screens, cutscenes, Photo Mode, ATMs, player switches, alert popups, and long holds. |
| `better_atm` | **Better ATM** | `3.0.0` | *(automatic at ATMs)* | Pure native ATM stepper fix (no overlay, works seamlessly with controller): enforces `$100` minimum discrete steps (configurable, never `$1`) with a calm `$100`/`$500`/`$1,000` hold ramp that never snaps back on release + re-press, while strictly honoring GTA VI's live dynamic withdrawal limit and bank capacity. |
| `partner_hurry` | **Partner Hurry Into Car** | `1.1.0` | *(automatic, freeroam)* | When you jog/sprint into a car in freeroam, your partner (Jason/Lucia) full-sprints to the car and climbs in 1.4× faster; walking casually stays vanilla. Strictly off during missions and cutscenes. |

## Quick Install or Update

1. Make sure **`vodka.exe` is closed**.
2. Clone once (or `git pull` for future updates):
   ```powershell
   git clone https://github.com/zizizizizizizizizizi/gta6-mod-pack.git
   cd gta6-mod-pack
   ```
3. Preview with `-DryRun`, then install/update (replace the path with your VODKA folder):
   ```powershell
   .\Install-Or-Update.ps1 -InstallRoot "C:\Games\GTA6-Vodka" -DryRun
   .\Install-Or-Update.ps1 -InstallRoot "C:\Games\GTA6-Vodka"
   ```
   Or double-click **`Update-Mods.bat`**.
   - To install only specific mods: pass `-Mods modmee,shower_cam_unlock` (comma-separated IDs from the table above).
   - Existing `.ini` configs are **preserved** on updates; pass `-ForceConfigs` only if you want default `.ini` settings overwritten.

## Source Code & Licensing

- **First-party plugins & Luau scripts** (`CutscenePhotoCam`, `InnocentBystander`, `SnappyMenus`, `BetterAtm`, `AggressiveDriveCam`, `CustomRadio`, `no_cig_damage`, `shower_cam_unlock`, `partner_hurry`, `gym_showers`, `unlock_bathrooms`, `world_seating`, `motel_sleep`): full source included under `src/` and `pack/bin/scripts/`.
- **Modmee Character Editor** (`modmee.asi`, `modmee_core.dll`): compiled from upstream [`Modmee/modmee-character-editor`](https://github.com/Modmee/modmee-character-editor) `v0.36.4` (`f7a3d8f3`) under **GPL-3.0** ([`LICENSES/GPL-3.0-MODMEE.txt`](LICENSES/GPL-3.0-MODMEE.txt)) with all 4 custom patches included in [`patches/modmee/`](patches/modmee/).
