// AutoJacket.cpp — First-party VISE ABI 1.6+ plugin for GTA VI 1.0.2.1 (Wishlist #20, v1.4.2)
//
// Automatically re-equips the player's exact jacket (mesh + color/palette + open/closed state)
// ONCE after body armor breaks/depletes or is unequipped — strictly fail-closed, one-shot,
// per-character isolated (Jason vs Lucia), and 100% save-safe:
//
//   - ZERO inline/detour hooks, ZERO DX12 swapchain hooks, ZERO overlay UI, ZERO save writes.
//   - Inspects live equipped garments directly from CPedWearer (wearer + 0xC8 -> 20B items:
//     {item_hash, state_hash, aux, slot_hash, composite_hash} verified against
//     CopyPedOutfitToCollection 0x01AD8E10) via verified 1.0.2.1 helpers
//     PedOfHandle (0x0526E340) + WearerOfEntityId (0x00FE83B0), plus the engine's runtime
//     slot-conflict table GetSlotConflictMeta (0x03E49510 / 0x0AB567F8 / 0x0AB56800) for
//     Body Armor slot 0xF8BB65BE, and engine HudScreenVisible (0x000E87B0) for HUD checks.
//   - Keying on Body Armor slot 0xF8BB65BE appearance/removal (not just total armor == 0):
//       1) Naturally waits for GTA VI's 3-second armor depletion strip timer (0x00FE0879)
//          so PerscharRefresh never wipes a premature jacket restore.
//       2) Naturally ignores helmets (0x119F1244) that grant head armor without stripping jackets.
//       3) Works identically for Jason, Lucia, story jackets, shop jackets, Modmee, and ExtendedShops.
//   - Strict Fail-Closed One-Shot State Machine:
//       * Maintains a clean rolling pre-armor snapshot ONLY while 0xF8BB65BE is absent and
//         player is in safe freeroam.
//       * Arms ONLY on the exact !armor -> armor transition when an outerwear item actually
//         disappears while the non-outerwear clothing fingerprint & active PERSCHAR outfit
//         hash remain unchanged (prevents arming on mission disguises or wardrobe switches).
//       * Immediately INVALIDATES saved jacket memory on: shop_menu (0x4CE02008 wardrobe/shop/
//         barber/tattoo), Modmee or ExtendedShops window open, manual outfit/shirt/pants change,
//         active PERSCHAR outfit hash change (trunk switch, mission disguise, shower 0xA714BF1A,
//         sleep/pyjamas), death/busted/respawn, loading screen, screen fade-out, live toggle OFF,
//         or plugin unload.
//       * Per-character isolated (Jason & Lucia each keep an independent verified slot; loading
//         screens clear all slots; switching characters never bleeds a jacket across protagonists).
//       * On armor -> !armor, waits SettleDelayMs (300 ms) for PerscharRefresh, defers cleanly
//         during cutscenes/ragdoll/swimming/pause/fades/saves (bounded MaxDeferMs timeout),
//         re-verifies every invariant, applies the exact {item_hash, state_hash} via a temporary
//         COutfitCollection (zero saved-outfit slot mutation!), releases the collection on every
//         exit path, and immediately clears saved memory (strict one-shot, never loops).

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <vise.hpp>
#include "AutoJacketClock.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <share.h>
#include <cstring>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace {

constexpr const char* kPluginName    = "AutoJacket";
constexpr const char* kPluginVersion = "1.4.2";
constexpr const char* kPluginAuthor  = "gta6-mods";

// Verified GTA VI 1.0.2.1 (game_scarlett_master.exe) PE identity.
constexpr uint32_t kExpectedCoffTimestamp = 0x6AF783D4u;
constexpr uint64_t kExpectedImageSize     = 184995840ull; // 0x0B06D000
constexpr uint64_t kMaxExpectedImageSize  = kExpectedImageSize + (16ull << 20); // allow native-PC appended sections (.pcdata/.pctext)

// Verified engine helper & global RVAs (1.0.2.1).
constexpr uint64_t kRvaPedOfHandle          = 0x0526E340ull; // void* PedOfHandle(const NativeHandle*)
constexpr uint64_t kRvaWearerOfEntityId     = 0x00FE83B0ull; // void* WearerOfEntityId(uint32_t entity_id)
constexpr uint64_t kRvaLoadOutfitCollection = 0x027993D0ull; // void LoadOutfitCollection(u32 coll, i32 owner, const void* cb1, const void* cb2)
constexpr uint64_t kRvaGetSlotConflictMeta  = 0x03E49510ull; // verified signature anchor for 0x0AB567F8/0x0AB56800
constexpr uint64_t kRvaHudScreenVisible     = 0x000E87B0ull; // uint8_t HudScreenVisible(const void* entries, uint16_t count, uint32_t screen_hash)
constexpr uint64_t kRvaSlotConflictEntries  = 0x0AB567F8ull; // const uint8_t* sorted array of 0x28B records
constexpr uint64_t kRvaSlotConflictCount    = 0x0AB56800ull; // uint16_t count
constexpr uint64_t kRvaHudMgrPtr            = 0x0999ABD8ull; // void* g_HudMgr (+0x20 entries, +0x28 u16 count)

// Verified struct offsets (1.0.2.1).
constexpr size_t kOffEntityPoolId           = 0x009Cu; // uint32_t CPed::entity_id
constexpr size_t kOffWearerList             = 0x00C8u; // CPedWearer equipped garment list base
constexpr size_t kOffWearerListCount        = 0x0098u; // uint32_t count (relative to wearer+0xC8)
constexpr size_t kOffWearerListChunks       = 0x00A0u; // void* chunk_ptrs[] (3 x 0x28B entries per chunk)
constexpr size_t kOffHudMgrEntries          = 0x0020u;
constexpr size_t kOffHudMgrCount            = 0x0028u;

// Verified garment slot, outfit, and HUD screen hashes (1.0.2.1).
constexpr uint32_t kSlotBodyArmor           = 0xF8BB65BEu; // Body Armor (0x02B84920 / 0x02965469)
constexpr uint32_t kSlotJackets             = 0xB82D0DBAu; // joaat("jackets")
constexpr uint32_t kSlotGilets              = 0xAC641C9Au; // joaat("gilets")
constexpr uint32_t kSlotVests               = 0x485EE834u; // joaat("vests")
constexpr uint32_t kStateBase               = 0x44E21C90u; // joaat("Base")
constexpr uint32_t kOutfitShower            = 0xA714BF1Au; // Safehouse shower outfit
constexpr uint32_t kOutfitJasonBed          = 0x89DB5AECu; // Jason sleep/bed outfit
constexpr uint32_t kOutfitLuciaBed          = 0x1116FCCBu; // Lucia sleep/pyjama outfit
constexpr uint32_t kOutfitNude              = 0x2750D0B2u; // Nude outfit
constexpr uint32_t kHashShopMenu            = 0x4CE02008u; // joaat("shop_menu") — unified shops/wardrobe/barber/tattoo
constexpr uint32_t kHashPauseMenu           = 0x01C46AD2u; // joaat("pause_menu")

// Core non-outerwear clothing slots included in the outfit-change / mission-disguise fingerprint.
constexpr std::array<uint32_t, 16> kCoreClothingSlots = {
    0x34596CE1u, // t-shirts / tops
    0x3F50F104u, // tops
    0x96B79275u, // tops
    0xB7174333u, // tops
    0x1B3E549Cu, // shirts
    0x690FFEE0u, // sweatshirts
    0x70D4BE6Au, // hoodies
    0x1D4C528Au, // pants
    0x4E347DC1u, // shorts
    0x917311A8u, // shorts
    0xA0E3AB7Fu, // skirts
    0xAC82AD6Bu, // dresses
    0xE067789Fu, // dresses
    0x1FA32872u, // bodysuits
    0x596DBAB8u, // full outfits / uniforms
    0x777EC6EFu, // shoes (primary)
};

