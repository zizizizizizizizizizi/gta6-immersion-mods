-- partner_hurry.luau
-- Makes the player's partner (Jason/Lucia) and any player group members hurry into the player's
-- vehicle when the player rushes into a car in freeroam (e.g. escaping after a robbery):
-- full sprint toward the vehicle + ~1.40x faster climb-in/door animation until seated.
--
-- Crucial UX rule: ONLY triggers when the player was jogging/running/sprinting during the
-- approach/boarding window (~2.25s). If the player walked casually up to the car, the partner
-- behaves 100% vanilla.
--
-- Mission safety: STRICTLY gated OFF during missions, cutscenes, loading screens, and player
-- switches; clears every override immediately once seated, on player exit, on mission/cutscene
-- start, or on script unload.
--
-- Target: GTA VI 1.0.2.1 on VISE v0.6.2 (100% runtime-only, save-safe, no hotkeys, no overlay).
--
-- Verified 1.0.2.1 native ABI signatures (from profiles/natives.1.0.2.1.json & x64 stub disassembly):
--   DLC::GET_IS_LOADING_SCREEN_ACTIVE             ->b
--   STREAMING::IS_PLAYER_SWITCH_IN_PROGRESS       ->b
--   ANIMSCENE::_IS_CUTSCENE_PLAYING               ->b
--   INVENTORY::_HAS_PLAYER_GOT_MISSION_INVENTORY  ->b
--   PLAYER::GET_PLAYER_INDEX                      ->i32
--   PLAYER::IS_PLAYER_PLAYING                     i32->b
--   PLAYER::PLAYER_PED_ID                         ->h
--   PLAYER::_GET_PARTNER_PED                      ->h
--   PED::GET_PED_GROUP_INDEX                      h->h
--   PED::DOES_GROUP_EXIST                         h->b
--   PED::GET_PED_AS_GROUP_MEMBER                  h,i32->h
--   PED::IS_PED_ON_FOOT                           h->b
--   PED::IS_PED_GETTING_INTO_A_VEHICLE            h->b
--   PED::IS_PED_SITTING_IN_ANY_VEHICLE            h->b
--   PED::IS_PED_SITTING_IN_VEHICLE                h,h->b
--   PED::GET_VEHICLE_PED_IS_ENTERING              h,b->h
--   PED::GET_VEHICLE_PED_IS_USING                 h,b->h
--   PED::IS_PED_RAGDOLL                           h->b
--   PED::IS_PED_DEAD_OR_DYING                     h->b
--   PED::IS_PED_IN_COMBAT                         h,u64,u64->b
--   PED::SET_PED_MOVE_RATE_OVERRIDE               h,f32->
--   PED::_CLEAR_PED_MOVE_RATE_OVERRIDE            h->
--   PED::SET_PED_MIN_MOVE_BLEND_RATIO             h,f32->
--   PED::_CLEAR_PED_MIN_MOVE_BLEND_RATIO          h->
--   PED::SET_PED_MAX_MOVE_BLEND_RATIO             h,f32->
--   PED::_CLEAR_PED_MAX_MOVE_BLEND_RATIO          h->
--   TASK::IS_PED_RUNNING                          h->b
--   TASK::IS_PED_SPRINTING                        h->b
--   TASK::IS_PED_CUFFED                           h->b
--   TASK::SET_PED_DESIRED_MOVE_BLEND_RATIO        h,f32->
--   TASK::_CLEAR_PED_DESIRED_MOVE_BLEND_RATIO     h->
--   ENTITY::DOES_ENTITY_EXIST                     h->b
--   ENTITY::IS_ENTITY_DEAD                        h->b
--   ENTITY::IS_ENTITY_IN_WATER                    h->b
--   ENTITY::GET_ENTITY_COORDS                     h,b->v3
--   ENTITY::GET_ENTITY_SPEED                      h->f32
--   VEHICLE::IS_VEHICLE_DRIVEABLE                 h,b,b->b
--   VEHICLE::GET_VEHICLE_MAX_NUMBER_OF_PASSENGERS h->i32
--   VEHICLE::IS_VEHICLE_SEAT_FREE                 h,i32->b

