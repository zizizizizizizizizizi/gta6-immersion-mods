-- no_cig_damage.luau
-- Prevents active health drain while smoking cigarettes without ever granting combat/hazard god-mode.
-- Target: GTA VI 1.0.2.1 on VISE v0.5.2 (100% runtime-only, save-safe, no hotkeys, no overlay).
--
-- Verified 1.0.2.1 native ABI signatures (from VISE profiles/natives.1.0.2.1.json & x64 stub disassembly):
--   DLC::GET_IS_LOADING_SCREEN_ACTIVE              ->b
--   STREAMING::IS_PLAYER_SWITCH_IN_PROGRESS        ->b
--   ANIMSCENE::_IS_CUTSCENE_PLAYING                ->b
--   INVENTORY::_HAS_PLAYER_GOT_MISSION_INVENTORY   ->b
--   PLAYER::GET_PLAYER_INDEX                       ->i32
--   PLAYER::IS_PLAYER_PLAYING                      i32->b
--   PLAYER::PLAYER_PED_ID                          ->h
--   ENTITY::DOES_ENTITY_EXIST                      h->b
--   ENTITY::IS_ENTITY_DEAD                         h->b
--   PED::IS_PED_DEAD_OR_DYING                      h->b            (binary-verified 1.0.2.1 @ 0x04BD0030: single Ped handle, no trailing bool)
--   PED::IS_PED_FATALLY_INJURED                    h->b
--   ENTITY::GET_ENTITY_HEALTH                      h->i32
--   ENTITY::GET_ENTITY_MAX_HEALTH                  h->i32          (trailing BOOL unread in 1.0.2.1)
--   ENTITY::SET_ENTITY_HEALTH                      h,i32,u64,u64,b,b-> (7 cells: Entity, hp, null 16B instigator, respectInvinc, p4)
--   TASK::IS_PED_RUNNING_TASK_ITEM_INTERACTION     h,b->b          (checks ped intelligence task 0x162 CTaskItemInteraction)
--   TASK::_IS_PED_RUNNING_ITEM_USE_TASK            h,b->b          (checks primary+secondary task trees for 0x1C3 CTaskUseItem)
--   TASK::GET_ITEM_INTERACTION_ITEM_ID             h,b->u32        (active item-interaction item hash; 0 when none)
--   TASK::GET_ITEM_INTERACTION_STATE               h->i32          (active task 0x162 state hash; 0 when none)
--   TASK::_GET_ITEM_INTERACTION_PROP_ENTITY        h,i32->h        (held item-interaction prop handle)
--   ENTITY::_IS_ENTITY_IN_ITEM_INTERACTION         h->b            (fallback entity-level check)
--   PED::IS_PED_USING_ANY_SCENARIO                 h,b->b
--   TASK::IS_PED_ACTIVE_IN_SCENARIO                h,b->b
--   TASK::PED_HAS_USE_SCENARIO_TASK                h->b
--   TASK::_GET_SCENARIO_TYPE_OF_POINT_PED_IS_USING h->u32          (scenario type hash; filtered against verified smoking scenarios)
--   ENTITY::GET_LAST_ENTITY_TO_DAMAGE_ENTITY       h->h            (distinguishes self/prop damage from external attackers)
--   ENTITY::_GET_ENTITY_MOST_RECENT_DAMAGER        h->h            (reads separate ECS field [comp+0x80]; survives CLEAR_ENTITY_LAST_DAMAGE_ENTITY)
--   ENTITY::_HAS_ENTITY_BEEN_DAMAGED_BY_ENTITY_RECENTLY h,h,i32,f32->b (recent external damager time-window check)
--   ENTITY::HAS_ENTITY_BEEN_DAMAGED_BY_ANY_PED     h->b
--   ENTITY::HAS_ENTITY_BEEN_DAMAGED_BY_ANY_VEHICLE h->b
--   ENTITY::HAS_ENTITY_BEEN_DAMAGED_BY_ANY_OBJECT  h->b
--   ENTITY::_HAS_ENTITY_BEEN_DAMAGED_BY_ANY_ENTITY h->b
--   ENTITY::CLEAR_ENTITY_LAST_DAMAGE_ENTITY        h->
--   FIRE::_IS_ENTITY_BEING_DAMAGED_BY_FIRE         h->b
--   FIRE::_IS_ENTITY_CONSUMED_BY_FIRE              h->b
--   PED::IS_PED_IN_COMBAT                          h,u64,u64->b    (4 cells: Ped + null 16B target handle)
--   PED::IS_PED_IN_MELEE_COMBAT                    h->b
--   PED::IS_PED_SHOOTING                           h->b
--   PED::IS_PED_FALLING                            h->b
--   PED::IS_PED_FALLING_OVER                       h->b
--   PED::IS_PED_RAGDOLL                            h->b
--   PED::IS_PED_SWIMMING                           h->b
--   PED::IS_PED_SWIMMING_UNDER_WATER               h->b
--   ENTITY::IS_ENTITY_IN_WATER                     h->b
--   PED::IS_PED_IN_ANY_VEHICLE                     h,b,b,b->b

