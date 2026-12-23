-- gym_showers.luau -- Working interactive gym & club showers for GTA VI (1.0.2.1) v3.2.0
-- Runtime-only VISE Luau mod (no save-file writes, no new hotkeys — uses PromptHub).
--
-- Features (v3.2.0 — millimeter-aligned chrome rain-shower discs, natural upright wash pose, FP/fade-safe):
-- - Tightly anchors PromptHub ("Take shower" / "Turn off shower") dead-center on the chrome wall
--   valve (floor_z + 1.10 m, 0.95 m range) and places the water nozzle dead-center on the grey
--   underside of each stall's chrome showerhead (bare upper-wall SHAPETEST snap avoiding rail
--   collision boxes + visually verified per-interior lateral/depth/height calibration across all 5
--   interiors: NM09_GYM_1_GFA Stall A/B, NB24_GYM_2_GFA_BESPOKE, NB05_APT_1_F1A_BESPOKE,
--   DN32C_GYM_1_GFA, and DS09_APT_1_F1A_BESPOKE).
-- - Streams GTA VI's faucet-only shower PTFX (`scr_water` 0x65E674A1 -> `scr_liquid_water_shower`
--   0x0F651096; fallback `anm_liquid` + `anm_smoke`) with binary-verified RADIANS rotation
--   `(-math.pi + math.rad(15), 0, wall_hdg_rad)` (exact inverse of `PTFX_SetRot_01180580` so
--   local +Z water sprays DOWN & 15 deg out into the stall and local -Y steam offsets into the stall).
-- - Plays GTA VI's native shower sound via AUDIO::_AUDIO_SOUND_SET_* (0x106604C4 / SHOWER 0xE72679D5)
--   with clean entity tracking and glitch-free looped spatial WAV fallback.
-- - Truly undresses & guarantees exact 1:1 re-dress using GTA VI's real outfit streaming pipeline:
--   `MISC::_COPY_APPEARANCE_OF_PED_TO_OUTFIT_COLLECTION` + `VISE::_LOAD_OUTFIT_COLLECTION` +
--   `MISC::_GET_APPEARANCE_OF_OUTFIT_COLLECTION` + `MISC::_HAS_OUTFIT_REQUEST_LOADED` +
--   `INVENTORY::_APPLY_INVENTORY_ITEM_TO_PED` (0x019E4E60 -> S_APPLY_OUTFIT 0x02778520), keeping
--   vanilla shower slot 0xA714BF1A armed so Modmee v0.42.0+bugfix8 yields cleanly on undress & re-dress.
-- - Plays natural prop-free upright standing scenario (`stand_wait` 0xC6315488 -> fallback
--   `stand_generic` 0x219B88D6; `prop_beachshower_wash` 0x5B1C6AD5 on beach poles) via
--   binary-verified `TASK::TASK_START_SCENARIO_AT_POSITION` with activation check and
--   instant WASD / Left Stick walk-away cancellation (zero leaning-on-nothing pool pose, zero hand props).
-- - First-person & transient camera-fade resilient (`ped_hidden` exempt in FP + 0.75 s continuous
--   debounce so Modmee editor sustained hide still exits cleanly).
-- - Coordinates seamlessly with shower_cam_unlock.luau via vise.events ("gym_showers:state").

local PromptHub = require("prompt_hub")

local LOG_PREFIX = "[gym_showers] "
local SOUND_PATH = "gym_showers/shower_loop.wav"

local VOL_SPHERE_HASH = 0xE63A0D71 -- joaat("volSphere")
local ENTITY_TYPE_OBJECT = 3 -- verified GTA VI ENTITY::_GET_ENTITY_ALL_IN_VOLUME object filter

local PERSCHAR_JASON = 0x072B3FF4
local PERSCHAR_LUCIA = 0xD058819F
local SHOWER_OUTFIT_HASH = 0xA714BF1A -- verified GTA VI 1.0.2.1 vanilla safehouse shower outfit (Modmee dressgate-compatible)

-- Prompt / spatial / wall-snap tuning (verified against live screenshots & all_spots.jsonl)
local SCAN_INTERVAL_SEC = 0.35
local SCAN_RADIUS_M = 4.5
local MAX_SCAN_ITEMS = 64
local PROMPT_RANGE_M = 0.95 -- tightly anchored to the wall knob/valve (inside stall only)
local AUTO_EXIT_DIST_M = 1.50
local MAX_SHOWER_DURATION_SEC = 120.0
local CLEAN_INTERVAL_SEC = 0.45
local HEARTBEAT_INTERVAL_SEC = 0.75
local WETNESS_RAMP_SEC = 3.5
local MAX_WETNESS = 0.92
local DRY_FADE_TARGET = 0.25

local VALVE_ABOVE_FLOOR_M = 1.10
local NOZZLE_ABOVE_FLOOR_M = 2.065 -- visually verified dead-center on chrome rain-shower disc underside
local VALVE_OUT_FROM_WALL_M = 0.08
local NOZZLE_OUT_FROM_WALL_M = 0.345 -- visually verified dead-center on rain-shower disc from bare upper tiled wall
local STAND_OUT_FROM_WALL_M = 0.56 -- directly under the 15-deg tilted downward water cone
local WALL_SNAP_PROBE_M = 1.80
local WALL_SNAP_MIN_DIST_M = 0.20
local WALL_SNAP_MAX_DIST_M = 1.70
local WALL_SNAP_FLAGS = 17 -- SCRIPT_INCLUDE_MOVER (1) | SCRIPT_INCLUDE_OBJECT (16)
local WALL_SNAP_OPTIONS = 4 -- SCRIPT_SHAPETEST_OPTION_IGNORE_NO_COLLISION
local MIN_NOZZLE_ABOVE_FEET_M = 1.82
local PED_HIDDEN_GRACE_SEC = 0.75 -- ignore transient camera-close / outfit-swap invisibility; abort on sustained hide (e.g. Modmee editor)

-- Outfit streaming delays & timeouts
local UNDRESS_APPLY_DELAY_SEC = 0.05 -- ~3 frames so Modmee's shower_tick arms activity_holds_target first
local OUTFIT_LOAD_TIMEOUT_SEC = 5.0
local RESTORE_LOAD_TIMEOUT_SEC = 3.0
local RESTORE_SETTLE_DELAY_SEC = 0.08 -- keep 0xA714BF1A armed ~80ms after S_APPLY_OUTFIT so Modmee stays yielded while settling
local RESTORE_HARD_CEILING_SEC = 45.0 -- max deferred restore wait across respawn/cutscene/arrest

-- Verified GTA VI 1.0.2.1 streamable faucet-only PTFX dictionaries & effects (extracted from data.rpf).
-- NEVER uses `core` / `ent_anm_liquid_shower_beach` (0x3B89BC51), which rains across the ceiling.
local PTFX_DICT_SCR_WATER = 0x65E674A1 -- joaat("scr_water")
local PTFX_EFF_SCR_SHOWER = 0x0F651096 -- joaat("scr_liquid_water_shower") — local +Z water + local -Y steam
local PTFX_DICT_ANM_LIQUID = 0x8D760D66 -- joaat("anm_liquid")
local PTFX_EFF_ANM_SHOWER = 0xF2969EE4 -- joaat("anm_liquid_water_shower") — local +Z water
local PTFX_DICT_ANM_SMOKE = 0xB80BC271 -- joaat("anm_smoke")
local PTFX_EFF_ANM_STEAM = 0x5D233E69 -- joaat("anm_steam_shower")

local PTFX_LOAD_TIMEOUT_SEC = 4.0
local PTFX_WATER_SCALE = 0.72
local PTFX_STEAM_SCALE = 0.72
-- Binary-verified PTFX_SetRot_01180580 (RADIANS): rot_x = -pi + tilt_rad aims local +Z downward
-- & 15 deg out from the tiled wall into the stall, and local -Y steam offset (+0.3m) INTO the stall!
local PTFX_WALL_TILT_RAD = math.rad(15.0)

-- Verified JOAAT32 evolution parameter hashes inside `scr_water` @0x101C260
local EVO_SPREAD = 0xB2D379B8 -- joaat("spread")
local EVO_PRESSURE = 0x59454D01 -- joaat("pressure")
local EVO_STEAM = 0xD3CFB8D6 -- joaat("steam")

-- Verified GTA VI 1.0.2.1 native shower audio SoundSet & entry (extracted from sounds.dat54)
local NATIVE_SHOWER_SOUNDSET_HASH = 0x106604C4 -- SoundSet containing RAIN + SHOWER
local NATIVE_SHOWER_SOUND_HASH = 0xE72679D5 -- joaat("SHOWER")
local AUDIO_LISTENER_INTERVAL_SEC = 0.10 -- 10 Hz throttled listener for fallback WAV

-- Verified GTA VI 1.0.2.1 freestanding (`scen_cat_stand`) zero-prop upright standing scenarios + beach prop scenario
-- (zero hand props; avoids `stand_applysuntanlotion` 0x663E823F which spawns a lingering sunscreen tube prop,
-- and avoids `stand_inwater_edgeofpool` 0x65A77D70 which awkwardly leaned arms sideways on an invisible pool edge).
local INDOOR_SCENARIO_CANDIDATES: { number } = {
	0xC6315488, -- joaat("stand_wait") — live-proven prop-free relaxed upright standing under shower
	0x219B88D6, -- joaat("stand_generic") — live-proven prop-free freestanding standing fallback
}
local OUTDOOR_BEACH_SCENARIO_CANDIDATES: { number } = {
	0x5B1C6AD5, -- joaat("prop_beachshower_wash") — beach shower prop-bound scenario
	0xC6315488, -- joaat("stand_wait") — prop-free upright standing fallback
}
local SCENARIO_VERIFY_DELAY_SEC = 0.35
local WALK_AWAY_GRACE_SEC = 0.65
local STICK_CANCEL_DEADZONE = 0.35

-- Exclude player-worn attachments, ceiling lights, shared divider props, and global engine proxies.
local EXCLUDED_MODELS: { [string]: boolean } = {
	["0X434E1BC44DCEAB01"] = true, -- ceiling light emitter co-located with prop_am_light_ceiling_recessed_02a -- vise-validate: model-hash
	["0XA5F6DAD5DEBD5461"] = true, -- prop_am_light_ceiling_recessed_02a -- vise-validate: model-hash
	["0XEC4EA4D03B1F27EA"] = true, -- shared divider-wall prop between Stalls #10/#11 (NOT a shower valve!) -- vise-validate: model-hash
	["0XC6FA8AA85ABC6724"] = true, -- hardcoded game engine proxy (RVA 0x035CC1EE) -- vise-validate: model-hash
	["0X2DF6DCC030BA4177"] = true, -- player-worn attachment (~0.14m from player) -- vise-validate: model-hash
	["0X1B97E07448C99A4D"] = true, -- player-worn attachment (d=0.00m) -- vise-validate: model-hash
	["0X8D28A90E1DA5D260"] = true, -- player-worn attachment (d=0.00m) -- vise-validate: model-hash
	["0XAF1C624C4834319E"] = true, -- player-worn attachment Lucia (~0.16m) -- vise-validate: model-hash
	["0XFD8826F9926DCB1C"] = true, -- generic light emitter proxy -- vise-validate: model-hash
}

-- Tier 1 dedicated shower fixtures mapped to floor offset from prop pivot.
local PRIMARY_SHOWER_PROPS: { [string]: { floor_offset_z: number, wall_back_dist: number, label: string, needs_clutter: boolean?, is_beach_pole: boolean? } } = {
	["0XBFC97A94C006BBE8"] = { floor_offset_z = -2.81, wall_back_dist = 0.70, label = "overhead_shower_B" }, -- Spots #2,#3 communal gym shower -- vise-validate: model-hash
	["0X30951D502B07B4D2"] = { floor_offset_z = -1.72, wall_back_dist = 0.00, label = "wall_shower_bar_penthouse", needs_clutter = true }, -- Spot #15 wall shower bar (floor+1.72m) -- vise-validate: model-hash
	["0X8AB599A425F7F1DC"] = { floor_offset_z = 0.00, wall_back_dist = 0.00, label = "prop_am_beach_shower_01a", is_beach_pole = true }, -- Beach shower pole -- vise-validate: model-hash
}

