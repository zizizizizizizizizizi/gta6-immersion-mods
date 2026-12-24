// InnocentBystander.cpp — First-party VISE ABI 1.6+ plugin for GTA VI 1.0.2.1
//
// Prevents ambient/witness police blame and crime-scene suspect investigation against
// the player when the player did not start the incident, allows self-defense against
// attackers who struck the player/player's vehicle first, and (v1.4.0) adds Good
// Samaritan active-shooter defense so helping cops or innocent civilians against a
// confirmed active shooter/attacker does not trigger police aggro while keeping cop
// or civilian hits, aiming at cops, and unrelated crimes 100% vanilla.
//
// Hooks (all fail-closed on PE + prologue byte verification):
//   1. CLawManager::SubmitCrime (RVA 0x01DD72B0)
//   2. BlamePed_0301E610        (RVA 0x0301E610)
//   3. InvCheck_02F48E70        (RVA 0x02F48E70)
//
// Zero DX12 swapchain hooks, zero overlay UI, 100% runtime-only (zero save writes),
// strict non-player & mission/scripted-crime pass-through, atomic quiesced unload.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <intrin.h>

#include <vise.hpp>
#include "BystanderPolicy.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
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

namespace {

using innocent_bystander::CrimeDecision;
using innocent_bystander::PolicyConfigSnapshot;
using innocent_bystander::PolicyState;
using innocent_bystander::kAttackerRingSize;
using innocent_bystander::kThreatRingSize;

constexpr const char* kPluginName    = "InnocentBystander";
constexpr const char* kPluginVersion = "1.4.0";
constexpr const char* kPluginAuthor  = "gta6-mods";

// Verified GTA VI 1.0.2.1 (game_scarlett_master.exe) PE identity.
constexpr uint32_t kExpectedCoffTimestamp = 0x6AF783D4u;
constexpr uint64_t kExpectedImageSize     = 184995840ull; // 0x0B06D000

// Verified hook & helper RVAs (1.0.2.1).
constexpr uint64_t kRvaSubmitCrime         = 0x01DD72B0ull; // CLawManager::SubmitCrime
constexpr uint64_t kRvaBlamePed            = 0x0301E610ull; // BlamePed_0301E610
constexpr uint64_t kRvaInvCheck            = 0x02F48E70ull; // InvCheck_02F48E70
constexpr uint64_t kRvaFindPlayerPed       = 0x0520D610ull; // CPed* FindPlayerPed()
constexpr uint64_t kRvaResolveEntityHandle = 0x004372D0ull; // CEntity* ResolveEntityHandle(const NativeHandle*)

// Verified global data RVAs (1.0.2.1).
constexpr uint64_t kRvaPedPoolPtr          = 0x0ABB6918ull; // g_PedPool*
constexpr uint64_t kRvaEntityPoolTable     = 0x0ABBE7C0ull; // g_EntityPoolTable[32]

// Always-pass caller RVA ranges for CLawManager::SubmitCrime.
constexpr uint64_t kCallerSetWantedStart   = 0x02367480ull;
constexpr uint64_t kCallerSetWantedEnd     = 0x02367745ull;
constexpr uint64_t kCallerReportCrimeStart = 0x03E99BC0ull;
constexpr uint64_t kCallerReportCrimeEnd   = 0x03E99CECull;
constexpr uint64_t kCallerVehTheftStart    = 0x0301E310ull;
constexpr uint64_t kCallerVehTheftEnd      = 0x0301E4DFull;

// Verified CCrimeReport offsets (1.0.2.1).
constexpr size_t   kOffReportCrimeHash     = 0x0C0u; // uint32_t
constexpr size_t   kOffReportSuspectHandle = 0x100u; // uint32_t
constexpr size_t   kOffReportVictimHandle  = 0x118u; // uint32_t
constexpr size_t   kOffReportState         = 0x15Cu; // uint8_t (5 = synthetic script crime)
constexpr size_t   kOffReportSource        = 0x15Du; // uint8_t (1 = witness, 3 = lawman/incident)
constexpr size_t   kOffReportEventType     = 0x168u; // uint32_t
constexpr uint32_t kInvalidPoolHandle      = 0x1FFFFu;
constexpr uint8_t  kCrimeStateSynthetic    = 5u;

// Pool header readable span covering base_arr (+0x00), stride (+0x08), flags (+0x28), active_mask (+0x30).
constexpr size_t   kPoolHeaderMinSize      = 0x34u;

// Verified volume / entity constants (1.0.2.1).
constexpr uint32_t kVolSphereHash          = 0xE63A0D71u; // joaat("volSphere")
constexpr int32_t  kEntityTypePed          = 1;
constexpr int32_t  kArmedLethalMask        = 6;           // firearm (4) | projectile (2)
constexpr uint64_t kThreatScanIntervalMs   = 125u;        // ~8 Hz bounded scan (<0.1 ms/tick)
constexpr size_t   kMaxScannedPeds         = 32u;

// Exact prologue bytes verified against 1.0.2.1 game_scarlett_master.exe.
constexpr std::array<uint8_t, 16> kSigSubmitCrime = {
    0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x30, 0x44,
    0x8B, 0x81, 0x00, 0x01, 0x00, 0x00, 0x49, 0x81
};
constexpr std::array<uint8_t, 16> kSigBlamePed = {
    0x56, 0x57, 0x53, 0x48, 0x81, 0xEC, 0xA0, 0x01,
    0x00, 0x00, 0x48, 0x8B, 0x01, 0x48, 0x89, 0xD6
};
constexpr std::array<uint8_t, 16> kSigInvCheck = {
    0x56, 0x57, 0x48, 0x81, 0xEC, 0x58, 0x02, 0x00,
    0x00, 0x48, 0x89, 0xCF, 0x8B, 0x89, 0x9C, 0x00
};
constexpr std::array<uint8_t, 8> kSigFindPlayerPed = {
    0x48, 0x8B, 0x05, 0xC1, 0x5B, 0x85, 0x04, 0xC3
};
constexpr std::array<uint8_t, 16> kSigResolveEntityHandle = {
    0x41, 0x57, 0x41, 0x56, 0x41, 0x54, 0x56, 0x57,
    0x53, 0x48, 0x83, 0xEC, 0x38, 0x48, 0x83, 0x39
};

// Verified 1.0.2.1 native hashes (profiles/natives.1.0.2.1.json).
constexpr uint64_t kNatIsLoadingScreenActive    = 0x6F9A64F38E2B40A7ull; // DLC::GET_IS_LOADING_SCREEN_ACTIVE ()->b
constexpr uint64_t kNatIsPlayerSwitchInProgress = 0xAD6886E212DF34E0ull; // STREAMING::IS_PLAYER_SWITCH_IN_PROGRESS ()->b
constexpr uint64_t kNatGetPlayerIndex           = 0x26A8372BB81C7A4Full; // PLAYER::GET_PLAYER_INDEX ()->i32
constexpr uint64_t kNatIsPlayerPlaying          = 0x93551A734004CA67ull; // PLAYER::IS_PLAYER_PLAYING (i32)->b
constexpr uint64_t kNatPlayerPedId              = 0x6471F11FF69D8A77ull; // PLAYER::PLAYER_PED_ID ()->h
constexpr uint64_t kNatGetPartnerPed            = 0xDA47D31E9BE29968ull; // PLAYER::_GET_PARTNER_PED ()->h
constexpr uint64_t kNatGetFreeAimingEntity      = 0xF47CF152597E83EEull; // PLAYER::GET_ENTITY_PLAYER_IS_FREE_AIMING_AT (i32,h*)->b
constexpr uint64_t kNatGetPlayerTargetEntity    = 0x6637598F5199C222ull; // PLAYER::GET_PLAYER_TARGET_ENTITY (i32,h*)->b
constexpr uint64_t kNatDoesEntityExist          = 0xD1F0E9882BD42914ull; // ENTITY::DOES_ENTITY_EXIST (h)->b
constexpr uint64_t kNatIsEntityDead             = 0x18AFB44582A4E077ull; // ENTITY::IS_ENTITY_DEAD (h)->b
constexpr uint64_t kNatIsEntityAPed             = 0xD225B15A307E896Eull; // ENTITY::IS_ENTITY_A_PED (h)->b
constexpr uint64_t kNatIsEntityAVehicle         = 0xA03313B33C26950Bull; // ENTITY::IS_ENTITY_A_VEHICLE (h)->b
constexpr uint64_t kNatGetEntityHealth          = 0x158C3F087DC97878ull; // ENTITY::GET_ENTITY_HEALTH (h)->i32
constexpr uint64_t kNatGetEntityCoords          = 0x6C660BB25792A0F9ull; // ENTITY::GET_ENTITY_COORDS (h,b)->v3
constexpr uint64_t kNatGetEntityAllInVolume     = 0xD0BFF476779E8E5Eull; // ENTITY::_GET_ENTITY_ALL_IN_VOLUME (i32,i32,i32)->i32
constexpr uint64_t kNatGetMostRecentDamager     = 0xE956E86716429496ull; // ENTITY::_GET_ENTITY_MOST_RECENT_DAMAGER (h)->h
constexpr uint64_t kNatHasBeenDamagedRecently   = 0xA82B4234B92EEF97ull; // ENTITY::_HAS_ENTITY_BEEN_DAMAGED_BY_ENTITY_RECENTLY (h,h,i32,f32)->b
constexpr uint64_t kNatIsPedAPlayer             = 0x73934974EDACB3CBull; // PED::IS_PED_A_PLAYER (h)->b
constexpr uint64_t kNatIsPedHuman               = 0x566D8862467FF9E2ull; // PED::IS_PED_HUMAN (h)->b
constexpr uint64_t kNatIsPedACop                = 0xCC532654BF7AE433ull; // PED::_IS_PED_A_COP (h)->b
constexpr uint64_t kNatIsPedDeadOrDying         = 0x7736AFC7CCE82124ull; // PED::IS_PED_DEAD_OR_DYING (h)->b
constexpr uint64_t kNatIsPedInCombat            = 0x9959D871B7A60E03ull; // PED::IS_PED_IN_COMBAT (h,u64,u64)->b
constexpr uint64_t kNatIsPedAiming              = 0x4A3021953243129Dull; // PED::_IS_PED_AIMING (h)->b
constexpr uint64_t kNatGetCurrentTargetForPed   = 0x6BFF5F4A3299015Dull; // PED::GET_CURRENT_TARGET_FOR_PED (h)->h
constexpr uint64_t kNatGetMeleeTargetForPed     = 0xED6802C6E75C1611ull; // PED::GET_MELEE_TARGET_FOR_PED (h)->h
constexpr uint64_t kNatIsPedShooting            = 0x32F80E5ECB9E97D7ull; // PED::IS_PED_SHOOTING (h)->b
constexpr uint64_t kNatIsPlayerFreeAiming       = 0xB41E31626C906982ull; // PLAYER::IS_PLAYER_FREE_AIMING (i32)->b
constexpr uint64_t kNatIsPedInMeleeCombat       = 0xE152AEA6B1DF64D3ull; // PED::IS_PED_IN_MELEE_COMBAT (h)->b
constexpr uint64_t kNatIsPedPerformingMeleeAct  = 0x0667F0282335E6E2ull; // PED::IS_PED_PERFORMING_MELEE_ACTION (h,i32,i32)->b
constexpr uint64_t kNatIsPedJacking             = 0xE2049E25B51B006Eull; // PED::IS_PED_JACKING (h)->b
constexpr uint64_t kNatIsPedArmed               = 0xF5C1568E3496F097ull; // WEAPON::IS_PED_ARMED (h,i32)->b
constexpr uint64_t kNatIsTrespassingAnyArea     = 0xC5A271146D698CDFull; // LAW::_IS_TRESPASSING_IN_ANY_AREA (h,i32)->b
constexpr uint64_t kNatIsPedInAnyVehicle        = 0xE2DA35F466854298ull; // PED::IS_PED_IN_ANY_VEHICLE (h,b,b,b)->b
constexpr uint64_t kNatGetVehiclePedIsUsing     = 0xE5D157829F6B52FEull; // PED::GET_VEHICLE_PED_IS_USING (h,b)->h
constexpr uint64_t kNatGetDriverOfVehicle       = 0x9C8175D8D69C4A3Eull; // VEHICLE::GET_DRIVER_OF_VEHICLE (h)->h
constexpr uint64_t kNatGetLastEntityToDamage    = 0x8F9A393434BD93EFull; // ENTITY::GET_LAST_ENTITY_TO_DAMAGE_ENTITY (h)->h
constexpr uint64_t kNatClearEntityLastDamage    = 0xB23102F044E65382ull; // ENTITY::CLEAR_ENTITY_LAST_DAMAGE_ENTITY (h)->void
constexpr uint64_t kNatHasEntityCollided        = 0x38B06F0020E78AE1ull; // ENTITY::HAS_ENTITY_COLLIDED_WITH_ANYTHING (h)->b
constexpr uint64_t kNatGetEntitySpeed           = 0x5ACC207E04945AEFull; // ENTITY::GET_ENTITY_SPEED (h)->f32
constexpr uint64_t kNatHasMissionInventory      = 0xFDF92E7C584EED5Aull; // INVENTORY::_HAS_PLAYER_GOT_MISSION_INVENTORY ()->b
constexpr uint64_t kNatIsCutscenePlaying        = 0x5729033625EDA6F2ull; // ANIMSCENE::_IS_CUTSCENE_PLAYING ()->b
constexpr uint64_t kNatGetPlayerWantedLevel     = 0xF6740262543ACD06ull; // PLAYER::GET_PLAYER_WANTED_LEVEL (h)->i32
constexpr uint64_t kNatCreateVolumeByHash       = 0xE5062379AFDFDD05ull; // VOLUME::_CREATE_VOLUME_BY_HASH (u32,v3,v3,v3)->i32
constexpr uint64_t kNatSetVolumeCoords          = 0x9EA3CC21ABE47A89ull; // VOLUME::SET_VOLUME_COORDS (i32,v3)->b
constexpr uint64_t kNatDoesVolumeExist          = 0x124CCD5C6D5872F4ull; // VOLUME::DOES_VOLUME_EXIST (i32)->b
constexpr uint64_t kNatDeleteVolume             = 0xA3B9C5ACBC079810ull; // VOLUME::DELETE_VOLUME (i32)->void
constexpr uint64_t kNatCreateItemset            = 0xCCDFF9A55E50E9F7ull; // ITEMSETS::CREATE_ITEMSET (b)->i32
constexpr uint64_t kNatIsItemsetValid           = 0xAC10A3892CF89A2Eull; // ITEMSETS::IS_ITEMSET_VALID (i32)->b
constexpr uint64_t kNatClearItemset             = 0xF6411EB9DF5B40F1ull; // ITEMSETS::_CLEAR_ITEMSET (i32)->void
constexpr uint64_t kNatGetItemsetSize           = 0x539FE756AA0D1C8Aull; // ITEMSETS::GET_ITEMSET_SIZE (i32)->i32
constexpr uint64_t kNatGetIndexedItemInItemset  = 0xF05489EDD8A5D1D3ull; // ITEMSETS::GET_INDEXED_ITEM_IN_ITEMSET (i32,i32)->i32
constexpr uint64_t kNatDestroyItemset           = 0xEFAB646D8ED43960ull; // ITEMSETS::DESTROY_ITEMSET (i32)->void
constexpr uint64_t kNatGetEntityFromItem        = 0x2B1050F111FB3F50ull; // MISC::_GET_ENTITY_FROM_ITEM (i32)->h

using SubmitCrimeFn         = void(__fastcall*)(void* report, void* extra);
using BlamePedFn            = void(__fastcall*)(void* crime_event, void* target_ped);
using InvCheckFn            = uint8_t(__fastcall*)(void* target_ped);
using FindPlayerPedFn       = void*(__fastcall*)();
using ResolveEntityHandleFn = void*(__fastcall*)(const vise::NativeHandle* handle);

vise::Host    g_host{};
vise_handle_t g_hook_submit{};
vise_handle_t g_hook_blame{};
vise_handle_t g_hook_inv{};
vise_handle_t g_tick_handle{};

SubmitCrimeFn g_orig_submit_crime_raw = nullptr;
BlamePedFn    g_orig_blame_ped_raw    = nullptr;
InvCheckFn    g_orig_inv_check_raw    = nullptr;

std::atomic<SubmitCrimeFn>         g_orig_submit_crime{nullptr};
std::atomic<BlamePedFn>            g_orig_blame_ped{nullptr};
std::atomic<InvCheckFn>            g_orig_inv_check{nullptr};
std::atomic<FindPlayerPedFn>       g_find_player_ped{nullptr};
std::atomic<ResolveEntityHandleFn> g_resolve_entity_ptr{nullptr};

std::atomic<uint64_t> g_image_base{0u};
std::atomic<uint64_t> g_image_size{0u};
std::atomic<uint64_t> g_nat_vise_is_mission_active{0u}; // Dynamically resolved: VISE::_IS_MISSION_ACTIVE

std::atomic<bool>     g_shutting_down{false};
std::atomic<int32_t>  g_active_hook_calls{0};
std::atomic<uint32_t> g_tick_in_flight{0u};

struct ActiveHookScope {
    ActiveHookScope() noexcept  { g_active_hook_calls.fetch_add(1, std::memory_order_acq_rel); }
    ~ActiveHookScope() noexcept { g_active_hook_calls.fetch_sub(1, std::memory_order_acq_rel); }
};

struct ActiveTickScope {
    ActiveTickScope() noexcept  { g_tick_in_flight.fetch_add(1u, std::memory_order_acq_rel); }
    ~ActiveTickScope() noexcept { g_tick_in_flight.fetch_sub(1u, std::memory_order_release); }
};

// Config knobs (loaded from InnocentBystander.ini, read atomically from hooks/tick).
struct Config {
    std::atomic<bool>     enabled{true};
    std::atomic<int>      toggle_vk{0}; // NONE by default (configurable in InnocentBystander.ini)
    std::atomic<bool>     debug_log{false};
    std::atomic<uint64_t> offense_grace_ms{8000u};
    std::atomic<bool>     protect_only_when_clean{true};
    std::atomic<bool>     disable_in_missions{true};
    std::atomic<bool>     aim_counts_as_offense{false};
    std::atomic<float>    collision_speed_mps{14.0f}; // ~50 km/h (reckless driving only)
    std::atomic<bool>     allow_self_defense{true};
    std::atomic<uint64_t> self_defense_window_ms{15000u};
    std::atomic<bool>     allow_good_samaritan{true};
    std::atomic<uint64_t> good_samaritan_window_ms{12000u};
    std::atomic<float>    good_samaritan_radius_m{65.0f};
};

Config      g_cfg{};
PolicyState g_PlayerState{};

PolicyConfigSnapshot snapshot_policy_config() noexcept
{
    PolicyConfigSnapshot snap{};
    snap.enabled                  = g_cfg.enabled.load(std::memory_order_relaxed);
    snap.protect_only_when_clean  = g_cfg.protect_only_when_clean.load(std::memory_order_relaxed);
    snap.disable_in_missions      = g_cfg.disable_in_missions.load(std::memory_order_relaxed);
    snap.offense_grace_ms         = g_cfg.offense_grace_ms.load(std::memory_order_relaxed);
    snap.allow_self_defense       = g_cfg.allow_self_defense.load(std::memory_order_relaxed);
    snap.self_defense_window_ms   = g_cfg.self_defense_window_ms.load(std::memory_order_relaxed);
    snap.allow_good_samaritan     = g_cfg.allow_good_samaritan.load(std::memory_order_relaxed);
    snap.good_samaritan_window_ms = g_cfg.good_samaritan_window_ms.load(std::memory_order_relaxed);
    return snap;
}

// Script-tick-only transition, hit-edge & reused scan resources (Rule 4: never leak volumes/itemsets).
vise::NativeHandle g_tracked_player_ped{};
vise::NativeHandle g_tracked_player_veh{};
vise::NativeHandle g_prev_damager_handle{};
vise::NativeHandle g_prev_veh_damager_handle{};
int32_t            g_prev_player_hp       = -1;
int32_t            g_scan_volume          = -1;
int32_t            g_scan_itemset         = 0;
float              g_scan_volume_radius   = 0.0f;
uint64_t           g_next_threat_scan_ms  = 0u;

// Hotkey polling state.
std::atomic<uint64_t> g_last_key_poll_ms{0u};
std::atomic<bool>     g_toggle_was_down{false};

// Telemetry counters.
std::atomic<uint64_t> g_suppressed_submit{0u};
std::atomic<uint64_t> g_suppressed_blame{0u};
std::atomic<uint64_t> g_suppressed_inv{0u};
std::atomic<uint64_t> g_self_defense_hits{0u};
std::atomic<uint64_t> g_good_samaritan_hits{0u};

std::mutex g_log_mutex;
FILE*      g_log_file = nullptr;

// ---- File & host logging ----------------------------------------------------------------------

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
    if (len == 0 || len >= std::size(path)) {
        return L".\\";
    }
    std::wstring full(path, len);
    const size_t slash = full.find_last_of(L"\\/");
    if (slash == std::wstring::npos) {
        return L".\\";
    }
    return full.substr(0, slash + 1);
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

