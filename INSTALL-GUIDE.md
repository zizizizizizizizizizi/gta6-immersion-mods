# Agent & Manual Installation Guide

This document is written so an AI coding agent or human can install, update, verify, or uninstall this mod pack deterministically and safely.

## 1. Machine-Readable Source of Truth

Always read [`manifest.json`](manifest.json) first. It contains:
- `pack_version` and `requires.vise_min_version` (`0.6.2`)
- Every mod's `id`, `name`, `version`, `hotkeys`, `summary`, and `files[]` (`pack_rel`, `install_rel`, `sha256`, `preserve_if_exists`)
- `preserve_paths_never_overwrite`: paths in the user's game folder that must **never** be modified or deleted.

## 2. Preflight Checks Before Installing or Updating

1. Locate the user's VODKA installation root `<InstallRoot>` (the folder containing `bin\vodka.exe`).
2. Confirm `vodka.exe` is **not running** before copying files.
3. Confirm VISE `v0.6.2+` is installed (`bin\xinput1_4.dll`, `bin\vise_core.dll`, `bin\plugins\vise-luau.asi`, `bin\profiles\1.0.2.1.json`, `bin\profiles\natives.1.0.2.1.json`). If VISE is older than `v0.6.2`, update VISE first from <https://github.com/letilav0/VISE/releases> (our compiled `.asi` plugins are built against VISE SDK `0.6.2`).
4. Never overwrite any path listed in `manifest.json -> preserve_paths_never_overwrite`, including:
   - `bin\vodka.exe`, `bin\streamline\`, `bin\D3D12\`, `bin\shader-replace\`, `bin\bindings.ini`
   - `cache\`, `data\`, `dlss\`, `vise-mods\`
   - Personal Modmee saved-character files (`bin\plugins\modmee_character*.txt`, `modmee_shape*.txt`, `modmee_world*.txt`, `modmee_original_*.txt`, `modmee_base_*.txt`, `modmee_pieces.txt`, `modmee_src_look.txt`)
   - Third-party mods the user installed separately (e.g. `ExtendedShops`, `RunAnywhere`, `SimpleCamera`, `nofilter`, `KeptStyles.txt`)

## 3. Recommended Install / Update Command

```powershell
# 1) Pull latest release
git pull --ff-only

# 2) Dry-run first to inspect what will change
powershell -NoProfile -ExecutionPolicy Bypass -File .\Install-Or-Update.ps1 -InstallRoot "<InstallRoot>" -DryRun

