// SleepRestBridge.cpp — First-party VISE ABI 1.6+ plugin for GTA VI 1.0.2.1.
//
// Bridges motel_sleep.luau (and any other sleep/rest script) directly into GTA VI's
// true upstream Story Vitals Service inside the RAGE Script VM so sleeping at any
// motel, hotel, inn, safehouse, bed, couch, camper, or car nap genuinely resets the
// underlying upstream Tiredness / Sleep state (Fitness App, stamina regen debuff,
// gym/workout modifiers, tiredness vignette, rest timer) for BOTH Jason and Lucia,
// and optionally grants the genuine vanilla Well-Rested buff (0x42DDA765).
//
// Binary-verified 1.0.2.1 hook (1 VISE ABI 1.6+ hook, zero DX12 hooks, zero overlay):
//   - scrVm::DispatchMethod (RVA 0x03DE1F10)
//   - Helpers: ScriptHeapEnter (0x00644B10), ScriptHeapLeave (0x00644920),
//              GetUiFeedMgr (0x01390610), IsMsgAllowed (0x0225C3B0)
//
// Coexistence: Motels.asi and rvcamp.asi only hook 0x03DE1F10 lazily inside rooms/campers
// and explicitly accept an existing 0xE9 jump at 0x03DE1F10, chaining cleanly.
//
// Satisfies all 7 Hard Robustness Rules: zero hot-path VirtualQuery (SEH POD reads only),
// bounded snprintf, Tequila Native SizeOfImage tolerance, atomic quiesced shutdown,
// _wfsopen(_SH_DENYNO) live-readable log, 100% save-safe, DebugLog=0 default.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <vise.hpp>

#include "SleepRestPolicy.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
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

using namespace sleep_rest_bridge;

constexpr const char* kPluginName    = "SleepRestBridge";
constexpr const char* kPluginVersion = "1.3.0";
constexpr const char* kPluginAuthor  = "gta6-mods";

// Verified GTA VI 1.0.2.1 (game_scarlett_master.exe) PE identity + Tequila Native tolerance.
constexpr uint32_t kExpectedCoffTimestamp = 0x6AF783D4u;
constexpr uint64_t kExpectedImageSize     = 184995840ull; // 0x0B06D000
constexpr uint64_t kMaxExpectedImageSize  = kExpectedImageSize + (16ull << 20);

// Verified 1.0.2.1 RVAs.
constexpr uint64_t kRvaDispatchMethod  = 0x03DE1F10ull;
constexpr uint64_t kRvaScriptHeapEnter = 0x00644B10ull;
constexpr uint64_t kRvaScriptHeapLeave = 0x00644920ull;
constexpr uint64_t kRvaGetUiFeedMgr    = 0x01390610ull;
constexpr uint64_t kRvaIsMsgAllowed    = 0x0225C3B0ull;

// Verified byte prologues against game_scarlett_master.exe (1.0.2.1).
constexpr std::array<uint8_t, 20> kSigDispatchMethod = {
    0x41, 0x57, 0x41, 0x56, 0x41, 0x54, 0x56, 0x57,
    0x55, 0x53, 0x48, 0x83, 0xEC, 0x30, 0x48, 0x8B,
    0x41, 0x08, 0x48, 0x89
};
constexpr std::array<uint8_t, 8> kSigScriptHeapEnter = {
    0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54
};
constexpr std::array<uint8_t, 8> kSigScriptHeapLeave = {
    0x41, 0x57, 0x41, 0x56, 0x41, 0x54, 0x56, 0x57
};
constexpr std::array<uint8_t, 8> kSigGetUiFeedMgr = {
    0x48, 0x8B, 0x05, 0x99, 0x43, 0xA9, 0x08, 0xC3
};
constexpr std::array<uint8_t, 8> kSigIsMsgAllowed = {
    0x41, 0x57, 0x41, 0x56, 0x56, 0x57, 0x53, 0x48
};

// Verified Story VM & Vitals Service structure constants (1.0.2.1).
constexpr uint32_t kStoryProgMagic         = 0x5B5EEFFEu;
constexpr uint32_t kStoryModuleId          = 0x08D17348u;
constexpr uint32_t kStoryModuleCodeSize    = 0x009D2547u;
constexpr uint64_t kStoryTypesAnchorOff    = 0x000EDF88ull;
constexpr uint64_t kStoryTypesAnchorSig    = 0x3EDA3A7ABD0045D0ull;
constexpr uint64_t kStoryCtxVtOff          = 0x000EDF78ull;
constexpr uint64_t kStoryCtxGlobalsOff     = 0x00005540ull;
constexpr uint64_t kEffectsSvcVtOff        = 0x0012AD40ull;
constexpr uint64_t kEffectsSvcVtSigOff     = 0x0012AD50ull;
constexpr uint64_t kEffectsSvcVtSig        = 0x4F1206A70DBBADB2ull;

constexpr uint32_t kVitalsModuleId         = 0x17CA1D94u;
constexpr uint32_t kVitalsModuleCodeSize   = 0x002EDE2Du;
constexpr uint64_t kVitalsSvcVtOff         = 0x0000AEC8ull;
constexpr uint64_t kVitalsSvcVtSig         = 0x0CCF44FFE8C88442ull;
constexpr uint64_t kVitalsMapVtOff         = 0x0006F548ull;
constexpr uint32_t kVitalsMapEntryStride   = 0x18u;

constexpr uint32_t kMsgKindWakeBuff        = 0x0Bu;
constexpr uint32_t kMsgHashWakeBuff        = 0xBC0DEBB4u;

// Verified 1.0.2.1 native hashes for tick-thread safety gating & Pause Menu close.
constexpr uint64_t kNatIsLoadingScreenActive    = 0x6F9A64F38E2B40A7ull; // ()->b
constexpr uint64_t kNatIsPlayerSwitchInProgress = 0xAD6886E212DF34E0ull; // ()->b
constexpr uint64_t kNatGetPauseStateFlags       = 0x720E1FEEB8C2F549ull; // ()->i32 (>0 while paused)
constexpr uint64_t kNatCloseAllUiApps           = 0xDCF3A5ED52848F08ull; // ()->void

constexpr uint64_t kPauseCloseRetryMs           = 800ull;
constexpr uint64_t kPauseCloseTimeoutMs         = 3000ull;

struct MethodDesc {
    uint32_t pc;
    uint32_t pad;
    void*    module;
};

using DispatchMethodFn  = uint64_t(__fastcall*)(void* ctx, MethodDesc* desc, uint32_t argc, uint64_t* args, uint64_t* ret, uint32_t retc);
using ScriptHeapEnterFn = void(__fastcall*)(void* state64, uint32_t mode);
using ScriptHeapLeaveFn = void(__fastcall*)(void* state64);
using GetUiFeedMgrFn    = void*(__fastcall*)();
using IsMsgAllowedFn    = uint8_t(__fastcall*)(void* mgr, uint32_t kind, uint32_t hash);

enum WorkBits : uint32_t {
    kWorkNone            = 0u,
    kWorkApplyRest       = 1u << 0u,
    kWorkSyncPartnerOnly = 1u << 1u,
    kWorkApplyBuff       = 1u << 2u,
    kWorkQueryStatus     = 1u << 3u,
    kWorkVerifyRest      = 1u << 4u,
};

vise::Host    g_host{};
vise_handle_t g_hook_dispatch{};
vise_handle_t g_tick_handle{};
vise_handle_t g_ev_apply_rest{};
vise_handle_t g_ev_apply_buff{};
vise_handle_t g_ev_query{};
vise_handle_t g_ev_pause_entry{};
vise_handle_t g_pause_entry{};

DispatchMethodFn  g_orig_dispatch   = nullptr;
ScriptHeapEnterFn g_fn_heap_enter   = nullptr;
ScriptHeapLeaveFn g_fn_heap_leave   = nullptr;
GetUiFeedMgrFn    g_fn_get_feed_mgr = nullptr;
IsMsgAllowedFn    g_fn_is_msg_ok    = nullptr;

uint64_t g_image_base = 0u;
uint64_t g_image_size = 0u;

struct RuntimeConfig {
    std::atomic<bool> enabled{true};
    std::atomic<bool> debug_log{false};
};

RuntimeConfig g_cfg{};

std::atomic<bool>     g_shutting_down{false};
std::atomic<uint32_t> g_hook_in_flight{0u};
std::atomic<uint32_t> g_tick_in_flight{0u};
std::atomic<uint32_t> g_pending_mask{kWorkNone};

// Request state guarded by g_req_mutex (only acquired when a sleep/query event arrives or completes — never on hot path!).
std::mutex         g_req_mutex;
RestRequestPayload g_pending_rest{};
uint64_t           g_rest_req_ms = 0u;

uint32_t           g_buff_expected_char = 0u;
uint64_t           g_buff_req_ms        = 0u;
char               g_buff_source[48]    = "motel_sleep";
bool               g_buff_wait_logged   = false;

uint64_t           g_query_req_ms = 0u;

// Deferred ~1.5s post-rest verification snapshot (proves real Vitals Service tired 1->0 transition).
struct PendingVerifyState {
    uint64_t scheduled_ms        = 0u;
    uint64_t due_ms              = 0u;
    uint64_t expire_ms           = 0u;
    uint32_t active_char         = 0u;
    bool     active_tired_before = false;
    uint32_t other_char          = 0u;
    bool     other_tired_before  = false;
    bool     partner_synced      = false;
    char     source[48]          = "motel_sleep";
};

