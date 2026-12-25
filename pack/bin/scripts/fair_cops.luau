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
--   ENTITY::GET_ENTITY_POPULATION_TYPE                  h->i32             (<=5 ambient)
--   ENTITY::GET_ENTITY_COORDS                           h,b->v3
--   ENTITY::GET_ENTITY_SPEED                            h->f32
--   ENTITY::GET_IS_ANIMAL                               h->b
--   ENTITY::HAS_ENTITY_COLLIDED_WITH_ANYTHING           h->b
--   ENTITY::GET_LAST_ENTITY_TO_DAMAGE_ENTITY            h->h
--   ENTITY::_GET_ENTITY_MOST_RECENT_DAMAGER             h->h
--   ENTITY::_HAS_ENTITY_BEEN_DAMAGED_BY_ENTITY_RECENTLY h,h,i32,f32->b
--   ENTITY::HAS_ENTITY_CLEAR_LOS_TO_ENTITY              h,h,b,b->b
--   PED::IS_PED_A_PLAYER                                h->b
--   PED::IS_PED_HUMAN                                   h->b
--   PED::_IS_PED_A_COP                                  h->b
--   PED::IS_PED_DEAD_OR_DYING                           h->b
--   PED::IS_PED_IN_COMBAT                               h,u64,u64->b
--   PED::IS_PED_IN_ANY_VEHICLE                          h,b,b,b->b
--   PED::GET_VEHICLE_PED_IS_USING                       h,b->h
--   PED::GET_RELATIONSHIP_BETWEEN_PEDS                  h,h->i32           (0..2 = allied)
--   TASK::IS_PED_CUFFED                                 h->b               (NULL-safe comp 0x20 check)
--   PED::IS_PED_SHOOTING                                h->b
--   PED::IS_PED_IN_MELEE_COMBAT                         h->b
--   PED::IS_PED_JACKING                                 h->b
--   PED::_IS_PED_AIMING                                 h->b
--   PED::_DID_PED_INITIATE_COMBAT                       h->b
--   PED::IS_PED_PERFORMING_MELEE_ACTION                 h,i32,i32->b
--   PED::GET_MELEE_TARGET_FOR_PED                       h->h
--   PED::GET_CURRENT_TARGET_FOR_PED                     h->h
--   PED::GET_JACK_TARGET                                h->h
--   PED::IS_PED_FLEEING                                 h->b
--   PED::IS_PED_RESPONDING_TO_THREAT                    h->b
--   PED::_CAN_PED_SEE_TARGET_ENTITY                     h,h->b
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
local MAX_COPS_PER_SCAN = 12               -- Cap law peds evaluated per scan
local MAX_NPCS_PER_SCAN = 28               -- Cap ambient NPCs evaluated per scan
local MAX_VEHS_PER_SCAN = 18               -- Cap vehicles evaluated per scan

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
local TIER3_PED_STRIKE_MIN_SPEED_MPS = 7.0 -- Moving vehicle striking a non-mission ped
local TIER3_RAM_PREV_SPEED_MPS = 12.0      -- Min pre-impact speed for hard ram (never gentle taps)
local TIER3_RAM_SPEED_DROP_MPS = 6.0       -- Min sudden speed drop on impact
local TIER3_RAM_BODY_DMG_DELTA = 0.05      -- Min body damage delta on impact
local TIER3_RAM_VICTIM_RADIUS_M = 14.0     -- Max distance to occupied victim vehicle
local TIER3_PURSUIT_DIST_M = 10.0          -- Ideal cruiser pursuit distance
local TIER3_STOP_TRANSITION_MPS = 1.5      -- Suspect car speed threshold for dismount -> Tier 1/2
local TIER3_STOP_HOLD_SEC = 2.5            -- Seconds suspect car must remain stopped before dismount

local VEHICLE_SAMPLE_TTL_SEC = 6.0
local RECENT_DAMAGE_WINDOW_SEC = 3.0
local ERROR_LOG_COOLDOWN_SEC = 10.0

-- Verified 1.0.2.1 constants
local VOL_SPHERE_HASH = 0xE63A0D71         -- joaat("volSphere")
local ENTITY_TYPE_PED = 1
local ENTITY_TYPE_VEHICLE = 2
local POP_TYPE_MAX_AMBIENT = 5             -- <=5 ambient/random; >=6 permanent/mission/scripted
local VEH_CLASS_EMERGENCY = 18
local REL_MAX_ALLIED = 2                   -- 0=Companion, 1=Respect, 2=Like (allied law/EMS/fire/security)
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
	speed: number,
	body_dmg: number,
	collided: boolean,
	driver: string?,
	is_law_or_emergency: boolean,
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
	cops: { [string]: CopAssignment },
}