-- Tier 2 co-located stall floor anchors (strictly requires bathroom clutter + tight valve distance).
local SECONDARY_STALL_PROPS: { [string]: { floor_offset_z: number, wall_back_dist: number, label: string } } = {
	["0X949C31E3A13272A2"] = { floor_offset_z = 0.00, wall_back_dist = 0.35, label = "stall_enclosure_A" }, -- Spots #6,#7,#15 (floor pivot) -- vise-validate: model-hash
	["0XBC8C7852750D8B19"] = { floor_offset_z = 0.00, wall_back_dist = 0.35, label = "stall_enclosure_B" }, -- Spots #6,#7,#15 (floor pivot) -- vise-validate: model-hash
	["0XC9805472AA5E4997"] = { floor_offset_z = -0.015, wall_back_dist = 0.00, label = "communal_stall_anchor" }, -- Spots #2,#3 (wall-base floor pivot) -- vise-validate: model-hash
}

-- Bathroom evidence clutter so vanity/wash props never falsely activate outside bathroom rooms.
local BATHROOM_CLUTTER_PROPS: { [string]: boolean } = {
	["0X61DCBCF5C99AC884"] = true, -- prop_am_towel_pile_4h_01a -- vise-validate: model-hash
	["0XDEC67C39107735D9"] = true, -- prop_am_towel_pile_6h_01a -- vise-validate: model-hash
	["0XE040B00A4AB9CB7A"] = true, -- prop_am_soap_bottle_02a -- vise-validate: model-hash
	["0X02BAB860DE318ADE"] = true, -- prop_am_lotion_body_pharaoh_01a -- vise-validate: model-hash
	["0XBBE3CAD3940B7162"] = true, -- prop_am_bleach_sanitox_01a -- vise-validate: model-hash
	["0X0978C492F2D2670D"] = true, -- prop_am_bleach_02a -- vise-validate: model-hash
	["0X5C7B5805ECD22F9D"] = true, -- prop_am_toiletroll_02a -- vise-validate: model-hash
	["0X4D6ECE33DC5EAC06"] = true, -- prop_am_clutter_toiletries_13a -- vise-validate: model-hash
	["0X72A819FADB1029E7"] = true, -- Spots #10,#11 stall base fixture -- vise-validate: model-hash
	["0XFBEB5D6E37BCABCF"] = true, -- Spots #4,#5 bathroom fixture -- vise-validate: model-hash
}

-- Verified stall centers (ceiling light / interior open space) & inward plumbing-wall normals
-- derived from all_spots.jsonl, vise_spot_logger.log, and live stall geometry across all 5 interiors.
-- GTA heading convention: 0 deg = +Y (North), 90 deg = -X (West), 180 deg = -Y (South), 270 deg = +X (East).
-- Inward normal from GTA heading: (wall_nx, wall_ny) = (-sin(hdg), cos(hdg)).
type FallbackSpot = {
	id: string,
	room_key: number?,
	floor_z: number,
	center_x: number, -- guaranteed open interior stall center (SHAPETEST ray origin!)
	center_y: number,
	valve_x: number, -- fallback valve XY on plumbing wall (if SHAPETEST misses)
	valve_y: number,
	wall_nx: number, -- unit vector pointing FROM plumbing wall INTO stall
	wall_ny: number,
	wall_hdg_deg: number,
	lat_offset: number?, -- lateral shift RIGHT along wall tangent (-wall_ny, wall_nx) from center to showerhead
	snap_bare_lat: number?, -- lateral shift for bare upper-wall SHAPETEST ray (avoids chrome rail collision)
	head_out: number?, -- perpendicular distance from bare upper wall to showerhead spray disc center
	head_above_floor: number?, -- exact Z height of showerhead spray disc above floor_z
}

local FALLBACK_SPOTS: { FallbackSpot } = {
	-- NB24_GYM_2_GFA_BESPOKE (0x86CE73241F87C368, room 0xB785CAC8, floor_z=6.286):
	-- Visually verified square overhead rain-showerhead is on SOUTH plumbing wall (-Y, inward normal 0 deg = +Y), dead-centered on stall X!
	{ id = "spot2_gym_locker_a", room_key = 0xB785CAC8, floor_z = 6.286, center_x = 1407.992, center_y = 1736.607, valve_x = 1407.992, valve_y = 1735.640, wall_nx = 0.0, wall_ny = 1.0, wall_hdg_deg = 0.0, lat_offset = 0.0, head_out = 0.36, head_above_floor = 2.15 },
	{ id = "spot3_gym_locker_b", room_key = 0xB785CAC8, floor_z = 6.286, center_x = 1406.637, center_y = 1736.607, valve_x = 1406.637, valve_y = 1735.640, wall_nx = 0.0, wall_ny = 1.0, wall_hdg_deg = 0.0, lat_offset = 0.0, head_out = 0.36, head_above_floor = 2.15 },
	{ id = "spot2_gym_locker_c_east", room_key = 0xB785CAC8, floor_z = 6.286, center_x = 1409.100, center_y = 1736.685, valve_x = 1409.850, valve_y = 1736.685, wall_nx = -1.0, wall_ny = 0.0, wall_hdg_deg = 90.0, lat_offset = 0.0, head_out = 0.34, head_above_floor = 2.15 },
	-- NB05_APT_1_F1A_BESPOKE (0x6AFC58C7F2B8C16C, rooms 0xF5498857 & 0x0393A4EB, floor_z=22.060):
	-- Visually verified chrome showerhead sits on opposite tiled wall (+0.766, -0.643; inward normal 50 deg = (-0.766, +0.643)), shifted -0.55m left of ceiling light.
	{ id = "spot6_venue_shower_a", room_key = 0xF5498857, floor_z = 22.060, center_x = 1485.217, center_y = 2643.170, valve_x = 1486.095, valve_y = 2643.151, wall_nx = -0.766, wall_ny = 0.643, wall_hdg_deg = 50.0, lat_offset = -0.55, snap_bare_lat = 0.0, head_out = 0.28, head_above_floor = 1.92 },
	{ id = "spot7_venue_shower_b", room_key = 0x0393A4EB, floor_z = 22.060, center_x = 1488.899, center_y = 2640.081, valve_x = 1489.777, valve_y = 2640.062, wall_nx = -0.766, wall_ny = 0.643, wall_hdg_deg = 50.0, lat_offset = -0.55, snap_bare_lat = 0.0, head_out = 0.28, head_above_floor = 1.92 },
	-- NM09_GYM_1_GFA (0xB4F9D1D9D4238915, room 0x10BC07D0, floor_z=2.191):
	-- Laser + front/side close-up verified: bare upper tiled wall is 1.008m along 340 deg (+0.342,+0.940);
	-- chrome rain-shower disc centers sit at lat=+0.065m (Stall A) and +0.165m (Stall B) along tangent (+0.940,-0.342),
	-- out=0.345m from bare upper wall, z=floor_z+2.065m (snap_bare_lat=-0.25m avoids the chrome riser rail collision box!).
	{ id = "spot10_spa_shower_a", room_key = 0x10BC07D0, floor_z = 2.191, center_x = -357.953, center_y = 1500.898, valve_x = -357.574, valve_y = 1501.748, wall_nx = -0.342, wall_ny = -0.940, wall_hdg_deg = 160.0, lat_offset = 0.065, snap_bare_lat = -0.25, head_out = 0.345, head_above_floor = 2.065 },
	{ id = "spot11_spa_shower_b", room_key = 0x10BC07D0, floor_z = 2.191, center_x = -356.732, center_y = 1500.453, valve_x = -356.259, valve_y = 1501.269, wall_nx = -0.342, wall_ny = -0.940, wall_hdg_deg = 160.0, lat_offset = 0.165, snap_bare_lat = -0.25, head_out = 0.345, head_above_floor = 2.065 },
	-- DN32C_GYM_1_GFA (0xE1EF4992A98DF4BB, rooms 0x9F506139 Jason & 0x91E0C65A Lucia, floor_z=1.971): visually verified showerhead +0.58m right on green-tile wall, z=+1.93m
	{ id = "spot12_club_shower_a", room_key = 0x9F506139, floor_z = 1.971, center_x = -845.160, center_y = -558.096, valve_x = -845.890, valve_y = -558.893, wall_nx = 0.174, wall_ny = 0.985, wall_hdg_deg = 350.0, lat_offset = 0.58, snap_bare_lat = 0.0, head_out = 0.28, head_above_floor = 1.93 },
	{ id = "spot13_club_shower_b", room_key = 0x91E0C65A, floor_z = 1.971, center_x = -844.541, center_y = -550.772, valve_x = -844.420, valve_y = -550.150, wall_nx = -0.174, wall_ny = -0.985, wall_hdg_deg = 170.0, lat_offset = 0.0, head_out = 0.28, head_above_floor = 1.93 },
	-- DS09_APT_1_F1A_BESPOKE (0xD2D03D3546702A73, rooms 0xA79140CB & 0xE8B17F65, floor_z=35.505): visually verified showerhead -0.65m left on beige-tile wall, z=+1.90m
	{ id = "spot14_penthouse_bath_a", room_key = 0xA79140CB, floor_z = 35.505, center_x = -1022.070, center_y = -972.190, valve_x = -1021.619, valve_y = -972.354, wall_nx = -0.940, wall_ny = 0.342, wall_hdg_deg = 70.0, lat_offset = 0.0, head_out = 0.28, head_above_floor = 1.90 },
	{ id = "spot15_penthouse_shower", room_key = 0xE8B17F65, floor_z = 35.505, center_x = -1027.753, center_y = -977.535, valve_x = -1028.043, valve_y = -976.429, wall_nx = -0.342, wall_ny = -0.940, wall_hdg_deg = 160.0, lat_offset = -0.65, snap_bare_lat = 0.0, head_out = 0.28, head_above_floor = 1.90 },
}

local NULL_U64 = "0x0000000000000000"
local ZERO_HANDLE = string.rep("\0", 16)

type ShowerCandidate = {
	id: string,
	valve_x: number,
	valve_y: number,
	valve_z: number,
	head_x: number,
	head_y: number,
	head_z: number,
	stand_x: number,
	stand_y: number,
	floor_z: number,
	wall_nx: number,
	wall_ny: number,
	wall_hdg_deg: number,
	dist_2d: number,
	source: string,
	snap_hit: boolean,
	is_beach_pole: boolean,
}

-- Reusable 16B-aligned buffers for SHAPETEST::GET_SHAPE_TEST_RESULT (zero per-tick heap churn).
local st_buf_hit = buffer.create(4)
local st_buf_end = buffer.create(16)
local st_buf_norm = buffer.create(16)
local st_buf_ent = buffer.create(16)

local elapsed_sec = 0.0
local next_scan_sec = SCAN_INTERVAL_SEC
local next_warn_sec = 0.0

local active = false
local active_valve_x = 0.0
local active_valve_y = 0.0
local active_valve_z = 0.0
local active_head_x = 0.0
local active_head_y = 0.0
local active_head_z = 0.0
local active_stand_x = 0.0
local active_stand_y = 0.0
local active_floor_z = 0.0
local active_wall_hdg_deg = 0.0
local active_is_beach_pole = false
local active_started_sec = 0.0
local next_clean_sec = 0.0
local next_heartbeat_sec = 0.0

-- PTFX async streaming state
local active_ptfx_handle: number? = nil
local active_steam_handle: number? = nil
local ptfx_stage = 0 -- 0=init, 1=loading scr_water, 2=loading anm_liquid(+anm_smoke), 3=running, 4=failed
local ptfx_stage_started_sec = 0.0
local ptfx_using_anm_liquid = false
local steam_requested = false
local steam_req_started_sec = 0.0
local steam_done = false
local requested_ptfx_dicts: { [number]: boolean } = {}

-- Audio state (native primary + glitch-free WAV fallback)
local native_soundset_handle: number? = nil
local native_sound_handle: number? = nil
local native_audio_failed = false
local fallback_audio_id: number? = nil
local fallback_audio_failed = false
local next_listener_sec = 0.0

-- Outfit snapshot & real streaming undress/re-dress state (Modmee v0.42.0+bugfix8 compatible)
local outfit_swapped = false
local saved_outfit_who = 0
local saved_outfit_hash = 0
local saved_outfit_coll: number? = nil
local pending_naked_coll: number? = nil
local pending_naked_apply_at = 0.0
local pending_naked_deadline = 0.0
local naked_applied = false