PendingVerifyState    g_verify_pending{};
std::atomic<bool>     g_verify_armed{false};
std::atomic<uint64_t> g_verify_due_ms{0u};

// Outbound events emitted on the script tick thread.
std::mutex  g_out_mutex;
bool        g_has_out_result = false;
std::string g_out_result_json;
bool        g_has_out_status = false;
std::string g_out_status_json;

// Dynamic native Pause Menu entry state (for Car Nap / Camper Bed; zero hotkeys/hints in freeroam).
std::mutex               g_pause_mutex;
PauseEntryRequestPayload g_pause_desired{};
bool                     g_pause_dirty = false;
bool                     g_pause_inactive_tracking = false;
uint64_t                 g_pause_inactive_accum_ms = 0u;
uint64_t                 g_pause_inactive_last_ms  = 0u;
std::string              g_pause_registered_label;
std::string              g_pause_registered_mode;
std::atomic<bool>        g_pause_entry_live{false};
std::atomic<bool>        g_pause_leave_pending{false};
std::atomic<uint64_t>    g_pause_leave_start_ms{0u};
std::atomic<int>         g_pause_leave_close_calls{0};
std::atomic<uint64_t>    g_pause_selects{0u};

// Diagnostics & 300s periodic summary counters.
std::atomic<uint64_t> g_rests_applied{0u};
std::atomic<uint64_t> g_partners_synced{0u};
std::atomic<uint64_t> g_buffs_applied{0u};
std::atomic<uint64_t> g_queries_served{0u};
std::atomic<uint64_t> g_failures{0u};

uint64_t g_last_tick_ms      = 0u;
uint64_t g_last_summary_ms   = 0u;
uint64_t g_last_sum_rests    = 0u;
uint64_t g_last_sum_partners = 0u;
uint64_t g_last_sum_buffs    = 0u;
uint64_t g_last_sum_fails    = 0u;

thread_local uint32_t t_reentrant_depth = 0u;

std::mutex g_log_mutex;
FILE*      g_log_file = nullptr;

struct ActiveHookScope {
    ActiveHookScope() noexcept  { g_hook_in_flight.fetch_add(1u, std::memory_order_acq_rel); }
    ~ActiveHookScope() noexcept { g_hook_in_flight.fetch_sub(1u, std::memory_order_release); }
};

struct ActiveTickScope {
    ActiveTickScope() noexcept  { g_tick_in_flight.fetch_add(1u, std::memory_order_acq_rel); }
    ~ActiveTickScope() noexcept { g_tick_in_flight.fetch_sub(1u, std::memory_order_release); }
};

// ---- Logging & INI helpers --------------------------------------------------------------------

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
        std::string prefixed = "[SleepRestBridge] ";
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

void load_config(const std::wstring& ini_path)
{
    FILE* f = _wfsopen(ini_path.c_str(), L"r", _SH_DENYNO);
    if (!f) {
        log_line(VISE_LOG_INFO, false, "SleepRestBridge.ini not found — using defaults (Enabled=1 DebugLog=0)");
        return;
    }
    char line[512] = {};
    while (std::fgets(line, static_cast<int>(sizeof(line)), f)) {
        std::string_view sv(line);
        const size_t comment = sv.find_first_of(";#");
        if (comment != std::string_view::npos) sv = sv.substr(0u, comment);
        const std::string trimmed = trim_ascii(sv);
        if (trimmed.empty() || trimmed.front() == '[') continue;
        const size_t eq = trimmed.find('=');
        if (eq == std::string::npos) continue;
        const std::string key = to_upper_ascii(trim_ascii(std::string_view(trimmed).substr(0u, eq)));
        const std::string val = trim_ascii(std::string_view(trimmed).substr(eq + 1u));
        if (key == "ENABLED") {
            g_cfg.enabled.store(parse_bool(val, true), std::memory_order_relaxed);
        } else if (key == "DEBUGLOG") {
            g_cfg.debug_log.store(parse_bool(val, false), std::memory_order_relaxed);
        }
    }
    std::fclose(f);
    log_line(VISE_LOG_INFO, false, "config loaded (Enabled=%d DebugLog=%d)",
             g_cfg.enabled.load() ? 1 : 0,
             g_cfg.debug_log.load() ? 1 : 0);
}

// ---- Init-only memory verification (STRICTLY VISE_PLUGIN_ENTRY ONLY — zero runtime VirtualQuery!)

bool is_readable_range(uint64_t addr, size_t size) noexcept
{
    if (addr < 0x10000ull || size == 0u || addr + size < addr) return false;
    uint64_t cur = addr;
    const uint64_t end = addr + size;
    while (cur < end) {
        MEMORY_BASIC_INFORMATION mbi{};
        if (VirtualQuery(reinterpret_cast<LPCVOID>(cur), &mbi, sizeof(mbi)) == 0) {
            return false;
        }
        if (mbi.State != MEM_COMMIT) return false;
        const DWORD prot = mbi.Protect & 0xFFu;
        const bool readable =
            (prot == PAGE_READONLY) || (prot == PAGE_READWRITE) || (prot == PAGE_WRITECOPY) ||
            (prot == PAGE_EXECUTE_READ) || (prot == PAGE_EXECUTE_READWRITE) || (prot == PAGE_EXECUTE_WRITECOPY);
        if (!readable || (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) != 0u) return false;
        const uint64_t region_end = reinterpret_cast<uint64_t>(mbi.BaseAddress) + mbi.RegionSize;
        if (region_end <= cur) return false;
        cur = region_end;
    }
    return true;
}

template <size_t N>
bool verify_signature(const char* name, uint64_t rva, const std::array<uint8_t, N>& expected)
{
    if (rva + N > g_image_size) {
        log_line(VISE_LOG_WARN, true, "%s RVA 0x%llX exceeds image size", name, static_cast<unsigned long long>(rva));
        return false;
    }
    const uint64_t addr = g_image_base + rva;
    if (!is_readable_range(addr, N)) {
        log_line(VISE_LOG_WARN, true, "%s at 0x%llX unreadable", name, static_cast<unsigned long long>(rva));
        return false;
    }
    const auto* bytes = reinterpret_cast<const uint8_t*>(addr);
    if (std::memcmp(bytes, expected.data(), N) != 0) {
        log_line(VISE_LOG_WARN, true, "%s prologue mismatch at 0x%llX (got %02X %02X %02X %02X)",
                 name, static_cast<unsigned long long>(rva), bytes[0], bytes[1], bytes[2], bytes[3]);
        return false;
    }
    return true;
}

bool verify_dispatch_method_prologue(bool& out_is_detoured)
{
    out_is_detoured = false;
    if (kRvaDispatchMethod + kSigDispatchMethod.size() > g_image_size) {
        log_line(VISE_LOG_WARN, true, "scrVm::DispatchMethod RVA 0x%llX exceeds image size",
                 static_cast<unsigned long long>(kRvaDispatchMethod));
        return false;
    }
    const uint64_t addr = g_image_base + kRvaDispatchMethod;
    if (!is_readable_range(addr, kSigDispatchMethod.size())) {
        log_line(VISE_LOG_WARN, true, "scrVm::DispatchMethod at 0x%llX unreadable",
                 static_cast<unsigned long long>(kRvaDispatchMethod));
        return false;
    }
    const auto* bytes = reinterpret_cast<const uint8_t*>(addr);
    if (!is_supported_dispatch_prologue(
            bytes, kSigDispatchMethod.size(),
            kSigDispatchMethod.data(), kSigDispatchMethod.size(),
            out_is_detoured)) {
        log_line(VISE_LOG_WARN, true,
                 "scrVm::DispatchMethod prologue mismatch at 0x%llX (got %02X %02X %02X %02X)",
                 static_cast<unsigned long long>(kRvaDispatchMethod),
                 bytes[0], bytes[1], bytes[2], bytes[3]);
        return false;
    }
    if (out_is_detoured) {
        log_line(VISE_LOG_INFO, true,
                 "scrVm::DispatchMethod (0x%llX) already detoured (%02X %02X) — chaining cleanly",
                 static_cast<unsigned long long>(kRvaDispatchMethod),
                 bytes[0], bytes[1]);
    }
    return true;
}

inline bool is_canonical_user_addr(uint64_t addr) noexcept
{
    return addr >= 0x10000ull && addr <= 0x00007FFFFFFFFFFFull;
}

