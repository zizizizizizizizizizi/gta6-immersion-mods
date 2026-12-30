-- calm_drivers.luau
-- Reduces ambient civilian driver road rage, aggressive driving, and bump/horn escalation
-- without touching cops, law/EMS/fire vehicles, fleeing suspects, missions, hostile/gang peds, or active combat.
-- Target: GTA VI 1.0.2.1 on VISE v0.5.2 (100% runtime-only, save-safe, no hotkeys, no overlay).
--
-- Verified 1.0.2.1 native ABI signatures (from VISE profiles/natives.1.0.2.1.json & binary RE):
--   PLAYER::GET_PLAYER_INDEX                   ->i32
--   PLAYER::IS_PLAYER_PLAYING                  i32->b
--   PLAYER::PLAYER_PED_ID                      ->h
--   DLC::GET_IS_LOADING_SCREEN_ACTIVE          ->b
--   STREAMING::IS_PLAYER_SWITCH_IN_PROGRESS    ->b
--   ANIMSCENE::_IS_CUTSCENE_PLAYING            ->b
--   INVENTORY::_HAS_PLAYER_GOT_MISSION_INVENTORY ->b
--   ENTITY::DOES_ENTITY_EXIST                  h->b
--   ENTITY::IS_ENTITY_A_VEHICLE                h->b
--   ENTITY::IS_ENTITY_A_PED                    h->b
--   ENTITY::IS_ENTITY_DEAD                     h->b
--   ENTITY::IS_ENTITY_A_MISSION_ENTITY         h->b
--   ENTITY::GET_ENTITY_POPULATION_TYPE         h->i32         (<=6 ambient/random; >=7 mission/scripted — 1.0.2.1 LUT 0x06536C64)
--   ENTITY::GET_ENTITY_COORDS                  h,b->v3
--   ENTITY::_GET_ENTITY_ALL_IN_VOLUME          i32,i32,i32->i32  (volume, itemSet, entityType: 1=ped, 2=veh, 3=obj)
--   VOLUME::_CREATE_VOLUME_BY_HASH             u32,v3,v3,v3->i32 (0xE63A0D71 = joaat("volSphere"))
--   VOLUME::SET_VOLUME_COORDS                  i32,v3->b
--   VOLUME::DOES_VOLUME_EXIST                  i32->b
--   VOLUME::DELETE_VOLUME                      i32->
--   ITEMSETS::CREATE_ITEMSET                   b->i32
--   ITEMSETS::IS_ITEMSET_VALID                 i32->b
--   ITEMSETS::_CLEAR_ITEMSET                   i32->
--   ITEMSETS::GET_ITEMSET_SIZE                 i32->i32
--   ITEMSETS::GET_INDEXED_ITEM_IN_ITEMSET      i32,i32->i32   (index, itemSet -> itemHandle)
--   ITEMSETS::DESTROY_ITEMSET                  i32->
--   MISC::_GET_ENTITY_FROM_ITEM                i32->h
--   VEHICLE::GET_DRIVER_OF_VEHICLE             h->h
--   VEHICLE::_IS_LAW_ENFORCEMENT_VEHICLE       h->b
--   VEHICLE::GET_VEHICLE_CLASS                 h->i32         (18 = Emergency: EMS/Fire/Police)
--   VEHICLE::IS_VEHICLE_SIREN_ON               h->b
--   LAW::_GET_LAW_FACTION_OF_PED               h->i32
--   PED::_IS_PED_A_COP                         h->b
--   PED::IS_PED_IN_ANY_VEHICLE                 h,b,b,b->b
--   PED::GET_VEHICLE_PED_IS_USING              h,b->h
--   PED::IS_PED_IN_COMBAT                      h,u64,u64->b   (ped, 0, 0 -> in combat with any target)
--   PED::IS_PED_RESPONDING_TO_THREAT           h->b
--   PED::IS_PED_FLEEING                        h->b
--   PED::IS_PED_SHOOTING                       h->b
--   PED::IS_PED_JACKING                        h->b
--   TASK::IS_PED_CUFFED                        h->b
--   PED::GET_RELATIONSHIP_BETWEEN_PEDS         h,h->i32       (4 = Dislike, 5 = Hate)
--   PED::SET_DRIVER_AGGRESSIVENESS             h,f32->        (ped, [0.0..1.0]; CPedIntelligence+0x0B14)
--   PED::_SET_MODIFIER_FOR_DRIVER_RECKLESSNESS h,f32->        (ped, [0.0..1.0]; clamps internally)
--   PED::SET_DRIVER_RACING_MODIFIER            h,f32->        (ped, [0.0..1.0]; CPedIntelligence+0x0B1C)
--   PED::SET_PED_ALERTNESS                     h,i32->        (ped, 0 = NotAlert)