# 3) Apply (verifies every SHA-256, backs up replaced files, preserves existing .ini configs & disabled mods)
powershell -NoProfile -ExecutionPolicy Bypass -File .\Install-Or-Update.ps1 -InstallRoot "<InstallRoot>"
```

Optional flags:
- `-Mods modmee,shower_cam_unlock` — install/update only specific mod IDs.
- `-ForceConfigs` — overwrite existing `.ini` configs with pack defaults (normally omit this so user hotkey/tuning edits stay intact).

## 4. What Each Mod Does & Where Its Files Go

1. **`modmee` (Modmee Character Editor `v0.36.4+bugfix8`)**
   - Files: `bin\plugins\modmee.asi`, `bin\plugins\modmee_core\modmee_core.dll`, static lookup files (`modmee_controls_default*.txt`, `modmee_people.txt`, `modmee_src_shape.txt`), and default `bin\plugins\modmee.ini` (`editor_key=F3`, `pad_open=RB+RIGHT`).
   - Custom patches baked in (full `.patch` files under `patches\modmee\`):
     - `0001`: Restores pre-open 3rd-person camera mode on editor close, blocks camera-cycle inputs while open, shortens post-close unhide fallback to `0.20s`.
     - `0002`: Syncs unplayed protagonist world-copy body sliders safely and highlights the active Saved Characters slot.
     - `0003`: Adds single-select Body/Armpit/Leg/Pubic/Fine body hair + per-slot hair colour categories, separates Jason's lower-torso hair from female pubic hair, filters abstract parent nodes, adds Wardrobe `No clothes (Naked)` with clean editor-to-world persistence and FP-arms protection.
     - `0004`: Keeps custom body sliders & height active across safehouse sleep/pyjamas and shower transitions (fixing Lucia/Jason reverting to vanilla body in the apartment) and stops self-triggered activity re-dress loops.
   - Save note: Always re-dress before creating a manual game save when using the runtime Naked toggle.

2. **`no_cig_damage` (No Cigarette Damage)**
   - File: `bin\scripts\no_cig_damage.luau`
   - Refunds small self-damage HP ticks from smoking scenarios/item-use tasks; ignores combat, vehicle, fall, fire, and external-attacker damage.

3. **`shower_cam_unlock` (Shower 360° Orbit Camera v4.1)**
   - File: `bin\scripts\shower_cam_unlock.luau`
   - Auto-activates during safehouse showers (or manually indoors with `F2` / `LB + D-Pad Down`). Smooth 360° orbit (`RS` orbit, `LB+RY` zoom, `LB+LY` height, `Home` / `LB+D-Pad Left` 180° character turn) with 5-ray wall-collision stopping (`0.22 m` wall padding, smooth re-extend) so it stops cleanly at bathroom walls instead of clipping through them.

4. **`cutscene_photo_cam` (Cutscene Photo Mode Free Camera v2.4.0)**
   - Files: `bin\plugins\CutscenePhotoCam.asi`, `bin\plugins\CutscenePhotoCam.ini` *(pass `-ForceConfigs` when upgrading so the calmer `2.5 m/s` / `1.0 rad/s` defaults apply!)*.
   - 3 hooks strictly gated to cutscenes/cinematics: preserves the exact active cinematic camera position, upright orientation (zero 90° CCW roll), and FOV on Photo Mode entry (zero jump/zoom), rotates smoothly in-place around the camera itself, and matches GTA VI's native Photo Mode axes & gentle damped sensitivity (`RT/LT` or `E/Q` forward/back, `Left Stick Y` or `W/S` up/down, `Left Stick X` or `A/D` strafe, `L3`/`Shift` fast, `Ctrl` slow) within a 60m radius. Leaves normal on-foot Photo Mode untouched. Live toggle: **`End`**.

5. **`innocent_bystander` (Innocent Bystander Police Blame Fix v1.1.0)**
   - Files: `bin\plugins\InnocentBystander.asi`, `bin\plugins\InnocentBystander.ini`
   - Stops police from pinning nearby ambient NPC violence on the player and tracks self-defense when an NPC attacks first; passes through all real player-initiated crimes and mission scripts. Live toggle: **`PageDown`**.

6. **`snappy_menus` (Snappy / Fast Menus v2.3.0)**
   - Files: `bin\plugins\SnappyMenus.asi`, `bin\plugins\SnappyMenus.ini` *(pass `-ForceConfigs` when upgrading so new v2.1 defaults apply!)*.
   - 10 UI & shop-camera hooks with fixed 1 ms menu blur, all 9 Pause sub-screens covered, 8 full-frame Scaleform fast-forward steps, instant shop camera snaps, fast scrolling, and short menu holds — strictly excluding loading/streaming fades, cutscenes, Photo Mode, ATM screens, player switches, alert popups, world QTEs, and long holds. Live toggle: **`ScrollLock`**.

7. **`better_atm` (Better ATM v3.0.0)**
   - Files: `bin\plugins\BetterAtm.asi`, `bin\plugins\BetterAtm.ini` *(pass `-ForceConfigs` when upgrading from v2.x so the simplified v3.0 INI applies cleanly)*.
   - Pure native ATM stepper fix (ZERO overlay window, ZERO DX12 hooks, ZERO hotkeys): strictly gated to GTA VI's active ATM HUD screen (`0x81B00DFB`), verifies exact integer ViewModel fields, enforces `$100` minimum discrete steps (configurable in `BetterAtm.ini`, never `$1`) with a calm `$100`/`$500`/`$1,000` hold ramp that persists across releasing and pressing again without snapping back, and strictly honors GTA VI's live dynamic withdrawal limit and bank account capacity.

8. **`partner_hurry` (Partner Hurry Into Car v1.1.0)**
   - File: `bin\scripts\partner_hurry.luau`
   - Runtime-only, freeroam-only script: if you were jogging/sprinting up to a car (within ~2.25s), your partner (Jason/Lucia) and group companions full-sprint to the car and climb in 1.4× faster; walking casually stays 100% vanilla. Strictly off during missions, cutscenes, loading, and player switches.

## 5. Verifying After Install

After launching the game once, check `<InstallRoot>\bin\vise.log` and plugin logs (`CutscenePhotoCam.log`, `InnocentBystander.log`, `SnappyMenus.log`, `BetterAtm.log`, `modmee.log`):
- `vise.log` should show `failed=0` and all installed scripts loaded.
- `modmee.log` should show `modmee core 0.36.4`.

## 6. Disabling or Uninstalling Individual Mods

- To disable a plugin temporarily: move `<Mod>.asi` from `bin\plugins\` into `bin\plugins\disabled\`.
- To disable a Luau script temporarily: move `<Script>.luau` from `bin\scripts\` into `bin\scripts\disabled\`.
- To roll back an update: restore files from `<InstallRoot>\mod-pack-backups\<timestamp>\`.

## 7. Optional Companion Third-Party Mods

For unmodified upstream mods tested alongside this pack (**VISE**, **ExtendedShops**, **RunAnywhere**, **Simple Camera VI**, **No Filter**) — including official GitHub links, recommended conflict-free `.ini` settings, and the full hotkey map — see [`RECOMMENDED-UPSTREAM-MODS.md`](RECOMMENDED-UPSTREAM-MODS.md).