type VehicleSample = {
	speed: number,
	body_dmg: number,
	seen_sec: number,
}

type Candidate = {
	npc: NpcInfo,
	tier: number,
	reason: string,
	priority: number,
}

local elapsed_sec = 0.0
local next_scan_sec = 0.0
local next_warn_sec = 0.0

local tracked_player_ped: string? = nil
local scan_volume: number = -1
local law_itemset: number = 0
local world_itemset: number = 0

local active_incidents: { [string]: Incident } = {}
local active_incident_count = 0
local cop_to_suspect: { [string]: string } = {}
local gaze_cooldowns: { [string]: number } = {}
local suspect_cooldowns: { [string]: number } = {}
local vehicle_samples: { [string]: VehicleSample } = {}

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

local function suspect_compliance_roll(handle: string): number
	-- 53-bit exact polynomial hash (max intermediate 2147483646 * 131 + 255 << 2^53)
	local h = 5381
	for i = 1, #handle do
		h = (h * 131 + string.byte(handle, i)) % 2147483647
	end
	return h % 100
end

local function is_mission_active(): boolean
	if vise and vise.story and type(vise.story.is_mission_active) == "function" then
		local ok_st, st_active = pcall(vise.story.is_mission_active)
		if ok_st and st_active == true then
			return true
		end
	end
	local ok_mis, in_mission_inv = safe_call("INVENTORY::_HAS_PLAYER_GOT_MISSION_INVENTORY", "->b")
	return ok_mis and in_mission_inv == true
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
	local ok_rel, rel = safe_call("PED::GET_RELATIONSHIP_BETWEEN_PEDS", "h,h->i32", cop, npc)
	if ok_rel and is_finite_number(rel) then
		local r = math.floor(rel :: number)
		if r >= 0 and r <= REL_MAX_ALLIED then
			return true
		end
	end
	return false
end

-- ============================================================================
-- Reusable Volume + 2 ItemSet Lifecycle Management
-- ============================================================================
local function destroy_scan_resources()
	if scan_volume ~= -1 and scan_volume ~= 0 then
		local ok_v, exists = safe_call("VOLUME::DOES_VOLUME_EXIST", "i32->b", scan_volume)
		if ok_v and exists == true then
			safe_call("VOLUME::DELETE_VOLUME", "i32->", scan_volume)
		end
	end
	scan_volume = -1

	if law_itemset ~= 0 and law_itemset ~= -1 then
		local ok_l, valid_l = safe_call("ITEMSETS::IS_ITEMSET_VALID", "i32->b", law_itemset)
		if ok_l and valid_l == true then
			safe_call("ITEMSETS::DESTROY_ITEMSET", "i32->", law_itemset)
		end
	end
	law_itemset = 0

	if world_itemset ~= 0 and world_itemset ~= -1 then
		local ok_w, valid_w = safe_call("ITEMSETS::IS_ITEMSET_VALID", "i32->b", world_itemset)
		if ok_w and valid_w == true then
			safe_call("ITEMSETS::DESTROY_ITEMSET", "i32->", world_itemset)
		end
	end
	world_itemset = 0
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

local function release_incident(suspect: string, reason: string, allow_natives: boolean)
	local inc = active_incidents[suspect]
	if inc == nil then
		return
	end
	for cop, assign in inc.cops do
		release_cop_assignment(cop, assign, allow_natives)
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
local function can_cop_see(cop: CopInfo, npc: NpcInfo, dist: number, max_dist: number): boolean
	if dist > max_dist then
		return false
	end
	local ok_see, can_see = safe_call("PED::_CAN_PED_SEE_TARGET_ENTITY", "h,h->b", cop.ped, npc.ped)
	if ok_see and can_see == true then
		return true
	end
	local ok_los, has_los = safe_call("ENTITY::HAS_ENTITY_CLEAR_LOS_TO_ENTITY", "h,h,b,b->b", cop.ped, npc.ped, true, true)
	return ok_los and has_los == true
end

