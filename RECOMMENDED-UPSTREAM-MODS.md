# Recommended Upstream Third-Party Mods (Optional)

These mods and runtimes are maintained by their original authors and are **not** bundled in this repository — install or update them directly from their official GitHub releases. Each one below has been tested alongside this pack on GTA VI (`1.0.2.1`) + VODKA (`v0.7.6`) with zero DX12 swapchain conflicts.

> **For AI agents:** Before downloading or installing any upstream release, verify the official GitHub repository URL and official SHA-256 checksums, and prefer `.zip` archives over `.exe` installers.

---

## 1. VISE — Mod Loader Runtime *(Required)*

- **Official repo:** <https://github.com/letilav0/VISE>
- **Tested version:** `v0.6.2` (`VISE-Runner-Bundle-0.6.2-windows-x64.zip` + `SHA256SUMS.txt`)
- **What it does:** ASI + Luau + VFS loader required by all 6 mods in this pack (`xinput1_4.dll`, `vise_core.dll`, `profiles/1.0.2.1.json`, `profiles/natives.1.0.2.1.json`, `plugins/vise-luau.asi`, `plugins/vise-vfs.asi`).
- **Recommended clean config (`bin/vise.ini`):**
  - Set `enable_overlay = false` (keeps Streamline / DLSS Frame Gen / Reflex free of DX12 overlay hooks).
  - Move `vise-menu.asi`, `vise-mnk.asi`, and `vise-console.asi` into `bin/plugins/disabled/` to avoid hotkey/controller conflicts.
  - Keep `LARP_NO_MODS=1` in your VODKA launcher environment so toggling VISE causes zero shader/pipeline cache rebuilds.

---

## 2. ExtendedShops *(Optional)*

- **Official repo:** <https://github.com/iMex6K/ExtendedShops>
- **Tested version:** `v1.1.2` (use official `ExtendedShops-1.1.2.zip`, not the `.exe` installer)
- **What it does:** Unlocks expanded clothing, NPC/locked styles, and barber/wardrobe shop items in-game.
- **Recommended config (`bin/plugins/ExtendedShops.ini`):**
  - For clean Modmee coexistence with **zero** HUD cards/toasts on `v1.1.2`: set `other_look_mods=0`, `redress_after_load=0`, `body_fit=0`, and under `[Developer]` set `companion_look=0` (in `v1.1.2`, `other_look_mods=1` posts a HUD logo card that bypasses `notifications=0`).
  - Also keep offline/quiet keys off: `check_updates=0`, `auto_update=0`, `update_check_minutes=0`, `notifications=0`, `shop_notices=0`, `start_message=0`, `ready_message=0`, `remove_alert=0`, `setup_done=1`, and under `[Random]` set `pad_messages=0`.
  - **Preserve on updates:** Always keep `bin/plugins/ExtendedShops/data/KeptStyles.txt` intact.

---

## 3. RunAnywhere *(Optional)*

- **Official repo:** <https://github.com/SkyJinXX/RunAnywhere>
- **Tested version:** `v1.0.1` (`RunAnywhere-1.0.1.zip` + `.sha256`)
- **What it does:** Lets you jog, run, and sprint indoors, in safehouses, and in mission areas that normally cap movement speed to a walk.
- **Recommended config (`bin/plugins/RunAnywhere.ini`):**
  - Remap its toggle key off `F6` (used by VODKA's cursor toggle) to **`PageUp`**.

---

## 4. Simple Camera VI *(Optional)*

- **Official repo:** <https://github.com/crxhvrd/simplecameraVI>
- **Tested version:** `v0.5.0` (VISE build)
- **What it does:** Free camera and camera path/sequence tool with a layered Direct2D UI (zero DX12 swapchain hook).
- **Recommended config (`bin/plugins/SimpleCamera.ini`):**
  - `MenuKey=0x70` (`F1`)
  - `[Phone] Enabled=0`
  - *(Note: upstream's default controller combo `LB+RB` can overlap VODKA's `LB+RB+*` shortcuts; using keyboard `F1` avoids any clash.)*

---

## 5. No Filter *(Optional)*

- **Official repo:** <https://github.com/keiranross/nofilter>
- **Tested version:** `v1.0.0` (`nofilter.luau` -> `bin/scripts/nofilter.luau`)
- **What it does:** Removes the game's dark screen-edge vignette and warm yellow-green color tint via VISE timecycle overrides (film grain and lens effects stay vanilla by default).
- **Tip:** Works immediately with `vise-luau.asi`. If you set `perf_alerts = off` under `[picture]` in VODKA's `settings.ini`, `F11` stays free as well.

---

## Full Non-Conflicting Hotkey Map

| Key / Pad Combo | Used By |
|---|---|
| `F1` | Simple Camera VI *(optional)* |
| `F2` / `LB + D-Pad Down` | Shower 360° Orbit Camera manual toggle *(this pack)* |
| `Home` / `LB + D-Pad Left` | Shower 360° Orbit Camera 180° character turn *(this pack)* |
| `F3` / `RB + D-Pad Right` | Modmee Character Editor *(this pack)* |
| `F5`–`F10` | Reserved for VODKA built-in hotkeys (`F9` HUD, `F10` settings, etc.) |
| `PageUp` | RunAnywhere *(optional)* |
| `PageDown` | Innocent Bystander Police Blame Fix *(this pack)* |
| `End` | Cutscene Photo Mode Free Camera *(this pack)* |
| `ScrollLock` | Snappy / Fast Menus *(this pack)* |
| `\` (Backslash) / `RB + D-Pad Up` | Better ATM manual toggle *(this pack; auto-opens at ATMs)* |