bool try_read_u8(uint64_t addr, uint8_t& out) noexcept
{
    if (!is_canonical_user_addr(addr)) return false;
    __try {
        out = *reinterpret_cast<const uint8_t*>(addr);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool try_read_u32(uint64_t addr, uint32_t& out) noexcept
{
    if (!is_canonical_user_addr(addr)) return false;
    __try {
        out = *reinterpret_cast<const uint32_t*>(addr);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool try_read_u64(uint64_t addr, uint64_t& out) noexcept
{
    if (!is_canonical_user_addr(addr)) return false;
    __try {
        out = *reinterpret_cast<const uint64_t*>(addr);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool try_write_u8(uint64_t addr, uint8_t val) noexcept
{
    if (!is_canonical_user_addr(addr)) return false;
    __try {
        *reinterpret_cast<uint8_t*>(addr) = val;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool try_write_u32(uint64_t addr, uint32_t val) noexcept
{
    if (!is_canonical_user_addr(addr)) return false;
    __try {
        *reinterpret_cast<uint32_t*>(addr) = val;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// ---- Safe Script VM invocation helper (with ScriptHeapEnter/Leave + ctx+0x10 guard) ------------

bool invoke_vm_method_seh(
    void*       ctx,
    void*       module_ptr,
    uint32_t    pc,
    uint64_t*   args,
    uint32_t    argc,
    uint64_t*   ret,
    uint32_t    retc,
    uint32_t&   out_exc_code) noexcept
{
    out_exc_code = 0u;
    if (!ctx || !module_ptr || !g_orig_dispatch || !g_fn_heap_enter || !g_fn_heap_leave) {
        return false;
    }

    auto* const in_dispatch_ptr = reinterpret_cast<uint8_t*>(ctx) + 0x10;
    uint8_t saved_in_dispatch = 0u;
    if (!try_read_u8(reinterpret_cast<uint64_t>(in_dispatch_ptr), saved_in_dispatch)) {
        return false;
    }

    alignas(16) uint8_t heap_state[0x40] = {};
    MethodDesc desc{ pc, 0u, module_ptr };
    bool heap_entered = false;
    bool ok = false;

    __try {
        g_fn_heap_enter(heap_state, 2u);
        heap_entered = true;
        *in_dispatch_ptr = 1u;
        (void)g_orig_dispatch(ctx, &desc, argc, args, ret, retc);
        *in_dispatch_ptr = saved_in_dispatch;
        ok = true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        out_exc_code = GetExceptionCode();
        (void)try_write_u8(reinterpret_cast<uint64_t>(in_dispatch_ptr), saved_in_dispatch);
        ok = false;
    }

    if (heap_entered) {
        __try {
            g_fn_heap_leave(heap_state);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            if (out_exc_code == 0u) out_exc_code = GetExceptionCode();
            ok = false;
        }
    }
    return ok;
}

int32_t try_check_msg_allowed_seh() noexcept
{
    if (!g_fn_get_feed_mgr || !g_fn_is_msg_ok) return -1;
    __try {
        void* const mgr = g_fn_get_feed_mgr();
        if (!is_canonical_user_addr(reinterpret_cast<uint64_t>(mgr))) return -1;
        return g_fn_is_msg_ok(mgr, kMsgKindWakeBuff, kMsgHashWakeBuff) != 0u ? 1 : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}

// ---- Story VM & Vitals Service resolution (100% SEH, zero VirtualQuery) -----------------------

struct ResolvedStoryVm {
    uint64_t story_mod    = 0u;
    uint64_t story_types  = 0u;
    uint64_t story_code   = 0u;
    uint64_t story_ctx    = 0u;
    uint64_t vitals_svc   = 0u;
    uint64_t vitals_mod   = 0u;
    uint64_t vitals_types = 0u;
    uint64_t vitals_code  = 0u;
};

bool resolve_story_vm(void* ctx_ptr, ResolvedStoryVm& out) noexcept
{
    const uint64_t ctx = reinterpret_cast<uint64_t>(ctx_ptr);
    if (!is_canonical_user_addr(ctx)) return false;

    uint64_t thread_ptr = 0u;
    uint64_t globals_base = 0u;
    uint64_t prog = 0u;
    if (!try_read_u64(ctx + 0x08u, thread_ptr) || !is_canonical_user_addr(thread_ptr)) return false;
    if (!try_read_u64(ctx + 0x18u, globals_base) || !is_canonical_user_addr(globals_base)) return false;
    if (!try_read_u64(ctx + 0x20u, prog) || !is_canonical_user_addr(prog)) return false;

    uint32_t prog_magic = 0u;
    if (!try_read_u32(prog + 0x10u, prog_magic) || prog_magic != kStoryProgMagic) return false;

    uint32_t mod_count = 0u;
    uint64_t mod_table = 0u;
    if (!try_read_u32(prog + 0x144u, mod_count) || mod_count == 0u || mod_count > 0x100u) return false;
    if (!try_read_u64(prog + 0x148u, mod_table) || !is_canonical_user_addr(mod_table)) return false;

    uint64_t story_mod = 0u;
    uint32_t globals_off = 0u;
    for (uint32_t i = 0u; i < mod_count; ++i) {
        const uint64_t entry = mod_table + static_cast<uint64_t>(i) * 0x18ull;
        uint32_t mid = 0u;
        if (!try_read_u32(entry + 0x08u, mid)) return false;
        if (mid == kStoryModuleId) {
            if (!try_read_u64(entry + 0x00u, story_mod)) return false;
            if (!try_read_u32(entry + 0x0Cu, globals_off)) return false;
            break;
        }
    }
    if (!is_canonical_user_addr(story_mod) || globals_off > 0x1000000u) return false;

    uint32_t story_mod_id = 0u;
    uint64_t story_types = 0u;
    uint64_t story_code = 0u;
    if (!try_read_u32(story_mod + 0x10u, story_mod_id) || story_mod_id != kStoryModuleId) return false;
    if (!try_read_u64(story_mod + 0x30u, story_types) || !is_canonical_user_addr(story_types)) return false;
    if (!try_read_u64(story_mod + 0xE8u, story_code) || !is_canonical_user_addr(story_code)) return false;

    uint64_t anchor_sig = 0u;
    if (!try_read_u64(story_types + kStoryTypesAnchorOff, anchor_sig) || anchor_sig != kStoryTypesAnchorSig) {
        return false;
    }

    uint64_t story_ctx = 0u;
    if (!try_read_u64(globals_base + globals_off + kStoryCtxGlobalsOff, story_ctx) ||
        !is_canonical_user_addr(story_ctx)) {
        return false;
    }
    uint64_t ctx_vt_holder = 0u;
    uint64_t ctx_vt = 0u;
    if (!try_read_u64(story_ctx + 0x88u, ctx_vt_holder) || !is_canonical_user_addr(ctx_vt_holder)) return false;
    if (!try_read_u64(ctx_vt_holder, ctx_vt) || ctx_vt != story_types + kStoryCtxVtOff) return false;

    // Resolve Vitals Service at story_ctx + 0xF8.
    uint64_t vitals_svc = 0u;
    uint64_t vitals_vt = 0u;
    uint64_t vitals_mod = 0u;
    uint64_t vitals_types = 0u;
    uint64_t vitals_code = 0u;
    uint32_t vitals_mod_id = 0u;
    uint32_t vitals_code_sz = 0u;
    uint64_t vitals_vt_sig = 0u;

    if (!try_read_u64(story_ctx + 0xF8u, vitals_svc) || !is_canonical_user_addr(vitals_svc)) return false;
    if (!try_read_u64(vitals_svc, vitals_vt) || !is_canonical_user_addr(vitals_vt)) return false;
    if (!try_read_u64(vitals_vt + 0x50u, vitals_mod) || !is_canonical_user_addr(vitals_mod)) return false;
    if (!try_read_u32(vitals_mod + 0x10u, vitals_mod_id) || vitals_mod_id != kVitalsModuleId) return false;
    if (!try_read_u32(vitals_mod + 0xF8u, vitals_code_sz) || vitals_code_sz != kVitalsModuleCodeSize) return false;
    if (!try_read_u64(vitals_mod + 0x30u, vitals_types) || !is_canonical_user_addr(vitals_types)) return false;
    if (!try_read_u64(vitals_mod + 0xE8u, vitals_code) || !is_canonical_user_addr(vitals_code)) return false;
    if (vitals_vt != vitals_types + kVitalsSvcVtOff) return false;
    if (!try_read_u64(vitals_vt + 0x10u, vitals_vt_sig) || vitals_vt_sig != kVitalsSvcVtSig) return false;

    out.story_mod    = story_mod;
    out.story_types  = story_types;
    out.story_code   = story_code;
    out.story_ctx    = story_ctx;
    out.vitals_svc   = vitals_svc;
    out.vitals_mod   = vitals_mod;
    out.vitals_types = vitals_types;
    out.vitals_code  = vitals_code;
    return true;
}

bool read_validated_lead_record(
    uint64_t               rec_addr,
    uint64_t               vitals_types,
    const LeadVitalsSpec*& out_spec) noexcept
{
    out_spec = nullptr;
    if (!is_canonical_user_addr(rec_addr)) return false;

    uint64_t rec_vt = 0u;
    if (!try_read_u64(rec_addr, rec_vt)) return false;
    const LeadVitalsSpec* spec = find_lead_by_vtable(rec_vt, vitals_types);
    if (!spec) return false;

    uint64_t vt_sig = 0u;
    if (!try_read_u64(rec_vt + 0x10u, vt_sig) || vt_sig != spec->vt_sig) return false;

    uint64_t char_box = 0u;
    uint32_t char_hash = 0u;
    if (!try_read_u64(rec_addr + 0x50u, char_box) || !is_canonical_user_addr(char_box)) return false;
    if (!try_read_u32(char_box + 0x08u, char_hash) || char_hash != spec->char_hash) return false;

    out_spec = spec;
    return true;
}

bool find_other_lead_record(
    const ResolvedStoryVm& vm,
    uint32_t               target_char_hash,
    uint64_t&              out_rec,
    const LeadVitalsSpec*& out_spec) noexcept
{
    out_rec = 0u;
    out_spec = nullptr;

    uint64_t map_ptr = 0u;
    if (!try_read_u64(vm.vitals_svc + 0x40u, map_ptr) || !is_canonical_user_addr(map_ptr)) return false;

    uint64_t map_vt = 0u;
    if (!try_read_u64(map_ptr, map_vt) || map_vt != vm.vitals_types + kVitalsMapVtOff) return false;

    uint64_t arr_ptr = 0u;
    uint32_t count = 0u;
    if (!try_read_u64(map_ptr + 0x10u, arr_ptr) || !is_canonical_user_addr(arr_ptr)) return false;
    if (!try_read_u32(map_ptr + 0x18u, count) || count == 0u || count > 8u) return false;

    uint32_t elem_stride = 0u;
    if (!try_read_u32(arr_ptr + 0x10u, elem_stride) || elem_stride != kVitalsMapEntryStride) return false;

    const uint64_t entries = arr_ptr + 0x30u;
    for (uint32_t i = 0u; i < count; ++i) {
        const uint64_t e = entries + static_cast<uint64_t>(i) * kVitalsMapEntryStride;
        uint32_t key = 0u;
        uint64_t rec = 0u;
        if (!try_read_u32(e + 0x00u, key) || !try_read_u64(e + 0x08u, rec)) continue;
        if (key != target_char_hash || !is_canonical_user_addr(rec)) continue;

        const LeadVitalsSpec* spec = nullptr;
        if (read_validated_lead_record(rec, vm.vitals_types, spec) && spec->char_hash == target_char_hash) {
            out_rec = rec;
            out_spec = spec;
            return true;
        }
    }
    return false;
}

// ---- Pending work execution (runs inside top-level Story VM dispatch, after orig) -------------

void queue_outbound_result(const RestResultSummary& res)
{
    char buf[512] = {};
    const size_t n = format_result_json(res, buf, sizeof(buf));
    if (n == 0u) return;
    std::lock_guard<std::mutex> lock(g_out_mutex);
    g_out_result_json.assign(buf, n);
    g_has_out_result = true;
}

void queue_outbound_status(const VitalsStatusSnapshot& snap)
{
    char buf[512] = {};
    const size_t n = format_status_json(snap, buf, sizeof(buf));
    if (n == 0u) return;
    std::lock_guard<std::mutex> lock(g_out_mutex);
    g_out_status_json.assign(buf, n);
    g_has_out_status = true;
}

void execute_query_status(const ResolvedStoryVm& vm)
{
    VitalsStatusSnapshot snap{};
    uint64_t active_rec = 0u;
    const LeadVitalsSpec* active_spec = nullptr;
    if (try_read_u64(vm.vitals_svc + 0x48u, active_rec) &&
        read_validated_lead_record(active_rec, vm.vitals_types, active_spec)) {
        uint8_t tired = 0u;
        uint8_t hungry = 0u;
        uint32_t slept = 0u;
        uint32_t ate = 0u;
        (void)try_read_u8(active_rec + 0x80u, tired);
        (void)try_read_u8(active_rec + 0x81u, hungry);
        (void)try_read_u32(active_rec + 0x78u, slept);
        (void)try_read_u32(active_rec + 0x7Cu, ate);

        snap.valid             = true;
        snap.active_char       = active_spec->char_hash;
        snap.active_tired      = (tired & 1u) != 0u;
        snap.active_hungry     = (hungry & 1u) != 0u;
        snap.active_last_slept = slept;
        snap.active_last_ate   = ate;

        if (const LeadVitalsSpec* other_expected = find_other_lead(active_spec->char_hash)) {
            uint64_t other_rec = 0u;
            const LeadVitalsSpec* other_spec = nullptr;
            if (find_other_lead_record(vm, other_expected->char_hash, other_rec, other_spec)) {
                uint8_t ot = 0u;
                uint32_t os = 0u;
                (void)try_read_u8(other_rec + 0x80u, ot);
                (void)try_read_u32(other_rec + 0x78u, os);
                snap.other_found      = true;
                snap.other_char       = other_spec->char_hash;
                snap.other_tired      = (ot & 1u) != 0u;
                snap.other_last_slept = os;
            }
        }
        g_queries_served.fetch_add(1u, std::memory_order_relaxed);
    }
    queue_outbound_status(snap);
}

void execute_rest_work(void* ctx, const ResolvedStoryVm& vm, const RestRequestPayload& req)
{
    RestResultSummary res{};
    res.partner_only = req.partner_only;
    std::memcpy(res.source, req.source, sizeof(res.source));

    uint64_t active_rec = 0u;
    const LeadVitalsSpec* active_spec = nullptr;
    if (!try_read_u64(vm.vitals_svc + 0x48u, active_rec) ||
        !read_validated_lead_record(active_rec, vm.vitals_types, active_spec)) {
        g_failures.fetch_add(1u, std::memory_order_relaxed);
        log_line(VISE_LOG_WARN, true, "rest(%s): active vitals record invalid — skipped", req.source);
        queue_outbound_result(res);
        return;
    }

    res.active_char = active_spec->char_hash;

    uint8_t tired_before = 0u;
    uint8_t hungry_before = 0u;
    uint32_t slept_before = 0u;
    uint32_t ate_before = 0u;
    (void)try_read_u8(active_rec + 0x80u, tired_before);
    (void)try_read_u8(active_rec + 0x81u, hungry_before);
    (void)try_read_u32(active_rec + 0x78u, slept_before);
    (void)try_read_u32(active_rec + 0x7Cu, ate_before);

    res.active_tired_before = (tired_before & 1u) != 0u;
    res.active_slept_before = slept_before;

    uint32_t target_slept_ts = slept_before;

    if (!req.partner_only) {
        uint64_t code_sig = 0u;
        if (!try_read_u64(vm.vitals_code + active_spec->active_sleep_pc, code_sig) ||
            code_sig != kBytecodeSigActiveSleep) {
            g_failures.fetch_add(1u, std::memory_order_relaxed);
            log_line(VISE_LOG_WARN, true, "rest(%s): active sleep bytecode mismatch at 0x%X — skipped",
                     req.source, active_spec->active_sleep_pc);
            queue_outbound_result(res);
            return;
        }

        uint64_t args[2] = { active_rec, 5ull };
        uint32_t exc_code = 0u;
        const bool call_ok = invoke_vm_method_seh(
            ctx,
            reinterpret_cast<void*>(vm.vitals_mod),
            active_spec->active_sleep_pc,
            args,
            2u,
            nullptr,
            0u,
            exc_code);

        uint8_t tired_after = 0u;
        uint32_t slept_after = 0u;
        uint32_t ate_after = 0u;
        (void)try_read_u8(active_rec + 0x80u, tired_after);
        (void)try_read_u32(active_rec + 0x78u, slept_after);
        (void)try_read_u32(active_rec + 0x7Cu, ate_after);

        res.active_tired_after = (tired_after & 1u) != 0u;
        res.active_slept_after = slept_after;
        target_slept_ts        = slept_after;

        if (!call_ok) {
            g_failures.fetch_add(1u, std::memory_order_relaxed);
            log_line(VISE_LOG_WARN, true, "rest(%s): %s active dispatch faulted (0x%08X)",
                     req.source, active_spec->name, exc_code);
            queue_outbound_result(res);
            return;
        }

        res.ok = true;
        g_rests_applied.fetch_add(1u, std::memory_order_relaxed);

        {
            std::lock_guard<std::mutex> lock(g_req_mutex);
            g_buff_expected_char = active_spec->char_hash;
        }

        log_line(VISE_LOG_INFO, true,
                 "rest(%s): %s (0x%08X) tired %u->%u hungry %u slept %u->%u ate %u->%u",
                 req.source,
                 active_spec->name,
                 active_spec->char_hash,
                 res.active_tired_before ? 1u : 0u,
                 res.active_tired_after ? 1u : 0u,
                 (hungry_before & 1u),
                 slept_before,
                 slept_after,
                 ate_before,
                 ate_after);
    } else {
        res.active_tired_after = res.active_tired_before;
        res.active_slept_after = slept_before;
        if (!should_allow_partner_only_sync(res.active_tired_before, slept_before)) {
            log_line(VISE_LOG_INFO, true,
                     "rest(%s): rejected partner_only sync — active %s is still tired=%u slept=%u",
                     req.source,
                     active_spec->name,
                     res.active_tired_before ? 1u : 0u,
                     slept_before);
            res.ok = false;
            queue_outbound_result(res);
            return;
        }
        res.ok = true;
    }

    // Sync the other protagonist's upstream Vitals record so BOTH Jason and Lucia stay rested!
    if (req.sync_partner && target_slept_ts != 0u) {
        const LeadVitalsSpec* other_expected = find_other_lead(active_spec->char_hash);
        if (other_expected) {
            uint64_t other_rec = 0u;
            const LeadVitalsSpec* other_spec = nullptr;
            if (find_other_lead_record(vm, other_expected->char_hash, other_rec, other_spec)) {
                res.other_char = other_spec->char_hash;
                uint64_t other_sig = 0u;
                if (try_read_u64(vm.vitals_code + other_spec->other_sync_pc, other_sig) &&
                    other_sig == kBytecodeSigOtherSync) {
                    uint8_t ot_before = 0u;
                    uint32_t os_before = 0u;
                    (void)try_read_u8(other_rec + 0x80u, ot_before);
                    (void)try_read_u32(other_rec + 0x78u, os_before);
                    res.other_tired_before = (ot_before & 1u) != 0u;
                    res.other_slept_before = os_before;

                    if (!should_sync_other_lead(res.other_tired_before, os_before, target_slept_ts)) {
                        res.other_tired_after = res.other_tired_before;
                        res.other_slept_after = os_before;
                        res.partner_synced    = false;
                        if (g_cfg.debug_log.load(std::memory_order_relaxed)) {
                            log_line(VISE_LOG_DEBUG, false,
                                     "rest(%s): %s already rested (tired=0 slept=%u >= %u) — skipped",
                                     req.source, other_spec->name, os_before, target_slept_ts);
                        }
                    } else {
                        uint64_t oargs[3] = { other_rec, 8ull, static_cast<uint64_t>(target_slept_ts) };
                        uint64_t oret = 0u;
                        uint32_t oexc = 0u;
                        const bool ocall_ok = invoke_vm_method_seh(
                            ctx,
                            reinterpret_cast<void*>(vm.vitals_mod),
                            other_spec->other_sync_pc,
                            oargs,
                            3u,
                            &oret,
                            1u,
                            oexc);

                        bool wrote_ts = false;
                        bool wrote_flag = false;
                        if (should_commit_partner_sync(ocall_ok)) {
                            wrote_ts   = try_write_u32(other_rec + 0x78u, target_slept_ts);
                            wrote_flag = try_write_u8(other_rec + 0x69u, 0u);
                        }

                        uint8_t ot_after = 0u;
                        uint32_t os_after = 0u;
                        (void)try_read_u8(other_rec + 0x80u, ot_after);
                        (void)try_read_u32(other_rec + 0x78u, os_after);
                        res.other_tired_after = (ot_after & 1u) != 0u;
                        res.other_slept_after = os_after;

                        const bool saved_flag = partner_sync_saved_flag(ocall_ok, oret);
                        const bool sync_ok =
                            wrote_ts && wrote_flag &&
                            is_partner_sync_success(ocall_ok, os_after, target_slept_ts);
                        res.partner_synced = sync_ok;

                        if (sync_ok) {
                            g_partners_synced.fetch_add(1u, std::memory_order_relaxed);
                            log_line(VISE_LOG_INFO, true,
                                     "rest(%s): synced %s (0x%08X) tired %u->%u slept %u->%u sync_ret=%u saved=%d",
                                     req.source,
                                     other_spec->name,
                                     other_spec->char_hash,
                                     res.other_tired_before ? 1u : 0u,
                                     res.other_tired_after ? 1u : 0u,
                                     os_before,
                                     os_after,
                                     static_cast<unsigned>(oret & 0xFFu),
                                     saved_flag ? 1 : 0);
                        } else if (ocall_ok) {
                            log_line(VISE_LOG_WARN, true,
                                     "rest(%s): %s (0x%08X) partner sync write verification failed (slept %u->%u target=%u sync_ret=%u saved=%d)",
                                     req.source,
                                     other_spec->name,
                                     other_spec->char_hash,
                                     os_before,
                                     os_after,
                                     target_slept_ts,
                                     static_cast<unsigned>(oret & 0xFFu),
                                     saved_flag ? 1 : 0);
                        } else {
                            log_line(VISE_LOG_WARN, true, "rest(%s): %s partner sync faulted (0x%08X)",
                                     req.source, other_spec->name, oexc);
                        }
                    }
                } else {
                    log_line(VISE_LOG_WARN, true, "rest(%s): %s sync bytecode mismatch at 0x%X",
                             req.source, other_spec->name, other_spec->other_sync_pc);
                }
            } else {
                log_line(VISE_LOG_WARN, false, "rest(%s): other lead record (0x%08X) not found in map",
                         req.source, other_expected->char_hash);
            }
        }
    }

    if (!req.partner_only && res.ok) {
        const uint64_t now_ms = GetTickCount64();
        {
            std::lock_guard<std::mutex> lock(g_req_mutex);
            g_verify_pending.scheduled_ms        = now_ms;
            g_verify_pending.due_ms              = now_ms + kPostRestVerifyDelayMs;
            g_verify_pending.expire_ms           = now_ms + kPostRestVerifyMaxAgeMs;
            g_verify_pending.active_char         = res.active_char;
            g_verify_pending.active_tired_before = res.active_tired_before;
            g_verify_pending.other_char          = res.other_char;
            g_verify_pending.other_tired_before  = res.other_tired_before;
            g_verify_pending.partner_synced      = res.partner_synced;
            std::memcpy(g_verify_pending.source, res.source, sizeof(g_verify_pending.source));
        }
        g_verify_due_ms.store(now_ms + kPostRestVerifyDelayMs, std::memory_order_release);
        g_verify_armed.store(true, std::memory_order_release);
    }

    queue_outbound_result(res);
}

void execute_verify_rest(const ResolvedStoryVm& vm)
{
    PendingVerifyState v{};
    {
        std::lock_guard<std::mutex> lock(g_req_mutex);
        v = g_verify_pending;
    }
    g_verify_armed.store(false, std::memory_order_release);

    const uint64_t now_ms = GetTickCount64();
    if (now_ms > v.expire_ms) {
        return;
    }

    uint64_t active_rec = 0u;
    const LeadVitalsSpec* active_spec = nullptr;
    if (!try_read_u64(vm.vitals_svc + 0x48u, active_rec) ||
        !read_validated_lead_record(active_rec, vm.vitals_types, active_spec)) {
        return;
    }

    uint8_t active_tired = 0u;
    uint32_t active_slept = 0u;
    (void)try_read_u8(active_rec + 0x80u, active_tired);
    (void)try_read_u32(active_rec + 0x78u, active_slept);

    const uint64_t elapsed_ms = (now_ms >= v.scheduled_ms) ? (now_ms - v.scheduled_ms) : 0u;

    uint8_t other_tired = 0u;
    uint32_t other_slept = 0u;
    const LeadVitalsSpec* other_spec = nullptr;
    bool have_other = false;
    if (const LeadVitalsSpec* other_expected = find_other_lead(active_spec->char_hash)) {
        uint64_t other_rec = 0u;
        if (find_other_lead_record(vm, other_expected->char_hash, other_rec, other_spec)) {
            (void)try_read_u8(other_rec + 0x80u, other_tired);
            (void)try_read_u32(other_rec + 0x78u, other_slept);
            have_other = true;
        }
    }

    if (have_other && other_spec) {
        log_line(VISE_LOG_INFO, true,
                 "rest(%s) verify (+%llu ms): %s tired %u->%u slept=%u | %s tired %u->%u slept=%u (partner_synced=%u)",
                 v.source,
                 static_cast<unsigned long long>(elapsed_ms),
                 active_spec->name,
                 v.active_tired_before ? 1u : 0u,
                 (active_tired & 1u),
                 active_slept,
                 other_spec->name,
                 v.other_tired_before ? 1u : 0u,
                 (other_tired & 1u),
                 other_slept,
                 v.partner_synced ? 1u : 0u);
    } else {
        log_line(VISE_LOG_INFO, true,
                 "rest(%s) verify (+%llu ms): %s tired %u->%u slept=%u",
                 v.source,
                 static_cast<unsigned long long>(elapsed_ms),
                 active_spec->name,
                 v.active_tired_before ? 1u : 0u,
                 (active_tired & 1u),
                 active_slept);
    }
}

void execute_buff_work(void* ctx, const ResolvedStoryVm& vm)
{
    uint32_t expected_char = 0u;
    uint64_t req_ms = 0u;
    char source[48] = {};
    {
        std::lock_guard<std::mutex> lock(g_req_mutex);
        expected_char = g_buff_expected_char;
        req_ms = g_buff_req_ms;
        std::memcpy(source, g_buff_source, sizeof(source));
    }

    const uint64_t now_ms = GetTickCount64();
    const uint64_t age_ms = (now_ms >= req_ms) ? (now_ms - req_ms) : 0u;

    uint64_t active_rec = 0u;
    const LeadVitalsSpec* active_spec = nullptr;
    if (!try_read_u64(vm.vitals_svc + 0x48u, active_rec) ||
        !read_validated_lead_record(active_rec, vm.vitals_types, active_spec)) {
        g_pending_mask.fetch_and(~kWorkApplyBuff, std::memory_order_acq_rel);
        return;
    }

    const int32_t msg_allowed = try_check_msg_allowed_seh();
    const BuffDecision dec = decide_buff_timing(expected_char, active_spec->char_hash, age_ms, msg_allowed);
    if (dec == BuffDecision::AbortStaleOrSwitched) {
        g_pending_mask.fetch_and(~kWorkApplyBuff, std::memory_order_acq_rel);
        log_line(VISE_LOG_INFO, false,
                 "buff(%s): skipped (expected=0x%08X now=0x%08X age=%llu ms)",
                 source, expected_char, active_spec->char_hash, static_cast<unsigned long long>(age_ms));
        return;
    }
    if (dec == BuffDecision::WaitForMessageSlot) {
        if (g_cfg.debug_log.load(std::memory_order_relaxed)) {
            std::lock_guard<std::mutex> lock(g_req_mutex);
            if (!g_buff_wait_logged) {
                g_buff_wait_logged = true;
                log_line(VISE_LOG_DEBUG, false, "buff(%s): waiting for HUD message slot (%llu ms)",
                         source, static_cast<unsigned long long>(age_ms));
            }
        }
        return; // Keep kWorkApplyBuff armed for next top-level Story VM dispatch.
    }

    // Consume the buff request now.
    g_pending_mask.fetch_and(~kWorkApplyBuff, std::memory_order_acq_rel);

    uint64_t effects_svc = 0u;
    uint64_t effects_vt = 0u;
    uint64_t effects_sig = 0u;
    uint32_t story_code_sz = 0u;
    uint64_t buff_code_sig = 0u;
    if (!try_read_u64(vm.story_ctx + 0x48u, effects_svc) || !is_canonical_user_addr(effects_svc) ||
        !try_read_u64(effects_svc, effects_vt) || effects_vt != vm.story_types + kEffectsSvcVtOff ||
        !try_read_u64(vm.story_types + kEffectsSvcVtSigOff, effects_sig) || effects_sig != kEffectsSvcVtSig ||
        !try_read_u32(vm.story_mod + 0xF8u, story_code_sz) || story_code_sz != kStoryModuleCodeSize ||
        !try_read_u64(vm.story_code + kApplyBuffPc, buff_code_sig) || buff_code_sig != kBytecodeSigApplyBuff) {
        log_line(VISE_LOG_WARN, true, "buff(%s): effects service validation failed — left alone", source);
        return;
    }

    uint64_t bargs[3] = { effects_svc, static_cast<uint64_t>(kWellRestedBuffHash), 0ull };
    uint64_t bret = 0u;
    uint32_t bexc = 0u;
    const bool ok = invoke_vm_method_seh(
        ctx,
        reinterpret_cast<void*>(vm.story_mod),
        kApplyBuffPc,
        bargs,
        3u,
        &bret,
        1u,
        bexc);

    if (ok) {
        g_buffs_applied.fetch_add(1u, std::memory_order_relaxed);
        log_line(VISE_LOG_INFO, true,
                 "buff(%s): %s well-rested applied (given=%u msg_allowed=%d after %llu ms)",
                 source,
                 active_spec->name,
                 static_cast<unsigned>(bret & 0xFFu),
                 msg_allowed,
                 static_cast<unsigned long long>(age_ms));
    } else {
        g_failures.fetch_add(1u, std::memory_order_relaxed);
        log_line(VISE_LOG_WARN, true, "buff(%s): well-rested dispatch faulted (0x%08X)", source, bexc);
    }
}

void service_pending_work(void* ctx) noexcept
{
    ResolvedStoryVm vm{};
    if (!resolve_story_vm(ctx, vm)) {
        return; // Not the Story VM context (e.g. ambient/other script VM); keep pending bits for Story VM!
    }

    // 1. Apply Rest / Partner-Only Sync (consume bits atomically before executing).
    const uint32_t rest_bits = g_pending_mask.fetch_and(
        ~(kWorkApplyRest | kWorkSyncPartnerOnly),
        std::memory_order_acq_rel) & (kWorkApplyRest | kWorkSyncPartnerOnly);

    if (rest_bits != 0u) {
        RestRequestPayload req{};
        uint64_t req_ms = 0u;
        {
            std::lock_guard<std::mutex> lock(g_req_mutex);
            req = g_pending_rest;
            req_ms = g_rest_req_ms;
        }
        if ((rest_bits & kWorkApplyRest) == 0u && (rest_bits & kWorkSyncPartnerOnly) != 0u) {
            req.partner_only = true;
            req.sync_partner = true;
        }
        const uint64_t now_ms = GetTickCount64();
        if (now_ms >= req_ms && (now_ms - req_ms) <= kRestReqMaxAgeMs) {
            execute_rest_work(ctx, vm, req);
        }
    }

    // 2. Apply Well-Rested Buff (may stay armed while waiting for HUD message slot).
    if ((g_pending_mask.load(std::memory_order_acquire) & kWorkApplyBuff) != 0u) {
        execute_buff_work(ctx, vm);
    }

    // 3. Deferred ~1.5s post-rest tired verification read.
    if ((g_pending_mask.fetch_and(~kWorkVerifyRest, std::memory_order_acq_rel) & kWorkVerifyRest) != 0u) {
        execute_verify_rest(vm);
    }

    // 4. Read-only Status Query.
    if ((g_pending_mask.fetch_and(~kWorkQueryStatus, std::memory_order_acq_rel) & kWorkQueryStatus) != 0u) {
        execute_query_status(vm);
    }
}

// ---- Detour on scrVm::DispatchMethod (0x03DE1F10) ---------------------------------------------

uint64_t __fastcall detour_dispatch_method(
    void*       ctx,
    MethodDesc* desc,
    uint32_t    argc,
    uint64_t*   args,
    uint64_t*   ret,
    uint32_t    retc)
{
    ActiveHookScope scope;

    // Ultra-fast zero-overhead pass-through when idle (99.9999% of calls).
    const bool want_work =
        (g_pending_mask.load(std::memory_order_acquire) != kWorkNone) &&
        !g_shutting_down.load(std::memory_order_acquire) &&
        g_cfg.enabled.load(std::memory_order_relaxed) &&
        (t_reentrant_depth == 0u);

    uint32_t depth_before = 1u;
    if (want_work) {
        (void)try_read_u32(reinterpret_cast<uint64_t>(ctx) + 0x60u, depth_before);
    }

    const uint64_t result = g_orig_dispatch(ctx, desc, argc, args, ret, retc);

    if (want_work && depth_before == 0u &&
        g_pending_mask.load(std::memory_order_acquire) != kWorkNone &&
        !g_shutting_down.load(std::memory_order_acquire)) {
        ++t_reentrant_depth;
        service_pending_work(ctx);
        --t_reentrant_depth;
    }

    return result;
}

// ---- VISE Event callbacks & Script Tick -------------------------------------------------------

void VISE_CALL on_event_apply_rest(void*, vise_str_view_t, vise_str_view_t payload)
{
    if (g_shutting_down.load(std::memory_order_acquire) || !g_cfg.enabled.load(std::memory_order_relaxed)) {
        return;
    }
    const RestRequestPayload req = parse_rest_request(vise::view(payload));
    {
        std::lock_guard<std::mutex> lock(g_req_mutex);
        g_pending_rest = req;
        g_rest_req_ms  = GetTickCount64();
        if (!req.partner_only) {
            g_buff_expected_char = 0u;
        }
    }
    const uint32_t bit = req.partner_only ? kWorkSyncPartnerOnly : kWorkApplyRest;
    g_pending_mask.fetch_or(bit, std::memory_order_acq_rel);
    if (g_cfg.debug_log.load(std::memory_order_relaxed)) {
        log_line(VISE_LOG_DEBUG, false, "event apply_rest queued (source=%s partner_only=%d sync_partner=%d)",
                 req.source, req.partner_only ? 1 : 0, req.sync_partner ? 1 : 0);
    }
}

void VISE_CALL on_event_apply_buff(void*, vise_str_view_t, vise_str_view_t payload)
{
    if (g_shutting_down.load(std::memory_order_acquire) || !g_cfg.enabled.load(std::memory_order_relaxed)) {
        return;
    }
    const std::string_view sv = vise::view(payload);
    {
        std::lock_guard<std::mutex> lock(g_req_mutex);
        extract_json_string(sv, "source", g_buff_source, sizeof(g_buff_source), "motel_sleep");
        g_buff_req_ms      = GetTickCount64();
        g_buff_wait_logged = false;
    }
    g_pending_mask.fetch_or(kWorkApplyBuff, std::memory_order_acq_rel);
    if (g_cfg.debug_log.load(std::memory_order_relaxed)) {
        log_line(VISE_LOG_DEBUG, false, "event apply_buff queued");
    }
}

void VISE_CALL on_event_query(void*, vise_str_view_t, vise_str_view_t)
{
    if (g_shutting_down.load(std::memory_order_acquire) || !g_cfg.enabled.load(std::memory_order_relaxed)) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(g_req_mutex);
        g_query_req_ms = GetTickCount64();
    }
    g_pending_mask.fetch_or(kWorkQueryStatus, std::memory_order_acq_rel);
}

void VISE_CALL on_event_pause_entry(void*, vise_str_view_t, vise_str_view_t payload)
{
    if (g_shutting_down.load(std::memory_order_acquire) || !g_cfg.enabled.load(std::memory_order_relaxed)) {
        return;
    }
    const PauseEntryRequestPayload req = parse_pause_entry_request(vise::view(payload));
    std::lock_guard<std::mutex> lock(g_pause_mutex);
    g_pause_desired = req;
    g_pause_dirty   = true;
}

int32_t VISE_CALL on_pause_select(void*, vise_handle_t entry)
{
    if (g_shutting_down.load(std::memory_order_acquire) ||
        !g_pause_entry_live.load(std::memory_order_acquire) ||
        entry.id != g_pause_entry.id) {
        return 0;
    }
    g_pause_leave_start_ms.store(GetTickCount64(), std::memory_order_release);
    g_pause_leave_close_calls.store(0, std::memory_order_release);
    g_pause_leave_pending.store(true, std::memory_order_release);
    g_pause_selects.fetch_add(1u, std::memory_order_relaxed);
    return 1; // handled: suppress VISE default page & cloned Settings action
}

int32_t VISE_CALL on_pause_command(void*, vise_handle_t, const vise_pause_command_v1*)
{
    if (g_shutting_down.load(std::memory_order_acquire)) {
        return 0;
    }
    return g_pause_leave_pending.load(std::memory_order_acquire) ? 1 : 0;
}

bool invoke_bool_0(uint64_t hash, bool fallback) noexcept
{
    vise::NativeCall call;
    if (g_host.invoke_native(hash, call) != VISE_OK) return fallback;
    return call.return_bool(0u);
}

int32_t invoke_i32_0(uint64_t hash, int32_t fallback) noexcept
{
    vise::NativeCall call;
    if (g_host.invoke_native(hash, call) != VISE_OK) return fallback;
    return call.return_i32(0u);
}

void sync_pause_menu_entry()
{
    if (!g_host.has_pause_menu()) return;

    const uint64_t now_ms = GetTickCount64();
    PauseEntryRequestPayload desired{};
    bool dirty = false;
    {
        std::lock_guard<std::mutex> lock(g_pause_mutex);
        dirty = g_pause_dirty;
        desired = g_pause_desired;
        g_pause_dirty = false;
    }

    if (!dirty && !g_pause_inactive_tracking) {
        return;
    }

    const std::string want_label(desired.label);
    const std::string want_mode(desired.mode);

    if (!desired.active) {
        if (!vise_handle_valid(g_pause_entry)) {
            g_pause_inactive_tracking = false;
            g_pause_inactive_accum_ms = 0u;
            g_pause_inactive_last_ms  = 0u;
            return;
        }
        const bool pause_open = invoke_i32_0(kNatGetPauseStateFlags, 0) != 0;
        if (!g_pause_inactive_tracking) {
            g_pause_inactive_tracking = true;
            g_pause_inactive_accum_ms = 0u;
            g_pause_inactive_last_ms  = now_ms;
        } else {
            g_pause_inactive_accum_ms = advance_unpaused_timer_ms(
                g_pause_inactive_accum_ms, g_pause_inactive_last_ms, now_ms, pause_open);
        }
        if (!should_unregister_pause_row(false, true, pause_open, g_pause_inactive_accum_ms)) {
            return;
        }
        g_pause_entry_live.store(false, std::memory_order_release);
        const vise_status_t st = g_host.unregister_pause_entry(g_pause_entry);
        if (g_cfg.debug_log.load(std::memory_order_relaxed)) {
            log_line(VISE_LOG_DEBUG, false, "pause menu: removed row \"%s\" (%s, after %llu ms unpaused hysteresis)",
                     g_pause_registered_label.c_str(), vise_status_name(st),
                     static_cast<unsigned long long>(g_pause_inactive_accum_ms));
        }
        g_pause_entry = {};
        g_pause_registered_label.clear();
        g_pause_registered_mode.clear();
        g_pause_inactive_tracking = false;
        g_pause_inactive_accum_ms = 0u;
        g_pause_inactive_last_ms  = 0u;
        return;
    }

    g_pause_inactive_tracking = false;
    g_pause_inactive_accum_ms = 0u;
    g_pause_inactive_last_ms  = 0u;

    if (vise_handle_valid(g_pause_entry) && g_pause_registered_label == want_label) {
        g_pause_registered_mode = want_mode;
        return;
    }

    if (vise_handle_valid(g_pause_entry)) {
        g_pause_entry_live.store(false, std::memory_order_release);
        (void)g_host.unregister_pause_entry(g_pause_entry);
        g_pause_entry = {};
        g_pause_registered_label.clear();
    }

    vise_handle_t h{};
    const vise_status_t st = g_host.register_pause_entry(
        want_label, &on_pause_select, &on_pause_command, nullptr, &h);
    if (st == VISE_OK && vise_handle_valid(h)) {
        g_pause_entry = h;
        g_pause_registered_label = want_label;
        g_pause_registered_mode = want_mode;
        g_pause_entry_live.store(true, std::memory_order_release);
        if (g_cfg.debug_log.load(std::memory_order_relaxed)) {
            log_line(VISE_LOG_DEBUG, false, "pause menu: added row \"%s\" (mode=%s #%u)",
                     want_label.c_str(), want_mode.c_str(), static_cast<unsigned>(h.id));
        }
    } else {
        log_line(VISE_LOG_WARN, true, "pause menu: failed to add row \"%s\" (%s)",
                 want_label.c_str(), vise_status_name(st));
    }
}

void step_pause_leave_and_open_picker()
{
    if (!g_pause_leave_pending.load(std::memory_order_acquire)) {
        return;
    }
    const uint64_t now_ms = GetTickCount64();
    const uint64_t start_ms = g_pause_leave_start_ms.load(std::memory_order_acquire);
    const uint64_t waited = (now_ms >= start_ms) ? (now_ms - start_ms) : 0u;
    const int32_t pause_flags = invoke_i32_0(kNatGetPauseStateFlags, 0);

    if (pause_flags == 0) {
        g_pause_leave_pending.store(false, std::memory_order_release);
        const std::string mode = g_pause_registered_mode.empty() ? std::string("car") : g_pause_registered_mode;
        const std::string label = g_pause_registered_label.empty() ? std::string("Nap in Car") : g_pause_registered_label;
        char payload[160] = {};
        std::snprintf(payload, sizeof(payload), "{\"mode\":\"%s\",\"label\":\"%s\"}", mode.c_str(), label.c_str());
        (void)g_host.emit_event("sleep_rest_bridge:open_picker", payload,
                                VISE_EVENT_EMIT_DEFERRED | VISE_EVENT_EMIT_EXCLUDE_SELF);
        log_line(VISE_LOG_INFO, true,
                 "pause menu: selected \"%s\", closed cleanly in %llu ms -> opening duration picker",
                 label.c_str(), static_cast<unsigned long long>(waited));
        return;
    }

    if (waited > kPauseCloseTimeoutMs) {
        g_pause_leave_pending.store(false, std::memory_order_release);
        log_line(VISE_LOG_WARN, true,
                 "pause menu: still paused (flags=%d) after %llu ms — aborting picker open fail-closed",
                 pause_flags, static_cast<unsigned long long>(waited));
        return;
    }

    const int calls = g_pause_leave_close_calls.load(std::memory_order_relaxed);
    if (calls == 0 || (calls == 1 && waited >= kPauseCloseRetryMs)) {
        vise::NativeCall call;
        const vise_status_t st = g_host.invoke_native(kNatCloseAllUiApps, call);
        g_pause_leave_close_calls.fetch_add(1, std::memory_order_relaxed);
        if (g_cfg.debug_log.load(std::memory_order_relaxed)) {
            log_line(VISE_LOG_DEBUG, false, "pause menu: UIAPPS::_CLOSE_ALL_UIAPPS (%s, attempt=%d)",
                     vise_status_name(st), calls + 1);
        }
    }
}

void VISE_CALL on_script_tick(void*, double)
{
    ActiveTickScope scope;
    if (g_shutting_down.load(std::memory_order_acquire)) return;

    // 0. Service Pause-Menu-close -> picker handoff BEFORE dynamic row registration/removal so
    //    g_pause_registered_mode/label can never be cleared on the exact tick Pause closes.
    step_pause_leave_and_open_picker();
    sync_pause_menu_entry();

    // 1. Flush any outbound result / status events onto the VISE event bus on the script tick thread.
    std::string out_result;
    std::string out_status;
    {
        std::lock_guard<std::mutex> lock(g_out_mutex);
        if (g_has_out_result) {
            out_result = std::move(g_out_result_json);
            g_has_out_result = false;
        }
        if (g_has_out_status) {
            out_status = std::move(g_out_status_json);
            g_has_out_status = false;
        }
    }
    if (!out_result.empty()) {
        (void)g_host.emit_event("sleep_rest_bridge:result", out_result,
                                VISE_EVENT_EMIT_DEFERRED | VISE_EVENT_EMIT_EXCLUDE_SELF);
    }
    if (!out_status.empty()) {
        (void)g_host.emit_event("sleep_rest_bridge:status", out_status,
                                VISE_EVENT_EMIT_DEFERRED | VISE_EVENT_EMIT_EXCLUDE_SELF);
    }

    // 2. Throttle housekeeping to ~10 Hz (zero unnecessary native calls).
    const uint64_t now_ms = GetTickCount64();
    if (g_last_tick_ms != 0u && (now_ms - g_last_tick_ms) < 100u) return;
    g_last_tick_ms = now_ms;

    // Trigger deferred ~1.5s post-rest tired verification read once Story Vitals Service has ticked.
    if (g_verify_armed.load(std::memory_order_acquire) &&
        now_ms >= g_verify_due_ms.load(std::memory_order_acquire)) {
        uint64_t expire_ms = 0u;
        {
            std::lock_guard<std::mutex> lock(g_req_mutex);
            expire_ms = g_verify_pending.expire_ms;
        }
        if (now_ms > expire_ms) {
            g_verify_armed.store(false, std::memory_order_release);
            g_pending_mask.fetch_and(~kWorkVerifyRest, std::memory_order_acq_rel);
        } else {
            g_pending_mask.fetch_or(kWorkVerifyRest, std::memory_order_acq_rel);
        }
    }

    // Expire stale pending requests and clear buff on genuine player switch.
    const uint32_t mask = g_pending_mask.load(std::memory_order_acquire);
    if (mask != kWorkNone) {
        const bool switching = invoke_bool_0(kNatIsPlayerSwitchInProgress, false);
        if (switching) {
            g_pending_mask.fetch_and(~kWorkApplyBuff, std::memory_order_acq_rel);
        }
        uint64_t rest_ms = 0u, buff_ms = 0u, query_ms = 0u;
        {
            std::lock_guard<std::mutex> lock(g_req_mutex);
            rest_ms  = g_rest_req_ms;
            buff_ms  = g_buff_req_ms;
            query_ms = g_query_req_ms;
        }
        if ((mask & (kWorkApplyRest | kWorkSyncPartnerOnly)) != 0u && now_ms >= rest_ms && (now_ms - rest_ms) > kRestReqMaxAgeMs) {
            g_pending_mask.fetch_and(~(kWorkApplyRest | kWorkSyncPartnerOnly), std::memory_order_acq_rel);
        }
        if ((mask & kWorkApplyBuff) != 0u && now_ms >= buff_ms && (now_ms - buff_ms) > kBuffMaxAgeMs) {
            g_pending_mask.fetch_and(~kWorkApplyBuff, std::memory_order_acq_rel);
        }
        if ((mask & kWorkQueryStatus) != 0u && now_ms >= query_ms && (now_ms - query_ms) > kRestReqMaxAgeMs) {
            g_pending_mask.fetch_and(~kWorkQueryStatus, std::memory_order_acq_rel);
        }
    }

    // 3. 300s changed-only periodic summary.
    if (g_last_summary_ms == 0u) {
        g_last_summary_ms = now_ms;
    } else if ((now_ms - g_last_summary_ms) >= 300000u) {
        g_last_summary_ms = now_ms;
        const uint64_t r = g_rests_applied.load(std::memory_order_relaxed);
        const uint64_t p = g_partners_synced.load(std::memory_order_relaxed);
        const uint64_t b = g_buffs_applied.load(std::memory_order_relaxed);
        const uint64_t f = g_failures.load(std::memory_order_relaxed);
        if (r != g_last_sum_rests || p != g_last_sum_partners || b != g_last_sum_buffs || f != g_last_sum_fails) {
            g_last_sum_rests    = r;
            g_last_sum_partners = p;
            g_last_sum_buffs    = b;
            g_last_sum_fails    = f;
            log_line(VISE_LOG_INFO, false,
                     "summary: rests=%llu partners_synced=%llu buffs=%llu failures=%llu",
                     static_cast<unsigned long long>(r),
                     static_cast<unsigned long long>(p),
                     static_cast<unsigned long long>(b),
                     static_cast<unsigned long long>(f));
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
    g_pending_mask.store(kWorkNone, std::memory_order_release);
    g_verify_armed.store(false, std::memory_order_release);
    g_pause_entry_live.store(false, std::memory_order_release);
    g_pause_leave_pending.store(false, std::memory_order_release);
    g_pause_inactive_tracking = false;
    g_pause_inactive_accum_ms = 0u;
    g_pause_inactive_last_ms  = 0u;

    if (vise_handle_valid(g_pause_entry))   { (void)g_host.unregister_pause_entry(g_pause_entry); g_pause_entry = {}; }
    g_pause_registered_label.clear();
    g_pause_registered_mode.clear();

    if (vise_handle_valid(g_ev_pause_entry)){ (void)g_host.unsubscribe_event(g_ev_pause_entry); g_ev_pause_entry = {}; }
    if (vise_handle_valid(g_ev_apply_rest)) { (void)g_host.unsubscribe_event(g_ev_apply_rest); g_ev_apply_rest = {}; }
    if (vise_handle_valid(g_ev_apply_buff)) { (void)g_host.unsubscribe_event(g_ev_apply_buff); g_ev_apply_buff = {}; }
    if (vise_handle_valid(g_ev_query))      { (void)g_host.unsubscribe_event(g_ev_query);      g_ev_query = {}; }
    if (vise_handle_valid(g_tick_handle))   { (void)g_host.unregister_tick(g_tick_handle);     g_tick_handle = {}; }

    const bool all_unregistered = unregister_hook_with_retry("scrVm::DispatchMethod", g_hook_dispatch);

    std::this_thread::sleep_for(std::chrono::milliseconds(2));
    for (int i = 0; i < 100 &&
         (g_hook_in_flight.load(std::memory_order_acquire) != 0u ||
          g_tick_in_flight.load(std::memory_order_acquire) != 0u); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    const bool drained = (g_hook_in_flight.load(std::memory_order_acquire) == 0u &&
                          g_tick_in_flight.load(std::memory_order_acquire) == 0u);
    // Per vise.h:332, g_orig_dispatch trampoline stays callable for process lifetime; NEVER null it.
    if (all_unregistered && drained) {
        g_fn_heap_enter   = nullptr;
        g_fn_heap_leave   = nullptr;
        g_fn_get_feed_mgr = nullptr;
        g_fn_is_msg_ok    = nullptr;
        g_image_base      = 0u;
        g_image_size      = 0u;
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

    const std::wstring dir = get_plugin_directory();
    open_log_file(dir + L"SleepRestBridge.log");
    log_line(VISE_LOG_INFO, true, "SleepRestBridge v%s initializing (VISE ABI %u.%u)",
             kPluginVersion,
             static_cast<unsigned>(host->abi_major),
             static_cast<unsigned>(host->abi_minor));

    load_config(dir + L"SleepRestBridge.ini");

    if (!api.has_hooks() || !api.has_events() || !api.has_natives()) {
        log_line(VISE_LOG_WARN, true,
                 "host missing required capability (hooks=%d events=%d natives=%d) — staying inert",
                 api.has_hooks() ? 1 : 0, api.has_events() ? 1 : 0, api.has_natives() ? 1 : 0);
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

    bool dispatch_already_detoured = false;
    if (!verify_dispatch_method_prologue(dispatch_already_detoured) ||
        !verify_signature("ScriptHeapEnter",       kRvaScriptHeapEnter, kSigScriptHeapEnter) ||
        !verify_signature("ScriptHeapLeave",       kRvaScriptHeapLeave, kSigScriptHeapLeave)) {
        return VISE_OK;
    }

    g_fn_heap_enter = reinterpret_cast<ScriptHeapEnterFn>(g_image_base + kRvaScriptHeapEnter);
    g_fn_heap_leave = reinterpret_cast<ScriptHeapLeaveFn>(g_image_base + kRvaScriptHeapLeave);

    bool msg_gate_ok = false;
    if (verify_signature("GetUiFeedMgr", kRvaGetUiFeedMgr, kSigGetUiFeedMgr) &&
        verify_signature("IsMsgAllowed", kRvaIsMsgAllowed, kSigIsMsgAllowed)) {
        g_fn_get_feed_mgr = reinterpret_cast<GetUiFeedMgrFn>(g_image_base + kRvaGetUiFeedMgr);
        g_fn_is_msg_ok    = reinterpret_cast<IsMsgAllowedFn>(g_image_base + kRvaIsMsgAllowed);
        msg_gate_ok       = true;
    }

    const std::span<const uint8_t> dispatch_expected =
        dispatch_already_detoured ? std::span<const uint8_t>{}
                                  : std::span<const uint8_t>(kSigDispatchMethod);
    auto st = api.register_hook<uint64_t(__fastcall)(void*, MethodDesc*, uint32_t, uint64_t*, uint64_t*, uint32_t)>(
        kRvaDispatchMethod,
        &detour_dispatch_method,
        &g_orig_dispatch,
        &g_hook_dispatch,
        dispatch_expected);
    if (st != VISE_OK || !g_orig_dispatch) {
        log_line(VISE_LOG_ERROR, true, "register_hook(scrVm::DispatchMethod) failed (%s) — rolling back",
                 vise_status_name(st));
        rollback_registrations();
        return VISE_OK;
    }

    if (api.subscribe_event("sleep_rest_bridge:apply_rest",  &on_event_apply_rest,  nullptr, &g_ev_apply_rest) != VISE_OK ||
        api.subscribe_event("sleep_rest_bridge:apply_buff",  &on_event_apply_buff,  nullptr, &g_ev_apply_buff) != VISE_OK ||
        api.subscribe_event("sleep_rest_bridge:query",       &on_event_query,       nullptr, &g_ev_query) != VISE_OK ||
        api.subscribe_event("sleep_rest_bridge:pause_entry", &on_event_pause_entry, nullptr, &g_ev_pause_entry) != VISE_OK) {
        log_line(VISE_LOG_ERROR, true, "subscribe_event failed — rolling back");
        rollback_registrations();
        return VISE_OK;
    }

    st = api.register_tick(&on_script_tick, nullptr, &g_tick_handle);
    if (st != VISE_OK || !vise_handle_valid(g_tick_handle)) {
        log_line(VISE_LOG_ERROR, true, "register_tick failed (%s) — rolling back", vise_status_name(st));
        rollback_registrations();
        return VISE_OK;
    }

    log_line(VISE_LOG_INFO, true,
             "hooked 1/1 Story VM vitals bridge (DispatchMethod=0x03DE1F10 #%u, tick=#%u, msg_gate=%s, pause_menu=%s, zero DX12 hooks)",
             g_hook_dispatch.id,
             g_tick_handle.id,
             msg_gate_ok ? "ready" : "fallback",
             api.has_pause_menu() ? "ready" : "unavailable");
    return VISE_OK;
}

VISE_PLUGIN_SHUTDOWN(const vise_host_api_v1* host)
{
    if (g_host.get() != host) return;

    log_line(VISE_LOG_INFO, true,
             "shutting down (rests=%llu partners_synced=%llu buffs=%llu queries=%llu failures=%llu)",
             static_cast<unsigned long long>(g_rests_applied.load()),
             static_cast<unsigned long long>(g_partners_synced.load()),
             static_cast<unsigned long long>(g_buffs_applied.load()),
             static_cast<unsigned long long>(g_queries_served.load()),
             static_cast<unsigned long long>(g_failures.load()));

    const bool drained = rollback_registrations();
    if (drained) {
        g_host = vise::Host(nullptr);
    }
    close_log_file();
}
