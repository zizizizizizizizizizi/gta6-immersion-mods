// BetterAtm.cpp — First-party VISE ABI 1.6+ plugin for GTA VI 1.0.2.1 (v3.3.1)
//
// Pure native ATM stepper fix (ZERO overlay window, ZERO DX12 swapchain hooks, ZERO GDI/UI):
//   1. Authoritative ATM Screen Detection:
//        - Polls GTA VI's static HUD manager (g_HudMgr @ 0x0999ABD8 via HudScreenVisible
//          0x000E87B0 -> state == 2 visible) strictly for screen hash 0x81B00DFB (joaat("atm")).
//        - Zero work or field inspection during normal freeroam gameplay (Rule 1).
//   2. Type-Safe Native ViewModel Stepper Quantization (NO 65792 bool clobbering, NO snap-back):
//        - Hooks UI_NotifyField (0x01517F10) strictly when ATM screen 0x81B00DFB is active.
//        - Resolves field owner via GC_FindObj (0x0133BDA0) and exact field_type_enum via
//          g_ScriptDbTypeRegistry ([0x09E24DB0], SwissTable walk) — strictly accepts ONLY
//          integer fields (int32 0x05, uint32 0x06, int64 0x1F, uint64 0x20), rejecting
//          bool/int8/float/string/struct fields 100% of the time.
//        - Auto-detects InPlaceSticky vs SeparateBacking script counters and persists
//          desired_amount across pauses/releases for the entire transaction (only the hold-ramp
//          timer resets on pause/direction flip — never snaps back to the original amount!).
//        - Enforces configurable minimum discrete step ($100 default, never $1) and calm 3-tier
//          hold ramp ($100 -> $500 @ 700ms -> $1,000 @ 1600ms).
//   3. Strict Dynamic Story-Progression Cap Preservation & Commit Sync:
//        - Queries live per-slot dynamic capacities via CInventory::GetItemMaxCount (0x0149E500)
//          + GetSlotDef (0x03338D40) + GetCurrencyQty (0x00B1EF00) + GetPlayerInv (0x02EDE700)
//          and tightens with any live ATM ViewModel native cap sibling (e.g. $20k withdraw limit).
//        - Hooks Inventory_MoveItem_Impl (0x02ED6290) strictly while ATM screen 0x81B00DFB is
//          active for Cash<->Bank transfers so SeparateBacking scripts commit the exact displayed
//          quantized amount via a stack-copied MoveItemRequest clamped to live dynamic caps.
//        - Hooks UI_NotifyObj (0x044D1190) & UI_NotifyFieldHash (0x044D1200) (ATM-gated) to
//          detect ViewModel resets / Deposit<->Withdraw mode switches cleanly.
//        - Handles the SeparateBacking "raw counter hits 0 early while stepping down" edge case
//          on script tick via System32-only XInput slots 0..3 (Moonlight/Sunshine-safe).
//   4. SnappyMenus Coordination:
//        - Exports BetterAtm_IsAtmUiActive() and BetterAtm_GetAtmRepeatMs() so SnappyMenus.asi
//          switches UI repeat cadence to calm ATM timing (260/140 ms) without hook collision.
//
// 100% runtime-only, save-safe, fail-closed on PE/prologue/memory checks, clean unload.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <vise.hpp>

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
#include <share.h>
#include <cstring>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

constexpr const char* kPluginName    = "BetterAtm";
constexpr const char* kPluginVersion = "3.3.1";
constexpr const char* kPluginAuthor  = "gta6-mods";

// Verified GTA VI 1.0.2.1 (game_scarlett_master.exe) PE identity.
constexpr uint32_t kExpectedCoffTimestamp = 0x6AF783D4u;
constexpr uint64_t kExpectedImageSize     = 184995840ull; // 0x0B06D000
constexpr uint64_t kMaxExpectedImageSize  = kExpectedImageSize + (16ull << 20); // allow native-PC appended sections (.pcdata/.pctext)

// Verified hook & engine helper RVAs (1.0.2.1).
constexpr uint64_t kRvaUiNotifyField         = 0x01517F10ull; // Hook 1: UIEVENTS::_EVENTS_UI_NOTIFY_FIELD_CHANGED
constexpr uint64_t kRvaInventoryMoveItemImpl = 0x02ED6290ull; // Hook 2: CInventory::MoveItem_Impl
constexpr uint64_t kRvaUiNotifyObj           = 0x044D1190ull; // Hook 3: UIEVENTS::_EVENTS_UI_NOTIFY_OBJECT_CHANGED
constexpr uint64_t kRvaUiNotifyFieldHash     = 0x044D1200ull; // Hook 4: UIEVENTS::_EVENTS_UI_NOTIFY_FIELD_CHANGED_BY_HASH

constexpr uint64_t kRvaGcFindObj             = 0x0133BDA0ull; // void* GC_FindObj(void* ptr, uint8_t* out_found)
constexpr uint64_t kRvaGetPlayerInv          = 0x02EDE700ull; // void* GetPlayerInv()
constexpr uint64_t kRvaGetCurrencyQty        = 0x00B1EF00ull; // int64_t GetCurrencyQty(inv, item_hash, slot_hash)
constexpr uint64_t kRvaGetSlotDef            = 0x03338D40ull; // void* GetSlotDef(uint32_t slot_hash)
constexpr uint64_t kRvaGetItemMaxCount       = 0x0149E500ull; // int64_t CInventory::GetItemMaxCount(inv, item_hash, slot_def)
constexpr uint64_t kRvaHudScreenVisible      = 0x000E87B0ull; // uint8_t HudScreenVisible(entries, count, hash)

// Verified globals (1.0.2.1).
constexpr uint64_t kRvaScriptDbTypeRegistry  = 0x09E24DB0ull; // void* g_ScriptDbTypeRegistry (vtbl[6] LookupType)
constexpr uint64_t kRvaHudMgrPtr             = 0x0999ABD8ull; // void* g_HudMgr (+0x20 entries, +0x28 u16 count)
constexpr uint64_t kRvaAlertScreenMgrPtr     = 0x09E24DF8ull; // void* g_AlertScreenMgr (+0x14 u32 active)
constexpr uint64_t kRvaPhotoModeFlags        = 0x0A02CF1Cull; // uint8_t bit 0x20 = photo pause active

// Verified currency, slot, and HUD screen hashes (1.0.2.1).
constexpr uint32_t kHashCurrencyCash         = 0x7C407083u; // joaat("currency_cash")
constexpr uint32_t kHashSlotCash             = 0x96F2DE61u; // Wallet / Cash on hand
constexpr uint32_t kHashSlotBank             = 0x545AA73Au; // Bank Account
constexpr uint32_t kHashAtmScreen            = 0x81B00DFBu; // joaat("atm") — Table 1 T1[29]
constexpr uint32_t kHashPhotoModeScreen      = 0x440059D3u; // joaat("photo_mode")
constexpr uint32_t kHashPauseMenu            = 0x01C46AD2u; // joaat("pause_menu")
constexpr uint32_t kHashMapScreen            = 0x8646B488u; // joaat("map")
constexpr uint32_t kHashCredits              = 0xA053BDA2u; // joaat("credits")

// Verified struct offsets (1.0.2.1).
constexpr size_t kOffHudMgrEntries           = 0x20u;
constexpr size_t kOffHudMgrCount             = 0x28u;
constexpr size_t kOffAlertScreenActive       = 0x14u;
constexpr size_t kOffScriptTypeParent        = 0x20u; // owner_type inheritance chain (DB_RegTypeField_0133BC10)

// Verified ScriptDbTypeRegistry field_type_enum constants (ScriptTypeToEnum_012EC0C0).
constexpr uint8_t kFieldTypeBool             = 0x00u;
constexpr uint8_t kFieldTypeInt32            = 0x05u;
constexpr uint8_t kFieldTypeUInt32           = 0x06u;
constexpr uint8_t kFieldTypeInt64            = 0x1Fu;
constexpr uint8_t kFieldTypeUInt64           = 0x20u;

// Verified 1.0.2.1 native hashes.
constexpr uint64_t kNatIsCutscenePlaying        = 0x5729033625EDA6F2ull;
constexpr uint64_t kNatIsLoadingScreenActive    = 0x6F9A64F38E2B40A7ull;
constexpr uint64_t kNatIsInitLoadingActive      = 0x24BA3073F323F757ull;
constexpr uint64_t kNatIsScreenFadedOut         = 0x20D007B80AB8D37Full;
constexpr uint64_t kNatIsPlayerSwitchInProgress = 0xAD6886E212DF34E0ull;

// Exact 16-byte prologues verified against 1.0.2.1 game_scarlett_master.exe.
constexpr std::array<uint8_t, 16> kSigUiNotifyField = {
    0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x30, 0x48,
    0x89, 0xCE, 0xE8, 0x21, 0xFB, 0x26, 0xFF, 0x48
};
constexpr std::array<uint8_t, 16> kSigInventoryMoveItemImpl = {
    0x41, 0x56, 0x56, 0x57, 0x53, 0x48, 0x83, 0xEC,
    0x78, 0x48, 0x89, 0xD6, 0x48, 0x8D, 0x54, 0x24
};
constexpr std::array<uint8_t, 16> kSigUiNotifyObj = {
    0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x30, 0x48,
    0x89, 0xCE, 0xE8, 0xA1, 0x68, 0x2B, 0xFC, 0x48
};
constexpr std::array<uint8_t, 16> kSigUiNotifyFieldHash = {
    0x56, 0x57, 0x48, 0x83, 0xEC, 0x28, 0x48, 0x89,
    0xD6, 0x89, 0xCF, 0xE8, 0x30, 0x68, 0x2B, 0xFC
};
constexpr std::array<uint8_t, 16> kSigGcFindObj = {
    0x48, 0x8B, 0x05, 0xD1, 0x23, 0x89, 0x09, 0x49,
    0x89, 0xC8, 0x48, 0x39, 0xC8, 0x77, 0x3D, 0x48
};
constexpr std::array<uint8_t, 16> kSigGetPlayerInv = {
    0x48, 0x8B, 0x05, 0x31, 0x87, 0xC7, 0x07, 0x48,
    0x85, 0xC0, 0x74, 0x0B, 0x8B, 0x88, 0x9C, 0x00
};
constexpr std::array<uint8_t, 16> kSigGetCurrencyQty = {
    0x56, 0x57, 0x53, 0x48, 0x81, 0xEC, 0xA0, 0x00,
    0x00, 0x00, 0x48, 0x89, 0xCE, 0x89, 0x54, 0x24
};
constexpr std::array<uint8_t, 16> kSigGetSlotDef = {
    0x56, 0x48, 0x8B, 0x05, 0x58, 0xE8, 0x87, 0x07,
    0x48, 0x85, 0xC0, 0x74, 0x5D, 0x0F, 0xB7, 0x90
};
constexpr std::array<uint8_t, 16> kSigGetItemMaxCount = {
    0x56, 0x57, 0x48, 0x81, 0xEC, 0x98, 0x00, 0x00,
    0x00, 0x48, 0x8D, 0x05, 0x10, 0x84, 0x71, 0x09
};
constexpr std::array<uint8_t, 16> kSigHudScreenVisible = {
    0x56, 0x66, 0x85, 0xD2, 0x74, 0x57, 0x0F, 0xB7,
    0xD2, 0x48, 0x89, 0xC8, 0x49, 0x89, 0xD1, 0x4D
};