-- ============================================================================
-- Configuration (tune any knob below and hot-reload or restart)
-- ============================================================================
local APPROACH_WINDOW_SEC = 3.0         -- Rolling window (s) of recent player jog/run/sprint before boarding
local APPROACH_RUN_SPEED_MPS = 2.25     -- Horizontal speed (m/s) threshold for jogging/running/sprinting
local SPRINT_BLEND_RATIO = 3.0          -- Move blend ratio (3.0 = full sprint) forced on hurrying partner
local CLIMB_IN_MOVE_RATE = 1.40         -- Animation playback speed multiplier while entering/climbing in (1.35..1.45)
local MAX_PARTNER_DISTANCE_M = 60.0     -- Ignore companions farther than 60m from the vehicle
local MAX_VEHICLE_SPEED_MPS = 8.0       -- Skip/clear on-foot hurry if the target car is already driving away fast
local MAX_GROUP_SCAN_SLOTS = 7          -- Safe upper bound for PED::GET_PED_AS_GROUP_MEMBER indices (0..6)
local MAX_HURRY_DURATION_SEC = 25.0     -- Hard timeout so a path-blocked ped never stays boosted indefinitely
local ERROR_LOG_COOLDOWN_SEC = 10.0     -- Rate-limit native error logs so vise.log never floods
local ZERO_HANDLE = string.rep("\0", 16)

-- ============================================================================
-- Runtime state (ephemeral; never written to save files)
-- ============================================================================
local elapsed_sec = 0.0
local next_error_log_sec = 0.0

local last_hurry_approach_sec = -999.0
local tracked_player_ped: string? = nil
local tracked_player_veh: string? = nil
local hurry_active = false
local hurry_vehicle: string? = nil
local hurry_started_sec = 0.0

local boosted_peds: { [string]: boolean } = {}
local move_rate_boosted: { [string]: boolean } = {}

local function is_finite_number(value: any): boolean
	return type(value) == "number" and value == value and value ~= math.huge and value ~= -math.huge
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

local function warn_throttled(context: string, err: any)
	if elapsed_sec < next_error_log_sec then
		return
	end
	next_error_log_sec = elapsed_sec + ERROR_LOG_COOLDOWN_SEC
	vise.log("[partner_hurry] warn: " .. context .. ": " .. tostring(err))
end

local function safe_call(native_name: string, sig: string, ...: any): (boolean, any, any, any)
	local ok, r1, r2, r3 = pcall(vise.native.call, native_name, sig, ...)
	if not ok then
		warn_throttled(native_name, r1)
		return false, nil, nil, nil
	end
	return true, r1, r2, r3
end

local function clear_ped_overrides(ped: string)
	if is_valid_handle(ped) then
		local ok_ex, exists = safe_call("ENTITY::DOES_ENTITY_EXIST", "h->b", ped)
		if ok_ex and exists then
			safe_call("PED::_CLEAR_PED_MOVE_RATE_OVERRIDE", "h->", ped)
			safe_call("PED::_CLEAR_PED_MIN_MOVE_BLEND_RATIO", "h->", ped)
			safe_call("PED::_CLEAR_PED_MAX_MOVE_BLEND_RATIO", "h->", ped)
			safe_call("TASK::_CLEAR_PED_DESIRED_MOVE_BLEND_RATIO", "h->", ped)
		end
	end
	boosted_peds[ped] = nil
	move_rate_boosted[ped] = nil
end

local function clear_all_overrides()
	local to_clear: { string } = {}
	for ped in boosted_peds do
		table.insert(to_clear, ped)
	end
	for _, ped in to_clear do
		clear_ped_overrides(ped)
	end
	boosted_peds = {}
	move_rate_boosted = {}
end

local function reset_hurry_session(clear_vehicle_latch: boolean)
	clear_all_overrides()
	hurry_active = false
	hurry_vehicle = nil
	hurry_started_sec = 0.0
	if clear_vehicle_latch then
		tracked_player_veh = nil
	end
end

local function clear_transient_state()
	boosted_peds = {}
	move_rate_boosted = {}
	hurry_active = false
	hurry_vehicle = nil
	hurry_started_sec = 0.0
	tracked_player_ped = nil
	tracked_player_veh = nil
	last_hurry_approach_sec = -999.0
end

local function is_mission_or_blocked_state(): boolean
	local ok_sw, switching = safe_call("STREAMING::IS_PLAYER_SWITCH_IN_PROGRESS", "->b")
	if ok_sw and switching then
		return true
	end

	local ok_cs, cutscene = safe_call("ANIMSCENE::_IS_CUTSCENE_PLAYING", "->b")
	if not ok_cs or cutscene then
		return true
	end

	if vise and vise.story and type(vise.story.is_mission_active) == "function" then
		local ok_st, st_active = pcall(vise.story.is_mission_active)
		if ok_st and st_active == true then
			return true
		end
	end

	local ok_mi1, has_mission_inv = safe_call("INVENTORY::_HAS_PLAYER_GOT_MISSION_INVENTORY", "->b")
	if not ok_mi1 or has_mission_inv then
		return true
	end

	return false