-- Non-blocking deferred re-dress (also survives damage/death/cutscene/arrest until ped recovers)
local restore_pending = false
local restore_who = 0
local restore_hash = 0
local restore_coll: number? = nil
local restore_deadline = 0.0
local restore_hard_deadline = 0.0
local restore_applied = false
local restore_release_at = 0.0

-- Verified indoor shower-washing scenario state
local scenario_launched = false
local scenario_confirmed = false
local scenario_failed = false
local scenario_cand_idx = 1
local scenario_launch_sec = 0.0
local scenario_first_launch_sec = 0.0

local current_candidate: ShowerCandidate? = nil
local tracked_ped: string? = nil
local prev_health: number? = nil
local prev_damaged_by_ped = false
local ped_hidden_sec = 0.0
local ped_hidden_latched = false
local prompt_handle: any = nil
local prompt_was_active = false

local function log_info(msg: string)
	vise.log(LOG_PREFIX .. msg)
end

local function log_warn(msg: string)
	if elapsed_sec < next_warn_sec then
		return
	end
	next_warn_sec = elapsed_sec + 10.0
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

local function is_valid_coll(c: any): boolean
	if not is_finite_number(c) then
		return false
	end
	local n = math.floor(c :: number)
	if n <= 0 or n == 0xFFFFFFFF then
		return false
	end
	return (n % 65536) ~= 0xFFFF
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

local function to_i32(u: number): number
	local n = math.floor(u) % 4294967296
	if n >= 2147483648 then
		return n - 4294967296
	end
	return n
end

local function clamp(v: number, lo: number, hi: number): number
	if v < lo then
		return lo
	end
	if v > hi then
		return hi
	end
	return v
end

local function normalize_rad(r: number): number
	local two_pi = 2.0 * math.pi
	local v = r % two_pi
	if v < 0.0 then
		v += two_pi
	end
	return v
end

local function dir_from_gta_hdg_rad(hdg_rad: number): (number, number)
	return -math.sin(hdg_rad), math.cos(hdg_rad)
end

local function gta_hdg_deg_from_dir(dx: number, dy: number): number
	-- GTA heading: 0=+Y, 90=-X, 180=-Y, 270=+X => hdg = atan2(-dx, dy)
	local deg = math.deg(math.atan2(-dx, dy)) % 360.0
	if deg < 0.0 then
		deg += 360.0
	end
	return deg
end

local function safe_call(name: string, sig: string, ...: any): (boolean, ...any)
	local ok, r1, r2, r3, r4 = pcall(vise.native.call, name, sig, ...)
	if not ok then
		log_warn(name .. " failed: " .. tostring(r1))
		return false, nil
	end
	return true, r1, r2, r3, r4
end

local function input_is_down(key: string): boolean
	if not vise or not vise.input or not vise.input.is_down then
		return false
	end
	local ok, v = pcall(vise.input.is_down, key)
	return ok and v == true
end

local function pad_axis_active(axis: string): boolean
	if not vise or not vise.input or not vise.input.pad_axis then
		return false
	end
	local ok, v = pcall(vise.input.pad_axis, axis)
	return ok and is_finite_number(v) and math.abs(v :: number) > STICK_CANCEL_DEADZONE
end

local function is_paused(): boolean
	local ok, flags = safe_call("MISC::_GET_PAUSE_STATE_FLAGS", "->u32")
	return ok and is_finite_number(flags) and math.floor(flags :: number) ~= 0
end

local function is_walk_away_input_pressed(): boolean
	if is_paused() then
		return false
	end
	return input_is_down("W")
		or input_is_down("A")
		or input_is_down("S")
		or input_is_down("D")
		or pad_axis_active("LX")
		or pad_axis_active("LY")
end

local function emit_shower_event(is_on: boolean)
	if vise and vise.events and vise.events.emit then
		pcall(vise.events.emit, "gym_showers:state", {
			active = is_on,
			x = if is_on then active_head_x else nil,
			y = if is_on then active_head_y else nil,
			z = if is_on then active_head_z else nil,
		})
	end
end

-- ============================================================================
-- Stall-center SHAPETEST wall-snap (primary plumbing wall ray + 3 orthogonal fallbacks)
-- ============================================================================
local function cast_single_wall_ray(
	ped: string,
	sx: number,
	sy: number,
	sz: number,
	dir_x: number,
	dir_y: number
): (boolean, number, number, number, number, number)
	local ex = sx + dir_x * WALL_SNAP_PROBE_M
	local ey = sy + dir_y * WALL_SNAP_PROBE_M
	local ok_st, handle_raw = safe_call(
		"SHAPETEST::START_EXPENSIVE_SYNCHRONOUS_SHAPE_TEST_LOS_PROBE",
		"v3,v3,i32,h,i32->i32",
		sx,
		sy,
		sz,
		ex,
		ey,
		sz,
		WALL_SNAP_FLAGS,
		ped,
		WALL_SNAP_OPTIONS
	)
	if not ok_st or not is_finite_number(handle_raw) or math.floor(handle_raw :: number) <= 0 then
		return false, 0.0, 0.0, 0.0, 0.0, 999.0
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
	if not ok_res or not is_finite_number(status_raw) or math.floor(status_raw :: number) ~= 2 or buffer.readi32(st_buf_hit, 0) == 0 then
		return false, 0.0, 0.0, 0.0, 0.0, 999.0
	end

	local hx = buffer.readf32(st_buf_end, 0)
	local hy = buffer.readf32(st_buf_end, 4)
	local nhx = buffer.readf32(st_buf_norm, 0)
	local nhy = buffer.readf32(st_buf_norm, 4)
	local nhz = buffer.readf32(st_buf_norm, 8)
	if not is_finite_number(hx) or not is_finite_number(hy) then
		return false, 0.0, 0.0, 0.0, 0.0, 999.0
	end
	if is_finite_number(nhz) and math.abs(nhz) > 0.40 then
		return false, 0.0, 0.0, 0.0, 0.0, 999.0
	end

	local dist = math.sqrt((hx - sx) * (hx - sx) + (hy - sy) * (hy - sy))
	if dist < WALL_SNAP_MIN_DIST_M or dist > WALL_SNAP_MAX_DIST_M then
		return false, 0.0, 0.0, 0.0, 0.0, 999.0
	end

	-- Inward wall normal points back toward stall center (opposite of cast direction).
	local wnx = -dir_x
	local wny = -dir_y
	if is_finite_number(nhx) and is_finite_number(nhy) then
		local nlen = math.sqrt(nhx * nhx + nhy * nhy)
		if nlen > 0.5 and (nhx * (-dir_x) + nhy * (-dir_y)) > 0.25 then
			wnx = nhx / nlen
			wny = nhy / nlen
		end
	end
	return true, hx, hy, wnx, wny, dist
end

local function snap_valve_and_nozzle_to_wall(
	ped: string,
	probe_x: number,
	probe_y: number,
	floor_z: number,
	default_vx: number,
	default_vy: number,
	nx: number,
	ny: number,
	hdg_deg: number,
	allow_ortho_fallback: boolean?,
	lat_offset: number?,
	snap_bare_lat: number?,
	head_out: number?,
	head_above_floor: number?
): (number, number, number, number, number, number, number, number, number, number, number, boolean)
	local valve_z = floor_z + VALVE_ABOVE_FLOOR_M
	local eff_head_above = if head_above_floor ~= nil then head_above_floor else NOZZLE_ABOVE_FLOOR_M
	local eff_head_out = if head_out ~= nil then head_out else NOZZLE_OUT_FROM_WALL_M
	local nozzle_z = math.max(floor_z + eff_head_above, floor_z + MIN_NOZZLE_ABOVE_FEET_M)

	local len2 = math.sqrt(nx * nx + ny * ny)
	local unx = if len2 > 0.01 then nx / len2 else 0.0
	local uny = if len2 > 0.01 then ny / len2 else 1.0
	-- Wall tangent pointing RIGHT when facing plumbing wall (-unx, -uny): cross(fwd, up) = (-uny, unx)
	local tx = -uny
	local ty = unx
	local eff_lat = if lat_offset ~= nil then lat_offset else 0.0
	local ray_lat = if snap_bare_lat ~= nil then snap_bare_lat else eff_lat

	-- 1. Primary ray from open stall center at showerhead height (bare upper tiled wall!) directly
	--    toward configured plumbing wall (-unx, -uny). Using nozzle_z + snap_bare_lat avoids lower
	--    tile ledges and chrome rail collision boxes that would otherwise push the nozzle forward.
	local ray_sx = probe_x + tx * ray_lat
	local ray_sy = probe_y + ty * ray_lat
	local hit, hx, hy, wnx, wny, hit_dist = cast_single_wall_ray(ped, ray_sx, ray_sy, nozzle_z, -unx, -uny)

	-- 2. For unknown dynamic props ONLY (allow_ortho_fallback == true), probe the 3 other orthogonal
	--    wall directions if primary misses. Known FALLBACK_SPOTS disable orthogonal fallback so side
	--    divider walls or glass doors 0.65m away never hijack the plumbing wall!
	if not hit and allow_ortho_fallback == true then
		local best_dist = 999.0
		local alt_dirs = {
			{ -uny, unx }, -- +90 deg
			{ uny, -unx }, -- -90 deg
			{ unx, uny }, -- opposite wall
		}
		for _, d in ipairs(alt_dirs) do
			local ah, ahx, ahy, awnx, awny, adist = cast_single_wall_ray(ped, probe_x, probe_y, valve_z, d[1], d[2])
			if ah and adist < best_dist then
				hit = true
				hx = ahx
				hy = ahy
				wnx = awnx
				wny = awny
				best_dist = adist
				hit_dist = adist
			end
		end
	end

	if hit then
		-- Project bare upper wall hit point along the hit wall's tangent onto the exact showerhead lateral line (eff_lat):
		local wx = hx
		local wy = hy
		if snap_bare_lat ~= nil and math.abs(eff_lat - ray_lat) > 0.001 then
			local wtx = -wny
			local wty = wnx
			wx = hx + wtx * (eff_lat - ray_lat)
			wy = hy + wty * (eff_lat - ray_lat)
		end
		local vx = wx + wnx * VALVE_OUT_FROM_WALL_M
		local vy = wy + wny * VALVE_OUT_FROM_WALL_M
		local nx_pos = wx + wnx * eff_head_out
		local ny_pos = wy + wny * eff_head_out
		local stx = wx + wnx * STAND_OUT_FROM_WALL_M
		local sty = wy + wny * STAND_OUT_FROM_WALL_M
		local wdeg = gta_hdg_deg_from_dir(wnx, wny)
		return vx, vy, valve_z, nx_pos, ny_pos, nozzle_z, stx, sty, wnx, wny, wdeg, true
	end

	local fallback_nx = default_vx + unx * (eff_head_out - VALVE_OUT_FROM_WALL_M)
	local fallback_ny = default_vy + uny * (eff_head_out - VALVE_OUT_FROM_WALL_M)
	local fallback_stx = default_vx + unx * (STAND_OUT_FROM_WALL_M - VALVE_OUT_FROM_WALL_M)
	local fallback_sty = default_vy + uny * (STAND_OUT_FROM_WALL_M - VALVE_OUT_FROM_WALL_M)
	return default_vx, default_vy, valve_z, fallback_nx, fallback_ny, nozzle_z, fallback_stx, fallback_sty, unx, uny, hdg_deg, false
end

-- ============================================================================
-- PTFX management (faucet-only scr_water / anm_liquid + anm_smoke, RADIANS rotation)
-- ============================================================================
local function request_ptfx_dict_once(dict_hash: number)
	if not requested_ptfx_dicts[dict_hash] then
		requested_ptfx_dicts[dict_hash] = true
		safe_call("STREAMING::REQUEST_NAMED_PTFX_ASSET", "u32->", dict_hash)
	end
end

local function release_all_ptfx_dicts(allow_natives: boolean)
	if allow_natives then
		for dict_hash, _ in pairs(requested_ptfx_dicts) do
			safe_call("STREAMING::REMOVE_NAMED_PTFX_ASSET", "u32->", dict_hash)
		end
	end
	requested_ptfx_dicts = {}
end

local function stop_single_ptfx(handle: number?, allow_natives: boolean)
	if handle == nil or not allow_natives then
		return
	end
	local ok_ex, exists = safe_call("GRAPHICS::DOES_PARTICLE_FX_LOOPED_EXIST", "i32->b", handle)
	if ok_ex and exists == true then
		safe_call("GRAPHICS::STOP_PARTICLE_FX_LOOPED", "i32->", handle)
	end
