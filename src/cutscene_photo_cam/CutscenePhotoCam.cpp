// CutscenePhotoCam.cpp — Minimal VISE ABI 1.6 plugin for GTA VI 1.0.2.1
//
// Unlocks native full Photo Mode free/orbit camera (0x12FB39D9) during cutscenes,
// scripted cameras, and cinematic cameras by hooking camPhotoModeDirector::UpdateState
// (RVA 0x03223910) via VISE's host hook API with strict PE + prologue byte verification.
//
// Zero DX12 swapchain hooks, zero overlay UI, 100% runtime-only (zero save writes),
// fail-closed on any build/signature mismatch, clean unload on shutdown.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <vise.hpp>

#include <array>
#include <atomic>
#include <cctype>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <span>
#include <string>
#include <string_view>

namespace {

constexpr const char* kPluginName    = "CutscenePhotoCam";
constexpr const char* kPluginVersion = "1.0.0";
constexpr const char* kPluginAuthor  = "gta6-mods";

// Verified GTA VI 1.0.2.1 (game_scarlett_master.exe) PE identity & RVAs.
constexpr uint32_t kExpectedCoffTimestamp = 0x6AF783D4u;
constexpr uint64_t kExpectedImageSize     = 184995840ull; // 0x0B06D000

constexpr uint64_t kRvaUpdate               = 0x00BE0780ull; // camPhotoModeDirector::Update
constexpr uint64_t kRvaUpdateState          = 0x03223910ull; // camPhotoModeDirector::UpdateState
constexpr uint64_t kRvaEnsureCamera         = 0x03223F60ull; // camPhotoModeDirector::EnsureCamera
constexpr uint64_t kRvaGetPhotoModeDirector = 0x04E6BE00ull; // returns [base + 0x098C14C8]
constexpr uint64_t kRvaGetActiveDirector    = 0x050EA1C0ull; // returns [base + 0x098C14E8]
constexpr uint64_t kRvaIsPhotoPauseActive   = 0x00885D90ull; // reads [base + 0x0A02CF1C] & 0x20

constexpr uint64_t kRvaPhotoModeDirectorPtr = 0x098C14C8ull;
constexpr uint64_t kRvaActiveDirectorPtr    = 0x098C14E8ull;
constexpr uint64_t kRvaPhotoModeFlags       = 0x0A02CF1Cull;

// Verified camPhotoModeDirector member offsets (1.0.2.1).
constexpr size_t kOffDirectorCamPos       = 0x2B0u; // float[3] initial camera position
constexpr size_t kOffDirectorActiveCam    = 0x2D0u; // camBaseCamera*
constexpr size_t kOffDirectorRestrictRef1 = 0x42Cu; // int32_t UI-restricted script refcount
constexpr size_t kOffDirectorRestrictRef2 = 0x430u; // int32_t move/zoom-locked script refcount
constexpr size_t kOffDirectorStateFlags   = 0x434u; // bit1=active, bit2=prevActive, bit5=cinematic, bit6=script, bit7=cutscene
constexpr size_t kOffDirectorCapFlags     = 0x435u; // bit1=fixedCam(0x7FCBDB51), bit2=fullCam(0x12FB39D9), bit6=uiUnlocked, bit7=uiRestricted
constexpr size_t kOffDirectorLockFlags    = 0x436u; // bit0=cutscene/script lock, bit1=bounds lock

// Verified camera class hashes (1.0.2.1).
constexpr uint32_t kHashFixedPhotoCam = 0x7FCBDB51u;
constexpr uint32_t kHashFullPhotoCam  = 0x12FB39D9u;

// Exact prologue bytes verified against 1.0.2.1 game_scarlett_master.exe.
constexpr std::array<uint8_t, 16> kSigUpdateState = {
    0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54,
    0x56, 0x57, 0x55, 0x53, 0x48, 0x83, 0xEC, 0x58
};
constexpr std::array<uint8_t, 15> kSigUpdateCallSite = {
    0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x40, 0x48,
    0x89, 0xCE, 0xE8, 0x81, 0x31, 0x64, 0x02
};
constexpr std::array<uint8_t, 12> kSigEnsureCamera = {
    0x56, 0x53, 0x48, 0x83, 0xEC, 0x48, 0x8A, 0x81,
    0x35, 0x04, 0x00, 0x00
};
constexpr std::array<uint8_t, 8> kSigGetPhotoModeDirector = {
    0x48, 0x8B, 0x05, 0xC1, 0x56, 0xA5, 0x04, 0xC3
};
constexpr std::array<uint8_t, 8> kSigGetActiveDirector = {
    0x48, 0x8B, 0x05, 0x21, 0x73, 0x7D, 0x04, 0xC3
};
constexpr std::array<uint8_t, 12> kSigIsPhotoPauseActive = {
    0x8A, 0x05, 0x86, 0x71, 0x7A, 0x09, 0x24, 0x20,
    0xC0, 0xE8, 0x05, 0xC3
};

using UpdateStateFn = void(__fastcall*)(void* dir);
using IsAFn         = uint8_t(__fastcall*)(const void* obj, uint32_t class_hash);

vise::Host    g_host{};
vise_handle_t g_hook_handle{};
UpdateStateFn g_orig_update_state = nullptr;
uint64_t      g_image_base        = 0;
uint64_t      g_image_size        = 0;

std::atomic<bool> g_enabled{true};
std::atomic<bool> g_override_script_locks{true};
std::atomic<bool> g_debug_log{false};
std::atomic<int>  g_toggle_vk{VK_END};

// State accessed only on the game's camera update thread inside detour_update_state.
bool      g_toggle_was_down        = false;
uint64_t  g_last_key_poll_ms       = 0;
bool      g_unlocked_this_entry    = false;
bool      g_logged_cam_this_entry  = false;
bool      g_logged_disabled_notice = false;
uint64_t  g_unlock_count           = 0;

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
        std::string prefixed = "[CutscenePhotoCam] ";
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
    if (s == "END")        { canonical_out = "END";        return VK_END; }
    if (s == "SCROLLLOCK" || s == "SCROLL") { canonical_out = "SCROLLLOCK"; return VK_SCROLL; }
    if (s == "PAUSE")      { canonical_out = "PAUSE";      return VK_PAUSE; }
    if (s == "HOME")       { canonical_out = "HOME";       return VK_HOME; }
    if (s == "PAGEUP" || s == "PGUP")      { canonical_out = "PAGEUP";     return VK_PRIOR; }
    if (s == "PAGEDOWN" || s == "PGDN")    { canonical_out = "PAGEDOWN";   return VK_NEXT; }
    if (s == "DELETE" || s == "DEL")       { canonical_out = "DELETE";     return VK_DELETE; }

