-- world_seating.luau -- Immersive world seating on chairs, benches, sofas, stools & beach loungers
-- Runtime-only VISE Luau mod (no save-file writes, zero new hotkeys, uses PromptHub + native controls).
--
-- Features:
-- - Expands GTA VI 1.0.2.1 seating to verified prop_am_* cafe/patio chairs (including Spot #8/#9
--   prop_am_chair_modern_06a 0xECE115F11DD540F5), armchairs, barstools, benches, sofas, haybales,
--   and beach loungers using TASK::TASK_START_SCENARIO_AT_POSITION (heading strictly in radians).
-- - Multi-layer validation:
--   1. Entity uprightness >= 0.85 (rejects knocked-over/tilted/upside-down furniture).
--   2. Excludes mission-owned entities (IS_ENTITY_A_MISSION_ENTITY) & attached/light proxies.
--   3. Skips props with native vanilla scenario points (_GET_SCENARIO_POINT_ARRAY_FROM_ENTITY,
--      zeroing scen_arr_buf before/after every call to prevent stale GC pointer UAF) or when
--      player is already using a vanilla scenario.
--   4. Unoccupied seat check via temporary sphere volume scan (ENTITY_TYPE_PED) & seat proximity.
--   5. Torso/chest SHAPETEST LOS clearance check so seats buried in walls/pillars are skipped cleanly
--      while chairs tucked up to dining tables remain usable.
-- - Partner Auto-Sit: when sitting down, seats PLAYER::_GET_PARTNER_PED() on the opposite half of a
--   2-seat bench/sofa or the nearest free eligible chair/lounger within 3.5 m.
-- - Coordinates cleanly with motel_sleep.luau via `vise.events` `"world_seating:state"` and PromptHub.
-- - Full cleanup on movement/jump/cancel, combat/damage/wanted, mission/cutscene, vehicle, switch, or unload.

local PromptHub = require("prompt_hub")

local LOG_PREFIX = "[world_seating] "

local VOL_SPHERE_HASH = 0xE63A0D71 -- joaat("volSphere")
local ENTITY_TYPE_PED = 1
local ENTITY_TYPE_OBJECT = 3

local NULL_U64 = "0x0000000000000000"
local ZERO_HANDLE = string.rep("\0", 16)

-- ============================================================================
-- Configuration (tune any knob below; zero new hotkeys)
-- ============================================================================
local SCAN_INTERVAL_SEC = 0.29
local SCAN_RADIUS_M = 5.0
local PROMPT_RANGE_M = 2.25
local PARTNER_MAX_APPROACH_DIST_M = 12.0
local PARTNER_MAX_STRAND_DIST_M = 16.0
local PARTNER_NEARBY_SEAT_MAX_DIST_M = 3.50
local OCCUPIED_SEAT_RADIUS_M = 0.72
local MIN_UPRIGHT_VALUE = 0.85
local SIT_EXIT_GRACE_SEC = 0.55
local SCENARIO_LOST_TIMEOUT_SEC = 1.50
local MAX_APPROACH_SPEED_MPS = 4.25
local MAX_SCAN_ITEMS = 96
local ERROR_LOG_COOLDOWN_SEC = 10.0
local STICK_DEADZONE = 0.35

local LOS_CLEARANCE_ENABLED = true
local LOS_FLAGS = 17 -- SCRIPT_INCLUDE_MOVER (1) | SCRIPT_INCLUDE_OBJECT (16)
local LOS_OPTIONS = 4  -- SCRIPT_SHAPETEST_OPTION_IGNORE_NO_COLLISION
local PARTNER_AUTO_SIT = true