local function can_cop_detect_tier2(cop: CopInfo, npc: NpcInfo, dist: number): boolean
	if dist <= TIER2_SIGHT_DIST_M and can_cop_see(cop, npc, dist, TIER2_SIGHT_DIST_M) then
		return true
	end
	if dist <= TIER2_HEAR_DIST_M then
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
					local cop_h = cop :: string
					if cop_h ~= player_ped and cop_h ~= partner_ped and by_ped[cop_h] == nil then
						if is_ped_alive(cop_h) and is_ambient_entity(cop_h) then
							local ok_ip, is_ped = safe_call("ENTITY::IS_ENTITY_A_PED", "h->b", cop_h)
							local ok_cp, is_cop = safe_call("PED::_IS_PED_A_COP", "h->b", cop_h)
							local ok_fc, fac = safe_call("LAW::_GET_LAW_FACTION_OF_PED", "h->i32", cop_h)
							local is_law_ped = (ok_cp and is_cop == true) or (ok_fc and is_finite_number(fac) and math.floor(fac :: number) ~= 0)
							if ok_ip and is_ped == true and is_law_ped then
								local ok_pos, cx, cy, cz = safe_call("ENTITY::GET_ENTITY_COORDS", "h,b->v3", cop_h, true)
								if ok_pos and is_finite_number(cx) and is_finite_number(cy) and is_finite_number(cz) then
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
									local busy_with_player = false
									if player_wanted > 0 then
										if is_in_combat or is_arresting then
											busy_with_player = true
										else
											local ok_t, tgt = safe_call("PED::GET_CURRENT_TARGET_FOR_PED", "h->h", cop_h)
											if ok_t and tgt == player_ped then
												busy_with_player = true
											end
										end
									end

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
							end
						end
					end
				end
			end
		end
	end

	safe_call("ITEMSETS::_CLEAR_ITEMSET", "i32->", law_itemset)
	return list, by_ped
end

local function collect_vehicles(vol: number, player_veh: string?): ({ VehInfo }, { [string]: VehInfo })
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
		local limit = math.min(total, MAX_VEHS_PER_SCAN)

		for i = 0, limit - 1 do
			local ok_it, item = safe_call("ITEMSETS::GET_INDEXED_ITEM_IN_ITEMSET", "i32,i32->i32", i, world_itemset)
			if ok_it and is_finite_number(item) and (item :: number) ~= 0 then
				local ok_e, veh = safe_call("MISC::_GET_ENTITY_FROM_ITEM", "i32->h", math.floor(item :: number))
				if ok_e and is_valid_handle(veh) then
					local vh = veh :: string
					if by_veh[vh] == nil and is_entity_alive(vh) then
						local ok_iv, is_veh = safe_call("ENTITY::IS_ENTITY_A_VEHICLE", "h->b", vh)
						if ok_iv and is_veh == true then
							local ok_pos, vx, vy, vz = safe_call("ENTITY::GET_ENTITY_COORDS", "h,b->v3", vh, true)
							if ok_pos and is_finite_number(vx) and is_finite_number(vy) and is_finite_number(vz) then
								local ok_spd, spd = safe_call("ENTITY::GET_ENTITY_SPEED", "h->f32", vh)
								local ok_dmg, bdmg = safe_call("VEHICLE::_GET_VEHICLE_BODY_DAMAGE_LEVEL", "h->f32", vh)
								local ok_col, col = safe_call("ENTITY::HAS_ENTITY_COLLIDED_WITH_ANYTHING", "h->b", vh)
								local ok_drv, drv = safe_call("VEHICLE::GET_DRIVER_OF_VEHICLE", "h->h", vh)
								local driver: string? = if ok_drv and is_valid_handle(drv) then (drv :: string) else nil

								local info: VehInfo = {
									veh = vh,
									x = vx :: number,
									y = vy :: number,
									z = vz :: number,
									speed = if ok_spd and is_finite_number(spd) then (spd :: number) else 0.0,
									body_dmg = if ok_dmg and is_finite_number(bdmg) then (bdmg :: number) else 0.0,
									collided = ok_col and col == true,
									driver = driver,
									is_law_or_emergency = is_law_or_emergency_vehicle(vh),
									is_ambient = (vh ~= player_veh) and is_ambient_entity(vh),
								}
								by_veh[vh] = info
								table.insert(list, info)
							end
						end
					end
				end
			end
		end
	end

	safe_call("ITEMSETS::_CLEAR_ITEMSET", "i32->", world_itemset)

	-- Ensure player's occupied vehicle is present as a potential ram victim (never a suspect)
	if player_veh ~= nil and is_valid_handle(player_veh) and by_veh[player_veh] == nil and is_entity_alive(player_veh) then
		local ok_pos, vx, vy, vz = safe_call("ENTITY::GET_ENTITY_COORDS", "h,b->v3", player_veh, true)
		if ok_pos and is_finite_number(vx) and is_finite_number(vy) and is_finite_number(vz) then
			local ok_col, col = safe_call("ENTITY::HAS_ENTITY_COLLIDED_WITH_ANYTHING", "h->b", player_veh)
			local ok_drv, drv = safe_call("VEHICLE::GET_DRIVER_OF_VEHICLE", "h->h", player_veh)
			local info: VehInfo = {
				veh = player_veh,
				x = vx :: number,
				y = vy :: number,
				z = vz :: number,
				speed = 0.0,
				body_dmg = 0.0,
				collided = ok_col and col == true,
				driver = if ok_drv and is_valid_handle(drv) then (drv :: string) else nil,
				is_law_or_emergency = false,
				is_ambient = false,
			}
			by_veh[player_veh] = info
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
	vehs_by_id: { [string]: VehInfo }
): (boolean, boolean, string?, number)
	if not is_valid_handle(ped) or ped == player_ped or ped == partner_ped or cops_by_ped[ped] ~= nil then
		return false, false, nil, 0.0
	end
	if not is_ped_alive(ped) then
		return false, false, nil, 0.0
	end
	local ok_ip, is_ped = safe_call("ENTITY::IS_ENTITY_A_PED", "h->b", ped)
	if not ok_ip or is_ped ~= true then
		return false, false, nil, 0.0
	end
	local ok_pl, is_player = safe_call("PED::IS_PED_A_PLAYER", "h->b", ped)
	if ok_pl and is_player == true then
		return false, false, nil, 0.0
	end
	local ok_an, is_animal = safe_call("ENTITY::GET_IS_ANIMAL", "h->b", ped)
	if ok_an and is_animal == true then
		return false, false, nil, 0.0
	end
	local ok_hu, is_human = safe_call("PED::IS_PED_HUMAN", "h->b", ped)
	if ok_hu and is_human ~= true then
		return false, false, nil, 0.0
	end
	if not is_ambient_entity(ped) then
		return false, false, nil, 0.0
	end
	local ok_cop, is_cop = safe_call("PED::_IS_PED_A_COP", "h->b", ped)
	if ok_cop and is_cop == true then
		return false, false, nil, 0.0
	end
	local ok_fac, faction = safe_call("LAW::_GET_LAW_FACTION_OF_PED", "h->i32", ped)
	if ok_fac and is_finite_number(faction) and math.floor(faction :: number) ~= 0 then
		return false, false, nil, 0.0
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
					return false, false, nil, 0.0
				end
				veh_speed = vinfo.speed
			else
				if is_law_or_emergency_vehicle(vh) then
					return false, false, nil, 0.0
				end
				local ok_spd, spd = safe_call("ENTITY::GET_ENTITY_SPEED", "h->f32", vh)
				if ok_spd and is_finite_number(spd) then
					veh_speed = spd :: number
				end
			end
			veh = vh
		end
	end

	return true, ok_iv and in_veh == true, veh, veh_speed