end

local function stop_ptfx(allow_natives: boolean)
	local wh = active_ptfx_handle
	local sh = active_steam_handle
	active_ptfx_handle = nil
	active_steam_handle = nil
	ptfx_stage = 0
	ptfx_stage_started_sec = 0.0
	ptfx_using_anm_liquid = false
	steam_requested = false
	steam_req_started_sec = 0.0
	steam_done = false
	stop_single_ptfx(wh, allow_natives)
	stop_single_ptfx(sh, allow_natives)
	release_all_ptfx_dicts(allow_natives)
end

local function start_faucet_water_ptfx(dict_hash: number, eff_hash: number, apply_scr_evos: boolean): boolean
	-- Binary-verified PTFX_SetRot_01180580 takes RADIANS (zero deg->rad conversion in engine!).
	-- Authored local +Z points straight UP; rot_x = -pi + tilt_rad aims water STRAIGHT DOWN
	-- (& 15 deg out into the stall) and aims scr_liquid_water_shower's local -Y steam (+0.3m) INTO the stall.
	local rot_x = -math.pi + (if active_is_beach_pole then 0.0 else PTFX_WALL_TILT_RAD)
	local rot_y = 0.0
	local rot_z = math.rad(active_wall_hdg_deg)

	safe_call("GRAPHICS::USE_PARTICLE_FX_ASSET", "u32->", dict_hash)
	local ok_st, h_raw = safe_call(
		"GRAPHICS::_START_PTFX_LOOPED_AT_COORD",
		"i32,v3,v3,f32,b,b,b,b,i32->i32",
		to_i32(eff_hash),
		active_head_x,
		active_head_y,
		active_head_z,
		rot_x,
		rot_y,
		rot_z,
		PTFX_WATER_SCALE,
		false,
		false,
		false,
		false,
		0
	)
	if ok_st and is_finite_number(h_raw) and math.floor(h_raw :: number) > 0 then
		local h = math.floor(h_raw :: number)
		active_ptfx_handle = h
		if apply_scr_evos then
			safe_call("GRAPHICS::SET_PARTICLE_FX_LOOPED_EVOLUTION", "i32,u32,f32->", h, EVO_SPREAD, 0.35)
			safe_call("GRAPHICS::SET_PARTICLE_FX_LOOPED_EVOLUTION", "i32,u32,f32->", h, EVO_PRESSURE, 0.75)
			safe_call("GRAPHICS::SET_PARTICLE_FX_LOOPED_EVOLUTION", "i32,u32,f32->", h, EVO_STEAM, 0.55)
		end
		log_info(string.format(
			"PTFX started (dict=0x%08X eff=0x%08X rot=%.3f,%.3f,%.3f scale=%.2f handle=%d)",
			dict_hash,
			eff_hash,
			rot_x,
			rot_y,
			rot_z,
			PTFX_WATER_SCALE,
			h
		))
		return true
	end
	return false
end

local function ensure_anm_steam_running()
	if steam_done then
		return
	end
	if active_steam_handle ~= nil then
		local ok_ex, exists = safe_call("GRAPHICS::DOES_PARTICLE_FX_LOOPED_EXIST", "i32->b", active_steam_handle)
		if ok_ex and exists == true then
			return
		end
		active_steam_handle = nil
	end
	if not steam_requested then
		steam_requested = true
		steam_req_started_sec = elapsed_sec
		request_ptfx_dict_once(PTFX_DICT_ANM_SMOKE)
	end
	local ok_ld, loaded = safe_call("STREAMING::HAS_NAMED_PTFX_ASSET_LOADED", "u32->b", PTFX_DICT_ANM_SMOKE)
	if ok_ld and loaded == true then
		safe_call("GRAPHICS::USE_PARTICLE_FX_ASSET", "u32->", PTFX_DICT_ANM_SMOKE)
		local ok_st, h_raw = safe_call(
			"GRAPHICS::_START_PTFX_LOOPED_AT_COORD",
			"i32,v3,v3,f32,b,b,b,b,i32->i32",
			to_i32(PTFX_EFF_ANM_STEAM),
			active_head_x,
			active_head_y,
			active_head_z - 0.50,
			0.0,
			0.0,
			math.rad(active_wall_hdg_deg),
			PTFX_STEAM_SCALE,
			false,
			false,
			false,
			false,
			0
		)
		if ok_st and is_finite_number(h_raw) and math.floor(h_raw :: number) > 0 then
			active_steam_handle = math.floor(h_raw :: number)
		else
			steam_done = true
		end
	elseif (elapsed_sec - steam_req_started_sec) > PTFX_LOAD_TIMEOUT_SEC then
		steam_done = true
	end
end

local function ensure_ptfx_running()
	if ptfx_stage == 4 then
		return
	end

	-- Keep active water PTFX alive if already running
	if ptfx_stage == 3 then
		if active_ptfx_handle ~= nil then
			local ok_ex, exists = safe_call("GRAPHICS::DOES_PARTICLE_FX_LOOPED_EXIST", "i32->b", active_ptfx_handle)
			if not ok_ex or exists ~= true then
				active_ptfx_handle = nil
			end
		end
		if active_ptfx_handle == nil then
			if ptfx_using_anm_liquid then
				if not start_faucet_water_ptfx(PTFX_DICT_ANM_LIQUID, PTFX_EFF_ANM_SHOWER, false) then
					ptfx_stage = 4
				end
			else
				if not start_faucet_water_ptfx(PTFX_DICT_SCR_WATER, PTFX_EFF_SCR_SHOWER, true) then
					ptfx_stage = 2
					ptfx_stage_started_sec = elapsed_sec
					request_ptfx_dict_once(PTFX_DICT_ANM_LIQUID)
				end
			end
		end
		if ptfx_using_anm_liquid and ptfx_stage == 3 then
			ensure_anm_steam_running()
		end
		return
	end

	-- Stage 0 -> 1: request primary `scr_water` (all-in-one faucet stream + steam)
	if ptfx_stage == 0 then
		ptfx_stage = 1
		ptfx_stage_started_sec = elapsed_sec
		request_ptfx_dict_once(PTFX_DICT_SCR_WATER)
	end

	-- Stage 1: poll `scr_water` until loaded (bounded timeout before falling back to `anm_liquid`)
	if ptfx_stage == 1 then
		local ok_ld, loaded = safe_call("STREAMING::HAS_NAMED_PTFX_ASSET_LOADED", "u32->b", PTFX_DICT_SCR_WATER)
		if ok_ld and loaded == true then
			if start_faucet_water_ptfx(PTFX_DICT_SCR_WATER, PTFX_EFF_SCR_SHOWER, true) then
				ptfx_using_anm_liquid = false
				ptfx_stage = 3
				return
			end
			ptfx_stage = 2
			ptfx_stage_started_sec = elapsed_sec
			request_ptfx_dict_once(PTFX_DICT_ANM_LIQUID)
		elseif (elapsed_sec - ptfx_stage_started_sec) > PTFX_LOAD_TIMEOUT_SEC then
			log_info("scr_water PTFX dict load timed out; falling back to anm_liquid")
			ptfx_stage = 2
			ptfx_stage_started_sec = elapsed_sec
			request_ptfx_dict_once(PTFX_DICT_ANM_LIQUID)
		end
	end

	-- Stage 2: poll secondary `anm_liquid` (+ `anm_smoke` for standalone steam)
	if ptfx_stage == 2 then
		local ok_ld, loaded = safe_call("STREAMING::HAS_NAMED_PTFX_ASSET_LOADED", "u32->b", PTFX_DICT_ANM_LIQUID)
		if ok_ld and loaded == true then
			if start_faucet_water_ptfx(PTFX_DICT_ANM_LIQUID, PTFX_EFF_ANM_SHOWER, false) then
				ptfx_using_anm_liquid = true
				ptfx_stage = 3
				ensure_anm_steam_running()
				return
			end
			ptfx_stage = 4
			log_info("faucet PTFX unavailable in scr_water/anm_liquid; continuing with wetness + audio")
		elseif (elapsed_sec - ptfx_stage_started_sec) > PTFX_LOAD_TIMEOUT_SEC then
			ptfx_stage = 4
			log_info("anm_liquid PTFX dict load timed out; continuing with wetness + audio")
		end
	end
end

-- ============================================================================
-- Real Outfit Undress & Guaranteed 1:1 Re-dress (0x019E4E60 -> S_APPLY_OUTFIT)
-- ============================================================================
local function release_collection_safe(coll: number?, allow_natives: boolean)
	if coll == nil or not allow_natives then
		return
	end
	if is_valid_coll(coll) then
		safe_call("MISC::_RELEASE_OUTFIT_COLLECTION", "u32->", coll)
	end
end

local function try_apply_loaded_collection(coll: number, ped: string): (boolean, boolean)
	if not is_valid_coll(coll) then
		return false, false
	end
	local ok_req, req = safe_call("MISC::_GET_APPEARANCE_OF_OUTFIT_COLLECTION", "u32->h", coll)
	if not ok_req or not is_valid_handle(req) then
		return false, false
	end
	local ok_ld, loaded = safe_call("MISC::_HAS_OUTFIT_REQUEST_LOADED", "h->b", req)
	if not ok_ld or loaded ~= true then
		return false, false
	end
	local ok_ap, applied = safe_call("INVENTORY::_APPLY_INVENTORY_ITEM_TO_PED", "h,h,b->b", ped, req, false)
	return true, (ok_ap and applied == true)
end

local function is_ped_alive(ped: string?): boolean
	if ped == nil or not is_valid_handle(ped) then
		return false
	end
	local ok_ex, exists = safe_call("ENTITY::DOES_ENTITY_EXIST", "h->b", ped)
	if not ok_ex or exists ~= true then
		return false
	end
	local ok_dead, dead = safe_call("ENTITY::IS_ENTITY_DEAD", "h->b", ped)
	return ok_dead and dead == false
end

local function clear_restore_state()
	restore_pending = false
	restore_who = 0
	restore_hash = 0
	restore_coll = nil
	restore_deadline = 0.0
	restore_hard_deadline = 0.0
	restore_applied = false
	restore_release_at = 0.0
end

local function finalize_pending_restore(allow_natives: boolean, force_now: boolean, player_idx: number?)
	if not restore_pending then
		return
	end
	local who = restore_who
	local prev_hash = restore_hash
	local sc = restore_coll

	if not allow_natives then
		clear_restore_state()
		return
	end

	-- Phase 2: S_APPLY_OUTFIT already succeeded; keep 0xA714BF1A armed for ~80ms so Modmee stays
	-- yielded until the outfit swap settles, then release the collection and restore prev_hash.
	if restore_applied then
		if not force_now and elapsed_sec < restore_release_at then
			return
		end
		clear_restore_state()
		release_collection_safe(sc, true)
		if who ~= 0 and prev_hash ~= 0 then
			safe_call("PERSCHAR::_SET_ACTIVE_PERSCHAR_OUTFIT_HASH", "u32,u32,b->", who, prev_hash, false)
			log_info(string.format("re-dressed to saved outfit 0x%08X (applied=true)", prev_hash))
		end
		emit_shower_event(false)
		return
	end

	local ped_ok = is_ped_alive(tracked_ped)
	local who_matches = true
	if ped_ok and who ~= 0 and player_idx ~= nil then
		local ok_who, cur_who_raw = safe_call("PLAYER::_GET_PLAYER_CHARACTER_HASH", "i32->u32", player_idx :: number)
		if ok_who and is_finite_number(cur_who_raw) then
			who_matches = (math.floor(cur_who_raw :: number) == who)
		end
	end

	local applied = false
	if sc ~= nil and ped_ok and who_matches then
		local is_ready, did_apply = try_apply_loaded_collection(sc, tracked_ped :: string)
		if is_ready then
			applied = did_apply
			if did_apply and not force_now then
				restore_applied = true
				restore_release_at = elapsed_sec + RESTORE_SETTLE_DELAY_SEC
				return
			end
		elseif not force_now and elapsed_sec < restore_deadline then
			-- Still streaming saved_coll while 0xA714BF1A keeps Modmee yielded; poll again next tick.
			return
		end
	elseif not force_now and elapsed_sec < restore_hard_deadline then
		-- Ped is currently dead/respawning/cutscene/switched: keep restore_coll alive until a living
		-- ped matching restore_who returns to freeroam, and push the stream deadline out cleanly.
		restore_deadline = math.max(restore_deadline, elapsed_sec + RESTORE_LOAD_TIMEOUT_SEC)
		return
	end

	clear_restore_state()
	release_collection_safe(sc, true)
	if who ~= 0 and prev_hash ~= 0 then
		safe_call("PERSCHAR::_SET_ACTIVE_PERSCHAR_OUTFIT_HASH", "u32,u32,b->", who, prev_hash, false)
		log_info(string.format("re-dressed to saved outfit 0x%08X (applied=%s)", prev_hash, tostring(applied)))
	end
	emit_shower_event(false)