// Verified 0x48-byte MoveItemRequest passed to Inventory_MoveItem_Impl (0x02ED6290).
struct alignas(8) MoveItemRequest {
    uint64_t vtable;              // +0x00
    uint64_t unk08;               // +0x08
    uint32_t reason_hash;         // +0x10
    uint8_t  flag14;              // +0x14
    uint8_t  pad15[3];            // +0x15
    uint8_t  src_guid[16];        // +0x18
    uint8_t  dst_parent_guid[16]; // +0x28
    int64_t  quantity;            // +0x38
    uint32_t reserved40;          // +0x40
    uint32_t dst_slot_hash;       // +0x44: 0x545AA73A (Bank) or 0x96F2DE61 (Cash)
};
static_assert(sizeof(MoveItemRequest) == 0x48u);

// Minimal XInput structs (resolved exclusively from System32).
struct XInputGamepad {
    uint16_t wButtons;
    uint8_t  bLeftTrigger;
    uint8_t  bRightTrigger;
    int16_t  sThumbLX;
    int16_t  sThumbLY;
    int16_t  sThumbRX;
    int16_t  sThumbRY;
};
struct XInputState {
    uint32_t      dwPacketNumber;
    XInputGamepad Gamepad;
};
constexpr uint16_t kPadDpadLeft = 0x0004u;

using XInputGetStateFn   = uint32_t(WINAPI*)(uint32_t dwUserIndex, XInputState* pState);
using UiNotifyFieldFn    = void(__fastcall*)(void* field_ptr);
using UiNotifyObjFn      = void(__fastcall*)(void* obj_ptr);
using UiNotifyFieldHashFn= void(__fastcall*)(uint32_t field_hash, void* obj_ptr);
using InventoryMoveItemFn= void(__fastcall*)(void* inv, uint32_t* out_tx_id, const MoveItemRequest* req, uint8_t flags);
using GcFindObjFn        = void*(__fastcall*)(void* ptr, uint8_t* out_found);
using LookupTypeFn       = void*(__fastcall*)(void* reg, void* script_type);
using GetPlayerInvFn     = void*(__fastcall*)();
using GetCurrencyQtyFn   = int64_t(__fastcall*)(void* inv, uint32_t item_hash, uint32_t slot_hash);
using GetSlotDefFn       = void*(__fastcall*)(uint32_t slot_hash);
using GetItemMaxCountFn  = int64_t(__fastcall*)(void* inv, uint32_t item_hash, const void* slot_def);
using HudScreenVisibleFn = uint8_t(__fastcall*)(const void* entries, uint16_t count, uint32_t screen_hash);

vise::Host    g_host{};
vise_handle_t g_hook_ui_notify_field{};
vise_handle_t g_hook_move_item{};
vise_handle_t g_hook_ui_notify_obj{};
vise_handle_t g_hook_ui_notify_field_hash{};
vise_handle_t g_tick_handle{};

UiNotifyFieldFn     g_orig_ui_notify_field      = nullptr;
InventoryMoveItemFn g_orig_move_item            = nullptr;
UiNotifyObjFn       g_orig_ui_notify_obj        = nullptr;
UiNotifyFieldHashFn g_orig_ui_notify_field_hash = nullptr;
GcFindObjFn         g_gc_find_obj               = nullptr;
GetPlayerInvFn      g_get_player_inv            = nullptr;
GetCurrencyQtyFn    g_get_currency_qty          = nullptr;
GetSlotDefFn        g_get_slot_def              = nullptr;
GetItemMaxCountFn   g_get_item_max_count        = nullptr;
HudScreenVisibleFn  g_hud_screen_visible        = nullptr;
XInputGetStateFn    g_xinput_get_state          = nullptr;
HMODULE             g_xinput_mod                = nullptr;

std::atomic<uint64_t> g_image_base{0u};
std::atomic<uint64_t> g_image_size{0u};

struct Config {
    std::atomic<bool>     enabled{true};
    std::atomic<bool>     debug_log{false};
    // Discrete step & hold ramp (aligned with config/BetterAtm.ini: constant $500, never $1!)
    std::atomic<int32_t>  min_step_dollars{500};
    std::atomic<int32_t>  ramp_tier2_step{500};
    std::atomic<int32_t>  ramp_tier3_step{500};
    std::atomic<uint32_t> ramp_tier2_hold_ms{700u};
    std::atomic<uint32_t> ramp_tier3_hold_ms{1600u};
    // Brisk, predictable ATM repeat cadence exported to SnappyMenus.asi
    std::atomic<uint32_t> atm_repeat_delay_ms{150u};
    std::atomic<uint32_t> atm_repeat_interval_ms{80u};
};

Config g_cfg{};

// Live gameplay & dynamic inventory cap state.
std::atomic<bool>     g_shutting_down{false};
std::atomic<uint32_t> g_hook_in_flight{0u};
std::atomic<uint32_t> g_tick_in_flight{0u};

struct ActiveHookScope {
    ActiveHookScope() noexcept  { g_hook_in_flight.fetch_add(1u, std::memory_order_acq_rel); }
    ~ActiveHookScope() noexcept { g_hook_in_flight.fetch_sub(1u, std::memory_order_release); }
};

struct ActiveTickScope {
    ActiveTickScope() noexcept  { g_tick_in_flight.fetch_add(1u, std::memory_order_acq_rel); }
    ~ActiveTickScope() noexcept { g_tick_in_flight.fetch_sub(1u, std::memory_order_release); }
};

std::atomic<bool>    g_in_cutscene{true};
std::atomic<bool>    g_in_loading{true};
std::atomic<bool>    g_atm_screen_active{false};
std::atomic<int64_t> g_cash_balance{0};
std::atomic<int64_t> g_bank_balance{0};
std::atomic<int64_t> g_bank_cap{0};
std::atomic<int64_t> g_wallet_cap{0};
std::atomic<bool>    g_balances_valid{false};
void*                g_last_inv_ptr         = nullptr;
bool                 g_was_loading_prev     = false;
bool                 g_xinput_resolve_tried = false;

enum class BackingMode : uint8_t {
    Unknown = 0,
    InPlaceSticky = 1,
    SeparateBacking = 2,
};

struct ObservedField {
    void*    field_ptr       = nullptr;
    void*    obj_start       = nullptr;
    uint32_t field_hash      = 0u;
    uint64_t field_offset    = 0u;
    uint8_t  field_type_enum = 0xFFu;
    int64_t  last_raw        = 0;
    uint64_t last_ms         = 0u;
};

struct AtmStepperSession {
    bool        active             = false;
    bool        schema_logged      = false;
    void*       vm_obj             = nullptr;
    void*       vm_owner_type      = nullptr;
    void*       latched_field_ptr  = nullptr;
    uint32_t    latched_field_hash = 0u;
    uint64_t    latched_field_off  = 0u;
    uint8_t     latched_field_type = 0xFFu;
    BackingMode backing_mode       = BackingMode::Unknown;
    int64_t     desired_amount     = 0;
    int64_t     last_raw           = 0;
    int64_t     last_out           = 0;
    int64_t     vm_native_max      = 0;
    int         last_dir           = 0;
    uint64_t    hold_start_ms      = 0u;
    uint64_t    last_step_ms       = 0u;
    // Left-decrement fallback when SeparateBacking raw counter hits 0 before desired_amount
    bool        left_held_prev     = false;
    uint64_t    left_hold_start_ms = 0u;
    uint64_t    left_last_rep_ms   = 0u;
    std::array<ObservedField, 16> observed{};
};

std::mutex        g_stepper_mutex;
AtmStepperSession g_session{};

// Telemetry counters.
std::atomic<uint64_t> g_sessions_detected{0u};
std::atomic<uint64_t> g_stepper_quantized{0u};
std::atomic<uint64_t> g_commits_synced{0u};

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
        std::string prefixed = "[BetterAtm] ";
        prefixed += body;
        g_host.log(level, prefixed);
    }
}

// ---- INI configuration ------------------------------------------------------------------------

int32_t read_ini_i32(const std::wstring& ini_path, const wchar_t* section,
                     const wchar_t* key, int32_t def_val, int32_t min_val, int32_t max_val)
{
    const int val = static_cast<int>(GetPrivateProfileIntW(section, key, def_val, ini_path.c_str()));
    return std::clamp(val, min_val, max_val);
}

