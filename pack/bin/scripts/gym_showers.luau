-- gym_showers.luau -- Working interactive gym & club showers for GTA VI (1.0.2.1)
-- Runtime-only VISE Luau mod (no save-file writes, no new hotkeys — uses PromptHub).
--
-- Features:
-- - Auto-detects gym/club/beach shower fixtures via verified MM3-64 model hashes +
--   captured stall signatures across interiors (with exact logged stall fallbacks).
-- - Shows contextual PromptHub prompt ("Take shower" / "Turn off shower") with zero hotkey bloat.
-- - Spawns looped water spray PTFX directly at the showerhead 3D nozzle (fail-closed if asset
--   is unavailable in streaming dictionary) and plays spatialized looping water audio via
--   vise.audio.play_at + vise.audio.listener tracking.
-- - Ramps ped wetness & hair wetness cleanly and washes off blood, dirt, sweat, and zone decals.
-- - Coordinates seamlessly with shower_cam_unlock.luau via vise.events ("gym_showers:state").
-- - Cleans up PTFX handles, audio, PromptHub claims, and temporary volumes/itemsets immediately on
--   walking away, combat, damage, death, vehicle entry, mission, cutscene, character switch, or unload.

local PromptHub = require("prompt_hub")

local LOG_PREFIX = "[gym_showers] "
local SOUND_PATH = "gym_showers/shower_loop.wav"

local VOL_SPHERE_HASH = 0xE63A0D71 -- joaat("volSphere")
local ENTITY_TYPE_OBJECT = 3 -- verified GTA VI ENTITY::_GET_ENTITY_ALL_IN_VOLUME object filter

local PERSCHAR_JASON = 0x072B3FF4
local PERSCHAR_LUCIA = 0xD058819F

-- Prompt / spatial tuning
local SCAN_INTERVAL_SEC = 0.35
local SCAN_RADIUS_M = 4.5
local MAX_SCAN_ITEMS = 64
local PROMPT_RANGE_M = 1.00
local AUTO_EXIT_DIST_M = 1.50
local MAX_SHOWER_DURATION_SEC = 120.0
local CLEAN_INTERVAL_SEC = 0.45
local HEARTBEAT_INTERVAL_SEC = 0.75
local WETNESS_RAMP_SEC = 3.5
local MAX_WETNESS = 0.92
local DRY_FADE_TARGET = 0.25
local MIN_NOZZLE_ABOVE_FEET_M = 0.95
local SHOWER_OUTFIT_HASH = 0xA714BF1A -- verified GTA VI 1.0.2.1 vanilla safehouse shower outfit (Modmee dressgate-compatible)

-- Verified GTA VI 1.0.2.1 core PTFX dictionary & shower effect hashes (extracted from data.rpf).
local PTFX_DICT_CANDIDATES = {
	0xC27BFEA1, -- joaat("core") — resident core PTFX dictionary in 1.0.2.1
}
local PTFX_WATER_CANDIDATES = {
	0x0F651096, -- joaat("scr_liquid_water_shower")
	0xF2969EE4, -- joaat("anm_liquid_water_shower")
	0x53D94B73, -- joaat("scr_liquid_water_shower_drops")
	0x3B89BC51, -- joaat("ent_anm_liquid_shower_beach")
	0xFD97BCC3, -- joaat("ent_amb_shower_drops")
}
local PTFX_STEAM_CANDIDATES = {
	0x5D233E69, -- joaat("anm_steam_shower")
	0xE23C7270, -- joaat("scr_liquid_water_shower_steam_mist")
	0x75DB2215, -- joaat("anm_steam_shower_mist")
}