-- ============================================================================
-- Configuration (tune any knob below and hot-reload or restart)
-- ============================================================================
local MAX_TICK_DAMAGE_REFUND = 25          -- Maximum single-tick HP drop refunded while smoking (larger hits always apply)
local MAX_SESSION_REFUND = 60              -- Hard cap on total HP refunded per smoking session (prevents infinite god-mode)
local POST_CONTEXT_GRACE_SEC = 1.00        -- Brief grace window after smoking task/scenario exits for final-puff HP ticks
local ALLOW_IN_VEHICLE = false             -- Keep false so vehicle collisions can never be refunded
local SKIP_DURING_MISSION_INVENTORY = true -- Pause cleanly during story missions & mission inventory
local LOG_SMOKING_DETECTION = true         -- Log ONCE on first refunded smoking tick to confirm exact 1.0.2.1 detection path
local MAX_DIAGNOSTIC_LOGS = 5              -- Cap non-spammy diagnostic traces for unrefunded small non-hostile HP drops
local DIAGNOSTIC_COOLDOWN_SEC = 1.5        -- Minimum seconds between diagnostic traces
local ERROR_LOG_COOLDOWN_SEC = 10.0        -- Rate-limit native error logs so vise.log never floods

local NULL_U64 = "0x0000000000000000"

-- Verified GTA VI 1.0.2.1 smoking scenario type hashes (joaat of scenario catalog names).
-- Unrelated scenarios (sitting, showering, leaning, sleeping, drinking, ATM, etc.) must NEVER trigger no_cig_damage.
local SMOKING_SCENARIO_HASHES: { [number]: boolean } = {
	[0x53C5566F] = true, -- stand_smoke
	[0xE6A22895] = true, -- stand_smoke_blunt_hiphop
	[0x2C43D2FF] = true, -- stand_smoke_drunk
	[0x9C6DD335] = true, -- stand_smoke_gangvibe
	[0x9D68B197] = true, -- stand_smoke_pipe
	[0xC62144F0] = true, -- stand_armscrossed_gangvibe_smoke
	[0x4F0067B6] = true, -- stand_cheer_smoke
	[0x74D2C4DA] = true, -- stand_dance_hiphop_smoke
	[0x4226A092] = true, -- lean_wall_back_smoke
	[0x46A5C780] = true, -- lying_cabanabed_right_smoke
	[0x7416A5A3] = true, -- prop_hottub_sitin_smoke
	[0x850ABD1F] = true, -- prop_hottub_siton_smoke
	[0x6E303BE4] = true, -- smoke_stand
	[0xD44F48E0] = true, -- smoke_blunt
	[0x0D2043AE] = true, -- smoke_lean_wall
	[0x9478BA1F] = true, -- smoke_chair_roll
}

-- ============================================================================
-- Runtime state (ephemeral; never written to save files)
-- ============================================================================
local elapsed_sec = 0.0
local next_error_log_sec = 0.0
local next_diag_log_sec = 0.0
local diag_logs_emitted = 0

