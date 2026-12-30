-- shower_cam_unlock.luau
-- Provides a smooth 360-degree free orbit camera (and optional 180-degree character turn)
-- during safehouse showers so the view is no longer locked behind the character.
-- Target: GTA VI 1.0.2.1 on VISE v0.6.2 (100% runtime-only, save-safe, no overlay).
--
-- Detection (1.0.2.1 verified):
--   1. Primary: PERSCHAR::_GET_ACTIVE_PERSCHAR_OUTFIT_HASH(who, false) == 0xA714BF1A
--      (the exact named safehouse shower outfit slot used by Lucia 0xD058819F & Jason 0x072B3FF4).
--   2. Secondary fallback: indoor rising/sustained ped wetness while stationary + constrained camera/scenario.
--   3. Manual override (strictly indoors, outside cutscenes/missions/combat/vehicles/Modmee editor):
--      Xbox controller: LB + D-Pad Down (never uses RB -> 0% conflict with VODKA or Modmee)
--      Keyboard:        F2
--
-- Controls while 360-degree orbit camera is active:
--   Right Stick (RX / RY):     Orbit 360 degrees horizontally & tilt vertically (-78 to +80 deg)
--   LB + Right Stick (RY):     Zoom closer / farther (0.55 m .. 2.50 m)  [Keyboard: ] / [ (RBRACKET / LBRACKET)]
--   LB + Left Stick (LY):      Raise / lower focus height (legs .. head)
--   LB + D-Pad Left (or Home): Rotate character 180 degrees (ENTITY::SET_ENTITY_HEADING)
--   LB + D-Pad Down (or F2):   Toggle orbit camera ON / OFF
--
-- Verified 1.0.2.1 native ABI signatures (from VISE profiles/natives.1.0.2.1.json & x64 stub disassembly):
--   DLC::GET_IS_LOADING_SCREEN_ACTIVE              ->b
--   STREAMING::IS_PLAYER_SWITCH_IN_PROGRESS        ->b
--   ANIMSCENE::_IS_CUTSCENE_PLAYING                ->b
--   PLAYER::GET_PLAYER_INDEX                       ->i32
--   PLAYER::IS_PLAYER_PLAYING                      i32->b
--   PLAYER::PLAYER_PED_ID                          ->h
--   PLAYER::IS_PLAYER_BEING_ARRESTED               h,b->b
--   PLAYER::_GET_PLAYER_CHARACTER_HASH             i32->u32
--   PERSCHAR::_GET_ACTIVE_PERSCHAR_OUTFIT_HASH     u32,b->u32
--   ENTITY::DOES_ENTITY_EXIST                      h->b
--   ENTITY::IS_ENTITY_DEAD                         h->b
--   ENTITY::IS_ENTITY_VISIBLE                      h->b
--   ENTITY::IS_ENTITY_IN_WATER                     h->b
--   ENTITY::GET_ENTITY_SPEED                       h->f32
--   ENTITY::GET_ENTITY_COORDS                      h,b->v3
--   ENTITY::GET_ENTITY_HEADING                     h->f32
--   ENTITY::SET_ENTITY_HEADING                     h,f32->
--   PED::IS_PED_IN_ANY_VEHICLE                     h,b,b,b->b
--   PED::IS_PED_IN_COMBAT                          h,u64,u64->b
--   PED::IS_PED_RAGDOLL                            h->b
--   PED::IS_PED_SWIMMING                           h->b
--   PED::IS_PED_USING_ANY_SCENARIO                 h,b->b
--   PED::_GET_PED_WETNESS_AMOUNT                   h->f32
--   PED::_GET_PED_WETNESS_LEVEL                    h->f32
--   TASK::IS_PED_ACTIVE_IN_SCENARIO                h,b->b
--   TASK::PED_HAS_USE_SCENARIO_TASK                h->b
--   TASK::IS_PED_RUNNING_TASK_ITEM_INTERACTION     h,b->b
--   INTERIOR::GET_INTERIOR_FROM_ENTITY             h->i32
--   INTERIOR::GET_ROOM_KEY_FROM_ENTITY             h->u32
--   INVENTORY::_HAS_PLAYER_GOT_MISSION_INVENTORY   ->b
--   AUDIO::_IS_ANY_SCRIPTED_CONVERSATION_PLAYING   b->b
--   CAMERA::IS_GAMEPLAY_CAM_RENDERING              ->b
--   CAMERA::IS_FIRST_PERSON_CAMERA_ACTIVE          b,b,b->b
--   CAMERA::GET_GAMEPLAY_CAM_FOV                   ->f32
--   CAMERA::CREATE_CAMERA                          u32,b->i32
--   CAMERA::DOES_CAM_EXIST                         i32->b
--   CAMERA::IS_CAM_RENDERING                       i32->b
--   CAMERA::SET_CAM_COORD                          i32,v3,b->
--   CAMERA::POINT_CAM_AT_COORD                     i32,v3->
--   CAMERA::SET_CAM_FOV                            i32,f32->
--   CAMERA::SET_CAM_ACTIVE                         i32,b->
--   CAMERA::DESTROY_CAM                            i32,b->
--   CAMERA::RENDER_SCRIPT_CAMS                     b,b,i32,b,b,i32->
--   CAMERA::_CAM_SET_VIEW_MODE_LOCKED              b->
--   CAMERA::_CAM_SET_SCRIPTED_SCENE_MODE           b->
--   SHAPETEST::START_EXPENSIVE_SYNCHRONOUS_SHAPE_TEST_LOS_PROBE  v3,v3,i32,h,i32->i32
--   SHAPETEST::GET_SHAPE_TEST_RESULT               i32,buf,buf,buf,buf,b->i32

-- ============================================================================
-- Configuration
-- ============================================================================
local AUTO_UNLOCK_ENABLED = true
local ENABLE_MANUAL_HOTKEY = true

local PERSCHAR_LUCIA = 0xD058819F
local PERSCHAR_JASON = 0x072B3FF4
local SHOWER_OUTFIT_HASH = 0xA714BF1A
local DEFAULT_SCRIPTED_CAMERA_HASH = 0x019286A9

local MIN_SHOWER_WETNESS = 0.08
local WETNESS_RISE_EPS = 0.005
local MAX_SHOWER_SPEED = 0.35
local EXIT_MOVE_SPEED = 0.85
local EXIT_GRACE_SEC = 0.60