-- Exclude player-worn attachments, ceiling lights, and global engine camera/light proxies.
local EXCLUDED_MODELS: { [string]: boolean } = {
	["0X434E1BC44DCEAB01"] = true, -- ceiling light emitter co-located with prop_am_light_ceiling_recessed_02a (NOT a showerhead!) -- vise-validate: model-hash
	["0XA5F6DAD5DEBD5461"] = true, -- prop_am_light_ceiling_recessed_02a -- vise-validate: model-hash
	["0XC6FA8AA85ABC6724"] = true, -- hardcoded game engine proxy (RVA 0x035CC1EE) -- vise-validate: model-hash
	["0X2DF6DCC030BA4177"] = true, -- player-worn attachment (~0.14m from player) -- vise-validate: model-hash
	["0X1B97E07448C99A4D"] = true, -- player-worn attachment (d=0.00m) -- vise-validate: model-hash
	["0X8D28A90E1DA5D260"] = true, -- player-worn attachment (d=0.00m) -- vise-validate: model-hash
	["0XAF1C624C4834319E"] = true, -- player-worn attachment Lucia (~0.16m) -- vise-validate: model-hash
	["0XFD8826F9926DCB1C"] = true, -- generic light emitter proxy -- vise-validate: model-hash
}

-- Tier 1 dedicated shower fixtures mapped to nozzle vertical offset from prop pivot.
local PRIMARY_SHOWER_PROPS: { [string]: { offset_z: number, label: string, needs_clutter: boolean? } } = {
	["0XBFC97A94C006BBE8"] = { offset_z = -0.50, label = "overhead_shower_B" }, -- Spots #2,#3 communal gym shower -- vise-validate: model-hash
	["0X8AB599A425F7F1DC"] = { offset_z = 2.05, label = "prop_am_beach_shower_01a" }, -- Beach shower -- vise-validate: model-hash
	["0XFDF025C8D27E98F1"] = { offset_z = 2.05, label = "prop_beachshower_wash" }, -- Beach shower wash -- vise-validate: model-hash
}

-- Tier 2 co-located wall/stall knob & valve fixtures (strictly requires bathroom clutter + <=1.0m distance).
local SECONDARY_STALL_PROPS: { [string]: { offset_z: number, label: string } } = {
	["0XEC4EA4D03B1F27EA"] = { offset_z = 0.65, label = "stall_wall_fixture" }, -- Spots #10,#11 (z=3.78, floor+1.59m) -- vise-validate: model-hash
	["0X949C31E3A13272A2"] = { offset_z = 2.20, label = "stall_enclosure_A" }, -- Spots #6,#7,#15 (floor pivot) -- vise-validate: model-hash
	["0XBC8C7852750D8B19"] = { offset_z = 2.20, label = "stall_enclosure_B" }, -- Spots #6,#7,#15 (floor pivot) -- vise-validate: model-hash
	["0XC9805472AA5E4997"] = { offset_z = 2.25, label = "communal_stall_anchor" }, -- Spots #2,#3 (floor pivot) -- vise-validate: model-hash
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
	["0X72A819FADB1029E7"] = true, -- Spots #10,#11 locker bench/fixture -- vise-validate: model-hash
	["0XFBEB5D6E37BCABCF"] = true, -- Spots #4,#5 bathroom fixture -- vise-validate: model-hash
}

-- Verified fallback shower stall coordinates captured in docs/spot-captures-analysis.md.
type FallbackSpot = {
	id: string,
	room_key: number?,
	stand_x: number,
	stand_y: number,
	stand_z: number,
	head_x: number,
	head_y: number,
	head_z: number,
}

