# GTA VI Immersion & QoL Mods (`1.0.2.1` · Tequila / VODKA + VISE)

A modular, **pick-and-choose catalog** of save-safe, zero-DX12-hook immersion and quality-of-life mods for *Grand Theft Auto VI* (`1.0.2.1`) running on [`recompdev/tequila`](https://github.com/recompdev/tequila) (tested on `v0.8.2`) or [`skuza-oss/vodka`](https://github.com/skuza-oss/vodka) + [`letilav0/VISE`](https://github.com/letilav0/VISE) (tested on `v1.2.1`).

**This is not an all-or-nothing mod pack.** Grab a single `.luau` script or `.asi` plugin manually, or use the interactive checklist installer (`Install-Mods.bat` / `-Interactive`) to pick only the exact mods you want. Every file is SHA-256 verified in [`manifest.json`](manifest.json), never touches save files, runner binaries (`tequila.exe` / `vodka.exe`), `cache/`, or custom music, and starts ON automatically with zero shader-cache rebuilds.

### What's Included (and What Isn't)
- **Original mods we built (19):** Full source included under [`src/`](src/) and [`pack/bin/scripts/`](pack/bin/scripts/), audited for zero runtime frame hitches and live-verified on Tequila `v0.8.2` + VISE `v1.2.1`.
- **One custom-patched upstream mod:** **Modmee Character Editor** (`v0.43.8+bugfix9`), created by **[Modmee](https://github.com/Modmee/modmee-character-editor)** (GPL-3.0). It is included here *only* because this build carries our 6 custom source patches under [`patches/modmee/`](patches/modmee/) (full body/pubic hair categories, Wardrobe `No clothes (Naked)`, sleep/shower shape persistence, 3rd-person camera restore, freeroam gamepad open gating, Studio finder hotkey remap off `F3`/`F6`, and non-conflicting `F3` / `RB + D-Pad Right` hotkeys). If you want unmodified vanilla Modmee, grab it directly from the [official Modmee repo](https://github.com/Modmee/modmee-character-editor/releases).
- **Recommended third-party mods (linked, never bundled):** Great companion immersion mods by other authors — **VISE** (`letilav0`), **HelpMe** (`keiranross`), **No Filter** (`keiranross`), **ExtendedShops** (`iMex6K`), **RunAnywhere** (`SkyJinXX`), and **Simple Camera VI** (`crxhvrd`) — are credited and linked directly in [`RECOMMENDED-UPSTREAM-MODS.md`](RECOMMENDED-UPSTREAM-MODS.md).

---

## Quick Start (Pick & Choose)

### Prerequisites
- Working GTA VI (`1.0.2.1`) install on **Tequila** (`v0.8.2+`) or **VODKA** (`v0.8.0+`) with **VISE `v0.9.0+`** (tested on `v1.2.1`) from [`letilav0/VISE`](https://github.com/letilav0/VISE/releases).
- Recommended `bin/vise.ini`: `enable_overlay = false` (keeps Streamline / DLSS Frame Gen / Reflex clean).
- For the 3 **PromptHub** mods (*Gym Showers*, *World Seating*, *Motel Sleep*): copy `scripts/lib/prompt_hub.luau` and `scripts/lib/prompt_helpers.luau` from the official VISE runner bundle into `<InstallRoot>\bin\scripts\lib\`.

### Option A — Interactive Pick-and-Choose Installer (Easiest)
1. Close **`tequila.exe`** (or **`vodka.exe`**).
2. Clone or download this repo, then double-click **`Install-Mods.bat`** (or run in PowerShell):
   ```powershell
   git clone https://github.com/zizizizizizizizizizi/gta6-immersion-mods.git
   cd gta6-immersion-mods
   .\Install-Or-Update.ps1 -InstallRoot "C:\Games\GTA6-Tequila" -Interactive
   ```
3. Pick individual mods by number or ID (e.g. `1, 5, 9`), or press Enter for all. Existing `.ini` tweaks are preserved on updates (pass `-ForceConfigs` to reset defaults).

### Option B — Install Specific Mods via CLI
```powershell
.\Install-Or-Update.ps1 -InstallRoot "C:\Games\GTA6-Tequila" -Mods custom_radio,fair_cops,innocent_bystander,good_samaritans,criminal_profile_rework
```

### Option C — Manual Drop-In (Single Mod)
Copy the mod's files from `pack/` straight into the matching `bin/` folder in your Tequila or VODKA install (exact file paths are listed in each section below and in [`INSTALL-GUIDE.md`](INSTALL-GUIDE.md)).

---

## Mod Catalog (20 Mods)

### World Immersion & Roleplay

| ID | Mod | Version | Requires / Optional Synergies | What It Does |
|---|---|---|---|---|
| `custom_radio` | **Custom Radio Songs** | `3.3.0` | **Requires:** VISE `v0.9.0+`<br>**Music:** bring your own files | Drop your own `.mp3`/`.flac`/`.m4a`/`.wav`/`.ogg`/`.opus` tracks into `vise-mods/custom-radio/stations/<station>/` (survives `bin/` swaps; **no copyrighted audio included**). Lock-free 48 kHz 4-stream `MultiAudioStreamer<4>` with **universal world sync** across player cars, NPC cars, boomboxes, world speakers, and earbuds (preserving native 3D spatialization/occlusion/Doppler), `MixFramePacer` single-pop deduplication, **zero-flicker Frame-0 `Artist - Title` HUD** via a 64-pair exclusive-lease pool with UTF-8 safe sanitization and live 24-station collision avoidance, **zero split-second vanilla audio bleed** via sample-0 pre-ducking and 4.5 s warm stream retention, post-limiter headroom + DJ talkover neutralization, runtime corrupt-track quarantine, seamless EOF rollover, and 100% pass-through when empty. See [`CUSTOM-RADIO-RECOMMENDED-SONGS.md`](CUSTOM-RADIO-RECOMMENDED-SONGS.md) for a curated 92-song station guide. |
| `world_seating` | **World Seating** | `1.4.0` | **Requires:** `vise-luau.asi` + VISE `bin/scripts/lib/prompt_hub.luau`<br>**Synergy:** pairs with `motel_sleep` for bench & couch rest | Sit on verified cafe/patio chairs, armchairs, barstools, benches, sofas, beach loungers, and Marbles Diner double-sided diner booths with line-of-sight & occupancy checks, automatic Partner Auto-Sit, hardened entity/loading-screen safety, clean PromptHub cooperation with `motel_sleep`, and instant stand-up on movement, aiming, damage, wanted level, or missions. |
| `motel_sleep` | **Complete Rest & Motel Overhaul** | `3.1.0` | **Requires:** `vise-luau.asi` + VISE `bin/scripts/lib/prompt_hub.luau`<br>**Synergy:** pairs with `sleep_rest_bridge` & `world_seating` | Runtime-only rest & motel overhaul with zero save writes: smooth vanilla-style fade transitions with anti-deadlock watchdog, true upstream Story Vitals tiredness reset & **both-protagonist sync** (when paired with `sleep_rest_bridge`) across **26 deduplicated Pause Map motels/hotels/inns**, safehouses, indoor beds, indoor couches, stock RV/camper mobile beds (`Journey`, `Moocher`, `Trotter`, `Voyager`), and **Pause Menu parked car naps** (duration picker with vehicle freeze/handbrake, capped at 2 consecutive), plus clean coexistence with Leonida Motels and `world_seating`. |
| `sleep_rest_bridge` | **Sleep & Rest Story Vitals Bridge** *(New)* | `1.3.0` | **Requires:** VISE `v0.9.0+`<br>**Synergy:** built for `motel_sleep` | Native VISE ABI 1.6+ Story VM bridge hooking `scrVm::DispatchMethod` so `motel_sleep.luau` invokes GTA VI's real upstream Story Vitals Service and Effects Service — running vanilla active-lead `OnSlept`, syncing the other protagonist's upstream vitals record with saved-timestamp persistence, applying the genuine Well-Rested wake-up buff on real beds/motels/campers, and integrating the Pause Menu Car Nap row with Tequila Native support and zero DX12 hooks. |
| `gym_showers` | **Gym Bathroom Showers** | `3.5.0` | **Requires:** `vise-luau.asi` + VISE `bin/scripts/lib/prompt_hub.luau`<br>**Synergy:** pairs with `shower_cam_unlock` for 360° camera | Interactive gym, club, and beach showers with true vanilla safehouse parity: dead-center chrome rain-showerhead water alignment and wall-valve prompt anchoring strictly calibrated to verified indoor shower stalls (zero false prompts on lockers) plus verified outdoor beach shower poles, native GTA VI `SHOWER` audio (with looped spatial fallback), real inventory-based Modmee-compatible undress with guaranteed exact re-dress across every exit/interruption/respawn path, natural prop-free upright standing shower pose with walk-away cancel, **exact vanilla Shower Focus restore & temporary Focus boost**, blood/dirt/sweat cleaning with wetness ramp, and auto-sync with `shower_cam_unlock`. |
| `unlock_bathrooms` | **Unlock Gender-Gated Bathrooms** | `1.3.0` | **Requires:** `vise-luau.asi` | Opens gender-gated public gym and venue restrooms for both Jason and Lucia while strictly excluding unregistered dynamic props, mission, cutscene, and private/safehouse doors, preserving First-Person (`F7`) compatibility and restoring original door states cleanly on mission entry or unload. |
| `partner_hurry` | **Partner Hurry Into Car** | `1.5.0` | **Requires:** `vise-luau.asi` | When you jog or sprint up to a car in freeroam, your partner (Jason/Lucia) and companions full-sprint to the car and climb in 1.4× faster using pure movement/rate boosts without ever overriding GTA VI's native companion enter-vehicle AI (eliminating premature partner car exits); hardened against loading-screen entity calls and strictly off during missions and cutscenes. |
| `auto_jacket` | **Auto Re-Equip Jacket After Body Armor** | `1.4.0` | **Requires:** VISE `v0.9.0+` | Automatically re-equips your exact jacket, vest, or gilet (mesh, color/palette, and open/closed state) once body armor breaks, depletes past its 3 s strip timer, or is unequipped, using per-character Jason/Lucia isolation, binary-verified live HUD screen detection, dynamic `GetSlotConflictMeta` outerwear detection, and core-clothing fingerprint validation with zero outfit mutation or Modmee/ExtendedShops conflicts. |
| `calm_drivers` | **Calm Ambient Drivers** | `1.2.0` | **Requires:** `vise-luau.asi` | Tones down ambient civilian driver road rage, reckless swerving, and bump/horn escalation so traffic feels more natural without touching cops, missions (explicit story-mission gating), dead/arrested states, hostile/gang peds, or active combat. |
| `no_cig_damage` | **No Cigarette Damage** | `2.3.0` | **Requires:** `vise-luau.asi` | Refunds tiny smoking HP drain ticks without touching combat, vehicle, fall, fire, or external-attacker damage, using verified 1.0.2.1 damaged-recently ABI and direct most-recent-damager tracking so it pairs cleanly with `innocent_bystander`. |

### Police & Realism

| ID | Mod | Version | Requires / Optional Synergies | What It Does |
|---|---|---|---|---|
| `fair_cops` | **Fair Cops / Equal Policing** | `1.3.0` | **Requires:** `vise-luau.asi`<br>**Synergy:** pairs with `innocent_bystander` & `good_samaritans` | Makes patrolling cops police **everyone**, not just you: equal head-tracking/scrutiny toward armed or rowdy NPCs, tightened hands-up + handcuff detention (`2.0 m` stop distance) for brawlers/brandishers/carjackers, active engagement against gang shooters, armed muggers, & road-ragers, and siren pursuits for hard hit-and-runs/ped strikes. Integrated with `innocent_bystander` & `good_samaritans` via `vise.events` (with cop false-aggro defusal on clean defending players & Pause/Photo Mode gating), strictly sight/hearing-gated, and 100% off during missions/cutscenes. |
| `innocent_bystander` | **Innocent Bystander Police Blame Fix** | `1.7.0` | **Requires:** VISE `v0.9.0+`<br>**Synergy:** pairs with `fair_cops`, `good_samaritans`, & `criminal_profile_rework` | Stops police from blaming you for nearby ambient NPC violence you didn't start, tracks self-defense (including pre-hit unprovoked threats, player-provoked exclusion, and attacks/rams against your car), adds **Good Samaritan active-shooter defense** so helping cops or civilians against a confirmed active shooter doesn't make police turn on you, and publishes a deferred `vise.events` state bridge for `good_samaritans`, `fair_cops`, and `criminal_profile_rework` — while hitting/aiming at cops or civilians, carjacking, unrelated crimes, and missions stay 100% vanilla. |
| `criminal_profile_rework` | **Criminal Profile Rework** *(New)* | `2.0.0` | **Requires:** VISE `v0.9.0+`<br>**Synergy:** pairs with `innocent_bystander` | Reworks GTA VI's Criminal Profile system so it reflects what law enforcement and the public actually know and attribute to Jason or Lucia — eliminating omniscient sky-karma via a bounded witness/mask escrow queue, honoring real face-concealed masks, suppressing petty prop mischief and legitimate self-defense/Good Samaritan/minor-accident penalties (via `innocent_bystander`'s `vise.events` bridge), keeping genuine positives plus slow clean-record cooling capped at Level 5 Hardened, and preserving story-mission beats 100% vanilla by default. |
| `good_samaritans` | **Good Samaritan Defenders & False-Aggro Shield** *(New)* | `1.0.0` | **Requires:** `vise-luau.asi`<br>**Synergy:** pairs with `innocent_bystander` & `fair_cops` | Makes nearby security guards, bouncers, and brave fit-adult civilians realistically intervene against unprovoked street attackers and armed muggers using their own weapons/fists (with civilians fleeing realistically if a gun is drawn), while a 30 m **False-Aggro Shield** clears accidental security/bystander aggro against a clean defending player and redirects guards onto the real aggressor; strictly gated off during missions, cutscenes, and player switches with clean relationship/task restore on unload. |

### Camera & Photo Mode

| ID | Mod | Version | Requires / Optional Synergies | What It Does |
|---|---|---|---|---|
| `cutscene_photo_cam` | **Photo Mode Free Camera (All Gameplay & Cutscenes)** | `3.4.0` | **Requires:** VISE `v0.9.0+`<br>**Live toggle:** `Back` / `End` *(starts ON)* | Turns Photo Mode into a true zero-jump 60 m free camera **everywhere** — normal gameplay (on-foot and in-vehicle) AND story cutscenes, cinematics, and scripted scenes — with **razor-sharp DLSS/Ray Reconstruction/FG clarity while moving** (clears engine camera-cut reset bits on moving frames), Lighting tab `lightEditGate` freeze, `AlertScreen` pause guard, UI Roll baseline latching, brisk `2.4 m/s` framing movement (`L3`/`Shift` fast move, `Ctrl` precision), live **Free ↔ Orbit toggle (`Back` / `End`)** outside cutscenes (leaving `L3`/`R3` native), working Reset Camera back to the exact entry pose, and Tequila Native support. |
| `aggressive_drive_cam` | **Aggressive Vehicle Camera Follow** | `1.7.0` | **Requires:** VISE `v0.9.0+` | Strengthens third-person vehicle follow-camera auto-centering with natural feel (tunable in `AggressiveDriveCam.ini`): hysteresis right-stick deadzone (`0.08`/`0.04`) immune to stick drift, relaxed `1.40 s` post-look hold on straights (waking in `0.60 s` on active turns), smooth throttle-proportional coasting (`0.32×` off gas) with instant 0-to-move acceleration boost around corners, monotonic recovery ramp, Tequila Native support, and clean yielding to manual look, reverse, drive-by aiming, first-person, cinematic auto-drive, Photo Mode, Simple Camera VI, cutscenes, and `F8`. |
| `shower_cam_unlock` | **Shower 360° Orbit Camera** | `4.6.0` | **Requires:** `vise-luau.asi`<br>**Synergy:** auto-syncs with `gym_showers`<br>**Controls:** `RS` orbit, `LB+RY` zoom, `LB+LY` height, `LB+D-Pad Left`/`Home` 180° turn, `LB+D-Pad Down`/`F2` manual indoor toggle | Smooth 360° orbit camera in safehouse and gym showers with 5-ray wall/floor collision stopping (relaxed `14 cm` clearance and wide `-78°..+80°` pitch / `-0.95 m..+0.90 m` focus range), first-person / close-orbit / transient-fade resilience, clean Simple Camera VI yield, arrested/ragdoll exit gates, shutdown-safe unload, and fixed self-sustaining camera lock. |

### UI & Quality of Life

| ID | Mod | Version | Requires / Optional Synergies | What It Does |
|---|---|---|---|---|
| `snappy_menus` | **Snappy / Fast Menus** | `2.6.0` | **Requires:** VISE `v0.9.0+`<br>**Live toggle:** `PageDown` *(starts ON)* | Instant 1–2 frame Pause open (all 9 sub-screens), clean flash-free Pause ↔ Map switches, shop transitions, 1 ms blur-in, and 8-frame Scaleform fast-forward with strict screen-visibility + engine pause gating, save-reload & saveload hold guards, shop HUD bucket isolation, map-transition fade guard, Tequila Native support, and explicit minigame exclusion. |
| `better_atm` | **Better ATM** | `3.3.0` | **Requires:** VISE `v0.9.0+` | Pure native ATM stepper fix (no overlay, zero hotkeys): `$100` minimum discrete step with a calm 3-tier hold ramp (`$100`/`$500`/`$1000`, configurable in `BetterAtm.ini`) that never snaps back on release, GC ViewModel integer type validation, isolated Withdraw ↔ Deposit caps, live story-progression limits, and SnappyMenus repeat-cadence coordination. |

### Character & Appearance *(Custom-Patched Upstream)*

| ID | Mod | Version | Upstream Credit & Why Included | What It Does |
|---|---|---|---|---|
| `modmee` | **Modmee Character Editor *(Patched)*** | `v0.43.8+bugfix9` | **Upstream author:** [Modmee](https://github.com/Modmee/modmee-character-editor) (GPL-3.0)<br>**Controls:** `F3` / `RB + D-Pad Right` | Rebased on upstream `v0.43.8` (`7da0ead9`) and included *only* because this build applies our 6 custom source patches in [`patches/modmee/`](patches/modmee/): full body/armpit/leg/pubic/fine hair categories + salon & partial-load support, Jason lower-torso vs. pubic hair split, Wardrobe `No clothes (Naked)` support, Lucia/Jason body persistence through sleep & showers, 3rd-person camera restore, on-foot freeroam gamepad open gating (rejecting `LB` chord conflicts), Studio finder hotkey remap off `F3`/`F6` to `Ctrl+N`/`Ctrl+T`, and hotkeys moved off `F5`–`F10`. |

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

- **Original first-party plugins & Luau scripts (19):** `CustomRadio`, `AutoJacket`, `AggressiveDriveCam`, `CutscenePhotoCam`, `InnocentBystander`, `CriminalProfileRework`, `SleepRestBridge`, `SnappyMenus`, `BetterAtm`, `fair_cops`, `good_samaritans`, `calm_drivers`, `gym_showers`, `unlock_bathrooms`, `world_seating`, `motel_sleep`, `partner_hurry`, `no_cig_damage`, `shower_cam_unlock` — full source included under [`src/`](src/) and [`pack/bin/scripts/`](pack/bin/scripts/).
- **Modmee Character Editor** (`modmee.asi`, `modmee_core.dll`): upstream project by **[Modmee](https://github.com/Modmee/modmee-character-editor)** (`v0.43.8`, `7da0ead9`), distributed under **GPL-3.0** ([`LICENSES/GPL-3.0-MODMEE.txt`](LICENSES/GPL-3.0-MODMEE.txt)) with all 6 custom patches provided in [`patches/modmee/`](patches/modmee/).
- **AI / Automated Installers:** See [`INSTALL-GUIDE.md`](INSTALL-GUIDE.md) and [`manifest.json`](manifest.json) for deterministic SHA-256 verification and preserve-lists.