-- Player attachments & global engine tracking/light proxies from docs/spot-captures-analysis.md.
local EXCLUDED_MODELS: { [string]: boolean } = {
	["0XC6FA8AA85ABC6724"] = true, -- global engine tracking proxy -- vise-validate: model-hash
	["0XB45FB232B3560102"] = true, -- internal engine light/helper proxy -- vise-validate: model-hash
	["0XFD8826F9926DCB1C"] = true, -- generic light emitter proxy -- vise-validate: model-hash
	["0X2DF6DCC030BA4177"] = true, -- player-attached prop (all spots) -- vise-validate: model-hash
	["0X1B97E07448C99A4D"] = true, -- player-attached prop (#10-#15) -- vise-validate: model-hash
	["0X8D28A90E1DA5D260"] = true, -- player-attached prop (#10-#15) -- vise-validate: model-hash
	["0XAF1C624C4834319E"] = true, -- Lucia-attached prop (#13) -- vise-validate: model-hash
	["0X47EB11BF1CAE33B6"] = true, -- Lucia-attached prop (IS_ENTITY_ATTACHED=1, Marbles #13-#15) -- vise-validate: model-hash
}

type KindSpec = {
	scenario: string,
	partner_scenario: string?,
	prompt: string,
	seats_x: { number },
	seat_y: number,
	seat_z: number,
	yaw_offset: number,
	nap_eligible: boolean,
	enter_anim: boolean?,
	teleport_seat: boolean?,
}

-- RAGE furniture local +Y aligns with heading (behind the sitter on standard chairs);
-- Spots #8/#9 patio captures prove seated facing = prop_heading + math.pi (local -Y).
local KIND_SPECS: { [string]: KindSpec } = {
	chair = {
		scenario = "sit_chair",
		prompt = "Sit",
		seats_x = { 0.0 },
		seat_y = -0.04,
		seat_z = 0.48,
		yaw_offset = math.pi,
		nap_eligible = true,
	},
	armchair = {
		scenario = "sit_armchair",
		prompt = "Sit",
		seats_x = { 0.0 },
		seat_y = -0.06,
		seat_z = 0.46,
		yaw_offset = math.pi,
		nap_eligible = true,
	},
	stool = {
		scenario = "sit_barstool",
		prompt = "Sit",
		seats_x = { 0.0 },
		seat_y = 0.0,
		seat_z = 0.68,
		yaw_offset = math.pi,
		nap_eligible = false,
	},
	bench = {
		scenario = "sit_bench",
		prompt = "Sit",
		seats_x = { -0.45, 0.45 },
		seat_y = -0.05,
		seat_z = 0.46,
		yaw_offset = math.pi,
		nap_eligible = true,
	},
	sofa = {
		scenario = "sit_sofa_leftside",
		partner_scenario = "sit_sofa_rightside",
		prompt = "Sit",
		seats_x = { -0.48, 0.48 },
		seat_y = -0.08,
		seat_z = 0.46,
		yaw_offset = math.pi,
		nap_eligible = true,
	},
	lounger = {
		scenario = "lying_beachchair_sunbathe",
		prompt = "Lie down",
		seats_x = { 0.0 },
		seat_y = -0.10,
		seat_z = 0.42,
		yaw_offset = math.pi,
		nap_eligible = true,
	},
	lounger_flat = {
		scenario = "lying_beachchair_flat_sunbathe_faceup",
		prompt = "Lie down",
		seats_x = { 0.0 },
		seat_y = -0.05,
		seat_z = 0.36,
		yaw_offset = math.pi,
		nap_eligible = true,
	},
	booth = {
		scenario = "sit_bench",
		prompt = "Sit",
		seats_x = { 0.0 },
		seat_y = 0.0,
		seat_z = 0.48,
		yaw_offset = 0.0,
		nap_eligible = false,
		enter_anim = false,
		teleport_seat = true,
	},
}

-- Verified MLO-baked static interior booths (not runtime prop entities) keyed strictly by
-- room_key + calibrated floor_z and seat coordinates/headings (zero false triggers elsewhere).
-- Marbles fast-food diner: interior_name_hash=0x87604F9A30CFC0A2, room_key=0x5A566661, floor_z=10.065.
-- All 8 Marbles booths (North wall n1..n4, South wall s1..s2, Center-south island c1..c2) are
-- East-West double-sided red vinyl booths with two facing benches across each table (±0.72 m along
-- wall axis 265.3 deg / 85.3 deg), paired for face-to-face Partner Auto-Sit.
type BoothSeatDef = {
	x: number,
	y: number,
	hdg_deg: number,
	slot_id: number,
}
type KnownBoothSpot = {
	id: string,
	room_key: number,
	floor_z: number,
	cx: number,
	cy: number,
	seats: { BoothSeatDef },
}

local MARBLES_ROOM_KEY = 0x5A566661
local KNOWN_BOOTH_SPOTS: { KnownBoothSpot } = {
	-- North wall red vinyl booths (table centers verified via overhead lamp 0XCF5549D4942AFFCA + tabletop trays)
	{
		id = "marbles_booth_n1", -- Spot #13
		room_key = MARBLES_ROOM_KEY,
		floor_z = 10.065,
		cx = -4415.656,
		cy = 248.410,
		seats = {
			{ x = -4416.38, y = 248.32, hdg_deg = 265.3, slot_id = -0.72 },
			{ x = -4414.95, y = 248.20, hdg_deg = 85.3, slot_id = 0.72 },
		},
	},
	{
		id = "marbles_booth_n2", -- Spot #14
		room_key = MARBLES_ROOM_KEY,
		floor_z = 10.065,
		cx = -4413.468,
		cy = 248.230,
		seats = {
			{ x = -4414.19, y = 248.14, hdg_deg = 265.3, slot_id = -0.72 },
			{ x = -4412.76, y = 248.02, hdg_deg = 85.3, slot_id = 0.72 },
		},
	},
	{
		id = "marbles_booth_n3",
		room_key = MARBLES_ROOM_KEY,
		floor_z = 10.065,
		cx = -4411.260,
		cy = 248.048,
		seats = {
			{ x = -4411.98, y = 247.96, hdg_deg = 265.3, slot_id = -0.72 },
			{ x = -4410.55, y = 247.84, hdg_deg = 85.3, slot_id = 0.72 },
		},
	},
	{
		id = "marbles_booth_n4",
		room_key = MARBLES_ROOM_KEY,
		floor_z = 10.065,
		cx = -4409.066,
		cy = 247.868,
		seats = {
			{ x = -4409.79, y = 247.78, hdg_deg = 265.3, slot_id = -0.72 },
			{ x = -4408.36, y = 247.66, hdg_deg = 85.3, slot_id = 0.72 },
		},
	},
	-- South wall red vinyl booths (table centers verified via overhead pendant 0X0C686280B006F6B0)
	{
		id = "marbles_booth_s1",
		room_key = MARBLES_ROOM_KEY,
		floor_z = 10.065,
		cx = -4412.349,
		cy = 234.794,
		seats = {
			{ x = -4413.05, y = 235.00, hdg_deg = 265.3, slot_id = -0.72 },
			{ x = -4411.62, y = 234.88, hdg_deg = 85.3, slot_id = 0.72 },
		},
	},
	{
		id = "marbles_booth_s2",
		room_key = MARBLES_ROOM_KEY,
		floor_z = 10.065,
		cx = -4410.155,
		cy = 234.613,
		seats = {
			{ x = -4410.86, y = 234.82, hdg_deg = 265.3, slot_id = -0.72 },
			{ x = -4409.43, y = 234.70, hdg_deg = 85.3, slot_id = 0.72 },
		},
	},
	-- Center-south island red vinyl booths backed by blue divider wall (Spot #15 & sibling)
	{
		id = "marbles_booth_c1", -- Spot #15
		room_key = MARBLES_ROOM_KEY,
		floor_z = 10.065,
		cx = -4415.750,
		cy = 243.350,
		seats = {
			{ x = -4416.47, y = 243.26, hdg_deg = 265.3, slot_id = -0.72 },
			{ x = -4415.04, y = 243.14, hdg_deg = 85.3, slot_id = 0.72 },
		},
	},
	{
		id = "marbles_booth_c2",
		room_key = MARBLES_ROOM_KEY,
		floor_z = 10.065,
		cx = -4413.550,
		cy = 243.170,
		seats = {
			{ x = -4414.27, y = 243.08, hdg_deg = 265.3, slot_id = -0.72 },
			{ x = -4412.84, y = 242.96, hdg_deg = 85.3, slot_id = 0.72 },
		},
	},
}

type PropDef = {
	kind: string,
	name: string,
}

-- Verified GTA VI 1.0.2.1 seating prop catalog (MM3-64 uppercase hashes matching ENTITY::GET_ENTITY_MODEL).
local SEATING_PROPS: { [string]: PropDef } = {
	-- CHAIR (98: includes round 0.45m ottoman/pouf prop_am_lounger_11a)
	["0XE8E9E5FBF269DE0D"] = { kind = "chair", name = "prop_am_lounger_11a" }, -- vise-validate: model-hash
	["0X784B7401DA65EE89"] = { kind = "chair", name = "prop_am_chair_camping_01a" }, -- vise-validate: model-hash
	["0XA604541FA89CA35B"] = { kind = "chair", name = "prop_am_chair_camping_02a" }, -- vise-validate: model-hash
	["0XACF4F551840B057C"] = { kind = "chair", name = "prop_am_chair_canvas_01a" }, -- vise-validate: model-hash
	["0XEE7FF3852613192F"] = { kind = "chair", name = "prop_am_chair_dated_01a" }, -- vise-validate: model-hash
	["0X94DE6B9C9C31BE95"] = { kind = "chair", name = "prop_am_chair_dated_01b" }, -- vise-validate: model-hash
	["0X92F33241F1FD3F78"] = { kind = "chair", name = "prop_am_chair_dated_02b" }, -- vise-validate: model-hash
	["0X5392370CACE4E44B"] = { kind = "chair", name = "prop_am_chair_deck_01a" }, -- vise-validate: model-hash
	["0XEDF0F24D868DB247"] = { kind = "chair", name = "prop_am_chair_fold_01a" }, -- vise-validate: model-hash
	["0X1249C5D20C0E7757"] = { kind = "chair", name = "prop_am_chair_leather_02a" }, -- vise-validate: model-hash
	["0X762B8D8803F9708D"] = { kind = "chair", name = "prop_am_chair_lifeguard_01a" }, -- vise-validate: model-hash
	["0XB16600EBC112C0A5"] = { kind = "chair", name = "prop_am_chair_metal_01a" }, -- vise-validate: model-hash
	["0X832CA6C6003A905D"] = { kind = "chair", name = "prop_am_chair_metal_01b" }, -- vise-validate: model-hash
	["0X3BC99FE52C65A648"] = { kind = "chair", name = "prop_am_chair_metal_01c" }, -- vise-validate: model-hash
	["0XC1259A2E2C076911"] = { kind = "chair", name = "prop_am_chair_metal_02a" }, -- vise-validate: model-hash
	["0X45B9E468075F2C92"] = { kind = "chair", name = "prop_am_chair_metal_02b" }, -- vise-validate: model-hash
	["0XEBD742783CD8EEFF"] = { kind = "chair", name = "prop_am_chair_metal_03a" }, -- vise-validate: model-hash
	["0XF4082DE52D0170AB"] = { kind = "chair", name = "prop_am_chair_metal_04a" }, -- vise-validate: model-hash
	["0X66CE367EBAA2F765"] = { kind = "chair", name = "prop_am_chair_metal_06a" }, -- vise-validate: model-hash
	["0X2474B80F73B52993"] = { kind = "chair", name = "prop_am_chair_metal_08a" }, -- vise-validate: model-hash
	["0X61B308235CA32B37"] = { kind = "chair", name = "prop_am_chair_metal_09a" }, -- vise-validate: model-hash
	["0XB51AE26BF7C85D68"] = { kind = "chair", name = "prop_am_chair_metal_09b" }, -- vise-validate: model-hash
	["0XD97B587789D65FAA"] = { kind = "chair", name = "prop_am_chair_metal_11a" }, -- vise-validate: model-hash
	["0X44BD6F75E26F9455"] = { kind = "chair", name = "prop_am_chair_metal_12a" }, -- vise-validate: model-hash
	["0XF9AE3D4921B9354B"] = { kind = "chair", name = "prop_am_chair_metal_13a" }, -- vise-validate: model-hash
	["0X336E94FA3EB2AAE6"] = { kind = "chair", name = "prop_am_chair_metal_15a" }, -- vise-validate: model-hash
	["0X499FF95D0BDD7192"] = { kind = "chair", name = "prop_am_chair_metal_15b" }, -- vise-validate: model-hash
	["0XD61C9C14D07F9F24"] = { kind = "chair", name = "prop_am_chair_metal_18a" }, -- vise-validate: model-hash
	["0X271B398FC532097B"] = { kind = "chair", name = "prop_am_chair_metalpatio_01a" }, -- vise-validate: model-hash
	["0X83C27E761D543041"] = { kind = "chair", name = "prop_am_chair_modern_01a" }, -- vise-validate: model-hash
	["0X1621F41D3C33BA30"] = { kind = "chair", name = "prop_am_chair_modern_04a" }, -- vise-validate: model-hash
	["0X1882BA4B353F75D6"] = { kind = "chair", name = "prop_am_chair_modern_05a" }, -- vise-validate: model-hash
	["0XECE115F11DD540F5"] = { kind = "chair", name = "prop_am_chair_modern_06a" }, -- vise-validate: model-hash
	["0X65181B806E6142AA"] = { kind = "chair", name = "prop_am_chair_modern_07a" }, -- vise-validate: model-hash
	["0X015C17E8FA265083"] = { kind = "chair", name = "prop_am_chair_modern_09a" }, -- vise-validate: model-hash
	["0XEADBAF45856B143B"] = { kind = "chair", name = "prop_am_chair_modern_14a" }, -- vise-validate: model-hash
	["0XA0E3E37E8B6D8ECA"] = { kind = "chair", name = "prop_am_chair_modern_14b" }, -- vise-validate: model-hash
	["0XC48B29EA9836B0A1"] = { kind = "chair", name = "prop_am_chair_modern_21a" }, -- vise-validate: model-hash
	["0X0F84DAA677EE9D8A"] = { kind = "chair", name = "prop_am_chair_modern_30a" }, -- vise-validate: model-hash
	["0XFC2F919068BC8D7D"] = { kind = "chair", name = "prop_am_chair_modern_33a" }, -- vise-validate: model-hash
	["0XE5D8D044CDFF1210"] = { kind = "chair", name = "prop_am_chair_modern_41a" }, -- vise-validate: model-hash
	["0X820E90A33A62377F"] = { kind = "chair", name = "prop_am_chair_modern_41b" }, -- vise-validate: model-hash
	["0XDB92490E41755F81"] = { kind = "chair", name = "prop_am_chair_office_01a" }, -- vise-validate: model-hash
	["0XAB4C9D044B9086C2"] = { kind = "chair", name = "prop_am_chair_office_01b" }, -- vise-validate: model-hash
	["0X47904E49B06128C6"] = { kind = "chair", name = "prop_am_chair_office_03a" }, -- vise-validate: model-hash
	["0X9C964090313290C2"] = { kind = "chair", name = "prop_am_chair_office_04a" }, -- vise-validate: model-hash
	["0X55A70FA12F3D5690"] = { kind = "chair", name = "prop_am_chair_office_06a" }, -- vise-validate: model-hash
	["0XA1955522CD239128"] = { kind = "chair", name = "prop_am_chair_office_07a" }, -- vise-validate: model-hash
	["0X5328EAF07AB4BB9E"] = { kind = "chair", name = "prop_am_chair_office_08a" }, -- vise-validate: model-hash
	["0XAF392975F3D852E5"] = { kind = "chair", name = "prop_am_chair_office_09a" }, -- vise-validate: model-hash
	["0X0A55468ACF51A8CC"] = { kind = "chair", name = "prop_am_chair_office_sn42_01a" }, -- vise-validate: model-hash
	["0X1C77296938EBA2B6"] = { kind = "chair", name = "prop_am_chair_ornate_01a" }, -- vise-validate: model-hash
	["0XA99782F37054729C"] = { kind = "chair", name = "prop_am_chair_ornate_01b" }, -- vise-validate: model-hash
	["0XD4683FF270FE3574"] = { kind = "chair", name = "prop_am_chair_plastic_01a" }, -- vise-validate: model-hash
	["0X91F043F319FD40D7"] = { kind = "chair", name = "prop_am_chair_plastic_01b" }, -- vise-validate: model-hash
	["0X41AD7ABCEB5703BE"] = { kind = "chair", name = "prop_am_chair_plastic_02a" }, -- vise-validate: model-hash
	["0X80ED13DEDB97E2A2"] = { kind = "chair", name = "prop_am_chair_plastic_03a" }, -- vise-validate: model-hash
	["0XE5575D3F63EA8D2C"] = { kind = "chair", name = "prop_am_chair_plastic_03b" }, -- vise-validate: model-hash
	["0X869FFE575E885A82"] = { kind = "chair", name = "prop_am_chair_plastic_04a" }, -- vise-validate: model-hash
	["0X40F101A9FC4D0A11"] = { kind = "chair", name = "prop_am_chair_plastic_04b" }, -- vise-validate: model-hash
	["0XC3414B89D1D7E87F"] = { kind = "chair", name = "prop_am_chair_plastic_05a" }, -- vise-validate: model-hash
	["0X808B5BF6F05F5416"] = { kind = "chair", name = "prop_am_chair_plastic_06a" }, -- vise-validate: model-hash
	["0XDBA27A4B8A6B86BE"] = { kind = "chair", name = "prop_am_chair_plastic_06b" }, -- vise-validate: model-hash
	["0XD1394CEE52E32661"] = { kind = "chair", name = "prop_am_chair_plastic_07a" }, -- vise-validate: model-hash
	["0XCD7991AE66B237ED"] = { kind = "chair", name = "prop_am_chair_plastic_08a" }, -- vise-validate: model-hash
	["0XF1AC07579F54A213"] = { kind = "chair", name = "prop_am_chair_rocking_01a" }, -- vise-validate: model-hash
	["0X2AA6EE9A1460CA3F"] = { kind = "chair", name = "prop_am_chair_wicker_01a" }, -- vise-validate: model-hash
	["0XDAF3A1137BD4F24A"] = { kind = "chair", name = "prop_am_chair_wicker_01b" }, -- vise-validate: model-hash
	["0X535AED4D1C792D47"] = { kind = "chair", name = "prop_am_chair_wicker_02a" }, -- vise-validate: model-hash
	["0XD7BD4D3FF7298875"] = { kind = "chair", name = "prop_am_chair_wicker_02b" }, -- vise-validate: model-hash
	["0X119FE56DB1E35DD0"] = { kind = "chair", name = "prop_am_chair_wicker_02c" }, -- vise-validate: model-hash
	["0X199EC5C844E6AFF4"] = { kind = "chair", name = "prop_am_chair_wicker_03a" }, -- vise-validate: model-hash
	["0XB70F51BE68AA2FF3"] = { kind = "chair", name = "prop_am_chair_wicker_04a" }, -- vise-validate: model-hash
	["0X97F2048290A0B1AF"] = { kind = "chair", name = "prop_am_chair_wicker_05b" }, -- vise-validate: model-hash
	["0XFBF91720C56CA5FE"] = { kind = "chair", name = "prop_am_chair_wicker_05c" }, -- vise-validate: model-hash
	["0X39A33D9680E1ACBC"] = { kind = "chair", name = "prop_am_chair_wicker_06a" }, -- vise-validate: model-hash
	["0X3C123A0AC8227A96"] = { kind = "chair", name = "prop_am_chair_wicker_08a" }, -- vise-validate: model-hash
	["0XAC2A5F10E8DE2251"] = { kind = "chair", name = "prop_am_chair_wicker_08b" }, -- vise-validate: model-hash
	["0X665AD7BF2257F4C8"] = { kind = "chair", name = "prop_am_chair_wicker_09a" }, -- vise-validate: model-hash
	["0X955FB19AF4A21EDB"] = { kind = "chair", name = "prop_am_chair_wood_01a" }, -- vise-validate: model-hash
	["0XAAB3E7984DE67492"] = { kind = "chair", name = "prop_am_chair_wood_02a" }, -- vise-validate: model-hash
	["0X5E2A8DC7DF006CB8"] = { kind = "chair", name = "prop_am_chair_wood_03a" }, -- vise-validate: model-hash
	["0XF543C0376CA45B6F"] = { kind = "chair", name = "prop_am_chair_wood_04a" }, -- vise-validate: model-hash
	["0X5E7BB4ADEA05EE17"] = { kind = "chair", name = "prop_am_chair_wood_04b" }, -- vise-validate: model-hash
	["0XC45468D9AF0C5D57"] = { kind = "chair", name = "prop_am_chair_wood_06a" }, -- vise-validate: model-hash
	["0X7C46249450A06B57"] = { kind = "chair", name = "prop_am_chair_wood_07a" }, -- vise-validate: model-hash
	["0XC21B240F5A76F1AC"] = { kind = "chair", name = "prop_am_chair_wood_07b" }, -- vise-validate: model-hash
	["0XD211AA72B8ABB1CE"] = { kind = "chair", name = "prop_am_chair_wood_08a" }, -- vise-validate: model-hash
	["0XDDCF54122A8625AD"] = { kind = "chair", name = "prop_am_chair_wood_08b" }, -- vise-validate: model-hash
	["0X513E31B2FB2B43FC"] = { kind = "chair", name = "prop_am_chair_wood_09a" }, -- vise-validate: model-hash
	["0X0087CD56AD360CF1"] = { kind = "chair", name = "prop_am_chair_wood_15b" }, -- vise-validate: model-hash
	["0X7183E66A19132CFB"] = { kind = "chair", name = "prop_am_chair_wood_17a" }, -- vise-validate: model-hash
	["0X76394C4327E44102"] = { kind = "chair", name = "prop_am_chair_wood_18a" }, -- vise-validate: model-hash
	["0X4C6DE926EF25F81E"] = { kind = "chair", name = "prop_am_chair_wood_20a" }, -- vise-validate: model-hash
	["0X04A931B85487A667"] = { kind = "chair", name = "prop_am_chair_wood_21a" }, -- vise-validate: model-hash
	["0XFC7E1CE1A38B34FD"] = { kind = "chair", name = "prop_am_rub_chair_plastic_01a" }, -- vise-validate: model-hash
	["0X3EB68BC61306CC9A"] = { kind = "chair", name = "prop_am_rub_fire_damaged_chair_01a" }, -- vise-validate: model-hash
	["0X9262BD4774D957C9"] = { kind = "chair", name = "prop_am_rub_fire_damaged_chair_02a" }, -- vise-validate: model-hash
	-- ARMCHAIR (10)
	["0X9C2E38A9F2E314AA"] = { kind = "armchair", name = "prop_am_chair_arm_06a" }, -- vise-validate: model-hash
	["0XD797710DDCFE923B"] = { kind = "armchair", name = "prop_am_chair_arm_10a" }, -- vise-validate: model-hash
	["0X280716C1BD5E9986"] = { kind = "armchair", name = "prop_am_chair_arm_11a" }, -- vise-validate: model-hash
	["0X4A6683D2723C3106"] = { kind = "armchair", name = "prop_am_chair_arm_14a" }, -- vise-validate: model-hash
	["0X1AFCD5C005E385E4"] = { kind = "armchair", name = "prop_am_chair_arm_14a_worn" }, -- vise-validate: model-hash
	["0X551475DBF0DC7753"] = { kind = "armchair", name = "prop_am_chair_arm_14b" }, -- vise-validate: model-hash
	["0X1DF2DB458E1CEC1C"] = { kind = "armchair", name = "prop_am_chair_arm_15a" }, -- vise-validate: model-hash
	["0X42AE00093A527899"] = { kind = "armchair", name = "prop_am_chair_arm_19a" }, -- vise-validate: model-hash
	["0X95AA2D884E6429C0"] = { kind = "armchair", name = "prop_am_chair_arm_20a" }, -- vise-validate: model-hash
	["0XCCD4FE9BF9737B25"] = { kind = "armchair", name = "prop_am_rub_chair_arm_01a" }, -- vise-validate: model-hash
	-- STOOL (28)
	["0XD751A2BCF06CAFCA"] = { kind = "stool", name = "prop_am_chair_stool_01a" }, -- vise-validate: model-hash
	["0XCB09D7471B5F7B1D"] = { kind = "stool", name = "prop_am_chair_stool_02a" }, -- vise-validate: model-hash
	["0X76F0CAA2092AD2CE"] = { kind = "stool", name = "prop_am_chair_stool_03a" }, -- vise-validate: model-hash
	["0XF9AA9BA9AFA02A9B"] = { kind = "stool", name = "prop_am_chair_stool_04a" }, -- vise-validate: model-hash
	["0X603D2C3A8A87A4B1"] = { kind = "stool", name = "prop_am_chair_stool_05a" }, -- vise-validate: model-hash
	["0X89E53EDD3F149EAB"] = { kind = "stool", name = "prop_am_chair_stool_06a" }, -- vise-validate: model-hash
	["0X655DF4512E92C0A5"] = { kind = "stool", name = "prop_am_chair_stool_08a" }, -- vise-validate: model-hash
	["0X912DDD5B5C416A2D"] = { kind = "stool", name = "prop_am_chair_stool_10a" }, -- vise-validate: model-hash
	["0X130F531C0ED42538"] = { kind = "stool", name = "prop_am_chair_stool_11a" }, -- vise-validate: model-hash
	["0XDE21E1D251B5D09B"] = { kind = "stool", name = "prop_am_chair_stool_12a" }, -- vise-validate: model-hash
	["0XE4328AE6C7582EB1"] = { kind = "stool", name = "prop_am_chair_stool_14a" }, -- vise-validate: model-hash
	["0X9C619D02C4A25A85"] = { kind = "stool", name = "prop_am_chair_stool_16a" }, -- vise-validate: model-hash
	["0X3F91695AB75CF862"] = { kind = "stool", name = "prop_am_chair_stool_16b" }, -- vise-validate: model-hash
	["0XCFD2538354945BC7"] = { kind = "stool", name = "prop_am_chair_stool_17a" }, -- vise-validate: model-hash
	["0X63B3BBD27446DACC"] = { kind = "stool", name = "prop_am_chair_stool_17b" }, -- vise-validate: model-hash
	["0X3E1FDCA396FDC92B"] = { kind = "stool", name = "prop_am_chair_stool_19a" }, -- vise-validate: model-hash
	["0XCF4C56963FC6A86C"] = { kind = "stool", name = "prop_am_chair_stool_20a" }, -- vise-validate: model-hash
	["0XDDC68CA1028BC43E"] = { kind = "stool", name = "prop_am_chair_stool_22a" }, -- vise-validate: model-hash
	["0XEEC1E7AB8F7B590A"] = { kind = "stool", name = "prop_am_chair_stool_23a" }, -- vise-validate: model-hash
	["0X8F2F4378FBD7A1D3"] = { kind = "stool", name = "prop_am_chair_stool_24a" }, -- vise-validate: model-hash
	["0X9DCB7D3F9E8DDD4E"] = { kind = "stool", name = "prop_am_chair_stool_35a" }, -- vise-validate: model-hash
	["0X756CDF37224685A8"] = { kind = "stool", name = "prop_am_chair_stool_37a" }, -- vise-validate: model-hash
	["0XE31CBAF08328DBE5"] = { kind = "stool", name = "prop_am_chair_stool_38a" }, -- vise-validate: model-hash
	["0XAA2AA4CF67EDF162"] = { kind = "stool", name = "prop_am_chair_stool_42a" }, -- vise-validate: model-hash
	["0X0615665D583ADFBD"] = { kind = "stool", name = "prop_am_chair_stool_44a" }, -- vise-validate: model-hash
	["0X040807492A982E97"] = { kind = "stool", name = "prop_am_chair_stool_48a" }, -- vise-validate: model-hash
	["0XA9A99C67C30D9AC7"] = { kind = "stool", name = "prop_am_chair_stool_49a" }, -- vise-validate: model-hash
	["0X1B3F6FF662E95AC9"] = { kind = "stool", name = "prop_am_stool_shoe_01a" }, -- vise-validate: model-hash
	-- BENCH & HAYBALE (31)
	["0X4492D5E6432E8193"] = { kind = "bench", name = "prop_am_bench_01a" }, -- vise-validate: model-hash
	["0XB4586F04B4DAA923"] = { kind = "bench", name = "prop_am_bench_01b" }, -- vise-validate: model-hash
	["0XCD5710BB7C2C647B"] = { kind = "bench", name = "prop_am_bench_02a" }, -- vise-validate: model-hash
	["0X45F29337C51787E6"] = { kind = "bench", name = "prop_am_bench_03b" }, -- vise-validate: model-hash
	["0XF4E998B760BF0ABF"] = { kind = "bench", name = "prop_am_bench_04a" }, -- vise-validate: model-hash
	["0XE0E80306CE7AB258"] = { kind = "bench", name = "prop_am_bench_05a" }, -- vise-validate: model-hash
	["0X9F48903FEAC8E907"] = { kind = "bench", name = "prop_am_bench_06a" }, -- vise-validate: model-hash
	["0X1A35A2F2C9359BCA"] = { kind = "bench", name = "prop_am_bench_09a" }, -- vise-validate: model-hash
	["0XCEB96AFC8B763B8A"] = { kind = "bench", name = "prop_am_bench_09b" }, -- vise-validate: model-hash
	["0X7E35D004D06E2F86"] = { kind = "bench", name = "prop_am_bench_11a" }, -- vise-validate: model-hash
	["0X3BAF5B377A427877"] = { kind = "bench", name = "prop_am_bench_12a" }, -- vise-validate: model-hash
	["0XDFF31FBF6D2316ED"] = { kind = "bench", name = "prop_am_bench_14a" }, -- vise-validate: model-hash
	["0X2E4D1C24759002AC"] = { kind = "bench", name = "prop_am_bench_15b" }, -- vise-validate: model-hash
	["0X92FC7FC15E803736"] = { kind = "bench", name = "prop_am_bench_21a" }, -- vise-validate: model-hash
	["0X8D0E263663433B19"] = { kind = "bench", name = "prop_am_bench_25b" }, -- vise-validate: model-hash
	["0X5006B73F1BAF1C58"] = { kind = "bench", name = "prop_am_bench_27a" }, -- vise-validate: model-hash
	["0X6F514E0D82A08CA7"] = { kind = "bench", name = "prop_am_bench_28a" }, -- vise-validate: model-hash
	["0X3D425B720FE083F7"] = { kind = "bench", name = "prop_am_bench_31a" }, -- vise-validate: model-hash
	["0X81DA3C3EDE4DE7BB"] = { kind = "bench", name = "prop_am_bench_garden_01a" }, -- vise-validate: model-hash
	["0X1A05BB8F1BF615F7"] = { kind = "bench", name = "prop_am_bench_garden_02a" }, -- vise-validate: model-hash
	["0XC2585A993EAD31A6"] = { kind = "bench", name = "prop_am_bench_int_02b" }, -- vise-validate: model-hash
	["0X6916EE466BEE2185"] = { kind = "bench", name = "prop_am_bench_int_03a" }, -- vise-validate: model-hash
	["0X4D82BF9AF25F6CD1"] = { kind = "bench", name = "prop_am_bench_int_04a" }, -- vise-validate: model-hash
	["0X082489BEFC01B8A1"] = { kind = "bench", name = "prop_am_bench_int_04b" }, -- vise-validate: model-hash
	["0X3FFD8C05577BCACB"] = { kind = "bench", name = "prop_am_bench_wait_03a" }, -- vise-validate: model-hash
	["0X5B7B3A8B4572EFF7"] = { kind = "bench", name = "prop_am_bench_wait_03b" }, -- vise-validate: model-hash
	["0XDF6FFEC09BCB21D0"] = { kind = "bench", name = "prop_am_bench_wood_01b" }, -- vise-validate: model-hash
	["0X39028B2AA3A686B1"] = { kind = "bench", name = "prop_am_bench_wood_03a" }, -- vise-validate: model-hash
	["0X3A1DC83B7D0FD5FA"] = { kind = "bench", name = "prop_am_haybale_seating_01a" }, -- vise-validate: model-hash
	["0XDFD96AC7E376B89E"] = { kind = "bench", name = "prop_am_haybale_seating_02a" }, -- vise-validate: model-hash
	["0X8EAE855692D5E4CB"] = { kind = "bench", name = "prop_am_haybale_seating_03a" }, -- vise-validate: model-hash
	-- LOUNGER (28: 11 verified flat loungers/daybeds + 17 verified raised-backrest loungers;
	-- stacked storage piles prop_am_lounger_01b [0X28FC7B2573B61608] & prop_am_lounger_30e
	-- [0X5AFD99177E79A7C4] excluded, round 0.45m pouf prop_am_lounger_11a reclassified to chair)
	["0XC2BE06C6D584A9DA"] = { kind = "lounger_flat", name = "prop_am_lounger_01a" }, -- vise-validate: model-hash
	["0X230361528A079D6E"] = { kind = "lounger", name = "prop_am_lounger_01c" }, -- vise-validate: model-hash
	["0X4C3026960711CF54"] = { kind = "lounger_flat", name = "prop_am_lounger_02a" }, -- vise-validate: model-hash
	["0X1D002D09D25B218C"] = { kind = "lounger", name = "prop_am_lounger_02b" }, -- vise-validate: model-hash
	["0XCCCC2B9613F6D74B"] = { kind = "lounger", name = "prop_am_lounger_02c" }, -- vise-validate: model-hash
	["0XEB8A37885A1B0F3A"] = { kind = "lounger", name = "prop_am_lounger_03a" }, -- vise-validate: model-hash
	["0XD3A508D2A2645B21"] = { kind = "lounger", name = "prop_am_lounger_04a" }, -- vise-validate: model-hash
	["0X916BA95152AE277C"] = { kind = "lounger", name = "prop_am_lounger_05a" }, -- vise-validate: model-hash
	["0XF9D30244CE996E59"] = { kind = "lounger", name = "prop_am_lounger_06a" }, -- vise-validate: model-hash
	["0X8910E23BB06308BC"] = { kind = "lounger", name = "prop_am_lounger_08a" }, -- vise-validate: model-hash
	["0XB7229CBD1EEC927E"] = { kind = "lounger", name = "prop_am_lounger_08b" }, -- vise-validate: model-hash
	["0XCB733758B3C8018F"] = { kind = "lounger_flat", name = "prop_am_lounger_08c" }, -- vise-validate: model-hash
	["0X121E3AAF6578CD95"] = { kind = "lounger_flat", name = "prop_am_lounger_12a" }, -- vise-validate: model-hash
	["0XB21C454C3F34CBC5"] = { kind = "lounger", name = "prop_am_lounger_16a" }, -- vise-validate: model-hash
	["0X99D63EC51CDA1AC1"] = { kind = "lounger", name = "prop_am_lounger_18a" }, -- vise-validate: model-hash
	["0X076FD9B3F60C3D22"] = { kind = "lounger_flat", name = "prop_am_lounger_19a" }, -- vise-validate: model-hash
	["0XCB59C17023E24B7C"] = { kind = "lounger", name = "prop_am_lounger_23a" }, -- vise-validate: model-hash
	["0X5E6B129DA19E279C"] = { kind = "lounger", name = "prop_am_lounger_24a" }, -- vise-validate: model-hash
	["0XFA0CB477B885DF9E"] = { kind = "lounger", name = "prop_am_lounger_24b" }, -- vise-validate: model-hash
	["0X9532424FE9C78CDC"] = { kind = "lounger", name = "prop_am_lounger_26a" }, -- vise-validate: model-hash
	["0X80D8A52D0BD06B99"] = { kind = "lounger_flat", name = "prop_am_lounger_27b" }, -- vise-validate: model-hash
	["0XFD92FAD382DED6C4"] = { kind = "lounger", name = "prop_am_lounger_28a" }, -- vise-validate: model-hash
	["0XD705A93D217E5385"] = { kind = "lounger_flat", name = "prop_am_lounger_30a" }, -- vise-validate: model-hash
	["0X3D4E17AEED49D106"] = { kind = "lounger_flat", name = "prop_am_lounger_30c" }, -- vise-validate: model-hash
	["0X617E438D3E63FA45"] = { kind = "lounger", name = "prop_am_lounger_30d" }, -- vise-validate: model-hash
	["0XF4D0305DE8452715"] = { kind = "lounger_flat", name = "prop_am_lounger_31e" }, -- vise-validate: model-hash
	["0X5DDABF666E415D68"] = { kind = "lounger_flat", name = "prop_am_lounger_bed_02a" }, -- vise-validate: model-hash
	["0X8B93D67D13E69CD8"] = { kind = "lounger_flat", name = "prop_am_lounger_bed_02b" }, -- vise-validate: model-hash
	-- SOFA (45)
	["0X92BC92D9E3970A39"] = { kind = "sofa", name = "prop_am_rub_sofa_01a" }, -- vise-validate: model-hash
	["0XDC33C87AC4467886"] = { kind = "sofa", name = "prop_am_rub_sofa_02a" }, -- vise-validate: model-hash
	["0XDE2D9DCCBFAE2CCC"] = { kind = "sofa", name = "prop_am_rub_sofa_03a" }, -- vise-validate: model-hash
	["0X2C89E0D0DC2BE180"] = { kind = "sofa", name = "prop_am_sofa_01a_3s" }, -- vise-validate: model-hash
	["0X0D581CAE8578F192"] = { kind = "sofa", name = "prop_am_sofa_02a_2s" }, -- vise-validate: model-hash
	["0X4983BA20859B4B6C"] = { kind = "sofa", name = "prop_am_sofa_02a_3s" }, -- vise-validate: model-hash
	["0X25283AFD541F58BF"] = { kind = "sofa", name = "prop_am_sofa_03a_1s" }, -- vise-validate: model-hash
	["0XE96E50E2AB8B42E3"] = { kind = "sofa", name = "prop_am_sofa_03a_2s" }, -- vise-validate: model-hash
	["0XA8D1B710CA87731C"] = { kind = "sofa", name = "prop_am_sofa_05a_3s" }, -- vise-validate: model-hash
	["0X558D3A2D392B37BF"] = { kind = "sofa", name = "prop_am_sofa_08a_2s" }, -- vise-validate: model-hash
	["0XFA9F779A804BAD45"] = { kind = "sofa", name = "prop_am_sofa_08a_3s" }, -- vise-validate: model-hash
	["0X0BD82E065DF79098"] = { kind = "sofa", name = "prop_am_sofa_10a_1s" }, -- vise-validate: model-hash
	["0X711B3D45D8BDC87B"] = { kind = "sofa", name = "prop_am_sofa_10a_2s" }, -- vise-validate: model-hash
	["0XE07EF05A80EBCAD8"] = { kind = "sofa", name = "prop_am_sofa_11a_3s" }, -- vise-validate: model-hash
	["0X3653612007A67150"] = { kind = "sofa", name = "prop_am_sofa_13a_2s" }, -- vise-validate: model-hash
	["0X0439117BD216FCFA"] = { kind = "sofa", name = "prop_am_sofa_15a_3s" }, -- vise-validate: model-hash
	["0XA2964834182D6419"] = { kind = "sofa", name = "prop_am_sofa_20a_3s" }, -- vise-validate: model-hash
	["0X3255D13DBC83E168"] = { kind = "sofa", name = "prop_am_sofa_21a_2s" }, -- vise-validate: model-hash
	["0X8077F460A761FDAE"] = { kind = "sofa", name = "prop_am_sofa_23b_2s" }, -- vise-validate: model-hash
	["0XB913059DFFB62BFD"] = { kind = "sofa", name = "prop_am_sofa_25a_2s" }, -- vise-validate: model-hash
	["0X4EF8BED0D345285F"] = { kind = "sofa", name = "prop_am_sofa_28a_3s" }, -- vise-validate: model-hash
	["0X842691FE8D550CB3"] = { kind = "sofa", name = "prop_am_sofa_33a_1s" }, -- vise-validate: model-hash
	["0X122A257DD8C60735"] = { kind = "sofa", name = "prop_am_sofa_33a_3s" }, -- vise-validate: model-hash
	["0XD5D071B3C3DB472A"] = { kind = "sofa", name = "prop_am_sofa_34a_1s" }, -- vise-validate: model-hash
	["0X5B388BD073D9A3FE"] = { kind = "sofa", name = "prop_am_sofa_34a_2s" }, -- vise-validate: model-hash
	["0XAADEEE28528B2FEE"] = { kind = "sofa", name = "prop_am_sofa_34a_3s" }, -- vise-validate: model-hash
	["0X1DCBA055A9FFDAC1"] = { kind = "sofa", name = "prop_am_sofa_35a_1s" }, -- vise-validate: model-hash
	["0X388F377F69B20F49"] = { kind = "sofa", name = "prop_am_sofa_35a_2s" }, -- vise-validate: model-hash
	["0X3F6CBB343F216270"] = { kind = "sofa", name = "prop_am_sofa_36a_1s" }, -- vise-validate: model-hash
	["0X928E86BFB4AF3E09"] = { kind = "sofa", name = "prop_am_sofa_36a_2s" }, -- vise-validate: model-hash
	["0XEA4DC5013CABA066"] = { kind = "sofa", name = "prop_am_sofa_38a_l" }, -- vise-validate: model-hash
	["0XB568704C92B69EAA"] = { kind = "sofa", name = "prop_am_sofa_38b_l" }, -- vise-validate: model-hash
	["0XC8353644AC9C37F4"] = { kind = "sofa", name = "prop_am_sofa_39a_4s" }, -- vise-validate: model-hash
	["0X0E6B9718F9C6319B"] = { kind = "sofa", name = "prop_am_sofa_41a_2s" }, -- vise-validate: model-hash
	["0XDE2797ECC253C2CC"] = { kind = "sofa", name = "prop_am_sofa_42a_2s" }, -- vise-validate: model-hash
	["0XFFF827C2DA3A6735"] = { kind = "sofa", name = "prop_am_sofa_corner_01a" }, -- vise-validate: model-hash
	["0XA638BAF0941E983D"] = { kind = "sofa", name = "prop_am_sofa_corner_01b" }, -- vise-validate: model-hash
	["0XBE0DBC64D1B49A95"] = { kind = "sofa", name = "prop_am_sofa_corner_01c" }, -- vise-validate: model-hash
	["0XB56846A3E8D2343C"] = { kind = "sofa", name = "prop_am_sofa_corner_02a" }, -- vise-validate: model-hash
	["0X0BB04BE8A8842945"] = { kind = "sofa", name = "prop_am_sofa_corner_03a" }, -- vise-validate: model-hash
	["0X3054683FE5ADA4CC"] = { kind = "sofa", name = "prop_am_sofa_corner_05a" }, -- vise-validate: model-hash
	["0X9808BB7C1580718B"] = { kind = "sofa", name = "prop_am_sofa_foam_01a_1s" }, -- vise-validate: model-hash
	["0X2C914FD2D3409129"] = { kind = "sofa", name = "prop_am_sofa_ratan_01a_1s" }, -- vise-validate: model-hash
	["0XB9B6828A802CBD8C"] = { kind = "sofa", name = "prop_am_sofa_ratan_01a_2s" }, -- vise-validate: model-hash
	["0XF146C130DE1FE9CC"] = { kind = "sofa", name = "prop_am_sofa_ratan_corner_01a" }, -- vise-validate: model-hash
}

type SeatSlot = {
	ent: string,
	kind: string,
	model_name: string,
	x: number,
	y: number,
	z: number,
	heading_rad: number,
	local_x: number,
	dist: number,
	nap_eligible: boolean,
}

local elapsed_sec = 0.0
local next_scan_sec = 0.0
local next_warn_sec = 0.0

local tracked_ped: string? = nil
local current_seat: SeatSlot? = nil
local partner_seat_candidate: SeatSlot? = nil

local seated = false
local active_seat: SeatSlot? = nil
local sit_started_sec = 0.0
local scenario_lost_sec = 0.0
local prev_health: number? = nil
local prev_damaged_by_ped = false
local partner_seated_ped: string? = nil

local prompt_handle: any = nil
local prompt_was_active = false
local prompt_cooldown_rem = 0.0

local st_buf_hit = buffer.create(4)
local st_buf_end = buffer.create(16)
local st_buf_norm = buffer.create(16)
local st_buf_ent = buffer.create(16)
local scen_arr_buf = buffer.create(8)
local dim_min_buf = buffer.create(16)
local dim_max_buf = buffer.create(16)

local FLAT_LOUNGER_MAX_HEIGHT_M = 0.58
local lounger_kind_cache: { [string]: string } = {}

local dynamic_seating_props: { [string]: PropDef } = {}

if vise and vise.events and vise.events.on then
	pcall(vise.events.on, "world_seating:register", function(payload: any)
		if type(payload) ~= "table" then
			return
		end
		if type(payload.model) ~= "string" or type(payload.kind) ~= "string" or KIND_SPECS[payload.kind] == nil then
			return
		end
		local mh = string.upper(payload.model)
		if string.match(mh, "^0X%x+$") == nil or mh == NULL_U64 then
			return
		end
		local prop_name = if type(payload.name) == "string" and payload.name ~= "" then payload.name else payload.kind
		dynamic_seating_props[mh] = { kind = payload.kind, name = prop_name }
	end)
end

local function is_finite_number(v: any): boolean
	return type(v) == "number" and v == v and v ~= math.huge and v ~= -math.huge
end

local function resolve_lounger_kind(mh: string, base_kind: string): string
	if base_kind ~= "lounger" then
		return base_kind
	end
	local cached = lounger_kind_cache[mh]
	if cached ~= nil then
		return cached
	end
	buffer.fill(dim_min_buf, 0, 0, 16)
	buffer.fill(dim_max_buf, 0, 0, 16)
	local ok_dim = pcall(vise.native.call, "MISC::GET_MODEL_DIMENSIONS", "u64,buf,buf->", mh, dim_min_buf, dim_max_buf)
	if ok_dim then
		local min_z = buffer.readf32(dim_min_buf, 8)
		local max_z = buffer.readf32(dim_max_buf, 8)
		if is_finite_number(min_z) and is_finite_number(max_z) then
			local h = max_z - min_z
			if h > 0.15 and h < 3.0 then
				local resolved = if h <= FLAT_LOUNGER_MAX_HEIGHT_M then "lounger_flat" else "lounger"
				lounger_kind_cache[mh] = resolved
				return resolved
			end
		end
	end
	return base_kind
end

local function lookup_seating_prop(mh: string): PropDef?
	local def = SEATING_PROPS[mh]
	if def ~= nil then
		return def
	end
	return dynamic_seating_props[mh]
end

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

local function normalize_rad(rad: number): number
	local twopi = 2.0 * math.pi
	local r = (rad + math.pi) % twopi
	if r < 0.0 then
		r += twopi
	end
	return r - math.pi
end

local function safe_call(name: string, sig: string, ...: any): (boolean, ...any)
	local ok, r1, r2, r3 = pcall(vise.native.call, name, sig, ...)
	if not ok then
		log_warn(name .. " failed: " .. tostring(r1))
		return false, nil
	end
	return true, r1, r2, r3
end

local function emit_seating_state(is_active: boolean, seat: SeatSlot?)
	if not vise or not vise.events or not vise.events.emit then
		return
	end
	if is_active and seat ~= nil then
		pcall(vise.events.emit, "world_seating:state", {
			active = true,
			kind = seat.kind,
			nap_eligible = seat.nap_eligible,
			x = seat.x,
			y = seat.y,
			z = seat.z,
		})
	else
		pcall(vise.events.emit, "world_seating:state", {
			active = false,
			nap_eligible = false,
		})
	end
end

local function input_is_down(key: string): boolean
	if not vise or not vise.input or not vise.input.is_down then
		return false
	end
	local ok, v = pcall(vise.input.is_down, key)
	return ok and v == true
end

local function input_just_pressed(key: string): boolean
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

local function pad_axis_active(axis: string): boolean
	if not vise or not vise.input or not vise.input.pad_axis then
		return false
	end
	local ok, v = pcall(vise.input.pad_axis, axis)
	return ok and is_finite_number(v) and math.abs(v :: number) >= STICK_DEADZONE
end

local function is_game_paused(): boolean
	local ok_p, flags = safe_call("MISC::_GET_PAUSE_STATE_FLAGS", "->u32")
	return ok_p and is_finite_number(flags) and math.floor(flags :: number) ~= 0
end

local function wants_stand_input(): boolean
	if is_game_paused() then
		return false
	end
	return input_is_down("W")
		or input_is_down("A")
		or input_is_down("S")
		or input_is_down("D")
		or input_just_pressed("SPACE")
		or input_just_pressed("F")
		or input_just_pressed("BACK")
		or pad_just_pressed("B")
		or pad_just_pressed("A")
		or pad_axis_active("LX")
		or pad_axis_active("LY")
end

local function ped_is_valid_living(ped: string): boolean
	local ok_ex, ex = safe_call("ENTITY::DOES_ENTITY_EXIST", "h->b", ped)
	if not ok_ex or ex ~= true then
		return false
	end
	local ok_dead, is_dead = safe_call("ENTITY::IS_ENTITY_DEAD", "h->b", ped)
	if not ok_dead or is_dead == true then
		return false
	end
	local ok_dd, dd = safe_call("PED::IS_PED_DEAD_OR_DYING", "h->b", ped)
	if ok_dd and dd == true then
		return false
	end
	return true
end

local function ped_has_blocker_state(ped: string): boolean
	local ok_veh, in_veh = safe_call("PED::IS_PED_IN_ANY_VEHICLE", "h,b,b,b->b", ped, true, true, true)
	if not ok_veh or in_veh == true then
		return true
	end
	local ok_cmb, in_cmb = safe_call("PED::IS_PED_IN_COMBAT", "h,u64,u64->b", ped, NULL_U64, NULL_U64)
	if ok_cmb and in_cmb == true then
		return true
	end
	local ok_rag, is_rag = safe_call("PED::IS_PED_RAGDOLL", "h->b", ped)
	if ok_rag and is_rag == true then
		return true
	end
	local ok_wtr, in_wtr = safe_call("ENTITY::IS_ENTITY_IN_WATER", "h->b", ped)
	if ok_wtr and in_wtr == true then
		return true
	end
	local ok_swm, is_swm = safe_call("PED::IS_PED_SWIMMING", "h->b", ped)
	if ok_swm and is_swm == true then
		return true
	end
	return false
end

local function release_partner_if_seated(p_ped: string)
	if not ped_is_valid_living(p_ped) then
		return
	end
	local ok_psc, p_using = safe_call("PED::IS_PED_USING_ANY_SCENARIO", "h,b->b", p_ped, true)
	local ok_pac, p_act = safe_call("TASK::IS_PED_ACTIVE_IN_SCENARIO", "h,b->b", p_ped, true)
	local ok_ptk, p_has_tk = safe_call("TASK::PED_HAS_USE_SCENARIO_TASK", "h->b", p_ped)
	if (ok_psc and p_using == true) or (ok_pac and p_act == true) or (ok_ptk and p_has_tk == true) then
		safe_call("TASK::CLEAR_PED_TASKS", "h,b->", p_ped, true)
	end
end

local function stop_seating(reason: string?, allow_natives: boolean)
	local was_seated = seated
	local prev_partner = partner_seated_ped
	seated = false
	active_seat = nil
	scenario_lost_sec = 0.0
	partner_seated_ped = nil
	prev_health = nil
	prev_damaged_by_ped = false
	emit_seating_state(false, nil)

	if not allow_natives then
		return
	end

	if was_seated and tracked_ped ~= nil and ped_is_valid_living(tracked_ped :: string) then
		local ok_sc, using_sc = safe_call("PED::IS_PED_USING_ANY_SCENARIO", "h,b->b", tracked_ped, true)
		local ok_ac, act_sc = safe_call("TASK::IS_PED_ACTIVE_IN_SCENARIO", "h,b->b", tracked_ped, true)
		local ok_tk, has_tk = safe_call("TASK::PED_HAS_USE_SCENARIO_TASK", "h->b", tracked_ped)
		if (ok_sc and using_sc == true) or (ok_ac and act_sc == true) or (ok_tk and has_tk == true) then
			safe_call("TASK::CLEAR_PED_TASKS", "h,b->", tracked_ped, true)
		end
		if reason ~= nil then
			log_info("stood up (" .. reason .. ")")
		end
	end

	if prev_partner ~= nil then
		release_partner_if_seated(prev_partner :: string)
	end
end

local function scan_volume_entities(px: number, py: number, pz: number, radius: number, entity_type: number): { string }
	local out: { string } = {}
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
		radius,
		radius,
		radius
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
		safe_call("ENTITY::_GET_ENTITY_ALL_IN_VOLUME", "i32,i32,i32->i32", vol, itemset, entity_type)
		local ok_n, sz_raw = safe_call("ITEMSETS::GET_ITEMSET_SIZE", "i32->i32", itemset)
		if ok_n and is_finite_number(sz_raw) then
			local count = math.min(math.max(0, math.floor(sz_raw :: number)), MAX_SCAN_ITEMS)
			for i = 0, count - 1 do
				local ok_it, item_raw = safe_call("ITEMSETS::GET_INDEXED_ITEM_IN_ITEMSET", "i32,i32->i32", i, itemset)
				if ok_it and is_finite_number(item_raw) then
					local ok_ent, ent = safe_call("MISC::_GET_ENTITY_FROM_ITEM", "i32->h", math.floor(item_raw :: number))
					if ok_ent and is_valid_handle(ent) then
						table.insert(out, ent :: string)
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

	return out
end

local function collect_blocking_peds(px: number, py: number, pz: number, player_ped: string, partner_ped: string?): { { x: number, y: number, z: number } }
	local out: { { x: number, y: number, z: number } } = {}
	local peds = scan_volume_entities(px, py, pz, SCAN_RADIUS_M + 2.0, ENTITY_TYPE_PED)
	for _, ped in ipairs(peds) do
		if ped ~= player_ped and ped ~= partner_ped then
			local ok_ex, exists = safe_call("ENTITY::DOES_ENTITY_EXIST", "h->b", ped)
			if ok_ex and exists == true then
				local ok_et, et = safe_call("ENTITY::GET_ENTITY_TYPE", "h->i32", ped)
				if ok_et and is_finite_number(et) and math.floor(et :: number) == ENTITY_TYPE_PED then
					if ped_is_valid_living(ped) then
						local ok_c, cx, cy, cz = safe_call("ENTITY::GET_ENTITY_COORDS", "h,b->v3", ped, true)
						if ok_c and is_finite_number(cx) and is_finite_number(cy) and is_finite_number(cz) then
							table.insert(out, { x = cx :: number, y = cy :: number, z = cz :: number })
						end
					end
				end
			end
		end
	end
	return out
end

local function has_active_vanilla_scenario(prop: string): boolean
	-- Binary 0x04483510 reads *(u64*)scen_arr_buf and writes an unrooted RAGE GC script array pointer
	-- into it; ALWAYS zero all 8 bytes before (and after) every call to prevent GC UAF heap corruption.
	buffer.writeu32(scen_arr_buf, 0, 0)
	buffer.writeu32(scen_arr_buf, 4, 0)
	local ok_cnt, cnt_raw = safe_call("TASK::_GET_SCENARIO_POINT_ARRAY_FROM_ENTITY", "h,buf->i32", prop, scen_arr_buf)
	buffer.writeu32(scen_arr_buf, 0, 0)
	buffer.writeu32(scen_arr_buf, 4, 0)
	if not ok_cnt or not is_finite_number(cnt_raw) or math.floor(cnt_raw :: number) <= 0 then
		return false
	end
	-- Props with cnt > 0 already own native GTA VI scenario points; skip them cleanly rather than
	-- overlapping vanilla seats or passing an entity handle to _IS_SCENARIO_OCCUPIED.
	return true
end

local function compute_seat_world_pos(prop: string, ox: number, oy: number, oz: number, hdg_rad: number, lx: number, ly: number, lz: number): (number, number, number)
	local ok_off, wx, wy, wz = safe_call("ENTITY::GET_OFFSET_FROM_ENTITY_IN_WORLD_COORDS", "h,v3->v3", prop, lx, ly, lz)
	if ok_off and is_finite_number(wx) and is_finite_number(wy) and is_finite_number(wz) then
		local nx = wx :: number
		local ny = wy :: number
		local nz = wz :: number
		if math.abs(nx) > 1e-4 or math.abs(ny) > 1e-4 or math.abs(nz) > 1e-4 then
			return nx, ny, nz
		end
	end
	-- Planar RAGE rotation fallback: right=(cos(h), sin(h)), fwd=(-sin(h), cos(h)).
	local c = math.cos(hdg_rad)
	local s = math.sin(hdg_rad)
	return ox + lx * c - ly * s, oy + lx * s + ly * c, oz + lz
end

local function seat_has_torso_clearance(prop: string, ped: string, sx: number, sy: number, sz: number, sit_hdg_rad: number): boolean
	if not LOS_CLEARANCE_ENABLED then
		return true
	end
	-- Probe above waist/tabletop height (+0.62 m above seat = ~1.10 m above floor) toward facing direction (-sin, cos)
	-- so patio dining tables clear while walls/pillars blocking a seat are rejected.
	local fx = -math.sin(sit_hdg_rad)
	local fy = math.cos(sit_hdg_rad)
	local probe_z = sz + 0.62
	local ex = sx + fx * 0.42
	local ey = sy + fy * 0.42

	local ok_st, handle_raw = safe_call(
		"SHAPETEST::START_EXPENSIVE_SYNCHRONOUS_SHAPE_TEST_LOS_PROBE",
		"v3,v3,i32,h,i32->i32",
		sx,
		sy,
		probe_z,
		ex,
		ey,
		probe_z,
		LOS_FLAGS,
		ped,
		LOS_OPTIONS
	)
	if not ok_st or not is_finite_number(handle_raw) or math.floor(handle_raw :: number) <= 0 then
		return true
	end

	buffer.writei32(st_buf_hit, 0, 0)
	local ok_res, status_raw = safe_call(
		"SHAPETEST::GET_SHAPE_TEST_RESULT",
		"i32,buf,buf,buf,buf,b->i32",
		math.floor(handle_raw :: number),
		st_buf_hit,
		st_buf_end,
		st_buf_norm,
		st_buf_ent,
		false
	)
	if not ok_res or not is_finite_number(status_raw) or math.floor(status_raw :: number) ~= 2 then
		return true
	end
	if buffer.readi32(st_buf_hit, 0) == 0 then
		return true
	end
	local hx = buffer.readf32(st_buf_end, 0)
	local hy = buffer.readf32(st_buf_end, 4)
	if not is_finite_number(hx) or not is_finite_number(hy) then
		return true
	end
	local hit_dist = math.sqrt((hx - sx) * (hx - sx) + (hy - sy) * (hy - sy))
	return hit_dist >= 0.34
end

local function is_seat_occupied_by_peds(sx: number, sy: number, sz: number, blocking_peds: { { x: number, y: number, z: number } }): boolean
	for _, p in ipairs(blocking_peds) do
		local dx = p.x - sx
		local dy = p.y - sy
		local dz = math.abs(p.z - sz)
		if (dx * dx + dy * dy) < (OCCUPIED_SEAT_RADIUS_M * OCCUPIED_SEAT_RADIUS_M) and dz < 1.10 then
			return true
		end
	end
	return false
end

local function collect_nearby_known_booths(ped: string, px: number, py: number, pz: number): { KnownBoothSpot }
	local near: { KnownBoothSpot } = {}
	for _, spot in ipairs(KNOWN_BOOTH_SPOTS) do
		local dx = spot.cx - px
		local dy = spot.cy - py
		if (dx * dx + dy * dy) <= ((SCAN_RADIUS_M + 2.0) * (SCAN_RADIUS_M + 2.0)) and math.abs(pz - spot.floor_z) <= 2.2 then
			table.insert(near, spot)
		end
	end
	if #near == 0 then
		return near
	end

	local ok_int, iid_raw = safe_call("INTERIOR::GET_INTERIOR_FROM_ENTITY", "h->i32", ped)
	if not ok_int or not is_finite_number(iid_raw) or math.floor(iid_raw :: number) == 0 then
		return {}
	end
	local ok_rm, rkey_raw = safe_call("INTERIOR::GET_ROOM_KEY_FROM_ENTITY", "h->u32", ped)
	if not ok_rm or not is_finite_number(rkey_raw) then
		return {}
	end
	local cur_room = math.floor(rkey_raw :: number)
	local matched: { KnownBoothSpot } = {}
	for _, spot in ipairs(near) do
		if cur_room == spot.room_key then
			table.insert(matched, spot)
		end
	end
	return matched
end

local function scan_seats(ped: string, px: number, py: number, pz: number)
	local objs = scan_volume_entities(px, py, pz, SCAN_RADIUS_M, ENTITY_TYPE_OBJECT)

	-- Filter candidate furniture objects first before spending a second volume scan on nearby peds.
	local matching: { { obj: string, def: PropDef, kind: string, spec: KindSpec } } = {}
	for _, obj in ipairs(objs) do
		local ok_ex, exists = safe_call("ENTITY::DOES_ENTITY_EXIST", "h->b", obj)
		if ok_ex and exists == true then
			local ok_m, model_raw = safe_call("ENTITY::GET_ENTITY_MODEL", "h->u64", obj)
			if ok_m and type(model_raw) == "string" then
				local mh = string.upper(model_raw :: string)
				if not EXCLUDED_MODELS[mh] then
					local def = lookup_seating_prop(mh)
					if def ~= nil then
						local resolved_kind = resolve_lounger_kind(mh, def.kind)
						local spec = KIND_SPECS[resolved_kind]
						local ok_mis, is_mis = safe_call("ENTITY::IS_ENTITY_A_MISSION_ENTITY", "h->b", obj)
						local ok_up, up_raw = safe_call("ENTITY::GET_ENTITY_UPRIGHT_VALUE", "h->f32", obj)
						local upright_ok = not ok_up or not is_finite_number(up_raw) or (up_raw :: number) >= MIN_UPRIGHT_VALUE
						if spec ~= nil and (not ok_mis or is_mis ~= true) and upright_ok and not has_active_vanilla_scenario(obj) then
							table.insert(matching, { obj = obj, def = def, kind = resolved_kind, spec = spec })
						end
					end
				end
			end
		end
	end

	local known_booths = collect_nearby_known_booths(ped, px, py, pz)
	if #matching == 0 and #known_booths == 0 then
		current_seat = nil
		partner_seat_candidate = nil
		return
	end

	local partner: string? = nil
	local ok_pt, pt_raw = safe_call("PLAYER::_GET_PARTNER_PED", "->h")
	if ok_pt and is_valid_handle(pt_raw) then
		partner = pt_raw :: string
	end
	local blocking_peds = collect_blocking_peds(px, py, pz, ped, partner)

	local all_slots: { SeatSlot } = {}
	for _, item in ipairs(matching) do
		local obj = item.obj
		local def = item.def
		local spec = item.spec
		local ok_c, ox, oy, oz = safe_call("ENTITY::GET_ENTITY_COORDS", "h,b->v3", obj, true)
		local ok_h, hdg_raw = safe_call("ENTITY::GET_ENTITY_HEADING", "h->f32", obj)
		if ok_c and is_finite_number(ox) and is_finite_number(oy) and is_finite_number(oz) then
			local hdg = if ok_h and is_finite_number(hdg_raw) then (hdg_raw :: number) else 0.0
			local sit_hdg = normalize_rad(hdg + spec.yaw_offset)
			for _, lx in ipairs(spec.seats_x) do
				local sx, sy, sz = compute_seat_world_pos(obj, ox :: number, oy :: number, oz :: number, hdg, lx, spec.seat_y, spec.seat_z)
				local dx = sx - px
				local dy = sy - py
				local dz = math.abs(sz - (pz + 0.5))
				local d2 = math.sqrt(dx * dx + dy * dy)
				if dz <= 1.85 and not is_seat_occupied_by_peds(sx, sy, sz, blocking_peds) and seat_has_torso_clearance(obj, ped, sx, sy, sz, sit_hdg) then
					table.insert(all_slots, {
						ent = obj,
						kind = item.kind,
						model_name = def.name,
						x = sx,
						y = sy,
						z = sz,
						heading_rad = sit_hdg,
						local_x = lx,
						dist = d2,
						nap_eligible = spec.nap_eligible,
					})
				end
			end
		end
	end

	local booth_spec = KIND_SPECS.booth
	if booth_spec ~= nil then
		for _, spot in ipairs(known_booths) do
			local group_key = "booth:" .. spot.id
			local sz = spot.floor_z + booth_spec.seat_z
			for _, bs in ipairs(spot.seats) do
				local sx = bs.x
				local sy = bs.y
				local sit_hdg = normalize_rad(math.rad(bs.hdg_deg))
				local dx = sx - px
				local dy = sy - py
				local d2 = math.sqrt(dx * dx + dy * dy)
				if not is_seat_occupied_by_peds(sx, sy, sz, blocking_peds) and seat_has_torso_clearance(ZERO_HANDLE, ped, sx, sy, sz, sit_hdg) then
					table.insert(all_slots, {
						ent = group_key,
						kind = "booth",
						model_name = spot.id,
						x = sx,
						y = sy,
						z = sz,
						heading_rad = sit_hdg,
						local_x = bs.slot_id,
						dist = d2,
						nap_eligible = booth_spec.nap_eligible,
					})
				end
			end
		end
	end

	table.sort(all_slots, function(a, b)
		return a.dist < b.dist
	end)

	local best: SeatSlot? = all_slots[1]
	if best == nil or (best :: SeatSlot).dist > PROMPT_RANGE_M then
		current_seat = nil
		partner_seat_candidate = nil
		return
	end

	current_seat = best
	partner_seat_candidate = nil

	-- Pick partner seat: sibling slot on the same bench/sofa first, else nearest other chair within 3.5 m.
	local best_s = best :: SeatSlot
	for _, slot in ipairs(all_slots) do
		if slot.ent == best_s.ent and math.abs(slot.local_x - best_s.local_x) > 0.25 then
			partner_seat_candidate = slot
			return
		end
	end
	for _, slot in ipairs(all_slots) do
		if slot.ent ~= best_s.ent then
			local pdx = slot.x - best_s.x
			local pdy = slot.y - best_s.y
			local pdist = math.sqrt(pdx * pdx + pdy * pdy)
			if pdist <= PARTNER_NEARBY_SEAT_MAX_DIST_M then
				partner_seat_candidate = slot
				return
			end
		end
	end
end

local function try_seat_partner(player_seat: SeatSlot)
	if not PARTNER_AUTO_SIT or partner_seat_candidate == nil then
		return
	end
	local ok_p, partner = safe_call("PLAYER::_GET_PARTNER_PED", "->h")
	if not ok_p or not is_valid_handle(partner) then
		return
	end
	local p_ped = partner :: string
	if p_ped == tracked_ped or not ped_is_valid_living(p_ped) or ped_has_blocker_state(p_ped) then
		return
	end
	local ok_sc, p_using = safe_call("PED::IS_PED_USING_ANY_SCENARIO", "h,b->b", p_ped, true)
	local ok_tk, p_has_tk = safe_call("TASK::PED_HAS_USE_SCENARIO_TASK", "h->b", p_ped)
	if (ok_sc and p_using == true) or (ok_tk and p_has_tk == true) then
		return
	end
	local ok_pc, ptx, pty, ptz = safe_call("ENTITY::GET_ENTITY_COORDS", "h,b->v3", p_ped, true)
	if not ok_pc or not is_finite_number(ptx) or not is_finite_number(pty) or not is_finite_number(ptz) then
		return
	end
	local ps = partner_seat_candidate :: SeatSlot
	local d2 = math.sqrt(((ptx :: number) - ps.x) ^ 2 + ((pty :: number) - ps.y) ^ 2)
	if d2 > PARTNER_MAX_APPROACH_DIST_M or math.abs((ptz :: number) - ps.z) > 4.0 then
		return
	end

	local spec = KIND_SPECS[ps.kind]
	if spec == nil then
		return
	end
	local scen_name = if ps.ent == player_seat.ent and spec.partner_scenario ~= nil then (spec.partner_scenario :: string) else spec.scenario
	local use_enter_anim = if spec.enter_anim ~= nil then (spec.enter_anim :: boolean) else true
	local use_teleport = if spec.teleport_seat ~= nil then (spec.teleport_seat :: boolean) else false
	local ok_st = safe_call(
		"TASK::TASK_START_SCENARIO_AT_POSITION",
		"h,u32,v3,f32,i32,b,b,i32,f32,b->",
		p_ped,
		vise.joaat(scen_name),
		ps.x,
		ps.y,
		ps.z,
		ps.heading_rad,
		-1,
		use_enter_anim,
		use_teleport,
		0,
		0.0,
		false
	)
	if ok_st then
		partner_seated_ped = p_ped
		log_info(string.format("partner seated (%s / %s)", ps.model_name, scen_name))
	end
end

local function start_seating(seat: SeatSlot, ped: string)
	local spec = KIND_SPECS[seat.kind]
	if spec == nil then
		return
	end
	local use_enter_anim = if spec.enter_anim ~= nil then (spec.enter_anim :: boolean) else true
	local use_teleport = if spec.teleport_seat ~= nil then (spec.teleport_seat :: boolean) else false
	local ok_st = safe_call(
		"TASK::TASK_START_SCENARIO_AT_POSITION",
		"h,u32,v3,f32,i32,b,b,i32,f32,b->",
		ped,
		vise.joaat(spec.scenario),
		seat.x,
		seat.y,
		seat.z,
		seat.heading_rad,
		-1,
		use_enter_anim,
		use_teleport,
		0,
		0.0,
		false
	)
	if not ok_st then
		return
	end

	seated = true
	active_seat = seat
	sit_started_sec = elapsed_sec
	scenario_lost_sec = 0.0
	-- Latch baseline damage/health without wiping engine DamageHistory.
	local ok_hp, hp = safe_call("ENTITY::GET_ENTITY_HEALTH", "h->i32", ped)
	prev_health = if ok_hp and is_finite_number(hp) then math.floor(hp :: number) else nil
	local ok_dmg, dmg_now = safe_call("ENTITY::HAS_ENTITY_BEEN_DAMAGED_BY_ANY_PED", "h->b", ped)
	prev_damaged_by_ped = ok_dmg and dmg_now == true
	emit_seating_state(true, seat)
	log_info(string.format("seated on %s (%s, hdg=%.2f rad)", seat.model_name, spec.scenario, seat.heading_rad))
	try_seat_partner(seat)
end

local function register_prompt_once()
	if prompt_handle ~= nil then
		return
	end
	prompt_handle = PromptHub.register({
		id = "world_seating:action",
		group = "world",
		priority = 100,
		cooldown_s = 0.40,
		range = PROMPT_RANGE_M + 0.35,
		text = "Sit",
		pos = { 1.0, 1.0, 1.0 },
		enabled = false,
		when = function()
			return seated or current_seat ~= nil
		end,
		on_press = function()
			prompt_cooldown_rem = 0.45
			if seated then
				stop_seating("prompt_stand", true)
				return
			end
			if current_seat ~= nil and tracked_ped ~= nil then
				start_seating(current_seat :: SeatSlot, tracked_ped :: string)
			end
		end,
	})
end

local function tick_prompt_hub(step_dt: number)
	local want_prompt = seated or current_seat ~= nil
	if want_prompt or prompt_was_active or prompt_cooldown_rem > 0.0 then
		if want_prompt then
			register_prompt_once()
		end
		if prompt_handle ~= nil then
			if seated and active_seat ~= nil then
				local s = active_seat :: SeatSlot
				prompt_handle:set_pos(s.x, s.y, s.z + 0.45)
				prompt_handle:set_priority(90)
				prompt_handle:set_text("Stand up")
				prompt_handle:set_enabled(true)
			elseif current_seat ~= nil then
				local c = current_seat :: SeatSlot
				local spec = KIND_SPECS[c.kind]
				prompt_handle:set_pos(c.x, c.y, c.z + 0.35)
				prompt_handle:set_priority(100)
				prompt_handle:set_text(if spec ~= nil then spec.prompt else "Sit")
				prompt_handle:set_enabled(true)
			else
				prompt_handle:set_enabled(false)
			end
			PromptHub.tick(step_dt)
		end
		prompt_was_active = want_prompt
		if prompt_cooldown_rem > 0.0 then
			prompt_cooldown_rem = math.max(0.0, prompt_cooldown_rem - step_dt)
		end
	end
end

local function reset_state(reason: string?, allow_natives: boolean)
	stop_seating(reason, allow_natives)
	current_seat = nil
	partner_seat_candidate = nil
	tracked_ped = nil
	next_scan_sec = elapsed_sec + SCAN_INTERVAL_SEC
end

local function tick(dt: number)
	local step_dt = if is_finite_number(dt) and dt > 0.0 then math.min(dt, 0.25) else (1.0 / 60.0)

	-- Hard safety gates (never sit during loading [allow_natives=false], switch, cutscene, mission, combat, vehicle, wanted).
	local ok_load, loading = safe_call("DLC::GET_IS_LOADING_SCREEN_ACTIVE", "->b")
	if not ok_load or loading == true then
		reset_state("loading", false)
		-- Skip all PromptHub natives during loading; leaving prompt_was_active intact
		-- ensures one clean PromptHub teardown on the first post-loading gameplay tick.
		return
	end

	-- Pause Menu / Photo Mode gate: freeze elapsed_sec and skip seat scan & PromptHub tick while paused.
	if is_game_paused() then
		if prompt_was_active and prompt_handle ~= nil then
			prompt_handle:set_enabled(false)
			PromptHub.tick(0.0)
			prompt_was_active = false
		end
		return
	end

	elapsed_sec += step_dt

	local ok_sw, switching = safe_call("STREAMING::IS_PLAYER_SWITCH_IN_PROGRESS", "->b")
	if ok_sw and switching == true then
		reset_state("player_switch", true)
		tick_prompt_hub(step_dt)
		return
	end

	local ok_cut, in_cutscene = safe_call("ANIMSCENE::_IS_CUTSCENE_PLAYING", "->b")
	if not ok_cut or in_cutscene == true then
		reset_state("cutscene", true)
		tick_prompt_hub(step_dt)
		return
	end

	if is_mission_active() then
		reset_state("mission", true)
		tick_prompt_hub(step_dt)
		return
	end

	local ok_idx, pidx_raw = safe_call("PLAYER::GET_PLAYER_INDEX", "->i32")
	if not ok_idx or not is_finite_number(pidx_raw) then
		reset_state("no_player", true)
		tick_prompt_hub(step_dt)
		return
	end
	local player_idx = math.floor(pidx_raw :: number)

	local ok_play, is_playing = safe_call("PLAYER::IS_PLAYER_PLAYING", "i32->b", player_idx)
	if not ok_play or is_playing ~= true then
		reset_state("not_playing", true)
		tick_prompt_hub(step_dt)
		return
	end

	local ok_pdead, player_dead = safe_call("PLAYER::IS_PLAYER_DEAD", "i32->b", player_idx)
	if ok_pdead and player_dead == true then
		reset_state("player_dead", true)
		tick_prompt_hub(step_dt)
		return
	end

	local ok_ped, ped_raw = safe_call("PLAYER::PLAYER_PED_ID", "->h")
	if not ok_ped or not is_valid_handle(ped_raw) then
		reset_state("no_ped", true)
		tick_prompt_hub(step_dt)
		return
	end
	local ped = ped_raw :: string

	if tracked_ped ~= ped then
		reset_state("ped_changed", true)
		tracked_ped = ped
	end

	local ok_arr, arrested = safe_call("PLAYER::IS_PLAYER_BEING_ARRESTED", "h,b->b", ped, true)
	if ok_arr and arrested == true then
		reset_state("arrested", true)
		tick_prompt_hub(step_dt)
		return
	end

	if not ped_is_valid_living(ped) or ped_has_blocker_state(ped) then
		reset_state("ped_blocked", true)
		tick_prompt_hub(step_dt)
		return
	end

	-- Gate off when ped is hidden (Modmee editor) or while player is aiming;
	-- exempt First-Person mode (GTA VI 1.0.2.1 clears IS_ENTITY_VISIBLE in FP).
	local ok_vis, visible = safe_call("ENTITY::IS_ENTITY_VISIBLE", "h->b", ped)
	local vis_ok = ok_vis and visible == true
	if ok_vis and visible ~= true then
		local ok_fp, fp_active = safe_call("CAMERA::IS_FIRST_PERSON_CAMERA_ACTIVE", "b,b,b->b", true, true, true)
		if ok_fp and fp_active == true then
			vis_ok = true
		end
	end
	if not vis_ok then
		reset_state("ped_hidden", true)
		tick_prompt_hub(step_dt)
		return
	end

	local ok_fa, free_aim = safe_call("PLAYER::IS_PLAYER_FREE_AIMING", "i32->b", player_idx)
	local ok_ac_cam, aim_cam = safe_call("CAMERA::IS_AIM_CAM_ACTIVE", "->b")
	if (ok_fa and free_aim == true) or (ok_ac_cam and aim_cam == true) then
		reset_state("aiming", true)
		tick_prompt_hub(step_dt)
		return
	end

	local ok_wl, wanted_raw = safe_call("PLAYER::GET_PLAYER_WANTED_LEVEL", "h->i32", ped)
	if ok_wl and is_finite_number(wanted_raw) and math.floor(wanted_raw :: number) > 0 then
		reset_state("wanted", true)
		tick_prompt_hub(step_dt)
		return
	end

	if seated and active_seat ~= nil then
		local ok_hp, hp_raw = safe_call("ENTITY::GET_ENTITY_HEALTH", "h->i32", ped)
		if ok_hp and is_finite_number(hp_raw) then
			local hp = math.floor(hp_raw :: number)
			if prev_health ~= nil and hp < (prev_health :: number) then
				stop_seating("took_damage", true)
				tick_prompt_hub(step_dt)
				return
			end
			prev_health = hp
		end

		local ok_dmg, damaged = safe_call("ENTITY::HAS_ENTITY_BEEN_DAMAGED_BY_ANY_PED", "h->b", ped)
		local dmg_now = ok_dmg and damaged == true
		if dmg_now and not prev_damaged_by_ped then
			prev_damaged_by_ped = true
			stop_seating("ped_damaged", true)
			tick_prompt_hub(step_dt)
			return
		end
		prev_damaged_by_ped = dmg_now

		-- Monitor seated partner so they are never stranded on distance drift, vehicle entry, or combat.
		if partner_seated_ped ~= nil then
			local pp = partner_seated_ped :: string
			local release_p = false
			if not ped_is_valid_living(pp) or ped_has_blocker_state(pp) then
				release_p = true
			else
				local ok_pc, px, py, _ = safe_call("ENTITY::GET_ENTITY_COORDS", "h,b->v3", ped, true)
				local ok_rc, rx, ry, _ = safe_call("ENTITY::GET_ENTITY_COORDS", "h,b->v3", pp, true)
				if ok_pc and ok_rc and is_finite_number(px) and is_finite_number(py) and is_finite_number(rx) and is_finite_number(ry) then
					local d2 = math.sqrt(((rx :: number) - (px :: number)) ^ 2 + ((ry :: number) - (py :: number)) ^ 2)
					if d2 > PARTNER_MAX_STRAND_DIST_M then
						release_p = true
					end
				end
			end
			if release_p then
				release_partner_if_seated(pp)
				partner_seated_ped = nil
			end
		end

		local ok_exit, is_exiting = safe_call("TASK::IS_PED_EXITING_SCENARIO", "h,b->b", ped, false)
		if ok_exit and is_exiting == true then
			stop_seating("scenario_exiting", true)
			tick_prompt_hub(step_dt)
			return
		end

		if (elapsed_sec - sit_started_sec) >= SIT_EXIT_GRACE_SEC then
			if wants_stand_input() then
				stop_seating("move_input", true)
				tick_prompt_hub(step_dt)
				return
			end
			-- If player drifted far or scenario externally ended while idle, clear cleanly.
			local ok_sc, using_sc = safe_call("PED::IS_PED_USING_ANY_SCENARIO", "h,b->b", ped, true)
			local ok_ac, act_sc = safe_call("TASK::IS_PED_ACTIVE_IN_SCENARIO", "h,b->b", ped, true)
			local ok_tk, has_tk = safe_call("TASK::PED_HAS_USE_SCENARIO_TASK", "h->b", ped)
			if ok_sc and using_sc == false and (not ok_ac or act_sc == false) and (not ok_tk or has_tk == false) then
				scenario_lost_sec += step_dt
				local s = active_seat :: SeatSlot
				local moved = 0.0
				local ok_c, px, py, _ = safe_call("ENTITY::GET_ENTITY_COORDS", "h,b->v3", ped, true)
				if ok_c and is_finite_number(px) and is_finite_number(py) then
					moved = math.sqrt(((px :: number) - s.x) ^ 2 + ((py :: number) - s.y) ^ 2)
				end
				if moved > 1.80 or scenario_lost_sec >= SCENARIO_LOST_TIMEOUT_SEC then
					stop_seating("scenario_ended", true)
					tick_prompt_hub(step_dt)
					return
				end
			else
				scenario_lost_sec = 0.0
			end
		end

		tick_prompt_hub(step_dt)
		return
	end

	-- Skip sitting prompts if player is sprinting/running fast or already using a vanilla scenario.
	local ok_spd, spd_raw = safe_call("ENTITY::GET_ENTITY_SPEED", "h->f32", ped)
	if ok_spd and is_finite_number(spd_raw) and (spd_raw :: number) > MAX_APPROACH_SPEED_MPS then
		current_seat = nil
		partner_seat_candidate = nil
		tick_prompt_hub(step_dt)
		return
	end

	local ok_sc, using_sc = safe_call("PED::IS_PED_USING_ANY_SCENARIO", "h,b->b", ped, true)
	local ok_ac, act_sc = safe_call("TASK::IS_PED_ACTIVE_IN_SCENARIO", "h,b->b", ped, true)
	if (ok_sc and using_sc == true) or (ok_ac and act_sc == true) then
		current_seat = nil
		partner_seat_candidate = nil
		tick_prompt_hub(step_dt)
		return
	end

	if elapsed_sec >= next_scan_sec then
		next_scan_sec = elapsed_sec + SCAN_INTERVAL_SEC
		local ok_c, px, py, pz = safe_call("ENTITY::GET_ENTITY_COORDS", "h,b->v3", ped, true)
		if ok_c and is_finite_number(px) and is_finite_number(py) and is_finite_number(pz) then
			scan_seats(ped, px :: number, py :: number, pz :: number)
		else
			current_seat = nil
			partner_seat_candidate = nil
		end
	end

	tick_prompt_hub(step_dt)
end

vise.on_tick(function(dt: number)
	local ok, err = pcall(tick, dt)
	if not ok then
		log_warn("tick exception: " .. tostring(err))
		reset_state("error", true)
	end
end)

vise.on_unload(function(reason: string?)
	local allow_natives = reason ~= "shutdown"
	reset_state(reason or "unload", allow_natives)
	if prompt_handle ~= nil then
		if allow_natives then
			pcall(function()
				PromptHub.unregister("world_seating:action")
			end)
		end
		prompt_handle = nil
	end
	prompt_was_active = false
	prompt_cooldown_rem = 0.0
	log_info("unloaded (" .. tostring(reason or "unknown") .. ")")
end)

log_info("loaded (world seating across chairs, benches, sofas, stools & beach loungers)")