void load_config(const std::wstring& ini_path)
{
    const bool     enabled      = GetPrivateProfileIntW(L"General", L"Enabled", 1, ini_path.c_str()) != 0;
    const bool     debug_log    = GetPrivateProfileIntW(L"General", L"DebugLog", 0, ini_path.c_str()) != 0;

    // Enforce minimum step >= $50 (never $1!). Missing-INI defaults match config/BetterAtm.ini ($500/$500/$500, 150/80ms).
    const int32_t  min_step     = read_ini_i32(ini_path, L"Stepper", L"MinStepDollars", 500, 50, 5000);
    const int32_t  tier2_step   = read_ini_i32(ini_path, L"Stepper", L"RampTier2StepDollars", 500, min_step, 10000);
    const int32_t  tier3_step   = read_ini_i32(ini_path, L"Stepper", L"RampTier3StepDollars", 500, tier2_step, 50000);
    const uint32_t tier2_ms     = static_cast<uint32_t>(read_ini_i32(ini_path, L"Stepper", L"RampTier2HoldMs", 700, 200, 5000));
    const uint32_t tier3_ms     = static_cast<uint32_t>(read_ini_i32(ini_path, L"Stepper", L"RampTier3HoldMs", 1600, static_cast<int32_t>(tier2_ms), 10000));
    const uint32_t rep_delay_ms = static_cast<uint32_t>(read_ini_i32(ini_path, L"Stepper", L"AtmRepeatDelayMs", 150, 120, 1000));
    const uint32_t rep_int_ms   = static_cast<uint32_t>(read_ini_i32(ini_path, L"Stepper", L"AtmRepeatIntervalMs", 80, 60, 600));

    g_cfg.enabled.store(enabled, std::memory_order_relaxed);
    g_cfg.debug_log.store(debug_log, std::memory_order_relaxed);
    g_cfg.min_step_dollars.store(min_step, std::memory_order_relaxed);
    g_cfg.ramp_tier2_step.store(tier2_step, std::memory_order_relaxed);
    g_cfg.ramp_tier3_step.store(tier3_step, std::memory_order_relaxed);
    g_cfg.ramp_tier2_hold_ms.store(tier2_ms, std::memory_order_relaxed);
    g_cfg.ramp_tier3_hold_ms.store(tier3_ms, std::memory_order_relaxed);
    g_cfg.atm_repeat_delay_ms.store(rep_delay_ms, std::memory_order_relaxed);
    g_cfg.atm_repeat_interval_ms.store(rep_int_ms, std::memory_order_relaxed);

    log_line(VISE_LOG_INFO, true,
             "config: Enabled=%d Step=$%d/$%d/$%d(@%u/%ums) AtmRepeat=%u/%ums Debug=%d (native stepper only, zero overlay)",
             enabled ? 1 : 0, min_step, tier2_step, tier3_step, tier2_ms, tier3_ms,
             rep_delay_ms, rep_int_ms, debug_log ? 1 : 0);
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

// Zero-syscall runtime SEH safe memory helpers (<10 ns, zero C++ unwind objects).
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

template <typename T>
bool safe_write_pod(uint64_t addr, const T& val) noexcept
{
    static_assert(std::is_trivially_copyable_v<T>);
    if (!is_canonical_user_addr(addr, sizeof(T)))
        return false;
    __try {
        std::memcpy(reinterpret_cast<void*>(addr), &val, sizeof(T));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool verify_signature(const char* name, uint64_t rva, std::span<const uint8_t> expected)
{
    const uint64_t img_base = g_image_base.load(std::memory_order_acquire);
    const uint64_t img_size = g_image_size.load(std::memory_order_acquire);
    if (rva >= img_size || expected.size() > img_size - rva) {
        log_line(VISE_LOG_WARN, true, "signature check failed: %s RVA 0x%llX out of image range", name, rva);
        return false;
    }
    const uint64_t addr = img_base + rva;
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

// ---- System32 XInput & Focus Helpers (Rule 3) -------------------------------------------------

bool is_game_foreground()
{
    const HWND fg = GetForegroundWindow();
    if (!fg)
        return false;
    DWORD pid = 0;
    GetWindowThreadProcessId(fg, &pid);
    return pid == GetCurrentProcessId();
}

bool is_gamepad_allowed()
{
    const HWND fg = GetForegroundWindow();
    if (!fg)
        return true; // Moonlight/Sunshine borderless or null-fg streaming edge case
    DWORD pid = 0;
    GetWindowThreadProcessId(fg, &pid);
    return pid == GetCurrentProcessId();
}

void resolve_xinput()
{
    if (std::atomic_ref<XInputGetStateFn>(g_xinput_get_state).load(std::memory_order_acquire) || g_xinput_resolve_tried)
        return;
    g_xinput_resolve_tried = true;

    // Rule 3: Load real Windows XInput exclusively from System32 (never VISE's proxy DLL).
    wchar_t sys_dir[MAX_PATH] = {};
    const UINT sys_len = GetSystemDirectoryW(sys_dir, static_cast<UINT>(std::size(sys_dir)));
    const wchar_t* dll_names[] = { L"xinput1_4.dll", L"xinput9_1_0.dll", L"xinput1_3.dll" };

    if (sys_len > 0u && sys_len < std::size(sys_dir) - 20u) {
        std::wstring base_dir(sys_dir, sys_len);
        if (!base_dir.empty() && base_dir.back() != L'\\')
            base_dir.push_back(L'\\');
        for (const wchar_t* name : dll_names) {
            const std::wstring full = base_dir + name;
            HMODULE h = LoadLibraryW(full.c_str());
            if (h) {
                if (FARPROC p = GetProcAddress(h, "XInputGetState")) {
                    g_xinput_mod = h;
                    std::atomic_ref<XInputGetStateFn>(g_xinput_get_state).store(
                        reinterpret_cast<XInputGetStateFn>(p), std::memory_order_release);
                    return;
                }
                FreeLibrary(h);
            }
        }
    }
}

bool is_left_input_held()
{
    if (is_gamepad_allowed()) {
        resolve_xinput();
        const auto xinput_fn = std::atomic_ref<XInputGetStateFn>(g_xinput_get_state).load(std::memory_order_acquire);
        if (xinput_fn) {
            for (uint32_t slot = 0u; slot < 4u; ++slot) {
                XInputState pad{};
                if (xinput_fn(slot, &pad) != 0u)
                    continue;
                if ((pad.Gamepad.wButtons & kPadDpadLeft) != 0u || pad.Gamepad.sThumbLX <= -18000)
                    return true;
            }
        }
    }
    if (is_game_foreground()) {
        if ((GetAsyncKeyState(VK_LEFT) & 0x8000) != 0 || (GetAsyncKeyState('A') & 0x8000) != 0)
            return true;
    }
    return false;
}

// ---- HUD Screen Detection & Hard Blocks -------------------------------------------------------

bool is_hud_screen_visible(uint32_t screen_hash)
{
    const auto hud_vis_fn = std::atomic_ref<HudScreenVisibleFn>(g_hud_screen_visible).load(std::memory_order_acquire);
    const uint64_t img_base = g_image_base.load(std::memory_order_acquire);
    if (g_shutting_down.load(std::memory_order_acquire) || !hud_vis_fn || img_base == 0u)
        return false;
    const uint8_t* hud_mgr = nullptr;
    if (!safe_read_pod(img_base + kRvaHudMgrPtr, hud_mgr) || !hud_mgr)
        return false;
    const uint64_t hm_addr = reinterpret_cast<uint64_t>(hud_mgr);
    const void* entries = nullptr;
    uint16_t count = 0u;
    if (!safe_read_pod(hm_addr + kOffHudMgrEntries, entries) ||
        !safe_read_pod(hm_addr + kOffHudMgrCount, count) ||
        !entries || count == 0u || count > 2048u) {
        return false;
    }
    constexpr size_t kHudScreenEntrySize = 16u;
    if (!is_canonical_user_addr(reinterpret_cast<uint64_t>(entries),
                                static_cast<size_t>(count) * kHudScreenEntrySize)) {
        return false;
    }
    return hud_vis_fn(entries, count, screen_hash) != 0u;
}

// Authoritative ATM HUD screen check (0x81B00DFB, HudScreenVisible state == 2 visible).
bool is_atm_hud_screen_active()
{
    return is_hud_screen_visible(kHashAtmScreen);
}

bool is_alert_screen_active()
{
    const uint64_t img_base = g_image_base.load(std::memory_order_acquire);
    if (img_base == 0u)
        return true;
    const uint8_t* alert_mgr = nullptr;
    if (!safe_read_pod(img_base + kRvaAlertScreenMgrPtr, alert_mgr))
        return true;
    if (!alert_mgr)
        return false;
    uint32_t active = 0u;
    if (!safe_read_pod(reinterpret_cast<uint64_t>(alert_mgr) + kOffAlertScreenActive, active))
        return true;
    return active != 0u;
}

bool is_hard_blocked_state()
{
    if (g_in_cutscene.load(std::memory_order_relaxed) ||
        g_in_loading.load(std::memory_order_relaxed) ||
        is_alert_screen_active()) {
        return true;
    }
    const uint64_t img_base = g_image_base.load(std::memory_order_acquire);
    if (img_base == 0u)
        return true;
    uint8_t photo_flags = 0u;
    if (!safe_read_pod(img_base + kRvaPhotoModeFlags, photo_flags) || (photo_flags & 0x20u) != 0u)
        return true;
    return is_hud_screen_visible(kHashPauseMenu) ||
           is_hud_screen_visible(kHashMapScreen) ||
           is_hud_screen_visible(kHashPhotoModeScreen) ||
           is_hud_screen_visible(kHashCredits);
}

// ---- ScriptDbTypeRegistry Reflection (Exact Field Type & Sibling Inspection) ------------------

struct ReflectedField {
    uint32_t field_hash      = 0u;
    uint64_t field_offset    = 0u;
    uint8_t  field_type_enum = 0xFFu;
    uint8_t  byte_size       = 0u;
};

bool is_supported_int_type(uint8_t field_type_enum)
{
    return field_type_enum == kFieldTypeInt32 ||
           field_type_enum == kFieldTypeUInt32 ||
           field_type_enum == kFieldTypeInt64 ||
           field_type_enum == kFieldTypeUInt64;
}

bool read_typed_int(const void* ptr, uint8_t field_type_enum, int64_t& out_val)
{
    if (!ptr)
        return false;
    const uint64_t addr = reinterpret_cast<uint64_t>(ptr);
    if (field_type_enum == kFieldTypeInt32) {
        int32_t v = 0;
        if ((addr & 3u) != 0u || !safe_read_pod(addr, v))
            return false;
        out_val = static_cast<int64_t>(v);
        return true;
    }
    if (field_type_enum == kFieldTypeUInt32) {
        uint32_t v = 0u;
        if ((addr & 3u) != 0u || !safe_read_pod(addr, v))
            return false;
        out_val = static_cast<int64_t>(v);
        return true;
    }
    if (field_type_enum == kFieldTypeInt64) {
        int64_t v = 0;
        if ((addr & 7u) != 0u || !safe_read_pod(addr, v))
            return false;
        out_val = v;
        return true;
    }
    if (field_type_enum == kFieldTypeUInt64) {
        uint64_t u = 0u;
        if ((addr & 7u) != 0u || !safe_read_pod(addr, u) || u > static_cast<uint64_t>(INT64_MAX))
            return false;
        out_val = static_cast<int64_t>(u);
        return true;
    }
    return false;
}

bool write_typed_int(void* ptr, uint8_t field_type_enum, int64_t val)
{
    if (!ptr || val < 0)
        return false;
    const uint64_t addr = reinterpret_cast<uint64_t>(ptr);
    if (field_type_enum == kFieldTypeInt32) {
        if ((addr & 3u) != 0u || val > INT32_MAX)
            return false;
        return safe_write_pod(addr, static_cast<int32_t>(val));
    }
    if (field_type_enum == kFieldTypeUInt32) {
        if ((addr & 3u) != 0u || val > static_cast<int64_t>(UINT32_MAX))
            return false;
        return safe_write_pod(addr, static_cast<uint32_t>(val));
    }
    if (field_type_enum == kFieldTypeInt64) {
        if ((addr & 7u) != 0u)
            return false;
        return safe_write_pod(addr, val);
    }
    if (field_type_enum == kFieldTypeUInt64) {
        if ((addr & 7u) != 0u)
            return false;
        return safe_write_pod(addr, static_cast<uint64_t>(val));
    }
    return false;
}

// Walks g_ScriptDbTypeRegistry ([0x09E24DB0], vtbl[6] LookupType) for `owner_type` (and up to 8
// parent types via [owner_type + 0x20]) to resolve exact field_type_enum & sibling integer fields.
bool reflect_script_field(void* field_ptr, void*& out_obj_start, void*& out_owner_type,
                          ReflectedField& out_field, std::vector<ReflectedField>* out_int_siblings)
{
    const auto gc_find_obj = std::atomic_ref<GcFindObjFn>(g_gc_find_obj).load(std::memory_order_acquire);
    const uint64_t img_base = g_image_base.load(std::memory_order_acquire);
    const uint64_t img_size = g_image_size.load(std::memory_order_acquire);
    if (!gc_find_obj || !field_ptr || img_base == 0u || img_size == 0u)
        return false;

    uint8_t found = 0u;
    void* obj_start = gc_find_obj(field_ptr, &found);
    if (found == 0u || !obj_start)
        return false;

    const uint64_t obj_addr   = reinterpret_cast<uint64_t>(obj_start);
    const uint64_t field_addr = reinterpret_cast<uint64_t>(field_ptr);
    if (field_addr < obj_addr + 8u || field_addr - obj_addr > 0x4000u)
        return false;

    void* owner_type = nullptr;
    if (!safe_read_pod(obj_addr, owner_type) || !owner_type)
        return false;

    const uint64_t target_off = field_addr - obj_addr - 8u;

    void* reg = nullptr;
    if (!safe_read_pod(img_base + kRvaScriptDbTypeRegistry, reg) || !reg)
        return false;
    void* const* vtbl = nullptr;
    if (!safe_read_pod(reinterpret_cast<uint64_t>(reg), vtbl) || !vtbl)
        return false;
    void* lookup_ptr = nullptr;
    if (!safe_read_pod(reinterpret_cast<uint64_t>(vtbl) + 6u * sizeof(void*), lookup_ptr) || !lookup_ptr)
        return false;
    const uint64_t lookup_addr = reinterpret_cast<uint64_t>(lookup_ptr);
    if (lookup_addr < img_base || (lookup_addr - img_base) >= img_size)
        return false;
    const auto lookup_type = reinterpret_cast<LookupTypeFn>(lookup_ptr);

    bool matched_target = false;
    void* cur_type = owner_type;
    for (int depth = 0; depth < 8 && cur_type != nullptr; ++depth) {
        void* next_parent = nullptr;
        if (!safe_read_pod(reinterpret_cast<uint64_t>(cur_type) + kOffScriptTypeParent, next_parent))
            break;

        void* type_entry = lookup_type(reg, cur_type);
        if (type_entry) {
            const uint64_t te_addr = reinterpret_cast<uint64_t>(type_entry);
            uint32_t raw_gc = 0u;
            const uint8_t* groups = nullptr;
            if (safe_read_pod(te_addr, raw_gc) && safe_read_pod(te_addr + 0x10u, groups)) {
                const uint32_t group_count = raw_gc & 0x0FFFFFFFu;
                if (groups && group_count > 0u && group_count <= 64u) {
                    const uint64_t groups_addr = reinterpret_cast<uint64_t>(groups);
                    for (uint32_t g = 0u; g < group_count; ++g) {
                        const uint64_t grp_addr = groups_addr + static_cast<size_t>(g) * 0x210u;
                        for (uint32_t i = 0u; i < 16u; ++i) {
                            uint8_t ctrl = 0x80u;
                            if (!safe_read_pod(grp_addr + i, ctrl) || (ctrl & 0x80u) != 0u)
                                continue; // empty or deleted SwissTable slot
                            const uint64_t slot_addr = grp_addr + 0x10u + static_cast<size_t>(i) * 0x20u;
                            const void* field_desc = nullptr;
                            if (!safe_read_pod(slot_addr + 0x08u, field_desc) || !field_desc)
                                continue;
                            ReflectedField rf{};
                            if (!safe_read_pod(slot_addr + 0x00u, rf.field_hash) ||
                                !safe_read_pod(slot_addr + 0x10u, rf.field_offset) ||
                                !safe_read_pod(slot_addr + 0x1Eu, rf.field_type_enum) ||
                                !safe_read_pod(slot_addr + 0x1Fu, rf.byte_size) ||
                                rf.field_offset > 0x4000u) {
                                continue;
                            }
                            if (rf.field_offset == target_off && !matched_target) {
                                out_field = rf;
                                matched_target = true;
                            }
                            if (out_int_siblings && is_supported_int_type(rf.field_type_enum) && out_int_siblings->size() < 32u) {
                                out_int_siblings->push_back(rf);
                            }
                        }
                    }
                }
            }
        }

        cur_type = next_parent;
    }

    if (!matched_target)
        return false;

    out_obj_start  = obj_start;
    out_owner_type = owner_type;
    return true;
}

// ---- Dynamic Story-Progression Caps & Balance Queries -----------------------------------------

struct LiveCaps {
    int64_t cash         = 0;
    int64_t bank         = 0;
    int64_t bank_cap     = 0;
    int64_t wallet_cap   = 0;
    int64_t max_deposit  = 0;
    int64_t max_withdraw = 0;
    bool    valid        = false;
};

LiveCaps query_live_caps_now(void* inv_override = nullptr)
{
    LiveCaps out{};
    const auto get_currency_qty   = std::atomic_ref<GetCurrencyQtyFn>(g_get_currency_qty).load(std::memory_order_acquire);
    const auto get_player_inv     = std::atomic_ref<GetPlayerInvFn>(g_get_player_inv).load(std::memory_order_acquire);
    const auto get_slot_def       = std::atomic_ref<GetSlotDefFn>(g_get_slot_def).load(std::memory_order_acquire);
    const auto get_item_max_count = std::atomic_ref<GetItemMaxCountFn>(g_get_item_max_count).load(std::memory_order_acquire);
    if (!get_currency_qty)
        return out;

    void* inv = inv_override ? inv_override : (get_player_inv ? get_player_inv() : nullptr);
    if (!inv)
        return out;

    out.cash = std::max<int64_t>(0, get_currency_qty(inv, kHashCurrencyCash, kHashSlotCash));
    out.bank = std::max<int64_t>(0, get_currency_qty(inv, kHashCurrencyCash, kHashSlotBank));

    if (get_slot_def && get_item_max_count) {
        if (void* bank_def = get_slot_def(kHashSlotBank)) {
            out.bank_cap = std::max<int64_t>(0, get_item_max_count(inv, kHashCurrencyCash, bank_def));
        }
        if (void* cash_def = get_slot_def(kHashSlotCash)) {
            out.wallet_cap = std::max<int64_t>(0, get_item_max_count(inv, kHashCurrencyCash, cash_def));
        }
    }

    const int64_t bank_room   = (out.bank_cap > 0) ? std::max<int64_t>(0, out.bank_cap - out.bank) : out.cash;
    const int64_t wallet_room = (out.wallet_cap > 0) ? std::max<int64_t>(0, out.wallet_cap - out.cash) : out.bank;
    out.max_deposit  = std::min(out.cash, bank_room);
    out.max_withdraw = std::min(out.bank, wallet_room);
    out.valid        = true;
    return out;
}

LiveCaps read_cached_caps()
{
    LiveCaps out{};
    if (!g_balances_valid.load(std::memory_order_relaxed))
        return out;
    out.cash       = g_cash_balance.load(std::memory_order_relaxed);
    out.bank       = g_bank_balance.load(std::memory_order_relaxed);
    out.bank_cap   = g_bank_cap.load(std::memory_order_relaxed);
    out.wallet_cap = g_wallet_cap.load(std::memory_order_relaxed);
    const int64_t bank_room   = (out.bank_cap > 0) ? std::max<int64_t>(0, out.bank_cap - out.bank) : out.cash;
    const int64_t wallet_room = (out.wallet_cap > 0) ? std::max<int64_t>(0, out.wallet_cap - out.cash) : out.bank;
    out.max_deposit  = std::min(out.cash, bank_room);
    out.max_withdraw = std::min(out.bank, wallet_room);
    out.valid        = true;
    return out;
}

// ---- Calm Stepper Math (Zero Snap-Back, Dynamic Cap Clamped) ----------------------------------

int32_t compute_calm_step_dollars(uint64_t hold_ms)
{
    const uint32_t t3_ms = g_cfg.ramp_tier3_hold_ms.load(std::memory_order_relaxed);
    const uint32_t t2_ms = g_cfg.ramp_tier2_hold_ms.load(std::memory_order_relaxed);
    if (hold_ms >= t3_ms)
        return g_cfg.ramp_tier3_step.load(std::memory_order_relaxed);
    if (hold_ms >= t2_ms)
        return g_cfg.ramp_tier2_step.load(std::memory_order_relaxed);
    return g_cfg.min_step_dollars.load(std::memory_order_relaxed);
}

int64_t quantize_step_amount(int64_t current_desired, int dir, int32_t step, int64_t cap)
{
    if (cap <= 0 || step <= 0 || dir == 0)
        return std::clamp<int64_t>(current_desired, 0, std::max<int64_t>(0, cap));

    const int64_t cur = std::clamp<int64_t>(current_desired, 0, cap);
    int64_t next = cur;
    if (dir > 0) {
        next = ((cur / step) + 1) * static_cast<int64_t>(step);
        if (next > cap)
            next = cap;
    } else {
        if ((cur % step) != 0) {
            next = (cur / step) * static_cast<int64_t>(step);
        } else {
            next = cur - static_cast<int64_t>(step);
        }
        if (next < 0)
            next = 0;
    }
    return next;
}

int64_t compute_effective_stepper_cap(const LiveCaps& caps, int64_t vm_native_max)
{
    if (!caps.valid)
        return 0;

    int64_t cap = 0;
    if (caps.cash == 0 && caps.bank > 0) {
        cap = caps.max_withdraw;
    } else if (caps.bank == 0 && caps.cash > 0) {
        cap = caps.max_deposit;
    } else {
        cap = std::max(caps.max_deposit, caps.max_withdraw);
    }

    if (vm_native_max > 0 && (cap <= 0 || vm_native_max < cap)) {
        cap = vm_native_max;
    }
    return std::max<int64_t>(0, cap);
}

int64_t detect_vm_native_max(void* obj_start, uint64_t stepper_off,
                             const std::vector<ReflectedField>& int_siblings,
                             const LiveCaps& caps)
{
    const int64_t upper_bal = std::max(caps.cash, caps.bank);
    if (!obj_start || upper_bal <= 0)
        return 0;

    // Count occurrences of live Cash / Bank balances among non-stepper siblings so a single
    // balance display field NEVER mis-caps the opposite tab (e.g. Cash balance capping Withdraw),
    // while a genuine duplicate max-amount sibling (e.g. max_deposit == cash alongside the Cash
    // display, or >=3 hits when cash == bank) is still recognized accurately.
    int cash_hits = 0;
    int bank_hits = 0;
    for (const auto& sf : int_siblings) {
        if (sf.field_offset == stepper_off)
            continue;
        const void* ptr = static_cast<const uint8_t*>(obj_start) + 8u + sf.field_offset;
        int64_t val = 0;
        if (!read_typed_int(ptr, sf.field_type_enum, val))
            continue;
        if (caps.cash > 0 && val == caps.cash)
            ++cash_hits;
        if (caps.bank > 0 && val == caps.bank)
            ++bank_hits;
    }
    const int dup_threshold = (caps.cash == caps.bank) ? 3 : 2;

    int64_t best_cap = 0;
    for (const auto& sf : int_siblings) {
        if (sf.field_offset == stepper_off)
            continue;
        const void* ptr = static_cast<const uint8_t*>(obj_start) + 8u + sf.field_offset;
        int64_t val = 0;
        if (!read_typed_int(ptr, sf.field_type_enum, val))
            continue;
        if (val < 100 || val > upper_bal)
            continue;
        const bool is_balance_val = (val == caps.cash || val == caps.bank);
        if (is_balance_val) {
            const bool has_dup_cap =
                (val == caps.cash && cash_hits >= dup_threshold) ||
                (val == caps.bank && bank_hits >= dup_threshold);
            if (!has_dup_cap)
                continue;
            if (val == caps.max_deposit || val == caps.max_withdraw) {
                return val;
            }
            continue;
        }
        // Prefer exact match with known dynamic room caps; otherwise only accept plausible
        // large ATM per-transaction limit multiples (>= $5,000 and multiple of $5,000, e.g. $20,000)
        // so small %100==0 ViewModel siblings (steps/presets/ms timers) can never mis-cap the stepper.
        if (val == caps.max_deposit || val == caps.max_withdraw) {
            return val;
        }
        if (val == caps.bank_cap || val == caps.wallet_cap ||
            val == static_cast<int64_t>(g_cfg.min_step_dollars.load(std::memory_order_relaxed)) ||
            val == static_cast<int64_t>(g_cfg.ramp_tier2_step.load(std::memory_order_relaxed)) ||
            val == static_cast<int64_t>(g_cfg.ramp_tier3_step.load(std::memory_order_relaxed))) {
            continue;
        }
        if (val >= 5000 && (val % 5000) == 0 && (best_cap == 0 || val > best_cap)) {
            best_cap = val;
        }
    }
    return best_cap;
}

void reset_stepper_session_locked()
{
    g_session = AtmStepperSession{};
}

void reset_stepper_transaction_locked()
{
    g_session.desired_amount     = 0;
    g_session.last_raw           = 0;
    g_session.last_out           = 0;
    g_session.vm_native_max      = 0;
    g_session.backing_mode       = BackingMode::Unknown;
    g_session.last_dir           = 0;
    g_session.hold_start_ms      = 0u;
    g_session.last_step_ms       = 0u;
    g_session.left_held_prev     = false;
    g_session.left_hold_start_ms = 0u;
    g_session.left_last_rep_ms   = 0u;
}

void reset_all_caches_on_transition(const char* reason)
{
    const bool was_atm = g_atm_screen_active.exchange(false, std::memory_order_relaxed);
    g_balances_valid.store(false, std::memory_order_relaxed);
    g_last_inv_ptr = nullptr;
    {
        std::lock_guard<std::mutex> lock(g_stepper_mutex);
        reset_stepper_session_locked();
    }
    if (was_atm) {
        log_line(VISE_LOG_INFO, g_cfg.debug_log.load(std::memory_order_relaxed),
                 "ATM session ended (%s)", reason);
    }
}

void refresh_balances_main_thread()
{
    const auto get_player_inv   = std::atomic_ref<GetPlayerInvFn>(g_get_player_inv).load(std::memory_order_acquire);
    const auto get_currency_qty = std::atomic_ref<GetCurrencyQtyFn>(g_get_currency_qty).load(std::memory_order_acquire);
    if (!get_player_inv || !get_currency_qty)
        return;

    void* inv = get_player_inv();
    if (!inv) {
        if (g_last_inv_ptr != nullptr) {
            reset_all_caches_on_transition("player_inv_null");
        } else {
            g_balances_valid.store(false, std::memory_order_relaxed);
        }
        return;
    }

    const bool inv_changed = (inv != g_last_inv_ptr);
    if (inv_changed) {
        if (g_last_inv_ptr != nullptr) {
            reset_all_caches_on_transition("player_inv_switched");
        }
        g_last_inv_ptr = inv;
    }

    const LiveCaps caps = query_live_caps_now(inv);
    if (!caps.valid)
        return;

    const int64_t prev_cash = g_cash_balance.exchange(caps.cash, std::memory_order_relaxed);
    const int64_t prev_bank = g_bank_balance.exchange(caps.bank, std::memory_order_relaxed);
    g_bank_cap.store(caps.bank_cap, std::memory_order_relaxed);
    g_wallet_cap.store(caps.wallet_cap, std::memory_order_relaxed);
    const bool was_valid = g_balances_valid.exchange(true, std::memory_order_relaxed);

    static void* s_last_logged_inv_ptr = nullptr;
    if ((!was_valid || inv_changed) && (inv != s_last_logged_inv_ptr || g_cfg.debug_log.load(std::memory_order_relaxed))) {
        s_last_logged_inv_ptr = inv;
        log_line(VISE_LOG_INFO, g_cfg.debug_log.load(std::memory_order_relaxed),
                 "player inventory resolved: inv=0x%p Cash=$%lld Bank=$%lld BankCap=$%lld WalletCap=$%lld",
                 inv,
                 static_cast<long long>(caps.cash),
                 static_cast<long long>(caps.bank),
                 static_cast<long long>(caps.bank_cap),
                 static_cast<long long>(caps.wallet_cap));
    }

    // If balances changed during an ATM session (transaction completed), reset stepper transaction cleanly.
    if (was_valid && !inv_changed && (caps.cash != prev_cash || caps.bank != prev_bank) &&
        g_atm_screen_active.load(std::memory_order_relaxed)) {
        std::lock_guard<std::mutex> lock(g_stepper_mutex);
        if (g_session.active && g_session.desired_amount != 0) {
            reset_stepper_transaction_locked();
        }
    }
}

// ---- Hook 1: UI_NotifyField (RVA 0x01517F10) --------------------------------------------------

void __fastcall detour_ui_notify_field(void* field_ptr)
{
    ActiveHookScope hook_scope;
    const auto orig_fn = std::atomic_ref<UiNotifyFieldFn>(g_orig_ui_notify_field).load(std::memory_order_acquire);
    if (!orig_fn)
        return;

    if (g_shutting_down.load(std::memory_order_acquire)) {
        orig_fn(field_ptr);
        return;
    }

    // Rule 1: Strict ATM-screen-only gate — 100% pass-through during normal freeroam gameplay!
    if (!field_ptr ||
        !g_cfg.enabled.load(std::memory_order_relaxed) ||
        !is_atm_hud_screen_active() ||
        is_hard_blocked_state()) {
        orig_fn(field_ptr);
        return;
    }

    void* obj_start  = nullptr;
    void* owner_type = nullptr;
    ReflectedField rf{};
    std::vector<ReflectedField> int_siblings;
    if (!reflect_script_field(field_ptr, obj_start, owner_type, rf, &int_siblings)) {
        orig_fn(field_ptr);
        return;
    }

    // Rule 2 & Bug 1 fix: ONLY accept true integer fields (int32/uint32/int64/uint64).
    // Strictly rejects bool (0x00), int8/uint8, float, string, struct — eliminating 65792 clobbering.
    if (!is_supported_int_type(rf.field_type_enum)) {
        orig_fn(field_ptr);
        return;
    }

    int64_t cur_val = 0;
    if (!read_typed_int(field_ptr, rf.field_type_enum, cur_val)) {
        orig_fn(field_ptr);
        return;
    }

    LiveCaps caps = query_live_caps_now();
    if (!caps.valid) {
        caps = read_cached_caps();
    }
    if (!caps.valid) {
        orig_fn(field_ptr);
        return;
    }

    const uint64_t now = GetTickCount64();
    const int32_t min_step = g_cfg.min_step_dollars.load(std::memory_order_relaxed);

    {
        std::lock_guard<std::mutex> lock(g_stepper_mutex);
        g_session.active        = true;
        g_session.vm_obj        = obj_start;
        g_session.vm_owner_type = owner_type;

        // One concise schema diagnostic line per ATM session (never spammy).
        if (!g_session.schema_logged) {
            g_session.schema_logged = true;
            char sib_buf[256] = {};
            size_t pos = 0u;
            for (const auto& sf : int_siblings) {
                int64_t sv = 0;
                const void* sp = static_cast<const uint8_t*>(obj_start) + 8u + sf.field_offset;
                if (!read_typed_int(sp, sf.field_type_enum, sv))
                    continue;
                const int n = std::snprintf(
                    sib_buf + pos, sizeof(sib_buf) - pos,
                    "%s0x%08X@0x%llX(t=0x%02X)=%lld",
                    pos ? ", " : "",
                    sf.field_hash,
                    static_cast<unsigned long long>(sf.field_offset),
                    static_cast<unsigned>(sf.field_type_enum),
                    static_cast<long long>(sv));
                if (n <= 0)
                    break;
                const size_t rem = sizeof(sib_buf) - 1u - pos;
                pos += (static_cast<size_t>(n) < rem) ? static_cast<size_t>(n) : rem;
                if (pos + 24u >= sizeof(sib_buf))
                    break;
            }
            log_line(VISE_LOG_INFO, g_cfg.debug_log.load(std::memory_order_relaxed),
                     "ATM ViewModel schema: type=0x%p cash=$%lld bank=$%lld bankCap=$%lld walletCap=$%lld intFields=[%s]",
                     owner_type,
                     static_cast<long long>(caps.cash),
                     static_cast<long long>(caps.bank),
                     static_cast<long long>(caps.bank_cap),
                     static_cast<long long>(caps.wallet_cap),
                     sib_buf);
        }

        const int64_t vm_cap = detect_vm_native_max(obj_start, rf.field_offset, int_siblings, caps);
        // Unconditionally update vm_native_max from the active ViewModel so switching
        // Withdraw -> Deposit never leaks a smaller prior tab's cap.
        g_session.vm_native_max = vm_cap;
        const int64_t effective_cap = compute_effective_stepper_cap(caps, g_session.vm_native_max);

        // CRITICAL: Never invoke orig_fn(field_ptr) while holding g_stepper_mutex (prevents nested self-deadlock).
        if (effective_cap > 0 && cur_val >= 0 && cur_val <= std::max(caps.cash, caps.bank)) {
            // Case A: Field is not yet latched as the active ATM stepper.
            if (g_session.latched_field_ptr != field_ptr) {
                ObservedField* slot = nullptr;
                ObservedField* oldest = &g_session.observed[0];
                for (auto& o : g_session.observed) {
                    if (o.field_ptr == field_ptr) {
                        slot = &o;
                        break;
                    }
                    if (o.field_ptr == nullptr || o.last_ms < oldest->last_ms) {
                        oldest = &o;
                    }
                }

                if (!slot) {
                    // First observation: record baseline and pass through untouched.
                    *oldest = ObservedField{ field_ptr, obj_start, rf.field_hash, rf.field_offset, rf.field_type_enum, cur_val, now };
                    // Also support instant latch if initial value already jumped from 0 -> 1..100 on first notify.
                    if (cur_val >= 1 && cur_val <= 100 && cur_val != caps.cash && cur_val != caps.bank && cur_val <= effective_cap) {
                        const int64_t next = quantize_step_amount(0, +1, min_step, effective_cap);
                        if (write_typed_int(field_ptr, rf.field_type_enum, next)) {
                            g_session.latched_field_ptr  = field_ptr;
                            g_session.latched_field_hash = rf.field_hash;
                            g_session.latched_field_off  = rf.field_offset;
                            g_session.latched_field_type = rf.field_type_enum;
                            g_session.backing_mode       = BackingMode::Unknown;
                            g_session.desired_amount     = next;
                            g_session.last_raw           = cur_val;
                            g_session.last_out           = next;
                            g_session.last_dir           = +1;
                            g_session.hold_start_ms      = now;
                            g_session.last_step_ms       = now;
                            const uint64_t qn = g_stepper_quantized.fetch_add(1u, std::memory_order_relaxed) + 1u;
                            log_line(VISE_LOG_INFO, g_cfg.debug_log.load(std::memory_order_relaxed),
                                     "stepper latched #%llu (hash=0x%08X off=0x%llX type=0x%02X): raw=$%lld -> calm=$%lld (cap=$%lld)",
                                     static_cast<unsigned long long>(qn), rf.field_hash,
                                     static_cast<unsigned long long>(rf.field_offset),
                                     static_cast<unsigned>(rf.field_type_enum),
                                     static_cast<long long>(cur_val), static_cast<long long>(next),
                                     static_cast<long long>(effective_cap));
                        }
                    }
                } else {
                    const int64_t delta = cur_val - slot->last_raw;
                    const int64_t prev_raw = slot->last_raw;
                    slot->last_raw = cur_val;
                    slot->last_ms  = now;

                    // Latch when an integer field steps by 1..100 (e.g., $1/$5/$10/$50/$100) and isn't a balance mirror.
                    if (delta != 0 && std::llabs(delta) <= 100 &&
                        !(cur_val == caps.cash && prev_raw == caps.cash) &&
                        !(cur_val == caps.bank && prev_raw == caps.bank) &&
                        cur_val <= effective_cap) {
                        const int dir = (delta > 0) ? +1 : -1;
                        const int64_t next = quantize_step_amount(prev_raw, dir, min_step, effective_cap);
                        if (write_typed_int(field_ptr, rf.field_type_enum, next)) {
                            g_session.latched_field_ptr  = field_ptr;
                            g_session.latched_field_hash = rf.field_hash;
                            g_session.latched_field_off  = rf.field_offset;
                            g_session.latched_field_type = rf.field_type_enum;
                            g_session.backing_mode       = BackingMode::Unknown;
                            g_session.desired_amount     = next;
                            g_session.last_raw           = cur_val;
                            g_session.last_out           = next;
                            g_session.last_dir           = dir;
                            g_session.hold_start_ms      = now;
                            g_session.last_step_ms       = now;
                            const uint64_t qn = g_stepper_quantized.fetch_add(1u, std::memory_order_relaxed) + 1u;
                            log_line(VISE_LOG_INFO, g_cfg.debug_log.load(std::memory_order_relaxed),
                                     "stepper latched #%llu (hash=0x%08X off=0x%llX type=0x%02X): raw=$%lld -> calm=$%lld (cap=$%lld)",
                                     static_cast<unsigned long long>(qn), rf.field_hash,
                                     static_cast<unsigned long long>(rf.field_offset),
                                     static_cast<unsigned>(rf.field_type_enum),
                                     static_cast<long long>(cur_val), static_cast<long long>(next),
                                     static_cast<long long>(effective_cap));
                        }
                    }
                }
            } else {
                // Case B: Already latched onto the exact ATM stepper integer field!
                const uint64_t dt_ms = (now >= g_session.last_step_ms) ? (now - g_session.last_step_ms) : 0u;

                if (cur_val == g_session.last_out) {
                    // Duplicate notification with our exact quantized value; pass through cleanly.
                } else if (cur_val == 0 && (g_session.last_raw > 1 || dt_ms > 250u)) {
                    // Explicit script reset to 0 (e.g. Deposit <-> Withdraw tab switch or Cancel,
                    // including 1-step resets where desired_amount == min_step).
                    reset_stepper_transaction_locked();
                } else {
                    // Auto-detect InPlaceSticky vs SeparateBacking on the very first non-zero step
                    // after divergence (never classify from a cur_val == 0 reset transition).
                    const int64_t d_out = cur_val - g_session.last_out;
                    const int64_t d_raw = cur_val - g_session.last_raw;
                    if (cur_val != 0 && g_session.backing_mode == BackingMode::Unknown && g_session.last_out != g_session.last_raw) {
                        if (d_out != 0 && std::llabs(d_out) < std::llabs(d_raw)) {
                            g_session.backing_mode = BackingMode::InPlaceSticky;
                        } else if (d_raw != 0) {
                            g_session.backing_mode = BackingMode::SeparateBacking;
                        }
                        log_line(VISE_LOG_INFO, g_cfg.debug_log.load(std::memory_order_relaxed),
                                 "stepper backing mode detected: %s (cur=%lld last_out=%lld last_raw=%lld)",
                                 g_session.backing_mode == BackingMode::InPlaceSticky ? "InPlaceSticky" : "SeparateBacking",
                                 static_cast<long long>(cur_val),
                                 static_cast<long long>(g_session.last_out),
                                 static_cast<long long>(g_session.last_raw));
                    }

                    int64_t delta = 0;
                    if (g_session.backing_mode == BackingMode::InPlaceSticky) {
                        delta = d_out;
                    } else if (g_session.backing_mode == BackingMode::SeparateBacking) {
                        delta = d_raw;
                    } else {
                        delta = (d_out != 0 && std::llabs(d_out) <= std::llabs(d_raw)) ? d_out : d_raw;
                    }

                    if (delta == 0) {
                        // Script re-notified unchanged raw value; preserve desired_amount display.
                        (void)write_typed_int(field_ptr, rf.field_type_enum, g_session.desired_amount);
                    } else if (dt_ms > 400u && std::llabs(delta) > 1000 && cur_val == effective_cap) {
                        // Explicit single-press jump to exact cap (e.g. native Max button if present).
                        g_session.desired_amount = effective_cap;
                        g_session.last_raw       = cur_val;
                        g_session.last_out       = effective_cap;
                        g_session.last_dir       = +1;
                        g_session.hold_start_ms  = now;
                        g_session.last_step_ms   = now;
                        (void)write_typed_int(field_ptr, rf.field_type_enum, effective_cap);
                    } else {
                        const int dir = (delta > 0) ? +1 : -1;
                        // CRITICAL BUG 2 FIX: Only reset the hold-ramp timer on pause (>450ms) or
                        // direction flip — NEVER reset desired_amount on release + re-press!
                        if (dir != g_session.last_dir || dt_ms > 450u) {
                            g_session.hold_start_ms = now;
                        }
                        const int32_t step = compute_calm_step_dollars(now - g_session.hold_start_ms);
                        const int64_t next = quantize_step_amount(g_session.desired_amount, dir, step, effective_cap);
                        if (write_typed_int(field_ptr, rf.field_type_enum, next)) {
                            g_session.desired_amount = next;
                            g_session.last_raw       = cur_val;
                            g_session.last_out       = next;
                            g_session.last_dir       = dir;
                            g_session.last_step_ms   = now;
                            const uint64_t qn = g_stepper_quantized.fetch_add(1u, std::memory_order_relaxed) + 1u;
                            if (g_cfg.debug_log.load(std::memory_order_relaxed)) {
                                log_line(VISE_LOG_DEBUG, false,
                                         "stepper #%llu: raw=$%lld -> calm=$%lld (dir=%+d step=$%d cap=$%lld)",
                                         static_cast<unsigned long long>(qn),
                                         static_cast<long long>(cur_val),
                                         static_cast<long long>(next),
                                         dir, step, static_cast<long long>(effective_cap));
                            }
                        }
                    }
                }
            }
        }
    }

    orig_fn(field_ptr);
}

// ---- Hook 2: Inventory_MoveItem_Impl (RVA 0x02ED6290) -----------------------------------------
// Strictly ATM-gated: syncs SeparateBacking commit quantities to the displayed desired_amount
// using a stack-copied MoveItemRequest clamped strictly to live dynamic progression caps.

void __fastcall detour_move_item(void* inv, uint32_t* out_tx_id, const MoveItemRequest* req, uint8_t flags)
{
    ActiveHookScope hook_scope;
    const auto orig_fn = std::atomic_ref<InventoryMoveItemFn>(g_orig_move_item).load(std::memory_order_acquire);
    if (!orig_fn)
        return;

    if (g_shutting_down.load(std::memory_order_acquire)) {
        orig_fn(inv, out_tx_id, req, flags);
        return;
    }

    MoveItemRequest local_req{};
    if (!inv || !req ||
        !g_cfg.enabled.load(std::memory_order_relaxed) ||
        !is_atm_hud_screen_active() ||
        !safe_read_pod(reinterpret_cast<uint64_t>(req), local_req)) {
        orig_fn(inv, out_tx_id, req, flags);
        return;
    }

    const bool is_deposit  = (local_req.dst_slot_hash == kHashSlotBank);
    const bool is_withdraw = (local_req.dst_slot_hash == kHashSlotCash);
    if (!is_deposit && !is_withdraw) {
        orig_fn(inv, out_tx_id, req, flags);
        return;
    }

    bool modified = false;
    int64_t orig_qty = local_req.quantity;
    int64_t dir_cap = 0;

    const LiveCaps caps = query_live_caps_now(inv);
    if (caps.valid) {
        std::lock_guard<std::mutex> lock(g_stepper_mutex);
        dir_cap = is_deposit ? caps.max_deposit : caps.max_withdraw;
        if (g_session.vm_native_max > 0 && g_session.vm_native_max <= (is_deposit ? caps.cash : caps.bank) &&
            (dir_cap <= 0 || g_session.vm_native_max < dir_cap)) {
            dir_cap = g_session.vm_native_max;
        }

        if (g_session.active && g_session.desired_amount > 0 && dir_cap > 0) {
            // Also sync when backing_mode is still Unknown (single-tap confirm, e.g. 1 Right tap
            // $0 -> $500 before a 2nd tap classifies BackingMode): if the script submits last_raw
            // ($1) rather than desired_amount ($500), rewrite to desired_amount clamped to dir_cap.
            const bool sync_separate =
                (g_session.backing_mode == BackingMode::SeparateBacking ||
                 g_session.backing_mode == BackingMode::Unknown) &&
                local_req.quantity == g_session.last_raw &&
                g_session.last_raw != g_session.desired_amount;
            if (sync_separate) {
                local_req.quantity = std::clamp<int64_t>(g_session.desired_amount, 1, dir_cap);
                modified = (local_req.quantity != orig_qty);
            } else if (local_req.quantity > dir_cap) {
                local_req.quantity = dir_cap;
                modified = true;
            }
        }
        reset_stepper_transaction_locked();
    }

    orig_fn(inv, out_tx_id, modified ? &local_req : req, flags);

    if (modified) {
        const uint64_t cn = g_commits_synced.fetch_add(1u, std::memory_order_relaxed) + 1u;
        log_line(VISE_LOG_INFO, true,
                 "ATM commit synced #%llu (%s): raw=$%lld -> synced=$%lld (cap=$%lld)",
                 static_cast<unsigned long long>(cn),
                 is_deposit ? "Deposit" : "Withdraw",
                 static_cast<long long>(orig_qty),
                 static_cast<long long>(local_req.quantity),
                 static_cast<long long>(dir_cap));
    }
}

// ---- Hooks 3 & 4: UI_NotifyObj (0x044D1190) & UI_NotifyFieldHash (0x044D1200) -----------------
// Strictly ATM-gated lightweight observers: detect full ViewModel refreshes (tab switch / reset).

void __fastcall detour_ui_notify_obj(void* obj_ptr)
{
    ActiveHookScope hook_scope;
    const auto orig_fn = std::atomic_ref<UiNotifyObjFn>(g_orig_ui_notify_obj).load(std::memory_order_acquire);
    if (!orig_fn)
        return;

    orig_fn(obj_ptr);

    if (g_shutting_down.load(std::memory_order_acquire) ||
        !obj_ptr || !g_cfg.enabled.load(std::memory_order_relaxed) || !is_atm_hud_screen_active()) {
        return;
    }

    std::lock_guard<std::mutex> lock(g_stepper_mutex);
    if (g_session.active && g_session.vm_obj == obj_ptr && g_session.latched_field_ptr != nullptr) {
        int64_t cur = 0;
        if (read_typed_int(g_session.latched_field_ptr, g_session.latched_field_type, cur) && cur == 0) {
            reset_stepper_transaction_locked();
        }
    }
}

void __fastcall detour_ui_notify_field_hash(uint32_t field_hash, void* obj_ptr)
{
    ActiveHookScope hook_scope;
    const auto orig_fn = std::atomic_ref<UiNotifyFieldHashFn>(g_orig_ui_notify_field_hash).load(std::memory_order_acquire);
    if (!orig_fn)
        return;

    orig_fn(field_hash, obj_ptr);

    if (g_shutting_down.load(std::memory_order_acquire) ||
        !obj_ptr || !g_cfg.enabled.load(std::memory_order_relaxed) || !is_atm_hud_screen_active()) {
        return;
    }

    std::lock_guard<std::mutex> lock(g_stepper_mutex);
    if (g_session.active && g_session.vm_obj == obj_ptr &&
        g_session.latched_field_ptr != nullptr && field_hash == g_session.latched_field_hash) {
        int64_t cur = 0;
        if (read_typed_int(g_session.latched_field_ptr, g_session.latched_field_type, cur) && cur == 0) {
            reset_stepper_transaction_locked();
        }
    }
}

// ---- Script Tick (Lifecycle, Caps Refresh, SeparateBacking Zero-Floor Left Decrement) ---------

bool invoke_bool_0(uint64_t hash, bool fallback)
{
    vise::NativeCall nc{};
    if (g_host.invoke_native(hash, nc) != VISE_OK)
        return fallback;
    return nc.return_bool();
}

void VISE_CALL on_script_tick(void* /*user_data*/, double /*dt*/)
{
    ActiveTickScope tick_scope;
    if (g_shutting_down.load(std::memory_order_acquire))
        return;

    // Fail-closed: default to loading=true / cutscene=true if invoke_native fails.
    const bool loading =
        invoke_bool_0(kNatIsLoadingScreenActive, true) ||
        invoke_bool_0(kNatIsInitLoadingActive, true) ||
        invoke_bool_0(kNatIsScreenFadedOut, true) ||
        invoke_bool_0(kNatIsPlayerSwitchInProgress, true);
    const bool cutscene = invoke_bool_0(kNatIsCutscenePlaying, true);

    g_in_loading.store(loading, std::memory_order_relaxed);
    g_in_cutscene.store(cutscene, std::memory_order_relaxed);

    if (loading) {
        if (!g_was_loading_prev) {
            g_was_loading_prev = true;
            reset_all_caches_on_transition("loading_or_switch");
        }
        return;
    }
    g_was_loading_prev = false;

    const bool enabled = g_cfg.enabled.load(std::memory_order_relaxed);
    const bool atm_now = enabled && !is_hard_blocked_state() && is_atm_hud_screen_active();
    const bool atm_prev = g_atm_screen_active.exchange(atm_now, std::memory_order_relaxed);

    if (atm_now) {
        refresh_balances_main_thread();
        if (!atm_prev) {
            const uint64_t sn = g_sessions_detected.fetch_add(1u, std::memory_order_relaxed) + 1u;
            log_line(VISE_LOG_INFO, g_cfg.debug_log.load(std::memory_order_relaxed),
                     "ATM session #%llu opened (screen=0x%08X cash=$%lld bank=$%lld bankCap=$%lld walletCap=$%lld)",
                     static_cast<unsigned long long>(sn),
                     kHashAtmScreen,
                     static_cast<long long>(g_cash_balance.load(std::memory_order_relaxed)),
                     static_cast<long long>(g_bank_balance.load(std::memory_order_relaxed)),
                     static_cast<long long>(g_bank_cap.load(std::memory_order_relaxed)),
                     static_cast<long long>(g_wallet_cap.load(std::memory_order_relaxed)));
        }

        // SeparateBacking edge-case guard: if the script's raw counter hit 0 while desired_amount > 0,
        // allow Left presses on controller (System32 XInput slots 0..3) / keyboard to keep stepping down cleanly.
        void*    cand_ptr    = nullptr;
        void*    cand_vm_obj = nullptr;
        uint8_t  cand_type   = 0xFFu;
        int64_t  cand_next   = 0;
        uint64_t cand_now    = 0u;
        bool     should_fire = false;
        {
            std::lock_guard<std::mutex> lock(g_stepper_mutex);
            if (g_session.active &&
                g_session.backing_mode == BackingMode::SeparateBacking &&
                g_session.last_raw == 0 &&
                g_session.desired_amount > 0 &&
                g_session.latched_field_ptr != nullptr &&
                g_session.vm_obj != nullptr) {
                const bool left_now = is_left_input_held();
                const uint64_t now  = GetTickCount64();
                bool fire = false;
                if (left_now) {
                    if (!g_session.left_held_prev) {
                        g_session.left_hold_start_ms = now;
                        g_session.left_last_rep_ms   = now;
                        fire = true;
                    } else {
                        const uint64_t held_ms  = now - g_session.left_hold_start_ms;
                        const uint32_t delay_ms = g_cfg.atm_repeat_delay_ms.load(std::memory_order_relaxed);
                        const uint32_t int_ms   = g_cfg.atm_repeat_interval_ms.load(std::memory_order_relaxed);
                        if (held_ms >= delay_ms && (now - g_session.left_last_rep_ms) >= int_ms) {
                            g_session.left_last_rep_ms = now;
                            fire = true;
                        }
                    }
                }
                g_session.left_held_prev = left_now;

                if (fire) {
                    const LiveCaps caps = read_cached_caps();
                    const int64_t eff_cap = compute_effective_stepper_cap(caps, g_session.vm_native_max);
                    const int32_t step = compute_calm_step_dollars(now - g_session.left_hold_start_ms);
                    cand_ptr    = g_session.latched_field_ptr;
                    cand_vm_obj = g_session.vm_obj;
                    cand_type   = g_session.latched_field_type;
                    cand_next   = quantize_step_amount(g_session.desired_amount, -1, step, eff_cap);
                    cand_now    = now;
                    should_fire = true;
                }
            } else {
                g_session.left_held_prev = false;
            }
        }

        if (should_fire) {
            const auto gc_find_obj = std::atomic_ref<GcFindObjFn>(g_gc_find_obj).load(std::memory_order_acquire);
            const auto orig_notify = std::atomic_ref<UiNotifyFieldFn>(g_orig_ui_notify_field).load(std::memory_order_acquire);
            void* notify_ptr = nullptr;

            // Re-validate latched_field_ptr via GC_FindObj before writing or notifying.
            uint8_t found = 0u;
            void* obj = (gc_find_obj && cand_ptr && cand_vm_obj) ? gc_find_obj(cand_ptr, &found) : nullptr;
            if (found != 0u && obj == cand_vm_obj) {
                if (!g_shutting_down.load(std::memory_order_acquire) && is_atm_hud_screen_active()) {
                    std::lock_guard<std::mutex> lock(g_stepper_mutex);
                    if (g_session.active &&
                        g_session.latched_field_ptr == cand_ptr &&
                        g_session.vm_obj == cand_vm_obj &&
                        write_typed_int(cand_ptr, cand_type, cand_next)) {
                        g_session.desired_amount = cand_next;
                        g_session.last_out       = cand_next;
                        g_session.last_dir       = -1;
                        g_session.last_step_ms   = cand_now;
                        notify_ptr               = cand_ptr;
                    }
                }
            } else {
                // GC object no longer owns latched_field_ptr — drop stale session cleanly.
                std::lock_guard<std::mutex> lock(g_stepper_mutex);
                if (g_session.latched_field_ptr == cand_ptr) {
                    reset_stepper_session_locked();
                }
            }

            if (notify_ptr && orig_notify &&
                !g_shutting_down.load(std::memory_order_acquire) &&
                is_atm_hud_screen_active()) {
                uint8_t notify_found = 0u;
                void* notify_obj = gc_find_obj ? gc_find_obj(notify_ptr, &notify_found) : nullptr;
                if (notify_found != 0u && notify_obj == cand_vm_obj) {
                    orig_notify(notify_ptr);
                }
            }
        }
    } else if (atm_prev) {
        {
            std::lock_guard<std::mutex> lock(g_stepper_mutex);
            reset_stepper_session_locked();
        }
        log_line(VISE_LOG_INFO, g_cfg.debug_log.load(std::memory_order_relaxed),
                 "ATM session ended (screen=0x%08X closed)", kHashAtmScreen);
    } else if (!g_balances_valid.load(std::memory_order_relaxed)) {
        // Resolve initial inventory once after boot so startup logs confirm live inventory access.
        refresh_balances_main_thread();
    }

    // Periodic 300s changed-only counter summary (survives TerminateProcess exits).
    static uint64_t s_last_summary_ms = 0u;
    static uint64_t s_last_sum_total  = 0u;
    const uint64_t now_ms = GetTickCount64();
    if (s_last_summary_ms == 0u) {
        s_last_summary_ms = now_ms;
    } else if ((now_ms - s_last_summary_ms) >= 300000u) {
        s_last_summary_ms = now_ms;
        const uint64_t sess = g_sessions_detected.load(std::memory_order_relaxed);
        const uint64_t step = g_stepper_quantized.load(std::memory_order_relaxed);
        const uint64_t comm = g_commits_synced.load(std::memory_order_relaxed);
        const uint64_t tot  = sess + step + comm;
        if (tot != s_last_sum_total) {
            s_last_sum_total = tot;
            log_line(VISE_LOG_INFO, false,
                     "periodic summary: sessions=%llu quantized=%llu commits_synced=%llu",
                     static_cast<unsigned long long>(sess),
                     static_cast<unsigned long long>(step),
                     static_cast<unsigned long long>(comm));
        }
    }
}

bool rollback_registrations()
{
    g_shutting_down.store(true, std::memory_order_release);

    bool tick_detached = true;
    if (vise_handle_valid(g_tick_handle)) {
        vise_status_t st = VISE_OK;
        for (int attempt = 0; attempt < 20; ++attempt) {
            st = g_host.unregister_tick(g_tick_handle);
            if (st == VISE_OK || st == VISE_ERR_NOT_FOUND) {
                g_tick_handle = {};
                break;
            }
            if (st != VISE_ERR_UNAVAILABLE)
                break;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        if (vise_handle_valid(g_tick_handle)) {
            tick_detached = false;
            log_line(VISE_LOG_WARN, false,
                     "rollback_registrations: unregister_tick(#%u) failed (%s)",
                     static_cast<unsigned>(g_tick_handle.id), vise_status_name(st));
        }
    }

    auto unhook = [](vise_handle_t& h) -> bool {
        if (!vise_handle_valid(h))
            return true;
        vise_status_t st = VISE_OK;
        for (int attempt = 0; attempt < 20; ++attempt) {
            st = g_host.unregister_hook(h);
            if (st == VISE_OK || st == VISE_ERR_NOT_FOUND) {
                h = {};
                return true;
            }
            if (st != VISE_ERR_UNAVAILABLE)
                break;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        log_line(VISE_LOG_WARN, false,
                 "rollback_registrations: unregister_hook(#%u) failed (%s) — preserving trampoline",
                 static_cast<unsigned>(h.id), vise_status_name(st));
        return false;
    };

    const bool u_field_hash = unhook(g_hook_ui_notify_field_hash);
    const bool u_notify_obj = unhook(g_hook_ui_notify_obj);
    const bool u_move_item  = unhook(g_hook_move_item);
    const bool u_field      = unhook(g_hook_ui_notify_field);
    const bool all_unhooked = u_field_hash && u_notify_obj && u_move_item && u_field;

    // Brief grace period to close prologue-preemption window, then bounded 100ms quiesce.
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
    bool drained = false;
    for (int i = 0; i < 100; ++i) {
        if (g_hook_in_flight.load(std::memory_order_acquire) == 0u &&
            g_tick_in_flight.load(std::memory_order_acquire) == 0u) {
            drained = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    if (!drained) {
        drained = (g_hook_in_flight.load(std::memory_order_acquire) == 0u &&
                   g_tick_in_flight.load(std::memory_order_acquire) == 0u);
    }

    g_in_loading.store(true, std::memory_order_relaxed);
    g_in_cutscene.store(true, std::memory_order_relaxed);
    g_atm_screen_active.store(false, std::memory_order_relaxed);
    g_balances_valid.store(false, std::memory_order_relaxed);
    {
        std::lock_guard<std::mutex> lock(g_stepper_mutex);
        reset_stepper_session_locked();
    }

    // Per vise.h:332, g_orig_* trampolines remain callable for process lifetime; NEVER null them
    // so any still-attached or late-entering detour always forwards cleanly to vanilla.
    if (drained) {
        if (all_unhooked && tick_detached) {
            g_last_inv_ptr         = nullptr;
            g_was_loading_prev     = false;
            g_xinput_resolve_tried = false;
            std::atomic_ref<GcFindObjFn>(g_gc_find_obj).store(nullptr, std::memory_order_release);
            std::atomic_ref<GetPlayerInvFn>(g_get_player_inv).store(nullptr, std::memory_order_release);
            std::atomic_ref<GetCurrencyQtyFn>(g_get_currency_qty).store(nullptr, std::memory_order_release);
            std::atomic_ref<GetSlotDefFn>(g_get_slot_def).store(nullptr, std::memory_order_release);
            std::atomic_ref<GetItemMaxCountFn>(g_get_item_max_count).store(nullptr, std::memory_order_release);
            std::atomic_ref<HudScreenVisibleFn>(g_hud_screen_visible).store(nullptr, std::memory_order_release);
            std::atomic_ref<XInputGetStateFn>(g_xinput_get_state).store(nullptr, std::memory_order_release);
            if (g_xinput_mod) {
                FreeLibrary(g_xinput_mod);
                g_xinput_mod = nullptr;
            }
            g_image_base.store(0u, std::memory_order_release);
            g_image_size.store(0u, std::memory_order_release);
        }
    } else {
        log_line(VISE_LOG_WARN, false,
                 "rollback_registrations: in-flight drain timed out (hooks=%u tick=%u) — preserving pointers",
                 g_hook_in_flight.load(std::memory_order_acquire),
                 g_tick_in_flight.load(std::memory_order_acquire));
    }
    return drained && all_unhooked && tick_detached;
}

} // namespace

// ---- Exported C ABI for SnappyMenus.asi Coordination ------------------------------------------

extern "C" __declspec(dllexport) bool __cdecl BetterAtm_IsAtmUiActive()
{
    if (g_shutting_down.load(std::memory_order_acquire) ||
        !g_cfg.enabled.load(std::memory_order_relaxed)) {
        return false;
    }
    return g_atm_screen_active.load(std::memory_order_relaxed);
}

extern "C" __declspec(dllexport) void __cdecl BetterAtm_GetAtmRepeatMs(uint32_t* out_delay_ms,
                                                                       uint32_t* out_interval_ms)
{
    const bool inactive = g_shutting_down.load(std::memory_order_acquire) ||
                          !g_cfg.enabled.load(std::memory_order_relaxed);
    if (out_delay_ms)
        *out_delay_ms = inactive ? 0u : g_cfg.atm_repeat_delay_ms.load(std::memory_order_relaxed);
    if (out_interval_ms)
        *out_interval_ms = inactive ? 0u : g_cfg.atm_repeat_interval_ms.load(std::memory_order_relaxed);
}

// ---- VISE Plugin Entry / Shutdown -------------------------------------------------------------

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
    open_log_file(dir + L"BetterAtm.log");
    log_line(VISE_LOG_INFO, true, "v%s init (VISE ABI %u.%u)",
             kPluginVersion,
             static_cast<unsigned>(host->abi_major),
             static_cast<unsigned>(host->abi_minor));

    load_config(dir + L"BetterAtm.ini");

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

    const bool sigs_ok =
        verify_signature("UI_NotifyField", kRvaUiNotifyField, kSigUiNotifyField) &&
        verify_signature("Inventory_MoveItem_Impl", kRvaInventoryMoveItemImpl, kSigInventoryMoveItemImpl) &&
        verify_signature("UI_NotifyObj", kRvaUiNotifyObj, kSigUiNotifyObj) &&
        verify_signature("UI_NotifyFieldHash", kRvaUiNotifyFieldHash, kSigUiNotifyFieldHash) &&
        verify_signature("GC_FindObj", kRvaGcFindObj, kSigGcFindObj) &&
        verify_signature("GetPlayerInv", kRvaGetPlayerInv, kSigGetPlayerInv) &&
        verify_signature("GetCurrencyQty", kRvaGetCurrencyQty, kSigGetCurrencyQty) &&
        verify_signature("GetSlotDef", kRvaGetSlotDef, kSigGetSlotDef) &&
        verify_signature("CInventory::GetItemMaxCount", kRvaGetItemMaxCount, kSigGetItemMaxCount) &&
        verify_signature("HudScreenVisible", kRvaHudScreenVisible, kSigHudScreenVisible);
    if (!sigs_ok) {
        rollback_registrations();
        return VISE_OK;
    }

    if (!is_readable_range(img.base_address + kRvaScriptDbTypeRegistry, sizeof(void*)) ||
        !is_readable_range(img.base_address + kRvaHudMgrPtr, sizeof(void*)) ||
        !is_readable_range(img.base_address + kRvaAlertScreenMgrPtr, sizeof(void*)) ||
        !is_readable_range(img.base_address + kRvaPhotoModeFlags, sizeof(uint8_t))) {
        log_line(VISE_LOG_WARN, true, "global ATM/HUD/TypeRegistry RVAs unreadable — staying inert");
        rollback_registrations();
        return VISE_OK;
    }

    std::atomic_ref<GcFindObjFn>(g_gc_find_obj).store(
        reinterpret_cast<GcFindObjFn>(img.base_address + kRvaGcFindObj), std::memory_order_release);
    std::atomic_ref<GetPlayerInvFn>(g_get_player_inv).store(
        reinterpret_cast<GetPlayerInvFn>(img.base_address + kRvaGetPlayerInv), std::memory_order_release);
    std::atomic_ref<GetCurrencyQtyFn>(g_get_currency_qty).store(
        reinterpret_cast<GetCurrencyQtyFn>(img.base_address + kRvaGetCurrencyQty), std::memory_order_release);
    std::atomic_ref<GetSlotDefFn>(g_get_slot_def).store(
        reinterpret_cast<GetSlotDefFn>(img.base_address + kRvaGetSlotDef), std::memory_order_release);
    std::atomic_ref<GetItemMaxCountFn>(g_get_item_max_count).store(
        reinterpret_cast<GetItemMaxCountFn>(img.base_address + kRvaGetItemMaxCount), std::memory_order_release);
    std::atomic_ref<HudScreenVisibleFn>(g_hud_screen_visible).store(
        reinterpret_cast<HudScreenVisibleFn>(img.base_address + kRvaHudScreenVisible), std::memory_order_release);

    auto install = [&]<typename Fn>(const char* name, uint64_t rva, Fn* detour, Fn** orig,
                                    vise_handle_t* handle, std::span<const uint8_t> sig) -> bool {
        const auto st = api.register_hook<Fn>(rva, detour, orig, handle, sig);
        if (st != VISE_OK) {
            log_line(VISE_LOG_WARN, true, "register_hook(%s 0x%llX) failed (%s) — rolling back",
                     name, rva, vise_status_name(st));
            return false;
        }
        return true;
    };

    const bool ok =
        install("UI_NotifyField", kRvaUiNotifyField, &detour_ui_notify_field, &g_orig_ui_notify_field, &g_hook_ui_notify_field, kSigUiNotifyField) &&
        install("Inventory_MoveItem_Impl", kRvaInventoryMoveItemImpl, &detour_move_item, &g_orig_move_item, &g_hook_move_item, kSigInventoryMoveItemImpl) &&
        install("UI_NotifyObj", kRvaUiNotifyObj, &detour_ui_notify_obj, &g_orig_ui_notify_obj, &g_hook_ui_notify_obj, kSigUiNotifyObj) &&
        install("UI_NotifyFieldHash", kRvaUiNotifyFieldHash, &detour_ui_notify_field_hash, &g_orig_ui_notify_field_hash, &g_hook_ui_notify_field_hash, kSigUiNotifyFieldHash);
    if (!ok) {
        rollback_registrations();
        return VISE_OK;
    }

    if (const auto st = api.register_tick(&on_script_tick, nullptr, &g_tick_handle); st != VISE_OK) {
        log_line(VISE_LOG_WARN, true, "register_tick failed (%s) — rolling back", vise_status_name(st));
        rollback_registrations();
        return VISE_OK;
    }

    log_line(VISE_LOG_INFO, true,
             "hooked 4/4 native ATM hooks (NotifyField=#%u MoveItem=#%u NotifyObj=#%u NotifyFieldHash=#%u) + tick=#%u (zero overlay, zero DX12 hooks)",
             g_hook_ui_notify_field.id,
             g_hook_move_item.id,
             g_hook_ui_notify_obj.id,
             g_hook_ui_notify_field_hash.id,
             g_tick_handle.id);
    return VISE_OK;
}

VISE_PLUGIN_SHUTDOWN(const vise_host_api_v1* host)
{
    if (g_host.get() != host)
        return;

    const bool had_hooks = vise_handle_valid(g_hook_ui_notify_field) ||
                           vise_handle_valid(g_hook_move_item) ||
                           vise_handle_valid(g_hook_ui_notify_obj) ||
                           vise_handle_valid(g_hook_ui_notify_field_hash) ||
                           vise_handle_valid(g_tick_handle);

    if (had_hooks) {
        log_line(VISE_LOG_INFO, true,
                 "shutdown: unregistering all 4 hooks & tick (sessions=%llu quantized=%llu synced=%llu)",
                 static_cast<unsigned long long>(g_sessions_detected.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(g_stepper_quantized.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(g_commits_synced.load(std::memory_order_relaxed)));
    } else {
        log_line(VISE_LOG_INFO, true, "shutdown: inert (no active hooks)");
    }

    const bool drained = rollback_registrations();

    if (drained) {
        g_host = vise::Host(nullptr);
    }
    close_log_file();
}