// Exact 16-byte prologues verified against 1.0.2.1 game_scarlett_master.exe.
constexpr std::array<uint8_t, 16> kSigPedOfHandle = {
    0x56, 0x48, 0x83, 0xEC, 0x20, 0xE8, 0x86, 0x8F,
    0x1C, 0xFB, 0x48, 0x85, 0xC0, 0x74, 0x1E, 0x48
};
constexpr std::array<uint8_t, 16> kSigWearerOfEntityId = {
    0x89, 0xC8, 0x25, 0x00, 0x00, 0x3E, 0x00, 0x3D,
    0x00, 0x00, 0x06, 0x00, 0x75, 0x34, 0x81, 0xE1
};
constexpr std::array<uint8_t, 16> kSigLoadOutfitCollection = {
    0x41, 0x56, 0x56, 0x57, 0x53, 0x48, 0x81, 0xEC,
    0x98, 0x00, 0x00, 0x00, 0x89, 0xCE, 0x48, 0x8D
};
constexpr std::array<uint8_t, 16> kSigGetSlotConflictMeta = {
    0x56, 0x0F, 0xB7, 0x05, 0xE8, 0xD2, 0xD0, 0x06,
    0x48, 0x85, 0xC0, 0x74, 0x50, 0x4C, 0x8B, 0x05
};
constexpr std::array<uint8_t, 16> kSigHudScreenVisible = {
    0x56, 0x66, 0x85, 0xD2, 0x74, 0x57, 0x0F, 0xB7,
    0xD2, 0x48, 0x89, 0xC8, 0x49, 0x89, 0xD1, 0x4D
};

// Verified 1.0.2.1 native hashes (all verified in profiles/natives.1.0.2.1.json + stub disassembly).
constexpr uint64_t kNatIsLoadingScreenActive    = 0x6F9A64F38E2B40A7ull; // ()->b
constexpr uint64_t kNatIsInitLoadingActive      = 0x24BA3073F323F757ull; // ()->b
constexpr uint64_t kNatIsCutscenePlaying        = 0x5729033625EDA6F2ull; // ()->b
constexpr uint64_t kNatIsPlayerSwitchInProgress = 0xAD6886E212DF34E0ull; // ()->b
constexpr uint64_t kNatIsScreenFadedOut         = 0x20D007B80AB8D37Full; // ()->b
constexpr uint64_t kNatIsScreenFadingOut        = 0x184772FFFD0C6410ull; // ()->b
constexpr uint64_t kNatIsScreenFadingIn         = 0x005D10DBF313339Cull; // ()->b
constexpr uint64_t kNatGetPauseStateFlags       = 0x720E1FEEB8C2F549ull; // ()->i32
constexpr uint64_t kNatIsSaveInProgress         = 0xF5B05E48C919637Eull; // ()->b
constexpr uint64_t kNatGetPlayerIndex           = 0x26A8372BB81C7A4Full; // ()->i32
constexpr uint64_t kNatIsPlayerPlaying          = 0x93551A734004CA67ull; // (i32)->b
constexpr uint64_t kNatIsPlayerDead             = 0x98670C68D163C034ull; // (i32)->b
constexpr uint64_t kNatPlayerPedId              = 0x6471F11FF69D8A77ull; // ()->h
constexpr uint64_t kNatGetPlayerCharacterHash   = 0x6BB683FC651CCE47ull; // (i32)->u32
constexpr uint64_t kNatIsPlayerBeingArrested    = 0x9C3A7C8B37E7C516ull; // (h,b)->b
constexpr uint64_t kNatDoesEntityExist          = 0xD1F0E9882BD42914ull; // (h)->b
constexpr uint64_t kNatGetEntityModel           = 0x6DEF2C9A2589560Cull; // (h)->u64
constexpr uint64_t kNatIsEntityDead             = 0x18AFB44582A4E077ull; // (h)->b
constexpr uint64_t kNatIsPedDeadOrDying         = 0x7736AFC7CCE82124ull; // (h)->b
constexpr uint64_t kNatIsPedRagdoll             = 0xA7E3A4AAB81B1688ull; // (h)->b
constexpr uint64_t kNatIsPedSwimming            = 0xED6A4B3D621CD89Cull; // (h)->b
constexpr uint64_t kNatIsPedSwimmingUnderwater  = 0xAC66D0CB3FDB7965ull; // (h)->b
constexpr uint64_t kNatGetPedTotalArmour        = 0x6FC6758E4241EB7Cull; // (h)->f32
constexpr uint64_t kNatGetActivePerscharOutfit  = 0x191BF9A5317725A0ull; // (u32,b)->u32
constexpr uint64_t kNatRequestOutfitCollection  = 0xF3C87E2F9F2FF6B1ull; // ()->u32
constexpr uint64_t kNatCopyPedOutfitToColl      = 0xB50C7619AE6B8700ull; // (h,u32)->b
constexpr uint64_t kNatInsertOutfitCollItem     = 0x702229C7017811F7ull; // (u32,u64)->b
constexpr uint64_t kNatGetAppearanceOfColl      = 0xAFA09F8BEEEE7FB7ull; // (u32)->{u64,u32}
constexpr uint64_t kNatHasOutfitRequestLoaded   = 0xFCB8DFE9665755DBull; // (u64,u32)->b
constexpr uint64_t kNatApplyInventoryItemToPed  = 0x33E80177B03DA5B6ull; // (h,u64,u32,b)->void
constexpr uint64_t kNatForceApplyOutfitFromColl = 0x445E49C55E96BD9Eull; // (u32,u64,h,u32)->void
constexpr uint64_t kNatReleaseOutfitCollection  = 0x8D7FC24751107432ull; // (u32)->void

struct HudScreenEntry {
    uint32_t hash;
    uint32_t pad;
    void*    screen;
};
static_assert(sizeof(HudScreenEntry) == 16u);

struct EquippedGarment {
    uint32_t item_hash  = 0u;
    uint32_t state_hash = 0u;
    uint32_t slot_hash  = 0u;
};

struct PedClothingSnapshot {
    bool                          valid              = false;
    bool                          has_body_armor     = false;
    uint64_t                      core_fingerprint   = 0u;
    std::vector<EquippedGarment>  outerwear{};
    std::vector<uint32_t>         all_slots{};
};

enum class JacketState : uint8_t {
    Idle = 0,
    ArmingConfirm = 1,
    ArmedArmorOn = 2,
    WaitingSettle = 3,
    LoadingCollection = 4,
};

struct CharSlot {
    uint32_t                     char_hash          = 0u;
    uint64_t                     model_hash         = 0u;
    JacketState                  state              = JacketState::Idle;
    // Rolling pre-armor snapshot (only updated while safe & !has_body_armor)
    bool                         has_pre_snapshot   = false;
    uint64_t                     pre_fingerprint    = 0u;
    uint32_t                     pre_perschar_hash  = 0u;
    std::vector<EquippedGarment> pre_outerwear{};
    // Latched stripped jacket(s) to restore ONCE
    std::vector<EquippedGarment> saved_outerwear{};
    uint64_t                     saved_fingerprint  = 0u;
    uint32_t                     saved_perschar_hash= 0u;
    uint64_t                     state_since_ms     = 0u;
    // In-flight async COutfitCollection (always released on finish/abort/unload)
    uint32_t                     pending_coll       = 0u;
    uint64_t                     pending_req_lo     = 0u;
    uint32_t                     pending_req_hi     = 0u;
    bool                         has_req_id         = false;
};

using PedOfHandleFn          = void*(__fastcall*)(const vise::NativeHandle* handle);
using WearerOfEntityIdFn     = void*(__fastcall*)(uint32_t entity_id);
using LoadOutfitCollectionFn = void(__fastcall*)(uint32_t coll, int32_t owner_type, const void* cb1, const void* cb2);
using GetSlotConflictMetaFn  = const uint8_t*(__fastcall*)(uint32_t slot_hash);
using HudScreenVisibleFn     = uint8_t(__fastcall*)(const void* entries, uint16_t count, uint32_t screen_hash);

vise::Host    g_host{};
vise_handle_t g_tick_handle{};

std::atomic<bool>     g_shutting_down{false};
std::atomic<uint32_t> g_tick_in_flight{0u};

struct ActiveTickScope {
    ActiveTickScope() noexcept  { g_tick_in_flight.fetch_add(1u, std::memory_order_acq_rel); }
    ~ActiveTickScope() noexcept { g_tick_in_flight.fetch_sub(1u, std::memory_order_release); }
};

