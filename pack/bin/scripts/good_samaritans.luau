-- good_samaritans.luau
-- Realistic Good Samaritan Defenders & False-Aggro Shield for GTA VI 1.0.2.1.
--
-- Solves BOTH sides of unprovoked street attacks (including armed muggers):
--   1. Nearby Security Guards / Bouncers (high chance, capped at 2) and brave fit-adult
--      Good Samaritan civilians (15-30% chance, capped at 2) step in to defend an innocent,
--      unprovoked player using their own real weapons/fists (never spawning fake weapons).
--      Unarmed civilians realistically fight unarmed aggressors and flee if a firearm is drawn.
--   2. False-Aggro Shield: prevents nearby security guards and bystanders from flipping hostile
--      onto the innocent player when the player defends themselves against a tracked unprovoked
--      aggressor, clearing false player aggro and redirecting security guards onto the aggressor.
--
-- Target: GTA VI 1.0.2.1 on VISE v0.9.0+ (100% runtime-only, pure Luau, save-safe,
-- zero inline hooks, zero DX12 hooks, zero hotkeys, zero HUD/popup spam, hot-reloadable).
--
-- Cross-mod coordination (zero duplication, zero races):
--   * Consumes "innocent_bystander:state" from InnocentBystander.asi v1.6.0+ (with read-only
--     local fallback; NEVER calls ENTITY::CLEAR_ENTITY_LAST_DAMAGE_ENTITY on the player).
--   * Emits "good_samaritans:defenders" so fair_cops.luau never arrests/targets active defenders.
--   * Respects "contractor_crew" / "contractor_mark" from The Contractor so contract hits stay untouched.
--
-- Binary-verified 1.0.2.1 native ABIs (verified against game_scarlett_master.exe & natives.1.0.2.1.json):
--   PED::ADD_RELATIONSHIP_GROUP                         u32,buf->b   (32-bit hash, 4-byte out buf)
--   PED::REMOVE_RELATIONSHIP_GROUP                      u32->
--   PED::SET_RELATIONSHIP_BETWEEN_GROUPS                i32,u32,u32->
--   PED::SET_RELATIONSHIP_GROUP_AFFECTS_WANTED_LEVEL    u32,b->
--   PED::_IS_RELATIONSHIP_GROUP_ADDED                   u32->b
--   PED::GET_PED_RELATIONSHIP_GROUP_HASH                h->u32
--   PED::SET_PED_RELATIONSHIP_GROUP_HASH                h,u32->
--   PED::GET_RELATIONSHIP_BETWEEN_PEDS                  h,h->i32     (0=None, 1=Respect, 2=Like, 3=Ignore, 4=Dislike, 5=Hate)
--   PED::SET_PED_COMBAT_ATTRIBUTES                      h,i32,b->    (bit index 0..162)
--   PED::SET_PED_FLEE_ATTRIBUTES                        h,i32,b->    (bitmask & 0x7FF; 2=NeverFlee)
--   PED::_IS_PED_TARGETTING_ENTITY                      h,h,b->b
--   PED::IS_PED_IN_COMBAT                               h,h->b / h,u64,u64->b
--   PED::_REMOVE_TARGET                                 h,h->
--   LAW::_FORGET_PED_MEMORY_OF_ENTITY                   h,h->
--   EVENT::_EVENT_RESET_PED_RESPONSES                   h->
--   TASK::TASK_COMBAT_PED                               h,h,i32,i32,i32,i32->
--   TASK::TASK_FLEE_PED                                 h,h,i32,u64->
--   ENTITY::HAS_ENTITY_CLEAR_LOS_TO_ENTITY              h,h,b,b->b   (arg3=bIgnoreVisionCone=false, arg4=bIgnoreSeeingRange=false)
--   PED::IS_PED_USING_ANY_SCENARIO                      h,b->b
--   TASK::IS_PED_ACTIVE_IN_SCENARIO                     h,b->b

-- ============================================================================
-- Configuration (tune any knob below and hot-reload or restart)
-- ============================================================================
local LOG_PREFIX = "[good_samaritans] "

local SCAN_INTERVAL_SEC = 0.25             -- World scan cadence during calm freeroam
local INITIAL_SCAN_STAGGER_SEC = 0.125     -- Out-of-phase with fair_cops (0.25s) & calm_drivers (0.50s)
local ACTIVE_SCAN_INTERVAL_SEC = 0.20      -- Faster false-aggro & escalation cadence during incidents
local SCAN_RADIUS_M = 34.0                 -- Bounded sphere radius around player
local MAX_SCAN_PEDS = 28                   -- Hard cap on valid living human peds inspected per scan
local MAX_SCAN_PED_ITEMS = 64              -- Bound raw ped itemset scan so player/partner/dead/animal entries don't starve scan
local MAX_LOS_CHECKS_PER_SCAN = 10         -- Strict per-scan LOS cap (prevents crowded-street hitches)

-- Tier 2: Security Guards & Bouncers
local SECURITY_MAX_DIST_M = 28.0
local SECURITY_EARSHOT_DIST_M = 18.0       -- Earshot reaction range when aggressor fires/brandishes gun
local SECURITY_INTERVENE_PCT = 78          -- 70-85% realistic security response chance
local MAX_SECURITY_DEFENDERS = 2

-- Tier 3: Brave Fit-Adult Civilian Good Samaritans
local CIVILIAN_MAX_DIST_M = 22.0
local CIVILIAN_INTERVENE_PCT = 22          -- 15-30% realistic bystander bravery chance
local MAX_CIVILIAN_DEFENDERS = 2

-- False-Aggro Shield & Incident Lifecycle
local FALSE_AGGRO_RADIUS_M = 30.0
local POST_INCIDENT_CALM_SEC = 6.0         -- Hold protective calm relgroup briefly after aggressor falls
local INCIDENT_TIMEOUT_SEC = 30.0
local AGGRESSOR_ESCAPE_DIST_M = 45.0
local TASK_REISSUE_COOLDOWN_SEC = 2.5
local INCIDENT_COOLDOWN_SEC = 20.0
local PED_DEFENDER_COOLDOWN_SEC = 60.0
local RECENT_DAMAGE_WINDOW_MS = 3000
local LOCAL_PROVOKED_TTL_SEC = 30.0
local LOCAL_HARD_OFFENSE_TTL_SEC = 45.0
local LOCAL_PLAYER_COMBAT_TTL_SEC = 10.0
local IB_STATE_TTL_SEC = 3.5
local DEFENDER_BROADCAST_INTERVAL_SEC = 1.0
local ERROR_LOG_COOLDOWN_SEC = 10.0

-- Verified GTA VI 1.0.2.1 constants
local VOL_SPHERE_HASH = 0xE63A0D71         -- joaat("volSphere")
local ENTITY_TYPE_PED = 1
local POP_TYPE_MAX_AMBIENT = 6             -- Binary-verified 1.0.2.1 (0x03C2FD10 LUT 0x06536C64): <=6 ambient; >=7 mission/scripted
local ARMED_LETHAL = 6                     -- firearm (4) | projectile (2)
-- Binary-verified 1.0.2.1 eAcquaintanceType (0x1412D1F00 / 0x141289761 / 0x144FE0296):
-- 0 = None (default unset; NEVER allied!), 1 = Respect, 2 = Like, 3 = Ignore, 4 = Dislike, 5 = Hate.
local REL_MIN_ALLIED = 1
local REL_RESPECT = 1
local REL_MAX_ALLIED = 2
local REL_IGNORE = 3
local REL_HATE = 5
local NULL_U64 = "0x0000000000000000"
local ZERO_HANDLE = string.rep("\0", 16)

-- Dedicated custom relationship groups (created lazily, removed directly on teardown/unload)
local GS_DEFENDER_REL = 0x28449A01         -- joaat("GS_DEFENDER_V1")
local GS_AGGRESSOR_REL = 0x957633CD        -- joaat("GS_AGGRESSOR_V1")
local GS_CALM_REL = 0x5B91C2E3             -- joaat("GS_CALM_V1") (Ignore aggressor, Respect player/cops/guards)

-- Live-verified 1.0.2.1 relationship group hashes
local REL_COP = 0xA49E591C                 -- joaat("COP")
local REL_LAW = 0x11CA4541                 -- joaat("LAW")
local REL_MILITARY = 0xAD7B8C13            -- joaat("MILITARY")
local REL_GUARD = 0xB85C6736               -- joaat("REL_GUARD") (live-observed security group)
local SECURITY_REL_GROUPS: { [number]: boolean } = {
	[0xB85C6736] = true, -- REL_GUARD
	[0xF50B51B7] = true, -- SECURITY_GUARD
	[0xA882EB57] = true, -- PRIVATE_SECURITY
	[0xBF0D8945] = true, -- REL_SECURITY
	[0x94A315B3] = true, -- REL_BOUNCER
	[0xE67AF088] = true, -- GUARD
	[0xC014351C] = true, -- SECURITY
}
local EMS_FIRE_REL_GROUPS: { [number]: boolean } = {
	[0xB0423AA0] = true, -- MEDIC
	[0xFC2CA767] = true, -- FIREMAN
	[0x94B5389D] = true, -- EMS
	[0xE609BB4B] = true, -- PARAMEDIC
	[0xE3D976F3] = true, -- ARMY
}
-- Live-verified 1.0.2.1 generic ambient civilian relationship groups.
-- On live 1.0.2.1, ambient pedestrian group 0x68ECD9C6 returns one-way Respect (1) toward
-- ambient driver/civilian group 0x6B0618A6 (while reverse is 0=None). Filtering generic
-- civilian-to-civilian and one-way Respect prevents false alliance skips!
local GENERIC_CIVILIAN_REL_GROUPS: { [number]: boolean } = {
	[0x02B8FA80] = true, -- CIVMALE
	[0x47033600] = true, -- CIVFEMALE
	[0x68ECD9C6] = true, -- live-observed 1.0.2.1 ambient pedestrian civ group
	[0x6B0618A6] = true, -- live-observed 1.0.2.1 ambient driver/civ group
}

-- Verified 1.0.2.1 combat attribute indices (PED::SET_PED_COMBAT_ATTRIBUTES; never calls
-- unchecked-NULL PED::_GET_PED_COMBAT_ATTRIBUTE or TASK::IS_PED_IN_WRITHE).
local ATTR_ALWAYS_FIGHT = 7
local ATTR_ALWAYS_FLEE = 8
local ATTR_CAN_CHASE_ON_FOOT = 17
local ATTR_FIGHT_ARMED_UNARMED = 23
local ATTR_DISABLE_FLEE = 141
local FLEE_MASK_NEVER_FLEE = 2

-- Verified 1.0.2.1 Security Guard & Bouncer ambient ped models (MM3-64 uppercase, 24 models;
-- excludes gang/penthouse enemy security g_m_m_penthouse_security_* and law enforcement).
local SECURITY_GUARD_MODELS: { [string]: boolean } = {
	["0X5EC07878B15381FE"] = true, -- s_f_x_aa_officeworkersecurityreception_00 -- vise-validate: model-hash
	["0X1DB6838691F188B1"] = true, -- s_f_x_aa_privatesecurityhighend_00 -- vise-validate: model-hash
	["0X15F5FCD02A72293B"] = true, -- s_f_x_aa_securityguard_00 -- vise-validate: model-hash
	["0X19C1DCF503E4D576"] = true, -- s_f_x_aa_securityguardbank_00 -- vise-validate: model-hash
	["0XF2F705FE98F8F648"] = true, -- s_f_x_aa_securityguardwarehouse_00 -- vise-validate: model-hash
	["0X624C16A7FC448480"] = true, -- s_f_x_di_privatesecurity_00 -- vise-validate: model-hash
	["0XF63449A8E51DB6A3"] = true, -- s_m_m_aa_bouncerhigh_00 -- vise-validate: model-hash
	["0X3B0B638338D40714"] = true, -- s_m_x_aa_bouncerlow_00 -- vise-validate: model-hash
	["0X6D7137FE5BA42A8B"] = true, -- s_m_x_aa_lplsecurity_00 -- vise-validate: model-hash
	["0XC9A9598756EA5928"] = true, -- s_m_x_aa_officeworkersecurityreception_00 -- vise-validate: model-hash
	["0X416BE529F9324D33"] = true, -- s_m_x_aa_privatesecurityhigh_00 -- vise-validate: model-hash
	["0X338C29CB996D7D58"] = true, -- s_m_x_aa_privatesecurityhighend_00 -- vise-validate: model-hash
	["0X0F020235CF8C75C3"] = true, -- s_m_x_aa_securityguard_00 -- vise-validate: model-hash
	["0X7A0560E1931C1ECE"] = true, -- s_m_x_aa_securityguardbank_00 -- vise-validate: model-hash
	["0X2B7872BF7B5511A1"] = true, -- s_m_x_aa_securityguardgolfmarshal_00 -- vise-validate: model-hash
	["0X51048E72E85EB5C5"] = true, -- s_m_x_aa_securityguardwarehouse_00 -- vise-validate: model-hash
	["0X4F7F22ED2A21D0A6"] = true, -- s_m_x_aa_securityguardzoo_00 -- vise-validate: model-hash
	["0X24FDB1D481F8D0EE"] = true, -- s_m_x_aa_sprunksecurity_00 -- vise-validate: model-hash
	["0X3282AC605A54387E"] = true, -- s_m_x_cellerica_security -- vise-validate: model-hash
	["0XF7A6C86F38CFFD2D"] = true, -- s_m_x_cellerica_security_01 -- vise-validate: model-hash
	["0XB6652B39F971B7F6"] = true, -- s_m_x_di_privatesecurity_00 -- vise-validate: model-hash
	["0X4C526F3BBA2D8444"] = true, -- s_m_x_privatesecuritybodyguard_00 -- vise-validate: model-hash
	["0X40C17C1590B37EBE"] = true, -- s_m_x_yh_yhotelstaffsecurityexterior_00 -- vise-validate: model-hash
	["0XE29F89F31D9CFBDA"] = true, -- s_m_x_yh_yhotelstaffsecurityinterior_00 -- vise-validate: model-hash
}