end

local function is_player_hurrying_on_foot(player_ped: string): boolean
	local ok_rag, ragdoll = safe_call("PED::IS_PED_RAGDOLL", "h->b", player_ped)
	if ok_rag and ragdoll then
		return false
	end

	local ok_spr, sprinting = safe_call("TASK::IS_PED_SPRINTING", "h->b", player_ped)
	if ok_spr and sprinting then
		return true
	end

	local ok_run, running = safe_call("TASK::IS_PED_RUNNING", "h->b", player_ped)
	if ok_run and running then
		return true
	end

	local ok_spd, speed = safe_call("ENTITY::GET_ENTITY_SPEED", "h->f32", player_ped)
	if ok_spd and is_finite_number(speed) and (speed :: number) >= APPROACH_RUN_SPEED_MPS then
		return true
	end

	return false
end

local function resolve_player_target_vehicle(player_ped: string): (string?, boolean)
	local ok_ent, entering = safe_call("PED::IS_PED_GETTING_INTO_A_VEHICLE", "h->b", player_ped)
	if ok_ent and entering then
		local ok_v, veh = safe_call("PED::GET_VEHICLE_PED_IS_ENTERING", "h,b->h", player_ped, false)
		if ok_v and is_valid_handle(veh) then
			return veh :: string, true
		end
	end

	local ok_sit, sitting = safe_call("PED::IS_PED_SITTING_IN_ANY_VEHICLE", "h->b", player_ped)
	if ok_sit and sitting then
		local ok_v, veh = safe_call("PED::GET_VEHICLE_PED_IS_USING", "h,b->h", player_ped, false)
		if ok_v and is_valid_handle(veh) then
			return veh :: string, false
		end
	end

	return nil, false
end

local function distance_sq(ax: number, ay: number, az: number, bx: number, by: number, bz: number): number
	local dx = ax - bx
	local dy = ay - by
	local dz = az - bz
	return dx * dx + dy * dy + dz * dz
end

local function collect_companions(player_ped: string): { string }
	local list: { string } = {}
	local seen: { [string]: boolean } = {}
	seen[player_ped] = true

	local ok_p, partner = safe_call("PLAYER::_GET_PARTNER_PED", "->h")
	if ok_p and is_valid_handle(partner) and not seen[partner :: string] then
		seen[partner :: string] = true
		table.insert(list, partner :: string)
	end

	local ok_grp, group = safe_call("PED::GET_PED_GROUP_INDEX", "h->h", player_ped)
	if ok_grp and is_valid_handle(group) then
		local ok_ex, group_exists = safe_call("PED::DOES_GROUP_EXIST", "h->b", group)
		if ok_ex and group_exists then
			for i = 0, MAX_GROUP_SCAN_SLOTS - 1 do
				local ok_m, member = safe_call("PED::GET_PED_AS_GROUP_MEMBER", "h,i32->h", group, i)
				if ok_m and is_valid_handle(member) and not seen[member :: string] then
					seen[member :: string] = true
					table.insert(list, member :: string)
				end
			end
		end
	end

	return list
end

local function pick_free_passenger_seat(veh: string, claimed_seats: { [number]: boolean }): number?
	local ok_max, max_pass = safe_call("VEHICLE::GET_VEHICLE_MAX_NUMBER_OF_PASSENGERS", "h->i32", veh)
	if not ok_max or not is_finite_number(max_pass) or (max_pass :: number) <= 0 then
		return nil
	end

	local limit = math.min(max_pass :: number, 16)
	for seat = 0, limit - 1 do
		if not claimed_seats[seat] then
			local ok_free, is_free = safe_call("VEHICLE::IS_VEHICLE_SEAT_FREE", "h,i32->b", veh, seat)
			if ok_free and is_free then
				claimed_seats[seat] = true
				return seat
			end
		end
	end

	return nil
end