local tracked_ped: string? = nil
local last_hp: number? = nil
local was_in_smoking_context = false
local context_grace_until_sec = 0.0
local session_refunded_hp = 0
local logged_first_refund = false

type SmokingContext = {
	active: boolean,
	item_task: boolean,
	item_use: boolean,
	item_id: number,
	item_state: number,
	item_ent: boolean,
	scen_using: boolean,
	scen_active: boolean,
	scen_task: boolean,
	scen_hash: number,
	scen_smoking: boolean,
}

type DamageCheck = {
	blocked: boolean,
	by_ped: boolean,
	by_veh: boolean,
	by_obj: boolean,
	by_any: boolean,
	self_dmg: boolean,
	prop_dmg: boolean,
	has_last: boolean,
	recent_ext: boolean,
}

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
	-- Fallback if handle_valid helper is absent: treat all-zero raw bytes as invalid.
	for i = 1, #handle do
		if string.byte(handle, i) ~= 0 then
			return true
		end
	end
	return false
end

local function clamp_int(value: number, lo: number, hi: number): number
	local v = math.floor(value)
	if v < lo then
		return lo
	end
	if v > hi then
		return hi
	end
	return v
end

local function warn_throttled(context: string, err: any)
	if elapsed_sec < next_error_log_sec then
		return
	end
	next_error_log_sec = elapsed_sec + ERROR_LOG_COOLDOWN_SEC
	vise.log("[no_cig_damage] warn: " .. context .. ": " .. tostring(err))
end

local function safe_call(native_name: string, sig: string, ...: any): (boolean, any)
	local ok, result = pcall(vise.native.call, native_name, sig, ...)
	if not ok then
		warn_throttled(native_name, result)
		return false, nil
	end
	return true, result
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

local function reset_tracking()
	tracked_ped = nil
	last_hp = nil
	was_in_smoking_context = false
	context_grace_until_sec = 0.0
	session_refunded_hp = 0
end

local function is_ped_dead_or_invalid(ped: string): boolean
	local ok_dead, is_dead = safe_call("ENTITY::IS_ENTITY_DEAD", "h->b", ped)
	if not ok_dead or is_dead then
		return true
	end

	local ok_dying, is_dying = safe_call("PED::IS_PED_DEAD_OR_DYING", "h->b", ped)
	if not ok_dying or is_dying then
		return true
	end

	local ok_fatal, is_fatal = safe_call("PED::IS_PED_FATALLY_INJURED", "h->b", ped)
	if not ok_fatal or is_fatal then
		return true
	end

	return false
end