end

local function begin_undress_for_shower(ped: string, player_idx: number)
	-- MUST-FIX C1: Never drop/overwrite an in-flight saved outfit restore on quick re-enter;
	-- refuse undress until restore_pending completes cleanly so saved clothes are never lost!
	if restore_pending then
		log_info("skipping undress while previous outfit restore is still settling")
		return
	end
	if outfit_swapped or not is_ped_alive(ped) then
		return
	end
	local ok_who, who_raw = safe_call("PLAYER::_GET_PLAYER_CHARACTER_HASH", "i32->u32", player_idx)
	local who = if ok_who and is_finite_number(who_raw) then math.floor(who_raw :: number) else 0
	if who ~= PERSCHAR_JASON and who ~= PERSCHAR_LUCIA then
		return
	end
	local ok_cur, cur_raw = safe_call("PERSCHAR::_GET_ACTIVE_PERSCHAR_OUTFIT_HASH", "u32,b->u32", who, false)
	local cur_hash = if ok_cur and is_finite_number(cur_raw) then math.floor(cur_raw :: number) else 0
	if cur_hash == 0 or cur_hash == SHOWER_OUTFIT_HASH then
		return
	end

	-- 1. Snapshot exact current outfit (preserves vanilla + Modmee + ExtendedShops clothes 1:1)
	--    and immediately pre-stream it via VISE::_LOAD_OUTFIT_COLLECTION so re-dress is instant!
	local ok_sc, sc_raw = safe_call("MISC::_REQUEST_OUTFIT_COLLECTION", "->u32")
	local sc = if ok_sc and is_valid_coll(sc_raw) then math.floor(sc_raw :: number) else nil
	if sc == nil then
		log_warn("could not allocate saved outfit collection; skipping undress")
		return
	end
	local ok_cp, copied = safe_call("MISC::_COPY_PED_OUTFIT_TO_COLLECTION", "h,u32->b", ped, sc)
	if not ok_cp or copied ~= true then
		release_collection_safe(sc, true)
		log_warn("could not snapshot current ped outfit; skipping undress")
		return
	end
	local ok_ld_sc, sc_streamed = safe_call("VISE::_LOAD_OUTFIT_COLLECTION", "i32->b", to_i32(sc :: number))
	if not ok_ld_sc or sc_streamed ~= true then
		release_collection_safe(sc, true)
		log_warn("VISE::_LOAD_OUTFIT_COLLECTION declined saved outfit collection; skipping undress")
		return
	end

	-- 2. Build naked appearance-only collection (binary-verified 0x01AD8E10 + IS_APPEARANCE_SLOT
	--    0x011D6060 keeps head/hair/eyes/skin/makeup/tattoos/body hair/FP arms & strips all clothes!)
	local ok_nc, nc_raw = safe_call("MISC::_REQUEST_OUTFIT_COLLECTION", "->u32")
	local nc = if ok_nc and is_valid_coll(nc_raw) then math.floor(nc_raw :: number) else nil
	if nc == nil then
		release_collection_safe(sc, true)
		log_warn("could not allocate naked appearance collection; skipping undress")
		return
	end
	local ok_app, app_copied = safe_call("MISC::_COPY_APPEARANCE_OF_PED_TO_OUTFIT_COLLECTION", "h,u32->b", ped, nc)
	if not ok_app or app_copied ~= true then
		release_collection_safe(nc, true)
		release_collection_safe(sc, true)
		log_warn("could not copy ped appearance collection; skipping undress")
		return
	end
	local ok_ld_nc, nc_streamed = safe_call("VISE::_LOAD_OUTFIT_COLLECTION", "i32->b", to_i32(nc :: number))
	if not ok_ld_nc or nc_streamed ~= true then
		release_collection_safe(nc, true)
		release_collection_safe(sc, true)
		log_warn("VISE::_LOAD_OUTFIT_COLLECTION declined naked collection; skipping undress")
		return
	end

	-- 3. Arm vanilla shower slot 0xA714BF1A FIRST so Modmee arms activity_holds_target + activity_hold_body,
	--    then poll _HAS_OUTFIT_REQUEST_LOADED and apply via INVENTORY::_APPLY_INVENTORY_ITEM_TO_PED (~50 ms later).
	if safe_call("PERSCHAR::_SET_ACTIVE_PERSCHAR_OUTFIT_HASH", "u32,u32,b->", who, SHOWER_OUTFIT_HASH, false) then
		saved_outfit_who = who
		saved_outfit_hash = cur_hash
		saved_outfit_coll = sc
		pending_naked_coll = nc
		pending_naked_apply_at = elapsed_sec + UNDRESS_APPLY_DELAY_SEC
		pending_naked_deadline = elapsed_sec + OUTFIT_LOAD_TIMEOUT_SEC
		naked_applied = false
		outfit_swapped = true
	else
		release_collection_safe(nc, true)
		release_collection_safe(sc, true)
	end
end

local function tick_pending_undress(ped: string)
	if pending_naked_coll == nil or elapsed_sec < pending_naked_apply_at then
		return
	end
	local nc = pending_naked_coll :: number
	local is_ready, did_apply = try_apply_loaded_collection(nc, ped)
	if is_ready then
		pending_naked_coll = nil
		release_collection_safe(nc, true)
		if did_apply then
			naked_applied = true
			log_info(string.format(
				"undressed via INVENTORY::_APPLY_INVENTORY_ITEM_TO_PED + vanilla shower outfit 0x%08X (saved prev=0x%08X)",
				SHOWER_OUTFIT_HASH,
				saved_outfit_hash
			))
		else
			log_warn("INVENTORY::_APPLY_INVENTORY_ITEM_TO_PED returned false for naked collection")
		end
	elseif elapsed_sec >= pending_naked_deadline then
		pending_naked_coll = nil
		release_collection_safe(nc, true)
		log_warn("naked appearance collection stream timed out; keeping shower slot active")
	end
end

local function restore_saved_outfit(allow_natives: boolean, force_drop: boolean, defer_apply: boolean?)
	local who = saved_outfit_who
	local prev_hash = saved_outfit_hash
	local sc = saved_outfit_coll
	local nc = pending_naked_coll
	local was_swapped = outfit_swapped
	local was_naked = naked_applied

	outfit_swapped = false
	naked_applied = false
	saved_outfit_who = 0
	saved_outfit_hash = 0
	saved_outfit_coll = nil
	pending_naked_coll = nil
	pending_naked_apply_at = 0.0
	pending_naked_deadline = 0.0

	if not allow_natives then
		finalize_pending_restore(false, true, nil)
		return
	end

	release_collection_safe(nc, true)

	if not was_swapped then
		return
	end

	if sc ~= nil and was_naked then
		restore_pending = true
		restore_who = who
		restore_hash = prev_hash
		restore_coll = sc
		restore_applied = false
		restore_release_at = 0.0
		restore_deadline = elapsed_sec + RESTORE_LOAD_TIMEOUT_SEC
		restore_hard_deadline = elapsed_sec + RESTORE_HARD_CEILING_SEC
		if defer_apply ~= true then
			finalize_pending_restore(true, force_drop, nil)
		end
		return
	end

	-- User exited before naked_coll was ever applied -> just release snapshot & restore outfit hash.
	release_collection_safe(sc, true)
	if who ~= 0 and prev_hash ~= 0 then
		safe_call("PERSCHAR::_SET_ACTIVE_PERSCHAR_OUTFIT_HASH", "u32,u32,b->", who, prev_hash, false)
		log_info(string.format("re-dressed to saved outfit 0x%08X (applied=skipped_not_stripped)", prev_hash))
	end
end

-- ============================================================================
-- Native GTA VI shower audio (primary) + glitch-free spatial WAV fallback
-- ============================================================================
local function stop_audio(allow_natives: boolean)
	local snd = native_sound_handle
	local sset = native_soundset_handle
	native_sound_handle = nil
	native_soundset_handle = nil
	native_audio_failed = false

	if allow_natives then
		if snd ~= nil then
			safe_call("AUDIO::_AUDIO_SOUND_SET_SOUND_STOP", "i32->", snd)
			safe_call("AUDIO::_AUDIO_SOUND_SET_SOUND_CLEANUP", "i32->", snd)
		end
		if sset ~= nil then
			safe_call("AUDIO::_AUDIO_SOUND_SET_CLEANUP", "i32->", sset)
		end
	end

	local aid = fallback_audio_id
	fallback_audio_id = nil
	fallback_audio_failed = false
	next_listener_sec = 0.0
	if aid ~= nil and vise and vise.audio and vise.audio.stop then
		pcall(vise.audio.stop, aid)
	end
end

local function ensure_audio_running(ped: string, px: number, py: number, pz: number, hdg_rad: number)
	-- 1. Primary: GTA VI native AUDIO::_AUDIO_SOUND_SET_* (0x106604C4 / SHOWER 0xE72679D5)
	if native_sound_handle ~= nil then
		return
	end
	if not native_audio_failed then
		local ok_set, set_raw = safe_call("AUDIO::_AUDIO_SOUND_SET_CREATE", "u32->i32", NATIVE_SHOWER_SOUNDSET_HASH)
		if ok_set and is_finite_number(set_raw) and math.floor(set_raw :: number) >= 0 then
			local set_h = math.floor(set_raw :: number)
			local ok_snd, snd_raw = safe_call(
				"AUDIO::_AUDIO_SOUND_SET_SOUND_CREATE",
				"i32,u32->i32",
				set_h,
				NATIVE_SHOWER_SOUND_HASH
			)
			if ok_snd and is_finite_number(snd_raw) and math.floor(snd_raw :: number) >= 0 then
				local snd_h = math.floor(snd_raw :: number)
				native_soundset_handle = set_h
				native_sound_handle = snd_h
				local ok_tr = safe_call("AUDIO::_AUDIO_SOUND_SET_SOUND_SET_TRACKED_ENTITY", "i32,h->", snd_h, ped)
				if not ok_tr then
					safe_call("AUDIO::_AUDIO_SOUND_SET_SOUND_SET_ENTITY", "i32,h->", snd_h, ped)
				end
				log_info(string.format("audio started (native_audio set=%d snd=%d)", set_h, snd_h))
				return
			end
			safe_call("AUDIO::_AUDIO_SOUND_SET_CLEANUP", "i32->", set_h)
		end
		native_audio_failed = true
	end

	-- 2. Fallback: glitch-free looped WAV with throttled 10 Hz listener and smooth near radius
	if fallback_audio_failed or not vise or not vise.audio then
		return
	end
	if type(vise.audio.listener) == "function" and elapsed_sec >= next_listener_sec then
		next_listener_sec = elapsed_sec + AUDIO_LISTENER_INTERVAL_SEC
		local heading_deg = (math.deg(hdg_rad) % 360.0 + 360.0) % 360.0
		pcall(vise.audio.listener, px, py, pz, heading_deg)
	end
	if fallback_audio_id ~= nil then
		if type(vise.audio.playing) ~= "function" then
			return
		end
		local ok_p, is_playing = pcall(vise.audio.playing, fallback_audio_id)
		if ok_p and is_playing == true then
			return
		end
		fallback_audio_id = nil
	end
	if type(vise.audio.play_at) == "function" then
		local ok_a, id_raw = pcall(vise.audio.play_at, SOUND_PATH, active_head_x, active_head_y, active_head_z, {
			volume = 0.55,
			loop = true,
			near = 2.5,
			far = 9.0,
		})
		if ok_a and is_finite_number(id_raw) then
			fallback_audio_id = math.floor(id_raw :: number)
			log_info("audio started (fallback_wav " .. SOUND_PATH .. ")")
		else
			fallback_audio_failed = true
			log_info("fallback spatial audio unavailable (" .. SOUND_PATH .. "); continuing silently")
		end
	end
end