PedOfHandleFn          g_ped_of_handle          = nullptr;
WearerOfEntityIdFn     g_wearer_of_entity_id    = nullptr;
LoadOutfitCollectionFn g_load_outfit_coll       = nullptr;
GetSlotConflictMetaFn  g_get_slot_conflict_meta = nullptr;
HudScreenVisibleFn     g_hud_screen_visible     = nullptr;

uint64_t g_image_base = 0;
uint64_t g_image_size = 0;

struct Config {
    std::atomic<bool>     enabled{true};
    std::atomic<int>      toggle_vk{0}; // NONE by default (configurable in AutoJacket.ini)
    std::atomic<bool>     include_vests_and_gilets{true};
    std::atomic<uint32_t> settle_delay_ms{300u};
    std::atomic<uint32_t> max_defer_ms{15000u};
    std::atomic<bool>     debug_log{false};
};

Config g_cfg{};

// Script-thread-only state (Rule 4: no cross-thread native calls).
std::array<CharSlot, 4>          g_char_slots{};
auto_jacket::ActiveGameplayClock g_play_clock{};
std::vector<uint32_t>            g_armor_conflict_slots{};
bool                    g_conflict_table_loaded = false;
bool                    g_initial_clothing_log  = false;
uint32_t                g_active_char_hash      = 0u;
uint64_t                g_active_model_hash     = 0u;
uint64_t                g_last_key_poll_ms      = 0u;
uint64_t                g_last_tick_poll_ms     = 0u;
uint64_t                g_last_menu_poll_ms     = 0u;
bool                    g_cached_mod_menu_open  = false;
uint64_t                g_last_summary_ms       = 0u;
uint64_t                g_last_sum_total        = 0u;
bool                    g_toggle_was_down       = false;
bool                    g_was_loading_prev      = false;
bool                    g_loading_reset_done    = false;
uint64_t                g_loading_settle_until_ms = 0u;
constexpr uint64_t      kPostLoadingSettleMs    = 500u; // stay off Story Mode load-handoff frame & fade-in

// Telemetry counters.
std::atomic<uint64_t> g_armed_count{0u};
std::atomic<uint64_t> g_restored_count{0u};
std::atomic<uint64_t> g_invalidated_count{0u};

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

    if (mirror_to_host && g_host) {
        std::string prefixed = "[AutoJacket] ";
        prefixed += body;
        g_host.log(level, prefixed);
    }
}

// ---- INI parsing ------------------------------------------------------------------------------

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
    if (s == "BACKSLASH" || s == "OEM_5" || s == "\\") { canonical_out = "BACKSLASH"; return VK_OEM_5; }
    if (s == "DELETE" || s == "DEL")                    { canonical_out = "DELETE";    return VK_DELETE; }
    if (s == "END")                                     { canonical_out = "END";       return VK_END; }
    if (s == "HOME")                                    { canonical_out = "HOME";      return VK_HOME; }
    if (s == "PAUSE")                                   { canonical_out = "PAUSE";     return VK_PAUSE; }
    if (s == "SCROLLLOCK" || s == "SCROLL")             { canonical_out = "SCROLLLOCK";return VK_SCROLL; }
    if (s.size() > 2 && s[0] == '0' && s[1] == 'X') {
        char* endp = nullptr;
        const unsigned long vk = std::strtoul(s.c_str() + 2, &endp, 16);
        if (endp && *endp == '\0' && vk > 0 && vk <= 0xFE) {
            canonical_out = s;
            return static_cast<int>(vk);
        }
    }
    canonical_out = "NONE";
    return 0;
}

void load_config(const std::wstring& ini_path)
{
    const bool enabled       = GetPrivateProfileIntW(L"General", L"Enabled", 1, ini_path.c_str()) != 0;
    const bool include_vests = GetPrivateProfileIntW(L"General", L"IncludeVestsAndGilets", 1, ini_path.c_str()) != 0;
    const bool debug_log     = GetPrivateProfileIntW(L"General", L"DebugLog", 0, ini_path.c_str()) != 0;
    const uint32_t settle_ms = static_cast<uint32_t>(std::clamp<int>(
        static_cast<int>(GetPrivateProfileIntW(L"Timing", L"SettleDelayMs", 300, ini_path.c_str())), 100, 2000));
    const uint32_t defer_ms  = static_cast<uint32_t>(std::clamp<int>(
        static_cast<int>(GetPrivateProfileIntW(L"Timing", L"MaxDeferMs", 15000, ini_path.c_str())), 5000, 60000));

    wchar_t key_w[64] = {};
    GetPrivateProfileStringW(L"General", L"ToggleKey", L"NONE", key_w, static_cast<DWORD>(std::size(key_w)), ini_path.c_str());
    char key_utf8[64] = {};
    WideCharToMultiByte(CP_UTF8, 0, key_w, -1, key_utf8, static_cast<int>(sizeof(key_utf8) - 1), nullptr, nullptr);
    std::string key_label;
    const int vk = parse_vk_name(key_utf8, key_label);

    g_cfg.enabled.store(enabled, std::memory_order_relaxed);
    g_cfg.toggle_vk.store(vk, std::memory_order_relaxed);
    g_cfg.include_vests_and_gilets.store(include_vests, std::memory_order_relaxed);
    g_cfg.settle_delay_ms.store(settle_ms, std::memory_order_relaxed);
    g_cfg.max_defer_ms.store(defer_ms, std::memory_order_relaxed);
    g_cfg.debug_log.store(debug_log, std::memory_order_relaxed);

    log_line(VISE_LOG_INFO, true,
             "config: Enabled=%d ToggleKey=%s(0x%02X) IncludeVestsAndGilets=%d SettleDelayMs=%u MaxDeferMs=%u DebugLog=%d",
             enabled ? 1 : 0, key_label.c_str(), vk, include_vests ? 1 : 0, settle_ms, defer_ms, debug_log ? 1 : 0);
}

// ---- Memory, foreground & signature verification ----------------------------------------------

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

bool is_game_foreground()
{
    const HWND fg = GetForegroundWindow();
    if (!fg)
        return false;
    DWORD pid = 0;
    GetWindowThreadProcessId(fg, &pid);
    return pid == GetCurrentProcessId();
}

bool is_own_process_window_visible(const wchar_t* cls, const wchar_t* title)
{
    const HWND hwnd = FindWindowW(cls, title);
    if (!hwnd || !IsWindowVisible(hwnd))
        return false;
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    return pid == GetCurrentProcessId();
}

bool verify_signature(const char* name, uint64_t rva, std::span<const uint8_t> expected)
{
    if (rva >= g_image_size || expected.size() > g_image_size - rva) {
        log_line(VISE_LOG_WARN, true, "signature check failed: %s RVA 0x%llX out of image range", name, rva);
        return false;
    }
    const uint64_t addr = g_image_base + rva;
    if (!is_readable_range(addr, expected.size())) {
        log_line(VISE_LOG_WARN, true, "signature check failed: %s @ 0x%llX unreadable", name, addr);
        return false;
    }
    const auto* actual = reinterpret_cast<const uint8_t*>(addr);
    if (std::memcmp(actual, expected.data(), expected.size()) != 0) {
        log_line(VISE_LOG_WARN, true, "signature mismatch at %s (RVA 0x%llX) — staying inert", name, rva);
        return false;
    }
    return true;
}

// ---- Native invocation helpers (script thread only) -------------------------------------------

bool invoke_bool_0(uint64_t hash, bool fallback)
{
    vise::NativeCall nc{};
    if (g_host.invoke_native(hash, nc) != VISE_OK)
        return fallback;
    return nc.return_bool();
}

bool invoke_bool_i32(uint64_t hash, int32_t a0, bool fallback)
{
    vise::NativeCall nc{};
    nc.push_i32(a0);
    if (g_host.invoke_native(hash, nc) != VISE_OK)
        return fallback;
    return nc.return_bool();
}

bool invoke_bool_handle(uint64_t hash, vise::NativeHandle h, bool fallback)
{
    vise::NativeCall nc{};
    nc.push_handle(h);
    if (g_host.invoke_native(hash, nc) != VISE_OK)
        return fallback;
    return nc.return_bool();
}

bool invoke_bool_hb(uint64_t hash, vise::NativeHandle h, bool b, bool fallback)
{
    vise::NativeCall nc{};
    nc.push_handle(h);
    nc.push_bool(b);
    if (g_host.invoke_native(hash, nc) != VISE_OK)
        return fallback;
    return nc.return_bool();
}