end

local function inspect_npc(ped: string, in_veh: boolean, veh: string?, veh_speed: number): NpcInfo?
	local ok_pos, nx, ny, nz = safe_call("ENTITY::GET_ENTITY_COORDS", "h,b->v3", ped, true)
	if not ok_pos or not is_finite_number(nx) or not is_finite_number(ny) or not is_finite_number(nz) then
		return nil
	end

	local ok_aa, armed_any = safe_call("WEAPON::IS_PED_ARMED", "h,i32->b", ped, ARMED_ANY)
	local ok_al, armed_lethal = safe_call("WEAPON::IS_PED_ARMED", "h,i32->b", ped, ARMED_LETHAL)
	local ok_sh, shooting = safe_call("PED::IS_PED_SHOOTING", "h->b", ped)
	local ok_cb, in_combat = safe_call("PED::IS_PED_IN_COMBAT", "h,u64,u64->b", ped, NULL_U64, NULL_U64)
	local ok_ml, in_melee = safe_call("PED::IS_PED_IN_MELEE_COMBAT", "h->b", ped)
	local ok_ma, melee_action = safe_call("PED::IS_PED_PERFORMING_MELEE_ACTION", "h,i32,i32->b", ped, 0, 0)
	local ok_jk, jacking = safe_call("PED::IS_PED_JACKING", "h->b", ped)
	local ok_am, aiming = safe_call("PED::_IS_PED_AIMING", "h->b", ped)
	local ok_in, initiated = safe_call("PED::_DID_PED_INITIATE_COMBAT", "h->b", ped)
	local ok_fl, fleeing = safe_call("PED::IS_PED_FLEEING", "h->b", ped)
	local ok_sp, sprinting = safe_call("TASK::IS_PED_SPRINTING", "h->b", ped)
	local ok_th, threat = safe_call("PED::IS_PED_RESPONDING_TO_THREAT", "h->b", ped)
	local tracked_inc = active_incidents[ped]
	local cuffed = tracked_inc ~= nil and tracked_inc.cuffed == true
	if not cuffed then
		local ok_cf, native_cuffed = safe_call("TASK::IS_PED_CUFFED", "h->b", ped)
		cuffed = ok_cf and native_cuffed == true
	end

	local current_target: string? = nil
	if ((ok_cb and in_combat == true) or (ok_am and aiming == true) or (ok_sh and shooting == true)) and is_ped_alive(ped) then
		local ok_ct, ct = safe_call("PED::GET_CURRENT_TARGET_FOR_PED", "h->h", ped)
		if ok_ct and is_valid_handle(ct) then
			current_target = ct :: string
		end
	end

	local melee_target: string? = nil
	if ((ok_ml and in_melee == true) or (ok_ma and melee_action == true)) and is_ped_alive(ped) then
		local ok_mt, mt = safe_call("PED::GET_MELEE_TARGET_FOR_PED", "h->h", ped)
		if ok_mt and is_valid_handle(mt) then
			melee_target = mt :: string
		end
	end

	local jack_target: string? = nil
	if ok_jk and jacking == true and is_ped_alive(ped) then
		local ok_jt, jt = safe_call("PED::GET_JACK_TARGET", "h->h", ped)
		if ok_jt and is_valid_handle(jt) then
			jack_target = jt :: string
		end
	end

	return {
		ped = ped,
		x = nx :: number,
		y = ny :: number,
		z = nz :: number,
		in_veh = in_veh,
		veh = veh,
		veh_speed = veh_speed,
		armed_any = ok_aa and armed_any == true,
		armed_lethal = ok_al and armed_lethal == true,
		shooting = ok_sh and shooting == true,
		in_combat = ok_cb and in_combat == true,
		in_melee = ok_ml and in_melee == true,
		melee_action = ok_ma and melee_action == true,
		jacking = ok_jk and jacking == true,
		aiming = ok_am and aiming == true,
		initiated_combat = ok_in and initiated == true,
		fleeing = ok_fl and fleeing == true,
		sprinting = ok_sp and sprinting == true,
		responding_threat = ok_th and threat == true,
		current_target = current_target,
		melee_target = melee_target,
		jack_target = jack_target,
		cuffed = cuffed,
	}