-- ============================================================================
-- Real verified indoor wash/relax scenario (TASK_START_SCENARIO_AT_POSITION + activation check)
-- ============================================================================
local function active_scenario_candidates(): { number }
	return if active_is_beach_pole then OUTDOOR_BEACH_SCENARIO_CANDIDATES else INDOOR_SCENARIO_CANDIDATES
end

local function is_ped_in_active_scenario(ped: string): boolean
	local ok_u, using_scen = safe_call("PED::IS_PED_USING_ANY_SCENARIO", "h,b->b", ped, false)
	if ok_u and using_scen == true then
		return true
	end
	local ok_t, has_task = safe_call("TASK::PED_HAS_USE_SCENARIO_TASK", "h->b", ped)
	return ok_t and has_task == true
end

local function stop_shower_animation(allow_natives: boolean, _hard_abort: boolean)
	local was_launched = scenario_launched
	scenario_launched = false
	scenario_confirmed = false
	scenario_failed = false
	scenario_cand_idx = 1
	scenario_launch_sec = 0.0
	scenario_first_launch_sec = 0.0
	if allow_natives and was_launched and is_ped_alive(tracked_ped) then
		-- Binary-verified 1.0.2.1 (0x044BD5C0 -> 0x01C976C0): arg2=false avoids physics/ragdoll reset,
		-- arg3=true forces immediate full task stop (0x009C4A90 + event 0x9072A713 + 0x01C97AE0).
		-- Follow with null-safe TASK::CLEAR_PED_SECONDARY_TASK (0x044BD4D0 -> 0x044F75D0) so no secondary anim/prop lingers.
		safe_call("TASK::CLEAR_PED_TASKS_IMMEDIATELY", "h,b,b->", tracked_ped, false, true)
		safe_call("TASK::CLEAR_PED_SECONDARY_TASK", "h->", tracked_ped)
	end
end

local function launch_scenario_at_position(ped: string, scenario_hash: number): boolean
	-- Clear prior movement/idle tasks first (matches vise-menu.asi) and face toward the wall valve
	-- (opposite of inward wall normal) using binary-verified RADIANS heading for TASK_START_SCENARIO_AT_POSITION.
	safe_call("TASK::CLEAR_PED_TASKS_IMMEDIATELY", "h,b,b->", ped, false, true)
	local face_wall_rad = normalize_rad(math.rad(active_wall_hdg_deg) + math.pi)
	local ok = safe_call(
		"TASK::TASK_START_SCENARIO_AT_POSITION",
		"h,u32,v3,f32,i32,b,b,u32,f32,b->",
		ped,
		scenario_hash,
		active_stand_x,
		active_stand_y,
		active_floor_z,
		face_wall_rad,
		-1,
		false,
		true,
		0,
		-1.0,
		false
	)
	if ok then
		scenario_launched = true
		scenario_confirmed = false
		scenario_launch_sec = elapsed_sec
		if scenario_first_launch_sec == 0.0 then
			scenario_first_launch_sec = elapsed_sec
		end
		log_info(string.format(
			"shower animation requested (scenario=0x%08X pos=%.2f,%.2f,%.2f face=%.2frad)",
			scenario_hash,
			active_stand_x,
			active_stand_y,
			active_floor_z,
			face_wall_rad
		))
		return true
	end
	return false
end

local function ensure_shower_animation(ped: string)
	if scenario_confirmed or scenario_failed then
		return
	end
	local candidates = active_scenario_candidates()
	if scenario_cand_idx > #candidates then
		scenario_failed = true
		log_info("all shower scenario candidates inactive; continuing with wet/undressed standing shower")
		return
	end

	if not scenario_launched then
		local hash = candidates[scenario_cand_idx]
		if not launch_scenario_at_position(ped, hash) then
			scenario_cand_idx += 1
		end
		return
	end

	-- Verify real scenario activation instead of trusting void TASK_START_SCENARIO_*!
	if is_ped_in_active_scenario(ped) then
		scenario_confirmed = true
		log_info(string.format("shower animation confirmed active (scenario=0x%08X)", candidates[scenario_cand_idx]))
		return
	end

	if (elapsed_sec - scenario_launch_sec) >= SCENARIO_VERIFY_DELAY_SEC then
		log_info(string.format("scenario 0x%08X did not activate indoors; advancing to fallback", candidates[scenario_cand_idx]))
		scenario_launched = false
		scenario_cand_idx += 1
		if scenario_cand_idx <= #candidates then
			launch_scenario_at_position(ped, candidates[scenario_cand_idx])
		else
			scenario_failed = true
		end
	end
end

-- ============================================================================
-- Shower lifecycle & cleanliness
-- ============================================================================
local function stop_shower(reason: string?, allow_natives: boolean, hard_abort: boolean?, force_drop_restore: boolean?)
	local was_active = active
	local is_hard = hard_abort == true
	local drop_restore = force_drop_restore == true
	stop_ptfx(allow_natives)
	stop_audio(allow_natives)
	stop_shower_animation(allow_natives, is_hard)
	-- MUST-FIX C3: Only force-drop deferred restore on unload (or when natives are disallowed);
	-- on damage/combat/death/cutscene/mission/arrest/ped_hidden, keep restore_pending alive so ped re-dresses cleanly!
	-- When ped is hidden (e.g. Modmee Character Editor open), defer INVENTORY::_APPLY_INVENTORY_ITEM_TO_PED until visible again.
	restore_saved_outfit(allow_natives, drop_restore, reason == "ped_hidden")
	active = false
	next_heartbeat_sec = 0.0
	prev_damaged_by_ped = false
	if was_active then
		if allow_natives and is_ped_alive(tracked_ped) then
			safe_call("PED::_SET_PED_WETNESS_FADE_TARGET", "h,f32->", tracked_ped, DRY_FADE_TARGET)
		end
		emit_shower_event(false)
		if reason ~= nil then
			log_info("shower stopped (" .. reason .. ")")
		end
	end
end

local function apply_cleanliness(ped: string, player_idx: number, wetness: number)
	safe_call("PED::CLEAR_PED_BLOOD_DAMAGE", "h->", ped)
	safe_call("PED::CLEAR_PED_ENV_DIRT", "h->", ped)
	safe_call("PED::_CLEAR_PED_SWEAT", "h->", ped)
	for zone = 0, 5 do
		safe_call("PED::CLEAR_PED_DAMAGE_DECAL_BY_ZONE", "h,i32,i32->", ped, zone, 0)
	end
	safe_call("PED::_SET_PED_WETNESS_AMOUNT", "h,f32->", ped, wetness)
	safe_call("PED::_SET_PED_WETNESS_FADE_TARGET", "h,f32->", ped, wetness)
	safe_call("PED::_SET_PED_HAIR_WETNESS", "h,f32->", ped, wetness)

	local ok_who, who_raw = safe_call("PLAYER::_GET_PLAYER_CHARACTER_HASH", "i32->u32", player_idx)
	local who = if ok_who and is_finite_number(who_raw) then math.floor(who_raw :: number) else 0
	if who == PERSCHAR_JASON or who == PERSCHAR_LUCIA then
		safe_call("PERSCHAR::_RESET_PERSCHAR_DIRT", "u32->", who)
	end
end

-- ============================================================================
-- Nearby shower fixture & stall scanner (anchored tightly to wall knob/valve)
-- ============================================================================
local function destroy_scan_resources(vol: number, itemset: number)
	if itemset ~= 0 then
		pcall(vise.native.call, "ITEMSETS::DESTROY_ITEMSET", "i32->", itemset)
	end
	if vol ~= -1 then
		pcall(vise.native.call, "VOLUME::DELETE_VOLUME", "i32->", vol)
	end
end

