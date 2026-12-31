// CriminalProfileRework.cpp — First-party Realistic Police-Knowledge Criminal Profile Rework v2.0.3
// VISE ABI 1.6+ plugin for GTA VI 1.0.2.1 (supersedes ForgivingProfile.asi).
//
// Core invariant:
//   A Criminal Profile reflects what Law Enforcement / the public actually know and attribute to
//   Jason or Lucia — NEVER omniscient sky-karma, NEVER petty prop mischief (e.g. gravestones),
//   and NEVER legitimate self-defense.
//
// Binary-verified 1.0.2.1 hooks (exact 3 VISE ABI 1.6+ hooks, zero DX12 hooks, zero overlay):
//   1. AddTemperamentEvent   (RVA 0x028493D0): inspects r8 target entity (Object/Ped/Vehicle),
//      refreshes live law/witness/mask/recognition state synchronously on the script thread,
//      and bypasses cleanly during escrow commit replays.
//   2. TransformEventDelta   (RVA 0x02848CB0, sole caller ApplyTemperamentDelta @ 0x02848A1E):
//      evaluates ProfilePolicy v2.0 (Prop/Petty filter -> Self-Defense/Good Samaritan/Accident
//      filter -> Police-Knowledge & Mask/ID gate -> Pending Witness/Mask Escrow Queue).
//   3. NotifyTemperamentHUD  (RVA 0x05B679B0, sole caller ApplyTemperamentDelta @ 0x02848CA1):
//      suppresses HUD on 0.0 / suppressed / escrowed / coalesced events; NEVER forces a Violent
//      HUD icon on suppressed or sub-1.0 deltas.
//
// Cross-mod integration:
//   Subscribes to InnocentBystander.asi v1.6.0 deferred vise.events "innocent_bystander:state"
//   for unified clean_victim / aggressors[] / provoked[] / hard_offense truth (read-only damager history).
//
// Satisfies all 7 Hard Robustness Rules: zero hot-path VirtualQuery, bounded snprintf,
// Tequila Native SizeOfImage tolerance, atomic quiesced shutdown, save-safe, DebugLog=0 default.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <vise.hpp>

#include "ProfilePolicy.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <share.h>
#include <span>
#include <string>
#include <string_view>
#include <thread>

namespace {

using namespace criminal_profile_rework;

constexpr const char* kPluginName    = "CriminalProfileRework";
constexpr const char* kPluginVersion = "2.0.3";
constexpr const char* kPluginAuthor  = "gta6-mods";

// Verified GTA VI 1.0.2.1 (game_scarlett_master.exe) PE identity + Tequila Native tolerance.
constexpr uint32_t kExpectedCoffTimestamp = 0x6AF783D4u;
constexpr uint64_t kExpectedImageSize     = 184995840ull; // 0x0B06D000
constexpr uint64_t kMaxExpectedImageSize  = kExpectedImageSize + (16ull << 20);

// Verified hook, caller & global RVAs (1.0.2.1).
constexpr uint64_t kRvaAddTemperamentEvent  = 0x028493D0ull;
constexpr uint64_t kRvaAddEventLoadMgr      = 0x028493F5ull;
constexpr uint64_t kRvaTransformEventDelta  = 0x02848CB0ull;
constexpr uint64_t kRvaNotifyTemperamentHUD = 0x05B679B0ull;
constexpr uint64_t kRvaApplyCallTransform   = 0x02848A1Eull;
constexpr uint64_t kRvaApplyCallNotifyHUD   = 0x02848CA1ull;
constexpr uint64_t kRvaGetActiveStoryChar   = 0x00BF0840ull;
constexpr uint64_t kRvaStoryCharMgrGlobal   = 0x0A94B7A8ull;

// Verified CStoryCharacter / CStoryCharMgr / TemperamentConfig offsets (1.0.2.1).
constexpr ptrdiff_t kOffStoryCharKey        = -0x0008; // uint32_t SwissTable key (0x01B36CE1 / 0x051CCC34)
constexpr size_t    kOffStoryCharHash       = 0x0004u; // uint32_t charHash (NotifyTemperamentHUD)
constexpr size_t    kOffStoryCharStateHash  = 0x0140u; // uint32_t stateHash
constexpr size_t    kOffStoryCharTempVal    = 0x0144u; // float m_temperamentValue
constexpr size_t    kOffStoryCharTempCond   = 0x0148u; // uint32_t m_temperamentCondition (3 = Irredeemable)
constexpr size_t    kOffStoryMgrTempConfig  = 0x0140u; // TemperamentConfig*

// Exact prologues & callsites verified against game_scarlett_master.exe (1.0.2.1).
constexpr std::array<uint8_t, 16> kSigAddTemperamentEvent = {
    0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54,
    0x56, 0x57, 0x55, 0x53, 0x48, 0x81, 0xEC, 0x98
};
constexpr std::array<uint8_t, 7> kSigAddEventLoadMgr = {
    0x48, 0x8B, 0x05, 0xAC, 0x23, 0x10, 0x08
};
constexpr std::array<uint8_t, 16> kSigTransformEventDelta = {
    0x56, 0x57, 0x48, 0x83, 0xEC, 0x48, 0xC5, 0xF8,
    0x29, 0x74, 0x24, 0x30, 0xB0, 0x01, 0x41, 0xF6
};
constexpr std::array<uint8_t, 16> kSigNotifyTemperamentHUD = {
    0x56, 0x48, 0x83, 0xEC, 0x40, 0x89, 0x54, 0x24,
    0x24, 0x85, 0xD2, 0x74, 0x6D, 0x41, 0x81, 0xF8
};
constexpr std::array<uint8_t, 5> kSigApplyCallTransform = {
    0xE8, 0x8D, 0x02, 0x00, 0x00
};
constexpr std::array<uint8_t, 5> kSigApplyCallNotifyHUD = {
    0xE8, 0x0A, 0xED, 0x31, 0x03
};
constexpr std::array<uint8_t, 12> kSigGetActiveStoryChar = {
    0x48, 0x8B, 0x0D, 0xF1, 0x65, 0xF6, 0x09, 0xE9,
    0xA4, 0xC2, 0x5D, 0x04
};

// Verified 1.0.2.1 native hashes (profiles/natives.1.0.2.1.json & binary ABI verified).
constexpr uint64_t kNatIsLoadingScreenActive    = 0x6F9A64F38E2B40A7ull; // ()->b
constexpr uint64_t kNatIsInitLoadingActive      = 0x24BA3073F323F757ull; // ()->b
constexpr uint64_t kNatGetPauseStateFlags       = 0x720E1FEEB8C2F549ull; // MISC::_GET_PAUSE_STATE_FLAGS ()->u8
constexpr uint64_t kNatIsCutscenePlaying        = 0x5729033625EDA6F2ull; // ANIMSCENE::_IS_CUTSCENE_PLAYING ()->b
constexpr uint64_t kNatIsPlayerSwitchInProgress = 0xAD6886E212DF34E0ull; // ()->b
constexpr uint64_t kNatGetPlayerIndex           = 0x26A8372BB81C7A4Full; // ()->i32
constexpr uint64_t kNatIsPlayerPlaying          = 0x93551A734004CA67ull; // (i32)->b
constexpr uint64_t kNatPlayerPedId              = 0x6471F11FF69D8A77ull; // ()->h
constexpr uint64_t kNatHasMissionInventory      = 0xFDF92E7C584EED5Aull; // ()->b
constexpr uint64_t kNatGetPlayerWantedLevel     = 0xF6740262543ACD06ull; // (h)->i32
constexpr uint64_t kNatGetWantedScore           = 0xB7E09B7422A029FEull; // LAW::GET_WANTED_SCORE (h)->i32
constexpr uint64_t kNatAreWitnessesActive       = 0xD7790B74961E7E88ull; // LAW::ARE_WITNESSES_ACTIVE (h)->b
constexpr uint64_t kNatAreAnyLawPedsAware       = 0xCCDE4ED762A365A5ull; // LAW::_ARE_ANY_LAW_PEDS_AWARE_OF_PED (h)->b
constexpr uint64_t kNatIsLawIncidentActive      = 0xEA75345552BFE39Cull; // LAW::IS_LAW_INCIDENT_ACTIVE (h,i32,b)->b
constexpr uint64_t kNatGetTimeSinceLastSeen     = 0xE206F7AA8E825DD7ull; // LAW::_GET_TIME_SINCE_LAST_SEEN_BY_LAW (h,i32,b)->f32
constexpr uint64_t kNatHasLawLostTrack          = 0x67F550CEA2069617ull; // LAW::_HAS_LAW_LOST_TRACK_OF_PED (h)->b
constexpr uint64_t kNatGetEvasionState          = 0x336FF3B161B9577Aull; // LAW::_GET_EVASION_STATE_FOR_PED (h,i32,b)->i32
constexpr uint64_t kNatGetRecogPedAppearance    = 0x13862361F7FDA81Full; // LAW::_GET_RECOGNITION_STATE_FOR_PED_APPEARANCE (h,i32,b,unused,b,b)->u32
constexpr uint64_t kNatIsPedWearingItemWithTag  = 0x71047516D733B7C2ull; // PED::_IS_PED_WEARING_ITEM_WITH_TAG (h,u32,u32)->b
constexpr uint64_t kNatDoesPedMatchOutfitCond   = 0x96E960A6566F49B5ull; // PED::_DOES_PED_MATCH_OUTFIT_CONDITION (h,u32)->b
constexpr uint64_t kNatAddTemperamentEvent      = 0x708516B9C4A33070ull; // PLAYER::_ADD_STORY_CHARACTER_TEMPERAMENT_EVENT (u32,u32,h)->void
constexpr uint64_t kNatGetTemperamentValue      = 0xDBC5FD94E329B1B7ull; // PLAYER::_GET_STORY_CHARACTER_TEMPERAMENT_VALUE (u32)->f32
constexpr uint64_t kNatGetTemperamentLevel      = 0x6FD083FFCF8D1155ull; // PLAYER::_GET_STORY_CHARACTER_TEMPERAMENT_LEVEL (u32)->i32
constexpr uint64_t kNatGetTemperamentCond       = 0x8E7E5529D775CC9Full; // PLAYER::_GET_STORY_CHARACTER_TEMPERAMENT_CONDITION (u32)->u32
constexpr uint64_t kNatSetTemperamentValue      = 0x4FA3A918D3A62600ull; // PLAYER::_SET_STORY_CHARACTER_TEMPERAMENT_VALUE (u32,f32)->void
constexpr uint64_t kNatIsPedInAnyVehicle        = 0xE2DA35F466854298ull; // (h,b,b,b)->b
constexpr uint64_t kNatGetVehiclePedIsUsing     = 0xE5D157829F6B52FEull; // (h,b)->h
constexpr uint64_t kNatGetDriverOfVehicle       = 0x9C8175D8D69C4A3Eull; // (h)->h
constexpr uint64_t kNatGetEntitySpeed           = 0x5ACC207E04945AEFull; // (h)->f32
constexpr uint64_t kNatHasEntityCollided        = 0x38B06F0020E78AE1ull; // (h)->b
constexpr uint64_t kNatIsPedArmed               = 0xF5C1568E3496F097ull; // (h,i32)->b
constexpr uint64_t kNatIsPedShooting            = 0x32F80E5ECB9E97D7ull; // (h)->b
constexpr uint64_t kNatIsPedInMeleeCombat       = 0xE152AEA6B1DF64D3ull; // (h)->b
constexpr uint64_t kNatGetMostRecentDamager     = 0xE956E86716429496ull; // ENTITY::_GET_ENTITY_MOST_RECENT_DAMAGER (h)->h
constexpr uint64_t kNatHasBeenDamagedRecently   = 0xA82B4234B92EEF97ull; // ENTITY::_HAS_ENTITY_BEEN_DAMAGED_BY_ENTITY_RECENTLY (h,h,i32,f32)->b
constexpr uint64_t kNatGetLastEntityToDamage    = 0x8F9A393434BD93EFull; // ENTITY::GET_LAST_ENTITY_TO_DAMAGE_ENTITY (h)->h (read-only)
constexpr uint64_t kNatGetFreeAimingEntity      = 0xF47CF152597E83EEull; // (i32,h*)->b
constexpr uint64_t kNatGetPlayerTargetEntity    = 0x6637598F5199C222ull; // (i32,h*)->b
constexpr uint64_t kNatDoesEntityExist          = 0xD1F0E9882BD42914ull; // (h)->b
constexpr uint64_t kNatIsEntityAPed             = 0xD225B15A307E896Eull; // (h)->b
constexpr uint64_t kNatIsEntityAnObject         = 0x5C8A0210F5D85AB9ull; // ENTITY::IS_ENTITY_AN_OBJECT (h)->b
constexpr uint64_t kNatIsEntityAVehicle         = 0xA03313B33C26950Bull; // (h)->b
constexpr uint64_t kNatIsEntityDead             = 0x18AFB44582A4E077ull; // (h)->b
constexpr uint64_t kNatGetEntityCoords          = 0x6C660BB25792A0F9ull; // (h,b)->v3
constexpr uint64_t kNatGetEntityAllInVolume     = 0xD0BFF476779E8E5Eull; // (i32,i32,i32)->i32
constexpr uint64_t kNatIsPedAPlayer             = 0x73934974EDACB3CBull; // (h)->b
constexpr uint64_t kNatIsPedHuman               = 0x566D8862467FF9E2ull; // (h)->b
constexpr uint64_t kNatIsPedACop                = 0xCC532654BF7AE433ull; // (h)->b
constexpr uint64_t kNatIsPedDeadOrDying         = 0x7736AFC7CCE82124ull; // (h)->b
constexpr uint64_t kNatIsPedInCombat            = 0x9959D871B7A60E03ull; // (h,u64,u64)->b
constexpr uint64_t kNatIsPedFleeing             = 0xC7E07B7D44331FF4ull; // (h)->b
constexpr uint64_t kNatIsPedIncapacitated       = 0x2BFDD4D201674F42ull; // (h)->b
constexpr uint64_t kNatIsPedCuffed              = 0x436EF97A8B1AA64Cull; // (h)->b
constexpr uint64_t kNatGetRelBetweenPeds        = 0xF1508EDE145A52C5ull; // (h,h)->i32
constexpr uint64_t kNatCreateVolumeByHash       = 0xE5062379AFDFDD05ull; // (u32,v3,v3,v3)->i32
constexpr uint64_t kNatSetVolumeCoords          = 0x9EA3CC21ABE47A89ull; // (i32,v3)->b
constexpr uint64_t kNatDoesVolumeExist          = 0x124CCD5C6D5872F4ull; // (i32)->b
constexpr uint64_t kNatDeleteVolume             = 0xA3B9C5ACBC079810ull; // (i32)->void
constexpr uint64_t kNatCreateItemset            = 0xCCDFF9A55E50E9F7ull; // (b)->i32
constexpr uint64_t kNatIsItemsetValid           = 0xAC10A3892CF89A2Eull; // (i32)->b
constexpr uint64_t kNatClearItemset             = 0xF6411EB9DF5B40F1ull; // (i32)->void
constexpr uint64_t kNatGetItemsetSize           = 0x539FE756AA0D1C8Aull; // (i32)->i32
constexpr uint64_t kNatGetIndexedItemInItemset  = 0xF05489EDD8A5D1D3ull; // (i32,i32)->i32
constexpr uint64_t kNatDestroyItemset           = 0xEFAB646D8ED43960ull; // (i32)->void
constexpr uint64_t kNatGetEntityFromItem        = 0x2B1050F111FB3F50ull; // (i32)->h

constexpr uint32_t kVolSphereHash               = 0xE63A0D71u; // joaat("volSphere")
constexpr int32_t  kEntityTypePed               = 1;
constexpr int32_t  kArmedLethalMask             = 6;           // firearm (4) | projectile (2)
constexpr int32_t  kArmedAnyMask                = 7;           // melee (1) | projectile (2) | firearm (4)
constexpr float    kContextScanRadiusM          = 45.0f;
constexpr uint64_t kActiveTickIntervalMs        = 33u;         // ~30 Hz active gameplay observer cadence
constexpr uint64_t kLoadingTickIntervalMs       = 50u;         // ~20 Hz polling while loading/settling
constexpr uint64_t kPostLoadingSettleMs         = 500u;        // stay off Story Mode load-handoff frame & fade-in
constexpr uint64_t kInitialScanStaggerMs        = 500u;        // stagger first nearby-ped scan past initial post-settle warmup
constexpr uint64_t kPedScanIntervalMs           = 125u;        // ~8 Hz bounded nearby-ped scan
constexpr uint32_t kPedInspectBatchSize         = 8u;          // <= 8 peds/tick (~96 warm natives max, zero hitch)
constexpr uint64_t kAttackerMemoryMs            = 15000u;
constexpr uint64_t kAccidentWindowMs            = 10000u;
constexpr uint64_t kCollisionRecencyMs          = 500u;
constexpr uint64_t kCopKillWindowMs             = 60000u;
constexpr uint64_t kGoodSamaritanProCooldownMs  = 60000u;
constexpr uint64_t kCleanRecoveryTickIntervalMs = 10000u;      // Apply gentle silent cooling every 10s
constexpr float    kHardAccelThresholdMps2      = 4.5f;

using AddTemperamentEventFn  = void(__fastcall*)(void* char_obj, const uint32_t* p_event_hash, const vise::NativeHandle* p_target);
using TransformEventDeltaFn  = float(__fastcall*)(void* char_obj, float raw_delta, uint32_t event_flags, int32_t old_level);
using NotifyTemperamentHudFn = void(__fastcall*)(uint32_t char_hash, int32_t int_delta, uint32_t event_hash);
using GetActiveStoryCharFn   = void*(__fastcall*)();

vise::Host             g_host{};
vise_handle_t          g_hook_add_event{};
vise_handle_t          g_hook_transform{};
vise_handle_t          g_hook_notify_hud{};
vise_handle_t          g_tick_handle{};
vise_handle_t          g_event_sub_handle{};

AddTemperamentEventFn  g_orig_add_event      = nullptr;
TransformEventDeltaFn  g_orig_transform      = nullptr;
NotifyTemperamentHudFn g_orig_notify_hud     = nullptr;
GetActiveStoryCharFn   g_fn_get_active_char  = nullptr;

uint64_t              g_image_base = 0u;
uint64_t              g_image_size = 0u;
std::atomic<uint64_t> g_nat_is_mission_active{0u};
std::atomic<DWORD>    g_script_thread_id{0u};

struct RuntimeConfig {
    std::atomic<bool>     enabled{true};
    std::atomic<bool>     rework_in_missions{false};
    std::atomic<bool>     require_police_knowledge{true};
    std::atomic<bool>     honor_mask_identity{true};
    std::atomic<bool>     suppress_prop_and_petty_events{true};
    std::atomic<float>    petty_max_delta{2.5f};
    std::atomic<uint32_t> witness_confirm_window_ms{15000u};
    std::atomic<uint32_t> witness_clear_grace_ms{3000u};
    std::atomic<uint32_t> masked_pending_ttl_ms{180000u};
    std::atomic<float>    police_known_crime_scale{1.00f};
    std::atomic<float>    witnessed_nonlethal_brawl_scale{0.35f};
    std::atomic<float>    vulnerable_execution_scale{1.25f};
    std::atomic<float>    cop_mayhem_violent_scale{1.35f};
    std::atomic<bool>     self_defense_suppress{true};
    std::atomic<bool>     suppress_minor_accidents{true};
    std::atomic<float>    accidental_bump_max_mps{14.0f};
    std::atomic<uint32_t> accident_max_repeats{1u};
    std::atomic<float>    pro_gain_scale{1.00f};
    std::atomic<float>    clean_record_recovery_per_min{1.50f};
    std::atomic<uint32_t> clean_record_cooldown_sec{180u};
    std::atomic<bool>     enable_good_samaritan_pro{true};
    std::atomic<float>    good_samaritan_pro_delta{2.00f};
    std::atomic<int>      toggle_vk{0};
    std::atomic<bool>     debug_log{false};

