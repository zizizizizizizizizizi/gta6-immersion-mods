-- motel_sleep.luau -- Complete Rest & Motel Overhaul (v2.0.0)
-- Runtime-only VISE Luau mod (100% runtime-only, zero save writes, zero new hotkeys, uses PromptHub).
--
-- Features (v2.0.0):
-- 1. Both-Protagonist Tiredness Sync (ALL sleep sources including vanilla safehouse beds):
--    - Reads & clears GTA VI 1.0.2.1 Tiredness (PED::_GET_STAMINA_RECHARGE_MULTIPLIER /
--      PED::_SET_STAMINA_RECHARGE_MULTIPLIER 0.50 -> 1.00) alongside Focus & Stamina.
--    - Whenever EITHER protagonist (Jason 0x072B3FF4 or Lucia 0xD058819F) sleeps via any modded
--      source OR a vanilla safehouse bed (detected via clock jump >= 3h, tired->rested recovery
--      edge, or stamina-boost transition), immediately clears tiredness for BOTH protagonists if
--      spawned AND arms a pending partner-rest sync so switching to the other protagonist clears
--      their tiredness immediately (with a short post-switch settle re-check).
-- 2. Balanced Parked Car Nap (max 2 consecutive):
--    - Only when seated in a land car/SUV/van/truck (never bikes/boats/helis/planes/trains)
--      completely stationary (< 0.30 m/s) for >= 3.0s with zero throttle/brake/steer input,
--      not stopped at traffic lights, upright (>= 0.85), on all wheels, not in water/air,
--      wanted == 0, not in combat/mission/cutscene.
--    - Capped at 2 consecutive car naps: on attempt #3 shows a clean native toast explaining
--      you need a real bed, couch, camper, or motel.
--    - Effect: smooth fade + 5h advance, restores Health & Focus + clears Tiredness for both
--      protagonists, WITHOUT the full real-bed Stamina capacity boost.
-- 3. Unlimited Stock RV / Camper Mobile Beds:
--    - Verified GTA VI 1.0.2.1 stock camper/RV models: Journey, Moocher, Trotter, Voyager.
--    - When parked safely (< 0.30 m/s, >= 2.0s stationary, zero input, upright, not in water/air,
--      not wanted/combat/mission/cutscene): unlimited Sleep in Camper (+8h, resets car-nap streak
--      to 0, full real-bed vanilla Sleep effects incl. Stamina capacity boost, syncs both).
-- 4. Indoor / Garage Couch & Sofa Rest:
--    - Detects all 45 verified GTA VI 1.0.2.1 indoor sofa/couch props strictly when BOTH player
--      and couch are indoors (interior_id ~= 0; outdoor benches & gym lockers NEVER false-trigger).
--    - Rest on Couch (+6h, free): resets car-nap streak to 0, restores Health & Focus + clears
--      Tiredness for both protagonists (without full bed stamina capacity boost).
-- 5. Runtime-Only Mission-Gated Motel Room Door Unlocking:
--    - Unlocks accessible room doors at Starlet Motel, Sweetbay Inn, Big Day Motel, and Easy Inn
--      strictly at runtime (OBJECT::_REQUEST_SET_DOOR_FLAGS 0x00280001/0x00080000 +
--      _SET_DOOR_LOCK_STATE + _SET_DOOR_ACCESS_TYPE/GROUP), automatically restoring original lock
--      & access states on leaving the motel zone, mission active, cutscene, player switch, or unload.
--    - Keeps all 31 native Pause Map bed pins across Leonida intact and preserves lobby/exterior
--      fallback when any motel lacks a loaded bed interior.

local PromptHub = require("prompt_hub")

local LOG_PREFIX = "[motel_sleep] "