    if (mirror_to_host && !g_shutting_down.load(std::memory_order_acquire) && g_host) {
        std::string prefixed = "[InnocentBystander] ";
        prefixed += body;
        g_host.log(level, prefixed);
    }
}

// ---- INI configuration ------------------------------------------------------------------------

std::string trim_upper(std::string_view sv)
{
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.front())))
        sv.remove_prefix(1);
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.back())))
        sv.remove_suffix(1);
    std::string out;
    out.reserve(sv.size());
    for (char c : sv)
        out.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
    return out;
}

int parse_vk_name(std::string_view raw, std::string& canonical_out)
{
    const std::string s = trim_upper(raw);
    if (s.empty() || s == "NONE" || s == "OFF" || s == "0") {
        canonical_out = "NONE";
        return 0;
    }
    if (s == "PAGEDOWN" || s == "PGDN")     { canonical_out = "PAGEDOWN";   return VK_NEXT; }
    if (s == "PAGEUP" || s == "PGUP")       { canonical_out = "PAGEUP";     return VK_PRIOR; }
    if (s == "SCROLLLOCK" || s == "SCROLL") { canonical_out = "SCROLLLOCK"; return VK_SCROLL; }
    if (s == "END")                         { canonical_out = "END";        return VK_END; }
    if (s == "PAUSE")                       { canonical_out = "PAUSE";      return VK_PAUSE; }
    if (s == "HOME")                        { canonical_out = "HOME";       return VK_HOME; }
    if (s == "DELETE" || s == "DEL")        { canonical_out = "DELETE";     return VK_DELETE; }

    if (s.size() >= 2 && s[0] == 'F') {
        char* endp = nullptr;
        const long fn = std::strtol(s.c_str() + 1, &endp, 10);
        if (endp && *endp == '\0' && fn >= 1 && fn <= 24) {
            canonical_out = s;
            return VK_F1 + static_cast<int>(fn - 1);
        }
    }

    if (s.size() > 2 && s[0] == '0' && s[1] == 'X') {
        char* endp = nullptr;
        const unsigned long vk = std::strtoul(s.c_str() + 2, &endp, 16);
        if (endp && *endp == '\0' && vk > 0 && vk <= 0xFE) {
            canonical_out = s;
            return static_cast<int>(vk);
        }
    }

    canonical_out = "NONE (fallback)";
    return 0;
}

