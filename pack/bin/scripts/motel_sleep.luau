-- motel_sleep.luau -- Complete Rest & Motel Overhaul (v3.3.1, Live-Verified Lobby Front-Desk Clerk Check-In + Off-Road Building POIs + Sleep Weather Bridge + Pause Menu Car Nap / Camper Bed + Upstream Vitals Bridge)
-- Runtime-only VISE Luau mod (100% runtime-only, zero save writes, zero in-car hotkeys, zero automatic car hints).
--
-- Features (v3.3.1):
-- 1. True Upstream Vitals / Tiredness Reset + Both-Protagonist Sync (via SleepRestBridge.asi):
--    - Emits `sleep_rest_bridge:apply_rest` after advancing the clock during the pitch-black rest hold so
--      SleepRestBridge.asi invokes GTA VI's real upstream Story Vitals `OnSlept()` for the active
--      protagonist (Jason 0x072B3FF4 or Lucia 0xD058819F) and syncs the other protagonist's upstream
--      Vitals record — resetting Fitness App Tiredness, stamina regen debuff, gym/workout modifiers,
--      tiredness vignette, and rest timer naturally across ticks just like a vanilla safehouse bed.
--    - Emits `sleep_rest_bridge:apply_buff` on wake-up for real beds/motels/campers to grant the
--      genuine vanilla Well-Rested buff (0x42DDA765), and falls back cleanly to stamina natives if
--      SleepRestBridge.asi is not installed.
--    - Emits `motel_sleep:slept` during the pitch-black rest hold so DynamicWeather.asi advances weather
--      smoothly on sleep, with a standalone realistic weather roll fallback when DynamicWeather.asi is absent.
--    - Binary-verified smooth screen fade-to-black (layer 21 / 0x15, matching Motels.asi & rvcamp.asi):
--      800ms fade-out (strictly verified IS_SCREEN_FADED_OUT == true BEFORE clock advances; fail-closed
--      abort on timeout, NEVER instant daylight pop) -> 1.20s pitch-black rest hold (clock advance +
--      upstream vitals reset) -> 800ms smooth fade-in, with guaranteed anti-deadlock revoke watchdog.
-- 2. Native Pause Menu Car Nap & Camper Bed (ZERO in-car hotkeys, ZERO automatic car hints):
--    - Registers a native Pause Menu entry ("Nap in Car" or "Sleep in Camper") via SleepRestBridge.asi
--      ONLY while validly parked in an eligible land car or RV/camper (removed immediately when driving,
--      on foot, at traffic lights, wanted, or in a mission/cutscene).
--    - Selecting it exits Pause Menu cleanly and opens a native GTA VI Pause sub-page duration &
--      wake-up time picker (ui_kit.menu, zero DX12 hooks) showing current in-game time, selectable
--      durations (1h, 2h, 4h, 6h, 8h) with exact wake-up time for each option (clean midnight wrap),
--      and explicit Confirm / Cancel. Cancel does nothing; Confirm runs the full smooth fade-to-black.
--    - Car Nap stays capped at 2 consecutive naps (resets on any motel, bed, couch, camper, or vanilla sleep).
--    - Camper Bed (Journey, Moocher, Trotter, Voyager) offers unlimited full bed rest + Well-Rested buff.
-- 3. Live-Verified Enterable Hotel Lobby Front-Desk Clerk Check-In + Off-Road Building POIs + Indoor / Garage Couch
--    & Sofa Rest + 33 Bed Props + 32 Pause-Map-Only Blips.

local PromptHub = require("prompt_hub")
local ok_ui_kit, UI_KIT = pcall(require, "ui_kit")
local UI: any = if ok_ui_kit and type(UI_KIT) == "table" then UI_KIT else nil
if UI ~= nil and type(UI.set_density) == "function" then
	pcall(UI.set_density, "auto")
end

local LOG_PREFIX = "[motel_sleep] "

local VOL_SPHERE_HASH = 0xE63A0D71 -- joaat("volSphere")
local ENTITY_TYPE_PED = 1
local ENTITY_TYPE_OBJECT = 3

local CURRENCY_CASH = 0x7C407083 -- joaat("CURRENCY_CASH")
local PATHSET_PLAYER_CURRENCY = 0x96F2DE61 -- joaat("PATHSET_PLAYER_CURRENCY")
local PERSCHAR_JASON = 0x072B3FF4
local PERSCHAR_LUCIA = 0xD058819F

-- Binary-verified GTA VI 1.0.2.1 door flag request bitmasks for OBJECT::_REQUEST_SET_DOOR_FLAGS
-- (0x03CD5FF0 -> 0x01360120 writes [CDoor+slot*8+0x40] -> [CDoor+0x34] checked by _IS_LOCKED_DOOR 0x03CE1100):
--   bit 0  (0x00000001) = LOCKED
--   bit 19 (0x00080000) = UNLOCK_OVERRIDE
--   bit 21 (0x00200000) = IGNORE_UNLOCK_OVERRIDE
local DOOR_REQ_UNLOCK_MASK = 0x00280001
local DOOR_REQ_UNLOCK_VAL = 0x00080000

local FADE_TOKEN = 0x4D534C50 -- "MSLP" request token for _INITIATE/_REVOKE_SCREEN_FADE_OUT
local FADE_LAYER = 21 -- 0x15: binary-verified GTA VI 1.0.2.1 full-screen fade layer (Motels.asi & rvcamp.asi)
local PAUSE_MENU_BLUR_HASH = 0xF4089660 -- joaat("HUD_PauseMenu") used by ui_kit_game pause blur
local BLIP_STYLE_SAFEHOUSE = 0xFA79D23F -- Verified GTA VI 1.0.2.1 Pause Map visible style parent
local BLIP_MODIFIER_PAUSE_MAP_ONLY = 0xB170E8AF -- joaat("BLIP_MODIFIER_PAUSE_MAP_ONLY"): Pause Map only, hidden on minimap & vehicle hold-Down look mode
local BLIP_AMBIENT_BED = 0xB70DBA22 -- Verified GTA VI 1.0.2.1 native bed blip sprite (fallback)
local COLOR_WHITE = 0x41DD2EAF -- Verified GTA VI 1.0.2.1 HUD white color hash (fallback)
local NULL_U64 = "0x0000000000000000"
local ZERO_HANDLE = string.rep("\0", 16)

-- Binary-verified GTA VI 1.0.2.1 vehicle throttle/brake/steer & pause control hashes
-- (game_scarlett_master.exe) disabled while the Car Nap / Camper Bed picker is open or draining.
local PICKER_EXTRA_BLOCK_CONTROLS: { number } = {
	0x5B9FD4E2, -- INPUT_VEH_ACCELERATE (RT / W)
	0x6E1F639B, -- INPUT_VEH_BRAKE (LT / S)
	0xF1E2852C, -- INPUT_VEH_MOVE_LR (LS X / A,D)
	0x8A81C00C, -- INPUT_VEH_MOVE_UD (LS Y)
	0xFEFAB9B4, -- INPUT_VEH_EXIT (Y / F)
	0x65D24C98, -- INPUT_VEH_HANDBRAKE (RB / Space)
	0xD82E0BD2, -- INPUT_FRONTEND_PAUSE (Start / Esc)
	0x4A903C11, -- INPUT_FRONTEND_PAUSE_ALTERNATE
}

-- Excluded non-car vehicle classes (Motorcycles=8, Cycles=13, Boats=14, Helis=15, Planes=16, Trains=21)
local EXCLUDED_VEH_CLASSES: { [number]: boolean } = {
	[8] = true,
	[13] = true,
	[14] = true,
	[15] = true,
	[16] = true,
	[21] = true,
}

-- ============================================================================
-- Configuration (tune any knob below; zero new hotkeys)
-- ============================================================================
local MOTEL_FEE_DOLLARS = 25
local SLEEP_HOURS = 8
local COUCH_REST_HOURS = 6
local CAR_NAP_DEFAULT_HOURS = 4
local CAMPER_DEFAULT_HOURS = 8
local VEHICLE_REST_DURATIONS: { number } = { 1, 2, 4, 6, 8 }
local SEATED_NAP_HOURS = 5
local CAR_NAP_MAX_STREAK = 2

local ALLOW_INDOOR_BED_PROPS = true
local ALLOW_INDOOR_COUCH_REST = true
local ALLOW_SEATED_NAP = true
local ALLOW_CAR_NAP = true
local ALLOW_CAMPER_BED = true
-- Seamless hybrid with sjackp/leonida-motels (Motels.asi) and Vice Living (motels.txt):
-- Leonida Motels owns Starlet Motel, Sweetbay Inn, Big Day Motel, and Easy Inn (13 rentable rooms);
-- Vice Living owns Sunlite Motel and Velvet Palm Motel (2 walkable rentable rooms).
-- Set false only if Motels.asi is removed.
local LEONIDA_MOTELS_HYBRID = true
local ENABLE_MOTEL_DOOR_UNLOCK = not LEONIDA_MOTELS_HYBRID
local ENABLE_LODGING_MAP_BLIPS = true

local LEONIDA_MOTELS_OWNED_IDS: { [string]: boolean } = {
	port_gellhorn_motel = true,
	starlet_motel_a = true,
	starlet_motel_b = true,
	big_day_motel = true,
	easy_inn = true,
	sweetbay_inn = true,
	sunlite_motel = true,     -- owned by ViceLiving (motels.txt)
	velvet_palm_motel = true, -- owned by ViceLiving (motels.txt)
}

local MAP_BLIP_DEDUP_RADIUS_M = 30.0
local BLIP_REMOVE_MAX_RETRIES = 60

local LODGING_SCAN_INTERVAL_SEC = 0.47
local MOTEL_DOOR_SCAN_INTERVAL_SEC = 0.50
local LODGING_PROMPT_RANGE_M = 3.20
local CLERK_SCAN_RADIUS_M = 5.50
local CLERK_PROMPT_RANGE_M = 4.20
local CLERK_PROMPT_HUB_RANGE_M = 4.60
local CLERK_HYSTERESIS_M = 0.35
local CLERK_MAX_SPEED_MPS = 0.80
local MAX_CLERK_SCAN_ITEMS = 24
local COUCH_PROMPT_RANGE_M = 2.20
local LODGING_ZONE_RADIUS_M = 12.0
local LOBBY_ZONE_RADIUS_M = 48.0
local VANILLA_SLEEP_LODGING_PROXIMITY_M = 25.0
local BED_SCAN_RADIUS_M = 4.50
local MOTEL_DOOR_SCAN_RADIUS_M = 45.0
local PARTNER_HEAL_RADIUS_M = 16.0
local NAP_SETTLE_SEC = 1.10

local CAR_NAP_STATIONARY_SEC = 3.0
local CAMPER_STATIONARY_SEC = 2.0
local VEH_MAX_PARKED_SPEED_MPS = 0.30
local VEH_MIN_UPRIGHT_VALUE = 0.85
local PROP_MIN_UPRIGHT_VALUE = 0.85
local TRIGGER_INPUT_DEADZONE = 0.08
local STEER_INPUT_DEADZONE = 0.15

local VANILLA_SLEEP_MIN_CLOCK_JUMP_MIN = 180 -- >= 3h in-game jump
local VANILLA_SLEEP_MAX_CLOCK_JUMP_MIN = 960 -- <= 16h (ignores backward wrap glitches)
local VANILLA_SLEEP_MAX_REAL_DT_SEC = 25.0
local TIRED_RECHARGE_THRESHOLD = 0.75
local RESTED_RECHARGE_THRESHOLD = 0.95
local PARTNER_SYNC_SETTLE_SEC = 2.5

local FADE_OUT_MS = 800
local FADE_IN_MS = 800
local FADE_OUT_MIN_SEC = 0.85
local FADE_OUT_TIMEOUT_SEC = 2.50
local REST_HOLD_SEC = 1.20
local FADE_IN_TIMEOUT_SEC = 2.20
local OWN_FADE_GRACE_SEC = 1.00
local FADE_REVOKE_WATCHDOG_SEC = 10.0
local HINT_DURATION_SEC = 3.8
local PAUSE_RELEASE_GRACE_SEC = 0.35
local UI_DRAIN_MAX_FRAMES = 120
local ERROR_LOG_COOLDOWN_SEC = 10.0
local MAX_SCAN_ITEMS = 96
local MAX_DOOR_SCAN_ITEMS = 256

type LodgingSpot = {
	id: string,
	name: string,
	kind: string, -- "motel" | "hotel" | "inn" | "safehouse"
	fee: number,
	x: number,
	y: number,
	z: number,
	radius: number,
	map_blip: boolean?,
	has_lobby: boolean?,
}

type MotelUnlockZone = {
	id: string,
	name: string,
	fee: number,
	x: number,
	y: number,
	z: number,
	radius: number,
}