local FALLBACK_SPOTS: { FallbackSpot } = {
	{ id = "spot2_gym_locker_a", room_key = 0xB785CAC8, stand_x = 1408.167, stand_y = 1735.879, stand_z = 7.328, head_x = 1408.12, head_y = 1736.12, head_z = 8.48 },
	{ id = "spot3_gym_locker_b", room_key = 0xB785CAC8, stand_x = 1406.688, stand_y = 1735.885, stand_z = 7.328, head_x = 1406.67, head_y = 1736.12, head_z = 8.48 },
	{ id = "spot6_venue_shower_a", room_key = 0xF5498857, stand_x = 1485.868, stand_y = 2643.384, stand_z = 23.087, head_x = 1485.82, head_y = 2643.35, head_z = 24.22 },
	{ id = "spot7_venue_shower_b", room_key = 0x0393A4EB, stand_x = 1489.567, stand_y = 2640.114, stand_z = 23.087, head_x = 1489.52, head_y = 2640.10, head_z = 24.22 },
	{ id = "spot10_spa_shower_a", room_key = 0x10BC07D0, stand_x = -357.675, stand_y = 1501.446, stand_z = 3.218, head_x = -357.65, head_y = 1501.35, head_z = 4.35 },
	{ id = "spot11_spa_shower_b", room_key = 0x10BC07D0, stand_x = -356.334, stand_y = 1500.959, stand_z = 3.218, head_x = -356.38, head_y = 1500.90, head_z = 4.35 },
	{ id = "spot12_club_shower_a", room_key = 0x9F506139, stand_x = -845.821, stand_y = -558.453, stand_z = 2.998, head_x = -845.78, head_y = -558.42, head_z = 4.13 },
	{ id = "spot15_penthouse_shower", room_key = 0xE8B17F65, stand_x = -1028.142, stand_y = -976.863, stand_z = 36.532, head_x = -1028.10, head_y = -976.92, head_z = 37.67 },
}

local NULL_U64 = "0x0000000000000000"
local ZERO_HANDLE = string.rep("\0", 16)

type ShowerCandidate = {
	id: string,
	head_x: number,
	head_y: number,
	head_z: number,
	prompt_x: number,
	prompt_y: number,
	prompt_z: number,
	dist_2d: number,
	source: string,
}

local elapsed_sec = 0.0
local next_scan_sec = SCAN_INTERVAL_SEC
local next_warn_sec = 0.0
local active = false
local active_head_x = 0.0
local active_head_y = 0.0
local active_head_z = 0.0
local active_started_sec = 0.0
local next_clean_sec = 0.0
local next_heartbeat_sec = 0.0
local active_ptfx_handle: number? = nil
local active_steam_handle: number? = nil
local ptfx_dict_hash: number? = nil
local ptfx_requested = false
local ptfx_failed = false
local steam_failed = false
local active_audio_id: number? = nil
local audio_failed = false
local outfit_swapped = false
local saved_outfit_who = 0
local saved_outfit_hash = 0
local current_candidate: ShowerCandidate? = nil
local tracked_ped: string? = nil
local prev_health: number? = nil
local prev_damaged_by_ped = false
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

local function safe_call(name: string, sig: string, ...: any): (boolean, ...any)
	local ok, r1, r2, r3, r4 = pcall(vise.native.call, name, sig, ...)
	if not ok then
		log_warn(name .. " failed: " .. tostring(r1))
		return false, nil
	end
	return true, r1, r2, r3, r4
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
	stop_single_ptfx(wh, allow_natives)
	stop_single_ptfx(sh, allow_natives)
end

local function undress_for_shower(player_idx: number)
	if outfit_swapped then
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
	if safe_call("PERSCHAR::_SET_ACTIVE_PERSCHAR_OUTFIT_HASH", "u32,u32,b->", who, SHOWER_OUTFIT_HASH, false) then
		saved_outfit_who = who
		saved_outfit_hash = cur_hash
		outfit_swapped = true
		log_info(string.format("undressed via vanilla shower outfit 0x%08X (saved prev=0x%08X)", SHOWER_OUTFIT_HASH, cur_hash))
	end
end

local function restore_saved_outfit(allow_natives: boolean)
	if not outfit_swapped then
		return
	end
	local who = saved_outfit_who
	local prev_hash = saved_outfit_hash
	outfit_swapped = false
	saved_outfit_who = 0
	saved_outfit_hash = 0
	if allow_natives and who ~= 0 and prev_hash ~= 0 then
		safe_call("PERSCHAR::_SET_ACTIVE_PERSCHAR_OUTFIT_HASH", "u32,u32,b->", who, prev_hash, false)
		log_info(string.format("re-dressed to saved outfit 0x%08X", prev_hash))
	end
end

local function stop_audio()
	if active_audio_id == nil then
		return
	end
	local aid = active_audio_id
	active_audio_id = nil
	if vise and vise.audio and vise.audio.stop then
		pcall(vise.audio.stop, aid)
	end
