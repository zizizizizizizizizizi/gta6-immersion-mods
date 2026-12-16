// BetterAtm.cpp — First-party VISE ABI 1.6+ plugin for GTA VI 1.0.2.1 (v1.0.0)
//
// Replaces the frustrating $1 / runaway-exponential vanilla ATM stepper with:
//   1. Live vanilla ATM stepper taming via DataBinding_WriteIntImpl (RVA 0x01A5E1E0) +
//      exported BetterAtm_IsAtmUiActive() / BetterAtm_GetAtmRepeatMs() coordination so
//      SnappyMenus.asi applies a calm ATM repeat cadence whenever an ATM UI is active:
//        - Configurable minimum discrete step (MinStepDollars = 100 or 500, never $1)
//        - Calm, predictable 3-tier hold ramp instead of runaway exponential acceleration
//   2. Real-ATM style quick-preset bar ($500, $1,000, $5,000, $10,000, Max, plus calm Custom
//      stepper) rendered in a crisp borderless WS_EX_LAYERED GDI DIB window (ZERO DX12
//      swapchain hooks, zero NVIDIA Streamline/DLSS/Reflex interference):
//        - Auto-opens when an ATM session is detected, or toggles anytime with
//          collision-free Backslash (\) or controller RB + D-Pad Up (LB not held).
//        - Full controller (D-Pad L/R, LB/RB, LT/RT, A, B) and keyboard (Left/Right, Tab,
//          -/+, 1-5 quick keys, Enter, Esc) navigation.
//        - Executes Deposit (Cash -> Bank) and Withdraw (Bank -> Cash) on the main game thread
//          using the game's 100% authentic inventory move pipeline:
//            GetPlayerInv (0x02EDE700) + GetCurrencyQty (0x00B1EF00) + GetSlotDef (0x03338D40)
//            + FindCurrencyStacks (0x02EC22C0) + Inventory_MoveItem (0x02ED6290)
//          moving currency_cash (0x7C407083) between Cash (0x96F2DE61) and Bank (0x545AA73A).
//
// Zero DX12 hooks, 100% save-safe (uses real inventory transactions only), clean shutdown.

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
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <thread>

