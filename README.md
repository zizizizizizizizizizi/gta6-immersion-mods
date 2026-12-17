# GTA VI Mod Pack (VODKA + VISE v0.6.2+)

Curated, save-safe, zero-DX12-hook mod pack for GTA VI (`1.0.2.1`) running on `skuza-oss/vodka` + `letilav0/VISE` (`v0.6.2+`).

Every file is SHA-256 verified in [`manifest.json`](manifest.json), with zero shader-cache invalidation and a safe 1-command installer/updater that never overwrites saves, `vodka.exe`, `cache/`, or personal Modmee character presets.

> **For AI agents & automated installers:** Read [`INSTALL-GUIDE.md`](INSTALL-GUIDE.md) and [`manifest.json`](manifest.json) for the exact install, update, preserve-list, and verification workflow.
> **Want the companion third-party mods too (VISE, ExtendedShops, RunAnywhere, Simple Camera VI, No Filter)?** See [`RECOMMENDED-UPSTREAM-MODS.md`](RECOMMENDED-UPSTREAM-MODS.md) for official upstream links, tested versions, and conflict-free configs.

## Prerequisites

You need an existing working GTA VI (`1.0.2.1`) installation on VODKA with **VISE `v0.6.2+`** installed (including `vise-luau.asi` for the Luau scripts):

- VISE releases: <https://github.com/letilav0/VISE/releases>
- Recommended `bin/vise.ini`: `enable_overlay = false` (keeps Streamline / DLSS-FG / Reflex clean).

## Included Mods (8)

| ID | Mod | Version | Hotkeys / Controls | What It Does |
|---|---|---|---|---|
| `modmee` | **Modmee Character Editor *(Patched)*** | `v0.36.4+bugfix8` | **`F3`** / **`RB + D-Pad Right`** | Live character/body/hair/wardrobe editor (`WS_EX_LAYERED`, zero DX12 hooks). Includes 4 custom patches on top of upstream `v0.36.4`: full body/armpit/leg/pubic/fine hair categories + hair colours, Jason lower-torso vs. pubic hair split, Wardrobe `No clothes (Naked)` support, Lucia/Jason custom body persistence through sleep/pyjamas & showers, 3rd-person camera restore, and hotkeys moved off VODKA's `F5`–`F10`. |
| `no_cig_damage` | **No Cigarette Damage** | `2.1.0` | *(automatic)* | Refunds small smoking HP drain ticks without touching combat, vehicle, fire, fall, or external-attacker damage. |
| `shower_cam_unlock` | **Shower 360° Orbit Camera** | `4.1.0` | **`F2`** / **`Home`** / **`LB + D-Pad Down`** / **`LB + D-Pad Left`** | Smooth 360° safehouse shower orbit camera with 5-ray wall-collision stopping so the camera stops cleanly at bathroom walls instead of clipping through them (`RS` orbit, `LB+RY` zoom, `LB+LY` height, `LB+D-Pad Left` / `Home` 180° turn, `LB+D-Pad Down` / `F2` manual indoor toggle). |
| `cutscene_photo_cam` | **Cutscene Photo Mode Free Camera** | `2.3.0` | **`End`** | Unlocks Photo Mode during cutscenes & cinematics, preserves the exact cinematic camera pose, upright roll & FOV (fixing the 2nd+ cutscene 90° CCW roll bug and zero jump/zoom), and enables natural camera-local free-cam movement (`Left Stick + LT/RT` / `WASD + Q/E`) instead of orbiting a distant pivot. |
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

- **First-party plugins & Luau scripts** (`CutscenePhotoCam`, `InnocentBystander`, `SnappyMenus`, `BetterAtm`, `no_cig_damage`, `shower_cam_unlock`, `partner_hurry`): full source included under `src/` and `pack/bin/scripts/`.
- **Modmee Character Editor** (`modmee.asi`, `modmee_core.dll`): compiled from upstream [`Modmee/modmee-character-editor`](https://github.com/Modmee/modmee-character-editor) `v0.36.4` (`f7a3d8f3`) under **GPL-3.0** ([`LICENSES/GPL-3.0-MODMEE.txt`](LICENSES/GPL-3.0-MODMEE.txt)) with all 4 custom patches included in [`patches/modmee/`](patches/modmee/).
