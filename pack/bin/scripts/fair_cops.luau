-- fair_cops.luau
-- Fair Cops / Equal Policing: makes nearby idle police observe, confront, detain, combat,
-- and pursue aggressive or offending ambient NPCs equally (Tier 0-3) without breaking
-- story missions, mutating wanted levels / relationship groups, or turning freeroam into chaos.
--
-- Target: GTA VI 1.0.2.1 on VISE v0.9.0+ (100% runtime-only, pure Luau, save-safe,
-- zero inline hooks, zero DX12 hooks, zero 0x4A/ECS mutation, no hotkeys, no overlay).
--
-- Binary-verified 1.0.2.1 architecture guardrails:
--   * NEVER calls LAW::REPORT_CRIME, LAW::_CREATE_INCIDENT_WITH_PED, LAW::_SET_CAN_LAW_ARREST_PED,
--     or TASK::TASK_ARREST_PED on ambient NPCs (0x4A ECS pool exhaustion or silent no-op).
--   * NEVER mutates global relationship groups, wanted levels, or _SET_SENSES_RANGE_MULTIPLIER
--     (100% orthogonal to InnocentBystander.asi and chill_cops.luau).
--
-- Verified 1.0.2.1 native ABI signatures (from game_scarlett_master.exe & natives.1.0.2.1.json):
--   DLC::GET_IS_LOADING_SCREEN_ACTIVE                   ->b
--   STREAMING::IS_PLAYER_SWITCH_IN_PROGRESS             ->b
--   ANIMSCENE::_IS_CUTSCENE_PLAYING                     ->b
--   INVENTORY::_HAS_PLAYER_GOT_MISSION_INVENTORY        ->b
--   PLAYER::GET_PLAYER_INDEX                            ->i32
--   PLAYER::IS_PLAYER_PLAYING                           i32->b
--   PLAYER::PLAYER_PED_ID                               ->h
--   PLAYER::_GET_PARTNER_PED                            ->h
--   PLAYER::GET_PLAYER_WANTED_LEVEL                     h->i32
--   LAW::_GET_LAW_PEDS_IN_SPHERE                        v3,f32,i32->
--   LAW::_GET_LAW_FACTION_OF_PED                        h->i32
--   VOLUME::_CREATE_VOLUME_BY_HASH                      u32,v3,v3,v3->i32  (0xE63A0D71 = volSphere)
--   VOLUME::SET_VOLUME_COORDS                           i32,v3->b
--   VOLUME::DOES_VOLUME_EXIST                           i32->b
--   VOLUME::DELETE_VOLUME                               i32->
--   ITEMSETS::CREATE_ITEMSET                            b->i32
--   ITEMSETS::IS_ITEMSET_VALID                          i32->b
--   ITEMSETS::_CLEAR_ITEMSET                            i32->
--   ITEMSETS::GET_ITEMSET_SIZE                          i32->i32
--   ITEMSETS::GET_INDEXED_ITEM_IN_ITEMSET               i32,i32->i32
--   ITEMSETS::DESTROY_ITEMSET                           i32->
--   MISC::_GET_ENTITY_FROM_ITEM                         i32->h
--   ENTITY::_GET_ENTITY_ALL_IN_VOLUME                   i32,i32,i32->i32   (1=ped, 2=veh)
--   ENTITY::DOES_ENTITY_EXIST                           h->b
--   ENTITY::IS_ENTITY_DEAD                              h->b
--   ENTITY::IS_ENTITY_A_PED                             h->b
--   ENTITY::IS_ENTITY_A_VEHICLE                         h->b
--   ENTITY::IS_ENTITY_A_MISSION_ENTITY                  h->b
--   ENTITY::GET_ENTITY_POPULATION_TYPE                  h->i32             (<=6 ambient; >=7 mission/scripted — 1.0.2.1 LUT 0x06536C64)
--   ENTITY::GET_ENTITY_COORDS                           h,b->v3
--   ENTITY::GET_ENTITY_FORWARD_VECTOR                   h->v3
--   ENTITY::GET_ENTITY_SPEED                            h->f32
--   ENTITY::GET_IS_ANIMAL                               h->b
--   ENTITY::HAS_ENTITY_COLLIDED_WITH_ANYTHING           h->b
--   ENTITY::HAS_ENTITY_BEEN_DAMAGED_BY_ANY_VEHICLE      h->b
--   ENTITY::GET_LAST_ENTITY_TO_DAMAGE_ENTITY            h->h
--   ENTITY::_GET_ENTITY_MOST_RECENT_DAMAGER             h->h
--   ENTITY::_HAS_ENTITY_BEEN_DAMAGED_BY_ENTITY_RECENTLY h,h,i32,f32->b
--   PED::IS_PED_A_PLAYER                                h->b
--   PED::IS_PED_HUMAN                                   h->b
--   PED::_IS_PED_A_COP                                  h->b
--   PED::IS_PED_DEAD_OR_DYING                           h->b
--   PED::IS_PED_RAGDOLL                                 h->b
--   PED::IS_PED_IN_COMBAT                               h,u64,u64->b
--   PED::IS_PED_IN_ANY_VEHICLE                          h,b,b,b->b
--   PED::GET_VEHICLE_PED_IS_USING                       h,b->h
--   PED::GET_PED_RELATIONSHIP_GROUP_HASH                h->u32             (allied law/EMS/security rel groups or same group as cop)
--   TASK::IS_PED_CUFFED                                 h->b               (NULL-safe comp 0x20 check)
--   PED::IS_PED_SHOOTING                                h->b
--   PED::IS_PED_IN_MELEE_COMBAT                         h->b
--   PED::IS_PED_JACKING                                 h->b
--   PED::_IS_PED_AIMING                                 h->b
--   PED::_DID_PED_INITIATE_COMBAT                       h->b
--   PED::IS_PED_PERFORMING_MELEE_ACTION                 h,i32,i32->b
--   PED::GET_MELEE_TARGET_FOR_PED                       h->h
--   MISC::_GET_PAUSE_STATE_FLAGS                        ->u32
--   LAW::_FORGET_PED_MEMORY_OF_ENTITY                   h,h->
--   EVENT::_EVENT_RESET_PED_RESPONSES                   h->
--   PED::_IS_PED_TARGETTING_ENTITY                      h,h,b->b
--   PED::_REMOVE_TARGET                                 h,h->
--   PED::GET_CURRENT_TARGET_FOR_PED                     h->h
--   PED::GET_JACK_TARGET                                h->h
--   PED::IS_PED_FLEEING                                 h->b
--   PED::IS_PED_RESPONDING_TO_THREAT                    h->b
--   ENTITY::HAS_ENTITY_CLEAR_LOS_TO_ENTITY              h,h,b,b->b         (arg3=bIgnoreVisionCone=false, arg4=bIgnoreSeeingRange=false; 0x03C0D2C0->0x018E53E0)
--   PED::_CAN_PED_HEAR_TARGET_PED                       h,h->b
--   PED::SET_IK_TARGET                                  h,i32,h,i32,v3,i32,i32,i32->
--   PED::SET_PED_ALERTNESS                              h,i32->
--   TASK::_CUFF_PED                                     h->                (NULL-safe comp 0x20 cuff)
--   TASK::UNCUFF_PED                                    h->                (NULL-safe comp 0x20 uncuff)
--   PED::REGISTER_TARGET                                h,h,b->
--   WEAPON::IS_PED_ARMED                                h,i32->b           (1=melee, 2=proj, 4=firearm)
--   VEHICLE::_IS_LAW_ENFORCEMENT_VEHICLE                h->b
--   VEHICLE::GET_VEHICLE_CLASS                          h->i32             (18=Emergency)
--   VEHICLE::GET_DRIVER_OF_VEHICLE                      h->h
--   VEHICLE::GET_VEHICLE_BODY_HEALTH                    h->f32
--   VEHICLE::_GET_VEHICLE_BODY_DAMAGE_LEVEL             h->f32
--   VEHICLE::SET_VEHICLE_SIREN                          h,b->
--   VEHICLE::_SET_VEHICLE_AI_CAN_USE_SIREN              h,b->
--   AUDIO::BLIP_SIREN                                   h->
--   TASK::_IS_PED_ARRESTING_ANY_PED                     h->b
--   TASK::IS_PED_SPRINTING                              h->b
--   TASK::TASK_TURN_PED_TO_FACE_ENTITY                  h,h,i32,i32,f32,i32->
--   TASK::TASK_GO_TO_ENTITY_WHILE_AIMING_AT_ENTITY      h,h,h,f32,f32,i32,i32,i32->
--   TASK::TASK_HANDS_UP                                 h,i32,h,i32,i32->
--   TASK::TASK_COMBAT_PED                               h,h,i32,i32,i32,i32->
--   TASK::TASK_VEHICLE_CHASE                            h,h,i32->
--   TASK::SET_TASK_VEHICLE_CHASE_IDEAL_PURSUIT_DISTANCE h,f32->
--   TASK::TASK_EVERYONE_LEAVE_VEHICLE                   h,b->
--   TASK::CLEAR_PED_TASKS                               h,b->

-- ============================================================================
-- Configuration (tune any knob below and hot-reload or restart)
-- ============================================================================
local LOG_PREFIX = "[fair_cops] "

local SCAN_INTERVAL_SEC = 0.25             -- Seconds between world scans
local SCAN_RADIUS_M = 65.0                 -- Sphere radius around player
local MAX_COPS_PER_SCAN = 8                -- Cap law peds evaluated per scan
local MAX_NPCS_PER_SCAN = 24               -- Cap ambient NPCs evaluated per scan
local MAX_NPC_ITEMS_PER_SCAN = 64          -- Bound raw ped itemset scan so skipped peds don't starve active NPCs
local MAX_EXTRA_VEH_VICTIMS = 8            -- Reserved victim slots past MAX_NPCS_PER_SCAN so crowded sidewalks never starve hit-and-run victims
local MAX_VEHS_PER_SCAN = 32               -- Cap occupied/relevant vehicles evaluated per scan
local MAX_VEH_ITEMS_PER_SCAN = 160         -- Scan past empty parked cars (spatial query returns parked cars first)
local MAX_LOS_CHECKS_PER_SCAN = 24         -- Hard budget on cop sight/hearing sense checks per scan tick
local MAX_TIER0_COPS_PER_SCAN = 4          -- Round-robin cap on idle cops evaluated for Tier 0 gaze per scan
local DISMOUNT_MAX_SPEED_MPS = 6.0         -- Never issue TASK_EVERYONE_LEAVE_VEHICLE while vehicle speed >= 6.0 m/s

local MAX_ACTIVE_INCIDENTS = 3             -- Anti-chaos concurrent NPC incident cap
local INCIDENT_TIMEOUT_SEC = 35.0          -- Max active engagement duration before clean release
local INCIDENT_ESCAPE_DIST_M = 120.0       -- Immediate release if suspect escapes beyond this distance
local SUSPECT_COOLDOWN_SEC = 20.0          -- Cooldown after an incident finishes on a suspect
local TASK_REISSUE_COOLDOWN_SEC = 2.5      -- Throttle repeated task issues per cop

-- Tier 0: Equal Gaze & Scrutiny
local TIER0_MAX_DIST_M = 22.0
local TIER0_GAZE_DURATION_MS = 2500
local TIER0_GAZE_COOLDOWN_SEC = 2.0

-- Tier 1: Assault / Melee / Carjacking / Weapon Brandishing
local TIER1_MAX_DIST_M = 35.0
local TIER1_MAX_COPS = 2
local TIER1_DISMOUNT_DIST_M = 20.0
local TIER1_CRUISER_STOPPED_MPS = 2.5
local TIER1_HANDS_UP_MS = 12000
local TIER1_DETENTION_CUFF_DIST_M = 3.2
local TIER1_DETENTION_HOLD_SEC = 15.0
local TIER1_COMPLY_PCT_UNARMED = 65        -- Deterministic compliance % for unarmed suspects
local TIER1_COMPLY_PCT_ARMED = 20          -- Deterministic compliance % for armed suspects
local TIER1_RESIST_DIST_GROWTH_M = 7.5     -- Distance growth signaling suspect fleeing arrest

-- Tier 2: Active Gunfire / Armed Road-Ragers / Gang Shooters
local TIER2_SIGHT_DIST_M = 45.0
local TIER2_HEAR_DIST_M = 60.0
local TIER2_MAX_COPS = 3
local TIER2_DISMOUNT_DIST_M = 35.0

-- Tier 3: Hard Hit-and-Run / Vehicular Assault
local TIER3_MAX_DIST_M = 45.0
local TIER3_CLOSE_AWARENESS_DIST_M = 25.0  -- Close-range crash/scream unobstructed raycast awareness (still wall-occluded, never x-ray)
local TIER3_PED_STRIKE_MIN_SPEED_MPS = 3.5 -- Moving vehicle striking a non-mission ped or player
local TIER3_NPC_PED_STRIKE_LOW_SPEED_MPS = 1.5 -- Confirmed vehicle-damaged/ragdolled NPC victim threshold (catches low-speed turns/run-overs)
local TIER3_PED_STRIKE_FALLBACK_RADIUS_M = 28.0 -- Fleeing hit-and-run search radius when pavement overwrites GET_LAST_ENTITY_TO_DAMAGE_ENTITY
local TIER3_RAGDOLL_STRIKE_MIN_SPEED_MPS = 4.5 -- Min speed for live-verified ragdoll swept-path hit-and-run detection (GTA VI 1.0.2.1 leaves HAS_ENTITY_BEEN_DAMAGED_BY_ANY_VEHICLE=false on ragdoll bumper impacts)
local TIER3_RAGDOLL_SWEPT_DIST_M = 3.0     -- Max 2D distance from freshly ragdolled ped to vehicle's swept path [prev -> cur]
local TIER3_RAGDOLL_MAX_DZ_M = 2.0         -- Max vertical separation (excludes overpasses/elevated walkways)
local TIER3_RAGDOLL_FRESH_WINDOW_SEC = 1.25 -- Only match within 1.25s of first entering ragdoll (never blames later innocent cars)
local RAGDOLL_SEEN_TTL_SEC = 8.0
local TIER3_FOOT_COP_MAX_SUSPECT_SPEED_MPS = 7.0 -- Above this speed, prefer cruiser drivers (foot cops still react to close ped_strike)
local TIER3_FOOT_COP_REACT_DIST_M = 28.0   -- Max range for on-foot cop to react/pursue a fleeing ped-strike vehicle when no cruiser is available
local TIER3_RAM_PREV_SPEED_MPS = 10.0      -- Min pre-impact speed for ambient NPC-vs-NPC hard ram
local TIER3_RAM_SPEED_DROP_MPS = 4.0       -- Min sudden speed drop on ambient NPC-vs-NPC impact
local TIER3_RAM_BODY_DMG_DELTA = 0.02      -- Min body health/damage delta on ambient NPC-vs-NPC impact
local TIER3_RAM_VICTIM_RADIUS_M = 14.0     -- Max distance to victim vehicle
local TIER3_PLAYER_VEH_PARKED_MAX_SPEED_MPS = 1.5 -- Player car speed threshold treated as parked/stopped
local TIER3_PLAYER_VEH_PARKED_NPC_MIN_SPEED_MPS = 3.0 -- Min NPC impact speed against parked/stopped player car
local TIER3_PARKED_PLAYER_MIN_DMG_DELTA = 0.02 -- Min body damage delta on a stationary/parked player car confirming real hit
local TIER3_PLAYER_VEH_MOVING_NPC_MIN_SPEED_MPS = 5.0 -- Min NPC impact speed against moving player car
local TIER3_PLAYER_VEH_MIN_APPROACH_DOT = 0.35 -- Min forward alignment of NPC nose toward victim car
local TIER3_PLAYER_FAULT_SPEED_MARGIN_MPS = 3.0 -- Player clearly faster than NPC + aimed into NPC -> player fault
local TIER3_PLAYER_FAULT_APPROACH_DOT = 0.55 -- Player nose aimed directly at NPC car
local LAST_PLAYER_VEH_TTL_SEC = 60.0       -- Remember player's recently parked car for 60s on foot
local TIER3_PURSUIT_DIST_M = 10.0          -- Ideal cruiser pursuit distance
local TIER3_STOP_TRANSITION_MPS = 1.5      -- Suspect car speed threshold for dismount -> Tier 1/2
local TIER3_STOP_HOLD_SEC = 2.5            -- Seconds suspect car must remain stopped before dismount

local VEHICLE_SAMPLE_TTL_SEC = 6.0
local VEHICLE_PEAK_TTL_SEC = 2.5           -- Rolling pre-impact peak speed, pose & damage baseline window
local RECENT_DAMAGE_WINDOW_SEC = 3.0
local RECENT_DAMAGE_WINDOW_MS = math.floor(RECENT_DAMAGE_WINDOW_SEC * 1000) -- binary-verified arg3=timeWindowMs, arg4=minDamageFraction [0.0..1.0]
local ERROR_LOG_COOLDOWN_SEC = 10.0

-- Verified 1.0.2.1 constants
local VOL_SPHERE_HASH = 0xE63A0D71         -- joaat("volSphere")
local ENTITY_TYPE_PED = 1
local ENTITY_TYPE_VEHICLE = 2
local POP_TYPE_MAX_AMBIENT = 6             -- Binary-verified 1.0.2.1 (0x03C2FD10 LUT 0x06536C64): <=6 ambient/random; >=7 mission/scripted
local VEH_CLASS_EMERGENCY = 18
-- Verified 1.0.2.1 allied law/EMS/fire/security relationship group hashes (joaat).
-- NOTE: In live GTA VI 1.0.2.1, PED::GET_RELATIONSHIP_BETWEEN_PEDS(cop, ambient_civ) returns 1 (Respect),
-- so acquaintance-level 1..2 MUST NOT be used to classify allies; check relationship-group identity instead.
local ALLIED_COP_REL_GROUPS: { [number]: boolean } = {
	[0xA49E591C] = true, -- COP
	[0x11CA4541] = true, -- LAW
	[0xAD7B8C13] = true, -- MILITARY
	[0xE3D976F3] = true, -- ARMY
	[0xB0423AA0] = true, -- MEDIC
	[0xFC2CA767] = true, -- FIREMAN
	[0x94B5389D] = true, -- EMS
	[0xE609BB4B] = true, -- PARAMEDIC
	[0xB85C6736] = true, -- REL_GUARD
	[0xF50B51B7] = true, -- SECURITY_GUARD
	[0xA882EB57] = true, -- PRIVATE_SECURITY
	[0xBF0D8945] = true, -- REL_SECURITY
	[0x94A315B3] = true, -- REL_BOUNCER
	[0xE67AF088] = true, -- GUARD
	[0xC014351C] = true, -- SECURITY
}
local ARMED_MELEE = 1
local ARMED_PROJECTILE = 2
local ARMED_FIREARM = 4
local ARMED_LETHAL = 6                     -- firearm (4) | projectile (2)
local ARMED_ANY = 7                        -- melee (1) | projectile (2) | firearm (4)
local NULL_U64 = "0x0000000000000000"
local ZERO_HANDLE = string.rep("\0", 16)