float read_ini_float(const std::wstring& ini_path, const wchar_t* section,
                     const wchar_t* key, float def_val, float min_val, float max_val)
{
    wchar_t buf[64] = {};
    wchar_t def_buf[64] = {};
    std::swprintf(def_buf, std::size(def_buf), L"%.4f", static_cast<double>(def_val));
    GetPrivateProfileStringW(section, key, def_buf, buf, static_cast<DWORD>(std::size(buf)), ini_path.c_str());
    wchar_t* endp = nullptr;
    const double parsed = std::wcstod(buf, &endp);
    if (!endp || endp == buf || !std::isfinite(parsed)) {
        return def_val;
    }
    return std::clamp(static_cast<float>(parsed), min_val, max_val);
}

void load_config(const std::wstring& ini_path)
{
    const bool  enabled        = GetPrivateProfileIntW(L"General", L"Enabled", 1, ini_path.c_str()) != 0;
    const bool  debug_log      = GetPrivateProfileIntW(L"General", L"DebugLog", 0, ini_path.c_str()) != 0;
    const float grace_sec      = read_ini_float(ini_path, L"General", L"OffenseGraceSec", 8.0f, 0.5f, 60.0f);
    const bool  only_clean     = GetPrivateProfileIntW(L"General", L"ProtectOnlyWhenClean", 1, ini_path.c_str()) != 0;
    const bool  no_missions    = GetPrivateProfileIntW(L"General", L"DisableInMissions", 1, ini_path.c_str()) != 0;
    const bool  aim_offense    = GetPrivateProfileIntW(L"General", L"AimCountsAsOffense", 0, ini_path.c_str()) != 0;
    const float coll_speed     = read_ini_float(ini_path, L"General", L"CollisionSpeedMps", 14.0f, 0.5f, 100.0f);
    const bool  self_def       = GetPrivateProfileIntW(L"General", L"AllowSelfDefense", 1, ini_path.c_str()) != 0;
    const float self_def_sec   = read_ini_float(ini_path, L"General", L"SelfDefenseWindowSec", 15.0f, 1.0f, 120.0f);
    const bool  good_sam       = GetPrivateProfileIntW(L"General", L"AllowGoodSamaritan", 1, ini_path.c_str()) != 0;
    const float good_sam_sec   = read_ini_float(ini_path, L"General", L"GoodSamaritanWindowSec", 12.0f, 1.0f, 60.0f);
    const float good_sam_rad   = read_ini_float(ini_path, L"General", L"GoodSamaritanRadiusM", 65.0f, 10.0f, 120.0f);

    wchar_t key_w[64] = {};
    GetPrivateProfileStringW(L"General", L"ToggleKey", L"NONE", key_w, static_cast<DWORD>(std::size(key_w)), ini_path.c_str());
    char key_utf8[64] = {};
    WideCharToMultiByte(CP_UTF8, 0, key_w, -1, key_utf8, static_cast<int>(sizeof(key_utf8) - 1), nullptr, nullptr);

    std::string key_label;
    const int vk = parse_vk_name(key_utf8, key_label);

    g_cfg.enabled.store(enabled, std::memory_order_relaxed);
    g_cfg.toggle_vk.store(vk, std::memory_order_relaxed);
    g_cfg.debug_log.store(debug_log, std::memory_order_relaxed);
    g_cfg.offense_grace_ms.store(static_cast<uint64_t>(grace_sec * 1000.0f), std::memory_order_relaxed);
    g_cfg.protect_only_when_clean.store(only_clean, std::memory_order_relaxed);
    g_cfg.disable_in_missions.store(no_missions, std::memory_order_relaxed);
    g_cfg.aim_counts_as_offense.store(aim_offense, std::memory_order_relaxed);
    g_cfg.collision_speed_mps.store(coll_speed, std::memory_order_relaxed);
    g_cfg.allow_self_defense.store(self_def, std::memory_order_relaxed);
    g_cfg.self_defense_window_ms.store(static_cast<uint64_t>(self_def_sec * 1000.0f), std::memory_order_relaxed);
    g_cfg.allow_good_samaritan.store(good_sam, std::memory_order_relaxed);
    g_cfg.good_samaritan_window_ms.store(static_cast<uint64_t>(good_sam_sec * 1000.0f), std::memory_order_relaxed);
    g_cfg.good_samaritan_radius_m.store(good_sam_rad, std::memory_order_relaxed);

    log_line(VISE_LOG_INFO, true,
             "config: Enabled=%d ToggleKey=%s(0x%02X) Grace=%.1fs CleanOnly=%d NoMissions=%d AimOff=%d CollSpeed=%.1f SelfDef=%d(%.1fs) GoodSam=%d(%.1fs,%.0fm) Debug=%d",
             enabled ? 1 : 0, key_label.c_str(), vk,
             static_cast<double>(grace_sec), only_clean ? 1 : 0, no_missions ? 1 : 0,
             aim_offense ? 1 : 0, static_cast<double>(coll_speed),
             self_def ? 1 : 0, static_cast<double>(self_def_sec),
             good_sam ? 1 : 0, static_cast<double>(good_sam_sec), static_cast<double>(good_sam_rad),
             debug_log ? 1 : 0);
}

// ---- Memory & signature verification ----------------------------------------------------------

bool is_readable_range(uint64_t addr, size_t len)
{
    if (addr < 0x10000ull || len == 0)
        return false;
    uint64_t cur = addr;
    const uint64_t end = addr + len;
    if (end < cur)
        return false;
    while (cur < end) {
        MEMORY_BASIC_INFORMATION mbi{};
        if (VirtualQuery(reinterpret_cast<LPCVOID>(cur), &mbi, sizeof(mbi)) != sizeof(mbi))
            return false;
        if (mbi.State != MEM_COMMIT)
            return false;
        const DWORD prot = mbi.Protect;
        if ((prot & (PAGE_GUARD | PAGE_NOACCESS)) != 0)
            return false;
        const DWORD base_prot = prot & 0xFFu;
        const bool readable =
            base_prot == PAGE_READONLY ||
            base_prot == PAGE_READWRITE ||
            base_prot == PAGE_WRITECOPY ||
            base_prot == PAGE_EXECUTE_READ ||
            base_prot == PAGE_EXECUTE_READWRITE ||
            base_prot == PAGE_EXECUTE_WRITECOPY;
        if (!readable)
            return false;
        const uint64_t region_end = reinterpret_cast<uint64_t>(mbi.BaseAddress) + mbi.RegionSize;
        if (region_end <= cur)
            return false;
        cur = region_end;
    }
    return true;
}

// Zero-syscall runtime SEH safe read helper (<10 ns, zero C++ unwind objects).
// VirtualQuery under VODKA's sparse VAD tree costs ~3-4 ms per call and is strictly init-only.
inline bool is_canonical_user_addr(uint64_t addr, size_t len) noexcept
{
    if (addr < 0x10000ull || len == 0u || addr > 0x00007FFFFFFFFFFFull)
        return false;
    const uint64_t end = addr + len;
    return end >= addr && end <= 0x00007FFFFFFF0000ull;
}