local DEFAULT_ORBIT_DIST = 1.45
local MIN_ORBIT_DIST = 0.55
local MAX_ORBIT_DIST = 2.50
local DEFAULT_ORBIT_PITCH = 10.0
local MIN_ORBIT_PITCH = -78.0
local MAX_ORBIT_PITCH = 80.0
local DEFAULT_TARGET_Z_OFFSET = 0.20
local MIN_TARGET_Z_OFFSET = -0.95
local MAX_TARGET_Z_OFFSET = 0.90
local DEFAULT_FOV = 52.0

-- Wall/world collision pullback (verified 1.0.2.1 SHAPETEST LOS probes)
local WALL_COLLISION_ENABLED = true
local WALL_COLLISION_FLAGS = 17 -- SCRIPT_INCLUDE_MOVER (1) | SCRIPT_INCLUDE_OBJECT (16)
local WALL_COLLISION_OPTIONS = 4 -- SCRIPT_SHAPETEST_OPTION_IGNORE_NO_COLLISION
local WALL_PADDING_M = 0.14
local MIN_COLLISION_DIST = 0.30
local WHISKER_OFFSET_M = 0.08
local COLLISION_REEXTEND_SPEED = 2.80

local YAW_DEG_PER_SEC = 140.0
local PITCH_DEG_PER_SEC = 95.0
local ZOOM_M_PER_SEC = 1.20
local HEIGHT_M_PER_SEC = 0.90
local STICK_DEADZONE = 0.10

local EASE_IN_MS = 220
local EASE_OUT_MS = 250
local REASSERT_INTERVAL_SEC = 0.10
local OUTDOOR_OUTFIT_POLL_INTERVAL_SEC = 0.15
local EXTERNAL_SHOWER_TTL_SEC = 2.0
local PED_HIDDEN_GRACE_SEC = 0.75
local ERROR_LOG_COOLDOWN_SEC = 10.0

local NULL_U64 = "0x0000000000000000"

-- ============================================================================
-- Runtime state (ephemeral; never written to save files)
-- ============================================================================
local elapsed_sec = 0.0
local next_error_log_sec = 0.0
local next_reassert_sec = 0.0
local next_outdoor_outfit_check_sec = 0.0
local outdoor_poll_ped: string? = nil
local cached_outdoor_who = 0
local cached_outdoor_outfit_hash = 0

local tracked_ped: string? = nil
local last_wetness = 0.0
local last_outfit_hash = 0
local ped_hidden_sec = 0.0
local ped_hidden_latched = false

local auto_active = false
local auto_exit_at_sec = 0.0
local next_auto_retry_sec = 0.0
local manual_active = false
local suppressed_for_shower = false
local logged_first_auto = false
local external_gym_shower_active = false
local external_gym_shower_expires_sec = 0.0

if vise and vise.events and vise.events.on then
	pcall(vise.events.on, "gym_showers:state", function(payload: any)
		if type(payload) == "table" and payload.active == true then
			external_gym_shower_active = true
			external_gym_shower_expires_sec = elapsed_sec + EXTERNAL_SHOWER_TTL_SEC
		else
			external_gym_shower_active = false
			external_gym_shower_expires_sec = 0.0
		end
	end)
end

local cam_handle: number? = nil
local orbit_yaw = 0.0
local orbit_pitch = DEFAULT_ORBIT_PITCH
local orbit_dist = DEFAULT_ORBIT_DIST
local effective_dist = DEFAULT_ORBIT_DIST
local last_wall_blocked = false
local target_z_offset = DEFAULT_TARGET_Z_OFFSET
local cam_fov = DEFAULT_FOV

-- Reusable out-buffers for SHAPETEST::GET_SHAPE_TEST_RESULT (VISE auto-aligns buf to 16B for vmovaps).
local st_buf_hit = buffer.create(4)
local st_buf_end = buffer.create(16)
local st_buf_norm = buffer.create(16)
local st_buf_ent = buffer.create(16)

local function clamp(value: number, lo: number, hi: number): number
	if value < lo then
		return lo
	end
	if value > hi then
		return hi
	end
	return value
end

local function wrap_deg(deg: number): number
	local r = deg % 360.0
	if r < 0.0 then
		r += 360.0
	end
	return r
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
	for i = 1, #handle do
		if string.byte(handle, i) ~= 0 then
			return true
		end
	end
	return false
end

local function warn_throttled(context: string, err: any)
	if elapsed_sec < next_error_log_sec then
		return
	end
	next_error_log_sec = elapsed_sec + ERROR_LOG_COOLDOWN_SEC
	vise.log("[shower_cam_unlock] warn: " .. context .. ": " .. tostring(err))
end

local function safe_call(native_name: string, sig: string, ...: any): (boolean, any, any, any)
	local ok, r1, r2, r3 = pcall(vise.native.call, native_name, sig, ...)
	if not ok then
		warn_throttled(native_name, r1)
		return false, nil, nil, nil
	end
	return true, r1, r2, r3
end

local function safe_key_down(key: string): boolean
	if not vise.input or not vise.input.is_down then
		return false
	end
	local ok, v = pcall(vise.input.is_down, key)
	return ok and v == true
end

local function safe_key_just_pressed(key: string): boolean
	if not vise.input or not vise.input.just_pressed then
		return false
	end
	local ok, v = pcall(vise.input.just_pressed, key)
	return ok and v == true
end

local function safe_pad_down(button: string): boolean
	if not vise.input or not vise.input.pad_is_down then
		return false
	end
	local ok, v = pcall(vise.input.pad_is_down, button)
	return ok and v == true
end

local function safe_pad_just_pressed(button: string): boolean
	if not vise.input or not vise.input.pad_just_pressed then
		return false
	end
	local ok, v = pcall(vise.input.pad_just_pressed, button)
	return ok and v == true
end

local function safe_pad_axis(axis: string): number
	if not vise.input or not vise.input.pad_axis then
		return 0.0
	end
	local ok, v = pcall(vise.input.pad_axis, axis)
	if not ok or not is_finite_number(v) then
		return 0.0
	end
	local n = v :: number
	if math.abs(n) < STICK_DEADZONE then
		return 0.0
	end
	return clamp(n, -1.0, 1.0)