int32_t invoke_i32_0(uint64_t hash, int32_t fallback)
{
    vise::NativeCall nc{};
    if (g_host.invoke_native(hash, nc) != VISE_OK)
        return fallback;
    return nc.return_i32();
}

uint32_t invoke_u32_0(uint64_t hash, uint32_t fallback)
{
    vise::NativeCall nc{};
    if (g_host.invoke_native(hash, nc) != VISE_OK)
        return fallback;
    return nc.return_u32();
}

uint32_t invoke_u32_i32(uint64_t hash, int32_t a0, uint32_t fallback)
{
    vise::NativeCall nc{};
    nc.push_i32(a0);
    if (g_host.invoke_native(hash, nc) != VISE_OK)
        return fallback;
    return nc.return_u32();
}

uint64_t invoke_u64_handle(uint64_t hash, vise::NativeHandle h, uint64_t fallback)
{
    vise::NativeCall nc{};
    nc.push_handle(h);
    if (g_host.invoke_native(hash, nc) != VISE_OK)
        return fallback;
    return nc.return_u64();
}

uint32_t invoke_u32_u32b(uint64_t hash, uint32_t a0, bool a1, uint32_t fallback)
{
    vise::NativeCall nc{};
    nc.push_u32(a0);
    nc.push_bool(a1);
    if (g_host.invoke_native(hash, nc) != VISE_OK)
        return fallback;
    return nc.return_u32();
}

vise::NativeHandle invoke_handle_0(uint64_t hash)
{
    vise::NativeCall nc{};
    if (g_host.invoke_native(hash, nc) != VISE_OK)
        return {};
    return nc.return_handle();
}

bool invoke_copy_ped_outfit_to_coll(vise::NativeHandle ped, uint32_t coll)
{
    vise::NativeCall nc{};
    nc.push_handle(ped);
    nc.push_u32(coll);
    if (g_host.invoke_native(kNatCopyPedOutfitToColl, nc) != VISE_OK)
        return false;
    return nc.return_bool();
}

bool invoke_insert_outfit_coll_item(uint32_t coll, uint32_t item_hash, uint32_t state_hash)
{
    vise::NativeCall nc{};
    nc.push_u32(coll);
    const uint64_t pair = (static_cast<uint64_t>(state_hash ? state_hash : kStateBase) << 32u) |
                          static_cast<uint64_t>(item_hash);
    nc.push_u64(pair);
    if (g_host.invoke_native(kNatInsertOutfitCollItem, nc) != VISE_OK)
        return false;
    return nc.return_bool();
}

void invoke_release_outfit_coll(uint32_t coll)
{
    if (coll == 0u || (coll & 0xFFFFu) == 0xFFFFu)
        return;
    vise::NativeCall nc{};
    nc.push_u32(coll);
    (void)g_host.invoke_native(kNatReleaseOutfitCollection, nc);
}

// ---- HUD & Dynamic Body-Armor Conflict Inspection ---------------------------------------------

bool is_hud_screen_active(uint32_t screen_hash)
{
    // Fail-closed: if engine HudScreenVisible is unbound or HudMgr is unreadable, treat the
    // blocking HUD screen (shop_menu / pause_menu) as active so we never arm or restore blind.
    if (g_shutting_down.load(std::memory_order_acquire) || !g_hud_screen_visible || g_image_base == 0u)
        return true;
    const uint8_t* hud_mgr = nullptr;
    if (!safe_read_pod(g_image_base + kRvaHudMgrPtr, hud_mgr) || !hud_mgr)
        return true;
    const uint64_t hm_addr = reinterpret_cast<uint64_t>(hud_mgr);
    const void* entries = nullptr;
    uint16_t count = 0u;
    if (!safe_read_pod(hm_addr + kOffHudMgrEntries, entries) ||
        !safe_read_pod(hm_addr + kOffHudMgrCount, count) ||
        !entries || count == 0u || count > 2048u) {
        return true;
    }
    if (!is_canonical_user_addr(reinterpret_cast<uint64_t>(entries),
                                static_cast<size_t>(count) * sizeof(HudScreenEntry))) {
        return true;
    }
    return g_hud_screen_visible(entries, count, screen_hash) != 0u;
}

bool is_shop_menu_open()
{
    return is_hud_screen_active(kHashShopMenu);
}

bool is_mod_menu_open(uint64_t now)
{
    if (g_last_menu_poll_ms == 0u || (now - g_last_menu_poll_ms) >= 250u) {
        g_last_menu_poll_ms = now;
        g_cached_mod_menu_open =
            is_own_process_window_visible(nullptr, L"Modmee") ||
            is_own_process_window_visible(L"ExtendedShopsMenu", L"ExtendedShops menu");
    }
    return g_cached_mod_menu_open;
}

bool is_wardrobe_or_mod_menu_open(uint64_t now)
{
    return is_shop_menu_open() || is_mod_menu_open(now);
}

void ensure_armor_conflict_slots_loaded()
{
    if (g_conflict_table_loaded || g_image_base == 0 || !g_get_slot_conflict_meta)
        return;

    uint16_t count = 0u;
    if (!safe_read_pod(g_image_base + kRvaSlotConflictCount, count) || count == 0u)
        return;

    g_conflict_table_loaded = true;
    const uint8_t* meta = g_get_slot_conflict_meta(kSlotBodyArmor);
    bool found_rec = false;
    char buf[256] = {};
    if (meta) {
        const uint64_t meta_addr = reinterpret_cast<uint64_t>(meta);
        uint32_t c_count = 0u;
        const uint32_t* c_arr = nullptr;
        if (safe_read_pod(meta_addr + 0x04u, c_count) && safe_read_pod(meta_addr + 0x08u, c_arr)) {
            found_rec = true;
            if (c_count > 0u && c_count <= 64u && c_arr) {
                const uint64_t arr_addr = reinterpret_cast<uint64_t>(c_arr);
                size_t pos = 0u;
                for (uint32_t i = 0u; i < c_count; ++i) {
                    uint32_t sh = 0u;
                    if (!safe_read_pod(arr_addr + static_cast<size_t>(i) * sizeof(uint32_t), sh))
                        break;
                    if (sh != 0u && sh != kSlotBodyArmor) {
                        g_armor_conflict_slots.push_back(sh);
                        if (pos + 1u < sizeof(buf)) {
                            const int n = std::snprintf(
                                buf + pos, sizeof(buf) - pos, "%s0x%08X", pos ? ", " : "", sh);
                            if (n > 0) {
                                const size_t avail = sizeof(buf) - 1u - pos;
                                pos += (static_cast<size_t>(n) < avail) ? static_cast<size_t>(n) : avail;
                            }
                        }
                    }
                }
            }
        }
    }
    log_line(VISE_LOG_INFO, g_cfg.debug_log.load(std::memory_order_relaxed),
             "runtime Body Armor (0x%08X) conflict meta: table=%u found=%d conflicts=%zu [%s]",
             kSlotBodyArmor, static_cast<unsigned>(count), found_rec ? 1 : 0,
             g_armor_conflict_slots.size(), buf);
}

bool is_tracked_outerwear_slot(uint32_t slot_hash)
{
    if (slot_hash == 0u || slot_hash == kSlotBodyArmor)
        return false;
    if (slot_hash == kSlotJackets)
        return true;
    if (slot_hash == kSlotGilets || slot_hash == kSlotVests) {
        return g_cfg.include_vests_and_gilets.load(std::memory_order_relaxed);
    }
    // Also honor engine-declared Body Armor conflicts from GetSlotConflictMeta(0xF8BB65BE)
    // excluding core non-outerwear base layers (so we never treat a shirt/pants slot as a jacket).
    for (uint32_t c : kCoreClothingSlots) {
        if (slot_hash == c)
            return false;
    }
    for (uint32_t cs : g_armor_conflict_slots) {
        if (slot_hash == cs)
            return true;
    }
    return false;
}

bool is_core_clothing_slot(uint32_t slot_hash)
{
    for (uint32_t c : kCoreClothingSlots) {
        if (slot_hash == c)
            return true;
    }
    return false;
}

// ---- Read-Only CPedWearer Garment Inspection --------------------------------------------------

