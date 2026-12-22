-- motel_sleep.luau -- Sleep & rest 8 hours at verified motels, hotels, safehouses, indoor beds & benches
-- Runtime-only VISE Luau mod (100% runtime-only, zero save writes, zero new hotkeys, uses PromptHub).
--
-- Features:
-- - Verified GTA VI 1.0.2.1 lodging locations extracted from game POI metadata:
--   * Motels, hotels & inns (configurable small fee, default $25, verified via wallet balance
--     INVENTORY::_INVENTORY_GET_ITEM_QUANTITY_IN_PATHSET and debited via VISE::_ADD_CASH).
--   * Safehouses, houses & apartments (free, $0).
--   * Indoor bed & mattress props (prop_am_bed_*, prop_am_mattress_*) anchored directly on beds.
--   * Optional seated 8-hour nap on benches, chairs, sofas & loungers (cooperates seamlessly with
--     world_seating.luau via `vise.events` "world_seating:state" and PromptHub priority arbitration).
-- - Sleep sequence (non-blocking state machine with guaranteed fade-in recovery):
--   1. Fade out via CAMERA::_INITIATE_SCREEN_FADE_OUT
--   2. Deduct motel fee (if applicable), advance clock +8h via CLOCK::ADD_TO_CLOCK_TIME
--      (with CLOCK::SET_CLOCK_TIME verification fallback), restore full health & stamina/fatigue,
--      and clear blood/dirt/sweat/wetness/decals for both player and nearby partner
--   3. Revoke fade-out cleanly via CAMERA::_REVOKE_SCREEN_FADE_OUT
-- - Strictly gated OFF during missions, cutscenes, loading screens, player switches, combat,
--   wanted levels (> 0), vehicles, ragdoll, swimming, or death. Never writes to data/ saves.

local PromptHub = require("prompt_hub")

local LOG_PREFIX = "[motel_sleep] "

local VOL_SPHERE_HASH = 0xE63A0D71 -- joaat("volSphere")
local ENTITY_TYPE_OBJECT = 3

local CURRENCY_CASH = 0x7C407083 -- joaat("CURRENCY_CASH")
local PATHSET_PLAYER_CURRENCY = 0x96F2DE61 -- joaat("PATHSET_PLAYER_CURRENCY")
local PERSCHAR_JASON = 0x072B3FF4
local PERSCHAR_LUCIA = 0xD058819F

local FADE_TOKEN = 0x4D534C50 -- "MSLP" request token for _INITIATE/_REVOKE_SCREEN_FADE_OUT
local NULL_U64 = "0x0000000000000000"
local ZERO_HANDLE = string.rep("\0", 16)

-- ============================================================================
-- Configuration (tune any knob below; zero new hotkeys)
-- ============================================================================
local MOTEL_FEE_DOLLARS = 25
local SLEEP_HOURS = 8
local ALLOW_INDOOR_BED_PROPS = true
local ALLOW_SEATED_NAP = true

local LODGING_SCAN_INTERVAL_SEC = 0.50
local LODGING_PROMPT_RANGE_M = 3.20
local LODGING_ZONE_RADIUS_M = 12.0
local BED_SCAN_RADIUS_M = 4.50
local PARTNER_HEAL_RADIUS_M = 16.0
local NAP_SETTLE_SEC = 1.10

local FADE_OUT_MIN_SEC = 0.25
local FADE_OUT_TIMEOUT_SEC = 0.85
local FADE_IN_TIMEOUT_SEC = 0.65
local FADE_REVOKE_WATCHDOG_SEC = 10.0
local HINT_DURATION_SEC = 3.2
local ERROR_LOG_COOLDOWN_SEC = 10.0
local MAX_SCAN_ITEMS = 64

type LodgingSpot = {
	id: string,
	name: string,
	kind: string, -- "motel" | "hotel" | "inn" | "safehouse"
	fee: number,
	x: number,
	y: number,
	z: number,
	radius: number,
}

