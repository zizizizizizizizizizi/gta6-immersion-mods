-- unlock_bathrooms.luau -- Unlocks gender-gated gym & venue bathroom doors for Jason & Lucia
-- Runtime-only VISE Luau mod (no save-file writes, no hotkeys, fail-closed mission/safehouse exclusions).
--
-- Scope & safety design (verified against GTA VI 1.0.2.1 door internals):
-- - Uses verified 1.0.2.1 OBJECT door natives: _IS_PROP_A_DOOR, _GET_DOOR_FROM_ENTITY,
--   _IS_LOCKED_DOOR, _SET_DOOR_LOCK_STATE, _SET_DOOR_ACCESS_TYPE, _SET_DOOR_ACCESS_GROUP,
--   and restores original metadata via _RESET_DOOR_ACCESS_TYPE / _RESET_DOOR_ACCESS_GROUP.
-- - Binary-verified door access table (0x01E27953 / 0x01E27983 / 0x012B5BB0 / 0x0173CA00):
--   passing 0 to _SET_DOOR_ACCESS_TYPE(dh, 0) & _SET_DOOR_ACCESS_GROUP(dh, 0, 0) selects
--   index 0 (nullptr = unrestricted access), whereas _RESET_DOOR_ACCESS_* restores default
--   gender/group metadata (used strictly on restore/unload/mission).
-- - Strictly excludes mission entities, mission inventory/story missions, cutscenes, player
--   switches, vehicles, loading screens, and private/safehouse/motel doors.
-- - Qualifies a door ONLY when it matches a confirmed public gender-door archetype
--   (prop_am_door_toilet_men_01b_r / prop_am_door_toilet_women_01b_r), OR the DOOR's own room
--   (GET_ROOM_KEY_FROM_ENTITY(door.ent)) is in KNOWN_PUBLIC_BATHROOM_ROOMS, OR it is a secondary
--   bathroom door archetype adjacent to public gym/locker/communal-shower fixtures (never generic
--   soap/towel clutter alone).
-- - Tracks each unlocked door's original _IS_LOCKED_DOOR state so restore resets access metadata
--   and only re-locks doors that were actually locked originally.

local LOG_PREFIX = "[unlock_bathrooms] "

local VOL_SPHERE_HASH = 0xE63A0D71 -- joaat("volSphere")
local ENTITY_TYPE_OBJECT = 3 -- verified GTA VI ENTITY::_GET_ENTITY_ALL_IN_VOLUME object filter

local SCAN_INTERVAL_SEC = 0.41
local SCAN_RADIUS_M = 12.0
local CLUTTER_RADIUS_M = 8.0
local MAX_SCAN_ITEMS = 96
local ERROR_LOG_COOLDOWN_SEC = 10.0

local NULL_U64 = "0x0000000000000000"
local ZERO_HANDLE = string.rep("\0", 16)

-- Confirmed public/gendered restroom door archetypes (MM3-64 from 1.0.2.1 prop catalog).
local PUBLIC_TOILET_DOOR_MODELS: { [string]: string } = {
	["0XB01C31C0C2D03C83"] = "prop_am_door_toilet_men_01b_r", -- vise-validate: model-hash
	["0X9498248DDA368E78"] = "prop_am_door_toilet_women_01b_r", -- vise-validate: model-hash
}

-- Secondary interior bathroom door archetype requiring nearby public gym/locker/communal-shower fixtures.
local SECONDARY_BATHROOM_DOOR_MODELS: { [string]: string } = {
	["0X373645E3CC1F28F9"] = "prop_am_door_int_hsb_bathroom_01a", -- vise-validate: model-hash
}