PedClothingSnapshot read_ped_clothing(vise::NativeHandle ped_handle)
{
    PedClothingSnapshot snap{};
    if (!g_ped_of_handle || !g_wearer_of_entity_id || !ped_handle.valid())
        return snap;

    const auto* ped = static_cast<const uint8_t*>(g_ped_of_handle(&ped_handle));
    uint32_t entity_id = 0u;
    if (!ped || !safe_read_pod(reinterpret_cast<uint64_t>(ped) + kOffEntityPoolId, entity_id))
        return snap;

    const auto* wearer = static_cast<const uint8_t*>(g_wearer_of_entity_id(entity_id));
    if (!wearer)
        return snap;

    const uint64_t list_addr = reinterpret_cast<uint64_t>(wearer) + kOffWearerList;
    uint32_t count = 0u;
    if (!safe_read_pod(list_addr + kOffWearerListCount, count) || count == 0u || count > 128u)
        return snap;

    std::vector<std::pair<uint32_t, uint32_t>> core_pairs;
    core_pairs.reserve(16u);
    snap.all_slots.reserve(count);

    for (uint32_t i = 0u; i < count; ++i) {
        const uint8_t* chunk = nullptr;
        if (!safe_read_pod(list_addr + kOffWearerListChunks + static_cast<size_t>(i / 3u) * sizeof(void*), chunk) || !chunk)
            continue;
        const size_t entry_ptr_off = static_cast<size_t>(i % 3u) * 0x28u + 0x08u;
        const uint8_t* item = nullptr;
        if (!safe_read_pod(reinterpret_cast<uint64_t>(chunk) + entry_ptr_off, item) || !item)
            continue;

        const uint64_t item_addr = reinterpret_cast<uint64_t>(item);
        uint32_t item_hash = 0u, state_hash = 0u, slot_hash = 0u;
        // Layout verified against CopyPedOutfitToCollection (0x01AD8E10):
        // +0x00 item_hash, +0x04 state_hash, +0x0C slot_hash, +0x10 composite_hash.
        if (!safe_read_pod(item_addr + 0x00u, item_hash) ||
            !safe_read_pod(item_addr + 0x04u, state_hash) ||
            !safe_read_pod(item_addr + 0x0Cu, slot_hash)) {
            continue;
        }
        if (item_hash == 0u || slot_hash == 0u)
            continue;

        snap.all_slots.push_back(slot_hash);
        if (slot_hash == kSlotBodyArmor) {
            snap.has_body_armor = true;
        } else if (is_tracked_outerwear_slot(slot_hash)) {
            snap.outerwear.push_back(EquippedGarment{ item_hash, state_hash, slot_hash });
        } else if (is_core_clothing_slot(slot_hash)) {
            core_pairs.emplace_back(slot_hash, item_hash);
        }
    }

    // Deterministic order-independent FNV-1a fingerprint of non-outerwear core clothing.
    std::sort(core_pairs.begin(), core_pairs.end());
    uint64_t fp = 14695981039346656037ull;
    for (const auto& [sh, ih] : core_pairs) {
        fp ^= static_cast<uint64_t>(sh);
        fp *= 1099511628211ull;
        fp ^= static_cast<uint64_t>(ih);
        fp *= 1099511628211ull;
    }
    snap.core_fingerprint = fp;
    snap.valid            = true;
    return snap;
}

bool snapshot_has_slot(const PedClothingSnapshot& snap, uint32_t slot_hash)
{
    for (uint32_t s : snap.all_slots) {
        if (s == slot_hash)
            return true;
    }
    return false;
}

// ---- Per-Character State Management & Cleanup (Rule 4) ----------------------------------------

void release_pending_collection(CharSlot& slot, bool call_native)
{
    if (slot.pending_coll != 0u) {
        if (call_native) {
            invoke_release_outfit_coll(slot.pending_coll);
        }
        slot.pending_coll   = 0u;
        slot.pending_req_lo = 0u;
        slot.pending_req_hi = 0u;
        slot.has_req_id     = false;
    }
}

void invalidate_slot(CharSlot& slot, const char* reason, bool call_native)
{
    const bool was_armed = (slot.state != JacketState::Idle);
    release_pending_collection(slot, call_native);
    slot.state = JacketState::Idle;
    slot.saved_outerwear.clear();
    slot.saved_fingerprint   = 0u;
    slot.saved_perschar_hash = 0u;
    slot.state_since_ms      = 0u;
    if (was_armed) {
        g_invalidated_count.fetch_add(1u, std::memory_order_relaxed);
        log_line(VISE_LOG_INFO, g_cfg.debug_log.load(std::memory_order_relaxed),
                 "invalidated saved jacket for char=0x%08X (%s)", slot.char_hash, reason);
    }
}

void reset_all_slots(const char* reason, bool call_native)
{
    for (auto& s : g_char_slots) {
        if (s.state != JacketState::Idle) {
            invalidate_slot(s, reason, call_native);
        } else {
            release_pending_collection(s, call_native);
        }
        s.has_pre_snapshot = false;
        s.pre_outerwear.clear();
        s.pre_fingerprint   = 0u;
        s.pre_perschar_hash = 0u;
        if (!call_native) {
            s.char_hash  = 0u;
            s.model_hash = 0u;
        }
    }
    g_active_char_hash  = 0u;
    g_active_model_hash = 0u;
}

CharSlot& get_or_create_char_slot(uint32_t char_hash, uint64_t model_hash)
{
    for (auto& s : g_char_slots) {
        if (s.char_hash == char_hash && s.model_hash == model_hash)
            return s;
    }
    for (auto& s : g_char_slots) {
        if (s.char_hash == 0u) {
            s.char_hash  = char_hash;
            s.model_hash = model_hash;
            return s;
        }
    }
    // Reuse slot 0 cleanly if >4 distinct character/model pairs encountered.
    invalidate_slot(g_char_slots[0], "slot_recycle", true);
    g_char_slots[0] = CharSlot{};
    g_char_slots[0].char_hash  = char_hash;
    g_char_slots[0].model_hash = model_hash;
    return g_char_slots[0];
}

// ---- Script Tick State Machine ----------------------------------------------------------------

bool is_activity_outfit_hash(uint32_t h)
{
    return h == kOutfitShower || h == kOutfitJasonBed || h == kOutfitLuciaBed || h == kOutfitNude;
}

bool is_deferred_state(vise::NativeHandle ped)
{
    if (invoke_bool_0(kNatIsCutscenePlaying, true)) return true;
    if (invoke_bool_0(kNatIsScreenFadingOut, true)) return true;
    if (invoke_bool_0(kNatIsScreenFadedOut, true))  return true;
    if (invoke_bool_0(kNatIsScreenFadingIn, true))  return true;
    if (invoke_bool_0(kNatIsSaveInProgress, true))  return true;
    if (invoke_i32_0(kNatGetPauseStateFlags, 1) != 0) return true;
    if (is_hud_screen_active(kHashPauseMenu))         return true;
    if (invoke_bool_handle(kNatIsPedRagdoll, ped, true))           return true;
    if (invoke_bool_handle(kNatIsPedSwimming, ped, true))          return true;
    if (invoke_bool_handle(kNatIsPedSwimmingUnderwater, ped, true))return true;
    return false;
}