-- Verified GTA VI 1.0.2.1 lodging POIs extracted from local game metadata.
local LODGING_SPOTS: { LodgingSpot } = {
	-- Safehouses, Houses & Apartments (Free)
	{ id = "jasons_keys_house", name = "Jason's Keys House", kind = "safehouse", fee = 0, x = -2350.00, y = -5536.60, z = 7.10, radius = LODGING_ZONE_RADIUS_M },
	{ id = "watson_bay_safehouse", name = "Watson Bay Safehouse", kind = "safehouse", fee = 0, x = -4582.70, y = -2945.80, z = 2.40, radius = LODGING_ZONE_RADIUS_M },
	{ id = "bayside_apartment", name = "Bayside Apartment", kind = "safehouse", fee = 0, x = -466.60, y = 1231.90, z = 3.80, radius = LODGING_ZONE_RADIUS_M },
	{ id = "pegassi_residences_a", name = "Pegassi Residences", kind = "safehouse", fee = 0, x = -28.60, y = -939.30, z = 9.70, radius = LODGING_ZONE_RADIUS_M },
	{ id = "pegassi_residences_b", name = "Pegassi Residences Penthouse", kind = "safehouse", fee = 0, x = -11.60, y = -913.90, z = 185.40, radius = LODGING_ZONE_RADIUS_M },
	{ id = "parlor_apartments", name = "Parlor Apartments", kind = "safehouse", fee = 0, x = -1339.70, y = 702.40, z = 4.00, radius = LODGING_ZONE_RADIUS_M },
	{ id = "waterfront_suites", name = "Waterfront Suites", kind = "safehouse", fee = 0, x = 1137.90, y = 2365.60, z = 5.60, radius = LODGING_ZONE_RADIUS_M },
	{ id = "ivy_apartment_homes", name = "Ivy Apartment Homes", kind = "safehouse", fee = 0, x = -595.50, y = 1092.20, z = 6.20, radius = LODGING_ZONE_RADIUS_M },
	{ id = "vespucci_mansion", name = "Vespucci Mansion", kind = "safehouse", fee = 0, x = 489.20, y = 1212.50, z = 3.00, radius = LODGING_ZONE_RADIUS_M },
	{ id = "cecilias_mansion", name = "Cecilia's Mansion", kind = "safehouse", fee = 0, x = -1417.30, y = 3367.70, z = 33.70, radius = LODGING_ZONE_RADIUS_M },
	{ id = "la_perle_trap_house", name = "La Perle Trap House", kind = "safehouse", fee = 0, x = -785.10, y = 1703.80, z = 4.80, radius = LODGING_ZONE_RADIUS_M },
	{ id = "southside_trap_house", name = "Southside Trap House", kind = "safehouse", fee = 0, x = -1719.90, y = -2156.70, z = 7.50, radius = LODGING_ZONE_RADIUS_M },
	{ id = "stash_house_a", name = "Stash House", kind = "safehouse", fee = 0, x = -6367.70, y = 4330.80, z = 11.20, radius = LODGING_ZONE_RADIUS_M },
	{ id = "stash_house_b", name = "Stash House", kind = "safehouse", fee = 0, x = -6359.20, y = 4321.40, z = 13.30, radius = LODGING_ZONE_RADIUS_M },

	-- Motels, Inns & Hotels ($25 configurable fee)
	{ id = "port_gellhorn_motel", name = "Port Gellhorn Motel", kind = "motel", fee = MOTEL_FEE_DOLLARS, x = -5362.80, y = 3483.10, z = 67.30, radius = LODGING_ZONE_RADIUS_M },
	{ id = "starlet_motel_a", name = "Starlet Motel", kind = "motel", fee = MOTEL_FEE_DOLLARS, x = -5366.10, y = 3489.60, z = 67.00, radius = LODGING_ZONE_RADIUS_M },
	{ id = "starlet_motel_b", name = "Starlet Motel East", kind = "motel", fee = MOTEL_FEE_DOLLARS, x = -5325.60, y = 3443.10, z = 67.00, radius = LODGING_ZONE_RADIUS_M },
	{ id = "la_cascara_motel", name = "La Cascara Motel", kind = "motel", fee = MOTEL_FEE_DOLLARS, x = -6851.00, y = 3949.60, z = 5.70, radius = LODGING_ZONE_RADIUS_M },
	{ id = "manatee_motel", name = "Manatee Motel", kind = "motel", fee = MOTEL_FEE_DOLLARS, x = -3027.90, y = -4114.10, z = 2.90, radius = LODGING_ZONE_RADIUS_M },
	{ id = "big_day_motel", name = "Big Day Motel", kind = "motel", fee = MOTEL_FEE_DOLLARS, x = -2806.30, y = 4514.10, z = 24.30, radius = LODGING_ZONE_RADIUS_M },
	{ id = "grayson_motel", name = "Grayson Motel", kind = "motel", fee = MOTEL_FEE_DOLLARS, x = -4238.50, y = 7337.80, z = 51.90, radius = LODGING_ZONE_RADIUS_M },
	{ id = "plaza_island_motel", name = "Plaza Island Motel", kind = "motel", fee = MOTEL_FEE_DOLLARS, x = -5151.70, y = -3125.20, z = 3.90, radius = LODGING_ZONE_RADIUS_M },
	{ id = "sky_veranda_motel", name = "Sky Veranda Motel", kind = "motel", fee = MOTEL_FEE_DOLLARS, x = -4951.90, y = -3525.60, z = 4.40, radius = LODGING_ZONE_RADIUS_M },
	{ id = "sunlite_motel", name = "Sunlite Motel", kind = "motel", fee = MOTEL_FEE_DOLLARS, x = 1914.70, y = 415.50, z = 7.70, radius = LODGING_ZONE_RADIUS_M },
	{ id = "sunrise_motel", name = "Sunrise Motel", kind = "motel", fee = MOTEL_FEE_DOLLARS, x = -947.40, y = -930.30, z = 3.20, radius = LODGING_ZONE_RADIUS_M },
	{ id = "velvet_palm_motel", name = "Velvet Palm Motel", kind = "motel", fee = MOTEL_FEE_DOLLARS, x = -1139.60, y = -971.80, z = 2.40, radius = LODGING_ZONE_RADIUS_M },
	{ id = "break_inn", name = "Break Inn", kind = "inn", fee = MOTEL_FEE_DOLLARS, x = -460.00, y = 323.40, z = 3.10, radius = LODGING_ZONE_RADIUS_M },
	{ id = "easy_inn", name = "Easy Inn", kind = "inn", fee = MOTEL_FEE_DOLLARS, x = -6105.10, y = 4371.60, z = 17.00, radius = LODGING_ZONE_RADIUS_M },
	{ id = "sweetbay_inn", name = "Sweetbay Inn", kind = "inn", fee = MOTEL_FEE_DOLLARS, x = -6823.70, y = 158.70, z = 15.90, radius = LODGING_ZONE_RADIUS_M },
	{ id = "albany_hotel", name = "Albany Hotel", kind = "hotel", fee = MOTEL_FEE_DOLLARS, x = 1928.70, y = 1820.90, z = 7.50, radius = LODGING_ZONE_RADIUS_M },
	{ id = "annabelle_hotel", name = "Annabelle Hotel", kind = "hotel", fee = MOTEL_FEE_DOLLARS, x = 1772.40, y = -201.40, z = 8.70, radius = LODGING_ZONE_RADIUS_M },
	{ id = "banner_hotel", name = "Banner Hotel & Spa", kind = "hotel", fee = MOTEL_FEE_DOLLARS, x = -734.60, y = -461.90, z = 3.70, radius = LODGING_ZONE_RADIUS_M },
	{ id = "boardwalk_hotel", name = "Boardwalk Hotel", kind = "hotel", fee = MOTEL_FEE_DOLLARS, x = 1915.80, y = 574.80, z = 3.50, radius = LODGING_ZONE_RADIUS_M },
	{ id = "charleston_hotel", name = "Charleston Hotel", kind = "hotel", fee = MOTEL_FEE_DOLLARS, x = 1951.60, y = 862.10, z = 5.00, radius = LODGING_ZONE_RADIUS_M },
	{ id = "high_tide_hotel", name = "High Tide Hotel", kind = "hotel", fee = MOTEL_FEE_DOLLARS, x = 1928.20, y = 1866.80, z = 7.20, radius = LODGING_ZONE_RADIUS_M },
	{ id = "hotel_sapphire", name = "Hotel Sapphire", kind = "hotel", fee = MOTEL_FEE_DOLLARS, x = 1673.00, y = 1812.00, z = 6.50, radius = LODGING_ZONE_RADIUS_M },
	{ id = "kowaachobee_hotel", name = "Kowaachobee Hotel", kind = "hotel", fee = MOTEL_FEE_DOLLARS, x = -4059.40, y = 740.80, z = 3.60, radius = LODGING_ZONE_RADIUS_M },
	{ id = "rico_huxley_hotels", name = "Rico Huxley Hotels", kind = "hotel", fee = MOTEL_FEE_DOLLARS, x = -569.30, y = -608.80, z = 3.10, radius = LODGING_ZONE_RADIUS_M },
	{ id = "high_life_hotel", name = "The High Life Hotel", kind = "hotel", fee = MOTEL_FEE_DOLLARS, x = 1963.60, y = -270.40, z = 8.10, radius = LODGING_ZONE_RADIUS_M },
	{ id = "kimberley_hotel", name = "The Kimberley Hotel", kind = "hotel", fee = MOTEL_FEE_DOLLARS, x = 1925.60, y = 968.90, z = 6.10, radius = LODGING_ZONE_RADIUS_M },
	{ id = "y_hotel", name = "Y Hotel", kind = "hotel", fee = MOTEL_FEE_DOLLARS, x = 1960.40, y = 1571.30, z = 4.50, radius = LODGING_ZONE_RADIUS_M },
}