template <typename T>
bool safe_read_pod(uint64_t addr, T& out) noexcept
{
    static_assert(std::is_trivially_copyable_v<T>);
    if (!is_canonical_user_addr(addr, sizeof(T)))
        return false;
    __try {
        std::memcpy(&out, reinterpret_cast<const void*>(addr), sizeof(T));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool verify_signature(const char* name, uint64_t rva, std::span<const uint8_t> expected)
{
    const uint64_t image_base = g_image_base.load(std::memory_order_acquire);
    const uint64_t image_size = g_image_size.load(std::memory_order_acquire);
    if (image_base == 0u || rva >= image_size || expected.size() > image_size - rva) {
        log_line(VISE_LOG_WARN, true, "signature check failed: %s RVA 0x%llX out of image range", name, rva);
        return false;
    }
    const uint64_t addr = image_base + rva;
    if (!is_readable_range(addr, expected.size())) {
        log_line(VISE_LOG_WARN, true, "signature check failed: %s @ 0x%llX unreadable", name, addr);
        return false;
    }
    const auto* actual = reinterpret_cast<const uint8_t*>(addr);
    if (std::memcmp(actual, expected.data(), expected.size()) != 0) {
        char got_hex[96] = {};
        size_t pos = 0;
        for (size_t i = 0; i < expected.size() && pos + 4 < sizeof(got_hex); ++i) {
            const int n = std::snprintf(got_hex + pos, sizeof(got_hex) - pos, "%s%02X",
                                        i ? " " : "", actual[i]);
            if (n <= 0) break;
            const size_t rem = sizeof(got_hex) - 1u - pos;
            pos += (static_cast<size_t>(n) < rem) ? static_cast<size_t>(n) : rem;
        }
        log_line(VISE_LOG_WARN, true,
                 "signature mismatch at %s (RVA 0x%llX): got [%s] — staying inert for safety",
                 name, rva, got_hex);
        return false;
    }
    return true;
}

// ---- Hotkey polling ---------------------------------------------------------------------------

bool is_game_foreground()
{
    const HWND fg = GetForegroundWindow();
    if (!fg)
        return false;
    DWORD pid = 0;
    GetWindowThreadProcessId(fg, &pid);
    return pid == GetCurrentProcessId();
}

void poll_toggle_hotkey()
{
    const int vk = g_cfg.toggle_vk.load(std::memory_order_relaxed);
    if (vk <= 0)
        return;
    const uint64_t now = GetTickCount64();
    uint64_t prev = g_last_key_poll_ms.load(std::memory_order_relaxed);
    if (now - prev < 32u)
        return;
    if (!g_last_key_poll_ms.compare_exchange_strong(prev, now, std::memory_order_relaxed))
        return;

    const bool down = is_game_foreground() && ((GetAsyncKeyState(vk) & 0x8000) != 0);
    const bool was_down = g_toggle_was_down.exchange(down, std::memory_order_relaxed);
    if (down && !was_down) {
        const bool next = !g_cfg.enabled.load(std::memory_order_relaxed);
        g_cfg.enabled.store(next, std::memory_order_relaxed);
        log_line(VISE_LOG_INFO, true, "live toggle -> %s", next ? "ENABLED" : "DISABLED");
    }
}

// ---- Pool resolution helpers (verified against CLawManager::SubmitCrime 0x01DD72B0) -----------

void* resolve_ped_pool_handle(uint32_t handle)
{
    if (handle == 0u || handle == kInvalidPoolHandle)
        return nullptr;
    const uint32_t index = handle & kInvalidPoolHandle;
    if (index == kInvalidPoolHandle)
        return nullptr;

    const uint64_t image_base = g_image_base.load(std::memory_order_acquire);
    if (image_base == 0u)
        return nullptr;

    const uint8_t* pool = nullptr;
    if (!safe_read_pod(image_base + kRvaPedPoolPtr, pool) || !pool)
        return nullptr;

    const uint64_t pool_addr = reinterpret_cast<uint64_t>(pool);
    const uint32_t* flags_table = nullptr;
    uint32_t active_mask = 0u;
    uint8_t* base_arr = nullptr;
    uint32_t stride = 0u;
    if (!safe_read_pod(pool_addr + 0x28u, flags_table) || !flags_table ||
        !safe_read_pod(pool_addr + 0x30u, active_mask) ||
        !safe_read_pod(pool_addr + 0x00u, base_arr) || !base_arr ||
        !safe_read_pod(pool_addr + 0x08u, stride) || stride == 0u) {
        return nullptr;
    }

    const uint64_t flag_base   = reinterpret_cast<uint64_t>(flags_table);
    const uint64_t flag_offset = static_cast<uint64_t>(index) * sizeof(uint32_t);
    if (flag_base > UINT64_MAX - flag_offset)
        return nullptr;
    uint32_t slot_flags = 0u;
    if (!safe_read_pod(flag_base + flag_offset, slot_flags))
        return nullptr;

    if ((active_mask & ~slot_flags) != 0u)
        return nullptr;

    // Exact generation check verified in game_scarlett_master.exe 0x01DD72EA..0x01DD72F8:
    //   and r8d, 0xFFFE0000 ; and r9d, 0x07FE0000 ; cmp r9d, r8d
    if ((slot_flags & 0x07FE0000u) != (handle & 0xFFFE0000u))
        return nullptr;

    const uint64_t arr_base    = reinterpret_cast<uint64_t>(base_arr);
    const uint64_t elem_offset = static_cast<uint64_t>(index) * static_cast<uint64_t>(stride);
    if (arr_base > UINT64_MAX - elem_offset || !is_canonical_user_addr(arr_base + elem_offset, sizeof(void*)))
        return nullptr;

    return base_arr + static_cast<size_t>(elem_offset);
}

void* resolve_entity_pool_handle(uint32_t handle)
{
    if (handle == 0u || handle == kInvalidPoolHandle)
        return nullptr;
    const uint32_t index = handle & kInvalidPoolHandle;
    if (index == kInvalidPoolHandle)
        return nullptr;

    const uint64_t image_base = g_image_base.load(std::memory_order_acquire);
    if (image_base == 0u)
        return nullptr;

    const uint32_t pool_idx = (handle >> 17u) & 0x1Fu;
    const uint64_t table_entry_addr =
        image_base + kRvaEntityPoolTable + static_cast<uint64_t>(pool_idx) * sizeof(const uint8_t*);
    const uint8_t* pool = nullptr;
    if (!safe_read_pod(table_entry_addr, pool) || !pool)
        return nullptr;

    const uint64_t pool_addr = reinterpret_cast<uint64_t>(pool);
    const uint32_t* flags_table = nullptr;
    uint32_t active_mask = 0u;
    uint8_t* base_arr = nullptr;
    uint32_t stride = 0u;
    if (!safe_read_pod(pool_addr + 0x28u, flags_table) || !flags_table ||
        !safe_read_pod(pool_addr + 0x30u, active_mask) ||
        !safe_read_pod(pool_addr + 0x00u, base_arr) || !base_arr ||
        !safe_read_pod(pool_addr + 0x08u, stride) || stride == 0u) {
        return nullptr;
    }

    const uint64_t flag_base   = reinterpret_cast<uint64_t>(flags_table);
    const uint64_t flag_offset = static_cast<uint64_t>(index) * sizeof(uint32_t);
    if (flag_base > UINT64_MAX - flag_offset)
        return nullptr;
    uint32_t slot_flags = 0u;
    if (!safe_read_pod(flag_base + flag_offset, slot_flags))
        return nullptr;

    const uint32_t slot_gen    = (slot_flags >> 17u) & 0x3FFu;
    const uint32_t handle_gen  = handle >> 22u;
    if (slot_gen != handle_gen)
        return nullptr;

    if ((slot_flags & active_mask) != active_mask)
        return nullptr;

    const uint64_t arr_base    = reinterpret_cast<uint64_t>(base_arr);
    const uint64_t elem_offset = static_cast<uint64_t>(index) * static_cast<uint64_t>(stride);
    if (arr_base > UINT64_MAX - elem_offset || !is_canonical_user_addr(arr_base + elem_offset, sizeof(void*)))
        return nullptr;

    return base_arr + static_cast<size_t>(elem_offset);
}

bool is_always_pass_submit_caller(uint64_t ret_addr)
{
    const uint64_t image_base = g_image_base.load(std::memory_order_acquire);
    const uint64_t image_size = g_image_size.load(std::memory_order_acquire);
    if (image_base == 0u || ret_addr < image_base || ret_addr >= image_base + image_size)
        return false;
    const uint64_t rva = ret_addr - image_base;
    if (rva >= kCallerSetWantedStart && rva <= kCallerSetWantedEnd)
        return true;
    if (rva >= kCallerReportCrimeStart && rva <= kCallerReportCrimeEnd)
        return true;
    if (rva >= kCallerVehTheftStart && rva <= kCallerVehTheftEnd)
        return true;
    return false;
}

// ---- Native invocation helpers (script tick thread only) --------------------------------------

bool call_native_void_h(uint64_t hash, vise::NativeHandle h)
{
    vise::NativeCall c{};
    c.push_handle(h);
    return g_host.invoke_native(hash, c) == VISE_OK;
}

bool call_native_void_i32(uint64_t hash, int32_t a0)
{
    vise::NativeCall c{};
    c.push_i32(a0);
    return g_host.invoke_native(hash, c) == VISE_OK;
}

bool call_native_bool0(uint64_t hash, bool& out)
{
    vise::NativeCall c{};
    if (g_host.invoke_native(hash, c) != VISE_OK)
        return false;
    out = c.return_bool();
    return true;
}

bool call_native_bool_i32(uint64_t hash, int32_t a0, bool& out)
{
    vise::NativeCall c{};
    c.push_i32(a0);
    if (g_host.invoke_native(hash, c) != VISE_OK)
        return false;
    out = c.return_bool();
    return true;
}

bool call_native_bool_i32_out_handle(uint64_t hash, int32_t a0, vise::NativeHandle& out_handle)
{
    out_handle = {};
    vise::NativeCall c{};
    c.push_i32(a0);
    c.push_u64(reinterpret_cast<uint64_t>(&out_handle));
    if (g_host.invoke_native(hash, c) != VISE_OK)
        return false;
    return c.return_bool() && out_handle.valid();
}

bool call_native_bool_h(uint64_t hash, vise::NativeHandle h, bool& out)
{
    vise::NativeCall c{};
    c.push_handle(h);
    if (g_host.invoke_native(hash, c) != VISE_OK)
        return false;
    out = c.return_bool();
    return true;
}

bool call_native_bool_h_i32(uint64_t hash, vise::NativeHandle h, int32_t a1, bool& out)
{
    vise::NativeCall c{};
    c.push_handle(h);
    c.push_i32(a1);
    if (g_host.invoke_native(hash, c) != VISE_OK)
        return false;
    out = c.return_bool();
    return true;
}

bool call_native_bool_h_i32_i32(uint64_t hash, vise::NativeHandle h, int32_t a1, int32_t a2, bool& out)
{
    vise::NativeCall c{};
    c.push_handle(h);
    c.push_i32(a1);
    c.push_i32(a2);
    if (g_host.invoke_native(hash, c) != VISE_OK)
        return false;
    out = c.return_bool();
    return true;
}

bool call_native_bool_h_u64_u64(uint64_t hash, vise::NativeHandle h, uint64_t a1, uint64_t a2, bool& out)
{
    vise::NativeCall c{};
    c.push_handle(h);
    c.push_u64(a1);
    c.push_u64(a2);
    if (g_host.invoke_native(hash, c) != VISE_OK)
        return false;
    out = c.return_bool();
    return true;
}

bool call_native_bool_h_h_i32_f32(uint64_t hash, vise::NativeHandle h0, vise::NativeHandle h1,
                                  int32_t a2, float a3, bool& out)
{
    vise::NativeCall c{};
    c.push_handle(h0);
    c.push_handle(h1);
    c.push_i32(a2);
    c.push_f32(a3);
    if (g_host.invoke_native(hash, c) != VISE_OK)
        return false;
    out = c.return_bool();
    return true;
}

bool call_native_i32_0(uint64_t hash, int32_t& out)
{
    vise::NativeCall c{};
    if (g_host.invoke_native(hash, c) != VISE_OK)
        return false;
    out = c.return_i32();
    return true;
}

bool call_native_i32_bool(uint64_t hash, bool a0, int32_t& out)
{
    vise::NativeCall c{};
    c.push_bool(a0);
    if (g_host.invoke_native(hash, c) != VISE_OK)
        return false;
    out = c.return_i32();
    return true;
}

bool call_native_i32_i32(uint64_t hash, int32_t a0, int32_t& out)
{
    vise::NativeCall c{};
    c.push_i32(a0);
    if (g_host.invoke_native(hash, c) != VISE_OK)
        return false;
    out = c.return_i32();
    return true;
}

bool call_native_i32_i32_i32(uint64_t hash, int32_t a0, int32_t a1, int32_t& out)
{
    vise::NativeCall c{};
    c.push_i32(a0);
    c.push_i32(a1);
    if (g_host.invoke_native(hash, c) != VISE_OK)
        return false;
    out = c.return_i32();
    return true;
}

bool call_native_i32_i32_i32_i32(uint64_t hash, int32_t a0, int32_t a1, int32_t a2, int32_t& out)
{
    vise::NativeCall c{};
    c.push_i32(a0);
    c.push_i32(a1);
    c.push_i32(a2);
    if (g_host.invoke_native(hash, c) != VISE_OK)
        return false;
    out = c.return_i32();
    return true;
}

bool call_native_i32_h(uint64_t hash, vise::NativeHandle h, int32_t& out)
{
    vise::NativeCall c{};
    c.push_handle(h);
    if (g_host.invoke_native(hash, c) != VISE_OK)
        return false;
    out = c.return_i32();
    return true;
}

bool call_native_f32_h(uint64_t hash, vise::NativeHandle h, float& out)
{
    vise::NativeCall c{};
    c.push_handle(h);
    if (g_host.invoke_native(hash, c) != VISE_OK)
        return false;
    out = c.return_f32();
    return true;
}

bool call_native_handle0(uint64_t hash, vise::NativeHandle& out)
{
    vise::NativeCall c{};
    if (g_host.invoke_native(hash, c) != VISE_OK)
        return false;
    out = c.return_handle();
    return true;
}

bool call_native_handle_i32(uint64_t hash, int32_t a0, vise::NativeHandle& out)
{
    vise::NativeCall c{};
    c.push_i32(a0);
    if (g_host.invoke_native(hash, c) != VISE_OK)
        return false;
    out = c.return_handle();
    return true;
}

bool call_native_handle_h(uint64_t hash, vise::NativeHandle h, vise::NativeHandle& out)
{
    vise::NativeCall c{};
    c.push_handle(h);
    if (g_host.invoke_native(hash, c) != VISE_OK)
        return false;
    out = c.return_handle();
    return true;
}

bool call_native_handle_h_bool(uint64_t hash, vise::NativeHandle h, bool a1, vise::NativeHandle& out)
{
    vise::NativeCall c{};
    c.push_handle(h);
    c.push_bool(a1);
    if (g_host.invoke_native(hash, c) != VISE_OK)
        return false;
    out = c.return_handle();
    return true;
}

bool call_native_vec3_h_bool(uint64_t hash, vise::NativeHandle h, bool alive_only, vise::Vec3& out)
{
    vise::NativeCall c{};
    c.push_handle(h);
    c.push_bool(alive_only);
    if (g_host.invoke_native(hash, c) != VISE_OK)
        return false;
    out = c.return_vec3();
    return std::isfinite(out.x) && std::isfinite(out.y) && std::isfinite(out.z);
}

// ---- Transition reset & scan resource hygiene (Rule 4) ----------------------------------------

void destroy_scan_resources(bool allow_natives)
{
    if (allow_natives && g_host) {
        if (g_scan_itemset != 0 && g_scan_itemset != -1) {
            bool valid = false;
            if (call_native_bool_i32(kNatIsItemsetValid, g_scan_itemset, valid) && valid) {
                call_native_void_i32(kNatClearItemset, g_scan_itemset);
                call_native_void_i32(kNatDestroyItemset, g_scan_itemset);
            }
        }
        if (g_scan_volume != -1 && g_scan_volume != 0) {
            bool exists = false;
            if (call_native_bool_i32(kNatDoesVolumeExist, g_scan_volume, exists) && exists) {
                call_native_void_i32(kNatDeleteVolume, g_scan_volume);
            }
        }
    }
    g_scan_itemset       = 0;
    g_scan_volume        = -1;
    g_scan_volume_radius = 0.0f;
}

void reset_player_state(bool allow_natives = false)
{
    g_PlayerState.reset();
    destroy_scan_resources(allow_natives);
    g_tracked_player_ped      = {};
    g_tracked_player_veh      = {};
    g_prev_damager_handle     = {};
    g_prev_veh_damager_handle = {};
    g_prev_player_hp          = -1;
    g_next_threat_scan_ms     = 0u;
}

bool ensure_scan_resources(vise::Vec3 center, float radius)
{
    if (g_scan_volume != -1 && g_scan_volume != 0 && std::fabs(g_scan_volume_radius - radius) > 0.5f) {
        destroy_scan_resources(true);
    }

    if (g_scan_volume != -1 && g_scan_volume != 0) {
        bool exists = false;
        if (!call_native_bool_i32(kNatDoesVolumeExist, g_scan_volume, exists) || !exists) {
            g_scan_volume = -1;
        }
    }

    if (g_scan_volume == -1 || g_scan_volume == 0) {
        vise::NativeCall c{};
        c.push_u32(kVolSphereHash);
        c.push_vec3(center);
        c.push_vec3({0.0f, 0.0f, 0.0f});
        c.push_vec3({radius, radius, radius});
        if (g_host.invoke_native(kNatCreateVolumeByHash, c) == VISE_OK) {
            const int32_t v = c.return_i32();
            if (v != 0 && v != -1) {
                g_scan_volume = v;
                g_scan_volume_radius = radius;
            }
        }
    } else {
        vise::NativeCall c{};
        c.push_i32(g_scan_volume);
        c.push_vec3(center);
        g_host.invoke_native(kNatSetVolumeCoords, c);
    }

    if (g_scan_itemset != 0 && g_scan_itemset != -1) {
        bool valid = false;
        if (!call_native_bool_i32(kNatIsItemsetValid, g_scan_itemset, valid) || !valid) {
            g_scan_itemset = 0;
        }
    }

    if (g_scan_itemset == 0 || g_scan_itemset == -1) {
        int32_t iset = 0;
        if (call_native_i32_bool(kNatCreateItemset, true, iset) && iset != 0 && iset != -1) {
            g_scan_itemset = iset;
        }
    }

    if (g_scan_volume == -1 || g_scan_volume == 0 || g_scan_itemset == 0 || g_scan_itemset == -1) {
        // Avoid leaking a half-initialized volume or itemset if only one allocation succeeded.
        destroy_scan_resources(true);
        return false;
    }
    return true;
}

// ---- Self-defense & Good Samaritan observers (script tick thread only) ------------------------

void observe_entity_damager(vise::NativeHandle target_ent,
                            vise::NativeHandle player_ped,
                            void* player_ptr,
                            uint64_t now_ms,
                            ResolveEntityHandleFn resolve_entity_ptr,
                            vise::NativeHandle& prev_damager_handle,
                            bool hp_dropped)
{
    vise::NativeHandle damager{};
    if (!call_native_handle_h(kNatGetLastEntityToDamage, target_ent, damager) ||
        !damager.valid() || damager == player_ped || damager == target_ent) {
        prev_damager_handle = {};
        return;
    }

    const bool new_damager = (damager != prev_damager_handle);
    if (!new_damager && !hp_dropped) {
        return;
    }

    bool dmg_exists = false;
    if (call_native_bool_h(kNatDoesEntityExist, damager, dmg_exists) && dmg_exists) {
        bool recorded = false;
        void* dmg_ptr = resolve_entity_ptr(&damager);
        if (dmg_ptr && dmg_ptr != player_ptr) {
            g_PlayerState.attackers.record(reinterpret_cast<uint64_t>(dmg_ptr), now_ms);
            recorded = true;
        }

        // If the damager is a vehicle (e.g. an NPC rammed the player or player's car),
        // also record its driver so fighting back against the driver counts as self-defense.
        bool dmg_is_veh = false;
        if (call_native_bool_h(kNatIsEntityAVehicle, damager, dmg_is_veh) && dmg_is_veh) {
            vise::NativeHandle drv{};
            if (call_native_handle_h(kNatGetDriverOfVehicle, damager, drv) &&
                drv.valid() && drv != player_ped) {
                bool drv_exists = false;
                if (call_native_bool_h(kNatDoesEntityExist, drv, drv_exists) && drv_exists) {
                    void* drv_ptr = resolve_entity_ptr(&drv);
                    if (drv_ptr && drv_ptr != player_ptr) {
                        g_PlayerState.attackers.record(reinterpret_cast<uint64_t>(drv_ptr), now_ms);
                        recorded = true;
                    }
                }
            }
        }

        if (recorded) {
            if (call_native_void_h(kNatClearEntityLastDamage, target_ent)) {
                prev_damager_handle = {};
                return;
            }
        }
    }

    prev_damager_handle = damager;
}

bool is_valid_living_human_npc(vise::NativeHandle h,
                               vise::NativeHandle player_ped,
                               vise::NativeHandle partner_ped)
{
    if (!h.valid() || h == player_ped || (partner_ped.valid() && h == partner_ped))
        return false;
    bool b = false;
    if (!call_native_bool_h(kNatDoesEntityExist, h, b) || !b)
        return false;
    if (!call_native_bool_h(kNatIsEntityAPed, h, b) || !b)
        return false;
    if (!call_native_bool_h(kNatIsEntityDead, h, b) || b)
        return false;
    if (call_native_bool_h(kNatIsPedDeadOrDying, h, b) && b)
        return false;
    if (call_native_bool_h(kNatIsPedAPlayer, h, b) && b)
        return false;
    if (!call_native_bool_h(kNatIsPedHuman, h, b) || !b)
        return false;
    return true;
}

void observe_player_aim_targets(int32_t player_idx,
                                vise::NativeHandle player_ped,
                                uint64_t now_ms,
                                const PolicyConfigSnapshot& pol_cfg,
                                ResolveEntityHandleFn resolve_entity)
{
    bool aiming_cop = false;
    bool aiming_innocent = false;
    vise::NativeHandle partner_ped{};
    call_native_handle0(kNatGetPartnerPed, partner_ped);

    auto inspect_aim_handle = [&](vise::NativeHandle h) {
        if (!h.valid() || h == player_ped || (partner_ped.valid() && h == partner_ped))
            return;
        bool b = false;
        if (!call_native_bool_h(kNatDoesEntityExist, h, b) || !b)
            return;
        if (!call_native_bool_h(kNatIsEntityAPed, h, b) || !b)
            return;
        if (call_native_bool_h(kNatIsEntityDead, h, b) && b)
            return;
        if (call_native_bool_h(kNatIsPedACop, h, b) && b) {
            aiming_cop = true;
            return;
        }
        if (call_native_bool_h(kNatIsPedHuman, h, b) && b && resolve_entity) {
            void* ptr = resolve_entity(&h);
            const uint64_t key = reinterpret_cast<uint64_t>(ptr);
            if (key != 0u &&
                !g_PlayerState.is_recent_attacker(pol_cfg, key, now_ms) &&
                !g_PlayerState.is_active_threat(pol_cfg, key, now_ms)) {
                aiming_innocent = true;
            }
        }
    };

    vise::NativeHandle free_aim_ent{};
    if (call_native_bool_i32_out_handle(kNatGetFreeAimingEntity, player_idx, free_aim_ent)) {
        inspect_aim_handle(free_aim_ent);
    }
    vise::NativeHandle target_ent{};
    if (call_native_bool_i32_out_handle(kNatGetPlayerTargetEntity, player_idx, target_ent)) {
        inspect_aim_handle(target_ent);
    }

    g_PlayerState.aiming_at_cop.store(aiming_cop, std::memory_order_release);
    g_PlayerState.aiming_at_innocent.store(aiming_innocent, std::memory_order_release);
    if (aiming_cop) {
        // Strict vanilla boundary: aiming at a cop immediately revokes Good Samaritan / bystander protection.
        g_PlayerState.record_hard_offense(now_ms);
    }
}

void scan_active_threats(vise::NativeHandle player_ped,
                         vise::NativeHandle player_veh,
                         bool veh_valid,
                         void* player_ptr,
                         uint64_t now_ms,
                         const PolicyConfigSnapshot& pol_cfg,
                         ResolveEntityHandleFn resolve_entity)
{
    if (!resolve_entity)
        return;

    vise::Vec3 ppos{};
    if (!call_native_vec3_h_bool(kNatGetEntityCoords, player_ped, true, ppos))
        return;

    const float radius = g_cfg.good_samaritan_radius_m.load(std::memory_order_relaxed);
    if (!ensure_scan_resources(ppos, radius))
        return;

    call_native_void_i32(kNatClearItemset, g_scan_itemset);
    int32_t found = 0;
    if (!call_native_i32_i32_i32_i32(kNatGetEntityAllInVolume, g_scan_volume, g_scan_itemset, kEntityTypePed, found) ||
        found <= 0) {
        return;
    }

    int32_t iset_size = found;
    call_native_i32_i32(kNatGetItemsetSize, g_scan_itemset, iset_size);
    const size_t limit = std::min<size_t>(static_cast<size_t>(std::max<int32_t>(0, iset_size)), kMaxScannedPeds);

    vise::NativeHandle partner_ped{};
    call_native_handle0(kNatGetPartnerPed, partner_ped);

    auto record_threat_handle = [&](vise::NativeHandle threat_h) {
        if (is_valid_living_human_npc(threat_h, player_ped, partner_ped)) {
            bool is_cop = false;
            if (call_native_bool_h(kNatIsPedACop, threat_h, is_cop) && is_cop)
                return;
            void* ptr = resolve_entity(&threat_h);
            if (ptr && ptr != player_ptr) {
                g_PlayerState.active_threats.record(reinterpret_cast<uint64_t>(ptr), now_ms);
            }
            return;
        }
        // If a cop or civilian was struck by a vehicle driven by a hostile NPC, record that driver.
        bool is_veh = false;
        if (threat_h.valid() && call_native_bool_h(kNatIsEntityAVehicle, threat_h, is_veh) && is_veh) {
            vise::NativeHandle drv{};
            if (call_native_handle_h(kNatGetDriverOfVehicle, threat_h, drv) &&
                is_valid_living_human_npc(drv, player_ped, partner_ped)) {
                bool drv_cop = false;
                if (call_native_bool_h(kNatIsPedACop, drv, drv_cop) && drv_cop)
                    return;
                void* drv_ptr = resolve_entity(&drv);
                if (drv_ptr && drv_ptr != player_ptr) {
                    g_PlayerState.active_threats.record(reinterpret_cast<uint64_t>(drv_ptr), now_ms);
                }
            }
        }
    };

    struct ScannedPed {
        vise::NativeHandle handle{};
        uint64_t           key = 0u;
        bool               is_cop = false;
        bool               is_shooter = false;
    };
    std::array<ScannedPed, kMaxScannedPeds> scanned{};
    size_t scanned_count = 0u;

    for (size_t i = 0; i < limit && scanned_count < kMaxScannedPeds; ++i) {
        int32_t item = 0;
        if (!call_native_i32_i32_i32(kNatGetIndexedItemInItemset, static_cast<int32_t>(i), g_scan_itemset, item) ||
            item == 0) {
            continue;
        }
        vise::NativeHandle ped_h{};
        if (!call_native_handle_i32(kNatGetEntityFromItem, item, ped_h) ||
            !is_valid_living_human_npc(ped_h, player_ped, partner_ped)) {
            continue;
        }
        void* ped_ptr = resolve_entity(&ped_h);
        if (!ped_ptr || ped_ptr == player_ptr)
            continue;
        bool is_cop = false;
        call_native_bool_h(kNatIsPedACop, ped_h, is_cop);
        scanned[scanned_count++] = {ped_h, reinterpret_cast<uint64_t>(ped_ptr), is_cop, false};
    }

    // Pass 1: confirm primary aggressors (cop combat targets, active shooters, and verified
    // damagers of cops/civilians) + immediately taint hard_offense on player damage to cops/civilians.
    for (size_t i = 0; i < scanned_count; ++i) {
        auto& sp = scanned[i];
        if (sp.is_cop) {
            bool cop_combat = false;
            if (call_native_bool_h_u64_u64(kNatIsPedInCombat, sp.handle, 0ull, 0ull, cop_combat) && cop_combat) {
                vise::NativeHandle cop_tgt{};
                if (call_native_handle_h(kNatGetCurrentTargetForPed, sp.handle, cop_tgt) && cop_tgt.valid()) {
                    record_threat_handle(cop_tgt);
                }
            }

            bool damaged_by_player = false;
            if (call_native_bool_h_h_i32_f32(kNatHasBeenDamagedRecently, sp.handle, player_ped, -1, 2.5f, damaged_by_player) &&
                damaged_by_player) {
                g_PlayerState.record_hard_offense(now_ms);
            } else if (veh_valid &&
                       call_native_bool_h_h_i32_f32(kNatHasBeenDamagedRecently, sp.handle, player_veh, -1, 2.5f, damaged_by_player) &&
                       damaged_by_player) {
                g_PlayerState.record_hard_offense(now_ms);
            } else {
                vise::NativeHandle dmg{};
                if ((!call_native_handle_h(kNatGetMostRecentDamager, sp.handle, dmg) || !dmg.valid())) {
                    call_native_handle_h(kNatGetLastEntityToDamage, sp.handle, dmg);
                }
                if (dmg.valid() && dmg != player_ped && dmg != sp.handle) {
                    bool recent_npc_dmg = false;
                    if (call_native_bool_h_h_i32_f32(kNatHasBeenDamagedRecently, sp.handle, dmg, -1, 4.0f, recent_npc_dmg) &&
                        recent_npc_dmg) {
                        record_threat_handle(dmg);
                    }
                }
            }
            continue;
        }

        bool npc_shooting = false;
        if (call_native_bool_h(kNatIsPedShooting, sp.handle, npc_shooting) && npc_shooting) {
            sp.is_shooter = true;
            g_PlayerState.active_threats.record(sp.key, now_ms);
            continue;
        }

        const bool already_threat = g_PlayerState.is_active_threat(pol_cfg, sp.key, now_ms) ||
                                    g_PlayerState.is_recent_attacker(pol_cfg, sp.key, now_ms);
        if (!already_threat) {
            bool damaged_by_player = false;
            if (call_native_bool_h_h_i32_f32(kNatHasBeenDamagedRecently, sp.handle, player_ped, -1, 2.5f, damaged_by_player) &&
                damaged_by_player) {
                g_PlayerState.record_hard_offense(now_ms);
            } else if (veh_valid &&
                       call_native_bool_h_h_i32_f32(kNatHasBeenDamagedRecently, sp.handle, player_veh, -1, 2.5f, damaged_by_player) &&
                       damaged_by_player) {
                g_PlayerState.record_hard_offense(now_ms);
            } else {
                vise::NativeHandle dmg{};
                if ((!call_native_handle_h(kNatGetMostRecentDamager, sp.handle, dmg) || !dmg.valid())) {
                    call_native_handle_h(kNatGetLastEntityToDamage, sp.handle, dmg);
                }
                if (dmg.valid() && dmg != player_ped && dmg != sp.handle) {
                    bool recent_npc_dmg = false;
                    if (call_native_bool_h_h_i32_f32(kNatHasBeenDamagedRecently, sp.handle, dmg, -1, 4.0f, recent_npc_dmg) &&
                        recent_npc_dmg) {
                        record_threat_handle(dmg);
                    }
                }
            }
        }
    }

    // Pass 2: evaluate non-shooting combat/melee/aiming NPCs after Pass 1 has already recorded
    // primary shooters & damagers so a civilian defending themselves is never falsely tagged!
    for (size_t i = 0; i < scanned_count; ++i) {
        const auto& sp = scanned[i];
        if (sp.is_cop || sp.is_shooter)
            continue;
        if (g_PlayerState.is_active_threat(pol_cfg, sp.key, now_ms))
            continue;

        bool npc_combat = false;
        bool npc_melee  = false;
        bool npc_aim    = false;
        bool npc_armed  = false;
        call_native_bool_h_u64_u64(kNatIsPedInCombat, sp.handle, 0ull, 0ull, npc_combat);
        if (!npc_combat) {
            call_native_bool_h(kNatIsPedInMeleeCombat, sp.handle, npc_melee);
        }
        if (!npc_combat && !npc_melee) {
            if (call_native_bool_h_i32(kNatIsPedArmed, sp.handle, kArmedLethalMask, npc_armed) && npc_armed) {
                call_native_bool_h(kNatIsPedAiming, sp.handle, npc_aim);
            }
        }

        if (npc_combat || npc_melee || npc_aim) {
            vise::NativeHandle tgt{};
            if (!call_native_handle_h(kNatGetCurrentTargetForPed, sp.handle, tgt) || !tgt.valid()) {
                call_native_handle_h(kNatGetMeleeTargetForPed, sp.handle, tgt);
            }
            if (tgt.valid() && tgt != sp.handle && tgt != player_ped &&
                is_valid_living_human_npc(tgt, player_ped, partner_ped)) {
                bool tgt_cop = false;
                call_native_bool_h(kNatIsPedACop, tgt, tgt_cop);
                void* tgt_ptr = resolve_entity(&tgt);
                const uint64_t tgt_key = reinterpret_cast<uint64_t>(tgt_ptr);
                if (tgt_cop || (tgt_key != 0u && !g_PlayerState.is_active_threat(pol_cfg, tgt_key, now_ms))) {
                    g_PlayerState.active_threats.record(sp.key, now_ms);
                }
            }
        }
    }

    call_native_void_i32(kNatClearItemset, g_scan_itemset);
}

// ---- Script-tick observer (~60 Hz) ------------------------------------------------------------

void VISE_CALL on_script_tick(void* /*user*/, double /*dt_seconds*/)
{
    ActiveTickScope tick_scope{};
    if (g_shutting_down.load(std::memory_order_acquire))
        return;

    poll_toggle_hotkey();

    const FindPlayerPedFn find_player = g_find_player_ped.load(std::memory_order_acquire);
    if (!g_host || !find_player)
        return;

    // Fail-closed if loading or protagonist-switch queries fail or report active.
    bool loading = true;
    if (!call_native_bool0(kNatIsLoadingScreenActive, loading) || loading) {
        reset_player_state(false);
        return;
    }

    bool switching = true;
    if (!call_native_bool0(kNatIsPlayerSwitchInProgress, switching) || switching) {
        reset_player_state(true);
        return;
    }

    int32_t player_idx = 0;
    if (!call_native_i32_0(kNatGetPlayerIndex, player_idx)) {
        reset_player_state(true);
        return;
    }

    bool playing = false;
    if (!call_native_bool_i32(kNatIsPlayerPlaying, player_idx, playing) || !playing) {
        reset_player_state(true);
        return;
    }

    vise::NativeHandle ped{};
    if (!call_native_handle0(kNatPlayerPedId, ped) || !ped.valid()) {
        reset_player_state(true);
        return;
    }

    bool exists = false;
    if (!call_native_bool_h(kNatDoesEntityExist, ped, exists) || !exists) {
        reset_player_state(true);
        return;
    }

    bool is_dead = true;
    if (!call_native_bool_h(kNatIsEntityDead, ped, is_dead) || is_dead) {
        reset_player_state(true);
        return;
    }

    // Protagonist switch / respawn / save-reload detection (Rule 4): flush ring buffers & taint
    // whenever the active player ped handle changes so recycled pool pointers never match.
    if (ped != g_tracked_player_ped) {
        reset_player_state(true);
        g_tracked_player_ped = ped;
    }

    // Mission gating: combine VISE::_IS_MISSION_ACTIVE (when exposed by host) with
    // INVENTORY::_HAS_PLAYER_GOT_MISSION_INVENTORY, failing closed if both calls fail.
    bool inv_mission = false;
    const bool ok_inv_mis = call_native_bool0(kNatHasMissionInventory, inv_mission);
    bool story_mission = false;
    const uint64_t nat_story_mis = g_nat_vise_is_mission_active.load(std::memory_order_acquire);
    const bool ok_story_mis = (nat_story_mis != 0u) && call_native_bool0(nat_story_mis, story_mission);
    const bool in_mission = (!ok_inv_mis && !ok_story_mis)
                                ? true
                                : ((ok_inv_mis && inv_mission) || (ok_story_mis && story_mission));

    bool in_cutscene = true;
    if (!call_native_bool0(kNatIsCutscenePlaying, in_cutscene)) {
        in_cutscene = true;
    }

    int32_t wanted = 1;
    if (!call_native_i32_h(kNatGetPlayerWantedLevel, ped, wanted)) {
        wanted = 1;
    }

    int32_t cur_hp = -1;
    const bool have_hp = call_native_i32_h(kNatGetEntityHealth, ped, cur_hp);

    g_PlayerState.in_mission.store(in_mission, std::memory_order_relaxed);
    g_PlayerState.in_cutscene.store(in_cutscene, std::memory_order_relaxed);
    g_PlayerState.wanted_level.store(wanted, std::memory_order_relaxed);

    const uint64_t now_ms = GetTickCount64();
    const PolicyConfigSnapshot pol_cfg = snapshot_policy_config();

    // Query active player vehicle once per tick (reused by self-defense, threat scan, and collision checks).
    vise::NativeHandle veh{};
    bool veh_valid = false;
    {
        vise::NativeCall veh_chk{};
        veh_chk.push_handle(ped);
        veh_chk.push_bool(false);
        veh_chk.push_bool(false);
        veh_chk.push_bool(false);
        const bool in_veh =
            (g_host.invoke_native(kNatIsPedInAnyVehicle, veh_chk) == VISE_OK) && veh_chk.return_bool();
        if (in_veh && call_native_handle_h_bool(kNatGetVehiclePedIsUsing, ped, false, veh) && veh.valid()) {
            bool veh_exists = false;
            if (call_native_bool_h(kNatDoesEntityExist, veh, veh_exists) && veh_exists) {
                veh_valid = true;
            }
        }
    }
    if (!veh_valid || veh != g_tracked_player_veh) {
        g_tracked_player_veh = veh_valid ? veh : vise::NativeHandle{};
        g_prev_veh_damager_handle = {};
    }

    const ResolveEntityHandleFn resolve_entity = g_resolve_entity_ptr.load(std::memory_order_acquire);
    void* player_ptr = find_player();
    const bool gameplay_active =
        pol_cfg.enabled &&
        !in_cutscene &&
        !(pol_cfg.disable_in_missions && in_mission);

    // Track last entity that damaged the player (or player's current vehicle) for self-defense.
    if (gameplay_active && pol_cfg.allow_self_defense && resolve_entity) {
        const bool hp_dropped = have_hp && g_prev_player_hp >= 0 && cur_hp < g_prev_player_hp;
        observe_entity_damager(ped, ped, player_ptr, now_ms, resolve_entity,
                               g_prev_damager_handle, hp_dropped);
        if (veh_valid) {
            observe_entity_damager(veh, ped, player_ptr, now_ms, resolve_entity,
                                   g_prev_veh_damager_handle, false);
        }
    } else {
        g_prev_damager_handle     = {};
        g_prev_veh_damager_handle = {};
    }
    if (have_hp) {
        g_prev_player_hp = cur_hp;
    }

    // Track player aim targets (~60 Hz) so aiming at a cop immediately enforces 100% vanilla
    // and aiming at an innocent civilian never receives victimless Good Samaritan protection.
    if (gameplay_active && !(pol_cfg.protect_only_when_clean && wanted > 0)) {
        observe_player_aim_targets(player_idx, ped, now_ms, pol_cfg, resolve_entity);
    } else {
        g_PlayerState.aiming_at_cop.store(false, std::memory_order_relaxed);
        g_PlayerState.aiming_at_innocent.store(false, std::memory_order_relaxed);
    }

    // Bounded 8 Hz scan for active shooters / attackers of cops or innocent civilians.
    if (gameplay_active && pol_cfg.allow_good_samaritan &&
        !(pol_cfg.protect_only_when_clean && wanted > 0)) {
        if (now_ms >= g_next_threat_scan_ms) {
            g_next_threat_scan_ms = now_ms + kThreatScanIntervalMs;
            scan_active_threats(ped, veh, veh_valid, player_ptr, now_ms, pol_cfg, resolve_entity);
        }
    } else if ((g_scan_volume != -1 && g_scan_volume != 0) || (g_scan_itemset != 0 && g_scan_itemset != -1)) {
        destroy_scan_resources(true);
    }

    // Track genuine player offenses (splitting hard unrelated offenses from combat/gunfire
    // that may be legitimate self-defense or Good Samaritan defense against a confirmed threat).
    bool offense      = false;
    bool hard_offense = false;
    bool flag         = false;

    if (call_native_bool_h(kNatIsPedJacking, ped, flag) && flag)
        hard_offense = true;
    if (!hard_offense && call_native_bool_h_i32(kNatIsTrespassingAnyArea, ped, 7, flag) && flag)
        hard_offense = true;

    // Reckless high-speed vehicle collision check: ONLY when actively driving above CollisionSpeedMps
    // AND no attacker recently damaged the player or player's car.
    if (!hard_offense && veh_valid && !g_PlayerState.has_any_recent_attacker(pol_cfg, now_ms)) {
        vise::NativeHandle driver{};
        if (call_native_handle_h(kNatGetDriverOfVehicle, veh, driver) && driver == ped) {
            if (call_native_bool_h(kNatHasEntityCollided, veh, flag) && flag) {
                float speed = 0.0f;
                if (call_native_f32_h(kNatGetEntitySpeed, veh, speed) &&
                    std::isfinite(speed) &&
                    speed > g_cfg.collision_speed_mps.load(std::memory_order_relaxed)) {
                    hard_offense = true;
                }
            }
        }
    }

    if (hard_offense) {
        g_PlayerState.record_hard_offense(now_ms);
    } else {
        if (!offense && call_native_bool_h(kNatIsPedShooting, ped, flag) && flag)
            offense = true;
        if (!offense && g_cfg.aim_counts_as_offense.load(std::memory_order_relaxed) &&
            call_native_bool_i32(kNatIsPlayerFreeAiming, player_idx, flag) && flag)
            offense = true;
        if (!offense && call_native_bool_h(kNatIsPedInMeleeCombat, ped, flag) && flag)
            offense = true;
        if (!offense && call_native_bool_h_i32_i32(kNatIsPedPerformingMeleeAct, ped, -1, 0, flag) && flag)
            offense = true;

        if (offense) {
            g_PlayerState.last_offense_ms.store(now_ms, std::memory_order_relaxed);
        }
    }

    g_PlayerState.initialized.store(true, std::memory_order_release);

    // Periodic 300s changed-only counter summary (survives TerminateProcess exits).
    static uint64_t s_last_summary_ms = 0u;
    static uint64_t s_last_sum_total  = 0u;
    if (s_last_summary_ms == 0u) {
        s_last_summary_ms = now_ms;
    } else if ((now_ms - s_last_summary_ms) >= 300000u) {
        s_last_summary_ms = now_ms;
        const uint64_t sub = g_suppressed_submit.load(std::memory_order_relaxed);
        const uint64_t blm = g_suppressed_blame.load(std::memory_order_relaxed);
        const uint64_t inv = g_suppressed_inv.load(std::memory_order_relaxed);
        const uint64_t sd  = g_self_defense_hits.load(std::memory_order_relaxed);
        const uint64_t gs  = g_good_samaritan_hits.load(std::memory_order_relaxed);
        const uint64_t tot = sub + blm + inv + sd + gs;
        if (tot != s_last_sum_total) {
            s_last_sum_total = tot;
            log_line(VISE_LOG_INFO, false,
                     "periodic summary: submit=%llu blame=%llu inv=%llu self_defense=%llu good_samaritan=%llu",
                     static_cast<unsigned long long>(sub),
                     static_cast<unsigned long long>(blm),
                     static_cast<unsigned long long>(inv),
                     static_cast<unsigned long long>(sd),
                     static_cast<unsigned long long>(gs));
        }
    }
}

// ---- Hook detours -----------------------------------------------------------------------------

void __fastcall detour_submit_crime(void* report, void* extra)
{
    ActiveHookScope hook_scope{};
    SubmitCrimeFn orig = g_orig_submit_crime.load(std::memory_order_acquire);
    if (!orig) {
        orig = std::atomic_ref<SubmitCrimeFn>(g_orig_submit_crime_raw).load(std::memory_order_acquire);
    }
    if (!orig)
        return;

    if (g_shutting_down.load(std::memory_order_acquire)) {
        orig(report, extra);
        return;
    }

    const FindPlayerPedFn find_player = g_find_player_ped.load(std::memory_order_acquire);
    const PolicyConfigSnapshot pol_cfg = snapshot_policy_config();
    if (!report || !find_player || g_PlayerState.is_bypassed(pol_cfg)) {
        orig(report, extra);
        return;
    }

    const uint64_t ret_addr = reinterpret_cast<uint64_t>(_ReturnAddress());
    if (is_always_pass_submit_caller(ret_addr)) {
        orig(report, extra);
        return;
    }

    const uint64_t rep_addr = reinterpret_cast<uint64_t>(report);
    uint8_t  state          = 0u;
    uint32_t suspect_handle = 0u;
    uint32_t victim_handle  = 0u;
    uint32_t crime_hash     = 0u;
    uint8_t  report_source  = 0u;
    uint32_t event_type     = 0u;
    if (!safe_read_pod(rep_addr + kOffReportState, state) ||
        !safe_read_pod(rep_addr + kOffReportSuspectHandle, suspect_handle) ||
        !safe_read_pod(rep_addr + kOffReportVictimHandle, victim_handle) ||
        !safe_read_pod(rep_addr + kOffReportCrimeHash, crime_hash) ||
        !safe_read_pod(rep_addr + kOffReportSource, report_source) ||
        !safe_read_pod(rep_addr + kOffReportEventType, event_type)) {
        orig(report, extra);
        return;
    }

    if (state == kCrimeStateSynthetic) {
        orig(report, extra);
        return;
    }

    void* suspect_ped = resolve_ped_pool_handle(suspect_handle);
    void* player_ped  = find_player();

    // ALWAYS pass through when suspectPed is not the player.
    if (!suspect_ped || !player_ped || suspect_ped != player_ped) {
        orig(report, extra);
        return;
    }

    const uint64_t now_ms = GetTickCount64();
    const bool victimless = (victim_handle == kInvalidPoolHandle || victim_handle == 0u);
    void* victim_entity   = victimless ? nullptr : resolve_entity_pool_handle(victim_handle);
    const uint64_t victim_key = reinterpret_cast<uint64_t>(victim_entity);

    const CrimeDecision decision = innocent_bystander::evaluate_submit_crime(
        g_PlayerState, pol_cfg, victimless, victim_key, now_ms);

    if (decision == CrimeDecision::PassVanilla) {
        orig(report, extra);
        return;
    }

    g_suppressed_submit.fetch_add(1u, std::memory_order_relaxed);

    if (decision == CrimeDecision::SuppressSelfDefenseAttacker ||
        decision == CrimeDecision::SuppressSelfDefenseVictimless) {
        const uint64_t n = g_self_defense_hits.fetch_add(1u, std::memory_order_relaxed) + 1u;
        static std::atomic<uint64_t> s_last_sd_log_ms{0u};
        uint64_t prev_ms = s_last_sd_log_ms.load(std::memory_order_relaxed);
        if (g_cfg.debug_log.load(std::memory_order_relaxed) ||
            (n == 1u) ||
            ((now_ms - prev_ms) >= 5000u && s_last_sd_log_ms.compare_exchange_strong(prev_ms, now_ms, std::memory_order_relaxed))) {
            if (n == 1u) s_last_sd_log_ms.store(now_ms, std::memory_order_relaxed);
            log_line(VISE_LOG_INFO, false,
                     "SubmitCrime suppressed (self-defense %s #%llu): hash=0x%08X src=%u evt=%u",
                     decision == CrimeDecision::SuppressSelfDefenseAttacker ? "attacker" : "victimless",
                     static_cast<unsigned long long>(n), crime_hash,
                     static_cast<unsigned>(report_source), event_type);
        }
        return;
    }

    if (decision == CrimeDecision::SuppressGoodSamaritanThreat ||
        decision == CrimeDecision::SuppressGoodSamaritanVictimless) {
        const uint64_t n = g_good_samaritan_hits.fetch_add(1u, std::memory_order_relaxed) + 1u;
        static std::atomic<uint64_t> s_last_gs_log_ms{0u};
        uint64_t prev_ms = s_last_gs_log_ms.load(std::memory_order_relaxed);
        if (g_cfg.debug_log.load(std::memory_order_relaxed) ||
            (n == 1u) ||
            ((now_ms - prev_ms) >= 5000u && s_last_gs_log_ms.compare_exchange_strong(prev_ms, now_ms, std::memory_order_relaxed))) {
            if (n == 1u) s_last_gs_log_ms.store(now_ms, std::memory_order_relaxed);
            log_line(VISE_LOG_INFO, false,
                     "SubmitCrime suppressed (good-samaritan %s #%llu): hash=0x%08X src=%u evt=%u",
                     decision == CrimeDecision::SuppressGoodSamaritanThreat ? "threat" : "victimless",
                     static_cast<unsigned long long>(n), crime_hash,
                     static_cast<unsigned>(report_source), event_type);
        }
        return;
    }

    // SuppressInnocent
    const uint64_t n = g_suppressed_submit.load(std::memory_order_relaxed);
    static std::atomic<uint64_t> s_last_inn_log_ms{0u};
    uint64_t prev_ms = s_last_inn_log_ms.load(std::memory_order_relaxed);
    if (g_cfg.debug_log.load(std::memory_order_relaxed) ||
        (n == 1u) ||
        ((now_ms - prev_ms) >= 5000u && s_last_inn_log_ms.compare_exchange_strong(prev_ms, now_ms, std::memory_order_relaxed))) {
        if (n == 1u) s_last_inn_log_ms.store(now_ms, std::memory_order_relaxed);
        const uint64_t image_base = g_image_base.load(std::memory_order_acquire);
        log_line(VISE_LOG_INFO, false,
                 "SubmitCrime suppressed (innocent #%llu): hash=0x%08X src=%u evt=%u caller=0x%llX",
                 static_cast<unsigned long long>(n), crime_hash,
                 static_cast<unsigned>(report_source), event_type,
                 (image_base != 0u && ret_addr >= image_base) ? (ret_addr - image_base) : 0ull);
    }
}

void __fastcall detour_blame_ped(void* crime_event, void* target_ped)
{
    ActiveHookScope hook_scope{};
    BlamePedFn orig = g_orig_blame_ped.load(std::memory_order_acquire);
    if (!orig) {
        orig = std::atomic_ref<BlamePedFn>(g_orig_blame_ped_raw).load(std::memory_order_acquire);
    }
    if (!orig)
        return;

    if (g_shutting_down.load(std::memory_order_acquire)) {
        orig(crime_event, target_ped);
        return;
    }

    const FindPlayerPedFn find_player = g_find_player_ped.load(std::memory_order_acquire);
    const PolicyConfigSnapshot pol_cfg = snapshot_policy_config();
    if (!target_ped || !find_player || g_PlayerState.is_bypassed(pol_cfg)) {
        orig(crime_event, target_ped);
        return;
    }

    void* player_ped = find_player();
    if (!player_ped || target_ped != player_ped) {
        orig(crime_event, target_ped);
        return;
    }

    const uint64_t now_ms = GetTickCount64();
    const CrimeDecision decision = innocent_bystander::evaluate_blame_or_inv(g_PlayerState, pol_cfg, now_ms);
    if (decision != CrimeDecision::PassVanilla) {
        const uint64_t n = g_suppressed_blame.fetch_add(1u, std::memory_order_relaxed) + 1u;
        const char* reason = "innocent";
        if (decision == CrimeDecision::SuppressSelfDefenseVictimless) {
            g_self_defense_hits.fetch_add(1u, std::memory_order_relaxed);
            reason = "self-defense";
        } else if (decision == CrimeDecision::SuppressGoodSamaritanVictimless) {
            g_good_samaritan_hits.fetch_add(1u, std::memory_order_relaxed);
            reason = "good-samaritan";
        }
        if (g_cfg.debug_log.load(std::memory_order_relaxed)) {
            log_line(VISE_LOG_DEBUG, false,
                     "BlamePed_0301E610 suppressed (%s #%llu): event=0x%p",
                     reason, static_cast<unsigned long long>(n), crime_event);
        }
        return;
    }

    orig(crime_event, target_ped);
}

uint8_t __fastcall detour_inv_check(void* target_ped)
{
    ActiveHookScope hook_scope{};
    InvCheckFn orig = g_orig_inv_check.load(std::memory_order_acquire);
    if (!orig) {
        orig = std::atomic_ref<InvCheckFn>(g_orig_inv_check_raw).load(std::memory_order_acquire);
    }
    if (!orig)
        return 0u;

    if (g_shutting_down.load(std::memory_order_acquire)) {
        return orig(target_ped);
    }

    poll_toggle_hotkey();

    const FindPlayerPedFn find_player = g_find_player_ped.load(std::memory_order_acquire);
    const PolicyConfigSnapshot pol_cfg = snapshot_policy_config();
    if (!target_ped || !find_player || g_PlayerState.is_bypassed(pol_cfg)) {
        return orig(target_ped);
    }

    void* player_ped = find_player();
    if (!player_ped || target_ped != player_ped) {
        return orig(target_ped);
    }

    const uint64_t now_ms = GetTickCount64();
    const CrimeDecision decision = innocent_bystander::evaluate_blame_or_inv(g_PlayerState, pol_cfg, now_ms);
    if (decision != CrimeDecision::PassVanilla) {
        const uint64_t n = g_suppressed_inv.fetch_add(1u, std::memory_order_relaxed) + 1u;
        const char* reason = "innocent";
        if (decision == CrimeDecision::SuppressSelfDefenseVictimless) {
            g_self_defense_hits.fetch_add(1u, std::memory_order_relaxed);
            reason = "self-defense";
        } else if (decision == CrimeDecision::SuppressGoodSamaritanVictimless) {
            g_good_samaritan_hits.fetch_add(1u, std::memory_order_relaxed);
            reason = "good-samaritan";
        }
        if (g_cfg.debug_log.load(std::memory_order_relaxed) && (n == 1u || (n % 120u) == 0u)) {
            log_line(VISE_LOG_DEBUG, false,
                     "InvCheck_02F48E70 suppressed (%s #%llu)",
                     reason, static_cast<unsigned long long>(n));
        }
        return 0u;
    }

    return orig(target_ped);
}

void rollback_registrations()
{
    g_shutting_down.store(true, std::memory_order_release);

    if (vise_handle_valid(g_tick_handle)) {
        g_host.unregister_tick(g_tick_handle);
        g_tick_handle = {};
    }
    if (vise_handle_valid(g_hook_inv)) {
        g_host.unregister_hook(g_hook_inv);
        g_hook_inv = {};
    }
    if (vise_handle_valid(g_hook_blame)) {
        g_host.unregister_hook(g_hook_blame);
        g_hook_blame = {};
    }
    if (vise_handle_valid(g_hook_submit)) {
        g_host.unregister_hook(g_hook_submit);
        g_hook_submit = {};
    }

    // Brief grace period to close prologue-preemption window, then quiesce hooks & ticks (~100 ms max).
    Sleep(2);
    for (int i = 0; i < 100 && (g_active_hook_calls.load(std::memory_order_acquire) > 0 ||
                                 g_tick_in_flight.load(std::memory_order_acquire) != 0u); ++i) {
        Sleep(1);
    }

    g_PlayerState.initialized.store(false, std::memory_order_release);
    g_nat_vise_is_mission_active.store(0u, std::memory_order_release);

    if (g_active_hook_calls.load(std::memory_order_acquire) == 0 &&
        g_tick_in_flight.load(std::memory_order_acquire) == 0u) {
        // Never invoke game natives during shutdown (off script-tick thread).
        reset_player_state(false);
        g_orig_submit_crime.store(nullptr, std::memory_order_release);
        g_orig_blame_ped.store(nullptr, std::memory_order_release);
        g_orig_inv_check.store(nullptr, std::memory_order_release);
        std::atomic_ref<SubmitCrimeFn>(g_orig_submit_crime_raw).store(nullptr, std::memory_order_release);
        std::atomic_ref<BlamePedFn>(g_orig_blame_ped_raw).store(nullptr, std::memory_order_release);
        std::atomic_ref<InvCheckFn>(g_orig_inv_check_raw).store(nullptr, std::memory_order_release);
        g_find_player_ped.store(nullptr, std::memory_order_release);
        g_resolve_entity_ptr.store(nullptr, std::memory_order_release);
        g_image_base.store(0u, std::memory_order_release);
        g_image_size.store(0u, std::memory_order_release);
    }
}

} // namespace

VISE_PLUGIN_ENTRY(const vise_host_api_v1* host, vise_plugin_info_v1* info)
{
    if (const auto st = vise::fill_info(info, kPluginName, kPluginVersion, kPluginAuthor); st != VISE_OK)
        return st;

    const vise::Host api(host);
    if (const auto st = api.check(); st != VISE_OK)
        return st;

    g_host = api;

    const std::wstring dir = get_plugin_directory();
    open_log_file(dir + L"InnocentBystander.log");
    log_line(VISE_LOG_INFO, true, "v%s init (VISE ABI %u.%u)",
             kPluginVersion,
             static_cast<unsigned>(host->abi_major),
             static_cast<unsigned>(host->abi_minor));

    load_config(dir + L"InnocentBystander.ini");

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
        img.image_size != kExpectedImageSize ||
        img.base_address == 0) {
        log_line(VISE_LOG_WARN, true,
                 "unsupported game build: ts=0x%08X size=%llu (expected ts=0x%08X size=%llu) — staying inert",
                 img.coff_timestamp,
                 static_cast<unsigned long long>(img.image_size),
                 kExpectedCoffTimestamp,
                 static_cast<unsigned long long>(kExpectedImageSize));
        return VISE_OK;
    }

    g_image_base.store(img.base_address, std::memory_order_release);
    g_image_size.store(img.image_size, std::memory_order_release);

    // Verify all binary signatures before installing any hook (fail-closed).
    const bool sigs_ok =
        verify_signature("CLawManager::SubmitCrime", kRvaSubmitCrime, kSigSubmitCrime) &&
        verify_signature("BlamePed_0301E610", kRvaBlamePed, kSigBlamePed) &&
        verify_signature("InvCheck_02F48E70", kRvaInvCheck, kSigInvCheck) &&
        verify_signature("FindPlayerPed", kRvaFindPlayerPed, kSigFindPlayerPed) &&
        verify_signature("ResolveEntityHandle", kRvaResolveEntityHandle, kSigResolveEntityHandle);
    if (!sigs_ok) {
        rollback_registrations();
        return VISE_OK;
    }

    if (!is_readable_range(img.base_address + kRvaPedPoolPtr, sizeof(void*)) ||
        !is_readable_range(img.base_address + kRvaEntityPoolTable, 32u * sizeof(void*))) {
        log_line(VISE_LOG_WARN, true, "global ped/entity pool RVAs unreadable — staying inert");
        rollback_registrations();
        return VISE_OK;
    }

    uint64_t nat_story_mis = 0u;
    if (api.resolve_native_name("VISE::_IS_MISSION_ACTIVE", &nat_story_mis) == VISE_OK && nat_story_mis != 0u) {
        g_nat_vise_is_mission_active.store(nat_story_mis, std::memory_order_release);
    } else {
        g_nat_vise_is_mission_active.store(0u, std::memory_order_release);
    }

    g_shutting_down.store(false, std::memory_order_release);
    g_find_player_ped.store(reinterpret_cast<FindPlayerPedFn>(img.base_address + kRvaFindPlayerPed),
                            std::memory_order_release);
    g_resolve_entity_ptr.store(reinterpret_cast<ResolveEntityHandleFn>(img.base_address + kRvaResolveEntityHandle),
                               std::memory_order_release);

    auto st = api.register_hook<void(__fastcall)(void*, void*)>(
        kRvaSubmitCrime, &detour_submit_crime, &g_orig_submit_crime_raw, &g_hook_submit,
        std::span<const uint8_t>(kSigSubmitCrime));
    if (st != VISE_OK) {
        log_line(VISE_LOG_WARN, true, "register_hook(SubmitCrime 0x%llX) failed (%s) — staying inert",
                 kRvaSubmitCrime, vise_status_name(st));
        rollback_registrations();
        return VISE_OK;
    }
    g_orig_submit_crime.store(g_orig_submit_crime_raw, std::memory_order_release);

    st = api.register_hook<void(__fastcall)(void*, void*)>(
        kRvaBlamePed, &detour_blame_ped, &g_orig_blame_ped_raw, &g_hook_blame,
        std::span<const uint8_t>(kSigBlamePed));
    if (st != VISE_OK) {
        log_line(VISE_LOG_WARN, true, "register_hook(BlamePed 0x%llX) failed (%s) — rolling back",
                 kRvaBlamePed, vise_status_name(st));
        rollback_registrations();
        return VISE_OK;
    }
    g_orig_blame_ped.store(g_orig_blame_ped_raw, std::memory_order_release);

    st = api.register_hook<uint8_t(__fastcall)(void*)>(
        kRvaInvCheck, &detour_inv_check, &g_orig_inv_check_raw, &g_hook_inv,
        std::span<const uint8_t>(kSigInvCheck));
    if (st != VISE_OK) {
        log_line(VISE_LOG_WARN, true, "register_hook(InvCheck 0x%llX) failed (%s) — rolling back",
                 kRvaInvCheck, vise_status_name(st));
        rollback_registrations();
        return VISE_OK;
    }
    g_orig_inv_check.store(g_orig_inv_check_raw, std::memory_order_release);

    st = api.register_tick(&on_script_tick, nullptr, &g_tick_handle);
    if (st != VISE_OK) {
        log_line(VISE_LOG_WARN, true, "register_tick failed (%s) — rolling back", vise_status_name(st));
        rollback_registrations();
        return VISE_OK;
    }

    log_line(VISE_LOG_INFO, true,
             "hooked 3/3 law gates (SubmitCrime=0x%08llX #%u, BlamePed=0x%08llX #%u, InvCheck=0x%08llX #%u, tick=#%u, story_mission=%s, good_samaritan=%s, zero DX12 hooks)",
             kRvaSubmitCrime, g_hook_submit.id,
             kRvaBlamePed, g_hook_blame.id,
             kRvaInvCheck, g_hook_inv.id,
             g_tick_handle.id,
             g_nat_vise_is_mission_active.load(std::memory_order_acquire) != 0u ? "VISE::_IS_MISSION_ACTIVE+inv" : "inv_only",
             g_cfg.allow_good_samaritan.load(std::memory_order_relaxed) ? "on" : "off");
    return VISE_OK;
}

VISE_PLUGIN_SHUTDOWN(const vise_host_api_v1* host)
{
    if (g_host.get() != host)
        return;

    const bool had_hooks = vise_handle_valid(g_hook_submit) || vise_handle_valid(g_hook_blame) ||
                           vise_handle_valid(g_hook_inv) || vise_handle_valid(g_tick_handle);

    if (had_hooks) {
        log_line(VISE_LOG_INFO, true,
                 "shutdown: unregistering all hooks & tick (suppressed: submit=%llu blame=%llu inv=%llu self_defense=%llu good_samaritan=%llu)",
                 static_cast<unsigned long long>(g_suppressed_submit.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(g_suppressed_blame.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(g_suppressed_inv.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(g_self_defense_hits.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(g_good_samaritan_hits.load(std::memory_order_relaxed)));
    } else {
        log_line(VISE_LOG_INFO, true, "shutdown: inert (no active hooks)");
    }

    rollback_registrations();

    if (g_active_hook_calls.load(std::memory_order_acquire) == 0 &&
        g_tick_in_flight.load(std::memory_order_acquire) == 0u) {
        g_host = vise::Host(nullptr);
    }
    close_log_file();
}