    // Init-only immutable list loaded before hooks attach.
    uint32_t                                    petty_ignore_count = 0u;
    std::array<uint32_t, kMaxPettyIgnoreHashes> petty_ignore_hashes{};
};

RuntimeConfig g_cfg{};

ProfileReworkConfig snapshot_config() noexcept
{
    ProfileReworkConfig c{};
    c.enabled                         = g_cfg.enabled.load(std::memory_order_relaxed);
    c.rework_in_missions              = g_cfg.rework_in_missions.load(std::memory_order_relaxed);
    c.require_police_knowledge        = g_cfg.require_police_knowledge.load(std::memory_order_relaxed);
    c.honor_mask_identity             = g_cfg.honor_mask_identity.load(std::memory_order_relaxed);
    c.suppress_prop_and_petty_events  = g_cfg.suppress_prop_and_petty_events.load(std::memory_order_relaxed);
    c.petty_max_delta                 = g_cfg.petty_max_delta.load(std::memory_order_relaxed);
    c.petty_ignore_count              = g_cfg.petty_ignore_count;
    c.petty_ignore_hashes             = g_cfg.petty_ignore_hashes;
    c.witness_confirm_window_ms       = g_cfg.witness_confirm_window_ms.load(std::memory_order_relaxed);
    c.witness_clear_grace_ms          = g_cfg.witness_clear_grace_ms.load(std::memory_order_relaxed);
    c.masked_pending_ttl_ms           = g_cfg.masked_pending_ttl_ms.load(std::memory_order_relaxed);
    c.police_known_crime_scale        = g_cfg.police_known_crime_scale.load(std::memory_order_relaxed);
    c.witnessed_nonlethal_brawl_scale = g_cfg.witnessed_nonlethal_brawl_scale.load(std::memory_order_relaxed);
    c.vulnerable_execution_scale      = g_cfg.vulnerable_execution_scale.load(std::memory_order_relaxed);
    c.cop_mayhem_violent_scale        = g_cfg.cop_mayhem_violent_scale.load(std::memory_order_relaxed);
    c.self_defense_suppress           = g_cfg.self_defense_suppress.load(std::memory_order_relaxed);
    c.suppress_minor_accidents        = g_cfg.suppress_minor_accidents.load(std::memory_order_relaxed);
    c.accidental_bump_max_mps         = g_cfg.accidental_bump_max_mps.load(std::memory_order_relaxed);
    c.accident_max_repeats            = g_cfg.accident_max_repeats.load(std::memory_order_relaxed);
    c.pro_gain_scale                  = g_cfg.pro_gain_scale.load(std::memory_order_relaxed);
    c.clean_record_recovery_per_min   = g_cfg.clean_record_recovery_per_min.load(std::memory_order_relaxed);
    c.clean_record_cooldown_sec       = g_cfg.clean_record_cooldown_sec.load(std::memory_order_relaxed);
    c.enable_good_samaritan_pro       = g_cfg.enable_good_samaritan_pro.load(std::memory_order_relaxed);
    c.good_samaritan_pro_delta        = g_cfg.good_samaritan_pro_delta.load(std::memory_order_relaxed);
    return c;
}

// Lock-free double-buffered 30 Hz WorldContextSnapshot (single writer on script tick, lock-free readers in hooks).
std::array<WorldContextSnapshot, 2> g_ctx_bufs{};
std::atomic<uint32_t>               g_ctx_active{0u};

// Pending-Report & Masked-ID Escrow Queue (guarded by short-lived mutex; NEVER locked across native calls!).
std::mutex  g_escrow_mutex;
EscrowQueue g_escrow_queue{};

// InnocentBystander v1.6.0 state snapshot (short-lived mutex; copied out before native calls).
std::mutex             g_ib_mutex;
BystanderStateSnapshot g_ib_state{};

// Monotonic active-gameplay clock (clamped <=250ms per script tick so Pause Menu / sleep never
// jumps EscrowQueue or CleanRecordRecoveryPerMin timers!). Starts at 1000 so 0 remains "unset".
std::atomic<uint64_t> g_play_time_ms{1000u};
uint64_t              g_last_wall_tick_ms = 0u;

// Shutdown & in-flight quiescing.
std::atomic<bool>     g_shutting_down{false};
std::atomic<uint32_t> g_hook_in_flight{0u};
std::atomic<uint32_t> g_tick_in_flight{0u};
std::atomic<uint32_t> g_event_in_flight{0u};

struct ActiveHookScope {
    ActiveHookScope() noexcept  { g_hook_in_flight.fetch_add(1u, std::memory_order_acq_rel); }
    ~ActiveHookScope() noexcept { g_hook_in_flight.fetch_sub(1u, std::memory_order_release); }
};

struct ActiveTickScope {
    ActiveTickScope() noexcept  { g_tick_in_flight.fetch_add(1u, std::memory_order_acq_rel); }
    ~ActiveTickScope() noexcept { g_tick_in_flight.fetch_sub(1u, std::memory_order_release); }
};

struct ActiveEventScope {
    ActiveEventScope() noexcept  { g_event_in_flight.fetch_add(1u, std::memory_order_acq_rel); }
    ~ActiveEventScope() noexcept { g_event_in_flight.fetch_sub(1u, std::memory_order_release); }
};

// Thread-local handoff from AddTemperamentEvent -> TransformEventDelta -> NotifyTemperamentHUD.
struct TlsEventContext {
    bool             active                         = false;
    uint32_t         event_hash                     = 0u;
    TargetEntityKind target_kind                    = TargetEntityKind::None;
    uint64_t         target_lo                      = 0u;
    uint64_t         target_hi                      = 0u;
    bool             has_live_story_gate            = false;
    bool             live_in_mission                = true;
    bool             live_in_cutscene               = true;
    bool             has_live_target                = false;
    TargetContext    live_target{};
    bool             has_live_law                   = false;
    int32_t          live_wanted_level              = 0;
    int32_t          live_wanted_score              = 0;
    bool             live_witnesses_active          = false;
    bool             live_any_law_aware             = false;
    bool             live_law_incident_active       = false;
    bool             live_law_lost_track            = true;
    int32_t          live_evasion_state             = 0;
    float            live_time_since_last_seen      = 999.0f;
    bool             live_face_concealed            = false;
    bool             live_identity_known            = false;
    bool             has_live_player                = false;
    bool             live_weapon_unarmed            = false;
    bool             live_weapon_nonlethal_or_melee = false;
    bool             live_player_shooting           = false;
    bool             live_player_in_melee           = false;
    bool             has_live_veh                   = false;
    bool             live_veh_collided              = false;
    float            live_veh_speed_mps             = 0.0f;
    bool             has_live_cop_kills             = false;
    uint32_t         live_recent_cop_kills          = 0u;
};

struct TlsHudOverride {
    bool     active       = false;
    uint32_t char_hash    = 0u;
    bool     suppress_hud = false;
};

struct TlsReplayContext {
    bool  active         = false;
    float override_delta = 0.0f;
    bool  suppress_hud   = false;
};

thread_local TlsEventContext  g_tls_event{};
thread_local TlsHudOverride   g_tls_hud{};
thread_local TlsReplayContext g_tls_replay{};
thread_local uint32_t         g_tls_live_query_depth = 0u;

struct TlsEventGuard {
    TlsEventContext prev_event;
    TlsHudOverride  prev_hud;
    explicit TlsEventGuard(const TlsEventContext& next_event) noexcept
        : prev_event(g_tls_event), prev_hud(g_tls_hud)
    {
        g_tls_event = next_event;
        g_tls_hud   = {};
    }
    ~TlsEventGuard() noexcept
    {
        g_tls_event = prev_event;
        g_tls_hud   = prev_hud;
    }
};

struct TlsReplayGuard {
    TlsReplayContext prev;
    TlsHudOverride   prev_hud;
    explicit TlsReplayGuard(const TlsReplayContext& next) noexcept
        : prev(g_tls_replay), prev_hud(g_tls_hud)
    {
        g_tls_replay = next;
        g_tls_hud    = {};
    }
    ~TlsReplayGuard() noexcept
    {
        g_tls_replay = prev;
        g_tls_hud    = prev_hud;
    }
};

struct LiveQueryDepthGuard {
    LiveQueryDepthGuard() noexcept  { ++g_tls_live_query_depth; }
    ~LiveQueryDepthGuard() noexcept { --g_tls_live_query_depth; }
};

// Telemetry counters (atomic, 300s changed-only periodic summary).
std::atomic<uint64_t> g_cnt_sup_petty{0u};
std::atomic<uint64_t> g_cnt_sup_selfdef{0u};
std::atomic<uint64_t> g_cnt_sup_accident{0u};
std::atomic<uint64_t> g_cnt_escrow_wit_in{0u};
std::atomic<uint64_t> g_cnt_escrow_msk_in{0u};
std::atomic<uint64_t> g_cnt_escrow_wit_commit{0u};
std::atomic<uint64_t> g_cnt_escrow_msk_commit{0u};
std::atomic<uint64_t> g_cnt_escrow_wit_drop{0u};
std::atomic<uint64_t> g_cnt_escrow_msk_drop{0u};
std::atomic<uint64_t> g_cnt_direct_commit{0u};
std::atomic<uint64_t> g_cnt_pro_pass{0u};
std::atomic<uint64_t> g_cnt_gs_pro{0u};
std::atomic<uint64_t> g_cnt_clean_rec{0u};
std::atomic<uint64_t> g_cnt_mission_skip{0u};
std::atomic<uint64_t> g_cnt_cutscene_skip{0u};
std::atomic<uint64_t> g_cnt_hud_suppressed{0u};

// Script-thread-only observer state (Rule 4: cleaned on transitions/unload).
struct AttackerEntry {
    uint64_t lo = 0u;
    uint64_t hi = 0u;
    uint64_t seen_ms = 0u;
};

struct ScoreSample {
    uint64_t ts_ms = 0u;
    int32_t  score = 0;
};

uint64_t           g_last_tick_ms            = 0u;
uint64_t           g_next_ped_scan_ms        = 0u;
uint64_t           g_last_summary_ms         = 0u;
uint64_t           g_last_sum_total          = 0u;
bool               g_toggle_was_down         = false;
bool               g_dumped_temp_config      = false;
bool               g_was_loading             = false;
bool               g_loading_reset_done      = false;
uint64_t           g_loading_settle_until_ms = 0u;
bool               g_need_initial_scan_stagger = true;

enum class PedScanStage : uint8_t {
    Query = 0,
    Inspect = 1,
};

vise::NativeHandle g_tracked_ped{};
vise::NativeHandle g_tracked_veh{};
int32_t            g_scan_volume             = -1;
int32_t            g_scan_itemset            = 0;
PedScanStage       g_scan_stage              = PedScanStage::Query;
int32_t            g_scan_itemset_limit      = 0;
int32_t            g_scan_cursor             = 0;

std::array<AttackerEntry, 8>  g_attackers{};
uint32_t                      g_attacker_next = 0u;
std::array<TargetContext, kMaxTrackedTargets> g_cached_targets{};
uint32_t                      g_cached_target_count = 0u;
bool                          g_cached_nearby_cop   = false;
bool                          g_cached_nearby_civ   = false;
std::array<TargetContext, kMaxTrackedTargets> g_staging_targets{};
uint32_t                      g_staging_target_count = 0u;
bool                          g_staging_nearby_cop   = false;
bool                          g_staging_nearby_civ   = false;

std::array<ScoreSample, 8>    g_score_ring{};
uint32_t                      g_score_ring_next = 0u;
uint64_t                      g_last_score_sample_ms = 0u;

std::atomic<uint32_t> g_recent_accident_bumps{0u};
std::atomic<uint64_t> g_last_accident_ms{0u};
std::atomic<uint64_t> g_last_police_crime_ms{0u};
std::atomic<uint64_t> g_last_gs_pro_ms{0u};
std::atomic<bool>     g_incident_face_exposed{false};
std::mutex                   g_gs_mutex;
std::array<AttackerEntry, 8> g_gs_awarded_targets{};
uint32_t                     g_gs_awarded_next = 0u;

uint64_t              g_last_veh_collision_ms = 0u;
bool                  g_tracked_is_driver     = false;
float                 g_prev_veh_speed_mps    = -1.0f;
uint64_t              g_prev_veh_speed_ms     = 0u;
uint32_t              g_recent_cop_kills      = 0u;
uint64_t              g_last_cop_kill_ms      = 0u;
std::array<AttackerEntry, 8> g_counted_dead_cops{};
uint32_t                     g_dead_cop_next = 0u;

uint64_t              g_last_recovery_eval_ms = 0u;
float                 g_hardened_ceiling_val  = -11.0f; // Live 1.0.2.1 level=5 max_val=-11 (refreshed dynamically from TemperamentConfig)
bool                  g_hardened_ceiling_read = false;

uint64_t current_play_time_ms() noexcept
{
    return g_play_time_ms.load(std::memory_order_acquire);
}

BystanderStateSnapshot snapshot_ib_state() noexcept
{
    std::lock_guard<std::mutex> lock(g_ib_mutex);
    return g_ib_state;
}

uint32_t get_active_accident_bumps(uint64_t now_ms) noexcept
{
    const uint64_t last_ms = g_last_accident_ms.load(std::memory_order_acquire);
    if (last_ms == 0u || now_ms < last_ms || (now_ms - last_ms) > kAccidentWindowMs) {
        return 0u;
    }
    return g_recent_accident_bumps.load(std::memory_order_acquire);
}

void record_suppressed_accident(uint64_t now_ms) noexcept
{
    const uint64_t last_ms = g_last_accident_ms.load(std::memory_order_acquire);
    if (last_ms == 0u || now_ms < last_ms || (now_ms - last_ms) > kAccidentWindowMs) {
        g_recent_accident_bumps.store(1u, std::memory_order_release);
    } else {
        g_recent_accident_bumps.fetch_add(1u, std::memory_order_acq_rel);
    }
    g_last_accident_ms.store(now_ms, std::memory_order_release);
}

bool is_gs_target_already_awarded(uint64_t lo, uint64_t hi, uint64_t now_ms) noexcept
{
    if (lo == 0u && hi == 0u) return false;
    std::lock_guard<std::mutex> lock(g_gs_mutex);
    for (const auto& e : g_gs_awarded_targets) {
        if (e.lo == lo && e.hi == hi && e.seen_ms != 0u && now_ms >= e.seen_ms &&
            (now_ms - e.seen_ms) <= kGoodSamaritanProCooldownMs) {
            return true;
        }
    }
    return false;
}

void record_gs_target_awarded(uint64_t lo, uint64_t hi, uint64_t now_ms) noexcept
{
    g_last_gs_pro_ms.store(now_ms, std::memory_order_release);
    if (lo == 0u && hi == 0u) return;
    std::lock_guard<std::mutex> lock(g_gs_mutex);
    auto& slot = g_gs_awarded_targets[g_gs_awarded_next++ % g_gs_awarded_targets.size()];
    slot.lo      = lo;
    slot.hi      = hi;
    slot.seen_ms = now_ms;
}

void clear_escrow_queue() noexcept
{
    std::lock_guard<std::mutex> lock(g_escrow_mutex);
    g_escrow_queue.clear();
}

std::mutex g_log_mutex;
FILE*      g_log_file = nullptr;

// ---- Logging & string helpers -----------------------------------------------------------------

std::wstring get_plugin_directory()
{
    HMODULE self = nullptr;
    if (!GetModuleHandleExW(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(&get_plugin_directory),
            &self) || !self) {
        return L".\\";
    }
    wchar_t path[MAX_PATH] = {};
    const DWORD len = GetModuleFileNameW(self, path, static_cast<DWORD>(std::size(path)));
    if (len == 0 || len >= std::size(path)) return L".\\";
    std::wstring full(path, len);
    const size_t slash = full.find_last_of(L"\\/");
    return (slash == std::wstring::npos) ? L".\\" : full.substr(0, slash + 1);
}

void open_log_file(const std::wstring& path)
{
    std::lock_guard<std::mutex> lock(g_log_mutex);
    if (g_log_file) {
        std::fclose(g_log_file);
        g_log_file = nullptr;
    }
    g_log_file = _wfsopen(path.c_str(), L"w", _SH_DENYNO);
}

void close_log_file()
{
    std::lock_guard<std::mutex> lock(g_log_mutex);
    if (g_log_file) {
        std::fflush(g_log_file);
        std::fclose(g_log_file);
        g_log_file = nullptr;
    }
}

void log_line_buffered(const char* fmt, ...)
{
    char body[512] = {};
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(body, sizeof(body), fmt, ap);
    va_end(ap);

    SYSTEMTIME st{};
    GetLocalTime(&st);
    std::lock_guard<std::mutex> lock(g_log_mutex);
    if (g_log_file) {
        std::fprintf(g_log_file, "%02u:%02u:%02u.%03u %s\n",
                     st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, body);
    }
}

void log_line(vise_log_level_t level, bool mirror_to_host, const char* fmt, ...)
{
    char body[512] = {};
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(body, sizeof(body), fmt, ap);
    va_end(ap);

    SYSTEMTIME st{};
    GetLocalTime(&st);
    {
        std::lock_guard<std::mutex> lock(g_log_mutex);
        if (g_log_file) {
            std::fprintf(g_log_file, "%02u:%02u:%02u.%03u %s\n",
                         st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, body);
            std::fflush(g_log_file);
        }
    }
    if (mirror_to_host && !g_shutting_down.load(std::memory_order_acquire) && g_host.get()) {
        std::string prefixed = "[CriminalProfileRework] ";
        prefixed += body;
        g_host.log(level, prefixed);
    }
}

std::string trim_ascii(std::string_view sv)
{
    size_t b = 0u;
    while (b < sv.size() && std::isspace(static_cast<unsigned char>(sv[b]))) ++b;
    size_t e = sv.size();
    while (e > b && std::isspace(static_cast<unsigned char>(sv[e - 1u]))) --e;
    return std::string(sv.substr(b, e - b));
}

std::string to_upper_ascii(std::string_view sv)
{
    std::string out(sv);
    for (char& c : out) {
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    }
    return out;
}

bool parse_bool(std::string_view val, bool fallback)
{
    const std::string u = to_upper_ascii(trim_ascii(val));
    if (u == "1" || u == "TRUE" || u == "YES" || u == "ON")  return true;
    if (u == "0" || u == "FALSE" || u == "NO" || u == "OFF") return false;
    return fallback;
}

float parse_float_clamped(std::string_view val, float fallback, float lo, float hi)
{
    const std::string s = trim_ascii(val);
    if (s.empty()) return fallback;
    char* end = nullptr;
    const float parsed = std::strtof(s.c_str(), &end);
    if (end == s.c_str() || !std::isfinite(parsed)) return fallback;
    return std::clamp(parsed, lo, hi);
}

uint32_t parse_u32_clamped(std::string_view val, uint32_t fallback, uint32_t lo, uint32_t hi)
{
    const std::string s = trim_ascii(val);
    if (s.empty()) return fallback;
    char* end = nullptr;
    const unsigned long parsed = std::strtoul(s.c_str(), &end, 0);
    if (end == s.c_str()) return fallback;
    return std::clamp<uint32_t>(static_cast<uint32_t>(parsed), lo, hi);
}

void parse_petty_ignore_csv(std::string_view val)
{
    g_cfg.petty_ignore_count = 0u;
    size_t pos = 0u;
    while (pos < val.size() && g_cfg.petty_ignore_count < kMaxPettyIgnoreHashes) {
        const size_t comma = val.find(',', pos);
        const std::string_view part = (comma == std::string_view::npos) ? val.substr(pos) : val.substr(pos, comma - pos);
        const std::string tok = trim_ascii(part);
        if (!tok.empty()) {
            char* end = nullptr;
            const unsigned long h = std::strtoul(tok.c_str(), &end, 0);
            if (end != tok.c_str() && h != 0ul) {
                g_cfg.petty_ignore_hashes[g_cfg.petty_ignore_count++] = static_cast<uint32_t>(h);
            }
        }
        if (comma == std::string_view::npos) break;
        pos = comma + 1u;
    }
}

int parse_vk(std::string_view val, int fallback)
{
    const std::string u = to_upper_ascii(trim_ascii(val));
    if (u.empty()) return fallback;
    if (u == "NONE" || u == "OFF" || u == "0" || u == "DISABLED") return 0;
    if (u == "PAUSE" || u == "VK_PAUSE")           return VK_PAUSE;
    if (u == "SCROLLLOCK" || u == "VK_SCROLL")     return VK_SCROLL;
    if (u == "NUMLOCK" || u == "VK_NUMLOCK")       return VK_NUMLOCK;
    if (u == "END" || u == "VK_END")               return VK_END;
    if (u == "HOME" || u == "VK_HOME")             return VK_HOME;
    if (u == "PAGEUP" || u == "VK_PRIOR")          return VK_PRIOR;
    if (u == "PAGEDOWN" || u == "VK_NEXT")         return VK_NEXT;
    char* end = nullptr;
    const long parsed = std::strtol(u.c_str(), &end, 0);
    if (end != u.c_str() && parsed >= 0 && parsed <= 0xFE) {
        return static_cast<int>(parsed);
    }
    return fallback;
}

// ---- Zero-syscall SEH POD read helpers (runtime safe; zero VirtualQuery on hot paths!) --------

bool is_canonical_user_addr(uint64_t addr) noexcept
{
    return addr >= 0x10000ull && addr <= 0x00007FFFFFFFFFFFull;
}

bool safe_read_u8(const void* ptr, uint8_t* out) noexcept
{
    const uint64_t addr = reinterpret_cast<uint64_t>(ptr);
    if (!is_canonical_user_addr(addr) || !out) return false;
    __try {
        *out = *reinterpret_cast<const uint8_t*>(addr);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool safe_read_u32(const void* ptr, uint32_t* out) noexcept
{
    const uint64_t addr = reinterpret_cast<uint64_t>(ptr);
    if (!is_canonical_user_addr(addr) || !out) return false;
    __try {
        *out = *reinterpret_cast<const uint32_t*>(addr);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool safe_read_i32(const void* ptr, int32_t* out) noexcept
{
    const uint64_t addr = reinterpret_cast<uint64_t>(ptr);
    if (!is_canonical_user_addr(addr) || !out) return false;
    __try {
        *out = *reinterpret_cast<const int32_t*>(addr);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool safe_read_f32(const void* ptr, float* out) noexcept
{
    const uint64_t addr = reinterpret_cast<uint64_t>(ptr);
    if (!is_canonical_user_addr(addr) || !out) return false;
    __try {
        *out = *reinterpret_cast<const float*>(addr);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool safe_read_u64(const void* ptr, uint64_t* out) noexcept
{
    const uint64_t addr = reinterpret_cast<uint64_t>(ptr);
    if (!is_canonical_user_addr(addr) || !out) return false;
    __try {
        *out = *reinterpret_cast<const uint64_t*>(addr);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool safe_read_handle(const vise::NativeHandle* ptr, uint64_t* out_lo, uint64_t* out_hi) noexcept
{
    const uint64_t addr = reinterpret_cast<uint64_t>(ptr);
    if (!is_canonical_user_addr(addr) || !out_lo || !out_hi) return false;
    __try {
        const auto* raw = reinterpret_cast<const uint64_t*>(addr);
        *out_lo = raw[0];
        *out_hi = raw[1];
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void* safe_call_get_active_story_char() noexcept
{
    const auto fn = std::atomic_ref<GetActiveStoryCharFn>(g_fn_get_active_char).load(std::memory_order_acquire);
    if (!fn) return nullptr;
    __try {
        return fn();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

// ---- Init-only memory & signature verification (VISE_PLUGIN_ENTRY ONLY) -----------------------

bool is_readable_range(uint64_t addr, size_t len)
{
    if (addr < 0x10000ull || len == 0u) return false;
    uint64_t cur = addr;
    const uint64_t end = addr + len;
    if (end < cur) return false;
    while (cur < end) {
        MEMORY_BASIC_INFORMATION mbi{};
        if (VirtualQuery(reinterpret_cast<LPCVOID>(cur), &mbi, sizeof(mbi)) != sizeof(mbi)) return false;
        if (mbi.State != MEM_COMMIT) return false;
        const DWORD prot = mbi.Protect;
        if ((prot & (PAGE_GUARD | PAGE_NOACCESS)) != 0u) return false;
        const DWORD base_prot = prot & 0xFFu;
        const bool readable =
            base_prot == PAGE_READONLY || base_prot == PAGE_READWRITE || base_prot == PAGE_WRITECOPY ||
            base_prot == PAGE_EXECUTE_READ || base_prot == PAGE_EXECUTE_READWRITE || base_prot == PAGE_EXECUTE_WRITECOPY;
        if (!readable) return false;
        const uint64_t region_end = reinterpret_cast<uint64_t>(mbi.BaseAddress) + mbi.RegionSize;
        if (region_end <= cur) return false;
        cur = region_end;
    }
    return true;
}

template <size_t N>
bool verify_signature(const char* label, uint64_t rva, const std::array<uint8_t, N>& expected)
{
    if (rva >= g_image_size || (g_image_size - rva) < N) {
        log_line(VISE_LOG_WARN, true, "signature %s (0x%llX) out of image range — staying inert", label, rva);
        return false;
    }
    const uint64_t addr = g_image_base + rva;
    if (!is_readable_range(addr, N)) {
        log_line(VISE_LOG_WARN, true, "signature %s (0x%llX) unreadable — staying inert", label, rva);
        return false;
    }
    if (std::memcmp(reinterpret_cast<const uint8_t*>(addr), expected.data(), N) != 0) {
        log_line(VISE_LOG_WARN, true, "signature mismatch at %s (0x%llX) — staying inert", label, rva);
        return false;
    }
    return true;
}

bool is_game_foreground()
{
    const HWND fg = GetForegroundWindow();
    if (!fg) return false;
    DWORD pid = 0;
    GetWindowThreadProcessId(fg, &pid);
    return pid == GetCurrentProcessId();
}

void load_config(const std::wstring& ini_path)
{
    FILE* f = _wfsopen(ini_path.c_str(), L"r", _SH_DENYNO);
    if (!f) {
        log_line(VISE_LOG_INFO, true,
                 "no CriminalProfileRework.ini found; using v2.0 defaults (enabled=1 police_know=1 mask_id=1 prop_petty=1 missions=0)");
        return;
    }

    char line_buf[512] = {};
    while (std::fgets(line_buf, sizeof(line_buf), f)) {
        std::string_view line(line_buf);
        const size_t comment = line.find_first_of(";#");
        if (comment != std::string_view::npos) line = line.substr(0, comment);
        const std::string t = trim_ascii(line);
        if (t.empty() || t.front() == '[') continue;
        const size_t eq = t.find('=');
        if (eq == std::string::npos) continue;

        const std::string key = to_upper_ascii(trim_ascii(std::string_view(t).substr(0, eq)));
        const std::string val = trim_ascii(std::string_view(t).substr(eq + 1u));

        if (key == "ENABLED") {
            g_cfg.enabled.store(parse_bool(val, true), std::memory_order_relaxed);
        } else if (key == "REWORKINMISSIONS") {
            g_cfg.rework_in_missions.store(parse_bool(val, false), std::memory_order_relaxed);
        } else if (key == "REQUIREPOLICEKNOWLEDGE") {
            g_cfg.require_police_knowledge.store(parse_bool(val, true), std::memory_order_relaxed);
        } else if (key == "HONORMASKIDENTITY") {
            g_cfg.honor_mask_identity.store(parse_bool(val, true), std::memory_order_relaxed);
        } else if (key == "SUPPRESSPROPANDPETTYEVENTS") {
            g_cfg.suppress_prop_and_petty_events.store(parse_bool(val, true), std::memory_order_relaxed);
        } else if (key == "PETTYMAXDELTA") {
            g_cfg.petty_max_delta.store(parse_float_clamped(val, 2.5f, 0.0f, 25.0f), std::memory_order_relaxed);
        } else if (key == "PETTYIGNOREHASHES") {
            parse_petty_ignore_csv(val);
        } else if (key == "WITNESSCONFIRMWINDOWMS") {
            g_cfg.witness_confirm_window_ms.store(parse_u32_clamped(val, 15000u, 1000u, 120000u), std::memory_order_relaxed);
        } else if (key == "WITNESSCLEARGRACEMS") {
            g_cfg.witness_clear_grace_ms.store(parse_u32_clamped(val, 3000u, 500u, 30000u), std::memory_order_relaxed);
        } else if (key == "MASKEDPENDINGTTLMS") {
            g_cfg.masked_pending_ttl_ms.store(parse_u32_clamped(val, 180000u, 5000u, 600000u), std::memory_order_relaxed);
        } else if (key == "POLICEKNOWNCRIMESCALE") {
            g_cfg.police_known_crime_scale.store(parse_float_clamped(val, 1.00f, kMinScale, kMaxPenaltyScale), std::memory_order_relaxed);
        } else if (key == "WITNESSEDNONLETHALBRAWLSCALE") {
            g_cfg.witnessed_nonlethal_brawl_scale.store(parse_float_clamped(val, 0.35f, kMinScale, 1.0f), std::memory_order_relaxed);
        } else if (key == "VULNERABLEEXECUTIONSCALE") {
            g_cfg.vulnerable_execution_scale.store(parse_float_clamped(val, 1.25f, 0.50f, kMaxPenaltyScale), std::memory_order_relaxed);
        } else if (key == "COPMAYHEMVIOLENTSCALE") {
            g_cfg.cop_mayhem_violent_scale.store(parse_float_clamped(val, 1.35f, 0.50f, kMaxPenaltyScale), std::memory_order_relaxed);
        } else if (key == "SELFDEFENSESUPPRESS") {
            g_cfg.self_defense_suppress.store(parse_bool(val, true), std::memory_order_relaxed);
        } else if (key == "SUPPRESSMINORACCIDENTS") {
            g_cfg.suppress_minor_accidents.store(parse_bool(val, true), std::memory_order_relaxed);
        } else if (key == "ACCIDENTALBUMPMAXMPS" || key == "ACCIDENTMAXSPEEDMPS") {
            g_cfg.accidental_bump_max_mps.store(parse_float_clamped(val, 14.0f, 0.0f, 40.0f), std::memory_order_relaxed);
        } else if (key == "ACCIDENTMAXREPEATS") {
            g_cfg.accident_max_repeats.store(parse_u32_clamped(val, 1u, 0u, 5u), std::memory_order_relaxed);
        } else if (key == "PROGAINSCALE") {
            g_cfg.pro_gain_scale.store(parse_float_clamped(val, 1.00f, kMinScale, kMaxProGainScale), std::memory_order_relaxed);
        } else if (key == "CLEANRECORDRECOVERYPERMIN") {
            g_cfg.clean_record_recovery_per_min.store(parse_float_clamped(val, 1.50f, 0.0f, 20.0f), std::memory_order_relaxed);
        } else if (key == "CLEANRECORDCOOLDOWNSEC") {
            g_cfg.clean_record_cooldown_sec.store(parse_u32_clamped(val, 180u, 0u, 3600u), std::memory_order_relaxed);
        } else if (key == "ENABLEGOODSAMARITANPRO") {
            g_cfg.enable_good_samaritan_pro.store(parse_bool(val, true), std::memory_order_relaxed);
        } else if (key == "GOODSAMARITANPRODELTA") {
            g_cfg.good_samaritan_pro_delta.store(parse_float_clamped(val, 2.00f, 0.0f, kMaxGoodSamaritanDelta), std::memory_order_relaxed);
        } else if (key == "TOGGLEKEY") {
            g_cfg.toggle_vk.store(parse_vk(val, 0), std::memory_order_relaxed);
        } else if (key == "DEBUGLOG") {
            g_cfg.debug_log.store(parse_bool(val, false), std::memory_order_relaxed);
        }
    }
    std::fclose(f);

    log_line(VISE_LOG_INFO, true,
             "config loaded: enabled=%d missions=%d police_know=%d mask_id=%d prop_petty=%d(max=%.1f,ign=%u) wit_ms=%u/%u msk_ttl=%u crime=%.2f brawl=%.2f sd=%d acc=%.1f pro=%.2f cool=%.2f/%us gs_pro=%d toggle=0x%02X debug=%d",
             g_cfg.enabled.load() ? 1 : 0,
             g_cfg.rework_in_missions.load() ? 1 : 0,
             g_cfg.require_police_knowledge.load() ? 1 : 0,
             g_cfg.honor_mask_identity.load() ? 1 : 0,
             g_cfg.suppress_prop_and_petty_events.load() ? 1 : 0,
             g_cfg.petty_max_delta.load(),
             static_cast<unsigned>(g_cfg.petty_ignore_count),
             static_cast<unsigned>(g_cfg.witness_confirm_window_ms.load()),
             static_cast<unsigned>(g_cfg.witness_clear_grace_ms.load()),
             static_cast<unsigned>(g_cfg.masked_pending_ttl_ms.load()),
             g_cfg.police_known_crime_scale.load(),
             g_cfg.witnessed_nonlethal_brawl_scale.load(),
             g_cfg.self_defense_suppress.load() ? 1 : 0,
             g_cfg.accidental_bump_max_mps.load(),
             g_cfg.pro_gain_scale.load(),
             g_cfg.clean_record_recovery_per_min.load(),
             static_cast<unsigned>(g_cfg.clean_record_cooldown_sec.load()),
             g_cfg.enable_good_samaritan_pro.load() ? 1 : 0,
             g_cfg.toggle_vk.load(),
             g_cfg.debug_log.load() ? 1 : 0);
}

// ---- Native invocation helpers (script thread ONLY) -------------------------------------------

bool handle_is_valid(const vise::NativeHandle& h) noexcept
{
    return h.valid();
}

void split_handle(const vise::NativeHandle& h, uint64_t& lo, uint64_t& hi) noexcept
{
    lo = h.lo;
    hi = h.hi;
}

bool handles_equal(const vise::NativeHandle& a, const vise::NativeHandle& b) noexcept
{
    return a == b;
}

bool invoke_bool_0(uint64_t hash, bool fallback)
{
    if (hash == 0u) return fallback;
    vise::NativeCall nc{};
    if (g_host.invoke_native(hash, nc) != VISE_OK) return fallback;
    return nc.return_bool();
}

bool invoke_bool_i32(uint64_t hash, int32_t a0, bool fallback)
{
    vise::NativeCall nc{};
    nc.push_i32(a0);
    if (g_host.invoke_native(hash, nc) != VISE_OK) return fallback;
    return nc.return_bool();
}

bool try_invoke_bool_h(uint64_t hash, const vise::NativeHandle& h, bool& out)
{
    if (!handle_is_valid(h)) return false;
    vise::NativeCall nc{};
    nc.push_handle(h);
    if (g_host.invoke_native(hash, nc) != VISE_OK) return false;
    out = nc.return_bool();
    return true;
}

bool try_invoke_bool_h_i32(uint64_t hash, const vise::NativeHandle& h, int32_t a1, bool& out)
{
    if (!handle_is_valid(h)) return false;
    vise::NativeCall nc{};
    nc.push_handle(h);
    nc.push_i32(a1);
    if (g_host.invoke_native(hash, nc) != VISE_OK) return false;
    out = nc.return_bool();
    return true;
}

bool try_invoke_f32_h(uint64_t hash, const vise::NativeHandle& h, float& out)
{
    if (!handle_is_valid(h)) return false;
    vise::NativeCall nc{};
    nc.push_handle(h);
    if (g_host.invoke_native(hash, nc) != VISE_OK) return false;
    const float v = nc.return_f32();
    if (!std::isfinite(v)) return false;
    out = v;
    return true;
}

bool invoke_bool_h(uint64_t hash, const vise::NativeHandle& h, bool fallback)
{
    bool out = fallback;
    return try_invoke_bool_h(hash, h, out) ? out : fallback;
}

bool invoke_bool_h_i32(uint64_t hash, const vise::NativeHandle& h, int32_t a1, bool fallback)
{
    bool out = fallback;
    return try_invoke_bool_h_i32(hash, h, a1, out) ? out : fallback;
}

int32_t invoke_i32_0(uint64_t hash, int32_t fallback)
{
    vise::NativeCall nc{};
    if (g_host.invoke_native(hash, nc) != VISE_OK) return fallback;
    return nc.return_i32();
}

int32_t invoke_i32_h(uint64_t hash, const vise::NativeHandle& h, int32_t fallback)
{
    if (!handle_is_valid(h)) return fallback;
    vise::NativeCall nc{};
    nc.push_handle(h);
    if (g_host.invoke_native(hash, nc) != VISE_OK) return fallback;
    return nc.return_i32();
}

float invoke_f32_h(uint64_t hash, const vise::NativeHandle& h, float fallback)
{
    if (!handle_is_valid(h)) return fallback;
    vise::NativeCall nc{};
    nc.push_handle(h);
    if (g_host.invoke_native(hash, nc) != VISE_OK) return fallback;
    const float v = nc.return_f32();
    return std::isfinite(v) ? v : fallback;
}

vise::NativeHandle invoke_handle_0(uint64_t hash)
{
    vise::NativeHandle h{};
    vise::NativeCall nc{};
    if (g_host.invoke_native(hash, nc) == VISE_OK) {
        h = nc.return_handle();
    }
    return h;
}

vise::NativeHandle invoke_handle_h(uint64_t hash, const vise::NativeHandle& a0)
{
    vise::NativeHandle h{};
    if (!handle_is_valid(a0)) return h;
    vise::NativeCall nc{};
    nc.push_handle(a0);
    if (g_host.invoke_native(hash, nc) == VISE_OK) {
        h = nc.return_handle();
    }
    return h;
}

bool get_entity_coords(const vise::NativeHandle& h, vise::Vec3& out)
{
    if (!handle_is_valid(h)) return false;
    vise::NativeCall nc{};
    nc.push_handle(h);
    nc.push_bool(true);
    if (g_host.invoke_native(kNatGetEntityCoords, nc) != VISE_OK) return false;
    out = nc.return_vec3();
    return std::isfinite(out.x) && std::isfinite(out.y) && std::isfinite(out.z);
}

bool is_ped_in_any_vehicle(const vise::NativeHandle& ped)
{
    vise::NativeCall nc{};
    nc.push_handle(ped);
    nc.push_bool(false);
    nc.push_bool(false);
    nc.push_bool(false);
    if (g_host.invoke_native(kNatIsPedInAnyVehicle, nc) != VISE_OK) return false;
    return nc.return_bool();
}

vise::NativeHandle get_vehicle_ped_is_using(const vise::NativeHandle& ped)
{
    vise::NativeHandle h{};
    vise::NativeCall nc{};
    nc.push_handle(ped);
    nc.push_bool(false);
    if (g_host.invoke_native(kNatGetVehiclePedIsUsing, nc) == VISE_OK) {
        h = nc.return_handle();
    }
    return h;
}

bool is_ped_in_combat(const vise::NativeHandle& ped)
{
    vise::NativeCall nc{};
    nc.push_handle(ped);
    nc.push_u64(0u);
    nc.push_u64(0u);
    if (g_host.invoke_native(kNatIsPedInCombat, nc) != VISE_OK) return false;
    return nc.return_bool();
}

int32_t get_rel_between_peds(const vise::NativeHandle& a, const vise::NativeHandle& b)
{
    if (!handle_is_valid(a) || !handle_is_valid(b)) return 0;
    vise::NativeCall nc{};
    nc.push_handle(a);
    nc.push_handle(b);
    if (g_host.invoke_native(kNatGetRelBetweenPeds, nc) != VISE_OK) return 0;
    return nc.return_i32();
}

bool has_entity_been_damaged_recently(const vise::NativeHandle& victim,
                                      const vise::NativeHandle& attacker,
                                      int32_t window_ms)
{
    if (!handle_is_valid(victim) || !handle_is_valid(attacker)) return false;
    vise::NativeCall nc{};
    nc.push_handle(victim);
    nc.push_handle(attacker);
    nc.push_i32(window_ms);
    nc.push_f32(0.0f);
    if (g_host.invoke_native(kNatHasBeenDamagedRecently, nc) != VISE_OK) return false;
    return nc.return_bool();
}

// ---- Binary-verified Law, Mask & Recognition native wrappers (script thread ONLY) -------------

bool query_is_law_incident_active(const vise::NativeHandle& ped)
{
    if (!handle_is_valid(ped)) return false;
    vise::NativeCall nc{};
    nc.push_handle(ped);
    nc.push_i32(0);     // 0 auto-resolves current jurisdiction ([lawData+0xCC00])
    nc.push_bool(false);
    if (g_host.invoke_native(kNatIsLawIncidentActive, nc) != VISE_OK) return false;
    return nc.return_bool();
}

float query_time_since_last_seen_by_law(const vise::NativeHandle& ped)
{
    if (!handle_is_valid(ped)) return 999.0f;
    vise::NativeCall nc{};
    nc.push_handle(ped);
    nc.push_i32(0);     // 0 auto-resolves current jurisdiction
    nc.push_bool(false);
    if (g_host.invoke_native(kNatGetTimeSinceLastSeen, nc) != VISE_OK) return 999.0f;
    const float t = nc.return_f32();
    return std::isfinite(t) ? t : 999.0f;
}

int32_t query_evasion_state_for_ped(const vise::NativeHandle& ped)
{
    if (!handle_is_valid(ped)) return 0;
    vise::NativeCall nc{};
    nc.push_handle(ped);
    nc.push_i32(0);
    nc.push_bool(false);
    if (g_host.invoke_native(kNatGetEvasionState, nc) != VISE_OK) return 0;
    return nc.return_i32();
}

// Binary-verified 0x03E8C1C0 -> 0x027AA550 -> 0x027A8B60: checks equipped CPedWearer items for
// tag category joaat("pedappearance") (0x002F77D9) + tag joaat("face_concealed") (0x9C5D9C90),
// with outfit-condition fallback (0x03E83DB0) for full-outfit mask conditions.
bool query_ped_face_concealed(const vise::NativeHandle& ped)
{
    if (!handle_is_valid(ped)) return false;
    {
        vise::NativeCall nc{};
        nc.push_handle(ped);
        nc.push_u32(kTagCatPedAppearance); // 0x002F77D9 joaat("pedappearance")
        nc.push_u32(kOutfitFaceConcealed); // 0x9C5D9C90 joaat("face_concealed")
        if (g_host.invoke_native(kNatIsPedWearingItemWithTag, nc) == VISE_OK && nc.return_bool()) {
            return true;
        }
    }
    vise::NativeCall nc{};
    nc.push_handle(ped);
    nc.push_u32(kOutfitFaceConcealed);
    if (g_host.invoke_native(kNatDoesPedMatchOutfitCond, nc) != VISE_OK) return false;
    return nc.return_bool();
}

// Binary-verified thunk 0x03E871C0 -> 0x03EB0310 -> 0x00081A30 -> 0x02DC4350 -> 0x00746F50:
//   [+0x00..+0x08] ped, [+0x10] faction, [+0x18] b1, [+0x20] UNUSED, [+0x28] b2, [+0x30] b3.
// Unlike _IDENTITY (0x03014350, which only scores shirt/pants clothing slots and ignores mask
// flags), _APPEARANCE (0x00746F50) checks face/head (+0x00/+0x04) and [desc+0x31] (face_concealed),
// returning 3 iff recognition score >= 0.5f, else 1.
bool query_ped_face_recognized(const vise::NativeHandle& ped)
{
    if (!handle_is_valid(ped)) return false;
    vise::NativeCall nc{};
    nc.push_handle(ped); // args[0..1] (+0x00..+0x08)
    nc.push_i32(0);      // args[2]    (+0x10) faction (0 -> auto-resolve [lawData+0xCC00])
    nc.push_bool(true);  // args[3]    (+0x18) b1 = faction recognition
    nc.push_bool(false); // args[4]    (+0x20) unused ABI slot skipped by 0x03E871C0
    nc.push_bool(true);  // args[5]    (+0x28) b2 = active incident / vehicle recognition
    nc.push_bool(false); // args[6]    (+0x30) b3 = include pending
    if (g_host.invoke_native(kNatGetRecogPedAppearance, nc) != VISE_OK) return false;
    return nc.return_u32() == kRecognitionKnown;
}

bool query_temperament_state(uint32_t char_key, float& out_val, int32_t& out_level, uint32_t& out_cond)
{
    if (char_key == 0u) return false;
    vise::NativeCall nc_v{};
    nc_v.push_u32(char_key);
    if (g_host.invoke_native(kNatGetTemperamentValue, nc_v) != VISE_OK) return false;
    const float v = nc_v.return_f32();
    if (!std::isfinite(v)) return false;

    vise::NativeCall nc_l{};
    nc_l.push_u32(char_key);
    if (g_host.invoke_native(kNatGetTemperamentLevel, nc_l) != VISE_OK) return false;

    vise::NativeCall nc_c{};
    nc_c.push_u32(char_key);
    if (g_host.invoke_native(kNatGetTemperamentCond, nc_c) != VISE_OK) return false;

    out_val   = v;
    out_level = nc_l.return_i32();
    out_cond  = nc_c.return_u32();
    return true;
}

void set_temperament_value(uint32_t char_key, float new_val)
{
    if (char_key == 0u || !std::isfinite(new_val)) return;
    vise::NativeCall nc{};
    nc.push_u32(char_key);
    nc.push_f32(new_val);
    (void)g_host.invoke_native(kNatSetTemperamentValue, nc);
}

// ---- Live TemperamentConfig ([g_StoryCharMgr+0x140]) Reader & DebugLog=1 Table Dump -----------
// Uses zero-syscall SEH POD reads ONLY (zero VirtualQuery!).

bool read_temperament_config_and_optional_dump(bool log_full_table)
{
    if (g_image_base == 0u) return false;
    uint64_t mgr_addr = 0u;
    if (!safe_read_u64(reinterpret_cast<const void*>(g_image_base + kRvaStoryCharMgrGlobal), &mgr_addr) ||
        !is_canonical_user_addr(mgr_addr)) {
        return false;
    }
    uint64_t cfg_addr = 0u;
    if (!safe_read_u64(reinterpret_cast<const void*>(mgr_addr + kOffStoryMgrTempConfig), &cfg_addr) ||
        !is_canonical_user_addr(cfg_addr)) {
        return false;
    }

    float min_val = -100.0f;
    float max_val = 100.0f;
    (void)safe_read_f32(reinterpret_cast<const void*>(cfg_addr + 0x20u), &min_val);
    (void)safe_read_f32(reinterpret_cast<const void*>(cfg_addr + 0x24u), &max_val);

    // Read level threshold SwissTable at [cfg+0x28] (group_count) / [cfg+0x30] (groups*, stride 0x90).
    uint32_t thresh_groups = 0u;
    uint64_t thresh_ptr = 0u;
    (void)safe_read_u32(reinterpret_cast<const void*>(cfg_addr + 0x28u), &thresh_groups);
    (void)safe_read_u64(reinterpret_cast<const void*>(cfg_addr + 0x30u), &thresh_ptr);

    int32_t lvl5_thresh = 0;
    bool    have_lvl5   = false;

    if (thresh_groups > 0u && thresh_groups <= 16u && is_canonical_user_addr(thresh_ptr)) {
        for (uint32_t g = 0u; g < thresh_groups; ++g) {
            const uint64_t grp = thresh_ptr + static_cast<uint64_t>(g) * 0x90ull;
            for (uint32_t s = 0u; s < 16u; ++s) {
                uint8_t ctrl = 0x80u;
                if (!safe_read_u8(reinterpret_cast<const void*>(grp + s), &ctrl)) continue;
                if ((ctrl & 0x80u) != 0u) continue;
                int32_t lvl = 0;
                int32_t thr = 0;
                const uint64_t slot = grp + 0x10ull + static_cast<uint64_t>(s) * 8ull;
                if (safe_read_i32(reinterpret_cast<const void*>(slot), &lvl) &&
                    safe_read_i32(reinterpret_cast<const void*>(slot + 4ull), &thr)) {
                    if (lvl == 5) { lvl5_thresh = thr; have_lvl5 = true; }
                    if (log_full_table) {
                        log_line_buffered("TemperamentConfig threshold: level=%d max_val=%d", lvl, thr);
                    }
                }
            }
        }
    }

    // Binary-verified TempValueToLevel (0x051CCC70) + live 1.0.2.1 TemperamentConfig:
    //   level=2 max_val=-71, level=4 max_val=-41, level=5 (Hardened) max_val=-11, level=7 (Pro) > -11.
    // Strictly cap passive clean-record cooling at min(-0.01f, level_5_max_val) so it NEVER enters Level 7.
    g_hardened_ceiling_val = have_lvl5 ? std::min<float>(-0.01f, static_cast<float>(lvl5_thresh)) : -11.0f;
    g_hardened_ceiling_read = true;

    if (!log_full_table) return true;

    void* active_char = safe_call_get_active_story_char();
    uint32_t ch_key = 0u, ch_hash = 0u, ch_state = 0u, ch_cond = 0u;
    float ch_val = 0.0f;
    if (active_char) {
        const auto* base = reinterpret_cast<const uint8_t*>(active_char);
        (void)safe_read_u32(base + kOffStoryCharKey, &ch_key);
        (void)safe_read_u32(base + kOffStoryCharHash, &ch_hash);
        (void)safe_read_u32(base + kOffStoryCharStateHash, &ch_state);
        (void)safe_read_f32(base + kOffStoryCharTempVal, &ch_val);
        (void)safe_read_u32(base + kOffStoryCharTempCond, &ch_cond);
    }

    uint32_t outer_groups = 0u;
    uint64_t outer_ptr    = 0u;
    (void)safe_read_u32(reinterpret_cast<const void*>(cfg_addr), &outer_groups);
    (void)safe_read_u64(reinterpret_cast<const void*>(cfg_addr + 8ull), &outer_ptr);

    log_line(VISE_LOG_INFO, false,
             "TemperamentConfig dump start: cfg=0x%llX min=%.2f max=%.2f outer_groups=%u hardened_ceil=%.2f active_char(key=0x%08X hash=0x%08X state=0x%08X val=%.3f cond=%u)",
             static_cast<unsigned long long>(cfg_addr),
             min_val, max_val, static_cast<unsigned>(outer_groups), g_hardened_ceiling_val,
             ch_key, ch_hash, ch_state, ch_val, ch_cond);

    uint32_t total_events = 0u;
    if (outer_groups > 0u && outer_groups <= 64u && is_canonical_user_addr(outer_ptr)) {
        for (uint32_t og = 0u; og < outer_groups; ++og) {
            const uint64_t ogrp = outer_ptr + static_cast<uint64_t>(og) * 0x190ull;
            for (uint32_t os = 0u; os < 16u; ++os) {
                uint8_t octrl = 0x80u;
                if (!safe_read_u8(reinterpret_cast<const void*>(ogrp + os), &octrl)) continue;
                if ((octrl & 0x80u) != 0u) continue;
                const uint64_t oslot = ogrp + 0x10ull + static_cast<uint64_t>(os) * 24ull;
                uint32_t state_hash   = 0u;
                uint32_t inner_groups = 0u;
                uint64_t inner_ptr    = 0u;
                if (!safe_read_u32(reinterpret_cast<const void*>(oslot), &state_hash) ||
                    !safe_read_u32(reinterpret_cast<const void*>(oslot + 8ull), &inner_groups) ||
                    !safe_read_u64(reinterpret_cast<const void*>(oslot + 16ull), &inner_ptr)) {
                    continue;
                }
                if (inner_groups == 0u || inner_groups > 256u || !is_canonical_user_addr(inner_ptr)) continue;

                for (uint32_t ig = 0u; ig < inner_groups; ++ig) {
                    const uint64_t igrp = inner_ptr + static_cast<uint64_t>(ig) * 0x1D0ull;
                    for (uint32_t is = 0u; is < 16u; ++is) {
                        uint8_t ictrl = 0x80u;
                        if (!safe_read_u8(reinterpret_cast<const void*>(igrp + is), &ictrl)) continue;
                        if ((ictrl & 0x80u) != 0u) continue;
                        const uint64_t islot = igrp + 0x10ull + static_cast<uint64_t>(is) * 28ull;
                        uint32_t ev_hash = 0u, cat_hash = 0u, ev_flags = 0u;
                        float    delta   = 0.0f;
                        int32_t  lvl_up  = 0, lvl_dn = 0;
                        uint8_t  en_def  = 0u;
                        if (!safe_read_u32(reinterpret_cast<const void*>(islot + 0x00ull), &ev_hash) ||
                            !safe_read_f32(reinterpret_cast<const void*>(islot + 0x04ull), &delta) ||
                            !safe_read_i32(reinterpret_cast<const void*>(islot + 0x08ull), &lvl_up) ||
                            !safe_read_i32(reinterpret_cast<const void*>(islot + 0x0Cull), &lvl_dn) ||
                            !safe_read_u32(reinterpret_cast<const void*>(islot + 0x10ull), &cat_hash) ||
                            !safe_read_u32(reinterpret_cast<const void*>(islot + 0x14ull), &ev_flags) ||
                            !safe_read_u8 (reinterpret_cast<const void*>(islot + 0x18ull), &en_def)) {
                            continue;
                        }
                        ++total_events;
                        log_line_buffered(
                            "TempEvent state=0x%08X hash=0x%08X delta=%.3f up=%d dn=%d cat=0x%08X flags=0x%08X dis=%u",
                            state_hash, ev_hash, delta, lvl_up, lvl_dn, cat_hash, ev_flags, static_cast<unsigned>(en_def));
                    }
                }
            }
        }
    }
    log_line(VISE_LOG_INFO, false, "TemperamentConfig dump complete: total_events=%u", static_cast<unsigned>(total_events));
    return true;
}

// ---- Scan resource & state hygiene (Rule 4) ---------------------------------------------------

void destroy_scan_resources()
{
    if (g_scan_itemset != 0 && g_scan_itemset != -1) {
        vise::NativeCall nc_valid{};
        nc_valid.push_i32(g_scan_itemset);
        if (g_host.invoke_native(kNatIsItemsetValid, nc_valid) == VISE_OK && nc_valid.return_bool()) {
            vise::NativeCall nc_clr{};
            nc_clr.push_i32(g_scan_itemset);
            (void)g_host.invoke_native(kNatClearItemset, nc_clr);
            vise::NativeCall nc_dst{};
            nc_dst.push_i32(g_scan_itemset);
            (void)g_host.invoke_native(kNatDestroyItemset, nc_dst);
        }
        g_scan_itemset = 0;
    }
    if (g_scan_volume != -1 && g_scan_volume != 0) {
        vise::NativeCall nc_ex{};
        nc_ex.push_i32(g_scan_volume);
        if (g_host.invoke_native(kNatDoesVolumeExist, nc_ex) == VISE_OK && nc_ex.return_bool()) {
            vise::NativeCall nc_del{};
            nc_del.push_i32(g_scan_volume);
            (void)g_host.invoke_native(kNatDeleteVolume, nc_del);
        }
        g_scan_volume = -1;
    }
}

bool ensure_scan_resources(const vise::Vec3& pos)
{
    if (g_scan_volume != -1 && g_scan_volume != 0) {
        if (!invoke_bool_i32(kNatDoesVolumeExist, g_scan_volume, false)) {
            g_scan_volume = -1;
        }
    }

    if (g_scan_volume == -1 || g_scan_volume == 0) {
        vise::NativeCall nc{};
        nc.push_u32(kVolSphereHash);
        nc.push_vec3(pos);
        nc.push_vec3(vise::Vec3{0.0f, 0.0f, 0.0f});
        nc.push_vec3(vise::Vec3{kContextScanRadiusM, kContextScanRadiusM, kContextScanRadiusM});
        if (g_host.invoke_native(kNatCreateVolumeByHash, nc) == VISE_OK) {
            const int32_t v = nc.return_i32();
            if (v != -1 && v != 0) g_scan_volume = v;
        }
    } else {
        vise::NativeCall nc{};
        nc.push_i32(g_scan_volume);
        nc.push_vec3(pos);
        (void)g_host.invoke_native(kNatSetVolumeCoords, nc);
    }

    if (g_scan_itemset != 0 && g_scan_itemset != -1) {
        if (!invoke_bool_i32(kNatIsItemsetValid, g_scan_itemset, false)) {
            g_scan_itemset = 0;
        }
    }

    if (g_scan_itemset == 0 || g_scan_itemset == -1) {
        vise::NativeCall nc{};
        nc.push_bool(true);
        if (g_host.invoke_native(kNatCreateItemset, nc) == VISE_OK) {
            const int32_t s = nc.return_i32();
            if (s != 0 && s != -1) g_scan_itemset = s;
        }
    }

    if (g_scan_volume == -1 || g_scan_volume == 0 || g_scan_itemset == 0 || g_scan_itemset == -1) {
        destroy_scan_resources();
        return false;
    }
    return true;
}

void abort_pending_ped_scan(bool allow_natives)
{
    if (allow_natives && g_scan_stage == PedScanStage::Inspect &&
        g_scan_itemset != 0 && g_scan_itemset != -1 &&
        invoke_bool_i32(kNatIsItemsetValid, g_scan_itemset, false)) {
        vise::NativeCall nc{};
        nc.push_i32(g_scan_itemset);
        (void)g_host.invoke_native(kNatClearItemset, nc);
    }
    g_scan_stage           = PedScanStage::Query;
    g_scan_itemset_limit   = 0;
    g_scan_cursor          = 0;
    g_staging_target_count = 0u;
    g_staging_nearby_cop   = false;
    g_staging_nearby_civ   = false;
}

void reset_observer_state(bool allow_natives)
{
    clear_escrow_queue();
    abort_pending_ped_scan(allow_natives);
    if (allow_natives) {
        destroy_scan_resources();
    } else {
        g_scan_volume  = -1;
        g_scan_itemset = 0;
    }
    g_tracked_ped               = {};
    g_tracked_veh               = {};
    g_tracked_is_driver         = false;
    g_attackers.fill({});
    g_attacker_next             = 0u;
    g_cached_target_count       = 0u;
    g_cached_nearby_cop         = false;
    g_cached_nearby_civ         = false;
    g_next_ped_scan_ms          = 0u;
    g_need_initial_scan_stagger = true;
    g_score_ring.fill({});
    g_score_ring_next     = 0u;
    g_last_score_sample_ms = 0u;
    g_recent_accident_bumps.store(0u, std::memory_order_release);
    g_last_accident_ms.store(0u, std::memory_order_release);
    g_last_police_crime_ms.store(0u, std::memory_order_release);
    g_last_gs_pro_ms.store(0u, std::memory_order_release);
    g_incident_face_exposed.store(false, std::memory_order_release);
    g_last_veh_collision_ms = 0u;
    g_prev_veh_speed_mps    = -1.0f;
    g_prev_veh_speed_ms     = 0u;
    g_recent_cop_kills      = 0u;
    g_last_cop_kill_ms      = 0u;
    g_counted_dead_cops.fill({});
    g_dead_cop_next         = 0u;
    {
        std::lock_guard<std::mutex> lock(g_gs_mutex);
        g_gs_awarded_targets.fill({});
        g_gs_awarded_next = 0u;
    }
    g_last_recovery_eval_ms = 0u;
    {
        std::lock_guard<std::mutex> lock(g_ib_mutex);
        g_ib_state = {};
    }
}

void publish_world_snapshot(const WorldContextSnapshot& snap) noexcept
{
    const uint32_t cur  = g_ctx_active.load(std::memory_order_relaxed);
    const uint32_t next = 1u - cur;
    g_ctx_bufs[next] = snap;
    g_ctx_active.store(next, std::memory_order_release);
}

void publish_not_ready_snapshot() noexcept
{
    WorldContextSnapshot empty{};
    empty.world_ready = false;
    empty.in_mission  = true;
    empty.in_cutscene = true;
    publish_world_snapshot(empty);
}

void record_attacker(uint64_t lo, uint64_t hi, uint64_t now_ms) noexcept
{
    if (lo == 0u && hi == 0u) return;
    for (auto& e : g_attackers) {
        if (e.lo == lo && e.hi == hi) {
            e.seen_ms = now_ms;
            return;
        }
    }
    auto& slot = g_attackers[g_attacker_next++ % g_attackers.size()];
    slot.lo = lo;
    slot.hi = hi;
    slot.seen_ms = now_ms;
}

bool is_recent_attacker_handle(uint64_t lo, uint64_t hi, uint64_t now_ms) noexcept
{
    if (lo == 0u && hi == 0u) return false;
    for (const auto& e : g_attackers) {
        if (e.lo == lo && e.hi == hi && e.seen_ms != 0u && now_ms >= e.seen_ms &&
            (now_ms - e.seen_ms) <= kAttackerMemoryMs) {
            return true;
        }
    }
    return false;
}

bool record_dead_cop_once(uint64_t lo, uint64_t hi, uint64_t now_ms) noexcept
{
    if (lo == 0u && hi == 0u) return false;
    for (const auto& e : g_counted_dead_cops) {
        if (e.lo == lo && e.hi == hi && e.seen_ms != 0u && now_ms >= e.seen_ms &&
            (now_ms - e.seen_ms) <= kCopKillWindowMs) {
            return false;
        }
    }
    auto& slot = g_counted_dead_cops[g_dead_cop_next++ % g_counted_dead_cops.size()];
    slot.lo = lo;
    slot.hi = hi;
    slot.seen_ms = now_ms;
    return true;
}

int32_t update_wanted_score_5s_baseline(int32_t current_score, uint64_t now_ms) noexcept
{
    if (g_last_score_sample_ms == 0u || now_ms < g_last_score_sample_ms ||
        (now_ms - g_last_score_sample_ms) >= 750u) {
        auto& slot = g_score_ring[g_score_ring_next++ % g_score_ring.size()];
        slot.ts_ms = now_ms;
        slot.score = current_score;
        g_last_score_sample_ms = now_ms;
    }
    int32_t min_score = current_score;
    for (const auto& s : g_score_ring) {
        if (s.ts_ms != 0u && now_ms >= s.ts_ms && (now_ms - s.ts_ms) <= 5000u) {
            if (s.score < min_score) min_score = s.score;
        }
    }
    return min_score;
}

bool is_entity_damaged_by_player(const vise::NativeHandle& victim_ped,
                                 const vise::NativeHandle& player_ped,
                                 const vise::NativeHandle& player_driven_veh)
{
    if (!handle_is_valid(victim_ped) || !handle_is_valid(player_ped)) return false;
    if (has_entity_been_damaged_recently(victim_ped, player_ped, 3500)) return true;
    if (handle_is_valid(player_driven_veh) &&
        has_entity_been_damaged_recently(victim_ped, player_driven_veh, 3500)) {
        return true;
    }

    const std::array<uint64_t, 2> damager_nats = {
        kNatGetMostRecentDamager,
        kNatGetLastEntityToDamage,
    };
    for (const uint64_t nat : damager_nats) {
        const vise::NativeHandle killer = invoke_handle_h(nat, victim_ped);
        if (!handle_is_valid(killer)) continue;
        if (handles_equal(killer, player_ped)) return true;
        if (handle_is_valid(player_driven_veh) && handles_equal(killer, player_driven_veh)) return true;
        if (invoke_bool_h(kNatIsEntityAVehicle, killer, false)) {
            const vise::NativeHandle drv = invoke_handle_h(kNatGetDriverOfVehicle, killer);
            if (handle_is_valid(drv) && handles_equal(drv, player_ped)) return true;
        }
    }
    return false;
}

TargetContext inspect_ped_target(const vise::NativeHandle& ped,
                                 const vise::NativeHandle& player_ped,
                                 const vise::NativeHandle& player_driven_veh,
                                 uint64_t now_ms)
{
    TargetContext tc{};
    split_handle(ped, tc.handle_lo, tc.handle_hi);
    tc.last_seen_ms       = now_ms;
    tc.is_human           = invoke_bool_h(kNatIsPedHuman, ped, true);
    tc.is_cop             = invoke_bool_h(kNatIsPedACop, ped, false);
    tc.is_armed_lethal    = invoke_bool_h_i32(kNatIsPedArmed, ped, kArmedLethalMask, false);
    tc.is_in_combat       = is_ped_in_combat(ped);
    tc.is_shooting        = invoke_bool_h(kNatIsPedShooting, ped, false);
    tc.is_fleeing         = invoke_bool_h(kNatIsPedFleeing, ped, false);
    tc.is_cuffed          = invoke_bool_h(kNatIsPedCuffed, ped, false);
    tc.is_incapacitated   = invoke_bool_h(kNatIsPedIncapacitated, ped, false);
    tc.is_dead_or_dying   = invoke_bool_h(kNatIsPedDeadOrDying, ped, false) || invoke_bool_h(kNatIsEntityDead, ped, false);
    tc.is_recent_attacker = is_recent_attacker_handle(tc.handle_lo, tc.handle_hi, now_ms);

    const BystanderStateSnapshot ib_snap = snapshot_ib_state();
    const bool ib_fresh = ib_snap.is_fresh(now_ms);
    if (ib_fresh) {
        tc.is_ib_provoked  = ib_snap.has_provoked(tc.handle_lo, tc.handle_hi);
        tc.is_ib_aggressor = ib_snap.clean_victim && !ib_snap.hard_offense &&
                             !tc.is_cop && !tc.is_ib_provoked &&
                             ib_snap.has_aggressor(tc.handle_lo, tc.handle_hi);
    }

    const int32_t rel = get_rel_between_peds(ped, player_ped);
    tc.is_hostile_rel   = (rel >= 4); // 1.0.2.1 eAcquaintanceType: 4 = Dislike, 5 = Hate
    tc.is_active_threat = (!tc.is_cop && !tc.is_ib_provoked &&
                           tc.is_armed_lethal && (tc.is_shooting || tc.is_in_combat));

    if (tc.is_dead_or_dying || tc.is_ib_aggressor || tc.is_recent_attacker) {
        tc.was_damaged_by_player = is_entity_damaged_by_player(ped, player_ped, player_driven_veh);
    }

    if (tc.is_cop && tc.is_dead_or_dying && tc.was_damaged_by_player) {
        if (record_dead_cop_once(tc.handle_lo, tc.handle_hi, now_ms)) {
            if (now_ms >= g_last_cop_kill_ms && (now_ms - g_last_cop_kill_ms) > kCopKillWindowMs) {
                g_recent_cop_kills = 0u;
            }
            ++g_recent_cop_kills;
            g_last_cop_kill_ms = now_ms;
        }
    }
    return tc;
}

void add_unique_target(std::array<TargetContext, kMaxTrackedTargets>& dst,
                       uint32_t& count,
                       const TargetContext& tc) noexcept
{
    if (tc.handle_lo == 0u && tc.handle_hi == 0u) return;
    for (uint32_t i = 0u; i < count; ++i) {
        if (dst[i].handle_lo == tc.handle_lo && dst[i].handle_hi == tc.handle_hi) {
            dst[i] = tc;
            return;
        }
    }
    if (count < kMaxTrackedTargets) {
        dst[count++] = tc;
    }
}

void commit_staging_targets() noexcept
{
    g_cached_targets      = g_staging_targets;
    g_cached_target_count = g_staging_target_count;
    g_cached_nearby_cop   = g_staging_nearby_cop;
    g_cached_nearby_civ   = g_staging_nearby_civ;
}

void step_nearby_target_scan(const vise::NativeHandle& player_ped,
                             const vise::NativeHandle& player_driven_veh,
                             int32_t player_idx,
                             uint64_t now_ms)
{
    auto note_staging_witness_presence = [](const TargetContext& tc) noexcept {
        if (tc.is_dead_or_dying || !tc.is_human) return;
        if (tc.is_cop) {
            g_staging_nearby_cop = true;
        } else if (!tc.is_ib_aggressor && !tc.is_active_threat && !tc.is_recent_attacker) {
            g_staging_nearby_civ = true;
        }
    };

    if (g_scan_stage == PedScanStage::Query) {
        g_staging_target_count = 0u;
        g_staging_nearby_cop   = false;
        g_staging_nearby_civ   = false;
        g_scan_itemset_limit   = 0;
        g_scan_cursor          = 0;

        // 1. Always inspect current aimed/targeted entity first.
        for (const uint64_t aim_nat : {kNatGetFreeAimingEntity, kNatGetPlayerTargetEntity}) {
            vise::NativeHandle aimed{};
            vise::NativeCall nc{};
            nc.push_i32(player_idx);
            nc.push_u64(reinterpret_cast<uint64_t>(&aimed));
            if (g_host.invoke_native(aim_nat, nc) == VISE_OK && nc.return_bool() &&
                handle_is_valid(aimed) && !handles_equal(aimed, player_ped) &&
                invoke_bool_h(kNatDoesEntityExist, aimed, false) &&
                invoke_bool_h(kNatIsEntityAPed, aimed, false)) {
                const TargetContext tc = inspect_ped_target(aimed, player_ped, player_driven_veh, now_ms);
                note_staging_witness_presence(tc);
                add_unique_target(g_staging_targets, g_staging_target_count, tc);
            }
        }

        // 2. Bounded volSphere + ITEMSET query (<=32), micro-batched across ticks in Stage 2.
        vise::Vec3 pos{};
        if (!get_entity_coords(player_ped, pos) || !ensure_scan_resources(pos)) {
            commit_staging_targets();
            g_next_ped_scan_ms = now_ms + kPedScanIntervalMs;
            return;
        }

        if (!invoke_bool_i32(kNatIsItemsetValid, g_scan_itemset, false) ||
            !invoke_bool_i32(kNatDoesVolumeExist, g_scan_volume, false)) {
            destroy_scan_resources();
            commit_staging_targets();
            g_next_ped_scan_ms = now_ms + kPedScanIntervalMs;
            return;
        }

        {
            vise::NativeCall nc{};
            nc.push_i32(g_scan_itemset);
            (void)g_host.invoke_native(kNatClearItemset, nc);
        }

        int32_t found = 0;
        {
            vise::NativeCall nc{};
            nc.push_i32(g_scan_volume);
            nc.push_i32(g_scan_itemset);
            nc.push_i32(kEntityTypePed);
            if (g_host.invoke_native(kNatGetEntityAllInVolume, nc) == VISE_OK) {
                found = nc.return_i32();
            }
        }

        if (found > 0) {
            int32_t total = found;
            vise::NativeCall nc_sz{};
            nc_sz.push_i32(g_scan_itemset);
            if (g_host.invoke_native(kNatGetItemsetSize, nc_sz) == VISE_OK) {
                total = nc_sz.return_i32();
            }
            g_scan_itemset_limit = std::min<int32_t>(std::max<int32_t>(0, total), static_cast<int32_t>(kMaxTrackedTargets));
        }

        if (g_scan_itemset_limit > 0 && g_staging_target_count < kMaxTrackedTargets) {
            g_scan_stage = PedScanStage::Inspect;
            return;
        }

        if (invoke_bool_i32(kNatIsItemsetValid, g_scan_itemset, false)) {
            vise::NativeCall nc{};
            nc.push_i32(g_scan_itemset);
            (void)g_host.invoke_native(kNatClearItemset, nc);
        }
        commit_staging_targets();
        g_next_ped_scan_ms = now_ms + kPedScanIntervalMs;
        return;
    }

    // Stage 2: Micro-batched ped inspection (<= kPedInspectBatchSize peds per tick, zero hitch).
    if (g_scan_itemset == 0 || g_scan_itemset == -1 ||
        !invoke_bool_i32(kNatIsItemsetValid, g_scan_itemset, false)) {
        abort_pending_ped_scan(false);
        g_next_ped_scan_ms = now_ms + kPedScanIntervalMs;
        return;
    }

    for (uint32_t batch = 0u;
         batch < kPedInspectBatchSize &&
         g_scan_cursor < g_scan_itemset_limit &&
         g_staging_target_count < kMaxTrackedTargets;
         ++batch, ++g_scan_cursor) {
        vise::NativeCall nc_it{};
        nc_it.push_i32(g_scan_cursor);
        nc_it.push_i32(g_scan_itemset);
        if (g_host.invoke_native(kNatGetIndexedItemInItemset, nc_it) != VISE_OK) continue;
        const int32_t item = nc_it.return_i32();
        if (item == 0) continue;

        vise::NativeCall nc_ent{};
        nc_ent.push_i32(item);
        if (g_host.invoke_native(kNatGetEntityFromItem, nc_ent) != VISE_OK) continue;
        const vise::NativeHandle ped = nc_ent.return_handle();
        if (!handle_is_valid(ped) || handles_equal(ped, player_ped)) continue;
        if (!invoke_bool_h(kNatDoesEntityExist, ped, false)) continue;
        if (invoke_bool_h(kNatIsPedAPlayer, ped, false)) continue;

        const TargetContext tc = inspect_ped_target(ped, player_ped, player_driven_veh, now_ms);
        note_staging_witness_presence(tc);
        add_unique_target(g_staging_targets, g_staging_target_count, tc);
    }

    if (g_scan_cursor >= g_scan_itemset_limit || g_staging_target_count >= kMaxTrackedTargets) {
        if (invoke_bool_i32(kNatIsItemsetValid, g_scan_itemset, false)) {
            vise::NativeCall nc{};
            nc.push_i32(g_scan_itemset);
            (void)g_host.invoke_native(kNatClearItemset, nc);
        }
        commit_staging_targets();
        g_scan_stage         = PedScanStage::Query;
        g_scan_itemset_limit = 0;
        g_scan_cursor        = 0;
        g_next_ped_scan_ms   = now_ms + kPedScanIntervalMs;
    }
}

// ---- Event Bus Subscriber: InnocentBystander v1.6.0 ("innocent_bystander:state") --------------

void VISE_CALL on_bystander_state_event(void* /*user*/, vise_str_view_t /*name*/, vise_str_view_t payload_json)
{
    ActiveEventScope scope{};
    if (g_shutting_down.load(std::memory_order_acquire)) return;
    const std::string_view sv = vise::view(payload_json);
    if (sv.empty()) return;

    BystanderStateSnapshot parsed{};
    if (parse_bystander_state_json(sv, current_play_time_ms(), parsed)) {
        std::lock_guard<std::mutex> lock(g_ib_mutex);
        g_ib_state = parsed;
    }
}

// ---- Escrow Commit Replay (script tick thread ONLY, outside g_escrow_mutex) -------------------

bool replay_escrow_entry(const EscrowEntry& entry, bool allow_hud)
{
    if (entry.char_key == 0u || entry.event_hash == 0u ||
        !std::isfinite(entry.computed_scaled_delta) || entry.computed_scaled_delta >= 0.0f) {
        return false;
    }
    TlsReplayContext rctx{};
    rctx.active         = true;
    rctx.override_delta = entry.computed_scaled_delta;
    rctx.suppress_hud   = !allow_hud;
    TlsReplayGuard guard(rctx);

    vise::NativeCall nc{};
    nc.push_u32(entry.char_key);
    nc.push_u32(entry.event_hash);
    nc.push_handle(vise::NativeHandle{0u, 0u}); // Zero target avoids duplicate entity-map insertion
    return g_host.invoke_native(kNatAddTemperamentEvent, nc) == VISE_OK;
}

// ---- Hook 1: AddTemperamentEvent (RVA 0x028493D0) ---------------------------------------------
// Sole caller: 0x0451CE00 <- 0x044FC1C0 (PLAYER::_ADD_STORY_CHARACTER_TEMPERAMENT_EVENT) on script thread.

void __fastcall detour_add_temperament_event(void* char_obj,
                                             const uint32_t* p_event_hash,
                                             const vise::NativeHandle* p_target)
{
    ActiveHookScope hook_scope;
    const auto orig_fn = std::atomic_ref<AddTemperamentEventFn>(g_orig_add_event).load(std::memory_order_acquire);
    if (!orig_fn) return;

    // Re-entrancy bypass when committing a verified escrow entry via native replay.
    if (g_tls_replay.active) {
        orig_fn(char_obj, p_event_hash, p_target);
        return;
    }

    TlsEventContext ctx{};
    ctx.active = true;
    if (!g_shutting_down.load(std::memory_order_acquire)) {
        (void)safe_read_u32(p_event_hash, &ctx.event_hash);
        if (p_target) {
            (void)safe_read_handle(p_target, &ctx.target_lo, &ctx.target_hi);
        }

        const DWORD script_tid = g_script_thread_id.load(std::memory_order_acquire);
        if (g_cfg.enabled.load(std::memory_order_relaxed) &&
            script_tid != 0u &&
            GetCurrentThreadId() == script_tid &&
            g_tls_live_query_depth == 0u) {
            const uint32_t idx = g_ctx_active.load(std::memory_order_acquire);
            const WorldContextSnapshot& snap = g_ctx_bufs[idx];

            // Synchronously refresh mission/cutscene state first (eliminates Frame-0 33ms transition race!).
            LiveQueryDepthGuard depth_guard{};
            const uint64_t nat_mission = g_nat_is_mission_active.load(std::memory_order_acquire);
            const bool live_story_mis  = (nat_mission != 0u) ? invoke_bool_0(nat_mission, true) : true;
            const bool live_inv_mis    = invoke_bool_0(kNatHasMissionInventory, true);
            const bool live_in_mission = (live_story_mis || live_inv_mis);
            const bool live_cutscene   = invoke_bool_0(kNatIsCutscenePlaying, true);
            ctx.has_live_story_gate    = true;
            ctx.live_in_mission        = live_in_mission;
            ctx.live_in_cutscene       = live_cutscene;

            const bool allow_eval = snap.world_ready &&
                ((!live_in_mission && !live_cutscene) || g_cfg.rework_in_missions.load(std::memory_order_relaxed));

            if (allow_eval && handle_is_valid(g_tracked_ped)) {
                const uint64_t now_ms = current_play_time_ms();
                const vise::NativeHandle driven_veh = g_tracked_is_driver ? g_tracked_veh : vise::NativeHandle{};

                // 1. Live synchronous r8 target classification (Object / Ped / Vehicle / None).
                if (ctx.target_lo != 0u || ctx.target_hi != 0u) {
                    const vise::NativeHandle target_h{ctx.target_lo, ctx.target_hi};
                    bool exists = false;
                    if (try_invoke_bool_h(kNatDoesEntityExist, target_h, exists) && exists) {
                        bool is_obj = false, is_ped = false, is_veh = false;
                        if (try_invoke_bool_h(kNatIsEntityAnObject, target_h, is_obj) && is_obj) {
                            ctx.target_kind = TargetEntityKind::Object;
                        } else if (try_invoke_bool_h(kNatIsEntityAPed, target_h, is_ped) && is_ped) {
                            ctx.target_kind = TargetEntityKind::Ped;
                            if (!handles_equal(target_h, g_tracked_ped)) {
                                const TargetContext live_tc = inspect_ped_target(target_h, g_tracked_ped, driven_veh, now_ms);
                                const TargetContext* cached_tc = snap.find_target(ctx.target_lo, ctx.target_hi);
                                ctx.live_target = merge_live_and_cached_target(live_tc, cached_tc);
                                ctx.has_live_target = true;
                                ctx.has_live_cop_kills = true;
                                ctx.live_recent_cop_kills = g_recent_cop_kills;
                            }
                        } else if (try_invoke_bool_h(kNatIsEntityAVehicle, target_h, is_veh) && is_veh) {
                            ctx.target_kind = TargetEntityKind::Vehicle;
                            // If a hostile aggressor is driving this vehicle, allow self-defense match.
                            const vise::NativeHandle drv = invoke_handle_h(kNatGetDriverOfVehicle, target_h);
                            if (handle_is_valid(drv) && !handles_equal(drv, g_tracked_ped) &&
                                invoke_bool_h(kNatDoesEntityExist, drv, false) &&
                                invoke_bool_h(kNatIsEntityAPed, drv, false)) {
                                uint64_t dlo = 0u, dhi = 0u;
                                split_handle(drv, dlo, dhi);
                                const TargetContext live_drv = inspect_ped_target(drv, g_tracked_ped, driven_veh, now_ms);
                                const TargetContext* cached_drv = snap.find_target(dlo, dhi);
                                const TargetContext merged_drv = merge_live_and_cached_target(live_drv, cached_drv);
                                if (!merged_drv.is_cop && !merged_drv.is_ib_provoked &&
                                    (merged_drv.is_ib_aggressor || merged_drv.is_recent_attacker || merged_drv.is_active_threat)) {
                                    ctx.live_target = merged_drv;
                                    ctx.has_live_target = true;
                                }
                            }
                        } else {
                            ctx.target_kind = TargetEntityKind::Other;
                        }
                    }
                }

                // 2. Live synchronous law, witness, mask & identity recognition refresh (zero 33ms lag!).
                bool ped_exists = false;
                if (try_invoke_bool_h(kNatDoesEntityExist, g_tracked_ped, ped_exists) && ped_exists) {
                    ctx.has_live_law             = true;
                    ctx.live_wanted_level        = std::max<int32_t>(0, invoke_i32_h(kNatGetPlayerWantedLevel, g_tracked_ped, snap.wanted_level));
                    ctx.live_wanted_score        = std::max<int32_t>(0, invoke_i32_h(kNatGetWantedScore, g_tracked_ped, snap.wanted_score));
                    ctx.live_witnesses_active    = invoke_bool_h(kNatAreWitnessesActive, g_tracked_ped, snap.witnesses_active);
                    ctx.live_any_law_aware       = invoke_bool_h(kNatAreAnyLawPedsAware, g_tracked_ped, snap.are_any_law_peds_aware);
                    ctx.live_law_incident_active = query_is_law_incident_active(g_tracked_ped);
                    ctx.live_law_lost_track      = invoke_bool_h(kNatHasLawLostTrack, g_tracked_ped, snap.has_law_lost_track);
                    ctx.live_evasion_state       = query_evasion_state_for_ped(g_tracked_ped);
                    ctx.live_time_since_last_seen = query_time_since_last_seen_by_law(g_tracked_ped);
                    ctx.live_face_concealed      = query_ped_face_concealed(g_tracked_ped);
                    const bool raw_app_known     = query_ped_face_recognized(g_tracked_ped);
                    WorldContextSnapshot sight_probe{};
                    sight_probe.is_law_incident_active = ctx.live_law_incident_active;
                    sight_probe.evasion_state          = ctx.live_evasion_state;
                    sight_probe.time_since_last_seen   = ctx.live_time_since_last_seen;
                    const bool live_cop_sight          = is_cop_actively_seeing_player(sight_probe, kLawSightRecentSec);
                    ctx.live_identity_known = update_incident_face_exposed(
                        g_incident_face_exposed.load(std::memory_order_acquire),
                        ctx.live_face_concealed,
                        raw_app_known,
                        ctx.live_wanted_level,
                        ctx.live_law_incident_active,
                        ctx.live_any_law_aware,
                        live_cop_sight);

                    bool armed_any = false, armed_lethal = false, shooting = false, in_melee = false;
                    if (try_invoke_bool_h_i32(kNatIsPedArmed, g_tracked_ped, kArmedAnyMask, armed_any) &&
                        try_invoke_bool_h_i32(kNatIsPedArmed, g_tracked_ped, kArmedLethalMask, armed_lethal) &&
                        try_invoke_bool_h(kNatIsPedShooting, g_tracked_ped, shooting) &&
                        try_invoke_bool_h(kNatIsPedInMeleeCombat, g_tracked_ped, in_melee)) {
                        ctx.has_live_player                = true;
                        ctx.live_weapon_unarmed            = !armed_any;
                        ctx.live_weapon_nonlethal_or_melee = !armed_lethal;
                        ctx.live_player_shooting           = shooting;
                        ctx.live_player_in_melee           = in_melee;
                    }
                }

                // 3. Live synchronous vehicle collision & speed query when player is driving.
                if (handle_is_valid(driven_veh)) {
                    bool veh_exists = false;
                    bool veh_collided = false;
                    float veh_speed = 0.0f;
                    if (try_invoke_bool_h(kNatDoesEntityExist, driven_veh, veh_exists) && veh_exists &&
                        try_invoke_bool_h(kNatHasEntityCollided, driven_veh, veh_collided) &&
                        try_invoke_f32_h(kNatGetEntitySpeed, driven_veh, veh_speed)) {
                        if (veh_collided) {
                            g_last_veh_collision_ms = now_ms;
                        }
                        ctx.has_live_veh       = true;
                        ctx.live_veh_collided  = veh_collided;
                        ctx.live_veh_speed_mps = veh_speed;
                    }
                }
            }
        }
    }

    TlsEventGuard guard(ctx);
    orig_fn(char_obj, p_event_hash, p_target);
}

// ---- Hook 2: TransformEventDelta (RVA 0x02848CB0) ---------------------------------------------

float __fastcall detour_transform_event_delta(void* char_obj,
                                              float raw_delta,
                                              uint32_t event_flags,
                                              int32_t old_level)
{
    ActiveHookScope hook_scope;
    const auto orig_fn = std::atomic_ref<TransformEventDeltaFn>(g_orig_transform).load(std::memory_order_acquire);
    if (!orig_fn) return raw_delta;

    const float vanilla_delta = orig_fn(char_obj, raw_delta, event_flags, old_level);

    g_tls_hud = {};

    if (g_shutting_down.load(std::memory_order_acquire)) {
        return vanilla_delta;
    }

    // Escrow replay commit path: return pre-evaluated severity delta directly; never re-escrow!
    if (g_tls_replay.active) {
        if (g_tls_replay.suppress_hud) {
            uint32_t ch_hash = 0u;
            if (char_obj) {
                (void)safe_read_u32(reinterpret_cast<const uint8_t*>(char_obj) + kOffStoryCharHash, &ch_hash);
            }
            g_tls_hud.active       = true;
            g_tls_hud.char_hash    = ch_hash;
            g_tls_hud.suppress_hud = true;
        }
        return g_tls_replay.override_delta;
    }

    // Only rework active-protagonist events (inactive-partner catch-up in AddTemperamentDelta passes vanilla).
    void* active_char = safe_call_get_active_story_char();
    const bool is_active_protagonist = (char_obj != nullptr && active_char != nullptr && char_obj == active_char);
    if (!is_active_protagonist) {
        return vanilla_delta;
    }

    const uint32_t idx = g_ctx_active.load(std::memory_order_acquire);
    WorldContextSnapshot eval_snap = g_ctx_bufs[idx];
    const ProfileReworkConfig cfg  = snapshot_config();
    const uint64_t now_ms          = current_play_time_ms();

    eval_snap.recent_accident_bumps = get_active_accident_bumps(now_ms);

    const uint32_t         ev_hash  = g_tls_event.active ? g_tls_event.event_hash : 0u;
    const TargetEntityKind tgt_kind = g_tls_event.active ? g_tls_event.target_kind : TargetEntityKind::None;
    const uint64_t         t_lo     = g_tls_event.active ? g_tls_event.target_lo : 0u;
    const uint64_t         t_hi     = g_tls_event.active ? g_tls_event.target_hi : 0u;
    const TargetContext*   live_tgt = (g_tls_event.active && g_tls_event.has_live_target) ? &g_tls_event.live_target : nullptr;

    if (g_tls_event.active) {
        if (g_tls_event.has_live_story_gate) {
            eval_snap.in_mission  = g_tls_event.live_in_mission;
            eval_snap.in_cutscene = g_tls_event.live_in_cutscene;
        }
        if (g_tls_event.has_live_law) {
            eval_snap.wanted_level           = g_tls_event.live_wanted_level;
            eval_snap.wanted_score           = g_tls_event.live_wanted_score;
            eval_snap.witnesses_active       = g_tls_event.live_witnesses_active;
            eval_snap.are_any_law_peds_aware = g_tls_event.live_any_law_aware;
            eval_snap.is_law_incident_active = g_tls_event.live_law_incident_active;
            eval_snap.has_law_lost_track     = g_tls_event.live_law_lost_track;
            eval_snap.evasion_state          = g_tls_event.live_evasion_state;
            eval_snap.time_since_last_seen   = g_tls_event.live_time_since_last_seen;
            eval_snap.player_face_concealed  = g_tls_event.live_face_concealed;
            eval_snap.law_identity_known     = g_tls_event.live_identity_known;
        }
        if (g_tls_event.has_live_player) {
            eval_snap.weapon_unarmed            = g_tls_event.live_weapon_unarmed;
            eval_snap.weapon_nonlethal_or_melee = g_tls_event.live_weapon_nonlethal_or_melee;
            eval_snap.player_shooting           = g_tls_event.live_player_shooting;
            eval_snap.player_in_melee           = g_tls_event.live_player_in_melee;
        }
        if (g_tls_event.has_live_veh) {
            eval_snap.vehicle_collided_recently = eval_snap.vehicle_collided_recently || g_tls_event.live_veh_collided;
            eval_snap.vehicle_speed_mps         = g_tls_event.live_veh_speed_mps;
        }
        if (g_tls_event.has_live_cop_kills) {
            eval_snap.recent_cop_kills = g_tls_event.live_recent_cop_kills;
        }
    }

    // Check Good Samaritan +Pro cooldown & per-target dedup.
    const uint64_t last_gs = g_last_gs_pro_ms.load(std::memory_order_acquire);
    const bool gs_cd_ok = (last_gs == 0u || now_ms < last_gs || (now_ms - last_gs) >= kGoodSamaritanProCooldownMs);
    const bool gs_not_dup = !is_gs_target_already_awarded(t_lo, t_hi, now_ms);
    eval_snap.good_samaritan_pro_ready = (gs_cd_ok && gs_not_dup && ev_hash != kSilentEventHash);

    const ProfileDecision dec = evaluate_v2_event(
        raw_delta, vanilla_delta, ev_hash, event_flags, tgt_kind, t_lo, t_hi, eval_snap, cfg, live_tgt);

    uint32_t ch_key  = 0u;
    uint32_t ch_hash = 0u;
    const auto* ch_base = reinterpret_cast<const uint8_t*>(char_obj);
    (void)safe_read_u32(ch_base + kOffStoryCharKey, &ch_key);
    (void)safe_read_u32(ch_base + kOffStoryCharHash, &ch_hash);

    switch (dec.verdict) {
        case ProfileVerdict::SkippedMission:
            g_cnt_mission_skip.fetch_add(1u, std::memory_order_relaxed);
            break;
        case ProfileVerdict::SkippedCutscene:
            g_cnt_cutscene_skip.fetch_add(1u, std::memory_order_relaxed);
            break;
        case ProfileVerdict::SuppressPropOrPetty:
        case ProfileVerdict::SuppressUnseenAnimal:
            g_cnt_sup_petty.fetch_add(1u, std::memory_order_relaxed);
            break;
        case ProfileVerdict::SuppressSelfDefense:
            g_cnt_sup_selfdef.fetch_add(1u, std::memory_order_relaxed);
            break;
        case ProfileVerdict::SuppressAccident:
            record_suppressed_accident(now_ms);
            g_cnt_sup_accident.fetch_add(1u, std::memory_order_relaxed);
            break;
        case ProfileVerdict::AwardGoodSamaritanPro:
            record_gs_target_awarded(t_lo, t_hi, now_ms);
            g_cnt_gs_pro.fetch_add(1u, std::memory_order_relaxed);
            break;
        case ProfileVerdict::EscrowWitnessPending:
        case ProfileVerdict::EscrowMaskedPending: {
            if (g_tls_event.active && ev_hash != 0u && ch_key != 0u && dec.escrow_delta < 0.0f) {
                EscrowEntry e{};
                e.state                    = (dec.verdict == ProfileVerdict::EscrowMaskedPending)
                                                 ? EscrowState::MaskedPending
                                                 : EscrowState::WitnessPending;
                e.char_key                 = ch_key;
                e.char_hash                = ch_hash;
                e.event_hash               = ev_hash;
                e.event_flags              = event_flags;
                e.raw_delta                = raw_delta;
                e.computed_scaled_delta    = dec.escrow_delta;
                e.was_masked               = cfg.honor_mask_identity && eval_snap.player_face_concealed;
                e.saw_witness_active       = eval_snap.witnesses_active;
                e.baseline_incident_active = eval_snap.is_law_incident_active;
                e.baseline_wanted_score    = eval_snap.wanted_score;
                e.created_ms               = now_ms;
                e.witness_last_seen_ms     = eval_snap.witnesses_active ? now_ms : 0u;
                e.escape_clean_since_ms    = 0u;

                {
                    std::lock_guard<std::mutex> lock(g_escrow_mutex);
                    g_escrow_queue.push(e);
                }
                if (e.state == EscrowState::MaskedPending) {
                    g_cnt_escrow_msk_in.fetch_add(1u, std::memory_order_relaxed);
                } else {
                    g_cnt_escrow_wit_in.fetch_add(1u, std::memory_order_relaxed);
                }
            }
            break;
        }
        case ProfileVerdict::CommitPoliceKnownCrime:
        case ProfileVerdict::CommitPoliceKnownBrawl:
        case ProfileVerdict::CommitPoliceKnownVulnerable:
        case ProfileVerdict::CommitPoliceKnownCopMayhem:
            g_last_police_crime_ms.store(now_ms, std::memory_order_release);
            if (!eval_snap.player_face_concealed) {
                g_incident_face_exposed.store(true, std::memory_order_release);
            }
            g_cnt_direct_commit.fetch_add(1u, std::memory_order_relaxed);
            break;
        case ProfileVerdict::PassPositivePro:
            g_cnt_pro_pass.fetch_add(1u, std::memory_order_relaxed);
            break;
        case ProfileVerdict::PassVanilla:
            break;
    }

    // NEVER force a Violent HUD icon; only suppress HUD cleanly when decision suppresses/escrows!
    if (dec.suppress_hud) {
        g_tls_hud.active       = true;
        g_tls_hud.char_hash    = ch_hash;
        g_tls_hud.suppress_hud = true;
    }

    if (g_cfg.debug_log.load(std::memory_order_relaxed)) {
        log_line(VISE_LOG_DEBUG, false,
                 "event=0x%08X flags=0x%08X lvl=%d kind=%u raw=%.3f van=%.3f -> out=%.3f esc=%.3f verdict=%s w=%d ws=%d wit=%d law=%d inc=%d msk=%d id=%d ib=%d/%d",
                 ev_hash, event_flags, old_level, static_cast<unsigned>(tgt_kind),
                 raw_delta, vanilla_delta, dec.out_delta, dec.escrow_delta,
                 verdict_name(dec.verdict),
                 eval_snap.wanted_level, eval_snap.wanted_score,
                 eval_snap.witnesses_active ? 1 : 0,
                 eval_snap.are_any_law_peds_aware ? 1 : 0,
                 eval_snap.is_law_incident_active ? 1 : 0,
                 eval_snap.player_face_concealed ? 1 : 0,
                 eval_snap.law_identity_known ? 1 : 0,
                 eval_snap.ib_clean_victim ? 1 : 0,
                 (live_tgt && live_tgt->is_ib_aggressor) ? 1 : 0);
    }

    return dec.out_delta;
}

// ---- Hook 3: NotifyTemperamentHUD (RVA 0x05B679B0) --------------------------------------------

void __fastcall detour_notify_temperament_hud(uint32_t char_hash, int32_t int_delta, uint32_t event_hash)
{
    ActiveHookScope hook_scope;
    const auto orig_fn = std::atomic_ref<NotifyTemperamentHudFn>(g_orig_notify_hud).load(std::memory_order_acquire);
    if (!orig_fn) return;

    const TlsHudOverride ov = g_tls_hud;
    g_tls_hud = {};

    if (g_shutting_down.load(std::memory_order_acquire)) {
        orig_fn(char_hash, int_delta, event_hash);
        return;
    }

    void* active_char = safe_call_get_active_story_char();
    uint32_t active_hash = 0u;
    const bool have_active_hash = (active_char != nullptr) &&
        safe_read_u32(reinterpret_cast<const uint8_t*>(active_char) + kOffStoryCharHash, &active_hash);
    const bool is_active_protagonist =
        have_active_hash && active_hash != 0u && char_hash == active_hash &&
        (ov.char_hash == 0u || char_hash == ov.char_hash);

    const HudOverrideResult res = resolve_hud_notification(
        int_delta, event_hash, ov.active, ov.suppress_hud, is_active_protagonist);

    if (!res.should_invoke) {
        if (ov.active && ov.suppress_hud) {
            g_cnt_hud_suppressed.fetch_add(1u, std::memory_order_relaxed);
        }
        if (g_cfg.debug_log.load(std::memory_order_relaxed)) {
            log_line(VISE_LOG_DEBUG, false,
                     "HUD suppressed (char=0x%08X orig_delta=%d event=0x%08X)",
                     char_hash, int_delta, event_hash);
        }
        return;
    }

    if (g_cfg.debug_log.load(std::memory_order_relaxed)) {
        log_line(VISE_LOG_DEBUG, false,
                 "HUD notify (char=0x%08X delta=%d event=0x%08X replay=%d)",
                 char_hash, res.out_int_delta, res.out_event_hash, g_tls_replay.active ? 1 : 0);
    }
    orig_fn(char_hash, res.out_int_delta, res.out_event_hash);
}

// ---- Script tick (30 Hz WorldContext + Escrow State Machine + Clean Cooling + 300s summary) ---

void VISE_CALL on_script_tick(void* /*user_data*/, double /*dt*/)
{
    ActiveTickScope tick_scope{};
    if (g_shutting_down.load(std::memory_order_acquire)) return;

    g_script_thread_id.store(GetCurrentThreadId(), std::memory_order_release);

    const uint64_t wall_ms = GetTickCount64();
    const bool in_load_or_settle =
        g_was_loading || (g_loading_settle_until_ms != 0u && wall_ms < g_loading_settle_until_ms);
    const uint64_t poll_interval_ms = in_load_or_settle ? kLoadingTickIntervalMs : kActiveTickIntervalMs;
    if (g_last_tick_ms != 0u && wall_ms >= g_last_tick_ms && (wall_ms - g_last_tick_ms) < poll_interval_ms) return;
    g_last_tick_ms = wall_ms;

    // Optional foreground-gated toggle hotkey (NONE by default).
    const int toggle_vk = g_cfg.toggle_vk.load(std::memory_order_relaxed);
    if (toggle_vk > 0) {
        const bool down = is_game_foreground() && ((GetAsyncKeyState(toggle_vk) & 0x8000) != 0);
        if (down && !g_toggle_was_down) {
            const bool next = !g_cfg.enabled.load(std::memory_order_relaxed);
            g_cfg.enabled.store(next, std::memory_order_relaxed);
            log_line(VISE_LOG_INFO, true, "toggled %s via hotkey (vk=0x%02X)", next ? "ON" : "OFF", toggle_vk);
            if (!next) {
                clear_escrow_queue();
                publish_not_ready_snapshot();
            }
        }
        g_toggle_was_down = down;
    }

    if (!g_cfg.enabled.load(std::memory_order_relaxed)) {
        g_last_wall_tick_ms = wall_ms;
        clear_escrow_queue();
        publish_not_ready_snapshot();
        return;
    }

    // Periodic 300s changed-only counter summary (wall-clock interval).
    if (g_last_summary_ms == 0u) {
        g_last_summary_ms = wall_ms;
    } else if ((wall_ms - g_last_summary_ms) >= 300000u) {
        g_last_summary_ms = wall_ms;
        const uint64_t sp   = g_cnt_sup_petty.load(std::memory_order_relaxed);
        const uint64_t sd   = g_cnt_sup_selfdef.load(std::memory_order_relaxed);
        const uint64_t sa   = g_cnt_sup_accident.load(std::memory_order_relaxed);
        const uint64_t ewi  = g_cnt_escrow_wit_in.load(std::memory_order_relaxed);
        const uint64_t emi  = g_cnt_escrow_msk_in.load(std::memory_order_relaxed);
        const uint64_t ewc  = g_cnt_escrow_wit_commit.load(std::memory_order_relaxed);
        const uint64_t emc  = g_cnt_escrow_msk_commit.load(std::memory_order_relaxed);
        const uint64_t ewd  = g_cnt_escrow_wit_drop.load(std::memory_order_relaxed);
        const uint64_t emd  = g_cnt_escrow_msk_drop.load(std::memory_order_relaxed);
        const uint64_t dir  = g_cnt_direct_commit.load(std::memory_order_relaxed);
        const uint64_t pro  = g_cnt_pro_pass.load(std::memory_order_relaxed);
        const uint64_t gs   = g_cnt_gs_pro.load(std::memory_order_relaxed);
        const uint64_t cool = g_cnt_clean_rec.load(std::memory_order_relaxed);
        const uint64_t mis  = g_cnt_mission_skip.load(std::memory_order_relaxed);
        const uint64_t cut  = g_cnt_cutscene_skip.load(std::memory_order_relaxed);
        const uint64_t hsu  = g_cnt_hud_suppressed.load(std::memory_order_relaxed);
        const uint64_t sum  = sp + sd + sa + ewi + emi + ewc + emc + ewd + emd + dir + pro + gs + cool + mis + cut + hsu;
        if (sum != g_last_sum_total) {
            g_last_sum_total = sum;
            log_line(VISE_LOG_INFO, false,
                     "periodic summary: petty=%llu selfdef=%llu acc=%llu wit_esc=%llu(c=%llu,d=%llu) msk_esc=%llu(c=%llu,d=%llu) direct=%llu pro=%llu gs_pro=%llu cool=%llu mis=%llu cut=%llu hud_sup=%llu",
                     static_cast<unsigned long long>(sp),
                     static_cast<unsigned long long>(sd),
                     static_cast<unsigned long long>(sa),
                     static_cast<unsigned long long>(ewi),
                     static_cast<unsigned long long>(ewc),
                     static_cast<unsigned long long>(ewd),
                     static_cast<unsigned long long>(emi),
                     static_cast<unsigned long long>(emc),
                     static_cast<unsigned long long>(emd),
                     static_cast<unsigned long long>(dir),
                     static_cast<unsigned long long>(pro),
                     static_cast<unsigned long long>(gs),
                     static_cast<unsigned long long>(cool),
                     static_cast<unsigned long long>(mis),
                     static_cast<unsigned long long>(cut),
                     static_cast<unsigned long long>(hsu));
        }
    }

    // Post-loading settle window: stay completely off the Story Mode load-handoff frame
    // and fade-in transition with zero native calls while remaining fail-closed vanilla.
    if (g_loading_settle_until_ms != 0u && wall_ms < g_loading_settle_until_ms) {
        g_last_wall_tick_ms = wall_ms;
        return;
    }

    // Rule 4: save-reload, loading, cutscene, and protagonist-switch hygiene.
    // Combine both loading-screen checks BEFORE arming the settle window (short-circuit keeps
    // kNatIsInitLoadingActive cold while kNatIsLoadingScreenActive is true and eliminates
    // settle-gate ping-pong when init-loading outlasts the primary loading screen).
    const bool any_loading =
        invoke_bool_0(kNatIsLoadingScreenActive, true) ||
        invoke_bool_0(kNatIsInitLoadingActive, true);
    if (any_loading) {
        g_was_loading = true;
        g_loading_settle_until_ms = 0u;
        g_last_wall_tick_ms = wall_ms;
        if (!g_loading_reset_done) {
            reset_observer_state(false);
            publish_not_ready_snapshot();
            g_loading_reset_done = true;
        }
        return;
    }

    if (g_was_loading) {
        g_was_loading = false;
        g_loading_settle_until_ms = wall_ms + kPostLoadingSettleMs;
        g_last_wall_tick_ms = wall_ms;
        return;
    }
    g_loading_settle_until_ms = 0u;
    g_loading_reset_done = false;

    // Freeze active-gameplay clock, escrow deadlines, clean-record recovery, and spatial scans
    // while Pause Menu / Map / Photo Mode is active (VISE v1.2.2 ticks during Pause).
    if (invoke_i32_0(kNatGetPauseStateFlags, 1) != 0) {
        g_last_wall_tick_ms = wall_ms;
        return;
    }

    const bool cutscene  = invoke_bool_0(kNatIsCutscenePlaying, true);
    const bool switching = invoke_bool_0(kNatIsPlayerSwitchInProgress, true);
    const int32_t pidx   = invoke_i32_0(kNatGetPlayerIndex, -1);
    const bool playing   = (!switching && pidx >= 0 && invoke_bool_i32(kNatIsPlayerPlaying, pidx, false));
    if (!playing) {
        g_last_wall_tick_ms = wall_ms;
        reset_observer_state(true);
        publish_not_ready_snapshot();
        return;
    }

    // Advance active-gameplay clock clamped <= 250ms so Pause Menu / OS sleep never jumps timers!
    if (g_last_wall_tick_ms != 0u && wall_ms > g_last_wall_tick_ms) {
        const uint64_t delta_ms = std::min<uint64_t>(wall_ms - g_last_wall_tick_ms, 250u);
        g_play_time_ms.fetch_add(delta_ms, std::memory_order_acq_rel);
    }
    g_last_wall_tick_ms = wall_ms;
    const uint64_t now_ms = current_play_time_ms();

    const vise::NativeHandle ped = invoke_handle_0(kNatPlayerPedId);
    if (!handle_is_valid(ped) || !invoke_bool_h(kNatDoesEntityExist, ped, false)) {
        reset_observer_state(true);
        publish_not_ready_snapshot();
        return;
    }

    if (handle_is_valid(g_tracked_ped) && !handles_equal(g_tracked_ped, ped)) {
        reset_observer_state(true);
    }
    g_tracked_ped = ped;

    // One-time read of live TemperamentConfig thresholds (and full table dump if DebugLog=1).
    if (!g_hardened_ceiling_read || (!g_dumped_temp_config && g_cfg.debug_log.load(std::memory_order_relaxed))) {
        const bool do_dump = g_cfg.debug_log.load(std::memory_order_relaxed) && !g_dumped_temp_config;
        if (read_temperament_config_and_optional_dump(do_dump) && do_dump) {
            g_dumped_temp_config = true;
        }
    }

    // Mission gating (fail-closed if VISE::_IS_MISSION_ACTIVE unavailable).
    const uint64_t nat_mission = g_nat_is_mission_active.load(std::memory_order_acquire);
    const bool story_mission = (nat_mission != 0u) ? invoke_bool_0(nat_mission, true) : true;
    const bool inv_mission   = invoke_bool_0(kNatHasMissionInventory, true);
    const bool in_mission    = (story_mission || inv_mission);

    const ProfileReworkConfig cfg = snapshot_config();
    const bool paused_by_story = (in_mission || cutscene) && !cfg.rework_in_missions;
    if (paused_by_story) {
        // Purge pending freeroam escrow cleanly on mission/cutscene transitions (Rule 4).
        clear_escrow_queue();
    }

    // Read-only attacker observation against player ped (and player vehicle below).
    // Strictly skips cops and peds already damaged/provoked by the player first (closes punch-back loophole).
    const BystanderStateSnapshot ib_snap_tick = snapshot_ib_state();
    const bool ib_fresh_tick = ib_snap_tick.is_fresh(now_ms);
    const vise::NativeHandle cur_driven_veh = g_tracked_is_driver ? g_tracked_veh : vise::NativeHandle{};

    auto maybe_record_unprovoked_attacker = [&](const vise::NativeHandle& attacker_ped) {
        if (!handle_is_valid(attacker_ped) || handles_equal(attacker_ped, ped)) return;
        if (invoke_bool_h(kNatIsPedACop, attacker_ped, false)) return;
        uint64_t lo = 0u, hi = 0u;
        split_handle(attacker_ped, lo, hi);
        if (ib_fresh_tick && ib_snap_tick.has_provoked(lo, hi)) return;
        if (!is_recent_attacker_handle(lo, hi, now_ms) &&
            is_entity_damaged_by_player(attacker_ped, ped, cur_driven_veh)) {
            return; // Player hit them first -> retaliation is NOT an unprovoked attacker!
        }
        record_attacker(lo, hi, now_ms);
    };

    auto observe_attacker_readonly = [&](const vise::NativeHandle& victim_ent) {
        if (!handle_is_valid(victim_ent)) return;
        vise::NativeHandle dmg = invoke_handle_h(kNatGetMostRecentDamager, victim_ent);
        if (!handle_is_valid(dmg)) {
            dmg = invoke_handle_h(kNatGetLastEntityToDamage, victim_ent);
        }
        if (!handle_is_valid(dmg) || handles_equal(dmg, ped) || handles_equal(dmg, victim_ent)) return;
        if (!has_entity_been_damaged_recently(victim_ent, dmg, 2500)) return;
        if (invoke_bool_h(kNatIsEntityAPed, dmg, false)) {
            maybe_record_unprovoked_attacker(dmg);
        } else if (invoke_bool_h(kNatIsEntityAVehicle, dmg, false)) {
            const vise::NativeHandle drv = invoke_handle_h(kNatGetDriverOfVehicle, dmg);
            if (handle_is_valid(drv) && !handles_equal(drv, ped)) {
                maybe_record_unprovoked_attacker(drv);
            }
        }
    };
    observe_attacker_readonly(ped);

    if (now_ms >= g_last_cop_kill_ms && (now_ms - g_last_cop_kill_ms) > kCopKillWindowMs) {
        g_recent_cop_kills = 0u;
    }

    const bool in_veh = is_ped_in_any_vehicle(ped);
    bool  is_driver         = false;
    float veh_speed         = 0.0f;
    bool  accelerating_hard = false;
    if (in_veh) {
        const vise::NativeHandle veh = get_vehicle_ped_is_using(ped);
        if (handle_is_valid(veh)) {
            observe_attacker_readonly(veh);
            const vise::NativeHandle drv = invoke_handle_h(kNatGetDriverOfVehicle, veh);
            is_driver = handle_is_valid(drv) && handles_equal(drv, ped);
            veh_speed = invoke_f32_h(kNatGetEntitySpeed, veh, 0.0f);

            if (handles_equal(g_tracked_veh, veh) && g_prev_veh_speed_mps >= 0.0f &&
                g_prev_veh_speed_ms != 0u && now_ms > g_prev_veh_speed_ms) {
                const float dt_s = static_cast<float>(now_ms - g_prev_veh_speed_ms) * 0.001f;
                if (dt_s >= 0.02f && dt_s <= 0.50f) {
                    const float accel = (veh_speed - g_prev_veh_speed_mps) / dt_s;
                    accelerating_hard = (accel > kHardAccelThresholdMps2);
                }
            }
            g_prev_veh_speed_mps = veh_speed;
            g_prev_veh_speed_ms  = now_ms;

            if (invoke_bool_h(kNatHasEntityCollided, veh, false)) {
                g_last_veh_collision_ms = now_ms;
            }
            g_tracked_veh       = veh;
            g_tracked_is_driver = is_driver;
        } else {
            g_tracked_veh        = {};
            g_tracked_is_driver  = false;
            g_prev_veh_speed_mps = -1.0f;
            g_prev_veh_speed_ms  = 0u;
        }
    } else {
        g_last_veh_collision_ms = 0u;
        g_tracked_veh           = {};
        g_tracked_is_driver     = false;
        g_prev_veh_speed_mps    = -1.0f;
        g_prev_veh_speed_ms     = 0u;
    }

    const uint32_t active_accidents = get_active_accident_bumps(now_ms);
    if (active_accidents == 0u && g_recent_accident_bumps.load(std::memory_order_relaxed) != 0u) {
        g_recent_accident_bumps.store(0u, std::memory_order_release);
    }

    // Micro-batched nearby ped/target contexts (<= kPedInspectBatchSize peds/tick, staggered past initial load).
    const vise::NativeHandle driven_veh = is_driver ? g_tracked_veh : vise::NativeHandle{};
    if (!paused_by_story) {
        if (g_need_initial_scan_stagger) {
            g_need_initial_scan_stagger = false;
            g_next_ped_scan_ms = now_ms + kInitialScanStaggerMs;
        }
        if (g_scan_stage == PedScanStage::Inspect || now_ms >= g_next_ped_scan_ms) {
            step_nearby_target_scan(ped, driven_veh, pidx, now_ms);
        }
    } else {
        abort_pending_ped_scan(true);
        g_cached_target_count = 0u;
        g_cached_nearby_cop   = false;
        g_cached_nearby_civ   = false;
    }

    // Query live Law, Witness, Mask & Identity Recognition state (30 Hz, all binary-verified 1.0.2.1).
    const int32_t wanted       = std::max<int32_t>(0, invoke_i32_h(kNatGetPlayerWantedLevel, ped, 0));
    const int32_t wanted_score = std::max<int32_t>(0, invoke_i32_h(kNatGetWantedScore, ped, 0));
    const int32_t min_score_5s = update_wanted_score_5s_baseline(wanted_score, now_ms);
    const bool witnesses       = invoke_bool_h(kNatAreWitnessesActive, ped, false);
    const bool law_aware       = invoke_bool_h(kNatAreAnyLawPedsAware, ped, false);
    const bool law_incident    = query_is_law_incident_active(ped);
    const bool law_lost_track  = invoke_bool_h(kNatHasLawLostTrack, ped, true);
    const int32_t evasion      = query_evasion_state_for_ped(ped);
    const float last_seen_sec  = query_time_since_last_seen_by_law(ped);
    const bool face_concealed  = query_ped_face_concealed(ped);
    const bool raw_app_known   = query_ped_face_recognized(ped);
    WorldContextSnapshot sight_probe{};
    sight_probe.is_law_incident_active = law_incident;
    sight_probe.evasion_state          = evasion;
    sight_probe.time_since_last_seen   = last_seen_sec;
    const bool cop_sight_now = is_cop_actively_seeing_player(sight_probe, kLawSightRecentSec);
    const bool id_known = update_incident_face_exposed(
        g_incident_face_exposed.load(std::memory_order_acquire),
        face_concealed,
        raw_app_known,
        wanted,
        law_incident,
        law_aware,
        cop_sight_now);
    g_incident_face_exposed.store(id_known, std::memory_order_release);
    const bool ib_fresh        = ib_fresh_tick;

    WorldContextSnapshot snap{};
    snap.timestamp_ms              = now_ms;
    snap.world_ready               = true;
    snap.in_mission                = in_mission;
    snap.in_cutscene               = cutscene;
    snap.wanted_level              = wanted;
    snap.wanted_score              = wanted_score;
    snap.min_wanted_score_5s       = min_score_5s;
    snap.witnesses_active          = witnesses;
    snap.are_any_law_peds_aware    = law_aware;
    snap.is_law_incident_active    = law_incident;
    snap.has_law_lost_track        = law_lost_track;
    snap.evasion_state             = evasion;
    snap.time_since_last_seen      = last_seen_sec;
    snap.player_face_concealed     = face_concealed;
    snap.law_identity_known        = id_known;
    snap.nearby_cop_present        = g_cached_nearby_cop;
    snap.nearby_civilian_witness   = g_cached_nearby_civ;
    snap.in_vehicle                = in_veh;
    snap.is_driver                 = is_driver;
    snap.vehicle_collided_recently = (in_veh && g_last_veh_collision_ms != 0u && now_ms >= g_last_veh_collision_ms &&
                                      (now_ms - g_last_veh_collision_ms) <= kCollisionRecencyMs);
    snap.vehicle_speed_mps         = veh_speed;
    snap.accelerating_hard         = accelerating_hard;
    snap.weapon_unarmed            = !invoke_bool_h_i32(kNatIsPedArmed, ped, kArmedAnyMask, false);
    snap.weapon_nonlethal_or_melee = !invoke_bool_h_i32(kNatIsPedArmed, ped, kArmedLethalMask, false);
    snap.player_shooting           = invoke_bool_h(kNatIsPedShooting, ped, false);
    snap.player_in_melee           = invoke_bool_h(kNatIsPedInMeleeCombat, ped, false);
    snap.recent_accident_bumps     = active_accidents;
    snap.recent_cop_kills          = g_recent_cop_kills;
    snap.ib_state_fresh            = ib_fresh;
    snap.ib_clean_victim           = ib_fresh && ib_snap_tick.clean_victim;
    snap.ib_hard_offense           = ib_fresh && ib_snap_tick.hard_offense;
    snap.target_count              = g_cached_target_count;
    snap.targets                   = g_cached_targets;

    publish_world_snapshot(snap);

    if (paused_by_story) {
        g_last_recovery_eval_ms = 0u;
        return;
    }

    // Resolve active protagonist char_key for escrow replay & clean-record recovery.
    void* active_char = safe_call_get_active_story_char();
    uint32_t active_char_key = 0u;
    if (active_char) {
        (void)safe_read_u32(reinterpret_cast<const uint8_t*>(active_char) + kOffStoryCharKey, &active_char_key);
    }

    // Advance Pending-Report & Masked-ID Escrow Queue (lock held ONLY during pure state update!).
    EscrowTickResult escrow_res{};
    bool escrow_empty_after = true;
    {
        std::lock_guard<std::mutex> lock(g_escrow_mutex);
        if (!g_escrow_queue.empty()) {
            escrow_res = g_escrow_queue.tick(now_ms, active_char_key, snap, cfg);
        }
        escrow_empty_after = g_escrow_queue.empty();
    }

    if (escrow_res.dropped_witness > 0u) {
        g_cnt_escrow_wit_drop.fetch_add(escrow_res.dropped_witness, std::memory_order_relaxed);
        if (g_cfg.debug_log.load(std::memory_order_relaxed)) {
            log_line(VISE_LOG_DEBUG, false, "escrow dropped %u WitnessPending entry(s) cleanly (0.0, 0 HUD)",
                     static_cast<unsigned>(escrow_res.dropped_witness));
        }
    }
    if (escrow_res.dropped_masked > 0u) {
        g_cnt_escrow_msk_drop.fetch_add(escrow_res.dropped_masked, std::memory_order_relaxed);
        if (g_cfg.debug_log.load(std::memory_order_relaxed)) {
            log_line(VISE_LOG_DEBUG, false, "escrow dropped %u MaskedPending entry(s) cleanly (clean getaway, 0.0, 0 HUD)",
                     static_cast<unsigned>(escrow_res.dropped_masked));
        }
    }
    if (escrow_res.promoted_to_masked > 0u && g_cfg.debug_log.load(std::memory_order_relaxed)) {
        log_line(VISE_LOG_DEBUG, false, "escrow promoted %u WitnessPending -> MaskedPending (masked & unidentified)",
                 static_cast<unsigned>(escrow_res.promoted_to_masked));
    }

    // Commit ready escrow entries via native PLAYER::_ADD_STORY_CHARACTER_TEMPERAMENT_EVENT (lock-safe!).
    if (escrow_res.commit_count > 0u) {
        g_last_police_crime_ms.store(now_ms, std::memory_order_release);
        if (escrow_res.committed_witness > 0u) {
            g_cnt_escrow_wit_commit.fetch_add(escrow_res.committed_witness, std::memory_order_relaxed);
            if (!face_concealed) {
                g_incident_face_exposed.store(true, std::memory_order_release);
            }
        }
        if (escrow_res.committed_masked > 0u) {
            g_cnt_escrow_msk_commit.fetch_add(escrow_res.committed_masked, std::memory_order_relaxed);
        }

        // Coalesce HUD icon to the largest-magnitude NON-SILENT entry if multiple entries commit on the same tick.
        uint32_t hud_idx = UINT32_MAX;
        for (uint32_t i = 0u; i < escrow_res.commit_count; ++i) {
            if (escrow_res.to_commit[i].event_hash == kSilentEventHash) continue;
            if (hud_idx == UINT32_MAX ||
                std::fabs(escrow_res.to_commit[i].computed_scaled_delta) >
                std::fabs(escrow_res.to_commit[hud_idx].computed_scaled_delta)) {
                hud_idx = i;
            }
        }
        for (uint32_t i = 0u; i < escrow_res.commit_count; ++i) {
            const auto& ce = escrow_res.to_commit[i];
            const bool allow_hud = (hud_idx != UINT32_MAX && i == hud_idx);
            const bool ok = replay_escrow_entry(ce, allow_hud);
            if (g_cfg.debug_log.load(std::memory_order_relaxed)) {
                log_line(VISE_LOG_DEBUG, false,
                         "escrow committed (%s) event=0x%08X char=0x%08X delta=%.3f hud=%d ok=%d",
                         (ce.state == EscrowState::MaskedPending) ? "masked" : "witness",
                         ce.event_hash, ce.char_key, ce.computed_scaled_delta,
                         allow_hud ? 1 : 0, ok ? 1 : 0);
            }
        }
    }

    // Passive Clean-Record cooling (every 10s of active gameplay while completely clean & past cooldown,
    // strictly capped below 0.0f so it NEVER promotes past Hardened into Professional).
    const bool clean_for_cooling =
        (wanted == 0) && !law_incident && !witnesses && !law_aware && escrow_empty_after;
    if (!clean_for_cooling || active_char_key == 0u) {
        g_last_recovery_eval_ms = 0u;
    } else if (g_last_recovery_eval_ms == 0u) {
        g_last_recovery_eval_ms = now_ms;
    } else if (now_ms >= g_last_recovery_eval_ms &&
               (now_ms - g_last_recovery_eval_ms) >= kCleanRecoveryTickIntervalMs) {
        const float dt_sec = std::min<float>(
            static_cast<float>(now_ms - g_last_recovery_eval_ms) * 0.001f, 15.0f);
        g_last_recovery_eval_ms = now_ms;

        float cur_val = 0.0f;
        int32_t cur_lvl = kTempLevelHardened;
        uint32_t cur_cond = 0u;
        if (query_temperament_state(active_char_key, cur_val, cur_lvl, cur_cond)) {
            const float step = compute_clean_record_recovery_step(
                cur_val, cur_lvl, cur_cond, g_hardened_ceiling_val,
                dt_sec, now_ms, g_last_police_crime_ms.load(std::memory_order_acquire),
                true, cfg);
            if (step > 1e-5f) {
                const float next_val = std::min<float>(cur_val + step, g_hardened_ceiling_val);
                set_temperament_value(active_char_key, next_val);
                g_cnt_clean_rec.fetch_add(1u, std::memory_order_relaxed);
                if (g_cfg.debug_log.load(std::memory_order_relaxed)) {
                    log_line(VISE_LOG_DEBUG, false,
                             "clean-record cooling: char=0x%08X lvl=%d %.3f -> %.3f (ceil=%.2f)",
                             active_char_key, cur_lvl, cur_val, next_val, g_hardened_ceiling_val);
                }
            }
        }
    }
}

// ---- Shutdown & hook lifecycle ----------------------------------------------------------------

bool unregister_hook_with_retry(const char* label, vise_handle_t& handle)
{
    if (!vise_handle_valid(handle)) return true;
    vise_status_t st = VISE_OK;
    for (int attempt = 0; attempt < 25; ++attempt) {
        st = g_host.unregister_hook(handle);
        if (st == VISE_OK || st == VISE_ERR_NOT_FOUND) {
            handle = {};
            return true;
        }
        if (st != VISE_ERR_UNAVAILABLE) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    log_line(VISE_LOG_WARN, false,
             "unregister_hook(%s #%u) still attached (%s) — keeping trampoline live for vanilla pass-through",
             label, static_cast<unsigned>(handle.id), vise_status_name(st));
    return false;
}

bool rollback_registrations()
{
    g_shutting_down.store(true, std::memory_order_release);
    publish_not_ready_snapshot();

    if (vise_handle_valid(g_event_sub_handle)) {
        (void)g_host.unsubscribe_event(g_event_sub_handle);
        g_event_sub_handle = {};
    }

    if (vise_handle_valid(g_tick_handle)) {
        (void)g_host.unregister_tick(g_tick_handle);
        g_tick_handle = {};
    }

    const bool u1 = unregister_hook_with_retry("AddTemperamentEvent",  g_hook_add_event);
    const bool u2 = unregister_hook_with_retry("TransformEventDelta",  g_hook_transform);
    const bool u3 = unregister_hook_with_retry("NotifyTemperamentHUD", g_hook_notify_hud);
    const bool all_unregistered = (u1 && u2 && u3);

    std::this_thread::sleep_for(std::chrono::milliseconds(2));
    for (int i = 0; i < 100 &&
         (g_hook_in_flight.load(std::memory_order_acquire) != 0u ||
          g_tick_in_flight.load(std::memory_order_acquire) != 0u ||
          g_event_in_flight.load(std::memory_order_acquire) != 0u); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    const bool drained = (g_hook_in_flight.load(std::memory_order_acquire) == 0u &&
                          g_tick_in_flight.load(std::memory_order_acquire) == 0u &&
                          g_event_in_flight.load(std::memory_order_acquire) == 0u);

    if (all_unregistered && drained) {
        reset_observer_state(false);
        g_last_tick_ms            = 0u;
        g_last_wall_tick_ms       = 0u;
        g_was_loading             = false;
        g_loading_reset_done      = false;
        g_loading_settle_until_ms = 0u;
        g_nat_is_mission_active.store(0u, std::memory_order_release);
        g_script_thread_id.store(0u, std::memory_order_release);
        std::atomic_ref<GetActiveStoryCharFn>(g_fn_get_active_char).store(nullptr, std::memory_order_release);
        g_image_base = 0u;
        g_image_size = 0u;
    }
    return all_unregistered && drained;
}

} // namespace

VISE_PLUGIN_ENTRY(const vise_host_api_v1* host, vise_plugin_info_v1* info)
{
    if (const auto st = vise::fill_info(info, kPluginName, kPluginVersion, kPluginAuthor); st != VISE_OK) {
        return st;
    }

    const vise::Host api(host);
    if (const auto st = api.check(); st != VISE_OK) {
        return st;
    }

    g_host = api;
    g_shutting_down.store(false, std::memory_order_release);
    publish_not_ready_snapshot();

    const std::wstring dir = get_plugin_directory();
    open_log_file(dir + L"CriminalProfileRework.log");
    log_line(VISE_LOG_INFO, true, "CriminalProfileRework v%s initializing (VISE ABI %u.%u)",
             kPluginVersion,
             static_cast<unsigned>(host->abi_major),
             static_cast<unsigned>(host->abi_minor));

    load_config(dir + L"CriminalProfileRework.ini");

    if (!api.has_hooks() || !api.has_natives()) {
        log_line(VISE_LOG_WARN, true,
                 "host missing required capability (hooks=%d natives=%d) — staying inert",
                 api.has_hooks() ? 1 : 0, api.has_natives() ? 1 : 0);
        return VISE_OK;
    }

    vise_target_image_info_v1 img{};
    img.size = sizeof(img);
    if (const auto st = api.target_image(&img); st != VISE_OK) {
        log_line(VISE_LOG_WARN, true, "target_image failed (%s) — staying inert", vise_status_name(st));
        return VISE_OK;
    }
    if (img.coff_timestamp != kExpectedCoffTimestamp ||
        img.image_size < kExpectedImageSize ||
        img.image_size > kMaxExpectedImageSize ||
        img.base_address == 0u) {
        log_line(VISE_LOG_WARN, true,
                 "unsupported game binary (timestamp=0x%08X size=%llu; expected 0x%08X / %llu..%llu) — staying inert",
                 img.coff_timestamp,
                 static_cast<unsigned long long>(img.image_size),
                 kExpectedCoffTimestamp,
                 static_cast<unsigned long long>(kExpectedImageSize),
                 static_cast<unsigned long long>(kMaxExpectedImageSize));
        return VISE_OK;
    }

    g_image_base = img.base_address;
    g_image_size = img.image_size;

    if (!verify_signature("AddTemperamentEvent",  kRvaAddTemperamentEvent,  kSigAddTemperamentEvent) ||
        !verify_signature("AddEventLoadMgr",      kRvaAddEventLoadMgr,      kSigAddEventLoadMgr) ||
        !verify_signature("TransformEventDelta",  kRvaTransformEventDelta,  kSigTransformEventDelta) ||
        !verify_signature("NotifyTemperamentHUD", kRvaNotifyTemperamentHUD, kSigNotifyTemperamentHUD) ||
        !verify_signature("ApplyCallTransform",   kRvaApplyCallTransform,   kSigApplyCallTransform) ||
        !verify_signature("ApplyCallNotifyHUD",   kRvaApplyCallNotifyHUD,   kSigApplyCallNotifyHUD) ||
        !verify_signature("GetActiveStoryChar",   kRvaGetActiveStoryChar,   kSigGetActiveStoryChar)) {
        return VISE_OK;
    }

    std::atomic_ref<GetActiveStoryCharFn>(g_fn_get_active_char).store(
        reinterpret_cast<GetActiveStoryCharFn>(g_image_base + kRvaGetActiveStoryChar),
        std::memory_order_release);

    uint64_t nat_mission = 0u;
    if (api.resolve_native_name("VISE::_IS_MISSION_ACTIVE", &nat_mission) == VISE_OK) {
        g_nat_is_mission_active.store(nat_mission, std::memory_order_release);
    }

    auto st = api.register_hook<void(__fastcall)(void*, const uint32_t*, const vise::NativeHandle*)>(
        kRvaAddTemperamentEvent,
        &detour_add_temperament_event,
        &g_orig_add_event,
        &g_hook_add_event,
        std::span<const uint8_t>(kSigAddTemperamentEvent));
    if (st != VISE_OK || !g_orig_add_event) {
        log_line(VISE_LOG_ERROR, true, "register_hook(AddTemperamentEvent) failed (%s) — rolling back", vise_status_name(st));
        rollback_registrations();
        return VISE_OK;
    }

    st = api.register_hook<float(__fastcall)(void*, float, uint32_t, int32_t)>(
        kRvaTransformEventDelta,
        &detour_transform_event_delta,
        &g_orig_transform,
        &g_hook_transform,
        std::span<const uint8_t>(kSigTransformEventDelta));
    if (st != VISE_OK || !g_orig_transform) {
        log_line(VISE_LOG_ERROR, true, "register_hook(TransformEventDelta) failed (%s) — rolling back", vise_status_name(st));
        rollback_registrations();
        return VISE_OK;
    }

    st = api.register_hook<void(__fastcall)(uint32_t, int32_t, uint32_t)>(
        kRvaNotifyTemperamentHUD,
        &detour_notify_temperament_hud,
        &g_orig_notify_hud,
        &g_hook_notify_hud,
        std::span<const uint8_t>(kSigNotifyTemperamentHUD));
    if (st != VISE_OK || !g_orig_notify_hud) {
        log_line(VISE_LOG_ERROR, true, "register_hook(NotifyTemperamentHUD) failed (%s) — rolling back", vise_status_name(st));
        rollback_registrations();
        return VISE_OK;
    }

    if (api.has_events()) {
        const auto ev_st = api.subscribe_event(
            "innocent_bystander:state", &on_bystander_state_event, nullptr, &g_event_sub_handle);
        if (ev_st != VISE_OK) {
            log_line(VISE_LOG_WARN, true,
                     "subscribe_event(innocent_bystander:state) returned %s — continuing with read-only damager fallback",
                     vise_status_name(ev_st));
            g_event_sub_handle = {};
        }
    }

    st = api.register_tick(&on_script_tick, nullptr, &g_tick_handle);
    if (st != VISE_OK || !vise_handle_valid(g_tick_handle)) {
        log_line(VISE_LOG_ERROR, true, "register_tick failed (%s) — rolling back", vise_status_name(st));
        rollback_registrations();
        return VISE_OK;
    }

    log_line(VISE_LOG_INFO, true,
             "hooked 3/3 criminal profile hooks (AddEvent=0x028493D0 #%u, Transform=0x02848CB0 #%u, NotifyHUD=0x05B679B0 #%u, tick=#%u, ib_sub=#%u, mission_gate=%s, zero DX12 hooks)",
             g_hook_add_event.id,
             g_hook_transform.id,
             g_hook_notify_hud.id,
             g_tick_handle.id,
             g_event_sub_handle.id,
             (g_nat_is_mission_active.load(std::memory_order_acquire) != 0u) ? "ready" : "unavailable");
    return VISE_OK;
}

VISE_PLUGIN_SHUTDOWN(const vise_host_api_v1* host)
{
    if (g_host.get() != host) return;

    log_line(VISE_LOG_INFO, true,
             "shutting down (petty=%llu selfdef=%llu acc=%llu wit_esc=%llu(c=%llu,d=%llu) msk_esc=%llu(c=%llu,d=%llu) direct=%llu pro=%llu gs_pro=%llu cool=%llu mis=%llu cut=%llu hud_sup=%llu)",
             static_cast<unsigned long long>(g_cnt_sup_petty.load()),
             static_cast<unsigned long long>(g_cnt_sup_selfdef.load()),
             static_cast<unsigned long long>(g_cnt_sup_accident.load()),
             static_cast<unsigned long long>(g_cnt_escrow_wit_in.load()),
             static_cast<unsigned long long>(g_cnt_escrow_wit_commit.load()),
             static_cast<unsigned long long>(g_cnt_escrow_wit_drop.load()),
             static_cast<unsigned long long>(g_cnt_escrow_msk_in.load()),
             static_cast<unsigned long long>(g_cnt_escrow_msk_commit.load()),
             static_cast<unsigned long long>(g_cnt_escrow_msk_drop.load()),
             static_cast<unsigned long long>(g_cnt_direct_commit.load()),
             static_cast<unsigned long long>(g_cnt_pro_pass.load()),
             static_cast<unsigned long long>(g_cnt_gs_pro.load()),
             static_cast<unsigned long long>(g_cnt_clean_rec.load()),
             static_cast<unsigned long long>(g_cnt_mission_skip.load()),
             static_cast<unsigned long long>(g_cnt_cutscene_skip.load()),
             static_cast<unsigned long long>(g_cnt_hud_suppressed.load()));
    const bool drained = rollback_registrations();
    if (drained) {
        g_host = vise::Host(nullptr);
    }
    close_log_file();
}