-- Verified GTA VI 1.0.2.1 lodging POIs extracted from local game metadata.
local LODGING_SPOTS: { LodgingSpot } = {
	-- Safehouses, Houses & Apartments (Free)
	{ id = "jasons_keys_house", name = "Jason's Keys House", kind = "safehouse", fee = 0, x = -2350.00, y = -5536.60, z = 7.10, radius = LODGING_ZONE_RADIUS_M },
	{ id = "watson_bay_safehouse", name = "Watson Bay Safehouse", kind = "safehouse", fee = 0, x = -4582.70, y = -2945.80, z = 2.40, radius = LODGING_ZONE_RADIUS_M },
	{ id = "bayside_apartment", name = "Bayside Apartment", kind = "safehouse", fee = 0, x = -466.60, y = 1231.90, z = 3.80, radius = LODGING_ZONE_RADIUS_M },
	{ id = "pegassi_residences_a", name = "Pegassi Residences", kind = "safehouse", fee = 0, x = -28.60, y = -939.30, z = 9.70, radius = LODGING_ZONE_RADIUS_M },
	{ id = "pegassi_residences_b", name = "Pegassi Residences Penthouse", kind = "safehouse", fee = 0, x = -11.60, y = -913.90, z = 185.40, radius = LODGING_ZONE_RADIUS_M },
	{ id = "parlor_apartments", name = "Parlor Apartments", kind = "safehouse", fee = 0, x = -1339.70, y = 702.40, z = 4.00, radius = LODGING_ZONE_RADIUS_M },
	{ id = "waterfront_suites", name = "Waterfront Suites", kind = "safehouse", fee = 0, x = 1137.90, y = 2365.60, z = 5.60, radius = LODGING_ZONE_RADIUS_M },
	{ id = "ivy_apartment_homes", name = "Ivy Apartment Homes", kind = "safehouse", fee = 0, x = -595.50, y = 1092.20, z = 6.20, radius = LODGING_ZONE_RADIUS_M },
	{ id = "vespucci_mansion", name = "Vespucci Mansion", kind = "safehouse", fee = 0, x = 489.20, y = 1212.50, z = 3.00, radius = LODGING_ZONE_RADIUS_M },
	{ id = "cecilias_mansion", name = "Cecilia's Mansion", kind = "safehouse", fee = 0, x = -1417.30, y = 3367.70, z = 33.70, radius = LODGING_ZONE_RADIUS_M },
	{ id = "la_perle_trap_house", name = "La Perle Trap House", kind = "safehouse", fee = 0, x = -785.10, y = 1703.80, z = 4.80, radius = LODGING_ZONE_RADIUS_M },
	{ id = "southside_trap_house", name = "Southside Trap House", kind = "safehouse", fee = 0, x = -1719.90, y = -2156.70, z = 7.50, radius = LODGING_ZONE_RADIUS_M },
	{ id = "stash_house_a", name = "Stash House", kind = "safehouse", fee = 0, x = -6367.70, y = 4330.80, z = 11.20, radius = LODGING_ZONE_RADIUS_M },
	{ id = "stash_house_b", name = "Stash House", kind = "safehouse", fee = 0, x = -6359.20, y = 4321.40, z = 13.30, radius = LODGING_ZONE_RADIUS_M },

	-- Motels, Inns & Hotels ($25 configurable fee; relocated off-road to building/lobby entrances)
	{ id = "port_gellhorn_motel", name = "Port Gellhorn Motel", kind = "motel", fee = MOTEL_FEE_DOLLARS, x = -5362.80, y = 3483.10, z = 67.30, radius = LODGING_ZONE_RADIUS_M },
	{ id = "starlet_motel_a", name = "Starlet Motel", kind = "motel", fee = MOTEL_FEE_DOLLARS, x = -5366.10, y = 3489.60, z = 67.00, radius = LODGING_ZONE_RADIUS_M },
	{ id = "starlet_motel_b", name = "Starlet Motel East", kind = "motel", fee = MOTEL_FEE_DOLLARS, x = -5325.60, y = 3443.10, z = 67.00, radius = LODGING_ZONE_RADIUS_M },
	{ id = "la_cascara_motel", name = "La Cascara Motel", kind = "motel", fee = MOTEL_FEE_DOLLARS, x = -6866.50, y = 3958.50, z = 5.70, radius = LODGING_ZONE_RADIUS_M },
	{ id = "manatee_motel", name = "Manatee Motel", kind = "motel", fee = MOTEL_FEE_DOLLARS, x = -3016.00, y = -4130.90, z = 1.61, radius = LODGING_ZONE_RADIUS_M },
	{ id = "big_day_motel", name = "Big Day Motel", kind = "motel", fee = MOTEL_FEE_DOLLARS, x = -2806.30, y = 4514.10, z = 24.30, radius = LODGING_ZONE_RADIUS_M },
	{ id = "grayson_motel", name = "Grayson Motel", kind = "motel", fee = MOTEL_FEE_DOLLARS, x = -4256.90, y = 7351.60, z = 47.78, radius = LODGING_ZONE_RADIUS_M },
	{ id = "plaza_island_motel", name = "Plaza Island Motel", kind = "motel", fee = MOTEL_FEE_DOLLARS, x = -5133.60, y = -3145.20, z = 3.90, radius = LODGING_ZONE_RADIUS_M },
	{ id = "sky_veranda_motel", name = "Sky Veranda Motel", kind = "motel", fee = MOTEL_FEE_DOLLARS, x = -4936.35, y = -3541.15, z = 2.05, radius = LODGING_ZONE_RADIUS_M },
	{ id = "sunlite_motel", name = "Sunlite Motel", kind = "motel", fee = MOTEL_FEE_DOLLARS, x = 1914.70, y = 415.50, z = 7.70, radius = LODGING_ZONE_RADIUS_M },
	{ id = "sunrise_motel", name = "Sunrise Motel", kind = "motel", fee = MOTEL_FEE_DOLLARS, x = -937.50, y = -920.40, z = 2.12, radius = LODGING_ZONE_RADIUS_M },
	{ id = "velvet_palm_motel", name = "Velvet Palm Motel", kind = "motel", fee = MOTEL_FEE_DOLLARS, x = -1139.60, y = -971.80, z = 2.40, radius = LODGING_ZONE_RADIUS_M },
	{ id = "break_inn", name = "Break Inn", kind = "inn", fee = MOTEL_FEE_DOLLARS, x = -475.80, y = 316.00, z = 3.10, radius = LODGING_ZONE_RADIUS_M },
	{ id = "easy_inn", name = "Easy Inn", kind = "inn", fee = MOTEL_FEE_DOLLARS, x = -6105.10, y = 4371.60, z = 17.00, radius = LODGING_ZONE_RADIUS_M },
	{ id = "sweetbay_inn", name = "Sweetbay Inn", kind = "inn", fee = MOTEL_FEE_DOLLARS, x = -6823.70, y = 158.70, z = 15.90, radius = LODGING_ZONE_RADIUS_M },
	{ id = "albany_hotel", name = "Albany Hotel", kind = "hotel", fee = MOTEL_FEE_DOLLARS, x = 1964.60, y = 1841.00, z = 4.94, radius = LODGING_ZONE_RADIUS_M },
	{ id = "annabelle_hotel", name = "Annabelle Hotel", kind = "hotel", fee = MOTEL_FEE_DOLLARS, x = 1862.62, y = -235.40, z = 6.59, radius = LODGING_ZONE_RADIUS_M },
	{ id = "banner_hotel", name = "Banner Hotel & Spa", kind = "hotel", fee = MOTEL_FEE_DOLLARS, x = -734.60, y = -461.90, z = 3.70, radius = LODGING_ZONE_RADIUS_M },
	{ id = "boardwalk_hotel", name = "Boardwalk Hotel", kind = "hotel", fee = MOTEL_FEE_DOLLARS, x = 1913.30, y = 552.80, z = 2.21, radius = LODGING_ZONE_RADIUS_M },
	{ id = "charleston_hotel", name = "Charleston Hotel", kind = "hotel", fee = MOTEL_FEE_DOLLARS, x = 1951.60, y = 844.10, z = 2.67, radius = LODGING_ZONE_RADIUS_M },
	{ id = "high_tide_hotel", name = "High Tide Hotel", kind = "hotel", fee = MOTEL_FEE_DOLLARS, x = 1935.11, y = 1871.64, z = 6.42, radius = LOBBY_ZONE_RADIUS_M, has_lobby = true },
	{ id = "hotel_sapphire", name = "Hotel Sapphire", kind = "hotel", fee = MOTEL_FEE_DOLLARS, x = 1659.70, y = 1800.60, z = 2.74, radius = LODGING_ZONE_RADIUS_M },
	{ id = "kowaachobee_hotel", name = "Kowaachobee Hotel", kind = "hotel", fee = MOTEL_FEE_DOLLARS, x = -4078.92, y = 673.20, z = 2.70, radius = LODGING_ZONE_RADIUS_M },
	{ id = "rico_huxley_hotels", name = "Rico Huxley Hotels", kind = "hotel", fee = MOTEL_FEE_DOLLARS, x = -570.30, y = -575.40, z = 2.45, radius = LOBBY_ZONE_RADIUS_M, has_lobby = true },
	{ id = "high_life_hotel", name = "The High Life Hotel", kind = "hotel", fee = MOTEL_FEE_DOLLARS, x = 1992.81, y = -300.78, z = 7.35, radius = LOBBY_ZONE_RADIUS_M, has_lobby = true },
	{ id = "kimberley_hotel", name = "The Kimberley Hotel", kind = "hotel", fee = MOTEL_FEE_DOLLARS, x = 1954.40, y = 998.40, z = 6.09, radius = LODGING_ZONE_RADIUS_M },
	{ id = "y_hotel", name = "Y Hotel", kind = "hotel", fee = MOTEL_FEE_DOLLARS, x = 1957.86, y = 1582.24, z = 3.94, radius = LOBBY_ZONE_RADIUS_M, has_lobby = true },
	{ id = "sumerian_hotel", name = "The Sumerian Hotel", kind = "hotel", fee = MOTEL_FEE_DOLLARS, x = -290.10, y = 813.80, z = 3.56, radius = LODGING_ZONE_RADIUS_M },
	{ id = "tequesta_tides_hotel", name = "Tequesta Tides Hotel & Spa", kind = "hotel", fee = MOTEL_FEE_DOLLARS, x = -508.50, y = -795.70, z = 3.70, radius = 65.0, has_lobby = true },
	{ id = "doigt_dor_hotel", name = "Doigt d'Or", kind = "hotel", fee = MOTEL_FEE_DOLLARS, x = 1929.90, y = 1147.20, z = 3.90, radius = LODGING_ZONE_RADIUS_M },
	{ id = "emerald_hotel", name = "The Emerald Hotel", kind = "hotel", fee = MOTEL_FEE_DOLLARS, x = 1723.50, y = 1061.49, z = 5.26, radius = LOBBY_ZONE_RADIUS_M, has_lobby = true },
	-- Additional GTA VI 1.0.2.1 hotels (ozius_hotel live-verified enterable lobby w/ front-desk clerk;
	-- ocean_view_hotel, clarissa_hotel, x_hotel live-verified closed-exterior in Story Mode, placed on dry off-road entrances)
	{ id = "ozius_hotel", name = "Ozius Hotel", kind = "hotel", fee = MOTEL_FEE_DOLLARS, x = -492.21, y = 1516.13, z = 2.41, radius = LOBBY_ZONE_RADIUS_M, has_lobby = true },
	{ id = "ocean_view_hotel", name = "Ocean View Hotel", kind = "hotel", fee = MOTEL_FEE_DOLLARS, x = 1918.40, y = 658.40, z = 2.83, radius = LODGING_ZONE_RADIUS_M },
	{ id = "clarissa_hotel", name = "Clarissa Hotel", kind = "hotel", fee = MOTEL_FEE_DOLLARS, x = -285.80, y = -500.70, z = 1.44, radius = LODGING_ZONE_RADIUS_M },
	{ id = "x_hotel", name = "X Hotel", kind = "hotel", fee = MOTEL_FEE_DOLLARS, x = -1743.80, y = -523.82, z = 2.38, radius = LODGING_ZONE_RADIUS_M },
	-- Mount Kalaga Retreat & Lakeside Cabins (1 consolidated map blip at Angler's Retreat; all 5 sleepable)
	{ id = "anglers_retreat", name = "Angler's Retreat", kind = "inn", fee = MOTEL_FEE_DOLLARS, x = -1957.90, y = 7046.20, z = 45.30, radius = LODGING_ZONE_RADIUS_M },
	{ id = "creaking_pine_cabin", name = "Creaking Pine Cabin", kind = "inn", fee = MOTEL_FEE_DOLLARS, x = -1983.40, y = 6990.90, z = 57.60, radius = LODGING_ZONE_RADIUS_M, map_blip = false },
	{ id = "evergreen_cabin", name = "Evergreen Cabin", kind = "inn", fee = MOTEL_FEE_DOLLARS, x = -1880.70, y = 7020.80, z = 54.80, radius = LODGING_ZONE_RADIUS_M, map_blip = false },
	{ id = "forest_fern_cabin", name = "Forest Fern Cabin", kind = "inn", fee = MOTEL_FEE_DOLLARS, x = -1926.40, y = 6998.90, z = 57.10, radius = LODGING_ZONE_RADIUS_M, map_blip = false },
	{ id = "lake_view_cabin", name = "Lake View Cabin", kind = "inn", fee = MOTEL_FEE_DOLLARS, x = -2019.20, y = 7045.90, z = 41.80, radius = LODGING_ZONE_RADIUS_M, map_blip = false },
}

-- Pause-Map-only pins for the 4 Leonida Motels properties (paired with config/Motels.ini [Map] Icons=0
-- so Motels.asi's radar-visible safehouse blips stay hidden in vehicle hold-Down look mode while
-- Motels.asi retains 100% ownership of all 13 rentable rooms, wardrobes, doors, and prompts).
local LEONIDA_MOTELS_MAP_PINS: { LodgingSpot } = {
	{ id = "motels_pin_starlet", name = "Starlet Motel", kind = "motel", fee = MOTEL_FEE_DOLLARS, x = -5340.39, y = 3469.95, z = 66.55, radius = LODGING_ZONE_RADIUS_M },
	{ id = "motels_pin_sweetbay", name = "Sweetbay Inn", kind = "inn", fee = MOTEL_FEE_DOLLARS, x = -6813.41, y = 145.09, z = 13.27, radius = LODGING_ZONE_RADIUS_M },
	{ id = "motels_pin_easy_inn", name = "Easy Inn", kind = "inn", fee = MOTEL_FEE_DOLLARS, x = -6100.97, y = 4371.17, z = 15.37, radius = LODGING_ZONE_RADIUS_M },
	{ id = "motels_pin_big_day", name = "Big Day Motel", kind = "motel", fee = MOTEL_FEE_DOLLARS, x = -2782.93, y = 4535.18, z = 22.89, radius = LODGING_ZONE_RADIUS_M },
}

-- Verified GTA VI 1.0.2.1 motels with accessible room doors unlocked strictly at runtime
-- (mission/cutscene/switch/unload gated, zero save writes).
local MOTEL_UNLOCK_ZONES: { MotelUnlockZone } = {
	{ id = "starlet_motel", name = "Starlet Motel", fee = MOTEL_FEE_DOLLARS, x = -5348.00, y = 3466.00, z = 67.00, radius = 62.0 },
	{ id = "sweetbay_inn", name = "Sweetbay Inn", fee = MOTEL_FEE_DOLLARS, x = -6823.70, y = 158.70, z = 15.90, radius = 62.0 },
	{ id = "big_day_motel", name = "Big Day Motel", fee = MOTEL_FEE_DOLLARS, x = -2806.30, y = 4514.10, z = 24.30, radius = 58.0 },
	{ id = "easy_inn", name = "Easy Inn", fee = MOTEL_FEE_DOLLARS, x = -6105.10, y = 4371.60, z = 17.00, radius = 58.0 },
}

-- Verified GTA VI 1.0.2.1 stock RV / camper vehicle models (MM3-64 uppercase hashes, live-verified
-- valid=true, car=true, boat=false via VEHICLE::_VEHICLE_IS_VALID_MODEL_HASH / IS_THIS_MODEL_A_CAR).
local CAMPER_VEHICLES: { [string]: string } = {
	["0X21D5061307A28EDC"] = "Journey", -- '78 Osprey Journey (class 12) -- vise-validate: model-hash
	["0X071F190F26C024CC"] = "Moocher", -- '83 Willard Moocher (class 12) -- vise-validate: model-hash
	["0X2559BA9E0E35B891"] = "Trotter", -- '95 Willard Trotter (class 17) -- vise-validate: model-hash
	["0X2D3AD15FD56BCBC0"] = "Voyager", -- Voyager camper (class 11) -- vise-validate: model-hash
}

-- Verified GTA VI 1.0.2.1 bed & mattress props (33 curated MM3-64 uppercase hashes).
local BED_PROPS: { [string]: string } = {
	-- Existing core bed & mattress props (4)
	["0XAFE2FDBE7932AEE1"] = "prop_am_bed_ky35_hse1b_01a", -- vise-validate: model-hash
	["0XFA542A80AC73D13E"] = "prop_am_bed_queen_01a", -- vise-validate: model-hash
	["0XA115D101AEFAF5EA"] = "prop_am_mattress_double_02a", -- vise-validate: model-hash
	["0X5B6360AFA8343B03"] = "prop_am_rub_mattress_01a", -- vise-validate: model-hash
	-- Standard Double / Queen / King / Twin / Hotel / Motel / Apartment beds (24)
	["0X6009582D101FA7F2"] = "prop_am_bed_double_02a", -- vise-validate: model-hash
	["0XB720E2F3AD405BA1"] = "prop_am_bed_double_02b", -- vise-validate: model-hash
	["0XB5D87E29A2EF33E1"] = "prop_am_bed_double_04a", -- vise-validate: model-hash
	["0X9B860B24A71C8C4E"] = "prop_am_bed_double_05a", -- vise-validate: model-hash
	["0X7BF6DAB9B603A6C1"] = "prop_am_bed_double_ornate_01a", -- vise-validate: model-hash
	["0X115DFD3A6A9C3A57"] = "prop_am_bed_double_ornate_01b", -- vise-validate: model-hash
	["0X7466528906FCF17C"] = "prop_am_bed_double_ornate_01c", -- vise-validate: model-hash
	["0X6E63A845CF409EA7"] = "prop_am_bed_double_int101_mot1_01a", -- vise-validate: model-hash
	["0X67C74BFD49F91FF8"] = "prop_am_bed_double_int101_mot1_01b", -- vise-validate: model-hash
	["0XD8B89E580A59022B"] = "prop_am_bed_double_int101_mot1_01c", -- vise-validate: model-hash
	["0XD5B4D6E095C678F6"] = "prop_am_bed_double_ds08_apt_1_hotel_01a", -- vise-validate: model-hash
	["0XBEF2890FA8973EC2"] = "prop_am_bed_double_nb15b_hotel_01a", -- vise-validate: model-hash
	["0X9376FFBA93029FA8"] = "prop_am_bed_double_nm16_apt_1_01a", -- vise-validate: model-hash
	["0X95758A55E86A7159"] = "prop_am_bed_double_nm16_apt_1_02a", -- vise-validate: model-hash
	["0X47BA6C61FE955C57"] = "prop_am_bed_bk04_apt_1_01a", -- vise-validate: model-hash
	["0X045B437F827C04EF"] = "prop_am_bed_queen_02a", -- vise-validate: model-hash
	["0XE6879759A4A02B34"] = "prop_am_bed_queen_03a", -- vise-validate: model-hash
	["0X24079E0B90CDE7B8"] = "prop_am_bed_queen_04a", -- vise-validate: model-hash
	["0XCA5009836B65671A"] = "prop_am_bed_queen_nb13b_01a", -- vise-validate: model-hash
	["0X8A5F57D568255655"] = "prop_am_furnset02_bed_queen_01a", -- vise-validate: model-hash
	["0X5A361B9F16BACB30"] = "prop_am_bed_king_02a", -- vise-validate: model-hash
	["0XD7E65D98BD764316"] = "prop_am_bed_twin_02a", -- vise-validate: model-hash
	["0XCBDE31F1588F3ECD"] = "prop_am_bed_twin_03a", -- vise-validate: model-hash
	["0X2D5CE44439F3EA15"] = "mint_bed_love_hotel_01a", -- vise-validate: model-hash
	-- Folding beds, bunker bed & standalone queen mattress (5)
	["0X0EC499C090B22065"] = "prop_am_bed_fold_01a", -- vise-validate: model-hash
	["0X145064EA11D45204"] = "prop_am_bed_fold_02a", -- vise-validate: model-hash
	["0X07B641D087986BDB"] = "prop_am_bed_fold_02b", -- vise-validate: model-hash
	["0X7CDB9C7C53DCD64D"] = "prop_am_bed_bunker_01a", -- vise-validate: model-hash
	["0XE8175E4066E81080"] = "prop_am_mattress_queen_megarig_01a", -- vise-validate: model-hash
}

-- Verified GTA VI 1.0.2.1 indoor couch & sofa props (45 prop_am_sofa_* / prop_am_rub_sofa_* MM3-64 hashes).
-- Strictly gated on BOTH player and prop having interior_id ~= 0 so outdoor benches/lockers NEVER trigger.
local COUCH_PROPS: { [string]: string } = {
	["0X92BC92D9E3970A39"] = "prop_am_rub_sofa_01a", -- vise-validate: model-hash
	["0XDC33C87AC4467886"] = "prop_am_rub_sofa_02a", -- vise-validate: model-hash
	["0XDE2D9DCCBFAE2CCC"] = "prop_am_rub_sofa_03a", -- vise-validate: model-hash
	["0X2C89E0D0DC2BE180"] = "prop_am_sofa_01a_3s", -- vise-validate: model-hash
	["0X0D581CAE8578F192"] = "prop_am_sofa_02a_2s", -- vise-validate: model-hash
	["0X4983BA20859B4B6C"] = "prop_am_sofa_02a_3s", -- vise-validate: model-hash
	["0X25283AFD541F58BF"] = "prop_am_sofa_03a_1s", -- vise-validate: model-hash
	["0XE96E50E2AB8B42E3"] = "prop_am_sofa_03a_2s", -- vise-validate: model-hash
	["0XA8D1B710CA87731C"] = "prop_am_sofa_05a_3s", -- vise-validate: model-hash
	["0X558D3A2D392B37BF"] = "prop_am_sofa_08a_2s", -- vise-validate: model-hash
	["0XFA9F779A804BAD45"] = "prop_am_sofa_08a_3s", -- vise-validate: model-hash
	["0X0BD82E065DF79098"] = "prop_am_sofa_10a_1s", -- vise-validate: model-hash
	["0X711B3D45D8BDC87B"] = "prop_am_sofa_10a_2s", -- vise-validate: model-hash
	["0XE07EF05A80EBCAD8"] = "prop_am_sofa_11a_3s", -- vise-validate: model-hash
	["0X3653612007A67150"] = "prop_am_sofa_13a_2s", -- vise-validate: model-hash
	["0X0439117BD216FCFA"] = "prop_am_sofa_15a_3s", -- vise-validate: model-hash
	["0XA2964834182D6419"] = "prop_am_sofa_20a_3s", -- vise-validate: model-hash
	["0X3255D13DBC83E168"] = "prop_am_sofa_21a_2s", -- vise-validate: model-hash
	["0X8077F460A761FDAE"] = "prop_am_sofa_23b_2s", -- vise-validate: model-hash
	["0XB913059DFFB62BFD"] = "prop_am_sofa_25a_2s", -- vise-validate: model-hash
	["0X4EF8BED0D345285F"] = "prop_am_sofa_28a_3s", -- vise-validate: model-hash
	["0X842691FE8D550CB3"] = "prop_am_sofa_33a_1s", -- vise-validate: model-hash
	["0X122A257DD8C60735"] = "prop_am_sofa_33a_3s", -- vise-validate: model-hash
	["0XD5D071B3C3DB472A"] = "prop_am_sofa_34a_1s", -- vise-validate: model-hash
	["0X5B388BD073D9A3FE"] = "prop_am_sofa_34a_2s", -- vise-validate: model-hash
	["0XAADEEE28528B2FEE"] = "prop_am_sofa_34a_3s", -- vise-validate: model-hash
	["0X1DCBA055A9FFDAC1"] = "prop_am_sofa_35a_1s", -- vise-validate: model-hash
	["0X388F377F69B20F49"] = "prop_am_sofa_35a_2s", -- vise-validate: model-hash
	["0X3F6CBB343F216270"] = "prop_am_sofa_36a_1s", -- vise-validate: model-hash
	["0X928E86BFB4AF3E09"] = "prop_am_sofa_36a_2s", -- vise-validate: model-hash
	["0XEA4DC5013CABA066"] = "prop_am_sofa_38a_l", -- vise-validate: model-hash
	["0XB568704C92B69EAA"] = "prop_am_sofa_38b_l", -- vise-validate: model-hash
	["0XC8353644AC9C37F4"] = "prop_am_sofa_39a_4s", -- vise-validate: model-hash
	["0X0E6B9718F9C6319B"] = "prop_am_sofa_41a_2s", -- vise-validate: model-hash
	["0XDE2797ECC253C2CC"] = "prop_am_sofa_42a_2s", -- vise-validate: model-hash
	["0XFFF827C2DA3A6735"] = "prop_am_sofa_corner_01a", -- vise-validate: model-hash
	["0XA638BAF0941E983D"] = "prop_am_sofa_corner_01b", -- vise-validate: model-hash
	["0XBE0DBC64D1B49A95"] = "prop_am_sofa_corner_01c", -- vise-validate: model-hash
	["0XB56846A3E8D2343C"] = "prop_am_sofa_corner_02a", -- vise-validate: model-hash
	["0X0BB04BE8A8842945"] = "prop_am_sofa_corner_03a", -- vise-validate: model-hash
	["0X3054683FE5ADA4CC"] = "prop_am_sofa_corner_05a", -- vise-validate: model-hash
	["0X9808BB7C1580718B"] = "prop_am_sofa_foam_01a_1s", -- vise-validate: model-hash
	["0X2C914FD2D3409129"] = "prop_am_sofa_ratan_01a_1s", -- vise-validate: model-hash
	["0XB9B6828A802CBD8C"] = "prop_am_sofa_ratan_01a_2s", -- vise-validate: model-hash
	["0XF146C130DE1FE9CC"] = "prop_am_sofa_ratan_corner_01a", -- vise-validate: model-hash
}

-- Verified GTA VI 1.0.2.1 hotel front-desk clerk & concierge ped models (MM3-64 uppercase hashes).
-- Tier 1: Dedicated hotel front-desk & concierge staff (12 models; match in any hotel interior).
local FRONT_DESK_CLERK_MODELS: { [string]: string } = {
	["0X5EF62E4B7D333744"] = "s_f_x_aa_hotelstafffrontdeskhigh_00", -- vise-validate: model-hash
	["0X5D08E91919EAB9F2"] = "s_f_x_aa_hotelstafffrontdeskhip_00", -- vise-validate: model-hash
	["0XC36725CDEF16DC51"] = "s_f_x_aa_hotelstafffrontdesklow_00", -- vise-validate: model-hash
	["0XB775D107FA76801F"] = "s_f_x_aa_hotelstafffrontdeskmid_00", -- vise-validate: model-hash
	["0XBE57B6A7B8E40B8C"] = "s_m_x_aa_hotelstafffrontdeskhigh_00", -- vise-validate: model-hash
	["0X9D14D5F2920E1645"] = "s_m_x_aa_hotelstafffrontdeskhip_00", -- vise-validate: model-hash
	["0XAAC258CB8A287ADF"] = "s_m_x_aa_hotelstafffrontdesklow_00", -- vise-validate: model-hash
	["0X268D3D24EDE9306E"] = "s_m_x_aa_hotelstafffrontdeskmid_00", -- vise-validate: model-hash
	["0XBF3D04D600F9DE1B"] = "s_f_x_yh_yhotelstafffrontdesk_00", -- vise-validate: model-hash
	["0XF56DB4C5ED030C5E"] = "s_m_x_yh_yhotelstafffrontdesk_00", -- vise-validate: model-hash
	["0XBEB10DB4355073C8"] = "s_f_x_yh_yhotelstaffconcierge_00", -- vise-validate: model-hash
	["0X2BB2B91B64B55801"] = "s_m_x_yh_yhotelstaffconcierge_00", -- vise-validate: model-hash
}

-- Tier 1b: Office/lobby receptionists (2 models; ONLY match inside a lodging POI + interior_id ~= 0).
local LOBBY_RECEPTION_MODELS: { [string]: string } = {
	["0X5EC07878B15381FE"] = "s_f_x_aa_officeworkersecurityreception_00", -- vise-validate: model-hash
	["0XC9A9598756EA5928"] = "s_m_x_aa_officeworkersecurityreception_00", -- vise-validate: model-hash
}

-- Tier 2: General hotel staff (4 models; ONLY match inside a lodging POI + interior_id ~= 0 + desk scenario).
local HOTEL_STAFF_MODELS: { [string]: string } = {
	["0X1F2F552E88990536"] = "s_f_x_aa_hotelstaffcasual_00", -- vise-validate: model-hash
	["0X4F6661C9824083B6"] = "s_f_x_aa_hotelstaffmid_00", -- vise-validate: model-hash
	["0XAB178E8E45CC99CA"] = "s_m_x_aa_hotelstaffcasual_00", -- vise-validate: model-hash
	["0XFE5EB14EDBCFAE0B"] = "s_m_x_aa_hotelstaffmid_00", -- vise-validate: model-hash
}

-- Verified GTA VI 1.0.2.1 desk / counter / reception scenario type hashes (JOAAT32).
local CLERK_SCENARIO_HASHES: { [number]: boolean } = {
	[0x3F8BB89E] = true, -- stand_counter_computer
	[0x478E9675] = true, -- stand_counter_laptop
	[0x42F05C9B] = true, -- stand_counter_shopkeeper
	[0x2380A8BF] = true, -- stand_shopkeeper
	[0xD5BA327D] = true, -- stand_clipboard_inventory
	[0x671519D0] = true, -- stand_tablet
	[0x34609DAC] = true, -- stand_write_notebook
	[0xC6315488] = true, -- stand_wait
	[0x219B88D6] = true, -- stand_generic
	[0xE713B2CA] = true, -- lean_counter
	[0x7F5C846D] = true, -- live-verified front-desk clerk stand/work (Tequesta Tides, Emerald, Rico Huxley)
	[0x4B88B206] = true, -- live-verified front-desk clerk desk interaction (High Life, Grand Majestic)
	[0xEA94426F] = true, -- sit_chair_atdesk_computer
	[0xEA729A0C] = true, -- sit_officechair_atdesk_computer
	[0x05F5805C] = true, -- sit_officechair_atdesk_laptop
	[0x51CF9A20] = true, -- sit_officechair_atdesk_cellphone
	[0xBC6C3E39] = true, -- sit_officechair
	[0xA5644C72] = true, -- sit_chair_clipboard_fillout
	[0x18E41A64] = true, -- sit_chair_attable_laptop
	[0x277906BC] = true, -- sit_chair_attable_tablet
	[0xA8D07DD7] = true, -- sit_chair_attable_wait
}

-- Standalone weather-on-sleep fallback table (used ONLY when DynamicWeather.asi is not installed).
-- Weighted toward realistic Vice City skies so waking up after 2+ hours feels naturally varied.
local STANDALONE_SLEEP_WEATHERS: { { hash: number, name: string, weight: number } } = {
	{ hash = 0x614A1F91, name = "Sunny", weight = 24 },
	{ hash = 0x36A83D84, name = "Clear", weight = 22 },
	{ hash = 0x30FDAF5C, name = "Clouds", weight = 18 },
	{ hash = 0xBB898D2D, name = "Overcast", weight = 12 },
	{ hash = 0x5974E8E5, name = "Misty", weight = 6 },
	{ hash = 0x995C7F44, name = "Drizzle", weight = 7 },
	{ hash = 0xE72679D5, name = "Shower", weight = 6 },
	{ hash = 0x54A69840, name = "Rain", weight = 5 },
}

local dynamic_bed_props: { [string]: string } = {}
local dynamic_couch_props: { [string]: string } = {}
local dynamic_camper_vehicles: { [string]: string } = {}
local dynamic_clerk_models: { [string]: string } = {}

type SleepOption = {
	id: string,
	label: string,
	prompt_text: string,
	priority: number,
	fee: number,
	hours: number,
	grant_stamina_buff: boolean,
	resets_car_nap_streak: boolean,
	is_car_nap: boolean,
	in_vehicle: boolean?,
	is_clerk: boolean?,
	x: number,
	y: number,
	z: number,
	source: string,
}

type SeatedPeerState = {
	active: boolean,
	nap_eligible: boolean,
	kind: string?,
	x: number,
	y: number,
	z: number,
	since_sec: number,
}

type UnlockedMotelDoorInfo = {
	was_locked: boolean,
	motel_id: string,
}

local elapsed_sec = 0.0
local next_scan_sec = 0.0
local next_door_scan_sec = 0.0
local next_warn_sec = 0.0

local tracked_ped: string? = nil
local tracked_char_hash: number = 0
local current_option: SleepOption? = nil

local sleep_stage = "idle" -- "idle" | "fade_out" | "rest_hold" | "fade_in"
local stage_started_sec = 0.0
local pending_sleep: SleepOption? = nil
local pending_wake_buff = false
local pending_wake_source = ""
local fade_initiated = false
local fade_pending_revoke = false
local fade_revoke_deadline_sec = 0.0
local own_fade_grace_until_sec = 0.0

-- Balanced car-nap streak & native Pause Menu vehicle-rest picker state
-- (zero in-car hotkeys, zero automatic hints when entering/stopping in a car)
local car_nap_streak = 0
local tracked_veh: string? = nil
local veh_stationary_sec = 0.0
local pause_entry_active = false
local pause_entry_label = ""
local pause_entry_mode = ""

local picker_open = false
local picker_menu: any = nil
local picker_base_opt: SleepOption? = nil
local picker_selected_hours = CAR_NAP_DEFAULT_HOURS
local picker_cur_h = 0
local picker_cur_m = 0
local picker_rows_by_hrs: { [number]: any } = {}
local picker_confirm_row: any = nil
local picker_esc_was_down = false
local picker_handbrake_veh: string? = nil
local pending_picker_open_mode: string? = nil
local ui_needs_drain = false
local ui_drain_frames = 0
local was_game_paused = false
local pause_release_grace_until_sec = 0.0

-- Both-protagonist tiredness sync & vanilla safehouse sleep observer state
local pending_partner_sync_for: number? = nil
local partner_sync_settle_until_sec = 0.0
local partner_sync_settle_char: number = 0
local prev_clock_min: number? = nil
local prev_clock_sec: number = 0.0
local prev_clock_in_veh = false
local prev_stamina_recharge: number? = nil
local prev_max_stamina: number? = nil
local ignore_clock_jump_until_sec = 0.0

-- Runtime-only unlocked motel room doors (restored automatically on mission/cutscene/switch/unload)
local unlocked_motel_doors: { [string]: UnlockedMotelDoorInfo } = {}

local seated_peer: SeatedPeerState = {
	active = false,
	nap_eligible = false,
	kind = nil,
	x = 0.0,
	y = 0.0,
	z = 0.0,
	since_sec = 0.0,
}

local prompt_handle: any = nil
local clerk_prompt_handle: any = nil
local prompt_was_active = false
local tracked_clerk_handle: string? = nil
local dynamic_weather_ready = false
local last_standalone_weather_hash: number = 0

-- Native Pause Map blip state (motels, hotels & inns ONLY; zero per-tick churn)
local blips_active = false
local next_blip_retry_sec = 0.0
local active_blip_handles: { number } = {}
local pending_remove_blips: { { handle: number, retries: number } } = {}
local pending_mod_blips: { { handle: number, attempts: number, next_sec: number } } = {}
local registered_text_keys: { number } = {}
local custom_pin_sprite: number? = nil
local custom_pin_style: number? = nil
local custom_pin_attempted = false
local blip_remove_buf = buffer.create(4)

-- Deferred Pause-Map-only modifier tracking for ViceLiving motel blips (Sunlite, Velvet Palm).
-- vice_living_phone.luau applies MAP::_BLIP_SET_STYLE one blip per tick on "vice_living.map.places",
-- so we apply BLIP_MODIFIER_PAUSE_MAP_ONLY after its queue drains (two verified passes with bounded retry).
type ViceLivingMotelBlip = {
	name: string,
	success_passes: number,
	attempts: number,
	next_apply_sec: number,
}
local vl_motel_blips: { [number]: ViceLivingMotelBlip } = {}
local vl_batch_total_entries = 0
local VL_BLIP_MAX_ATTEMPTS = 12
local OWN_BLIP_MOD_MAX_ATTEMPTS = 10

local function log_info(msg: string)
	vise.log(LOG_PREFIX .. msg)
end

local function log_warn(msg: string)
	if elapsed_sec < next_warn_sec then
		return
	end
	next_warn_sec = elapsed_sec + ERROR_LOG_COOLDOWN_SEC
	vise.log(LOG_PREFIX .. "WARN: " .. msg)
end

local function is_finite_number(v: any): boolean
	return type(v) == "number" and v == v and v ~= math.huge and v ~= -math.huge
end

local function is_valid_handle(h: any): boolean
	if type(h) ~= "string" or #h == 0 then
		return false
	end
	if vise and vise.native and vise.native.handle_valid then
		local ok, valid = pcall(vise.native.handle_valid, h)
		return ok and valid == true
	end
	return #h == 16 and h ~= ZERO_HANDLE
end

local function is_valid_u64(v: any): boolean
	return type(v) == "string" and v ~= "" and v ~= NULL_U64 and v ~= "0x0"
end

local function is_mission_active(): boolean
	if vise and vise.story and type(vise.story.is_mission_active) == "function" then
		local ok_st, st_active = pcall(vise.story.is_mission_active)
		if ok_st and st_active == true then
			return true
		end
	end
	local ok_mis, in_mission = pcall(vise.native.call, "INVENTORY::_HAS_PLAYER_GOT_MISSION_INVENTORY", "->b")
	return ok_mis and in_mission == true
end

local function safe_call(name: string, sig: string, ...: any): (boolean, ...any)
	local ok, r1, r2, r3 = pcall(vise.native.call, name, sig, ...)
	if not ok then
		log_warn(name .. " failed: " .. tostring(r1))
		return false, nil
	end
	return true, r1, r2, r3
end

local function show_hint(title: string, body: string)
	local b_title = buffer.create(#title + 1)
	buffer.writestring(b_title, 0, title)
	local b_body = buffer.create(#body + 1)
	buffer.writestring(b_body, 0, body)
	pcall(vise.native.call, "VISE::_SHOW_HINT", "buf,buf,f32,u32,u32,u32,u32->i32", b_title, b_body, HINT_DURATION_SEC, 0, 0, 0, 0)
end

local function input_is_down(key: any): boolean
	if not vise or not vise.input then
		return false
	end
	if type(key) == "number" and vise.input.is_key_down then
		local ok, v = pcall(vise.input.is_key_down, key)
		if ok and v == true then
			return true
		end
	end
	if vise.input.is_down then
		local ok, v = pcall(vise.input.is_down, key)
		return ok and v == true
	end
	return false
end

local function pad_axis_value(axis: string): number
	if not vise or not vise.input or not vise.input.pad_axis then
		return 0.0
	end
	local ok, v = pcall(vise.input.pad_axis, axis)
	if ok and is_finite_number(v) then
		return v :: number
	end
	return 0.0
end

local function pad_is_down(button: string): boolean
	if not vise or not vise.input or not vise.input.pad_is_down then
		return false
	end
	local ok, v = pcall(vise.input.pad_is_down, button)
	return ok and v == true
end

local function input_just_pressed(key: any): boolean
	if not vise or not vise.input or not vise.input.just_pressed then
		return false
	end
	local ok, v = pcall(vise.input.just_pressed, key)
	return ok and v == true
end

local function pad_just_pressed(button: string): boolean
	if not vise or not vise.input or not vise.input.pad_just_pressed then
		return false
	end
	local ok, v = pcall(vise.input.pad_just_pressed, button)
	return ok and v == true
end

local function has_vehicle_drive_input(): boolean
	if input_is_down("W") or input_is_down("S") or input_is_down("A") or input_is_down("D")
		or input_is_down("UP") or input_is_down("DOWN") or input_is_down("LEFT") or input_is_down("RIGHT")
		or input_is_down("SPACE") or pad_is_down("RB") or pad_is_down("LB") then
		return true
	end
	if math.abs(pad_axis_value("RT")) >= TRIGGER_INPUT_DEADZONE then
		return true
	end
	if math.abs(pad_axis_value("LT")) >= TRIGGER_INPUT_DEADZONE then
		return true
	end
	if math.abs(pad_axis_value("LX")) >= STEER_INPUT_DEADZONE then
		return true
	end
	if math.abs(pad_axis_value("LY")) >= STEER_INPUT_DEADZONE then
		return true
	end
	return false
end

local function get_other_protagonist_hash(who: number): number?
	if who == PERSCHAR_JASON then
		return PERSCHAR_LUCIA
	elseif who == PERSCHAR_LUCIA then
		return PERSCHAR_JASON
	end
	return nil
end

local function protagonist_name(who: number): string
	if who == PERSCHAR_JASON then
		return "Jason"
	elseif who == PERSCHAR_LUCIA then
		return "Lucia"
	end
	return string.format("0x%08X", who)
end

if vise and vise.events and vise.events.on then
	pcall(vise.events.on, "world_seating:state", function(payload: any)
		if type(payload) == "table" and payload.active == true then
			local was_active = seated_peer.active
			seated_peer.active = true
			seated_peer.nap_eligible = payload.nap_eligible == true
			seated_peer.kind = if type(payload.kind) == "string" then payload.kind else nil
			if is_finite_number(payload.x) and is_finite_number(payload.y) and is_finite_number(payload.z) then
				seated_peer.x = payload.x :: number
				seated_peer.y = payload.y :: number
				seated_peer.z = payload.z :: number
			end
			if not was_active then
				seated_peer.since_sec = elapsed_sec
				next_scan_sec = math.min(next_scan_sec, elapsed_sec + NAP_SETTLE_SEC)
			end
		else
			seated_peer.active = false
			seated_peer.nap_eligible = false
			seated_peer.kind = nil
			if current_option ~= nil and ((current_option :: SleepOption).id == "seated_nap" or (current_option :: SleepOption).id == "seated_couch_rest") then
				current_option = nil
			end
			next_scan_sec = elapsed_sec
		end
	end)

	pcall(vise.events.on, "motel_sleep:register_bed", function(payload: any)
		if type(payload) ~= "table" or type(payload.model) ~= "string" then
			return
		end
		local mh = string.upper(payload.model)
		if string.match(mh, "^0X%x+$") == nil or mh == NULL_U64 then
			return
		end
		local label = if type(payload.name) == "string" and payload.name ~= "" then payload.name else "Bed"
		dynamic_bed_props[mh] = label
	end)

	pcall(vise.events.on, "motel_sleep:register_couch", function(payload: any)
		if type(payload) ~= "table" or type(payload.model) ~= "string" then
			return
		end
		local mh = string.upper(payload.model)
		if string.match(mh, "^0X%x+$") == nil or mh == NULL_U64 then
			return
		end
		local label = if type(payload.name) == "string" and payload.name ~= "" then payload.name else "Couch"
		dynamic_couch_props[mh] = label
	end)

	pcall(vise.events.on, "motel_sleep:register_camper", function(payload: any)
		if type(payload) ~= "table" or type(payload.model) ~= "string" then
			return
		end
		local mh = string.upper(payload.model)
		if string.match(mh, "^0X%x+$") == nil or mh == NULL_U64 then
			return
		end
		local label = if type(payload.name) == "string" and payload.name ~= "" then payload.name else "Camper"
		dynamic_camper_vehicles[mh] = label
	end)

	pcall(vise.events.on, "motel_sleep:register_clerk_model", function(payload: any)
		if type(payload) ~= "table" or type(payload.model) ~= "string" then
			return
		end
		local mh = string.upper(payload.model)
		if string.match(mh, "^0X%x+$") == nil or mh == NULL_U64 then
			return
		end
		local label = if type(payload.name) == "string" and payload.name ~= "" then payload.name else "Front Desk Clerk"
		dynamic_clerk_models[mh] = label
	end)

	pcall(vise.events.on, "dynamic_weather:ready", function(payload: any)
		if type(payload) ~= "table" or payload.active ~= false then
			dynamic_weather_ready = true
		else
			dynamic_weather_ready = false
		end
	end)

	if vise.events.emit then
		pcall(vise.events.emit, "dynamic_weather:ping", { from = "motel_sleep" })
	end

	-- Hide ViceLiving motel blips (Sunlite Motel, Velvet Palm Motel) on radar & vehicle hold-Down
	-- look mode while keeping them visible & hoverable on the Pause Map.
	pcall(vise.events.on, "vice_living.map.places", function(payload: any)
		if type(payload) ~= "table" or type(payload.list) ~= "string" then
			return
		end
		if payload.part == 1 then
			vl_motel_blips = {}
			vl_batch_total_entries = 0
		end
		local matched_ids: { number } = {}
		for entry in string.gmatch(payload.list :: string, "[^;]+") do
			vl_batch_total_entries += 1
			local id_s, _icon_s, words = string.match(entry, "^(%-?%d+):([^:]*):(.*)$")
			if id_s ~= nil and words ~= nil then
				local id_num = tonumber(id_s)
				if is_finite_number(id_num) and math.floor(id_num :: number) ~= 0 then
					local low = string.lower(words)
					if string.find(low, "motel", 1, true) ~= nil
						or string.find(low, "sunlite", 1, true) ~= nil
						or string.find(low, "velvet palm", 1, true) ~= nil
					then
						local h = math.floor(id_num :: number)
						vl_motel_blips[h] = {
							name = words,
							success_passes = 0,
							attempts = 0,
							next_apply_sec = elapsed_sec + 2.0,
						}
						table.insert(matched_ids, h)
					end
				end
			end
		end
		if #matched_ids > 0 then
			local delay = math.max(2.0, vl_batch_total_entries * 0.05)
			for _, h in ipairs(matched_ids) do
				local rec = vl_motel_blips[h]
				if rec ~= nil then
					rec.next_apply_sec = elapsed_sec + delay
				end
			end
		end
	end)
end

local function lookup_bed_prop(mh: string): string?
	local n = BED_PROPS[mh]
	if n ~= nil then
		return n
	end
	return dynamic_bed_props[mh]
end

local function lookup_couch_prop(mh: string): string?
	local n = COUCH_PROPS[mh]
	if n ~= nil then
		return n
	end
	return dynamic_couch_props[mh]
end

local function lookup_camper_vehicle(mh: string): string?
	local n = CAMPER_VEHICLES[mh]
	if n ~= nil then
		return n
	end
	return dynamic_camper_vehicles[mh]
end

local function classify_clerk_model(mh: string, in_hotel_poi: boolean): (number, string?)
	local t1 = FRONT_DESK_CLERK_MODELS[mh] or dynamic_clerk_models[mh]
	if t1 ~= nil then
		return 1, t1
	end
	if in_hotel_poi then
		local t1b = LOBBY_RECEPTION_MODELS[mh]
		if t1b ~= nil then
			return 1, t1b
		end
		local t2 = HOTEL_STAFF_MODELS[mh]
		if t2 ~= nil then
			return 2, t2
		end
	end
	return 0, nil
end

local function find_nearby_front_desk_clerk(
	ped: string,
	px: number,
	py: number,
	pz: number,
	interior_id: number,
	poi: LodgingSpot?
): (string?, number?, number?, number?, string?)
	if interior_id == 0 then
		tracked_clerk_handle = nil
		return nil, nil, nil, nil, nil
	end

	local in_hotel_poi = poi ~= nil and (poi :: LodgingSpot).kind ~= "safehouse"
	local ok_pt, partner_raw = safe_call("PLAYER::_GET_PARTNER_PED", "->h")
	local partner_ped: string? = if ok_pt and is_valid_handle(partner_raw) then (partner_raw :: string) else nil

	local vol = -1
	local itemset = 0
	local best_ent: string? = nil
	local best_x: number?, best_y: number?, best_z: number? = nil, nil, nil
	local best_name: string? = nil
	local best_score = math.huge

	local ok_v, v_raw = safe_call(
		"VOLUME::_CREATE_VOLUME_BY_HASH",
		"u32,v3,v3,v3->i32",
		VOL_SPHERE_HASH,
		px,
		py,
		pz,
		0.0,
		0.0,
		0.0,
		CLERK_SCAN_RADIUS_M,
		CLERK_SCAN_RADIUS_M,
		CLERK_SCAN_RADIUS_M
	)
	if ok_v and is_finite_number(v_raw) and (v_raw :: number) ~= -1 and (v_raw :: number) ~= 0 then
		vol = math.floor(v_raw :: number)
	end
	local ok_s, s_raw = safe_call("ITEMSETS::CREATE_ITEMSET", "b->i32", true)
	if ok_s and is_finite_number(s_raw) and (s_raw :: number) ~= 0 and (s_raw :: number) ~= -1 then
		itemset = math.floor(s_raw :: number)
	end

	pcall(function()
		if vol == -1 or itemset == 0 then
			return
		end
		safe_call("ENTITY::_GET_ENTITY_ALL_IN_VOLUME", "i32,i32,i32->i32", vol, itemset, ENTITY_TYPE_PED)
		local ok_n, sz_raw = safe_call("ITEMSETS::GET_ITEMSET_SIZE", "i32->i32", itemset)
		if ok_n and is_finite_number(sz_raw) then
			local count = math.min(math.max(0, math.floor(sz_raw :: number)), MAX_CLERK_SCAN_ITEMS)
			for i = 0, count - 1 do
				local ok_it, item_raw = safe_call("ITEMSETS::GET_INDEXED_ITEM_IN_ITEMSET", "i32,i32->i32", i, itemset)
				if ok_it and is_finite_number(item_raw) then
					local ok_e, ent_raw = safe_call("MISC::_GET_ENTITY_FROM_ITEM", "i32->h", math.floor(item_raw :: number))
					if ok_e and is_valid_handle(ent_raw) then
						local ent = ent_raw :: string
						if ent ~= ped and ent ~= partner_ped then
							local ok_m, m_raw = safe_call("ENTITY::GET_ENTITY_MODEL", "h->u64", ent)
							if ok_m and type(m_raw) == "string" then
								local mh = string.upper(m_raw :: string)
								local tier, mdl_name = classify_clerk_model(mh, in_hotel_poi)
								if tier > 0 and mdl_name ~= nil then
									local ok_ex, exists = safe_call("ENTITY::DOES_ENTITY_EXIST", "h->b", ent)
									local ok_dead, dead = safe_call("ENTITY::IS_ENTITY_DEAD", "h->b", ent)
									local ok_dd, dd = safe_call("PED::IS_PED_DEAD_OR_DYING", "h->b", ent)
									local ok_vis, vis = safe_call("ENTITY::IS_ENTITY_VISIBLE", "h->b", ent)
									local ok_hu, human = safe_call("PED::IS_PED_HUMAN", "h->b", ent)
									local ok_pl, is_pl = safe_call("PED::IS_PED_A_PLAYER", "h->b", ent)
									local ok_mis, is_mis = safe_call("ENTITY::IS_ENTITY_A_MISSION_ENTITY", "h->b", ent)
									if ok_ex and exists == true
										and (not ok_dead or dead ~= true)
										and (not ok_dd or dd ~= true)
										and (not ok_vis or vis == true)
										and ok_hu and human == true
										and (not ok_pl or is_pl ~= true)
										and (not ok_mis or is_mis ~= true)
									then
										local ok_ci, c_int_raw = safe_call("INTERIOR::GET_INTERIOR_FROM_ENTITY", "h->i32", ent)
										local c_int = if ok_ci and is_finite_number(c_int_raw) then math.floor(c_int_raw :: number) else 0
										local ok_veh, in_v = safe_call("PED::IS_PED_IN_ANY_VEHICLE", "h,b,b,b->b", ent, false, false, false)
										local ok_rag, rag = safe_call("PED::IS_PED_RAGDOLL", "h->b", ent)
										local ok_fl, flee = safe_call("PED::IS_PED_FLEEING", "h->b", ent)
										local ok_cmb, cmb = safe_call("PED::IS_PED_IN_COMBAT", "h,u64,u64->b", ent, NULL_U64, NULL_U64)
										local ok_sh, shoot = safe_call("PED::IS_PED_SHOOTING", "h->b", ent)
										local ok_spd, spd_raw = safe_call("ENTITY::GET_ENTITY_SPEED", "h->f32", ent)
										local speed_ok = (not ok_spd) or (is_finite_number(spd_raw) and (spd_raw :: number) < CLERK_MAX_SPEED_MPS)
										if c_int == interior_id
											and (not ok_veh or in_v ~= true)
											and (not ok_rag or rag ~= true)
											and (not ok_fl or flee ~= true)
											and (not ok_cmb or cmb ~= true)
											and (not ok_sh or shoot ~= true)
											and speed_ok
										then
											local tier_ok = tier == 1
											if not tier_ok then
												local ok_st, st_raw = safe_call("TASK::_GET_SCENARIO_TYPE_OF_POINT_PED_IS_USING", "h->u32", ent)
												if ok_st and is_finite_number(st_raw) and CLERK_SCENARIO_HASHES[math.floor(st_raw :: number)] == true then
													tier_ok = true
												end
											end
											if tier_ok then
												local ok_c, cx, cy, cz = safe_call("ENTITY::GET_ENTITY_COORDS", "h,b->v3", ent, true)
												if ok_c and is_finite_number(cx) and is_finite_number(cy) and is_finite_number(cz) then
													local dx = (cx :: number) - px
													local dy = (cy :: number) - py
													local dz = math.abs((cz :: number) - pz)
													local d2 = math.sqrt(dx * dx + dy * dy)
													if d2 <= CLERK_PROMPT_RANGE_M and dz <= 1.80 then
														local ok_los, has_los = safe_call("ENTITY::HAS_ENTITY_CLEAR_LOS_TO_ENTITY", "h,h,b,b->b", ped, ent, false, false)
														if not (ok_los and has_los == true) then
															ok_los, has_los = safe_call("ENTITY::HAS_ENTITY_CLEAR_LOS_TO_ENTITY", "h,h,b,b->b", ent, ped, false, false)
														end
														if ok_los and has_los == true then
															local score = d2 - (if tracked_clerk_handle == ent then CLERK_HYSTERESIS_M else 0.0)
															if score < best_score then
																best_score = score
																best_ent = ent
																local shift = if d2 > 0.25 then math.min(0.75, d2 * 0.35) else 0.0
																best_x = (cx :: number) - (dx / math.max(d2, 0.001)) * shift
																best_y = (cy :: number) - (dy / math.max(d2, 0.001)) * shift
																best_z = (cz :: number) + 0.35
																best_name = mdl_name
															end
														end
													end
												end
											end
										end
									end
								end
							end
						end
					end
				end
			end
		end
		safe_call("ITEMSETS::_CLEAR_ITEMSET", "i32->", itemset)
	end)

	if itemset ~= 0 then
		safe_call("ITEMSETS::DESTROY_ITEMSET", "i32->", itemset)
	end
	if vol ~= -1 then
		safe_call("VOLUME::DELETE_VOLUME", "i32->", vol)
	end

	tracked_clerk_handle = best_ent
	return best_ent, best_x, best_y, best_z, best_name
end

-- ============================================================================
-- Native Pause Map blips for motels, hotels & inns ONLY (zero safehouses/showers)
-- ============================================================================
local function build_bed_icon_rgba(): string
	local w, h = 64, 64
	local buf = buffer.create(w * h * 4)

	local function fill_rect(x0: number, y0: number, x1: number, y1: number)
		for y = math.max(0, y0), math.min(h - 1, y1) do
			for x = math.max(0, x0), math.min(w - 1, x1) do
				local o = (y * w + x) * 4
				buffer.writeu8(buf, o + 0, 0x14)
				buffer.writeu8(buf, o + 1, 0x14)
				buffer.writeu8(buf, o + 2, 0x14)
				buffer.writeu8(buf, o + 3, 255)
			end
		end
	end

	local function fill_circle(cx: number, cy: number, r: number)
		local r2 = r * r
		for y = math.max(0, math.floor(cy - r - 1)), math.min(h - 1, math.ceil(cy + r + 1)) do
			for x = math.max(0, math.floor(cx - r - 1)), math.min(w - 1, math.ceil(cx + r + 1)) do
				local dx = x - cx
				local dy = y - cy
				if (dx * dx + dy * dy) <= r2 then
					local o = (y * w + x) * 4
					buffer.writeu8(buf, o + 0, 0x14)
					buffer.writeu8(buf, o + 1, 0x14)
					buffer.writeu8(buf, o + 2, 0x14)
					buffer.writeu8(buf, o + 3, 255)
				end
			end
		end
	end

	fill_rect(10, 17, 15, 48)
	fill_circle(12.5, 17.5, 2.5)
	fill_rect(18, 25, 27, 32)
	fill_circle(20, 28.5, 3.5)
	fill_circle(25, 28.5, 3.5)
	fill_rect(29, 24, 49, 34)
	fill_circle(48, 29, 5.0)
	fill_rect(10, 35, 53, 41)
	fill_rect(48, 35, 53, 48)

	return buffer.tostring(buf)
end

local function ensure_custom_pin_style(): number?
	if custom_pin_style ~= nil then
		return custom_pin_style
	end
	if custom_pin_attempted then
		return nil
	end
	custom_pin_attempted = true

	local g = (vise :: any).gameui
	if type(g) ~= "table" or type(g.map) ~= "table" then
		return nil
	end
	if type(g.map.sprite_add) ~= "function" or type(g.map.style_add) ~= "function" then
		return nil
	end

	local ok_sp, sp = pcall(g.map.sprite_add, "motel_sleep_bed_spr", {
		rgba = build_bed_icon_rgba(),
		width = 64,
		height = 64,
		frame = "safehouse",
		fit = "inside",
		ground = 0xF2EFEA,
	})
	if not ok_sp or not is_finite_number(sp) or math.floor(sp :: number) == 0 then
		return nil
	end
	local sp_hash = math.floor(sp :: number)
	custom_pin_sprite = sp_hash

	local ok_st, st = pcall(g.map.style_add, "motel_sleep_bed_sty", {
		parent = BLIP_STYLE_SAFEHOUSE,
		sprite = sp_hash,
		size = 1.0,
	})
	if not ok_st or not is_finite_number(st) or math.floor(st :: number) == 0 then
		if type(g.map.sprite_remove) == "function" then
			pcall(g.map.sprite_remove, sp_hash)
		end
		custom_pin_sprite = nil
		return nil
	end

	custom_pin_style = math.floor(st :: number)
	return custom_pin_style
end

local function release_custom_pin_style()
	local st = custom_pin_style
	local sp = custom_pin_sprite
	custom_pin_style = nil
	custom_pin_sprite = nil
	custom_pin_attempted = false

	local g = (vise :: any).gameui
	if type(g) ~= "table" or type(g.map) ~= "table" then
		return
	end
	if st ~= nil and type(g.map.style_remove) == "function" then
		pcall(g.map.style_remove, st)
	end
	if sp ~= nil and type(g.map.sprite_remove) == "function" then
		pcall(g.map.sprite_remove, sp)
	end
end

local function is_blip_eligible_spot(spot: LodgingSpot): boolean
	if spot.map_blip == false then
		return false
	end
	if LEONIDA_MOTELS_HYBRID and LEONIDA_MOTELS_OWNED_IDS[spot.id] then
		return false
	end
	return spot.kind == "motel" or spot.kind == "hotel" or spot.kind == "inn"
end

local function collect_map_blip_spots(): { LodgingSpot }
	local selected: { LodgingSpot } = {}
	local dedup_r2 = MAP_BLIP_DEDUP_RADIUS_M * MAP_BLIP_DEDUP_RADIUS_M
	local function maybe_add(spot: LodgingSpot)
		local too_close = false
		for _, prev in ipairs(selected) do
			local dx = spot.x - prev.x
			local dy = spot.y - prev.y
			if (dx * dx + dy * dy) < dedup_r2 then
				too_close = true
				break
			end
		end
		if not too_close then
			table.insert(selected, spot)
		end
	end

	for _, spot in ipairs(LODGING_SPOTS) do
		if is_blip_eligible_spot(spot) then
			maybe_add(spot)
		end
	end
	if LEONIDA_MOTELS_HYBRID then
		for _, pin in ipairs(LEONIDA_MOTELS_MAP_PINS) do
			maybe_add(pin)
		end
	end
	return selected
end

local function try_remove_blip_handle(handle: number): boolean
	if handle == 0 then
		return true
	end
	buffer.writei32(blip_remove_buf, 0, handle)
	local ok = safe_call("MAP::REMOVE_BLIP", "buf->", blip_remove_buf)
	if not ok then
		return false
	end
	return buffer.readi32(blip_remove_buf, 0) == 0
end

local function drain_pending_blip_removals()
	if #pending_remove_blips == 0 then
		return
	end
	local remaining: { { handle: number, retries: number } } = {}
	for _, entry in ipairs(pending_remove_blips) do
		if not try_remove_blip_handle(entry.handle) then
			local next_retries = entry.retries + 1
			if next_retries < BLIP_REMOVE_MAX_RETRIES then
				table.insert(remaining, { handle = entry.handle, retries = next_retries })
			end
		end
	end
	pending_remove_blips = remaining
end

local function acquire_blip_text_key(text: string): number?
	local g = (vise :: any).gameui
	if type(g) ~= "table" or type(g.text_key) ~= "function" then
		return nil
	end
	local ok, hash = pcall(g.text_key, text)
	if ok and is_finite_number(hash) and math.floor(hash :: number) ~= 0 then
		return math.floor(hash :: number)
	end
	return nil
end

local function clear_registered_labels(allow_natives: boolean)
	if allow_natives then
		local g = (vise :: any).gameui
		if type(g) == "table" and type(g.text_key_release) == "function" then
			for _, hash in ipairs(registered_text_keys) do
				pcall(g.text_key_release, hash)
			end
		end
	end
	registered_text_keys = {}
end

local function teardown_lodging_blips(reason: string?, allow_natives: boolean, release_style: boolean?, queue_failed_removals: boolean?)
	local had_blips = blips_active or #active_blip_handles > 0
	local should_queue = queue_failed_removals ~= false
	if allow_natives then
		for _, handle in ipairs(active_blip_handles) do
			if not try_remove_blip_handle(handle) and should_queue then
				table.insert(pending_remove_blips, { handle = handle, retries = 1 })
			end
		end
		if should_queue then
			drain_pending_blip_removals()
		else
			pending_remove_blips = {}
		end
	else
		pending_remove_blips = {}
	end
	active_blip_handles = {}
	pending_mod_blips = {}
	blips_active = false
	clear_registered_labels(allow_natives)
	if release_style == true then
		release_custom_pin_style()
	end
	if had_blips and reason ~= nil then
		log_info("cleared lodging map blips (" .. reason .. ")")
	end
end

local function retry_pending_own_blip_modifiers()
	if not blips_active or #pending_mod_blips == 0 then
		return
	end
	local remaining: { { handle: number, attempts: number, next_sec: number } } = {}
	for _, entry in ipairs(pending_mod_blips) do
		if elapsed_sec < entry.next_sec then
			table.insert(remaining, entry)
		else
			local ok_mod, mod_res = safe_call("MAP::BLIP_ADD_MODIFIER", "i32,u32->b", entry.handle, BLIP_MODIFIER_PAUSE_MAP_ONLY)
			if not (ok_mod and mod_res == true) then
				local next_attempts = entry.attempts + 1
				if next_attempts < OWN_BLIP_MOD_MAX_ATTEMPTS then
					table.insert(remaining, {
						handle = entry.handle,
						attempts = next_attempts,
						next_sec = elapsed_sec + 0.5,
					})
				end
			end
		end
	end
	pending_mod_blips = remaining
end

local function ensure_lodging_blips()
	if not ENABLE_LODGING_MAP_BLIPS or blips_active or elapsed_sec < next_blip_retry_sec then
		return
	end
	drain_pending_blip_removals()

	local pin_style = ensure_custom_pin_style()
	local use_native_pin = pin_style ~= nil
	local style_hash = if pin_style ~= nil then (pin_style :: number) else BLIP_STYLE_SAFEHOUSE
	local spots = collect_map_blip_spots()
	local created = 0
	local labeled = 0
	local pause_only = 0
	pending_mod_blips = {}

	for _, spot in ipairs(spots) do
		-- Lease a real native CText key via VISE's gameui.text_key bridge (the exact API used by
		-- Real Garages VI / game_ui.luau). Never pass synthetic hashes absent from CText via
		-- VISE::_SET_TEXT_LABEL, which causes blank dark-square Pause Map hover cards.
		local label_hash = acquire_blip_text_key(spot.name)

		local ok_add, h_raw = safe_call("MAP::BLIP_ADD_FOR_COORDS", "u32,v3->i32", style_hash, spot.x, spot.y, spot.z)
		if ok_add and is_finite_number(h_raw) and math.floor(h_raw :: number) ~= 0 then
			local h = math.floor(h_raw :: number)
			if not use_native_pin then
				safe_call("MAP::SET_BLIP_SPRITE", "i32,u32,b->", h, BLIP_AMBIENT_BED, false)
				safe_call("MAP::_BLIP_OVERRIDE_COLOUR", "i32,b,u32->b", h, true, COLOR_WHITE)
			end
			local ok_mod, mod_res = safe_call("MAP::BLIP_ADD_MODIFIER", "i32,u32->b", h, BLIP_MODIFIER_PAUSE_MAP_ONLY)
			if ok_mod and mod_res == true then
				pause_only += 1
			else
				table.insert(pending_mod_blips, {
					handle = h,
					attempts = 1,
					next_sec = elapsed_sec + 0.5,
				})
			end
			if label_hash ~= nil then
				safe_call("MAP::_BLIP_SET_TEXT_BY_HASH", "i32,u32->", h, label_hash :: number)
				table.insert(registered_text_keys, label_hash :: number)
				labeled += 1
			end
			table.insert(active_blip_handles, h)
			created += 1
		elseif label_hash ~= nil then
			local g = (vise :: any).gameui
			if type(g) == "table" and type(g.text_key_release) == "function" then
				pcall(g.text_key_release, label_hash :: number)
			end
		end
	end

	if created > 0 then
		blips_active = true
		next_blip_retry_sec = 0.0
		log_info(string.format("created %d lodging map blips (native_pin=%s, text_keys=%d, pause_only=%d)", created, tostring(use_native_pin), labeled, pause_only))
	else
		clear_registered_labels(true)
		next_blip_retry_sec = elapsed_sec + 1.0
	end
end

local function apply_pending_viceliving_motel_blips()
	if not ENABLE_LODGING_MAP_BLIPS then
		return
	end
	local to_remove: { number } = {}
	for h, rec in pairs(vl_motel_blips) do
		if rec.success_passes >= 2 or rec.attempts >= VL_BLIP_MAX_ATTEMPTS then
			table.insert(to_remove, h)
		elseif elapsed_sec >= rec.next_apply_sec then
			rec.attempts += 1
			local ok_mod, mod_res = safe_call("MAP::BLIP_ADD_MODIFIER", "i32,u32->b", h, BLIP_MODIFIER_PAUSE_MAP_ONLY)
			if ok_mod and mod_res == true then
				rec.success_passes += 1
				if rec.success_passes == 1 then
					rec.next_apply_sec = elapsed_sec + 2.5
					log_info(string.format("applied Pause-Map-only modifier to ViceLiving motel blip %d (%s)", h, rec.name))
				else
					table.insert(to_remove, h)
				end
			else
				rec.next_apply_sec = elapsed_sec + 1.0
				if rec.attempts >= VL_BLIP_MAX_ATTEMPTS then
					table.insert(to_remove, h)
				end
			end
		end
	end
	for _, h in ipairs(to_remove) do
		vl_motel_blips[h] = nil
	end
end

-- ============================================================================
-- Runtime-Only Mission-Gated Motel Room Door Unlocking (Starlet, Sweetbay, Big Day, Easy Inn)
-- ============================================================================
local function find_motel_unlock_zone(px: number, py: number, pz: number): MotelUnlockZone?
	for _, z in ipairs(MOTEL_UNLOCK_ZONES) do
		local dx = px - z.x
		local dy = py - z.y
		local dz = math.abs(pz - z.z)
		if (dx * dx + dy * dy) <= (z.radius * z.radius) and dz <= 16.0 then
			return z
		end
	end
	return nil
end

local function restore_all_motel_doors(reason: string?, allow_natives: boolean)
	local restored = 0
	if allow_natives then
		for dh, info in pairs(unlocked_motel_doors) do
			if is_valid_u64(dh) then
				local ok_reg, registered = safe_call("OBJECT::_HAS_DOOR_BEEN_REGISTERED", "u64->b", dh)
				if not ok_reg or registered == true then
					safe_call("OBJECT::_RESET_DOOR_ACCESS_TYPE", "u64->", dh)
					safe_call("OBJECT::_RESET_DOOR_ACCESS_GROUP", "u64->", dh)
					if info.was_locked == true then
						safe_call("OBJECT::_REQUEST_SET_DOOR_FLAGS", "u64,b,u32,u32,u32->", dh, true, 0, 0, DOOR_REQ_UNLOCK_MASK)
						safe_call("OBJECT::_SET_DOOR_LOCK_STATE", "u64,i32->", dh, 1)
					end
					restored += 1
				end
			end
		end
	end
	unlocked_motel_doors = {}
	if restored > 0 and reason ~= nil then
		log_info(string.format("restored %d motel room door(s) (%s)", restored, reason))
	end
end

local function is_eligible_motel_door(ent: string, zone: MotelUnlockZone): boolean
	-- Filter strictly BEFORE OBJECT::_GET_DOOR_FROM_ENTITY so dead/dynamic/exterior props with
	-- zero GUID never reach 0x3CE2A4F's unchecked lookup deref.
	local ok_ex, exists = safe_call("ENTITY::DOES_ENTITY_EXIST", "h->b", ent)
	if not ok_ex or exists ~= true then
		return false
	end
	local ok_dead, dead = safe_call("ENTITY::IS_ENTITY_DEAD", "h->b", ent)
	if not ok_dead or dead == true then
		return false
	end
	local ok_mis, is_mis = safe_call("ENTITY::IS_ENTITY_A_MISSION_ENTITY", "h->b", ent)
	if not ok_mis or is_mis == true then
		return false
	end
	local ok_int, door_int_raw = safe_call("INTERIOR::GET_INTERIOR_FROM_ENTITY", "h->i32", ent)
	local door_interior = if ok_int and is_finite_number(door_int_raw) then math.floor(door_int_raw :: number) else 0
	if door_interior == 0 then
		return false
	end
	local ok_pos, dx, dy, dz = safe_call("ENTITY::GET_ENTITY_COORDS", "h,b->v3", ent, true)
	if not ok_pos or not is_finite_number(dx) or not is_finite_number(dy) or not is_finite_number(dz) then
		return false
	end
	local rx = (dx :: number) - zone.x
	local ry = (dy :: number) - zone.y
	if (rx * rx + ry * ry) > (zone.radius * zone.radius) or math.abs((dz :: number) - zone.z) > 16.0 then
		return false
	end
	return true
end

local function scan_and_unlock_motel_doors(px: number, py: number, pz: number, zone: MotelUnlockZone)
	if not ENABLE_MOTEL_DOOR_UNLOCK then
		return
	end
	local vol = -1
	local itemset = 0

	local ok_v, v_raw = safe_call(
		"VOLUME::_CREATE_VOLUME_BY_HASH",
		"u32,v3,v3,v3->i32",
		VOL_SPHERE_HASH,
		px,
		py,
		pz,
		0.0,
		0.0,
		0.0,
		MOTEL_DOOR_SCAN_RADIUS_M,
		MOTEL_DOOR_SCAN_RADIUS_M,
		MOTEL_DOOR_SCAN_RADIUS_M
	)
	if ok_v and is_finite_number(v_raw) and (v_raw :: number) ~= -1 and (v_raw :: number) ~= 0 then
		vol = math.floor(v_raw :: number)
	end
	local ok_s, s_raw = safe_call("ITEMSETS::CREATE_ITEMSET", "b->i32", true)
	if ok_s and is_finite_number(s_raw) and (s_raw :: number) ~= 0 and (s_raw :: number) ~= -1 then
		itemset = math.floor(s_raw :: number)
	end

	pcall(function()
		if vol == -1 or itemset == 0 then
			return
		end
		safe_call("ITEMSETS::_CLEAR_ITEMSET", "i32->", itemset)
		local ok_fill, found = safe_call("ENTITY::_GET_ENTITY_ALL_IN_VOLUME", "i32,i32,i32->i32", vol, itemset, ENTITY_TYPE_OBJECT)
		if not ok_fill or not is_finite_number(found) or (found :: number) <= 0 then
			return
		end
		local ok_sz, sz_raw = safe_call("ITEMSETS::GET_ITEMSET_SIZE", "i32->i32", itemset)
		local total = if ok_sz and is_finite_number(sz_raw) then math.floor(sz_raw :: number) else math.floor(found :: number)
		local limit = math.min(math.max(0, total), MAX_DOOR_SCAN_ITEMS)

		for i = 0, limit - 1 do
			local ok_it, it_raw = safe_call("ITEMSETS::GET_INDEXED_ITEM_IN_ITEMSET", "i32,i32->i32", i, itemset)
			if ok_it and is_finite_number(it_raw) and (it_raw :: number) ~= 0 then
				local ok_e, ent = safe_call("MISC::_GET_ENTITY_FROM_ITEM", "i32->h", math.floor(it_raw :: number))
				if ok_e and is_valid_handle(ent) then
					local ok_isd, is_door = safe_call("OBJECT::_IS_PROP_A_DOOR", "h->b", ent)
					if ok_isd and is_door == true and is_eligible_motel_door(ent :: string, zone) then
						local ok_dh, door_hash = safe_call("OBJECT::_GET_DOOR_FROM_ENTITY", "h->u64", ent)
						if ok_dh and is_valid_u64(door_hash) then
							local dh = door_hash :: string
							local ok_reg, registered = safe_call("OBJECT::_HAS_DOOR_BEEN_REGISTERED", "u64->b", dh)
							if ok_reg and registered == true then
								local ok_lk, locked = safe_call("OBJECT::_IS_LOCKED_DOOR", "u64->b", dh)
								local is_locked = ok_lk and locked == true
								safe_call("OBJECT::_SET_DOOR_ACCESS_TYPE", "u64,u32->", dh, 0)
								safe_call("OBJECT::_SET_DOOR_ACCESS_GROUP", "u64,u32,i32->", dh, 0, 0)
								if is_locked or unlocked_motel_doors[dh] ~= nil then
									safe_call("OBJECT::_REQUEST_SET_DOOR_FLAGS", "u64,b,u32,u32,u32->", dh, true, DOOR_REQ_UNLOCK_MASK, DOOR_REQ_UNLOCK_VAL, 0)
									safe_call("OBJECT::_SET_DOOR_LOCK_STATE", "u64,i32->", dh, 0)
								end
								if unlocked_motel_doors[dh] == nil then
									unlocked_motel_doors[dh] = { was_locked = is_locked, motel_id = zone.id }
									if is_locked then
										log_info(string.format("unlocked motel room door %s at %s", dh, zone.name))
									end
								end
							end
						end
					end
				end
			end
		end
		safe_call("ITEMSETS::_CLEAR_ITEMSET", "i32->", itemset)
	end)

	if itemset ~= 0 then
		safe_call("ITEMSETS::DESTROY_ITEMSET", "i32->", itemset)
	end
	if vol ~= -1 then
		safe_call("VOLUME::DELETE_VOLUME", "i32->", vol)
	end
end

-- ============================================================================
-- Cash, Screen Fade Watchdog & Wellness / Partner Tiredness Sync
-- ============================================================================
local function get_cash_balance(ped: string): (boolean, number)
	local ok_inv, inv_raw = safe_call("INVENTORY::_INVENTORY_GET_INVENTORY_ID_FROM_PED", "h->i32", ped)
	if not ok_inv or not is_finite_number(inv_raw) then
		return false, 0
	end
	local inv_id = math.floor(inv_raw :: number)
	local ok_qty, qty_raw = safe_call(
		"INVENTORY::_INVENTORY_GET_ITEM_QUANTITY_IN_PATHSET",
		"i32,u32,u32->i64",
		inv_id,
		CURRENCY_CASH,
		PATHSET_PLAYER_CURRENCY
	)
	if not ok_qty or not is_finite_number(qty_raw) then
		return false, 0
	end
	return true, math.max(0, math.floor(qty_raw :: number))
end

local function emit_bridge_rest(source: string, sync_partner: boolean, partner_only: boolean)
	if vise and vise.events and vise.events.emit then
		pcall(vise.events.emit, "sleep_rest_bridge:apply_rest", {
			source = source,
			sync_partner = sync_partner,
			partner_only = partner_only,
		})
	end
end

local function emit_bridge_buff(source: string)
	if vise and vise.events and vise.events.emit then
		pcall(vise.events.emit, "sleep_rest_bridge:apply_buff", {
			source = source,
		})
	end
end

local function sync_pause_menu_entry(opt: SleepOption?)
	local want_active = opt ~= nil and opt.in_vehicle == true and sleep_stage == "idle" and not fade_pending_revoke
	local want_label = ""
	local want_mode = ""
	if want_active and opt ~= nil then
		if opt.id == "camper_bed" then
			want_label = "Sleep in Camper"
			want_mode = "camper"
		else
			want_label = "Nap in Car"
			want_mode = "car"
		end
	end
	if want_active == pause_entry_active and want_label == pause_entry_label and want_mode == pause_entry_mode then
		return
	end
	pause_entry_active = want_active
	pause_entry_label = want_label
	pause_entry_mode = want_mode
	if vise and vise.events and vise.events.emit then
		pcall(vise.events.emit, "sleep_rest_bridge:pause_entry", {
			active = want_active,
			label = want_label,
			mode = want_mode,
		})
	end
end

local function format_clock_hm(h: number, m: number): string
	return string.format("%02d:%02d", math.floor(h) % 24, math.floor(m) % 60)
end

local function format_wake_time(cur_h: number, cur_m: number, add_h: number): string
	local total_h = (math.floor(cur_h) % 24) + math.floor(add_h)
	local wake_h = total_h % 24
	local m = math.floor(cur_m) % 60
	if total_h >= 24 then
		return string.format("%02d:%02d (Next Day)", wake_h, m)
	end
	return string.format("%02d:%02d", wake_h, m)
end

local function read_clock_hm(): (number, number)
	local ok_h, h_raw = safe_call("CLOCK::GET_CLOCK_HOURS", "->i32")
	local ok_m, m_raw = safe_call("CLOCK::GET_CLOCK_MINUTES", "->i32")
	local h = if ok_h and is_finite_number(h_raw) then math.floor(h_raw :: number) % 24 else 0
	local m = if ok_m and is_finite_number(m_raw) then math.floor(m_raw :: number) % 60 else 0
	return h, m
end

local function revoke_fade_safe(allow_natives: boolean)
	if fade_initiated then
		fade_initiated = false
		if allow_natives then
			safe_call("CAMERA::_REVOKE_SCREEN_FADE_OUT", "u32,i32,i32->", FADE_TOKEN, 0, FADE_LAYER)
		end
		-- Keep the revoke watchdog armed even if a transient native error skipped the immediate call
		-- (on_unload("shutdown") explicitly clears fade_pending_revoke afterward).
		fade_pending_revoke = true
		fade_revoke_deadline_sec = elapsed_sec + FADE_REVOKE_WATCHDOG_SEC
	end
end

local function is_screen_still_faded(): boolean
	local ok_fi, faded_in = safe_call("CAMERA::IS_SCREEN_FADED_IN", "->b")
	local ok_fo, faded_out = safe_call("CAMERA::IS_SCREEN_FADED_OUT", "->b")
	local ok_fgo, fading_out = safe_call("CAMERA::IS_SCREEN_FADING_OUT", "->b")
	local ok_fgi, fading_in = safe_call("CAMERA::IS_SCREEN_FADING_IN", "->b")
	if (ok_fgo and fading_out == true) or (ok_fgi and fading_in == true) then
		return true
	end
	if ok_fi and faded_in == false then
		return true
	end
	if ok_fo and faded_out == true and not (ok_fi and faded_in == true) then
		return true
	end
	return false
end

local function step_fade_revoke_watchdog()
	-- Never fight an active smooth fade_in; the watchdog only fires after an emergency abort
	-- or if fade_in timed out with the screen still stuck faded out.
	if not fade_pending_revoke or sleep_stage ~= "idle" then
		return
	end
	if is_screen_still_faded() then
		safe_call("CAMERA::_REVOKE_SCREEN_FADE_OUT", "u32,i32,i32->", FADE_TOKEN, 0, FADE_LAYER)
		if elapsed_sec >= fade_revoke_deadline_sec then
			log_warn("fade revoke watchdog expired after " .. tostring(FADE_REVOKE_WATCHDOG_SEC) .. "s")
			fade_pending_revoke = false
			fade_revoke_deadline_sec = 0.0
		end
	else
		fade_pending_revoke = false
		fade_revoke_deadline_sec = 0.0
	end
end

local function abort_sleep(reason: string?, allow_natives: boolean)
	local was_sleeping = sleep_stage ~= "idle"
	revoke_fade_safe(allow_natives)
	sleep_stage = "idle"
	pending_sleep = nil
	pending_wake_buff = false
	pending_wake_source = ""
	if was_sleeping and reason ~= nil then
		if allow_natives then
			log_info("sleep aborted (" .. reason .. "); screen fade revoked cleanly")
		else
			log_info("sleep aborted (" .. reason .. "); skipped native fade revoke")
		end
	end
end

local function clear_ped_tiredness(p: string)
	local ok_ex, exists = safe_call("ENTITY::DOES_ENTITY_EXIST", "h->b", p)
	if not ok_ex or exists ~= true then
		return
	end
	local ok_dead, is_dead = safe_call("ENTITY::IS_ENTITY_DEAD", "h->b", p)
	if ok_dead and is_dead == true then
		return
	end
	safe_call("PED::_SET_STAMINA_RECHARGE_MULTIPLIER", "h,f32->", p, 1.0)
	safe_call("PED::_RESET_PED_STAMINA", "h->", p)
	safe_call("PED::_RESTORE_PED_STAMINA", "h,f32->", p, 100.0)
end

local function sync_partner_tiredness(active_ped: string, active_char_hash: number, reason: string)
	local other_char = get_other_protagonist_hash(active_char_hash)
	local synced_spawned = false

	local ok_pt, partner_raw = safe_call("PLAYER::_GET_PARTNER_PED", "->h")
	if ok_pt and is_valid_handle(partner_raw) and partner_raw ~= active_ped then
		clear_ped_tiredness(partner_raw :: string)
		synced_spawned = true
	end

	-- Always arm pending switch sync for the other protagonist so even if they were despawned
	-- (or RAGE reloads their saved tiredness on switch), switching clears their tiredness at once.
	if other_char ~= nil then
		pending_partner_sync_for = other_char
		log_info(string.format("synced partner tiredness (%s; sleeper=%s, partner=%s, spawned=%s)",
			reason, protagonist_name(active_char_hash), protagonist_name(other_char :: number), tostring(synced_spawned)))
	end
end

local function apply_pending_partner_sync_if_due(ped: string, who: number)
	if who ~= PERSCHAR_JASON and who ~= PERSCHAR_LUCIA then
		return
	end
	if pending_partner_sync_for ~= nil and pending_partner_sync_for == who then
		pending_partner_sync_for = nil
		clear_ped_tiredness(ped)
		safe_call("PLAYER::_SET_PLAYER_SPECIAL_ABILITY_METER", "h,i32,f32->", ped, 0, 100.0)
		partner_sync_settle_char = who
		partner_sync_settle_until_sec = elapsed_sec + PARTNER_SYNC_SETTLE_SEC
		prev_stamina_recharge = 1.0
		log_info("applied pending partner tiredness sync on switch to " .. protagonist_name(who))
		return
	end

	-- Short post-switch settle re-check in case RAGE re-applies persisted tiredness a few ticks after switch.
	if partner_sync_settle_char == who and elapsed_sec <= partner_sync_settle_until_sec then
		local ok_r, r_raw = safe_call("PED::_GET_STAMINA_RECHARGE_MULTIPLIER", "h->f32", ped)
		if ok_r and is_finite_number(r_raw) and (r_raw :: number) < RESTED_RECHARGE_THRESHOLD then
			clear_ped_tiredness(ped)
			prev_stamina_recharge = 1.0
			log_info("reinforced partner tiredness clear post-switch for " .. protagonist_name(who))
		end
	elseif partner_sync_settle_char ~= 0 and elapsed_sec > partner_sync_settle_until_sec then
		partner_sync_settle_char = 0
	end
end

local function is_ped_near_verified_sleep_location(ped: string): boolean
	local ok_c, px_r, py_r, pz_r = safe_call("ENTITY::GET_ENTITY_COORDS", "h,b->v3", ped, true)
	if not ok_c or not is_finite_number(px_r) or not is_finite_number(py_r) or not is_finite_number(pz_r) then
		return false
	end
	local px, py, pz = px_r :: number, py_r :: number, pz_r :: number
	local r2 = VANILLA_SLEEP_LODGING_PROXIMITY_M * VANILLA_SLEEP_LODGING_PROXIMITY_M
	for _, spot in ipairs(LODGING_SPOTS) do
		local dx = px - spot.x
		local dy = py - spot.y
		if (dx * dx + dy * dy) <= r2 and math.abs(pz - spot.z) <= 8.0 then
			return true
		end
	end
	if find_motel_unlock_zone(px, py, pz) ~= nil then
		return true
	end
	return false
end

local function observe_vanilla_sleep(ped: string, who: number, in_veh: boolean)
	if who ~= PERSCHAR_JASON and who ~= PERSCHAR_LUCIA then
		return
	end

	local ok_h, h_raw = safe_call("CLOCK::GET_CLOCK_HOURS", "->i32")
	local ok_m, m_raw = safe_call("CLOCK::GET_CLOCK_MINUTES", "->i32")
	local cur_min: number? = nil
	if ok_h and ok_m and is_finite_number(h_raw) and is_finite_number(m_raw) then
		cur_min = (math.floor(h_raw :: number) % 24) * 60 + (math.floor(m_raw :: number) % 60)
	end

	local ok_r, r_raw = safe_call("PED::_GET_STAMINA_RECHARGE_MULTIPLIER", "h->f32", ped)
	local cur_rech: number? = if ok_r and is_finite_number(r_raw) then (r_raw :: number) else nil

	local ok_ms, ms_raw = safe_call("PED::_GET_PED_MAX_STAMINA", "h->f32", ped)
	local cur_max_stam: number? = if ok_ms and is_finite_number(ms_raw) then (ms_raw :: number) else nil

	-- Do not false-trigger on our own modded sleep clock advances, while in a vehicle, or on bare
	-- outdoor cutscene/mission time skips or indoor gym workouts without any real sleep signal.
	if sleep_stage == "idle" and elapsed_sec >= ignore_clock_jump_until_sec and not in_veh and not prev_clock_in_veh then
		local clock_jump_delta: number? = nil
		if cur_min ~= nil and prev_clock_min ~= nil and (elapsed_sec - prev_clock_sec) <= VANILLA_SLEEP_MAX_REAL_DT_SEC then
			local delta = ((cur_min :: number) - (prev_clock_min :: number) + 1440) % 1440
			if delta >= VANILLA_SLEEP_MIN_CLOCK_JUMP_MIN and delta <= VANILLA_SLEEP_MAX_CLOCK_JUMP_MIN then
				clock_jump_delta = delta
			end
		end

		local tired_cleared = cur_rech ~= nil and prev_stamina_recharge ~= nil
			and (prev_stamina_recharge :: number) < TIRED_RECHARGE_THRESHOLD
			and (cur_rech :: number) >= RESTED_RECHARGE_THRESHOLD

		local stamina_boosted = cur_max_stam ~= nil and prev_max_stamina ~= nil
			and (prev_max_stamina :: number) > 1.0
			and (cur_max_stam :: number) > (prev_max_stamina :: number) + 5.0

		local detected_reason: string? = nil
		if clock_jump_delta ~= nil or tired_cleared then
			local near_sleep_loc = is_ped_near_verified_sleep_location(ped)

			-- Signal A: >=3h clock jump near a verified sleep location, OR paired with tiredness/stamina recovery.
			if clock_jump_delta ~= nil and (near_sleep_loc or tired_cleared or stamina_boosted) then
				detected_reason = string.format("clock_jump=+%dmin", clock_jump_delta :: number)
			elseif tired_cleared then
				-- Signal B: vanilla sleep tiredness recovery edge (0.50 -> 1.00) on foot.
				detected_reason = string.format("tired_cleared=%.2f->%.2f", prev_stamina_recharge :: number, cur_rech :: number)
			end
		end
		-- Note: Signal C (standalone stamina_boosted in arbitrary interiors such as gym locker rooms)
		-- is intentionally rejected unless backed by a real clock jump or tiredness clear above.

		if detected_reason ~= nil then
			car_nap_streak = 0
			emit_bridge_rest("vanilla_sleep", true, true)
			sync_partner_tiredness(ped, who, "vanilla_sleep:" .. (detected_reason :: string))
		end
	end

	if cur_min ~= nil then
		prev_clock_min = cur_min
		prev_clock_sec = elapsed_sec
		prev_clock_in_veh = in_veh
	end
	if cur_rech ~= nil then
		prev_stamina_recharge = cur_rech
	end
	if cur_max_stam ~= nil then
		prev_max_stamina = cur_max_stam
	end
end

-- ============================================================================
-- Bed, Indoor Couch, Lodging POI & Vehicle Rest Scanning
-- ============================================================================
local function find_nearby_bed_or_couch(px: number, py: number, pz: number, ped_interior: number): (
	number?, number?, number?, string?, -- best bed
	number?, number?, number?, string?  -- best indoor couch
)
	if not ALLOW_INDOOR_BED_PROPS and not ALLOW_INDOOR_COUCH_REST then
		return nil, nil, nil, nil, nil, nil, nil, nil
	end
	local vol = -1
	local itemset = 0
	local bed_x: number?, bed_y: number?, bed_z: number?, bed_name: string? = nil, nil, nil, nil
	local best_bed_d2 = BED_SCAN_RADIUS_M
	local couch_x: number?, couch_y: number?, couch_z: number?, couch_name: string? = nil, nil, nil, nil
	local best_couch_d2 = COUCH_PROMPT_RANGE_M + 0.50

	local ok_v, v_raw = safe_call(
		"VOLUME::_CREATE_VOLUME_BY_HASH",
		"u32,v3,v3,v3->i32",
		VOL_SPHERE_HASH,
		px,
		py,
		pz,
		0.0,
		0.0,
		0.0,
		BED_SCAN_RADIUS_M,
		BED_SCAN_RADIUS_M,
		BED_SCAN_RADIUS_M
	)
	if ok_v and is_finite_number(v_raw) and (v_raw :: number) ~= -1 and (v_raw :: number) ~= 0 then
		vol = math.floor(v_raw :: number)
	end
	local ok_s, s_raw = safe_call("ITEMSETS::CREATE_ITEMSET", "b->i32", true)
	if ok_s and is_finite_number(s_raw) and (s_raw :: number) ~= 0 and (s_raw :: number) ~= -1 then
		itemset = math.floor(s_raw :: number)
	end

	pcall(function()
		if vol == -1 or itemset == 0 then
			return
		end
		safe_call("ENTITY::_GET_ENTITY_ALL_IN_VOLUME", "i32,i32,i32->i32", vol, itemset, ENTITY_TYPE_OBJECT)
		local ok_n, sz_raw = safe_call("ITEMSETS::GET_ITEMSET_SIZE", "i32->i32", itemset)
		if ok_n and is_finite_number(sz_raw) then
			local count = math.min(math.max(0, math.floor(sz_raw :: number)), MAX_SCAN_ITEMS)
			for i = 0, count - 1 do
				local ok_it, item_raw = safe_call("ITEMSETS::GET_INDEXED_ITEM_IN_ITEMSET", "i32,i32->i32", i, itemset)
				if ok_it and is_finite_number(item_raw) then
					local ok_e, ent = safe_call("MISC::_GET_ENTITY_FROM_ITEM", "i32->h", math.floor(item_raw :: number))
					if ok_e and is_valid_handle(ent) then
						local ok_m, m_raw = safe_call("ENTITY::GET_ENTITY_MODEL", "h->u64", ent)
						if ok_m and type(m_raw) == "string" then
							local mh = string.upper(m_raw :: string)
							local b_lbl = if ALLOW_INDOOR_BED_PROPS then lookup_bed_prop(mh) else nil
							local c_lbl = if ALLOW_INDOOR_COUCH_REST and ped_interior ~= 0 then lookup_couch_prop(mh) else nil
							if b_lbl ~= nil or c_lbl ~= nil then
								local ok_mis, is_mis = safe_call("ENTITY::IS_ENTITY_A_MISSION_ENTITY", "h->b", ent)
								local ok_c, ox, oy, oz = safe_call("ENTITY::GET_ENTITY_COORDS", "h,b->v3", ent, true)
								if (not ok_mis or is_mis ~= true) and ok_c and is_finite_number(ox) and is_finite_number(oy) and is_finite_number(oz) then
									local dx = (ox :: number) - px
									local dy = (oy :: number) - py
									local dz = math.abs((oz :: number) - pz)
									local d2 = math.sqrt(dx * dx + dy * dy)
									if b_lbl ~= nil and dz <= 2.2 and d2 < best_bed_d2 then
										local ok_up, up_raw = safe_call("ENTITY::GET_ENTITY_UPRIGHT_VALUE", "h->f32", ent)
										local upright_ok = (not ok_up) or (is_finite_number(up_raw) and (up_raw :: number) >= PROP_MIN_UPRIGHT_VALUE)
										if upright_ok then
											best_bed_d2 = d2
											bed_x, bed_y, bed_z, bed_name = ox :: number, oy :: number, oz :: number, b_lbl
										end
									elseif c_lbl ~= nil and dz <= 1.8 and d2 < best_couch_d2 then
										-- Strictly require the couch prop itself to belong to an interior & be upright
										local ok_ci, c_int_raw = safe_call("INTERIOR::GET_INTERIOR_FROM_ENTITY", "h->i32", ent)
										local c_int = if ok_ci and is_finite_number(c_int_raw) then math.floor(c_int_raw :: number) else 0
										local ok_up, up_raw = safe_call("ENTITY::GET_ENTITY_UPRIGHT_VALUE", "h->f32", ent)
										local upright_ok = (not ok_up) or (is_finite_number(up_raw) and (up_raw :: number) >= PROP_MIN_UPRIGHT_VALUE)
										if c_int ~= 0 and upright_ok then
											best_couch_d2 = d2
											couch_x, couch_y, couch_z, couch_name = ox :: number, oy :: number, oz :: number, c_lbl
										end
									end
								end
							end
						end
					end
				end
			end
		end
		safe_call("ITEMSETS::_CLEAR_ITEMSET", "i32->", itemset)
	end)

	if itemset ~= 0 then
		safe_call("ITEMSETS::DESTROY_ITEMSET", "i32->", itemset)
	end
	if vol ~= -1 then
		safe_call("VOLUME::DELETE_VOLUME", "i32->", vol)
	end

	return bed_x, bed_y, bed_z, bed_name, couch_x, couch_y, couch_z, couch_name
end

local function find_nearest_lodging_poi(px: number, py: number, pz: number): (LodgingSpot?, number)
	local best: LodgingSpot? = nil
	local best_dist = math.huge
	for _, spot in ipairs(LODGING_SPOTS) do
		if not (LEONIDA_MOTELS_HYBRID and LEONIDA_MOTELS_OWNED_IDS[spot.id]) then
			local dx = px - spot.x
			local dy = py - spot.y
			local dz = math.abs(pz - spot.z)
			local d2 = math.sqrt(dx * dx + dy * dy)
			if d2 <= spot.radius and dz <= 5.5 and d2 < best_dist then
				best = spot
				best_dist = d2
			end
		end
	end
	return best, best_dist
end

local function refresh_onfoot_sleep_option(ped: string)
	local ok_c, px_r, py_r, pz_r = safe_call("ENTITY::GET_ENTITY_COORDS", "h,b->v3", ped, true)
	if not ok_c or not is_finite_number(px_r) or not is_finite_number(py_r) or not is_finite_number(pz_r) then
		current_option = nil
		return
	end
	local px, py, pz = px_r :: number, py_r :: number, pz_r :: number

	local ok_int, int_raw = safe_call("INTERIOR::GET_INTERIOR_FROM_ENTITY", "h->i32", ped)
	local interior_id = if ok_int and is_finite_number(int_raw) then math.floor(int_raw :: number) else 0

	-- 1. Seated nap / indoor seated couch rest (cooperates seamlessly with world_seating.luau)
	if seated_peer.active and seated_peer.nap_eligible then
		if (elapsed_sec - seated_peer.since_sec) >= NAP_SETTLE_SEC then
			if ALLOW_INDOOR_COUCH_REST and interior_id ~= 0 and seated_peer.kind == "sofa" then
				current_option = {
					id = "seated_couch_rest",
					label = "Indoor Couch",
					prompt_text = string.format("Rest on Couch (%dh)", COUCH_REST_HOURS),
					priority = 130,
					fee = 0,
					hours = COUCH_REST_HOURS,
					grant_stamina_buff = false,
					resets_car_nap_streak = true,
					is_car_nap = false,
					x = px,
					y = py,
					z = pz + 0.40,
					source = "seated_couch",
				}
				return
			elseif ALLOW_SEATED_NAP then
				current_option = {
					id = "seated_nap",
					label = "Bench/Chair Nap",
					prompt_text = string.format("Nap %dh (Move to stand)", SEATED_NAP_HOURS),
					priority = 120,
					fee = 0,
					hours = SEATED_NAP_HOURS,
					grant_stamina_buff = false,
					resets_car_nap_streak = false,
					is_car_nap = false,
					x = px,
					y = py,
					z = pz + 0.40,
					source = "seated:" .. tostring(seated_peer.kind or "seat"),
				}
				return
			end
		end
		current_option = nil
		return
	end

	-- 2. Lodging POI, unlocked motel room, indoor bed & indoor/garage couch detection
	local poi, _ = find_nearest_lodging_poi(px, py, pz)
	local motel_zone = find_motel_unlock_zone(px, py, pz)
	-- In Leonida Motels hybrid mode, yield 100% of Starlet/Sweetbay/Big Day/Easy Inn room & bed
	-- prompts to Motels.asi so there are zero competing prompts (observe_vanilla_sleep still runs
	-- so sleeping in Leonida Motels beds syncs both protagonists' tiredness automatically!).
	if LEONIDA_MOTELS_HYBRID and motel_zone ~= nil then
		current_option = nil
		return
	end
	local bx: number?, by: number?, bz: number?, bed_name: string? = nil, nil, nil, nil
	local cx: number?, cy: number?, cz: number?, couch_name: string? = nil, nil, nil, nil
	if poi ~= nil or motel_zone ~= nil or interior_id ~= 0 then
		bx, by, bz, bed_name, cx, cy, cz, couch_name = find_nearby_bed_or_couch(px, py, pz, interior_id)
	end

	-- 2a. Front-desk clerk check-in inside any enterable hotel lobby (strictly interior_id ~= 0;
	--     only runs when no bed prop is right beside the player so beds retain priority 150 > 148).
	local has_nearby_bed = bx ~= nil and by ~= nil and bz ~= nil
		and math.sqrt((px - (bx :: number)) ^ 2 + (py - (by :: number)) ^ 2) <= LODGING_PROMPT_RANGE_M
	if interior_id ~= 0 and not has_nearby_bed then
		local clerk_ent, kx, ky, kz, clerk_model = find_nearby_front_desk_clerk(ped, px, py, pz, interior_id, poi)
		if clerk_ent ~= nil and kx ~= nil and ky ~= nil and kz ~= nil then
			local clerk_fee = if poi ~= nil then (poi :: LodgingSpot).fee else MOTEL_FEE_DOLLARS
			local clerk_label = if poi ~= nil then (poi :: LodgingSpot).name else "Hotel Front Desk"
			local clerk_id = if poi ~= nil then ((poi :: LodgingSpot).id .. "_clerk") else "hotel_front_desk"
			local txt = if clerk_fee > 0
				then string.format("Check In %dh ($%d)", SLEEP_HOURS, clerk_fee)
				else string.format("Check In %dh", SLEEP_HOURS)
			current_option = {
				id = clerk_id,
				label = clerk_label,
				prompt_text = txt,
				priority = 148,
				fee = clerk_fee,
				hours = SLEEP_HOURS,
				grant_stamina_buff = true,
				resets_car_nap_streak = true,
				is_car_nap = false,
				is_clerk = true,
				x = kx :: number,
				y = ky :: number,
				z = kz :: number,
				source = "clerk:" .. tostring(clerk_model or "front_desk"),
			}
			return
		end
	else
		tracked_clerk_handle = nil
	end

	-- 2b. Lodging POI (motel/hotel/inn/safehouse):
	--     - Enterable-lobby hotels (has_lobby == true) suppress exterior street/sidewalk prompts
	--       (player walks inside to check in with the clerk; empty-desk fallback works ONLY inside
	--       interior_id ~= 0).
	--     - Closed-exterior motels/hotels/inns & safehouses anchor at their off-road building door
	--       or nearby bed prop.
	if poi ~= nil then
		local spot = poi :: LodgingSpot
		if spot.has_lobby == true then
			if interior_id ~= 0 then
				if bx ~= nil and by ~= nil and bz ~= nil then
					local txt = if spot.fee > 0
						then string.format("Rest %dh ($%d)", SLEEP_HOURS, spot.fee)
						else string.format("Sleep %dh", SLEEP_HOURS)
					current_option = {
						id = spot.id,
						label = spot.name,
						prompt_text = txt,
						priority = 150,
						fee = spot.fee,
						hours = SLEEP_HOURS,
						grant_stamina_buff = true,
						resets_car_nap_streak = true,
						is_car_nap = false,
						x = bx :: number,
						y = by :: number,
						z = (bz :: number) + 0.45,
						source = "poi:" .. spot.id,
					}
					return
				end
				local dist_to_lobby_desk = math.sqrt((px - spot.x) ^ 2 + (py - spot.y) ^ 2)
				if dist_to_lobby_desk <= CLERK_PROMPT_RANGE_M then
					local txt = if spot.fee > 0
						then string.format("Check In %dh ($%d)", SLEEP_HOURS, spot.fee)
						else string.format("Check In %dh", SLEEP_HOURS)
					current_option = {
						id = spot.id .. "_lobby",
						label = spot.name,
						prompt_text = txt,
						priority = 148,
						fee = spot.fee,
						hours = SLEEP_HOURS,
						grant_stamina_buff = true,
						resets_car_nap_streak = true,
						is_car_nap = false,
						is_clerk = true,
						x = spot.x,
						y = spot.y,
						z = spot.z + 0.35,
						source = "lobby_desk:" .. spot.id,
					}
					return
				end
			end
		else
			local ax, ay, az = spot.x, spot.y, spot.z + 0.35
			local dist_to_anchor = math.sqrt((px - spot.x) ^ 2 + (py - spot.y) ^ 2)
			if bx ~= nil and by ~= nil and bz ~= nil then
				ax, ay, az = bx :: number, by :: number, (bz :: number) + 0.45
				dist_to_anchor = math.sqrt((px - (bx :: number)) ^ 2 + (py - (by :: number)) ^ 2)
			end
			if dist_to_anchor <= LODGING_PROMPT_RANGE_M or (interior_id ~= 0 and bx ~= nil) then
				local txt = if spot.fee > 0
					then string.format("Rest %dh ($%d)", SLEEP_HOURS, spot.fee)
					else string.format("Sleep %dh", SLEEP_HOURS)
				current_option = {
					id = spot.id,
					label = spot.name,
					prompt_text = txt,
					priority = 150,
					fee = spot.fee,
					hours = SLEEP_HOURS,
					grant_stamina_buff = true,
					resets_car_nap_streak = true,
					is_car_nap = false,
					x = ax,
					y = ay,
					z = az,
					source = "poi:" .. spot.id,
				}
				return
			end
		end
	end

	-- 2b. Inside an unlocked motel room at Starlet Motel / Sweetbay Inn / Big Day Motel / Easy Inn
	--     (works on both streamed bed props AND rooms with static MLO beds).
	if motel_zone ~= nil and interior_id ~= 0 then
		local mz = motel_zone :: MotelUnlockZone
		local ax = if bx ~= nil then (bx :: number) else px
		local ay = if by ~= nil then (by :: number) else py
		local az = if bz ~= nil then ((bz :: number) + 0.45) else (pz + 0.45)
		local txt = if mz.fee > 0
			then string.format("Rest %dh ($%d)", SLEEP_HOURS, mz.fee)
			else string.format("Sleep %dh", SLEEP_HOURS)
		current_option = {
			id = mz.id .. "_room",
			label = mz.name .. " Room",
			prompt_text = txt,
			priority = 150,
			fee = mz.fee,
			hours = SLEEP_HOURS,
			grant_stamina_buff = true,
			resets_car_nap_streak = true,
			is_car_nap = false,
			x = ax,
			y = ay,
			z = az,
			source = "motel_room:" .. mz.id,
		}
		return
	end

	-- 2c. Indoor bed/mattress prop outside paid motels (safehouses, apartments, stashes): free full bed sleep.
	if bx ~= nil and by ~= nil and bz ~= nil and interior_id ~= 0 then
		local d_bed = math.sqrt((px - (bx :: number)) ^ 2 + (py - (by :: number)) ^ 2)
		if d_bed <= LODGING_PROMPT_RANGE_M then
			current_option = {
				id = "indoor_bed",
				label = tostring(bed_name or "Bed"),
				prompt_text = string.format("Sleep %dh", SLEEP_HOURS),
				priority = 150,
				fee = 0,
				hours = SLEEP_HOURS,
				grant_stamina_buff = true,
				resets_car_nap_streak = true,
				is_car_nap = false,
				x = bx :: number,
				y = by :: number,
				z = (bz :: number) + 0.45,
				source = "bed:" .. tostring(bed_name),
			}
			return
		end
	end

	-- 2d. Indoor / garage couch or sofa prop (strictly interior_id ~= 0 on both player & couch): free 6h rest.
	--     Priority 85 yields cleanly to world_seating.luau's standing "Sit" (priority 100); once seated on
	--     the indoor sofa, seated_couch_rest (priority 130) takes over above "Stand up" (priority 90).
	if ALLOW_INDOOR_COUCH_REST and cx ~= nil and cy ~= nil and cz ~= nil and interior_id ~= 0 then
		local d_couch = math.sqrt((px - (cx :: number)) ^ 2 + (py - (cy :: number)) ^ 2)
		if d_couch <= COUCH_PROMPT_RANGE_M then
			current_option = {
				id = "indoor_couch",
				label = "Indoor Couch",
				prompt_text = string.format("Rest on Couch (%dh)", COUCH_REST_HOURS),
				priority = 85,
				fee = 0,
				hours = COUCH_REST_HOURS,
				grant_stamina_buff = false,
				resets_car_nap_streak = true,
				is_car_nap = false,
				x = cx :: number,
				y = cy :: number,
				z = (cz :: number) + 0.45,
				source = "couch:" .. tostring(couch_name),
			}
			return
		end
	end

	current_option = nil
end

local function is_eligible_land_car(ped: string, veh: string, model_hash: string): boolean
	local ok_boat_p, in_boat = safe_call("PED::IS_PED_IN_ANY_BOAT", "h->b", ped)
	if ok_boat_p and in_boat == true then
		return false
	end
	local ok_bike_p, on_bike = safe_call("PED::IS_PED_ON_ANY_BIKE", "h->b", ped)
	if ok_bike_p and on_bike == true then
		return false
	end
	local ok_cls, cls_raw = safe_call("VEHICLE::GET_VEHICLE_CLASS", "h->i32", veh)
	if ok_cls and is_finite_number(cls_raw) and EXCLUDED_VEH_CLASSES[math.floor(cls_raw :: number)] then
		return false
	end
	local ok_mb, is_boat = safe_call("VEHICLE::IS_THIS_MODEL_A_BOAT", "u64->b", model_hash)
	if ok_mb and is_boat == true then
		return false
	end
	local ok_mh, is_heli = safe_call("VEHICLE::IS_THIS_MODEL_A_HELI", "u64->b", model_hash)
	if ok_mh and is_heli == true then
		return false
	end
	local ok_mp, is_plane = safe_call("VEHICLE::IS_THIS_MODEL_A_PLANE", "u64->b", model_hash)
	if ok_mp and is_plane == true then
		return false
	end
	local ok_mt, is_train = safe_call("VEHICLE::IS_THIS_MODEL_A_TRAIN", "u64->b", model_hash)
	if ok_mt and is_train == true then
		return false
	end
	local ok_mk, is_bike = safe_call("VEHICLE::IS_THIS_MODEL_A_BIKE", "u64->b", model_hash)
	if ok_mk and is_bike == true then
		return false
	end
	local ok_mc, is_cycle = safe_call("VEHICLE::IS_THIS_MODEL_A_BICYCLE", "u64->b", model_hash)
	if ok_mc and is_cycle == true then
		return false
	end
	local ok_car, is_car = safe_call("VEHICLE::IS_THIS_MODEL_A_CAR", "u64->b", model_hash)
	if ok_car and is_car ~= true then
		return false
	end
	return true
end

local function is_vehicle_ui_or_cam_blocked(ped: string, player_idx: number): boolean
	-- NOTE: Pause Menu is intentionally NOT treated as a blocker here — update_vehicle_rest_option
	-- preserves an already-eligible parked vehicle while paused so the Pause Menu row stays active.
	-- NOTE: Do NOT call PLAYER::IS_PLAYER_CONTROL_ON(player_idx) — in 1.0.2.1 it is misnamed and
	-- checks whether a standalone interaction ID is valid (passing player_idx=0 always returns false!).
	local ok_ph1, ph_act = safe_call("MOBILE::_IS_PED_MOBILE_PHONE_ACTIVE", "h->b", ped)
	if ok_ph1 and ph_act == true then
		return true
	end
	local ok_ph2, ph_tsk = safe_call("PED::IS_PED_RUNNING_MOBILE_PHONE_TASK", "h,b->b", ped, false)
	if ok_ph2 and ph_tsk == true then
		return true
	end
	local ok_rad, rad_retune = safe_call("AUDIO::IS_RADIO_RETUNING", "->b")
	if ok_rad and rad_retune == true then
		return true
	end
	local ok_ad, auto_drive = safe_call("PLAYER::_IS_PLAYER_IN_VEHICLE_USING_AUTO_DRIVE", "->b")
	if ok_ad and auto_drive == true then
		return true
	end
	local ok_cin, cine_cam = safe_call("CAMERA::IS_CINEMATIC_CAM_RENDERING", "->b")
	if ok_cin and cine_cam == true then
		return true
	end
	local ok_dby, doing_dby = safe_call("PED::IS_PED_DOING_DRIVEBY", "h->b", ped)
	if ok_dby and doing_dby == true then
		return true
	end
	local ok_fa, free_aim = safe_call("PLAYER::IS_PLAYER_FREE_AIMING", "i32->b", player_idx)
	if ok_fa and free_aim == true then
		return true
	end
	local ok_ac, aim_cam = safe_call("CAMERA::IS_AIM_CAM_ACTIVE", "->b")
	if ok_ac and aim_cam == true then
		return true
	end
	return false
end

local function update_vehicle_rest_option(ped: string, player_idx: number, step_dt: number)
	if not ALLOW_CAR_NAP and not ALLOW_CAMPER_BED then
		tracked_veh = nil
		veh_stationary_sec = 0.0
		current_option = nil
		return
	end

	-- While the native Pause Menu is open, preserve an already-valid parked option so the
	-- Pause Menu entry remains active and selectable (never newly qualify while paused).
	local ok_p, pflags = safe_call("MISC::_GET_PAUSE_STATE_FLAGS", "->u32")
	if ok_p and is_finite_number(pflags) and math.floor(pflags :: number) ~= 0 then
		was_game_paused = true
		return
	elseif was_game_paused then
		was_game_paused = false
		if current_option ~= nil and (current_option :: SleepOption).in_vehicle == true then
			pause_release_grace_until_sec = elapsed_sec + PAUSE_RELEASE_GRACE_SEC
		end
	end

	if is_vehicle_ui_or_cam_blocked(ped, player_idx) then
		veh_stationary_sec = 0.0
		current_option = nil
		return
	end

	local ok_v, veh_raw = safe_call("PED::GET_VEHICLE_PED_IS_USING", "h,b->h", ped, false)
	if not ok_v or not is_valid_handle(veh_raw) then
		tracked_veh = nil
		veh_stationary_sec = 0.0
		current_option = nil
		return
	end
	local veh = veh_raw :: string

	if tracked_veh ~= veh then
		tracked_veh = veh
		veh_stationary_sec = 0.0
		current_option = nil
	end

	local ok_ex, v_ex = safe_call("ENTITY::DOES_ENTITY_EXIST", "h->b", veh)
	local ok_dead, v_dead = safe_call("ENTITY::IS_ENTITY_DEAD", "h->b", veh)
	local ok_drv, v_drv = safe_call("VEHICLE::GET_DRIVER_OF_VEHICLE", "h->h", veh)
	local driver_ok = (not ok_drv) or (not is_valid_handle(v_drv)) or (v_drv == ped)
	local ok_wtr, v_wtr = safe_call("ENTITY::IS_ENTITY_IN_WATER", "h->b", veh)
	local ok_air, v_air = safe_call("ENTITY::IS_ENTITY_IN_AIR", "h->b", veh)
	local ok_up, v_up = safe_call("ENTITY::GET_ENTITY_UPRIGHT_VALUE", "h->f32", veh)
	local ok_whl, on_wheels = safe_call("VEHICLE::IS_VEHICLE_ON_ALL_WHEELS", "h->b", veh)
	local ok_spd, v_spd = safe_call("ENTITY::GET_ENTITY_SPEED", "h->f32", veh)
	local ok_tl, at_light = safe_call("VEHICLE::IS_VEHICLE_STOPPED_AT_TRAFFIC_LIGHTS", "h->b", veh)

	local upright_ok = (not ok_up) or (is_finite_number(v_up) and (v_up :: number) >= VEH_MIN_UPRIGHT_VALUE)
	local wheels_ok = (not ok_whl) or (on_wheels == true)
	local speed_ok = ok_spd and is_finite_number(v_spd) and (v_spd :: number) < VEH_MAX_PARKED_SPEED_MPS
	local light_ok = (not ok_tl) or (at_light ~= true)
	-- While our duration picker is open, pending open from Pause Menu, draining button release,
	-- or within the post-Pause key-release grace window, Pause Menu navigation keys must NEVER
	-- wipe current_option before the picker opens!
	local no_input = picker_open
		or pending_picker_open_mode ~= nil
		or ui_needs_drain
		or (elapsed_sec < pause_release_grace_until_sec)
		or (not has_vehicle_drive_input())

	if not ok_ex or v_ex ~= true or (ok_dead and v_dead == true) or not driver_ok
		or (ok_wtr and v_wtr == true) or (ok_air and v_air == true)
		or not upright_ok or not wheels_ok or not speed_ok or not light_ok or not no_input then
		veh_stationary_sec = 0.0
		current_option = nil
		return
	end

	local ok_mdl, mdl_raw = safe_call("ENTITY::GET_ENTITY_MODEL", "h->u64", veh)
	local model_hash = if ok_mdl and type(mdl_raw) == "string" then string.upper(mdl_raw :: string) else ""
	if model_hash == "" or model_hash == NULL_U64 then
		veh_stationary_sec = 0.0
		current_option = nil
		return
	end

	local camper_name = if ALLOW_CAMPER_BED then lookup_camper_vehicle(model_hash) else nil
	local is_camper = camper_name ~= nil
	if not is_camper then
		if not ALLOW_CAR_NAP or not is_eligible_land_car(ped, veh, model_hash) then
			veh_stationary_sec = 0.0
			current_option = nil
			return
		end
	end

	veh_stationary_sec += step_dt
	local required_sec = if is_camper then CAMPER_STATIONARY_SEC else CAR_NAP_STATIONARY_SEC
	if veh_stationary_sec < required_sec then
		current_option = nil
		return
	end

	local ok_c, px_r, py_r, pz_r = safe_call("ENTITY::GET_ENTITY_COORDS", "h,b->v3", ped, true)
	if not ok_c or not is_finite_number(px_r) or not is_finite_number(py_r) or not is_finite_number(pz_r) then
		current_option = nil
		return
	end

	if is_camper then
		current_option = {
			id = "camper_bed",
			label = tostring(camper_name) .. " Camper",
			prompt_text = "Sleep in Camper",
			priority = 155,
			fee = 0,
			hours = CAMPER_DEFAULT_HOURS,
			grant_stamina_buff = true,
			resets_car_nap_streak = true,
			is_car_nap = false,
			in_vehicle = true,
			x = px_r :: number,
			y = py_r :: number,
			z = (pz_r :: number) + 0.45,
			source = "camper:" .. tostring(camper_name),
		}
	else
		current_option = {
			id = "car_nap",
			label = "Parked Car Nap",
			prompt_text = "Nap in Car",
			priority = 140,
			fee = 0,
			hours = CAR_NAP_DEFAULT_HOURS,
			grant_stamina_buff = false,
			resets_car_nap_streak = false,
			is_car_nap = true,
			in_vehicle = true,
			x = px_r :: number,
			y = py_r :: number,
			z = (pz_r :: number) + 0.45,
			source = "car:" .. model_hash,
		}
	end
end

-- ============================================================================
-- Sleep Execution & State Machine
-- ============================================================================
local function restore_ped_wellness(p: string, perschar_hash: number?, grant_stamina_buff: boolean)
	local ok_ex, exists = safe_call("ENTITY::DOES_ENTITY_EXIST", "h->b", p)
	if not ok_ex or exists ~= true then
		return
	end
	local ok_dead, is_dead = safe_call("ENTITY::IS_ENTITY_DEAD", "h->b", p)
	if ok_dead and is_dead == true then
		return
	end

	local ok_hp, cur_hp = safe_call("ENTITY::GET_ENTITY_HEALTH", "h->i32", p)
	local ok_max, max_hp = safe_call("PED::GET_PED_MAX_HEALTH", "h->i32", p)
	if ok_max and is_finite_number(max_hp) and (max_hp :: number) > 0 then
		local target_hp = math.floor(max_hp :: number)
		if not ok_hp or not is_finite_number(cur_hp) or math.floor(cur_hp :: number) < target_hp then
			safe_call("ENTITY::SET_ENTITY_HEALTH", "h,i32,u64,u64,b,b->", p, target_hp, NULL_U64, NULL_U64, true, true)
		end
	end

	safe_call("PLAYER::_SET_PLAYER_SPECIAL_ABILITY_METER", "h,i32,f32->", p, 0, 100.0)
	safe_call("PED::_SET_STAMINA_RECHARGE_MULTIPLIER", "h,f32->", p, 1.0)
	if grant_stamina_buff then
		safe_call("PLAYER::_SET_PLAYER_STAMINA_BOOST_ACTIVE", "h,b,b->", p, true, true)
	end
	safe_call("PED::_RESET_PED_STAMINA", "h->", p)
	safe_call("PED::_RESTORE_PED_STAMINA", "h,f32->", p, 100.0)
	safe_call("PED::CLEAR_PED_BLOOD_DAMAGE", "h->", p)
	safe_call("PED::CLEAR_PED_ENV_DIRT", "h->", p)
	safe_call("PED::_CLEAR_PED_SWEAT", "h->", p)
	safe_call("PED::CLEAR_PED_WETNESS", "h->", p)
	safe_call("PED::_SET_PED_WETNESS_AMOUNT", "h,f32->", p, 0.0)
	safe_call("PED::_SET_PED_HAIR_WETNESS", "h,f32->", p, 0.0)
	for zone = 0, 5 do
		safe_call("PED::CLEAR_PED_DAMAGE_DECAL_BY_ZONE", "h,i32,i32->", p, zone, 0)
	end

	if perschar_hash ~= nil and (perschar_hash == PERSCHAR_JASON or perschar_hash == PERSCHAR_LUCIA) then
		safe_call("PERSCHAR::_RESET_PERSCHAR_DIRT", "u32->", perschar_hash)
	end
end

local function apply_sleep_effects(ped: string, player_idx: number, opt: SleepOption): boolean
	-- Deduct motel/hotel fee strictly on completion (fail-closed cash check & return-value verification).
	if opt.fee > 0 then
		local ok_bal, balance = get_cash_balance(ped)
		if not ok_bal or balance < opt.fee then
			log_warn(string.format("skipped %s fee deduction ($%d available < $%d)", opt.label, balance, opt.fee))
			return false
		end
		local ok_add, after_raw = safe_call("VISE::_ADD_CASH", "u32,i64->i64", PATHSET_PLAYER_CURRENCY, -opt.fee)
		if not ok_add or not is_finite_number(after_raw) then
			log_warn(string.format("cash deduction failed at %s; skipping sleep", opt.label))
			return false
		end
		local after = math.floor(after_raw :: number)
		if (balance - after) < opt.fee then
			log_warn(string.format("cash balance did not decrease by $%d at %s (before=$%d after=$%d); skipping sleep", opt.fee, opt.label, balance, after))
			return false
		end
	end

	-- Advance in-game clock by opt.hours while suppressing vanilla-sleep self-detection across
	-- rest_hold + fade_in + Well-Rested wake-up buff settle window (kBuffMaxAgeMs = 4.0s).
	ignore_clock_jump_until_sec = elapsed_sec + REST_HOLD_SEC + FADE_IN_TIMEOUT_SEC + 6.5
	local ok_h0, h0_raw = safe_call("CLOCK::GET_CLOCK_HOURS", "->i32")
	local ok_m0, m0_raw = safe_call("CLOCK::GET_CLOCK_MINUTES", "->i32")
	local ok_s0, s0_raw = safe_call("CLOCK::GET_CLOCK_SECONDS", "->i32")
	safe_call("CLOCK::ADD_TO_CLOCK_TIME", "i32,i32,i32->", opt.hours, 0, 0)

	if ok_h0 and is_finite_number(h0_raw) then
		local h0 = math.floor(h0_raw :: number)
		local m0 = if ok_m0 and is_finite_number(m0_raw) then math.floor(m0_raw :: number) else 0
		local s0 = if ok_s0 and is_finite_number(s0_raw) then math.floor(s0_raw :: number) else 0
		local ok_h1, h1_raw = safe_call("CLOCK::GET_CLOCK_HOURS", "->i32")
		if ok_h1 and is_finite_number(h1_raw) and math.floor(h1_raw :: number) == h0 then
			local next_h = (h0 + opt.hours) % 24
			safe_call("CLOCK::SET_CLOCK_TIME", "i32,i32,i32,b->", next_h, m0, s0, true)
		end
	end

	-- Reset GTA VI's true upstream Story Vitals sleep state for BOTH Jason and Lucia
	-- AFTER the clock has advanced to wake-up time so last_slept matches the new game time.
	emit_bridge_rest(opt.id, true, false)

	-- Notify DynamicWeather.asi (or any weather listener) so weather progresses naturally on sleep.
	if vise and vise.events and vise.events.emit then
		pcall(vise.events.emit, "motel_sleep:slept", {
			hours = opt.hours,
			source = opt.id,
			label = opt.label,
			fee = opt.fee,
		})
	end

	-- Standalone fallback when DynamicWeather.asi is not installed: roll realistic Vice City weather
	-- during the pitch-black hold (persist=false so the game's natural cycle resumes cleanly afterward).
	if not dynamic_weather_ready and not is_mission_active() and opt.hours >= 2 then
		local total_w = 0
		for _, entry in ipairs(STANDALONE_SLEEP_WEATHERS) do
			if entry.hash ~= last_standalone_weather_hash then
				total_w += entry.weight
			end
		end
		if total_w > 0 then
			local seed_h = if ok_h0 and is_finite_number(h0_raw) then math.floor(h0_raw :: number) else 0
			local seed_m = if ok_m0 and is_finite_number(m0_raw) then math.floor(m0_raw :: number) else 0
			-- 31-bit Park-Miller LCG keeps intermediate product <= 1.036e14 < 2^53 (exact IEEE 754 float64).
			local seed31 = (math.floor(elapsed_sec * 1000.0) % 2147483647 + seed_h * 131 + seed_m * 17 + opt.hours * 37) % 2147483647
			if seed31 <= 0 then
				seed31 = 1
			end
			local pick_roll = ((seed31 * 48271) % 2147483647) % total_w
			local acc = 0
			local chosen = STANDALONE_SLEEP_WEATHERS[1]
			for _, entry in ipairs(STANDALONE_SLEEP_WEATHERS) do
				if entry.hash ~= last_standalone_weather_hash then
					acc += entry.weight
					if pick_roll < acc then
						chosen = entry
						break
					end
				end
			end
			last_standalone_weather_hash = chosen.hash
			safe_call("MISC::SET_WEATHER_TYPE", "u32,b,b,b,f32,b,b->", chosen.hash, true, false, false, 0.0, false, false)
			log_info(string.format("standalone sleep weather -> %s (0x%08X)", chosen.name, chosen.hash))
		end
	end

	-- Update car-nap streak cleanly.
	if opt.is_car_nap then
		car_nap_streak += 1
	elseif opt.resets_car_nap_streak then
		car_nap_streak = 0
	end

	local ok_who, who_raw = safe_call("PLAYER::_GET_PLAYER_CHARACTER_HASH", "i32->u32", player_idx)
	local who = if ok_who and is_finite_number(who_raw) then math.floor(who_raw :: number) else tracked_char_hash
	restore_ped_wellness(ped, if who == PERSCHAR_JASON or who == PERSCHAR_LUCIA then who else nil, opt.grant_stamina_buff)

	-- Full wellness for nearby partner + guaranteed tiredness sync for both protagonists (even if partner despawned).
	local ok_pt, partner_raw = safe_call("PLAYER::_GET_PARTNER_PED", "->h")
	if ok_pt and is_valid_handle(partner_raw) and partner_raw ~= ped then
		local p_ped = partner_raw :: string
		local ok_pc, px, py, pz = safe_call("ENTITY::GET_ENTITY_COORDS", "h,b->v3", ped, true)
		local ok_rc, rx, ry, rz = safe_call("ENTITY::GET_ENTITY_COORDS", "h,b->v3", p_ped, true)
		local nearby = false
		if ok_pc and ok_rc and is_finite_number(px) and is_finite_number(py) and is_finite_number(rx) and is_finite_number(ry) then
			local d2 = math.sqrt(((rx :: number) - (px :: number)) ^ 2 + ((ry :: number) - (py :: number)) ^ 2)
			local dz = if is_finite_number(pz) and is_finite_number(rz) then math.abs((rz :: number) - (pz :: number)) else 0.0
			nearby = d2 <= PARTNER_HEAL_RADIUS_M and dz <= 5.0
		end
		if nearby then
			local partner_char = get_other_protagonist_hash(who)
			restore_ped_wellness(p_ped, partner_char, opt.grant_stamina_buff)
		else
			clear_ped_tiredness(p_ped)
		end
	end

	sync_partner_tiredness(ped, who, opt.id)

	-- Refresh observer baseline so our own sleep never double-triggers vanilla detection.
	prev_stamina_recharge = 1.0
	local ok_ms_a, ms_a = safe_call("PED::_GET_PED_MAX_STAMINA", "h->f32", ped)
	if ok_ms_a and is_finite_number(ms_a) then
		prev_max_stamina = ms_a :: number
	end
	local ok_ha, ha = safe_call("CLOCK::GET_CLOCK_HOURS", "->i32")
	local ok_ma, ma = safe_call("CLOCK::GET_CLOCK_MINUTES", "->i32")
	if ok_ha and ok_ma and is_finite_number(ha) and is_finite_number(ma) then
		prev_clock_min = (math.floor(ha :: number) % 24) * 60 + (math.floor(ma :: number) % 60)
		prev_clock_sec = elapsed_sec
	end

	log_info(string.format("slept +%dh at %s (fee=$%d, stamina_buff=%s, car_nap_streak=%d)",
		opt.hours, opt.label, opt.fee, tostring(opt.grant_stamina_buff), car_nap_streak))
	return true
end

local function begin_sleep(opt: SleepOption, ped: string)
	if sleep_stage ~= "idle" or fade_pending_revoke then
		return
	end
	if opt.is_car_nap and car_nap_streak >= CAR_NAP_MAX_STREAK then
		log_info(string.format("car nap blocked (streak=%d/%d; need real bed, couch, camper, or motel)", car_nap_streak, CAR_NAP_MAX_STREAK))
		show_hint("Too Cramped to Rest", "You've napped in a car twice in a row. Find a real bed, couch, camper, or motel.")
		return
	end
	if opt.fee > 0 then
		local ok_bal, balance = get_cash_balance(ped)
		if not ok_bal or balance < opt.fee then
			log_info(string.format("cannot sleep at %s (need $%d, have $%d)", opt.label, opt.fee, balance))
			show_hint(opt.label, string.format("Need $%d to rent a room.", opt.fee))
			return
		end
	end

	pending_sleep = opt
	pending_wake_buff = false
	pending_wake_source = ""
	sleep_stage = "fade_out"
	stage_started_sec = elapsed_sec
	fade_initiated = true
	fade_pending_revoke = false
	fade_revoke_deadline_sec = 0.0
	own_fade_grace_until_sec = elapsed_sec + FADE_OUT_TIMEOUT_SEC + REST_HOLD_SEC + FADE_IN_TIMEOUT_SEC + OWN_FADE_GRACE_SEC
	-- Binary-verified 1.0.2.1 full-screen fade-to-black (arg5=false, arg7=FADE_LAYER=21, matching Motels.asi & rvcamp.asi).
	safe_call("CAMERA::_INITIATE_SCREEN_FADE_OUT", "u32,i32,i32,i32,i32,b,i32,i32->", FADE_TOKEN, FADE_OUT_MS, 0, 0, 0, false, 0, FADE_LAYER)
end

local function step_sleep_machine(ped: string, player_idx: number)
	local stage_elapsed = elapsed_sec - stage_started_sec

	if sleep_stage == "fade_out" then
		local ok_fo, faded_out = safe_call("CAMERA::IS_SCREEN_FADED_OUT", "->b")
		local ok_fgo, fading_out = safe_call("CAMERA::IS_SCREEN_FADING_OUT", "->b")
		local min_done = stage_elapsed >= FADE_OUT_MIN_SEC
		local fully_black = ok_fo and faded_out == true and not (ok_fgo and fading_out == true)
		if min_done and fully_black then
			local opt = pending_sleep
			local applied = false
			if opt ~= nil then
				log_info(string.format("fade_out reached full black (elapsed=%.2fs, faded_out=true) before clock advance", stage_elapsed))
				local ok_apply, res_or_err = pcall(apply_sleep_effects, ped, player_idx, opt :: SleepOption)
				if ok_apply and res_or_err == true then
					applied = true
					pending_wake_buff = (opt :: SleepOption).grant_stamina_buff
					pending_wake_source = (opt :: SleepOption).id
				elseif not ok_apply then
					log_warn("sleep apply failed: " .. tostring(res_or_err))
				end
			end
			pending_sleep = nil
			if applied then
				sleep_stage = "rest_hold"
				stage_started_sec = elapsed_sec
				own_fade_grace_until_sec = elapsed_sec + REST_HOLD_SEC + FADE_IN_TIMEOUT_SEC + OWN_FADE_GRACE_SEC
			else
				sleep_stage = "fade_in"
				stage_started_sec = elapsed_sec
				own_fade_grace_until_sec = elapsed_sec + FADE_IN_TIMEOUT_SEC + OWN_FADE_GRACE_SEC
				if fade_initiated then
					fade_initiated = false
					safe_call("CAMERA::_REVOKE_SCREEN_FADE_OUT", "u32,i32,i32->", FADE_TOKEN, FADE_IN_MS, FADE_LAYER)
				end
			end
		elseif stage_elapsed >= FADE_OUT_TIMEOUT_SEC then
			-- Fail-closed: NEVER advance the clock if native fade-out did not reach full black!
			log_warn(string.format("fade_out timed out after %.2fs without full black (faded_out=%s); aborting sleep to prevent instant daylight pop", stage_elapsed, tostring(faded_out)))
			abort_sleep("fade_out_timeout", true)
		end
		return
	end

	if sleep_stage == "rest_hold" then
		if stage_elapsed >= REST_HOLD_SEC then
			sleep_stage = "fade_in"
			stage_started_sec = elapsed_sec
			own_fade_grace_until_sec = elapsed_sec + FADE_IN_TIMEOUT_SEC + OWN_FADE_GRACE_SEC
			if fade_initiated then
				fade_initiated = false
				safe_call("CAMERA::_REVOKE_SCREEN_FADE_OUT", "u32,i32,i32->", FADE_TOKEN, FADE_IN_MS, FADE_LAYER)
			end
		end
		return
	end

	if sleep_stage == "fade_in" then
		if not is_screen_still_faded() then
			fade_pending_revoke = false
			fade_revoke_deadline_sec = 0.0
			own_fade_grace_until_sec = elapsed_sec + OWN_FADE_GRACE_SEC
			ignore_clock_jump_until_sec = elapsed_sec + 6.5
			sleep_stage = "idle"
			if pending_wake_buff then
				emit_bridge_buff(pending_wake_source)
			end
			pending_wake_buff = false
			pending_wake_source = ""
		elseif stage_elapsed >= FADE_IN_TIMEOUT_SEC then
			-- Screen failed to finish fading in on schedule: hand off to the anti-deadlock watchdog!
			fade_pending_revoke = true
			fade_revoke_deadline_sec = elapsed_sec + FADE_REVOKE_WATCHDOG_SEC
			own_fade_grace_until_sec = elapsed_sec + OWN_FADE_GRACE_SEC
			ignore_clock_jump_until_sec = elapsed_sec + 6.5
			sleep_stage = "idle"
			if pending_wake_buff then
				emit_bridge_buff(pending_wake_source)
			end
			pending_wake_buff = false
			pending_wake_source = ""
			safe_call("CAMERA::_REVOKE_SCREEN_FADE_OUT", "u32,i32,i32->", FADE_TOKEN, 0, FADE_LAYER)
		end
	end
end

-- ============================================================================
-- Native Pause-Styled Duration & Wake-Up Time Picker (Car Nap / Camper Bed)
-- ============================================================================
local function is_game_paused_now(): boolean
	local ok_p, pflags = safe_call("MISC::_GET_PAUSE_STATE_FLAGS", "->u32")
	return ok_p and is_finite_number(pflags) and math.floor(pflags :: number) ~= 0
end

local function stop_pause_blur_direct()
	-- Never strip blur if the game's own Pause Menu / Photo Mode is currently active.
	if is_game_paused_now() then
		return
	end
	local ok_pl, playing = safe_call("GRAPHICS::_IS_ANIMPOSTFX_STACKHASH_PLAYING", "u32->b", PAUSE_MENU_BLUR_HASH)
	if ok_pl and playing == true then
		safe_call("GRAPHICS::_STOP_ANIMPOSTFX_STACKHASH", "u32->", PAUSE_MENU_BLUR_HASH)
	end
end

local function engage_picker_handbrake(veh: string?)
	if veh == nil or not is_valid_handle(veh) then
		return
	end
	if picker_handbrake_veh ~= nil and picker_handbrake_veh ~= veh then
		safe_call("VEHICLE::SET_VEHICLE_HANDBRAKE", "h,b->", picker_handbrake_veh :: string, false)
		safe_call("ENTITY::FREEZE_ENTITY_POSITION", "h,b->", picker_handbrake_veh :: string, false)
	end
	picker_handbrake_veh = veh
	safe_call("VEHICLE::SET_VEHICLE_HANDBRAKE", "h,b->", veh, true)
	safe_call("ENTITY::FREEZE_ENTITY_POSITION", "h,b->", veh, true)
end

local function release_picker_handbrake(allow_natives: boolean?)
	local veh = picker_handbrake_veh
	picker_handbrake_veh = nil
	if allow_natives ~= false and veh ~= nil and is_valid_handle(veh) then
		local ok_ex, ex = safe_call("ENTITY::DOES_ENTITY_EXIST", "h->b", veh)
		if ok_ex and ex == true then
			safe_call("VEHICLE::SET_VEHICLE_HANDBRAKE", "h,b->", veh, false)
			safe_call("ENTITY::FREEZE_ENTITY_POSITION", "h,b->", veh, false)
		end
	end
end

local function block_vehicle_picker_controls()
	-- Disable BOTH pad group 0 (player) and group 2 (frontend/vehicle) just like VISE's own menu
	-- so keyboard driving (W/S) and gamepad RT/LT/LS never accelerate the car while the picker is open.
	for _, h in ipairs(PICKER_EXTRA_BLOCK_CONTROLS) do
		safe_call("PAD::DISABLE_CONTROL_ACTION", "i32,u32,b->", 0, h, false)
		safe_call("PAD::DISABLE_CONTROL_ACTION", "i32,u32,b->", 2, h, false)
	end
	if picker_open and tracked_veh ~= nil then
		engage_picker_handbrake(tracked_veh)
	end
end

local function ui_is_busy(): boolean
	if UI == nil or type(UI.busy) ~= "function" then
		return false
	end
	local ok, busy = pcall(UI.busy)
	return ok and busy == true
end

local function ui_any_menu_button_held(): boolean
	if UI == nil or type(UI.input) ~= "table" or type(UI.input.held) ~= "function" then
		return false
	end
	for _, a in ipairs({ "accept", "back", "alt", "extra", "up", "down", "left", "right", "tab_left", "tab_right" }) do
		local ok, h = pcall(UI.input.held, a)
		if ok and h == true then
			return true
		end
	end
	return false
end

local function close_vehicle_rest_picker(confirmed: boolean, reason: string?, allow_natives: boolean?)
	local was_open = picker_open
	local menu = picker_menu
	picker_open = false
	picker_menu = nil
	picker_base_opt = nil
	picker_rows_by_hrs = {}
	picker_confirm_row = nil
	release_picker_handbrake(allow_natives)
	if menu ~= nil and type(menu.close) == "function" then
		pcall(function()
			menu:close()
		end)
	end
	if UI ~= nil and type(UI.close_all) == "function" then
		pcall(UI.close_all)
	end
	if was_open then
		ui_needs_drain = true
		ui_drain_frames = 0
		if allow_natives ~= false and reason ~= nil then
			-- Immediately stop HUD_PauseMenu blur on forced closes (Escape / state_changed / reset / unload)
			-- while still letting UI.tick drain held menu button releases on subsequent ticks.
			stop_pause_blur_direct()
		end
	end
	if was_open and not confirmed then
		log_info("vehicle rest picker cancelled" .. (if reason ~= nil then " (" .. reason .. ")" else ""))
	end
end

local function refresh_picker_labels()
	local base = picker_base_opt
	local menu = picker_menu
	if base == nil or menu == nil or type(menu.get) ~= "function" then
		return
	end
	local is_camper = base.id == "camper_bed"
	local verb = if is_camper then "Sleep" else "Nap"
	for _, hrs in ipairs(VEHICLE_REST_DURATIONS) do
		local row = menu:get("dur_" .. tostring(hrs))
		if row ~= nil then
			local wake = format_wake_time(picker_cur_h, picker_cur_m, hrs)
			row.badge = (if hrs == picker_selected_hours then "Selected  •  Wake " else "Wake ") .. wake
		end
	end
	local confirm_row = menu:get("confirm")
	if confirm_row ~= nil then
		local wake = format_wake_time(picker_cur_h, picker_cur_m, picker_selected_hours)
		confirm_row.label = string.format("Confirm %s (%dh)", verb, picker_selected_hours)
		confirm_row.badge = "Wake " .. wake
	end
end

local function open_vehicle_rest_picker(opt: SleepOption, ped: string)
	if picker_open or sleep_stage ~= "idle" or fade_pending_revoke then
		return
	end
	if UI == nil or type(UI.menu) ~= "function" then
		log_warn("ui_kit unavailable; cannot open vehicle rest duration picker")
		return
	end

	local is_camper = opt.id == "camper_bed"
	local blocked_by_streak = opt.is_car_nap and car_nap_streak >= CAR_NAP_MAX_STREAK
	local cur_h, cur_m = read_clock_hm()
	picker_cur_h = cur_h
	picker_cur_m = cur_m
	picker_base_opt = opt
	picker_selected_hours = if is_camper then CAMPER_DEFAULT_HOURS else CAR_NAP_DEFAULT_HOURS
	picker_rows_by_hrs = {}
	picker_confirm_row = nil

	local title = if is_camper then "Sleep in Camper" else "Nap in Car"
	local now_str = format_clock_hm(cur_h, cur_m)
	local footer = if is_camper
		then string.format("Current Time: %s  •  Full Camper Bed (Well-Rested)", now_str)
		elseif blocked_by_streak
		then string.format("Current Time: %s  •  Car Nap Limit Reached (%d/%d)", now_str, car_nap_streak, CAR_NAP_MAX_STREAK)
		else string.format("Current Time: %s  •  Car Nap %d of %d", now_str, car_nap_streak + 1, CAR_NAP_MAX_STREAK)

	local rows: { any } = {}
	table.insert(rows, UI.info("Current Time", now_str, { id = "info_now" }))
	if blocked_by_streak then
		table.insert(rows, UI.info("Too Cramped", "Find a real bed, couch, camper, or motel", { id = "info_blocked" }))
	end

	for _, hrs in ipairs(VEHICLE_REST_DURATIONS) do
		local label = if hrs == 1 then "1 Hour" else string.format("%d Hours", hrs)
		local row = UI.action(label, function()
			picker_selected_hours = hrs
			refresh_picker_labels()
			-- Move highlight directly onto Confirm so user sees the selected wake time and explicitly confirms.
			if picker_menu ~= nil and type(picker_menu.select) == "function" then
				picker_menu:select("confirm")
			end
		end, {
			id = "dur_" .. tostring(hrs),
			disabled = blocked_by_streak,
		})
		table.insert(rows, row)
	end

	local confirm_row = UI.action("Confirm", function()
		if blocked_by_streak then
			log_info(string.format("car nap blocked (streak=%d/%d; need real bed, couch, camper, or motel)", car_nap_streak, CAR_NAP_MAX_STREAK))
			return
		end
		local chosen_h = picker_selected_hours
		local base = picker_base_opt
		if base == nil or tracked_ped == nil then
			close_vehicle_rest_picker(false, "invalid_state")
			return
		end
		local wake_preview = format_wake_time(picker_cur_h, picker_cur_m, chosen_h)
		local chosen_opt: SleepOption = {
			id = base.id,
			label = base.label,
			prompt_text = base.prompt_text,
			priority = base.priority,
			fee = base.fee,
			hours = chosen_h,
			grant_stamina_buff = base.grant_stamina_buff,
			resets_car_nap_streak = base.resets_car_nap_streak,
			is_car_nap = base.is_car_nap,
			in_vehicle = true,
			x = base.x,
			y = base.y,
			z = base.z,
			source = base.source,
		}
		log_info(string.format("confirmed %s +%dh (now=%s -> wake=%s)", title, chosen_h, format_clock_hm(picker_cur_h, picker_cur_m), wake_preview))
		close_vehicle_rest_picker(true)
		begin_sleep(chosen_opt, tracked_ped :: string)
	end, {
		id = "confirm",
		disabled = blocked_by_streak,
	})
	table.insert(rows, confirm_row)

	local cancel_row = UI.action("Cancel", function()
		close_vehicle_rest_picker(false, "cancel_button")
	end, {
		id = "cancel",
	})
	table.insert(rows, cancel_row)

	-- NOTE: Do NOT pass hints = { accept, back } here — ui_kit_pause automatically appends
	-- DEFAULT_HINTS (Select + Back), so passing them again produced 4 duplicate hints!
	local menu = UI.menu(title, rows, {
		footer = footer,
		on_close = function()
			if picker_open then
				picker_open = false
				picker_menu = nil
				picker_base_opt = nil
				picker_rows_by_hrs = {}
				picker_confirm_row = nil
				release_picker_handbrake(true)
				ui_needs_drain = true
				ui_drain_frames = 0
				log_info("vehicle rest picker cancelled (back)")
			end
		end,
	})

	picker_menu = menu
	refresh_picker_labels()

	-- Pre-focus the default duration row (4h for Car Nap, 8h for Camper Bed) or Cancel if blocked.
	local focus_id = if blocked_by_streak then "cancel" else ("dur_" .. tostring(picker_selected_hours))
	if type(menu.select) == "function" then
		menu:select(focus_id)
	end

	picker_open = true
	picker_esc_was_down = input_is_down("ESCAPE") or input_is_down(0x1B)
	block_vehicle_picker_controls()
	menu:open()
	log_info(string.format("opened %s duration picker (now=%s, default=%dh, streak=%d/%d)", title, now_str, picker_selected_hours, car_nap_streak, CAR_NAP_MAX_STREAK))
end

if vise and vise.events and vise.events.on then
	pcall(vise.events.on, "sleep_rest_bridge:open_picker", function(payload: any)
		local mode = "car"
		if type(payload) == "table" and type(payload.mode) == "string" then
			mode = payload.mode
		end
		pending_picker_open_mode = mode
	end)
end

local function register_prompt_once()
	if prompt_handle ~= nil then
		return
	end
	prompt_handle = PromptHub.register({
		id = "motel_sleep:rest",
		group = "world",
		priority = 150,
		cooldown_s = 0.80,
		range = LODGING_PROMPT_RANGE_M + 0.50,
		text = "Sleep 8h",
		pos = { 1.0, 1.0, 1.0 },
		enabled = false,
		when = function()
			return sleep_stage == "idle"
				and not fade_pending_revoke
				and current_option ~= nil
				and (current_option :: SleepOption).in_vehicle ~= true
				and (current_option :: SleepOption).is_clerk ~= true
		end,
		on_press = function()
			if sleep_stage == "idle" and current_option ~= nil and (current_option :: SleepOption).in_vehicle ~= true and (current_option :: SleepOption).is_clerk ~= true and tracked_ped ~= nil then
				begin_sleep(current_option :: SleepOption, tracked_ped :: string)
			end
		end,
	})
end

local function register_clerk_prompt_once()
	if clerk_prompt_handle ~= nil then
		return
	end
	clerk_prompt_handle = PromptHub.register({
		id = "motel_sleep:clerk",
		group = "world",
		priority = 148,
		cooldown_s = 0.80,
		range = CLERK_PROMPT_HUB_RANGE_M,
		text = string.format("Check In %dh ($%d)", SLEEP_HOURS, MOTEL_FEE_DOLLARS),
		pos = { 1.0, 1.0, 1.0 },
		enabled = false,
		when = function()
			return sleep_stage == "idle"
				and not fade_pending_revoke
				and current_option ~= nil
				and (current_option :: SleepOption).in_vehicle ~= true
				and (current_option :: SleepOption).is_clerk == true
		end,
		on_press = function()
			if sleep_stage == "idle" and current_option ~= nil and (current_option :: SleepOption).in_vehicle ~= true and (current_option :: SleepOption).is_clerk == true and tracked_ped ~= nil then
				begin_sleep(current_option :: SleepOption, tracked_ped :: string)
			end
		end,
	})
end

local function tick_prompt_hub(step_dt: number, allow_ui_tick: boolean?)
	local is_veh_opt = current_option ~= nil and (current_option :: SleepOption).in_vehicle == true
	local is_clerk_opt = current_option ~= nil and (current_option :: SleepOption).is_clerk == true
	local want_prompt = sleep_stage == "idle" and current_option ~= nil and not is_veh_opt
	if want_prompt or prompt_was_active or prompt_handle ~= nil or clerk_prompt_handle ~= nil then
		if want_prompt then
			if is_clerk_opt then
				register_clerk_prompt_once()
			else
				register_prompt_once()
			end
		end
		if prompt_handle ~= nil then
			if want_prompt and not is_clerk_opt and current_option ~= nil then
				local o = current_option :: SleepOption
				prompt_handle:set_pos(o.x, o.y, o.z)
				prompt_handle:set_priority(o.priority)
				prompt_handle:set_text(o.prompt_text)
				prompt_handle:set_enabled(true)
			else
				prompt_handle:set_enabled(false)
			end
		end
		if clerk_prompt_handle ~= nil then
			if want_prompt and is_clerk_opt and current_option ~= nil then
				local o = current_option :: SleepOption
				clerk_prompt_handle:set_pos(o.x, o.y, o.z)
				clerk_prompt_handle:set_priority(o.priority)
				clerk_prompt_handle:set_text(o.prompt_text)
				clerk_prompt_handle:set_enabled(true)
			else
				clerk_prompt_handle:set_enabled(false)
			end
		end
		if prompt_handle ~= nil or clerk_prompt_handle ~= nil then
			PromptHub.tick(step_dt)
		end
		prompt_was_active = want_prompt
	end

	-- In-vehicle parked rest (car_nap / camper_bed) is STRICTLY a native Pause Menu entry
	-- (zero in-car hotkeys, zero automatic hints/toasts when entering or stopping in a car).
	sync_pause_menu_entry(if is_veh_opt then current_option else nil)

	if pending_picker_open_mode ~= nil then
		local req_mode = pending_picker_open_mode
		pending_picker_open_mode = nil
		if sleep_stage == "idle" and not fade_pending_revoke and is_veh_opt and current_option ~= nil and tracked_ped ~= nil then
			open_vehicle_rest_picker(current_option :: SleepOption, tracked_ped :: string)
		else
			log_info("ignored picker open request (mode=" .. tostring(req_mode) .. "; vehicle no longer validly parked)")
		end
	end

	if picker_open then
		if not is_veh_opt or sleep_stage ~= "idle" or fade_pending_revoke then
			close_vehicle_rest_picker(false, "state_changed", allow_ui_tick ~= false)
		else
			local esc_down = input_is_down("ESCAPE") or input_is_down(0x1B)
			if esc_down and not picker_esc_was_down then
				picker_esc_was_down = true
				close_vehicle_rest_picker(false, "escape", allow_ui_tick ~= false)
			else
				picker_esc_was_down = esc_down
			end
		end
	end

	-- Keep ticking UI.tick across post-close drain frames until ui_kit has cleared BOTH
	-- HUD_PauseMenu blur (0xF4089660) AND held menu button releases (A/B), and block
	-- vehicle throttle/brake/steer + Start so the car never drives off mid-picker!
	if allow_ui_tick ~= false and (picker_open or ui_needs_drain or ui_is_busy()) then
		block_vehicle_picker_controls()
		if UI ~= nil and type(UI.tick) == "function" then
			pcall(UI.tick, step_dt)
		end
		if not picker_open then
			ui_drain_frames += 1
			if (not ui_is_busy() and not ui_any_menu_button_held()) or ui_drain_frames >= UI_DRAIN_MAX_FRAMES then
				stop_pause_blur_direct()
				ui_needs_drain = false
				ui_drain_frames = 0
			end
		end
	end
end

local function reset_transient_state(reason: string?, allow_natives: boolean, clear_observer: boolean)
	close_vehicle_rest_picker(false, reason, allow_natives)
	pending_picker_open_mode = nil
	abort_sleep(reason, allow_natives)
	current_option = nil
	tracked_clerk_handle = nil
	sync_pause_menu_entry(nil)
	tracked_veh = nil
	veh_stationary_sec = 0.0
	was_game_paused = false
	pause_release_grace_until_sec = 0.0
	next_scan_sec = elapsed_sec + LODGING_SCAN_INTERVAL_SEC
	next_door_scan_sec = elapsed_sec + MOTEL_DOOR_SCAN_INTERVAL_SEC
	if clear_observer then
		tracked_ped = nil
		prev_clock_min = nil
		prev_clock_in_veh = false
		prev_stamina_recharge = nil
		prev_max_stamina = nil
		ignore_clock_jump_until_sec = 0.0
	end
end

local function tick(dt: number)
	local step_dt = if is_finite_number(dt) and dt > 0.0 then math.min(dt, 0.25) else (1.0 / 60.0)
	local is_paused_now = is_game_paused_now()

	-- Always service pending fade revokes BEFORE any loading/blocker gate so our own
	-- FADE_TOKEN can never strand the game on a black/loading screen.
	step_fade_revoke_watchdog()

	-- Hard safety gates: never start sleep, keep motel doors unlocked, or leave blips active
	-- during loading screens, player switches, cutscenes, or missions.
	local ok_load, loading = safe_call("DLC::GET_IS_LOADING_SCREEN_ACTIVE", "->b")
	if not ok_load or loading == true then
		local own_fade_window = ok_load and loading == true and (
			sleep_stage ~= "idle"
			or fade_pending_revoke
			or elapsed_sec < own_fade_grace_until_sec
		)
		if own_fade_window then
			if is_paused_now then
				was_game_paused = true
				return
			end
			elapsed_sec += step_dt
			if picker_open or ui_needs_drain then
				block_vehicle_picker_controls()
			end
			-- CAMERA::_INITIATE_SCREEN_FADE_OUT can itself flip GET_IS_LOADING_SCREEN_ACTIVE=true
			-- and keep it true for a few frames after fade_in finishes. While the player is still
			-- actively playing, enforce normal mid-fade safety aborts, finish our sleep transition,
			-- and avoid wiping blips / partner-sync / car-nap streak on our own fade!
			local ok_idx_l, pidx_l = safe_call("PLAYER::GET_PLAYER_INDEX", "->i32")
			local ok_play_l, playing_l = false, false
			if ok_idx_l and is_finite_number(pidx_l) then
				ok_play_l, playing_l = safe_call("PLAYER::IS_PLAYER_PLAYING", "i32->b", math.floor(pidx_l :: number))
			end
			local ok_ped_l, ped_l = safe_call("PLAYER::PLAYER_PED_ID", "->h")
			local ok_ex_l, exists_l = false, false
			if ok_ped_l and is_valid_handle(ped_l) then
				ok_ex_l, exists_l = safe_call("ENTITY::DOES_ENTITY_EXIST", "h->b", ped_l :: string)
			end
			if ok_play_l and playing_l == true and ok_ex_l and exists_l == true then
				local p_idx = math.floor(pidx_l :: number)
				local p_ped = ped_l :: string
				if sleep_stage ~= "idle" then
					local abort_reason: string? = nil
					local ok_sw_l, sw_l = safe_call("STREAMING::IS_PLAYER_SWITCH_IN_PROGRESS", "->b")
					local ok_cut_l, cut_l = safe_call("ANIMSCENE::_IS_CUTSCENE_PLAYING", "->b")
					local ok_pd_l, pd_l = safe_call("PLAYER::IS_PLAYER_DEAD", "i32->b", p_idx)
					local ok_ed_l, ed_l = safe_call("ENTITY::IS_ENTITY_DEAD", "h->b", p_ped)
					local ok_dd_l, dd_l = safe_call("PED::IS_PED_DEAD_OR_DYING", "h->b", p_ped)
					local ok_arr_l, arr_l = safe_call("PLAYER::IS_PLAYER_BEING_ARRESTED", "h,b->b", p_ped, false)
					local ok_wl_l, wl_l = safe_call("PLAYER::GET_PLAYER_WANTED_LEVEL", "h->i32", p_ped)
					if ok_sw_l and sw_l == true then
						abort_reason = "player_switch"
					elseif ok_cut_l and cut_l == true then
						abort_reason = "cutscene"
					elseif is_mission_active() then
						abort_reason = "mission"
					elseif (ok_pd_l and pd_l == true) or (ok_ed_l and ed_l == true) or (ok_dd_l and dd_l == true) then
						abort_reason = "player_dead"
					elseif ok_arr_l and arr_l == true then
						abort_reason = "arrested"
					elseif ok_wl_l and is_finite_number(wl_l) and math.floor(wl_l :: number) > 0 then
						abort_reason = "wanted"
					elseif pending_sleep ~= nil then
						local ps = pending_sleep :: SleepOption
						if ps.id == "car_nap" or ps.id == "camper_bed" then
							local ok_v_l, in_v_l = safe_call("PED::IS_PED_IN_ANY_VEHICLE", "h,b,b,b->b", p_ped, false, false, false)
							if not (ok_v_l and in_v_l == true) then
								abort_reason = "left_vehicle"
							end
						end
					end

					if abort_reason ~= nil then
						abort_sleep(abort_reason, true)
					else
						step_sleep_machine(p_ped, p_idx)
					end
				end
				tick_prompt_hub(step_dt)
				return
			end
		end
		-- Even on a real loading screen, pass allow_natives=ok_load so any initiated FADE_TOKEN
		-- is ALWAYS revoked via CAMERA::_REVOKE_SCREEN_FADE_OUT. If still in-world during a brief
		-- external loading/fade flicker, remove active blips immediately (without queueing stale
		-- post-reload handles) so returning to gameplay never duplicates 28 pins.
		local still_in_world = false
		if ok_load and #active_blip_handles > 0 then
			local ok_idx_t, pidx_t = safe_call("PLAYER::GET_PLAYER_INDEX", "->i32")
			if ok_idx_t and is_finite_number(pidx_t) then
				local ok_pl_t, pl_t = safe_call("PLAYER::IS_PLAYER_PLAYING", "i32->b", math.floor(pidx_t :: number))
				still_in_world = ok_pl_t and pl_t == true
			end
		end
		own_fade_grace_until_sec = 0.0
		reset_transient_state("loading", ok_load, true)
		pending_partner_sync_for = nil
		partner_sync_settle_char = 0
		car_nap_streak = 0
		restore_all_motel_doors("loading", false)
		teardown_lodging_blips("loading", still_in_world, false, false)
		vl_motel_blips = {}
		vl_batch_total_entries = 0
		tick_prompt_hub(step_dt, false)
		return
	end

	-- Pause Menu / Photo Mode gate: freeze elapsed_sec, fade_out timeouts, and bed/door scans
	-- while keeping current_option + Pause Menu entry + pending_picker_open_mode intact.
	if is_paused_now then
		was_game_paused = true
		return
	end

	elapsed_sec += step_dt
	if was_game_paused then
		was_game_paused = false
		if current_option ~= nil and (current_option :: SleepOption).in_vehicle == true then
			pause_release_grace_until_sec = elapsed_sec + PAUSE_RELEASE_GRACE_SEC
		end
	end

	if picker_open or ui_needs_drain then
		block_vehicle_picker_controls()
	end

	-- Loading flag is false: once our fade is completely finished, clear any residual post-fade grace
	-- immediately so a subsequent genuine loading screen (e.g. Quick Load right after waking) is caught.
	if sleep_stage == "idle" and not fade_pending_revoke then
		own_fade_grace_until_sec = 0.0
	end

	drain_pending_blip_removals()

	local ok_sw, switching = safe_call("STREAMING::IS_PLAYER_SWITCH_IN_PROGRESS", "->b")
	if ok_sw and switching == true then
		-- Preserve pending_partner_sync_for & car_nap_streak across character switch!
		reset_transient_state("player_switch", true, true)
		restore_all_motel_doors("player_switch", true)
		teardown_lodging_blips("player_switch", true, false)
		tick_prompt_hub(step_dt)
		return
	end

	local ok_cut, in_cutscene = safe_call("ANIMSCENE::_IS_CUTSCENE_PLAYING", "->b")
	if not ok_cut or in_cutscene == true then
		-- Preserve vanilla-sleep clock/tiredness baseline across short freeroam bed animscenes
		-- (missions and loading screens clear the observer below/above).
		reset_transient_state("cutscene", true, false)
		restore_all_motel_doors("cutscene", true)
		teardown_lodging_blips("cutscene", true, false)
		tick_prompt_hub(step_dt)
		return
	end

	if is_mission_active() then
		reset_transient_state("mission", true, true)
		restore_all_motel_doors("mission", true)
		teardown_lodging_blips("mission", true, false)
		tick_prompt_hub(step_dt)
		return
	end

	local ok_idx, pidx_raw = safe_call("PLAYER::GET_PLAYER_INDEX", "->i32")
	if not ok_idx or not is_finite_number(pidx_raw) then
		reset_transient_state("no_player", true, true)
		restore_all_motel_doors("no_player", true)
		teardown_lodging_blips("no_player", true, false)
		tick_prompt_hub(step_dt)
		return
	end
	local player_idx = math.floor(pidx_raw :: number)

	local ok_play, is_playing = safe_call("PLAYER::IS_PLAYER_PLAYING", "i32->b", player_idx)
	if not ok_play or is_playing ~= true then
		reset_transient_state("not_playing", true, true)
		restore_all_motel_doors("not_playing", true)
		teardown_lodging_blips("not_playing", true, false)
		tick_prompt_hub(step_dt)
		return
	end

	-- Valid freeroam session: create 28 Pause-Map-only lodging pins once & patch ViceLiving motel blips.
	ensure_lodging_blips()
	retry_pending_own_blip_modifiers()
	apply_pending_viceliving_motel_blips()

	local ok_pdead, player_dead = safe_call("PLAYER::IS_PLAYER_DEAD", "i32->b", player_idx)
	if ok_pdead and player_dead == true then
		reset_transient_state("player_dead", true, true)
		tick_prompt_hub(step_dt)
		return
	end

	local ok_ped, ped_raw = safe_call("PLAYER::PLAYER_PED_ID", "->h")
	if not ok_ped or not is_valid_handle(ped_raw) then
		reset_transient_state("no_ped", true, true)
		tick_prompt_hub(step_dt)
		return
	end
	local ped = ped_raw :: string

	local ok_who, who_raw = safe_call("PLAYER::_GET_PLAYER_CHARACTER_HASH", "i32->u32", player_idx)
	local who = if ok_who and is_finite_number(who_raw) then math.floor(who_raw :: number) else 0

	if tracked_ped ~= ped then
		reset_transient_state("ped_changed", true, true)
		tracked_ped = ped
		tracked_char_hash = who
	elseif who ~= 0 and who ~= tracked_char_hash then
		tracked_char_hash = who
		prev_stamina_recharge = nil
		prev_max_stamina = nil
	end

	local ok_ex, exists = safe_call("ENTITY::DOES_ENTITY_EXIST", "h->b", ped)
	local ok_vis, visible = safe_call("ENTITY::IS_ENTITY_VISIBLE", "h->b", ped)
	local vis_ok = ok_vis and visible == true
	if ok_vis and visible ~= true then
		-- GTA VI 1.0.2.1 clears IS_ENTITY_VISIBLE(ped) in First-Person mode; exempt FP while keeping Modmee hidden-ped guard.
		local ok_fp, fp_active = safe_call("CAMERA::IS_FIRST_PERSON_CAMERA_ACTIVE", "b,b,b->b", true, true, true)
		if ok_fp and fp_active == true then
			vis_ok = true
		end
	end
	local ok_dead, dead = safe_call("ENTITY::IS_ENTITY_DEAD", "h->b", ped)
	local ok_dd, dd = safe_call("PED::IS_PED_DEAD_OR_DYING", "h->b", ped)
	if not ok_ex or exists ~= true or not vis_ok or (ok_dead and dead == true) or (ok_dd and dd == true) then
		reset_transient_state("ped_blocked", true, false)
		tick_prompt_hub(step_dt)
		return
	end

	local ok_arr, being_arrested = safe_call("PLAYER::IS_PLAYER_BEING_ARRESTED", "h,b->b", ped, false)
	if ok_arr and being_arrested == true then
		reset_transient_state("arrested", true, true)
		tick_prompt_hub(step_dt)
		return
	end

	local ok_veh, in_veh_raw = safe_call("PED::IS_PED_IN_ANY_VEHICLE", "h,b,b,b->b", ped, false, false, false)
	local in_veh = ok_veh and in_veh_raw == true

	-- Apply pending partner tiredness sync right away after protagonist switch & observe vanilla safehouse sleep!
	apply_pending_partner_sync_if_due(ped, who)
	observe_vanilla_sleep(ped, who, in_veh)

	local ok_cmb, in_cmb = safe_call("PED::IS_PED_IN_COMBAT", "h,u64,u64->b", ped, NULL_U64, NULL_U64)
	local ok_rag, in_rag = safe_call("PED::IS_PED_RAGDOLL", "h->b", ped)
	local ok_wtr, in_wtr = safe_call("ENTITY::IS_ENTITY_IN_WATER", "h->b", ped)
	if (ok_cmb and in_cmb == true) or (ok_rag and in_rag == true) or (ok_wtr and in_wtr == true) then
		reset_transient_state("ped_blocked", true, false)
		tick_prompt_hub(step_dt)
		return
	end

	local ok_wl, wanted_raw = safe_call("PLAYER::GET_PLAYER_WANTED_LEVEL", "h->i32", ped)
	if ok_wl and is_finite_number(wanted_raw) and math.floor(wanted_raw :: number) > 0 then
		reset_transient_state("wanted", true, false)
		tick_prompt_hub(step_dt)
		return
	end

	if sleep_stage ~= "idle" then
		if pending_sleep ~= nil then
			local ps = pending_sleep :: SleepOption
			if (ps.id == "car_nap" or ps.id == "camper_bed") and not in_veh then
				abort_sleep("left_vehicle", true)
				tick_prompt_hub(step_dt)
				return
			end
		end
		step_sleep_machine(ped, player_idx)
		tick_prompt_hub(step_dt)
		return
	end

	if in_veh then
		if next(unlocked_motel_doors) ~= nil and elapsed_sec >= next_door_scan_sec then
			next_door_scan_sec = elapsed_sec + MOTEL_DOOR_SCAN_INTERVAL_SEC
			local ok_p, px_r, py_r, pz_r = safe_call("ENTITY::GET_ENTITY_COORDS", "h,b->v3", ped, true)
			if ok_p and is_finite_number(px_r) and is_finite_number(py_r) and is_finite_number(pz_r) then
				if find_motel_unlock_zone(px_r :: number, py_r :: number, pz_r :: number) == nil then
					restore_all_motel_doors("left_motel_zone", true)
				end
			end
		end
		update_vehicle_rest_option(ped, player_idx, step_dt)
		tick_prompt_hub(step_dt)
		return
	end

	-- On foot: reset parked-vehicle timer and run motel door unlocking + bed/couch/POI scans.
	tracked_veh = nil
	veh_stationary_sec = 0.0

	if ENABLE_MOTEL_DOOR_UNLOCK and elapsed_sec >= next_door_scan_sec then
		next_door_scan_sec = elapsed_sec + MOTEL_DOOR_SCAN_INTERVAL_SEC
		local ok_p, px_r, py_r, pz_r = safe_call("ENTITY::GET_ENTITY_COORDS", "h,b->v3", ped, true)
		if ok_p and is_finite_number(px_r) and is_finite_number(py_r) and is_finite_number(pz_r) then
			local zone = find_motel_unlock_zone(px_r :: number, py_r :: number, pz_r :: number)
			if zone ~= nil then
				scan_and_unlock_motel_doors(px_r :: number, py_r :: number, pz_r :: number, zone :: MotelUnlockZone)
			elseif next(unlocked_motel_doors) ~= nil then
				restore_all_motel_doors("left_motel_zone", true)
			end
		end
	end

	local seated_ready = (ALLOW_SEATED_NAP or ALLOW_INDOOR_COUCH_REST)
		and seated_peer.active
		and seated_peer.nap_eligible
		and (current_option == nil or ((current_option :: SleepOption).id ~= "seated_nap" and (current_option :: SleepOption).id ~= "seated_couch_rest"))
		and (elapsed_sec - seated_peer.since_sec) >= NAP_SETTLE_SEC
	if elapsed_sec >= next_scan_sec or seated_ready then
		next_scan_sec = elapsed_sec + LODGING_SCAN_INTERVAL_SEC
		refresh_onfoot_sleep_option(ped)
	end

	tick_prompt_hub(step_dt)
end

vise.on_tick(function(dt: number)
	local ok, err = pcall(tick, dt)
	if not ok then
		log_warn("tick exception: " .. tostring(err))
		abort_sleep("error", true)
	end
end)

vise.on_unload(function(reason: string?)
	local allow_natives = reason ~= "shutdown"
	local had_ui_activity = picker_open or ui_needs_drain or ui_is_busy()
	reset_transient_state(reason or "unload", allow_natives, true)
	if allow_natives and had_ui_activity then
		if UI ~= nil and type(UI.tick) == "function" then
			pcall(UI.tick, 0.016)
		end
		stop_pause_blur_direct()
	end
	ui_needs_drain = false
	ui_drain_frames = 0
	restore_all_motel_doors(reason or "unload", allow_natives)
	teardown_lodging_blips(reason or "unload", allow_natives, true)
	vl_motel_blips = {}
	vl_batch_total_entries = 0
	pending_partner_sync_for = nil
	partner_sync_settle_char = 0
	fade_pending_revoke = false
	fade_revoke_deadline_sec = 0.0
	own_fade_grace_until_sec = 0.0
	if prompt_handle ~= nil then
		pcall(function()
			PromptHub.unregister("motel_sleep:rest")
		end)
		prompt_handle = nil
	end
	if clerk_prompt_handle ~= nil then
		pcall(function()
			PromptHub.unregister("motel_sleep:clerk")
		end)
		clerk_prompt_handle = nil
	end
	tracked_clerk_handle = nil
	prompt_was_active = false
	log_info("unloaded (" .. tostring(reason or "unknown") .. ")")
end)

log_info(string.format(
	"loaded v3.3.1 (motel_fee=$%d, sleep=+%dh, couch=+%dh, car_nap=pause_menu/max%d, fade=%d/%d/%dms layer=%d, bed_props=33, clerk_models=18, camper_beds=4, leonida_hybrid=%s, motel_door_unlock=%s, map_blips=%s)",
	MOTEL_FEE_DOLLARS,
	SLEEP_HOURS,
	COUCH_REST_HOURS,
	CAR_NAP_MAX_STREAK,
	FADE_OUT_MS,
	math.floor(REST_HOLD_SEC * 1000),
	FADE_IN_MS,
	FADE_LAYER,
	tostring(LEONIDA_MOTELS_HYBRID),
	tostring(ENABLE_MOTEL_DOOR_UNLOCK),
	tostring(ENABLE_LODGING_MAP_BLIPS)
))
