# Manual & Agent Installation Guide

This guide explains how a human or AI coding agent can pick, install, update, verify, or uninstall **any individual mod** (or all mods) from `gta6-immersion-mods` safely and deterministically.

## 1. Machine-Readable Source of Truth

Always read [`manifest.json`](manifest.json) first. It contains:
- `pack_version` and `requires.vise_min_version` (`0.9.0`; tested on **`1.2.2`** with **Tequila `v1.0.0`**)
- Every mod's `id`, `category`, `name`, `version`, `hotkeys`, `requires_prompt_hub`, `optional_synergies`, `summary`, and `files[]` (`pack_rel`, `install_rel`, `sha256`, `preserve_if_exists`)
- `preserve_paths_never_overwrite`: paths in the user's game folder that must **never** be modified or deleted.

## 2. Preflight Checks Before Installing or Updating

1. Locate the user's Tequila or VODKA installation root `<InstallRoot>` (the folder containing `bin\tequila.exe` or `bin\vodka.exe`).
2. Confirm `tequila.exe` / `vodka.exe` is **not running** before copying files.
3. Confirm **VISE `v0.9.0+`** (tested on **`v1.2.2`**) is installed from [`letilav0/VISE`](https://github.com/letilav0/VISE/releases) (`bin\vise_core.dll`, `bin\ViceHook.dll`, `bin\plugins\vise-luau.asi`, `bin\plugins\vise-vfs.asi`, `bin\profiles\1.0.2.1.json`, `bin\profiles\natives.1.0.2.1.json`; note Tequila Native loads `bin\vise_core.dll` directly without `bin\xinput1_4.dll`).
4. If installing any of the 3 **PromptHub** Luau mods (`gym_showers`, `world_seating`, `motel_sleep`), verify `bin\scripts\lib\prompt_hub.luau` and `bin\scripts\lib\prompt_helpers.luau` are copied from the official VISE runner bundle (real files, never symlinks).
5. Never overwrite any path listed in `manifest.json -> preserve_paths_never_overwrite`, including:
   - `bin\tequila.exe`, `bin\tequila_native.dll`, `bin\vodka.exe`, `bin\streamline\`, `bin\D3D12\`, `bin\shader-replace\`, `bin\bindings.ini`
   - `cache\`, `data\`, `dlss\` (including any strictly local DLSS 5 `nvngx_dlssnr.dll` — never bundled), and user audio files under `vise-mods\custom-radio\stations\`
   - Personal Modmee saved-character files (`bin\plugins\modmee_character*.txt`, `modmee_shape*.txt`, `modmee_world*.txt`, `modmee_original_*.txt`, `modmee_base_*.txt`, `modmee_pieces.txt`, `modmee_src_look.txt`)
   - Third-party community mods installed separately (e.g. `ExtendedShops`, `WAiNK Scanner`, `Real Garages VI`, `Vice Living`, `The Contractor`, `Overkill VI`, `Better Crims`, `RunAnywhere`, `SimpleCamera`, `nofilter`, `HelpMe`, `KeptStyles.txt`)

## 3. Recommended Install / Update Commands

```powershell
# 1) Pull latest release
git pull --ff-only

# 2) Interactive pick-and-choose checklist (recommended for humans)
powershell -NoProfile -ExecutionPolicy Bypass -File .\Install-Or-Update.ps1 -InstallRoot "<InstallRoot>" -Interactive

# 3) Or install only specific mod IDs (preview with -DryRun first)
powershell -NoProfile -ExecutionPolicy Bypass -File .\Install-Or-Update.ps1 -InstallRoot "<InstallRoot>" -Mods custom_radio,fair_cops,innocent_bystander,good_samaritans,criminal_profile_rework -DryRun
powershell -NoProfile -ExecutionPolicy Bypass -File .\Install-Or-Update.ps1 -InstallRoot "<InstallRoot>" -Mods custom_radio,fair_cops,innocent_bystander,good_samaritans,criminal_profile_rework
```

Optional flags:
- `-Mods <id1,id2,...>` — install/update only the exact mods you want (omit for all).
- `-Interactive` — numbered checklist prompt (also what **`Install-Mods.bat`** runs).
- `-DryRun` — verifies all SHA-256 hashes and previews every file change without writing.
- `-ForceConfigs` — overwrite existing `.ini` configs with repo defaults (normally omit so user tuning/hotkeys stay intact).

## 4. Per-Mod File Map & Dependencies (20 Mods)

- **World Immersion & Roleplay:**
  - `custom_radio` (`v3.3.1`): `bin\plugins\CustomRadio.asi`, `bin\plugins\CustomRadio.ini`, `vise-mods\custom-radio\README.txt` *(4-stream universal world sync, MixFramePacer deduplication, Frame-0 zero-flicker HUD, sample-0 pre-ducking & warm resume, 500 ms post-loading settle gate; creates 25 empty `vise-mods\custom-radio\stations\<station>\` folders without touching existing music)*. See [`CUSTOM-RADIO-RECOMMENDED-SONGS.md`](CUSTOM-RADIO-RECOMMENDED-SONGS.md).
  - `world_seating` (`v1.4.2`): `bin\scripts\world_seating.luau` *(requires `vise-luau.asi` + `bin\scripts\lib\prompt_hub.luau`; includes flat vs raised backrest classification across all 31 beach/pool loungers, Marbles Diner double-sided booths, 1.5 s stuck-seat recovery, loading/pause PromptHub safety; optional synergy with `motel_sleep`)*.
  - `motel_sleep` (`v3.3.1`): `bin\scripts\motel_sleep.luau` *(requires `vise-luau.asi` + `bin\scripts\lib\prompt_hub.luau`; 32 Pause-Map-only lodging pins with hardened retry queue & unload cleanup hidden on minimap & vehicle hold-Down look mode, open-lobby front-desk clerk check-in prompts across all 7 enterable-lobby hotels with zero stray street prompts, all 13 closed-exterior hotels verified on dry off-road front entrances, realistic mission-gated weather progression on sleep, 33 bed props, Pause Menu Car Nap row, both-protagonist tiredness sync via `sleep_rest_bridge`, unlimited RV/camper beds, indoor couch rest; optional synergy with `sleep_rest_bridge` & `world_seating`)*.
  - `sleep_rest_bridge` (`v1.3.0`): `bin\plugins\SleepRestBridge.asi`, `bin\plugins\SleepRestBridge.ini` *(Story Vitals & Well-Rested wake-up buff bridge for `motel_sleep.luau`; starts ON, zero hotkeys)*.
  - `gym_showers` (`v3.6.1`): `bin\scripts\gym_showers.luau`, `bin\scripts\gym_showers\shower_loop.wav` *(requires `vise-luau.asi` + `bin\scripts\lib\prompt_hub.luau`; 3-tier back-bias + multi-offset `SHAPETEST` wall-snap & divider-wall prop exclusion calibrated across all 10 indoor stalls including Zenith Gym, two-phase `prev_hash`-first 80 ms settle re-dress preserving shoes & jewelry, exact vanilla Shower Focus restore + boost, loading/pause PromptHub safety & shutdown-safe unload; optional synergy with `shower_cam_unlock`)*.
  - `unlock_bathrooms` (`v1.3.1`): `bin\scripts\unlock_bathrooms.luau` *(requires `vise-luau.asi`; prime-staggered scan cadence)*.
  - `partner_hurry` (`v1.5.1`): `bin\scripts\partner_hurry.luau` *(requires `vise-luau.asi`; verified 1.0.2.1 native ABIs & RunAnywhere coexistence)*.
  - `auto_jacket` (`v1.4.2`): `bin\plugins\AutoJacket.asi`, `bin\plugins\AutoJacket.ini` *(starts ON, no hotkey by default; per-character isolation, 500 ms post-loading settle gate, & dynamic outerwear conflict detection)*.
  - `calm_drivers` (`v1.3.1`): `bin\scripts\calm_drivers.luau` *(requires `vise-luau.asi`; prime-staggered scan cadence past empty parked cars with verified 1.0.2.1 ambient population cap `<=6`)*.
  - `no_cig_damage` (`v2.3.1`): `bin\scripts\no_cig_damage.luau` *(requires `vise-luau.asi`; early vehicle/idle fast path)*.
- **Police & Realism:**
  - `fair_cops` (`v1.5.0`): `bin\scripts\fair_cops.luau` *(requires `vise-luau.asi`; damage-independent Tier 3 moving/parked player-car ram & ped-strike detection with supplemental seated-cruiser & foot-cop discovery, crowded-street victim/ragdoll overflow, NPC-on-NPC pavement/ragdoll damager-overwrite fallback + live-verified `1.0.2.1` swept-path ragdoll hit-and-run detection, close-range `<=25 m` non-cone wall-occluded awareness, foot-cop reaction to fleeing `ped_strike` vehicles with cruiser priority, and tightened directional fault, LOS, speed, & incapacitated checks; pairs with `innocent_bystander` & `good_samaritans` via `vise.events` with immediate bridge-cache reset when `innocent_bystander` is toggled off)*.
  - `innocent_bystander` (`v1.9.0`): `bin\plugins\InnocentBystander.asi`, `bin\plugins\InnocentBystander.ini` *(starts ON; includes 0-star ambient cop loitering / personal-space arrest suppression `SuppressAmbientCopLoiter=1` via `CanTrackLoitering` + `AgitFilter` hooks, pre-hit self-defense, disproportionate lethal bump/low-speed-scrape `<3.5 m/s` escalation guard, zero-loader-lock VI Interiors / Home Invasions homeowner exclusion via one-time `GetModuleHandleExW`-pinned `addon-packs.asi`, 6-stage micro-batched Good Samaritan active-shooter defense, on-foot/parked-car ram hygiene, pool hardening, verified 1.0.2.1 ambient population cap `<=6`, and expanded `vise.events` state bridge)*.
  - `criminal_profile_rework` (`v2.0.3`): `bin\plugins\CriminalProfileRework.asi`, `bin\plugins\CriminalProfileRework.ini` *(realistic police-knowledge criminal profile rework with witness/mask escrow, split `mis=`/`cut=` telemetry, micro-batched 8-ped/tick scans, & 500 ms post-loading settle gate; pairs with `innocent_bystander`)*.
  - `good_samaritans` (`v1.1.1`): `bin\scripts\good_samaritans.luau` *(requires `vise-luau.asi`; security/bouncer & civilian defenders + 30 m False-Aggro Shield, original faction alliance checks, & IB taint/hostile-expiry sync; pairs with `innocent_bystander` & `fair_cops`)*.
- **Camera & Photo Mode:**
  - `cutscene_photo_cam` (`v3.6.4`): `bin\plugins\CutscenePhotoCam.asi`, `bin\plugins\CutscenePhotoCam.ini` *(all-gameplay + cutscene zero-jump free cam, crisp DLSS/RR/FG moving frames, full Lightbox move & rotate/aim, Photo-Mode-ONLY Time & Weather scrubbing `Back+RT/LT` / `Back+LS L/R` / `Back+LS Down` with genuine live falling GPU raindrops & zero cross-thread render-thread pause writes, built-in zero-DX12-hook click-through top-right HUD hint pill `ShowHudHints=1` synced directly to Photo Studio UI visibility ViewModel state, atomic script-thread exit/shutdown restore + weather-mod pause + `real_garages` day-change guard, System32 multi-slot XInput 0..3, `2.4 m/s` default; live Free ↔ Orbit toggle `Back`/`End`, starts ON)*.
  - `aggressive_drive_cam` (`v1.7.1`): `bin\plugins\AggressiveDriveCam.asi`, `bin\plugins\AggressiveDriveCam.ini` *(hysteresis stick-drift deadzone, `1.40 s`/`0.60 s` post-look hold, gentle off-gas coasting + instant 0-to-move acceleration boost, 500 ms post-loading settle gate)*.
  - `shower_cam_unlock` (`v4.6.1`): `bin\scripts\shower_cam_unlock.luau` *(requires `vise-luau.asi`; early vehicle exit & throttled outdoor idle polling; auto-syncs with `gym_showers`)*.
- **UI & Quality of Life:**
  - `snappy_menus` (`v2.6.1`): `bin\plugins\SnappyMenus.asi`, `bin\plugins\SnappyMenus.ini` *(strict pause/visibility gating, anti-strobe loop guard, save-reload & shop bucket fixes, 500 ms post-loading settle gate, minigame exclusion; live toggle `PageDown`, starts ON)*.
  - `better_atm` (`v3.3.1`): `bin\plugins\BetterAtm.asi`, `bin\plugins\BetterAtm.ini` *(`$100` minimum step, calm 3-tier `$100`/`$500`/`$1000` hold ramp, GC ViewModel type validation, stack-copied `MoveItemRequest` sync, 500 ms post-loading settle gate, isolated Withdraw ↔ Deposit caps)*.
- **Character & Appearance *(Custom-Patched Upstream)*:**
  - `modmee` (`v0.43.8+bugfix10`, upstream by [Modmee](https://github.com/Modmee/modmee-character-editor), GPL-3.0): `bin\plugins\modmee.asi`, `bin\plugins\modmee_core\modmee_core.dll`, static lookup files (`modmee_controls_default*.txt`, `modmee_people.txt`, `modmee_src_shape.txt`), and default `bin\plugins\modmee.ini` (`F3` / `RB+RIGHT`). All 7 custom patches (`0001..0007`) live under `patches\modmee\`. Always re-dress before creating a manual save if using the runtime Naked toggle.

## 5. Verifying After Install

After launching the game once, check `<InstallRoot>\bin\vise.log` and each installed plugin's `.log` in `bin\plugins\`:
- `vise.log` should show `failed=0` and all installed Luau scripts loaded cleanly.
- `CustomRadio.log` reports loaded stations/tracks (or clean `0 active station(s)` pass-through when empty).
- `modmee.log` (if installed) should show `modmee core 0.43.8`.

## 6. Disabling or Uninstalling Individual Mods

- To disable a `.asi` plugin temporarily: move `<Mod>.asi` from `bin\plugins\` into `bin\plugins\disabled\`.
- To disable a `.luau` script temporarily: move `<Script>.luau` from `bin\scripts\` into `bin\scripts\disabled\`.
- To roll back an update: restore files from `<InstallRoot>\mod-pack-backups\<timestamp>\`.

## 7. Companion Upstream & Community Mods (Linked-Only)

For unmodified upstream and community mods by other authors — including **Tequila `v1.0.0`**, **VISE `v1.2.2`**, **ExtendedShops `v1.3.5`**, **WAiNK Scanner `v1.1.1`**, **Real Garages VI `v0.24.0`**, **Vice Living `v1.25`**, **The Contractor `v2.0-beta.9.1`**, **Overkill VI `v2.0.0`**, **Better Crims `v1.12.27`**, **HelpMe `v1.1.0`**, **No Filter `v1.2.0`**, **Leonida Motels `v0.8.2`**, **Sleeping Around - RV Camper `v0.9.3`**, **RunAnywhere `v1.0.1`**, **Simple Camera VI `v0.5.1`**, and the rest of the active 22-mod stack, plus known conflicts (`BriansMarina.asi`) and the full hotkey map — see [`RECOMMENDED-UPSTREAM-MODS.md`](RECOMMENDED-UPSTREAM-MODS.md).