    // F1..F24
    if (s.size() >= 2 && s[0] == 'F') {
        char* endp = nullptr;
        const long fn = std::strtol(s.c_str() + 1, &endp, 10);
        if (endp && *endp == '\0' && fn >= 1 && fn <= 24) {
            canonical_out = s;
            return VK_F1 + static_cast<int>(fn - 1);
        }
    }

    // Hex VK code (e.g. 0x23)
    if (s.size() > 2 && s[0] == '0' && s[1] == 'X') {
        char* endp = nullptr;
        const unsigned long vk = std::strtoul(s.c_str() + 2, &endp, 16);
        if (endp && *endp == '\0' && vk > 0 && vk <= 0xFE) {
            canonical_out = s;
            return static_cast<int>(vk);
        }
    }

    // Unrecognized -> safe default END
    canonical_out = "END (fallback)";
    return VK_END;
}

void load_config(const std::wstring& ini_path)
{
    const bool enabled = GetPrivateProfileIntW(L"General", L"Enabled", 1, ini_path.c_str()) != 0;
    const bool override_locks = GetPrivateProfileIntW(L"General", L"OverrideScriptLocks", 1, ini_path.c_str()) != 0;
    const bool debug_log = GetPrivateProfileIntW(L"General", L"DebugLog", 0, ini_path.c_str()) != 0;

    wchar_t key_w[64] = {};
    GetPrivateProfileStringW(L"General", L"ToggleKey", L"END", key_w, static_cast<DWORD>(std::size(key_w)), ini_path.c_str());
    char key_utf8[64] = {};
    WideCharToMultiByte(CP_UTF8, 0, key_w, -1, key_utf8, static_cast<int>(sizeof(key_utf8) - 1), nullptr, nullptr);

    std::string key_label;
    const int vk = parse_vk_name(key_utf8, key_label);

    g_enabled.store(enabled, std::memory_order_relaxed);
    g_override_script_locks.store(override_locks, std::memory_order_relaxed);
    g_debug_log.store(debug_log, std::memory_order_relaxed);
    g_toggle_vk.store(vk, std::memory_order_relaxed);

    log_line(VISE_LOG_INFO, true,
             "config: Enabled=%d OverrideScriptLocks=%d DebugLog=%d ToggleKey=%s (vk=0x%02X)",
             enabled ? 1 : 0, override_locks ? 1 : 0, debug_log ? 1 : 0, key_label.c_str(), vk);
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

bool safe_is_a(const void* obj, uint32_t class_hash)
{
    const auto obj_addr = reinterpret_cast<uint64_t>(obj);
    if (!is_readable_range(obj_addr, sizeof(void*)))
        return false;
    const auto* vtable = *reinterpret_cast<const void* const*>(obj);
    const auto vt_addr = reinterpret_cast<uint64_t>(vtable);
    if (!is_readable_range(vt_addr, 2 * sizeof(void*)))
        return false;
    const auto fn = reinterpret_cast<IsAFn>(reinterpret_cast<const void* const*>(vtable)[1]);
    if (!fn)
        return false;
    return fn(obj, class_hash) != 0;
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

void poll_toggle_hotkey()
{
    const int vk = g_toggle_vk.load(std::memory_order_relaxed);
    if (vk <= 0)
        return;
    const uint64_t now = GetTickCount64();
    if (now - g_last_key_poll_ms < 32u)
        return;
    g_last_key_poll_ms = now;

    const bool down = is_game_foreground() && ((GetAsyncKeyState(vk) & 0x8000) != 0);
    if (down && !g_toggle_was_down) {
        const bool next = !g_enabled.load(std::memory_order_relaxed);
        g_enabled.store(next, std::memory_order_relaxed);
        log_line(VISE_LOG_INFO, true, "live toggle -> %s", next ? "ENABLED" : "DISABLED");
    }
    g_toggle_was_down = down;
}

// ---- camPhotoModeDirector::UpdateState detour -------------------------------------------------

void __fastcall detour_update_state(void* dir)
{
    if (!g_orig_update_state)
        return;

    g_orig_update_state(dir);

    poll_toggle_hotkey();

    if (!dir || g_image_base == 0)
        return;

    auto* d = static_cast<uint8_t*>(dir);
    const uint8_t photo_flags = *reinterpret_cast<const uint8_t*>(g_image_base + kRvaPhotoModeFlags);
    const uint8_t flags434    = d[kOffDirectorStateFlags];

    // Reset per-entry latch whenever Photo Mode pause is no longer active.
    if ((photo_flags & 0x20u) == 0 || (flags434 & 0x02u) == 0) {
        g_unlocked_this_entry    = false;
        g_logged_cam_this_entry  = false;
        g_logged_disabled_notice = false;
        return;
    }

    // Never override fixed-preview UI screens (screenHash == 0xA6D965B7).
    if ((photo_flags & 0x10u) != 0)
        return;

    const void* active_cam = *reinterpret_cast<void* const*>(d + kOffDirectorActiveCam);
    const void* active_dir = *reinterpret_cast<void* const*>(g_image_base + kRvaActiveDirectorPtr);

    // Once EnsureCamera has instantiated the Photo Mode camera after our unlock, log class verification once.
    if (g_unlocked_this_entry && !g_logged_cam_this_entry && active_cam != nullptr) {
        g_logged_cam_this_entry = true;
        const bool is_full  = safe_is_a(active_cam, kHashFullPhotoCam);
        const bool is_fixed = safe_is_a(active_cam, kHashFixedPhotoCam);
        const auto* cam_pos = reinterpret_cast<const float*>(d + kOffDirectorCamPos);
        log_line(VISE_LOG_INFO, g_debug_log.load(std::memory_order_relaxed),
                 "cutscene photo cam instantiated: ptr=0x%p full_0x12FB39D9=%d fixed_0x7FCBDB51=%d pos=(%.2f, %.2f, %.2f)",
                 active_cam, is_full ? 1 : 0, is_fixed ? 1 : 0,
                 cam_pos[0], cam_pos[1], cam_pos[2]);
    }

    // Once camPhotoModeDirector is the active rendered director, UpdateState early-returns and
    // preserves the latched capability bits — nothing further to touch.
    if (active_dir == dir)
        return;

    // Only intervene for Cutscene (0x80), Script (0x40), or Cinematic (0x20) pre-entry directors.
    // Free-roam Gameplay (0x10) passes through 100% untouched.
    if ((flags434 & 0xE0u) == 0)
        return;

    if (!g_enabled.load(std::memory_order_relaxed)) {
        if (!g_logged_disabled_notice && g_debug_log.load(std::memory_order_relaxed)) {
            g_logged_disabled_notice = true;
            log_line(VISE_LOG_DEBUG, false,
                     "cutscene photo entry passed through untouched (Enabled=0, flags434=0x%02X)",
                     flags434);
        }
        return;
    }

    const uint8_t old435 = d[kOffDirectorCapFlags];
    const uint8_t old436 = d[kOffDirectorLockFlags];
    auto* ref1 = reinterpret_cast<int32_t*>(d + kOffDirectorRestrictRef1);
    auto* ref2 = reinterpret_cast<int32_t*>(d + kOffDirectorRestrictRef2);
    const int32_t old_ref1 = *ref1;
    const int32_t old_ref2 = *ref2;

    // Flip pre-entry capability bits so EnsureCamera instantiates 0x12FB39D9 (full free/orbit cam)
    // and UI predicate 0x04614100 keeps camera movement/zoom controls unlocked.
    const uint8_t new436 = static_cast<uint8_t>(old436 & ~0x03u);
    const uint8_t new435 = static_cast<uint8_t>((old435 & ~0x82u) | 0x44u);
    d[kOffDirectorLockFlags] = new436;
    d[kOffDirectorCapFlags]  = new435;

    if (g_override_script_locks.load(std::memory_order_relaxed)) {
        *ref1 = 0;
        *ref2 = 0;
    }

    if (!g_unlocked_this_entry) {
        g_unlocked_this_entry = true;
        ++g_unlock_count;
        log_line(VISE_LOG_INFO, g_debug_log.load(std::memory_order_relaxed),
                 "unlocked photo mode #%llu: dirFlags=0x%02X cap=0x%02X->0x%02X lock=0x%02X->0x%02X refs=(%d,%d)->(%d,%d)",
                 static_cast<unsigned long long>(g_unlock_count),
                 flags434, old435, new435, old436, new436,
                 old_ref1, old_ref2, *ref1, *ref2);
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
    open_log_file(dir + L"CutscenePhotoCam.log");
    log_line(VISE_LOG_INFO, true, "v%s init (VISE ABI %u.%u)",
             kPluginVersion,
             static_cast<unsigned>(host->abi_major),
             static_cast<unsigned>(host->abi_minor));

    load_config(dir + L"CutscenePhotoCam.ini");

    if (!api.has_hooks()) {
        log_line(VISE_LOG_WARN, true, "host lacks 'hooks' capability — staying inert");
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

    // Verify all binary signatures before installing any hook (fail-closed on any mismatch).
    const bool sigs_ok =
        verify_signature("camPhotoModeDirector::UpdateState", kRvaUpdateState, kSigUpdateState) &&
        verify_signature("camPhotoModeDirector::Update", kRvaUpdate, kSigUpdateCallSite) &&
        verify_signature("camPhotoModeDirector::EnsureCamera", kRvaEnsureCamera, kSigEnsureCamera) &&
        verify_signature("GetPhotoModeDirector", kRvaGetPhotoModeDirector, kSigGetPhotoModeDirector) &&
        verify_signature("GetActiveDirector", kRvaGetActiveDirector, kSigGetActiveDirector) &&
        verify_signature("IsPhotoPauseActive", kRvaIsPhotoPauseActive, kSigIsPhotoPauseActive);
    if (!sigs_ok) {
        g_image_base = 0;
        g_image_size = 0;
        return VISE_OK;
    }

    // Verify global data RVAs are within image bounds and readable.
    if (!is_readable_range(g_image_base + kRvaPhotoModeDirectorPtr, sizeof(void*)) ||
        !is_readable_range(g_image_base + kRvaActiveDirectorPtr, sizeof(void*)) ||
        !is_readable_range(g_image_base + kRvaPhotoModeFlags, sizeof(uint8_t))) {
        log_line(VISE_LOG_WARN, true, "global camera data RVAs unreadable — staying inert");
        g_image_base = 0;
        g_image_size = 0;
        return VISE_OK;
    }

    const auto hook_status = api.register_hook<void(__fastcall)(void*)>(
        kRvaUpdateState,
        &detour_update_state,
        &g_orig_update_state,
        &g_hook_handle,
        std::span<const uint8_t>(kSigUpdateState));
    if (hook_status != VISE_OK) {
        log_line(VISE_LOG_WARN, true,
                 "register_hook(0x%llX) failed (%s) — staying inert",
                 kRvaUpdateState, vise_status_name(hook_status));
        g_image_base = 0;
        g_image_size = 0;
        return VISE_OK;
    }

    log_line(VISE_LOG_INFO, true,
             "hooked camPhotoModeDirector::UpdateState @ RVA 0x%08llX (base=0x%llX, handle=%u, zero DX12 hooks)",
             kRvaUpdateState, g_image_base, g_hook_handle.id);
    return VISE_OK;
}

VISE_PLUGIN_SHUTDOWN(const vise_host_api_v1* host)
{
    if (g_host.get() != host)
        return;

    if (vise_handle_valid(g_hook_handle)) {
        const auto st = g_host.unregister_hook(g_hook_handle);
        log_line(VISE_LOG_INFO, true,
                 "shutdown: unregister_hook(%u) -> %s (total_unlocks=%llu)",
                 g_hook_handle.id, vise_status_name(st),
                 static_cast<unsigned long long>(g_unlock_count));
        g_hook_handle = {};
    } else {
        log_line(VISE_LOG_INFO, true, "shutdown: inert (no active hook)");
    }

    g_orig_update_state = nullptr;
    g_image_base        = 0;
    g_image_size        = 0;
    g_host              = vise::Host(nullptr);
    close_log_file();
}