local function scan_nearest_shower(ped: string, px: number, py: number, pz: number, interior_id: number, room_key: number): ShowerCandidate?
	local best_beach_pole: ShowerCandidate? = nil
	local best_primary_direct: ShowerCandidate? = nil
	local best_primary_clutter: ShowerCandidate? = nil
	local best_secondary: ShowerCandidate? = nil
	local bath_clutter_near = false

	local vol = -1
	local itemset = 0
	local ok_vol, v_raw = safe_call(
		"VOLUME::_CREATE_VOLUME_BY_HASH",
		"u32,v3,v3,v3->i32",
		VOL_SPHERE_HASH,
		px,
		py,
		pz,
		0.0,
		0.0,
		0.0,
		SCAN_RADIUS_M,
		SCAN_RADIUS_M,
		SCAN_RADIUS_M
	)
	if ok_vol and is_finite_number(v_raw) and (v_raw :: number) ~= -1 and (v_raw :: number) ~= 0 then
		vol = math.floor(v_raw :: number)
	end

	local ok_set, s_raw = safe_call("ITEMSETS::CREATE_ITEMSET", "b->i32", true)
	if ok_set and is_finite_number(s_raw) and (s_raw :: number) ~= 0 and (s_raw :: number) ~= -1 then
		itemset = math.floor(s_raw :: number)
	end

	local scan_ok, scan_err = pcall(function()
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
		local limit = math.min(total, MAX_SCAN_ITEMS)
		local seen: { [string]: boolean } = {}

		for i = 0, limit - 1 do
			local ok_it, item_raw = safe_call("ITEMSETS::GET_INDEXED_ITEM_IN_ITEMSET", "i32,i32->i32", i, itemset)
			if ok_it and is_finite_number(item_raw) and (item_raw :: number) ~= 0 then
				local ok_e, ent = safe_call("MISC::_GET_ENTITY_FROM_ITEM", "i32->h", math.floor(item_raw :: number))
				if ok_e and is_valid_handle(ent) and not seen[ent :: string] then
					seen[ent :: string] = true
					local ok_ex, ex = safe_call("ENTITY::DOES_ENTITY_EXIST", "h->b", ent)
					if ok_ex and ex == true then
						local ok_m, m_raw = safe_call("ENTITY::GET_ENTITY_MODEL", "h->u64", ent)
						local model = if ok_m and type(m_raw) == "string" then string.upper(m_raw :: string) else ""
						if model ~= "" and not EXCLUDED_MODELS[model] then
							local ok_p, ox, oy, oz = safe_call("ENTITY::GET_ENTITY_COORDS", "h,b->v3", ent, true)
							if ok_p and is_finite_number(ox) and is_finite_number(oy) and is_finite_number(oz) then
								local dx_p = (ox :: number) - px
								local dy_p = (oy :: number) - py
								local d2_p = math.sqrt(dx_p * dx_p + dy_p * dy_p)
								local d3_p = math.sqrt(dx_p * dx_p + dy_p * dy_p + ((oz :: number) - pz) * ((oz :: number) - pz))

								if d3_p > 0.35 then
									if BATHROOM_CLUTTER_PROPS[model] and d2_p <= 4.0 then
										bath_clutter_near = true
									end

									local p_info = PRIMARY_SHOWER_PROPS[model]
									if p_info ~= nil and (interior_id ~= 0 or p_info.is_beach_pole == true) then
										local ok_oh, oh_raw = safe_call("ENTITY::GET_ENTITY_HEADING", "h->f32", ent)
										local oh_rad = if ok_oh and is_finite_number(oh_raw) then (oh_raw :: number) else 0.0
										local wnx, wny = dir_from_gta_hdg_rad(oh_rad)
										local wdeg = gta_hdg_deg_from_dir(wnx, wny)
										-- MUST-FIX C4: Fix Spot #2 East wall 0xBFC97A94C006BBE8 (hdg=270, wnx=+1 pointing
										-- past the East wall into void): inward wall normal MUST face toward the player/room.
										if p_info.is_beach_pole ~= true and (((px - (ox :: number)) * wnx + (py - (oy :: number)) * wny) < -0.15) then
											wnx = -wnx
											wny = -wny
											wdeg = (wdeg + 180.0) % 360.0
										end
										local floor_z = (oz :: number) + p_info.floor_offset_z
										local def_vx = (ox :: number) - wnx * p_info.wall_back_dist
										local def_vy = (oy :: number) - wny * p_info.wall_back_dist
										local vx, vy, vz, hx, hy, hz, stx, sty, fnx, fny, fdeg, snapped =
											def_vx, def_vy, floor_z + VALVE_ABOVE_FLOOR_M,
											(ox :: number), (oy :: number), floor_z + NOZZLE_ABOVE_FLOOR_M,
											(ox :: number) + wnx * STAND_OUT_FROM_WALL_M, (oy :: number) + wny * STAND_OUT_FROM_WALL_M,
											wnx, wny, wdeg, false
										if p_info.is_beach_pole ~= true then
											local probe_x = (ox :: number) + wnx * 0.45
											local probe_y = (oy :: number) + wny * 0.45
											vx, vy, vz, hx, hy, hz, stx, sty, fnx, fny, fdeg, snapped = snap_valve_and_nozzle_to_wall(
												ped, probe_x, probe_y, floor_z, def_vx, def_vy, wnx, wny, wdeg, true
											)
										end
										local vd2 = math.sqrt((vx - px) * (vx - px) + (vy - py) * (vy - py))
										local cand: ShowerCandidate = {
											id = "prop:" .. model,
											valve_x = vx,
											valve_y = vy,
											valve_z = vz,
											head_x = hx,
											head_y = hy,
											head_z = hz,
											stand_x = stx,
											stand_y = sty,
											floor_z = floor_z,
											wall_nx = fnx,
											wall_ny = fny,
											wall_hdg_deg = fdeg,
											dist_2d = vd2,
											source = p_info.label,
											snap_hit = snapped,
											is_beach_pole = p_info.is_beach_pole == true,
										}
										if p_info.is_beach_pole == true then
											if best_beach_pole == nil or vd2 < (best_beach_pole :: ShowerCandidate).dist_2d then
												best_beach_pole = cand
											end
										elseif p_info.needs_clutter == true then
											if best_primary_clutter == nil or vd2 < (best_primary_clutter :: ShowerCandidate).dist_2d then
												best_primary_clutter = cand
											end
										else
											if best_primary_direct == nil or vd2 < (best_primary_direct :: ShowerCandidate).dist_2d then
												best_primary_direct = cand
											end
										end
									end

									local s_info = SECONDARY_STALL_PROPS[model]
									if s_info ~= nil and interior_id ~= 0 then
										local ok_oh, oh_raw = safe_call("ENTITY::GET_ENTITY_HEADING", "h->f32", ent)
										local oh_rad = if ok_oh and is_finite_number(oh_raw) then (oh_raw :: number) else 0.0
										local wnx, wny = dir_from_gta_hdg_rad(oh_rad)
										local wdeg = gta_hdg_deg_from_dir(wnx, wny)
										local floor_z = (oz :: number) + s_info.floor_offset_z
										local def_vx = (ox :: number) - wnx * s_info.wall_back_dist
										local def_vy = (oy :: number) - wny * s_info.wall_back_dist
										local vx, vy, vz, hx, hy, hz, stx, sty, fnx, fny, fdeg, snapped = snap_valve_and_nozzle_to_wall(
											ped, px, py, floor_z, def_vx, def_vy, wnx, wny, wdeg, true
										)
										local vd2 = math.sqrt((vx - px) * (vx - px) + (vy - py) * (vy - py))
										if best_secondary == nil or vd2 < (best_secondary :: ShowerCandidate).dist_2d then
											best_secondary = {
												id = "stall:" .. model,
												valve_x = vx,
												valve_y = vy,
												valve_z = vz,
												head_x = hx,
												head_y = hy,
												head_z = hz,
												stand_x = stx,
												stand_y = sty,
												floor_z = floor_z,
												wall_nx = fnx,
												wall_ny = fny,
												wall_hdg_deg = fdeg,
												dist_2d = vd2,
												source = s_info.label,
												snap_hit = snapped,
												is_beach_pole = false,
											}
										end
									end
								end
							end
						end
					end
				end
			end
		end
	end)

	destroy_scan_resources(vol, itemset)
	if not scan_ok then
		log_warn("scan_nearest_shower error: " .. tostring(scan_err))
	end

	-- Tier 1 (outdoor): dedicated beach shower poles within tight PROMPT_RANGE_M (0.95 m).
	if best_beach_pole ~= nil and (best_beach_pole :: ShowerCandidate).dist_2d <= PROMPT_RANGE_M then
		return best_beach_pole
	end

	-- Tier 2 (calibrated interiors): evaluate room_key-matched FALLBACK_SPOTS BEFORE generic indoor
	-- PRIMARY_SHOWER_PROPS so indoor fixture props never shadow our visually calibrated interior offsets.
	local best_fb_room: ShowerCandidate? = nil
	local best_fb_clutter: ShowerCandidate? = nil
	if interior_id ~= 0 then
		for _, fb in ipairs(FALLBACK_SPOTS) do
			local exact_room = (fb.room_key ~= nil and fb.room_key == room_key)
			if exact_room or fb.room_key == nil or bath_clutter_near then
				local dz = math.abs((pz - 1.0) - fb.floor_z)
				local dx_c = px - fb.center_x
				local dy_c = py - fb.center_y
				local d2_c = math.sqrt(dx_c * dx_c + dy_c * dy_c)
				local dx_v = px - fb.valve_x
				local dy_v = py - fb.valve_y
				local d2_v = math.sqrt(dx_v * dx_v + dy_v * dy_v)
				if dz <= 1.8 and (d2_v <= 1.65 or d2_c <= 1.65) then
					-- MUST-FIX C4: FALLBACK_SPOTS have known plumbing wall normals — disable 90-degree
					-- orthogonal fallback rays so side divider walls/glass doors 0.65m away never hijack the snap.
					local vx, vy, vz, hx, hy, hz, stx, sty, fnx, fny, fdeg, snapped = snap_valve_and_nozzle_to_wall(
						ped, fb.center_x, fb.center_y, fb.floor_z, fb.valve_x, fb.valve_y, fb.wall_nx, fb.wall_ny, fb.wall_hdg_deg, false,
						fb.lat_offset, fb.snap_bare_lat, fb.head_out, fb.head_above_floor
					)
					local vd2 = math.sqrt((vx - px) * (vx - px) + (vy - py) * (vy - py))
					if vd2 <= PROMPT_RANGE_M then
						local cand: ShowerCandidate = {
							id = fb.id,
							valve_x = vx,
							valve_y = vy,
							valve_z = vz,
							head_x = hx,
							head_y = hy,
							head_z = hz,
							stand_x = stx,
							stand_y = sty,
							floor_z = fb.floor_z,
							wall_nx = fnx,
							wall_ny = fny,
							wall_hdg_deg = fdeg,
							dist_2d = vd2,
							source = fb.id,
							snap_hit = snapped,
							is_beach_pole = false,
						}
						if exact_room then
							if best_fb_room == nil or vd2 < (best_fb_room :: ShowerCandidate).dist_2d then
								best_fb_room = cand
							end
						else
							if best_fb_clutter == nil or vd2 < (best_fb_clutter :: ShowerCandidate).dist_2d then
								best_fb_clutter = cand
							end
						end
					end
				end
			end
		end
		if best_fb_room ~= nil then
			return best_fb_room
		end
	end

	-- Tier 3 (generic indoor props): dedicated indoor shower props within tight PROMPT_RANGE_M (0.95 m) of the valve.
	if best_primary_direct ~= nil and (best_primary_direct :: ShowerCandidate).dist_2d <= PROMPT_RANGE_M then
		return best_primary_direct
	end
	if bath_clutter_near and best_primary_clutter ~= nil and (best_primary_clutter :: ShowerCandidate).dist_2d <= PROMPT_RANGE_M then
		return best_primary_clutter
	end

	if best_fb_clutter ~= nil then
		return best_fb_clutter
	end

	if bath_clutter_near and best_secondary ~= nil and (best_secondary :: ShowerCandidate).dist_2d <= PROMPT_RANGE_M then
		return best_secondary
	end

	return nil
end

local function start_shower(cand: ShowerCandidate, ped: string, player_idx: number)
	active = true
	active_valve_x = cand.valve_x
	active_valve_y = cand.valve_y
	active_valve_z = cand.valve_z
	active_head_x = cand.head_x
	active_head_y = cand.head_y
	active_head_z = cand.head_z
	active_stand_x = cand.stand_x
	active_stand_y = cand.stand_y
	active_floor_z = cand.floor_z
	active_wall_hdg_deg = cand.wall_hdg_deg
	active_is_beach_pole = cand.is_beach_pole
	active_started_sec = elapsed_sec
	next_clean_sec = elapsed_sec
	next_heartbeat_sec = elapsed_sec + HEARTBEAT_INTERVAL_SEC

	ptfx_stage = 0
	ptfx_stage_started_sec = elapsed_sec
	ptfx_using_anm_liquid = false
	steam_requested = false
	steam_req_started_sec = 0.0
	steam_done = false

	native_audio_failed = false
	fallback_audio_failed = false
	next_listener_sec = 0.0

	scenario_launched = false
	scenario_confirmed = false
	scenario_failed = false
	scenario_cand_idx = 1
	scenario_launch_sec = 0.0
	scenario_first_launch_sec = 0.0

	-- Clear sticky prior-session damage flag & latch baseline so Frame 1 never falsely aborts.
	safe_call("ENTITY::CLEAR_ENTITY_LAST_DAMAGE_ENTITY", "h->", ped)
	local ok_hp, hp_raw = safe_call("ENTITY::GET_ENTITY_HEALTH", "h->i32", ped)
	prev_health = if ok_hp and is_finite_number(hp_raw) then math.floor(hp_raw :: number) else nil
	local ok_dmg, by_ped = safe_call("ENTITY::HAS_ENTITY_BEEN_DAMAGED_BY_ANY_PED", "h->b", ped)
	prev_damaged_by_ped = ok_dmg and by_ped == true

	begin_undress_for_shower(ped, player_idx)
	emit_shower_event(true)
	apply_cleanliness(ped, player_idx, 0.20)
	ensure_ptfx_running()
	ensure_shower_animation(ped)
	log_info(string.format(
		"shower started (%s snap=%s valve=%.2f,%.2f,%.2f nozzle=%.2f,%.2f,%.2f hdg=%.0f)",
		cand.source,
		tostring(cand.snap_hit),
		cand.valve_x,
		cand.valve_y,
		cand.valve_z,
		cand.head_x,
		cand.head_y,
		cand.head_z,
		cand.wall_hdg_deg
	))
end

local function register_prompt_once()
	if prompt_handle ~= nil then
		return
	end
	prompt_handle = PromptHub.register({
		id = "gym_showers:use",
		group = "world",
		priority = 25,
		cooldown_s = 0.6,
		range = PROMPT_RANGE_M,
		text = "Take shower",
		pos = { 1.0, 1.0, 1.0 },
		enabled = false,
		when = function()
			return active or (not restore_pending and current_candidate ~= nil and (current_candidate :: ShowerCandidate).dist_2d <= PROMPT_RANGE_M)
		end,
		on_press = function()
			if active then
				stop_shower("prompt_off", true, false, false)
				return
			end
			if restore_pending then
				return
			end
			if current_candidate ~= nil and tracked_ped ~= nil then
				local ok_idx, pidx = safe_call("PLAYER::GET_PLAYER_INDEX", "->i32")
				if ok_idx and is_finite_number(pidx) then
					start_shower(current_candidate :: ShowerCandidate, tracked_ped :: string, math.floor(pidx :: number))
				end
			end
		end,
	})
end

local function reset_tracking(reason: string?, allow_natives: boolean, drop_restore: boolean?)
	local force_drop = drop_restore == true
	stop_shower(reason, allow_natives, true, force_drop)
	if force_drop or not allow_natives then
		finalize_pending_restore(allow_natives, true, nil)
	elseif restore_pending and restore_applied and reason ~= "ped_hidden" then
		-- Phase-2 cleanup (S_APPLY_OUTFIT already succeeded; wait 80ms settle then release sc & restore prev_hash)
		finalize_pending_restore(true, false, nil)
	end
	current_candidate = nil
	tracked_ped = nil
	prev_health = nil
	prev_damaged_by_ped = false
	if reason ~= "ped_hidden" and reason ~= "ped_changed" then
		ped_hidden_sec = 0.0
		ped_hidden_latched = false
	end
	next_scan_sec = elapsed_sec + SCAN_INTERVAL_SEC
end

local function tick_prompt_hub(step_dt: number)
	local want_prompt = active or (not restore_pending and current_candidate ~= nil)
	if want_prompt or prompt_was_active or prompt_handle ~= nil then
		if want_prompt then
			register_prompt_once()
		end
		if prompt_handle ~= nil then
			if active then
				prompt_handle:set_pos(active_valve_x, active_valve_y, active_valve_z)
				prompt_handle:set_text("Turn off shower")
				prompt_handle:set_enabled(true)
			elseif current_candidate ~= nil then
				local c = current_candidate :: ShowerCandidate
				prompt_handle:set_pos(c.valve_x, c.valve_y, c.valve_z)
				prompt_handle:set_text("Take shower")
				prompt_handle:set_enabled(true)
			else
				prompt_handle:set_enabled(false)
			end
			PromptHub.tick(step_dt)
		end
		prompt_was_active = want_prompt
	end