-- Verified GTA VI 1.0.2.1 bed & mattress props (MM3-64 uppercase hashes).
local BED_PROPS: { [string]: string } = {
	["0XAFE2FDBE7932AEE1"] = "prop_am_bed_ky35_hse1b_01a", -- vise-validate: model-hash
	["0XFA542A80AC73D13E"] = "prop_am_bed_queen_01a", -- vise-validate: model-hash
	["0XA115D101AEFAF5EA"] = "prop_am_mattress_double_02a", -- vise-validate: model-hash
	["0X5B6360AFA8343B03"] = "prop_am_rub_mattress_01a", -- vise-validate: model-hash
}

local dynamic_bed_props: { [string]: string } = {}

type SleepOption = {
	id: string,
	label: string,
	prompt_text: string,
	priority: number,
	fee: number,
	x: number,
	y: number,
	z: number,
	source: string,
}

type SeatedPeerState = {
	active: boolean,
	nap_eligible: boolean,
	kind: string?,
	x: number,
	y: number,
	z: number,
	since_sec: number,
}

local elapsed_sec = 0.0
local next_scan_sec = 0.0
local next_warn_sec = 0.0

local tracked_ped: string? = nil
local current_option: SleepOption? = nil

local sleep_stage = "idle" -- "idle" | "fade_out" | "fade_in"
local stage_started_sec = 0.0
local pending_sleep: SleepOption? = nil
local fade_initiated = false
local fade_pending_revoke = false
local fade_revoke_deadline_sec = 0.0

local seated_peer: SeatedPeerState = {
	active = false,
	nap_eligible = false,
	kind = nil,
	x = 0.0,
	y = 0.0,
	z = 0.0,
	since_sec = 0.0,
}

local prompt_handle: any = nil
local prompt_was_active = false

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
	local ok, r1, r2, r3 = pcall(vise.native.call, name, sig, ...)
	if not ok then
		log_warn(name .. " failed: " .. tostring(r1))
		return false, nil
	end
	return true, r1, r2, r3
end