end

local function stop_shower(reason: string?, allow_natives: boolean)
	local was_active = active
	stop_ptfx(allow_natives)
	stop_audio()
	restore_saved_outfit(allow_natives)
	active = false
	next_heartbeat_sec = 0.0
	prev_damaged_by_ped = false
	ptfx_requested = false
	ptfx_dict_hash = nil
	ptfx_failed = false
	steam_failed = false
	audio_failed = false
	if was_active then
		if allow_natives and tracked_ped ~= nil then
			local ok_ex, exists = safe_call("ENTITY::DOES_ENTITY_EXIST", "h->b", tracked_ped)
			if ok_ex and exists == true then
				safe_call("PED::_SET_PED_WETNESS_FADE_TARGET", "h,f32->", tracked_ped, DRY_FADE_TARGET)
			end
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

local function ensure_ptfx_running()
	if ptfx_failed and steam_failed then
		return
	end

	-- Request resident core dictionary once until confirmed loaded.
	if not ptfx_requested then
		ptfx_requested = true
		for _, dict in ipairs(PTFX_DICT_CANDIDATES) do
			safe_call("STREAMING::REQUEST_NAMED_PTFX_ASSET", "u32->", dict)
		end
	end

	if ptfx_dict_hash == nil then
		for _, dict in ipairs(PTFX_DICT_CANDIDATES) do
			local ok_ld, loaded = safe_call("STREAMING::HAS_NAMED_PTFX_ASSET_LOADED", "u32->b", dict)
			if ok_ld and loaded == true then
				ptfx_dict_hash = dict
				break
			end
		end
	end

	if ptfx_dict_hash == nil then
		return
	end

	-- 1. Water shower stream at showerhead nozzle.
	if not ptfx_failed then
		local water_alive = false
		if active_ptfx_handle ~= nil then
			local ok_ex, exists = safe_call("GRAPHICS::DOES_PARTICLE_FX_LOOPED_EXIST", "i32->b", active_ptfx_handle)
			if ok_ex and exists == true then
				water_alive = true
			else
				active_ptfx_handle = nil
			end
		end
		if not water_alive then
			local started = false
			for _, eff in ipairs(PTFX_WATER_CANDIDATES) do
				safe_call("GRAPHICS::USE_PARTICLE_FX_ASSET", "u32->", ptfx_dict_hash)
				local ok_st, h_raw = safe_call(
					"GRAPHICS::_START_PTFX_LOOPED_AT_COORD",
					"i32,v3,v3,f32,b,b,b,b,i32->i32",
					to_i32(eff),
					active_head_x,
					active_head_y,
					active_head_z,
					0.0,
					0.0,
					0.0,
					1.0,
					false,
					false,
					false,
					false,
					0
				)
				if ok_st and is_finite_number(h_raw) and math.floor(h_raw :: number) > 0 then
					active_ptfx_handle = math.floor(h_raw :: number)
					log_info(string.format("PTFX started (dict=0x%08X eff=0x%08X handle=%d)", ptfx_dict_hash :: number, eff, active_ptfx_handle :: number))
					started = true
					break
				end
			end
			if not started then
				ptfx_failed = true
				log_info("water PTFX unavailable for current streaming dict; continuing with wetness + spatialized audio")
			end
		end
	end

	-- 2. Secondary shower steam mist inside stall.
	if not steam_failed then
		local steam_alive = false
		if active_steam_handle ~= nil then
			local ok_ex, exists = safe_call("GRAPHICS::DOES_PARTICLE_FX_LOOPED_EXIST", "i32->b", active_steam_handle)
			if ok_ex and exists == true then
				steam_alive = true
			else
				active_steam_handle = nil
			end
		end
		if not steam_alive then
			local started = false
			for _, eff in ipairs(PTFX_STEAM_CANDIDATES) do
				safe_call("GRAPHICS::USE_PARTICLE_FX_ASSET", "u32->", ptfx_dict_hash)
				local ok_st, h_raw = safe_call(
					"GRAPHICS::_START_PTFX_LOOPED_AT_COORD",
					"i32,v3,v3,f32,b,b,b,b,i32->i32",
					to_i32(eff),
					active_head_x,
					active_head_y,
					active_head_z - 0.55,
					0.0,
					0.0,
					0.0,
					0.85,
					false,
					false,
					false,
					false,
					0
				)
				if ok_st and is_finite_number(h_raw) and math.floor(h_raw :: number) > 0 then
					active_steam_handle = math.floor(h_raw :: number)
					started = true
					break
				end
			end
			if not started then
				steam_failed = true
			end
		end
	end