end

local function tick(dt: number)
	local step_dt = if is_finite_number(dt) and dt > 0.0 then math.min(dt, 0.25) else (1.0 / 60.0)
	elapsed_sec += step_dt

	-- 1. Hard safety gates: never stay active during loading, character switch, cutscenes, missions,
	--    vehicles, combat, ragdoll, arrest, water/swimming, or invalid player.
	--    On loading screen: pass allow_natives=false (zero entity/outfit natives during unload!).
	local ok_load, loading = safe_call("DLC::GET_IS_LOADING_SCREEN_ACTIVE", "->b")
	if not ok_load or loading == true then
		reset_tracking("loading", false, false)
		tick_prompt_hub(step_dt)
		return
	end

	local ok_sw, switching = safe_call("STREAMING::IS_PLAYER_SWITCH_IN_PROGRESS", "->b")
	if ok_sw and switching == true then
		reset_tracking("player_switch", true, false)
		tick_prompt_hub(step_dt)
		return
	end

	local ok_cut, in_cutscene = safe_call("ANIMSCENE::_IS_CUTSCENE_PLAYING", "->b")
	if not ok_cut or in_cutscene == true then
		reset_tracking("cutscene", true, false)
		tick_prompt_hub(step_dt)
		return
	end

	if is_mission_active() then
		reset_tracking("mission", true, false)
		tick_prompt_hub(step_dt)
		return
	end

	local ok_idx, pidx_raw = safe_call("PLAYER::GET_PLAYER_INDEX", "->i32")
	if not ok_idx or not is_finite_number(pidx_raw) then
		reset_tracking("no_player", true, false)
		tick_prompt_hub(step_dt)
		return
	end
	local player_idx = math.floor(pidx_raw :: number)

	local ok_play, playing = safe_call("PLAYER::IS_PLAYER_PLAYING", "i32->b", player_idx)
	if not ok_play or playing ~= true then
		reset_tracking("not_playing", true, false)
		tick_prompt_hub(step_dt)
		return
	end

	local ok_ped, ped = safe_call("PLAYER::PLAYER_PED_ID", "->h")
	if not ok_ped or not is_valid_handle(ped) then
		reset_tracking("no_ped", true, false)
		tick_prompt_hub(step_dt)
		return
	end

	local ok_ex, exists = safe_call("ENTITY::DOES_ENTITY_EXIST", "h->b", ped)
	if not ok_ex or exists ~= true then
		reset_tracking("ped_missing", true, false)
		tick_prompt_hub(step_dt)
		return
	end

	local ok_dead, dead = safe_call("ENTITY::IS_ENTITY_DEAD", "h->b", ped)
	if not ok_dead or dead == true then
		reset_tracking("ped_dead", true, false)
		tick_prompt_hub(step_dt)
		return
	end

	-- Binary-verified 1.0.2.1 (0x03E8BB00 -> ResolvePedHandle 0x0526E340 -> 0x020A0A80):
	-- PLAYER::IS_PLAYER_BEING_ARRESTED takes a 16-byte CPed handle ("h,b->b"), NOT i32 player_idx!
	local ok_arr, arrested = safe_call("PLAYER::IS_PLAYER_BEING_ARRESTED", "h,b->b", ped, true)
	if ok_arr and arrested == true then
		reset_tracking("arrested", true, false)
		tick_prompt_hub(step_dt)
		return
	end

	-- First-person camera & transient camera-close/outfit-swap fades can briefly clear IS_ENTITY_VISIBLE.
	-- Exempt first-person camera completely, and require continuous non-FP invisibility >= PED_HIDDEN_GRACE_SEC
	-- before aborting ONCE and latching hidden (no 0.75 s sawtooth reset loop while Modmee Character Editor is open).
	local ok_vis, visible = safe_call("ENTITY::IS_ENTITY_VISIBLE", "h->b", ped)
	local ped_transient_hidden = false
	if not ok_vis then
		if not ped_hidden_latched then
			ped_hidden_sec = PED_HIDDEN_GRACE_SEC
			ped_hidden_latched = true
			reset_tracking("ped_hidden", true, false)
		end
		tick_prompt_hub(step_dt)
		return
	elseif visible ~= true then
		local ok_fp, fp_active = safe_call("CAMERA::IS_FIRST_PERSON_CAMERA_ACTIVE", "b,b,b->b", true, true, true)
		if ok_fp and fp_active == true then
			ped_hidden_sec = 0.0
			ped_hidden_latched = false
		else
			if ped_hidden_latched then
				tick_prompt_hub(step_dt)
				return
			end
			ped_hidden_sec += step_dt
			if ped_hidden_sec >= PED_HIDDEN_GRACE_SEC then
				ped_hidden_sec = PED_HIDDEN_GRACE_SEC
				ped_hidden_latched = true
				reset_tracking("ped_hidden", true, false)
				tick_prompt_hub(step_dt)
				return
			end
			ped_transient_hidden = true
		end
	else
		ped_hidden_sec = 0.0
		ped_hidden_latched = false
	end

	local ok_veh, in_veh = safe_call("PED::IS_PED_IN_ANY_VEHICLE", "h,b,b,b->b", ped, false, false, false)
	if not ok_veh or in_veh == true then
		reset_tracking("vehicle", true, false)
		tick_prompt_hub(step_dt)
		return
	end

	local ok_cmb, in_combat = safe_call("PED::IS_PED_IN_COMBAT", "h,u64,u64->b", ped, NULL_U64, NULL_U64)
	if ok_cmb and in_combat == true then
		reset_tracking("combat", true, false)
		tick_prompt_hub(step_dt)
		return
	end

	local ok_rag, ragdoll = safe_call("PED::IS_PED_RAGDOLL", "h->b", ped)
	if ok_rag and ragdoll == true then
		reset_tracking("ragdoll", true, false)
		tick_prompt_hub(step_dt)
		return
	end

	local ok_wat, in_water = safe_call("ENTITY::IS_ENTITY_IN_WATER", "h->b", ped)
	local ok_swm, swimming = safe_call("PED::IS_PED_SWIMMING", "h->b", ped)
	if (ok_wat and in_water == true) or (ok_swm and swimming == true) then
		reset_tracking("water", true, false)
		tick_prompt_hub(step_dt)
		return
	end

	if tracked_ped ~= ped then
		reset_tracking("ped_changed", true, false)
		tracked_ped = ped :: string
	end

	-- Finalize any deferred re-dress waiting for saved_coll to finish streaming / settling
	-- (never run on top of a transiently hidden ped or open Modmee Character Editor).
	if restore_pending and not ped_transient_hidden then
		finalize_pending_restore(true, false, player_idx)
	end

	-- 2. Active shower loop: check damage, walk-away input/distance & timeout; sustain undress, PTFX,
	--    native/fallback audio, verified washing scenario, and cleanliness/wetness.
	if active then
		local ok_hp, hp_raw = safe_call("ENTITY::GET_ENTITY_HEALTH", "h->i32", ped)
		local hp = if ok_hp and is_finite_number(hp_raw) then math.floor(hp_raw :: number) else nil
		local took_damage = (prev_health ~= nil and hp ~= nil and hp < (prev_health :: number))
		local ok_dmg, by_ped_raw = safe_call("ENTITY::HAS_ENTITY_BEEN_DAMAGED_BY_ANY_PED", "h->b", ped)
		local by_ped_now = ok_dmg and by_ped_raw == true
		if not took_damage and by_ped_now and not prev_damaged_by_ped then
			took_damage = true
		end
		prev_damaged_by_ped = by_ped_now
		prev_health = hp
		if took_damage then
			stop_shower("damage", true, true, false)
		else
			local ok_pos, px, py, pz = safe_call("ENTITY::GET_ENTITY_COORDS", "h,b->v3", ped, true)
			if not ok_pos or not is_finite_number(px) or not is_finite_number(py) or not is_finite_number(pz) then
				reset_tracking("bad_coords", true, false)
				tick_prompt_hub(step_dt)
				return
			end
			local ok_hdg, hdg_raw = safe_call("ENTITY::GET_ENTITY_HEADING", "h->f32", ped)
			local hdg_rad = if ok_hdg and is_finite_number(hdg_raw) then (hdg_raw :: number) else 0.0
			local dx = (px :: number) - active_head_x
			local dy = (py :: number) - active_head_y
			local dist_2d = math.sqrt(dx * dx + dy * dy)
			local active_age = elapsed_sec - active_started_sec
			local can_cancel_by_input = active_age >= WALK_AWAY_GRACE_SEC
				and (scenario_first_launch_sec == 0.0 or (elapsed_sec - scenario_first_launch_sec) >= WALK_AWAY_GRACE_SEC)
			if dist_2d > AUTO_EXIT_DIST_M then
				stop_shower("walked_away", true, false, false)
			elseif can_cancel_by_input and is_walk_away_input_pressed() then
				stop_shower("walked_away_input", true, false, false)
			elseif active_age > MAX_SHOWER_DURATION_SEC then
				stop_shower("max_duration", true, false, false)
			else
				if elapsed_sec >= next_heartbeat_sec then
					next_heartbeat_sec = elapsed_sec + HEARTBEAT_INTERVAL_SEC
					emit_shower_event(true)
				end
				tick_pending_undress(ped :: string)
				ensure_ptfx_running()
				ensure_audio_running(ped :: string, px :: number, py :: number, pz :: number, hdg_rad)
				ensure_shower_animation(ped :: string)
				if elapsed_sec >= next_clean_sec then
					next_clean_sec = elapsed_sec + CLEAN_INTERVAL_SEC
					local progress = clamp(active_age / WETNESS_RAMP_SEC, 0.20, 1.0)
					apply_cleanliness(ped :: string, player_idx, clamp(progress * MAX_WETNESS, 0.20, MAX_WETNESS))
				end
			end
		end
	elseif not ped_transient_hidden and elapsed_sec >= next_scan_sec then
		-- 3. Throttled nearby fixture scan when idle so PromptHub activates cleanly right at the wall valve.
		next_scan_sec = elapsed_sec + SCAN_INTERVAL_SEC
		local ok_hp, hp_raw = safe_call("ENTITY::GET_ENTITY_HEALTH", "h->i32", ped)
		prev_health = if ok_hp and is_finite_number(hp_raw) then math.floor(hp_raw :: number) else nil
		local ok_pos, px, py, pz = safe_call("ENTITY::GET_ENTITY_COORDS", "h,b->v3", ped, true)
		if not ok_pos or not is_finite_number(px) or not is_finite_number(py) or not is_finite_number(pz) then
			tick_prompt_hub(step_dt)
			return
		end
		local ok_int, int_raw = safe_call("INTERIOR::GET_INTERIOR_FROM_ENTITY", "h->i32", ped)
		local interior_id = if ok_int and is_finite_number(int_raw) then math.floor(int_raw :: number) else 0
		local ok_rm, rm_raw = safe_call("INTERIOR::GET_ROOM_KEY_FROM_ENTITY", "h->u32", ped)
		local room_key = if ok_rm and is_finite_number(rm_raw) then math.floor(rm_raw :: number) else 0
		current_candidate = scan_nearest_shower(ped :: string, px :: number, py :: number, pz :: number, interior_id, room_key)
	end

	tick_prompt_hub(step_dt)
end

log_info("loaded v3.2.0 (dead-center chrome showerhead snap across 5 interiors + downward radians PTFX + real S_APPLY_OUTFIT undress/re-dress + upright standing wash + FP/fade-safe)")

vise.on_tick(function(dt: number)
	local ok, err = pcall(tick, dt)
	if not ok then
		log_warn("tick exception: " .. tostring(err))
		reset_tracking("error", true, false)
	end
end)

vise.on_unload(function(reason: string)
	pcall(PromptHub.unregister, "gym_showers:use")
	prompt_handle = nil
	prompt_was_active = false
	reset_tracking("unload:" .. tostring(reason), reason ~= "shutdown", true)
	log_info("unloaded (reason=" .. tostring(reason) .. ")")
end)