local function inspect_damager(ped: string): DamageCheck
	local ok_veh, by_veh_raw = safe_call("ENTITY::HAS_ENTITY_BEEN_DAMAGED_BY_ANY_VEHICLE", "h->b", ped)
	local by_veh = (not ok_veh) or (by_veh_raw == true)

	local ok_ped, by_ped_raw = safe_call("ENTITY::HAS_ENTITY_BEEN_DAMAGED_BY_ANY_PED", "h->b", ped)
	local by_ped = (not ok_ped) or (by_ped_raw == true)

	local ok_obj, by_obj_raw = safe_call("ENTITY::HAS_ENTITY_BEEN_DAMAGED_BY_ANY_OBJECT", "h->b", ped)
	local by_obj = (not ok_obj) or (by_obj_raw == true)

	local ok_any, by_any_raw = safe_call("ENTITY::_HAS_ENTITY_BEEN_DAMAGED_BY_ANY_ENTITY", "h->b", ped)
	local by_any = (not ok_any) or (by_any_raw == true)

	-- Vehicle damage is never cigarette self-damage.
	if by_veh then
		return {
			blocked = true,
			by_ped = by_ped,
			by_veh = true,
			by_obj = by_obj,
			by_any = by_any,
			self_dmg = false,
			prop_dmg = false,
			has_last = false,
			recent_ext = false,
		}
	end

	-- Cross-mod guard (InnocentBystander.asi clears GET_LAST_ENTITY_TO_DAMAGE_ENTITY and all 4
	-- HAS_ENTITY_BEEN_DAMAGED_BY_ANY_* flags at 60 Hz, but _GET_ENTITY_MOST_RECENT_DAMAGER reads
	-- separate ECS field [comp+0x80] that survives CLEAR_ENTITY_LAST_DAMAGE_ENTITY).
	local held_prop: string? = nil
	local queried_prop = false
	local function get_held_prop(): string?
		if not queried_prop then
			queried_prop = true
			local ok_prop, prop_ent = safe_call("TASK::_GET_ITEM_INTERACTION_PROP_ENTITY", "h,i32->h", ped, 0)
			if ok_prop and is_valid_handle(prop_ent) then
				held_prop = prop_ent :: string
			end
		end
		return held_prop
	end

	local recent_ext = false
	local ok_rec, recent_damager = safe_call("ENTITY::_GET_ENTITY_MOST_RECENT_DAMAGER", "h->h", ped)
	if not ok_rec then
		recent_ext = true
	elseif is_valid_handle(recent_damager) and recent_damager ~= ped then
		local prop_ent = get_held_prop()
		if prop_ent == nil or recent_damager ~= prop_ent then
			-- Binary-verified 0x04BCECD0->0x018E02C0: arg3=timeWindowMs (i32), arg4=minDamageFraction [0.0..1.0] (f32).
			local ok_hit, hit_recently = safe_call(
				"ENTITY::_HAS_ENTITY_BEEN_DAMAGED_BY_ENTITY_RECENTLY",
				"h,h,i32,f32->b",
				ped,
				recent_damager,
				2000,
				0.0
			)
			if not ok_hit or hit_recently == true then
				recent_ext = true
			end
		end
	end

	if recent_ext then
		return {
			blocked = true,
			by_ped = by_ped,
			by_veh = false,
			by_obj = by_obj,
			by_any = by_any,
			self_dmg = false,
			prop_dmg = false,
			has_last = false,
			recent_ext = true,
		}
	end

	-- No entity damage flags set at all -> clean non-entity HP delta (e.g. consumable drain).
	if not by_ped and not by_obj and not by_any then
		return {
			blocked = false,
			by_ped = false,
			by_veh = false,
			by_obj = false,
			by_any = false,
			self_dmg = false,
			prop_dmg = false,
			has_last = false,
			recent_ext = false,
		}
	end

	-- An entity damage flag IS set. Check whether the damager is the player ped itself
	-- or the held item-interaction prop (cigarette/cigar); reject any other entity!
	local ok_last, last_dmg = safe_call("ENTITY::GET_LAST_ENTITY_TO_DAMAGE_ENTITY", "h->h", ped)
	local has_last = ok_last and is_valid_handle(last_dmg)
	local self_dmg = has_last and (last_dmg == ped)

	local prop_dmg = false
	if has_last and not self_dmg then
		local prop_ent = get_held_prop()
		if prop_ent ~= nil and last_dmg == prop_ent then
			prop_dmg = true
		end
	end

	local blocked = not (self_dmg or prop_dmg)
	return {
		blocked = blocked,
		by_ped = by_ped,
		by_veh = false,
		by_obj = by_obj,
		by_any = by_any,
		self_dmg = self_dmg,
		prop_dmg = prop_dmg,
		has_last = has_last,
		recent_ext = false,
	}
end

