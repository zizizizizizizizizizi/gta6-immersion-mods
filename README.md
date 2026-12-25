# GTA VI Immersion & QoL Mods (`1.0.2.1` · VISE / VODKA)

A modular, **pick-and-choose catalog** of save-safe, zero-DX12-hook immersion and quality-of-life mods for *Grand Theft Auto VI* (`1.0.2.1`) running on [`skuza-oss/vodka`](https://github.com/skuza-oss/vodka) + [`letilav0/VISE`](https://github.com/letilav0/VISE).

**This is not an all-or-nothing mod pack.** Grab a single `.luau` script or `.asi` plugin manually, or use the interactive checklist installer (`Install-Mods.bat` / `-Interactive`) to pick only the exact mods you want. Every file is SHA-256 verified in [`manifest.json`](manifest.json), never touches save files, `vodka.exe`, `cache/`, or custom music, and starts ON automatically with zero shader-cache rebuilds.

### What's Included (and What Isn't)
- **Original mods we built (16):** Full source included under [`src/`](src/) and [`pack/bin/scripts/`](pack/bin/scripts/), audited for zero runtime frame hitches.
- **One custom-patched upstream mod:** **Modmee Character Editor** (`v0.42.0+bugfix8`), created by **[Modmee](https://github.com/Modmee/modmee-character-editor)** (GPL-3.0). It is included here *only* because this build carries our 4 custom source patches under [`patches/modmee/`](patches/modmee/) (full body/pubic hair categories, Wardrobe `No clothes (Naked)`, sleep/shower shape persistence, and non-conflicting `F3` / `RB + D-Pad Right` hotkeys). If you want unmodified vanilla Modmee, grab it directly from the [official Modmee repo](https://github.com/Modmee/modmee-character-editor/releases).
- **Recommended third-party mods (linked, never bundled):** Great companion immersion mods by other authors — **VISE** (`letilav0`), **HelpMe** (`keiranross`), **No Filter** (`keiranross`), **ExtendedShops** (`iMex6K`), **RunAnywhere** (`SkyJinXX`), and **Simple Camera VI** (`crxhvrd`) — are credited and linked directly in [`RECOMMENDED-UPSTREAM-MODS.md`](RECOMMENDED-UPSTREAM-MODS.md).

---

## Quick Start (Pick & Choose)

### Prerequisites
- Working GTA VI (`1.0.2.1`) install on **VODKA** (`v0.8.0+`, tested on `v0.9.2`) with **VISE `v0.9.0+`** (tested on `v0.9.7`) from [`letilav0/VISE`](https://github.com/letilav0/VISE/releases).
- Recommended `bin/vise.ini`: `enable_overlay = false` (keeps Streamline / DLSS Frame Gen / Reflex clean).
- For the 3 **PromptHub** mods (*Gym Showers*, *World Seating*, *Motel Sleep*): copy `scripts/lib/prompt_hub.luau` and `scripts/lib/prompt_helpers.luau` from the official VISE runner bundle into `<InstallRoot>\bin\scripts\lib\`.

### Option A — Interactive Pick-and-Choose Installer (Easiest)
1. Close **`vodka.exe`**.
2. Clone or download this repo, then double-click **`Install-Mods.bat`** (or run in PowerShell):
   ```powershell
   git clone https://github.com/zizizizizizizizizizi/gta6-immersion-mods.git
   cd gta6-immersion-mods
   .\Install-Or-Update.ps1 -InstallRoot "C:\Games\GTA6-Vodka" -Interactive
   ```
3. Pick individual mods by number or ID (e.g. `1, 5, 9`), or press Enter for all. Existing `.ini` tweaks are preserved on updates (pass `-ForceConfigs` to reset defaults).

### Option B — Install Specific Mods via CLI
```powershell
.\Install-Or-Update.ps1 -InstallRoot "C:\Games\GTA6-Vodka" -Mods custom_radio,fair_cops,innocent_bystander
```

### Option C — Manual Drop-In (Single Mod)
Copy the mod's files from `pack/` straight into the matching `bin/` folder in your VODKA install (exact file paths are listed in each section below and in [`INSTALL-GUIDE.md`](INSTALL-GUIDE.md)).

---

## Mod Catalog (17 Mods)

### World Immersion & Roleplay

| ID | Mod | Version | Requires / Optional Synergies | What It Does |
|---|---|---|---|---|
| `custom_radio` | **Custom Radio Songs** | `3.0.0` | **Requires:** VISE `v0.9.0+`<br>**Music:** bring your own files | Drop your own `.mp3`/`.flac`/`.m4a`/`.wav` tracks into `vise-mods/custom-radio/stations/<station>/` (survives VODKA `bin/` swaps; **no copyrighted audio included**). Lock-free 48 kHz 4-stream `MultiAudioStreamer<4>` with **universal world sync** across player cars, NPC cars, boomboxes, world speakers, and earbuds (preserving native 3D spatialization/occlusion/Doppler), **zero-flicker Frame-0 `Artist - Title` HUD** via a 64-pair exclusive-lease pool with live 24-station collision avoidance, **zero split-second vanilla audio bleed** via sample-0 pre-ducking and 4.5 s warm stream retention across gas-station repairs/retunes/brief exits, rock-steady loudness with DJ talkover neutralization across all world emitters, vanilla-style per-station broadcast persistence, seamless EOF rollover across driving/parked/idle/cinematic cameras, per-track `tracks.ini` loudness gain, and 100% pass-through when empty. See [`CUSTOM-RADIO-RECOMMENDED-SONGS.md`](CUSTOM-RADIO-RECOMMENDED-SONGS.md) for a curated 92-song station guide. |
| `world_seating` | **World Seating** | `1.3.0` | **Requires:** `vise-luau.asi` + VISE `bin/scripts/lib/prompt_hub.luau`<br>**Synergy:** pairs with `motel_sleep` for bench & couch rest | Sit on verified cafe/patio chairs, armchairs, barstools, benches, sofas, beach loungers, and Marbles Diner double-sided diner booths with line-of-sight & occupancy checks, automatic Partner Auto-Sit, hardened entity/loading-screen safety, clean PromptHub cooperation with `motel_sleep`, and instant stand-up on movement, aiming, damage, wanted level, or missions. |
| `motel_sleep` | **Complete Rest & Motel Overhaul** | `2.0.0` | **Requires:** `vise-luau.asi` + VISE `bin/scripts/lib/prompt_hub.luau`<br>**Synergy:** pairs with `world_seating` for bench & couch rest | Runtime-only rest & motel overhaul with zero save writes: **31 audited native Pause Map bed pins** across Leonida (real names & waypoint pinging, zero distant minimap clutter), exact vanilla Sleep recovery (full Health/Focus, clears Tiredness, glowing Stamina capacity boost on real beds), **both-protagonist Tiredness sync** across ALL sleep sources including vanilla safehouse beds, **balanced parked car naps** (capped at 2 consecutive without bed Stamina boost; strictly stationary with red-light/menu/phone guards), **unlimited stock RV/camper mobile beds** (`Journey`, `Moocher`, `Trotter`, `Voyager`), strictly indoor/garage **couch rest**, and runtime-only mission-gated **motel room door unlocking** for Starlet Motel, Sweetbay Inn, Big Day Motel, and Easy Inn. |
| `gym_showers` | **Gym Bathroom Showers** | `3.4.0` | **Requires:** `vise-luau.asi` + VISE `bin/scripts/lib/prompt_hub.luau`<br>**Synergy:** pairs with `shower_cam_unlock` for 360° camera | Interactive gym, club, and beach showers with true vanilla safehouse parity: dead-center chrome rain-showerhead water alignment and wall-valve prompt anchoring strictly calibrated to verified indoor shower stalls (zero false prompts on lockers) plus verified outdoor beach shower poles, native GTA VI `SHOWER` audio (with looped spatial fallback), real inventory-based Modmee-compatible undress with guaranteed exact re-dress across every exit/interruption/respawn path, natural prop-free upright standing shower pose with walk-away cancel, **exact vanilla Shower Focus restore & temporary Focus boost**, blood/dirt/sweat cleaning with wetness ramp, and auto-sync with `shower_cam_unlock`. |
| `unlock_bathrooms` | **Unlock Gender-Gated Bathrooms** | `1.2.1` | **Requires:** `vise-luau.asi` | Opens gender-gated public gym and venue restrooms for both Jason and Lucia while strictly excluding unregistered dynamic props, mission, cutscene, and private/safehouse doors, preserving First-Person (`F7`) compatibility and restoring original door states cleanly on mission entry or unload. |
| `partner_hurry` | **Partner Hurry Into Car** | `1.4.1` | **Requires:** `vise-luau.asi` | When you jog or sprint up to a car in freeroam, your partner (Jason/Lucia) and companions full-sprint to the car and climb in 1.4× faster using pure movement/rate boosts without ever overriding GTA VI's native companion enter-vehicle AI (eliminating premature partner car exits); hardened against loading-screen entity calls and strictly off during missions and cutscenes. |
| `auto_jacket` | **Auto Re-Equip Jacket After Body Armor** | `1.2.0` | **Requires:** VISE `v0.9.0+` | Automatically re-equips your exact jacket, vest, or gilet (mesh, color/palette, and open/closed state) once body armor breaks or is unequipped, with binary-verified live HUD screen detection and zero outfit mutation or Modmee/ExtendedShops conflicts. |
| `calm_drivers` | **Calm Ambient Drivers** | `1.1.0` | **Requires:** `vise-luau.asi` | Tones down ambient civilian driver road rage, reckless swerving, and bump/horn escalation so traffic feels more natural without touching cops, missions (explicit story-mission gating), dead/arrested states, hostile/gang peds, or active combat. |
| `no_cig_damage` | **No Cigarette Damage** | `2.2.0` | **Requires:** `vise-luau.asi` | Refunds tiny smoking HP drain ticks without touching combat, vehicle, fall, fire, or external-attacker damage, using direct most-recent-damager tracking so it pairs cleanly with `innocent_bystander`. |

### Police & Realism

| ID | Mod | Version | Requires / Optional Synergies | What It Does |
|---|---|---|---|---|
| `fair_cops` | **Fair Cops / Equal Policing** | `1.2.0` | **Requires:** `vise-luau.asi`<br>**Synergy:** pairs with `innocent_bystander` | Makes patrolling cops police **everyone**, not just you: equal head-tracking/scrutiny toward armed or rowdy NPCs, tightened hands-up + handcuff detention (`2.0 m` stop distance) for brawlers/brandishers/carjackers, active engagement against gang shooters & road-ragers, and siren pursuits for hard hit-and-runs/ped strikes. Hardened against dead/crashed peds & vehicles, preserves active player-pursuit tasks/sirens, strictly sight/hearing-gated, and 100% off during missions/cutscenes. |
| `innocent_bystander` | **Innocent Bystander Police Blame Fix** | `1.4.0` | **Requires:** VISE `v0.9.0+`<br>**Synergy:** pairs with `fair_cops` | Stops police from blaming you for nearby ambient NPC violence you didn't start, tracks self-defense (including attacks and rams against your car), and adds **Good Samaritan active-shooter defense** so helping cops or civilians against a confirmed active shooter doesn't make police turn on you — while hitting/aiming at cops or civilians, carjacking, unrelated crimes, and missions stay 100% vanilla. |

### Camera & Photo Mode

| ID | Mod | Version | Requires / Optional Synergies | What It Does |
|---|---|---|---|---|
| `cutscene_photo_cam` | **Photo Mode Free Camera (All Gameplay & Cutscenes)** | `3.1.0` | **Requires:** VISE `v0.9.0+`<br>**Live toggle:** `R3` / `End` *(starts ON)* | Turns Photo Mode into a true zero-jump 60 m free camera **everywhere** — normal gameplay (on-foot and in-vehicle) AND story cutscenes, cinematics, and scripted scenes — with **razor-sharp DLSS/Ray Reconstruction clarity while moving** (clears engine camera-cut reset bits on moving frames), brisk `2.4 m/s` framing movement (`L3`/`Shift` fast move, `Ctrl` precision), live **Free ↔ Orbit toggle (`R3` / `End`)** outside cutscenes, working Reset Camera back to the exact entry pose, and all native Photo Mode UI features intact. |
| `aggressive_drive_cam` | **Aggressive Vehicle Camera Follow** | `1.6.0` | **Requires:** VISE `v0.9.0+` | Strengthens third-person vehicle follow-camera auto-centering with natural feel (tunable in `AggressiveDriveCam.ini`): hysteresis right-stick deadzone (`0.08`/`0.04`) immune to stick drift, relaxed `1.40 s` post-look hold on straights (waking in `0.60 s` on active turns), smooth throttle-proportional coasting (`0.32×` off gas) with instant 0-to-move acceleration boost around corners, monotonic recovery ramp, and clean yielding to manual look, reverse, drive-by aiming, first-person, cinematic auto-drive, Photo Mode, Simple Camera VI, cutscenes, and VODKA `F8`. |
| `shower_cam_unlock` | **Shower 360° Orbit Camera** | `4.5.0` | **Requires:** `vise-luau.asi`<br>**Synergy:** auto-syncs with `gym_showers`<br>**Controls:** `RS` orbit, `LB+RY` zoom, `LB+LY` height, `LB+D-Pad Left`/`Home` 180° turn, `LB+D-Pad Down`/`F2` manual indoor toggle | Smooth 360° orbit camera in safehouse and gym showers with 5-ray wall/floor collision stopping (relaxed `14 cm` clearance and wide `-78°..+80°` pitch / `-0.95 m..+0.90 m` focus range), first-person / close-orbit / transient-fade resilience, clean Simple Camera VI yield, arrested/ragdoll exit gates, and fixed self-sustaining camera lock. |

### UI & Quality of Life

| ID | Mod | Version | Requires / Optional Synergies | What It Does |
|---|---|---|---|---|
| `snappy_menus` | **Snappy / Fast Menus** | `2.6.0` | **Requires:** VISE `v0.9.0+`<br>**Live toggle:** `PageDown` *(starts ON)* | Instant 1–2 frame Pause open (all 9 sub-screens), clean flash-free Pause ↔ Map switches, shop transitions, 1 ms blur-in, and 8-frame Scaleform fast-forward with strict screen-visibility + engine pause gating, save-reload & saveload hold guards, shop HUD bucket isolation, map-transition fade guard, and explicit minigame exclusion. |
| `better_atm` | **Better ATM** | `3.2.0` | **Requires:** VISE `v0.9.0+` | Pure native ATM stepper fix (no overlay, zero hotkeys): flat `$500` minimum step with a brisk, consistent, predictable hold speed (configurable in `BetterAtm.ini`, zero runaway acceleration) that never snaps back on release, prevents Withdraw ↔ Deposit cap leaks, and honors live story-progression limits. |

### Character & Appearance *(Custom-Patched Upstream)*

| ID | Mod | Version | Upstream Credit & Why Included | What It Does |
|---|---|---|---|---|
| `modmee` | **Modmee Character Editor *(Patched)*** | `v0.42.0+bugfix8` | **Upstream author:** [Modmee](https://github.com/Modmee/modmee-character-editor) (GPL-3.0)<br>**Controls:** `F3` / `RB + D-Pad Right` | Included *only* because this build applies our 4 custom source patches in [`patches/modmee/`](patches/modmee/) on top of upstream `v0.42.0`: full body/armpit/leg/pubic/fine hair categories + salon & partial-load support, Jason lower-torso vs. pubic hair split, Wardrobe `No clothes (Naked)` support, Lucia/Jason body persistence through sleep & showers, 3rd-person camera restore, and hotkeys moved off VODKA's `F5`–`F10`. |

---

## Companion Third-Party Mods (Not Bundled)

Check [`RECOMMENDED-UPSTREAM-MODS.md`](RECOMMENDED-UPSTREAM-MODS.md) for official links, full author credits, and conflict-free configs for:
- **VISE** by `letilav0` *(required mod loader)*
- **HelpMe** by `keiranross` *(911 Police, Fire, EMS & Tow Truck phone app)*
- **No Filter** by `keiranross` *(removes vignette & yellow-green tint)*
- **ExtendedShops** by `iMex6K` *(expanded wardrobe & shop styles)*
- **RunAnywhere** by `SkyJinXX` *(run/sprint indoors & in safehouses)*
- **Simple Camera VI** by `crxhvrd` *(free camera & camera paths)*

## Source Code, Credits & Licensing

- **Original first-party plugins & Luau scripts** (`CustomRadio`, `AutoJacket`, `AggressiveDriveCam`, `CutscenePhotoCam`, `InnocentBystander`, `SnappyMenus`, `BetterAtm`, `fair_cops`, `calm_drivers`, `gym_showers`, `unlock_bathrooms`, `world_seating`, `motel_sleep`, `partner_hurry`, `no_cig_damage`, `shower_cam_unlock`): full source included under [`src/`](src/) and [`pack/bin/scripts/`](pack/bin/scripts/).
- **Modmee Character Editor** (`modmee.asi`, `modmee_core.dll`): upstream project by **[Modmee](https://github.com/Modmee/modmee-character-editor)** (`v0.42.0`, `a6400e91`), distributed under **GPL-3.0** ([`LICENSES/GPL-3.0-MODMEE.txt`](LICENSES/GPL-3.0-MODMEE.txt)) with all 4 custom patches provided in [`patches/modmee/`](patches/modmee/).
- **AI / Automated Installers:** See [`INSTALL-GUIDE.md`](INSTALL-GUIDE.md) and [`manifest.json`](manifest.json) for deterministic SHA-256 verification and preserve-lists.