-- ============================================================================
-- Types & Ephemeral Runtime State (never written to save files)
-- ============================================================================
type CopInfo = {
	ped: string,
	x: number,
	y: number,
	z: number,
	in_veh: boolean,
	veh: string?,
	is_driver: boolean,
	is_cruiser: boolean,
	veh_speed: number,
	in_combat: boolean,
	arresting: boolean,
	busy_with_player: boolean,
	busy_other: boolean,
}

type VehInfo = {
	veh: string,
	x: number,
	y: number,
	z: number,
	fwd_x: number,
	fwd_y: number,
	speed: number,
	body_dmg: number,
	collided: boolean,
	driver: string?,
	is_law_veh: boolean,
	is_law_or_emergency: boolean,
	is_player_car: boolean,
	is_ambient: boolean,
}

type NpcInfo = {
	ped: string,
	x: number,
	y: number,
	z: number,
	in_veh: boolean,
	veh: string?,
	veh_speed: number,
	armed_any: boolean,
	armed_lethal: boolean,
	shooting: boolean,
	in_combat: boolean,
	in_melee: boolean,
	melee_action: boolean,
	jacking: boolean,
	aiming: boolean,
	initiated_combat: boolean,
	fleeing: boolean,
	sprinting: boolean,
	responding_threat: boolean,
	current_target: string?,
	melee_target: string?,
	jack_target: string?,
	targeting_player: boolean,
	cuffed: boolean,
}

type CopAssignment = {
	last_task_sec: number,
	cruiser: string?,
	enabled_siren: boolean,
	dismounted: boolean,
}

type Incident = {
	suspect: string,
	tier: number,
	reason: string,
	started_sec: number,
	state: string,
	detained_sec: number,
	compliant: boolean,
	initial_dist: number,
	suspect_stopped_sec: number,
	cuffed: boolean,
	allow_world_event: boolean,
	cops: { [string]: CopAssignment },
}

type VehicleSample = {
	speed: number,
	body_dmg: number,
	seen_sec: number,
	x: number,
	y: number,
	fwd_x: number,
	fwd_y: number,
	peak_speed: number,
	peak_speed_sec: number,
	peak_x: number,
	peak_y: number,
	peak_fwd_x: number,
	peak_fwd_y: number,
	base_body_dmg: number,
	base_body_dmg_sec: number,
	parked_sec: number,
	last_driver: string?,
	last_driver_sec: number,
}

type Candidate = {
	npc: NpcInfo,
	tier: number,
	reason: string,
	priority: number,
	crash_victim: string?,
}

type RagdollSeenEntry = {
	first_sec: number,
	last_sec: number,
	matched: boolean,
}

type SenseBudget = {
	remaining: number,
}

local elapsed_sec = 0.0
local next_scan_sec = 0.0
local next_supp_cop_scan_sec = 0.0
local last_scan_had_supp_cop = false
local SUPP_COP_IDLE_SCAN_INTERVAL_SEC = 1.0
local next_warn_sec = 0.0
local tier0_cop_cursor = 1

-- Lightweight session diagnostics (logged only on 300s changed summary or unload; zero extra natives)
local diag_scans_with_cops = 0
local diag_supplemental_cops = 0
local diag_candidates_seen = 0
local diag_candidates_no_cop = 0
local diag_incidents_started = 0
local diag_last_summary_sec = 0.0
local diag_last_summary_total = 0

local tracked_player_ped: string? = nil
local last_player_veh: string? = nil
local last_player_veh_sec: number = -999.0
local scan_volume: number = -1
local law_itemset: number = 0
local world_itemset: number = 0

local active_incidents: { [string]: Incident } = {}
local active_incident_count = 0
local cop_to_suspect: { [string]: string } = {}
local gaze_cooldowns: { [string]: number } = {}
local suspect_cooldowns: { [string]: number } = {}
local vehicle_samples: { [string]: VehicleSample } = {}
local ped_ragdoll_seen: { [string]: RagdollSeenEntry } = {}

-- Shared cross-mod state (received via vise.events; automatically expires if publisher absent)
local IB_STATE_TTL_SEC = 3.5
local GS_DEFENDERS_TTL_SEC = 3.5
local ib_clean_victim = false
local ib_hard_offense = false
local ib_updated_sec = -999.0
local ib_aggressors: { [string]: boolean } = {}
local ib_provoked: { [string]: boolean } = {}

local gs_defenders: { [string]: boolean } = {}
local gs_defenders_updated_sec = -999.0

local contractor_crew: { [string]: boolean } = {}
local contractor_guests: { [string]: boolean } = {}
local contractor_mark: string? = nil

local function is_contractor_entity(ped: string): boolean
	return contractor_crew[ped] == true or contractor_guests[ped] == true or contractor_mark == ped
end

-- ============================================================================
-- Helpers
-- ============================================================================
local function log_info(msg: string)
	vise.log(LOG_PREFIX .. msg)
end

local function warn_throttled(context: string, err: any)
	if elapsed_sec < next_warn_sec then
		return
	end
	next_warn_sec = elapsed_sec + ERROR_LOG_COOLDOWN_SEC
	vise.log(LOG_PREFIX .. "warn: " .. context .. ": " .. tostring(err))
end

local function is_finite_number(v: any): boolean
	return type(v) == "number" and v == v and v ~= math.huge and v ~= -math.huge
end

local function is_valid_handle(handle: any): boolean
	if type(handle) ~= "string" or #handle == 0 then
		return false
	end
	if vise and vise.native and vise.native.handle_valid then
		local ok, valid = pcall(vise.native.handle_valid, handle)
		return ok and valid == true
	end
	return #handle == 16 and handle ~= ZERO_HANDLE
end

local function hex32_to_handle(hex: any): string?
	if type(hex) ~= "string" or #hex ~= 32 then
		return nil
	end
	local bytes = table.create(16)
	for i = 1, 16 do
		local b = tonumber(string.sub(hex, i * 2 - 1, i * 2), 16)
		if b == nil then
			return nil
		end
		bytes[i] = string.char(b)
	end
	local h = table.concat(bytes)
	if h == ZERO_HANDLE then
		return nil
	end
	return h
end

local function is_ib_state_fresh(): boolean
	return ib_updated_sec > -100.0 and (elapsed_sec - ib_updated_sec) <= IB_STATE_TTL_SEC
end

local function is_gs_defender(ped: string): boolean
	if gs_defenders_updated_sec <= -100.0 or (elapsed_sec - gs_defenders_updated_sec) > GS_DEFENDERS_TTL_SEC then
		return false
	end
	return gs_defenders[ped] == true
end

local function has_any_ib_aggressor(): boolean
	if not is_ib_state_fresh() or not ib_clean_victim or ib_hard_offense then
		return false
	end
	for _ in ib_aggressors do
		return true
	end
	return false
end

local function is_ib_unprovoked_aggressor(ped: string): boolean
	return is_ib_state_fresh() and ib_clean_victim and (not ib_hard_offense) and ib_aggressors[ped] == true
end

local function is_ib_provoked_ped(ped: string): boolean
	return is_ib_state_fresh() and ib_provoked[ped] == true
end

local function safe_call(native_name: string, sig: string, ...: any): (boolean, any, any, any)
	local ok, r1, r2, r3 = pcall(vise.native.call, native_name, sig, ...)
	if not ok then
		warn_throttled(native_name, r1)
		return false, nil, nil, nil
	end
	return true, r1, r2, r3
end

local function dist_3d(ax: number, ay: number, az: number, bx: number, by: number, bz: number): number
	local dx = ax - bx
	local dy = ay - by
	local dz = az - bz
	return math.sqrt(dx * dx + dy * dy + dz * dz)
end

local function dot_toward_2d(fx: number, fy: number, dx: number, dy: number): number
	local dlen = math.sqrt(dx * dx + dy * dy)
	if dlen < 1e-4 then
		return 1.0
	end
	return (fx * dx + fy * dy) / dlen
end

local function suspect_compliance_roll(handle: string): number
	-- 53-bit exact polynomial hash (max intermediate 2147483646 * 131 + 255 << 2^53)
	local h = 5381
	for i = 1, #handle do
		h = (h * 131 + string.byte(handle, i)) % 2147483647
	end
	return h % 100
end

local function is_mission_active(): boolean
	local story_checked = false
	if vise and vise.story and type(vise.story.is_mission_active) == "function" then
		local ok_st, st_active = pcall(vise.story.is_mission_active)
		if ok_st then
			story_checked = true
			if st_active == true then
				return true
			end
		end
	end
	local ok_mis, in_mission_inv = safe_call("INVENTORY::_HAS_PLAYER_GOT_MISSION_INVENTORY", "->b")
	if ok_mis then
		return in_mission_inv == true
	end
	-- Fail-CLOSED if mission checks error/are unavailable (treat as in-mission)
	if not story_checked then
		return true
	end
	return true
end

local function is_entity_alive(ent: string): boolean
	if not is_valid_handle(ent) then
		return false
	end
	local ok_ex, exists = safe_call("ENTITY::DOES_ENTITY_EXIST", "h->b", ent)
	if not ok_ex or exists ~= true then
		return false
	end
	local ok_dead, dead = safe_call("ENTITY::IS_ENTITY_DEAD", "h->b", ent)
	if ok_dead and dead == true then
		return false
	end
	return true
end

local function is_ped_alive(ped: string): boolean
	if not is_entity_alive(ped) then
		return false
	end
	local ok_dying, dying = safe_call("PED::IS_PED_DEAD_OR_DYING", "h->b", ped)
	if ok_dying and dying == true then
		return false
	end
	return true
end

local function is_ped_incapacitated_or_ko(ped: string): boolean
	local ok_inc, inc = safe_call("PED::IS_PED_INCAPACITATED", "h->b", ped)
	if ok_inc and inc == true then
		return true
	end
	local ok_ko, ko = safe_call("PED::WAS_PED_KNOCKED_OUT", "h->b", ped)
	if ok_ko and ko == true then
		return true
	end
	return false
end

local function is_ambient_entity(ent: string): boolean
	local ok_mis, is_mission = safe_call("ENTITY::IS_ENTITY_A_MISSION_ENTITY", "h->b", ent)
	if not ok_mis or is_mission == true then
		return false
	end
	local ok_pop, pop_type = safe_call("ENTITY::GET_ENTITY_POPULATION_TYPE", "h->i32", ent)
	if ok_pop and is_finite_number(pop_type) and (pop_type :: number) > POP_TYPE_MAX_AMBIENT then
		return false
	end
	return true
end

local function is_law_or_emergency_vehicle(veh: string): boolean
	local ok_law, is_law = safe_call("VEHICLE::_IS_LAW_ENFORCEMENT_VEHICLE", "h->b", veh)
	if ok_law and is_law == true then
		return true
	end
	local ok_cls, vclass = safe_call("VEHICLE::GET_VEHICLE_CLASS", "h->i32", veh)
	if ok_cls and is_finite_number(vclass) and math.floor(vclass :: number) == VEH_CLASS_EMERGENCY then
		return true
	end
	return false
end

local function is_allied_to_cop(cop: string, npc: string): boolean
	local ok_nr, npc_rel = safe_call("PED::GET_PED_RELATIONSHIP_GROUP_HASH", "h->u32", npc)
	if not ok_nr or not is_finite_number(npc_rel) then
		return false
	end
	local nr = math.floor(npc_rel :: number)
	if nr == 0 then
		return false
	end
	if ALLIED_COP_REL_GROUPS[nr] == true then
		return true
	end
	local ok_cr, cop_rel = safe_call("PED::GET_PED_RELATIONSHIP_GROUP_HASH", "h->u32", cop)
	if ok_cr and is_finite_number(cop_rel) and math.floor(cop_rel :: number) == nr then
		return true
	end
	return false
end

-- ============================================================================
-- Reusable Volume + 2 ItemSet Lifecycle Management
-- ============================================================================
local function destroy_world_scan_resources(unconditional: boolean?)
	if scan_volume ~= -1 and scan_volume ~= 0 then
		if unconditional == true then
			safe_call("VOLUME::DELETE_VOLUME", "i32->", scan_volume)
		else
			local ok_v, exists = safe_call("VOLUME::DOES_VOLUME_EXIST", "i32->b", scan_volume)
			if ok_v and exists == true then
				safe_call("VOLUME::DELETE_VOLUME", "i32->", scan_volume)
			end
		end
	end
	scan_volume = -1

	if world_itemset ~= 0 and world_itemset ~= -1 then
		if unconditional == true then
			safe_call("ITEMSETS::_CLEAR_ITEMSET", "i32->", world_itemset)
			safe_call("ITEMSETS::DESTROY_ITEMSET", "i32->", world_itemset)
		else
			local ok_w, valid_w = safe_call("ITEMSETS::IS_ITEMSET_VALID", "i32->b", world_itemset)
			if ok_w and valid_w == true then
				safe_call("ITEMSETS::DESTROY_ITEMSET", "i32->", world_itemset)
			end
		end
	end
	world_itemset = 0
end

local function destroy_scan_resources()
	destroy_world_scan_resources()

	if law_itemset ~= 0 and law_itemset ~= -1 then
		local ok_l, valid_l = safe_call("ITEMSETS::IS_ITEMSET_VALID", "i32->b", law_itemset)
		if ok_l and valid_l == true then
			safe_call("ITEMSETS::DESTROY_ITEMSET", "i32->", law_itemset)
		end
	end
	law_itemset = 0
end