end

local function destroy_orbit_cam(ease_out: boolean, keep_script_cams: boolean?)
	if cam_handle == nil then
		return
	end
	local cam = cam_handle
	cam_handle = nil

	if not keep_script_cams then
		if ease_out then
			safe_call("CAMERA::RENDER_SCRIPT_CAMS", "b,b,i32,b,b,i32->", false, true, EASE_OUT_MS, true, false, 0)
		else
			safe_call("CAMERA::RENDER_SCRIPT_CAMS", "b,b,i32,b,b,i32->", false, false, 0, true, false, 0)
		end
	end

	local ok_ex, exists = safe_call("CAMERA::DOES_CAM_EXIST", "i32->b", cam)
	if ok_ex and exists == true then
		safe_call("CAMERA::SET_CAM_ACTIVE", "i32,b->", cam, false)
		safe_call("CAMERA::DESTROY_CAM", "i32,b->", cam, false)
	end
end

local function probe_ray_hit_dist(
	ped: string,
	sx: number,
	sy: number,
	sz: number,
	ex: number,
	ey: number,
	ez: number,
	dir_x: number,
	dir_y: number,
	dir_z: number
): number?
	local ok_st, handle_raw = safe_call(
		"SHAPETEST::START_EXPENSIVE_SYNCHRONOUS_SHAPE_TEST_LOS_PROBE",
		"v3,v3,i32,h,i32->i32",
		sx,
		sy,
		sz,
		ex,
		ey,
		ez,
		WALL_COLLISION_FLAGS,
		ped,
		WALL_COLLISION_OPTIONS
	)
	if not ok_st or not is_finite_number(handle_raw) or (handle_raw :: number) <= 0 then
		return nil
	end
	local shape_handle = math.floor(handle_raw :: number)

	buffer.writei32(st_buf_hit, 0, 0)
	local ok_res, status_raw = safe_call(
		"SHAPETEST::GET_SHAPE_TEST_RESULT",
		"i32,buf,buf,buf,buf,b->i32",
		shape_handle,
		st_buf_hit,
		st_buf_end,
		st_buf_norm,
		st_buf_ent,
		false
	)
	if not ok_res or not is_finite_number(status_raw) or math.floor(status_raw :: number) ~= 2 then
		return nil
	end
	if buffer.readi32(st_buf_hit, 0) == 0 then
		return nil
	end

	local hx = buffer.readf32(st_buf_end, 0)
	local hy = buffer.readf32(st_buf_end, 4)
	local hz = buffer.readf32(st_buf_end, 8)
	if not is_finite_number(hx) or not is_finite_number(hy) or not is_finite_number(hz) then
		return nil
	end

	local proj = (hx - sx) * dir_x + (hy - sy) * dir_y + (hz - sz) * dir_z
	if not is_finite_number(proj) or proj <= 0.05 then
		return nil
	end
	return proj
end

local function resolve_collision_dist(
	ped: string,
	tx: number,
	ty: number,
	tz: number,
	dir_x: number,
	dir_y: number,
	dir_z: number,
	right_x: number,
	right_y: number,
	up_x: number,
	up_y: number,
	up_z: number,
	desired_dist: number
): (number, boolean)
	if not WALL_COLLISION_ENABLED then
		return desired_dist, false
	end

	local probe_len = desired_dist + WALL_PADDING_M
	local base_ex = tx + dir_x * probe_len
	local base_ey = ty + dir_y * probe_len
	local base_ez = tz + dir_z * probe_len

	local min_proj: number? = nil
	local function consider(d: number?)
		if d ~= nil and (min_proj == nil or d < (min_proj :: number)) then
			min_proj = d
		end
	end

	-- Center ray + 4 near-plane frustum whisker rays so bathroom walls & corners never clip.
	consider(probe_ray_hit_dist(ped, tx, ty, tz, base_ex, base_ey, base_ez, dir_x, dir_y, dir_z))
	consider(
		probe_ray_hit_dist(
			ped,
			tx,
			ty,
			tz,
			base_ex + right_x * WHISKER_OFFSET_M,
			base_ey + right_y * WHISKER_OFFSET_M,
			base_ez,
			dir_x,
			dir_y,
			dir_z
		)
	)
	consider(
		probe_ray_hit_dist(
			ped,
			tx,
			ty,
			tz,
			base_ex - right_x * WHISKER_OFFSET_M,
			base_ey - right_y * WHISKER_OFFSET_M,
			base_ez,
			dir_x,
			dir_y,
			dir_z
		)
	)
	consider(
		probe_ray_hit_dist(
			ped,
			tx,
			ty,
			tz,
			base_ex + up_x * WHISKER_OFFSET_M,
			base_ey + up_y * WHISKER_OFFSET_M,
			base_ez + up_z * WHISKER_OFFSET_M,
			dir_x,
			dir_y,
			dir_z
		)
	)
	consider(
		probe_ray_hit_dist(
			ped,
			tx,
			ty,
			tz,
			base_ex - up_x * WHISKER_OFFSET_M,
			base_ey - up_y * WHISKER_OFFSET_M,
			base_ez - up_z * WHISKER_OFFSET_M,
			dir_x,
			dir_y,
			dir_z
		)
	)

	if min_proj == nil then
		return desired_dist, false
	end
	local padded = (min_proj :: number) - WALL_PADDING_M
	if padded >= desired_dist then
		return desired_dist, false
	end
	return clamp(padded, MIN_COLLISION_DIST, desired_dist), true
end

