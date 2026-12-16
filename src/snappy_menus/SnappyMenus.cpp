// SnappyMenus.cpp — First-party VISE ABI 1.6 plugin for GTA VI 1.0.2.1
//
// Speeds up purely cosmetic UI animations, HUD fades, menu key-repeat cadence,
// list scrolling, and safe short menu/shop hold prompts while strictly excluding
// asset streaming gates, camera blends, AlertScreens, long/destructive holds
// (> MaxSafeHoldMs), world QTEs, cutscenes, Photo Mode, and g_GameTimer.
//
// Hooks (all fail-closed on PE + prologue byte verification):
//   1. RetainedUI_Advance   (RVA 0x0526ACF0)
//   2. HudFaderChannels     (RVA 0x0546B7F0)
//   3. UiInputRepeatTuning  (RVA 0x05845170)
//   4. UiScrollApply        (RVA 0x02A2A260)
//   5. PromptHoldTick       (RVA 0x022D7FE0)
//
// Zero DX12 swapchain hooks, zero overlay UI, 100% runtime-only (zero save writes),
// clean unload on shutdown.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <intrin.h>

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

namespace {

constexpr const char* kPluginName    = "SnappyMenus";
constexpr const char* kPluginVersion = "1.0.0";
constexpr const char* kPluginAuthor  = "gta6-mods";

// Verified GTA VI 1.0.2.1 (game_scarlett_master.exe) PE identity.
constexpr uint32_t kExpectedCoffTimestamp = 0x6AF783D4u;
constexpr uint64_t kExpectedImageSize     = 184995840ull; // 0x0B06D000

// Verified hook RVAs (1.0.2.1).
constexpr uint64_t kRvaRetainedUiAdvance   = 0x0526ACF0ull;
constexpr uint64_t kRvaHudFaderChannels    = 0x0546B7F0ull;
constexpr uint64_t kRvaUiInputRepeatTuning = 0x05845170ull;
constexpr uint64_t kRvaUiScrollApply       = 0x02A2A260ull;
constexpr uint64_t kRvaPromptHoldTick      = 0x022D7FE0ull;

// Verified helper RVAs (1.0.2.1).
constexpr uint64_t kRvaHudScreenVisible    = 0x000E87B0ull; // binary search + 0x05229570 -> HudVisibility
constexpr uint64_t kRvaHudVisibility       = 0x052295A0ull;
constexpr uint64_t kRvaGetHudMgr           = 0x04EC8B50ull;

// Verified global data RVAs (1.0.2.1).
constexpr uint64_t kRvaHudMgrPtr           = 0x0999ABD8ull; // g_HudMgr*
constexpr uint64_t kRvaAlertScreenMgrPtr   = 0x09E24DF8ull; // g_AlertScreenMgr* (+0x14 u32 active)
constexpr uint64_t kRvaPhotoModeFlags      = 0x0A02CF1Cull; // bit 5 (0x20) = Photo Mode pause active

// Verified caller RVA ranges (1.0.2.1).
constexpr uint64_t kCallerHudFadeStart     = 0x022B2B80ull;
constexpr uint64_t kCallerHudFadeEnd       = 0x022B2C75ull;
constexpr uint64_t kCallerUiScrollStart    = 0x02A2A1C0ull;
constexpr uint64_t kCallerUiScrollEnd      = 0x02A2A25Aull;

// Verified HUD screen hashes (1.0.2.1).
constexpr uint32_t kHashPauseMenu          = 0x01C46AD2u;
constexpr uint32_t kHashShopMenu           = 0x4CE02008u;
constexpr uint32_t kHashQuickSelect        = 0x2C790E9Cu;

// Verified struct offsets (1.0.2.1).
constexpr size_t   kOffHudMgrEntries       = 0x20u; // const void* sorted 16B entries
constexpr size_t   kOffHudMgrCount         = 0x28u; // uint16_t entry count
constexpr size_t   kOffAlertScreenActive   = 0x14u; // uint32_t non-zero when AlertScreen active
constexpr size_t   kOffRepeatTable         = 0x70u; // uint32_t[4] {delay, interval, delay, interval}
constexpr size_t   kOffPromptStartMs       = 0x28u; // uint32_t startMs
constexpr size_t   kOffPromptDurationMs    = 0x30u; // float durationMs
constexpr size_t   kOffPromptEndMs         = 0x38u; // float endMs (IEEE-754 float)

// Verified 1.0.2.1 native hashes.
constexpr uint64_t kNatIsCutscenePlaying   = 0x5729033625EDA6F2ull; // ANIMSCENE::_IS_CUTSCENE_PLAYING ()->b
constexpr uint64_t kNatGetPauseStateFlags  = 0x720E1FEEB8C2F549ull; // MISC::_GET_PAUSE_STATE_FLAGS ()->u8 (bit7=0x80 Photo Mode)

// Exact prologue bytes verified against 1.0.2.1 game_scarlett_master.exe.
constexpr std::array<uint8_t, 16> kSigRetainedUiAdvance = {
    0x56, 0x57, 0x48, 0x81, 0xEC, 0x88, 0x00, 0x00,
    0x00, 0x48, 0x8D, 0x74, 0x24, 0x2F, 0x48, 0x83
};
constexpr std::array<uint8_t, 16> kSigHudFaderChannels = {
    0x41, 0x57, 0x41, 0x56, 0x56, 0x57, 0x55, 0x53,
    0x48, 0x83, 0xEC, 0x68, 0xC5, 0x78, 0x29, 0x4C
};
constexpr std::array<uint8_t, 16> kSigUiInputRepeatTuning = {
    0x56, 0x57, 0x48, 0x83, 0xEC, 0x38, 0xC5, 0xF8,
    0x29, 0x74, 0x24, 0x20, 0x48, 0x89, 0xCE, 0xE8
};
constexpr std::array<uint8_t, 16> kSigUiScrollApply = {
    0x41, 0x56, 0x56, 0x57, 0x53, 0x48, 0x81, 0xEC,
    0x88, 0x00, 0x00, 0x00, 0xC5, 0x78, 0x29, 0x44
};
constexpr std::array<uint8_t, 16> kSigPromptHoldTick = {
    0x56, 0x57, 0x48, 0x83, 0xEC, 0x38, 0xC5, 0xF8,
    0x29, 0x74, 0x24, 0x20, 0x48, 0x89, 0xD7, 0x8A
};
constexpr std::array<uint8_t, 16> kSigHudScreenVisible = {
    0x56, 0x66, 0x85, 0xD2, 0x74, 0x57, 0x0F, 0xB7,
    0xD2, 0x48, 0x89, 0xC8, 0x49, 0x89, 0xD1, 0x4D
};
constexpr std::array<uint8_t, 16> kSigHudVisibility = {
    0x56, 0x53, 0x48, 0x83, 0xEC, 0x28, 0x48, 0x89,
    0xCE, 0x0F, 0xB6, 0x49, 0x22, 0xE8, 0x4E, 0x00
};
constexpr std::array<uint8_t, 8> kSigGetHudMgr = {
    0x48, 0x8B, 0x05, 0x81, 0x20, 0xAD, 0x04, 0xC3
};

using RetainedUiAdvanceFn   = void(__fastcall*)(void* mgr, float dt_sec, uint8_t a3, uint8_t a4, uint64_t a5, uint32_t a6);
using HudFaderChannelsFn    = void(__fastcall*)(void* fader, float dt_sec);
using UiInputRepeatTuningFn = void(__fastcall*)(void* input_mgr);
using UiScrollApplyFn       = int32_t(__fastcall*)(void* scroll_obj, const float* delta_xy);
using PromptHoldTickFn      = int32_t(__fastcall*)(void* prompt, void* ctx);
using HudScreenVisibleFn    = uint8_t(__fastcall*)(const void* entries, uint16_t count, uint32_t screen_hash);

vise::Host    g_host{};
vise_handle_t g_hook_retained_ui{};
vise_handle_t g_hook_hud_fader{};
vise_handle_t g_hook_input_repeat{};
vise_handle_t g_hook_ui_scroll{};
vise_handle_t g_hook_prompt_hold{};
vise_handle_t g_tick_handle{};

RetainedUiAdvanceFn   g_orig_retained_ui_advance   = nullptr;
HudFaderChannelsFn    g_orig_hud_fader_channels    = nullptr;
UiInputRepeatTuningFn g_orig_ui_input_repeat       = nullptr;
UiScrollApplyFn       g_orig_ui_scroll_apply       = nullptr;
PromptHoldTickFn      g_orig_prompt_hold_tick      = nullptr;
HudScreenVisibleFn    g_hud_screen_visible         = nullptr;

uint64_t g_image_base = 0;
uint64_t g_image_size = 0;

struct Config {
    std::atomic<bool>     enabled{true};
    std::atomic<int>      toggle_vk{VK_SCROLL}; // ScrollLock (0x91)
    std::atomic<bool>     debug_log{false};
    std::atomic<float>    ui_anim_scale{2.5f};
    std::atomic<float>    hud_fade_scale{2.5f};
    std::atomic<float>    max_ui_dt_sec{0.10f};
    std::atomic<bool>     speed_up_hud_fades{true};
    std::atomic<float>    repeat_delay_scale{0.55f};
    std::atomic<float>    repeat_interval_scale{0.50f};
    std::atomic<uint32_t> min_repeat_delay_ms{100u};
    std::atomic<uint32_t> min_repeat_interval_ms{35u};
    std::atomic<float>    scroll_speed_scale{1.75f};
    std::atomic<float>    menu_hold_scale{0.45f};
    std::atomic<uint32_t> min_hold_ms{150u};
    std::atomic<uint32_t> max_safe_hold_ms{1200u};
};

Config g_cfg{};

// Lock-free cutscene & Photo Mode snapshot updated on script tick.
std::atomic<bool> g_in_cutscene{false};
std::atomic<bool> g_in_photo_mode_tick{false};

// Hotkey polling state.
std::atomic<uint64_t> g_last_key_poll_ms{0u};
std::atomic<bool>     g_toggle_was_down{false};

// Ring buffer tracking already-shortened (prompt, startMs) hold initiations.
constexpr size_t kHoldTrackSize = 16u;
struct HoldTrackEntry {
    void*    prompt   = nullptr;
    uint32_t start_ms = 0u;
};
std::mutex                                    g_hold_mutex;
std::array<HoldTrackEntry, kHoldTrackSize>    g_hold_ring{};
size_t                                        g_hold_next = 0u;

// Telemetry counters.
std::atomic<uint64_t> g_scaled_ui_frames{0u};
std::atomic<uint64_t> g_scaled_fader_frames{0u};
std::atomic<uint64_t> g_tuned_repeat_calls{0u};
std::atomic<uint64_t> g_scaled_scroll_calls{0u};
std::atomic<uint64_t> g_shortened_holds{0u};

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
        std::string prefixed = "[SnappyMenus] ";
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
    if (s == "SCROLLLOCK" || s == "SCROLL") { canonical_out = "SCROLLLOCK"; return VK_SCROLL; }
    if (s == "PAGEDOWN" || s == "PGDN")     { canonical_out = "PAGEDOWN";   return VK_NEXT; }
    if (s == "PAGEUP" || s == "PGUP")       { canonical_out = "PAGEUP";     return VK_PRIOR; }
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