end

local function ensure_audio_running(px: number, py: number, pz: number, hdg_rad: number)
	if audio_failed or not vise or not vise.audio then
		return
	end
	if type(vise.audio.listener) == "function" then
		-- Verified in vise-luau.asi: vise.audio.listener expects heading in DEGREES (multiplies by pi/180),
		-- whereas ENTITY::GET_ENTITY_HEADING returns RADIANS in GTA VI 1.0.2.1.
		local heading_deg = (math.deg(hdg_rad) % 360.0 + 360.0) % 360.0
		pcall(vise.audio.listener, px, py, pz, heading_deg)
	end
	if active_audio_id ~= nil then
		if type(vise.audio.playing) == "function" then
			local ok_p, is_playing = pcall(vise.audio.playing, active_audio_id)
			if ok_p and is_playing == true then
				return
			end
		end
		active_audio_id = nil
	end
	if type(vise.audio.play_at) == "function" then
		local ok_a, id_raw = pcall(vise.audio.play_at, SOUND_PATH, active_head_x, active_head_y, active_head_z, {
			volume = 0.62,
			near = 1.4,
			far = 9.0,
		})
		if ok_a and is_finite_number(id_raw) then
			active_audio_id = math.floor(id_raw :: number)
		else
			audio_failed = true
			log_info("spatial audio not playing (" .. SOUND_PATH .. "); continuing silently")
		end
	end
end

local function destroy_scan_resources(vol: number, itemset: number)
	if itemset ~= 0 then
		pcall(vise.native.call, "ITEMSETS::DESTROY_ITEMSET", "i32->", itemset)
	end
	if vol ~= -1 then
		pcall(vise.native.call, "VOLUME::DELETE_VOLUME", "i32->", vol)
	end
end