-- Verified 1.0.2.1 older/retiree ambient models (a_f_o_* / a_m_o_*, 51 models) excluded from
-- civilian Good Samaritan intervention for street-fight realism.
local ELDERLY_MODELS: { [string]: boolean } = {
	["0X4F33141A79CA42D0"] = true, -- a_f_o_aa_activewear_casual_mixed_mid_00 -- vise-validate: model-hash
	["0XB5B217768F8F56F3"] = true, -- a_f_o_aa_cyclist_sports_mixed_mid_00 -- vise-validate: model-hash
	["0XF591D57CA7291F83"] = true, -- a_f_o_aa_genpopcuban_mixed_mixed_mid_00 -- vise-validate: model-hash
	["0X99EA21C3B0BE2844"] = true, -- a_f_o_aa_genpopretireecasual_mixed_mixed_mid_00 -- vise-validate: model-hash
	["0X2C78F1C4056EE13E"] = true, -- a_f_o_aa_genpopruralretiree_mixed_mixed_mid_00 -- vise-validate: model-hash
	["0X80D3186FC1F96441"] = true, -- a_f_o_aa_golfer_sport_mixed_mid_00 -- vise-validate: model-hash
	["0X827FF68130417CB7"] = true, -- a_f_o_aa_local_swim_mixed_high_00 -- vise-validate: model-hash
	["0XDD40EF96D60BEDA7"] = true, -- a_f_o_aa_nudist_nude_mixed_mid_00 -- vise-validate: model-hash
	["0XD9DB513DDD8D9FAB"] = true, -- a_f_o_aa_nudisthippie_nude_mixed_mid_00 -- vise-validate: model-hash
	["0XEA9D25B328B704A2"] = true, -- a_f_o_aa_plasticsurgery_beachpop_mixed_high_00 -- vise-validate: model-hash
	["0X9422FB1D88E2A39A"] = true, -- a_f_o_aa_plasticsurgery_mixed_mixed_high_00 -- vise-validate: model-hash
	["0X4AD5BCB51F5CB232"] = true, -- a_f_o_aa_plasticsurgery_swim_mixed_high_00 -- vise-validate: model-hash
	["0X506F93720E2547A7"] = true, -- a_f_o_aa_retiree_swim_mixed_mid_00 -- vise-validate: model-hash
	["0X0B2A5CF2B5C3D28E"] = true, -- a_f_o_aa_retireebeachlocal_casual_mixed_mid_00 -- vise-validate: model-hash
	["0XA70452C925BAA5D9"] = true, -- a_f_o_aa_retireebeachwearparty_mixed_mixed_mid_00 -- vise-validate: model-hash
	["0X7D88EFD1D9BAE4C3"] = true, -- a_f_o_aa_retireeparty_mixed_mixed_mid_00 -- vise-validate: model-hash
	["0XA99F4B3784DEBDE5"] = true, -- a_f_o_aa_retireeparty_swim_mixed_mid_00 -- vise-validate: model-hash
	["0X9824348C99DA94E6"] = true, -- a_f_o_aa_tourist_mixed_mixed_high_00 -- vise-validate: model-hash
	["0X872A674D5464C840"] = true, -- a_f_o_aa_tourist_swim_mixed_high_00 -- vise-validate: model-hash
	["0X1F93A5F275DCAD4F"] = true, -- a_f_o_aa_tourist_swim_mixed_mid_00 -- vise-validate: model-hash
	["0X9DB220E22D48BF05"] = true, -- a_f_o_aa_touristinternational_swim_mixed_mid_00 -- vise-validate: model-hash
	["0X85021880E875827C"] = true, -- a_f_o_beach_00 -- vise-validate: model-hash
	["0XE91FB772340E3BF0"] = true, -- a_f_o_ca_activewear_casual_mixed_mid_00 -- vise-validate: model-hash
	["0X18D8BBD5CD2EBEB3"] = true, -- a_f_o_ca_touristsnowbird_mixed_mixed_mid_00 -- vise-validate: model-hash
	["0XF6E82ABD22D81EF5"] = true, -- a_f_o_ca_touristsnowbird_nightlife_mixed_mid_00 -- vise-validate: model-hash
	["0X905BF737B7E5595C"] = true, -- a_f_o_kl_genpop_casual_mixed_mid_00 -- vise-validate: model-hash
	["0X5CAAD4E2E9561012"] = true, -- a_m_o_aa_activewear_casual_mixed_mid_00 -- vise-validate: model-hash
	["0X7570878593529A5E"] = true, -- a_m_o_aa_cyclist_sports_mixed_mid_00 -- vise-validate: model-hash
	["0X769A205C4C5BB6D8"] = true, -- a_m_o_aa_genpopcuban_mixed_mixed_mid_00 -- vise-validate: model-hash
	["0XBA0D6ADB776DB4E3"] = true, -- a_m_o_aa_genpopretireecasual_mixed_mixed_mid_00 -- vise-validate: model-hash
	["0X508FB07AF4A65DF1"] = true, -- a_m_o_aa_genpopruralretiree_mixed_mixed_mid_00 -- vise-validate: model-hash
	["0XAB8DF6C27B09EB9B"] = true, -- a_m_o_aa_golfer_sport_mixed_mid_00 -- vise-validate: model-hash
	["0X184CA4D03E5B4CEC"] = true, -- a_m_o_aa_local_swim_mixed_high_00 -- vise-validate: model-hash
	["0XBF7AE364541B5534"] = true, -- a_m_o_aa_nudist_nude_mixed_mid_00 -- vise-validate: model-hash
	["0XA254064956BBA3AB"] = true, -- a_m_o_aa_nudisthippie_nude_mixed_mid_00 -- vise-validate: model-hash
	["0XB1468C275B3AA945"] = true, -- a_m_o_aa_retiree_swim_mixed_mid_00 -- vise-validate: model-hash
	["0X5BC5334BE8395BD4"] = true, -- a_m_o_aa_retireebeachlocal_casual_mixed_mid_00 -- vise-validate: model-hash
	["0XDFDE93EEE8CD92BF"] = true, -- a_m_o_aa_retireebeachwearparty_mixed_mixed_mid_00 -- vise-validate: model-hash
	["0X12DCF71CCF066620"] = true, -- a_m_o_aa_retireeparty_mixed_mixed_mid_00 -- vise-validate: model-hash
	["0X83860F12266B03B3"] = true, -- a_m_o_aa_retireeparty_swim_mixed_mid_00 -- vise-validate: model-hash
	["0XF727F88F268C2C81"] = true, -- a_m_o_aa_sugardaddy_beachpop_mixed_high_00 -- vise-validate: model-hash
	["0XA2E1AAE3FA783892"] = true, -- a_m_o_aa_sugardaddy_beachpop_mixed_high_01 -- vise-validate: model-hash
	["0X69BE63292F881387"] = true, -- a_m_o_aa_sugardaddy_mixed_mixed_high_00 -- vise-validate: model-hash
	["0XBE1A87B5EF38F084"] = true, -- a_m_o_aa_sugardaddy_mixed_mixed_high_01 -- vise-validate: model-hash
	["0X96826311FB061B98"] = true, -- a_m_o_aa_tourist_mixed_mixed_high_00 -- vise-validate: model-hash
	["0X18D9C65D3A007740"] = true, -- a_m_o_aa_tourist_swim_mixed_high_00 -- vise-validate: model-hash
	["0XC0052BC7EC88C1B7"] = true, -- a_m_o_aa_tourist_swim_mixed_mid_00 -- vise-validate: model-hash
	["0X2B0598EE711CD280"] = true, -- a_m_o_aa_touristinternational_swim_mixed_mid_00 -- vise-validate: model-hash
	["0X37FC1F5F3B522E62"] = true, -- a_m_o_ca_activewear_casual_mixed_mid_00 -- vise-validate: model-hash
	["0X70831D2253DB2CA9"] = true, -- a_m_o_ca_touristsnowbird_mixed_mixed_mid_00 -- vise-validate: model-hash
	["0XF42F8E7F9018E224"] = true, -- a_m_o_kl_genpop_casual_mixed_mid_00 -- vise-validate: model-hash
}

-- Verified 1.0.2.1 EMS / firefighter / medical models excluded from civilian Good Samaritans.
local EMS_FIRE_MODELS: { [string]: boolean } = {
	["0X6134999300302880"] = true, -- s_f_x_aa_emt_00 -- vise-validate: model-hash
	["0X8EB4DCF5D5E5A2D4"] = true, -- s_f_x_aa_medicalstaff_00 -- vise-validate: model-hash
	["0XEA63208E69650EA6"] = true, -- s_f_x_kc_firefighteruniform_00 -- vise-validate: model-hash
	["0X76EF40ED37876C83"] = true, -- s_f_x_lc_firefighteruniform_00 -- vise-validate: model-hash
	["0X11EA70952F917798"] = true, -- s_f_x_lx_firefighteruniform_00 -- vise-validate: model-hash
	["0X9D736B0EDABBE761"] = true, -- s_f_x_mc_firefighteruniform_00 -- vise-validate: model-hash
	["0X3C3E8979E6DCF578"] = true, -- s_f_x_pg_firefighterstation_00 -- vise-validate: model-hash
	["0X186203F95F2451F4"] = true, -- s_f_x_vd_firefighteruniform_00 -- vise-validate: model-hash
	["0X903978ED51A7B94A"] = true, -- s_m_x_aa_emt_00 -- vise-validate: model-hash
	["0X7462BBDCEB2B8C3B"] = true, -- s_m_x_aa_medicalstaff_00 -- vise-validate: model-hash
	["0XA2102BF0222CBD53"] = true, -- s_m_x_kc_firefighteruniform_00 -- vise-validate: model-hash
	["0X77914D6049C65520"] = true, -- s_m_x_lc_firefighteruniform_00 -- vise-validate: model-hash
	["0X843D186ECA62B2BD"] = true, -- s_m_x_lx_firefighteruniform_00 -- vise-validate: model-hash
	["0X5005C24D8BA94635"] = true, -- s_m_x_mc_firefighteruniform_00 -- vise-validate: model-hash
	["0X77E7CCF7EC1C5915"] = true, -- s_m_x_pg_firefighterstation_00 -- vise-validate: model-hash
	["0X49CBEA11ECC603FC"] = true, -- s_m_x_vd_firefighteruniform_00 -- vise-validate: model-hash
}

-- ============================================================================
-- Types & Ephemeral Runtime State (100% runtime-only, zero save writes)
-- ============================================================================
type DefenderRecord = {
	ped: string,
	role: string, -- "security" | "civilian"
	armed_lethal: boolean,
	orig_rel: number,
	set_never_flee: boolean,
	last_task_sec: number,
}

type CalmRecord = {
	ped: string,
	orig_rel: number,
	release_at_sec: number,
}

type ActiveIncident = {
	id: number,
	aggressor: string,
	agg_is_security: boolean,
	agg_orig_rel: number,
	agg_rel_applied: boolean,
	agg_armed_lethal: boolean,
	started_sec: number,
	last_seen_sec: number,
	defenders: { [string]: DefenderRecord },
	security_count: number,
	civilian_count: number,
	rolled_peds: { [string]: boolean },
}

type ScannedPed = {
	ped: string,
	x: number,
	y: number,
	z: number,
	dist_player: number,
	model: string,
	rel_group: number,
	is_cop: boolean,
	is_security: boolean,
	is_ems_fire: boolean,
	is_elderly: boolean,
	is_ambient: boolean,
	armed_lethal: boolean,
	in_veh: boolean,
	on_foot: boolean,
}

local elapsed_sec = 0.0
local next_scan_sec = INITIAL_SCAN_STAGGER_SEC
local next_warn_sec = 0.0
local next_incident_id = 1
local incident_cooldown_until = 0.0

local tracked_player_ped: string? = nil
local rel_groups_ready = false
local rel_groups_player_rel: number = 0
local gs_defender_rel: number = GS_DEFENDER_REL
local gs_aggressor_rel: number = GS_AGGRESSOR_REL
local gs_calm_rel: number = GS_CALM_REL
local gs_defender_added = false
local gs_aggressor_added = false
local gs_calm_added = false

local active_incident: ActiveIncident? = nil
local calm_shielded: { [string]: CalmRecord } = {}
local ped_cooldowns: { [string]: number } = {}
local post_incident_shield_until = 0.0

-- Local read-only fallback state (when InnocentBystander.asi is absent or stale)
local local_provoked: { [string]: number } = {}
local local_hard_offense_until = 0.0
local local_player_combat_until = 0.0

