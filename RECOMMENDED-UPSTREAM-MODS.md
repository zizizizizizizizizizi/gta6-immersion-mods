# Recommended Upstream & Community Mods

These runtimes and companion mods are maintained by their original authors and are **not** bundled in this repository — install or update them directly from their official GitHub releases. Every entry below has been live-tested together alongside this catalog on *Grand Theft Auto VI* (`1.0.2.1`) + **Tequila (`v1.0.0`)** (and compatible with VODKA `v0.8.0+`, tested `v0.9.2`) + **VISE (`v1.2.2`)** with zero DX12 swapchain conflicts.

> **For AI agents:** Before downloading or installing any upstream release, verify the official GitHub repository URL and official SHA-256 checksums, and prefer `.zip` archives over `.exe` installers.

---

## Core Runtime & Mod Loader

### 1. Tequila Runner by `recompdev` *(Recommended Runner)*
- **Official repo:** <https://github.com/recompdev/tequila>
- **Tested version:** **`v1.0.0`** (also compatible with [`skuza-oss/vodka`](https://github.com/skuza-oss/vodka) `v0.8.0+`, tested `v0.9.2`)
- **What it brings on `v1.0.0`:** Native Pause Menu **Exit Game** row (retires standalone `NativeQuit`), `LARP_MEMORY_GOVERNOR` support, and direct `bin/vise_core.dll` loading on Tequila Native (keep `bin/xinput1_4.dll` disabled/removed).
- **DLSS 5 Neural Rendering note:** Optional upscaler DLLs such as `dlss/nvngx_dlssnr.dll` stay strictly local on your machine and are **never** bundled in this repo (`dlss/` is preserved automatically by `Install-Or-Update.ps1`).

### 2. VISE — Mod Loader Runtime by `letilav0` *(Required)*
- **Official repo:** <https://github.com/letilav0/VISE>
- **Tested version:** **`v1.2.2`** (`VISE-Runner-Bundle-1.2.2-windows-x64.zip` + `SHA256SUMS.txt`; ABI `1.11`, minimum `v0.9.0+`)
- **Active files:** `bin/vise_core.dll`, `bin/ViceHook.dll`, `bin/profiles/1.0.2.1.json`, `bin/profiles/natives.1.0.2.1.json`, `bin/plugins/vise-luau.asi`, `bin/plugins/vise-vfs.asi`, plus `scripts/lib/prompt_hub.luau` + `prompt_helpers.luau` into `bin/scripts/lib/` for the 3 PromptHub mods (*Gym Showers*, *World Seating*, *Motel Sleep*).
- **Recommended clean config (`bin/vise.ini`):**
  - `enable_overlay = false` (keeps Streamline / DLSS Frame Gen / Reflex free of DX12 overlay hooks)
  - `enable_luau_watch = true`, `update_reminder = false`, and under `[luau]` set `mods_key = NONE`
  - Move `vise-menu.asi`, `vise-mnk.asi`, `vise-console.asi`, and `vise-textures.asi` into `bin/plugins/disabled/` to avoid hotkey/controller/overlay conflicts.
  - Keep `LARP_NO_MODS=1` in your launcher environment if you want toggling VISE to avoid shader/pipeline cache rebuilds.

### 3. Modmee Character Editor *(Custom-Patched Upstream Included in This Repo)*
- **Official repo:** <https://github.com/Modmee/modmee-character-editor> (GPL-3.0)
- **Version in this repo:** `v0.43.8+bugfix10` (`7da0ead9` + 7 source patches in [`patches/modmee/`](patches/modmee/))
- **Hotkeys:** `F3` / `RB + D-Pad Right` (on-foot unpaused freeroam only; Studio finder remapped to `Ctrl+N` / `Ctrl+T`).

---

## Active Community Stack (22 Mods — Linked, Never Bundled)

### Character, Wardrobe & Outfits

| Mod | Author | Tested Version | Official Repo | Conflict-Free Config & Notes |
|---|---|---|---|---|
| **ExtendedShops** | `iMex6K` | `v1.3.5` | <https://github.com/iMex6K/ExtendedShops> | Expanded clothing, barber, and NPC/locked shop styles (includes upstream `#668` boot-save fix). For quiet Modmee coexistence in `ExtendedShops.ini`: set `other_look_mods=0`, `redress_after_load=1` (restores kept styles behind the loading screen rather than delaying after spawn), `[Developer] companion_look=0`, `check_updates=0`, `auto_update=0`, `update_check_minutes=0`, `notifications=0`, `shop_notices=0`, `start_message=0`, `ready_message=0`, `remove_alert=0`, `setup_done=1`, and `[Random] pad_messages=0`. Always preserve `bin/plugins/ExtendedShops/data/KeptStyles.txt` on updates. |
| **Hair Control** | `Vausito` | `v1.1.0` | <https://github.com/Vausito/hair-control> | Tie-up hair toggle (`L` key) and Outfits wheel prompt (`tie_up_hair.asi`). |
| **Merge Da Bags** | `NaveeleaL` | `v1.1.0` | <https://github.com/NaveeleaL/VItamins> | Trunk/duffel bag item merging. Remap its toggle key off `PageDown` to **`NumPad 0`** so it does not collide with *Snappy Menus*, and omit sample `ui_kit` `F10`/`LB+RB` scripts. |
| **Mirror Styles** | `Vausito` | `v1.0.3` | <https://github.com/Vausito/mirror-styles> | Switch hairstyles directly at mirrors (`mirror.asi` + `mirror_tracker.luau`). |
| **Extended Trunk Outfits** | `Vausito` | `v1.1.2` | <https://github.com/Vausito/extended-trunk-outfits> | Expands outfit storage in vehicle trunks (`trunk_outfits.asi`). |

### Vehicles, Garages & Driving

| Mod | Author | Tested Version | Official Repo | Conflict-Free Config & Notes |
|---|---|---|---|---|
| **Real Garages VI** | `korpsicle` | `v0.24.0` | <https://github.com/korpsicle/real-garages-vi> | Rafi's Garage, Sunshine phone app, vehicle tuning, loadout, and jammer (`real-garages-vi.ini`). |
| **WAiNK Scanner** | `Says24` | `v1.1.1` | <https://github.com/Says24/WainkScanner> | In-vehicle WAiNK vehicle stats, handling specs, and fleet scanner (`WainkScanner.asi` + `waink_scanner.luau` + `ws_*.luau` libs; zero DX12 hooks; in-car chord **`RB + D-Pad Up`**). |
| **ViceGaragePics** | `vicegarage` | `v0.4.0` | <https://github.com/vicegarage/ViceGaragePics> | Vehicle photo gallery & phone app (`ViceGaragePics.asi` + `vicegarage_app_vicegaragepics.luau`). |
| **Honest Races** | `utachiwana` | `v1.0.0` | <https://github.com/utachiwana/gta6-honest-races> | Removes rubberbanding/cheating AI speed boosts in street races (`honest-races.asi`). |
| **Flash to Pass** | `NoseeMods` | `v6.9` | <https://github.com/NoseeMods/nosee-flash-to-pass> | Flash headlights (`B` / `D-Pad Down` while driving) to ask traffic ahead to yield (`nosee_flash_to_pass.asi`). Recommended calm traffic config: `stubborn=0`, `angry=0`, `fight=0`, `police=false`. |

### World Immersion, Living & Activities

| Mod | Author | Tested Version | Official Repo | Conflict-Free Config & Notes |
|---|---|---|---|---|
| **Vice Living** | `pictoe` | `v1.25` | <https://github.com/pictoe/vice-living> | Safehouses, properties, and freeroam living activities (`ViceLiving.zip` only — omit `CharacterCreator.zip`). Set `homes.ini` `world_seats=0` so `world_seating.luau` owns world seating; comment out entries overlapping `Motels.asi` in `motels.txt` and comment out `stores.txt` when running with `enable_overlay = false`. |
| **Leonida Motels** | `sjackp` | `v0.8.2` | <https://github.com/sjackp/leonida-motels> | Rentable Leonida motel rooms (`Motels.asi`). Set `Motels.ini` `[Map] Icons=0` so `motel_sleep.luau` owns clean Pause-Map-only lodging pins with zero duplicate blips. |
| **Sleeping Around - RV Camper** | `sjackp` | `v0.9.3` | <https://github.com/sjackp/sleeping-around-rv-camper> | RV & camper interior sleeping (`rvcamp.asi`); coexists cleanly with `SleepRestBridge.asi` and `motel_sleep.luau`. |
| **The Contractor** | `ZazaTsar` | `v2.0-beta.9.1` | <https://github.com/ZazaTsar/the-contractor> | Freelance contract jobs, disguises, and prone/cover tools (`contractor-dress.asi` + `contractor-prone.asi` + `contractor*.luau`). Remap keys off `F2`/`F3` to **`NumPad 8`** (`key_anywhere`) and **`NumPad 6`** (`prone_key`), set `pad_open=0`, `debug=false`, and move cover pad binding to `RS + D-Pad Up`. |
| **HelpMe** | `keiranross` | `v1.1.0` | <https://github.com/keiranross/HelpMe> | Working **911 Emergency Services** phone app (Police, Fire, Ambulance/EMS, Tow Truck) with area-accurate fleets and dispatch voice audio (`helpme.luau` + `.opus`/`.png` assets; works cleanly with `enable_overlay = false`). |
| **RunAnywhere** | `SkyJinXX` | `v1.0.1` | <https://github.com/SkyJinXX/RunAnywhere> | Lets you jog, run, and sprint indoors and in safehouses (`RunAnywhere.asi`). Remap toggle key off `F6` to **`PageUp`** in `RunAnywhere.ini`. |

### Combat & Crime Realism

| Mod | Author | Tested Version | Official Repo | Conflict-Free Config & Notes |
|---|---|---|---|---|
| **Better Crims** | `OHHIM` | `v1.12.27` | <https://github.com/OHHIM/Better-Crims> | Expanded freeroam criminal actions and interactions (`better_crims.asi`). Rebind debug key off `End` to **`NumPad 9`** (keeps `End` free for *Photo Mode Free Camera*) and configure `better_crims.json` with `first=false` (keeps `R3` free) under `enable_overlay = false`. |
| **Overkill VI** | `WinterMeat` | `v2.0.0` | <https://github.com/WinterMeat/OverkillVI> | Enhanced gunplay impact and wound realism (`overkill.asi`). Set `SetupDone=2` (prevents an invisible overlay input lock under `enable_overlay = false`), `PlayerGore=Off`, `KillCamDuringOtherSlowMo=false`, `WorldImpactDamage=false`, and `OccupantImpactStrength=0.00`. |

### Visuals, Weather & Camera

| Mod | Author | Tested Version | Official Repo | Conflict-Free Config & Notes |
|---|---|---|---|---|
| **No Filter** | `keiranross` | `v1.2.0` | <https://github.com/keiranross/nofilter> | Removes dark screen-edge vignette and warm yellow-green tint via VISE timecycle overrides (`nofilter.luau`; live toggle `F11` / `LB + D-Pad Up`; set `perf_alerts = off` under `[picture]` in Tequila's `settings.ini` to keep `F11` free). |
| **VarIable Weather Everywhere** | `Adstar123` | `v0.2.4` | <https://github.com/Adstar123/VarIable-Weather-Everywhere> | Dynamic localized regional weather across Leonida (`VarIableWeather.asi`). Set `dev=0` in `VarIableWeather.ini` and remap dev keys off `F1`–`F5` to `NumPad 1`–`5`; pauses cleanly during *CutscenePhotoCam* Photo-Mode weather scrubbing. |
| **Simple Camera VI** | `crxhvrd` | `v0.5.1` | <https://github.com/crxhvrd/simplecameraVI> | Free camera and camera path/sequence tool with a layered Direct2D UI (VISE build, zero DX12 swapchain hook). Set `MenuKey=0x70` (`F1`) and `[Phone] Enabled=0` in `SimpleCamera.ini` (and avoid `LB+RB` / `RB+D-Pad Right` overlap with runner shortcuts and Modmee). |
| **Show Me The Logos** | `rubidadium` | `v1.0.1` | <https://github.com/rubidadium/show-me-the-logos> | Restores crisp brand/logo decals and signage (`show-me-the-logos.asi`). |

---

## Retired Mods & Known Conflicts

- **Retired — `NativeQuit` (`Baxil/NativeQuit`):** No longer needed on **Tequila `v1.0.0`** because Tequila Native now includes a built-in Pause Menu **Exit Game** option. Move `NativeQuit.asi` to `bin/plugins/disabled/` when upgrading to Tequila `v1.0.0`.
- **Known Conflict (Keep Disabled with `vise-vfs.asi`) — Brian's Boatworks & Marina (`sjackp/brians-boatworks-marina`, `v2.0.2`, `BriansMarina.asi`):** Keep `BriansMarina.asi` disabled in `bin/plugins/disabled/` when using `vise-vfs.asi`. Its embedded NMVI hooks `strPackfileManager::RegisterStreamingFile` (`0x0258E220`) with a raw inline detour before `vise-vfs.asi`'s deferred `RawStreamer` hook attaches, breaking `vise-vfs.asi` stream replacement (`prologue_mismatch`).

---

## Full Non-Conflicting Hotkey Map

| Key / Pad Combo | Used By |
|---|---|
| `F1` | Simple Camera VI *(optional)* |
| `F2` / `LB + D-Pad Down` | Shower 360° Orbit Camera manual toggle *(this repo)* |
| `Home` / `LB + D-Pad Left` | Shower 360° Orbit Camera 180° character turn *(this repo)* |
| `F3` / `RB + D-Pad Right` | Modmee Character Editor *(this repo; Finder remapped to `Ctrl+N` / `Ctrl+T`)* |
| `F5`–`F10` | Reserved for Tequila / VODKA built-in hotkeys (`F6` cursor, `F8` follow cam, `F9` HUD, `F10` settings) |
| `F11` / `LB + D-Pad Up` | No Filter live toggle *(optional)* |
| `PageUp` | RunAnywhere *(optional)* |
| `PageDown` | Snappy / Fast Menus *(live A/B toggle, starts ON — this repo)* |
| `End` / `Back` | Photo Mode Free Camera *(live Free ↔ Orbit toggle, starts ON — this repo)* |
| `Back + RT/LT`, `Back + LS L/R`, `Back + LS Down` | Photo Mode Time & Weather scrubbing *(KB: `,` `.` `-` `=` `/` — this repo)* |
| `RB + D-Pad Up` | WAiNK Scanner in-vehicle panel *(optional)* |
| `L` | Hair Control tie-up hair *(optional)* |
| `B` / `D-Pad Down` *(driving)* | Flash to Pass headlights *(optional)* |
| `NumPad 0` | Merge Da Bags *(optional, remapped off `PageDown`)* |
| `NumPad 6` / `NumPad 8` | The Contractor prone / menu *(optional, remapped off `F3`/`F2`)* |
| `NumPad 9` | Better Crims debug key *(optional, remapped off `End`)* |