local function scan_nearest_shower(px: number, py: number, pz: number, interior_id: number, room_key: number): ShowerCandidate?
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
								local dx = (ox :: number) - px
								local dy = (oy :: number) - py
								local d2 = math.sqrt(dx * dx + dy * dy)
								local d3 = math.sqrt(dx * dx + dy * dy + ((oz :: number) - pz) * ((oz :: number) - pz))

								if d3 > 0.35 then
									if BATHROOM_CLUTTER_PROPS[model] and d2 <= 4.0 then
										bath_clutter_near = true
									end

									local p_info = PRIMARY_SHOWER_PROPS[model]
									if p_info ~= nil and (interior_id ~= 0 or model == "0X8AB599A425F7F1DC" or model == "0XFDF025C8D27E98F1") then -- vise-validate: model-hash
										local nozzle_z = math.max(pz + MIN_NOZZLE_ABOVE_FEET_M, (oz :: number) + p_info.offset_z)
										local cand: ShowerCandidate = {
											id = "prop:" .. model,
											head_x = ox :: number,
											head_y = oy :: number,
											head_z = nozzle_z,
											prompt_x = ox :: number,
											prompt_y = oy :: number,
											prompt_z = pz + 0.15,
											dist_2d = d2,
											source = p_info.label,
										}
										if p_info.needs_clutter == true then
											if best_primary_clutter == nil or d2 < (best_primary_clutter :: ShowerCandidate).dist_2d then
												best_primary_clutter = cand
											end
										else
											if best_primary_direct == nil or d2 < (best_primary_direct :: ShowerCandidate).dist_2d then
												best_primary_direct = cand
											end
										end
									end

									local s_info = SECONDARY_STALL_PROPS[model]
									if s_info ~= nil and interior_id ~= 0 then
										local nozzle_z = math.max(pz + MIN_NOZZLE_ABOVE_FEET_M, (oz :: number) + s_info.offset_z)
										if best_secondary == nil or d2 < (best_secondary :: ShowerCandidate).dist_2d then
											best_secondary = {
												id = "stall:" .. model,
												head_x = ox :: number,
												head_y = oy :: number,
												head_z = nozzle_z,
												prompt_x = ox :: number,
												prompt_y = oy :: number,
												prompt_z = pz + 0.15,
												dist_2d = d2,
												source = s_info.label,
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

	-- Prefer dedicated shower fixtures; require bath_clutter_near & tight PROMPT_RANGE_M (1.0m) on Tier 2 stall props.
	if best_primary_direct ~= nil and (best_primary_direct :: ShowerCandidate).dist_2d <= PROMPT_RANGE_M then
		return best_primary_direct
	end
	if bath_clutter_near and best_primary_clutter ~= nil and (best_primary_clutter :: ShowerCandidate).dist_2d <= PROMPT_RANGE_M then
		return best_primary_clutter
	end
	if bath_clutter_near and best_secondary ~= nil and (best_secondary :: ShowerCandidate).dist_2d <= PROMPT_RANGE_M then
		return best_secondary
	end

	-- Tier 3: exact fallback stalls from captured gym/venue interiors when inside matching room (or near clutter).
	if interior_id ~= 0 then
		local best_fb: ShowerCandidate? = nil
		for _, fb in ipairs(FALLBACK_SPOTS) do
			if fb.room_key == nil or fb.room_key == room_key or bath_clutter_near then
				local dz = math.abs(pz - fb.stand_z)
				local dx = px - fb.stand_x
				local dy = py - fb.stand_y
				local d2 = math.sqrt(dx * dx + dy * dy)
				if dz <= 1.8 and d2 <= PROMPT_RANGE_M then
					if best_fb == nil or d2 < (best_fb :: ShowerCandidate).dist_2d then
						best_fb = {
							id = fb.id,
							head_x = fb.head_x,
							head_y = fb.head_y,
							head_z = fb.head_z,
							prompt_x = fb.stand_x,
							prompt_y = fb.stand_y,
							prompt_z = fb.stand_z + 0.15,
							dist_2d = d2,
							source = fb.id,
						}
					end
				end
			end
		end
		if best_fb ~= nil then
			return best_fb
		end
	end

	return nil
end

local function start_shower(cand: ShowerCandidate, ped: string, player_idx: number)
	active = true
	active_head_x = cand.head_x
	active_head_y = cand.head_y
	active_head_z = cand.head_z
	active_started_sec = elapsed_sec
	next_clean_sec = elapsed_sec
	next_heartbeat_sec = elapsed_sec + HEARTBEAT_INTERVAL_SEC
	ptfx_requested = false
	ptfx_dict_hash = nil
	ptfx_failed = false
	steam_failed = false
	audio_failed = false
	-- Clear sticky prior-session damage flag & latch baseline so Frame 1 never falsely aborts.
	safe_call("ENTITY::CLEAR_ENTITY_LAST_DAMAGE_ENTITY", "h->", ped)
	local ok_hp, hp_raw = safe_call("ENTITY::GET_ENTITY_HEALTH", "h->i32", ped)
	prev_health = if ok_hp and is_finite_number(hp_raw) then math.floor(hp_raw :: number) else nil
	local ok_dmg, by_ped = safe_call("ENTITY::HAS_ENTITY_BEEN_DAMAGED_BY_ANY_PED", "h->b", ped)
	prev_damaged_by_ped = ok_dmg and by_ped == true
	undress_for_shower(player_idx)
	emit_shower_event(true)
	apply_cleanliness(ped, player_idx, 0.20)
	ensure_ptfx_running()
	log_info(string.format("shower started (%s at %.2f, %.2f, %.2f)", cand.source, cand.head_x, cand.head_y, cand.head_z))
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
			return active or (current_candidate ~= nil and (current_candidate :: ShowerCandidate).dist_2d <= PROMPT_RANGE_M)
		end,
		on_press = function()
			if active then
				stop_shower("prompt_off", true)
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

local function reset_tracking(reason: string?, allow_natives: boolean)
	stop_shower(reason, allow_natives)
	current_candidate = nil
	tracked_ped = nil
	prev_health = nil
	prev_damaged_by_ped = false
	next_scan_sec = elapsed_sec + SCAN_INTERVAL_SEC
end

local function tick_prompt_hub(step_dt: number)
	local want_prompt = active or (current_candidate ~= nil)
	if want_prompt or prompt_was_active or prompt_handle ~= nil then
		if want_prompt then
			register_prompt_once()
		end
		if prompt_handle ~= nil then
			if active then
				prompt_handle:set_pos(active_head_x, active_head_y, active_head_z - 1.25)
				prompt_handle:set_text("Turn off shower")
				prompt_handle:set_enabled(true)
			elseif current_candidate ~= nil then
				local c = current_candidate :: ShowerCandidate
				prompt_handle:set_pos(c.prompt_x, c.prompt_y, c.prompt_z)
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
	--    vehicles, combat, ragdoll, water/swimming, or invalid player.
	local ok_load, loading = safe_call("DLC::GET_IS_LOADING_SCREEN_ACTIVE", "->b")
	if not ok_load or loading == true then
		reset_tracking("loading", true)
		tick_prompt_hub(step_dt)
		return
	end

	local ok_sw, switching = safe_call("STREAMING::IS_PLAYER_SWITCH_IN_PROGRESS", "->b")
	if ok_sw and switching == true then
		reset_tracking("player_switch", true)
		tick_prompt_hub(step_dt)
		return
	end

	local ok_cut, in_cutscene = safe_call("ANIMSCENE::_IS_CUTSCENE_PLAYING", "->b")
	if not ok_cut or in_cutscene == true then
		reset_tracking("cutscene", true)
		tick_prompt_hub(step_dt)
		return
	end

	if is_mission_active() then
		reset_tracking("mission", true)
		tick_prompt_hub(step_dt)
		return
	end

	local ok_idx, pidx_raw = safe_call("PLAYER::GET_PLAYER_INDEX", "->i32")
	if not ok_idx or not is_finite_number(pidx_raw) then
		reset_tracking("no_player", true)
		tick_prompt_hub(step_dt)
		return
	end
	local player_idx = math.floor(pidx_raw :: number)

	local ok_play, playing = safe_call("PLAYER::IS_PLAYER_PLAYING", "i32->b", player_idx)
	if not ok_play or playing ~= true then
		reset_tracking("not_playing", true)
		tick_prompt_hub(step_dt)
		return
	end

	local ok_ped, ped = safe_call("PLAYER::PLAYER_PED_ID", "->h")
	if not ok_ped or not is_valid_handle(ped) then
		reset_tracking("no_ped", true)
		tick_prompt_hub(step_dt)
		return
	end

	local ok_ex, exists = safe_call("ENTITY::DOES_ENTITY_EXIST", "h->b", ped)
	if not ok_ex or exists ~= true then
		reset_tracking("ped_missing", true)
		tick_prompt_hub(step_dt)
		return
	end

	local ok_dead, dead = safe_call("ENTITY::IS_ENTITY_DEAD", "h->b", ped)
	if not ok_dead or dead == true then
		reset_tracking("ped_dead", true)
		tick_prompt_hub(step_dt)
		return
	end

	local ok_vis, visible = safe_call("ENTITY::IS_ENTITY_VISIBLE", "h->b", ped)
	if not ok_vis or visible ~= true then
		reset_tracking("ped_hidden", true)
		tick_prompt_hub(step_dt)
		return
	end

	local ok_veh, in_veh = safe_call("PED::IS_PED_IN_ANY_VEHICLE", "h,b,b,b->b", ped, false, false, false)
	if not ok_veh or in_veh == true then
		reset_tracking("vehicle", true)
		tick_prompt_hub(step_dt)
		return
	end

	local ok_cmb, in_combat = safe_call("PED::IS_PED_IN_COMBAT", "h,u64,u64->b", ped, NULL_U64, NULL_U64)
	if ok_cmb and in_combat == true then
		reset_tracking("combat", true)
		tick_prompt_hub(step_dt)
		return
	end

	local ok_rag, ragdoll = safe_call("PED::IS_PED_RAGDOLL", "h->b", ped)
	if ok_rag and ragdoll == true then
		reset_tracking("ragdoll", true)
		tick_prompt_hub(step_dt)
		return
	end

	local ok_wat, in_water = safe_call("ENTITY::IS_ENTITY_IN_WATER", "h->b", ped)
	local ok_swm, swimming = safe_call("PED::IS_PED_SWIMMING", "h->b", ped)
	if (ok_wat and in_water == true) or (ok_swm and swimming == true) then
		reset_tracking("water", true)
		tick_prompt_hub(step_dt)
		return
	end

	if tracked_ped ~= ped then
		reset_tracking("ped_changed", true)
		tracked_ped = ped :: string
	end

	-- 2. Active shower loop: check health/damage, proximity & timeout every frame, sustain PTFX, cleanliness/wetness, and audio.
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
			stop_shower("damage", true)
		else
			local ok_pos, px, py, pz = safe_call("ENTITY::GET_ENTITY_COORDS", "h,b->v3", ped, true)
			if not ok_pos or not is_finite_number(px) or not is_finite_number(py) or not is_finite_number(pz) then
				reset_tracking("bad_coords", true)
				tick_prompt_hub(step_dt)
				return
			end
			local ok_hdg, hdg_raw = safe_call("ENTITY::GET_ENTITY_HEADING", "h->f32", ped)
			local hdg_rad = if ok_hdg and is_finite_number(hdg_raw) then (hdg_raw :: number) else 0.0
			local dx = (px :: number) - active_head_x
			local dy = (py :: number) - active_head_y
			local dist_2d = math.sqrt(dx * dx + dy * dy)
			if dist_2d > AUTO_EXIT_DIST_M then
				stop_shower("walked_away", true)
			elseif (elapsed_sec - active_started_sec) > MAX_SHOWER_DURATION_SEC then
				stop_shower("max_duration", true)
			else
				if elapsed_sec >= next_heartbeat_sec then
					next_heartbeat_sec = elapsed_sec + HEARTBEAT_INTERVAL_SEC
					emit_shower_event(true)
				end
				ensure_ptfx_running()
				ensure_audio_running(px :: number, py :: number, pz :: number, hdg_rad)
				if elapsed_sec >= next_clean_sec then
					next_clean_sec = elapsed_sec + CLEAN_INTERVAL_SEC
					local progress = clamp((elapsed_sec - active_started_sec) / WETNESS_RAMP_SEC, 0.20, 1.0)
					apply_cleanliness(ped :: string, player_idx, clamp(progress * MAX_WETNESS, 0.20, MAX_WETNESS))
				end
			end
		end
	elseif elapsed_sec >= next_scan_sec then
		-- 3. Throttled nearby fixture scan when idle so PromptHub activates cleanly near any gym/beach shower.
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
		current_candidate = scan_nearest_shower(px :: number, py :: number, pz :: number, interior_id, room_key)
	end

	tick_prompt_hub(step_dt)
end

log_info("loaded (auto prop scan + logged stall fallbacks + PromptHub + PTFX + spatial audio + shower_cam_unlock link)")

vise.on_tick(function(dt: number)
	local ok, err = pcall(tick, dt)
	if not ok then
		log_warn("tick exception: " .. tostring(err))
		reset_tracking("error", true)
	end
end)

vise.on_unload(function(reason: string)
	pcall(PromptHub.unregister, "gym_showers:use")
	prompt_handle = nil
	prompt_was_active = false
	reset_tracking("unload", reason ~= "shutdown")
	log_info("unloaded (reason=" .. tostring(reason) .. ")")
end)