-- ============================================================================
-- Configuration (tune any knob below and hot-reload or restart)
-- ============================================================================
local DRIVER_AGGRESSIVENESS = 0.15            -- [0.0 .. 1.0] Ambient civilian driver aggressiveness (lower = calmer)
local DRIVER_RECKLESSNESS = 0.15              -- [0.0 .. 1.0] Ambient civilian driver recklessness modifier
local DRIVER_RACING_MODIFIER = 0.05           -- [0.0 .. 1.0] Ambient civilian racing/tailgating impulse
local CALM_DRIVER_ALERTNESS = true            -- Lower unalerted civilian driver alertness to NotAlert (0)
local SKIP_DURING_MISSION_INVENTORY = true    -- Step aside completely while mission inventory is active

local SCAN_INTERVAL_SEC = 0.53                -- Seconds between nearby ambient vehicle scans (prime-staggered vs fair_cops 0.25s)
local SCAN_RADIUS = 75.0                      -- Sphere volume size around player for scanning ambient vehicles
local MAX_VEHICLES_PER_SCAN = 24              -- Max occupied vehicles inspected per scan (bounded per-tick work)
local MAX_VEH_ITEMS_PER_SCAN = 160            -- Scan past empty parked cars (spatial query returns parked cars first)
local MAX_NEW_DRIVERS_PER_SCAN = 12           -- Max newly calmed drivers per scan
local MAX_TRACKED_DRIVERS = 160               -- Cap tracked driver handles to bound memory

local ERROR_LOG_COOLDOWN_SEC = 10.0           -- Rate-limit native error logs so vise.log never floods

-- Verified 1.0.2.1 constants
local VOL_SPHERE_HASH = 0xE63A0D71            -- joaat("volSphere")
local ENTITY_TYPE_VEHICLE = 2                 -- ENTITY::_GET_ENTITY_ALL_IN_VOLUME vehicle bucket
local POP_TYPE_MAX_AMBIENT = 6                -- Binary-verified 1.0.2.1 (0x03C2FD10 LUT 0x06536C64): <=6 ambient/random; >=7 mission/scripted
local VEH_CLASS_EMERGENCY = 18                -- Emergency vehicles (Police, EMS/Ambulance, Fire Truck)
local REL_DISLIKE = 4
local REL_HATE = 5
local NULL_U64 = "0x0000000000000000"
local ZERO_HANDLE = string.rep("\0", 16)

-- ============================================================================
-- Runtime state (ephemeral; never written to save files)
-- ============================================================================
local elapsed_sec = 0.0
local next_error_log_sec = 0.0
local next_scan_sec = 0.0

local tracked_ped: string? = nil
local scan_volume: number = -1
local scan_itemset: number = 0
local calmed_drivers: { [string]: boolean } = {}
local calmed_driver_count = 0

local function clamp(value: number, lo: number, hi: number): number
	if value < lo then
		return lo
	end
	if value > hi then
		return hi
	end
	return value
end

local function is_finite_number(value: any): boolean
	return type(value) == "number" and value == value and value ~= math.huge and value ~= -math.huge
end

local function is_valid_handle(handle: any): boolean
	if type(handle) ~= "string" or #handle == 0 then
		return false
	end
	if vise.native and vise.native.handle_valid then
		local ok, valid = pcall(vise.native.handle_valid, handle)
		return ok and valid == true
	end
	return #handle == 16 and handle ~= ZERO_HANDLE
end

local function warn_throttled(context: string, err: any)
	if elapsed_sec < next_error_log_sec then
		return
	end
	next_error_log_sec = elapsed_sec + ERROR_LOG_COOLDOWN_SEC
	vise.log("[calm_drivers] warn: " .. context .. ": " .. tostring(err))