-- Shared cross-mod state via vise.events
local ib_clean_victim = false
local ib_hard_offense = false
local ib_updated_sec = -999.0
local ib_aggressors: { [string]: boolean } = {}
local ib_provoked: { [string]: boolean } = {}
local contractor_crew: { [string]: boolean } = {}
local contractor_guests: { [string]: boolean } = {}
local contractor_mark: string? = nil

local function is_contractor_entity(ped: string): boolean
	return contractor_crew[ped] == true or contractor_guests[ped] == true or contractor_mark == ped
end

local last_broadcast_sig = ""
local last_broadcast_sec = -999.0

-- Reusable scratch buffers (zero per-tick allocations)
local rel_out_buf = buffer.create(16)
local aim_out_buf = buffer.create(16)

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

local function handle_to_hex32(h: string): string
	if #h ~= 16 then
		return ""
	end
	local out = table.create(16)
	for i = 1, 16 do
		out[i] = string.format("%02x", string.byte(h, i))
	end
	return table.concat(out)
end

local function dist_3d(ax: number, ay: number, az: number, bx: number, by: number, bz: number): number
	local dx = ax - bx
	local dy = ay - by
	local dz = az - bz
	return math.sqrt(dx * dx + dy * dy + dz * dz)
end

local function deterministic_roll(handle: string, incident_id: number): number
	-- 53-bit exact polynomial hash combining ped handle bytes and incident_id
	local h = (5381 + incident_id * 97) % 2147483647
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
	local ok_dy, dying = safe_call("PED::IS_PED_DEAD_OR_DYING", "h->b", ped)
	if ok_dy and dying == true then
		return false
	end
	return true
end

local function is_ped_neutralized(ped: string): boolean
	if not is_ped_alive(ped) then
		return true
	end
	local ok_inc, incap = safe_call("PED::IS_PED_INCAPACITATED", "h->b", ped)
	if ok_inc and incap == true then
		return true
	end
	local ok_ko, ko = safe_call("PED::WAS_PED_KNOCKED_OUT", "h->b", ped)
	if ok_ko and ko == true then
		return true
	end
	local ok_cf, cuffed = safe_call("TASK::IS_PED_CUFFED", "h->b", ped)
	if ok_cf and cuffed == true then
		return true
	end
	return false
end

local function is_ambient_entity(ent: string): boolean
	local ok_mis, is_mis = safe_call("ENTITY::IS_ENTITY_A_MISSION_ENTITY", "h->b", ent)
	if not ok_mis or is_mis == true then
		return false
	end
	local ok_pop, pop_type = safe_call("ENTITY::GET_ENTITY_POPULATION_TYPE", "h->i32", ent)
	if ok_pop and is_finite_number(pop_type) and (pop_type :: number) > POP_TYPE_MAX_AMBIENT then
		return false
	end
	return true
end

local function is_ib_state_fresh(): boolean
	return ib_updated_sec > -100.0 and (elapsed_sec - ib_updated_sec) <= IB_STATE_TTL_SEC
end

local function is_hard_offense_active(): boolean
	if elapsed_sec < local_hard_offense_until then
		return true
	end
	if is_ib_state_fresh() and (ib_hard_offense or not ib_clean_victim) then
		return true
	end
	return false
end

local function is_ped_provoked(ped: string): boolean
	local exp = local_provoked[ped]
	if exp ~= nil and elapsed_sec < exp then
		return true
	end
	if is_ib_state_fresh() and ib_provoked[ped] == true then
		return true
	end
	return false
end

local function is_ped_security_guard(model: string, rel_group: number): boolean
	if SECURITY_GUARD_MODELS[model] == true then
		return true
	end
	if SECURITY_REL_GROUPS[rel_group] == true then
		return true
	end
	return false
end

local function is_ped_cop_or_law(ped: string, model: string, rel_group: number): boolean
	if rel_group == REL_COP or rel_group == REL_LAW or rel_group == REL_MILITARY then
		return true
	end
	local ok_c, is_cop = safe_call("PED::_IS_PED_A_COP", "h->b", ped)
	if ok_c and is_cop == true then
		return true
	end
	-- Security guards/bouncers can carry a non-zero venue/site faction hash in _GET_LAW_FACTION_OF_PED;
	-- only treat _GET_LAW_FACTION_OF_PED ~= 0 as law enforcement when the ped is NOT a known security guard.
	if is_ped_security_guard(model, rel_group) then
		return false
	end
	local ok_f, fac = safe_call("LAW::_GET_LAW_FACTION_OF_PED", "h->i32", ped)
	if ok_f and is_finite_number(fac) and math.floor(fac :: number) ~= 0 then
		return true
	end
	return false
end

local function is_ped_ems_or_fire(model: string, rel_group: number): boolean
	if EMS_FIRE_MODELS[model] == true then
		return true
	end
	if EMS_FIRE_REL_GROUPS[rel_group] == true then
		return true
	end
	return false
end

local function is_custom_rel_group(rel: number): boolean
	return rel == gs_defender_rel or rel == gs_aggressor_rel or rel == gs_calm_rel
end

local function is_ped_allied(ped_a: string, ped_b: string, ped_b_orig_rel: number?, ped_a_rel: number?): boolean
	-- If ped_b was moved into our custom gs_aggressor_rel group, engine GET_RELATIONSHIP_BETWEEN_PEDS
	-- no longer reflects ped_b's original gang/faction alliance with accomplices. Check original
	-- non-generic group match first using cached rel_group when available (zero extra native calls).
	if
		ped_b_orig_rel ~= nil
		and ped_b_orig_rel ~= 0
		and GENERIC_CIVILIAN_REL_GROUPS[ped_b_orig_rel] ~= true
		and not is_custom_rel_group(ped_b_orig_rel)
	then
		local ra = ped_a_rel
		if ra == nil or ra == 0 then
			local ok_ra, ra_raw = safe_call("PED::GET_PED_RELATIONSHIP_GROUP_HASH", "h->u32", ped_a)
			ra = if ok_ra and is_finite_number(ra_raw) then math.floor(ra_raw :: number) else 0
		end
		if ra == ped_b_orig_rel then
			return true
		end
	end

	local ok_rel, rel = safe_call("PED::GET_RELATIONSHIP_BETWEEN_PEDS", "h,h->i32", ped_a, ped_b)
	if not ok_rel or not is_finite_number(rel) then
		return false
	end
	local r = math.floor(rel :: number)
	if r < REL_MIN_ALLIED or r > REL_MAX_ALLIED then
		return false
	end
	-- Like (2) is always a genuine alliance (never returned by generic ambient civs).
	if r == REL_MAX_ALLIED then
		return true
	end
	-- Respect (1): ignore GTA VI 1.0.2.1 generic civilian-to-civilian Respect (e.g. 0x68ECD9C6 ->
	-- 0x6B0618A6 returns 1 while reverse is 0=None) while keeping real gang/faction & mutual allies.
	local ok_ra, ra_raw = safe_call("PED::GET_PED_RELATIONSHIP_GROUP_HASH", "h->u32", ped_a)
	local ok_rb, rb_raw = safe_call("PED::GET_PED_RELATIONSHIP_GROUP_HASH", "h->u32", ped_b)
	local ra = if ok_ra and is_finite_number(ra_raw) then math.floor(ra_raw :: number) else 0
	local rb = if ok_rb and is_finite_number(rb_raw) then math.floor(rb_raw :: number) else 0
	if GENERIC_CIVILIAN_REL_GROUPS[ra] == true and GENERIC_CIVILIAN_REL_GROUPS[rb] == true then
		return false
	end
	if ra ~= 0 and ra == rb and GENERIC_CIVILIAN_REL_GROUPS[ra] ~= true then
		return true
	end
	local ok_rev, rev = safe_call("PED::GET_RELATIONSHIP_BETWEEN_PEDS", "h,h->i32", ped_b, ped_a)
	if ok_rev and is_finite_number(rev) then
		local rr = math.floor(rev :: number)
		return rr >= REL_MIN_ALLIED and rr <= REL_MAX_ALLIED
	end
	return false
end

-- ============================================================================
-- Custom Relationship Groups & Reusable Scan Resources (Strict Cleanup)
-- ============================================================================

local function restore_ped_rel_group(ped: string, orig_rel: number)
	if not is_entity_alive(ped) then
		return
	end
	local target_rel = orig_rel
	if target_rel == 0 or is_custom_rel_group(target_rel) then
		local ok_def, def_rel = safe_call("PED::GET_PED_RELATIONSHIP_GROUP_DEFAULT_HASH", "h->u32", ped)
		if ok_def and is_finite_number(def_rel) and math.floor(def_rel :: number) ~= 0 then
			target_rel = math.floor(def_rel :: number)
		end
	end
	if target_rel ~= 0 and not is_custom_rel_group(target_rel) then
		safe_call("PED::SET_PED_RELATIONSHIP_GROUP_HASH", "h,u32->", ped, target_rel)
	end
end

local function ensure_relationship_groups(player_ped: string, force_refresh: boolean?): boolean
	local ok_pr, player_rel_raw = safe_call("PED::GET_PED_RELATIONSHIP_GROUP_HASH", "h->u32", player_ped)
	if not ok_pr or not is_finite_number(player_rel_raw) or (player_rel_raw :: number) == 0 then
		return false
	end
	local player_rel = math.floor(player_rel_raw :: number)

	if force_refresh ~= true and rel_groups_ready and rel_groups_player_rel == player_rel then
		return true
	end

	-- Binary-verified 1.0.2.1: PED::ADD_RELATIONSHIP_GROUP registers into table 0x1492DAFF0
	-- (idempotent if already present; re-registers cleanly if a host .ysc script handler reset).
	-- Do NOT gate removal on _IS_RELATIONSHIP_GROUP_ADDED (which queries a different table 0x14A9E9058).
	local function ensure_one_group(desired_hash: number): (boolean, number)
		buffer.fill(rel_out_buf, 0, 0, 16)
		local ok_add, ok_res = safe_call("PED::ADD_RELATIONSHIP_GROUP", "u32,buf->b", desired_hash, rel_out_buf)
		if ok_add and ok_res == true then
			local created = buffer.readu32(rel_out_buf, 0)
			local actual_hash = if created ~= 0 then created else desired_hash
			safe_call("PED::SET_RELATIONSHIP_GROUP_AFFECTS_WANTED_LEVEL", "u32,b->", actual_hash, false)
			return true, actual_hash
		end
		warn_throttled(
			"ensure_relationship_groups",
			string.format("ADD_RELATIONSHIP_GROUP(0x%08X) failed ok=%s res=%s out=0x%08X", desired_hash, tostring(ok_add), tostring(ok_res), buffer.readu32(rel_out_buf, 0))
		)
		return false, desired_hash
	end

	local ok_def, def_hash = ensure_one_group(GS_DEFENDER_REL)
	local ok_agg, agg_hash = ensure_one_group(GS_AGGRESSOR_REL)
	local ok_clm, clm_hash = ensure_one_group(GS_CALM_REL)
	if not ok_def or not ok_agg or not ok_clm then
		return false
	end
	gs_defender_rel = def_hash
	gs_aggressor_rel = agg_hash
	gs_calm_rel = clm_hash
	gs_defender_added = true
	gs_aggressor_added = true
	gs_calm_added = true

	-- Defenders use REL_RESPECT (1) with player (prevents hostile flip without Companion side effects),
	-- Respect cops/law/military & ALL 7 security groups, and Hate ONLY the active aggressor group.
	safe_call("PED::SET_RELATIONSHIP_BETWEEN_GROUPS", "i32,u32,u32->", REL_RESPECT, gs_defender_rel, player_rel)
	safe_call("PED::SET_RELATIONSHIP_BETWEEN_GROUPS", "i32,u32,u32->", REL_RESPECT, player_rel, gs_defender_rel)
	safe_call("PED::SET_RELATIONSHIP_BETWEEN_GROUPS", "i32,u32,u32->", REL_RESPECT, gs_defender_rel, REL_COP)
	safe_call("PED::SET_RELATIONSHIP_BETWEEN_GROUPS", "i32,u32,u32->", REL_RESPECT, REL_COP, gs_defender_rel)
	safe_call("PED::SET_RELATIONSHIP_BETWEEN_GROUPS", "i32,u32,u32->", REL_RESPECT, gs_defender_rel, REL_LAW)
	safe_call("PED::SET_RELATIONSHIP_BETWEEN_GROUPS", "i32,u32,u32->", REL_RESPECT, REL_LAW, gs_defender_rel)
	safe_call("PED::SET_RELATIONSHIP_BETWEEN_GROUPS", "i32,u32,u32->", REL_RESPECT, gs_defender_rel, REL_MILITARY)
	safe_call("PED::SET_RELATIONSHIP_BETWEEN_GROUPS", "i32,u32,u32->", REL_RESPECT, REL_MILITARY, gs_defender_rel)
	for sec_rel in SECURITY_REL_GROUPS do
		safe_call("PED::SET_RELATIONSHIP_BETWEEN_GROUPS", "i32,u32,u32->", REL_RESPECT, gs_defender_rel, sec_rel)
		safe_call("PED::SET_RELATIONSHIP_BETWEEN_GROUPS", "i32,u32,u32->", REL_RESPECT, sec_rel, gs_defender_rel)
	end
	safe_call("PED::SET_RELATIONSHIP_BETWEEN_GROUPS", "i32,u32,u32->", REL_HATE, gs_defender_rel, gs_aggressor_rel)
	safe_call("PED::SET_RELATIONSHIP_BETWEEN_GROUPS", "i32,u32,u32->", REL_HATE, gs_aggressor_rel, gs_defender_rel)
	safe_call("PED::SET_RELATIONSHIP_BETWEEN_GROUPS", "i32,u32,u32->", REL_HATE, gs_aggressor_rel, player_rel)

	-- Calm-shielded defused bystanders / 3rd+ guards / post-incident cooldown stay Ignore (3) to the
	-- aggressor (never pulled into combat or exceeding defender caps) while Respecting player/cops/law/military/guards.
	safe_call("PED::SET_RELATIONSHIP_BETWEEN_GROUPS", "i32,u32,u32->", REL_RESPECT, gs_calm_rel, player_rel)
	safe_call("PED::SET_RELATIONSHIP_BETWEEN_GROUPS", "i32,u32,u32->", REL_RESPECT, player_rel, gs_calm_rel)
	safe_call("PED::SET_RELATIONSHIP_BETWEEN_GROUPS", "i32,u32,u32->", REL_RESPECT, gs_calm_rel, REL_COP)
	safe_call("PED::SET_RELATIONSHIP_BETWEEN_GROUPS", "i32,u32,u32->", REL_RESPECT, REL_COP, gs_calm_rel)
	safe_call("PED::SET_RELATIONSHIP_BETWEEN_GROUPS", "i32,u32,u32->", REL_RESPECT, gs_calm_rel, REL_LAW)
	safe_call("PED::SET_RELATIONSHIP_BETWEEN_GROUPS", "i32,u32,u32->", REL_RESPECT, REL_LAW, gs_calm_rel)
	safe_call("PED::SET_RELATIONSHIP_BETWEEN_GROUPS", "i32,u32,u32->", REL_RESPECT, gs_calm_rel, REL_MILITARY)
	safe_call("PED::SET_RELATIONSHIP_BETWEEN_GROUPS", "i32,u32,u32->", REL_RESPECT, REL_MILITARY, gs_calm_rel)
	for sec_rel in SECURITY_REL_GROUPS do
		safe_call("PED::SET_RELATIONSHIP_BETWEEN_GROUPS", "i32,u32,u32->", REL_RESPECT, gs_calm_rel, sec_rel)
		safe_call("PED::SET_RELATIONSHIP_BETWEEN_GROUPS", "i32,u32,u32->", REL_RESPECT, sec_rel, gs_calm_rel)
	end
	safe_call("PED::SET_RELATIONSHIP_BETWEEN_GROUPS", "i32,u32,u32->", REL_IGNORE, gs_calm_rel, gs_aggressor_rel)
	safe_call("PED::SET_RELATIONSHIP_BETWEEN_GROUPS", "i32,u32,u32->", REL_IGNORE, gs_aggressor_rel, gs_calm_rel)

	rel_groups_ready = true
	rel_groups_player_rel = player_rel
	return true