local function show_hint(title: string, body: string)
	local b_title = buffer.create(#title + 1)
	buffer.writestring(b_title, 0, title)
	local b_body = buffer.create(#body + 1)
	buffer.writestring(b_body, 0, body)
	pcall(vise.native.call, "VISE::_SHOW_HINT", "buf,buf,f32,u32,u32,u32,u32->i32", b_title, b_body, HINT_DURATION_SEC, 0, 0, 0, 0)
end

if vise and vise.events and vise.events.on then
	pcall(vise.events.on, "world_seating:state", function(payload: any)
		if type(payload) == "table" and payload.active == true then
			local was_active = seated_peer.active
			seated_peer.active = true
			seated_peer.nap_eligible = payload.nap_eligible == true
			seated_peer.kind = if type(payload.kind) == "string" then payload.kind else nil
			if is_finite_number(payload.x) and is_finite_number(payload.y) and is_finite_number(payload.z) then
				seated_peer.x = payload.x :: number
				seated_peer.y = payload.y :: number
				seated_peer.z = payload.z :: number
			end
			if not was_active then
				seated_peer.since_sec = elapsed_sec
				next_scan_sec = math.min(next_scan_sec, elapsed_sec + NAP_SETTLE_SEC)
			end
		else
			seated_peer.active = false
			seated_peer.nap_eligible = false
			seated_peer.kind = nil
			if current_option ~= nil and (current_option :: SleepOption).id == "seated_nap" then
				current_option = nil
			end
			next_scan_sec = elapsed_sec
		end
	end)

	pcall(vise.events.on, "motel_sleep:register_bed", function(payload: any)
		if type(payload) ~= "table" or type(payload.model) ~= "string" then
			return
		end
		local mh = string.upper(payload.model)
		if string.match(mh, "^0X%x+$") == nil or mh == NULL_U64 then
			return
		end
		local label = if type(payload.name) == "string" and payload.name ~= "" then payload.name else "Bed"
		dynamic_bed_props[mh] = label
	end)
end

local function lookup_bed_prop(mh: string): string?
	local n = BED_PROPS[mh]
	if n ~= nil then
		return n
	end
	return dynamic_bed_props[mh]
end

local function get_cash_balance(ped: string): (boolean, number)
	local ok_inv, inv_raw = safe_call("INVENTORY::_INVENTORY_GET_INVENTORY_ID_FROM_PED", "h->i32", ped)
	if not ok_inv or not is_finite_number(inv_raw) then
		return false, 0
	end
	local inv_id = math.floor(inv_raw :: number)
	local ok_qty, qty_raw = safe_call(
		"INVENTORY::_INVENTORY_GET_ITEM_QUANTITY_IN_PATHSET",
		"i32,u32,u32->i64",
		inv_id,
		CURRENCY_CASH,
		PATHSET_PLAYER_CURRENCY
	)
	if not ok_qty or not is_finite_number(qty_raw) then
		return false, 0
	end
	return true, math.max(0, math.floor(qty_raw :: number))
end

local function revoke_fade_safe(allow_natives: boolean)
	if fade_initiated then
		fade_initiated = false
		if allow_natives then
			safe_call("CAMERA::_REVOKE_SCREEN_FADE_OUT", "u32,i32,i32->", FADE_TOKEN, 0, 0)
			-- Binary 0x01DC53D0/0x01DC5300 key fade requests by (currentGameScriptThreadId, token):
			-- arm cross-tick watchdog so if VISE ticked on a different script thread, we keep retrying
			-- _REVOKE_SCREEN_FADE_OUT on subsequent ticks until the screen actually fades back in.
			fade_pending_revoke = true
			fade_revoke_deadline_sec = elapsed_sec + FADE_REVOKE_WATCHDOG_SEC
		else
			fade_pending_revoke = false
			fade_revoke_deadline_sec = 0.0
		end
	end
end

local function is_screen_still_faded(): boolean
	local ok_fi, faded_in = safe_call("CAMERA::IS_SCREEN_FADED_IN", "->b")
	local ok_fo, faded_out = safe_call("CAMERA::IS_SCREEN_FADED_OUT", "->b")
	local ok_fgo, fading_out = safe_call("CAMERA::IS_SCREEN_FADING_OUT", "->b")
	if ok_fgo and fading_out == true then
		return true
	end
	if ok_fi and faded_in == false then
		return true
	end
	if ok_fo and faded_out == true and not (ok_fi and faded_in == true) then
		return true
	end
	return false
end

local function step_fade_revoke_watchdog()
	if not fade_pending_revoke then
		return
	end
	if is_screen_still_faded() then
		safe_call("CAMERA::_REVOKE_SCREEN_FADE_OUT", "u32,i32,i32->", FADE_TOKEN, 0, 0)
		if elapsed_sec >= fade_revoke_deadline_sec then
			log_warn("fade revoke watchdog expired after " .. tostring(FADE_REVOKE_WATCHDOG_SEC) .. "s")
			fade_pending_revoke = false
			fade_revoke_deadline_sec = 0.0
		end
	else
		fade_pending_revoke = false
		fade_revoke_deadline_sec = 0.0
	end
end

local function abort_sleep(reason: string?, allow_natives: boolean)
	local was_sleeping = sleep_stage ~= "idle"
	revoke_fade_safe(allow_natives)
	sleep_stage = "idle"
	pending_sleep = nil
	if was_sleeping and reason ~= nil then
		log_info("sleep aborted (" .. reason .. "); screen fade revoked cleanly")
	end
end

local function find_nearby_bed_prop(px: number, py: number, pz: number): (number?, number?, number?, string?)
	if not ALLOW_INDOOR_BED_PROPS then
		return nil, nil, nil, nil
	end
	local vol = -1
	local itemset = 0
	local best_x: number? = nil
	local best_y: number? = nil
	local best_z: number? = nil
	local best_name: string? = nil
	local best_d2 = BED_SCAN_RADIUS_M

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
		BED_SCAN_RADIUS_M,
		BED_SCAN_RADIUS_M,
		BED_SCAN_RADIUS_M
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
		safe_call("ENTITY::_GET_ENTITY_ALL_IN_VOLUME", "i32,i32,i32->i32", vol, itemset, ENTITY_TYPE_OBJECT)
		local ok_n, sz_raw = safe_call("ITEMSETS::GET_ITEMSET_SIZE", "i32->i32", itemset)
		if ok_n and is_finite_number(sz_raw) then
			local count = math.min(math.max(0, math.floor(sz_raw :: number)), MAX_SCAN_ITEMS)
			for i = 0, count - 1 do
				local ok_it, item_raw = safe_call("ITEMSETS::GET_INDEXED_ITEM_IN_ITEMSET", "i32,i32->i32", i, itemset)
				if ok_it and is_finite_number(item_raw) then
					local ok_e, ent = safe_call("MISC::_GET_ENTITY_FROM_ITEM", "i32->h", math.floor(item_raw :: number))
					if ok_e and is_valid_handle(ent) then
						local ok_m, m_raw = safe_call("ENTITY::GET_ENTITY_MODEL", "h->u64", ent)
						if ok_m and type(m_raw) == "string" then
							local bed_name = lookup_bed_prop(string.upper(m_raw :: string))
							if bed_name ~= nil then
								local ok_mis, is_mis = safe_call("ENTITY::IS_ENTITY_A_MISSION_ENTITY", "h->b", ent)
								local ok_c, bx, by, bz = safe_call("ENTITY::GET_ENTITY_COORDS", "h,b->v3", ent, true)
								if (not ok_mis or is_mis ~= true) and ok_c and is_finite_number(bx) and is_finite_number(by) and is_finite_number(bz) then
									local dx = (bx :: number) - px
									local dy = (by :: number) - py
									local dz = math.abs((bz :: number) - pz)
									local d2 = math.sqrt(dx * dx + dy * dy)
									if dz <= 2.2 and d2 < best_d2 then
										best_d2 = d2
										best_x = bx :: number
										best_y = by :: number
										best_z = bz :: number
										best_name = bed_name
									end
								end
							end
						end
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

	return best_x, best_y, best_z, best_name
end

local function find_nearest_lodging_poi(px: number, py: number, pz: number): (LodgingSpot?, number)
	local best: LodgingSpot? = nil
	local best_dist = math.huge
	for _, spot in ipairs(LODGING_SPOTS) do
		local dx = px - spot.x
		local dy = py - spot.y
		local dz = math.abs(pz - spot.z)
		local d2 = math.sqrt(dx * dx + dy * dy)
		if d2 <= spot.radius and dz <= 5.5 and d2 < best_dist then
			best = spot
			best_dist = d2
		end
	end
	return best, best_dist
end

local function refresh_sleep_option(ped: string)
	local ok_c, px_r, py_r, pz_r = safe_call("ENTITY::GET_ENTITY_COORDS", "h,b->v3", ped, true)
	if not ok_c or not is_finite_number(px_r) or not is_finite_number(py_r) or not is_finite_number(pz_r) then
		current_option = nil
		return
	end
	local px, py, pz = px_r :: number, py_r :: number, pz_r :: number

	-- 1. Seated bench/chair/sofa/lounger 8h nap (cooperates cleanly with world_seating.luau)
	if ALLOW_SEATED_NAP and seated_peer.active and seated_peer.nap_eligible then
		if (elapsed_sec - seated_peer.since_sec) >= NAP_SETTLE_SEC then
			current_option = {
				id = "seated_nap",
				label = "Bench/Chair Nap",
				prompt_text = string.format("Nap %dh (Move to stand)", SLEEP_HOURS),
				priority = 120, -- Outranks world_seating "Stand up" (90) while seated idle
				fee = 0,
				x = px,
				y = py,
				z = pz + 0.40,
				source = "seated:" .. tostring(seated_peer.kind or "seat"),
			}
			return
		end
		current_option = nil
		return
	end

	-- 2. Lodging POI & indoor bed detection
	local poi, _ = find_nearest_lodging_poi(px, py, pz)
	local ok_int, int_raw = safe_call("INTERIOR::GET_INTERIOR_FROM_ENTITY", "h->i32", ped)
	local interior_id = if ok_int and is_finite_number(int_raw) then math.floor(int_raw :: number) else 0
	local bx: number? = nil
	local by: number? = nil
	local bz: number? = nil
	local bed_name: string? = nil
	if poi ~= nil or interior_id ~= 0 then
		bx, by, bz, bed_name = find_nearby_bed_prop(px, py, pz)
	end

	if poi ~= nil then
		local spot = poi :: LodgingSpot
		-- Prefer anchoring the prompt directly onto a bed prop if indoors inside the lodging,
		-- otherwise anchor at the lodging doorway/desk within prompt range.
		local ax, ay, az = spot.x, spot.y, spot.z + 0.35
		local dist_to_anchor = math.sqrt((px - spot.x) ^ 2 + (py - spot.y) ^ 2)
		if bx ~= nil and by ~= nil and bz ~= nil then
			ax, ay, az = bx :: number, by :: number, (bz :: number) + 0.45
			dist_to_anchor = math.sqrt((px - (bx :: number)) ^ 2 + (py - (by :: number)) ^ 2)
		end
		if dist_to_anchor <= LODGING_PROMPT_RANGE_M or (interior_id ~= 0 and bx ~= nil) then
			local txt = if spot.fee > 0
				then string.format("Rest %dh ($%d)", SLEEP_HOURS, spot.fee)
				else string.format("Sleep %dh", SLEEP_HOURS)
			current_option = {
				id = spot.id,
				label = spot.name,
				prompt_text = txt,
				priority = 150,
				fee = spot.fee,
				x = ax,
				y = ay,
				z = az,
				source = "poi:" .. spot.id,
			}
			return
		end
	elseif bx ~= nil and by ~= nil and bz ~= nil and interior_id ~= 0 then
		-- Indoor bed/mattress outside paid motels/hotels (safehouse / apartment / stash interiors): free.
		local d_bed = math.sqrt((px - (bx :: number)) ^ 2 + (py - (by :: number)) ^ 2)
		if d_bed <= LODGING_PROMPT_RANGE_M then
			current_option = {
				id = "indoor_bed",
				label = tostring(bed_name or "Bed"),
				prompt_text = string.format("Sleep %dh", SLEEP_HOURS),
				priority = 150,
				fee = 0,
				x = bx :: number,
				y = by :: number,
				z = (bz :: number) + 0.45,
				source = "bed:" .. tostring(bed_name),
			}
			return
		end
	end

	current_option = nil
end

local function restore_ped_wellness(p: string, perschar_hash: number?)
	local ok_ex, exists = safe_call("ENTITY::DOES_ENTITY_EXIST", "h->b", p)
	if not ok_ex or exists ~= true then
		return
	end
	local ok_dead, is_dead = safe_call("ENTITY::IS_ENTITY_DEAD", "h->b", p)
	if ok_dead and is_dead == true then
		return
	end

	local ok_hp, cur_hp = safe_call("ENTITY::GET_ENTITY_HEALTH", "h->i32", p)
	local ok_max, max_hp = safe_call("PED::GET_PED_MAX_HEALTH", "h->i32", p)
	if ok_max and is_finite_number(max_hp) and (max_hp :: number) > 0 then
		local target_hp = math.floor(max_hp :: number)
		if not ok_hp or not is_finite_number(cur_hp) or math.floor(cur_hp :: number) < target_hp then
			safe_call("ENTITY::SET_ENTITY_HEALTH", "h,i32,u64,u64,b,b->", p, target_hp, NULL_U64, NULL_U64, true, true)
		end
	end

	-- Clear fatigue / restore stamina & clean blood, dirt, sweat, decals, and wetness.
	safe_call("PED::_RESET_PED_STAMINA", "h->", p)
	safe_call("PED::_RESTORE_PED_STAMINA", "h,f32->", p, 100.0)
	safe_call("PED::CLEAR_PED_BLOOD_DAMAGE", "h->", p)
	safe_call("PED::CLEAR_PED_ENV_DIRT", "h->", p)
	safe_call("PED::_CLEAR_PED_SWEAT", "h->", p)
	safe_call("PED::CLEAR_PED_WETNESS", "h->", p)
	safe_call("PED::_SET_PED_WETNESS_AMOUNT", "h,f32->", p, 0.0)
	safe_call("PED::_SET_PED_HAIR_WETNESS", "h,f32->", p, 0.0)
	for zone = 0, 5 do
		safe_call("PED::CLEAR_PED_DAMAGE_DECAL_BY_ZONE", "h,i32,i32->", p, zone, 0)
	end

	if perschar_hash ~= nil and (perschar_hash == PERSCHAR_JASON or perschar_hash == PERSCHAR_LUCIA) then
		safe_call("PERSCHAR::_RESET_PERSCHAR_DIRT", "u32->", perschar_hash)
	end
end

local function apply_sleep_effects(ped: string, player_idx: number, opt: SleepOption)
	-- Deduct motel/hotel fee strictly on completion (fail-closed cash check & return-value verification).
	if opt.fee > 0 then
		local ok_bal, balance = get_cash_balance(ped)
		if not ok_bal or balance < opt.fee then
			log_warn(string.format("skipped %s fee deduction ($%d available < $%d)", opt.label, balance, opt.fee))
			return
		end
		local ok_add, after_raw = safe_call("VISE::_ADD_CASH", "u32,i64->i64", PATHSET_PLAYER_CURRENCY, -opt.fee)
		if not ok_add or not is_finite_number(after_raw) then
			log_warn(string.format("cash deduction failed at %s; skipping sleep", opt.label))
			return
		end
		local after = math.floor(after_raw :: number)
		if (balance - after) < opt.fee then
			log_warn(string.format("cash balance did not decrease by $%d at %s (before=$%d after=$%d); skipping sleep", opt.fee, opt.label, balance, after))
			return
		end
	end

	-- Advance in-game clock by SLEEP_HOURS (+8 hours).
	local ok_h0, h0_raw = safe_call("CLOCK::GET_CLOCK_HOURS", "->i32")
	local ok_m0, m0_raw = safe_call("CLOCK::GET_CLOCK_MINUTES", "->i32")
	local ok_s0, s0_raw = safe_call("CLOCK::GET_CLOCK_SECONDS", "->i32")
	safe_call("CLOCK::ADD_TO_CLOCK_TIME", "i32,i32,i32->", SLEEP_HOURS, 0, 0)

	if ok_h0 and is_finite_number(h0_raw) then
		local h0 = math.floor(h0_raw :: number)
		local m0 = if ok_m0 and is_finite_number(m0_raw) then math.floor(m0_raw :: number) else 0
		local s0 = if ok_s0 and is_finite_number(s0_raw) then math.floor(s0_raw :: number) else 0
		local ok_h1, h1_raw = safe_call("CLOCK::GET_CLOCK_HOURS", "->i32")
		if ok_h1 and is_finite_number(h1_raw) and math.floor(h1_raw :: number) == h0 then
			local next_h = (h0 + SLEEP_HOURS) % 24
			safe_call("CLOCK::SET_CLOCK_TIME", "i32,i32,i32,b->", next_h, m0, s0, true)
		end
	end

	-- Identify active character and partner for wellness + dirt cleanup.
	local ok_who, who_raw = safe_call("PLAYER::_GET_PLAYER_CHARACTER_HASH", "i32->u32", player_idx)
	local who = if ok_who and is_finite_number(who_raw) then math.floor(who_raw :: number) else 0
	restore_ped_wellness(ped, if who == PERSCHAR_JASON or who == PERSCHAR_LUCIA then who else nil)

	local ok_pt, partner_raw = safe_call("PLAYER::_GET_PARTNER_PED", "->h")
	if ok_pt and is_valid_handle(partner_raw) and partner_raw ~= ped then
		local p_ped = partner_raw :: string
		local ok_pc, px, py, pz = safe_call("ENTITY::GET_ENTITY_COORDS", "h,b->v3", ped, true)
		local ok_rc, rx, ry, rz = safe_call("ENTITY::GET_ENTITY_COORDS", "h,b->v3", p_ped, true)
		if ok_pc and ok_rc and is_finite_number(px) and is_finite_number(py) and is_finite_number(rx) and is_finite_number(ry) then
			local d2 = math.sqrt(((rx :: number) - (px :: number)) ^ 2 + ((ry :: number) - (py :: number)) ^ 2)
			local dz = if is_finite_number(pz) and is_finite_number(rz) then math.abs((rz :: number) - (pz :: number)) else 0.0
			if d2 <= PARTNER_HEAL_RADIUS_M and dz <= 5.0 then
				local partner_char: number? = if who == PERSCHAR_JASON
					then PERSCHAR_LUCIA
					elseif who == PERSCHAR_LUCIA then PERSCHAR_JASON
					else nil
				restore_ped_wellness(p_ped, partner_char)
			end
		end
	end

	log_info(string.format("slept +%dh at %s (fee=$%d)", SLEEP_HOURS, opt.label, opt.fee))
end

local function begin_sleep(opt: SleepOption, ped: string)
	if sleep_stage ~= "idle" or fade_pending_revoke then
		return
	end
	if opt.fee > 0 then
		local ok_bal, balance = get_cash_balance(ped)
		if not ok_bal or balance < opt.fee then
			log_info(string.format("cannot sleep at %s (need $%d, have $%d)", opt.label, opt.fee, balance))
			show_hint(opt.label, string.format("Need $%d to rent a room.", opt.fee))
			return
		end
	end

	pending_sleep = opt
	sleep_stage = "fade_out"
	stage_started_sec = elapsed_sec
	fade_initiated = true
	fade_pending_revoke = false
	fade_revoke_deadline_sec = 0.0
	safe_call("CAMERA::_INITIATE_SCREEN_FADE_OUT", "u32,i32,i32,i32,i32,b,i32,i32->", FADE_TOKEN, 0, 0, 0, 0, true, 0, 0)
end

local function step_sleep_machine(ped: string, player_idx: number)
	local stage_elapsed = elapsed_sec - stage_started_sec

	if sleep_stage == "fade_out" then
		local ok_fo, faded_out = safe_call("CAMERA::IS_SCREEN_FADED_OUT", "->b")
		local min_done = stage_elapsed >= FADE_OUT_MIN_SEC
		local ready = (min_done and ok_fo and faded_out == true) or (stage_elapsed >= FADE_OUT_TIMEOUT_SEC)
		if ready then
			local opt = pending_sleep
			if opt ~= nil then
				local ok_apply, err = pcall(apply_sleep_effects, ped, player_idx, opt :: SleepOption)
				if not ok_apply then
					log_warn("sleep apply failed: " .. tostring(err))
				end
			end
			pending_sleep = nil
			sleep_stage = "fade_in"
			stage_started_sec = elapsed_sec
			revoke_fade_safe(true)
		end
		return
	end

	if sleep_stage == "fade_in" then
		if not is_screen_still_faded() then
			fade_pending_revoke = false
			fade_revoke_deadline_sec = 0.0
			sleep_stage = "idle"
		elseif stage_elapsed >= FADE_IN_TIMEOUT_SEC then
			-- Leave fade_pending_revoke armed so step_fade_revoke_watchdog keeps retrying across script threads.
			sleep_stage = "idle"
		end
	end
end

local function register_prompt_once()
	if prompt_handle ~= nil then
		return
	end
	prompt_handle = PromptHub.register({
		id = "motel_sleep:rest",
		group = "world",
		priority = 150,
		cooldown_s = 0.80,
		range = LODGING_PROMPT_RANGE_M + 0.50,
		text = "Sleep 8h",
		pos = { 1.0, 1.0, 1.0 },
		enabled = false,
		when = function()
			return sleep_stage == "idle" and not fade_pending_revoke and current_option ~= nil
		end,
		on_press = function()
			if sleep_stage == "idle" and current_option ~= nil and tracked_ped ~= nil then
				begin_sleep(current_option :: SleepOption, tracked_ped :: string)
			end
		end,
	})
end

local function tick_prompt_hub(step_dt: number)
	local want_prompt = sleep_stage == "idle" and current_option ~= nil
	if want_prompt or prompt_was_active or prompt_handle ~= nil then
		if want_prompt then
			register_prompt_once()
		end
		if prompt_handle ~= nil then
			if want_prompt and current_option ~= nil then
				local o = current_option :: SleepOption
				prompt_handle:set_pos(o.x, o.y, o.z)
				prompt_handle:set_priority(o.priority)
				prompt_handle:set_text(o.prompt_text)
				prompt_handle:set_enabled(true)
			else
				prompt_handle:set_enabled(false)
			end
			PromptHub.tick(step_dt)
		end
		prompt_was_active = want_prompt
	end
end

local function reset_state(reason: string?, allow_natives: boolean)
	abort_sleep(reason, allow_natives)
	current_option = nil
	tracked_ped = nil
	next_scan_sec = elapsed_sec + LODGING_SCAN_INTERVAL_SEC
end

local function tick(dt: number)
	local step_dt = if is_finite_number(dt) and dt > 0.0 then math.min(dt, 0.25) else (1.0 / 60.0)
	elapsed_sec += step_dt

	-- Hard safety gates: never sleep during loading, switch, cutscene, mission, combat, vehicle, wanted.
	local ok_load, loading = safe_call("DLC::GET_IS_LOADING_SCREEN_ACTIVE", "->b")
	if not ok_load or loading == true then
		reset_state("loading", true)
		tick_prompt_hub(step_dt)
		return
	end

	-- Always service pending cross-thread fade revokes before any gameplay blocker returns.
	step_fade_revoke_watchdog()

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

	local ok_ex, exists = safe_call("ENTITY::DOES_ENTITY_EXIST", "h->b", ped)
	local ok_vis, visible = safe_call("ENTITY::IS_ENTITY_VISIBLE", "h->b", ped)
	local ok_dead, dead = safe_call("ENTITY::IS_ENTITY_DEAD", "h->b", ped)
	local ok_dd, dd = safe_call("PED::IS_PED_DEAD_OR_DYING", "h->b", ped)
	local ok_veh, in_veh = safe_call("PED::IS_PED_IN_ANY_VEHICLE", "h,b,b,b->b", ped, true, true, true)
	local ok_cmb, in_cmb = safe_call("PED::IS_PED_IN_COMBAT", "h,u64,u64->b", ped, NULL_U64, NULL_U64)
	local ok_rag, in_rag = safe_call("PED::IS_PED_RAGDOLL", "h->b", ped)
	local ok_wtr, in_wtr = safe_call("ENTITY::IS_ENTITY_IN_WATER", "h->b", ped)
	if not ok_ex or exists ~= true or not ok_vis or visible ~= true or (ok_dead and dead == true) or (ok_dd and dd == true) or not ok_veh or in_veh == true or (ok_cmb and in_cmb == true) or (ok_rag and in_rag == true) or (ok_wtr and in_wtr == true) then
		reset_state("ped_blocked", true)
		tick_prompt_hub(step_dt)
		return
	end

	local ok_wl, wanted_raw = safe_call("PLAYER::GET_PLAYER_WANTED_LEVEL", "h->i32", ped)
	if ok_wl and is_finite_number(wanted_raw) and math.floor(wanted_raw :: number) > 0 then
		reset_state("wanted", true)
		tick_prompt_hub(step_dt)
		return
	end

	if sleep_stage ~= "idle" then
		step_sleep_machine(ped, player_idx)
		tick_prompt_hub(step_dt)
		return
	end

	local seated_ready = ALLOW_SEATED_NAP
		and seated_peer.active
		and seated_peer.nap_eligible
		and (current_option == nil or (current_option :: SleepOption).id ~= "seated_nap")
		and (elapsed_sec - seated_peer.since_sec) >= NAP_SETTLE_SEC
	if elapsed_sec >= next_scan_sec or seated_ready then
		next_scan_sec = elapsed_sec + LODGING_SCAN_INTERVAL_SEC
		refresh_sleep_option(ped)
	end

	tick_prompt_hub(step_dt)
end

vise.on_tick(function(dt: number)
	local ok, err = pcall(tick, dt)
	if not ok then
		log_warn("tick exception: " .. tostring(err))
		abort_sleep("error", true)
	end
end)

vise.on_unload(function(reason: string?)
	local allow_natives = reason ~= "shutdown"
	reset_state(reason or "unload", allow_natives)
	fade_pending_revoke = false
	fade_revoke_deadline_sec = 0.0
	if prompt_handle ~= nil then
		pcall(function()
			PromptHub.unregister("motel_sleep:rest")
		end)
		prompt_handle = nil
	end
	prompt_was_active = false
	log_info("unloaded (" .. tostring(reason or "unknown") .. ")")
end)

log_info(string.format("loaded (motel_fee=$%d, duration=+%dh, indoor_beds=%s, seated_nap=%s)", MOTEL_FEE_DOLLARS, SLEEP_HOURS, tostring(ALLOW_INDOOR_BED_PROPS), tostring(ALLOW_SEATED_NAP)))