end

local function safe_call(native_name: string, sig: string, ...: any): (boolean, any, any, any)
	local ok, r1, r2, r3 = pcall(vise.native.call, native_name, sig, ...)
	if not ok then
		warn_throttled(native_name, r1)
		return false, nil, nil, nil
	end
	return true, r1, r2, r3
end

local function is_mission_active(): boolean
	if vise and vise.story and type(vise.story.is_mission_active) == "function" then
		local ok_st, st_active = pcall(vise.story.is_mission_active)
		if ok_st and st_active == true then
			return true
		end
	end
	local ok_mis, in_mission_inv = safe_call("INVENTORY::_HAS_PLAYER_GOT_MISSION_INVENTORY", "->b")
	if not ok_mis or in_mission_inv == true then
		return true
	end
	return false
end

local function clear_transient_state()
	tracked_ped = nil
	calmed_drivers = {}
	calmed_driver_count = 0
	next_scan_sec = 0.0
	scan_volume = -1
	scan_itemset = 0
end

local function cleanup_resources()
	if scan_volume ~= -1 and scan_volume ~= 0 then
		local ok_v, exists = safe_call("VOLUME::DOES_VOLUME_EXIST", "i32->b", scan_volume)
		if ok_v and exists then
			safe_call("VOLUME::DELETE_VOLUME", "i32->", scan_volume)
		end
	end
	scan_volume = -1

	if scan_itemset ~= 0 and scan_itemset ~= -1 then
		local ok_s, valid = safe_call("ITEMSETS::IS_ITEMSET_VALID", "i32->b", scan_itemset)
		if ok_s and valid then
			safe_call("ITEMSETS::DESTROY_ITEMSET", "i32->", scan_itemset)
		end
	end
	scan_itemset = 0
	tracked_ped = nil
	calmed_drivers = {}
	calmed_driver_count = 0
	next_scan_sec = 0.0
end

local function ensure_scan_volume(px: number, py: number, pz: number): number
	if scan_volume ~= -1 and scan_volume ~= 0 then
		local ok_ex, exists = safe_call("VOLUME::DOES_VOLUME_EXIST", "i32->b", scan_volume)
		if ok_ex and exists then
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
		SCAN_RADIUS,
		SCAN_RADIUS,
		SCAN_RADIUS
	)
	if ok_new and is_finite_number(vol) and (vol :: number) ~= -1 and (vol :: number) ~= 0 then
		scan_volume = vol :: number
		return scan_volume
	end
	return -1
end

local function ensure_scan_itemset(): number
	if scan_itemset ~= 0 and scan_itemset ~= -1 then
		local ok_valid, valid = safe_call("ITEMSETS::IS_ITEMSET_VALID", "i32->b", scan_itemset)
		if ok_valid and valid then
			return scan_itemset
		end
		scan_itemset = 0
	end

	local ok_new, new_set = safe_call("ITEMSETS::CREATE_ITEMSET", "b->i32", true)
	if ok_new and is_finite_number(new_set) and (new_set :: number) ~= 0 and (new_set :: number) ~= -1 then
		scan_itemset = new_set :: number
		return scan_itemset
	end
	return 0
end

local function prune_calmed_drivers()
	local stale: { string } = {}
	for drv in calmed_drivers do
		local ok_ex, exists = safe_call("ENTITY::DOES_ENTITY_EXIST", "h->b", drv)
		if not ok_ex or not exists then
			table.insert(stale, drv)
		else
			local ok_dead, dead = safe_call("ENTITY::IS_ENTITY_DEAD", "h->b", drv)
			if ok_dead and dead then
				table.insert(stale, drv)
			end
		end
	end
	for _, drv in stale do
		if calmed_drivers[drv] then
			calmed_drivers[drv] = nil
			calmed_driver_count -= 1
		end
	end
	if calmed_driver_count < 0 then
		calmed_driver_count = 0
	end
end