local function is_in_hazard_or_combat(ped: string): boolean
	local ok_fire, by_fire = safe_call("FIRE::_IS_ENTITY_BEING_DAMAGED_BY_FIRE", "h->b", ped)
	if not ok_fire or by_fire then
		return true
	end

	local ok_cons, consumed_fire = safe_call("FIRE::_IS_ENTITY_CONSUMED_BY_FIRE", "h->b", ped)
	if not ok_cons or consumed_fire then
		return true
	end

	local ok_combat, in_combat = safe_call("PED::IS_PED_IN_COMBAT", "h,u64,u64->b", ped, NULL_U64, NULL_U64)
	if not ok_combat or in_combat then
		return true
	end

	local ok_melee, in_melee = safe_call("PED::IS_PED_IN_MELEE_COMBAT", "h->b", ped)
	if not ok_melee or in_melee then
		return true
	end

	local ok_shoot, shooting = safe_call("PED::IS_PED_SHOOTING", "h->b", ped)
	if not ok_shoot or shooting then
		return true
	end

	local ok_fall, falling = safe_call("PED::IS_PED_FALLING", "h->b", ped)
	if not ok_fall or falling then
		return true
	end

	local ok_fall_over, falling_over = safe_call("PED::IS_PED_FALLING_OVER", "h->b", ped)
	if not ok_fall_over or falling_over then
		return true
	end

	local ok_ragdoll, ragdoll = safe_call("PED::IS_PED_RAGDOLL", "h->b", ped)
	if not ok_ragdoll or ragdoll then
		return true
	end

	local ok_swim, swimming = safe_call("PED::IS_PED_SWIMMING", "h->b", ped)
	if not ok_swim or swimming then
		return true
	end

	local ok_under, underwater = safe_call("PED::IS_PED_SWIMMING_UNDER_WATER", "h->b", ped)
	if not ok_under or underwater then
		return true
	end

	local ok_water, in_water = safe_call("ENTITY::IS_ENTITY_IN_WATER", "h->b", ped)
	if not ok_water or in_water then
		return true
	end

	if not ALLOW_IN_VEHICLE then
		local ok_veh, in_veh = safe_call("PED::IS_PED_IN_ANY_VEHICLE", "h,b,b,b->b", ped, false, false, false)
		if not ok_veh or in_veh then
			return true
		end
	end

	return false
end

local function read_smoking_context(ped: string): SmokingContext
	-- Primary 1.0.2.1 ped consumable/item-interaction task checks:
	--   TASK::IS_PED_RUNNING_TASK_ITEM_INTERACTION -> CTaskItemInteraction (0x162)
	--   TASK::_IS_PED_RUNNING_ITEM_USE_TASK        -> CTaskUseItem (0x1C3, primary + secondary trees)
	local ok_itask, itask_raw = safe_call("TASK::IS_PED_RUNNING_TASK_ITEM_INTERACTION", "h,b->b", ped, false)
	local item_task = ok_itask and (itask_raw == true)

	local ok_iuse, iuse_raw = safe_call("TASK::_IS_PED_RUNNING_ITEM_USE_TASK", "h,b->b", ped, false)
	local item_use = ok_iuse and (iuse_raw == true)

	local ok_iid, iid_raw = safe_call("TASK::GET_ITEM_INTERACTION_ITEM_ID", "h,b->u32", ped, true)
	local item_id = if ok_iid and is_finite_number(iid_raw) then math.floor(iid_raw :: number) else 0

	local ok_istate, istate_raw = safe_call("TASK::GET_ITEM_INTERACTION_STATE", "h->i32", ped)
	local item_state = if ok_istate and is_finite_number(istate_raw) then math.floor(istate_raw :: number) else 0

	-- Fallback entity & smoking-scenario checks (strictly filtered to verified smoking scenarios
	-- so unrelated scenarios like sitting, showering, drinking, or leaning never trigger no_cig_damage).
	local ok_ient, ient_raw = safe_call("ENTITY::_IS_ENTITY_IN_ITEM_INTERACTION", "h->b", ped)
	local item_ent = ok_ient and (ient_raw == true)

	local ok_scen, using_scen = safe_call("PED::IS_PED_USING_ANY_SCENARIO", "h,b->b", ped, true)
	local scen_using = ok_scen and (using_scen == true)

	local ok_active, active_scen = safe_call("TASK::IS_PED_ACTIVE_IN_SCENARIO", "h,b->b", ped, false)
	local scen_active = ok_active and (active_scen == true)

	local ok_stask, stask_raw = safe_call("TASK::PED_HAS_USE_SCENARIO_TASK", "h->b", ped)
	local scen_task = ok_stask and (stask_raw == true)

	local scen_hash = 0
	local scen_smoking = false
	if scen_using or scen_active or scen_task then
		local ok_sh, sh_raw = safe_call("TASK::_GET_SCENARIO_TYPE_OF_POINT_PED_IS_USING", "h->u32", ped)
		if ok_sh and is_finite_number(sh_raw) then
			scen_hash = math.floor(sh_raw :: number)
			if scen_hash ~= 0 and SMOKING_SCENARIO_HASHES[scen_hash] == true then
				scen_smoking = true
			end
		end
	end

	local active = item_task
		or item_use
		or (item_id ~= 0)
		or (item_state ~= 0)
		or item_ent
		or scen_smoking

	return {
		active = active,
		item_task = item_task,
		item_use = item_use,
		item_id = item_id,
		item_state = item_state,
		item_ent = item_ent,
		scen_using = scen_using,
		scen_active = scen_active,
		scen_task = scen_task,
		scen_hash = scen_hash,
		scen_smoking = scen_smoking,
	}