end

local function collect_npcs(
	vol: number,
	player_ped: string,
	partner_ped: string?,
	cops_by_ped: { [string]: CopInfo },
	vehs_by_id: { [string]: VehInfo }
): ({ NpcInfo }, { [string]: NpcInfo }, { string })
	local list: { NpcInfo } = {}
	local by_ped: { [string]: NpcInfo } = {}
	local recent_dead_peds: { string } = {}

	world_itemset = ensure_itemset(world_itemset)
	if world_itemset == 0 or vol == -1 then
		return list, by_ped, recent_dead_peds
	end

	safe_call("ITEMSETS::_CLEAR_ITEMSET", "i32->", world_itemset)
	local ok_fill, found = safe_call("ENTITY::_GET_ENTITY_ALL_IN_VOLUME", "i32,i32,i32->i32", vol, world_itemset, ENTITY_TYPE_PED)
	if ok_fill and is_finite_number(found) and (found :: number) > 0 then
		local ok_sz, sz_raw = safe_call("ITEMSETS::GET_ITEMSET_SIZE", "i32->i32", world_itemset)
		local total = if ok_sz and is_finite_number(sz_raw) then math.floor(sz_raw :: number) else math.floor(found :: number)
		local limit = math.min(total, MAX_NPCS_PER_SCAN)

		for i = 0, limit - 1 do
			local ok_it, item = safe_call("ITEMSETS::GET_INDEXED_ITEM_IN_ITEMSET", "i32,i32->i32", i, world_itemset)
			if ok_it and is_finite_number(item) and (item :: number) ~= 0 then
				local ok_e, ped = safe_call("MISC::_GET_ENTITY_FROM_ITEM", "i32->h", math.floor(item :: number))
				if ok_e and is_valid_handle(ped) then
					local ph = ped :: string
					if by_ped[ph] == nil then
						local elig, in_veh, veh, veh_speed = is_eligible_suspect_ped(ph, player_ped, partner_ped, cops_by_ped, vehs_by_id)
						if elig then
							local info = inspect_npc(ph, in_veh, veh, veh_speed)
							if info ~= nil then
								by_ped[ph] = info
								table.insert(list, info)
							end
						elseif ph ~= player_ped and ph ~= partner_ped and cops_by_ped[ph] == nil then
							-- Track recently struck non-mission dead peds strictly as Tier 3 ped-strike victims (never suspects)
							local ok_ex, ex = safe_call("ENTITY::DOES_ENTITY_EXIST", "h->b", ph)
							local ok_ip, ip = safe_call("ENTITY::IS_ENTITY_A_PED", "h->b", ph)
							if ok_ex and ex == true and ok_ip and ip == true and is_ambient_entity(ph) then
								table.insert(recent_dead_peds, ph)
							end
						end
					end
				end
			end
		end
	end

	safe_call("ITEMSETS::_CLEAR_ITEMSET", "i32->", world_itemset)

	-- Ensure drivers of scanned vehicles and active incident suspects are also inspected if still alive
	for _, vinfo in vehs_by_id do
		local drv = vinfo.driver
		if drv ~= nil and by_ped[drv] == nil then
			local elig, in_veh, veh, veh_speed = is_eligible_suspect_ped(drv, player_ped, partner_ped, cops_by_ped, vehs_by_id)
			if elig then
				local info = inspect_npc(drv, in_veh, veh, veh_speed)
				if info ~= nil then
					by_ped[drv] = info
					table.insert(list, info)
				end
			end
		end
	end

	for suspect in active_incidents do
		if by_ped[suspect] == nil and is_ped_alive(suspect) then
			local elig, in_veh, veh, veh_speed = is_eligible_suspect_ped(suspect, player_ped, partner_ped, cops_by_ped, vehs_by_id)
			if elig then
				local info = inspect_npc(suspect, in_veh, veh, veh_speed)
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
local function detect_tier3_drivers(
	vehs: { VehInfo },
	vehs_by_id: { [string]: VehInfo },
	npcs: { NpcInfo },
	npcs_by_ped: { [string]: NpcInfo },
	recent_dead_peds: { string },
	player_ped: string
): { [string]: string }
	local offenders: { [string]: string } = {}

	-- 1. Ped strike check: non-mission ped (alive or just killed, or player) recently damaged by a moving ambient vehicle >= 7 m/s
	local victims: { string } = { player_ped }
	for _, npc in npcs do
		table.insert(victims, npc.ped)
	end
	for _, dead_ped in recent_dead_peds do
		table.insert(victims, dead_ped)
	end

	for _, victim in victims do
		local ok_d1, dmg1 = safe_call("ENTITY::GET_LAST_ENTITY_TO_DAMAGE_ENTITY", "h->h", victim)
		local ok_d2, dmg2 = safe_call("ENTITY::_GET_ENTITY_MOST_RECENT_DAMAGER", "h->h", victim)
		local cand_veh: string? = nil
		if ok_d1 and is_valid_handle(dmg1) and vehs_by_id[dmg1 :: string] ~= nil then
			cand_veh = dmg1 :: string
		elseif ok_d2 and is_valid_handle(dmg2) and vehs_by_id[dmg2 :: string] ~= nil then
			cand_veh = dmg2 :: string
		end

		if cand_veh ~= nil then
			local vinfo = vehs_by_id[cand_veh]
			if vinfo.is_ambient and not vinfo.is_law_or_emergency and vinfo.driver ~= nil and npcs_by_ped[vinfo.driver] ~= nil then
				local prev = vehicle_samples[cand_veh]
				local peak_speed = if prev ~= nil and prev.speed > vinfo.speed then prev.speed else vinfo.speed
				if peak_speed >= TIER3_PED_STRIKE_MIN_SPEED_MPS then
					local ok_rec, recent = safe_call(
						"ENTITY::_HAS_ENTITY_BEEN_DAMAGED_BY_ENTITY_RECENTLY",
						"h,h,i32,f32->b",
						victim,
						cand_veh,
						0,
						RECENT_DAMAGE_WINDOW_SEC
					)
					if (ok_rec and recent == true) or vinfo.collided then
						offenders[vinfo.driver] = "ped_strike"
					end
				end
			end
		end
	end

	-- 2. Hard ram against an occupied vehicle (including player's car; never gentle traffic taps)
	for _, vinfo in vehs do
		local prev = vehicle_samples[vinfo.veh]
		if
			prev ~= nil
			and vinfo.is_ambient
			and not vinfo.is_law_or_emergency
			and vinfo.driver ~= nil
			and npcs_by_ped[vinfo.driver] ~= nil
			and offenders[vinfo.driver] == nil
		then
			local speed_drop = prev.speed - vinfo.speed
			local dmg_delta = vinfo.body_dmg - prev.body_dmg
			if
				prev.speed >= TIER3_RAM_PREV_SPEED_MPS
				and speed_drop >= TIER3_RAM_SPEED_DROP_MPS
				and dmg_delta > TIER3_RAM_BODY_DMG_DELTA
			then
				local hit_occupied = false
				for _, other in vehs do
					if other.veh ~= vinfo.veh and other.driver ~= nil then
						local d = dist_3d(vinfo.x, vinfo.y, vinfo.z, other.x, other.y, other.z)
						if d <= TIER3_RAM_VICTIM_RADIUS_M then
							local ok_od, od = safe_call("ENTITY::GET_LAST_ENTITY_TO_DAMAGE_ENTITY", "h->h", other.veh)
							local ok_or, orec = safe_call(
								"ENTITY::_HAS_ENTITY_BEEN_DAMAGED_BY_ENTITY_RECENTLY",
								"h,h,i32,f32->b",
								other.veh,
								vinfo.veh,
								0,
								RECENT_DAMAGE_WINDOW_SEC
							)
							if (ok_od and od == vinfo.veh) or (ok_or and orec == true) or (vinfo.collided and other.collided) then
								hit_occupied = true
								break
							end
						end
					end
				end
				if hit_occupied then
					offenders[vinfo.driver] = "hard_ram"
				end
			end
		end
	end

	-- Update vehicle samples for next scan & prune stale entries
	for _, vinfo in vehs do
		vehicle_samples[vinfo.veh] = {
			speed = vinfo.speed,
			body_dmg = vinfo.body_dmg,
			seen_sec = elapsed_sec,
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

	return offenders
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
				0,
				RECENT_DAMAGE_WINDOW_SEC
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
	player_ped: string
): (number, string, number)
	if npc.cuffed then
		return 0, "", 0
	end

	-- Tier 3: Hard hit-and-run or vehicular assault
	if tier3_reason ~= nil then
		return 3, tier3_reason, 300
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

-- ============================================================================
-- Cop Task Dispatchers
-- ============================================================================
local function find_available_cops(
	cops: { CopInfo },
	npc: NpcInfo,
	tier: number,
	max_needed: number,
	prefer_cruiser: boolean
): { { cop: CopInfo, dist: number } }
	local scored: { { cop: CopInfo, dist: number, sort_key: number } } = {}

	for _, cop in cops do
		if not cop.busy_with_player and not cop.busy_other and cop_to_suspect[cop.ped] == nil then
			if not is_allied_to_cop(cop.ped, npc.ped) then
				local d = dist_3d(cop.x, cop.y, cop.z, npc.x, npc.y, npc.z)
				local detected = false
				if tier == 3 then
					detected = d <= TIER3_MAX_DIST_M and can_cop_see(cop, npc, d, TIER3_MAX_DIST_M)
				elseif tier == 2 then
					detected = can_cop_detect_tier2(cop, npc, d)
				else
					detected = d <= TIER1_MAX_DIST_M and can_cop_see(cop, npc, d, TIER1_MAX_DIST_M)
				end

				if detected then
					local bonus = 0.0
					if prefer_cruiser then
						if cop.is_cruiser and cop.is_driver then
							bonus = -1000.0
						else
							-- For Tier 3 pursuit, only assign cruiser drivers when suspect is moving fast
							if npc.in_veh and npc.veh_speed >= TIER3_PED_STRIKE_MIN_SPEED_MPS then
								bonus = 9999.0
							end
						end
					end
					if bonus < 9000.0 then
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
			if is_entity_alive(cop.veh) then
				safe_call("TASK::TASK_EVERYONE_LEAVE_VEHICLE", "h,b->", cop.veh, false)
			end
			assign.dismounted = true
			assign.last_task_sec = elapsed_sec
			return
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
	cops: { CopInfo }
): boolean
	if active_incident_count >= MAX_ACTIVE_INCIDENTS then
		return false
	end
	local max_cops = if tier == 2 then TIER2_MAX_COPS elseif tier == 3 then 1 else TIER1_MAX_COPS
	local chosen = find_available_cops(cops, npc, tier, max_cops, tier == 3)
	if #chosen == 0 then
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
	log_info(
		string.format(
			"started Tier %d (%s, cops=%d, compliant=%s, state=%s)",
			tier,
			reason,
			#chosen,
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
	cops: { CopInfo },
	cops_by_ped: { [string]: CopInfo },
	npcs_by_ped: { [string]: NpcInfo }
)
	local to_release: { { suspect: string, reason: string } } = {}

	for suspect, inc in active_incidents do
		local npc = npcs_by_ped[suspect]
		if npc == nil or not is_ped_alive(suspect) then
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
				if cinfo == nil or cinfo.busy_with_player or not is_ped_alive(cop_h) then
					table.insert(stale_cops, {
						cop = cop_h,
						busy_with_player = cinfo ~= nil and cinfo.busy_with_player == true,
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
					-- Pull up to TIER2_MAX_COPS if additional idle cops arrive
					if active_cop_count < TIER2_MAX_COPS then
						local extras = find_available_cops(cops, npc, 2, TIER2_MAX_COPS - active_cop_count, false)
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
								if cinfo.in_veh and cinfo.veh ~= nil and not assign.dismounted then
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
		release_incident(item.suspect, item.reason, true)
	end
end

-- ============================================================================
-- Tier 0: Equal Gaze & Scrutiny (Idle On-Foot Cops Watch Suspicious NPCs)
-- ============================================================================
local function run_tier0_gaze(cops: { CopInfo }, npcs: { NpcInfo })
	for _, cop in cops do
		if not cop.in_veh and not cop.busy_with_player and not cop.busy_other and cop_to_suspect[cop.ped] == nil then
			local ready_at = gaze_cooldowns[cop.ped]
			if ready_at == nil or elapsed_sec >= ready_at then
				local best_npc: NpcInfo? = nil
				local best_dist = TIER0_MAX_DIST_M + 1.0

				for _, npc in npcs do
					local suspicious = npc.armed_any or npc.in_melee or npc.in_combat or npc.fleeing or npc.responding_threat
					if suspicious and not npc.cuffed and not is_allied_to_cop(cop.ped, npc.ped) then
						local d = dist_3d(cop.x, cop.y, cop.z, npc.x, npc.y, npc.z)
						if d < best_dist and can_cop_see(cop, npc, d, TIER0_MAX_DIST_M) then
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
		end
	end

	local cops, cops_by_ped = collect_cops(px :: number, py :: number, pz :: number, player_ped, partner_ped, player_wanted)
	if #cops == 0 then
		if active_incident_count > 0 then
			update_active_incidents(px :: number, py :: number, pz :: number, cops, cops_by_ped, {})
		end
		return
	end

	local vol = ensure_scan_volume(px :: number, py :: number, pz :: number)
	if vol == -1 then
		return
	end

	local vehs, vehs_by_id = collect_vehicles(vol, player_veh)
	local npcs, npcs_by_ped, recent_dead_peds = collect_npcs(vol, player_ped, partner_ped, cops_by_ped, vehs_by_id)

	-- 1. Maintain & escalate/release active incidents first
	if active_incident_count > 0 then
		update_active_incidents(px :: number, py :: number, pz :: number, cops, cops_by_ped, npcs_by_ped)
	end

	-- 2. Classify new offending ambient NPCs (Tier 3 / Tier 2 / Tier 1)
	if active_incident_count < MAX_ACTIVE_INCIDENTS and #npcs > 0 then
		local tier3_drivers = detect_tier3_drivers(vehs, vehs_by_id, npcs, npcs_by_ped, recent_dead_peds, player_ped)
		local player_attackers = detect_recent_player_attackers(player_ped, npcs_by_ped)

		local candidates: { Candidate } = {}
		for _, npc in npcs do
			if active_incidents[npc.ped] == nil then
				local cd = suspect_cooldowns[npc.ped]
				if cd == nil or elapsed_sec >= cd then
					local tier, reason, prio = classify_offense(npc, tier3_drivers[npc.ped], player_attackers[npc.ped] == true, player_ped)
					if tier > 0 then
						table.insert(candidates, {
							npc = npc,
							tier = tier,
							reason = reason,
							priority = prio,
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
			if active_incident_count >= MAX_ACTIVE_INCIDENTS then
				break
			end
			start_incident(cand.npc, cand.tier, cand.reason, cops)
		end
	else
		-- Still keep rolling vehicle samples fresh even when at max incidents
		detect_tier3_drivers(vehs, vehs_by_id, npcs, npcs_by_ped, recent_dead_peds, player_ped)
	end

	-- 3. Tier 0 equal gaze & scrutiny for remaining idle on-foot cops
	if #npcs > 0 then
		run_tier0_gaze(cops, npcs)
	end
end

local function tick(dt: number)
	local step_dt = if is_finite_number(dt) and dt > 0.0 then math.min(dt, 0.25) else (1.0 / 60.0)
	elapsed_sec += step_dt

	-- 1. Strict safety gates FIRST: loading screen, player switch, cutscene, story mission / mission inventory
	local ok_load, loading = safe_call("DLC::GET_IS_LOADING_SCREEN_ACTIVE", "->b")
	if not ok_load or loading == true then
		teardown_all("loading", false, false)
		tracked_player_ped = nil
		next_scan_sec = 0.0
		return
	end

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
		"loaded (equal policing Tier 0-3 active; scan=%.2fs, radius=%.0fm, caps=%d/%d/%d, max_incidents=%d, timeout=%.0fs)",
		SCAN_INTERVAL_SEC,
		SCAN_RADIUS_M,
		MAX_COPS_PER_SCAN,
		MAX_NPCS_PER_SCAN,
		MAX_VEHS_PER_SCAN,
		MAX_ACTIVE_INCIDENTS,
		INCIDENT_TIMEOUT_SEC
	)
)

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
	log_info("unloaded (reason=" .. tostring(reason) .. ")")
end)