local function is_ambient_entity(entity: string): boolean
	local ok_mis, is_mission = safe_call("ENTITY::IS_ENTITY_A_MISSION_ENTITY", "h->b", entity)
	if not ok_mis or is_mission then
		return false
	end
	local ok_pop, pop_type = safe_call("ENTITY::GET_ENTITY_POPULATION_TYPE", "h->i32", entity)
	if not ok_pop or not is_finite_number(pop_type) or (pop_type :: number) > POP_TYPE_MAX_AMBIENT then
		return false
	end
	return true
end

local function try_calm_driver(driver: string, player_ped: string): boolean
	if not is_valid_handle(driver) or driver == player_ped or calmed_drivers[driver] then
		return false
	end

	local ok_ex, exists = safe_call("ENTITY::DOES_ENTITY_EXIST", "h->b", driver)
	if not ok_ex or not exists then
		return false
	end

	local ok_is_ped, is_ped = safe_call("ENTITY::IS_ENTITY_A_PED", "h->b", driver)
	if not ok_is_ped or not is_ped then
		return false
	end

	local ok_dead, dead = safe_call("ENTITY::IS_ENTITY_DEAD", "h->b", driver)
	if ok_dead and dead then
		return false
	end

	if not is_ambient_entity(driver) then
		return false
	end

	local ok_cop, is_cop = safe_call("PED::_IS_PED_A_COP", "h->b", driver)
	if ok_cop and is_cop then
		return false
	end

	local ok_fac, faction = safe_call("LAW::_GET_LAW_FACTION_OF_PED", "h->i32", driver)
	if ok_fac and is_finite_number(faction) and math.floor(faction :: number) ~= 0 then
		return false
	end

	local ok_combat, in_combat = safe_call("PED::IS_PED_IN_COMBAT", "h,u64,u64->b", driver, NULL_U64, NULL_U64)
	if ok_combat and in_combat then
		return false
	end

	local ok_threat, responding = safe_call("PED::IS_PED_RESPONDING_TO_THREAT", "h->b", driver)
	if ok_threat and responding then
		return false
	end

	local ok_flee, fleeing = safe_call("PED::IS_PED_FLEEING", "h->b", driver)
	if ok_flee and fleeing then
		return false
	end

	local ok_shoot, shooting = safe_call("PED::IS_PED_SHOOTING", "h->b", driver)
	if ok_shoot and shooting then
		return false
	end

	local ok_jack, jacking = safe_call("PED::IS_PED_JACKING", "h->b", driver)
	if ok_jack and jacking then
		return false
	end

	local ok_cuff, cuffed = safe_call("TASK::IS_PED_CUFFED", "h->b", driver)
	if ok_cuff and cuffed then
		return false
	end

	local ok_rel, rel = safe_call("PED::GET_RELATIONSHIP_BETWEEN_PEDS", "h,h->i32", driver, player_ped)
	if ok_rel and is_finite_number(rel) then
		local r = rel :: number
		if r == REL_DISLIKE or r == REL_HATE then
			return false
		end
	end

	local aggr = clamp(DRIVER_AGGRESSIVENESS, 0.0, 1.0)
	local reck = clamp(DRIVER_RECKLESSNESS, 0.0, 1.0)
	local race = clamp(DRIVER_RACING_MODIFIER, 0.0, 1.0)

	local ok_a = safe_call("PED::SET_DRIVER_AGGRESSIVENESS", "h,f32->", driver, aggr)
	safe_call("PED::_SET_MODIFIER_FOR_DRIVER_RECKLESSNESS", "h,f32->", driver, reck)
	safe_call("PED::SET_DRIVER_RACING_MODIFIER", "h,f32->", driver, race)
	if CALM_DRIVER_ALERTNESS then
		safe_call("PED::SET_PED_ALERTNESS", "h,i32->", driver, 0)
	end

	if ok_a then
		calmed_drivers[driver] = true
		calmed_driver_count += 1
		return true
	end
	return false
end

local function is_emergency_or_law_vehicle(veh: string): boolean
	local ok_law, is_law_veh = safe_call("VEHICLE::_IS_LAW_ENFORCEMENT_VEHICLE", "h->b", veh)
	if ok_law and is_law_veh then
		return true
	end
	local ok_cls, vclass = safe_call("VEHICLE::GET_VEHICLE_CLASS", "h->i32", veh)
	if ok_cls and is_finite_number(vclass) and math.floor(vclass :: number) == VEH_CLASS_EMERGENCY then
		return true
	end
	local ok_siren, siren_on = safe_call("VEHICLE::IS_VEHICLE_SIREN_ON", "h->b", veh)
	if ok_siren and siren_on then
		return true
	end
	return false