local function get_companion_eligibility(ped: string, veh_x: number, veh_y: number, veh_z: number): (boolean, number)
	local ok_ex, exists = safe_call("ENTITY::DOES_ENTITY_EXIST", "h->b", ped)
	if not ok_ex or not exists then
		return false, 0.0
	end

	local ok_dead, dead = safe_call("ENTITY::IS_ENTITY_DEAD", "h->b", ped)
	if ok_dead and dead then
		return false, 0.0
	end

	local ok_dying, dying = safe_call("PED::IS_PED_DEAD_OR_DYING", "h->b", ped)
	if ok_dying and dying then
		return false, 0.0
	end

	local ok_rag, ragdoll = safe_call("PED::IS_PED_RAGDOLL", "h->b", ped)
	if ok_rag and ragdoll then
		return false, 0.0
	end

	local ok_cuff, cuffed = safe_call("TASK::IS_PED_CUFFED", "h->b", ped)
	if ok_cuff and cuffed then
		return false, 0.0
	end

	local ok_foot, on_foot = safe_call("PED::IS_PED_ON_FOOT", "h->b", ped)
	local ok_ent, getting_in = safe_call("PED::IS_PED_GETTING_INTO_A_VEHICLE", "h->b", ped)
	if not ((ok_foot and on_foot) or (ok_ent and getting_in)) then
		return false, 0.0
	end

	local ok_pos, px, py, pz = safe_call("ENTITY::GET_ENTITY_COORDS", "h,b->v3", ped, true)
	if not ok_pos or not is_finite_number(px) or not is_finite_number(py) or not is_finite_number(pz) then
		return false, 0.0
	end

	local dist_sq = distance_sq(px :: number, py :: number, pz :: number, veh_x, veh_y, veh_z)
	local max_dist_sq = MAX_PARTNER_DISTANCE_M * MAX_PARTNER_DISTANCE_M
	if dist_sq > max_dist_sq then
		return false, 0.0
	end

	return true, math.sqrt(dist_sq)
end