namespace {

constexpr const char* kPluginName    = "BetterAtm";
constexpr const char* kPluginVersion = "1.0.0";
constexpr const char* kPluginAuthor  = "gta6-mods";

// Verified GTA VI 1.0.2.1 (game_scarlett_master.exe) PE identity.
constexpr uint32_t kExpectedCoffTimestamp = 0x6AF783D4u;
constexpr uint64_t kExpectedImageSize     = 184995840ull; // 0x0B06D000

// Verified hook & engine helper RVAs (1.0.2.1).
constexpr uint64_t kRvaDataBindingWriteInt      = 0x01A5E1E0ull;
constexpr uint64_t kRvaGetPlayerInv             = 0x02EDE700ull;
constexpr uint64_t kRvaGetCurrencyQty           = 0x00B1EF00ull;
constexpr uint64_t kRvaGetSlotDef               = 0x03338D40ull;
constexpr uint64_t kRvaFindCurrencyStacks       = 0x02EC22C0ull;
constexpr uint64_t kRvaInventoryMoveItemImpl    = 0x02ED6290ull;
constexpr uint64_t kRvaMoveRequestVtable        = 0x066246A0ull;
constexpr uint64_t kRvaInvalidTxIdGlobal        = 0x0AB3CD80ull;
constexpr uint64_t kRvaHudScreenVisible         = 0x000E87B0ull;
constexpr uint64_t kRvaHudMgrPtr                = 0x0999ABD8ull;
constexpr uint64_t kRvaAlertScreenMgrPtr        = 0x09E24DF8ull;
constexpr uint64_t kRvaPhotoModeFlags           = 0x0A02CF1Cull;

// Verified currency & inventory slot hashes (1.0.2.1).
constexpr uint32_t kHashCurrencyCash            = 0x7C407083u; // joaat("currency_cash")
constexpr uint32_t kHashSlotCash                = 0x96F2DE61u; // Wallet / Cash on hand
constexpr uint32_t kHashSlotBank                = 0x545AA73Au; // Bank Account
constexpr uint32_t kHashMoveReasonDefault       = 0xDFADCFB3u; // Standard inventory move reason

// Verified HUD screen hashes (1.0.2.1).
constexpr uint32_t kHashPauseMenu               = 0x01C46AD2u;
constexpr uint32_t kHashMapScreen               = 0x8646B488u;
constexpr uint32_t kHashShopMenu                = 0x4CE02008u;

// Verified struct offsets (1.0.2.1).
constexpr size_t   kOffHudMgrEntries            = 0x20u;
constexpr size_t   kOffHudMgrCount              = 0x28u;
constexpr size_t   kOffAlertScreenActive        = 0x14u;

// Verified 1.0.2.1 native hashes.
constexpr uint64_t kNatIsCutscenePlaying        = 0x5729033625EDA6F2ull;
constexpr uint64_t kNatGetPauseStateFlags       = 0x720E1FEEB8C2F549ull;
constexpr uint64_t kNatIsLoadingScreenActive    = 0x6F9A64F38E2B40A7ull;
constexpr uint64_t kNatIsInitLoadingActive      = 0x24BA3073F323F757ull;
constexpr uint64_t kNatIsScreenFadedOut         = 0x20D007B80AB8D37Full;
constexpr uint64_t kNatIsPlayerSwitchInProgress = 0xAD6886E212DF34E0ull;

// Exact 16-byte prologues verified against 1.0.2.1 game_scarlett_master.exe.
constexpr std::array<uint8_t, 16> kSigDataBindingWriteInt = {
    0x41, 0x57, 0x41, 0x56, 0x56, 0x57, 0x55, 0x53,
    0x48, 0x83, 0xEC, 0x68, 0x4C, 0x8B, 0x3D, 0x7D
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
constexpr std::array<uint8_t, 16> kSigFindCurrencyStacks = {
    0x41, 0x57, 0x41, 0x56, 0x41, 0x54, 0x56, 0x57,
    0x53, 0x48, 0x81, 0xEC, 0x08, 0x01, 0x00, 0x00
};
constexpr std::array<uint8_t, 16> kSigInventoryMoveItemImpl = {
    0x41, 0x56, 0x56, 0x57, 0x53, 0x48, 0x83, 0xEC,
    0x78, 0x48, 0x89, 0xD6, 0x48, 0x8D, 0x54, 0x24
};
constexpr std::array<uint8_t, 16> kSigHudScreenVisible = {
    0x56, 0x66, 0x85, 0xD2, 0x74, 0x57, 0x0F, 0xB7,
    0xD2, 0x48, 0x89, 0xC8, 0x49, 0x89, 0xD1, 0x4D
};

// Verified 0x38-byte stack entry written by FindCurrencyStacks (0x02EC22C0 / 0x02EC2CA0).
struct alignas(8) CurrencyStackEntry {
    uint8_t  parent_guid[16];
    uint8_t  item_guid[16];
    int64_t  take_amount;
    int64_t  total_quantity;
    uint32_t slot_id;
    uint32_t pad34;
};
static_assert(sizeof(CurrencyStackEntry) == 0x38u);

// Inline 4-slot small-vector expected by FindCurrencyStacks (0x02EC22C0).
struct alignas(8) CurrencyStackVec {
    uint32_t           capacity = 4u;
    uint32_t           count    = 0u;
    CurrencyStackEntry* data    = nullptr;
    CurrencyStackEntry inline_buf[4]{};
};

// Verified 0x48-byte MoveItemRequest passed to Inventory_MoveItem (0x02ED6290).
struct alignas(8) MoveItemRequest {
    uint64_t vtable;            // +0x00: base + 0x066246A0
    uint64_t unk08;             // +0x08: 0
    uint32_t reason_hash;       // +0x10: 0xDFADCFB3
    uint8_t  flag14;            // +0x14: 0
    uint8_t  pad15[3];          // +0x15
    uint8_t  src_guid[16];      // +0x18
    uint8_t  dst_parent_guid[16];// +0x28
    int64_t  quantity;          // +0x38
    uint32_t item_id_hash;      // +0x40: 0x7C407083
    uint32_t dst_slot_hash;     // +0x44: 0x545AA73A (Bank) or 0x96F2DE61 (Cash)
};
static_assert(sizeof(MoveItemRequest) == 0x48u);

// Minimal XInput structs to avoid extra SDK import dependencies (works dynamically via loaded xinput DLL).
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
constexpr uint16_t kPadDpadUp    = 0x0001u;
constexpr uint16_t kPadDpadDown  = 0x0002u;
constexpr uint16_t kPadDpadLeft  = 0x0004u;
constexpr uint16_t kPadDpadRight = 0x0008u;
constexpr uint16_t kPadLB        = 0x0100u;
constexpr uint16_t kPadRB        = 0x0200u;
constexpr uint16_t kPadA         = 0x1000u;
constexpr uint16_t kPadB         = 0x2000u;

using XInputGetStateFn      = uint32_t(WINAPI*)(uint32_t dwUserIndex, XInputState* pState);
using DataBindingWriteIntFn = void(__fastcall*)(uint32_t entry_hash, int32_t value);
using GetPlayerInvFn        = void*(__fastcall*)();
using GetCurrencyQtyFn      = int64_t(__fastcall*)(void* inv, uint32_t item_hash, uint32_t slot_hash);
using GetSlotDefFn          = void*(__fastcall*)(uint32_t slot_hash);
using FindCurrencyStacksFn  = uint8_t(__fastcall*)(void* inv, uint32_t item_hash, int64_t want_amount,
                                                   CurrencyStackVec* out_vec, void* slot_def, void* opt_ctx);
using InventoryMoveItemFn   = void(__fastcall*)(void* inv, uint32_t* out_tx_id, const MoveItemRequest* req, uint8_t flags);
using HudScreenVisibleFn    = uint8_t(__fastcall*)(const void* entries, uint16_t count, uint32_t screen_hash);

vise::Host    g_host{};
vise_handle_t g_hook_db_write_int{};
vise_handle_t g_tick_handle{};

DataBindingWriteIntFn g_orig_db_write_int     = nullptr;
GetPlayerInvFn        g_get_player_inv        = nullptr;
GetCurrencyQtyFn      g_get_currency_qty      = nullptr;
GetSlotDefFn          g_get_slot_def          = nullptr;
FindCurrencyStacksFn  g_find_currency_stacks  = nullptr;
InventoryMoveItemFn   g_inventory_move_item   = nullptr;
HudScreenVisibleFn    g_hud_screen_visible    = nullptr;
XInputGetStateFn      g_xinput_get_state      = nullptr;

uint64_t g_image_base = 0;
uint64_t g_image_size = 0;

constexpr std::array<int64_t, 5> kDefaultPresets = { 500, 1000, 5000, 10000, -1 }; // -1 == MAX

struct Config {
    std::atomic<bool>     enabled{true};
    std::atomic<int>      toggle_vk{VK_OEM_5}; // Backslash (\) — zero clash with F1-F12/Home/End/PgUp/PgDn/ScrollLock/Pause
    std::atomic<bool>     pad_combo_enabled{true}; // RB + D-Pad Up (LB not held)
    std::atomic<bool>     auto_open_at_atm{true};
    std::atomic<bool>     tame_vanilla_stepper{true};
    std::atomic<bool>     debug_log{false};
    // Discrete step & calm linear hold ramp (never $1!)
    std::atomic<int32_t>  min_step_dollars{100};
    std::atomic<int32_t>  ramp_tier2_step{500};
    std::atomic<int32_t>  ramp_tier3_step{1000};
    std::atomic<uint32_t> ramp_tier2_hold_ms{700u};
    std::atomic<uint32_t> ramp_tier3_hold_ms{1600u};
    // Calm ATM repeat cadence while ATM UI is open
    std::atomic<uint32_t> atm_repeat_delay_ms{260u};
    std::atomic<uint32_t> atm_repeat_interval_ms{140u};
    // Quick presets (last slot is always MAX)
    std::atomic<int64_t>  preset0{500};
    std::atomic<int64_t>  preset1{1000};
    std::atomic<int64_t>  preset2{5000};
    std::atomic<int64_t>  preset3{10000};
};

Config g_cfg{};

// Live gameplay / ATM state.
std::atomic<bool>     g_in_cutscene{false};
std::atomic<bool>     g_in_photo_mode{false};
std::atomic<bool>     g_in_loading{false};
std::atomic<int64_t>  g_cash_balance{0};
std::atomic<int64_t>  g_bank_balance{0};
std::atomic<bool>     g_balances_valid{false};

// ATM session state (exported via BetterAtm_IsAtmUiActive for SnappyMenus coordination).
std::atomic<bool>     g_overlay_visible{false};
std::atomic<bool>     g_vanilla_atm_detected{false};
std::atomic<uint64_t> g_last_atm_activity_ms{0u};

// Cached parent GUIDs for Cash & Bank slots (so depositing/withdrawing into a $0 slot works cleanly).
std::mutex g_guid_mutex;
bool       g_has_cash_parent = false;
uint8_t    g_cash_parent_guid[16]{};
bool       g_has_bank_parent = false;
uint8_t    g_bank_parent_guid[16]{};

// Vanilla DataBinding ATM stepper tracker.
struct StepperTrack {
    uint32_t hash            = 0u;
    int32_t  last_raw        = 0;
    int32_t  last_out        = 0;
    uint64_t last_ms         = 0u;
    uint64_t hold_start_ms   = 0u;
    int      last_dir        = 0;
    uint32_t consecutive_hits = 0u;
};
constexpr size_t kStepperTrackSlots = 16u;
std::mutex                                     g_stepper_mutex;
std::array<StepperTrack, kStepperTrackSlots>   g_stepper_slots{};
uint64_t                                       g_last_balance_db_match_ms = 0u;
uint32_t                                       g_active_stepper_hash      = 0u;

// Pending transaction queued from UI/controller -> executed safely on main game thread!
struct PendingTx {
    bool    deposit = true; // true: Cash -> Bank, false: Bank -> Cash
    int64_t amount  = 0;
    bool    pending = false;
};
std::mutex g_tx_mutex;
PendingTx  g_pending_tx{};

// Overlay selection & status state.
struct OverlayState {
    bool        deposit_mode  = true;
    int         selected_idx  = 0; // 0..3 presets, 4=MAX, 5=CUSTOM
    int64_t     custom_amount = 500;
    std::string status_text;
    uint64_t    status_until_ms = 0u;
    bool        status_error    = false;
    bool        dirty           = true;
};
std::mutex   g_ui_mutex;
OverlayState g_ui{};

// Controller/keyboard edge-trigger state.
uint16_t g_prev_pad_buttons = 0u;
bool     g_prev_kb_toggle   = false;
bool     g_prev_kb_left     = false;
bool     g_prev_kb_right    = false;
bool     g_prev_kb_tab      = false;
bool     g_prev_kb_enter    = false;
bool     g_prev_kb_esc      = false;
bool     g_prev_kb_minus    = false;
bool     g_prev_kb_plus     = false;
bool     g_prev_kb_num[5]   = {};
uint64_t g_custom_hold_start_ms = 0u;
uint64_t g_custom_last_step_ms  = 0u;
int      g_custom_hold_dir      = 0;

// Overlay thread & HWND.
std::atomic<bool> g_stop_overlay{false};
std::atomic<HWND> g_overlay_hwnd{nullptr};
std::thread       g_overlay_thread;

// Telemetry counters.
std::atomic<uint64_t> g_tx_deposits{0u};
std::atomic<uint64_t> g_tx_withdrawals{0u};
std::atomic<uint64_t> g_stepper_quantized{0u};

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
    _wfopen_s(&g_log_file, path.c_str(), L"w");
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
        std::string prefixed = "[BetterAtm] ";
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
    if (s == "BACKSLASH" || s == "OEM_5" || s == "\\") { canonical_out = "BACKSLASH"; return VK_OEM_5; }
    if (s == "DELETE" || s == "DEL")                    { canonical_out = "DELETE";    return VK_DELETE; }
    if (s == "OEM_PLUS" || s == "PLUS" || s == "=")     { canonical_out = "OEM_PLUS";  return VK_OEM_PLUS; }
    if (s == "OEM_MINUS" || s == "MINUS" || s == "-")   { canonical_out = "OEM_MINUS"; return VK_OEM_MINUS; }
    if (s == "MULTIPLY" || s == "NUMPAD*")              { canonical_out = "MULTIPLY";  return VK_MULTIPLY; }

    if (s.size() > 2 && s[0] == '0' && s[1] == 'X') {
        char* endp = nullptr;
        const unsigned long vk = std::strtoul(s.c_str() + 2, &endp, 16);
        if (endp && *endp == '\0' && vk > 0 && vk <= 0xFE) {
            canonical_out = s;
            return static_cast<int>(vk);
        }
    }

    canonical_out = "BACKSLASH (fallback)";
    return VK_OEM_5;
}

int32_t read_ini_i32(const std::wstring& ini_path, const wchar_t* section,
                     const wchar_t* key, int32_t def_val, int32_t min_val, int32_t max_val)
{
    const int val = static_cast<int>(GetPrivateProfileIntW(section, key, def_val, ini_path.c_str()));
    return std::clamp(val, min_val, max_val);
}

void load_config(const std::wstring& ini_path)
{
    const bool     enabled        = GetPrivateProfileIntW(L"General", L"Enabled", 1, ini_path.c_str()) != 0;
    const bool     pad_combo      = GetPrivateProfileIntW(L"General", L"EnableControllerCombo", 1, ini_path.c_str()) != 0;
    const bool     auto_open      = GetPrivateProfileIntW(L"General", L"AutoOpenBarAtAtm", 1, ini_path.c_str()) != 0;
    const bool     tame_stepper   = GetPrivateProfileIntW(L"General", L"TameVanillaStepper", 1, ini_path.c_str()) != 0;
    const bool     debug_log      = GetPrivateProfileIntW(L"General", L"DebugLog", 0, ini_path.c_str()) != 0;

    // Enforce minimum step >= $50 (never $1!). Default $100 (or user can set $500).
    const int32_t  min_step       = read_ini_i32(ini_path, L"Stepper", L"MinStepDollars", 100, 50, 5000);
    const int32_t  tier2_step     = read_ini_i32(ini_path, L"Stepper", L"RampTier2StepDollars", 500, min_step, 10000);
    const int32_t  tier3_step     = read_ini_i32(ini_path, L"Stepper", L"RampTier3StepDollars", 1000, tier2_step, 50000);
    const uint32_t tier2_ms       = static_cast<uint32_t>(read_ini_i32(ini_path, L"Stepper", L"RampTier2HoldMs", 700, 200, 5000));
    const uint32_t tier3_ms       = static_cast<uint32_t>(read_ini_i32(ini_path, L"Stepper", L"RampTier3HoldMs", 1600, static_cast<int32_t>(tier2_ms), 10000));
    const uint32_t rep_delay_ms   = static_cast<uint32_t>(read_ini_i32(ini_path, L"Stepper", L"AtmRepeatDelayMs", 260, 120, 1000));
    const uint32_t rep_int_ms     = static_cast<uint32_t>(read_ini_i32(ini_path, L"Stepper", L"AtmRepeatIntervalMs", 140, 60, 600));

    const int64_t  p0             = read_ini_i32(ini_path, L"Presets", L"Preset1", 500, 50, 1000000);
    const int64_t  p1             = read_ini_i32(ini_path, L"Presets", L"Preset2", 1000, 50, 1000000);
    const int64_t  p2             = read_ini_i32(ini_path, L"Presets", L"Preset3", 5000, 50, 1000000);
    const int64_t  p3             = read_ini_i32(ini_path, L"Presets", L"Preset4", 10000, 50, 1000000);

    wchar_t key_w[64] = {};
    GetPrivateProfileStringW(L"General", L"ToggleKey", L"BACKSLASH", key_w, static_cast<DWORD>(std::size(key_w)), ini_path.c_str());
    char key_utf8[64] = {};
    WideCharToMultiByte(CP_UTF8, 0, key_w, -1, key_utf8, static_cast<int>(sizeof(key_utf8) - 1), nullptr, nullptr);
    std::string key_label;
    const int vk = parse_vk_name(key_utf8, key_label);

    g_cfg.enabled.store(enabled, std::memory_order_relaxed);
    g_cfg.toggle_vk.store(vk, std::memory_order_relaxed);
    g_cfg.pad_combo_enabled.store(pad_combo, std::memory_order_relaxed);
    g_cfg.auto_open_at_atm.store(auto_open, std::memory_order_relaxed);
    g_cfg.tame_vanilla_stepper.store(tame_stepper, std::memory_order_relaxed);
    g_cfg.debug_log.store(debug_log, std::memory_order_relaxed);
    g_cfg.min_step_dollars.store(min_step, std::memory_order_relaxed);
    g_cfg.ramp_tier2_step.store(tier2_step, std::memory_order_relaxed);
    g_cfg.ramp_tier3_step.store(tier3_step, std::memory_order_relaxed);
    g_cfg.ramp_tier2_hold_ms.store(tier2_ms, std::memory_order_relaxed);
    g_cfg.ramp_tier3_hold_ms.store(tier3_ms, std::memory_order_relaxed);
    g_cfg.atm_repeat_delay_ms.store(rep_delay_ms, std::memory_order_relaxed);
    g_cfg.atm_repeat_interval_ms.store(rep_int_ms, std::memory_order_relaxed);
    g_cfg.preset0.store(p0, std::memory_order_relaxed);
    g_cfg.preset1.store(p1, std::memory_order_relaxed);
    g_cfg.preset2.store(p2, std::memory_order_relaxed);
    g_cfg.preset3.store(p3, std::memory_order_relaxed);

    {
        std::lock_guard<std::mutex> lock(g_ui_mutex);
        g_ui.custom_amount = std::max<int64_t>(min_step, 500);
        g_ui.dirty = true;
    }

    log_line(VISE_LOG_INFO, true,
             "config: Enabled=%d Key=%s(0x%02X) PadCombo=%d AutoOpen=%d TameStepper=%d Step=$%d/$%d/$%d(@%u/%ums) AtmRepeat=%u/%ums Presets=$%lld/$%lld/$%lld/$%lld/Max Debug=%d",
             enabled ? 1 : 0, key_label.c_str(), vk, pad_combo ? 1 : 0, auto_open ? 1 : 0,
             tame_stepper ? 1 : 0, min_step, tier2_step, tier3_step, tier2_ms, tier3_ms,
             rep_delay_ms, rep_int_ms,
             static_cast<long long>(p0), static_cast<long long>(p1),
             static_cast<long long>(p2), static_cast<long long>(p3),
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
        char got_hex[96] = {};
        size_t pos = 0;
        for (size_t i = 0; i < expected.size() && pos + 4 < sizeof(got_hex); ++i) {
            pos += static_cast<size_t>(std::snprintf(got_hex + pos, sizeof(got_hex) - pos, "%s%02X",
                                                     i ? " " : "", actual[i]));
        }
        log_line(VISE_LOG_WARN, true,
                 "signature mismatch at %s (RVA 0x%llX): got [%s] — staying inert for safety",
                 name, rva, got_hex);
        return false;
    }
    return true;
}

// ---- Game state & HUD checks ------------------------------------------------------------------

bool is_hud_screen_visible(uint32_t screen_hash)
{
    if (!g_hud_screen_visible || g_image_base == 0)
        return false;
    const auto* hud_mgr = *reinterpret_cast<const uint8_t* const*>(g_image_base + kRvaHudMgrPtr);
    if (!hud_mgr)
        return false;
    const void* entries = *reinterpret_cast<const void* const*>(hud_mgr + kOffHudMgrEntries);
    const uint16_t count = *reinterpret_cast<const uint16_t*>(hud_mgr + kOffHudMgrCount);
    if (!entries || count == 0u)
        return false;
    return g_hud_screen_visible(entries, count, screen_hash) != 0u;
}

bool is_alert_screen_active()
{
    if (g_image_base == 0)
        return true;
    const auto* alert_mgr = *reinterpret_cast<const uint8_t* const*>(g_image_base + kRvaAlertScreenMgrPtr);
    if (!alert_mgr)
        return false;
    return *reinterpret_cast<const uint32_t*>(alert_mgr + kOffAlertScreenActive) != 0u;
}

bool is_blocked_state()
{
    if (g_in_cutscene.load(std::memory_order_relaxed) ||
        g_in_photo_mode.load(std::memory_order_relaxed) ||
        g_in_loading.load(std::memory_order_relaxed) ||
        is_alert_screen_active()) {
        return true;
    }
    if (g_image_base != 0) {
        const uint8_t photo_flags = *reinterpret_cast<const uint8_t*>(g_image_base + kRvaPhotoModeFlags);
        if ((photo_flags & 0x20u) != 0u)
            return true;
    }
    return is_hud_screen_visible(kHashPauseMenu) ||
           is_hud_screen_visible(kHashMapScreen) ||
           is_hud_screen_visible(kHashShopMenu);
}

HWND find_game_window()
{
    const HWND fg = GetForegroundWindow();
    if (!fg)
        return nullptr;
    DWORD pid = 0;
    GetWindowThreadProcessId(fg, &pid);
    if (pid != GetCurrentProcessId())
        return nullptr;
    if (fg == g_overlay_hwnd.load(std::memory_order_relaxed))
        return nullptr;
    return fg;
}

void resolve_xinput()
{
    if (g_xinput_get_state)
        return;
    const wchar_t* mods[] = { L"xinput1_4.dll", L"xinput9_1_0.dll", L"xinput1_3.dll" };
    for (const wchar_t* m : mods) {
        HMODULE h = GetModuleHandleW(m);
        if (!h)
            h = LoadLibraryW(m);
        if (h) {
            if (FARPROC p = GetProcAddress(h, "XInputGetState")) {
                g_xinput_get_state = reinterpret_cast<XInputGetStateFn>(p);
                return;
            }
        }
    }
}

// ---- Authentic Inventory Balance & Transfer Engine (Main Thread Only!) ------------------------

void refresh_balances_and_parents_main_thread()
{
    if (!g_get_player_inv || !g_get_currency_qty)
        return;

    void* inv = g_get_player_inv();
    if (!inv) {
        g_balances_valid.store(false, std::memory_order_relaxed);
        return;
    }

    const int64_t cash = g_get_currency_qty(inv, kHashCurrencyCash, kHashSlotCash);
    const int64_t bank = g_get_currency_qty(inv, kHashCurrencyCash, kHashSlotBank);
    const int64_t prev_cash = g_cash_balance.exchange(cash, std::memory_order_relaxed);
    const int64_t prev_bank = g_bank_balance.exchange(bank, std::memory_order_relaxed);
    g_balances_valid.store(true, std::memory_order_relaxed);

    if (cash != prev_cash || bank != prev_bank) {
        std::lock_guard<std::mutex> lock(g_ui_mutex);
        g_ui.dirty = true;
    }

    // Lazily cache parent container GUIDs for Cash & Bank slots when non-empty.
    if (g_get_slot_def && g_find_currency_stacks) {
        bool need_cash = false;
        bool need_bank = false;
        {
            std::lock_guard<std::mutex> lock(g_guid_mutex);
            need_cash = !g_has_cash_parent && cash > 0;
            need_bank = !g_has_bank_parent && bank > 0;
        }
        auto cache_parent = [&](uint32_t slot_hash, bool is_cash) {
            void* slot_def = g_get_slot_def(slot_hash);
            if (!slot_def)
                return;
            CurrencyStackVec vec{};
            vec.capacity = 4u;
            vec.count    = 0u;
            vec.data     = vec.inline_buf;
            if (g_find_currency_stacks(inv, kHashCurrencyCash, 1, &vec, slot_def, nullptr) != 0u &&
                vec.count > 0u && vec.data != nullptr) {
                std::lock_guard<std::mutex> lock(g_guid_mutex);
                if (is_cash) {
                    std::memcpy(g_cash_parent_guid, vec.data[0].parent_guid, 16u);
                    g_has_cash_parent = true;
                } else {
                    std::memcpy(g_bank_parent_guid, vec.data[0].parent_guid, 16u);
                    g_has_bank_parent = true;
                }
            }
        };
        if (need_cash) cache_parent(kHashSlotCash, true);
        if (need_bank) cache_parent(kHashSlotBank, false);
    }
}

std::string format_dollars(int64_t amount)
{
    const bool neg = amount < 0;
    uint64_t v = static_cast<uint64_t>(neg ? -amount : amount);
    char raw[32] = {};
    std::snprintf(raw, sizeof(raw), "%llu", static_cast<unsigned long long>(v));
    const size_t len = std::strlen(raw);
    std::string out;
    if (neg) out.push_back('-');
    out.push_back('$');
    for (size_t i = 0; i < len; ++i) {
        if (i > 0 && ((len - i) % 3u) == 0u)
            out.push_back(',');
        out.push_back(raw[i]);
    }
    return out;
}

void set_ui_status(std::string msg, bool is_error)
{
    std::lock_guard<std::mutex> lock(g_ui_mutex);
    g_ui.status_text     = std::move(msg);
    g_ui.status_until_ms = GetTickCount64() + 3000u;
    g_ui.status_error    = is_error;
    g_ui.dirty           = true;
}

bool execute_atm_transfer_main_thread(bool deposit, int64_t requested_amount)
{
    if (!g_get_player_inv || !g_get_currency_qty || !g_get_slot_def ||
        !g_find_currency_stacks || !g_inventory_move_item || g_image_base == 0) {
        set_ui_status("ATM engine unavailable", true);
        return false;
    }

    if (is_blocked_state()) {
        set_ui_status("Unavailable right now", true);
        return false;
    }

    void* inv = g_get_player_inv();
    if (!inv) {
        set_ui_status("Inventory unavailable", true);
        return false;
    }

    const uint32_t src_slot = deposit ? kHashSlotCash : kHashSlotBank;
    const uint32_t dst_slot = deposit ? kHashSlotBank : kHashSlotCash;
    const int64_t  avail    = g_get_currency_qty(inv, kHashCurrencyCash, src_slot);

    if (avail <= 0) {
        set_ui_status(deposit ? "No cash to deposit" : "No bank funds to withdraw", true);
        return false;
    }

    int64_t amount = (requested_amount < 0) ? avail : std::min(requested_amount, avail);
    if (amount <= 0) {
        set_ui_status("Invalid amount", true);
        return false;
    }

    void* src_def = g_get_slot_def(src_slot);
    void* dst_def = g_get_slot_def(dst_slot);
    if (!src_def || !dst_def) {
        set_ui_status("Slot metadata unavailable", true);
        return false;
    }

    CurrencyStackVec src_vec{};
    src_vec.capacity = 4u;
    src_vec.count    = 0u;
    src_vec.data     = src_vec.inline_buf;

    if (g_find_currency_stacks(inv, kHashCurrencyCash, amount, &src_vec, src_def, nullptr) == 0u ||
        src_vec.count == 0u || !src_vec.data) {
        set_ui_status("No transferable currency stack found", true);
        return false;
    }

    // Resolve destination container GUID: prefer live destination slot parent, fallback to cached
    // destination parent, and finally source parent container GUID (shared player inventory root).
    uint8_t dst_parent[16]{};
    bool have_dst_parent = false;
    {
        CurrencyStackVec dst_vec{};
        dst_vec.capacity = 4u;
        dst_vec.count    = 0u;
        dst_vec.data     = dst_vec.inline_buf;
        if (g_find_currency_stacks(inv, kHashCurrencyCash, 1, &dst_vec, dst_def, nullptr) != 0u &&
            dst_vec.count > 0u && dst_vec.data) {
            std::memcpy(dst_parent, dst_vec.data[0].parent_guid, 16u);
            have_dst_parent = true;
        }
    }
    if (!have_dst_parent) {
        std::lock_guard<std::mutex> lock(g_guid_mutex);
        if (deposit && g_has_bank_parent) {
            std::memcpy(dst_parent, g_bank_parent_guid, 16u);
            have_dst_parent = true;
        } else if (!deposit && g_has_cash_parent) {
            std::memcpy(dst_parent, g_cash_parent_guid, 16u);
            have_dst_parent = true;
        }
    }
    if (!have_dst_parent) {
        std::memcpy(dst_parent, src_vec.data[0].parent_guid, 16u);
    }

    const uint32_t invalid_tx = *reinterpret_cast<const uint32_t*>(g_image_base + kRvaInvalidTxIdGlobal);
    int64_t moved_total = 0;

    for (uint32_t i = 0; i < src_vec.count; ++i) {
        const CurrencyStackEntry& e = src_vec.data[i];
        if (e.take_amount <= 0)
            continue;

        MoveItemRequest req{};
        req.vtable        = g_image_base + kRvaMoveRequestVtable;
        req.unk08         = 0ull;
        req.reason_hash   = kHashMoveReasonDefault;
        req.flag14        = 0u;
        std::memcpy(req.src_guid, e.item_guid, 16u);
        std::memcpy(req.dst_parent_guid, dst_parent, 16u);
        req.quantity      = e.take_amount;
        req.item_id_hash  = kHashCurrencyCash;
        req.dst_slot_hash = dst_slot;

        uint32_t out_tx = invalid_tx;
        g_inventory_move_item(inv, &out_tx, &req, 2u);
        if (out_tx != invalid_tx) {
            moved_total += e.take_amount;
        }
    }

    refresh_balances_and_parents_main_thread();

    if (moved_total > 0) {
        if (deposit) {
            g_tx_deposits.fetch_add(1u, std::memory_order_relaxed);
            set_ui_status("Deposited " + format_dollars(moved_total) + " -> Bank", false);
        } else {
            g_tx_withdrawals.fetch_add(1u, std::memory_order_relaxed);
            set_ui_status("Withdrew " + format_dollars(moved_total) + " -> Cash", false);
        }
        log_line(VISE_LOG_INFO, g_cfg.debug_log.load(std::memory_order_relaxed),
                 "%s %s succeeded (Cash=%s Bank=%s)",
                 deposit ? "Deposit" : "Withdraw",
                 format_dollars(moved_total).c_str(),
                 format_dollars(g_cash_balance.load(std::memory_order_relaxed)).c_str(),
                 format_dollars(g_bank_balance.load(std::memory_order_relaxed)).c_str());
        return true;
    }

    set_ui_status("Transfer rejected by game inventory", true);
    log_line(VISE_LOG_WARN, true, "%s %s rejected (invalid_tx=0x%08X)",
             deposit ? "Deposit" : "Withdraw", format_dollars(amount).c_str(), invalid_tx);
    return false;
}

// ---- Hook 1: DataBinding_WriteIntImpl (RVA 0x01A5E1E0) ----------------------------------------
// Detects live vanilla ATM balance/stepper updates and replaces $1 / runaway exponential
// stepping with configurable MinStepDollars + calm linear 3-tier hold ramp.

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

void __fastcall detour_db_write_int(uint32_t entry_hash, int32_t value)
{
    if (!g_orig_db_write_int)
        return;

    if (g_cfg.enabled.load(std::memory_order_relaxed) &&
        g_cfg.tame_vanilla_stepper.load(std::memory_order_relaxed) &&
        g_balances_valid.load(std::memory_order_relaxed) &&
        !is_blocked_state()) {
        const int64_t cash = g_cash_balance.load(std::memory_order_relaxed);
        const int64_t bank = g_bank_balance.load(std::memory_order_relaxed);
        const int64_t max_bal = std::max(cash, bank);
        const uint64_t now = GetTickCount64();

        std::lock_guard<std::mutex> lock(g_stepper_mutex);

        // Balance heartbeat: ATM scripts write current Cash or Bank balance to UI databindings.
        if (value > 0 && (static_cast<int64_t>(value) == cash || static_cast<int64_t>(value) == bank)) {
            g_last_balance_db_match_ms = now;
        }

        // Only consider stepping entries while recent balance databinding activity exists
        // (prevents ever touching unrelated integer databindings).
        if (max_bal > 0 && now - g_last_balance_db_match_ms <= 15000u &&
            value >= 0 && static_cast<int64_t>(value) <= max_bal) {
            StepperTrack* slot = nullptr;
            StepperTrack* oldest = &g_stepper_slots[0];
            for (auto& s : g_stepper_slots) {
                if (s.hash == entry_hash) {
                    slot = &s;
                    break;
                }
                if (s.hash == 0u || s.last_ms < oldest->last_ms) {
                    oldest = &s;
                }
            }
            if (!slot) {
                *oldest = StepperTrack{ entry_hash, value, value, now, 0u, 0, 0u };
            } else {
                const int32_t raw_delta = value - slot->last_raw;
                const uint64_t dt_ms = now - slot->last_ms;
                const int dir = (raw_delta > 0) ? 1 : ((raw_delta < 0) ? -1 : 0);

                // Recognize stepper pattern: small step (|delta| == 1..50) or repeat-held monotonic step.
                const bool looks_like_stepper =
                    dir != 0 &&
                    dt_ms <= 650u &&
                    (std::abs(raw_delta) <= 50 ||
                     entry_hash == g_active_stepper_hash ||
                     (slot->consecutive_hits >= 2u && dir == slot->last_dir));

                if (looks_like_stepper) {
                    if (slot->last_dir != dir || dt_ms > 450u) {
                        slot->hold_start_ms = now;
                        slot->consecutive_hits = 1u;
                    } else {
                        ++slot->consecutive_hits;
                    }
                    slot->last_dir = dir;
                    slot->last_ms  = now;
                    slot->last_raw = value;

                    if (slot->consecutive_hits >= 2u || entry_hash == g_active_stepper_hash) {
                        g_active_stepper_hash = entry_hash;
                        g_vanilla_atm_detected.store(true, std::memory_order_relaxed);
                        g_last_atm_activity_ms.store(now, std::memory_order_relaxed);

                        const int32_t step = compute_calm_step_dollars(now - slot->hold_start_ms);
                        int64_t next_val = static_cast<int64_t>(slot->last_out) + static_cast<int64_t>(dir) * step;
                        // Snap to clean multiples of step unless hitting 0 or max_bal.
                        if (next_val > 0 && next_val < max_bal && step > 0) {
                            next_val = (next_val / step) * step;
                            if (next_val == slot->last_out) {
                                next_val += static_cast<int64_t>(dir) * step;
                            }
                        }
                        next_val = std::clamp<int64_t>(next_val, 0, max_bal);
                        slot->last_out = static_cast<int32_t>(next_val);
                        value = slot->last_out;
                        g_stepper_quantized.fetch_add(1u, std::memory_order_relaxed);

                        if (g_cfg.auto_open_at_atm.load(std::memory_order_relaxed) &&
                            !g_overlay_visible.load(std::memory_order_relaxed)) {
                            g_overlay_visible.store(true, std::memory_order_relaxed);
                            std::lock_guard<std::mutex> ulock(g_ui_mutex);
                            g_ui.dirty = true;
                        }
                    } else {
                        slot->last_out = value;
                    }
                } else {
                    slot->last_raw = value;
                    slot->last_out = value;
                    slot->last_ms  = now;
                    slot->last_dir = 0;
                    slot->consecutive_hits = 0u;
                }
            }
        }
    }

    g_orig_db_write_int(entry_hash, value);
}

// ---- Controller & Keyboard Input Polling (Main Tick) ------------------------------------------

int64_t get_selected_amount(const OverlayState& ui)
{
    switch (ui.selected_idx) {
    case 0: return g_cfg.preset0.load(std::memory_order_relaxed);
    case 1: return g_cfg.preset1.load(std::memory_order_relaxed);
    case 2: return g_cfg.preset2.load(std::memory_order_relaxed);
    case 3: return g_cfg.preset3.load(std::memory_order_relaxed);
    case 4: return -1; // MAX
    case 5: return ui.custom_amount;
    default: return g_cfg.preset0.load(std::memory_order_relaxed);
    }
}

void queue_transfer(bool deposit, int64_t amount)
{
    std::lock_guard<std::mutex> lock(g_tx_mutex);
    g_pending_tx = PendingTx{ deposit, amount, true };
}

void poll_inputs_main_thread()
{
    if (!g_cfg.enabled.load(std::memory_order_relaxed))
        return;

    const HWND game_hwnd = find_game_window();
    if (!game_hwnd) {
        if (g_overlay_visible.load(std::memory_order_relaxed)) {
            g_overlay_visible.store(false, std::memory_order_relaxed);
        }
        return;
    }

    const bool blocked = is_blocked_state();
    if (blocked) {
        if (g_overlay_visible.load(std::memory_order_relaxed)) {
            g_overlay_visible.store(false, std::memory_order_relaxed);
        }
        return;
    }

    // Read controller state dynamically if XInput is available.
    resolve_xinput();
    XInputState pad{};
    const bool has_pad = g_xinput_get_state && (g_xinput_get_state(0u, &pad) == 0u);
    const uint16_t btns = has_pad ? pad.Gamepad.wButtons : 0u;
    const uint16_t pressed = static_cast<uint16_t>(btns & static_cast<uint16_t>(~g_prev_pad_buttons));
    g_prev_pad_buttons = btns;

    // Toggle hotkey: Keyboard Backslash (\) OR Controller RB + D-Pad Up (LB NOT held).
    const int vk = g_cfg.toggle_vk.load(std::memory_order_relaxed);
    const bool kb_toggle_down = (vk > 0) && ((GetAsyncKeyState(vk) & 0x8000) != 0);
    const bool kb_toggle_edge = kb_toggle_down && !g_prev_kb_toggle;
    g_prev_kb_toggle = kb_toggle_down;

    const bool pad_toggle_edge =
        g_cfg.pad_combo_enabled.load(std::memory_order_relaxed) &&
        ((btns & kPadRB) != 0u) &&
        ((btns & kPadLB) == 0u) &&
        ((pressed & kPadDpadUp) != 0u);

    if (kb_toggle_edge || pad_toggle_edge) {
        const bool next = !g_overlay_visible.load(std::memory_order_relaxed);
        g_overlay_visible.store(next, std::memory_order_relaxed);
        if (next) {
            refresh_balances_and_parents_main_thread();
        }
        std::lock_guard<std::mutex> lock(g_ui_mutex);
        g_ui.dirty = true;
        return;
    }

    if (!g_overlay_visible.load(std::memory_order_relaxed))
        return;

    auto key_edge = [](int k, bool& prev) -> bool {
        const bool down = (GetAsyncKeyState(k) & 0x8000) != 0;
        const bool edge = down && !prev;
        prev = down;
        return edge;
    };

    const bool act_left   = key_edge(VK_LEFT, g_prev_kb_left)   || ((pressed & kPadDpadLeft) != 0u);
    const bool act_right  = key_edge(VK_RIGHT, g_prev_kb_right) || ((pressed & kPadDpadRight) != 0u);
    const bool act_mode   = key_edge(VK_TAB, g_prev_kb_tab)     ||
                            (((pressed & kPadLB) != 0u) && ((btns & kPadRB) == 0u)) ||
                            (((pressed & kPadRB) != 0u) && ((btns & kPadLB) == 0u));
    const bool act_ok     = key_edge(VK_RETURN, g_prev_kb_enter) || ((pressed & kPadA) != 0u);
    const bool act_close  = key_edge(VK_ESCAPE, g_prev_kb_esc)   || ((pressed & kPadB) != 0u);

    if (act_close) {
        g_overlay_visible.store(false, std::memory_order_relaxed);
        return;
    }

    // Calm custom stepper adjustment via LT/RT or Keyboard -/+ (never $1, predictable linear ramp).
    const bool minus_down = ((GetAsyncKeyState(VK_OEM_MINUS) & 0x8000) != 0) ||
                            ((GetAsyncKeyState(VK_SUBTRACT) & 0x8000) != 0) ||
                            (has_pad && pad.Gamepad.bLeftTrigger > 120u);
    const bool plus_down  = ((GetAsyncKeyState(VK_OEM_PLUS) & 0x8000) != 0) ||
                            ((GetAsyncKeyState(VK_ADD) & 0x8000) != 0) ||
                            (has_pad && pad.Gamepad.bRightTrigger > 120u);
    const int custom_dir = (plus_down && !minus_down) ? 1 : ((minus_down && !plus_down) ? -1 : 0);
    g_prev_kb_minus = minus_down;
    g_prev_kb_plus  = plus_down;

    const uint64_t now = GetTickCount64();
    int64_t custom_delta = 0;
    if (custom_dir != 0) {
        if (custom_dir != g_custom_hold_dir) {
            g_custom_hold_dir      = custom_dir;
            g_custom_hold_start_ms = now;
            g_custom_last_step_ms  = now;
            custom_delta = static_cast<int64_t>(custom_dir) * g_cfg.min_step_dollars.load(std::memory_order_relaxed);
        } else {
            const uint64_t held = now - g_custom_hold_start_ms;
            const uint32_t delay = g_cfg.atm_repeat_delay_ms.load(std::memory_order_relaxed);
            const uint32_t interval = g_cfg.atm_repeat_interval_ms.load(std::memory_order_relaxed);
            if (held >= delay && (now - g_custom_last_step_ms) >= interval) {
                g_custom_last_step_ms = now;
                custom_delta = static_cast<int64_t>(custom_dir) * compute_calm_step_dollars(held);
            }
        }
    } else {
        g_custom_hold_dir = 0;
    }

    // Direct keyboard quick-preset shortcuts: 1=$500, 2=$1k, 3=$5k, 4=$10k, 5=Max.
    int direct_preset = -1;
    for (int i = 0; i < 5; ++i) {
        if (key_edge('1' + i, g_prev_kb_num[i])) {
            direct_preset = i;
        }
    }

    bool do_tx = false;
    bool tx_deposit = true;
    int64_t tx_amount = 0;

    {
        std::lock_guard<std::mutex> lock(g_ui_mutex);
        if (act_mode) {
            g_ui.deposit_mode = !g_ui.deposit_mode;
            g_ui.dirty = true;
        }
        if (act_left) {
            g_ui.selected_idx = (g_ui.selected_idx + 5) % 6;
            g_ui.dirty = true;
        }
        if (act_right) {
            g_ui.selected_idx = (g_ui.selected_idx + 1) % 6;
            g_ui.dirty = true;
        }
        if (custom_delta != 0) {
            const int32_t min_step = g_cfg.min_step_dollars.load(std::memory_order_relaxed);
            const int64_t avail = g_ui.deposit_mode
                ? g_cash_balance.load(std::memory_order_relaxed)
                : g_bank_balance.load(std::memory_order_relaxed);
            const int64_t cap = std::max<int64_t>(min_step, avail);
            g_ui.selected_idx = 5; // Focus Custom tile
            g_ui.custom_amount = std::clamp<int64_t>(g_ui.custom_amount + custom_delta, min_step, cap);
            g_ui.dirty = true;
        }
        if (direct_preset >= 0) {
            g_ui.selected_idx = direct_preset;
            g_ui.dirty = true;
            do_tx = true;
            tx_deposit = g_ui.deposit_mode;
            tx_amount  = get_selected_amount(g_ui);
        } else if (act_ok) {
            do_tx = true;
            tx_deposit = g_ui.deposit_mode;
            tx_amount  = get_selected_amount(g_ui);
        }
    }

    if (do_tx) {
        queue_transfer(tx_deposit, tx_amount);
    }
}

// ---- Script Tick (Main Game Thread) -----------------------------------------------------------

void VISE_CALL on_script_tick(void* /*user*/, double /*dt_seconds*/)
{
    if (!g_host)
        return;

    vise::NativeCall cut{};
    if (g_host.invoke_native(kNatIsCutscenePlaying, cut) == VISE_OK)
        g_in_cutscene.store(cut.return_bool(), std::memory_order_relaxed);

    vise::NativeCall pause{};
    if (g_host.invoke_native(kNatGetPauseStateFlags, pause) == VISE_OK)
        g_in_photo_mode.store((pause.return_u32() & 0x80u) != 0u, std::memory_order_relaxed);

    bool loading = false;
    for (uint64_t h : { kNatIsLoadingScreenActive, kNatIsInitLoadingActive, kNatIsScreenFadedOut, kNatIsPlayerSwitchInProgress }) {
        vise::NativeCall c{};
        if (g_host.invoke_native(h, c) == VISE_OK && c.return_bool()) {
            loading = true;
            break;
        }
    }
    g_in_loading.store(loading, std::memory_order_relaxed);

    // Expire vanilla ATM detection after 3.5s of inactivity.
    const uint64_t now = GetTickCount64();
    if (g_vanilla_atm_detected.load(std::memory_order_relaxed) &&
        now - g_last_atm_activity_ms.load(std::memory_order_relaxed) > 3500u) {
        g_vanilla_atm_detected.store(false, std::memory_order_relaxed);
    }

    refresh_balances_and_parents_main_thread();
    poll_inputs_main_thread();

    PendingTx tx{};
    {
        std::lock_guard<std::mutex> lock(g_tx_mutex);
        if (g_pending_tx.pending) {
            tx = g_pending_tx;
            g_pending_tx.pending = false;
        }
    }
    if (tx.pending) {
        execute_atm_transfer_main_thread(tx.deposit, tx.amount);
    }
}

// ---- WS_EX_LAYERED Quick-Preset Overlay (Zero DX12 Hooks!) ------------------------------------

constexpr int kBarWidth  = 780;
constexpr int kBarHeight = 164;

void fill_rounded_rect(HDC hdc, int x, int y, int w, int h, int r, COLORREF fill, COLORREF border)
{
    HBRUSH br = CreateSolidBrush(fill);
    HPEN   pn = CreatePen(PS_SOLID, 1, border);
    HGDIOBJ old_br = SelectObject(hdc, br);
    HGDIOBJ old_pn = SelectObject(hdc, pn);
    RoundRect(hdc, x, y, x + w, y + h, r, r);
    SelectObject(hdc, old_br);
    SelectObject(hdc, old_pn);
    DeleteObject(br);
    DeleteObject(pn);
}

void draw_text_centered(HDC hdc, const char* txt, RECT rc, COLORREF color, HFONT font)
{
    HGDIOBJ old_f = SelectObject(hdc, font);
    SetTextColor(hdc, color);
    SetBkMode(hdc, TRANSPARENT);
    DrawTextA(hdc, txt, -1, &rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    SelectObject(hdc, old_f);
}

void render_overlay(HWND hwnd)
{
    OverlayState snap{};
    {
        std::lock_guard<std::mutex> lock(g_ui_mutex);
        snap = g_ui;
        g_ui.dirty = false;
    }

    const int64_t cash = g_cash_balance.load(std::memory_order_relaxed);
    const int64_t bank = g_bank_balance.load(std::memory_order_relaxed);
    const int32_t min_step = g_cfg.min_step_dollars.load(std::memory_order_relaxed);

    HDC screen_dc = GetDC(nullptr);
    HDC mem_dc    = CreateCompatibleDC(screen_dc);

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth       = kBarWidth;
    bmi.bmiHeader.biHeight      = -kBarHeight;
    bmi.bmiHeader.biPlanes      = 1;
    bmi.bmiHeader.biBitCount    = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    HBITMAP dib = CreateDIBSection(mem_dc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    HGDIOBJ old_bmp = SelectObject(mem_dc, dib);

    // Clear transparent background.
    if (bits) {
        std::memset(bits, 0, static_cast<size_t>(kBarWidth * kBarHeight * 4));
    }

    HFONT font_title = CreateFontA(18, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
                                   DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                   CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, "Segoe UI");
    HFONT font_tile  = CreateFontA(19, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                                   DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                   CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, "Segoe UI");
    HFONT font_small = CreateFontA(14, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                   DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                   CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, "Segoe UI");

    // Outer card.
    fill_rounded_rect(mem_dc, 2, 2, kBarWidth - 4, kBarHeight - 4, 16, RGB(18, 22, 30), RGB(72, 130, 175));

    // Header bar: Title + Mode pill + Live Cash / Bank balances.
    RECT rc_title{ 18, 12, 165, 42 };
    HGDIOBJ old_f = SelectObject(mem_dc, font_title);
    SetTextColor(mem_dc, RGB(120, 220, 255));
    SetBkMode(mem_dc, TRANSPARENT);
    DrawTextA(mem_dc, "BETTER ATM", -1, &rc_title, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    SelectObject(mem_dc, old_f);

    const COLORREF mode_fill = snap.deposit_mode ? RGB(24, 118, 76) : RGB(150, 88, 24);
    fill_rounded_rect(mem_dc, 162, 13, 214, 28, 10, mode_fill, RGB(210, 235, 245));
    RECT rc_mode{ 162, 13, 376, 41 };
    draw_text_centered(mem_dc,
                       snap.deposit_mode ? "DEPOSIT (Cash -> Bank)" : "WITHDRAW (Bank -> Cash)",
                       rc_mode, RGB(255, 255, 255), font_small);

    std::string bal_str = "CASH: " + format_dollars(cash) + "    BANK: " + format_dollars(bank);
    RECT rc_bal{ 390, 12, kBarWidth - 18, 42 };
    old_f = SelectObject(mem_dc, font_title);
    SetTextColor(mem_dc, RGB(230, 240, 245));
    DrawTextA(mem_dc, bal_str.c_str(), -1, &rc_bal, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
    SelectObject(mem_dc, old_f);

    // 6 Preset Tiles: $500, $1,000, $5,000, $10,000, MAX, CUSTOM
    const std::array<std::string, 6> labels = {
        format_dollars(g_cfg.preset0.load(std::memory_order_relaxed)),
        format_dollars(g_cfg.preset1.load(std::memory_order_relaxed)),
        format_dollars(g_cfg.preset2.load(std::memory_order_relaxed)),
        format_dollars(g_cfg.preset3.load(std::memory_order_relaxed)),
        "MAX",
        format_dollars(snap.custom_amount)
    };
    const std::array<const char*, 6> sublabels = { "[1]", "[2]", "[3]", "[4]", "[5] ALL", "CUSTOM (-/+)" };

    const int tile_y = 52;
    const int tile_h = 64;
    const int gap    = 10;
    const int tile_w = (kBarWidth - 36 - gap * 5) / 6;
    for (int i = 0; i < 6; ++i) {
        const int x = 18 + i * (tile_w + gap);
        const bool sel = (i == snap.selected_idx);
        const COLORREF fill   = sel ? RGB(42, 110, 168) : RGB(30, 36, 48);
        const COLORREF border = sel ? RGB(150, 230, 255) : RGB(62, 74, 92);
        fill_rounded_rect(mem_dc, x, tile_y, tile_w, tile_h, 10, fill, border);

        RECT rc_top{ x, tile_y + 6, x + tile_w, tile_y + 38 };
        RECT rc_sub{ x, tile_y + 38, x + tile_w, tile_y + 58 };
        draw_text_centered(mem_dc, labels[i].c_str(), rc_top, RGB(255, 255, 255), font_tile);
        draw_text_centered(mem_dc, sublabels[i], rc_sub, sel ? RGB(215, 245, 255) : RGB(155, 170, 188), font_small);
    }

    // Footer: Status toast or control hints.
    const uint64_t now = GetTickCount64();
    char footer[192] = {};
    COLORREF footer_col = RGB(175, 192, 210);
    if (!snap.status_text.empty() && now < snap.status_until_ms) {
        std::snprintf(footer, sizeof(footer), "%s", snap.status_text.c_str());
        footer_col = snap.status_error ? RGB(255, 130, 120) : RGB(120, 245, 165);
    } else {
        std::snprintf(footer, sizeof(footer),
                      "D-Pad L/R: Select  |  LB/RB or Tab: Mode  |  LT/RT or -/+: +/-$%d  |  A/Enter: Confirm  |  B/Esc: Close",
                      min_step);
    }
    RECT rc_foot{ 18, 126, kBarWidth - 18, 152 };
    draw_text_centered(mem_dc, footer, rc_foot, footer_col, font_small);

    // Fix alpha channel on painted pixels (GDI leaves alpha byte = 0; set opaque 236 inside card).
    if (bits) {
        auto* px = static_cast<uint32_t*>(bits);
        const size_t total = static_cast<size_t>(kBarWidth * kBarHeight);
        for (size_t idx = 0; idx < total; ++idx) {
            if ((px[idx] & 0x00FFFFFFu) != 0u) {
                px[idx] = (px[idx] & 0x00FFFFFFu) | 0xEC000000u;
            }
        }
    }

    // Position bottom-center of game client window.
    int dst_x = 100;
    int dst_y = 100;
    if (HWND game = find_game_window()) {
        RECT cr{};
        if (GetClientRect(game, &cr)) {
            POINT tl{ cr.left, cr.top };
            POINT br{ cr.right, cr.bottom };
            ClientToScreen(game, &tl);
            ClientToScreen(game, &br);
            dst_x = tl.x + ((br.x - tl.x) - kBarWidth) / 2;
            dst_y = br.y - kBarHeight - 48;
        }
    }

    POINT pt_dst{ dst_x, dst_y };
    SIZE  sz{ kBarWidth, kBarHeight };
    POINT pt_src{ 0, 0 };
    BLENDFUNCTION bf{};
    bf.BlendOp             = AC_SRC_OVER;
    bf.SourceConstantAlpha = 255;
    bf.AlphaFormat         = AC_SRC_ALPHA;
    UpdateLayeredWindow(hwnd, screen_dc, &pt_dst, &sz, mem_dc, &pt_src, 0, &bf, ULW_ALPHA);

    DeleteObject(font_title);
    DeleteObject(font_tile);
    DeleteObject(font_small);
    SelectObject(mem_dc, old_bmp);
    DeleteObject(dib);
    DeleteDC(mem_dc);
    ReleaseDC(nullptr, screen_dc);
}

LRESULT CALLBACK overlay_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_NCHITTEST)
        return HTTRANSPARENT;
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void overlay_thread_main()
{
    const wchar_t* kClassName = L"GTA6Mods_BetterAtmOverlay_v1";
    WNDCLASSEXW wc{};
    wc.cbSize        = sizeof(wc);
    wc.lpfnWndProc   = &overlay_wnd_proc;
    wc.hInstance     = GetModuleHandleW(nullptr);
    wc.lpszClassName = kClassName;
    RegisterClassExW(&wc);

    HWND hwnd = CreateWindowExW(
        WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT,
        kClassName,
        L"BetterAtmOverlay",
        WS_POPUP,
        0, 0, kBarWidth, kBarHeight,
        nullptr, nullptr, wc.hInstance, nullptr);

    if (!hwnd) {
        UnregisterClassW(kClassName, wc.hInstance);
        return;
    }

    g_overlay_hwnd.store(hwnd, std::memory_order_release);
    bool shown = false;
    uint64_t last_paint_ms = 0u;

    while (!g_stop_overlay.load(std::memory_order_relaxed)) {
        MSG msg{};
        while (PeekMessageW(&msg, hwnd, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }

        const bool want_show =
            g_overlay_visible.load(std::memory_order_relaxed) &&
            find_game_window() != nullptr;

        if (want_show) {
            bool dirty = false;
            {
                std::lock_guard<std::mutex> lock(g_ui_mutex);
                dirty = g_ui.dirty;
            }
            const uint64_t now = GetTickCount64();
            if (!shown || dirty || (now - last_paint_ms) >= 120u) {
                render_overlay(hwnd);
                last_paint_ms = now;
            }
            if (!shown) {
                ShowWindow(hwnd, SW_SHOWNOACTIVATE);
                shown = true;
            }
        } else if (shown) {
            ShowWindow(hwnd, SW_HIDE);
            shown = false;
        }

        Sleep(16);
    }

    g_overlay_hwnd.store(nullptr, std::memory_order_release);
    DestroyWindow(hwnd);
    UnregisterClassW(kClassName, wc.hInstance);
}

void rollback_registrations()
{
    g_stop_overlay.store(true, std::memory_order_relaxed);
    if (g_overlay_thread.joinable()) {
        g_overlay_thread.join();
    }

    if (vise_handle_valid(g_tick_handle)) {
        g_host.unregister_tick(g_tick_handle);
        g_tick_handle = {};
    }
    if (vise_handle_valid(g_hook_db_write_int)) {
        g_host.unregister_hook(g_hook_db_write_int);
        g_hook_db_write_int = {};
    }

    g_orig_db_write_int    = nullptr;
    g_get_player_inv       = nullptr;
    g_get_currency_qty     = nullptr;
    g_get_slot_def         = nullptr;
    g_find_currency_stacks = nullptr;
    g_inventory_move_item  = nullptr;
    g_hud_screen_visible   = nullptr;
    g_image_base           = 0;
    g_image_size           = 0;
}

} // namespace

// Exported lock-free queries consumed by SnappyMenus.asi so SnappyMenus stands down
// and enforces BetterAtm's calm repeat cadence while an ATM UI or BetterAtm bar is active.
extern "C" __declspec(dllexport) bool __cdecl BetterAtm_IsAtmUiActive()
{
    return g_overlay_visible.load(std::memory_order_relaxed) ||
           g_vanilla_atm_detected.load(std::memory_order_relaxed);
}

extern "C" __declspec(dllexport) void __cdecl BetterAtm_GetAtmRepeatMs(uint32_t* out_delay_ms, uint32_t* out_interval_ms)
{
    if (out_delay_ms) {
        *out_delay_ms = g_cfg.atm_repeat_delay_ms.load(std::memory_order_relaxed);
    }
    if (out_interval_ms) {
        *out_interval_ms = g_cfg.atm_repeat_interval_ms.load(std::memory_order_relaxed);
    }
}

VISE_PLUGIN_ENTRY(const vise_host_api_v1* host, vise_plugin_info_v1* info)
{
    if (const auto st = vise::fill_info(info, kPluginName, kPluginVersion, kPluginAuthor); st != VISE_OK)
        return st;

    const vise::Host api(host);
    if (const auto st = api.check(); st != VISE_OK)
        return st;

    g_host = api;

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

    g_image_base = img.base_address;
    g_image_size = img.image_size;

    const bool sigs_ok =
        verify_signature("DataBinding_WriteIntImpl", kRvaDataBindingWriteInt, kSigDataBindingWriteInt) &&
        verify_signature("GetPlayerInv", kRvaGetPlayerInv, kSigGetPlayerInv) &&
        verify_signature("GetCurrencyQty", kRvaGetCurrencyQty, kSigGetCurrencyQty) &&
        verify_signature("GetSlotDef", kRvaGetSlotDef, kSigGetSlotDef) &&
        verify_signature("FindCurrencyStacks", kRvaFindCurrencyStacks, kSigFindCurrencyStacks) &&
        verify_signature("Inventory_MoveItem_Impl", kRvaInventoryMoveItemImpl, kSigInventoryMoveItemImpl) &&
        verify_signature("HudScreenVisible", kRvaHudScreenVisible, kSigHudScreenVisible);
    if (!sigs_ok) {
        rollback_registrations();
        return VISE_OK;
    }

    if (!is_readable_range(g_image_base + kRvaMoveRequestVtable, sizeof(uint64_t)) ||
        !is_readable_range(g_image_base + kRvaInvalidTxIdGlobal, sizeof(uint32_t)) ||
        !is_readable_range(g_image_base + kRvaHudMgrPtr, sizeof(void*)) ||
        !is_readable_range(g_image_base + kRvaAlertScreenMgrPtr, sizeof(void*)) ||
        !is_readable_range(g_image_base + kRvaPhotoModeFlags, sizeof(uint8_t))) {
        log_line(VISE_LOG_WARN, true, "global inventory/HUD data RVAs unreadable — staying inert");
        rollback_registrations();
        return VISE_OK;
    }

    g_get_player_inv       = reinterpret_cast<GetPlayerInvFn>(g_image_base + kRvaGetPlayerInv);
    g_get_currency_qty     = reinterpret_cast<GetCurrencyQtyFn>(g_image_base + kRvaGetCurrencyQty);
    g_get_slot_def         = reinterpret_cast<GetSlotDefFn>(g_image_base + kRvaGetSlotDef);
    g_find_currency_stacks = reinterpret_cast<FindCurrencyStacksFn>(g_image_base + kRvaFindCurrencyStacks);
    g_inventory_move_item  = reinterpret_cast<InventoryMoveItemFn>(g_image_base + kRvaInventoryMoveItemImpl);
    g_hud_screen_visible   = reinterpret_cast<HudScreenVisibleFn>(g_image_base + kRvaHudScreenVisible);

    auto st = api.register_hook<void(__fastcall)(uint32_t, int32_t)>(
        kRvaDataBindingWriteInt, &detour_db_write_int, &g_orig_db_write_int, &g_hook_db_write_int,
        std::span<const uint8_t>(kSigDataBindingWriteInt));
    if (st != VISE_OK) {
        log_line(VISE_LOG_WARN, true, "register_hook(DataBinding_WriteIntImpl 0x%llX) failed (%s) — rolling back",
                 kRvaDataBindingWriteInt, vise_status_name(st));
        rollback_registrations();
        return VISE_OK;
    }

    st = api.register_tick(&on_script_tick, nullptr, &g_tick_handle);
    if (st != VISE_OK) {
        log_line(VISE_LOG_WARN, true, "register_tick failed (%s) — rolling back", vise_status_name(st));
        rollback_registrations();
        return VISE_OK;
    }

    g_stop_overlay.store(false, std::memory_order_relaxed);
    g_overlay_thread = std::thread(&overlay_thread_main);

    log_line(VISE_LOG_INFO, true,
             "hooked 1/1 ATM hook (DataBindingWriteInt=0x%08llX #%u, tick=#%u, WS_EX_LAYERED overlay ready, zero DX12 hooks)",
             kRvaDataBindingWriteInt,
             g_hook_db_write_int.id,
             g_tick_handle.id);
    return VISE_OK;
}

VISE_PLUGIN_SHUTDOWN(const vise_host_api_v1* host)
{
    if (g_host.get() != host)
        return;

    const bool had_hooks = vise_handle_valid(g_hook_db_write_int) ||
                           vise_handle_valid(g_tick_handle);

    rollback_registrations();

    if (had_hooks) {
        log_line(VISE_LOG_INFO, true,
                 "shutdown: cleanly unregistered hooks, tick & overlay (deposits=%llu withdrawals=%llu quantized=%llu)",
                 static_cast<unsigned long long>(g_tx_deposits.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(g_tx_withdrawals.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(g_stepper_quantized.load(std::memory_order_relaxed)));
    } else {
        log_line(VISE_LOG_INFO, true, "shutdown: inert (no active hooks)");
    }

    g_host = vise::Host(nullptr);
    close_log_file();
}