void VISE_CALL on_script_tick(void* /*user_data*/, double /*dt*/)
{
    ActiveTickScope tick_scope{};
    if (g_shutting_down.load(std::memory_order_acquire))
        return;

    const uint64_t now = GetTickCount64();

    // Optional live keyboard toggle (foreground-gated, NONE by default).
    const int vk = g_cfg.toggle_vk.load(std::memory_order_relaxed);
    if (vk > 0 && (now - g_last_key_poll_ms) >= 50u) {
        g_last_key_poll_ms = now;
        const bool down = is_game_foreground() && ((GetAsyncKeyState(vk) & 0x8000) != 0);
        if (down && !g_toggle_was_down) {
            const bool next = !g_cfg.enabled.load(std::memory_order_relaxed);
            g_cfg.enabled.store(next, std::memory_order_relaxed);
            log_line(VISE_LOG_INFO, true, "toggled %s via hotkey (vk=0x%02X)", next ? "ON" : "OFF", vk);
            if (!next) {
                reset_all_slots("toggled_off", true);
            }
        }
        g_toggle_was_down = down;
    }

    if (!g_cfg.enabled.load(std::memory_order_relaxed)) {
        g_play_clock.reset_wall_anchor(now);
        return;
    }

    // Throttle steady-state garment polling to 100 ms (33 ms ONLY while the currently active
    // protagonist's slot is in a transient state so switching protagonists never sticks at 33 ms).
    bool fast_poll = false;
    if (g_active_char_hash != 0u && g_active_model_hash != 0u) {
        for (const auto& s : g_char_slots) {
            if (s.char_hash == g_active_char_hash && s.model_hash == g_active_model_hash) {
                if (s.state == JacketState::ArmingConfirm ||
                    s.state == JacketState::WaitingSettle ||
                    s.state == JacketState::LoadingCollection) {
                    fast_poll = true;
                }
                break;
            }
        }
    }
    const uint64_t poll_interval_ms = fast_poll ? 33u : 100u;
    if (g_last_tick_poll_ms != 0u && (now - g_last_tick_poll_ms) < poll_interval_ms)
        return;
    g_last_tick_poll_ms = now;

    // Periodic 300s changed-only counter summary (survives TerminateProcess exits).
    if (g_last_summary_ms == 0u) {
        g_last_summary_ms = now;
    } else if ((now - g_last_summary_ms) >= 300000u) {
        g_last_summary_ms = now;
        const uint64_t a = g_armed_count.load(std::memory_order_relaxed);
        const uint64_t r = g_restored_count.load(std::memory_order_relaxed);
        const uint64_t inv = g_invalidated_count.load(std::memory_order_relaxed);
        const uint64_t tot = a + r + inv;
        if (tot != g_last_sum_total) {
            g_last_sum_total = tot;
            log_line(VISE_LOG_INFO, false,
                     "periodic summary: armed=%llu restored=%llu invalidated=%llu",
                     static_cast<unsigned long long>(a),
                     static_cast<unsigned long long>(r),
                     static_cast<unsigned long long>(inv));
        }
    }

    // Post-loading settle window: stay completely off the Story Mode load-handoff frame
    // and fade-in transition with zero cold gameplay natives while remaining fail-closed.
    if (g_loading_settle_until_ms != 0u && now < g_loading_settle_until_ms) {
        g_play_clock.reset_wall_anchor(now);
        return;
    }

    // Hard save-reload / session transition hygiene (Rule 4): clear ALL slots on loading screen (fail-closed).
    // Combine both loading-screen checks BEFORE arming the settle window (short-circuit keeps
    // kNatIsInitLoadingActive cold while loading is true and prevents settle-gate ping-pong).
    const bool any_loading =
        invoke_bool_0(kNatIsLoadingScreenActive, true) ||
        invoke_bool_0(kNatIsInitLoadingActive, true);
    if (any_loading) {
        g_play_clock.reset_wall_anchor(now);
        g_was_loading_prev = true;
        g_loading_settle_until_ms = 0u;
        if (!g_loading_reset_done) {
            // Do not call outfit release natives during unloading screens; discard handles safely.
            reset_all_slots("loading_screen", false);
            g_loading_reset_done = true;
        }
        return;
    }
    if (g_was_loading_prev) {
        g_was_loading_prev = false;
        g_loading_settle_until_ms = now + kPostLoadingSettleMs;
        g_play_clock.reset_wall_anchor(now);
        return;
    }
    g_loading_settle_until_ms = 0u;
    g_loading_reset_done = false;

    ensure_armor_conflict_slots_loaded();

    // Release any in-flight collection during protagonist switch, preserving ArmedArmorOn per character.
    if (invoke_bool_0(kNatIsPlayerSwitchInProgress, true)) {
        g_play_clock.reset_wall_anchor(now);
        for (auto& s : g_char_slots) {
            if (s.state == JacketState::LoadingCollection) {
                invalidate_slot(s, "player_switch_during_load", true);
            } else {
                release_pending_collection(s, true);
            }
        }
        return;
    }

    const int32_t player_idx = invoke_i32_0(kNatGetPlayerIndex, -1);
    if (player_idx < 0 || !invoke_bool_i32(kNatIsPlayerPlaying, player_idx, false)) {
        g_play_clock.reset_wall_anchor(now);
        return;
    }

    // Advance pause-aware active-gameplay clock (freezes whenever Pause Menu / pause flags are
    // active so pausing right after armor breaks never expires MaxDeferMs or LoadingCollection!).
    const bool is_paused =
        (invoke_i32_0(kNatGetPauseStateFlags, 1) != 0) ||
        is_hud_screen_active(kHashPauseMenu);
    const uint64_t play_now = g_play_clock.tick(now, is_paused);

    const vise::NativeHandle ped = invoke_handle_0(kNatPlayerPedId);
    if (!ped.valid() || !invoke_bool_handle(kNatDoesEntityExist, ped, false))
        return;

    const uint32_t char_hash  = invoke_u32_i32(kNatGetPlayerCharacterHash, player_idx, 0u);
    const uint64_t model_hash = invoke_u64_handle(kNatGetEntityModel, ped, 0u);
    if (char_hash == 0u || model_hash == 0u)
        return;

    g_active_char_hash  = char_hash;
    g_active_model_hash = model_hash;

    CharSlot& slot = get_or_create_char_slot(char_hash, model_hash);

    // Hard per-character invalidation checks (death, busted, Modmee/ExtendedShops, shower/sleep).
    // Note: IS_SCREEN_FADED_OUT is handled as a deferred state (not death/busted) so normal
    // cutscene or sleep fades do not wipe an armed jacket.
    const bool dead_or_busted =
        invoke_bool_i32(kNatIsPlayerDead, player_idx, true) ||
        invoke_bool_handle(kNatIsEntityDead, ped, true) ||
        invoke_bool_handle(kNatIsPedDeadOrDying, ped, true) ||
        invoke_bool_hb(kNatIsPlayerBeingArrested, ped, true, true);
    if (dead_or_busted) {
        invalidate_slot(slot, "dead_or_busted", true);
        slot.has_pre_snapshot = false;
        slot.pre_outerwear.clear();
        return;
    }

    if (is_mod_menu_open(now)) {
        invalidate_slot(slot, "mod_menu", true);
        slot.has_pre_snapshot = false;
        slot.pre_outerwear.clear();
        return;
    }

    if (is_shop_menu_open()) {
        // If already armed/settling/loading, invalidate so wardrobe/clothing shop edits are never
        // overwritten. While Idle, preserve pre_outerwear so buying Body Armor in a gun shop
        // arms cleanly as soon as shop_menu closes.
        if (slot.state != JacketState::Idle) {
            invalidate_slot(slot, "shop_menu_while_armed", true);
            slot.has_pre_snapshot = false;
            slot.pre_outerwear.clear();
        }
        return;
    }

    const uint32_t active_perschar = invoke_u32_u32b(kNatGetActivePerscharOutfit, char_hash, false, 0u);
    if (is_activity_outfit_hash(active_perschar)) {
        invalidate_slot(slot, "activity_outfit", true);
        slot.has_pre_snapshot = false;
        slot.pre_outerwear.clear();
        return;
    }

    // While the screen is fully faded out (e.g. normal cutscene/sleep transition), pause Idle and
    // ArmedArmorOn polling so transient mid-fade outfit swaps do not clear or falsely trigger;
    // WaitingSettle / LoadingCollection continue below where is_deferred_state() bounds deferral.
    if ((slot.state == JacketState::Idle || slot.state == JacketState::ArmedArmorOn) &&
        invoke_bool_0(kNatIsScreenFadedOut, false)) {
        return;
    }

    const PedClothingSnapshot snap = read_ped_clothing(ped);
    if (!snap.valid)
        return;

    if (!g_initial_clothing_log) {
        g_initial_clothing_log = true;
        log_line(VISE_LOG_INFO, g_cfg.debug_log.load(std::memory_order_relaxed),
                 "live player clothing resolved: char=0x%08X model=0x%016llX perschar=0x%08X slots=%zu hasArmor=%d outerwear=%zu",
                 char_hash, static_cast<unsigned long long>(model_hash), active_perschar, snap.all_slots.size(),
                 snap.has_body_armor ? 1 : 0, snap.outerwear.size());
    }

    // ---- State Machine Transitions ----

    if (slot.state == JacketState::Idle) {
        if (!snap.has_body_armor) {
            // Update clean pre-armor outerwear snapshot ONLY when in normal freeroam.
            if (!is_deferred_state(ped)) {
                slot.has_pre_snapshot  = true;
                slot.pre_fingerprint   = snap.core_fingerprint;
                slot.pre_perschar_hash = active_perschar;
                slot.pre_outerwear     = snap.outerwear;
            }
            return;
        }

        // Edge: !has_body_armor -> has_body_armor!
        if (!slot.has_pre_snapshot || slot.pre_outerwear.empty()) {
            slot.has_pre_snapshot = false;
            return;
        }
        // Reject if core clothing or PERSCHAR outfit hash changed simultaneously (e.g. mission disguise!).
        if (snap.core_fingerprint != slot.pre_fingerprint ||
            (slot.pre_perschar_hash != 0u && active_perschar != slot.pre_perschar_hash)) {
            slot.has_pre_snapshot = false;
            slot.pre_outerwear.clear();
            return;
        }

        // Capture ONLY the outerwear item(s) whose slot actually vanished when armor appeared.
        std::vector<EquippedGarment> stripped;
        for (const auto& g : slot.pre_outerwear) {
            if (!snapshot_has_slot(snap, g.slot_hash)) {
                stripped.push_back(g);
            }
        }

        if (!stripped.empty()) {
            slot.saved_outerwear     = std::move(stripped);
            slot.saved_fingerprint   = snap.core_fingerprint;
            slot.saved_perschar_hash = active_perschar;
            slot.state               = JacketState::ArmedArmorOn;
            slot.state_since_ms      = play_now;
            slot.has_pre_snapshot    = false;
            slot.pre_outerwear.clear();
            const uint64_t ac = g_armed_count.fetch_add(1u, std::memory_order_relaxed) + 1u;
            log_line(VISE_LOG_INFO, g_cfg.debug_log.load(std::memory_order_relaxed),
                     "armed #%llu (char=0x%08X): body armor stripped item=0x%08X state=0x%08X slot=0x%08X (count=%zu)",
                     static_cast<unsigned long long>(ac), char_hash,
                     slot.saved_outerwear[0].item_hash,
                     slot.saved_outerwear[0].state_hash,
                     slot.saved_outerwear[0].slot_hash,
                     slot.saved_outerwear.size());
        } else {
            // Brief 300ms confirm window in case PerscharRefresh strips the jacket 1-2 frames after armor appears.
            slot.state          = JacketState::ArmingConfirm;
            slot.state_since_ms = play_now;
        }
        return;
    }

    if (slot.state == JacketState::ArmingConfirm) {
        if (!snap.has_body_armor || !slot.has_pre_snapshot ||
            snap.core_fingerprint != slot.pre_fingerprint ||
            (slot.pre_perschar_hash != 0u && active_perschar != slot.pre_perschar_hash)) {
            slot.state            = JacketState::Idle;
            slot.has_pre_snapshot = false;
            slot.pre_outerwear.clear();
            return;
        }
        std::vector<EquippedGarment> stripped;
        for (const auto& g : slot.pre_outerwear) {
            if (!snapshot_has_slot(snap, g.slot_hash)) {
                stripped.push_back(g);
            }
        }
        if (!stripped.empty()) {
            slot.saved_outerwear     = std::move(stripped);
            slot.saved_fingerprint   = snap.core_fingerprint;
            slot.saved_perschar_hash = active_perschar;
            slot.state               = JacketState::ArmedArmorOn;
            slot.state_since_ms      = play_now;
            slot.has_pre_snapshot    = false;
            slot.pre_outerwear.clear();
            const uint64_t ac = g_armed_count.fetch_add(1u, std::memory_order_relaxed) + 1u;
            log_line(VISE_LOG_INFO, g_cfg.debug_log.load(std::memory_order_relaxed),
                     "armed #%llu (char=0x%08X): body armor stripped item=0x%08X state=0x%08X slot=0x%08X (count=%zu)",
                     static_cast<unsigned long long>(ac), char_hash,
                     slot.saved_outerwear[0].item_hash,
                     slot.saved_outerwear[0].state_hash,
                     slot.saved_outerwear[0].slot_hash,
                     slot.saved_outerwear.size());
        } else if (play_now >= slot.state_since_ms && (play_now - slot.state_since_ms) > 350u) {
            // Armor did not remove the jacket (compatible outerwear) — stay Idle.
            slot.state            = JacketState::Idle;
            slot.has_pre_snapshot = false;
            slot.pre_outerwear.clear();
        }
        return;
    }

    // Common invalidation checks for ArmedArmorOn / WaitingSettle / LoadingCollection:
    if (snap.core_fingerprint != slot.saved_fingerprint) {
        invalidate_slot(slot, "core_outfit_changed", true);
        return;
    }
    if (slot.saved_perschar_hash != 0u && active_perschar != slot.saved_perschar_hash) {
        invalidate_slot(slot, "perschar_outfit_changed", true);
        return;
    }
    // If the player already put a jacket back on manually, invalidate immediately (never overwrite).
    for (const auto& g : slot.saved_outerwear) {
        if (snapshot_has_slot(snap, g.slot_hash)) {
            invalidate_slot(slot, "outerwear_already_present", true);
            return;
        }
    }

    if (slot.state == JacketState::ArmedArmorOn) {
        if (!snap.has_body_armor) {
            // Body armor slot 0xF8BB65BE is now gone (shattered, 3s depleted strip, or manually unequipped).
            slot.state          = JacketState::WaitingSettle;
            slot.state_since_ms = play_now;
        }
        return;
    }

    if (slot.state == JacketState::WaitingSettle) {
        // If player re-equipped body armor before restore fired, stay cleanly armed!
        if (snap.has_body_armor) {
            slot.state          = JacketState::ArmedArmorOn;
            slot.state_since_ms = play_now;
            return;
        }
        const uint64_t elapsed = (play_now >= slot.state_since_ms) ? (play_now - slot.state_since_ms) : 0u;
        if (elapsed > g_cfg.max_defer_ms.load(std::memory_order_relaxed)) {
            invalidate_slot(slot, "defer_timeout", true);
            return;
        }
        if (elapsed < g_cfg.settle_delay_ms.load(std::memory_order_relaxed) || is_deferred_state(ped)) {
            return;
        }

        // Start one-shot temporary COutfitCollection build & async stream load (zero saved-outfit mutation).
        const uint32_t coll = invoke_u32_0(kNatRequestOutfitCollection, 0u);
        if (coll == 0u || (coll & 0xFFFFu) == 0xFFFFu) {
            invalidate_slot(slot, "request_collection_failed", true);
            return;
        }
        if (!invoke_copy_ped_outfit_to_coll(ped, coll)) {
            invoke_release_outfit_coll(coll);
            invalidate_slot(slot, "copy_ped_outfit_failed", true);
            return;
        }

        bool inserted_any = false;
        for (const auto& g : slot.saved_outerwear) {
            if (invoke_insert_outfit_coll_item(coll, g.item_hash, g.state_hash)) {
                inserted_any = true;
            }
        }
        if (!inserted_any) {
            invoke_release_outfit_coll(coll);
            invalidate_slot(slot, "insert_item_failed", true);
            return;
        }

        // Kick off engine asset streaming for this temporary collection.
        alignas(32) const uint8_t zero_cb[32]{};
        if (g_load_outfit_coll) {
            g_load_outfit_coll(coll, 6, zero_cb, zero_cb);
        }

        vise::NativeCall nc{};
        nc.push_u32(coll);
        uint64_t req_lo = 0u;
        uint32_t req_hi = 0u;
        if (g_host.invoke_native(kNatGetAppearanceOfColl, nc) == VISE_OK) {
            req_lo = nc.return_u64(0u);
            req_hi = nc.return_u32(1u);
        }

        slot.pending_coll   = coll;
        slot.pending_req_lo = req_lo;
        slot.pending_req_hi = req_hi;
        slot.has_req_id     = (req_lo != 0u || req_hi != 0u);
        slot.state          = JacketState::LoadingCollection;
        slot.state_since_ms = play_now;
        return;
    }

    if (slot.state == JacketState::LoadingCollection) {
        if (snap.has_body_armor) {
            release_pending_collection(slot, true);
            slot.state          = JacketState::ArmedArmorOn;
            slot.state_since_ms = play_now;
            return;
        }
        const uint64_t elapsed = (play_now >= slot.state_since_ms) ? (play_now - slot.state_since_ms) : 0u;
        if (elapsed > 3500u) {
            invalidate_slot(slot, "collection_load_timeout", true);
            return;
        }
        if (is_deferred_state(ped)) {
            return;
        }

        bool ready = false;
        bool use_apply_req = false;
        if (slot.has_req_id) {
            vise::NativeCall nc{};
            nc.push_u64(slot.pending_req_lo);
            nc.push_u32(slot.pending_req_hi);
            if (g_host.invoke_native(kNatHasOutfitRequestLoaded, nc) == VISE_OK && nc.return_bool()) {
                ready         = true;
                use_apply_req = true;
            }
        } else if (elapsed >= 150u) {
            // Fallback path if _GET_APPEARANCE returned 0: allow brief stream window then force-apply.
            ready         = true;
            use_apply_req = false;
        }

        if (!ready)
            return;

        if (use_apply_req) {
            vise::NativeCall nc{};
            nc.push_handle(ped);
            nc.push_u64(slot.pending_req_lo);
            nc.push_u32(slot.pending_req_hi);
            nc.push_bool(false);
            (void)g_host.invoke_native(kNatApplyInventoryItemToPed, nc);
        } else {
            vise::NativeCall nc{};
            nc.push_u32(slot.pending_coll);
            nc.push_u64(0u);
            nc.push_handle(ped);
            nc.push_u32(0u);
            (void)g_host.invoke_native(kNatForceApplyOutfitFromColl, nc);
        }

        const uint32_t restored_item  = slot.saved_outerwear[0].item_hash;
        const uint32_t restored_state = slot.saved_outerwear[0].state_hash;
        const uint32_t restored_slot  = slot.saved_outerwear[0].slot_hash;

        // Release temporary collection AND immediately clear memory (strict one-shot: never loops!).
        release_pending_collection(slot, true);
        slot.state = JacketState::Idle;
        slot.saved_outerwear.clear();
        slot.saved_fingerprint   = 0u;
        slot.saved_perschar_hash = 0u;
        slot.state_since_ms      = 0u;

        const uint64_t rc = g_restored_count.fetch_add(1u, std::memory_order_relaxed) + 1u;
        log_line(VISE_LOG_INFO, true,
                 "re-equipped jacket #%llu (char=0x%08X item=0x%08X state=0x%08X slot=0x%08X via=%s)",
                 static_cast<unsigned long long>(rc), char_hash,
                 restored_item, restored_state, restored_slot,
                 use_apply_req ? "ApplyInventoryItem" : "ForceApplyCollection");
    }
}