-- Strictly public gym / locker / communal-shower venue fixtures (never generic soap/towel/toiletroll clutter found in safehouses/motels).
local PUBLIC_VENUE_FIXTURES: { [string]: boolean } = {
	["0X949C31E3A13272A2"] = true, -- shower stall anchor A (Spots #6,#7,#15) -- vise-validate: model-hash
	["0XBC8C7852750D8B19"] = true, -- shower stall anchor B (Spots #6,#7,#15) -- vise-validate: model-hash
	["0XEC4EA4D03B1F27EA"] = true, -- locker/shower wall fixture (Spots #10,#11) -- vise-validate: model-hash
	["0X72A819FADB1029E7"] = true, -- locker bench/fixture (Spots #10,#11) -- vise-validate: model-hash
	["0XBE5C4E13D5DF45FE"] = true, -- prop_am_locker_02b -- vise-validate: model-hash
	["0X8C70002E3FC3F2A3"] = true, -- prop_am_gym_treadmill_01a -- vise-validate: model-hash
	["0XB43AD1B29C359C0E"] = true, -- prop_am_weight_bench_01b -- vise-validate: model-hash
}

-- Captured gym/club bathroom/shower/locker rooms from docs/spot-captures-analysis.md.
local KNOWN_PUBLIC_BATHROOM_ROOMS: { [number]: boolean } = {
	[0xB785CAC8] = true, -- Spots #2,#3 gym locker/shower
	[0xF5498857] = true, -- Spot #6 venue shower room A
	[0x0393A4EB] = true, -- Spot #7 venue shower room B
	[0x10BC07D0] = true, -- Spots #10,#11 spa/gym locker shower
	[0x9F506139] = true, -- Spot #12 club bathroom A (Jason)
	[0x91E0C65A] = true, -- Spot #13 club bathroom B (Lucia)
	[0xA79140CB] = true, -- Spot #14 club bathroom A
	[0xE8B17F65] = true, -- Spot #15 club bathroom B
}

type ScannedObject = {
	ent: string,
	model: string,
	x: number,
	y: number,
	z: number,
}

type UnlockedDoorInfo = {
	was_locked: boolean,
}

local elapsed_sec = 0.0
local next_scan_sec = SCAN_INTERVAL_SEC
local next_warn_sec = 0.0
local tracked_ped: string? = nil
local unlocked_doors: { [string]: UnlockedDoorInfo } = {}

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
	local ok, r1, r2, r3, r4 = pcall(vise.native.call, name, sig, ...)
	if not ok then
		log_warn(name .. " failed: " .. tostring(r1))
		return false, nil
	end
	return true, r1, r2, r3, r4
end

local function restore_all_unlocked(reason: string?, allow_natives: boolean)
	local restored = 0
	if allow_natives then
		for door_hash, info in pairs(unlocked_doors) do
			if is_valid_u64(door_hash) then
				local ok_reg, registered = safe_call("OBJECT::_HAS_DOOR_BEEN_REGISTERED", "u64->b", door_hash)
				if not ok_reg or registered == true then
					safe_call("OBJECT::_RESET_DOOR_ACCESS_TYPE", "u64->", door_hash)
					safe_call("OBJECT::_RESET_DOOR_ACCESS_GROUP", "u64->", door_hash)
					if info.was_locked == true then
						safe_call("OBJECT::_SET_DOOR_LOCK_STATE", "u64,i32->", door_hash, 1)
					end
					restored += 1
				end
			end
		end
	end
	unlocked_doors = {}
	if restored > 0 and reason ~= nil then
		log_info(string.format("restored %d bathroom door(s) (%s)", restored, reason))
	end
end

local function reset_state(reason: string?, allow_natives: boolean)
	restore_all_unlocked(reason, allow_natives)
	tracked_ped = nil
	next_scan_sec = elapsed_sec + SCAN_INTERVAL_SEC
end

local function destroy_scan_resources(vol: number, itemset: number)
	if itemset ~= 0 then
		pcall(vise.native.call, "ITEMSETS::DESTROY_ITEMSET", "i32->", itemset)
	end
	if vol ~= -1 then
		pcall(vise.native.call, "VOLUME::DELETE_VOLUME", "i32->", vol)
	end
end

local function collect_nearby_objects(px: number, py: number, pz: number): { ScannedObject }
	local list: { ScannedObject } = {}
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

	local ok_scan, err = pcall(function()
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
			local ok_it, it_raw = safe_call("ITEMSETS::GET_INDEXED_ITEM_IN_ITEMSET", "i32,i32->i32", i, itemset)
			if ok_it and is_finite_number(it_raw) and (it_raw :: number) ~= 0 then
				local ok_e, ent = safe_call("MISC::_GET_ENTITY_FROM_ITEM", "i32->h", math.floor(it_raw :: number))
				if ok_e and is_valid_handle(ent) and not seen[ent :: string] then
					seen[ent :: string] = true
					local ok_ex, ex = safe_call("ENTITY::DOES_ENTITY_EXIST", "h->b", ent)
					if ok_ex and ex == true then
						local ok_p, ox, oy, oz = safe_call("ENTITY::GET_ENTITY_COORDS", "h,b->v3", ent, true)
						if ok_p and is_finite_number(ox) and is_finite_number(oy) and is_finite_number(oz) then
							local ok_m, m_raw = safe_call("ENTITY::GET_ENTITY_MODEL", "h->u64", ent)
							local model = if ok_m and type(m_raw) == "string" then string.upper(m_raw :: string) else ""
							table.insert(list, {
								ent = ent :: string,
								model = model,
								x = ox :: number,
								y = oy :: number,
								z = oz :: number,
							})
						end
					end
				end
			end
		end
	end)

	destroy_scan_resources(vol, itemset)
	if not ok_scan then
		log_warn("collect_nearby_objects error: " .. tostring(err))
	end
	return list
end

local function count_nearby_venue_fixtures(door: ScannedObject, objs: { ScannedObject }): number
	local hits: { [string]: boolean } = {}
	local count = 0
	for _, o in ipairs(objs) do
		if o.ent ~= door.ent and PUBLIC_VENUE_FIXTURES[o.model] then
			local dx = o.x - door.x
			local dy = o.y - door.y
			local dz = o.z - door.z
			if (dx * dx + dy * dy) <= (CLUTTER_RADIUS_M * CLUTTER_RADIUS_M) and math.abs(dz) <= 3.0 then
				if not hits[o.model] then
					hits[o.model] = true
					count += 1
				end
			end
		end
	end
	return count
end

local function is_eligible_bathroom_door(door: ScannedObject, objs: { ScannedObject }): (boolean, string)
	local ok_ex, exists = safe_call("ENTITY::DOES_ENTITY_EXIST", "h->b", door.ent)
	if not ok_ex or exists ~= true then
		return false, ""
	end

	local ok_dead, dead = safe_call("ENTITY::IS_ENTITY_DEAD", "h->b", door.ent)
	if not ok_dead or dead == true then
		return false, ""
	end

	local ok_mis, is_mission = safe_call("ENTITY::IS_ENTITY_A_MISSION_ENTITY", "h->b", door.ent)
	if not ok_mis or is_mission == true then
		return false, ""
	end

	-- Gate ALL candidates (including public toilet archetypes) on door_interior ~= 0 BEFORE
	-- OBJECT::_GET_DOOR_FROM_ENTITY so broken/unregistered dynamic exterior props never reach 0x3CE2A4F.
	local ok_int, door_int_raw = safe_call("INTERIOR::GET_INTERIOR_FROM_ENTITY", "h->i32", door.ent)
	local door_interior = if ok_int and is_finite_number(door_int_raw) then math.floor(door_int_raw :: number) else 0
	if door_interior == 0 then
		return false, ""
	end

	-- 1. Confirmed public gender-specific toilet door archetypes inside an interior.
	local pub_name = PUBLIC_TOILET_DOOR_MODELS[door.model]
	if pub_name ~= nil then
		return true, pub_name
	end

	-- 2. Gate KNOWN_PUBLIC_BATHROOM_ROOMS strictly on the DOOR's own room (not the player's).
	local ok_rm, door_rm_raw = safe_call("INTERIOR::GET_ROOM_KEY_FROM_ENTITY", "h->u32", door.ent)
	local door_room_key = if ok_rm and is_finite_number(door_rm_raw) then math.floor(door_rm_raw :: number) else 0
	if KNOWN_PUBLIC_BATHROOM_ROOMS[door_room_key] then
		return true, string.format("known_bathroom_room=0x%X", door_room_key)
	end

	-- 3. Secondary bathroom door archetype ONLY when adjacent to public gym/locker/communal-shower fixtures.
	if SECONDARY_BATHROOM_DOOR_MODELS[door.model] ~= nil and count_nearby_venue_fixtures(door, objs) >= 1 then
		return true, "hsb_bathroom_with_venue_fixtures"
	end

	return false, ""
end

local function scan_and_unlock_doors(px: number, py: number, pz: number)
	local objs = collect_nearby_objects(px, py, pz)
	for _, obj in ipairs(objs) do
		local ok_isd, is_door = safe_call("OBJECT::_IS_PROP_A_DOOR", "h->b", obj.ent)
		if ok_isd and is_door == true then
			-- Filter eligible living interior bathroom doors BEFORE OBJECT::_GET_DOOR_FROM_ENTITY
			-- so dynamic/dead/exterior zero-GUID props never reach 0x3CE2A4F's unchecked lookup deref.
			local eligible, reason = is_eligible_bathroom_door(obj, objs)
			if eligible then
				local ok_dh, door_hash = safe_call("OBJECT::_GET_DOOR_FROM_ENTITY", "h->u64", obj.ent)
				if ok_dh and is_valid_u64(door_hash) then
					local dh = door_hash :: string
					local ok_reg, registered = safe_call("OBJECT::_HAS_DOOR_BEEN_REGISTERED", "u64->b", dh)
					if ok_reg and registered == true then
						local ok_lk, locked = safe_call("OBJECT::_IS_LOCKED_DOOR", "u64->b", dh)
						local is_locked = ok_lk and locked == true
						-- Clear gender/group access restrictions via index 0 (nullptr = unrestricted) on ALL eligible
						-- doors (gender-gated doors can report _IS_LOCKED_DOOR == false while still blocking entry!).
						safe_call("OBJECT::_SET_DOOR_ACCESS_TYPE", "u64,u32->", dh, 0)
						safe_call("OBJECT::_SET_DOOR_ACCESS_GROUP", "u64,u32,i32->", dh, 0, 0)
						if is_locked then
							safe_call("OBJECT::_SET_DOOR_LOCK_STATE", "u64,i32->", dh, 0)
						end
						if unlocked_doors[dh] == nil then
							unlocked_doors[dh] = { was_locked = is_locked }
							log_info(string.format("unlocked bathroom door %s (%s, was_locked=%s)", dh, reason, tostring(is_locked)))
						end
					end
				end
			end
		end
	end
end

local function tick(dt: number)
	local step_dt = if is_finite_number(dt) and dt > 0.0 then math.min(dt, 0.25) else (1.0 / 60.0)

	-- Hard safety gates: never touch doors during loading screens (allow_natives=false), character switch, cutscenes, or missions.
	local ok_load, loading = safe_call("DLC::GET_IS_LOADING_SCREEN_ACTIVE", "->b")
	if not ok_load or loading == true then
		reset_state("loading", false)
		return
	end

	-- Pause Menu / Photo Mode gate: freeze elapsed_sec and stop volSphere+ITEMSET churn while paused.
	local ok_pf, pause_flags = safe_call("MISC::_GET_PAUSE_STATE_FLAGS", "->u32")
	if ok_pf and is_finite_number(pause_flags) and math.floor(pause_flags :: number) ~= 0 then
		return
	end

	elapsed_sec += step_dt

	local ok_sw, switching = safe_call("STREAMING::IS_PLAYER_SWITCH_IN_PROGRESS", "->b")
	if ok_sw and switching == true then
		reset_state("player_switch", true)
		return
	end

	local ok_cut, in_cutscene = safe_call("ANIMSCENE::_IS_CUTSCENE_PLAYING", "->b")
	if not ok_cut or in_cutscene == true then
		reset_state("cutscene", true)
		return
	end

	if is_mission_active() then
		reset_state("mission", true)
		return
	end

	local ok_idx, pidx_raw = safe_call("PLAYER::GET_PLAYER_INDEX", "->i32")
	if not ok_idx or not is_finite_number(pidx_raw) then
		reset_state("no_player", true)
		return
	end

	local ok_play, playing = safe_call("PLAYER::IS_PLAYER_PLAYING", "i32->b", math.floor(pidx_raw :: number))
	if not ok_play or playing ~= true then
		reset_state("not_playing", true)
		return
	end

	local ok_ped, ped = safe_call("PLAYER::PLAYER_PED_ID", "->h")
	if not ok_ped or not is_valid_handle(ped) then
		reset_state("no_ped", true)
		return
	end

	local ok_ex, exists = safe_call("ENTITY::DOES_ENTITY_EXIST", "h->b", ped)
	if not ok_ex or exists ~= true then
		reset_state("ped_missing", true)
		return
	end

	local ok_dead, dead = safe_call("ENTITY::IS_ENTITY_DEAD", "h->b", ped)
	if not ok_dead or dead == true then
		reset_state("ped_dead", true)
		return
	end

	local ok_vis, visible = safe_call("ENTITY::IS_ENTITY_VISIBLE", "h->b", ped)
	if not ok_vis then
		return
	end
	if visible ~= true then
		-- GTA VI 1.0.2.1 clears IS_ENTITY_VISIBLE(ped) in First-Person mode; exempt FP while keeping Modmee hidden-ped exclusion intact.
		local ok_fp, fp_active = safe_call("CAMERA::IS_FIRST_PERSON_CAMERA_ACTIVE", "b,b,b->b", true, true, true)
		if not ok_fp or fp_active ~= true then
			return
		end
	end

	local ok_veh, in_veh = safe_call("PED::IS_PED_IN_ANY_VEHICLE", "h,b,b,b->b", ped, false, false, false)
	if ok_veh and in_veh == true then
		return
	end

	if tracked_ped ~= ped then
		reset_state("ped_changed", true)
		tracked_ped = ped :: string
	end

	if elapsed_sec < next_scan_sec then
		return
	end
	next_scan_sec = elapsed_sec + SCAN_INTERVAL_SEC

	local ok_pos, px, py, pz = safe_call("ENTITY::GET_ENTITY_COORDS", "h,b->v3", ped, true)
	if not ok_pos or not is_finite_number(px) or not is_finite_number(py) or not is_finite_number(pz) then
		return
	end

	scan_and_unlock_doors(px :: number, py :: number, pz :: number)
end

log_info("loaded (gender-gated gym/venue bathroom unlock active; mission & safehouse exclusions enabled)")

vise.on_tick(function(dt: number)
	local ok, err = pcall(tick, dt)
	if not ok then
		log_warn("tick exception: " .. tostring(err))
		reset_state("error", true)
	end
end)

vise.on_unload(function(reason: string)
	reset_state("unload", reason ~= "shutdown")
	log_info("unloaded (reason=" .. tostring(reason) .. ")")
end)