end

local function log_diagnostic_once(reason: string, drop: number, prev_hp: number, cur_hp: number, ctx: SmokingContext, dmg: DamageCheck)
	if diag_logs_emitted >= MAX_DIAGNOSTIC_LOGS or elapsed_sec < next_diag_log_sec then
		return
	end
	diag_logs_emitted += 1
	next_diag_log_sec = elapsed_sec + DIAGNOSTIC_COOLDOWN_SEC
	vise.log(
		string.format(
			"[no_cig_damage] diag(%s): drop=%d (%d->%d) itask=%s iuse=%s iid=0x%X istate=%d ient=%s scen=%s/%s/%s(0x%X,smoke=%s) dmg(ped=%s,veh=%s,obj=%s,any=%s,self=%s,prop=%s,has_last=%s,recent_ext=%s)",
			reason,
			drop,
			prev_hp,
			cur_hp,
			tostring(ctx.item_task),
			tostring(ctx.item_use),
			ctx.item_id,
			ctx.item_state,
			tostring(ctx.item_ent),
			tostring(ctx.scen_using),
			tostring(ctx.scen_active),
			tostring(ctx.scen_task),
			ctx.scen_hash,
			tostring(ctx.scen_smoking),
			tostring(dmg.by_ped),
			tostring(dmg.by_veh),
			tostring(dmg.by_obj),
			tostring(dmg.by_any),
			tostring(dmg.self_dmg),
			tostring(dmg.prop_dmg),
			tostring(dmg.has_last),
			tostring(dmg.recent_ext)
		)
	)
end