local VOL_SPHERE_HASH = 0xE63A0D71 -- joaat("volSphere")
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
local BLIP_STYLE_SAFEHOUSE = 0xFA79D23F -- Verified GTA VI 1.0.2.1 Pause Map visible + zero distant minimap clutter
local BLIP_AMBIENT_BED = 0xB70DBA22 -- Verified GTA VI 1.0.2.1 native bed blip sprite (fallback)
local COLOR_WHITE = 0x41DD2EAF -- Verified GTA VI 1.0.2.1 HUD white color hash (fallback)
local LABEL_HASH_BASE = 0x7A4D5300 -- Non-colliding private label hash block for VISE::_SET_TEXT_LABEL
local NULL_U64 = "0x0000000000000000"
local ZERO_HANDLE = string.rep("\0", 16)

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
local CAR_NAP_HOURS = 5
local SEATED_NAP_HOURS = 5
local CAR_NAP_MAX_STREAK = 2

local ALLOW_INDOOR_BED_PROPS = true
local ALLOW_INDOOR_COUCH_REST = true
local ALLOW_SEATED_NAP = true
local ALLOW_CAR_NAP = true
local ALLOW_CAMPER_BED = true
local ENABLE_MOTEL_DOOR_UNLOCK = true
local ENABLE_LODGING_MAP_BLIPS = true

local MAP_BLIP_DEDUP_RADIUS_M = 30.0
local BLIP_REMOVE_MAX_RETRIES = 60

local LODGING_SCAN_INTERVAL_SEC = 0.50
local MOTEL_DOOR_SCAN_INTERVAL_SEC = 0.50
local LODGING_PROMPT_RANGE_M = 3.20
local COUCH_PROMPT_RANGE_M = 2.20
local LODGING_ZONE_RADIUS_M = 12.0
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