end

local function scan_nearby_drivers(player_ped: string, player_veh: string?)
	if elapsed_sec < next_scan_sec then
		return
	end
	next_scan_sec = elapsed_sec + SCAN_INTERVAL_SEC

	if calmed_driver_count >= MAX_TRACKED_DRIVERS then
		prune_calmed_drivers()
		if calmed_driver_count >= MAX_TRACKED_DRIVERS then
			return
		end
	end

	local ok_pos, px, py, pz = safe_call("ENTITY::GET_ENTITY_COORDS", "h,b->v3", player_ped, true)
	if not ok_pos or not is_finite_number(px) or not is_finite_number(py) or not is_finite_number(pz) then
		return
	end

	local vol = ensure_scan_volume(px :: number, py :: number, pz :: number)
	if vol == -1 then
		return
	end

	local itemset = ensure_scan_itemset()
	if itemset == 0 then
		return
	end

	safe_call("ITEMSETS::_CLEAR_ITEMSET", "i32->", itemset)
	local ok_fill, found = safe_call("ENTITY::_GET_ENTITY_ALL_IN_VOLUME", "i32,i32,i32->i32", vol, itemset, ENTITY_TYPE_VEHICLE)
	if ok_fill and is_finite_number(found) and (found :: number) > 0 then
		local ok_sz, sz = safe_call("ITEMSETS::GET_ITEMSET_SIZE", "i32->i32", itemset)
		local total = if ok_sz and is_finite_number(sz) then math.floor(sz :: number) else math.floor(found :: number)
		local raw_limit = math.min(total, MAX_VEH_ITEMS_PER_SCAN)
		local inspected_occupied = 0
		local calmed_this_scan = 0

		for i = 0, raw_limit - 1 do
			if
				inspected_occupied >= MAX_VEHICLES_PER_SCAN
				or calmed_this_scan >= MAX_NEW_DRIVERS_PER_SCAN
				or calmed_driver_count >= MAX_TRACKED_DRIVERS
			then
				break
			end
			local ok_item, item = safe_call("ITEMSETS::GET_INDEXED_ITEM_IN_ITEMSET", "i32,i32->i32", i, itemset)
			if ok_item and is_finite_number(item) and (item :: number) ~= 0 then
				local ok_ent, veh = safe_call("MISC::_GET_ENTITY_FROM_ITEM", "i32->h", math.floor(item :: number))
				if ok_ent and is_valid_handle(veh) and veh ~= player_veh then
					local ok_is_veh, is_veh = safe_call("ENTITY::IS_ENTITY_A_VEHICLE", "h->b", veh)
					if ok_is_veh and is_veh then
						-- Spatial query returns parked empty cars first; skip empty/already-calmed cars
						-- cheaply so occupied driving vehicles at higher indices are never starved out.
						local ok_drv, driver = safe_call("VEHICLE::GET_DRIVER_OF_VEHICLE", "h->h", veh)
						if ok_drv and is_valid_handle(driver) and driver ~= player_ped and not calmed_drivers[driver] then
							inspected_occupied += 1
							local ok_ex, exists = safe_call("ENTITY::DOES_ENTITY_EXIST", "h->b", veh)
							if ok_ex and exists and is_ambient_entity(veh) and not is_emergency_or_law_vehicle(veh) then
								if try_calm_driver(driver, player_ped) then
									calmed_this_scan += 1
								end
							end
						end
					end
				end
			end
		end
	end

	safe_call("ITEMSETS::_CLEAR_ITEMSET", "i32->", itemset)
end