    canonical_out = "SCROLLLOCK (fallback)";
    return VK_SCROLL;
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

uint32_t read_ini_u32(const std::wstring& ini_path, const wchar_t* section,
                      const wchar_t* key, uint32_t def_val, uint32_t min_val, uint32_t max_val)
{
    const UINT val = GetPrivateProfileIntW(section, key, static_cast<INT>(def_val), ini_path.c_str());
    return std::clamp(static_cast<uint32_t>(val), min_val, max_val);
}

void load_config(const std::wstring& ini_path)
{
    const bool     enabled        = GetPrivateProfileIntW(L"General", L"Enabled", 1, ini_path.c_str()) != 0;
    const bool     debug_log      = GetPrivateProfileIntW(L"General", L"DebugLog", 0, ini_path.c_str()) != 0;
    const float    ui_anim_scale  = read_ini_float(ini_path, L"Animation", L"UiAnimScale", 2.5f, 1.0f, 6.0f);
    const float    hud_fade_scale = read_ini_float(ini_path, L"Animation", L"HudFadeScale", 2.5f, 1.0f, 6.0f);
    const float    max_ui_dt      = read_ini_float(ini_path, L"Animation", L"MaxUiDtSec", 0.10f, 0.03f, 0.25f);
    const bool     speed_fades    = GetPrivateProfileIntW(L"Animation", L"SpeedUpHudFades", 1, ini_path.c_str()) != 0;
    const float    rep_delay_sc   = read_ini_float(ini_path, L"Input", L"RepeatDelayScale", 0.55f, 0.20f, 1.0f);
    const float    rep_int_sc     = read_ini_float(ini_path, L"Input", L"RepeatIntervalScale", 0.50f, 0.20f, 1.0f);
    const uint32_t min_rep_delay  = read_ini_u32(ini_path, L"Input", L"MinRepeatDelayMs", 100u, 50u, 500u);
    const uint32_t min_rep_int    = read_ini_u32(ini_path, L"Input", L"MinRepeatIntervalMs", 35u, 20u, 250u);
    const float    scroll_scale   = read_ini_float(ini_path, L"Input", L"ScrollSpeedScale", 1.75f, 1.0f, 4.0f);
    const float    hold_scale     = read_ini_float(ini_path, L"Hold", L"MenuHoldScale", 0.45f, 0.20f, 1.0f);
    const uint32_t min_hold_ms    = read_ini_u32(ini_path, L"Hold", L"MinHoldMs", 150u, 100u, 600u);
    const uint32_t max_safe_hold  = read_ini_u32(ini_path, L"Hold", L"MaxSafeHoldMs", 1200u, 300u, 1500u);

    wchar_t key_w[64] = {};
    GetPrivateProfileStringW(L"General", L"ToggleKey", L"SCROLLLOCK", key_w, static_cast<DWORD>(std::size(key_w)), ini_path.c_str());
    char key_utf8[64] = {};
    WideCharToMultiByte(CP_UTF8, 0, key_w, -1, key_utf8, static_cast<int>(sizeof(key_utf8) - 1), nullptr, nullptr);

    std::string key_label;
    const int vk = parse_vk_name(key_utf8, key_label);

    g_cfg.enabled.store(enabled, std::memory_order_relaxed);
    g_cfg.toggle_vk.store(vk, std::memory_order_relaxed);
    g_cfg.debug_log.store(debug_log, std::memory_order_relaxed);
    g_cfg.ui_anim_scale.store(ui_anim_scale, std::memory_order_relaxed);
    g_cfg.hud_fade_scale.store(hud_fade_scale, std::memory_order_relaxed);
    g_cfg.max_ui_dt_sec.store(max_ui_dt, std::memory_order_relaxed);
    g_cfg.speed_up_hud_fades.store(speed_fades, std::memory_order_relaxed);
    g_cfg.repeat_delay_scale.store(rep_delay_sc, std::memory_order_relaxed);
    g_cfg.repeat_interval_scale.store(rep_int_sc, std::memory_order_relaxed);
    g_cfg.min_repeat_delay_ms.store(min_rep_delay, std::memory_order_relaxed);
    g_cfg.min_repeat_interval_ms.store(min_rep_int, std::memory_order_relaxed);
    g_cfg.scroll_speed_scale.store(scroll_scale, std::memory_order_relaxed);
    g_cfg.menu_hold_scale.store(hold_scale, std::memory_order_relaxed);
    g_cfg.min_hold_ms.store(min_hold_ms, std::memory_order_relaxed);
    g_cfg.max_safe_hold_ms.store(max_safe_hold, std::memory_order_relaxed);

    log_line(VISE_LOG_INFO, true,
             "config: Enabled=%d ToggleKey=%s(0x%02X) Anim=%.2fx Fade=%.2fx(all=%d) MaxDt=%.3f Rep=%.2f/%.2f(min=%u/%ums) Scroll=%.2fx Hold=%.2f(min=%u maxSafe=%ums) Debug=%d",
             enabled ? 1 : 0, key_label.c_str(), vk,
             static_cast<double>(ui_anim_scale), static_cast<double>(hud_fade_scale), speed_fades ? 1 : 0,
             static_cast<double>(max_ui_dt),
             static_cast<double>(rep_delay_sc), static_cast<double>(rep_int_sc), min_rep_delay, min_rep_int,
             static_cast<double>(scroll_scale),
             static_cast<double>(hold_scale), min_hold_ms, max_safe_hold, debug_log ? 1 : 0);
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

// ---- UI state guards (strictly excluding cutscenes, Photo Mode & AlertScreen) -----------------

bool is_in_cutscene_or_photo_mode()
{
    if (g_in_cutscene.load(std::memory_order_relaxed))
        return true;
    if (g_in_photo_mode_tick.load(std::memory_order_relaxed))
        return true;
    // Direct memory check catches Photo Mode even while script_tick is paused.
    if (g_image_base != 0) {
        const uint8_t photo_flags = *reinterpret_cast<const uint8_t*>(g_image_base + kRvaPhotoModeFlags);
        if ((photo_flags & 0x20u) != 0u)
            return true;
    }
    return false;
}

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

bool is_menu_or_shop_visible()
{
    return is_hud_screen_visible(kHashPauseMenu) || is_hud_screen_visible(kHashShopMenu);
}

bool is_menu_screen_visible()
{
    return is_menu_or_shop_visible() || is_hud_screen_visible(kHashQuickSelect);
}

bool is_alert_screen_active()
{
    if (g_image_base == 0)
        return true; // fail-safe
    const auto* alert_mgr = *reinterpret_cast<const uint8_t* const*>(g_image_base + kRvaAlertScreenMgrPtr);
    if (!alert_mgr)
        return false;
    return *reinterpret_cast<const uint32_t*>(alert_mgr + kOffAlertScreenActive) != 0u;
}

bool is_caller_in_range(uint64_t ret_addr, uint64_t rva_start, uint64_t rva_end)
{
    if (g_image_base == 0 || ret_addr < g_image_base || ret_addr >= g_image_base + g_image_size)
        return false;
    const uint64_t rva = ret_addr - g_image_base;
    return rva >= rva_start && rva <= rva_end;
}

// ---- Script-tick observer (cutscene + Photo Mode flags) ---------------------------------------

void VISE_CALL on_script_tick(void* /*user*/, double /*dt_seconds*/)
{
    poll_toggle_hotkey();

    if (!g_host)
        return;

    vise::NativeCall cut{};
    if (g_host.invoke_native(kNatIsCutscenePlaying, cut) == VISE_OK) {
        g_in_cutscene.store(cut.return_bool(), std::memory_order_relaxed);
    }

    vise::NativeCall pause{};
    if (g_host.invoke_native(kNatGetPauseStateFlags, pause) == VISE_OK) {
        const uint32_t flags = pause.return_u32();
        g_in_photo_mode_tick.store((flags & 0x80u) != 0u, std::memory_order_relaxed);
    }
}

// ---- Hook 1: RetainedUI_Advance (RVA 0x0526ACF0) ----------------------------------------------

void __fastcall detour_retained_ui_advance(void* mgr, float dt_sec, uint8_t a3, uint8_t a4,
                                           uint64_t a5, uint32_t a6)
{
    if (!g_orig_retained_ui_advance)
        return;

    poll_toggle_hotkey();

    if (g_cfg.enabled.load(std::memory_order_relaxed) &&
        dt_sec > 0.0f && std::isfinite(dt_sec) &&
        !is_in_cutscene_or_photo_mode()) {
        const uint64_t ret_addr = reinterpret_cast<uint64_t>(_ReturnAddress());
        const bool from_hud_fade = is_caller_in_range(ret_addr, kCallerHudFadeStart, kCallerHudFadeEnd);
        if (from_hud_fade || is_menu_screen_visible()) {
            const float scale  = g_cfg.ui_anim_scale.load(std::memory_order_relaxed);
            const float max_dt = g_cfg.max_ui_dt_sec.load(std::memory_order_relaxed);
            if (scale > 1.0f && dt_sec < max_dt) {
                dt_sec = std::min(dt_sec * scale, max_dt);
                g_scaled_ui_frames.fetch_add(1u, std::memory_order_relaxed);
            }
        }
    }

    g_orig_retained_ui_advance(mgr, dt_sec, a3, a4, a5, a6);
}

// ---- Hook 2: HudFaderChannels (RVA 0x0546B7F0) ------------------------------------------------

void __fastcall detour_hud_fader_channels(void* fader, float dt_sec)
{
    if (!g_orig_hud_fader_channels)
        return;

    if (g_cfg.enabled.load(std::memory_order_relaxed) &&
        dt_sec > 0.0f && std::isfinite(dt_sec) &&
        !is_in_cutscene_or_photo_mode()) {
        if (g_cfg.speed_up_hud_fades.load(std::memory_order_relaxed) || is_menu_screen_visible()) {
            const float scale  = g_cfg.hud_fade_scale.load(std::memory_order_relaxed);
            const float max_dt = g_cfg.max_ui_dt_sec.load(std::memory_order_relaxed);
            if (scale > 1.0f && dt_sec < max_dt) {
                dt_sec = std::min(dt_sec * scale, max_dt);
                g_scaled_fader_frames.fetch_add(1u, std::memory_order_relaxed);
            }
        }
    }

    g_orig_hud_fader_channels(fader, dt_sec);
}

// ---- Hook 3: UiInputRepeatTuning (RVA 0x05845170) ---------------------------------------------

void __fastcall detour_ui_input_repeat_tuning(void* input_mgr)
{
    if (!g_orig_ui_input_repeat)
        return;

    g_orig_ui_input_repeat(input_mgr);

    if (!input_mgr || !g_cfg.enabled.load(std::memory_order_relaxed))
        return;

    auto* t = reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(input_mgr) + kOffRepeatTable);
    const uint32_t orig_delay    = t[0];
    const uint32_t orig_interval = t[1];

    if (orig_delay == 0u || orig_delay > 10000u || orig_interval == 0u || orig_interval > 10000u)
        return;

    const float    delay_scale    = g_cfg.repeat_delay_scale.load(std::memory_order_relaxed);
    const float    interval_scale = g_cfg.repeat_interval_scale.load(std::memory_order_relaxed);
    const uint32_t min_delay      = g_cfg.min_repeat_delay_ms.load(std::memory_order_relaxed);
    const uint32_t min_interval   = g_cfg.min_repeat_interval_ms.load(std::memory_order_relaxed);

    const uint32_t new_delay = std::min(
        orig_delay,
        std::max(min_delay, static_cast<uint32_t>(std::lround(static_cast<double>(orig_delay) * delay_scale))));
    const uint32_t new_interval = std::min(
        orig_interval,
        std::max(min_interval, static_cast<uint32_t>(std::lround(static_cast<double>(orig_interval) * interval_scale))));

    t[0] = new_delay;
    t[2] = new_delay;
    t[1] = new_interval;
    t[3] = new_interval;

    const uint64_t n = g_tuned_repeat_calls.fetch_add(1u, std::memory_order_relaxed) + 1u;
    if (g_cfg.debug_log.load(std::memory_order_relaxed) || n == 1u) {
        log_line(VISE_LOG_INFO, g_cfg.debug_log.load(std::memory_order_relaxed),
                 "UiInputRepeatTuning #%llu: delay=%u->%ums interval=%u->%ums",
                 static_cast<unsigned long long>(n), orig_delay, new_delay, orig_interval, new_interval);
    }
}

// ---- Hook 4: UiScrollApply (RVA 0x02A2A260) ---------------------------------------------------

int32_t __fastcall detour_ui_scroll_apply(void* scroll_obj, const float* delta_xy)
{
    if (!g_orig_ui_scroll_apply)
        return 0;

    if (delta_xy && g_cfg.enabled.load(std::memory_order_relaxed) && !is_in_cutscene_or_photo_mode()) {
        const uint64_t ret_addr = reinterpret_cast<uint64_t>(_ReturnAddress());
        if (is_caller_in_range(ret_addr, kCallerUiScrollStart, kCallerUiScrollEnd)) {
            const float scale = g_cfg.scroll_speed_scale.load(std::memory_order_relaxed);
            if (scale > 1.0f && std::isfinite(delta_xy[0]) && std::isfinite(delta_xy[1])) {
                const float scaled[2] = { delta_xy[0] * scale, delta_xy[1] * scale };
                g_scaled_scroll_calls.fetch_add(1u, std::memory_order_relaxed);
                return g_orig_ui_scroll_apply(scroll_obj, scaled);
            }
        }
    }

    return g_orig_ui_scroll_apply(scroll_obj, delta_xy);
}

// ---- Hook 5: PromptHoldTick (RVA 0x022D7FE0) --------------------------------------------------

bool mark_hold_shortened_if_new(void* prompt, uint32_t start_ms)
{
    std::lock_guard<std::mutex> lock(g_hold_mutex);
    for (const auto& e : g_hold_ring) {
        if (e.prompt == prompt && e.start_ms == start_ms)
            return false;
    }
    g_hold_ring[g_hold_next] = { prompt, start_ms };
    g_hold_next = (g_hold_next + 1u) % kHoldTrackSize;
    return true;
}

void maybe_shorten_menu_hold(void* prompt)
{
    if (!prompt)
        return;

    auto* p = static_cast<uint8_t*>(prompt);
    const uint32_t start_ms = *reinterpret_cast<const uint32_t*>(p + kOffPromptStartMs);
    if (start_ms == 0u)
        return;

    const float dur_field = *reinterpret_cast<const float*>(p + kOffPromptDurationMs);
    const float end_ms    = *reinterpret_cast<const float*>(p + kOffPromptEndMs);
    if (!std::isfinite(end_ms) || !std::isfinite(dur_field))
        return;

    const float min_hold_ms      = static_cast<float>(g_cfg.min_hold_ms.load(std::memory_order_relaxed));
    const float max_safe_hold_ms = static_cast<float>(g_cfg.max_safe_hold_ms.load(std::memory_order_relaxed));
    const float hold_scale       = g_cfg.menu_hold_scale.load(std::memory_order_relaxed);

    // Strictly refuse to shorten holds whose configured duration exceeds MaxSafeHoldMs (e.g., destructive confirms).
    if (dur_field > max_safe_hold_ms)
        return;

    const float orig_dur_ms = end_ms - static_cast<float>(start_ms);
    if (orig_dur_ms <= min_hold_ms || orig_dur_ms > max_safe_hold_ms)
        return;

    const float scaled_dur_ms = std::max(min_hold_ms, orig_dur_ms * hold_scale);
    if (scaled_dur_ms >= orig_dur_ms)
        return;

    if (!mark_hold_shortened_if_new(prompt, start_ms))
        return;

    const float new_end_ms = static_cast<float>(start_ms) + scaled_dur_ms;
    *reinterpret_cast<float*>(p + kOffPromptEndMs) = new_end_ms;

    const uint64_t n = g_shortened_holds.fetch_add(1u, std::memory_order_relaxed) + 1u;
    if (g_cfg.debug_log.load(std::memory_order_relaxed)) {
        log_line(VISE_LOG_DEBUG, false,
                 "PromptHoldTick #%llu shortened: orig=%.0fms -> %.0fms (start=%u)",
                 static_cast<unsigned long long>(n),
                 static_cast<double>(orig_dur_ms),
                 static_cast<double>(scaled_dur_ms),
                 start_ms);
    }
}

int32_t __fastcall detour_prompt_hold_tick(void* prompt, void* ctx)
{
    if (!g_orig_prompt_hold_tick)
        return 0;

    const bool can_shorten =
        prompt != nullptr &&
        g_cfg.enabled.load(std::memory_order_relaxed) &&
        !is_in_cutscene_or_photo_mode() &&
        is_menu_or_shop_visible() &&
        !is_alert_screen_active();

    uint32_t start_before = 0u;
    if (can_shorten) {
        start_before = *reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(prompt) + kOffPromptStartMs);
        if (start_before != 0u) {
            maybe_shorten_menu_hold(prompt);
        }
    }