local function update_orbit_cam_transform(ped: string, force_render: boolean, first_frame: boolean, step_dt: number)
	local cam = cam_handle
	if cam == nil then
		return
	end

	local ok_pos, px, py, pz = safe_call("ENTITY::GET_ENTITY_COORDS", "h,b->v3", ped, true)
	if not ok_pos or not is_finite_number(px) or not is_finite_number(py) or not is_finite_number(pz) then
		return
	end

	local tx = px :: number
	local ty = py :: number
	local tz = (pz :: number) + target_z_offset

	local yaw_rad = math.rad(orbit_yaw)
	local pitch_rad = math.rad(orbit_pitch)
	local sin_y = math.sin(yaw_rad)
	local cos_y = math.cos(yaw_rad)
	local sin_p = math.sin(pitch_rad)
	local cos_p = math.cos(pitch_rad)

	-- In GTA world space (Z-up, heading 0 = +Y North, 90 = -X West):
	-- orbit_yaw == ped heading places the camera in front of the ped; +180 places it behind.
	local dir_x = -sin_y * cos_p
	local dir_y = cos_y * cos_p
	local dir_z = sin_p
	local right_x = cos_y
	local right_y = sin_y
	local up_x = sin_y * sin_p
	local up_y = -cos_y * sin_p
	local up_z = cos_p

	local target_dist, blocked = resolve_collision_dist(
		ped,
		tx,
		ty,
		tz,
		dir_x,
		dir_y,
		dir_z,
		right_x,
		right_y,
		up_x,
		up_y,
		up_z,
		orbit_dist
	)
	last_wall_blocked = blocked

	if first_frame or target_dist <= effective_dist then
		-- Instant pullback prevents even a single frame of clipping behind a wall.
		effective_dist = target_dist
	else
		-- Smooth re-extend when orbiting away from a wall into open space.
		effective_dist = math.min(target_dist, effective_dist + COLLISION_REEXTEND_SPEED * step_dt)
	end

	local cx = tx + dir_x * effective_dist
	local cy = ty + dir_y * effective_dist
	local cz = tz + dir_z * effective_dist

	safe_call("CAMERA::SET_CAM_COORD", "i32,v3,b->", cam, cx, cy, cz, false)
	safe_call("CAMERA::POINT_CAM_AT_COORD", "i32,v3->", cam, tx, ty, tz)
	safe_call("CAMERA::SET_CAM_FOV", "i32,f32->", cam, cam_fov)
	if first_frame or force_render then
		safe_call("CAMERA::SET_CAM_ACTIVE", "i32,b->", cam, true)
	end

	if force_render then
		if first_frame then
			safe_call("CAMERA::RENDER_SCRIPT_CAMS", "b,b,i32,b,b,i32->", true, true, EASE_IN_MS, true, false, 0)
		else
			safe_call("CAMERA::RENDER_SCRIPT_CAMS", "b,b,i32,b,b,i32->", true, false, 0, true, false, 0)
		end
	end
end

local function start_orbit_cam(ped: string): boolean
	-- Clear view-mode & scripted-scene locks as well so gameplay handoff stays clean.
	safe_call("CAMERA::_CAM_SET_VIEW_MODE_LOCKED", "b->", false)
	safe_call("CAMERA::_CAM_SET_SCRIPTED_SCENE_MODE", "b->", false)

	local ok_h, h_raw = safe_call("ENTITY::GET_ENTITY_HEADING", "h->f32", ped)
	local heading_rad = if ok_h and is_finite_number(h_raw) then (h_raw :: number) else 0.0
	-- GET_ENTITY_HEADING returns radians in GTA VI 1.0.2.1; convert to degrees for orbit_yaw.
	-- Start smoothly behind the character so the initial cut feels natural, then Right Stick orbits 360°.
	orbit_yaw = wrap_deg(math.deg(heading_rad) + 180.0)
	orbit_pitch = DEFAULT_ORBIT_PITCH
	orbit_dist = DEFAULT_ORBIT_DIST
	effective_dist = DEFAULT_ORBIT_DIST
	last_wall_blocked = false
	target_z_offset = DEFAULT_TARGET_Z_OFFSET

	local ok_f, gfov = safe_call("CAMERA::GET_GAMEPLAY_CAM_FOV", "->f32")
	if ok_f and is_finite_number(gfov) and (gfov :: number) >= 25.0 and (gfov :: number) <= 95.0 then
		cam_fov = gfov :: number
	else
		cam_fov = DEFAULT_FOV
	end

	local ok_cam, cam_raw = safe_call("CAMERA::CREATE_CAMERA", "u32,b->i32", DEFAULT_SCRIPTED_CAMERA_HASH, false)
	if not ok_cam or not is_finite_number(cam_raw) or (cam_raw :: number) <= 0 then
		-- Fallback: release script cams even if CREATE_CAMERA is unavailable.
		safe_call("CAMERA::RENDER_SCRIPT_CAMS", "b,b,i32,b,b,i32->", false, true, EASE_OUT_MS, true, false, 0)
		return false
	end

	cam_handle = math.floor(cam_raw :: number)
	update_orbit_cam_transform(ped, true, true, 0.0)
	next_reassert_sec = elapsed_sec + REASSERT_INTERVAL_SEC
	return true
end

local function reset_state(reason: string?, allow_natives: boolean)
	local was_active = auto_active or manual_active or (cam_handle ~= nil)
	if allow_natives then
		destroy_orbit_cam(reason ~= "shutdown")
	else
		cam_handle = nil
	end
	if was_active and reason ~= nil then
		vise.log("[shower_cam_unlock] released (" .. reason .. ")")
	end
	tracked_ped = nil
	last_wetness = 0.0
	last_outfit_hash = 0
	if reason ~= "outdoors" then
		next_outdoor_outfit_check_sec = 0.0
		outdoor_poll_ped = nil
		cached_outdoor_who = 0
		cached_outdoor_outfit_hash = 0
	end
	if reason ~= "ped_hidden" then
		ped_hidden_sec = 0.0
		ped_hidden_latched = false
	end
	auto_active = false
	auto_exit_at_sec = 0.0
	next_auto_retry_sec = 0.0
	manual_active = false
	suppressed_for_shower = false
	external_gym_shower_active = false
	external_gym_shower_expires_sec = 0.0
	next_reassert_sec = 0.0
	effective_dist = DEFAULT_ORBIT_DIST
	last_wall_blocked = false
end

local function rotate_character_180(ped: string)
	local ok_h, h_raw = safe_call("ENTITY::GET_ENTITY_HEADING", "h->f32", ped)
	local cur_rad = if ok_h and is_finite_number(h_raw) then (h_raw :: number) else 0.0
	local two_pi = 2.0 * math.pi
	local next_rad = (cur_rad + math.pi) % two_pi
	if next_rad < 0.0 then
		next_rad += two_pi
	end
	safe_call("ENTITY::SET_ENTITY_HEADING", "h,f32->", ped, next_rad)
	vise.log(string.format("[shower_cam_unlock] rotated character 180 deg (%.2f -> %.2f rad)", cur_rad, next_rad))