local function tick(dt: number)
	local step_dt = if is_finite_number(dt) and dt > 0.0 then math.min(dt, 0.25) else (1.0 / 60.0)

	-- 1. Skip loading screens, player switches, cutscenes, and inactive gameplay states (fail-closed).
	local ok_load, loading = safe_call("DLC::GET_IS_LOADING_SCREEN_ACTIVE", "->b")
	if not ok_load or loading then
		clear_transient_state()
		return
	end

	-- Pause Menu / Photo Mode gate: freeze elapsed_sec and stop background scans while paused.
	local ok_pf, pause_flags = safe_call("MISC::_GET_PAUSE_STATE_FLAGS", "->u32")
	if ok_pf and is_finite_number(pause_flags) and math.floor(pause_flags :: number) ~= 0 then
		return
	end

	elapsed_sec += step_dt

	local ok_sw, switching = safe_call("STREAMING::IS_PLAYER_SWITCH_IN_PROGRESS", "->b")
	if ok_sw and switching then
		cleanup_resources()
		return
	end

	local ok_cut, in_cutscene = safe_call("ANIMSCENE::_IS_CUTSCENE_PLAYING", "->b")
	if not ok_cut or in_cutscene then
		cleanup_resources()
		return
	end

	local ok_idx, player_idx = safe_call("PLAYER::GET_PLAYER_INDEX", "->i32")
	if not ok_idx or not is_finite_number(player_idx) then
		cleanup_resources()
		return
	end

	local ok_playing, is_playing = safe_call("PLAYER::IS_PLAYER_PLAYING", "i32->b", player_idx)
	if not ok_playing or not is_playing then
		cleanup_resources()
		return
	end

	-- 2. Resolve player ped and confirm living entity validity.
	local ok_ped, ped = safe_call("PLAYER::PLAYER_PED_ID", "->h")
	if not ok_ped or not is_valid_handle(ped) then
		cleanup_resources()
		return
	end

	local ok_exists, ped_exists = safe_call("ENTITY::DOES_ENTITY_EXIST", "h->b", ped)
	if not ok_exists or not ped_exists then
		cleanup_resources()
		return
	end

	local ok_dead, ped_dead = safe_call("ENTITY::IS_ENTITY_DEAD", "h->b", ped)
	if not ok_dead or ped_dead then
		cleanup_resources()
		return
	end

	-- Reset cached driver set cleanly on protagonist switch / respawn.
	if tracked_ped ~= ped then
		calmed_drivers = {}
		calmed_driver_count = 0
		next_scan_sec = 0.0
		tracked_ped = ped
	end

	-- 3. Mission-safe guard: step aside cleanly during story missions & mission inventory.
	if SKIP_DURING_MISSION_INVENTORY and is_mission_active() then
		cleanup_resources()
		return
	end

	-- 4. Resolve player's current vehicle so we never touch it (do NOT call global
	--    EVENT::SUPPRESS_AGITATION_EVENTS_NEXT_FRAME, which mutes NPC road-rage for fair_cops).
	local ok_in_veh, in_veh = safe_call("PED::IS_PED_IN_ANY_VEHICLE", "h,b,b,b->b", ped, false, false, false)
	local player_veh: string? = nil
	if ok_in_veh and in_veh then
		local ok_pv, pv = safe_call("PED::GET_VEHICLE_PED_IS_USING", "h,b->h", ped, false)
		if ok_pv and is_valid_handle(pv) then
			player_veh = pv
		end
	end

	-- 5. Periodically scan nearby ambient vehicles and calm their civilian drivers.
	scan_nearby_drivers(ped, player_veh)
end

vise.log(
	string.format(
		"[calm_drivers] loaded (aggr=%.2f, reck=%.2f, race=%.2f, alertness=%s, radius=%.0fm, scan=%.2fs, mission_safe=%s)",
		DRIVER_AGGRESSIVENESS,
		DRIVER_RECKLESSNESS,
		DRIVER_RACING_MODIFIER,
		tostring(CALM_DRIVER_ALERTNESS),
		SCAN_RADIUS,
		SCAN_INTERVAL_SEC,
		tostring(SKIP_DURING_MISSION_INVENTORY)
	)
)

vise.on_tick(function(dt: number)
	local ok, err = pcall(tick, dt)
	if not ok then
		warn_throttled("tick", err)
	end
end)

vise.on_unload(function(reason: string)
	if reason ~= "shutdown" then
		pcall(cleanup_resources)
	else
		clear_transient_state()
	end
	vise.log("[calm_drivers] unloaded (reason=" .. tostring(reason) .. ")")
end)