void rollback_registrations()
{
    g_shutting_down.store(true, std::memory_order_release);

    if (vise_handle_valid(g_tick_handle)) {
        g_host.unregister_tick(g_tick_handle);
        g_tick_handle = {};
    }

    // Bounded quiesce (~100 ms max) for any in-flight script tick before clearing state or helpers.
    for (int i = 0; i < 100 && g_tick_in_flight.load(std::memory_order_acquire) != 0u; ++i) {
        Sleep(1);
    }

    if (g_tick_in_flight.load(std::memory_order_acquire) == 0u) {
        reset_all_slots("shutdown", false);
        g_was_loading_prev        = false;
        g_loading_reset_done      = false;
        g_loading_settle_until_ms = 0u;
        g_last_tick_poll_ms       = 0u;
        g_armor_conflict_slots.clear();
        g_conflict_table_loaded  = false;
        g_initial_clothing_log   = false;
        g_ped_of_handle          = nullptr;
        g_wearer_of_entity_id    = nullptr;
        g_load_outfit_coll       = nullptr;
        g_get_slot_conflict_meta = nullptr;
        g_hud_screen_visible     = nullptr;
        g_image_base             = 0;
        g_image_size             = 0;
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
    g_shutting_down.store(false, std::memory_order_release);

    const std::wstring dir = get_plugin_directory();
    open_log_file(dir + L"AutoJacket.log");
    log_line(VISE_LOG_INFO, true, "v%s init (VISE ABI %u.%u)",
             kPluginVersion,
             static_cast<unsigned>(host->abi_major),
             static_cast<unsigned>(host->abi_minor));

    load_config(dir + L"AutoJacket.ini");

    if (!api.has_natives()) {
        log_line(VISE_LOG_WARN, true, "host lacks 'natives' capability — staying inert");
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
        img.base_address == 0) {
        log_line(VISE_LOG_WARN, true,
                 "unsupported game build: ts=0x%08X size=%llu (expected ts=0x%08X size=%llu) — staying inert",
                 img.coff_timestamp,
                 static_cast<unsigned long long>(img.image_size),
                 kExpectedCoffTimestamp,
                 static_cast<unsigned long long>(kExpectedImageSize));
        return VISE_OK;
    }

    g_image_base = img.base_address;
    g_image_size = img.image_size;

    const bool sigs_ok =
        verify_signature("PedOfHandle", kRvaPedOfHandle, kSigPedOfHandle) &&
        verify_signature("WearerOfEntityId", kRvaWearerOfEntityId, kSigWearerOfEntityId) &&
        verify_signature("LoadOutfitCollection", kRvaLoadOutfitCollection, kSigLoadOutfitCollection) &&
        verify_signature("GetSlotConflictMeta", kRvaGetSlotConflictMeta, kSigGetSlotConflictMeta) &&
        verify_signature("HudScreenVisible", kRvaHudScreenVisible, kSigHudScreenVisible);
    if (!sigs_ok) {
        rollback_registrations();
        return VISE_OK;
    }

    if (!is_readable_range(g_image_base + kRvaSlotConflictEntries, sizeof(void*)) ||
        !is_readable_range(g_image_base + kRvaSlotConflictCount, sizeof(uint16_t)) ||
        !is_readable_range(g_image_base + kRvaHudMgrPtr, sizeof(void*))) {
        log_line(VISE_LOG_WARN, true, "global outfit/HUD RVAs unreadable — staying inert");
        rollback_registrations();
        return VISE_OK;
    }

    g_ped_of_handle          = reinterpret_cast<PedOfHandleFn>(g_image_base + kRvaPedOfHandle);
    g_wearer_of_entity_id    = reinterpret_cast<WearerOfEntityIdFn>(g_image_base + kRvaWearerOfEntityId);
    g_load_outfit_coll       = reinterpret_cast<LoadOutfitCollectionFn>(g_image_base + kRvaLoadOutfitCollection);
    g_get_slot_conflict_meta = reinterpret_cast<GetSlotConflictMetaFn>(g_image_base + kRvaGetSlotConflictMeta);
    g_hud_screen_visible     = reinterpret_cast<HudScreenVisibleFn>(g_image_base + kRvaHudScreenVisible);

    if (const auto st = api.register_tick(&on_script_tick, nullptr, &g_tick_handle); st != VISE_OK) {
        log_line(VISE_LOG_WARN, true, "register_tick failed (%s) — staying inert", vise_status_name(st));
        rollback_registrations();
        return VISE_OK;
    }

    log_line(VISE_LOG_INFO, true,
             "initialized AutoJacket script tick #%u (zero inline hooks, zero DX12 hooks, BodyArmorSlot=0x%08X, JacketsSlot=0x%08X)",
             g_tick_handle.id, kSlotBodyArmor, kSlotJackets);
    return VISE_OK;
}

VISE_PLUGIN_SHUTDOWN(const vise_host_api_v1* host)
{
    if (g_host.get() != host)
        return;

    const bool had_tick = vise_handle_valid(g_tick_handle);
    rollback_registrations();

    if (had_tick) {
        log_line(VISE_LOG_INFO, true,
                 "shutdown: cleanly unregistered tick (armed=%llu restored=%llu invalidated=%llu)",
                 static_cast<unsigned long long>(g_armed_count.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(g_restored_count.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(g_invalidated_count.load(std::memory_order_relaxed)));
    } else {
        log_line(VISE_LOG_INFO, true, "shutdown: inert (no active tick)");
    }

    if (g_tick_in_flight.load(std::memory_order_acquire) == 0u) {
        g_host = vise::Host(nullptr);
    }
    close_log_file();
}