end

local function poll_manual_toggle_pressed(): (boolean, string)
	if not ENABLE_MANUAL_HOTKEY then
		return false, ""
	end
	if safe_key_just_pressed("F2") then
		return true, "F2"
	end
	-- Safe controller combo: LB + D-Pad Down, explicitly requiring RB NOT held
	-- (avoids VODKA LB+RB+Back / LB+RB+Start and Modmee RB+D-Pad Right).
	if safe_pad_down("LB") and not safe_pad_down("RB") and safe_pad_just_pressed("DPAD_DOWN") then
		return true, "LB+DPAD_DOWN"
	end
	return false, ""
end

local function poll_rotate_180_pressed(): boolean
	if safe_key_just_pressed("HOME") then
		return true
	end
	if safe_pad_down("LB") and not safe_pad_down("RB") and safe_pad_just_pressed("DPAD_LEFT") then
		return true
	end
	return false
end

local function update_active_orbit(ped: string, step_dt: number, in_shower_outfit: boolean, gameplay_cam: boolean)
	if cam_handle == nil then
		auto_active = false
		manual_active = false
		next_reassert_sec = 0.0
		next_auto_retry_sec = elapsed_sec + 1.0
		safe_call("CAMERA::RENDER_SCRIPT_CAMS", "b,b,i32,b,b,i32->", false, false, 0, true, false, 0)
		vise.log("[shower_cam_unlock] camera handle lost; released")
		return
	end

	local ok_ex, cam_exists = safe_call("CAMERA::DOES_CAM_EXIST", "i32->b", cam_handle)
	if not ok_ex or cam_exists ~= true then
		cam_handle = nil
		auto_active = false
		manual_active = false
		next_reassert_sec = 0.0
		next_auto_retry_sec = elapsed_sec + 1.0
		safe_call("CAMERA::RENDER_SCRIPT_CAMS", "b,b,i32,b,b,i32->", false, false, 0, true, false, 0)
		vise.log("[shower_cam_unlock] camera handle lost; released")
		return
	end

	local lb_held = safe_pad_down("LB") and not safe_pad_down("RB")
	local rx = safe_pad_axis("RX")
	local ry = safe_pad_axis("RY")
	local ly = safe_pad_axis("LY")

	if lb_held then
		-- LB + Right Stick Y zooms in/out; LB + Left Stick Y raises/lowers focus height.
		if ry ~= 0.0 then
			local next_dist = clamp(orbit_dist - ry * ZOOM_M_PER_SEC * step_dt, MIN_ORBIT_DIST, MAX_ORBIT_DIST)
			if ry > 0.0 and last_wall_blocked and orbit_dist > effective_dist then
				-- Zooming inward while compressed against a wall responds immediately without deadzone.
				next_dist = clamp(effective_dist - ry * ZOOM_M_PER_SEC * step_dt, MIN_ORBIT_DIST, MAX_ORBIT_DIST)
			elseif ry < 0.0 and last_wall_blocked then
				next_dist = math.min(next_dist, math.max(orbit_dist, effective_dist + 0.10))
			end
			orbit_dist = next_dist
		end
		if ly ~= 0.0 then
			target_z_offset = clamp(target_z_offset + ly * HEIGHT_M_PER_SEC * step_dt, MIN_TARGET_Z_OFFSET, MAX_TARGET_Z_OFFSET)
		end
	else
		-- Right Stick smoothly orbits 360° yaw and tilts pitch.
		if rx ~= 0.0 then
			orbit_yaw = wrap_deg(orbit_yaw - rx * YAW_DEG_PER_SEC * step_dt)
		end
		if ry ~= 0.0 then
			orbit_pitch = clamp(orbit_pitch - ry * PITCH_DEG_PER_SEC * step_dt, MIN_ORBIT_PITCH, MAX_ORBIT_PITCH)
		end
	end

	-- Keyboard zoom fallback while active (] zooms in, [ zooms out; avoids RunAnywhere PageUp & InnocentBystander PageDown).
	if safe_key_down("RBRACKET") then
		local base = if last_wall_blocked and orbit_dist > effective_dist then effective_dist else orbit_dist
		orbit_dist = clamp(base - ZOOM_M_PER_SEC * step_dt, MIN_ORBIT_DIST, MAX_ORBIT_DIST)
	elseif safe_key_down("LBRACKET") then
		local next_dist = clamp(orbit_dist + ZOOM_M_PER_SEC * step_dt, MIN_ORBIT_DIST, MAX_ORBIT_DIST)
		if last_wall_blocked then
			next_dist = math.min(next_dist, math.max(orbit_dist, effective_dist + 0.10))
		end
		orbit_dist = next_dist
	end

	if poll_rotate_180_pressed() then
		rotate_character_180(ped)
	end

	local need_render = false
	if elapsed_sec >= next_reassert_sec then
		next_reassert_sec = elapsed_sec + REASSERT_INTERVAL_SEC
		if in_shower_outfit then
			if cam_handle ~= nil then
				local ok_r, rendering = safe_call("CAMERA::IS_CAM_RENDERING", "i32->b", cam_handle)
				-- If an external script camera (e.g., SimpleCamera.asi) took over rendering (neither our cam
				-- nor the gameplay camera is rendering), yield cleanly instead of fighting every 100 ms.
				if ok_r and rendering ~= true and not gameplay_cam then
					if auto_active then
						suppressed_for_shower = true
					end
					auto_active = false
					manual_active = false
					next_reassert_sec = 0.0
					destroy_orbit_cam(false, true)
					vise.log("[shower_cam_unlock] yielded to external script camera")
					return
				end
				-- Vanilla safehouse shower camera fights for control; keep reasserting our orbit cam.
				safe_call("CAMERA::_CAM_SET_VIEW_MODE_LOCKED", "b->", false)
				safe_call("CAMERA::_CAM_SET_SCRIPTED_SCENE_MODE", "b->", false)
				if not ok_r or rendering ~= true then
					need_render = true
				end
			else
				safe_call("CAMERA::_CAM_SET_VIEW_MODE_LOCKED", "b->", false)
				safe_call("CAMERA::_CAM_SET_SCRIPTED_SCENE_MODE", "b->", false)
			end
		elseif cam_handle ~= nil then
			-- In manual or non-outfit mode, yield cleanly if another script camera (e.g., SimpleCamera.asi) takes over.
			local ok_r, rendering = safe_call("CAMERA::IS_CAM_RENDERING", "i32->b", cam_handle)
			if ok_r and rendering ~= true then
				if auto_active then
					suppressed_for_shower = true
				end
				auto_active = false
				manual_active = false
				next_reassert_sec = 0.0
				destroy_orbit_cam(false, not gameplay_cam)
				vise.log("[shower_cam_unlock] yielded to external script camera")
				return
			end
		end
	end

	if cam_handle ~= nil then
		update_orbit_cam_transform(ped, need_render, false, step_dt)
	end