local function tick(dt: number)
	local step_dt = if is_finite_number(dt) and dt > 0.0 then math.min(dt, 0.25) else (1.0 / 60.0)

	-- 1a. Loading screen gate FIRST (fail-closed; zero entity/ped natives while world unloads).
	local ok_load, loading = safe_call("DLC::GET_IS_LOADING_SCREEN_ACTIVE", "->b")
	if not ok_load or loading then
		clear_transient_state()
		return
	end

	-- Pause Menu / Photo Mode gate: freeze elapsed_sec and skip partner scans while paused.
	local ok_pf, pause_flags = safe_call("MISC::_GET_PAUSE_STATE_FLAGS", "->u32")
	if ok_pf and is_finite_number(pause_flags) and math.floor(pause_flags :: number) ~= 0 then
		return
	end

	elapsed_sec += step_dt

	-- 1b. Strict mission, cutscene, and player-switch gate.
	if is_mission_or_blocked_state() then
		reset_hurry_session(true)
		last_hurry_approach_sec = -999.0
		return
	end

	-- 2. Gate on active gameplay & valid alive player ped.
	local ok_idx, player_idx = safe_call("PLAYER::GET_PLAYER_INDEX", "->i32")
	if not ok_idx or not is_finite_number(player_idx) then
		reset_hurry_session(true)
		return
	end

	local ok_playing, is_playing = safe_call("PLAYER::IS_PLAYER_PLAYING", "i32->b", player_idx)
	if not ok_playing or not is_playing then
		reset_hurry_session(true)
		return
	end

	local ok_ped, player_ped = safe_call("PLAYER::PLAYER_PED_ID", "->h")
	if not ok_ped or not is_valid_handle(player_ped) then
		reset_hurry_session(true)
		return
	end

	local ok_ex, ped_exists = safe_call("ENTITY::DOES_ENTITY_EXIST", "h->b", player_ped)
	if not ok_ex or not ped_exists then
		reset_hurry_session(true)
		return
	end

	local ok_dead, ped_dead = safe_call("ENTITY::IS_ENTITY_DEAD", "h->b", player_ped)
	if ok_dead and ped_dead then
		reset_hurry_session(true)
		return
	end

	-- Protagonist-switch / save-reload / respawn hygiene (Rule 4): clear hurry session &
	-- approach momentum whenever the player ped handle changes.
	if tracked_player_ped ~= (player_ped :: string) then
		if tracked_player_ped ~= nil then
			reset_hurry_session(true)
			last_hurry_approach_sec = -999.0
		end
		tracked_player_ped = player_ped :: string
	end

	-- 3. Resolve whether the player is entering or seated in a vehicle.
	local target_veh, player_entering = resolve_player_target_vehicle(player_ped :: string)

	-- Track player on-foot / approach movement intensity while not yet seated.
	if target_veh == nil then
		local ok_foot, on_foot = safe_call("PED::IS_PED_ON_FOOT", "h->b", player_ped)
		if ok_foot and on_foot then
			if is_player_hurrying_on_foot(player_ped :: string) then
				last_hurry_approach_sec = elapsed_sec
			end
		end
		if hurry_active or tracked_player_veh ~= nil then
			reset_hurry_session(true)
		end
		return
	end

	-- 4. Player is entering or seated in `target_veh`.
	-- Latch `hurry_active` ONCE per vehicle boarding session based on recent approach speed.
	if tracked_player_veh ~= target_veh then
		clear_all_overrides()
		tracked_player_veh = target_veh

		if player_entering and is_player_hurrying_on_foot(player_ped :: string) then
			last_hurry_approach_sec = elapsed_sec
		end

		local dt_since_run = elapsed_sec - last_hurry_approach_sec
		local recent_hurry = dt_since_run <= APPROACH_WINDOW_SEC
		if recent_hurry then
			hurry_active = true
			hurry_vehicle = target_veh
			hurry_started_sec = elapsed_sec
			vise.log(
				string.format(
					"[partner_hurry] hurry triggered (dt_since_run=%.2fs, sprint_blend=%.1f, climb_rate=%.2fx)",
					dt_since_run,
					SPRINT_BLEND_RATIO,
					CLIMB_IN_MOVE_RATE
				)
			)
		else
			-- Player walked casually up to the car: leave partner 100% vanilla.
			hurry_active = false
			hurry_vehicle = nil
			hurry_started_sec = 0.0
		end
	end

	if not hurry_active or hurry_vehicle == nil then
		return
	end

	-- 5. Hard safety timeout so a path-blocked companion never stays boosted forever.
	if (elapsed_sec - hurry_started_sec) > MAX_HURRY_DURATION_SEC then
		reset_hurry_session(false)
		return
	end

	-- 6. Verify target vehicle still exists and is driveable.
	local veh = hurry_vehicle :: string
	local ok_vex, veh_exists = safe_call("ENTITY::DOES_ENTITY_EXIST", "h->b", veh)
	if not ok_vex or not veh_exists then
		reset_hurry_session(false)
		return
	end

	local ok_drv, driveable = safe_call("VEHICLE::IS_VEHICLE_DRIVEABLE", "h,b,b->b", veh, false, false)
	if ok_drv and not driveable then
		reset_hurry_session(false)
		return
	end

	local ok_vpos, vx, vy, vz = safe_call("ENTITY::GET_ENTITY_COORDS", "h,b->v3", veh, true)
	if not ok_vpos or not is_finite_number(vx) or not is_finite_number(vy) or not is_finite_number(vz) then
		reset_hurry_session(false)
		return
	end

	local veh_moving_fast = false
	local ok_vspd, veh_speed = safe_call("ENTITY::GET_ENTITY_SPEED", "h->f32", veh)
	if ok_vspd and is_finite_number(veh_speed) and (veh_speed :: number) > MAX_VEHICLE_SPEED_MPS then
		veh_moving_fast = true
	end

	-- 7. Hurry eligible partner + player group members into free passenger seats.
	local companions = collect_companions(player_ped :: string)
	if #companions == 0 then
		reset_hurry_session(false)
		return
	end

	local active_boost_set: { [string]: boolean } = {}
	local claimed_seats: { [number]: boolean } = {}
	local any_still_boarding = false

	for _, comp in companions do
		local ok_cex, comp_exists = safe_call("ENTITY::DOES_ENTITY_EXIST", "h->b", comp)
		if not ok_cex or not comp_exists then
			if boosted_peds[comp] then
				boosted_peds[comp] = nil
				move_rate_boosted[comp] = nil
			end
		else
			local ok_sit_this, seated_in_veh = safe_call("PED::IS_PED_SITTING_IN_VEHICLE", "h,h->b", comp, veh)
			local ok_sit_any, seated_any = safe_call("PED::IS_PED_SITTING_IN_ANY_VEHICLE", "h->b", comp)
			if (ok_sit_this and seated_in_veh) or (ok_sit_any and seated_any) then
				if boosted_peds[comp] then
					clear_ped_overrides(comp)
				end
			elseif (function()
				local elig, _comp_dist = get_companion_eligibility(comp, vx :: number, vy :: number, vz :: number)
				if not elig then
					return false
				end

				local already_entering_target = false
				local entering_other_vehicle = false
				local ok_c_ent, c_entering = safe_call("PED::IS_PED_GETTING_INTO_A_VEHICLE", "h->b", comp)
				if ok_c_ent and c_entering then
					local ok_cv, c_veh = safe_call("PED::GET_VEHICLE_PED_IS_ENTERING", "h,b->h", comp, false)
					if ok_cv and is_valid_handle(c_veh) then
						if c_veh == veh then
							already_entering_target = true
						else
							entering_other_vehicle = true
						end
					end
				end

				if entering_other_vehicle then
					return false
				end

				if not already_entering_target then
					if veh_moving_fast then
						return false
					end
					local ok_cbt, in_combat = safe_call("PED::IS_PED_IN_COMBAT", "h,u64,u64->b", comp, 0, 0)
					if ok_cbt and in_combat then
						return false
					end
					local ok_wat, in_water = safe_call("ENTITY::IS_ENTITY_IN_WATER", "h->b", comp)
					if ok_wat and in_water then
						return false
					end
				end

				-- CRITICAL: NEVER issue standalone vehicle-entry tasks on companions. Overwriting
				-- GTA VI's native companion group enter task desyncs companion AI and causes
				-- Jason/Lucia to climb in and immediately get back out. Instead, let native AI
				-- own entering and staying in the vehicle 100%, and ONLY apply non-destructive
				-- move blend ratio overrides on approach + climb-in move rate strictly while
				-- actively entering the target vehicle (zero sped-up running animations or
				-- RunAnywhere playback-rate conflicts).
				local has_seat_or_entering = already_entering_target
				if not already_entering_target then
					local seat = pick_free_passenger_seat(veh, claimed_seats)
					if seat ~= nil then
						has_seat_or_entering = true
					end
				end

				if has_seat_or_entering then
					safe_call("PED::SET_PED_MAX_MOVE_BLEND_RATIO", "h,f32->", comp, SPRINT_BLEND_RATIO)
					safe_call("PED::SET_PED_MIN_MOVE_BLEND_RATIO", "h,f32->", comp, SPRINT_BLEND_RATIO)
					safe_call("TASK::SET_PED_DESIRED_MOVE_BLEND_RATIO", "h,f32->", comp, SPRINT_BLEND_RATIO)
					if already_entering_target then
						safe_call("PED::SET_PED_MOVE_RATE_OVERRIDE", "h,f32->", comp, CLIMB_IN_MOVE_RATE)
						move_rate_boosted[comp] = true
					elseif move_rate_boosted[comp] then
						safe_call("PED::_CLEAR_PED_MOVE_RATE_OVERRIDE", "h->", comp)
						move_rate_boosted[comp] = nil
					end
					boosted_peds[comp] = true
					active_boost_set[comp] = true
					any_still_boarding = true
				elseif boosted_peds[comp] then
					clear_ped_overrides(comp)
				end
				return true
			end)() then
				-- Handled eligible companion above.
			else
				if boosted_peds[comp] then
					clear_ped_overrides(comp)
				end
			end
		end
	end

	-- Clear any previously boosted ped that left the companion list.
	local stale: { string } = {}
	for ped in boosted_peds do
		if not active_boost_set[ped] then
			table.insert(stale, ped)
		end
	end
	for _, ped in stale do
		clear_ped_overrides(ped)
	end

	-- Once every eligible companion is seated (or none remain eligible), finish the hurry session.
	if not any_still_boarding then
		reset_hurry_session(false)
	end
end

vise.log(
	string.format(
		"[partner_hurry] loaded (approach_window=%.2fs, run_speed=%.2fm/s, sprint_blend=%.1f, climb_rate=%.2fx, max_dist=%.0fm, mission_safe=true)",
		APPROACH_WINDOW_SEC,
		APPROACH_RUN_SPEED_MPS,
		SPRINT_BLEND_RATIO,
		CLIMB_IN_MOVE_RATE,
		MAX_PARTNER_DISTANCE_M
	)
)

vise.on_tick(function(dt: number)
	local ok, err = pcall(tick, dt)
	if not ok then
		warn_throttled("tick", err)
		pcall(reset_hurry_session, false)
	end
end)

vise.on_unload(function(reason: string)
	if reason ~= "shutdown" then
		pcall(reset_hurry_session, true)
	else
		clear_transient_state()
	end
	vise.log("[partner_hurry] unloaded (reason=" .. tostring(reason) .. ")")
end)