local function tick(dt: number)
	local step_dt = if is_finite_number(dt) and dt > 0.0 then math.min(dt, 0.25) else (1.0 / 60.0)

	-- 1. Gate on active gameplay (fail-closed on loading screens, player switches, cutscenes, menus).
	local ok_load, loading = safe_call("DLC::GET_IS_LOADING_SCREEN_ACTIVE", "->b")
	if not ok_load or loading then
		reset_tracking()
		return
	end

	-- Pause Menu / Photo Mode gate: freeze elapsed_sec and skip smoking checks while paused.
	local ok_pf, pause_flags = safe_call("MISC::_GET_PAUSE_STATE_FLAGS", "->u32")
	if ok_pf and is_finite_number(pause_flags) and math.floor(pause_flags :: number) ~= 0 then
		return
	end

	elapsed_sec += step_dt

	local ok_sw, switching = safe_call("STREAMING::IS_PLAYER_SWITCH_IN_PROGRESS", "->b")
	if ok_sw and switching then
		reset_tracking()
		return
	end

	local ok_cut, in_cutscene = safe_call("ANIMSCENE::_IS_CUTSCENE_PLAYING", "->b")
	if not ok_cut or in_cutscene then
		reset_tracking()
		return
	end

	if SKIP_DURING_MISSION_INVENTORY and is_mission_active() then
		reset_tracking()
		return
	end

	local ok_idx, player_idx = safe_call("PLAYER::GET_PLAYER_INDEX", "->i32")
	if not ok_idx or not is_finite_number(player_idx) then
		reset_tracking()
		return
	end

	local ok_playing, is_playing = safe_call("PLAYER::IS_PLAYER_PLAYING", "i32->b", player_idx)
	if not ok_playing or not is_playing then
		reset_tracking()
		return
	end

	-- 2. Resolve player ped handle and confirm entity validity.
	local ok_ped, ped = safe_call("PLAYER::PLAYER_PED_ID", "->h")
	if not ok_ped or not is_valid_handle(ped) then
		reset_tracking()
		return
	end

	local ok_exists, ped_exists = safe_call("ENTITY::DOES_ENTITY_EXIST", "h->b", ped)
	if not ok_exists or not ped_exists then
		reset_tracking()
		return
	end

	-- 3. Never touch dead, dying, or fatally injured peds.
	if is_ped_dead_or_invalid(ped) then
		reset_tracking()
		return
	end

	-- 3b. Early vehicle exit when in-vehicle refunds are disabled (skips all smoking + hazard natives while driving).
	if not ALLOW_IN_VEHICLE then
		local ok_veh, in_veh = safe_call("PED::IS_PED_IN_ANY_VEHICLE", "h,b,b,b->b", ped, false, false, false)
		if not ok_veh or in_veh then
			reset_tracking()
			return
		end
	end

	-- 4. Read current health.
	local ok_hp, raw_hp = safe_call("ENTITY::GET_ENTITY_HEALTH", "h->i32", ped)
	if not ok_hp or not is_finite_number(raw_hp) then
		reset_tracking()
		return
	end
	local cur_hp = math.floor(raw_hp :: number)
	if cur_hp <= 0 then
		reset_tracking()
		return
	end

	-- 5. Read smoking/consumable context (item tasks + item ID/state + scenario).
	local ctx = read_smoking_context(ped)

	-- Sync cleanly on first valid tick or protagonist/ped switch.
	if tracked_ped ~= ped or last_hp == nil then
		tracked_ped = ped
		last_hp = cur_hp
		was_in_smoking_context = ctx.active
		context_grace_until_sec = if ctx.active then (elapsed_sec + POST_CONTEXT_GRACE_SEC) else 0.0
		session_refunded_hp = 0
		return
	end

	local prev_hp = last_hp :: number
	local drop = prev_hp - cur_hp
	local grace_active_now = elapsed_sec <= context_grace_until_sec

	-- Fast path: when idle (no smoking context, no active grace window, no refundable drop),
	-- skip the 11 combat/hazard native queries completely.
	if not ctx.active and not grace_active_now and (drop <= 0 or drop > MAX_TICK_DAMAGE_REFUND) then
		session_refunded_hp = 0
		was_in_smoking_context = false
		last_hp = cur_hp
		return
	end

	local hazard_or_combat = is_in_hazard_or_combat(ped)

	-- Track smoking-session transitions and grace window.
	-- Never call CLEAR_ENTITY_LAST_DAMAGE_ENTITY on entry: wiping engine damage history breaks
	-- cross-mod attribution in CriminalProfileRework and fair_cops.
	if ctx.active then
		if not was_in_smoking_context then
			session_refunded_hp = 0
		end
		context_grace_until_sec = if hazard_or_combat then 0.0 else (elapsed_sec + POST_CONTEXT_GRACE_SEC)
	else
		if hazard_or_combat then
			context_grace_until_sec = 0.0
		end
		if elapsed_sec > context_grace_until_sec then
			session_refunded_hp = 0
		end
	end
	was_in_smoking_context = ctx.active

	local in_context_or_grace = ctx.active or (elapsed_sec <= context_grace_until_sec)

	-- 6. If health did not decrease, just track the new baseline.
	if drop <= 0 then
		last_hp = cur_hp
		return
	end

	-- 7. Never refund if in combat/hazard or drop exceeds smoking bounds.
	if hazard_or_combat then
		last_hp = cur_hp
		return
	end

	if drop > MAX_TICK_DAMAGE_REFUND then
		last_hp = cur_hp
		return
	end

	local dmg = inspect_damager(ped)
	if dmg.blocked then
		if in_context_or_grace then
			log_diagnostic_once("external_damager_in_ctx", drop, prev_hp, cur_hp, ctx, dmg)
		end
		last_hp = cur_hp
		return
	end

	if not in_context_or_grace then
		-- Non-spammy diagnostic trace for small non-hostile self-damage outside detected context.
		log_diagnostic_once("no_context", drop, prev_hp, cur_hp, ctx, dmg)
		last_hp = cur_hp
		return
	end

	-- 8. Enforce per-session refund cap so a stuck context flag can never become god-mode.
	local remaining_budget = MAX_SESSION_REFUND - session_refunded_hp
	if remaining_budget <= 0 then
		last_hp = cur_hp
		return
	end

	local refund = math.min(drop, remaining_budget)
	local target_hp = cur_hp + refund

	local ok_max, raw_max_hp = safe_call("ENTITY::GET_ENTITY_MAX_HEALTH", "h->i32", ped)
	if ok_max and is_finite_number(raw_max_hp) and (raw_max_hp :: number) > 0 then
		target_hp = clamp_int(target_hp, cur_hp, math.floor(raw_max_hp :: number))
	end

	if target_hp <= cur_hp then
		last_hp = cur_hp
		return
	end

	local set_ok = safe_call(
		"ENTITY::SET_ENTITY_HEALTH",
		"h,i32,u64,u64,b,b->",
		ped,
		target_hp,
		NULL_U64,
		NULL_U64,
		false,
		false
	)
	if set_ok then
		-- If smoking recorded self/prop damage, clear it so a later real attack is still caught.
		if dmg.self_dmg or dmg.prop_dmg then
			safe_call("ENTITY::CLEAR_ENTITY_LAST_DAMAGE_ENTITY", "h->", ped)
		end
		session_refunded_hp += (target_hp - cur_hp)
		last_hp = target_hp
		if LOG_SMOKING_DETECTION and not logged_first_refund then
			logged_first_refund = true
			vise.log(
				string.format(
					"[no_cig_damage] refunded first smoking tick: drop=%d (%d->%d, restored=%d) itask=%s iuse=%s iid=0x%X istate=%d ient=%s scen=%s/%s/%s self=%s prop=%s",
					drop,
					prev_hp,
					cur_hp,
					target_hp,
					tostring(ctx.item_task),
					tostring(ctx.item_use),
					ctx.item_id,
					ctx.item_state,
					tostring(ctx.item_ent),
					tostring(ctx.scen_using),
					tostring(ctx.scen_active),
					tostring(ctx.scen_task),
					tostring(dmg.self_dmg),
					tostring(dmg.prop_dmg)
				)
			)
		end
	else
		last_hp = cur_hp
	end
end

vise.log(
	string.format(
		"[no_cig_damage] loaded (max_tick_refund=%d, max_session_refund=%d, grace=%.2fs, allow_in_vehicle=%s, mission_safe=%s, diag_cap=%d)",
		MAX_TICK_DAMAGE_REFUND,
		MAX_SESSION_REFUND,
		POST_CONTEXT_GRACE_SEC,
		tostring(ALLOW_IN_VEHICLE),
		tostring(SKIP_DURING_MISSION_INVENTORY),
		MAX_DIAGNOSTIC_LOGS
	)
)

vise.on_tick(function(dt: number)
	local ok, err = pcall(tick, dt)
	if not ok then
		warn_throttled("tick", err)
		reset_tracking()
	end
end)

vise.on_unload(function(reason: string)
	reset_tracking()
	logged_first_refund = false
	diag_logs_emitted = 0
	vise.log("[no_cig_damage] unloaded (reason=" .. tostring(reason) .. ")")
end)