end

local function query_active_outfit_hash(player_idx: number): (number, number)
	local ok_who, who_raw = safe_call("PLAYER::_GET_PLAYER_CHARACTER_HASH", "i32->u32", player_idx)
	local who = if ok_who and is_finite_number(who_raw) then math.floor(who_raw :: number) else 0
	if who ~= PERSCHAR_LUCIA and who ~= PERSCHAR_JASON then
		return who, 0
	end
	local ok_out, out_raw = safe_call("PERSCHAR::_GET_ACTIVE_PERSCHAR_OUTFIT_HASH", "u32,b->u32", who, false)
	local outfit_hash = if ok_out and is_finite_number(out_raw) then math.floor(out_raw :: number) else 0
	return who, outfit_hash
end

local function tick(dt: number)
	local step_dt = if is_finite_number(dt) and dt > 0.0 then dt else (1.0 / 60.0)
	if step_dt > 0.25 then
		step_dt = 0.25
	end

	-- 1. Hard safety gates: never touch cameras during loading screens, cutscenes, missions,
	--    vehicles, combat, water/swimming, death, or Modmee editor (which hides the played ped).
	--    On loading screen: pass allow_natives=false (zero entity/camera natives during unload).
	local ok_load, loading = safe_call("DLC::GET_IS_LOADING_SCREEN_ACTIVE", "->b")
	if not ok_load or loading then
		reset_state("loading", false)
		return
	end

	-- Pause Menu (0x01..0x07) & Photo Mode (0x80) gate: freeze elapsed_sec and never accept
	-- manual toggle, rotate-180, or orbit/zoom stick inputs while paused or inside Photo Studio!
	local ok_pf, pause_raw = safe_call("MISC::_GET_PAUSE_STATE_FLAGS", "->u32")
	local pause_flags = if ok_pf and is_finite_number(pause_raw) then math.floor(pause_raw :: number) else 0
	if pause_flags ~= 0 then
		return
	end

	elapsed_sec += step_dt

	local ok_sw, switching = safe_call("STREAMING::IS_PLAYER_SWITCH_IN_PROGRESS", "->b")
	if ok_sw and switching then
		reset_state("player_switch", true)
		return
	end

	local ok_cut, in_cutscene = safe_call("ANIMSCENE::_IS_CUTSCENE_PLAYING", "->b")
	if not ok_cut or in_cutscene then
		reset_state("cutscene", true)
		return
	end

	local ok_idx, player_idx = safe_call("PLAYER::GET_PLAYER_INDEX", "->i32")
	if not ok_idx or not is_finite_number(player_idx) then
		reset_state("no_player", true)
		return
	end

	local ok_play, is_playing = safe_call("PLAYER::IS_PLAYER_PLAYING", "i32->b", player_idx)
	if not ok_play or not is_playing then
		reset_state("not_playing", true)
		return
	end

	local ok_ped, ped = safe_call("PLAYER::PLAYER_PED_ID", "->h")
	if not ok_ped or not is_valid_handle(ped) then
		reset_state("no_ped", true)
		return
	end

	local ok_exists, exists = safe_call("ENTITY::DOES_ENTITY_EXIST", "h->b", ped)
	if not ok_exists or not exists then
		reset_state("ped_missing", true)
		return
	end

	local ok_dead, is_dead = safe_call("ENTITY::IS_ENTITY_DEAD", "h->b", ped)
	if not ok_dead or is_dead then
		reset_state("ped_dead", true)
		return
	end

	-- Early vehicle exit: driving never triggers shower orbit, so skip 12+ per-frame natives.
	local ok_veh, in_veh = safe_call("PED::IS_PED_IN_ANY_VEHICLE", "h,b,b,b->b", ped, false, false, false)
	if not ok_veh or in_veh then
		reset_state("vehicle", true)
		return
	end

	-- Expire stale external gym_showers:state heartbeats after EXTERNAL_SHOWER_TTL_SEC.
	if external_gym_shower_active and elapsed_sec >= external_gym_shower_expires_sec then
		external_gym_shower_active = false
		external_gym_shower_expires_sec = 0.0
	end

	-- Early outdoor idle fast-path: outdoors without an active orbit or gym shower, throttle
	-- outfit-hash polling to 0.15s and skip visibility/mission/combat/water/conversation natives.
	local ok_int, interior_raw = safe_call("INTERIOR::GET_INTERIOR_FROM_ENTITY", "h->i32", ped)
	local interior_id = if ok_int and is_finite_number(interior_raw) then math.floor(interior_raw :: number) else 0

	local pre_queried_outfit = false
	local who = 0
	local outfit_hash = 0
	if not auto_active and not manual_active and interior_id == 0 and not external_gym_shower_active then
		if outdoor_poll_ped ~= ped or elapsed_sec >= next_outdoor_outfit_check_sec then
			outdoor_poll_ped = ped
			cached_outdoor_who, cached_outdoor_outfit_hash = query_active_outfit_hash(player_idx)
			next_outdoor_outfit_check_sec = elapsed_sec + OUTDOOR_OUTFIT_POLL_INTERVAL_SEC
		end
		who = cached_outdoor_who
		outfit_hash = cached_outdoor_outfit_hash
		pre_queried_outfit = true
		if outfit_hash ~= SHOWER_OUTFIT_HASH then
			reset_state("outdoors", true)
			return
		end
	else
		outdoor_poll_ped = nil
		next_outdoor_outfit_check_sec = 0.0
	end

	-- First-person camera, close-orbit wall pullback (<0.70m), & transient camera-close/outfit-swap fades
	-- can briefly clear IS_ENTITY_VISIBLE. Exempt FP & close active orbit completely, and require continuous
	-- non-FP invisibility >= PED_HIDDEN_GRACE_SEC before releasing ONCE and latching hidden (no sawtooth loop).
	local ok_vis, is_visible = safe_call("ENTITY::IS_ENTITY_VISIBLE", "h->b", ped)
	local ped_transient_hidden = false
	if not ok_vis then
		if not ped_hidden_latched then
			ped_hidden_sec = PED_HIDDEN_GRACE_SEC
			ped_hidden_latched = true
			reset_state("ped_hidden", true)
		end
		return
	elseif not is_visible then
		local close_orbit_exempt = (auto_active or manual_active) and effective_dist < 0.70
		local ok_fp_vis, fp_vis = safe_call("CAMERA::IS_FIRST_PERSON_CAMERA_ACTIVE", "b,b,b->b", true, true, true)
		if close_orbit_exempt or (ok_fp_vis and fp_vis == true) then
			ped_hidden_sec = 0.0
			ped_hidden_latched = false
		else
			if ped_hidden_latched then
				return
			end
			ped_hidden_sec += step_dt
			if ped_hidden_sec >= PED_HIDDEN_GRACE_SEC then
				ped_hidden_sec = PED_HIDDEN_GRACE_SEC
				ped_hidden_latched = true
				reset_state("ped_hidden", true)
				return
			end
			ped_transient_hidden = true
		end
	else
		ped_hidden_sec = 0.0
		ped_hidden_latched = false
	end

	local story_mission = false
	if vise and vise.story and type(vise.story.is_mission_active) == "function" then
		local ok_st, st_active = pcall(vise.story.is_mission_active)
		if ok_st and st_active == true then
			story_mission = true
		end
	end
	local ok_mission, in_mission = safe_call("INVENTORY::_HAS_PLAYER_GOT_MISSION_INVENTORY", "->b")
	if story_mission or not ok_mission or in_mission then
		reset_state("mission", true)
		return
	end

	local ok_combat, in_combat = safe_call("PED::IS_PED_IN_COMBAT", "h,u64,u64->b", ped, NULL_U64, NULL_U64)
	if not ok_combat or in_combat then
		reset_state("combat", true)
		return
	end

	local ok_arr, arrested = safe_call("PLAYER::IS_PLAYER_BEING_ARRESTED", "h,b->b", ped, true)
	if not ok_arr or arrested then
		reset_state("arrested", true)
		return
	end

	local ok_wl, wanted_raw = safe_call("PLAYER::GET_PLAYER_WANTED_LEVEL", "h->i32", ped)
	if ok_wl and is_finite_number(wanted_raw) and math.floor(wanted_raw :: number) > 0 then
		reset_state("wanted", true)
		return
	end

	local ok_rag, ragdoll = safe_call("PED::IS_PED_RAGDOLL", "h->b", ped)
	if not ok_rag or ragdoll then
		reset_state("ragdoll", true)
		return
	end

	local ok_water, in_water = safe_call("ENTITY::IS_ENTITY_IN_WATER", "h->b", ped)
	local ok_swim, swimming = safe_call("PED::IS_PED_SWIMMING", "h->b", ped)
	if (not ok_water or in_water) or (not ok_swim or swimming) then
		reset_state("water", true)
		return
	end

	-- 2. Query 1.0.2.1 shower outfit slot + interior/wetness/camera telemetry.
	if not pre_queried_outfit then
		who, outfit_hash = query_active_outfit_hash(player_idx)
	end
	local in_shower_outfit = (outfit_hash == SHOWER_OUTFIT_HASH)

	-- When NOT in the confirmed shower outfit slot (or gym_showers active), require being indoors and out of scripted conversations.
	local ok_conv, in_conv = safe_call("AUDIO::_IS_ANY_SCRIPTED_CONVERSATION_PLAYING", "b->b", false)
	local conversation_playing = ok_conv and (in_conv == true)
	if not in_shower_outfit and not external_gym_shower_active and (interior_id == 0 or conversation_playing) then
		reset_state(if interior_id == 0 then "outdoors" else "conversation", true)
		return
	end

	local ok_room, room_raw = safe_call("INTERIOR::GET_ROOM_KEY_FROM_ENTITY", "h->u32", ped)
	local room_key = if ok_room and is_finite_number(room_raw) then math.floor(room_raw :: number) else 0

	local ok_wamt, wamt_raw = safe_call("PED::_GET_PED_WETNESS_AMOUNT", "h->f32", ped)
	local wet_amt = if ok_wamt and is_finite_number(wamt_raw) then (wamt_raw :: number) else 0.0

	local ok_wlvl, wlvl_raw = safe_call("PED::_GET_PED_WETNESS_LEVEL", "h->f32", ped)
	local wet_lvl = if ok_wlvl and is_finite_number(wlvl_raw) then (wlvl_raw :: number) else 0.0
	local wetness = math.max(wet_amt, wet_lvl)

	local ok_spd, spd_raw = safe_call("ENTITY::GET_ENTITY_SPEED", "h->f32", ped)
	local speed = if ok_spd and is_finite_number(spd_raw) then (spd_raw :: number) else 0.0

	local ok_gcam, gcam_raw = safe_call("CAMERA::IS_GAMEPLAY_CAM_RENDERING", "->b")
	local gameplay_cam = (not ok_gcam) or (gcam_raw == true)

	local ok_fp, fp_raw = safe_call("CAMERA::IS_FIRST_PERSON_CAMERA_ACTIVE", "b,b,b->b", true, true, true)
	local first_person = ok_fp and (fp_raw == true)

	local ok_s1, s1 = safe_call("PED::IS_PED_USING_ANY_SCENARIO", "h,b->b", ped, true)
	local ok_s2, s2 = safe_call("TASK::IS_PED_ACTIVE_IN_SCENARIO", "h,b->b", ped, false)
	local ok_s3, s3 = safe_call("TASK::PED_HAS_USE_SCENARIO_TASK", "h->b", ped)
	local ok_it, it_raw = safe_call("TASK::IS_PED_RUNNING_TASK_ITEM_INTERACTION", "h,b->b", ped, false)
	local in_scenario = (ok_s1 and s1 == true) or (ok_s2 and s2 == true) or (ok_s3 and s3 == true)
	local in_item_task = ok_it and (it_raw == true)

	if tracked_ped ~= ped then
		destroy_orbit_cam(false)
		tracked_ped = ped
		last_wetness = wetness
		last_outfit_hash = outfit_hash
		auto_active = false
		auto_exit_at_sec = 0.0
		next_auto_retry_sec = 0.0
		manual_active = false
		suppressed_for_shower = false
	end

	-- One-shot telemetry when entering the shower outfit slot.
	if outfit_hash ~= last_outfit_hash then
		if in_shower_outfit then
			vise.log(
				string.format(
					"[shower_cam_unlock] shower outfit detected: who=0x%08X outfit=0x%08X interior=%d room=0x%X wet=%.2f/%.2f gcam=%s fp=%s scen=%s itask=%s spd=%.2f",
					who,
					outfit_hash,
					interior_id,
					room_key,
					wet_amt,
					wet_lvl,
					tostring(gameplay_cam),
					tostring(first_person),
					tostring(in_scenario),
					tostring(in_item_task),
					speed
				)
			)
		end
		last_outfit_hash = outfit_hash
	end

	local wetness_rising = (wetness - last_wetness) >= WETNESS_RISE_EPS
	last_wetness = wetness

	-- 3. Manual toggle (LB + D-Pad Down on controller, or F2 on keyboard).
	--    Always allow toggling OFF while already active; only gate NEW activation on not ped_transient_hidden.
	local toggle_pressed, toggle_src = poll_manual_toggle_pressed()
	if toggle_pressed then
		if auto_active or manual_active then
			if auto_active then
				suppressed_for_shower = true
			end
			auto_active = false
			manual_active = false
			destroy_orbit_cam(true)
			vise.log("[shower_cam_unlock] orbit camera OFF (" .. toggle_src .. ")")
			return
		elseif not ped_transient_hidden then
			suppressed_for_shower = false
			local created = start_orbit_cam(ped)
			if created then
				manual_active = true
				vise.log(
					string.format(
						"[shower_cam_unlock] manual orbit ON (%s, cam=true): who=0x%08X outfit=0x%08X interior=%d room=0x%X wet=%.2f/%.2f gcam=%s fp=%s scen=%s itask=%s spd=%.2f",
						toggle_src,
						who,
						outfit_hash,
						interior_id,
						room_key,
						wet_amt,
						wet_lvl,
						tostring(gameplay_cam),
						tostring(first_person),
						tostring(in_scenario),
						tostring(in_item_task),
						speed
					)
				)
			else
				manual_active = false
				vise.log("[shower_cam_unlock] manual orbit failed to create camera (" .. toggle_src .. ")")
			end
			return
		end
	end

	-- 4. Automatic shower detection:
	--    Primary: exact 1.0.2.1 shower outfit slot (0xA714BF1A) while stationary/in-shower.
	--    Secondary fallback: indoor rising wetness or shower scenario/item-interaction + constrained cam.
	--    Never count our own active orbit cam as an external constrained camera, and never sustain on static wetness alone.
	local external_script_cam = (not gameplay_cam) and (cam_handle == nil)
	local camera_constrained = external_script_cam or first_person or in_scenario or in_item_task
	local wetness_shower = (
		interior_id ~= 0
		and not conversation_playing
		and wetness >= MIN_SHOWER_WETNESS
		and speed <= MAX_SHOWER_SPEED
		and camera_constrained
		and (wetness_rising or in_scenario or in_item_task)
	)
	local shower_evidence = in_shower_outfit or external_gym_shower_active or wetness_shower

	if not shower_evidence then
		suppressed_for_shower = false
	end

	if AUTO_UNLOCK_ENABLED and not manual_active then
		if shower_evidence and not suppressed_for_shower then
			auto_exit_at_sec = elapsed_sec + EXIT_GRACE_SEC
			if not auto_active then
				if ped_transient_hidden or elapsed_sec < next_auto_retry_sec then
					return
				end
				local created = start_orbit_cam(ped)
				if not created then
					auto_active = false
					next_auto_retry_sec = elapsed_sec + 1.0
					return
				end
				auto_active = true
				if not logged_first_auto then
					logged_first_auto = true
					vise.log(
						string.format(
							"[shower_cam_unlock] unlocked shower 360 orbit (auto, cam=true, via=%s): who=0x%08X outfit=0x%08X interior=%d wet=%.2f/%.2f gcam=%s fp=%s",
							if in_shower_outfit then "outfit" elseif external_gym_shower_active then "gym_showers" else "wetness",
							who,
							outfit_hash,
							interior_id,
							wet_amt,
							wet_lvl,
							tostring(gameplay_cam),
							tostring(first_person)
						)
					)
				end
				return
			end
		elseif auto_active then
			local left_by_walk = (not in_shower_outfit) and (speed >= EXIT_MOVE_SPEED)
			if left_by_walk or elapsed_sec > auto_exit_at_sec then
				auto_active = false
				destroy_orbit_cam(true)
				vise.log("[shower_cam_unlock] auto-orbit ended (left shower)")
				return
			end
		end
	end

	-- 5. Drive 360-degree orbit camera while active (auto or manual).
	if auto_active or manual_active then
		update_active_orbit(ped, step_dt, in_shower_outfit, gameplay_cam)
	end
end

vise.log(
	string.format(
		"[shower_cam_unlock] loaded v4 (auto=true, wall_clip_fix=true, shower_outfit=0x%08X, toggle=LB+DPAD_DOWN/F2, orbit=RS, zoom=LB+RY, height=LB+LY, turn180=LB+DPAD_LEFT/HOME)",
		SHOWER_OUTFIT_HASH
	)
)

vise.on_tick(function(dt: number)
	local ok, err = pcall(tick, dt)
	if not ok then
		warn_throttled("tick", err)
		pcall(reset_state, "error", true)
	end
end)

vise.on_unload(function(reason: string)
	pcall(reset_state, nil, reason ~= "shutdown")
	logged_first_auto = false
	vise.log("[shower_cam_unlock] unloaded (reason=" .. tostring(reason) .. ")")
end)