end

local function destroy_relationship_groups(allow_natives: boolean)
	if allow_natives then
		if gs_defender_added then
			safe_call("PED::REMOVE_RELATIONSHIP_GROUP", "u32->", gs_defender_rel)
		end
		if gs_aggressor_added then
			safe_call("PED::REMOVE_RELATIONSHIP_GROUP", "u32->", gs_aggressor_rel)
		end
		if gs_calm_added then
			safe_call("PED::REMOVE_RELATIONSHIP_GROUP", "u32->", gs_calm_rel)
		end
	end
	rel_groups_ready = false
	rel_groups_player_rel = 0
	gs_defender_added = false
	gs_aggressor_added = false
	gs_calm_added = false
	gs_defender_rel = GS_DEFENDER_REL
	gs_aggressor_rel = GS_AGGRESSOR_REL
	gs_calm_rel = GS_CALM_REL
end

local function create_temp_scan_resources(px: number, py: number, pz: number): (number, number)
	local ok_new, vol_raw = safe_call(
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
	local vol = if ok_new and is_finite_number(vol_raw) then math.floor(vol_raw :: number) else -1
	if vol == -1 or vol == 0 then
		return -1, 0
	end

	local ok_set, iset_raw = safe_call("ITEMSETS::CREATE_ITEMSET", "b->i32", true)
	local iset = if ok_set and is_finite_number(iset_raw) then math.floor(iset_raw :: number) else 0
	if iset == 0 or iset == -1 then
		safe_call("VOLUME::DELETE_VOLUME", "i32->", vol)
		return -1, 0
	end

	return vol, iset
end

local function destroy_temp_scan_resources(vol: number, iset: number)
	if iset ~= 0 and iset ~= -1 then
		safe_call("ITEMSETS::_CLEAR_ITEMSET", "i32->", iset)
		safe_call("ITEMSETS::DESTROY_ITEMSET", "i32->", iset)
	end
	if vol ~= -1 and vol ~= 0 then
		safe_call("VOLUME::DELETE_VOLUME", "i32->", vol)
	end
end

-- ============================================================================
-- Defender & Aggressor State Restoration + Event Broadcast
-- ============================================================================
local function broadcast_defenders(force: boolean)
	if not vise or not vise.events or not vise.events.emit then
		return
	end
	local hex_list: { string } = {}
	if active_incident ~= nil then
		for ped_h in active_incident.defenders do
			local hx = handle_to_hex32(ped_h)
			if #hx == 32 then
				table.insert(hex_list, hx)
			end
		end
	end
	table.sort(hex_list)
	local sig = table.concat(hex_list, ",")
	local changed = sig ~= last_broadcast_sig
	local due = (#hex_list > 0) and ((elapsed_sec - last_broadcast_sec) >= DEFENDER_BROADCAST_INTERVAL_SEC)
	if not changed and not due and not force then
		return
	end
	last_broadcast_sig = sig
	last_broadcast_sec = elapsed_sec
	pcall(vise.events.emit, "good_samaritans:defenders", { defenders = hex_list })
end

local function restore_defender_combat_state(
	def: DefenderRecord,
	player_ped: string?,
	aggressor: string?,
	allow_natives: boolean,
	clear_tasks: boolean,
	keep_calm_rel: boolean,
	clear_player_memory: boolean
)
	if not allow_natives then
		return
	end
	if is_entity_alive(def.ped) then
		safe_call("PED::SET_PED_COMBAT_ATTRIBUTES", "h,i32,b->", def.ped, ATTR_ALWAYS_FIGHT, false)
		safe_call("PED::SET_PED_COMBAT_ATTRIBUTES", "h,i32,b->", def.ped, ATTR_ALWAYS_FLEE, false)
		safe_call("PED::SET_PED_COMBAT_ATTRIBUTES", "h,i32,b->", def.ped, ATTR_DISABLE_FLEE, false)
		safe_call("PED::SET_PED_COMBAT_ATTRIBUTES", "h,i32,b->", def.ped, ATTR_FIGHT_ARMED_UNARMED, false)
		if def.set_never_flee then
			-- Only set/cleared on civilians (never weakens naturally fearless security guards)
			safe_call("PED::SET_PED_FLEE_ATTRIBUTES", "h,i32,b->", def.ped, FLEE_MASK_NEVER_FLEE, false)
		end
		if aggressor ~= nil and is_valid_handle(aggressor) then
			safe_call("PED::_REMOVE_TARGET", "h,h->", def.ped, aggressor)
		end
		if clear_player_memory and player_ped ~= nil and is_valid_handle(player_ped) then
			safe_call("PED::_REMOVE_TARGET", "h,h->", def.ped, player_ped)
			safe_call("LAW::_FORGET_PED_MEMORY_OF_ENTITY", "h,h->", def.ped, player_ped)
		end
		safe_call("EVENT::_EVENT_RESET_PED_RESPONSES", "h->", def.ped)
		if clear_tasks then
			safe_call("TASK::CLEAR_PED_TASKS", "h,b->", def.ped, false)
		end
		if keep_calm_rel and rel_groups_ready then
			safe_call("PED::SET_PED_RELATIONSHIP_GROUP_HASH", "h,u32->", def.ped, gs_calm_rel)
			calm_shielded[def.ped] = {
				ped = def.ped,
				orig_rel = def.orig_rel,
				release_at_sec = elapsed_sec + POST_INCIDENT_CALM_SEC,
			}
		else
			restore_ped_rel_group(def.ped, def.orig_rel)
		end
	end
end

local function restore_all_calm_shielded(allow_natives: boolean)
	if allow_natives then
		for ped_h, rec in calm_shielded do
			restore_ped_rel_group(ped_h, rec.orig_rel)
		end
	end
	calm_shielded = {}
end

local function release_incident(reason: string, allow_natives: boolean, keep_calm_hold: boolean)
	local inc = active_incident
	if inc == nil then
		return
	end
	local player_ped = tracked_player_ped
	local clear_player_mem = reason ~= "player_wanted"
		and reason ~= "player_offense"
		and reason ~= "player_harmed_innocent"
	for ped_h, def in inc.defenders do
		restore_defender_combat_state(def, player_ped, inc.aggressor, allow_natives, true, keep_calm_hold, clear_player_mem)
		ped_cooldowns[ped_h] = elapsed_sec + PED_DEFENDER_COOLDOWN_SEC
	end
	if allow_natives and inc.agg_rel_applied then
		restore_ped_rel_group(inc.aggressor, inc.agg_orig_rel)
	end
	active_incident = nil
	if keep_calm_hold then
		post_incident_shield_until = elapsed_sec + POST_INCIDENT_CALM_SEC
		incident_cooldown_until = elapsed_sec + INCIDENT_COOLDOWN_SEC
	end
	broadcast_defenders(true)
	log_info(
		string.format(
			"ended incident #%d (%s; sec=%d civ=%d)",
			inc.id,
			reason,
			inc.security_count,
			inc.civilian_count
		)
	)
end

local function teardown_all(reason: string, allow_natives: boolean, destroy_pools: boolean)
	local had_state = active_incident ~= nil or next(calm_shielded) ~= nil
	release_incident(reason, allow_natives, false)
	restore_all_calm_shielded(allow_natives)
	post_incident_shield_until = 0.0
	incident_cooldown_until = 0.0
	ped_cooldowns = {}
	local_provoked = {}
	local_hard_offense_until = 0.0
	local_player_combat_until = 0.0
	ib_clean_victim = false
	ib_hard_offense = false
	ib_updated_sec = -999.0
	ib_aggressors = {}
	ib_provoked = {}
	if destroy_pools then
		destroy_relationship_groups(allow_natives)
	else
		rel_groups_ready = false
		rel_groups_player_rel = 0
	end
	broadcast_defenders(false)
	if had_state then
		log_info("teardown complete (" .. reason .. ")")
	end
end

-- ============================================================================
-- Defender Recruitment, Weapon-Escalation Flee & False-Aggro Shield
-- ============================================================================
local function recruit_defender(
	inc: ActiveIncident,
	ped_info: ScannedPed,
	role: string,
	player_ped: string
): boolean
	if inc.defenders[ped_info.ped] ~= nil then
		return false
	end
	if role == "security" and inc.security_count >= MAX_SECURITY_DEFENDERS then
		return false
	end
	if role == "civilian" and inc.civilian_count >= MAX_CIVILIAN_DEFENDERS then
		return false
	end
	if not ensure_relationship_groups(player_ped, not inc.agg_rel_applied) then
		return false
	end

	-- Ensure aggressor is in gs_aggressor_rel so defenders cleanly treat them as hostile
	-- without altering relationships with any other NPCs or cops.
	if not inc.agg_rel_applied and is_ped_alive(inc.aggressor) then
		local ok_ar, orig_ar = safe_call("PED::GET_PED_RELATIONSHIP_GROUP_HASH", "h->u32", inc.aggressor)
		if ok_ar and is_finite_number(orig_ar) and (orig_ar :: number) ~= 0 and not is_custom_rel_group(math.floor(orig_ar :: number)) then
			inc.agg_orig_rel = math.floor(orig_ar :: number)
		end
		safe_call("PED::SET_PED_RELATIONSHIP_GROUP_HASH", "h,u32->", inc.aggressor, gs_aggressor_rel)
		inc.agg_rel_applied = true
	end

	-- Preserve original relationship group (reusing saved orig_rel if ped was in calm_shielded)
	local orig_rel = ped_info.rel_group
	local existing_calm = calm_shielded[ped_info.ped]
	if existing_calm ~= nil then
		orig_rel = existing_calm.orig_rel
		calm_shielded[ped_info.ped] = nil
	end
	if is_custom_rel_group(orig_rel) then
		orig_rel = 0
	end

	-- Clear any accidental player aggro before assigning defender role
	safe_call("PED::_REMOVE_TARGET", "h,h->", ped_info.ped, player_ped)
	safe_call("LAW::_FORGET_PED_MEMORY_OF_ENTITY", "h,h->", ped_info.ped, player_ped)
	safe_call("EVENT::_EVENT_RESET_PED_RESPONSES", "h->", ped_info.ped)

	safe_call("PED::SET_PED_RELATIONSHIP_GROUP_HASH", "h,u32->", ped_info.ped, gs_defender_rel)
	safe_call("PED::SET_PED_COMBAT_ATTRIBUTES", "h,i32,b->", ped_info.ped, ATTR_ALWAYS_FIGHT, true)
	safe_call("PED::SET_PED_COMBAT_ATTRIBUTES", "h,i32,b->", ped_info.ped, ATTR_ALWAYS_FLEE, false)
	safe_call("PED::SET_PED_COMBAT_ATTRIBUTES", "h,i32,b->", ped_info.ped, ATTR_CAN_CHASE_ON_FOOT, true)
	safe_call("PED::SET_PED_COMBAT_ATTRIBUTES", "h,i32,b->", ped_info.ped, ATTR_DISABLE_FLEE, true)
	-- Security/bouncers stand ground (even unarmed bouncers); unarmed civilians NEVER charge gunmen
	local fight_armed_flag = (role == "security")
	safe_call("PED::SET_PED_COMBAT_ATTRIBUTES", "h,i32,b->", ped_info.ped, ATTR_FIGHT_ARMED_UNARMED, fight_armed_flag)
	local set_never_flee = (role == "civilian")
	if set_never_flee then
		safe_call("PED::SET_PED_FLEE_ATTRIBUTES", "h,i32,b->", ped_info.ped, FLEE_MASK_NEVER_FLEE, true)
	end
	safe_call("PED::SET_PED_ALERTNESS", "h,i32->", ped_info.ped, 3)

	-- Use real existing weapons/fists ONLY (never spawn weapons)
	safe_call("PED::REGISTER_TARGET", "h,h,b->", ped_info.ped, inc.aggressor, true)
	safe_call("TASK::TASK_COMBAT_PED", "h,h,i32,i32,i32,i32->", ped_info.ped, inc.aggressor, 0, 16, 0, 0)

	inc.defenders[ped_info.ped] = {
		ped = ped_info.ped,
		role = role,
		armed_lethal = ped_info.armed_lethal,
		orig_rel = orig_rel,
		set_never_flee = set_never_flee,
		last_task_sec = elapsed_sec,
	}
	if role == "security" then
		inc.security_count += 1
	else
		inc.civilian_count += 1
	end
	broadcast_defenders(true)
	log_info(
		string.format(
			"recruited %s defender for incident #%d (armed=%s, sec=%d, civ=%d)",
			role,
			inc.id,
			tostring(ped_info.armed_lethal),
			inc.security_count,
			inc.civilian_count
		)
	)
	return true
end

local function is_ped_targeting_player(ped: string, player_ped: string, active_aggressor: string?): boolean
	local ok_cb, in_cmb_p = safe_call("PED::IS_PED_IN_COMBAT", "h,h->b", ped, player_ped)
	if ok_cb and in_cmb_p == true then
		return true
	end
	local ok_ct, ct = safe_call("PED::GET_CURRENT_TARGET_FOR_PED", "h->h", ped)
	if ok_ct and ct == player_ped then
		return true
	end
	-- If already actively targeting or fighting the real aggressor (not the player), do NOT
	-- fall through to stale GET_MELEE_TARGET_FOR_PED or broad facing-cone _IS_PED_TARGETTING_ENTITY
	-- checks (both can stay true after redirect, interrupting active combat!).
	if active_aggressor ~= nil then
		if ok_ct and ct == active_aggressor then
			return false
		end
		local ok_ca, in_cmb_a = safe_call("PED::IS_PED_IN_COMBAT", "h,h->b", ped, active_aggressor)
		if ok_ca and in_cmb_a == true then
			return false
		end
	end
	local ok_mt, mt = safe_call("PED::GET_MELEE_TARGET_FOR_PED", "h->h", ped)
	if ok_mt and mt == player_ped then
		return true
	end
	local ok_tp, tgt_p = safe_call("PED::_IS_PED_TARGETTING_ENTITY", "h,h,b->b", ped, player_ped, false)
	if ok_tp and tgt_p == true then
		return true
	end
	return false
end

-- Solves the exact @TheOnlyDSC bug: clears false bystander/security aggro against the innocent
-- defending player and immediately redirects security guards onto the real unprovoked aggressor!
-- Strictly skips 2nd aggressors, aggressor allies/accomplices, and peds who actually harmed the player.
local function run_false_aggro_shield(
	scanned: { ScannedPed },
	player_ped: string,
	inc: ActiveIncident?
)
	for _, sp in scanned do
		local can_shield_role = sp.is_ambient or sp.is_security -- Allow venue/permanent security guards too!
		-- Note (@TheOnlyDSC): When an active incident is against a non-security mugger and a nearby
		-- security guard falsely flips hostile onto the clean player, InnocentBystander.asi's 8 Hz scan
		-- also lists that guard in ib_aggressors while they target the player. Allow defusing/redirecting
		-- such a non-primary security guard (still blocked below if they actually harmed the player or
		-- are allied with the mugger), while NEVER defusing a 2nd non-security mugger in ib_aggressors!
		local allow_security_false_aggro = sp.is_security
			and inc ~= nil
			and (not inc.agg_is_security)
			and sp.ped ~= inc.aggressor
		local is_tracked_agg = (inc ~= nil and sp.ped == inc.aggressor)
			or ((not allow_security_false_aggro) and is_ib_state_fresh() and ib_aggressors[sp.ped] == true)
		if
			sp.dist_player <= FALSE_AGGRO_RADIUS_M
			and not sp.is_cop
			and can_shield_role
			and not is_tracked_agg
			and not is_contractor_entity(sp.ped)
			and not is_ped_provoked(sp.ped)
		then
			if is_ped_targeting_player(sp.ped, player_ped, if inc ~= nil then inc.aggressor else nil) then
				-- Never defuse a 2nd mugger/accomplice or someone who actually damaged the player!
				local skip_real_threat = false
				if inc ~= nil and is_ped_allied(sp.ped, inc.aggressor, inc.agg_orig_rel, sp.rel_group) then
					skip_real_threat = true
				else
					local ok_hd, hit_pl = safe_call(
						"ENTITY::_HAS_ENTITY_BEEN_DAMAGED_BY_ENTITY_RECENTLY",
						"h,h,i32,f32->b",
						player_ped,
						sp.ped,
						RECENT_DAMAGE_WINDOW_MS,
						0.0
					)
					if ok_hd and hit_pl == true then
						skip_real_threat = true
					end
				end

				if not skip_real_threat then
					safe_call("PED::_REMOVE_TARGET", "h,h->", sp.ped, player_ped)
					safe_call("LAW::_FORGET_PED_MEMORY_OF_ENTITY", "h,h->", sp.ped, player_ped)
					safe_call("EVENT::_EVENT_RESET_PED_RESPONSES", "h->", sp.ped)
					safe_call("TASK::CLEAR_PED_TASKS", "h,b->", sp.ped, false)

					local redirected = false
					if inc ~= nil and sp.is_security and not is_ped_neutralized(inc.aggressor) then
						if inc.defenders[sp.ped] ~= nil then
							-- Already a security defender: re-lock onto aggressor
							safe_call("PED::REGISTER_TARGET", "h,h,b->", sp.ped, inc.aggressor, true)
							safe_call("TASK::TASK_COMBAT_PED", "h,h,i32,i32,i32,i32->", sp.ped, inc.aggressor, 0, 16, 0, 0)
							inc.defenders[sp.ped].last_task_sec = elapsed_sec
							redirected = true
						elseif inc.security_count < MAX_SECURITY_DEFENDERS then
							redirected = recruit_defender(inc, sp, "security", player_ped)
						end
					end

					if not redirected and (inc == nil or inc.defenders[sp.ped] == nil) then
						-- Place in gs_calm_rel (Neutral to aggressor, Respect player/cops/guards)
						-- so defused bystanders & 3rd+ guards never exceed caps or pull mugger aggro!
						if ensure_relationship_groups(player_ped, false) then
							local orig_rel = sp.rel_group
							if calm_shielded[sp.ped] ~= nil then
								orig_rel = calm_shielded[sp.ped].orig_rel
							elseif is_custom_rel_group(orig_rel) then
								orig_rel = 0
							end
							safe_call("PED::SET_PED_RELATIONSHIP_GROUP_HASH", "h,u32->", sp.ped, gs_calm_rel)
							calm_shielded[sp.ped] = {
								ped = sp.ped,
								orig_rel = orig_rel,
								release_at_sec = elapsed_sec + POST_INCIDENT_CALM_SEC,
							}
						end
					end

					log_info(
						string.format(
							"defused false %s aggro against clean player (redirected=%s)",
							if sp.is_security then "security" else "bystander",
							tostring(redirected)
						)
					)
				end
			end
		end
	end
end

local function is_eligible_civilian_defender(sp: ScannedPed, aggressor: string, agg_armed_lethal: boolean, agg_orig_rel: number?): boolean
	if not sp.is_ambient or sp.is_cop or sp.is_security or sp.is_ems_fire or sp.is_elderly then
		return false
	end
	if is_contractor_entity(sp.ped) or is_ped_provoked(sp.ped) then
		return false
	end
	if sp.in_veh or not sp.on_foot then
		return false
	end
	-- Unarmed civilians do NOT charge an armed gunman!
	if agg_armed_lethal and not sp.armed_lethal then
		return false
	end
	local cd = ped_cooldowns[sp.ped]
	if cd ~= nil and elapsed_sec < cd then
		return false
	end
	if is_ped_neutralized(sp.ped) then
		return false
	end
	local ok_rg, ragdoll = safe_call("PED::IS_PED_RAGDOLL", "h->b", sp.ped)
	if ok_rg and ragdoll == true then
		return false
	end
	local ok_fl, fleeing = safe_call("PED::IS_PED_FLEEING", "h->b", sp.ped)
	if ok_fl and fleeing == true then
		return false
	end
	local ok_cb, in_cmb = safe_call("PED::IS_PED_IN_COMBAT", "h,u64,u64->b", sp.ped, NULL_U64, NULL_U64)
	if ok_cb and in_cmb == true then
		return false
	end
	local ok_sc1, using_sc = safe_call("PED::IS_PED_USING_ANY_SCENARIO", "h,b->b", sp.ped, true)
	if ok_sc1 and using_sc == true then
		return false
	end
	local ok_sc2, act_sc = safe_call("TASK::IS_PED_ACTIVE_IN_SCENARIO", "h,b->b", sp.ped, true)
	if ok_sc2 and act_sc == true then
		return false
	end
	-- Never recruit someone allied with the aggressor (e.g. gang mate)
	if is_ped_allied(sp.ped, aggressor, agg_orig_rel, sp.rel_group) then
		return false
	end
	return true
end

local function is_eligible_security_defender(sp: ScannedPed, aggressor: string, agg_orig_rel: number?): boolean
	-- Allow venue/permanent security guards (pop_type >= 7) in freeroam while keeping story-mission,
	-- cop, Contractor, provoked, and aggressor-allied exclusions strictly enforced!
	if not sp.is_security or sp.is_cop then
		return false
	end
	if is_contractor_entity(sp.ped) or is_ped_provoked(sp.ped) then
		return false
	end
	if sp.in_veh then
		return false
	end
	local cd = ped_cooldowns[sp.ped]
	if cd ~= nil and elapsed_sec < cd then
		return false
	end
	if is_ped_neutralized(sp.ped) then
		return false
	end
	local ok_rg, ragdoll = safe_call("PED::IS_PED_RAGDOLL", "h->b", sp.ped)
	if ok_rg and ragdoll == true then
		return false
	end
	if is_ped_allied(sp.ped, aggressor, agg_orig_rel, sp.rel_group) then
		return false
	end
	return true
end

local function recruit_for_incident(
	inc: ActiveIncident,
	scanned: { ScannedPed },
	player_ped: string,
	agg_x: number,
	agg_y: number,
	agg_z: number
)
	if inc.security_count >= MAX_SECURITY_DEFENDERS and inc.civilian_count >= MAX_CIVILIAN_DEFENDERS then
		return
	end

	-- Sort candidates closest-first for natural street reaction
	local sec_cands: { { sp: ScannedPed, dist: number } } = {}
	local civ_cands: { { sp: ScannedPed, dist: number } } = {}

	for _, sp in scanned do
		if sp.ped ~= inc.aggressor and inc.defenders[sp.ped] == nil and not inc.rolled_peds[sp.ped] then
			local d_agg = dist_3d(sp.x, sp.y, sp.z, agg_x, agg_y, agg_z)
			if sp.is_security and inc.security_count < MAX_SECURITY_DEFENDERS then
				if d_agg <= SECURITY_MAX_DIST_M or sp.dist_player <= SECURITY_MAX_DIST_M then
					table.insert(sec_cands, { sp = sp, dist = d_agg })
				end
			elseif not sp.is_security and inc.civilian_count < MAX_CIVILIAN_DEFENDERS then
				if d_agg <= CIVILIAN_MAX_DIST_M or sp.dist_player <= CIVILIAN_MAX_DIST_M then
					table.insert(civ_cands, { sp = sp, dist = d_agg })
				end
			end
		end
	end

	table.sort(sec_cands, function(a, b)
		if a.dist ~= b.dist then
			return a.dist < b.dist
		end
		return a.sp.ped < b.sp.ped
	end)
	table.sort(civ_cands, function(a, b)
		if a.dist ~= b.dist then
			return a.dist < b.dist
		end
		return a.sp.ped < b.sp.ped
	end)

	local los_budget = MAX_LOS_CHECKS_PER_SCAN

	-- Tier 2: Security Guards / Bouncers
	for _, entry in sec_cands do
		if inc.security_count >= MAX_SECURITY_DEFENDERS then
			break
		end
		local sp = entry.sp
		if is_eligible_security_defender(sp, inc.aggressor, inc.agg_orig_rel) then
			local can_sense = false
			if inc.agg_armed_lethal and entry.dist <= SECURITY_EARSHOT_DIST_M then
				can_sense = true
			elseif los_budget > 0 then
				los_budget -= 1
				-- Binary-verified 1.0.2.1 (0x03C0D2C0->0x018E53E0): arg3=false enforces ped vision cone, arg4=false enforces seeing range.
				local ok_s1, see_agg = safe_call("ENTITY::HAS_ENTITY_CLEAR_LOS_TO_ENTITY", "h,h,b,b->b", sp.ped, inc.aggressor, false, false)
				if ok_s1 and see_agg == true then
					can_sense = true
				elseif los_budget > 0 then
					los_budget -= 1
					local ok_s2, see_pl = safe_call("ENTITY::HAS_ENTITY_CLEAR_LOS_TO_ENTITY", "h,h,b,b->b", sp.ped, player_ped, false, false)
					can_sense = ok_s2 and see_pl == true
				end
			end
			if can_sense then
				inc.rolled_peds[sp.ped] = true
				if deterministic_roll(sp.ped, inc.id) < SECURITY_INTERVENE_PCT then
					recruit_defender(inc, sp, "security", player_ped)
				end
			end
		end
	end

	-- Tier 3: Brave Fit-Adult Civilian Good Samaritans
	for _, entry in civ_cands do
		if inc.civilian_count >= MAX_CIVILIAN_DEFENDERS or los_budget <= 0 then
			break
		end
		local sp = entry.sp
		if is_eligible_civilian_defender(sp, inc.aggressor, inc.agg_armed_lethal, inc.agg_orig_rel) then
			los_budget -= 1
			local ok_s1, see_agg = safe_call("ENTITY::HAS_ENTITY_CLEAR_LOS_TO_ENTITY", "h,h,b,b->b", sp.ped, inc.aggressor, false, false)
			local can_see = ok_s1 and see_agg == true
			if not can_see and los_budget > 0 then
				los_budget -= 1
				local ok_s2, see_pl = safe_call("ENTITY::HAS_ENTITY_CLEAR_LOS_TO_ENTITY", "h,h,b,b->b", sp.ped, player_ped, false, false)
				can_see = ok_s2 and see_pl == true
			end
			if can_see then
				inc.rolled_peds[sp.ped] = true
				if deterministic_roll(sp.ped, inc.id) < CIVILIAN_INTERVENE_PCT then
					recruit_defender(inc, sp, "civilian", player_ped)
				end
			end
		end
	end
end

-- ============================================================================
-- Local Read-Only Provocation & Aggressor Detection
-- ============================================================================
local function observe_local_player_state(player_idx: number, player_ped: string)
	-- Track local player aiming at non-aggressor NPCs (standalone fallback when InnocentBystander is off)
	local function check_aim_native(native_name: string)
		buffer.fill(aim_out_buf, 0, 0, 16)
		local ok_a, hit = safe_call(native_name, "i32,buf->b", player_idx, aim_out_buf)
		if not ok_a or hit ~= true then
			return
		end
		local target_h = buffer.tostring(aim_out_buf)
		if not is_valid_handle(target_h) or target_h == player_ped then
			return
		end
		if active_incident ~= nil and target_h == active_incident.aggressor then
			return
		end
		if is_ib_state_fresh() and ib_aggressors[target_h] == true then
			return
		end
		local ok_ip, is_ped = safe_call("ENTITY::IS_ENTITY_A_PED", "h->b", target_h)
		if not ok_ip or is_ped ~= true then
			return
		end
		local ok_c, is_cop = safe_call("PED::_IS_PED_A_COP", "h->b", target_h)
		if ok_c and is_cop == true then
			local_hard_offense_until = elapsed_sec + LOCAL_HARD_OFFENSE_TTL_SEC
			return
		end
		-- Close aim race: never mark a mugger who is ALREADY aiming/fighting the player as local_provoked!
		if is_ped_targeting_player(target_h, player_ped) then
			return
		end
		local_provoked[target_h] = elapsed_sec + LOCAL_PROVOKED_TTL_SEC
	end

	-- Unarmed LT focuses/greets peds; only treat free-aim & target-entity as aim-hostility when armed (mask 7 = melee|proj|firearm).
	local ok_arm, player_armed = safe_call("WEAPON::IS_PED_ARMED", "h,i32->b", player_ped, 7)
	if ok_arm and player_armed == true then
		check_aim_native("PLAYER::GET_ENTITY_PLAYER_IS_FREE_AIMING_AT")
		check_aim_native("PLAYER::GET_PLAYER_TARGET_ENTITY")
	end

	-- Standalone carjacking hard-offense check (when InnocentBystander.asi is absent/stale)
	if not is_ib_state_fresh() then
		local ok_jk, jacking = safe_call("PED::IS_PED_JACKING", "h->b", player_ped)
		if ok_jk and jacking == true then
			local_hard_offense_until = elapsed_sec + LOCAL_HARD_OFFENSE_TTL_SEC
		end
	end

	-- If no unprovoked incident is active and player starts shooting/meleeing, prevent reactive
	-- bystanders/guards from being treated as pre-hit unprovoked aggressors.
	if active_incident == nil then
		local ok_sh, shooting = safe_call("PED::IS_PED_SHOOTING", "h->b", player_ped)
		local ok_ml, in_melee = safe_call("PED::IS_PED_IN_MELEE_COMBAT", "h->b", player_ped)
		local ok_ma, melee_act = safe_call("PED::IS_PED_PERFORMING_MELEE_ACTION", "h,i32,i32->b", player_ped, -1, 0)
		if (ok_sh and shooting == true) or (ok_ml and in_melee == true) or (ok_ma and melee_act == true) then
			local_player_combat_until = elapsed_sec + LOCAL_PLAYER_COMBAT_TTL_SEC
		end
	end
end

local function is_valid_unprovoked_aggressor(
	ped: string,
	player_ped: string,
	partner_ped: string?,
	is_cop: boolean,
	is_security: boolean,
	known_scanned: ScannedPed?
): boolean
	if not is_valid_handle(ped) or ped == player_ped or ped == partner_ped then
		return false
	end
	if is_cop or is_contractor_entity(ped) or is_ped_provoked(ped) then
		return false
	end
	if active_incident ~= nil and active_incident.defenders[ped] ~= nil then
		return false
	end
	if calm_shielded[ped] ~= nil then
		return false
	end
	-- Never mistake a reactive security guard for an unprovoked street mugger during or right after a fight
	if is_security and (active_incident ~= nil or elapsed_sec < post_incident_shield_until or elapsed_sec < local_player_combat_until) then
		return false
	end
	if is_ped_neutralized(ped) then
		return false
	end
	-- Skip redundant entity/ped/player/human natives when ped already passed collect_nearby_peds!
	if known_scanned == nil then
		local ok_ip, is_ped = safe_call("ENTITY::IS_ENTITY_A_PED", "h->b", ped)
		if not ok_ip or is_ped ~= true then
			return false
		end
		local ok_pl, is_player = safe_call("PED::IS_PED_A_PLAYER", "h->b", ped)
		if ok_pl and is_player == true then
			return false
		end
		local ok_hu, is_human = safe_call("PED::IS_PED_HUMAN", "h->b", ped)
		if ok_hu and is_human ~= true then
			return false
		end
	end
	if is_ped_allied(player_ped, ped) then
		return false
	end
	return true
end

local function classify_unscanned_ped_role(ped: string): (boolean, boolean, number)
	local ok_rg, rg_raw = safe_call("PED::GET_PED_RELATIONSHIP_GROUP_HASH", "h->u32", ped)
	local rel_group = if ok_rg and is_finite_number(rg_raw) then math.floor(rg_raw :: number) else 0
	local ok_m, m_raw = safe_call("ENTITY::GET_ENTITY_MODEL", "h->u64", ped)
	local model = if ok_m and type(m_raw) == "string" then string.upper(m_raw :: string) else ""
	local is_cop = is_ped_cop_or_law(ped, model, rel_group)
	if is_cop then
		return true, false, rel_group
	end
	return false, is_ped_security_guard(model, rel_group), rel_group
end

local function detect_unprovoked_aggressor(
	player_ped: string,
	partner_ped: string?,
	player_veh: string?,
	scanned: { ScannedPed },
	by_ped: { [string]: ScannedPed }
): (string?, boolean, boolean, number)
	local ib_fresh = is_ib_state_fresh()
	-- 1. Prefer InnocentBystander.asi's verified unprovoked aggressor list when fresh.
	--    Prioritize non-security aggressors (and actual recent damagers) over reactive security guards
	--    so @TheOnlyDSC false-aggro guards are redirected instead of mistaken for the primary mugger!
	if ib_fresh and ib_clean_victim and not ib_hard_offense then
		local best_non_sec: string? = nil
		local best_non_sec_armed = false
		local best_non_sec_hit = false
		local best_non_sec_rel = 0
		local fallback_sec: string? = nil
		local fallback_sec_armed = false
		local fallback_sec_rel = 0

		for agg_h in ib_aggressors do
			local sp = by_ped[agg_h]
			local is_cop: boolean, is_sec: boolean, agg_rel: number
			if sp ~= nil then
				is_cop, is_sec, agg_rel = sp.is_cop, sp.is_security, sp.rel_group
			else
				is_cop, is_sec, agg_rel = classify_unscanned_ped_role(agg_h)
			end
			if is_valid_unprovoked_aggressor(agg_h, player_ped, partner_ped, is_cop, is_sec, sp) then
				local armed = if sp ~= nil then sp.armed_lethal else false
				if sp == nil then
					local ok_al, al = safe_call("WEAPON::IS_PED_ARMED", "h,i32->b", agg_h, ARMED_LETHAL)
					armed = ok_al and al == true
				end
				if not is_sec then
					local ok_hd, hit_pl = safe_call(
						"ENTITY::_HAS_ENTITY_BEEN_DAMAGED_BY_ENTITY_RECENTLY",
						"h,h,i32,f32->b",
						player_ped,
						agg_h,
						RECENT_DAMAGE_WINDOW_MS,
						0.0
					)
					local hit = ok_hd and hit_pl == true
					if best_non_sec == nil or (hit and not best_non_sec_hit) or (hit == best_non_sec_hit and agg_h < best_non_sec) then
						best_non_sec = agg_h
						best_non_sec_armed = armed
						best_non_sec_hit = hit
						best_non_sec_rel = agg_rel
					end
				elseif fallback_sec == nil or agg_h < fallback_sec then
					fallback_sec = agg_h
					fallback_sec_armed = armed
					fallback_sec_rel = agg_rel
				end
			end
		end

		if best_non_sec ~= nil then
			return best_non_sec, best_non_sec_armed, false, best_non_sec_rel
		end
		if fallback_sec ~= nil then
			return fallback_sec, fallback_sec_armed, true, fallback_sec_rel
		end
	end

	-- 2. Read-only recent damager check against player (and player's vehicle driver)
	--    NEVER calls ENTITY::CLEAR_ENTITY_LAST_DAMAGE_ENTITY!
	local function check_recent_damager_of(target_ent: string): string?
		local ok_d1, d1 = safe_call("ENTITY::_GET_ENTITY_MOST_RECENT_DAMAGER", "h->h", target_ent)
		local cand: string? = if ok_d1 and is_valid_handle(d1) then (d1 :: string) else nil
		if cand == nil then
			local ok_d2, d2 = safe_call("ENTITY::GET_LAST_ENTITY_TO_DAMAGE_ENTITY", "h->h", target_ent)
			if ok_d2 and is_valid_handle(d2) then
				cand = d2 :: string
			end
		end
		if cand == nil or cand == player_ped or cand == target_ent then
			return nil
		end
		local ok_rec, recent = safe_call(
			"ENTITY::_HAS_ENTITY_BEEN_DAMAGED_BY_ENTITY_RECENTLY",
			"h,h,i32,f32->b",
			target_ent,
			cand,
			RECENT_DAMAGE_WINDOW_MS,
			0.0
		)
		if not ok_rec or recent ~= true then
			return nil
		end
		local ok_iv, is_veh = safe_call("ENTITY::IS_ENTITY_A_VEHICLE", "h->b", cand)
		if ok_iv and is_veh == true then
			local ok_drv, drv = safe_call("VEHICLE::GET_DRIVER_OF_VEHICLE", "h->h", cand)
			if ok_drv and is_valid_handle(drv) then
				return drv :: string
			end
			return nil
		end
		return cand
	end

	local damager = check_recent_damager_of(player_ped)
	if damager == nil and player_veh ~= nil then
		damager = check_recent_damager_of(player_veh)
	end
	if damager ~= nil then
		local sp = by_ped[damager]
		local is_cop: boolean, is_sec: boolean, agg_rel: number
		if sp ~= nil then
			is_cop, is_sec, agg_rel = sp.is_cop, sp.is_security, sp.rel_group
		else
			is_cop, is_sec, agg_rel = classify_unscanned_ped_role(damager)
		end
		if is_valid_unprovoked_aggressor(damager, player_ped, partner_ped, is_cop, is_sec, sp) then
			local armed = if sp ~= nil then sp.armed_lethal else false
			if sp == nil then
				local ok_al, al = safe_call("WEAPON::IS_PED_ARMED", "h,i32->b", damager, ARMED_LETHAL)
				armed = ok_al and al == true
			end
			return damager, armed, is_sec, agg_rel
		end
	end

	-- 3. Standalone pre-hit unprovoked threat check (only when InnocentBystander.asi is stale/off
	--    and player hasn't fired/swung first — saves ~420 native calls/scan when IB C++ is active!)
	if not ib_fresh and elapsed_sec >= local_player_combat_until then
		for _, sp in scanned do
			if is_valid_unprovoked_aggressor(sp.ped, player_ped, partner_ped, sp.is_cop, sp.is_security, sp) then
				local threatening = false
				local ok_cb, cmb_p = safe_call("PED::IS_PED_IN_COMBAT", "h,h->b", sp.ped, player_ped)
				if ok_cb and cmb_p == true then
					threatening = true
				end
				if not threatening and sp.armed_lethal then
					local ok_tp, tgt_p = safe_call("PED::_IS_PED_TARGETTING_ENTITY", "h,h,b->b", sp.ped, player_ped, true)
					if ok_tp and tgt_p == true then
						threatening = true
					else
						local ok_am, aiming = safe_call("PED::_IS_PED_AIMING", "h->b", sp.ped)
						if ok_am and aiming == true then
							local ok_ct, ct = safe_call("PED::GET_CURRENT_TARGET_FOR_PED", "h->h", sp.ped)
							if ok_ct and ct == player_ped then
								threatening = true
							end
						end
					end
				end
				if not threatening then
					local ok_ml, in_ml = safe_call("PED::IS_PED_IN_MELEE_COMBAT", "h->b", sp.ped)
					local ok_ma, ml_act = safe_call("PED::IS_PED_PERFORMING_MELEE_ACTION", "h,i32,i32->b", sp.ped, -1, 0)
					if (ok_ml and in_ml == true) or (ok_ma and ml_act == true) then
						local ok_mt, mt = safe_call("PED::GET_MELEE_TARGET_FOR_PED", "h->h", sp.ped)
						if ok_mt and mt == player_ped then
							threatening = true
						end
					end
				end
				if threatening then
					return sp.ped, sp.armed_lethal, sp.is_security, sp.rel_group
				end
			end
		end
	end

	return nil, false, false, 0
end

-- ============================================================================
-- Bounded World Scan & Incident Maintenance
-- ============================================================================
local function collect_nearby_peds(
	px: number,
	py: number,
	pz: number,
	player_ped: string,
	partner_ped: string?,
	player_veh: string?
): ({ ScannedPed }, { [string]: ScannedPed })
	local list: { ScannedPed } = {}
	local by_ped: { [string]: ScannedPed } = {}
	local ib_fresh = is_ib_state_fresh()

	local vol, iset = create_temp_scan_resources(px, py, pz)
	if vol == -1 or iset == 0 then
		return list, by_ped
	end

	local ok_fill, found = safe_call("ENTITY::_GET_ENTITY_ALL_IN_VOLUME", "i32,i32,i32->i32", vol, iset, ENTITY_TYPE_PED)
	if ok_fill and is_finite_number(found) and (found :: number) > 0 then
		local ok_sz, sz_raw = safe_call("ITEMSETS::GET_ITEMSET_SIZE", "i32->i32", iset)
		local total = if ok_sz and is_finite_number(sz_raw) then math.floor(sz_raw :: number) else math.floor(found :: number)
		local raw_limit = math.min(total, MAX_SCAN_PED_ITEMS)

		for i = 0, raw_limit - 1 do
			if #list >= MAX_SCAN_PEDS then
				break
			end
			local ok_it, item = safe_call("ITEMSETS::GET_INDEXED_ITEM_IN_ITEMSET", "i32,i32->i32", i, iset)
			if ok_it and is_finite_number(item) and (item :: number) ~= 0 then
				local ok_e, ped_raw = safe_call("MISC::_GET_ENTITY_FROM_ITEM", "i32->h", math.floor(item :: number))
				if ok_e and is_valid_handle(ped_raw) then
					local ph = ped_raw :: string
					if ph ~= player_ped and ph ~= partner_ped and by_ped[ph] == nil then
						local ok_ex, exists = safe_call("ENTITY::DOES_ENTITY_EXIST", "h->b", ph)
						if ok_ex and exists == true then
							local ok_ip, is_ped = safe_call("ENTITY::IS_ENTITY_A_PED", "h->b", ph)
							local ok_pl, is_player = safe_call("PED::IS_PED_A_PLAYER", "h->b", ph)
							local ok_an, is_animal = safe_call("ENTITY::GET_IS_ANIMAL", "h->b", ph)
							local ok_hu, is_human = safe_call("PED::IS_PED_HUMAN", "h->b", ph)
							if
								ok_ip
								and is_ped == true
								and not (ok_pl and is_player == true)
								and not (ok_an and is_animal == true)
								and (not ok_hu or is_human == true)
							then
								-- Standalone hard-offense check (when IB C++ is stale/off): check BEFORE
								-- alive filter so one-shotting an innocent civilian still revokes protection!
								if not ib_fresh then
									local is_known_agg = active_incident ~= nil and ph == active_incident.aggressor
									if not is_known_agg then
										local ok_pd, dmg_by_pl = safe_call(
											"ENTITY::_HAS_ENTITY_BEEN_DAMAGED_BY_ENTITY_RECENTLY",
											"h,h,i32,f32->b",
											ph,
											player_ped,
											RECENT_DAMAGE_WINDOW_MS,
											0.0
										)
										local hit_by_pl = ok_pd and dmg_by_pl == true
										if not hit_by_pl and player_veh ~= nil then
											local ok_vd, dmg_by_v = safe_call(
												"ENTITY::_HAS_ENTITY_BEEN_DAMAGED_BY_ENTITY_RECENTLY",
												"h,h,i32,f32->b",
												ph,
												player_veh,
												RECENT_DAMAGE_WINDOW_MS,
												0.0
											)
											hit_by_pl = ok_vd and dmg_by_v == true
										end
										if hit_by_pl then
											local_hard_offense_until = elapsed_sec + LOCAL_HARD_OFFENSE_TTL_SEC
											local_provoked[ph] = elapsed_sec + LOCAL_PROVOKED_TTL_SEC
										end
									end
								end

								local ok_dead, is_dead = safe_call("ENTITY::IS_ENTITY_DEAD", "h->b", ph)
								local ok_dy, is_dying = safe_call("PED::IS_PED_DEAD_OR_DYING", "h->b", ph)
								if not (ok_dead and is_dead == true) and not (ok_dy and is_dying == true) then
									local ok_pos, nx, ny, nz = safe_call("ENTITY::GET_ENTITY_COORDS", "h,b->v3", ph, true)
									if ok_pos and is_finite_number(nx) and is_finite_number(ny) and is_finite_number(nz) then
										local ok_m, m_raw = safe_call("ENTITY::GET_ENTITY_MODEL", "h->u64", ph)
										local model = if ok_m and type(m_raw) == "string" then string.upper(m_raw :: string) else ""
										local ok_rg, rg_raw = safe_call("PED::GET_PED_RELATIONSHIP_GROUP_HASH", "h->u32", ph)
										local rel_group = if ok_rg and is_finite_number(rg_raw) then math.floor(rg_raw :: number) else 0
										local ok_al, armed_l = safe_call("WEAPON::IS_PED_ARMED", "h,i32->b", ph, ARMED_LETHAL)
										local ok_iv, in_veh = safe_call("PED::IS_PED_IN_ANY_VEHICLE", "h,b,b,b->b", ph, false, false, false)
										local ok_of, on_foot = safe_call("PED::IS_PED_ON_FOOT", "h->b", ph)

										local is_cop = is_ped_cop_or_law(ph, model, rel_group)
										local is_sec = (not is_cop) and is_ped_security_guard(model, rel_group)
										local is_ems = (not is_cop) and is_ped_ems_or_fire(model, rel_group)
										local is_eld = ELDERLY_MODELS[model] == true
										local is_amb = is_ambient_entity(ph)

										local info: ScannedPed = {
											ped = ph,
											x = nx :: number,
											y = ny :: number,
											z = nz :: number,
											dist_player = dist_3d(px, py, pz, nx :: number, ny :: number, nz :: number),
											model = model,
											rel_group = rel_group,
											is_cop = is_cop,
											is_security = is_sec,
											is_ems_fire = is_ems,
											is_elderly = is_eld,
											is_ambient = is_amb,
											armed_lethal = ok_al and armed_l == true,
											in_veh = ok_iv and in_veh == true,
											on_foot = not ok_of or on_foot == true,
										}
										by_ped[ph] = info
										table.insert(list, info)
									end
								end
							end
						end
					end
				end
			end
		end
	end

	destroy_temp_scan_resources(vol, iset)
	return list, by_ped
end

local function prune_expired_tables()
	local expired_calm: { string } = {}
	for ped_h, rec in calm_shielded do
		if elapsed_sec >= rec.release_at_sec or not is_entity_alive(ped_h) then
			table.insert(expired_calm, ped_h)
		end
	end
	for _, ped_h in expired_calm do
		local rec = calm_shielded[ped_h]
		if rec ~= nil then
			restore_ped_rel_group(ped_h, rec.orig_rel)
		end
		calm_shielded[ped_h] = nil
	end

	local expired_cd: { string } = {}
	for ped_h, t in ped_cooldowns do
		if elapsed_sec >= t then
			table.insert(expired_cd, ped_h)
		end
	end
	for _, ped_h in expired_cd do
		ped_cooldowns[ped_h] = nil
	end

	local expired_prov: { string } = {}
	for ped_h, t in local_provoked do
		if elapsed_sec >= t then
			table.insert(expired_prov, ped_h)
		end
	end
	for _, ped_h in expired_prov do
		local_provoked[ped_h] = nil
	end
end

local function update_active_incident(
	inc: ActiveIncident,
	px: number,
	py: number,
	pz: number,
	player_ped: string,
	scanned: { ScannedPed },
	by_ped: { [string]: ScannedPed }
)
	-- 1. Check end conditions on aggressor
	if is_ped_neutralized(inc.aggressor) then
		release_incident("aggressor_neutralized", true, true)
		return
	end
	if (elapsed_sec - inc.started_sec) >= INCIDENT_TIMEOUT_SEC then
		release_incident("timeout", true, true)
		return
	end

	local agg_sp = by_ped[inc.aggressor]
	local agg_x: number, agg_y: number, agg_z: number
	if agg_sp ~= nil then
		agg_x, agg_y, agg_z = agg_sp.x, agg_sp.y, agg_sp.z
		inc.agg_armed_lethal = agg_sp.armed_lethal
		inc.last_seen_sec = elapsed_sec
	else
		local ok_ap, ax, ay, az = safe_call("ENTITY::GET_ENTITY_COORDS", "h,b->v3", inc.aggressor, true)
		if not ok_ap or not is_finite_number(ax) or not is_finite_number(ay) or not is_finite_number(az) then
			release_incident("aggressor_lost", true, true)
			return
		end
		agg_x, agg_y, agg_z = ax :: number, ay :: number, az :: number
		local ok_al, al = safe_call("WEAPON::IS_PED_ARMED", "h,i32->b", inc.aggressor, ARMED_LETHAL)
		inc.agg_armed_lethal = ok_al and al == true
	end

	if dist_3d(px, py, pz, agg_x, agg_y, agg_z) > AGGRESSOR_ESCAPE_DIST_M then
		release_incident("aggressor_escaped", true, true)
		return
	end

	-- 2. Maintain existing defenders + realistic unarmed-civilian gun-escalation flee + vehicle/range drop!
	local to_drop: { { ped: string, flee_gun: boolean } } = {}
	for ped_h, def in inc.defenders do
		local def_sp = by_ped[ped_h]
		local out_of_range = false
		local in_veh_now = false
		if def_sp ~= nil then
			in_veh_now = def_sp.in_veh
			out_of_range = dist_3d(def_sp.x, def_sp.y, def_sp.z, agg_x, agg_y, agg_z) > AGGRESSOR_ESCAPE_DIST_M
		else
			local ok_iv, iv = safe_call("PED::IS_PED_IN_ANY_VEHICLE", "h,b,b,b->b", ped_h, false, false, false)
			in_veh_now = ok_iv and iv == true
			local ok_dp, dx, dy, dz = safe_call("ENTITY::GET_ENTITY_COORDS", "h,b->v3", ped_h, true)
			if not ok_dp or not is_finite_number(dx) or not is_finite_number(dy) or not is_finite_number(dz) then
				out_of_range = true
			else
				out_of_range = dist_3d(dx :: number, dy :: number, dz :: number, agg_x, agg_y, agg_z) > AGGRESSOR_ESCAPE_DIST_M
			end
		end

		if is_ped_neutralized(ped_h) or in_veh_now or out_of_range then
			table.insert(to_drop, { ped = ped_h, flee_gun = false })
		elseif def.role == "civilian" and not def.armed_lethal and inc.agg_armed_lethal then
			-- Realistic weapon escalation: aggressor pulled a gun -> unarmed civilian breaks off & flees!
			table.insert(to_drop, { ped = ped_h, flee_gun = true })
		else
			if (elapsed_sec - def.last_task_sec) >= TASK_REISSUE_COOLDOWN_SEC then
				local ok_cb, in_cmb = safe_call("PED::IS_PED_IN_COMBAT", "h,h->b", ped_h, inc.aggressor)
				if not (ok_cb and in_cmb == true) then
					safe_call("PED::REGISTER_TARGET", "h,h,b->", ped_h, inc.aggressor, true)
					safe_call("TASK::TASK_COMBAT_PED", "h,h,i32,i32,i32,i32->", ped_h, inc.aggressor, 0, 16, 0, 0)
				end
				def.last_task_sec = elapsed_sec
			end
		end
	end

	for _, item in to_drop do
		local def = inc.defenders[item.ped]
		if def ~= nil then
			if item.flee_gun then
				-- Restore attributes & original relgroup immediately, clear tasks, and flee the gunman!
				restore_defender_combat_state(def, player_ped, inc.aggressor, true, true, false, true)
				if is_ped_alive(item.ped) and is_ped_alive(inc.aggressor) then
					safe_call("TASK::TASK_FLEE_PED", "h,h,i32,u64->", item.ped, inc.aggressor, 0, NULL_U64)
				end
				log_info(string.format("unarmed civilian defender broke off and fled gunman (incident #%d)", inc.id))
			else
				restore_defender_combat_state(def, player_ped, inc.aggressor, true, true, true, true)
			end
			if def.role == "security" then
				inc.security_count = math.max(0, inc.security_count - 1)
			else
				inc.civilian_count = math.max(0, inc.civilian_count - 1)
			end
			inc.defenders[item.ped] = nil
			ped_cooldowns[item.ped] = elapsed_sec + PED_DEFENDER_COOLDOWN_SEC
		end
	end

	-- 3. False-Aggro Shield: clear any security guard / bystander turning on the innocent player
	run_false_aggro_shield(scanned, player_ped, inc)

	-- 4. Recruit additional eligible Security Guards / Good Samaritans up to caps
	recruit_for_incident(inc, scanned, player_ped, agg_x, agg_y, agg_z)

	broadcast_defenders(false)
end

local function scan_world(player_idx: number, player_ped: string)
	prune_expired_tables()

	-- Strict innocence & law gates: NEVER defend a wanted, trespassing, or offending player
	local ok_wl, wanted_raw = safe_call("PLAYER::GET_PLAYER_WANTED_LEVEL", "h->i32", player_ped)
	local wanted = if ok_wl and is_finite_number(wanted_raw) then math.floor(wanted_raw :: number) else 0
	if wanted > 0 then
		if active_incident ~= nil or next(calm_shielded) ~= nil then
			release_incident("player_wanted", true, false)
			restore_all_calm_shielded(true)
			post_incident_shield_until = 0.0
		end
		return
	end

	local ok_tr, trespassing = safe_call("LAW::_IS_TRESPASSING_IN_ANY_AREA", "h,i32->b", player_ped, 7)
	if ok_tr and trespassing == true then
		if active_incident ~= nil or next(calm_shielded) ~= nil then
			release_incident("trespassing", true, false)
			restore_all_calm_shielded(true)
			post_incident_shield_until = 0.0
		end
		return
	end

	observe_local_player_state(player_idx, player_ped)

	if is_hard_offense_active() then
		if active_incident ~= nil or next(calm_shielded) ~= nil then
			release_incident("player_offense", true, false)
			restore_all_calm_shielded(true)
			post_incident_shield_until = 0.0
		end
		return
	end

	-- Calm-freeroam zero-scan fast path: when InnocentBystander.asi C++ is fresh and reports
	-- zero active aggressors, and we have no active incident or post-incident shield, skip
	-- volume/itemset/28-ped scanning completely (~12 native calls vs ~1,000 -> zero perf hitches!).
	local has_ib_aggs = is_ib_state_fresh() and ib_clean_victim and not ib_hard_offense and next(ib_aggressors) ~= nil
	if
		is_ib_state_fresh()
		and not has_ib_aggs
		and active_incident == nil
		and elapsed_sec >= post_incident_shield_until
	then
		return
	end

	local ok_pos, px, py, pz = safe_call("ENTITY::GET_ENTITY_COORDS", "h,b->v3", player_ped, true)
	if not ok_pos or not is_finite_number(px) or not is_finite_number(py) or not is_finite_number(pz) then
		return
	end

	local ok_pp, partner_raw = safe_call("PLAYER::_GET_PARTNER_PED", "->h")
	local partner_ped: string? = if ok_pp and is_valid_handle(partner_raw) then (partner_raw :: string) else nil

	local player_veh: string? = nil
	local ok_iv, p_in_veh = safe_call("PED::IS_PED_IN_ANY_VEHICLE", "h,b,b,b->b", player_ped, false, false, false)
	if ok_iv and p_in_veh == true then
		local ok_pv, pv = safe_call("PED::GET_VEHICLE_PED_IS_USING", "h,b->h", player_ped, false)
		if ok_pv and is_valid_handle(pv) then
			player_veh = pv :: string
		end
	end

	local scanned, by_ped = collect_nearby_peds(px :: number, py :: number, pz :: number, player_ped, partner_ped, player_veh)

	-- Re-check hard offense after ped scan (in case player just damaged an innocent civilian)
	if is_hard_offense_active() then
		if active_incident ~= nil or next(calm_shielded) ~= nil then
			release_incident("player_harmed_innocent", true, false)
			restore_all_calm_shielded(true)
			post_incident_shield_until = 0.0
		end
		return
	end

	if active_incident ~= nil then
		update_active_incident(active_incident, px :: number, py :: number, pz :: number, player_ped, scanned, by_ped)
		return
	end

	-- Post-incident false-aggro shield keeps bystanders/guards calm briefly after aggressor drops
	local ran_shield = false
	if elapsed_sec < post_incident_shield_until then
		run_false_aggro_shield(scanned, player_ped, nil)
		ran_shield = true
	end

	-- Detect new unprovoked aggressor attacking the clean player
	if elapsed_sec < incident_cooldown_until then
		-- Even during incident cooldown, still run False-Aggro Shield if IB reports a fresh aggressor!
		if has_ib_aggs and not ran_shield then
			post_incident_shield_until = math.max(post_incident_shield_until, elapsed_sec + POST_INCIDENT_CALM_SEC)
			run_false_aggro_shield(scanned, player_ped, nil)
		end
		return
	end

	local agg_h, agg_armed, agg_is_sec, agg_orig_rel = detect_unprovoked_aggressor(player_ped, partner_ped, player_veh, scanned, by_ped)
	if agg_h == nil then
		-- Solves @TheOnlyDSC one-shot fast-kill case: mugger died in <0.25s before we started an
		-- incident, while IB still confirms clean self-defense -> run False-Aggro Shield NOW!
		if has_ib_aggs and not ran_shield then
			post_incident_shield_until = math.max(post_incident_shield_until, elapsed_sec + POST_INCIDENT_CALM_SEC)
			run_false_aggro_shield(scanned, player_ped, nil)
		end
		return
	end

	local agg_sp = by_ped[agg_h]
	local agg_x: number, agg_y: number, agg_z: number
	if agg_sp ~= nil then
		agg_x, agg_y, agg_z = agg_sp.x, agg_sp.y, agg_sp.z
	else
		local ok_ap, ax, ay, az = safe_call("ENTITY::GET_ENTITY_COORDS", "h,b->v3", agg_h, true)
		if not ok_ap or not is_finite_number(ax) or not is_finite_number(ay) or not is_finite_number(az) then
			return
		end
		agg_x, agg_y, agg_z = ax :: number, ay :: number, az :: number
	end

	local inc: ActiveIncident = {
		id = next_incident_id,
		aggressor = agg_h,
		agg_is_security = agg_is_sec,
		agg_orig_rel = if not is_custom_rel_group(agg_orig_rel) then agg_orig_rel else 0,
		agg_rel_applied = false,
		agg_armed_lethal = agg_armed,
		started_sec = elapsed_sec,
		last_seen_sec = elapsed_sec,
		defenders = {},
		security_count = 0,
		civilian_count = 0,
		rolled_peds = {},
	}
	next_incident_id += 1
	active_incident = inc
	log_info(string.format("started incident #%d against unprovoked aggressor (armed_lethal=%s)", inc.id, tostring(agg_armed)))

	-- Immediately run False-Aggro Shield + recruit eligible Security Guards & Good Samaritans
	run_false_aggro_shield(scanned, player_ped, inc)
	recruit_for_incident(inc, scanned, player_ped, agg_x, agg_y, agg_z)
end

-- ============================================================================
-- Main Tick & Event Wiring
-- ============================================================================
local function tick(dt: number)
	local step_dt = if is_finite_number(dt) and dt > 0.0 then math.min(dt, 0.25) else (1.0 / 60.0)

	-- 1. Strict safety gates FIRST (check loading before pause so Load Game from Pause Menu tears down cleanly).
	local ok_load, loading = safe_call("DLC::GET_IS_LOADING_SCREEN_ACTIVE", "->b")
	if not ok_load or loading == true then
		teardown_all("loading", false, false)
		contractor_crew = {}
		contractor_guests = {}
		contractor_mark = nil
		tracked_player_ped = nil
		next_scan_sec = elapsed_sec + INITIAL_SCAN_STAGGER_SEC
		return
	end

	-- Pause Menu / Photo Mode gate: freeze elapsed_sec, TTLs, and incident timers cleanly while paused.
	local ok_pf, pause_flags = safe_call("MISC::_GET_PAUSE_STATE_FLAGS", "->u32")
	if ok_pf and is_finite_number(pause_flags) and math.floor(pause_flags :: number) ~= 0 then
		return
	end

	elapsed_sec += step_dt

	local ok_sw, switching = safe_call("STREAMING::IS_PLAYER_SWITCH_IN_PROGRESS", "->b")
	if ok_sw and switching == true then
		teardown_all("player_switch", true, true)
		tracked_player_ped = nil
		next_scan_sec = elapsed_sec + INITIAL_SCAN_STAGGER_SEC
		return
	end

	local ok_cut, in_cutscene = safe_call("ANIMSCENE::_IS_CUTSCENE_PLAYING", "->b")
	if not ok_cut or in_cutscene == true then
		teardown_all("cutscene", true, true)
		next_scan_sec = elapsed_sec + INITIAL_SCAN_STAGGER_SEC
		return
	end

	if is_mission_active() then
		teardown_all("mission_active", true, true)
		next_scan_sec = elapsed_sec + INITIAL_SCAN_STAGGER_SEC
		return
	end

	local ok_idx, player_idx_raw = safe_call("PLAYER::GET_PLAYER_INDEX", "->i32")
	if not ok_idx or not is_finite_number(player_idx_raw) then
		teardown_all("no_player_index", true, true)
		tracked_player_ped = nil
		return
	end
	local player_idx = math.floor(player_idx_raw :: number)

	local ok_play, is_playing = safe_call("PLAYER::IS_PLAYER_PLAYING", "i32->b", player_idx)
	if not ok_play or is_playing ~= true then
		teardown_all("not_playing", true, true)
		tracked_player_ped = nil
		return
	end

	local ok_pdead, p_dead = safe_call("PLAYER::IS_PLAYER_DEAD", "i32->b", player_idx)
	if ok_pdead and p_dead == true then
		teardown_all("player_dead", true, true)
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

	-- Respect Modmee/wardrobe hidden ped (while exempting First-Person camera where IS_ENTITY_VISIBLE is false)
	local ok_vis, visible = safe_call("ENTITY::IS_ENTITY_VISIBLE", "h->b", ped_h)
	local ok_fp, fp_cam = safe_call("CAMERA::IS_FIRST_PERSON_CAMERA_ACTIVE", "b,b,b->b", true, true, true)
	if ok_vis and visible ~= true and not (ok_fp and fp_cam == true) then
		return
	end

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
		next_scan_sec = elapsed_sec + INITIAL_SCAN_STAGGER_SEC
	end

	if elapsed_sec < next_scan_sec then
		return
	end
	local cadence = if active_incident ~= nil or elapsed_sec < post_incident_shield_until then ACTIVE_SCAN_INTERVAL_SEC else SCAN_INTERVAL_SEC
	next_scan_sec = elapsed_sec + cadence

	scan_world(player_idx, ped_h)
end

if vise and vise.events and vise.events.on then
	pcall(vise.events.on, "innocent_bystander:state", function(payload: any)
		if type(payload) ~= "table" then
			return
		end
		if payload.enabled == false then
			ib_clean_victim = false
			ib_hard_offense = false
			ib_updated_sec = -1000.0
			ib_aggressors = {}
			ib_provoked = {}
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

	pcall(vise.events.on, "good_samaritans:register_model", function(payload: any)
		if type(payload) ~= "table" or type(payload.model) ~= "string" or type(payload.kind) ~= "string" then
			return
		end
		local mh = string.upper(payload.model)
		if payload.kind == "security" then
			SECURITY_GUARD_MODELS[mh] = true
		elseif payload.kind == "elderly" then
			ELDERLY_MODELS[mh] = true
		elseif payload.kind == "ems_fire" then
			EMS_FIRE_MODELS[mh] = true
		end
	end)
end

log_info(
	string.format(
		"loaded v1.1.1 (security=%d%% cap=%d, civilians=%d%% cap=%d, false_aggro_shield=%.0fm, scan=%.2fs)",
		SECURITY_INTERVENE_PCT,
		MAX_SECURITY_DEFENDERS,
		CIVILIAN_INTERVENE_PCT,
		MAX_CIVILIAN_DEFENDERS,
		FALSE_AGGRO_RADIUS_M,
		SCAN_INTERVAL_SEC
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
