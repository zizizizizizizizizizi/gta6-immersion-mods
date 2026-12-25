# Manual & Agent Installation Guide

This guide explains how a human or AI coding agent can pick, install, update, verify, or uninstall **any individual mod** (or all mods) from `gta6-immersion-mods` safely and deterministically.

## 1. Machine-Readable Source of Truth

Always read [`manifest.json`](manifest.json) first. It contains:
- `pack_version` and `requires.vise_min_version` (`0.9.0`; tested on `0.9.7`)
- Every mod's `id`, `category`, `name`, `version`, `hotkeys`, `requires_prompt_hub`, `optional_synergies`, `summary`, and `files[]` (`pack_rel`, `install_rel`, `sha256`, `preserve_if_exists`)
- `preserve_paths_never_overwrite`: paths in the user's game folder that must **never** be modified or deleted.

## 2. Preflight Checks Before Installing or Updating

1. Locate the user's VODKA installation root `<InstallRoot>` (the folder containing `bin\vodka.exe`).
2. Confirm `vodka.exe` is **not running** before copying files.
3. Confirm **VISE `v0.9.0+`** (recommended `v0.9.7`) is installed from [`letilav0/VISE`](https://github.com/letilav0/VISE/releases) (`bin\xinput1_4.dll`, `bin\vise_core.dll`, `bin\plugins\vise-luau.asi`, `bin\profiles\1.0.2.1.json`, `bin\profiles\natives.1.0.2.1.json`).
4. If installing any of the 3 **PromptHub** Luau mods (`gym_showers`, `world_seating`, `motel_sleep`), verify `bin\scripts\lib\prompt_hub.luau` and `bin\scripts\lib\prompt_helpers.luau` are copied from the official VISE runner bundle (real files, never symlinks).
5. Never overwrite any path listed in `manifest.json -> preserve_paths_never_overwrite`, including:
   - `bin\vodka.exe`, `bin\streamline\`, `bin\D3D12\`, `bin\shader-replace\`, `bin\bindings.ini`
   - `cache\`, `data\`, `dlss\`, and user audio files under `vise-mods\custom-radio\stations\`
   - Personal Modmee saved-character files (`bin\plugins\modmee_character*.txt`, `modmee_shape*.txt`, `modmee_world*.txt`, `modmee_original_*.txt`, `modmee_base_*.txt`, `modmee_pieces.txt`, `modmee_src_look.txt`)
   - Third-party mods installed separately (e.g. `ExtendedShops`, `RunAnywhere`, `SimpleCamera`, `nofilter`, `HelpMe`, `KeptStyles.txt`)

## 3. Recommended Install / Update Commands

```powershell
# 1) Pull latest release
git pull --ff-only

# 2) Interactive pick-and-choose checklist (recommended for humans)
powershell -NoProfile -ExecutionPolicy Bypass -File .\Install-Or-Update.ps1 -InstallRoot "<InstallRoot>" -Interactive

# 3) Or install only specific mod IDs (preview with -DryRun first)
powershell -NoProfile -ExecutionPolicy Bypass -File .\Install-Or-Update.ps1 -InstallRoot "<InstallRoot>" -Mods custom_radio,fair_cops,innocent_bystander -DryRun
powershell -NoProfile -ExecutionPolicy Bypass -File .\Install-Or-Update.ps1 -InstallRoot "<InstallRoot>" -Mods custom_radio,fair_cops,innocent_bystander
```

Optional flags:
- `-Mods <id1,id2,...>` — install/update only the exact mods you want (omit for all).
- `-Interactive` — numbered checklist prompt (also what **`Install-Mods.bat`** runs).
- `-DryRun` — verifies all SHA-256 hashes and previews every file change without writing.
- `-ForceConfigs` — overwrite existing `.ini` configs with repo defaults (normally omit so user tuning/hotkeys stay intact).

## 4. Per-Mod File Map & Dependencies

- **World Immersion & Roleplay:**
  - `custom_radio` (`v3.0.0`): `bin\plugins\CustomRadio.asi`, `bin\plugins\CustomRadio.ini`, `vise-mods\custom-radio\README.txt` *(4-stream universal world sync, Frame-0 zero-flicker HUD, sample-0 pre-ducking & warm resume; creates 25 empty `vise-mods\custom-radio\stations\<station>\` folders without touching existing music)*. See [`CUSTOM-RADIO-RECOMMENDED-SONGS.md`](CUSTOM-RADIO-RECOMMENDED-SONGS.md).
  - `world_seating` (`v1.3.0`): `bin\scripts\world_seating.luau` *(requires `vise-luau.asi` + `bin\scripts\lib\prompt_hub.luau`; includes Marbles Diner double-sided booths; optional synergy with `motel_sleep`)*.
  - `motel_sleep` (`v2.0.0`): `bin\scripts\motel_sleep.luau` *(requires `vise-luau.asi` + `bin\scripts\lib\prompt_hub.luau`; 31 Pause Map bed pins, both-protagonist tiredness sync incl. vanilla beds, max-2 car naps, unlimited RV/camper beds, indoor couch rest, runtime-only motel door unlock; optional synergy with `world_seating`)*.
  - `gym_showers` (`v3.4.0`): `bin\scripts\gym_showers.luau`, `bin\scripts\gym_showers\shower_loop.wav` *(requires `vise-luau.asi` + `bin\scripts\lib\prompt_hub.luau`; exact vanilla Shower Focus restore + boost; optional synergy with `shower_cam_unlock`)*.
  - `unlock_bathrooms` (`v1.2.1`): `bin\scripts\unlock_bathrooms.luau` *(requires `vise-luau.asi`)*.
  - `partner_hurry` (`v1.4.1`): `bin\scripts\partner_hurry.luau` *(requires `vise-luau.asi`)*.
  - `auto_jacket` (`v1.2.0`): `bin\plugins\AutoJacket.asi`, `bin\plugins\AutoJacket.ini` *(starts ON, no hotkey by default; fixed live HUD screen detection)*.
  - `calm_drivers` (`v1.1.0`): `bin\scripts\calm_drivers.luau` *(requires `vise-luau.asi`)*.
  - `no_cig_damage` (`v2.2.0`): `bin\scripts\no_cig_damage.luau` *(requires `vise-luau.asi`)*.
- **Police & Realism:**
  - `fair_cops` (`v1.2.0`): `bin\scripts\fair_cops.luau` *(requires `vise-luau.asi`; pairs well with `innocent_bystander`)*.
  - `innocent_bystander` (`v1.4.0`): `bin\plugins\InnocentBystander.asi`, `bin\plugins\InnocentBystander.ini` *(starts ON; includes self-defense & Good Samaritan active-shooter defense)*.
- **Camera & Photo Mode:**
  - `cutscene_photo_cam` (`v3.1.0`): `bin\plugins\CutscenePhotoCam.asi`, `bin\plugins\CutscenePhotoCam.ini` *(all-gameplay + cutscene zero-jump free cam, crisp DLSS/RR moving frames, `2.4 m/s` default; live Free ↔ Orbit toggle `R3`/`End`, starts ON)*.
  - `aggressive_drive_cam` (`v1.6.0`): `bin\plugins\AggressiveDriveCam.asi`, `bin\plugins\AggressiveDriveCam.ini` *(hysteresis stick-drift deadzone, `1.40 s`/`0.60 s` post-look hold, gentle off-gas coasting + instant 0-to-move acceleration boost)*.
  - `shower_cam_unlock` (`v4.5.0`): `bin\scripts\shower_cam_unlock.luau` *(requires `vise-luau.asi`; auto-syncs with `gym_showers`)*.
- **UI & Quality of Life:**
  - `snappy_menus` (`v2.6.0`): `bin\plugins\SnappyMenus.asi`, `bin\plugins\SnappyMenus.ini` *(strict pause/visibility gating, save-reload & shop bucket fixes, minigame exclusion; live toggle `PageDown`, starts ON)*.
  - `better_atm` (`v3.2.0`): `bin\plugins\BetterAtm.asi`, `bin\plugins\BetterAtm.ini` *(flat `$500` step, constant hold speed, isolated Withdraw ↔ Deposit caps)*.
- **Character & Appearance *(Custom-Patched Upstream)*:**
  - `modmee` (`v0.42.0+bugfix8`, upstream by [Modmee](https://github.com/Modmee/modmee-character-editor), GPL-3.0): `bin\plugins\modmee.asi`, `bin\plugins\modmee_core\modmee_core.dll`, static lookup files (`modmee_controls_default*.txt`, `modmee_people.txt`, `modmee_src_shape.txt`), and default `bin\plugins\modmee.ini` (`F3` / `RB+RIGHT`). All 4 custom patches (`0001..0004`) live under `patches\modmee\`. Always re-dress before creating a manual save if using the runtime Naked toggle.

## 5. Verifying After Install

After launching the game once, check `<InstallRoot>\bin\vise.log` and each installed plugin's `.log` in `bin\plugins\`:
- `vise.log` should show `failed=0` and all installed Luau scripts loaded cleanly.
- `CustomRadio.log` reports loaded stations/tracks (or clean `0 active station(s)` pass-through when empty).
- `modmee.log` (if installed) should show `modmee core 0.42.0`.

## 6. Disabling or Uninstalling Individual Mods

- To disable a `.asi` plugin temporarily: move `<Mod>.asi` from `bin\plugins\` into `bin\plugins\disabled\`.
- To disable a `.luau` script temporarily: move `<Script>.luau` from `bin\scripts\` into `bin\scripts\disabled\`.
- To roll back an update: restore files from `<InstallRoot>\mod-pack-backups\<timestamp>\`.

## 7. Companion Third-Party Mods (Linked-Only)

For unmodified upstream mods by other authors (**VISE**, **HelpMe**, **No Filter**, **ExtendedShops**, **RunAnywhere**, **Simple Camera VI**), including full author credits, official GitHub links, recommended configs, and the non-conflicting hotkey map, see [`RECOMMENDED-UPSTREAM-MODS.md`](RECOMMENDED-UPSTREAM-MODS.md).