local FADE_OUT_MIN_SEC = 0.25
local FADE_OUT_TIMEOUT_SEC = 0.85
local FADE_IN_TIMEOUT_SEC = 0.65
local FADE_REVOKE_WATCHDOG_SEC = 10.0
local HINT_DURATION_SEC = 3.8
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

	-- Motels, Inns & Hotels ($25 configurable fee)
	{ id = "port_gellhorn_motel", name = "Port Gellhorn Motel", kind = "motel", fee = MOTEL_FEE_DOLLARS, x = -5362.80, y = 3483.10, z = 67.30, radius = LODGING_ZONE_RADIUS_M },
	{ id = "starlet_motel_a", name = "Starlet Motel", kind = "motel", fee = MOTEL_FEE_DOLLARS, x = -5366.10, y = 3489.60, z = 67.00, radius = LODGING_ZONE_RADIUS_M },
	{ id = "starlet_motel_b", name = "Starlet Motel East", kind = "motel", fee = MOTEL_FEE_DOLLARS, x = -5325.60, y = 3443.10, z = 67.00, radius = LODGING_ZONE_RADIUS_M },
	{ id = "la_cascara_motel", name = "La Cascara Motel", kind = "motel", fee = MOTEL_FEE_DOLLARS, x = -6851.00, y = 3949.60, z = 5.70, radius = LODGING_ZONE_RADIUS_M },
	{ id = "manatee_motel", name = "Manatee Motel", kind = "motel", fee = MOTEL_FEE_DOLLARS, x = -3027.90, y = -4114.10, z = 2.90, radius = LODGING_ZONE_RADIUS_M },
	{ id = "big_day_motel", name = "Big Day Motel", kind = "motel", fee = MOTEL_FEE_DOLLARS, x = -2806.30, y = 4514.10, z = 24.30, radius = LODGING_ZONE_RADIUS_M },
	{ id = "grayson_motel", name = "Grayson Motel", kind = "motel", fee = MOTEL_FEE_DOLLARS, x = -4238.50, y = 7337.80, z = 51.90, radius = LODGING_ZONE_RADIUS_M },
	{ id = "plaza_island_motel", name = "Plaza Island Motel", kind = "motel", fee = MOTEL_FEE_DOLLARS, x = -5151.70, y = -3125.20, z = 3.90, radius = LODGING_ZONE_RADIUS_M },
	{ id = "sky_veranda_motel", name = "Sky Veranda Motel", kind = "motel", fee = MOTEL_FEE_DOLLARS, x = -4951.90, y = -3525.60, z = 4.40, radius = LODGING_ZONE_RADIUS_M },
	{ id = "sunlite_motel", name = "Sunlite Motel", kind = "motel", fee = MOTEL_FEE_DOLLARS, x = 1914.70, y = 415.50, z = 7.70, radius = LODGING_ZONE_RADIUS_M },
	{ id = "sunrise_motel", name = "Sunrise Motel", kind = "motel", fee = MOTEL_FEE_DOLLARS, x = -947.40, y = -930.30, z = 3.20, radius = LODGING_ZONE_RADIUS_M },
	{ id = "velvet_palm_motel", name = "Velvet Palm Motel", kind = "motel", fee = MOTEL_FEE_DOLLARS, x = -1139.60, y = -971.80, z = 2.40, radius = LODGING_ZONE_RADIUS_M },
	{ id = "break_inn", name = "Break Inn", kind = "inn", fee = MOTEL_FEE_DOLLARS, x = -460.00, y = 323.40, z = 3.10, radius = LODGING_ZONE_RADIUS_M },
	{ id = "easy_inn", name = "Easy Inn", kind = "inn", fee = MOTEL_FEE_DOLLARS, x = -6105.10, y = 4371.60, z = 17.00, radius = LODGING_ZONE_RADIUS_M },
	{ id = "sweetbay_inn", name = "Sweetbay Inn", kind = "inn", fee = MOTEL_FEE_DOLLARS, x = -6823.70, y = 158.70, z = 15.90, radius = LODGING_ZONE_RADIUS_M },
	{ id = "albany_hotel", name = "Albany Hotel", kind = "hotel", fee = MOTEL_FEE_DOLLARS, x = 1928.70, y = 1820.90, z = 7.50, radius = LODGING_ZONE_RADIUS_M },
	{ id = "annabelle_hotel", name = "Annabelle Hotel", kind = "hotel", fee = MOTEL_FEE_DOLLARS, x = 1772.40, y = -201.40, z = 8.70, radius = LODGING_ZONE_RADIUS_M },
	{ id = "banner_hotel", name = "Banner Hotel & Spa", kind = "hotel", fee = MOTEL_FEE_DOLLARS, x = -734.60, y = -461.90, z = 3.70, radius = LODGING_ZONE_RADIUS_M },
	{ id = "boardwalk_hotel", name = "Boardwalk Hotel", kind = "hotel", fee = MOTEL_FEE_DOLLARS, x = 1915.80, y = 574.80, z = 3.50, radius = LODGING_ZONE_RADIUS_M },
	{ id = "charleston_hotel", name = "Charleston Hotel", kind = "hotel", fee = MOTEL_FEE_DOLLARS, x = 1951.60, y = 862.10, z = 5.00, radius = LODGING_ZONE_RADIUS_M },
	{ id = "high_tide_hotel", name = "High Tide Hotel", kind = "hotel", fee = MOTEL_FEE_DOLLARS, x = 1928.20, y = 1866.80, z = 7.20, radius = LODGING_ZONE_RADIUS_M },
	{ id = "hotel_sapphire", name = "Hotel Sapphire", kind = "hotel", fee = MOTEL_FEE_DOLLARS, x = 1673.00, y = 1812.00, z = 6.50, radius = LODGING_ZONE_RADIUS_M },
	{ id = "kowaachobee_hotel", name = "Kowaachobee Hotel", kind = "hotel", fee = MOTEL_FEE_DOLLARS, x = -4059.40, y = 740.80, z = 3.60, radius = LODGING_ZONE_RADIUS_M },
	{ id = "rico_huxley_hotels", name = "Rico Huxley Hotels", kind = "hotel", fee = MOTEL_FEE_DOLLARS, x = -569.30, y = -608.80, z = 3.10, radius = LODGING_ZONE_RADIUS_M },
	{ id = "high_life_hotel", name = "The High Life Hotel", kind = "hotel", fee = MOTEL_FEE_DOLLARS, x = 1963.60, y = -270.40, z = 8.10, radius = LODGING_ZONE_RADIUS_M },
	{ id = "kimberley_hotel", name = "The Kimberley Hotel", kind = "hotel", fee = MOTEL_FEE_DOLLARS, x = 1925.60, y = 968.90, z = 6.10, radius = LODGING_ZONE_RADIUS_M },
	{ id = "y_hotel", name = "Y Hotel", kind = "hotel", fee = MOTEL_FEE_DOLLARS, x = 1960.40, y = 1571.30, z = 4.50, radius = LODGING_ZONE_RADIUS_M },
	{ id = "sumerian_hotel", name = "The Sumerian Hotel", kind = "hotel", fee = MOTEL_FEE_DOLLARS, x = -262.40, y = 833.10, z = 4.70, radius = LODGING_ZONE_RADIUS_M },
	{ id = "tequesta_tides_hotel", name = "Tequesta Tides Hotel & Spa", kind = "hotel", fee = MOTEL_FEE_DOLLARS, x = -520.00, y = -798.60, z = 4.30, radius = LODGING_ZONE_RADIUS_M },
	{ id = "doigt_dor_hotel", name = "Doigt d'Or", kind = "hotel", fee = MOTEL_FEE_DOLLARS, x = 1941.60, y = 1154.50, z = 5.30, radius = LODGING_ZONE_RADIUS_M },
	{ id = "emerald_hotel", name = "The Emerald Hotel", kind = "hotel", fee = MOTEL_FEE_DOLLARS, x = 1731.90, y = 1059.00, z = 5.00, radius = LODGING_ZONE_RADIUS_M },
	-- Mount Kalaga Retreat & Lakeside Cabins (1 consolidated map blip at Angler's Retreat; all 5 sleepable)
	{ id = "anglers_retreat", name = "Angler's Retreat", kind = "inn", fee = MOTEL_FEE_DOLLARS, x = -1957.90, y = 7046.20, z = 45.30, radius = LODGING_ZONE_RADIUS_M },
	{ id = "creaking_pine_cabin", name = "Creaking Pine Cabin", kind = "inn", fee = MOTEL_FEE_DOLLARS, x = -1983.40, y = 6990.90, z = 57.60, radius = LODGING_ZONE_RADIUS_M, map_blip = false },
	{ id = "evergreen_cabin", name = "Evergreen Cabin", kind = "inn", fee = MOTEL_FEE_DOLLARS, x = -1880.70, y = 7020.80, z = 54.80, radius = LODGING_ZONE_RADIUS_M, map_blip = false },
	{ id = "forest_fern_cabin", name = "Forest Fern Cabin", kind = "inn", fee = MOTEL_FEE_DOLLARS, x = -1926.40, y = 6998.90, z = 57.10, radius = LODGING_ZONE_RADIUS_M, map_blip = false },
	{ id = "lake_view_cabin", name = "Lake View Cabin", kind = "inn", fee = MOTEL_FEE_DOLLARS, x = -2019.20, y = 7045.90, z = 41.80, radius = LODGING_ZONE_RADIUS_M, map_blip = false },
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

-- Verified GTA VI 1.0.2.1 bed & mattress props (MM3-64 uppercase hashes).
local BED_PROPS: { [string]: string } = {
	["0XAFE2FDBE7932AEE1"] = "prop_am_bed_ky35_hse1b_01a", -- vise-validate: model-hash
	["0XFA542A80AC73D13E"] = "prop_am_bed_queen_01a", -- vise-validate: model-hash
	["0XA115D101AEFAF5EA"] = "prop_am_mattress_double_02a", -- vise-validate: model-hash
	["0X5B6360AFA8343B03"] = "prop_am_rub_mattress_01a", -- vise-validate: model-hash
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

local dynamic_bed_props: { [string]: string } = {}
local dynamic_couch_props: { [string]: string } = {}
local dynamic_camper_vehicles: { [string]: string } = {}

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

local sleep_stage = "idle" -- "idle" | "fade_out" | "fade_in"
local stage_started_sec = 0.0
local pending_sleep: SleepOption? = nil
local fade_initiated = false
local fade_pending_revoke = false
local fade_revoke_deadline_sec = 0.0

-- Balanced car-nap streak state (reset to 0 by any motel/bed/safehouse/camper/indoor couch/vanilla sleep)
local car_nap_streak = 0
local tracked_veh: string? = nil
local veh_stationary_sec = 0.0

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
local prompt_was_active = false

-- Native Pause Map blip state (motels, hotels & inns ONLY; zero per-tick churn)
local blips_active = false
local next_blip_retry_sec = 0.0
local active_blip_handles: { number } = {}
local pending_remove_blips: { { handle: number, retries: number } } = {}
local registered_label_hashes: { number } = {}
local custom_pin_sprite: number? = nil
local custom_pin_style: number? = nil
local custom_pin_attempted = false
local blip_remove_buf = buffer.create(4)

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

local function input_is_down(key: string): boolean
	if not vise or not vise.input or not vise.input.is_down then
		return false
	end
	local ok, v = pcall(vise.input.is_down, key)
	return ok and v == true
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
	return spot.kind == "motel" or spot.kind == "hotel" or spot.kind == "inn"
end

local function collect_map_blip_spots(): { LodgingSpot }
	local selected: { LodgingSpot } = {}
	local dedup_r2 = MAP_BLIP_DEDUP_RADIUS_M * MAP_BLIP_DEDUP_RADIUS_M
	for _, spot in ipairs(LODGING_SPOTS) do
		if is_blip_eligible_spot(spot) then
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

local function clear_registered_labels(allow_natives: boolean)
	if allow_natives then
		for _, hash in ipairs(registered_label_hashes) do
			safe_call("VISE::_CLEAR_TEXT_LABEL", "u32->", hash)
		end
	end
	registered_label_hashes = {}
end

local function teardown_lodging_blips(reason: string?, allow_natives: boolean, release_style: boolean?)
	local had_blips = blips_active or #active_blip_handles > 0
	if allow_natives then
		for _, handle in ipairs(active_blip_handles) do
			if not try_remove_blip_handle(handle) then
				table.insert(pending_remove_blips, { handle = handle, retries = 1 })
			end
		end
		drain_pending_blip_removals()
	else
		pending_remove_blips = {}
	end
	active_blip_handles = {}
	blips_active = false
	clear_registered_labels(allow_natives)
	if release_style == true then
		release_custom_pin_style()
	end
	if had_blips and reason ~= nil then
		log_info("cleared lodging map blips (" .. reason .. ")")
	end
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

	for idx, spot in ipairs(spots) do
		local label_hash = LABEL_HASH_BASE + idx
		local name_buf = buffer.create(#spot.name + 1)
		buffer.writestring(name_buf, 0, spot.name)
		safe_call("VISE::_SET_TEXT_LABEL", "u32,buf->b", label_hash, name_buf)
		table.insert(registered_label_hashes, label_hash)

		local ok_add, h_raw = safe_call("MAP::BLIP_ADD_FOR_COORDS", "u32,v3->i32", style_hash, spot.x, spot.y, spot.z)
		if ok_add and is_finite_number(h_raw) and math.floor(h_raw :: number) ~= 0 then
			local h = math.floor(h_raw :: number)
			if not use_native_pin then
				safe_call("MAP::SET_BLIP_SPRITE", "i32,u32,b->", h, BLIP_AMBIENT_BED, false)
				safe_call("MAP::_BLIP_OVERRIDE_COLOUR", "i32,b,u32->b", h, true, COLOR_WHITE)
			end
			safe_call("MAP::_BLIP_SET_TEXT_BY_HASH", "i32,u32->", h, label_hash)
			table.insert(active_blip_handles, h)
			created += 1
		end
	end

	if created > 0 then
		blips_active = true
		next_blip_retry_sec = 0.0
		log_info(string.format("created %d lodging map blips (native_pin=%s)", created, tostring(use_native_pin)))
	else
		clear_registered_labels(true)
		next_blip_retry_sec = elapsed_sec + 1.0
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

local function revoke_fade_safe(allow_natives: boolean)
	if fade_initiated then
		fade_initiated = false
		if allow_natives then
			safe_call("CAMERA::_REVOKE_SCREEN_FADE_OUT", "u32,i32,i32->", FADE_TOKEN, 0, 0)
			fade_pending_revoke = true
			fade_revoke_deadline_sec = elapsed_sec + FADE_REVOKE_WATCHDOG_SEC
		else
			fade_pending_revoke = false
			fade_revoke_deadline_sec = 0.0
		end
	end
end

local function is_screen_still_faded(): boolean
	local ok_fi, faded_in = safe_call("CAMERA::IS_SCREEN_FADED_IN", "->b")
	local ok_fo, faded_out = safe_call("CAMERA::IS_SCREEN_FADED_OUT", "->b")
	local ok_fgo, fading_out = safe_call("CAMERA::IS_SCREEN_FADING_OUT", "->b")
	if ok_fgo and fading_out == true then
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
	if not fade_pending_revoke then
		return
	end
	if is_screen_still_faded() then
		safe_call("CAMERA::_REVOKE_SCREEN_FADE_OUT", "u32,i32,i32->", FADE_TOKEN, 0, 0)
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
	if was_sleeping and reason ~= nil then
		log_info("sleep aborted (" .. reason .. "); screen fade revoked cleanly")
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

local function is_ped_indoors_or_near_lodging(ped: string): boolean
	local ok_int, int_raw = safe_call("INTERIOR::GET_INTERIOR_FROM_ENTITY", "h->i32", ped)
	if ok_int and is_finite_number(int_raw) and math.floor(int_raw :: number) ~= 0 then
		return true
	end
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
	-- outdoor cutscene/mission time skips without any sleep recovery signal.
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
		if clock_jump_delta ~= nil or tired_cleared or stamina_boosted then
			local near_sleep_loc = is_ped_indoors_or_near_lodging(ped)

			-- Signal A: >=3h clock jump while indoors/near safehouse, OR paired with tiredness/stamina recovery.
			if clock_jump_delta ~= nil and (near_sleep_loc or tired_cleared or stamina_boosted) then
				detected_reason = string.format("clock_jump=+%dmin", clock_jump_delta :: number)
			elseif tired_cleared then
				-- Signal B: vanilla sleep tiredness recovery edge (0.50 -> 1.00) on foot.
				detected_reason = string.format("tired_cleared=%.2f->%.2f", prev_stamina_recharge :: number, cur_rech :: number)
			elseif stamina_boosted and near_sleep_loc then
				-- Signal C: vanilla bed temporary stamina capacity boost strictly indoors / near safehouse.
				detected_reason = string.format("stamina_boost=%.1f->%.1f", prev_max_stamina :: number, cur_max_stam :: number)
			end
		end

		if detected_reason ~= nil then
			car_nap_streak = 0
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
										best_bed_d2 = d2
										bed_x, bed_y, bed_z, bed_name = ox :: number, oy :: number, oz :: number, b_lbl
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
		local dx = px - spot.x
		local dy = py - spot.y
		local dz = math.abs(pz - spot.z)
		local d2 = math.sqrt(dx * dx + dy * dy)
		if d2 <= spot.radius and dz <= 5.5 and d2 < best_dist then
			best = spot
			best_dist = d2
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
	local bx: number?, by: number?, bz: number?, bed_name: string? = nil, nil, nil, nil
	local cx: number?, cy: number?, cz: number?, couch_name: string? = nil, nil, nil, nil
	if poi ~= nil or motel_zone ~= nil or interior_id ~= 0 then
		bx, by, bz, bed_name, cx, cy, cz, couch_name = find_nearby_bed_or_couch(px, py, pz, interior_id)
	end

	-- 2a. Lodging POI (motel/hotel/inn/safehouse) — prefers bed anchor inside room, falls back to doorway/lobby.
	if poi ~= nil then
		local spot = poi :: LodgingSpot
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
	local ok_p, pflags = safe_call("MISC::_GET_PAUSE_STATE_FLAGS", "->u32")
	if ok_p and is_finite_number(pflags) and math.floor(pflags :: number) ~= 0 then
		return true
	end
	local ok_ctl, ctl_on = safe_call("PLAYER::IS_PLAYER_CONTROL_ON", "i32->b", player_idx)
	if ok_ctl and ctl_on == false then
		return true
	end
	local ok_ph1, ph_act = safe_call("MOBILE::_IS_PED_MOBILE_PHONE_ACTIVE", "h->b", ped)
	if ok_ph1 and ph_act == true then
		return true
	end
	local ok_ph2, ph_tsk = safe_call("PED::IS_PED_RUNNING_MOBILE_PHONE_TASK", "h->b", ped)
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
	local no_input = not has_vehicle_drive_input()

	if not ok_ex or v_ex ~= true or (ok_dead and v_dead == true)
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
			prompt_text = string.format("Sleep in Camper (%dh)", SLEEP_HOURS),
			priority = 155,
			fee = 0,
			hours = SLEEP_HOURS,
			grant_stamina_buff = true,
			resets_car_nap_streak = true,
			is_car_nap = false,
			x = px_r :: number,
			y = py_r :: number,
			z = (pz_r :: number) + 0.45,
			source = "camper:" .. tostring(camper_name),
		}
	else
		current_option = {
			id = "car_nap",
			label = "Parked Car Nap",
			prompt_text = string.format("Nap in Car (%dh)", CAR_NAP_HOURS),
			priority = 140,
			fee = 0,
			hours = CAR_NAP_HOURS,
			grant_stamina_buff = false,
			resets_car_nap_streak = false,
			is_car_nap = true,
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

local function apply_sleep_effects(ped: string, player_idx: number, opt: SleepOption)
	-- Deduct motel/hotel fee strictly on completion (fail-closed cash check & return-value verification).
	if opt.fee > 0 then
		local ok_bal, balance = get_cash_balance(ped)
		if not ok_bal or balance < opt.fee then
			log_warn(string.format("skipped %s fee deduction ($%d available < $%d)", opt.label, balance, opt.fee))
			return
		end
		local ok_add, after_raw = safe_call("VISE::_ADD_CASH", "u32,i64->i64", PATHSET_PLAYER_CURRENCY, -opt.fee)
		if not ok_add or not is_finite_number(after_raw) then
			log_warn(string.format("cash deduction failed at %s; skipping sleep", opt.label))
			return
		end
		local after = math.floor(after_raw :: number)
		if (balance - after) < opt.fee then
			log_warn(string.format("cash balance did not decrease by $%d at %s (before=$%d after=$%d); skipping sleep", opt.fee, opt.label, balance, after))
			return
		end
	end

	-- Advance in-game clock by opt.hours while suppressing vanilla-sleep self-detection.
	ignore_clock_jump_until_sec = elapsed_sec + 2.0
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
	local ok_ha, ha = safe_call("CLOCK::GET_CLOCK_HOURS", "->i32")
	local ok_ma, ma = safe_call("CLOCK::GET_CLOCK_MINUTES", "->i32")
	if ok_ha and ok_ma and is_finite_number(ha) and is_finite_number(ma) then
		prev_clock_min = (math.floor(ha :: number) % 24) * 60 + (math.floor(ma :: number) % 60)
		prev_clock_sec = elapsed_sec
	end

	log_info(string.format("slept +%dh at %s (fee=$%d, stamina_buff=%s, car_nap_streak=%d)",
		opt.hours, opt.label, opt.fee, tostring(opt.grant_stamina_buff), car_nap_streak))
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
	sleep_stage = "fade_out"
	stage_started_sec = elapsed_sec
	fade_initiated = true
	fade_pending_revoke = false
	fade_revoke_deadline_sec = 0.0
	safe_call("CAMERA::_INITIATE_SCREEN_FADE_OUT", "u32,i32,i32,i32,i32,b,i32,i32->", FADE_TOKEN, 0, 0, 0, 0, true, 0, 0)
end

local function step_sleep_machine(ped: string, player_idx: number)
	local stage_elapsed = elapsed_sec - stage_started_sec

	if sleep_stage == "fade_out" then
		local ok_fo, faded_out = safe_call("CAMERA::IS_SCREEN_FADED_OUT", "->b")
		local min_done = stage_elapsed >= FADE_OUT_MIN_SEC
		local ready = (min_done and ok_fo and faded_out == true) or (stage_elapsed >= FADE_OUT_TIMEOUT_SEC)
		if ready then
			local opt = pending_sleep
			if opt ~= nil then
				local ok_apply, err = pcall(apply_sleep_effects, ped, player_idx, opt :: SleepOption)
				if not ok_apply then
					log_warn("sleep apply failed: " .. tostring(err))
				end
			end
			pending_sleep = nil
			sleep_stage = "fade_in"
			stage_started_sec = elapsed_sec
			revoke_fade_safe(true)
		end
		return
	end

	if sleep_stage == "fade_in" then
		if not is_screen_still_faded() then
			fade_pending_revoke = false
			fade_revoke_deadline_sec = 0.0
			sleep_stage = "idle"
		elseif stage_elapsed >= FADE_IN_TIMEOUT_SEC then
			sleep_stage = "idle"
		end
	end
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
			return sleep_stage == "idle" and not fade_pending_revoke and current_option ~= nil
		end,
		on_press = function()
			if sleep_stage == "idle" and current_option ~= nil and tracked_ped ~= nil then
				begin_sleep(current_option :: SleepOption, tracked_ped :: string)
			end
		end,
	})
end

local function tick_prompt_hub(step_dt: number)
	local want_prompt = sleep_stage == "idle" and current_option ~= nil
	if want_prompt or prompt_was_active or prompt_handle ~= nil then
		if want_prompt then
			register_prompt_once()
		end
		if prompt_handle ~= nil then
			if want_prompt and current_option ~= nil then
				local o = current_option :: SleepOption
				prompt_handle:set_pos(o.x, o.y, o.z)
				prompt_handle:set_priority(o.priority)
				prompt_handle:set_text(o.prompt_text)
				prompt_handle:set_enabled(true)
			else
				prompt_handle:set_enabled(false)
			end
			PromptHub.tick(step_dt)
		end
		prompt_was_active = want_prompt
	end
end

local function reset_transient_state(reason: string?, allow_natives: boolean, clear_observer: boolean)
	abort_sleep(reason, allow_natives)
	current_option = nil
	tracked_veh = nil
	veh_stationary_sec = 0.0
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
	elapsed_sec += step_dt

	-- Hard safety gates: never sleep, keep motel doors unlocked, or leave blips active during
	-- loading screens, player switches, cutscenes, or missions.
	local ok_load, loading = safe_call("DLC::GET_IS_LOADING_SCREEN_ACTIVE", "->b")
	if not ok_load or loading == true then
		reset_transient_state("loading", false, true)
		pending_partner_sync_for = nil
		partner_sync_settle_char = 0
		car_nap_streak = 0
		restore_all_motel_doors("loading", false)
		teardown_lodging_blips("loading", false, false)
		tick_prompt_hub(step_dt)
		return
	end

	step_fade_revoke_watchdog()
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

	-- Valid freeroam session: create 31 Pause Map lodging pins once.
	ensure_lodging_blips()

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
	local ok_dead, dead = safe_call("ENTITY::IS_ENTITY_DEAD", "h->b", ped)
	local ok_dd, dd = safe_call("PED::IS_PED_DEAD_OR_DYING", "h->b", ped)
	if not ok_ex or exists ~= true or not ok_vis or visible ~= true or (ok_dead and dead == true) or (ok_dd and dd == true) then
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
	reset_transient_state(reason or "unload", allow_natives, true)
	restore_all_motel_doors(reason or "unload", allow_natives)
	teardown_lodging_blips(reason or "unload", allow_natives, true)
	pending_partner_sync_for = nil
	partner_sync_settle_char = 0
	fade_pending_revoke = false
	fade_revoke_deadline_sec = 0.0
	if prompt_handle ~= nil then
		pcall(function()
			PromptHub.unregister("motel_sleep:rest")
		end)
		prompt_handle = nil
	end
	prompt_was_active = false
	log_info("unloaded (" .. tostring(reason or "unknown") .. ")")
end)

log_info(string.format(
	"loaded v2.0.0 (motel_fee=$%d, sleep=+%dh, couch=+%dh, car_nap=+%dh/max%d, camper_beds=4, motel_door_unlock=%s, map_blips=%s)",
	MOTEL_FEE_DOLLARS,
	SLEEP_HOURS,
	COUCH_REST_HOURS,
	CAR_NAP_HOURS,
	CAR_NAP_MAX_STREAK,
	tostring(ENABLE_MOTEL_DOOR_UNLOCK),
	tostring(ENABLE_LODGING_MAP_BLIPS)
))