local function ensure_scan_volume(px: number, py: number, pz: number): number
	if scan_volume ~= -1 and scan_volume ~= 0 then
		local ok_ex, exists = safe_call("VOLUME::DOES_VOLUME_EXIST", "i32->b", scan_volume)
		if ok_ex and exists == true then
			safe_call("VOLUME::SET_VOLUME_COORDS", "i32,v3->b", scan_volume, px, py, pz)
			return scan_volume
		end
		scan_volume = -1
	end

	local ok_new, vol = safe_call(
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
	if ok_new and is_finite_number(vol) and (vol :: number) ~= -1 and (vol :: number) ~= 0 then
		scan_volume = math.floor(vol :: number)
		return scan_volume
	end
	return -1
end

local function ensure_itemset(current_id: number): number
	if current_id ~= 0 and current_id ~= -1 then
		local ok_valid, valid = safe_call("ITEMSETS::IS_ITEMSET_VALID", "i32->b", current_id)
		if ok_valid and valid == true then
			return current_id
		end
	end
	local ok_new, new_set = safe_call("ITEMSETS::CREATE_ITEMSET", "b->i32", true)
	if ok_new and is_finite_number(new_set) and (new_set :: number) ~= 0 and (new_set :: number) ~= -1 then
		return math.floor(new_set :: number)
	end
	return 0
end

-- ============================================================================
-- Incident Cleanup & Full Teardown
-- ============================================================================
local function release_cop_assignment(cop: string, assign: CopAssignment, allow_natives: boolean)
	cop_to_suspect[cop] = nil
	if not allow_natives then
		return
	end
	if is_ped_alive(cop) then
		safe_call("TASK::CLEAR_PED_TASKS", "h,b->", cop, false)
	end
	if assign.enabled_siren and assign.cruiser ~= nil and is_valid_handle(assign.cruiser) then
		if is_entity_alive(assign.cruiser) then
			safe_call("VEHICLE::SET_VEHICLE_SIREN", "h,b->", assign.cruiser, false)
		end
	end
end

local function release_incident(suspect: string, reason: string, allow_natives: boolean, preserve_cops: boolean?)
	local inc = active_incidents[suspect]
	if inc == nil then
		return
	end
	local clear_cops = allow_natives and (preserve_cops ~= true)
	for cop, assign in inc.cops do
		release_cop_assignment(cop, assign, clear_cops)
	end
	if allow_natives and inc.cuffed and is_ped_alive(suspect) then
		safe_call("TASK::UNCUFF_PED", "h->", suspect)
		safe_call("TASK::CLEAR_PED_TASKS", "h,b->", suspect, false)
	end
	active_incidents[suspect] = nil
	active_incident_count -= 1
	if active_incident_count < 0 then
		active_incident_count = 0
	end
	suspect_cooldowns[suspect] = elapsed_sec + SUSPECT_COOLDOWN_SEC
	log_info(string.format("ended Tier %d incident (%s -> %s)", inc.tier, inc.reason, reason))
end

local function teardown_all(reason: string, allow_natives: boolean, destroy_pools: boolean)
	local had_incidents = active_incident_count > 0
	local keys: { string } = {}
	for suspect in active_incidents do
		table.insert(keys, suspect)
	end
	for _, suspect in keys do
		release_incident(suspect, reason, allow_natives)
	end
	active_incidents = {}
	active_incident_count = 0
	cop_to_suspect = {}
	gaze_cooldowns = {}
	suspect_cooldowns = {}
	vehicle_samples = {}
	ped_ragdoll_seen = {}
	last_player_veh = nil
	last_player_veh_sec = -999.0
	ib_clean_victim = false
	ib_hard_offense = false
	ib_updated_sec = -999.0
	ib_aggressors = {}
	ib_provoked = {}
	gs_defenders = {}
	gs_defenders_updated_sec = -999.0
	tier0_cop_cursor = 1
	next_supp_cop_scan_sec = 0.0
	last_scan_had_supp_cop = false
	if allow_natives and destroy_pools then
		destroy_scan_resources()
	else
		scan_volume = -1
		law_itemset = 0
		world_itemset = 0
	end
	if had_incidents then
		log_info("teardown complete (" .. reason .. ")")
	end
end

-- ============================================================================
-- Senses Helpers (Explicit 1.0.2.1 ABIs, orthogonal to chill_cops senses mult)
-- ============================================================================
local function can_cop_see(
	cop: CopInfo,
	npc: NpcInfo,
	dist: number,
	max_dist: number,
	sense_budget: SenseBudget,
	crash_victim: string?
): boolean
	if dist > max_dist or sense_budget.remaining <= 0 then
		return false
	end
	sense_budget.remaining -= 1
	-- Binary-verified 1.0.2.1 (0x03C0D2C0->0x03C2D500->0x018E53E0):
	-- ENTITY::HAS_ENTITY_CLEAR_LOS_TO_ENTITY(ent1, ent2, bIgnoreVisionCone, bIgnoreSeeingRange)
	-- arg3=false sets 0x01000000 (enforces central + peripheral ped eye/head vision cone for CPed,
	-- or forward 180-deg hemisphere dot(to_target, veh_fwd) >= 0 for CVehicle; NEVER 360-deg omniscient).
	-- arg4=false enforces engine seeing range (day/night/weather). (PED::_CAN_PED_SEE_TARGET_ENTITY is misnamed animal wind/scent!)
	local ok_see, can_see = safe_call("ENTITY::HAS_ENTITY_CLEAR_LOS_TO_ENTITY", "h,h,b,b->b", cop.ped, npc.ped, false, false)
	if ok_see and can_see == true then
		return true
	end
	-- Binary-verified 1.0.2.1 (0x140084350 / 0x1408B8BD0 / 0x1418E592F):
	-- When cop is seated inside a cruiser, HAS_ENTITY_CLEAR_LOS_TO_ENTITY(cop.ped, ...) can hit the
	-- cruiser's own cabin/windshield when cop.veh is not added to the raycast exclude list. Checking
	-- from cop.veh directly excludes cop.veh itself while still enforcing the cruiser's forward
	-- 180-deg hemisphere and full physics raycast.
	if cop.in_veh and cop.veh ~= nil then
		if npc.in_veh and npc.veh ~= nil and sense_budget.remaining > 0 then
			sense_budget.remaining -= 1
			local ok_cvv, can_see_cvv = safe_call("ENTITY::HAS_ENTITY_CLEAR_LOS_TO_ENTITY", "h,h,b,b->b", cop.veh, npc.veh, false, false)
			if ok_cvv and can_see_cvv == true then
				return true
			end
		end
		if sense_budget.remaining > 0 then
			sense_budget.remaining -= 1
			local ok_cvp, can_see_cvp = safe_call("ENTITY::HAS_ENTITY_CLEAR_LOS_TO_ENTITY", "h,h,b,b->b", cop.veh, npc.ped, false, false)
			if ok_cvp and can_see_cvp == true then
				return true
			end
		end
	end
	-- When the suspect is seated inside a vehicle, check vision cone + LOS against the vehicle itself
	-- so car roof/pillars do not falsely blind an officer watching a vehicular assault in plain sight.
	if npc.in_veh and npc.veh ~= nil and sense_budget.remaining > 0 then
		sense_budget.remaining -= 1
		local ok_sv, can_see_veh = safe_call("ENTITY::HAS_ENTITY_CLEAR_LOS_TO_ENTITY", "h,h,b,b->b", cop.ped, npc.veh, false, false)
		if ok_sv and can_see_veh == true then
			return true
		end
	end
	-- Tier 3 vehicular crash occlusion fix: when the struck victim (e.g. player's car or struck ped)
	-- sits directly between the watching cruiser and the ramming car, the ray to npc.veh hits the
	-- victim car itself. Checking cone+raycast LOS to the crash victim still strictly enforces the
	-- cruiser's forward hemisphere and world-geometry raycast (NEVER 360-deg x-ray).
	if crash_victim ~= nil and is_valid_handle(crash_victim) and crash_victim ~= cop.ped and crash_victim ~= cop.veh then
		if cop.in_veh and cop.veh ~= nil and sense_budget.remaining > 0 then
			sense_budget.remaining -= 1
			local ok_cvc, can_see_cvc = safe_call("ENTITY::HAS_ENTITY_CLEAR_LOS_TO_ENTITY", "h,h,b,b->b", cop.veh, crash_victim, false, false)
			if ok_cvc and can_see_cvc == true then
				return true
			end
		end
		if sense_budget.remaining > 0 then
			sense_budget.remaining -= 1
			local ok_cpc, can_see_cpc = safe_call("ENTITY::HAS_ENTITY_CLEAR_LOS_TO_ENTITY", "h,h,b,b->b", cop.ped, crash_victim, false, false)
			if ok_cpc and can_see_cpc == true then
				return true
			end
		end
	end
	return false
end

local function can_cop_detect_tier3(
	cop: CopInfo,
	npc: NpcInfo,
	dist: number,
	sense_budget: SenseBudget,
	crash_victim: string?
): boolean
	if can_cop_see(cop, npc, dist, TIER3_MAX_DIST_M, sense_budget, crash_victim) then
		return true
	end
	-- Close-range crash/scream awareness (<= 25m): a cop parked sideways or facing away right next
	-- to a pedestrian run-over hears the impact/screams and turns to look. arg3=true relaxes only
	-- the forward vision cone while STILL executing the full 3D world-geometry raycast (arg4=false),
	-- so walls/buildings remain strictly opaque (ZERO through-wall x-ray).
	if dist <= TIER3_CLOSE_AWARENESS_DIST_M and sense_budget.remaining > 0 then
		local cop_eye = if cop.in_veh and cop.veh ~= nil then cop.veh else cop.ped
		local target_ent = if npc.in_veh and npc.veh ~= nil then npc.veh else npc.ped
		sense_budget.remaining -= 1
		local ok_c1, clear1 = safe_call("ENTITY::HAS_ENTITY_CLEAR_LOS_TO_ENTITY", "h,h,b,b->b", cop_eye, target_ent, true, false)
		if ok_c1 and clear1 == true then
			return true
		end
		if
			crash_victim ~= nil
			and is_valid_handle(crash_victim)
			and crash_victim ~= cop.ped
			and crash_victim ~= cop.veh
			and crash_victim ~= target_ent
			and sense_budget.remaining > 0
		then
			sense_budget.remaining -= 1
			local ok_c2, clear2 = safe_call("ENTITY::HAS_ENTITY_CLEAR_LOS_TO_ENTITY", "h,h,b,b->b", cop_eye, crash_victim, true, false)
			if ok_c2 and clear2 == true then
				return true
			end
		end
	end
	return false
end

local function can_cop_detect_tier2(cop: CopInfo, npc: NpcInfo, dist: number, sense_budget: SenseBudget): boolean
	if dist <= TIER2_SIGHT_DIST_M and can_cop_see(cop, npc, dist, TIER2_SIGHT_DIST_M, sense_budget) then
		return true
	end
	if dist <= TIER2_HEAR_DIST_M and sense_budget.remaining > 0 then
		sense_budget.remaining -= 1
		local ok_hear, can_hear = safe_call("PED::_CAN_PED_HEAR_TARGET_PED", "h,h->b", cop.ped, npc.ped)
		if ok_hear and can_hear == true then
			return true
		end
	end
	return false
end

-- ============================================================================
-- Bounded World Collection (<=12 cops, <=18 vehs, <=28 NPCs)
-- ============================================================================
local function inspect_cop_ped(
	cop_h: string,
	player_ped: string,
	partner_ped: string?,
	player_wanted: number,
	by_ped: { [string]: CopInfo },
	list: { CopInfo }
)
	if cop_h == player_ped or cop_h == partner_ped or by_ped[cop_h] ~= nil then
		return
	end
	if not is_ped_alive(cop_h) or not is_ambient_entity(cop_h) then
		return
	end
	local ok_ip, is_ped = safe_call("ENTITY::IS_ENTITY_A_PED", "h->b", cop_h)
	local ok_cp, is_cop = safe_call("PED::_IS_PED_A_COP", "h->b", cop_h)
	local ok_fc, fac = safe_call("LAW::_GET_LAW_FACTION_OF_PED", "h->i32", cop_h)
	local is_law_ped = (ok_cp and is_cop == true) or (ok_fc and is_finite_number(fac) and math.floor(fac :: number) ~= 0)
	if not ok_ip or is_ped ~= true or not is_law_ped then
		return
	end
	-- Never hijack scripted / traffic-stop officers (e.g. sorryofficer sets BLOCKING_OF_NON_TEMPORARY_EVENTS=true).
	local ok_blk, blocking = safe_call("PED::_GET_BLOCKING_OF_NON_TEMPORARY_EVENTS", "h->b", cop_h)
	if ok_blk and blocking == true then
		return
	end
	local ok_pos, cx, cy, cz = safe_call("ENTITY::GET_ENTITY_COORDS", "h,b->v3", cop_h, true)
	if not ok_pos or not is_finite_number(cx) or not is_finite_number(cy) or not is_finite_number(cz) then
		return
	end
	local ok_cmb, in_combat = safe_call("PED::IS_PED_IN_COMBAT", "h,u64,u64->b", cop_h, NULL_U64, NULL_U64)
	local ok_arr, arresting = safe_call("TASK::_IS_PED_ARRESTING_ANY_PED", "h->b", cop_h)
	local ok_iv, in_veh = safe_call("PED::IS_PED_IN_ANY_VEHICLE", "h,b,b,b->b", cop_h, false, false, false)

	local veh: string? = nil
	local is_driver = false
	local is_cruiser = false
	local veh_speed = 0.0
	if ok_iv and in_veh == true then
		local ok_v, v = safe_call("PED::GET_VEHICLE_PED_IS_USING", "h,b->h", cop_h, false)
		if ok_v and is_valid_handle(v) and is_entity_alive(v :: string) then
			local ok_isv, is_v = safe_call("ENTITY::IS_ENTITY_A_VEHICLE", "h->b", v)
			if ok_isv and is_v == true then
				veh = v :: string
				local ok_drv, drv = safe_call("VEHICLE::GET_DRIVER_OF_VEHICLE", "h->h", veh)
				is_driver = ok_drv and drv == cop_h
				local ok_lv, lv = safe_call("VEHICLE::_IS_LAW_ENFORCEMENT_VEHICLE", "h->b", veh)
				is_cruiser = ok_lv and lv == true
				local ok_spd, spd = safe_call("ENTITY::GET_ENTITY_SPEED", "h->f32", veh)
				if ok_spd and is_finite_number(spd) then
					veh_speed = spd :: number
				end
			end
		end
	end

	local is_in_combat = ok_cmb and in_combat == true
	local is_arresting = ok_arr and arresting == true
	-- While player is wanted (>0 stars), never hijack nearby law peds (whether
	-- fighting, searching, or driving to intercept) and never clear their tasks/siren.
	local busy_with_player = player_wanted > 0

	local assigned_here = cop_to_suspect[cop_h] ~= nil
	local busy_other = (not assigned_here) and (is_in_combat or is_arresting)

	local info: CopInfo = {
		ped = cop_h,
		x = cx :: number,
		y = cy :: number,
		z = cz :: number,
		in_veh = ok_iv and in_veh == true,
		veh = veh,
		is_driver = is_driver,
		is_cruiser = is_cruiser,
		veh_speed = veh_speed,
		in_combat = is_in_combat,
		arresting = is_arresting,
		busy_with_player = busy_with_player,
		busy_other = busy_other,
	}
	by_ped[cop_h] = info
	table.insert(list, info)
end

local function collect_cops(
	px: number,
	py: number,
	pz: number,
	player_ped: string,
	partner_ped: string?,
	player_wanted: number
): ({ CopInfo }, { [string]: CopInfo })
	local list: { CopInfo } = {}
	local by_ped: { [string]: CopInfo } = {}

	law_itemset = ensure_itemset(law_itemset)
	if law_itemset == 0 then
		return list, by_ped
	end

	safe_call("ITEMSETS::_CLEAR_ITEMSET", "i32->", law_itemset)
	safe_call("LAW::_GET_LAW_PEDS_IN_SPHERE", "v3,f32,i32->", px, py, pz, SCAN_RADIUS_M, law_itemset)

	local ok_sz, sz_raw = safe_call("ITEMSETS::GET_ITEMSET_SIZE", "i32->i32", law_itemset)
	if ok_sz and is_finite_number(sz_raw) and (sz_raw :: number) > 0 then
		local limit = math.min(math.floor(sz_raw :: number), MAX_COPS_PER_SCAN)
		for i = 0, limit - 1 do
			local ok_it, item = safe_call("ITEMSETS::GET_INDEXED_ITEM_IN_ITEMSET", "i32,i32->i32", i, law_itemset)
			if ok_it and is_finite_number(item) and (item :: number) ~= 0 then
				local ok_e, cop = safe_call("MISC::_GET_ENTITY_FROM_ITEM", "i32->h", math.floor(item :: number))
				if ok_e and is_valid_handle(cop) then
					inspect_cop_ped(cop :: string, player_ped, partner_ped, player_wanted, by_ped, list)
				end
			end
		end
	end

	safe_call("ITEMSETS::_CLEAR_ITEMSET", "i32->", law_itemset)

	-- Keep actively assigned pursuing cops tracked past the 65 m initial sphere (up to
	-- INCIDENT_ESCAPE_DIST_M = 120 m) so Tier 3 vehicle chases don't prematurely drop!
	if player_wanted <= 0 then
		for cop_h in cop_to_suspect do
			if by_ped[cop_h] == nil then
				inspect_cop_ped(cop_h, player_ped, partner_ped, player_wanted, by_ped, list)
			end
		end
	end

	return list, by_ped
end

local function build_veh_info(vh: string, is_player_car: boolean, prefetched_driver: string?, has_prefetched_driver: boolean?): VehInfo?
	local ok_pos, vx, vy, vz = safe_call("ENTITY::GET_ENTITY_COORDS", "h,b->v3", vh, true)
	if not ok_pos or not is_finite_number(vx) or not is_finite_number(vy) or not is_finite_number(vz) then
		return nil
	end
	local ok_spd, spd = safe_call("ENTITY::GET_ENTITY_SPEED", "h->f32", vh)
	local ok_bh, bh = safe_call("VEHICLE::GET_VEHICLE_BODY_HEALTH", "h->f32", vh)
	local ok_dmg, bdmg = safe_call("VEHICLE::_GET_VEHICLE_BODY_DAMAGE_LEVEL", "h->f32", vh)
	local ok_col, col = safe_call("ENTITY::HAS_ENTITY_COLLIDED_WITH_ANYTHING", "h->b", vh)
	local driver: string? = prefetched_driver
	if has_prefetched_driver ~= true then
		local ok_drv, drv = safe_call("VEHICLE::GET_DRIVER_OF_VEHICLE", "h->h", vh)
		driver = if ok_drv and is_valid_handle(drv) then (drv :: string) else nil
	end
	-- Prefer true 2D travel direction from ENTITY::GET_ENTITY_VELOCITY(vh, -1) when moving (>= 0.5 m/s)
	-- so reversing impacts orient along actual motion; fall back to forward vector at rest.
	local fwd_x, fwd_y = 0.0, 0.0
	local ok_vel, vel_x, vel_y = safe_call("ENTITY::GET_ENTITY_VELOCITY", "h,i32->v3", vh, -1)
	if ok_vel and is_finite_number(vel_x) and is_finite_number(vel_y) then
		local vvx = vel_x :: number
		local vvy = vel_y :: number
		local vlen = math.sqrt(vvx * vvx + vvy * vvy)
		if vlen >= 0.5 then
			fwd_x = vvx / vlen
			fwd_y = vvy / vlen
		end
	end
	if fwd_x == 0.0 and fwd_y == 0.0 then
		local ok_fwd, fx_raw, fy_raw = safe_call("ENTITY::GET_ENTITY_FORWARD_VECTOR", "h->v3", vh)
		if ok_fwd and is_finite_number(fx_raw) and is_finite_number(fy_raw) then
			local fx = fx_raw :: number
			local fy = fy_raw :: number
			local flen = math.sqrt(fx * fx + fy * fy)
			if flen > 1e-4 then
				fwd_x = fx / flen
				fwd_y = fy / flen
			end
		end
	end
	local health_dmg = 0.0
	if ok_bh and is_finite_number(bh) then
		local h_val = bh :: number
		if h_val > 1.5 then
			health_dmg = math.clamp(1.0 - (h_val / 1000.0), 0.0, 1.0)
		else
			health_dmg = math.clamp(1.0 - h_val, 0.0, 1.0)
		end
	end
	local level_dmg = if ok_dmg and is_finite_number(bdmg) then math.max(0.0, bdmg :: number) else 0.0
	local body_dmg = math.max(health_dmg, level_dmg)

	local is_law_veh = false
	local is_law_or_emerg = false
	if not is_player_car then
		local ok_lv, lv = safe_call("VEHICLE::_IS_LAW_ENFORCEMENT_VEHICLE", "h->b", vh)
		is_law_veh = ok_lv and lv == true
		if is_law_veh then
			is_law_or_emerg = true
		else
			local ok_cls, vclass = safe_call("VEHICLE::GET_VEHICLE_CLASS", "h->i32", vh)
			is_law_or_emerg = ok_cls and is_finite_number(vclass) and math.floor(vclass :: number) == VEH_CLASS_EMERGENCY
		end
	end

	return {
		veh = vh,
		x = vx :: number,
		y = vy :: number,
		z = vz :: number,
		fwd_x = fwd_x,
		fwd_y = fwd_y,
		speed = if ok_spd and is_finite_number(spd) then (spd :: number) else 0.0,
		body_dmg = body_dmg,
		collided = ok_col and col == true,
		driver = driver,
		is_law_veh = is_law_veh,
		is_law_or_emergency = is_law_or_emerg,
		is_player_car = is_player_car,
		is_ambient = (not is_player_car) and is_ambient_entity(vh),
	}
end

local function get_veh_recent_driver(vinfo: VehInfo, samp: VehicleSample?): string?
	if vinfo.driver ~= nil then
		return vinfo.driver
	end
	if samp ~= nil and samp.last_driver ~= nil and (elapsed_sec - samp.last_driver_sec) <= VEHICLE_PEAK_TTL_SEC then
		return samp.last_driver
	end
	return nil
end

local function collect_vehicles(vol: number, player_veh: string?, parked_player_veh: string?): ({ VehInfo }, { [string]: VehInfo })
	local list: { VehInfo } = {}
	local by_veh: { [string]: VehInfo } = {}

	world_itemset = ensure_itemset(world_itemset)
	if world_itemset == 0 or vol == -1 then
		return list, by_veh
	end

	safe_call("ITEMSETS::_CLEAR_ITEMSET", "i32->", world_itemset)
	local ok_fill, found = safe_call("ENTITY::_GET_ENTITY_ALL_IN_VOLUME", "i32,i32,i32->i32", vol, world_itemset, ENTITY_TYPE_VEHICLE)
	if ok_fill and is_finite_number(found) and (found :: number) > 0 then
		local ok_sz, sz_raw = safe_call("ITEMSETS::GET_ITEMSET_SIZE", "i32->i32", world_itemset)
		local total = if ok_sz and is_finite_number(sz_raw) then math.floor(sz_raw :: number) else math.floor(found :: number)
		local raw_limit = math.min(total, MAX_VEH_ITEMS_PER_SCAN)

		for i = 0, raw_limit - 1 do
			if #list >= MAX_VEHS_PER_SCAN then
				break
			end
			local ok_it, item = safe_call("ITEMSETS::GET_INDEXED_ITEM_IN_ITEMSET", "i32,i32->i32", i, world_itemset)
			if ok_it and is_finite_number(item) and (item :: number) ~= 0 then
				local ok_e, veh = safe_call("MISC::_GET_ENTITY_FROM_ITEM", "i32->h", math.floor(item :: number))
				if ok_e and is_valid_handle(veh) then
					local vh = veh :: string
					if by_veh[vh] == nil then
						local is_pcar = (vh == player_veh) or (parked_player_veh ~= nil and vh == parked_player_veh)
						local ok_iv, is_veh = safe_call("ENTITY::IS_ENTITY_A_VEHICLE", "h->b", vh)
						if ok_iv and is_veh == true then
							-- Spatial query returns parked empty cars first; skip empty non-player vehicles
							-- cheaply so occupied driving vehicles at higher indices are never starved out,
							-- while preserving recently-occupied vehicles whose driver just bailed after a crash.
							local ok_drv, drv = safe_call("VEHICLE::GET_DRIVER_OF_VEHICLE", "h->h", vh)
							local drv_h: string? = if ok_drv and is_valid_handle(drv) then (drv :: string) else nil
							local prev_samp = vehicle_samples[vh]
							local has_recent_drv = prev_samp ~= nil
								and prev_samp.last_driver ~= nil
								and (elapsed_sec - prev_samp.last_driver_sec) <= VEHICLE_PEAK_TTL_SEC
							if (is_pcar or drv_h ~= nil or has_recent_drv) and is_entity_alive(vh) then
								local info = build_veh_info(vh, is_pcar, drv_h, true)
								if info ~= nil then
									by_veh[vh] = info
									table.insert(list, info)
								end
							end
						end
					end
				end
			end
		end
	end

	safe_call("ITEMSETS::_CLEAR_ITEMSET", "i32->", world_itemset)

	-- Ensure player's occupied OR recently parked vehicle is present with real speed/heading/health as a potential ram victim (never a suspect)
	if player_veh ~= nil and is_valid_handle(player_veh) and by_veh[player_veh] == nil and is_entity_alive(player_veh) then
		local info = build_veh_info(player_veh, true)
		if info ~= nil then
			by_veh[player_veh] = info
			table.insert(list, info)
		end
	end
	if parked_player_veh ~= nil and parked_player_veh ~= player_veh and is_valid_handle(parked_player_veh) and by_veh[parked_player_veh] == nil and is_entity_alive(parked_player_veh) then
		local info = build_veh_info(parked_player_veh, true)
		if info ~= nil then
			by_veh[parked_player_veh] = info
			table.insert(list, info)
		end
	end

	return list, by_veh
end

local function is_eligible_suspect_ped(
	ped: string,
	player_ped: string,
	partner_ped: string?,
	cops_by_ped: { [string]: CopInfo },
	vehs_by_id: { [string]: VehInfo },
	allow_confirmed_world_event: boolean?
): (boolean, boolean, string?, number, boolean)
	if
		not is_valid_handle(ped)
		or ped == player_ped
		or ped == partner_ped
		or cops_by_ped[ped] ~= nil
		or is_gs_defender(ped)
		or is_contractor_entity(ped)
	then
		return false, false, nil, 0.0, false
	end
	if not is_ped_alive(ped) or is_ped_incapacitated_or_ko(ped) then
		return false, false, nil, 0.0, false
	end
	local ok_ip, is_ped = safe_call("ENTITY::IS_ENTITY_A_PED", "h->b", ped)
	if not ok_ip or is_ped ~= true then
		return false, false, nil, 0.0, false
	end
	local ok_pl, is_player = safe_call("PED::IS_PED_A_PLAYER", "h->b", ped)
	if ok_pl and is_player == true then
		return false, false, nil, 0.0, false
	end
	local ok_an, is_animal = safe_call("ENTITY::GET_IS_ANIMAL", "h->b", ped)
	if ok_an and is_animal == true then
		return false, false, nil, 0.0, false
	end
	local ok_hu, is_human = safe_call("PED::IS_PED_HUMAN", "h->b", ped)
	if ok_hu and is_human ~= true then
		return false, false, nil, 0.0, false
	end
	if allow_confirmed_world_event ~= true and not is_ambient_entity(ped) then
		return false, false, nil, 0.0, false
	end
	local ok_cop, is_cop = safe_call("PED::_IS_PED_A_COP", "h->b", ped)
	if ok_cop and is_cop == true then
		return false, false, nil, 0.0, true
	end
	local ok_fac, faction = safe_call("LAW::_GET_LAW_FACTION_OF_PED", "h->i32", ped)
	if ok_fac and is_finite_number(faction) and math.floor(faction :: number) ~= 0 then
		return false, false, nil, 0.0, true
	end

	local ok_iv, in_veh = safe_call("PED::IS_PED_IN_ANY_VEHICLE", "h,b,b,b->b", ped, false, false, false)
	local veh: string? = nil
	local veh_speed = 0.0
	if ok_iv and in_veh == true then
		local ok_v, v = safe_call("PED::GET_VEHICLE_PED_IS_USING", "h,b->h", ped, false)
		if ok_v and is_valid_handle(v) then
			local vh = v :: string
			local vinfo = vehs_by_id[vh]
			if vinfo ~= nil then
				if vinfo.is_law_or_emergency then
					return false, false, nil, 0.0, false
				end
				veh_speed = vinfo.speed
			else
				if is_law_or_emergency_vehicle(vh) then
					return false, false, nil, 0.0, false
				end
				local ok_spd, spd = safe_call("ENTITY::GET_ENTITY_SPEED", "h->f32", vh)
				if ok_spd and is_finite_number(spd) then
					veh_speed = spd :: number
				end
			end
			veh = vh
		end
	end

	return true, ok_iv and in_veh == true, veh, veh_speed, false
end

local function inspect_npc(ped: string, in_veh: boolean, veh: string?, veh_speed: number, player_ped: string): NpcInfo?
	local ok_pos, nx, ny, nz = safe_call("ENTITY::GET_ENTITY_COORDS", "h,b->v3", ped, true)
	if not ok_pos or not is_finite_number(nx) or not is_finite_number(ny) or not is_finite_number(nz) then
		return nil
	end

	local ok_aa, armed_any_raw = safe_call("WEAPON::IS_PED_ARMED", "h,i32->b", ped, ARMED_ANY)
	local armed_any = ok_aa and armed_any_raw == true
	local armed_lethal = false
	if armed_any then
		local ok_al, armed_lethal_raw = safe_call("WEAPON::IS_PED_ARMED", "h,i32->b", ped, ARMED_LETHAL)
		armed_lethal = ok_al and armed_lethal_raw == true
	end
	local ok_sh, shooting_raw = safe_call("PED::IS_PED_SHOOTING", "h->b", ped)
	local shooting = ok_sh and shooting_raw == true
	local ok_cb, in_combat_raw = safe_call("PED::IS_PED_IN_COMBAT", "h,u64,u64->b", ped, NULL_U64, NULL_U64)
	local in_combat = ok_cb and in_combat_raw == true
	local ok_ml, in_melee_raw = safe_call("PED::IS_PED_IN_MELEE_COMBAT", "h->b", ped)
	local in_melee = ok_ml and in_melee_raw == true
	local ok_ma, melee_action_raw = safe_call("PED::IS_PED_PERFORMING_MELEE_ACTION", "h,i32,i32->b", ped, -1, 0)
	local melee_action = ok_ma and melee_action_raw == true
	local ok_jk, jacking_raw = safe_call("PED::IS_PED_JACKING", "h->b", ped)
	local jacking = ok_jk and jacking_raw == true
	local ok_am, aiming_raw = safe_call("PED::_IS_PED_AIMING", "h->b", ped)
	local aiming = ok_am and aiming_raw == true

	local initiated_combat = false
	if shooting or in_combat or in_melee or melee_action then
		local ok_in, initiated_raw = safe_call("PED::_DID_PED_INITIATE_COMBAT", "h->b", ped)
		initiated_combat = ok_in and initiated_raw == true
	end

	local ok_fl, fleeing_raw = safe_call("PED::IS_PED_FLEEING", "h->b", ped)
	local fleeing = ok_fl and fleeing_raw == true
	local tracked_inc = active_incidents[ped]
	local sprinting = false
	if tracked_inc ~= nil then
		local ok_sp, sprinting_raw = safe_call("TASK::IS_PED_SPRINTING", "h->b", ped)
		sprinting = ok_sp and sprinting_raw == true
	end
	local ok_th, threat_raw = safe_call("PED::IS_PED_RESPONDING_TO_THREAT", "h->b", ped)
	local responding_threat = ok_th and threat_raw == true

	local cuffed = tracked_inc ~= nil and tracked_inc.cuffed == true
	if
		not cuffed
		and (
			tracked_inc ~= nil
			or armed_any
			or shooting
			or in_combat
			or in_melee
			or melee_action
			or jacking
			or aiming
			or fleeing
			or responding_threat
		)
	then
		local ok_cf, native_cuffed = safe_call("TASK::IS_PED_CUFFED", "h->b", ped)
		cuffed = ok_cf and native_cuffed == true
	end

	local current_target: string? = nil
	if in_combat or aiming or shooting then
		local ok_ct, ct = safe_call("PED::GET_CURRENT_TARGET_FOR_PED", "h->h", ped)
		if ok_ct and is_valid_handle(ct) then
			current_target = ct :: string
		end
	end

	local melee_target: string? = nil
	if in_melee or melee_action then
		local ok_mt, mt = safe_call("PED::GET_MELEE_TARGET_FOR_PED", "h->h", ped)
		if ok_mt and is_valid_handle(mt) then
			melee_target = mt :: string
		end
	end

	local jack_target: string? = nil
	if jacking then
		local ok_jt, jt = safe_call("PED::GET_JACK_TARGET", "h->h", ped)
		if ok_jt and is_valid_handle(jt) then
			jack_target = jt :: string
		end
	end

	local targeting_player = false
	if armed_lethal then
		local ok_tp, tp = safe_call("PED::_IS_PED_TARGETTING_ENTITY", "h,h,b->b", ped, player_ped, true)
		targeting_player = ok_tp and tp == true
	end

	return {
		ped = ped,
		x = nx :: number,
		y = ny :: number,
		z = nz :: number,
		in_veh = in_veh,
		veh = veh,
		veh_speed = veh_speed,
		armed_any = armed_any,
		armed_lethal = armed_lethal,
		shooting = shooting,
		in_combat = in_combat,
		in_melee = in_melee,
		melee_action = melee_action,
		jacking = jacking,
		aiming = aiming,
		initiated_combat = initiated_combat,
		fleeing = fleeing,
		sprinting = sprinting,
		responding_threat = responding_threat,
		current_target = current_target,
		melee_target = melee_target,
		jack_target = jack_target,
		targeting_player = targeting_player,
		cuffed = cuffed,
	}
end

local function collect_npcs(
	vol: number,
	player_ped: string,
	partner_ped: string?,
	player_wanted: number,
	cops: { CopInfo },
	cops_by_ped: { [string]: CopInfo },
	vehs_by_id: { [string]: VehInfo }
): ({ NpcInfo }, { [string]: NpcInfo }, { string })
	local list: { NpcInfo } = {}
	local by_ped: { [string]: NpcInfo } = {}
	local recent_dead_peds: { string } = {}
	local extra_veh_victims = 0

	world_itemset = ensure_itemset(world_itemset)
	if world_itemset == 0 or vol == -1 then
		return list, by_ped, recent_dead_peds
	end

	safe_call("ITEMSETS::_CLEAR_ITEMSET", "i32->", world_itemset)
	local ok_fill, found = safe_call("ENTITY::_GET_ENTITY_ALL_IN_VOLUME", "i32,i32,i32->i32", vol, world_itemset, ENTITY_TYPE_PED)
	if ok_fill and is_finite_number(found) and (found :: number) > 0 then
		local ok_sz, sz_raw = safe_call("ITEMSETS::GET_ITEMSET_SIZE", "i32->i32", world_itemset)
		local total = if ok_sz and is_finite_number(sz_raw) then math.floor(sz_raw :: number) else math.floor(found :: number)
		local raw_limit = math.min(total, MAX_NPC_ITEMS_PER_SCAN)

		for i = 0, raw_limit - 1 do
			local cap_reached = #list >= MAX_NPCS_PER_SCAN
			if cap_reached and extra_veh_victims >= MAX_EXTRA_VEH_VICTIMS then
				break
			end
			local ok_it, item = safe_call("ITEMSETS::GET_INDEXED_ITEM_IN_ITEMSET", "i32,i32->i32", i, world_itemset)
			if ok_it and is_finite_number(item) and (item :: number) ~= 0 then
				local ok_e, ped = safe_call("MISC::_GET_ENTITY_FROM_ITEM", "i32->h", math.floor(item :: number))
				if ok_e and is_valid_handle(ped) then
					local ph = ped :: string
					if by_ped[ph] == nil then
						if cap_reached then
							-- Past MAX_NPCS_PER_SCAN on crowded streets, keep vehicle-damaged OR
							-- ragdolled pedestrians (live 1.0.2.1 leaves HAS_ENTITY_BEEN_DAMAGED_BY_ANY_VEHICLE=false
							-- on bumper-to-ragdoll knockdowns) so hit-and-run victims are never starved out.
							if ph ~= player_ped and ph ~= partner_ped and cops_by_ped[ph] == nil then
								local ok_dv, dmg_v = safe_call("ENTITY::HAS_ENTITY_BEEN_DAMAGED_BY_ANY_VEHICLE", "h->b", ph)
								local is_veh_or_rag = ok_dv and dmg_v == true
								if not is_veh_or_rag then
									local ok_rg, is_rg = safe_call("PED::IS_PED_RAGDOLL", "h->b", ph)
									is_veh_or_rag = ok_rg and is_rg == true
								end
								if is_veh_or_rag then
									local ok_ex, ex = safe_call("ENTITY::DOES_ENTITY_EXIST", "h->b", ph)
									local ok_ip, ip = safe_call("ENTITY::IS_ENTITY_A_PED", "h->b", ph)
									local ok_an, is_animal = safe_call("ENTITY::GET_IS_ANIMAL", "h->b", ph)
									local ok_hu, is_human = safe_call("PED::IS_PED_HUMAN", "h->b", ph)
									if
										ok_ex and ex == true
										and ok_ip and ip == true
										and not (ok_an and is_animal == true)
										and (not ok_hu or is_human == true)
										and is_ambient_entity(ph)
									then
										table.insert(recent_dead_peds, ph)
										extra_veh_victims += 1
									end
								end
							end
						else
							local allow_we = is_ib_unprovoked_aggressor(ph)
							local elig, in_veh, veh, veh_speed, is_law_ped = is_eligible_suspect_ped(ph, player_ped, partner_ped, cops_by_ped, vehs_by_id, allow_we)
							if elig then
								local info = inspect_npc(ph, in_veh, veh, veh_speed, player_ped)
								if info ~= nil then
									by_ped[ph] = info
									table.insert(list, info)
								end
							elseif is_law_ped and #cops < MAX_COPS_PER_SCAN and cops_by_ped[ph] == nil then
								-- Supplemental cop discovery from already-fetched ped itemset (catches ambient
								-- cops missed by LAW::_GET_LAW_PEDS_IN_SPHERE with zero extra volume scans).
								local before_n = #cops
								inspect_cop_ped(ph, player_ped, partner_ped, player_wanted, cops_by_ped, cops)
								if #cops > before_n then
									diag_supplemental_cops += 1
								end
							elseif ph ~= player_ped and ph ~= partner_ped and cops_by_ped[ph] == nil then
								-- Track recently struck non-mission dead/KO human peds strictly as Tier 3 ped-strike victims (never suspects)
								local ok_ex, ex = safe_call("ENTITY::DOES_ENTITY_EXIST", "h->b", ph)
								local ok_ip, ip = safe_call("ENTITY::IS_ENTITY_A_PED", "h->b", ph)
								local ok_an, is_animal = safe_call("ENTITY::GET_IS_ANIMAL", "h->b", ph)
								local ok_hu, is_human = safe_call("PED::IS_PED_HUMAN", "h->b", ph)
								if
									ok_ex and ex == true
									and ok_ip and ip == true
									and not (ok_an and is_animal == true)
									and (not ok_hu or is_human == true)
									and is_ambient_entity(ph)
								then
									table.insert(recent_dead_peds, ph)
								end
							end
						end
					end
				end
			end
		end
	end

	safe_call("ITEMSETS::_CLEAR_ITEMSET", "i32->", world_itemset)

	-- Ensure drivers of scanned vehicles (including recently bailed crash drivers), confirmed
	-- unprovoked player aggressors (incl. freeroam street muggers), and active incident suspects
	-- are also inspected if still alive
	for _, vinfo in vehs_by_id do
		local drv = get_veh_recent_driver(vinfo, vehicle_samples[vinfo.veh])
		if drv ~= nil and by_ped[drv] == nil then
			local elig, in_veh, veh, veh_speed = is_eligible_suspect_ped(drv, player_ped, partner_ped, cops_by_ped, vehs_by_id, is_ib_unprovoked_aggressor(drv))
			if elig then
				local info = inspect_npc(drv, in_veh, veh, veh_speed, player_ped)
				if info ~= nil then
					by_ped[drv] = info
					table.insert(list, info)
				end
			end
		end
	end

	if has_any_ib_aggressor() then
		for agg_h in ib_aggressors do
			if by_ped[agg_h] == nil and is_ped_alive(agg_h) then
				local elig, in_veh, veh, veh_speed = is_eligible_suspect_ped(agg_h, player_ped, partner_ped, cops_by_ped, vehs_by_id, true)
				if elig then
					local info = inspect_npc(agg_h, in_veh, veh, veh_speed, player_ped)
					if info ~= nil then
						by_ped[agg_h] = info
						table.insert(list, info)
					end
				end
			end
		end
	end

	for suspect, inc in active_incidents do
		if by_ped[suspect] == nil and is_ped_alive(suspect) then
			local allow_we = inc.allow_world_event or is_ib_unprovoked_aggressor(suspect)
			local elig, in_veh, veh, veh_speed = is_eligible_suspect_ped(suspect, player_ped, partner_ped, cops_by_ped, vehs_by_id, allow_we)
			if elig then
				local info = inspect_npc(suspect, in_veh, veh, veh_speed, player_ped)
				if info ~= nil then
					by_ped[suspect] = info
					table.insert(list, info)
				end
			end
		end
	end

	return list, by_ped, recent_dead_peds
end

-- ============================================================================
-- Offense Detection (Tier 3 Vehicular Assault, Tier 2 Lethal, Tier 1 Assault)
-- ============================================================================
local function resolve_damager_vehicle(
	dmg: any,
	vehs_by_id: { [string]: VehInfo },
	npcs_by_ped: { [string]: NpcInfo }
): (VehInfo?, string?)
	if not is_valid_handle(dmg) then
		return nil, nil
	end
	local dh = dmg :: string
	local direct = vehs_by_id[dh]
	if direct ~= nil then
		return direct, dh
	end
	local npc = npcs_by_ped[dh]
	if npc ~= nil and npc.in_veh and npc.veh ~= nil then
		local via_drv = vehs_by_id[npc.veh]
		if via_drv ~= nil then
			return via_drv, dh
		end
	end
	for _, vi in vehs_by_id do
		if get_veh_recent_driver(vi, vehicle_samples[vi.veh]) == dh then
			return vi, dh
		end
	end
	return nil, nil
end

local function is_recent_damage_from(victim: string, primary_h: string, fallback_h: string?): boolean
	local ok_r1, r1 = safe_call(
		"ENTITY::_HAS_ENTITY_BEEN_DAMAGED_BY_ENTITY_RECENTLY",
		"h,h,i32,f32->b",
		victim,
		primary_h,
		RECENT_DAMAGE_WINDOW_MS,
		0.0
	)
	if ok_r1 and r1 == true then
		return true
	end
	if fallback_h ~= nil and fallback_h ~= primary_h then
		local ok_r2, r2 = safe_call(
			"ENTITY::_HAS_ENTITY_BEEN_DAMAGED_BY_ENTITY_RECENTLY",
			"h,h,i32,f32->b",
			victim,
			fallback_h,
			RECENT_DAMAGE_WINDOW_MS,
			0.0
		)
		if ok_r2 and r2 == true then
			return true
		end
	end
	return false
end

local function get_veh_peak_speed(vinfo: VehInfo, samp: VehicleSample?): number
	if samp ~= nil and (elapsed_sec - samp.peak_speed_sec) <= VEHICLE_PEAK_TTL_SEC and samp.peak_speed > vinfo.speed then
		return samp.peak_speed
	end
	return vinfo.speed
end

local function get_veh_dmg_delta(vinfo: VehInfo, samp: VehicleSample?): number
	if samp ~= nil and (elapsed_sec - samp.base_body_dmg_sec) <= VEHICLE_PEAK_TTL_SEC then
		return math.max(0.0, vinfo.body_dmg - samp.base_body_dmg)
	end
	return 0.0
end

local function get_veh_approach_dot(vinfo: VehInfo, samp: VehicleSample?, tx: number, ty: number): number
	local best = dot_toward_2d(vinfo.fwd_x, vinfo.fwd_y, tx - vinfo.x, ty - vinfo.y)
	if samp ~= nil then
		if (elapsed_sec - samp.seen_sec) <= VEHICLE_PEAK_TTL_SEC and samp.speed >= 2.0 then
			local dx = tx - samp.x
			local dy = ty - samp.y
			if (dx * dx + dy * dy) >= 0.25 then
				local d_prev = dot_toward_2d(samp.fwd_x, samp.fwd_y, dx, dy)
				if d_prev > best then
					best = d_prev
				end
			end
		end
		if (elapsed_sec - samp.peak_speed_sec) <= VEHICLE_PEAK_TTL_SEC and samp.peak_speed >= 2.0 then
			local dx = tx - samp.peak_x
			local dy = ty - samp.peak_y
			if (dx * dx + dy * dy) >= 0.25 then
				local d_peak = dot_toward_2d(samp.peak_fwd_x, samp.peak_fwd_y, dx, dy)
				if d_peak > best then
					best = d_peak
				end
			end
		end
	end
	return best
end

local function point_to_segment_dist_2d(px: number, py: number, ax: number, ay: number, bx: number, by: number): number
	local abx = bx - ax
	local aby = by - ay
	local ab_len_sq = abx * abx + aby * aby
	local t = 0.0
	if ab_len_sq > 1e-6 then
		t = math.clamp(((px - ax) * abx + (py - ay) * aby) / ab_len_sq, 0.0, 1.0)
	end
	local cx = ax + abx * t
	local cy = ay + aby * t
	local dx = px - cx
	local dy = py - cy
	return math.sqrt(dx * dx + dy * dy)
end

local function is_non_vehicle_ped_damager(dmg: any, victim: string): boolean
	if not is_valid_handle(dmg) then
		return false
	end
	local dh = dmg :: string
	if dh == victim then
		return false
	end
	local ok_ip, is_ped = safe_call("ENTITY::IS_ENTITY_A_PED", "h->b", dh)
	return ok_ip and is_ped == true
end

local function detect_tier3_drivers(
	vehs: { VehInfo },
	vehs_by_id: { [string]: VehInfo },
	npcs: { NpcInfo },
	npcs_by_ped: { [string]: NpcInfo },
	recent_dead_peds: { string },
	player_ped: string,
	px: number,
	py: number,
	pz: number,
	player_veh: string?
): ({ [string]: string }, { [string]: string })
	local offenders: { [string]: string } = {}
	local victim_by_offender: { [string]: string } = {}

	-- 1. Ped strike check: non-mission ped (alive, ragdolled, KO'd, or just killed, or on-foot player)
	--    recently damaged by a moving ambient vehicle (>= 3.5 m/s, or >= 1.5 m/s / collided when confirmed
	--    vehicle-damaged). Includes a nearby-vehicle recent-damage fallback for NPC victims as well as the
	--    on-foot player so post-impact pavement/ragdoll overwrites of GET_LAST_ENTITY_TO_DAMAGE_ENTITY never
	--    hide real hit-and-runs.
	local has_fast_ambient_veh = false
	local has_moving_ambient_veh = false
	for _, vinfo in vehs do
		local v_drv = get_veh_recent_driver(vinfo, vehicle_samples[vinfo.veh])
		if vinfo.is_ambient and not vinfo.is_law_or_emergency and v_drv ~= nil and npcs_by_ped[v_drv] ~= nil then
			local peak_speed = get_veh_peak_speed(vinfo, vehicle_samples[vinfo.veh])
			if peak_speed >= TIER3_PED_STRIKE_MIN_SPEED_MPS then
				has_fast_ambient_veh = true
				has_moving_ambient_veh = true
				break
			elseif peak_speed >= TIER3_NPC_PED_STRIKE_LOW_SPEED_MPS or vinfo.collided then
				has_moving_ambient_veh = true
			end
		end
	end

	if #vehs > 0 then
		local victims: { string } = {}
		local npc_veh_damaged: { [string]: boolean } = {}
		if player_veh == nil then
			table.insert(victims, player_ped)
		end
		if has_moving_ambient_veh then
			for _, npc in npcs do
				local ok_dv, dmg_v = safe_call("ENTITY::HAS_ENTITY_BEEN_DAMAGED_BY_ANY_VEHICLE", "h->b", npc.ped)
				local veh_dmg = ok_dv and dmg_v == true
				if veh_dmg then
					npc_veh_damaged[npc.ped] = true
				end
				if has_fast_ambient_veh or veh_dmg then
					table.insert(victims, npc.ped)
				end
			end
			for _, dead_ped in recent_dead_peds do
				local ok_dv, dmg_v = safe_call("ENTITY::HAS_ENTITY_BEEN_DAMAGED_BY_ANY_VEHICLE", "h->b", dead_ped)
				local veh_dmg = ok_dv and dmg_v == true
				if veh_dmg then
					npc_veh_damaged[dead_ped] = true
				end
				if has_fast_ambient_veh or veh_dmg then
					table.insert(victims, dead_ped)
				end
			end
		end

		for _, victim in victims do
			local ok_d1, dmg1 = safe_call("ENTITY::GET_LAST_ENTITY_TO_DAMAGE_ENTITY", "h->h", victim)
			local vinfo: VehInfo? = nil
			local dmg_h: string? = nil
			if ok_d1 then
				vinfo, dmg_h = resolve_damager_vehicle(dmg1, vehs_by_id, npcs_by_ped)
			end
			local ok_d2, dmg2 = false, nil
			if vinfo == nil then
				ok_d2, dmg2 = safe_call("ENTITY::_GET_ENTITY_MOST_RECENT_DAMAGER", "h->h", victim)
				if ok_d2 then
					vinfo, dmg_h = resolve_damager_vehicle(dmg2, vehs_by_id, npcs_by_ped)
				end
			end

			local matched_primary = false
			if vinfo ~= nil and dmg_h ~= nil then
				local vi = vinfo :: VehInfo
				local dh = dmg_h :: string
				local vi_drv = get_veh_recent_driver(vi, vehicle_samples[vi.veh])
				if vi.is_ambient and not vi.is_law_or_emergency and vi_drv ~= nil and victim ~= vi_drv and npcs_by_ped[vi_drv] ~= nil then
					local drv = vi_drv :: string
					local peak_speed = get_veh_peak_speed(vi, vehicle_samples[vi.veh])
					if victim == player_ped then
						if not is_ib_provoked_ped(drv) then
							local speed_ok = peak_speed >= TIER3_PED_STRIKE_MIN_SPEED_MPS
							local ib_agg = is_ib_unprovoked_aggressor(drv)
							local ragdoll_hit = false
							if not speed_ok and not ib_agg and (peak_speed >= 0.5 or vi.collided) then
								local ok_rag, is_rag = safe_call("PED::IS_PED_RAGDOLL", "h->b", player_ped)
								if ok_rag and is_rag == true then
									local ok_dv, dmg_veh = safe_call("ENTITY::HAS_ENTITY_BEEN_DAMAGED_BY_ANY_VEHICLE", "h->b", player_ped)
									ragdoll_hit = ok_dv and dmg_veh == true
								end
							end
							if (speed_ok or ib_agg or ragdoll_hit) and is_recent_damage_from(victim, dh, vi.veh) then
								offenders[drv] = "ped_strike_player"
								victim_by_offender[drv] = victim
								matched_primary = true
							end
						end
					elseif offenders[drv] ~= "ped_strike_player" then
						local speed_ok = peak_speed >= TIER3_PED_STRIKE_MIN_SPEED_MPS
							or (npc_veh_damaged[victim] == true and (peak_speed >= TIER3_NPC_PED_STRIKE_LOW_SPEED_MPS or vi.collided))
						if speed_ok and is_recent_damage_from(victim, dh, vi.veh) then
							offenders[drv] = "ped_strike"
							victim_by_offender[drv] = victim
							matched_primary = true
						end
					end
				end
			end

			local matched_fallback = false
			-- Fallback for NPC-on-NPC hit-and-run when post-impact pavement/ragdoll overwrote
			-- GET_LAST_ENTITY_TO_DAMAGE_ENTITY / _GET_ENTITY_MOST_RECENT_DAMAGER: only runs for
			-- victims confirmed damaged by a vehicle (zero wasted natives on healthy bystanders).
			if not matched_primary and victim ~= player_ped and npc_veh_damaged[victim] == true then
				local vx: number?, vy: number?, vz: number? = nil, nil, nil
				local v_npc = npcs_by_ped[victim]
				if v_npc ~= nil then
					vx, vy, vz = v_npc.x, v_npc.y, v_npc.z
				else
					local ok_vp, rx, ry, rz = safe_call("ENTITY::GET_ENTITY_COORDS", "h,b->v3", victim, true)
					if ok_vp and is_finite_number(rx) and is_finite_number(ry) and is_finite_number(rz) then
						vx, vy, vz = rx :: number, ry :: number, rz :: number
					end
				end
				if vx ~= nil and vy ~= nil and vz ~= nil then
					for _, vi in vehs do
						local vi_drv = get_veh_recent_driver(vi, vehicle_samples[vi.veh])
						if
							vi.is_ambient
							and not vi.is_law_or_emergency
							and vi_drv ~= nil
							and victim ~= vi_drv
							and npcs_by_ped[vi_drv] ~= nil
							and offenders[vi_drv] == nil
						then
							local d_vic = dist_3d(vi.x, vi.y, vi.z, vx :: number, vy :: number, vz :: number)
							if d_vic <= TIER3_PED_STRIKE_FALLBACK_RADIUS_M then
								local drv = vi_drv :: string
								local peak_speed = get_veh_peak_speed(vi, vehicle_samples[vi.veh])
								if (peak_speed >= TIER3_NPC_PED_STRIKE_LOW_SPEED_MPS or vi.collided) and is_recent_damage_from(victim, vi.veh, drv) then
									offenders[drv] = "ped_strike"
									victim_by_offender[drv] = victim
									matched_fallback = true
									break
								end
							end
						end
					end
				end
			end

			-- Live-verified 1.0.2.1 ragdoll swept-path fallback: when a speeding ambient car rams an
			-- on-foot pedestrian into ragdoll, GTA VI 1.0.2.1 physics transitions the ped into ragdoll
			-- (and applies ground-impact damage afterward) while leaving HAS_ENTITY_BEEN_DAMAGED_BY_ANY_VEHICLE=false
			-- and GET_LAST_ENTITY_TO_DAMAGE_ENTITY non-vehicle. Correlate freshly ragdolled on-foot peds
			-- (within 1.25s of entering ragdoll, excluding on-foot ped-on-ped assaults) against a moving
			-- ambient vehicle (>=4.5 m/s) whose swept 2D path [prev -> cur] passed within <=3.0m & |dz|<=2.0m.
			if not matched_primary and not matched_fallback and has_fast_ambient_veh then
				local v_npc = npcs_by_ped[victim]
				local victim_on_foot = (victim == player_ped and player_veh == nil) or (v_npc == nil) or (not v_npc.in_veh)
				if victim_on_foot then
					local ok_rag, is_rag = safe_call("PED::IS_PED_RAGDOLL", "h->b", victim)
					if ok_rag and is_rag == true then
						local rag_entry = ped_ragdoll_seen[victim]
						if rag_entry == nil then
							rag_entry = {
								first_sec = elapsed_sec,
								last_sec = elapsed_sec,
								matched = false,
							}
							ped_ragdoll_seen[victim] = rag_entry
						else
							rag_entry.last_sec = elapsed_sec
						end
						local non_veh_assault = (ok_d1 and is_non_vehicle_ped_damager(dmg1, victim))
							or (ok_d2 and is_non_vehicle_ped_damager(dmg2, victim))
						if
							not rag_entry.matched
							and not non_veh_assault
							and (elapsed_sec - rag_entry.first_sec) <= TIER3_RAGDOLL_FRESH_WINDOW_SEC
						then
							local vx: number?, vy: number?, vz: number? = nil, nil, nil
							if victim == player_ped then
								vx, vy, vz = px, py, pz
							elseif v_npc ~= nil then
								vx, vy, vz = v_npc.x, v_npc.y, v_npc.z
							else
								local ok_vp, rx, ry, rz = safe_call("ENTITY::GET_ENTITY_COORDS", "h,b->v3", victim, true)
								if ok_vp and is_finite_number(rx) and is_finite_number(ry) and is_finite_number(rz) then
									vx, vy, vz = rx :: number, ry :: number, rz :: number
								end
							end
							if vx ~= nil and vy ~= nil and vz ~= nil then
								local best_drv: string? = nil
								local best_d = TIER3_RAGDOLL_SWEPT_DIST_M + 0.001
								for _, vi in vehs do
									local samp = vehicle_samples[vi.veh]
									local vi_drv = get_veh_recent_driver(vi, samp)
									if
										vi.is_ambient
										and not vi.is_law_or_emergency
										and vi_drv ~= nil
										and victim ~= vi_drv
										and npcs_by_ped[vi_drv] ~= nil
										and (victim ~= player_ped or not is_ib_provoked_ped(vi_drv))
									then
										local peak_speed = get_veh_peak_speed(vi, samp)
										if peak_speed >= TIER3_RAGDOLL_STRIKE_MIN_SPEED_MPS and math.abs(vi.z - (vz :: number)) <= TIER3_RAGDOLL_MAX_DZ_M then
											local seg_ax, seg_ay = vi.x, vi.y
											if samp ~= nil and (elapsed_sec - samp.seen_sec) <= 1.25 then
												seg_ax, seg_ay = samp.x, samp.y
											else
												local back = math.min(math.max(vi.speed, peak_speed) * 0.35, 5.0)
												seg_ax = vi.x - vi.fwd_x * back
												seg_ay = vi.y - vi.fwd_y * back
											end
											local seg_d = point_to_segment_dist_2d(vx :: number, vy :: number, seg_ax, seg_ay, vi.x, vi.y)
											if seg_d <= TIER3_RAGDOLL_SWEPT_DIST_M and seg_d < best_d then
												best_d = seg_d
												best_drv = vi_drv
											end
										end
									end
								end
								if best_drv ~= nil then
									rag_entry.matched = true
									if victim == player_ped then
										offenders[best_drv] = "ped_strike_player"
										victim_by_offender[best_drv] = player_ped
									elseif offenders[best_drv] ~= "ped_strike_player" then
										offenders[best_drv] = "ped_strike"
										victim_by_offender[best_drv] = victim
									end
								end
							end
						end
					end
				end
			end
		end
		-- Fallback for on-foot player ped-strike when post-impact ground/ragdoll fall overwrote GET_LAST_ENTITY_TO_DAMAGE_ENTITY:
		-- directly check recent damage history against nearby ambient vehicles with eligible drivers (reusing px,py,pz).
		if player_veh == nil then
			for _, vi in vehs do
				local vi_drv = get_veh_recent_driver(vi, vehicle_samples[vi.veh])
				if
					vi.is_ambient
					and not vi.is_law_or_emergency
					and vi_drv ~= nil
					and npcs_by_ped[vi_drv] ~= nil
					and offenders[vi_drv] ~= "ped_strike_player"
					and not is_ib_provoked_ped(vi_drv)
				then
					local d_pl = dist_3d(vi.x, vi.y, vi.z, px, py, pz)
					if d_pl <= TIER3_RAM_VICTIM_RADIUS_M then
						local drv = vi_drv :: string
						local peak_speed = get_veh_peak_speed(vi, vehicle_samples[vi.veh])
						local speed_ok = peak_speed >= TIER3_PED_STRIKE_MIN_SPEED_MPS
						local ib_agg = is_ib_unprovoked_aggressor(drv)
						local ragdoll_hit = false
						if not speed_ok and not ib_agg and (peak_speed >= 0.5 or vi.collided) then
							local ok_rag, is_rag = safe_call("PED::IS_PED_RAGDOLL", "h->b", player_ped)
							if ok_rag and is_rag == true then
								local ok_dv, dmg_veh = safe_call("ENTITY::HAS_ENTITY_BEEN_DAMAGED_BY_ANY_VEHICLE", "h->b", player_ped)
								ragdoll_hit = ok_dv and dmg_veh == true
							end
						end
						if (speed_ok or ib_agg or ragdoll_hit) and is_recent_damage_from(player_ped, vi.veh, drv) then
							offenders[drv] = "ped_strike_player"
							victim_by_offender[drv] = player_ped
						end
					end
				end
			end
		end
	end

	-- 2a. Ambient NPC vehicle hitting player's car (occupied OR recently parked last_player_veh)
	--     Immune to ToughCar damage scaling (uses _HAS_ENTITY_BEEN_DAMAGED_BY_ENTITY_RECENTLY with minDamage=0.0),
	--     preserves rolling 2.5s pre-impact peak speed, approach pose, and recently-bailed driver so dead-stop /
	--     bounced / post-bail crashes never vanish, and uses symmetric directional fault filtering so player
	--     ramming NPCs is never rewarded.
	for _, vinfo in vehs do
		local npc_prev = vehicle_samples[vinfo.veh]
		local v_drv = get_veh_recent_driver(vinfo, npc_prev)
		if
			vinfo.is_ambient
			and not vinfo.is_law_or_emergency
			and v_drv ~= nil
			and npcs_by_ped[v_drv] ~= nil
			and offenders[v_drv] == nil
			and not is_ib_provoked_ped(v_drv)
		then
			local drv = v_drv :: string
			local npc_peak_speed = get_veh_peak_speed(vinfo, npc_prev)
			local npc_dmg_delta = get_veh_dmg_delta(vinfo, npc_prev)
			local ib_agg = is_ib_unprovoked_aggressor(drv)

			for _, other in vehs do
				if other.veh ~= vinfo.veh and other.is_player_car then
					local d = dist_3d(vinfo.x, vinfo.y, vinfo.z, other.x, other.y, other.z)
					if d <= TIER3_RAM_VICTIM_RADIUS_M then
						local other_prev = vehicle_samples[other.veh]
						local pveh_peak_speed = get_veh_peak_speed(other, other_prev)
						local other_dmg_delta = get_veh_dmg_delta(other, other_prev)
						local other_stopped_before = other_prev ~= nil
							and other_prev.parked_sec >= 0.0
							and (elapsed_sec - other_prev.parked_sec) <= VEHICLE_PEAK_TTL_SEC
						local was_parked_empty = (other.driver == nil)
							and (other_stopped_before or pveh_peak_speed < TIER3_PLAYER_VEH_PARKED_MAX_SPEED_MPS)
						local player_dot = if other.driver ~= nil
							then get_veh_approach_dot(other, other_prev, vinfo.x, vinfo.y)
							else 0.0
						local npc_dot = get_veh_approach_dot(vinfo, npc_prev, other.x, other.y)
						local player_rammed_npc = (other.driver ~= nil)
							and (pveh_peak_speed > (npc_peak_speed + TIER3_PLAYER_FAULT_SPEED_MARGIN_MPS))
							and (player_dot > TIER3_PLAYER_FAULT_APPROACH_DOT)
						local player_crept_into_npc = (other.driver ~= nil)
							and (pveh_peak_speed >= 0.5)
							and (player_dot > TIER3_PLAYER_FAULT_APPROACH_DOT)
							and (pveh_peak_speed >= npc_peak_speed)
						local player_stopped_before = (not player_rammed_npc)
							and (not player_crept_into_npc)
							and other_prev ~= nil
							and (elapsed_sec - other_prev.peak_speed_sec) <= VEHICLE_PEAK_TTL_SEC
							and other_prev.peak_speed < TIER3_PLAYER_VEH_PARKED_MAX_SPEED_MPS
						local impact_dmg_ok = (other_dmg_delta >= TIER3_PARKED_PLAYER_MIN_DMG_DELTA)
							or (npc_dmg_delta >= TIER3_RAM_BODY_DMG_DELTA)
						local fault_ok = false
						if was_parked_empty then
							fault_ok = (npc_peak_speed >= TIER3_PLAYER_VEH_PARKED_NPC_MIN_SPEED_MPS and npc_dot > TIER3_PLAYER_VEH_MIN_APPROACH_DOT)
								or impact_dmg_ok
								or ib_agg
						elseif pveh_peak_speed < TIER3_PLAYER_VEH_PARKED_MAX_SPEED_MPS or player_stopped_before then
							fault_ok = (not player_crept_into_npc)
								and (
									ib_agg
									or (npc_peak_speed >= TIER3_PLAYER_VEH_PARKED_NPC_MIN_SPEED_MPS and npc_dot > TIER3_PLAYER_VEH_MIN_APPROACH_DOT)
									or (pveh_peak_speed < 0.5 and impact_dmg_ok and (npc_peak_speed >= 0.5 or npc_dot > TIER3_PLAYER_VEH_MIN_APPROACH_DOT))
								)
						elseif npc_peak_speed >= TIER3_PLAYER_VEH_MOVING_NPC_MIN_SPEED_MPS or ib_agg then
							fault_ok = (not player_rammed_npc)
								and (not player_crept_into_npc)
								and (
									ib_agg
									or (
										npc_peak_speed >= TIER3_PLAYER_VEH_MOVING_NPC_MIN_SPEED_MPS
										and (
											(npc_peak_speed >= (pveh_peak_speed + 1.5) and npc_dot > TIER3_PLAYER_VEH_MIN_APPROACH_DOT)
											or (npc_dot > 0.55 and player_dot < 0.25)
										)
									)
								)
						end
						if fault_ok and is_recent_damage_from(other.veh, vinfo.veh, drv) then
							offenders[drv] = "ram_player_veh"
							victim_by_offender[drv] = other.veh
							break
						end
					end
				end
			end
		end
	end

	-- 2b. Ambient NPC-vs-NPC hard ram (strict energy & directional anti-chaos gates; never gentle traffic taps or curb/wall hits)
	for _, vinfo in vehs do
		local prev = vehicle_samples[vinfo.veh]
		local v_drv = get_veh_recent_driver(vinfo, prev)
		if
			prev ~= nil
			and vinfo.is_ambient
			and not vinfo.is_law_or_emergency
			and v_drv ~= nil
			and npcs_by_ped[v_drv] ~= nil
			and offenders[v_drv] == nil
		then
			local drv = v_drv :: string
			local npc_peak_speed = get_veh_peak_speed(vinfo, prev)
			local speed_drop = npc_peak_speed - vinfo.speed
			local dmg_delta = get_veh_dmg_delta(vinfo, prev)
			if
				npc_peak_speed >= TIER3_RAM_PREV_SPEED_MPS
				and (speed_drop >= TIER3_RAM_SPEED_DROP_MPS or dmg_delta > TIER3_RAM_BODY_DMG_DELTA)
			then
				local hit_victim_veh: string? = nil
				for _, other in vehs do
					if
						other.veh ~= vinfo.veh
						and not other.is_player_car
						and get_veh_recent_driver(other, vehicle_samples[other.veh]) ~= nil
					then
						local d = dist_3d(vinfo.x, vinfo.y, vinfo.z, other.x, other.y, other.z)
						if d <= TIER3_RAM_VICTIM_RADIUS_M then
							local npc_dot = get_veh_approach_dot(vinfo, prev, other.x, other.y)
							if npc_dot > TIER3_PLAYER_VEH_MIN_APPROACH_DOT and is_recent_damage_from(other.veh, vinfo.veh, drv) then
								hit_victim_veh = other.veh
								break
							end
						end
					end
				end
				if hit_victim_veh ~= nil then
					offenders[drv] = "hard_ram"
					victim_by_offender[drv] = hit_victim_veh
				end
			end
		end
	end

	-- Update rolling vehicle samples for next scan & prune stale entries
	for _, vinfo in vehs do
		local prev = vehicle_samples[vinfo.veh]
		local peak_speed = vinfo.speed
		local peak_speed_sec = elapsed_sec
		local peak_x = vinfo.x
		local peak_y = vinfo.y
		local peak_fwd_x = vinfo.fwd_x
		local peak_fwd_y = vinfo.fwd_y
		local base_body_dmg = vinfo.body_dmg
		local base_body_dmg_sec = elapsed_sec
		local parked_sec = if vinfo.speed < TIER3_PLAYER_VEH_PARKED_MAX_SPEED_MPS then elapsed_sec else -999.0
		local last_driver = vinfo.driver
		local last_driver_sec = if last_driver ~= nil then elapsed_sec else 0.0
		if prev ~= nil then
			if (elapsed_sec - prev.peak_speed_sec) <= VEHICLE_PEAK_TTL_SEC and prev.peak_speed > vinfo.speed then
				peak_speed = prev.peak_speed
				peak_speed_sec = prev.peak_speed_sec
				peak_x = prev.peak_x
				peak_y = prev.peak_y
				peak_fwd_x = prev.peak_fwd_x
				peak_fwd_y = prev.peak_fwd_y
			end
			if (elapsed_sec - prev.base_body_dmg_sec) <= VEHICLE_PEAK_TTL_SEC and prev.base_body_dmg <= vinfo.body_dmg then
				base_body_dmg = prev.base_body_dmg
				base_body_dmg_sec = prev.base_body_dmg_sec
			end
			if parked_sec < 0.0 and prev.parked_sec >= 0.0 and (elapsed_sec - prev.parked_sec) <= VEHICLE_PEAK_TTL_SEC then
				parked_sec = prev.parked_sec
			end
			if last_driver == nil and prev.last_driver ~= nil and (elapsed_sec - prev.last_driver_sec) <= VEHICLE_PEAK_TTL_SEC then
				last_driver = prev.last_driver
				last_driver_sec = prev.last_driver_sec
			end
		end
		vehicle_samples[vinfo.veh] = {
			speed = vinfo.speed,
			body_dmg = vinfo.body_dmg,
			seen_sec = elapsed_sec,
			x = vinfo.x,
			y = vinfo.y,
			fwd_x = vinfo.fwd_x,
			fwd_y = vinfo.fwd_y,
			peak_speed = peak_speed,
			peak_speed_sec = peak_speed_sec,
			peak_x = peak_x,
			peak_y = peak_y,
			peak_fwd_x = peak_fwd_x,
			peak_fwd_y = peak_fwd_y,
			base_body_dmg = base_body_dmg,
			base_body_dmg_sec = base_body_dmg_sec,
			parked_sec = parked_sec,
			last_driver = last_driver,
			last_driver_sec = last_driver_sec,
		}
	end
	local stale_vehs: { string } = {}
	for vh, samp in vehicle_samples do
		if (elapsed_sec - samp.seen_sec) > VEHICLE_SAMPLE_TTL_SEC then
			table.insert(stale_vehs, vh)
		end
	end
	for _, vh in stale_vehs do
		vehicle_samples[vh] = nil
	end
	local stale_rags: { string } = {}
	for ph, entry in ped_ragdoll_seen do
		if (elapsed_sec - entry.last_sec) > RAGDOLL_SEEN_TTL_SEC then
			table.insert(stale_rags, ph)
		end
	end
	for _, ph in stale_rags do
		ped_ragdoll_seen[ph] = nil
	end

	return offenders, victim_by_offender
end

local function detect_recent_player_attackers(player_ped: string, npcs_by_ped: { [string]: NpcInfo }): { [string]: boolean }
	local attackers: { [string]: boolean } = {}
	local ok_d1, d1 = safe_call("ENTITY::GET_LAST_ENTITY_TO_DAMAGE_ENTITY", "h->h", player_ped)
	local ok_d2, d2 = safe_call("ENTITY::_GET_ENTITY_MOST_RECENT_DAMAGER", "h->h", player_ped)

	for _, cand in { d1, d2 } do
		if is_valid_handle(cand) and npcs_by_ped[cand :: string] ~= nil then
			local ok_rec, recent = safe_call(
				"ENTITY::_HAS_ENTITY_BEEN_DAMAGED_BY_ENTITY_RECENTLY",
				"h,h,i32,f32->b",
				player_ped,
				cand,
				RECENT_DAMAGE_WINDOW_MS,
				0.0
			)
			if ok_rec and recent == true then
				attackers[cand :: string] = true
			end
		end
	end

	return attackers
end

local function classify_offense(
	npc: NpcInfo,
	tier3_reason: string?,
	attacked_player: boolean,
	player_ped: string,
	unprovoked_player_aggressor: boolean,
	player_provoked: boolean
): (number, string, number)
	if npc.cuffed then
		return 0, "", 0
	end

	-- Strict unprovoked-victim gate: if the player provoked this NPC first OR recently committed a
	-- hard offense (e.g. shot Civilian A and A's buddy B retaliates), and the NPC is ONLY fighting
	-- or ramming the player (not striking bystanders or other civilian cars), never dispatch cops
	-- to rescue a player who started the fight.
	local tier3_is_player_only = (tier3_reason == "ram_player_veh") or (tier3_reason == "ped_strike_player")
	local player_tainted_vs_npc = player_provoked or (is_ib_state_fresh() and ib_hard_offense)
	if player_tainted_vs_npc and (tier3_reason == nil or tier3_is_player_only) then
		if tier3_is_player_only then
			return 0, "", 0
		end
		local targeting_other = (npc.current_target ~= nil and npc.current_target ~= player_ped)
			or (npc.melee_target ~= nil and npc.melee_target ~= player_ped)
		if not targeting_other and not npc.jacking then
			return 0, "", 0
		end
	end

	-- Tier 3: Hard hit-and-run or vehicular assault
	if tier3_reason ~= nil then
		return 3, tier3_reason, 300
	end

	-- Unprovoked vehicular aggressor confirmed by InnocentBystander (catches ramming drivers
	-- even when ToughCar absorbs damage or impact occurred between scans)
	if unprovoked_player_aggressor and npc.in_veh and npc.veh ~= nil and not player_tainted_vs_npc then
		return 3, "ib_vehicular_assault", 295
	end

	-- Unprovoked lethal threat against clean player (e.g. street mugger drawing/aiming a gun
	-- before landing the first shot, confirmed by InnocentBystander or direct weapon targeting).
	if
		(unprovoked_player_aggressor or (npc.targeting_player and not player_tainted_vs_npc))
		and npc.armed_lethal
		and (npc.shooting or npc.in_combat or npc.aiming or npc.targeting_player or attacked_player)
	then
		return 2, "unprovoked_armed_player_threat", 275
	end

	-- Tier 2: Active gunfire or lethal armed combat (including road-ragers attacking player or civilians)
	if npc.shooting then
		local prio = 260 + (if npc.initiated_combat then 20 else 0) + (if npc.current_target == player_ped then 15 else 0)
		return 2, "shooting", prio
	end
	if npc.in_combat and npc.armed_lethal then
		local prio = 230 + (if npc.initiated_combat then 20 else 0) + (if npc.current_target == player_ped or attacked_player then 15 else 0)
		return 2, "armed_combat", prio
	end
	if attacked_player and npc.armed_lethal then
		return 2, "armed_attack_player", 240
	end

	-- Unprovoked unarmed/melee assault against clean player
	if unprovoked_player_aggressor and (npc.in_melee or npc.melee_action or npc.in_combat or attacked_player) then
		return 1, "unprovoked_assault_player", 185
	end

	-- Tier 1: Carjacking, melee assault, weapon brandishing, or ongoing unarmed attack
	if npc.jacking or npc.jack_target ~= nil then
		return 1, "carjacking", 170
	end
	if npc.aiming and npc.armed_any then
		local prio = 150 + (if npc.armed_lethal then 15 else 0) + (if npc.current_target == player_ped then 10 else 0)
		return 1, "brandishing", prio
	end
	if npc.in_melee or npc.melee_action or npc.melee_target ~= nil or npc.in_combat or attacked_player then
		local prio = 110
		if npc.initiated_combat then
			prio += 40
		end
		if npc.melee_action then
			prio += 20
		end
		if attacked_player or npc.melee_target == player_ped or npc.current_target == player_ped then
			prio += 25
		end
		return 1, if attacked_player then "assault_player" else "melee_assault", prio
	end

	return 0, "", 0
end

local function defuse_cop_false_aggro_against_clean_player(cops: { CopInfo }, player_ped: string)
	for _, cop in cops do
		if cop.in_combat and not cop.busy_with_player then
			local targeting_player = false
			local ok_ct, ct = safe_call("PED::GET_CURRENT_TARGET_FOR_PED", "h->h", cop.ped)
			if ok_ct and ct == player_ped then
				targeting_player = true
			else
				local ok_tp, tp = safe_call("PED::_IS_PED_TARGETTING_ENTITY", "h,h,b->b", cop.ped, player_ped, false)
				if ok_tp and tp == true then
					targeting_player = true
				end
			end
			if targeting_player then
				safe_call("PED::_REMOVE_TARGET", "h,h->", cop.ped, player_ped)
				safe_call("LAW::_FORGET_PED_MEMORY_OF_ENTITY", "h,h->", cop.ped, player_ped)
				safe_call("EVENT::_EVENT_RESET_PED_RESPONSES", "h->", cop.ped)
				safe_call("TASK::CLEAR_PED_TASKS", "h,b->", cop.ped, false)
				cop.in_combat = false
				cop.busy_other = false
				log_info("defused cop false aggro against clean defending player")
			end
		end
	end
end

-- ============================================================================
-- Cop Task Dispatchers
-- ============================================================================
local function find_available_cops(
	cops: { CopInfo },
	npc: NpcInfo,
	tier: number,
	max_needed: number,
	prefer_cruiser: boolean,
	sense_budget: SenseBudget,
	crash_victim: string?,
	allow_foot_react: boolean?
): { { cop: CopInfo, dist: number } }
	local scored: { { cop: CopInfo, dist: number, sort_key: number } } = {}
	local max_range = if tier == 3 then TIER3_MAX_DIST_M elseif tier == 2 then TIER2_HEAR_DIST_M else TIER1_MAX_DIST_M

	for _, cop in cops do
		if sense_budget.remaining <= 0 then
			break
		end
		if not cop.busy_with_player and not cop.busy_other and cop_to_suspect[cop.ped] == nil then
			local d = dist_3d(cop.x, cop.y, cop.z, npc.x, npc.y, npc.z)
			if d <= max_range then
				local bonus = 0.0
				local eligible_for_tier = true
				if prefer_cruiser then
					if cop.is_cruiser and cop.is_driver then
						bonus = -1000.0
					elseif npc.in_veh and npc.veh_speed >= TIER3_FOOT_COP_MAX_SUSPECT_SPEED_MPS then
						-- Always prefer cruiser drivers (-1000.0 sort bonus), but allow a nearby on-foot cop
						-- (<= 28m) to react/draw/pursue on a fleeing ped-strike hit-and-run when no cruiser is available.
						if allow_foot_react ~= true or d > TIER3_FOOT_COP_REACT_DIST_M then
							eligible_for_tier = false
						end
					end
				end

				if eligible_for_tier and not is_allied_to_cop(cop.ped, npc.ped) then
					local detected = false
					if tier == 3 then
						detected = can_cop_detect_tier3(cop, npc, d, sense_budget, crash_victim)
					elseif tier == 2 then
						detected = can_cop_detect_tier2(cop, npc, d, sense_budget)
					else
						detected = can_cop_see(cop, npc, d, TIER1_MAX_DIST_M, sense_budget)
					end

					if detected then
						table.insert(scored, { cop = cop, dist = d, sort_key = d + bonus })
					end
				end
			end
		end
	end

	table.sort(scored, function(a, b)
		return a.sort_key < b.sort_key
	end)

	local out: { { cop: CopInfo, dist: number } } = {}
	for i = 1, math.min(#scored, max_needed) do
		table.insert(out, { cop = scored[i].cop, dist = scored[i].dist })
	end
	return out
end

local function issue_cop_tier1_task(cop: CopInfo, assign: CopAssignment, suspect: NpcInfo, dist: number)
	if (elapsed_sec - assign.last_task_sec) < TASK_REISSUE_COOLDOWN_SEC then
		return
	end
	if cop.in_veh and cop.veh ~= nil then
		if is_entity_alive(cop.veh) then
			if cop.is_cruiser then
				safe_call("AUDIO::BLIP_SIREN", "h->", cop.veh)
				assign.cruiser = cop.veh
			end
			if dist <= TIER1_DISMOUNT_DIST_M and cop.veh_speed <= TIER1_CRUISER_STOPPED_MPS then
				safe_call("TASK::TASK_EVERYONE_LEAVE_VEHICLE", "h,b->", cop.veh, false)
				assign.dismounted = true
				assign.last_task_sec = elapsed_sec
				return
			elseif cop.is_driver then
				if cop.is_cruiser and not assign.enabled_siren then
					safe_call("VEHICLE::SET_VEHICLE_SIREN", "h,b->", cop.veh, true)
					safe_call("VEHICLE::_SET_VEHICLE_AI_CAN_USE_SIREN", "h,b->", cop.veh, true)
					assign.enabled_siren = true
				end
				if is_ped_alive(cop.ped) and is_ped_alive(suspect.ped) and is_entity_alive(cop.veh) then
					safe_call("TASK::TASK_VEHICLE_CHASE", "h,h,i32->", cop.ped, suspect.ped, 0)
					safe_call("TASK::SET_TASK_VEHICLE_CHASE_IDEAL_PURSUIT_DISTANCE", "h,f32->", cop.ped, TIER3_PURSUIT_DIST_M)
				end
				assign.last_task_sec = elapsed_sec
				return
			else
				-- Non-driver passenger cop inside a moving cruiser: do NOT issue on-foot aim task mid-ride.
				assign.last_task_sec = elapsed_sec
				return
			end
		else
			assign.last_task_sec = elapsed_sec
			return
		end
	end

	safe_call("PED::SET_PED_ALERTNESS", "h,i32->", cop.ped, 2)
	safe_call(
		"TASK::TASK_GO_TO_ENTITY_WHILE_AIMING_AT_ENTITY",
		"h,h,h,f32,f32,i32,i32,i32->",
		cop.ped,
		suspect.ped,
		suspect.ped,
		2.0,
		2.0,
		0,
		0,
		0
	)
	assign.last_task_sec = elapsed_sec
end

local function issue_cop_tier2_task(cop: CopInfo, assign: CopAssignment, suspect: NpcInfo, dist: number)
	if (elapsed_sec - assign.last_task_sec) < TASK_REISSUE_COOLDOWN_SEC then
		return
	end
	if cop.in_veh and cop.veh ~= nil then
		if cop.is_cruiser then
			safe_call("AUDIO::BLIP_SIREN", "h->", cop.veh)
			assign.cruiser = cop.veh
		end
		if dist <= TIER2_DISMOUNT_DIST_M and not assign.dismounted then
			if cop.veh_speed < DISMOUNT_MAX_SPEED_MPS then
				if is_entity_alive(cop.veh) then
					safe_call("TASK::TASK_EVERYONE_LEAVE_VEHICLE", "h,b->", cop.veh, false)
				end
				assign.dismounted = true
				assign.last_task_sec = elapsed_sec
				return
			else
				-- Vehicle is moving >= 6.0 m/s: never bail out at speed; let driver approach/brake first.
				if cop.is_driver and is_entity_alive(cop.veh) then
					if cop.is_cruiser and not assign.enabled_siren then
						safe_call("VEHICLE::SET_VEHICLE_SIREN", "h,b->", cop.veh, true)
						safe_call("VEHICLE::_SET_VEHICLE_AI_CAN_USE_SIREN", "h,b->", cop.veh, true)
						assign.enabled_siren = true
					end
					if is_ped_alive(cop.ped) and is_ped_alive(suspect.ped) then
						safe_call("TASK::TASK_VEHICLE_CHASE", "h,h,i32->", cop.ped, suspect.ped, 0)
						safe_call("TASK::SET_TASK_VEHICLE_CHASE_IDEAL_PURSUIT_DISTANCE", "h,f32->", cop.ped, TIER3_PURSUIT_DIST_M)
					end
				end
				assign.last_task_sec = elapsed_sec
				return
			end
		end
	end

	safe_call("PED::SET_PED_ALERTNESS", "h,i32->", cop.ped, 3)
	safe_call("PED::REGISTER_TARGET", "h,h,b->", cop.ped, suspect.ped, true)
	safe_call("TASK::TASK_COMBAT_PED", "h,h,i32,i32,i32,i32->", cop.ped, suspect.ped, 0, 16, 0, 0)
	assign.last_task_sec = elapsed_sec
end

local function issue_cop_tier3_task(cop: CopInfo, assign: CopAssignment, suspect: NpcInfo)
	if (elapsed_sec - assign.last_task_sec) < TASK_REISSUE_COOLDOWN_SEC then
		return
	end
	if cop.in_veh and cop.veh ~= nil and cop.is_driver and is_entity_alive(cop.veh) then
		assign.cruiser = cop.veh
		if cop.is_cruiser and not assign.enabled_siren then
			safe_call("VEHICLE::SET_VEHICLE_SIREN", "h,b->", cop.veh, true)
			safe_call("VEHICLE::_SET_VEHICLE_AI_CAN_USE_SIREN", "h,b->", cop.veh, true)
			assign.enabled_siren = true
		end
		if is_ped_alive(cop.ped) and is_ped_alive(suspect.ped) and is_entity_alive(cop.veh) then
			safe_call("TASK::TASK_VEHICLE_CHASE", "h,h,i32->", cop.ped, suspect.ped, 0)
			safe_call("TASK::SET_TASK_VEHICLE_CHASE_IDEAL_PURSUIT_DISTANCE", "h,f32->", cop.ped, TIER3_PURSUIT_DIST_M)
		end
		assign.last_task_sec = elapsed_sec
	else
		-- Foot fallback if cop already exited vehicle
		issue_cop_tier1_task(cop, assign, suspect, dist_3d(cop.x, cop.y, cop.z, suspect.x, suspect.y, suspect.z))
	end
end

local function start_incident(
	npc: NpcInfo,
	tier: number,
	reason: string,
	cops: { CopInfo },
	sense_budget: SenseBudget,
	crash_victim: string?
): boolean
	if active_incident_count >= MAX_ACTIVE_INCIDENTS then
		return false
	end
	local max_cops = if tier == 2 then TIER2_MAX_COPS elseif tier == 3 then 1 else TIER1_MAX_COPS
	local allow_foot_react = (tier == 3) and (reason == "ped_strike" or reason == "ped_strike_player")
	local chosen = find_available_cops(cops, npc, tier, max_cops, tier == 3, sense_budget, crash_victim, allow_foot_react)
	if #chosen == 0 then
		diag_candidates_no_cop += 1
		return false
	end

	local roll = suspect_compliance_roll(npc.ped)
	local threshold = if npc.armed_any then TIER1_COMPLY_PCT_ARMED else TIER1_COMPLY_PCT_UNARMED
	local compliant = roll < threshold

	local state = if tier == 3 then "pursuit" elseif tier == 2 then "combat" else "approaching"
	local inc: Incident = {
		suspect = npc.ped,
		tier = tier,
		reason = reason,
		started_sec = elapsed_sec,
		state = state,
		detained_sec = 0.0,
		compliant = compliant,
		initial_dist = chosen[1].dist,
		suspect_stopped_sec = 0.0,
		cuffed = false,
		allow_world_event = is_ib_unprovoked_aggressor(npc.ped),
		cops = {},
	}

	for _, entry in chosen do
		local assign: CopAssignment = {
			last_task_sec = -999.0,
			cruiser = if entry.cop.is_cruiser then entry.cop.veh else nil,
			enabled_siren = false,
			dismounted = false,
		}
		inc.cops[entry.cop.ped] = assign
		cop_to_suspect[entry.cop.ped] = npc.ped

		if tier == 3 then
			issue_cop_tier3_task(entry.cop, assign, npc)
		elseif tier == 2 then
			issue_cop_tier2_task(entry.cop, assign, npc, entry.dist)
		else
			issue_cop_tier1_task(entry.cop, assign, npc, entry.dist)
		end
	end

	-- Compliant Tier 1 suspect immediately raises hands when confronted on foot
	if tier == 1 and compliant and not npc.in_veh then
		safe_call("TASK::TASK_HANDS_UP", "h,i32,h,i32,i32->", npc.ped, TIER1_HANDS_UP_MS, chosen[1].cop.ped, 1500, 0)
		inc.state = "hands_up"
	end

	active_incidents[npc.ped] = inc
	active_incident_count += 1
	diag_incidents_started += 1
	local lead_mode = if chosen[1].cop.is_cruiser and chosen[1].cop.is_driver then "cruiser" else "foot"
	log_info(
		string.format(
			"started Tier %d (%s, cops=%d[%s], dist=%.1fm, compliant=%s, state=%s)",
			tier,
			reason,
			#chosen,
			lead_mode,
			chosen[1].dist,
			tostring(compliant),
			inc.state
		)
	)
	return true
end

-- ============================================================================
-- Active Incident Maintenance & Escalation
-- ============================================================================
local function update_active_incidents(
	px: number,
	py: number,
	pz: number,
	player_wanted: number,
	cops: { CopInfo },
	cops_by_ped: { [string]: CopInfo },
	npcs_by_ped: { [string]: NpcInfo },
	sense_budget: SenseBudget
)
	local to_release: { { suspect: string, reason: string } } = {}

	for suspect, inc in active_incidents do
		local npc = npcs_by_ped[suspect]
		if npc == nil or not is_ped_alive(suspect) or is_ped_incapacitated_or_ko(suspect) then
			table.insert(to_release, { suspect = suspect, reason = "suspect_gone_or_dead" })
		else
			-- Drop cops that disappeared, died, or were pulled onto a wanted player
			local active_cop_count = 0
			local lead_cop: CopInfo? = nil
			local min_cop_dist = 9999.0
			local min_foot_cop_dist = 9999.0
			local stale_cops: { { cop: string, busy_with_player: boolean } } = {}

			for cop_h, assign in inc.cops do
				local cinfo = cops_by_ped[cop_h]
				if cinfo == nil or cinfo.busy_with_player or player_wanted > 0 or not is_ped_alive(cop_h) then
					table.insert(stale_cops, {
						cop = cop_h,
						busy_with_player = (player_wanted > 0) or (cinfo ~= nil and cinfo.busy_with_player == true),
					})
				else
					active_cop_count += 1
					local d = dist_3d(cinfo.x, cinfo.y, cinfo.z, npc.x, npc.y, npc.z)
					if d < min_cop_dist then
						min_cop_dist = d
						lead_cop = cinfo
					end
					if not cinfo.in_veh and d < min_foot_cop_dist then
						min_foot_cop_dist = d
					end
				end
			end

			for _, entry in stale_cops do
				local assign = inc.cops[entry.cop]
				if assign ~= nil then
					-- Never clear tasks or kill sirens on a cop actively pulled onto a wanted player.
					release_cop_assignment(entry.cop, assign, not entry.busy_with_player)
					inc.cops[entry.cop] = nil
				end
			end

			local player_dist = dist_3d(px, py, pz, npc.x, npc.y, npc.z)
			local age = elapsed_sec - inc.started_sec

			if active_cop_count == 0 then
				table.insert(to_release, { suspect = suspect, reason = "no_available_cops" })
			elseif player_dist > INCIDENT_ESCAPE_DIST_M and min_cop_dist > INCIDENT_ESCAPE_DIST_M then
				table.insert(to_release, { suspect = suspect, reason = "suspect_escaped" })
			elseif inc.state == "detained" then
				if (elapsed_sec - inc.detained_sec) >= TIER1_DETENTION_HOLD_SEC or age >= (INCIDENT_TIMEOUT_SEC + TIER1_DETENTION_HOLD_SEC) then
					table.insert(to_release, { suspect = suspect, reason = "detention_complete" })
				else
					-- Keep cops watching the detained suspect calmly
					for cop_h, assign in inc.cops do
						local cinfo = cops_by_ped[cop_h]
						if cinfo ~= nil and not cinfo.in_veh and (elapsed_sec - assign.last_task_sec) >= TASK_REISSUE_COOLDOWN_SEC then
							safe_call("TASK::TASK_TURN_PED_TO_FACE_ENTITY", "h,h,i32,i32,f32,i32->", cop_h, suspect, TIER0_GAZE_DURATION_MS, 0, 0.0, 0)
							assign.last_task_sec = elapsed_sec
						end
					end
				end
			elseif age >= INCIDENT_TIMEOUT_SEC then
				table.insert(to_release, { suspect = suspect, reason = "timeout" })
			elseif inc.tier == 1 then
				-- Check escalation conditions first
				local aiming_at_cop = npc.aiming and npc.current_target ~= nil and inc.cops[npc.current_target] ~= nil
				local lethal_resist = npc.shooting or (npc.in_combat and npc.armed_lethal) or aiming_at_cop
				local flee_or_fight_resist = (not inc.compliant)
					and (npc.melee_action or npc.in_melee or npc.in_combat or npc.fleeing or npc.sprinting or min_cop_dist > (inc.initial_dist + TIER1_RESIST_DIST_GROWTH_M))
				local broke_surrender = (inc.state == "hands_up") and (npc.shooting or npc.melee_action or npc.sprinting or npc.fleeing)

				if npc.in_veh and npc.veh_speed >= 4.0 then
					inc.tier = 3
					inc.state = "pursuit"
					inc.reason = "fleeing_in_vehicle"
					log_info("escalated Tier 1 -> Tier 3 (fleeing_in_vehicle)")
					for cop_h, assign in inc.cops do
						assign.last_task_sec = -999.0
						local cinfo = cops_by_ped[cop_h]
						if cinfo ~= nil then
							issue_cop_tier3_task(cinfo, assign, npc)
						end
					end
				elseif lethal_resist or flee_or_fight_resist or broke_surrender then
					inc.tier = 2
					inc.state = "combat"
					inc.reason = "resisting_arrest"
					log_info("escalated Tier 1 -> Tier 2 (resisting_arrest)")
					for cop_h, assign in inc.cops do
						assign.last_task_sec = -999.0
						local cinfo = cops_by_ped[cop_h]
						if cinfo ~= nil then
							local d = dist_3d(cinfo.x, cinfo.y, cinfo.z, npc.x, npc.y, npc.z)
							issue_cop_tier2_task(cinfo, assign, npc, d)
						end
					end
				elseif inc.compliant then
					if inc.state == "approaching" and not npc.in_veh and lead_cop ~= nil then
						safe_call("TASK::TASK_HANDS_UP", "h,i32,h,i32,i32->", suspect, TIER1_HANDS_UP_MS, lead_cop.ped, 1500, 0)
						inc.state = "hands_up"
					end
					if inc.state == "hands_up" and min_foot_cop_dist <= TIER1_DETENTION_CUFF_DIST_M then
						safe_call("TASK::_CUFF_PED", "h->", suspect)
						inc.cuffed = true
						inc.state = "detained"
						inc.detained_sec = elapsed_sec
						log_info("Tier 1 suspect detained (handcuffed, holding watch)")
					else
						for cop_h, assign in inc.cops do
							local cinfo = cops_by_ped[cop_h]
							if cinfo ~= nil then
								local d = dist_3d(cinfo.x, cinfo.y, cinfo.z, npc.x, npc.y, npc.z)
								issue_cop_tier1_task(cinfo, assign, npc, d)
							end
						end
					end
				else
					for cop_h, assign in inc.cops do
						local cinfo = cops_by_ped[cop_h]
						if cinfo ~= nil then
							local d = dist_3d(cinfo.x, cinfo.y, cinfo.z, npc.x, npc.y, npc.z)
							issue_cop_tier1_task(cinfo, assign, npc, d)
						end
					end
				end
			elseif inc.tier == 2 then
				-- If a Tier 2 shooter flees in a fast vehicle and we have a cruiser cop, transition to Tier 3 pursuit
				if npc.in_veh and npc.veh_speed >= 6.0 and min_cop_dist > 18.0 then
					local has_cruiser_driver = false
					for cop_h in inc.cops do
						local cinfo = cops_by_ped[cop_h]
						if cinfo ~= nil and cinfo.is_cruiser and cinfo.is_driver then
							has_cruiser_driver = true
							break
						end
					end
					if has_cruiser_driver then
						inc.tier = 3
						inc.state = "pursuit"
						log_info("escalated Tier 2 -> Tier 3 (armed_flee_in_vehicle)")
						for cop_h, assign in inc.cops do
							assign.last_task_sec = -999.0
							local cinfo = cops_by_ped[cop_h]
							if cinfo ~= nil then
								issue_cop_tier3_task(cinfo, assign, npc)
							end
						end
					end
				end

				if inc.tier == 2 then
					-- Pull up to TIER2_MAX_COPS if additional idle cops arrive (never while player is wanted)
					if player_wanted <= 0 and active_cop_count < TIER2_MAX_COPS then
						local extras = find_available_cops(cops, npc, 2, TIER2_MAX_COPS - active_cop_count, false, sense_budget)
						for _, ex in extras do
							local assign: CopAssignment = {
								last_task_sec = -999.0,
								cruiser = if ex.cop.is_cruiser then ex.cop.veh else nil,
								enabled_siren = false,
								dismounted = false,
							}
							inc.cops[ex.cop.ped] = assign
							cop_to_suspect[ex.cop.ped] = suspect
							issue_cop_tier2_task(ex.cop, assign, npc, ex.dist)
						end
					end

					for cop_h, assign in inc.cops do
						local cinfo = cops_by_ped[cop_h]
						if cinfo ~= nil then
							local d = dist_3d(cinfo.x, cinfo.y, cinfo.z, npc.x, npc.y, npc.z)
							issue_cop_tier2_task(cinfo, assign, npc, d)
						end
					end
				end
			elseif inc.tier == 3 then
				-- If suspect exits vehicle or stays stopped, dismount cruiser and transition to Tier 1/2
				local suspect_stopped = (not npc.in_veh) or (npc.veh_speed <= TIER3_STOP_TRANSITION_MPS)
				if suspect_stopped then
					if inc.suspect_stopped_sec <= 0.0 then
						inc.suspect_stopped_sec = elapsed_sec
					end
					if (not npc.in_veh) or (elapsed_sec - inc.suspect_stopped_sec) >= TIER3_STOP_HOLD_SEC then
						local next_tier = if npc.shooting or npc.armed_lethal then 2 else 1
						inc.tier = next_tier
						inc.state = if next_tier == 2 then "combat" else "approaching"
						log_info(string.format("Tier 3 suspect stopped/exited -> transitioned to Tier %d", next_tier))
						for cop_h, assign in inc.cops do
							assign.last_task_sec = -999.0
							local cinfo = cops_by_ped[cop_h]
							if cinfo ~= nil then
								if cinfo.in_veh and cinfo.veh ~= nil and not assign.dismounted and cinfo.veh_speed < DISMOUNT_MAX_SPEED_MPS then
									if is_entity_alive(cinfo.veh) then
										safe_call("TASK::TASK_EVERYONE_LEAVE_VEHICLE", "h,b->", cinfo.veh, false)
									end
									assign.dismounted = true
									assign.last_task_sec = elapsed_sec
								else
									local d = dist_3d(cinfo.x, cinfo.y, cinfo.z, npc.x, npc.y, npc.z)
									if next_tier == 2 then
										issue_cop_tier2_task(cinfo, assign, npc, d)
									else
										issue_cop_tier1_task(cinfo, assign, npc, d)
									end
								end
							end
						end
					end
				else
					inc.suspect_stopped_sec = 0.0
					for cop_h, assign in inc.cops do
						local cinfo = cops_by_ped[cop_h]
						if cinfo ~= nil then
							issue_cop_tier3_task(cinfo, assign, npc)
						end
					end
				end
			end
		end
	end

	for _, item in to_release do
		release_incident(item.suspect, item.reason, true, player_wanted > 0)
	end
end

-- ============================================================================
-- Tier 0: Equal Gaze & Scrutiny (Idle On-Foot Cops Watch Suspicious NPCs)
-- ============================================================================
local function run_tier0_gaze(cops: { CopInfo }, npcs: { NpcInfo }, sense_budget: SenseBudget)
	if #cops == 0 or sense_budget.remaining <= 0 then
		return
	end

	-- Pre-filter suspicious NPCs once to avoid nested O(cops * npcs) work on calm streets
	local suspicious_npcs: { NpcInfo } = {}
	for _, npc in npcs do
		if not npc.cuffed and (npc.armed_any or npc.in_melee or npc.in_combat or npc.fleeing or npc.responding_threat) then
			table.insert(suspicious_npcs, npc)
		end
	end
	if #suspicious_npcs == 0 then
		return
	end

	local cop_count = #cops
	local evaluated_cops = 0
	local start_idx = ((tier0_cop_cursor - 1) % cop_count) + 1
	local last_idx = start_idx

	for step = 0, cop_count - 1 do
		if evaluated_cops >= MAX_TIER0_COPS_PER_SCAN or sense_budget.remaining <= 0 then
			break
		end
		local idx = ((start_idx - 1 + step) % cop_count) + 1
		last_idx = idx
		local cop = cops[idx]
		if not cop.in_veh and not cop.busy_with_player and not cop.busy_other and cop_to_suspect[cop.ped] == nil then
			local ready_at = gaze_cooldowns[cop.ped]
			if ready_at == nil or elapsed_sec >= ready_at then
				evaluated_cops += 1
				local best_npc: NpcInfo? = nil
				local best_dist = TIER0_MAX_DIST_M + 1.0

				for _, npc in suspicious_npcs do
					if sense_budget.remaining <= 0 then
						break
					end
					local d = dist_3d(cop.x, cop.y, cop.z, npc.x, npc.y, npc.z)
					-- Check distance BEFORE relationship or LOS native calls
					if d < best_dist and d <= TIER0_MAX_DIST_M then
						if not is_allied_to_cop(cop.ped, npc.ped) and can_cop_see(cop, npc, d, TIER0_MAX_DIST_M, sense_budget) then
							best_dist = d
							best_npc = npc
						end
					end
				end

				if best_npc ~= nil then
					local target = best_npc :: NpcInfo
					safe_call("PED::SET_IK_TARGET", "h,i32,h,i32,v3,i32,i32,i32->", cop.ped, 1, target.ped, 0, 0.0, 0.0, 0.65, 0, 300, 500)
					safe_call("TASK::TASK_TURN_PED_TO_FACE_ENTITY", "h,h,i32,i32,f32,i32->", cop.ped, target.ped, TIER0_GAZE_DURATION_MS, 0, 0.0, 0)
					safe_call("PED::SET_PED_ALERTNESS", "h,i32->", cop.ped, 2)
					gaze_cooldowns[cop.ped] = elapsed_sec + TIER0_GAZE_COOLDOWN_SEC
				end
			end
		end
	end

	tier0_cop_cursor = (last_idx % cop_count) + 1
end

-- ============================================================================
-- Main Scan & Tick
-- ============================================================================
local function prune_cooldowns()
	local expired_s: { string } = {}
	for k, t in suspect_cooldowns do
		if elapsed_sec >= t then
			table.insert(expired_s, k)
		end
	end
	for _, k in expired_s do
		suspect_cooldowns[k] = nil
	end

	local expired_g: { string } = {}
	for k, t in gaze_cooldowns do
		if elapsed_sec >= (t + 10.0) then
			table.insert(expired_g, k)
		end
	end
	for _, k in expired_g do
		gaze_cooldowns[k] = nil
	end
end

local function scan_world(player_ped: string)
	prune_cooldowns()

	local ok_pos, px, py, pz = safe_call("ENTITY::GET_ENTITY_COORDS", "h,b->v3", player_ped, true)
	if not ok_pos or not is_finite_number(px) or not is_finite_number(py) or not is_finite_number(pz) then
		return
	end

	local ok_wl, wanted_raw = safe_call("PLAYER::GET_PLAYER_WANTED_LEVEL", "h->i32", player_ped)
	local player_wanted = if ok_wl and is_finite_number(wanted_raw) then math.floor(wanted_raw :: number) else 0

	local ok_pp, partner_raw = safe_call("PLAYER::_GET_PARTNER_PED", "->h")
	local partner_ped: string? = if ok_pp and is_valid_handle(partner_raw) then (partner_raw :: string) else nil

	local player_veh: string? = nil
	local ok_piv, p_in_veh = safe_call("PED::IS_PED_IN_ANY_VEHICLE", "h,b,b,b->b", player_ped, false, false, false)
	if ok_piv and p_in_veh == true then
		local ok_pv, pv = safe_call("PED::GET_VEHICLE_PED_IS_USING", "h,b->h", player_ped, false)
		if ok_pv and is_valid_handle(pv) then
			player_veh = pv :: string
			last_player_veh = player_veh
			last_player_veh_sec = elapsed_sec
		end
	end

	local parked_player_veh: string? = nil
	if player_veh == nil and last_player_veh ~= nil then
		if (elapsed_sec - last_player_veh_sec) <= LAST_PLAYER_VEH_TTL_SEC then
			parked_player_veh = last_player_veh
		else
			last_player_veh = nil
			last_player_veh_sec = -999.0
		end
	end

	local sense_budget: SenseBudget = { remaining = MAX_LOS_CHECKS_PER_SCAN }

	local cops, cops_by_ped = collect_cops(px :: number, py :: number, pz :: number, player_ped, partner_ped, player_wanted)
	local vol = -1
	local vehs: { VehInfo } = {}
	local vehs_by_id: { [string]: VehInfo } = {}

	if #cops == 0 then
		if active_incident_count > 0 then
			update_active_incidents(px :: number, py :: number, pz :: number, player_wanted, cops, cops_by_ped, {}, sense_budget)
		end
		if player_wanted > 0 then
			last_scan_had_supp_cop = false
			return
		end
		-- Supplemental seated cruiser-cop discovery: if LAW::_GET_LAW_PEDS_IN_SPHERE missed a cop
		-- seated inside a nearby patrol car, probe vehicles at 1.0s when idle (0.25s once a cruiser
		-- is tracked) and immediately release temporary volume/itemset handles when still 0 cops.
		if not last_scan_had_supp_cop and elapsed_sec < next_supp_cop_scan_sec then
			return
		end
		vol = ensure_scan_volume(px :: number, py :: number, pz :: number)
		if vol == -1 then
			last_scan_had_supp_cop = false
			next_supp_cop_scan_sec = elapsed_sec + SUPP_COP_IDLE_SCAN_INTERVAL_SEC
			return
		end
		vehs, vehs_by_id = collect_vehicles(vol, player_veh, parked_player_veh)
		for _, vinfo in vehs do
			if #cops >= MAX_COPS_PER_SCAN then
				break
			end
			if vinfo.is_law_veh and vinfo.driver ~= nil and cops_by_ped[vinfo.driver] == nil then
				local before_n = #cops
				inspect_cop_ped(vinfo.driver, player_ped, partner_ped, player_wanted, cops_by_ped, cops)
				if #cops > before_n then
					diag_supplemental_cops += 1
				end
			end
		end
		if #cops == 0 then
			last_scan_had_supp_cop = false
			next_supp_cop_scan_sec = elapsed_sec + SUPP_COP_IDLE_SCAN_INTERVAL_SEC
			destroy_world_scan_resources(true)
			return
		end
		last_scan_had_supp_cop = true
	else
		last_scan_had_supp_cop = false
		vol = ensure_scan_volume(px :: number, py :: number, pz :: number)
		if vol == -1 then
			return
		end
		vehs, vehs_by_id = collect_vehicles(vol, player_veh, parked_player_veh)
		for _, vinfo in vehs do
			if #cops >= MAX_COPS_PER_SCAN then
				break
			end
			if vinfo.is_law_veh and vinfo.driver ~= nil and cops_by_ped[vinfo.driver] == nil then
				local before_n = #cops
				inspect_cop_ped(vinfo.driver, player_ped, partner_ped, player_wanted, cops_by_ped, cops)
				if #cops > before_n then
					diag_supplemental_cops += 1
				end
			end
		end
	end

	diag_scans_with_cops += 1

	-- If another living NPC took over last_player_veh (e.g. player rode as passenger in a taxi/NPC car
	-- or an NPC stole the parked car), stop treating it as the player's car.
	if parked_player_veh ~= nil then
		local pv_info = vehs_by_id[parked_player_veh]
		if
			pv_info ~= nil
			and pv_info.driver ~= nil
			and pv_info.driver ~= player_ped
			and pv_info.driver ~= partner_ped
			and is_ped_alive(pv_info.driver)
		then
			last_player_veh = nil
			last_player_veh_sec = -999.0
			parked_player_veh = nil
			pv_info.is_player_car = false
		end
	end
	local npcs, npcs_by_ped, recent_dead_peds = collect_npcs(vol, player_ped, partner_ped, player_wanted, cops, cops_by_ped, vehs_by_id)

	-- 1. Maintain & escalate/release active incidents first
	if active_incident_count > 0 then
		update_active_incidents(px :: number, py :: number, pz :: number, player_wanted, cops, cops_by_ped, npcs_by_ped, sense_budget)
	end

	-- While player is wanted (>0 stars), yield all cops to vanilla law pursuit (no new incidents or Tier 0 gaze).
	if player_wanted > 0 then
		return
	end

	-- Prevent cop false aggro onto the innocent defending player when an unprovoked aggressor is active.
	if has_any_ib_aggressor() then
		defuse_cop_false_aggro_against_clean_player(cops, player_ped)
	end

	-- 2. Classify new offending ambient NPCs (Tier 3 / Tier 2 / Tier 1)
	if active_incident_count < MAX_ACTIVE_INCIDENTS and #npcs > 0 then
		local tier3_drivers, tier3_victims = detect_tier3_drivers(vehs, vehs_by_id, npcs, npcs_by_ped, recent_dead_peds, player_ped, px :: number, py :: number, pz :: number, player_veh)
		local player_attackers = detect_recent_player_attackers(player_ped, npcs_by_ped)

		local candidates: { Candidate } = {}
		for _, npc in npcs do
			if active_incidents[npc.ped] == nil then
				local cd = suspect_cooldowns[npc.ped]
				if cd == nil or elapsed_sec >= cd then
					local is_unprovoked = is_ib_unprovoked_aggressor(npc.ped)
					local is_provoked = is_ib_provoked_ped(npc.ped)
					local tier, reason, prio = classify_offense(
						npc,
						tier3_drivers[npc.ped],
						player_attackers[npc.ped] == true,
						player_ped,
						is_unprovoked,
						is_provoked
					)
					if tier > 0 then
						local crash_victim: string? = tier3_victims[npc.ped]
						if tier == 3 and crash_victim == nil then
							crash_victim = player_veh or parked_player_veh or player_ped
						end
						table.insert(candidates, {
							npc = npc,
							tier = tier,
							reason = reason,
							priority = prio,
							crash_victim = crash_victim,
						})
					end
				end
			end
		end

		table.sort(candidates, function(a, b)
			if a.tier ~= b.tier then
				return a.tier > b.tier
			end
			return a.priority > b.priority
		end)

		for _, cand in candidates do
			if active_incident_count >= MAX_ACTIVE_INCIDENTS or sense_budget.remaining <= 0 then
				break
			end
			diag_candidates_seen += 1
			start_incident(cand.npc, cand.tier, cand.reason, cops, sense_budget, cand.crash_victim)
		end
	else
		-- Still keep rolling vehicle samples fresh even when at max incidents
		detect_tier3_drivers(vehs, vehs_by_id, npcs, npcs_by_ped, recent_dead_peds, player_ped, px :: number, py :: number, pz :: number, player_veh)
	end

	-- 3. Tier 0 equal gaze & scrutiny for remaining idle on-foot cops
	if #npcs > 0 then
		run_tier0_gaze(cops, npcs, sense_budget)
	end

	-- 4. Periodic 300s changed-only diagnostic summary (zero spam when idle)
	if (elapsed_sec - diag_last_summary_sec) >= 300.0 then
		diag_last_summary_sec = elapsed_sec
		local tot = diag_incidents_started + diag_candidates_seen + diag_supplemental_cops
		if tot ~= diag_last_summary_total then
			diag_last_summary_total = tot
			log_info(
				string.format(
					"summary: scans_with_cops=%d supp_cops=%d candidates=%d no_cop=%d started=%d",
					diag_scans_with_cops,
					diag_supplemental_cops,
					diag_candidates_seen,
					diag_candidates_no_cop,
					diag_incidents_started
				)
			)
		end
	end
end

local function tick(dt: number)
	local step_dt = if is_finite_number(dt) and dt > 0.0 then math.min(dt, 0.25) else (1.0 / 60.0)

	-- 1. Strict safety gates FIRST: loading screen (before pause so Load Game tears down cleanly),
	--    Pause Menu / Photo Mode (freezes elapsed_sec & all timers), player switch, cutscene, story mission.
	local ok_load, loading = safe_call("DLC::GET_IS_LOADING_SCREEN_ACTIVE", "->b")
	if not ok_load or loading == true then
		teardown_all("loading", false, false)
		contractor_crew = {}
		contractor_guests = {}
		contractor_mark = nil
		tracked_player_ped = nil
		next_scan_sec = 0.0
		return
	end

	-- Pause Menu / Photo Mode gate: freeze elapsed_sec, ib_updated_sec, and timers while paused.
	local ok_pf, pause_flags = safe_call("MISC::_GET_PAUSE_STATE_FLAGS", "->u32")
	if ok_pf and is_finite_number(pause_flags) and math.floor(pause_flags :: number) ~= 0 then
		return
	end

	elapsed_sec += step_dt

	local ok_sw, switching = safe_call("STREAMING::IS_PLAYER_SWITCH_IN_PROGRESS", "->b")
	if ok_sw and switching == true then
		teardown_all("player_switch", true, true)
		tracked_player_ped = nil
		next_scan_sec = 0.0
		return
	end

	local ok_cut, in_cutscene = safe_call("ANIMSCENE::_IS_CUTSCENE_PLAYING", "->b")
	if not ok_cut or in_cutscene == true then
		teardown_all("cutscene", true, true)
		next_scan_sec = 0.0
		return
	end

	if is_mission_active() then
		teardown_all("mission_active", true, true)
		next_scan_sec = 0.0
		return
	end

	local ok_idx, player_idx = safe_call("PLAYER::GET_PLAYER_INDEX", "->i32")
	if not ok_idx or not is_finite_number(player_idx) then
		teardown_all("no_player_index", true, true)
		tracked_player_ped = nil
		return
	end

	local ok_play, is_playing = safe_call("PLAYER::IS_PLAYER_PLAYING", "i32->b", math.floor(player_idx :: number))
	if not ok_play or is_playing ~= true then
		teardown_all("not_playing", true, true)
		tracked_player_ped = nil
		return
	end

	local ok_ped, player_ped = safe_call("PLAYER::PLAYER_PED_ID", "->h")
	if not ok_ped or not is_valid_handle(player_ped) or not is_entity_alive(player_ped :: string) then
		teardown_all("invalid_player_ped", true, true)
		tracked_player_ped = nil
		return
	end

	local ped_h = player_ped :: string
	local ok_arr, arrested = safe_call("PLAYER::IS_PLAYER_BEING_ARRESTED", "h,b->b", ped_h, true)
	if ok_arr and arrested == true then
		teardown_all("player_arrested", true, true)
		return
	end

	if tracked_player_ped ~= ped_h then
		if tracked_player_ped ~= nil then
			teardown_all("protagonist_changed", true, true)
		end
		tracked_player_ped = ped_h
		next_scan_sec = 0.0
	end

	if elapsed_sec < next_scan_sec then
		return
	end
	next_scan_sec = elapsed_sec + SCAN_INTERVAL_SEC

	scan_world(ped_h)
end

log_info(
	string.format(
		"loaded v1.5.0 (equal policing Tier 0-3 active; scan=%.2fs, radius=%.0fm, caps=%d/%d/%d, max_incidents=%d, timeout=%.0fs)",
		SCAN_INTERVAL_SEC,
		SCAN_RADIUS_M,
		MAX_COPS_PER_SCAN,
		MAX_NPCS_PER_SCAN,
		MAX_VEHS_PER_SCAN,
		MAX_ACTIVE_INCIDENTS,
		INCIDENT_TIMEOUT_SEC
	)
)

if vise and vise.events and vise.events.on then
	pcall(vise.events.on, "innocent_bystander:state", function(payload: any)
		if type(payload) ~= "table" then
			return
		end
		if payload.enabled == false then
			ib_clean_victim = false
			ib_hard_offense = false
			ib_aggressors = {}
			ib_provoked = {}
			ib_updated_sec = -1.0
			return
		end
		ib_clean_victim = payload.clean_victim == true
		ib_hard_offense = payload.hard_offense == true
		ib_updated_sec = elapsed_sec

		local next_agg: { [string]: boolean } = {}
		if type(payload.aggressors) == "table" then
			for _, hex in payload.aggressors do
				local h = hex32_to_handle(hex)
				if h ~= nil then
					next_agg[h] = true
				end
			end
		end
		ib_aggressors = next_agg

		local next_prov: { [string]: boolean } = {}
		if type(payload.provoked) == "table" then
			for _, hex in payload.provoked do
				local h = hex32_to_handle(hex)
				if h ~= nil then
					next_prov[h] = true
				end
			end
		end
		ib_provoked = next_prov
	end)

	pcall(vise.events.on, "good_samaritans:defenders", function(payload: any)
		if type(payload) ~= "table" then
			return
		end
		gs_defenders_updated_sec = elapsed_sec
		local next_def: { [string]: boolean } = {}
		if type(payload.defenders) == "table" then
			for _, hex in payload.defenders do
				local h = hex32_to_handle(hex)
				if h ~= nil then
					next_def[h] = true
				end
			end
		end
		gs_defenders = next_def
	end)

	local function parse_contractor_list(payload: any): { [string]: boolean }
		local next_set: { [string]: boolean } = {}
		if type(payload) ~= "table" then
			return next_set
		end
		if payload.active == false or payload.clear == true then
			return next_set
		end
		local list = payload.peds or payload.crew or payload.targets or payload.guests
		if type(list) ~= "table" then
			list = payload -- Real Contractor emits a plain array of 32-char hex handle strings (or {} to clear)
		end
		for _, ent in list do
			if is_valid_handle(ent) then
				next_set[ent :: string] = true
			else
				local h = hex32_to_handle(ent)
				if h ~= nil then
					next_set[h] = true
				end
			end
		end
		return next_set
	end

	pcall(vise.events.on, "contractor_crew", function(payload: any)
		contractor_crew = parse_contractor_list(payload)
	end)
	pcall(vise.events.on, "contractor_ours", function(payload: any)
		if type(payload) == "string" then
			local h = if is_valid_handle(payload) then payload else hex32_to_handle(payload)
			if h ~= nil then
				contractor_crew[h] = true
			end
		end
	end)
	pcall(vise.events.on, "contractor_guests", function(payload: any)
		contractor_guests = parse_contractor_list(payload)
	end)
	pcall(vise.events.on, "contractor_mark", function(payload: any)
		-- Real Contractor emits a raw 32-char hex string (or "" to clear); also accept table { mark = ... }
		if type(payload) == "string" then
			contractor_mark = if is_valid_handle(payload) then payload else hex32_to_handle(payload)
			return
		end
		if type(payload) == "table" then
			if payload.active == false or payload.clear == true then
				contractor_mark = nil
				return
			end
			local single = payload.mark or payload.ped or payload.target
			if type(single) == "string" then
				contractor_mark = if is_valid_handle(single) then single else hex32_to_handle(single)
			else
				contractor_mark = nil
			end
			return
		end
		contractor_mark = nil
	end)
end

vise.on_tick(function(dt: number)
	local ok, err = pcall(tick, dt)
	if not ok then
		warn_throttled("tick", err)
		pcall(teardown_all, "tick_error", true, true)
	end
end)

vise.on_unload(function(reason: string)
	if reason ~= "shutdown" then
		pcall(teardown_all, "unload", true, true)
	else
		teardown_all("shutdown", false, false)
	end
	if diag_scans_with_cops > 0 or diag_candidates_seen > 0 or diag_incidents_started > 0 then
		log_info(
			string.format(
				"unloaded (reason=%s, scans_with_cops=%d, supp_cops=%d, candidates=%d, no_cop=%d, started=%d)",
				tostring(reason),
				diag_scans_with_cops,
				diag_supplemental_cops,
				diag_candidates_seen,
				diag_candidates_no_cop,
				diag_incidents_started
			)
		)
	else
		log_info("unloaded (reason=" .. tostring(reason) .. ")")
	end
end)