    const int32_t res = g_orig_prompt_hold_tick(prompt, ctx);

    if (can_shorten && start_before == 0u) {
        const uint32_t start_after = *reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(prompt) + kOffPromptStartMs);
        if (start_after != 0u) {
            maybe_shorten_menu_hold(prompt);
        }
    }

    return res;
}

void rollback_registrations()
{
    if (vise_handle_valid(g_tick_handle)) {
        g_host.unregister_tick(g_tick_handle);
        g_tick_handle = {};
    }
    if (vise_handle_valid(g_hook_prompt_hold)) {
        g_host.unregister_hook(g_hook_prompt_hold);
        g_hook_prompt_hold = {};
    }
    if (vise_handle_valid(g_hook_ui_scroll)) {
        g_host.unregister_hook(g_hook_ui_scroll);
        g_hook_ui_scroll = {};
    }
    if (vise_handle_valid(g_hook_input_repeat)) {
        g_host.unregister_hook(g_hook_input_repeat);
        g_hook_input_repeat = {};
    }
    if (vise_handle_valid(g_hook_hud_fader)) {
        g_host.unregister_hook(g_hook_hud_fader);
        g_hook_hud_fader = {};
    }
    if (vise_handle_valid(g_hook_retained_ui)) {
        g_host.unregister_hook(g_hook_retained_ui);
        g_hook_retained_ui = {};
    }
    g_orig_retained_ui_advance = nullptr;
    g_orig_hud_fader_channels  = nullptr;
    g_orig_ui_input_repeat     = nullptr;
    g_orig_ui_scroll_apply     = nullptr;
    g_orig_prompt_hold_tick    = nullptr;
    g_hud_screen_visible       = nullptr;
    g_image_base               = 0;
    g_image_size               = 0;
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
    open_log_file(dir + L"SnappyMenus.log");
    log_line(VISE_LOG_INFO, true, "v%s init (VISE ABI %u.%u)",
             kPluginVersion,
             static_cast<unsigned>(host->abi_major),
             static_cast<unsigned>(host->abi_minor));

    load_config(dir + L"SnappyMenus.ini");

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

    // Verify all binary signatures before installing any hook (fail-closed).
    const bool sigs_ok =
        verify_signature("RetainedUI_Advance", kRvaRetainedUiAdvance, kSigRetainedUiAdvance) &&
        verify_signature("HudFaderChannels", kRvaHudFaderChannels, kSigHudFaderChannels) &&
        verify_signature("UiInputRepeatTuning", kRvaUiInputRepeatTuning, kSigUiInputRepeatTuning) &&
        verify_signature("UiScrollApply", kRvaUiScrollApply, kSigUiScrollApply) &&
        verify_signature("PromptHoldTick", kRvaPromptHoldTick, kSigPromptHoldTick) &&
        verify_signature("HudScreenVisible", kRvaHudScreenVisible, kSigHudScreenVisible) &&
        verify_signature("HudVisibility", kRvaHudVisibility, kSigHudVisibility) &&
        verify_signature("GetHudMgr", kRvaGetHudMgr, kSigGetHudMgr);
    if (!sigs_ok) {
        rollback_registrations();
        return VISE_OK;
    }

    if (!is_readable_range(g_image_base + kRvaHudMgrPtr, sizeof(void*)) ||
        !is_readable_range(g_image_base + kRvaAlertScreenMgrPtr, sizeof(void*)) ||
        !is_readable_range(g_image_base + kRvaPhotoModeFlags, sizeof(uint8_t))) {
        log_line(VISE_LOG_WARN, true, "global HUD/alert/photo-mode data RVAs unreadable — staying inert");
        rollback_registrations();
        return VISE_OK;
    }

    g_hud_screen_visible = reinterpret_cast<HudScreenVisibleFn>(g_image_base + kRvaHudScreenVisible);

    auto st = api.register_hook<void(__fastcall)(void*, float, uint8_t, uint8_t, uint64_t, uint32_t)>(
        kRvaRetainedUiAdvance, &detour_retained_ui_advance, &g_orig_retained_ui_advance, &g_hook_retained_ui,
        std::span<const uint8_t>(kSigRetainedUiAdvance));
    if (st != VISE_OK) {
        log_line(VISE_LOG_WARN, true, "register_hook(RetainedUI_Advance 0x%llX) failed (%s) — staying inert",
                 kRvaRetainedUiAdvance, vise_status_name(st));
        rollback_registrations();
        return VISE_OK;
    }

    st = api.register_hook<void(__fastcall)(void*, float)>(
        kRvaHudFaderChannels, &detour_hud_fader_channels, &g_orig_hud_fader_channels, &g_hook_hud_fader,
        std::span<const uint8_t>(kSigHudFaderChannels));
    if (st != VISE_OK) {
        log_line(VISE_LOG_WARN, true, "register_hook(HudFaderChannels 0x%llX) failed (%s) — rolling back",
                 kRvaHudFaderChannels, vise_status_name(st));
        rollback_registrations();
        return VISE_OK;
    }

    st = api.register_hook<void(__fastcall)(void*)>(
        kRvaUiInputRepeatTuning, &detour_ui_input_repeat_tuning, &g_orig_ui_input_repeat, &g_hook_input_repeat,
        std::span<const uint8_t>(kSigUiInputRepeatTuning));
    if (st != VISE_OK) {
        log_line(VISE_LOG_WARN, true, "register_hook(UiInputRepeatTuning 0x%llX) failed (%s) — rolling back",
                 kRvaUiInputRepeatTuning, vise_status_name(st));
        rollback_registrations();
        return VISE_OK;
    }

    st = api.register_hook<int32_t(__fastcall)(void*, const float*)>(
        kRvaUiScrollApply, &detour_ui_scroll_apply, &g_orig_ui_scroll_apply, &g_hook_ui_scroll,
        std::span<const uint8_t>(kSigUiScrollApply));
    if (st != VISE_OK) {
        log_line(VISE_LOG_WARN, true, "register_hook(UiScrollApply 0x%llX) failed (%s) — rolling back",
                 kRvaUiScrollApply, vise_status_name(st));
        rollback_registrations();
        return VISE_OK;
    }

    st = api.register_hook<int32_t(__fastcall)(void*, void*)>(
        kRvaPromptHoldTick, &detour_prompt_hold_tick, &g_orig_prompt_hold_tick, &g_hook_prompt_hold,
        std::span<const uint8_t>(kSigPromptHoldTick));
    if (st != VISE_OK) {
        log_line(VISE_LOG_WARN, true, "register_hook(PromptHoldTick 0x%llX) failed (%s) — rolling back",
                 kRvaPromptHoldTick, vise_status_name(st));
        rollback_registrations();
        return VISE_OK;
    }

    st = api.register_tick(&on_script_tick, nullptr, &g_tick_handle);
    if (st != VISE_OK) {
        log_line(VISE_LOG_WARN, true, "register_tick failed (%s) — rolling back", vise_status_name(st));
        rollback_registrations();
        return VISE_OK;
    }

    log_line(VISE_LOG_INFO, true,
             "hooked 5/5 UI hooks (RetainedUI=0x%08llX #%u, HudFader=0x%08llX #%u, Repeat=0x%08llX #%u, Scroll=0x%08llX #%u, PromptHold=0x%08llX #%u, tick=#%u, zero DX12 hooks)",
             kRvaRetainedUiAdvance, g_hook_retained_ui.id,
             kRvaHudFaderChannels, g_hook_hud_fader.id,
             kRvaUiInputRepeatTuning, g_hook_input_repeat.id,
             kRvaUiScrollApply, g_hook_ui_scroll.id,
             kRvaPromptHoldTick, g_hook_prompt_hold.id,
             g_tick_handle.id);
    return VISE_OK;
}

VISE_PLUGIN_SHUTDOWN(const vise_host_api_v1* host)
{
    if (g_host.get() != host)
        return;

    const bool had_hooks = vise_handle_valid(g_hook_retained_ui) || vise_handle_valid(g_hook_hud_fader) ||
                           vise_handle_valid(g_hook_input_repeat) || vise_handle_valid(g_hook_ui_scroll) ||
                           vise_handle_valid(g_hook_prompt_hold) || vise_handle_valid(g_tick_handle);

    rollback_registrations();

    if (had_hooks) {
        log_line(VISE_LOG_INFO, true,
                 "shutdown: cleanly unregistered all hooks & tick (ui=%llu fader=%llu repeat=%llu scroll=%llu holds=%llu)",
                 static_cast<unsigned long long>(g_scaled_ui_frames.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(g_scaled_fader_frames.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(g_tuned_repeat_calls.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(g_scaled_scroll_calls.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(g_shortened_holds.load(std::memory_order_relaxed)));
    } else {
        log_line(VISE_LOG_INFO, true, "shutdown: inert (no active hooks)");
    }

    g_host = vise::Host(nullptr);
    close_log_file();
}
