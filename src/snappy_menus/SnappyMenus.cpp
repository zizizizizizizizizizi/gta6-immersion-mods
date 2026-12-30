// SnappyMenus.cpp — First-party VISE ABI 1.6+ plugin for GTA VI 1.0.2.1 (v2.6.1)
//
// Makes Pause menu open & item/tile reveal, Pause -> Map transition, tab switches,
// and gun-mod/weapon/clothing shop category & submenu switches genuinely instant (1-2 frames),
// while remaining strictly ZERO-TOUCH during freeroam gameplay (no menu/map/shop open) and
// excluding loading/streaming screens, screen fades, player switch, cutscenes,
// Photo Mode, AlertScreens, long/destructive holds (> MaxSafeHoldMs), world QTEs,
// weapon/quick-select wheel (hud_quick_select), ATM steppers (via live BetterAtm coordination),
// and g_GameTimer.
//
// Hooks (10/10 fail-closed on PE + exact 16-byte prologue verification):
//   1. RetainedUI_Advance               (RVA 0x0526ACF0) — menu-only UI dt acceleration (zero-touch in freeroam)
//   2. HudFaderChannels                 (RVA 0x0546B7F0) — menu-only HUD fader speedup (OFF by default: SpeedUpHudFades=0)
//   3. UiTween_Advance                  (RVA 0x00591BF0) — menu-only CoreUI timeline/reveal tweens (with anti-strobe loop guard)
//   4. ScaleformOrSM_Advance            (RVA 0x00590C90) — menu-only multi-step Scaleform advance past 1/fps clamp
//   5. UiTimer_Start                    (RVA 0x022FD7B0) — menu-only 1ms clamp on menu backdrop blur timer (*0x078AEF20)
//   6. SET_CAM_ACTIVE_WITH_INTERP_Impl  (RVA 0x03CDEAA0) — instant shop camera transitions (strictly shop_menu only)
//   7. RENDER_SCRIPT_CAMS_Impl          (RVA 0x05B7EB50) — instant shop script-cam ease (strictly shop_menu only)
//   8. UiInputRepeatTuning              (RVA 0x05845170) — snappy menu repeat cadence, paused when ATM UI is active
//   9. UiScrollApply                    (RVA 0x02A2A260) — menu-only brisk UI list scrolling
//  10. PromptHoldTick                   (RVA 0x022D7FE0) — faster short menu/shop holds (<= MaxSafeHoldMs)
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
#include <type_traits>

namespace {

constexpr const char* kPluginName    = "SnappyMenus";
constexpr const char* kPluginVersion = "2.6.1";
constexpr const char* kPluginAuthor  = "gta6-mods";

// Verified GTA VI 1.0.2.1 (game_scarlett_master.exe) PE identity.
constexpr uint32_t kExpectedCoffTimestamp = 0x6AF783D4u;
constexpr uint64_t kExpectedImageSize     = 184995840ull; // 0x0B06D000
constexpr uint64_t kMaxExpectedImageSize  = kExpectedImageSize + (16ull << 20); // allow native-PC appended sections (.pcdata/.pctext)

// Verified hook RVAs (1.0.2.1).
constexpr uint64_t kRvaRetainedUiAdvance        = 0x0526ACF0ull;
constexpr uint64_t kRvaHudFaderChannels         = 0x0546B7F0ull;
constexpr uint64_t kRvaUiTweenAdvance           = 0x00591BF0ull;
constexpr uint64_t kRvaScaleformOrSmAdvance     = 0x00590C90ull;
constexpr uint64_t kRvaUiTimerStart             = 0x022FD7B0ull;
constexpr uint64_t kRvaSetCamActiveWithInterp   = 0x03CDEAA0ull;
constexpr uint64_t kRvaRenderScriptCams         = 0x05B7EB50ull;
constexpr uint64_t kRvaUiInputRepeatTuning      = 0x05845170ull;
constexpr uint64_t kRvaUiScrollApply            = 0x02A2A260ull;
constexpr uint64_t kRvaPromptHoldTick           = 0x022D7FE0ull;

// Verified helper RVAs (1.0.2.1).
constexpr uint64_t kRvaHudScreenVisible         = 0x000E87B0ull;
constexpr uint64_t kRvaHudVisibility            = 0x052295A0ull;
constexpr uint64_t kRvaGetHudMgr                = 0x04EC8B50ull;
constexpr uint64_t kRvaHudScreenDefaultGetItem  = 0x04DF8430ull;
constexpr uint64_t kRvaGetPauseFlag0            = 0x0523C900ull; // mov al, [rip+0x059819DA]; ret -> 0x0ABBE2E0 (bit 1 of _GET_PAUSE_STATE_FLAGS)
constexpr uint64_t kRvaGetPauseFlag1            = 0x0523C910ull; // movzx eax, byte ptr [rip+0x059819CA]; ret -> 0x0ABBE2E1 (bit 2 of _GET_PAUSE_STATE_FLAGS)
constexpr uint64_t kRvaGetPauseMenuFlag         = 0x04F7B6A0ull; // cmp byte ptr [rip+0x024CABD1], 0; setne al; ret -> 0x07446278 (bit 0: Pause Menu active)

// Verified global data RVAs (1.0.2.1).
constexpr uint64_t kRvaHudMgrPtr                = 0x0999ABD8ull; // g_HudMgr*
constexpr uint64_t kRvaAlertScreenMgrPtr        = 0x09E24DF8ull; // g_AlertScreenMgr* (+0x14 u32 active)
constexpr uint64_t kRvaPhotoModeFlags           = 0x0A02CF1Cull; // bit 5 (0x20) = Photo Mode pause active
constexpr uint64_t kRvaUiScreenBlurTimer        = 0x078AEF20ull; // global pointer (void**) to 300ms backdrop blur/dim timer struct
constexpr uint64_t kRvaPauseMenuFlag            = 0x07446278ull; // uint8_t Pause Menu paused flag (bit 0, live even while script ticks pause!)
constexpr uint64_t kRvaPauseFlag0               = 0x0ABBE2E0ull; // uint8_t game paused flag (bit 1)
constexpr uint64_t kRvaPauseFlag1               = 0x0ABBE2E1ull; // uint8_t system paused flag (bit 2)

// Verified caller RVA ranges (1.0.2.1).
// Note: 0x022B2B80..0x022B2C75 are the always-on freeroam gameplay HUD RetainedUI/Scaleform
// advance passes (bucket a3=1) and must NEVER be accelerated unconditionally.
constexpr uint64_t kCallerUiScrollStart         = 0x02A2A1C0ull;
constexpr uint64_t kCallerUiScrollEnd           = 0x02A2A25Aull;

// Verified HUD screen hashes (1.0.2.1, authoritative Table 1 @ RVA 0x061B2990, 44 entries).
// Note: hud_quick_select (0x2C790E9C, weapon/item wheel) is intentionally EXCLUDED because it
// opens during live freeroam combat/stealth alongside enemy/police awareness indicators.
constexpr uint32_t kHashPauseMenu               = 0x01C46AD2u; // joaat("pause_menu") — T1[1]
constexpr uint32_t kHashMapScreen               = 0x8646B488u; // joaat("map") — T1[2]
constexpr uint32_t kHashShopMenu                = 0x4CE02008u; // joaat("shop_menu") — T1[20] (unified across Weapon/Gun-Mod, Clothing, Barber, Wardrobe, Tattoo)
// Verified Pause sub-screens (Table 1):
constexpr uint32_t kHashSettingsMenu            = 0x72417E17u; // joaat("settings_menu") — T1[9]
constexpr uint32_t kHashProgress                = 0x40F57733u; // joaat("progress") — T1[25]
constexpr uint32_t kHashHelpMenu                = 0xD18A333Eu; // joaat("help_menu") — T1[7]
constexpr uint32_t kHashBrief                   = 0xB41757A6u; // joaat("brief") — T1[30]
constexpr uint32_t kHashSocialMenu              = 0x96907BFCu; // joaat("social_menu") — T1[19]
constexpr uint32_t kHashSaveLoadMenu            = 0xB16658E1u; // joaat("saveload_menu") — T1[6] (anim/tween only; excluded from PromptHoldTick!)
constexpr uint32_t kHashLobbyMenu               = 0x8BFDEBA1u; // joaat("lobby_menu") — T1[26]
constexpr uint32_t kHashSocialClubFeed          = 0x7B28CD27u; // joaat("social_club_feed") — T1[4]
constexpr uint32_t kHashTaskLog                 = 0xB7B05AC4u; // joaat("task_log") — T1[23]
// Verified hard-excluded screens (Table 1 belt-and-suspenders guards):
constexpr uint32_t kHashAtmScreen               = 0x81B00DFBu; // joaat("atm") — T1[29]
constexpr uint32_t kHashPhotoModeScreen         = 0x440059D3u; // joaat("photo_mode") — T1[32]

// Verified struct offsets (1.0.2.1).
constexpr size_t   kOffHudMgrEntries            = 0x20u; // const HudScreenEntry* sorted 16B entries
constexpr size_t   kOffHudMgrCount              = 0x28u; // uint16_t entry count
constexpr size_t   kOffHudItemFlags             = 0x1Cu; // uint32_t visibility flags (bit 0 = hidden/background [0x04DA4370], bit 1 = force-visible [0x05090400])
constexpr size_t   kOffHudItemSuppressed        = 0x20u; // uint16_t non-zero when suppressed
constexpr size_t   kOffHudItemState             = 0x22u; // uint8_t (0=uninit, 1=closed/idle, 2=visible [0x05229600], 3=closing [0x050BC790])
constexpr size_t   kOffAlertScreenActive        = 0x14u; // uint32_t non-zero when AlertScreen active
constexpr size_t   kOffRepeatTable              = 0x70u; // uint32_t[4] {delay, interval, delay, interval}
constexpr size_t   kOffPromptStartMs            = 0x28u; // uint32_t startMs
constexpr size_t   kOffPromptDurationMs         = 0x30u; // float durationMs
constexpr size_t   kOffPromptEndMs              = 0x38u; // float endMs (IEEE-754 float)

// Verified 1.0.2.1 native hashes.
constexpr uint64_t kNatIsCutscenePlaying        = 0x5729033625EDA6F2ull; // ANIMSCENE::_IS_CUTSCENE_PLAYING ()->b
constexpr uint64_t kNatGetPauseStateFlags       = 0x720E1FEEB8C2F549ull; // MISC::_GET_PAUSE_STATE_FLAGS ()->u8
constexpr uint64_t kNatIsLoadingScreenActive    = 0x6F9A64F38E2B40A7ull; // DLC::GET_IS_LOADING_SCREEN_ACTIVE ()->b
constexpr uint64_t kNatIsInitLoadingActive      = 0x24BA3073F323F757ull; // DLC::GET_IS_INITIAL_LOADING_SCREEN_ACTIVE ()->b
constexpr uint64_t kNatIsScreenFadedOut         = 0x20D007B80AB8D37Full; // CAMERA::IS_SCREEN_FADED_OUT ()->b
constexpr uint64_t kNatIsScreenFadingOut        = 0x184772FFFD0C6410ull; // CAMERA::IS_SCREEN_FADING_OUT ()->b
constexpr uint64_t kNatIsScreenFadingIn         = 0x005D10DBF313339Cull; // CAMERA::IS_SCREEN_FADING_IN ()->b
constexpr uint64_t kNatIsPlayerSwitchInProgress = 0xAD6886E212DF34E0ull; // STREAMING::IS_PLAYER_SWITCH_IN_PROGRESS ()->b
constexpr uint64_t kNatGetPlayerIndex           = 0x26A8372BB81C7A4Full; // PLAYER::GET_PLAYER_INDEX ()->i32
constexpr uint64_t kNatGetMinigameProgress      = 0x1B7E4CAC5E23FB0Full; // PLAYER::_GET_MINIGAME_INTERACTION_PROGRESS (i32)->f32 (-1.0 when idle, >=0 when [playerInfo+0x28]==6)

// Exact prologue bytes verified against 1.0.2.1 game_scarlett_master.exe.
constexpr std::array<uint8_t, 16> kSigRetainedUiAdvance = {
    0x56, 0x57, 0x48, 0x81, 0xEC, 0x88, 0x00, 0x00,
    0x00, 0x48, 0x8D, 0x74, 0x24, 0x2F, 0x48, 0x83
};
constexpr std::array<uint8_t, 16> kSigHudFaderChannels = {
    0x41, 0x57, 0x41, 0x56, 0x56, 0x57, 0x55, 0x53,
    0x48, 0x83, 0xEC, 0x68, 0xC5, 0x78, 0x29, 0x4C
};
constexpr std::array<uint8_t, 16> kSigUiTweenAdvance = {
    0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54,
    0x56, 0x57, 0x55, 0x53, 0x48, 0x81, 0xEC, 0x48
};
constexpr std::array<uint8_t, 16> kSigScaleformOrSmAdvance = {
    0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x30, 0xC5,
    0xF8, 0x29, 0x74, 0x24, 0x20, 0x48, 0x8B, 0xB1
};
constexpr std::array<uint8_t, 16> kSigUiTimerStart = {
    0x56, 0x57, 0x8A, 0x44, 0x24, 0x38, 0x8B, 0x31,
    0x44, 0x8A, 0x59, 0x10, 0x85, 0xF6, 0x74, 0x28
};
constexpr std::array<uint8_t, 16> kSigSetCamActiveWithInterp = {
    0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54,
    0x56, 0x57, 0x55, 0x53, 0x48, 0x83, 0xEC, 0x28
};
constexpr std::array<uint8_t, 16> kSigRenderScriptCams = {
    0x41, 0x56, 0x56, 0x57, 0x55, 0x53, 0x48, 0x83,
    0xEC, 0x40, 0x44, 0x89, 0xC0, 0x40, 0x8A, 0xAC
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
constexpr std::array<uint8_t, 7> kSigGetPauseFlag0 = {
    0x8A, 0x05, 0xDA, 0x19, 0x98, 0x05, 0xC3
};
constexpr std::array<uint8_t, 8> kSigGetPauseFlag1 = {
    0x0F, 0xB6, 0x05, 0xCA, 0x19, 0x98, 0x05, 0xC3
};
constexpr std::array<uint8_t, 11> kSigGetPauseMenuFlag = {
    0x80, 0x3D, 0xD1, 0xAB, 0x4C, 0x02, 0x00, 0x0F, 0x95, 0xC0, 0xC3
};

struct HudScreenEntry {
    uint32_t hash;
    uint32_t pad;
    void*    screen;
};
static_assert(sizeof(HudScreenEntry) == 16u);

using RetainedUiAdvanceFn        = void(__fastcall*)(void* mgr, float dt_sec, uint8_t a3, uint8_t a4, uint64_t a5, uint32_t a6);
using HudFaderChannelsFn         = void(__fastcall*)(void* fader, float dt_sec);
using UiTweenAdvanceFn           = void(__fastcall*)(void* tween_inst, float doc_rate, float override_dt);
using ScaleformOrSmAdvanceFn     = void(__fastcall*)(void* obj, float dt_sec, uint8_t capture_display);
using UiTimerStartFn             = void(__fastcall*)(void* timer, int32_t duration_ms, int32_t p2, uint8_t p3, uint8_t dir);
using SetCamActiveWithInterpFn   = void(__fastcall*)(int32_t cam_to, int32_t cam_from, int32_t duration_ms, int32_t graph_pos, int32_t graph_rot);
using RenderScriptCamsFn         = void(__fastcall*)(uint8_t render, uint8_t ease, int32_t ease_time_ms, uint8_t p3, uint8_t p4, int32_t p5);
using UiInputRepeatTuningFn      = void(__fastcall*)(void* input_mgr);
using UiScrollApplyFn            = int32_t(__fastcall*)(void* scroll_obj, const float* delta_xy);
using PromptHoldTickFn           = int32_t(__fastcall*)(void* prompt, void* ctx);
using HudScreenVisibleFn         = uint8_t(__fastcall*)(const void* entries, uint16_t count, uint32_t screen_hash);
using HudGetItemFn               = const void*(__fastcall*)(const void* screen);
using BetterAtmActiveFn          = bool(__cdecl*)();
using BetterAtmRepeatMsFn        = void(__cdecl*)(uint32_t*, uint32_t*);

vise::Host    g_host{};
vise_handle_t g_hook_retained_ui{};
vise_handle_t g_hook_hud_fader{};
vise_handle_t g_hook_ui_tween{};
vise_handle_t g_hook_scaleform{};
vise_handle_t g_hook_ui_timer{};
vise_handle_t g_hook_shop_cam_interp{};
vise_handle_t g_hook_shop_cam_render{};
vise_handle_t g_hook_input_repeat{};
vise_handle_t g_hook_ui_scroll{};
vise_handle_t g_hook_prompt_hold{};
vise_handle_t g_tick_handle{};

RetainedUiAdvanceFn      g_orig_retained_ui_advance   = nullptr;
HudFaderChannelsFn       g_orig_hud_fader_channels    = nullptr;
UiTweenAdvanceFn         g_orig_ui_tween_advance      = nullptr;
ScaleformOrSmAdvanceFn   g_orig_scaleform_advance     = nullptr;
UiTimerStartFn           g_orig_ui_timer_start        = nullptr;
SetCamActiveWithInterpFn g_orig_set_cam_interp        = nullptr;
RenderScriptCamsFn       g_orig_render_script_cams    = nullptr;
UiInputRepeatTuningFn    g_orig_ui_input_repeat       = nullptr;
UiScrollApplyFn          g_orig_ui_scroll_apply       = nullptr;
PromptHoldTickFn         g_orig_prompt_hold_tick      = nullptr;
HudScreenVisibleFn       g_hud_screen_visible         = nullptr;

std::atomic<uint64_t> g_image_base{0u};
std::atomic<uint64_t> g_image_size{0u};

struct Config {
    std::atomic<bool>     enabled{true};
    std::atomic<int>      toggle_vk{VK_NEXT}; // PageDown (0x22)
    std::atomic<bool>     debug_log{false};
    // Animation / instant-menu layer
    std::atomic<float>    ui_anim_scale{20.0f};
    std::atomic<float>    hud_fade_scale{20.0f};
    std::atomic<float>    max_ui_dt_sec{2.0f};
    std::atomic<bool>     speed_up_hud_fades{false};
    std::atomic<float>    ui_tween_scale{60.0f};
    std::atomic<uint32_t> loop_tween_max_frames{12u};
    std::atomic<uint32_t> scaleform_fast_forward_steps{8u};
    std::atomic<bool>     instant_blur_timer{true};
    // Shop camera blend speedup (strictly shop_menu only)
    std::atomic<float>    shop_cam_blend_scale{0.0f};
    std::atomic<uint32_t> max_shop_cam_blend_ms{0u};
    // Input / scrolling / safe short menu holds
    std::atomic<float>    repeat_delay_scale{0.55f};
    std::atomic<float>    repeat_interval_scale{0.45f};
    std::atomic<uint32_t> min_repeat_delay_ms{100u};
    std::atomic<uint32_t> min_repeat_interval_ms{35u};
    std::atomic<float>    scroll_speed_scale{2.25f};
    std::atomic<float>    menu_hold_scale{0.35f};
    std::atomic<uint32_t> min_hold_ms{100u};
    std::atomic<uint32_t> max_safe_hold_ms{1200u};
};

Config g_cfg{};

// Shutdown & in-flight hook/tick drain guards.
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

// Lock-free state snapshots updated on script tick (default fail-closed until first tick confirms clear).
std::atomic<bool>     g_in_cutscene{true};
std::atomic<bool>     g_in_photo_mode_tick{true};
std::atomic<bool>     g_in_loading_or_fade{true};
std::atomic<bool>     g_in_minigame{false};
std::atomic<bool>     g_is_game_paused{false};
std::atomic<bool>     g_atm_ui_active{false};
std::atomic<uint64_t> g_ui_frame_counter{0u};

// BetterAtm coordination state polled ONLY on script tick (throttled ~250ms, pinned via GetModuleHandleExW).
std::atomic<bool>     g_better_atm_ext_active{false};
std::atomic<uint32_t> g_better_atm_repeat_delay_ms{0u};
std::atomic<uint32_t> g_better_atm_repeat_interval_ms{0u};
uint64_t              g_last_atm_probe_ms = 0u;
bool                  g_prev_loading_screen = false;

// Cached UiInputMgr pointer & vanilla repeat tuning serialized by g_repeat_mutex.
std::mutex            g_repeat_mutex;
std::atomic<void*>    g_ui_input_mgr{nullptr};
std::atomic<uint32_t> g_vanilla_repeat_delay_ms{0u};
std::atomic<uint32_t> g_vanilla_repeat_interval_ms{0u};
uint32_t              g_last_expected_repeat_delay_ms    = 0u;
uint32_t              g_last_expected_repeat_interval_ms = 0u;
std::atomic<uint8_t>  g_repeat_applied_mode{0u}; // 0=vanilla, 1=snappy, 2=atm_calm

// Hotkey polling state.
std::atomic<uint64_t> g_last_key_poll_ms{0u};
std::atomic<bool>     g_toggle_was_down{false};

// Anti-strobe tracker for looping CoreUI tweens.
constexpr size_t kTweenTrackSlots = 64u;
struct TweenTrackEntry {
    void*    tween_inst   = nullptr;
    uint64_t last_frame   = 0u;
    uint32_t streak       = 0u;
};
std::mutex                                     g_tween_mutex;
std::array<TweenTrackEntry, kTweenTrackSlots>  g_tween_table{};

// Anti-strobe burst tracker for ScaleformOrSM_Advance (resets cleanly on menu open/close,
// screen-mask switch, or any fresh CoreUI tween burst; drops idle looping Scaleform movies
// back to 1.0x vanilla rate instead of running 7 extra sub-steps every idle frame).
constexpr size_t kScaleformTrackSlots = 64u;
struct ScaleformTrackEntry {
    void*    obj        = nullptr;
    uint64_t last_frame = 0u;
    uint32_t streak     = 0u;
    uint64_t epoch      = 0u;
};
std::mutex                                         g_scaleform_mutex;
std::array<ScaleformTrackEntry, kScaleformTrackSlots> g_scaleform_table{};
std::atomic<uint64_t>                              g_scaleform_burst_epoch{1u};
std::atomic<uint32_t>                              g_last_menu_screen_mask{0u};
std::atomic<bool>                                  g_was_menu_active{false};
std::atomic<uint64_t>                              g_skipped_loop_scaleform{0u};

// Ring buffer tracking already-shortened (prompt, startMs) hold initiations.
constexpr size_t kHoldTrackSize = 16u;
struct HoldTrackEntry {
    void*    prompt   = nullptr;
    uint32_t start_ms = 0u;
};
std::mutex                                  g_hold_mutex;
std::array<HoldTrackEntry, kHoldTrackSize>  g_hold_ring{};
size_t                                      g_hold_next = 0u;

// Telemetry counters.
std::atomic<uint64_t> g_scaled_ui_frames{0u};
std::atomic<uint64_t> g_scaled_fader_frames{0u};
std::atomic<uint64_t> g_scaled_tween_calls{0u};
std::atomic<uint64_t> g_skipped_loop_tweens{0u};
std::atomic<uint64_t> g_fast_scaleform_calls{0u};
std::atomic<uint64_t> g_instant_blur_starts{0u};
std::atomic<uint64_t> g_snapped_shop_cams{0u};
std::atomic<uint64_t> g_tuned_repeat_calls{0u};
std::atomic<uint64_t> g_scaled_scroll_calls{0u};
std::atomic<uint64_t> g_shortened_holds{0u};

uint64_t g_last_summary_ms = 0u;
uint64_t g_last_sum_total  = 0u;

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

    canonical_out = "PAGEDOWN (fallback)";
    return VK_NEXT;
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
    const float    ui_anim_scale  = read_ini_float(ini_path, L"Animation", L"UiAnimScale", 20.0f, 1.0f, 100.0f);
    const float    hud_fade_scale = read_ini_float(ini_path, L"Animation", L"HudFadeScale", 20.0f, 1.0f, 100.0f);
    const float    max_ui_dt      = read_ini_float(ini_path, L"Animation", L"MaxUiDtSec", 2.0f, 0.03f, 5.0f);
    const bool     speed_fades    = GetPrivateProfileIntW(L"Animation", L"SpeedUpHudFades", 0, ini_path.c_str()) != 0;
    const float    tween_scale    = read_ini_float(ini_path, L"Animation", L"UiTweenScale", 60.0f, 1.0f, 120.0f);
    const uint32_t loop_max_f     = read_ini_u32(ini_path, L"Animation", L"LoopTweenMaxFrames", 12u, 2u, 60u);
    const uint32_t sf_steps       = read_ini_u32(ini_path, L"Animation", L"ScaleformFastForwardSteps", 8u, 1u, 24u);
    const bool     inst_blur      = GetPrivateProfileIntW(L"Animation", L"InstantBlurTimer", 1, ini_path.c_str()) != 0;
    const float    shop_cam_sc    = read_ini_float(ini_path, L"ShopCamera", L"ShopCamBlendScale", 0.0f, 0.0f, 1.0f);
    const uint32_t max_shop_cam   = read_ini_u32(ini_path, L"ShopCamera", L"MaxShopCamBlendMs", 0u, 0u, 1000u);
    const float    rep_delay_sc   = read_ini_float(ini_path, L"Input", L"RepeatDelayScale", 0.55f, 0.20f, 1.0f);
    const float    rep_int_sc     = read_ini_float(ini_path, L"Input", L"RepeatIntervalScale", 0.45f, 0.20f, 1.0f);
    const uint32_t min_rep_delay  = read_ini_u32(ini_path, L"Input", L"MinRepeatDelayMs", 100u, 50u, 500u);
    const uint32_t min_rep_int    = read_ini_u32(ini_path, L"Input", L"MinRepeatIntervalMs", 35u, 20u, 250u);
    const float    scroll_scale   = read_ini_float(ini_path, L"Input", L"ScrollSpeedScale", 2.25f, 1.0f, 5.0f);
    const float    hold_scale     = read_ini_float(ini_path, L"Hold", L"MenuHoldScale", 0.35f, 0.15f, 1.0f);
    const uint32_t min_hold_ms    = read_ini_u32(ini_path, L"Hold", L"MinHoldMs", 100u, 50u, 600u);
    const uint32_t max_safe_hold  = read_ini_u32(ini_path, L"Hold", L"MaxSafeHoldMs", 1200u, 300u, 1500u);

    wchar_t key_w[64] = {};
    GetPrivateProfileStringW(L"General", L"ToggleKey", L"PAGEDOWN", key_w, static_cast<DWORD>(std::size(key_w)), ini_path.c_str());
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
    g_cfg.ui_tween_scale.store(tween_scale, std::memory_order_relaxed);
    g_cfg.loop_tween_max_frames.store(loop_max_f, std::memory_order_relaxed);
    g_cfg.scaleform_fast_forward_steps.store(sf_steps, std::memory_order_relaxed);
    g_cfg.instant_blur_timer.store(inst_blur, std::memory_order_relaxed);
    g_cfg.shop_cam_blend_scale.store(shop_cam_sc, std::memory_order_relaxed);
    g_cfg.max_shop_cam_blend_ms.store(max_shop_cam, std::memory_order_relaxed);
    g_cfg.repeat_delay_scale.store(rep_delay_sc, std::memory_order_relaxed);
    g_cfg.repeat_interval_scale.store(rep_int_sc, std::memory_order_relaxed);
    g_cfg.min_repeat_delay_ms.store(min_rep_delay, std::memory_order_relaxed);
    g_cfg.min_repeat_interval_ms.store(min_rep_int, std::memory_order_relaxed);
    g_cfg.scroll_speed_scale.store(scroll_scale, std::memory_order_relaxed);
    g_cfg.menu_hold_scale.store(hold_scale, std::memory_order_relaxed);
    g_cfg.min_hold_ms.store(min_hold_ms, std::memory_order_relaxed);
    g_cfg.max_safe_hold_ms.store(max_safe_hold, std::memory_order_relaxed);

    log_line(VISE_LOG_INFO, true,
             "config: Enabled=%d ToggleKey=%s(0x%02X) Anim=%.1fx Fade=%.1fx(menuOnly=%d) MaxDt=%.2f Tween=%.1fx(loop<=%u) SFSteps=%u Blur=%d ShopCam=%.2f(max=%ums) Rep=%.2f/%.2f(min=%u/%ums) Scroll=%.2fx Hold=%.2f(min=%u maxSafe=%ums) Debug=%d",
             enabled ? 1 : 0, key_label.c_str(), vk,
             static_cast<double>(ui_anim_scale), static_cast<double>(hud_fade_scale), speed_fades ? 1 : 0,
             static_cast<double>(max_ui_dt),
             static_cast<double>(tween_scale), loop_max_f, sf_steps, inst_blur ? 1 : 0,
             static_cast<double>(shop_cam_sc), max_shop_cam,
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

// ---- BetterAtm coordination & live repeat-table sync ------------------------------------------

bool is_hud_screen_visible(uint32_t screen_hash);
bool is_hard_excluded();
bool is_menu_screen_active();
void clear_transient_caches();

struct PinnedModule {
    HMODULE handle = nullptr;
    explicit PinnedModule(const wchar_t* name) noexcept
    {
        if (!GetModuleHandleExW(0u, name, &handle)) {
            handle = nullptr;
        }
    }
    ~PinnedModule() noexcept
    {
        if (handle) {
            FreeLibrary(handle);
        }
    }
    PinnedModule(const PinnedModule&) = delete;
    PinnedModule& operator=(const PinnedModule&) = delete;
    explicit operator bool() const noexcept { return handle != nullptr; }
};

// Called ONLY on on_script_tick (throttled ~250ms for the pinned BetterAtm.asi probe).
// UI hooks never touch the OS module loader lock — they read cached g_atm_ui_active + cheap HUD check.
void poll_atm_active_on_tick(uint64_t now_ms)
{
    if (g_last_atm_probe_ms == 0u || (now_ms - g_last_atm_probe_ms) >= 250u) {
        g_last_atm_probe_ms = now_ms;
        bool     ext_active = false;
        uint32_t rep_delay  = 0u;
        uint32_t rep_int    = 0u;
        if (PinnedModule atm_mod(L"BetterAtm.asi"); atm_mod) {
            if (FARPROC proc = GetProcAddress(atm_mod.handle, "BetterAtm_IsAtmUiActive")) {
                auto* active_fn = reinterpret_cast<BetterAtmActiveFn>(proc);
                ext_active = active_fn();
            }
            if (FARPROC rproc = GetProcAddress(atm_mod.handle, "BetterAtm_GetAtmRepeatMs")) {
                auto* repeat_fn = reinterpret_cast<BetterAtmRepeatMsFn>(rproc);
                uint32_t d = 0u;
                uint32_t i = 0u;
                repeat_fn(&d, &i);
                if (d > 0u && i > 0u) {
                    rep_delay = std::clamp(d, 100u, 1000u);
                    rep_int   = std::clamp(i, 60u, 600u);
                }
            }
        }
        g_better_atm_ext_active.store(ext_active, std::memory_order_relaxed);
        g_better_atm_repeat_delay_ms.store(rep_delay, std::memory_order_relaxed);
        g_better_atm_repeat_interval_ms.store(rep_int, std::memory_order_relaxed);
    }

    // Always exclude GTA VI's native ATM screen (0x81B00DFB = joaat("atm")) when visible (state==2).
    const bool active = g_better_atm_ext_active.load(std::memory_order_relaxed) ||
                        is_hud_screen_visible(kHashAtmScreen);
    g_atm_ui_active.store(active, std::memory_order_relaxed);
}

inline bool is_atm_ui_active_fast()
{
    return g_atm_ui_active.load(std::memory_order_relaxed) ||
           is_hud_screen_visible(kHashAtmScreen);
}

void clear_ui_input_mgr_locked()
{
    g_ui_input_mgr.store(nullptr, std::memory_order_release);
    g_vanilla_repeat_delay_ms.store(0u, std::memory_order_relaxed);
    g_vanilla_repeat_interval_ms.store(0u, std::memory_order_relaxed);
    g_last_expected_repeat_delay_ms    = 0u;
    g_last_expected_repeat_interval_ms = 0u;
    g_repeat_applied_mode.store(0u, std::memory_order_relaxed);
}

bool verify_ui_input_mgr_table_locked(void* mgr, uint32_t orig_delay, uint32_t orig_interval)
{
    std::array<uint32_t, 4> cur_table{};
    if (!safe_read_pod(reinterpret_cast<uint64_t>(mgr) + kOffRepeatTable, cur_table))
        return false;
    const bool matches_expected =
        g_last_expected_repeat_delay_ms > 0u &&
        g_last_expected_repeat_interval_ms > 0u &&
        cur_table[0] == g_last_expected_repeat_delay_ms &&
        cur_table[1] == g_last_expected_repeat_interval_ms &&
        cur_table[2] == g_last_expected_repeat_delay_ms &&
        cur_table[3] == g_last_expected_repeat_interval_ms;
    const bool matches_vanilla =
        cur_table[0] == orig_delay &&
        cur_table[1] == orig_interval &&
        cur_table[2] == orig_delay &&
        cur_table[3] == orig_interval;
    return matches_expected || matches_vanilla;
}

uint8_t compute_want_repeat_mode()
{
    const bool atm_active = is_atm_ui_active_fast();
    if (atm_active) {
        const bool     ext_active = g_better_atm_ext_active.load(std::memory_order_relaxed);
        const uint32_t cached_d   = g_better_atm_repeat_delay_ms.load(std::memory_order_relaxed);
        const uint32_t cached_i   = g_better_atm_repeat_interval_ms.load(std::memory_order_relaxed);
        return (ext_active && cached_d > 0u && cached_i > 0u) ? 2u : 0u;
    }
    const bool enabled = g_cfg.enabled.load(std::memory_order_relaxed);
    // Strict narrow gating (Rule 1): snappy repeat applies ONLY while a safe menu/map/shop
    // screen is active; freeroam, phone, Photo Mode, and AlertScreens stay 100% vanilla (mode 0).
    const bool menu_snappy = enabled && !is_hard_excluded() && is_menu_screen_active();
    return menu_snappy ? 1u : 0u;
}

void apply_ui_input_repeat_mode_locked(uint8_t want_mode)
{
    if (g_shutting_down.load(std::memory_order_acquire))
        return;

    void* mgr = g_ui_input_mgr.load(std::memory_order_acquire);
    const uint32_t orig_delay    = g_vanilla_repeat_delay_ms.load(std::memory_order_relaxed);
    const uint32_t orig_interval = g_vanilla_repeat_interval_ms.load(std::memory_order_relaxed);
    if (!mgr || orig_delay == 0u || orig_interval == 0u)
        return;

    if (want_mode == g_repeat_applied_mode.load(std::memory_order_relaxed))
        return;

    // Sanity-check [mgr+0x70] still matches our expected prior or vanilla repeat pair
    // before mutating (fail-closed if UiInputMgr was unexpectedly reallocated).
    if (!verify_ui_input_mgr_table_locked(mgr, orig_delay, orig_interval)) {
        log_line(VISE_LOG_WARN, false,
                 "UiInputMgr+0x70 repeat table sanity check failed — detaching repeat tuner safely");
        clear_ui_input_mgr_locked();
        return;
    }

    std::array<uint32_t, 4> table{};
    if (want_mode == 1u) {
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
        table = { new_delay, new_interval, new_delay, new_interval };
    } else if (want_mode == 2u) {
        const bool     ext_active = g_better_atm_ext_active.load(std::memory_order_relaxed);
        const uint32_t cached_d   = g_better_atm_repeat_delay_ms.load(std::memory_order_relaxed);
        const uint32_t cached_i   = g_better_atm_repeat_interval_ms.load(std::memory_order_relaxed);
        const bool     use_atm    = ext_active && cached_d > 0u && cached_i > 0u;
        const uint32_t d = use_atm ? cached_d : orig_delay;
        const uint32_t i = use_atm ? cached_i : orig_interval;
        table = { d, i, d, i };
    } else {
        table = { orig_delay, orig_interval, orig_delay, orig_interval };
    }

    if (safe_write_pod(reinterpret_cast<uint64_t>(mgr) + kOffRepeatTable, table)) {
        g_last_expected_repeat_delay_ms    = table[0];
        g_last_expected_repeat_interval_ms = table[1];
        g_repeat_applied_mode.store(want_mode, std::memory_order_relaxed);
    }
}

void restore_vanilla_ui_input_repeat()
{
    std::lock_guard<std::mutex> lock(g_repeat_mutex);
    apply_ui_input_repeat_mode_locked(0u);
}

void sync_ui_input_repeat_table()
{
    if (g_shutting_down.load(std::memory_order_acquire) ||
        !g_ui_input_mgr.load(std::memory_order_acquire)) {
        return;
    }
    // Fast-path return on steady-state frames (avoids per-frame mutex contention).
    if (compute_want_repeat_mode() == g_repeat_applied_mode.load(std::memory_order_relaxed)) {
        return;
    }
    std::lock_guard<std::mutex> lock(g_repeat_mutex);
    if (g_shutting_down.load(std::memory_order_acquire) ||
        !g_ui_input_mgr.load(std::memory_order_acquire)) {
        return;
    }
    // Recompute desired mode inside g_repeat_mutex to prevent TOCTOU races across
    // script tick, UI thread, and live PageDown toggle.
    const uint8_t want_mode = compute_want_repeat_mode();
    apply_ui_input_repeat_mode_locked(want_mode);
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
        if (!next) {
            clear_transient_caches();
        }
        sync_ui_input_repeat_table();
        log_line(VISE_LOG_INFO, true, "live toggle -> %s", next ? "ENABLED" : "DISABLED");
    }
}

// ---- UI state guards (strictly excluding loading, fades, cutscenes, Photo Mode & AlertScreen) -

bool is_in_cutscene_or_photo_mode()
{
    if (g_in_cutscene.load(std::memory_order_relaxed))
        return true;
    if (g_in_photo_mode_tick.load(std::memory_order_relaxed))
        return true;
    const uint64_t img_base = g_image_base.load(std::memory_order_acquire);
    if (img_base == 0u)
        return true;
    uint8_t photo_flags = 0u;
    if (!safe_read_pod(img_base + kRvaPhotoModeFlags, photo_flags) || (photo_flags & 0x20u) != 0u)
        return true;
    if (is_hud_screen_visible(kHashPhotoModeScreen))
        return true;
    return false;
}

bool is_alert_screen_active()
{
    const uint64_t img_base = g_image_base.load(std::memory_order_acquire);
    if (img_base == 0u)
        return true; // fail-safe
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

bool is_hard_excluded()
{
    return g_in_loading_or_fade.load(std::memory_order_relaxed) ||
           g_in_minigame.load(std::memory_order_relaxed) ||
           is_in_cutscene_or_photo_mode() ||
           is_alert_screen_active();
}

const void* find_hud_screen_obj(uint32_t screen_hash)
{
    const uint64_t img_base = g_image_base.load(std::memory_order_acquire);
    if (img_base == 0u)
        return nullptr;
    const uint8_t* hud_mgr = nullptr;
    if (!safe_read_pod(img_base + kRvaHudMgrPtr, hud_mgr) || !hud_mgr)
        return nullptr;
    const uint64_t hm_addr = reinterpret_cast<uint64_t>(hud_mgr);
    const HudScreenEntry* entries = nullptr;
    uint16_t count = 0u;
    if (!safe_read_pod(hm_addr + kOffHudMgrEntries, entries) ||
        !safe_read_pod(hm_addr + kOffHudMgrCount, count) ||
        !entries || count == 0u || count > 2048u) {
        return nullptr;
    }

    const uint64_t entries_addr = reinterpret_cast<uint64_t>(entries);
    // Binary search matching HudScreenVisible (0x000E87B0).
    size_t lo = 0u;
    size_t hi = count;
    while (lo < hi) {
        const size_t mid = lo + ((hi - lo) >> 1u);
        HudScreenEntry mid_entry{};
        if (!safe_read_pod(entries_addr + mid * sizeof(HudScreenEntry), mid_entry))
            return nullptr;
        if (mid_entry.hash < screen_hash) {
            lo = mid + 1u;
        } else {
            hi = mid;
        }
    }
    if (lo < count) {
        HudScreenEntry entry{};
        if (safe_read_pod(entries_addr + lo * sizeof(HudScreenEntry), entry) && entry.hash == screen_hash) {
            return entry.screen;
        }
    }
    return nullptr;
}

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
    if (!is_canonical_user_addr(reinterpret_cast<uint64_t>(entries), static_cast<size_t>(count) * sizeof(HudScreenEntry)))
        return false;
    return hud_vis_fn(entries, count, screen_hash) != 0u;
}

// Matches engine HudScreenStateGe2 (0x0006E640 -> 0x04E236F0: cmp cl, 2; setae al):
// state >= 2 (visible/active/closing) with suppressed == 0. State 1 is registered-idle/closed!
bool is_hud_screen_active_or_transitioning(uint32_t screen_hash)
{
    if (is_hud_screen_visible(screen_hash))
        return true;
    const uint64_t img_base = g_image_base.load(std::memory_order_acquire);
    const uint64_t img_size = g_image_size.load(std::memory_order_acquire);
    if (img_base == 0u || img_size == 0u)
        return false;
    const void* screen = find_hud_screen_obj(screen_hash);
    if (!screen)
        return false;
    const uint64_t* vtbl = nullptr;
    if (!safe_read_pod(reinterpret_cast<uint64_t>(screen), vtbl) || !vtbl)
        return false;
    uint64_t get_item_addr = 0u; // vtbl[5] (+0x28)
    if (!safe_read_pod(reinterpret_cast<uint64_t>(vtbl) + 5u * sizeof(uint64_t), get_item_addr))
        return false;
    const uint8_t* item = nullptr;
    if (get_item_addr == img_base + kRvaHudScreenDefaultGetItem) {
        item = static_cast<const uint8_t*>(screen) + 0x18u;
    } else if (get_item_addr >= img_base && (get_item_addr - img_base) < img_size) {
        item = static_cast<const uint8_t*>(reinterpret_cast<HudGetItemFn>(get_item_addr)(screen));
    } else {
        return false;
    }
    if (!item)
        return false;
    const uint64_t item_addr = reinterpret_cast<uint64_t>(item);
    uint32_t flags1C    = 1u;
    uint16_t suppressed = 1u;
    uint8_t  state      = 0u;
    if (!safe_read_pod(item_addr + kOffHudItemFlags, flags1C) ||
        !safe_read_pod(item_addr + kOffHudItemSuppressed, suppressed) ||
        !safe_read_pod(item_addr + kOffHudItemState, state)) {
        return false;
    }
    // Match engine HudVisibility (0x052295A0 -> 0x04DA4370 & 0x05090400):
    // bit 0 of [item+0x1C] marks a hidden/backgrounded cached screen (unless bit 1 forces visible).
    // Ignoring flags1C caused cached closed screens in state>=2 to trigger SnappyMenus continuously
    // during freeroam gameplay and minigames (e.g. bank safe keypad).
    const bool visible_flag = ((flags1C & 1u) == 0u) || ((flags1C & 2u) != 0u);
    return suppressed == 0u && state >= 2u && visible_flag;
}

// Live pause check reading engine pause globals (0x07446278 / 0x0ABBE2E0 / 0x0ABBE2E1) directly
// so Pause sub-screen gating remains accurate even while GTA VI suspends script ticks during Pause Menu.
bool is_game_paused_live()
{
    if (is_in_cutscene_or_photo_mode()) {
        return false;
    }
    const uint64_t img_base = g_image_base.load(std::memory_order_acquire);
    if (img_base != 0u) {
        uint8_t pm = 0u;
        uint8_t p0 = 0u;
        uint8_t p1 = 0u;
        if (safe_read_pod(img_base + kRvaPauseMenuFlag, pm) &&
            safe_read_pod(img_base + kRvaPauseFlag0, p0) &&
            safe_read_pod(img_base + kRvaPauseFlag1, p1)) {
            return (pm != 0u) || (p0 != 0u) || (p1 != 0u);
        }
    }
    return g_is_game_paused.load(std::memory_order_relaxed);
}

// Safe non-destructive menu screens where short PromptHoldTick holds (<= MaxSafeHoldMs) may be shortened.
// Intentionally excludes saveload_menu (0xB16658E1) so save overwrite/delete holds stay 100% vanilla
// even while parent pause_menu (0x01C46AD2) remains visible underneath.
// Pause, Map, and all Pause sub-screens are strictly gated on live pause state so cached/closed
// HUD screens can NEVER keep SnappyMenus active during unpaused freeroam gameplay.
bool is_menu_or_shop_visible()
{
    if (is_hud_screen_visible(kHashSaveLoadMenu)) {
        return false;
    }
    if (is_hud_screen_visible(kHashShopMenu)) {
        return true;
    }
    if (!is_game_paused_live()) {
        return false;
    }
    return is_hud_screen_visible(kHashPauseMenu) ||
           is_hud_screen_visible(kHashMapScreen) ||
           is_hud_screen_visible(kHashSettingsMenu) ||
           is_hud_screen_visible(kHashProgress) ||
           is_hud_screen_visible(kHashHelpMenu) ||
           is_hud_screen_visible(kHashBrief) ||
           is_hud_screen_visible(kHashSocialMenu);
}

// Compute a compact bitmask of currently active menu/shop screens so switching between Pause,
// Map, Settings, Progress, etc. refreshes the Scaleform transition burst cleanly.
uint32_t compute_active_menu_screen_mask()
{
    uint32_t mask = 0u;
    if (is_hud_screen_visible(kHashShopMenu)) {
        mask |= (1u << 0u);
    }
    if (!is_game_paused_live()) {
        return mask;
    }
    if (is_hud_screen_active_or_transitioning(kHashPauseMenu)) mask |= (1u << 1u);
    if (is_hud_screen_active_or_transitioning(kHashMapScreen)) mask |= (1u << 2u);
    if (is_hud_screen_visible(kHashSettingsMenu))              mask |= (1u << 3u);
    if (is_hud_screen_visible(kHashProgress))                  mask |= (1u << 4u);
    if (is_hud_screen_visible(kHashHelpMenu))                  mask |= (1u << 5u);
    if (is_hud_screen_visible(kHashBrief))                     mask |= (1u << 6u);
    if (is_hud_screen_visible(kHashSocialMenu))                mask |= (1u << 7u);
    if (is_hud_screen_visible(kHashSaveLoadMenu))              mask |= (1u << 8u);
    if (is_hud_screen_visible(kHashLobbyMenu))                 mask |= (1u << 9u);
    if (is_hud_screen_visible(kHashSocialClubFeed))            mask |= (1u << 10u);
    if (is_hud_screen_visible(kHashTaskLog))                   mask |= (1u << 11u);
    return mask;
}

// All verified safe menu/map/shop/Pause sub-screens.
// Live-world shop_menu requires strict state == 2 visible (never lingering state == 3 closing/cached).
// Pause, Map, and all Pause sub-screens additionally require active live game pause so cached
// or background HUD screens can NEVER fire during unpaused freeroam or gameplay minigames.
bool is_menu_screen_active()
{
    if (is_hud_screen_visible(kHashShopMenu)) {
        return true;
    }
    if (!is_game_paused_live()) {
        return false;
    }
    return is_hud_screen_active_or_transitioning(kHashPauseMenu) ||
           is_hud_screen_active_or_transitioning(kHashMapScreen) ||
           is_hud_screen_visible(kHashSettingsMenu) ||
           is_hud_screen_visible(kHashProgress) ||
           is_hud_screen_visible(kHashHelpMenu) ||
           is_hud_screen_visible(kHashBrief) ||
           is_hud_screen_visible(kHashSocialMenu) ||
           is_hud_screen_visible(kHashSaveLoadMenu) ||
           is_hud_screen_visible(kHashLobbyMenu) ||
           is_hud_screen_visible(kHashSocialClubFeed) ||
           is_hud_screen_visible(kHashTaskLog);
}

bool is_shop_menu_active()
{
    return is_hud_screen_visible(kHashShopMenu);
}

// True while the Map screen (0x8646B488) is opening/loading or closing during live pause
// (state >= 2, NOT yet settled at state == 2 visible). Gating on is_game_paused_live() prevents
// a cached closed Map screen from ever blocking live-world shop_menu after exiting Map.
bool is_map_transitioning()
{
    return is_game_paused_live() &&
           is_hud_screen_active_or_transitioning(kHashMapScreen) &&
           !is_hud_screen_visible(kHashMapScreen);
}

bool is_caller_in_range(uint64_t ret_addr, uint64_t rva_start, uint64_t rva_end)
{
    const uint64_t img_base = g_image_base.load(std::memory_order_acquire);
    const uint64_t img_size = g_image_size.load(std::memory_order_acquire);
    if (img_base == 0u || ret_addr < img_base || (ret_addr - img_base) >= img_size)
        return false;
    const uint64_t rva = ret_addr - img_base;
    return rva >= rva_start && rva <= rva_end;
}

void clear_transient_caches()
{
    {
        std::lock_guard<std::mutex> lock(g_tween_mutex);
        g_tween_table = {};
    }
    {
        std::lock_guard<std::mutex> lock(g_scaleform_mutex);
        g_scaleform_table = {};
    }
    {
        std::lock_guard<std::mutex> lock(g_hold_mutex);
        g_hold_ring = {};
        g_hold_next = 0u;
    }
    g_last_menu_screen_mask.store(0u, std::memory_order_relaxed);
    g_scaleform_burst_epoch.fetch_add(1u, std::memory_order_relaxed);
}

// ---- Script-tick observer (cutscene, Photo Mode, loading/fade, ATM coordination) --------------

bool invoke_bool_0(uint64_t hash, bool fallback)
{
    if (!g_host)
        return fallback;
    vise::NativeCall nc{};
    if (g_host.invoke_native(hash, nc) != VISE_OK)
        return fallback;
    return nc.return_bool();
}

void VISE_CALL on_script_tick(void* /*user*/, double /*dt_seconds*/)
{
    ActiveTickScope tick_scope;
    if (g_shutting_down.load(std::memory_order_acquire))
        return;

    const uint64_t now_ms = GetTickCount64();

    poll_toggle_hotkey();
    poll_atm_active_on_tick(now_ms);

    // Fail-closed: if invoke_native fails or host is absent, treat cutscene/photo/loading as active.
    const bool cutscene = invoke_bool_0(kNatIsCutscenePlaying, true);
    g_in_cutscene.store(cutscene, std::memory_order_relaxed);

    bool photo_mode_tick = true;
    bool game_paused     = false;
    uint32_t pause_flags = 0u;
    if (g_host) {
        vise::NativeCall pause{};
        if (g_host.invoke_native(kNatGetPauseStateFlags, pause) == VISE_OK) {
            pause_flags     = pause.return_u32();
            photo_mode_tick = (pause_flags & 0x80u) != 0u;
            game_paused     = ((pause_flags & 0x07u) != 0u) && !photo_mode_tick;
        }
    }
    g_in_photo_mode_tick.store(photo_mode_tick, std::memory_order_relaxed);
    g_is_game_paused.store(game_paused, std::memory_order_relaxed);

    // Explicit gameplay minigame exclusion (bank safe keypad, lockpicking, hacking, terminals):
    // PLAYER::_GET_MINIGAME_INTERACTION_PROGRESS (0x04516E20) is pure read-only and returns
    // >= 0.0f when [playerInfo + 0x28] == 6 (active minigame), or -1.0f when idle.
    bool in_minigame = false;
    if (g_host && !game_paused) {
        vise::NativeCall pid_call{};
        if (g_host.invoke_native(kNatGetPlayerIndex, pid_call) == VISE_OK) {
            const int32_t player_idx = pid_call.return_i32();
            if (player_idx >= 0) {
                vise::NativeCall mg_call{};
                mg_call.push_i32(player_idx);
                if (g_host.invoke_native(kNatGetMinigameProgress, mg_call) == VISE_OK) {
                    const float prog = mg_call.return_f32();
                    in_minigame = std::isfinite(prog) && prog >= 0.0f;
                }
            }
        }
    }
    g_in_minigame.store(in_minigame, std::memory_order_relaxed);

    const bool loading_screen =
        invoke_bool_0(kNatIsLoadingScreenActive, true) ||
        invoke_bool_0(kNatIsInitLoadingActive, true);
    const bool loading_or_fade =
        loading_screen ||
        invoke_bool_0(kNatIsScreenFadedOut, true) ||
        invoke_bool_0(kNatIsScreenFadingOut, true) ||
        invoke_bool_0(kNatIsScreenFadingIn, true) ||
        invoke_bool_0(kNatIsPlayerSwitchInProgress, true);

    if (loading_screen && !g_prev_loading_screen) {
        // Restore vanilla repeat cadence on loading screen while retaining g_ui_input_mgr
        // (UiInputRepeatTuning runs once at boot and is not re-invoked on save reload).
        restore_vanilla_ui_input_repeat();
    }
    g_prev_loading_screen = loading_screen;

    const bool prev_loading = g_in_loading_or_fade.exchange(loading_or_fade, std::memory_order_relaxed);
    if (loading_or_fade && !prev_loading) {
        clear_transient_caches();
    }

    sync_ui_input_repeat_table();

    // Periodic 300s changed-only counter summary (survives TerminateProcess exits).
    if (g_last_summary_ms == 0u) {
        g_last_summary_ms = now_ms;
    } else if ((now_ms - g_last_summary_ms) >= 300000u) {
        g_last_summary_ms = now_ms;
        const uint64_t ui    = g_scaled_ui_frames.load(std::memory_order_relaxed);
        const uint64_t tw    = g_scaled_tween_calls.load(std::memory_order_relaxed);
        const uint64_t sf    = g_fast_scaleform_calls.load(std::memory_order_relaxed);
        const uint64_t blur  = g_instant_blur_starts.load(std::memory_order_relaxed);
        const uint64_t cam   = g_snapped_shop_cams.load(std::memory_order_relaxed);
        const uint64_t scr   = g_scaled_scroll_calls.load(std::memory_order_relaxed);
        const uint64_t holds = g_shortened_holds.load(std::memory_order_relaxed);
        const uint64_t total = ui + tw + sf + blur + cam + scr + holds;
        if (total != g_last_sum_total) {
            g_last_sum_total = total;
            log_line(VISE_LOG_INFO, false,
                     "periodic summary: ui=%llu tween=%llu sf=%llu blur=%llu shopCam=%llu scroll=%llu holds=%llu",
                     static_cast<unsigned long long>(ui),
                     static_cast<unsigned long long>(tw),
                     static_cast<unsigned long long>(sf),
                     static_cast<unsigned long long>(blur),
                     static_cast<unsigned long long>(cam),
                     static_cast<unsigned long long>(scr),
                     static_cast<unsigned long long>(holds));
        }
    }
}

// ---- Hook 1: RetainedUI_Advance (RVA 0x0526ACF0) ----------------------------------------------
// Tracks the active RetainedUI_Advance bucket (a3 == 1 gameplay HUD vs a3 == 2 menu/frontend)
// on the current thread so nested UiTween_Advance / ScaleformOrSM_Advance calls from bucket 1
// are NEVER accelerated even while a live-world menu like shop_menu is open.

thread_local uint8_t tl_retained_ui_bucket = 0u;

struct RetainedUiBucketGuard {
    uint8_t prev;
    explicit RetainedUiBucketGuard(uint8_t bucket) noexcept : prev(tl_retained_ui_bucket)
    {
        tl_retained_ui_bucket = bucket;
    }
    ~RetainedUiBucketGuard() noexcept
    {
        tl_retained_ui_bucket = prev;
    }
    RetainedUiBucketGuard(const RetainedUiBucketGuard&) = delete;
    RetainedUiBucketGuard& operator=(const RetainedUiBucketGuard&) = delete;
};

void __fastcall detour_retained_ui_advance(void* mgr, float dt_sec, uint8_t a3, uint8_t a4,
                                           uint64_t a5, uint32_t a6)
{
    ActiveHookScope hook_scope;
    const auto orig_fn = std::atomic_ref<RetainedUiAdvanceFn>(g_orig_retained_ui_advance).load(std::memory_order_acquire);
    if (!orig_fn)
        return;

    if (g_shutting_down.load(std::memory_order_acquire)) {
        orig_fn(mgr, dt_sec, a3, a4, a5, a6);
        return;
    }

    g_ui_frame_counter.fetch_add(1u, std::memory_order_relaxed);
    poll_toggle_hotkey();
    sync_ui_input_repeat_table();

    // Strictly menu-only AND strictly bucket a3 == 2 (frontend/menu documents; binary-verified
    // in 0x0526AD70: a3 == 1 is gameplay HUD bucket [0..[rbx+0x1414]) and must NEVER be scaled
    // even while a live-world menu like shop_menu is open).
    if (a3 == 2u) {
        const uint32_t screen_mask = compute_active_menu_screen_mask();
        const bool menu_active = (screen_mask != 0u);
        const bool was_menu = g_was_menu_active.exchange(menu_active, std::memory_order_relaxed);
        if (!menu_active && was_menu) {
            clear_transient_caches();
        } else if (menu_active) {
            const uint32_t prev_mask = g_last_menu_screen_mask.exchange(screen_mask, std::memory_order_relaxed);
            if (prev_mask != screen_mask) {
                g_scaleform_burst_epoch.fetch_add(1u, std::memory_order_relaxed);
            }
        }

        if (menu_active &&
            g_cfg.enabled.load(std::memory_order_relaxed) &&
            dt_sec > 0.0f && std::isfinite(dt_sec) &&
            !is_hard_excluded() &&
            !is_atm_ui_active_fast() &&
            !is_map_transitioning()) {
            const float scale  = g_cfg.ui_anim_scale.load(std::memory_order_relaxed);
            const float max_dt = g_cfg.max_ui_dt_sec.load(std::memory_order_relaxed);
            if (scale > 1.0f && dt_sec < max_dt) {
                dt_sec = std::min(dt_sec * scale, max_dt);
                g_scaled_ui_frames.fetch_add(1u, std::memory_order_relaxed);
            }
        }
    }

    if (a3 == 2u && g_cfg.debug_log.load(std::memory_order_relaxed)) {
        static std::atomic<uint64_t> s_last_dbg_ms{0u};
        const uint64_t now_ms = GetTickCount64();
        uint64_t prev_ms = s_last_dbg_ms.load(std::memory_order_relaxed);
        if (prev_ms == 0u) {
            s_last_dbg_ms.compare_exchange_strong(prev_ms, now_ms, std::memory_order_relaxed);
        } else if ((now_ms - prev_ms) >= 3000u &&
                   s_last_dbg_ms.compare_exchange_strong(prev_ms, now_ms, std::memory_order_relaxed)) {
            log_line(VISE_LOG_INFO, false,
                     "debug summary: ui=%llu tween=%llu sf=%llu blur=%llu shopCam=%llu scroll=%llu holds=%llu paused=%d menu=%d excl=%d minigame=%d",
                     static_cast<unsigned long long>(g_scaled_ui_frames.load(std::memory_order_relaxed)),
                     static_cast<unsigned long long>(g_scaled_tween_calls.load(std::memory_order_relaxed)),
                     static_cast<unsigned long long>(g_fast_scaleform_calls.load(std::memory_order_relaxed)),
                     static_cast<unsigned long long>(g_instant_blur_starts.load(std::memory_order_relaxed)),
                     static_cast<unsigned long long>(g_snapped_shop_cams.load(std::memory_order_relaxed)),
                     static_cast<unsigned long long>(g_scaled_scroll_calls.load(std::memory_order_relaxed)),
                     static_cast<unsigned long long>(g_shortened_holds.load(std::memory_order_relaxed)),
                     is_game_paused_live() ? 1 : 0,
                     is_menu_screen_active() ? 1 : 0,
                     is_hard_excluded() ? 1 : 0,
                     g_in_minigame.load(std::memory_order_relaxed) ? 1 : 0);
        }
    }

    RetainedUiBucketGuard bucket_guard(a3);
    orig_fn(mgr, dt_sec, a3, a4, a5, a6);
}

// ---- Hook 2: HudFaderChannels (RVA 0x0546B7F0) ------------------------------------------------

void __fastcall detour_hud_fader_channels(void* fader, float dt_sec)
{
    ActiveHookScope hook_scope;
    const auto orig_fn = std::atomic_ref<HudFaderChannelsFn>(g_orig_hud_fader_channels).load(std::memory_order_acquire);
    if (!orig_fn)
        return;

    if (g_shutting_down.load(std::memory_order_acquire)) {
        orig_fn(fader, dt_sec);
        return;
    }

    // Default SpeedUpHudFades=0 (OFF) and strictly menu-only even when enabled: never touch
    // freeroam HUD fader channels so live awareness/fade-out transitions never wedge.
    if (g_cfg.enabled.load(std::memory_order_relaxed) &&
        g_cfg.speed_up_hud_fades.load(std::memory_order_relaxed) &&
        dt_sec > 0.0f && std::isfinite(dt_sec) &&
        !is_hard_excluded() &&
        !is_atm_ui_active_fast() &&
        !is_map_transitioning() &&
        is_menu_screen_active()) {
        const float scale  = g_cfg.hud_fade_scale.load(std::memory_order_relaxed);
        const float max_dt = g_cfg.max_ui_dt_sec.load(std::memory_order_relaxed);
        if (scale > 1.0f && dt_sec < max_dt) {
            dt_sec = std::min(dt_sec * scale, max_dt);
            g_scaled_fader_frames.fetch_add(1u, std::memory_order_relaxed);
        }
    }

    orig_fn(fader, dt_sec);
}

// ---- Hook 3: UiTween_Advance (RVA 0x00591BF0) -------------------------------------------------
// CoreUI timelines ignore RetainedUI_Advance's dtSec (CoreUI_Advance passes overrideDt = -1.0f).
// Scaling doc_rate finishes menu/map/shop reveal & slide tweens in 1-2 frames.
// Anti-strobe guard: any tween staying active past LoopTweenMaxFrames consecutive frames is an
// infinite idle pulse/glow/spinner and automatically drops back to 1.0x vanilla rate.

bool allow_tween_speedup(void* tween_inst)
{
    const uint64_t frame = g_ui_frame_counter.load(std::memory_order_relaxed);
    const uint32_t max_streak = g_cfg.loop_tween_max_frames.load(std::memory_order_relaxed);

    std::lock_guard<std::mutex> lock(g_tween_mutex);
    TweenTrackEntry* match = nullptr;
    TweenTrackEntry* oldest = &g_tween_table[0];
    for (auto& e : g_tween_table) {
        if (e.tween_inst == tween_inst) {
            match = &e;
            break;
        }
        if (e.tween_inst == nullptr || e.last_frame < oldest->last_frame) {
            oldest = &e;
        }
    }

    if (!match) {
        oldest->tween_inst = tween_inst;
        oldest->last_frame = frame;
        oldest->streak     = 1u;
        g_scaleform_burst_epoch.fetch_add(1u, std::memory_order_relaxed);
        return true;
    }

    if (frame > match->last_frame + 6u) {
        // Tween was idle and restarted -> fresh transition!
        match->streak = 1u;
        g_scaleform_burst_epoch.fetch_add(1u, std::memory_order_relaxed);
    } else if (frame > match->last_frame) {
        if (match->streak < 100000u)
            ++match->streak;
    }
    match->last_frame = frame;

    if (match->streak > max_streak) {
        g_skipped_loop_tweens.fetch_add(1u, std::memory_order_relaxed);
        return false;
    }
    return true;
}

void __fastcall detour_ui_tween_advance(void* tween_inst, float doc_rate, float override_dt)
{
    ActiveHookScope hook_scope;
    const auto orig_fn = std::atomic_ref<UiTweenAdvanceFn>(g_orig_ui_tween_advance).load(std::memory_order_acquire);
    if (!orig_fn)
        return;

    if (g_shutting_down.load(std::memory_order_acquire)) {
        orig_fn(tween_inst, doc_rate, override_dt);
        return;
    }

    if (tween_inst != nullptr &&
        tl_retained_ui_bucket != 1u &&
        g_cfg.enabled.load(std::memory_order_relaxed) &&
        doc_rate > 0.0f && std::isfinite(doc_rate) &&
        !is_hard_excluded() &&
        !is_atm_ui_active_fast() &&
        !is_map_transitioning() &&
        is_menu_screen_active()) {
        const float scale = g_cfg.ui_tween_scale.load(std::memory_order_relaxed);
        if (scale > 1.0f && allow_tween_speedup(tween_inst)) {
            doc_rate = std::min(doc_rate * scale, 240.0f);
            g_scaled_tween_calls.fetch_add(1u, std::memory_order_relaxed);
        }
    }

    orig_fn(tween_inst, doc_rate, override_dt);
}

// ---- Hook 4: ScaleformOrSM_Advance (RVA 0x00590C90) -------------------------------------------
// Engine clamps dtSec to 1.0 / movieFPS inside 0x00590C90. Calling N-1 extra non-capturing
// sub-steps preserves AS3 frame scripts cleanly while fast-forwarding Scaleform reveals.

thread_local bool tl_in_scaleform_substep = false;

struct ScaleformSubstepGuard {
    bool& flag;
    explicit ScaleformSubstepGuard(bool& f) : flag(f) { flag = true; }
    ~ScaleformSubstepGuard() { flag = false; }
};

bool allow_scaleform_speedup(void* obj)
{
    const uint64_t frame = g_ui_frame_counter.load(std::memory_order_relaxed);
    const uint64_t epoch = g_scaleform_burst_epoch.load(std::memory_order_relaxed);
    const uint32_t max_streak = std::max<uint32_t>(
        g_cfg.loop_tween_max_frames.load(std::memory_order_relaxed) * 2u, 24u);

    std::lock_guard<std::mutex> lock(g_scaleform_mutex);
    ScaleformTrackEntry* match  = nullptr;
    ScaleformTrackEntry* oldest = &g_scaleform_table[0];
    for (auto& e : g_scaleform_table) {
        if (e.obj == obj) {
            match = &e;
            break;
        }
        if (e.obj == nullptr || e.last_frame < oldest->last_frame) {
            oldest = &e;
        }
    }

    if (!match) {
        oldest->obj        = obj;
        oldest->last_frame = frame;
        oldest->streak     = 1u;
        oldest->epoch      = epoch;
        return true;
    }

    if (match->epoch != epoch || frame > match->last_frame + 6u) {
        match->streak = 1u;
        match->epoch  = epoch;
    } else if (frame > match->last_frame) {
        if (match->streak < 100000u)
            ++match->streak;
    }
    match->last_frame = frame;

    if (match->streak > max_streak) {
        g_skipped_loop_scaleform.fetch_add(1u, std::memory_order_relaxed);
        return false;
    }
    return true;
}

void __fastcall detour_scaleform_advance(void* obj, float dt_sec, uint8_t capture_display)
{
    ActiveHookScope hook_scope;
    const auto orig_fn = std::atomic_ref<ScaleformOrSmAdvanceFn>(g_orig_scaleform_advance).load(std::memory_order_acquire);
    if (!orig_fn)
        return;

    if (g_shutting_down.load(std::memory_order_acquire)) {
        orig_fn(obj, dt_sec, capture_display);
        return;
    }

    if (!tl_in_scaleform_substep &&
        tl_retained_ui_bucket != 1u &&
        obj != nullptr &&
        g_cfg.enabled.load(std::memory_order_relaxed) &&
        dt_sec > 0.0f && std::isfinite(dt_sec) &&
        !is_hard_excluded() &&
        !is_atm_ui_active_fast() &&
        !is_map_transitioning() &&
        is_menu_screen_active() &&
        allow_scaleform_speedup(obj)) {
        const uint32_t steps = g_cfg.scaleform_fast_forward_steps.load(std::memory_order_relaxed);
        if (steps > 1u) {
            // 0x00590C90 clamps dt_sec via vminss to exact 1.0f / movieFPS. Passing step_dt >= 1.0f
            // guarantees 1 full movie frame per sub-step (eliminating 0.5-frame under-stepping at 60 FPS
            // on 30 FPS Scaleform movies) while preserving Scaleform's per-frame script invariant.
            const float step_dt = std::max(dt_sec, 1.0f);
            {
                ScaleformSubstepGuard guard(tl_in_scaleform_substep);
                for (uint32_t i = 1u; i < steps && !g_shutting_down.load(std::memory_order_acquire); ++i) {
                    orig_fn(obj, step_dt, 0u);
                }
            }
            g_fast_scaleform_calls.fetch_add(1u, std::memory_order_relaxed);
        }
    }

    orig_fn(obj, dt_sec, capture_display);
}

// ---- Hook 5: UiTimer_Start (RVA 0x022FD7B0) ---------------------------------------------------
// Surgically shortens ONLY the 300ms menu backdrop blur/dim timer (*[base + 0x078AEF20]) to 1ms
// on fade-IN (dir != 0). Never snap blur fade-OUT (dir == 0) to 1ms: during Pause -> Map handoff,
// dropping the backdrop blur in 1ms before Map renders exposes the raw unpaused 3D world!

void __fastcall detour_ui_timer_start(void* timer, int32_t duration_ms, int32_t p2, uint8_t p3, uint8_t dir)
{
    ActiveHookScope hook_scope;
    const auto orig_fn = std::atomic_ref<UiTimerStartFn>(g_orig_ui_timer_start).load(std::memory_order_acquire);
    if (!orig_fn)
        return;

    if (g_shutting_down.load(std::memory_order_acquire)) {
        orig_fn(timer, duration_ms, p2, p3, dir);
        return;
    }

    const uint64_t img_base = g_image_base.load(std::memory_order_acquire);
    if (img_base != 0u &&
        timer != nullptr &&
        dir != 0u &&
        g_cfg.enabled.load(std::memory_order_relaxed) &&
        g_cfg.instant_blur_timer.load(std::memory_order_relaxed) &&
        duration_ms > 1 &&
        !is_hard_excluded() &&
        !is_atm_ui_active_fast() &&
        !is_map_transitioning() &&
        is_menu_screen_active()) {
        // SEH-guarded equivalent of:
        // const void* blur_timer = *reinterpret_cast<void* const*>(g_image_base + kRvaUiScreenBlurTimer);
        const void* blur_timer = nullptr;
        if (safe_read_pod(img_base + kRvaUiScreenBlurTimer, blur_timer) &&
            blur_timer != nullptr && timer == blur_timer) {
            duration_ms = 1; // positive non-zero avoids division by zero in UiTimer_Start
            g_instant_blur_starts.fetch_add(1u, std::memory_order_relaxed);
        }
    }

    orig_fn(timer, duration_ms, p2, p3, dir);
}

// ---- Hook 6: SET_CAM_ACTIVE_WITH_INTERP_Impl (RVA 0x03CDEAA0) ---------------------------------
// Strictly gated to active shop_menu (gun-mod / weapon / clothing shops) so gameplay & story
// camera interpolations remain 100% untouched.

void __fastcall detour_set_cam_active_with_interp(int32_t cam_to, int32_t cam_from, int32_t duration_ms,
                                                  int32_t graph_pos, int32_t graph_rot)
{
    ActiveHookScope hook_scope;
    const auto orig_fn = std::atomic_ref<SetCamActiveWithInterpFn>(g_orig_set_cam_interp).load(std::memory_order_acquire);
    if (!orig_fn)
        return;

    if (g_shutting_down.load(std::memory_order_acquire)) {
        orig_fn(cam_to, cam_from, duration_ms, graph_pos, graph_rot);
        return;
    }

    if (g_cfg.enabled.load(std::memory_order_relaxed) &&
        duration_ms > 0 &&
        !is_hard_excluded() &&
        !is_atm_ui_active_fast() &&
        is_shop_menu_active()) {
        const float    scale  = g_cfg.shop_cam_blend_scale.load(std::memory_order_relaxed);
        const uint32_t max_ms = g_cfg.max_shop_cam_blend_ms.load(std::memory_order_relaxed);
        const int32_t  scaled = static_cast<int32_t>(std::lround(static_cast<double>(duration_ms) * scale));
        const int32_t  clamped = std::clamp(scaled, 0, static_cast<int32_t>(max_ms));
        if (clamped < duration_ms) {
            duration_ms = clamped;
            g_snapped_shop_cams.fetch_add(1u, std::memory_order_relaxed);
        }
    }

    orig_fn(cam_to, cam_from, duration_ms, graph_pos, graph_rot);
}

// ---- Hook 7: RENDER_SCRIPT_CAMS_Impl (RVA 0x05B7EB50) -----------------------------------------

void __fastcall detour_render_script_cams(uint8_t render, uint8_t ease, int32_t ease_time_ms,
                                          uint8_t p3, uint8_t p4, int32_t p5)
{
    ActiveHookScope hook_scope;
    const auto orig_fn = std::atomic_ref<RenderScriptCamsFn>(g_orig_render_script_cams).load(std::memory_order_acquire);
    if (!orig_fn)
        return;

    if (g_shutting_down.load(std::memory_order_acquire)) {
        orig_fn(render, ease, ease_time_ms, p3, p4, p5);
        return;
    }

    if (g_cfg.enabled.load(std::memory_order_relaxed) &&
        ease != 0u && ease_time_ms > 0 &&
        !is_hard_excluded() &&
        !is_atm_ui_active_fast() &&
        is_shop_menu_active()) {
        const float    scale  = g_cfg.shop_cam_blend_scale.load(std::memory_order_relaxed);
        const uint32_t max_ms = g_cfg.max_shop_cam_blend_ms.load(std::memory_order_relaxed);
        const int32_t  scaled = static_cast<int32_t>(std::lround(static_cast<double>(ease_time_ms) * scale));
        const int32_t  clamped = std::clamp(scaled, 0, static_cast<int32_t>(max_ms));
        if (clamped < ease_time_ms) {
            ease_time_ms = clamped;
            if (ease_time_ms == 0) {
                ease = 0u;
            }
            g_snapped_shop_cams.fetch_add(1u, std::memory_order_relaxed);
        }
    }

    orig_fn(render, ease, ease_time_ms, p3, p4, p5);
}

// ---- Hook 8: UiInputRepeatTuning (RVA 0x05845170) ---------------------------------------------

void __fastcall detour_ui_input_repeat_tuning(void* input_mgr)
{
    ActiveHookScope hook_scope;
    const auto orig_fn = std::atomic_ref<UiInputRepeatTuningFn>(g_orig_ui_input_repeat).load(std::memory_order_acquire);
    if (!orig_fn)
        return;

    orig_fn(input_mgr);

    if (g_shutting_down.load(std::memory_order_acquire) || !input_mgr)
        return;

    std::array<uint32_t, 2> orig_pair{};
    if (!safe_read_pod(reinterpret_cast<uint64_t>(input_mgr) + kOffRepeatTable, orig_pair))
        return;
    const uint32_t orig_delay    = orig_pair[0];
    const uint32_t orig_interval = orig_pair[1];

    if (orig_delay == 0u || orig_delay > 10000u || orig_interval == 0u || orig_interval > 10000u)
        return;

    {
        std::lock_guard<std::mutex> lock(g_repeat_mutex);
        if (g_shutting_down.load(std::memory_order_acquire))
            return;
        g_ui_input_mgr.store(input_mgr, std::memory_order_release);
        g_vanilla_repeat_delay_ms.store(orig_delay, std::memory_order_relaxed);
        g_vanilla_repeat_interval_ms.store(orig_interval, std::memory_order_relaxed);
        g_last_expected_repeat_delay_ms    = orig_delay;
        g_last_expected_repeat_interval_ms = orig_interval;
        // Reset applied mode to vanilla (0) and let sync_ui_input_repeat_table() apply snappy
        // cadence ONLY when a menu/map/shop screen is active (Rule 1: zero freeroam mutation).
        g_repeat_applied_mode.store(0u, std::memory_order_relaxed);
    }
    sync_ui_input_repeat_table();

    const uint64_t n = g_tuned_repeat_calls.fetch_add(1u, std::memory_order_relaxed) + 1u;
    if (g_cfg.debug_log.load(std::memory_order_relaxed) || n == 1u) {
        log_line(VISE_LOG_INFO, g_cfg.debug_log.load(std::memory_order_relaxed),
                 "UiInputRepeatTuning #%llu captured vanilla repeat: delay=%ums interval=%ums (menu-gated)",
                 static_cast<unsigned long long>(n), orig_delay, orig_interval);
    }
}

// ---- Hook 9: UiScrollApply (RVA 0x02A2A260) ---------------------------------------------------

int32_t __fastcall detour_ui_scroll_apply(void* scroll_obj, const float* delta_xy)
{
    ActiveHookScope hook_scope;
    const auto orig_fn = std::atomic_ref<UiScrollApplyFn>(g_orig_ui_scroll_apply).load(std::memory_order_acquire);
    if (!orig_fn)
        return 0;

    if (g_shutting_down.load(std::memory_order_acquire))
        return orig_fn(scroll_obj, delta_xy);

    if (delta_xy &&
        g_cfg.enabled.load(std::memory_order_relaxed) &&
        !is_hard_excluded() &&
        !is_atm_ui_active_fast() &&
        is_menu_screen_active()) {
        const uint64_t ret_addr = reinterpret_cast<uint64_t>(_ReturnAddress());
        if (is_caller_in_range(ret_addr, kCallerUiScrollStart, kCallerUiScrollEnd)) {
            const float scale = g_cfg.scroll_speed_scale.load(std::memory_order_relaxed);
            std::array<float, 2> raw_delta{};
            if (scale > 1.0f &&
                safe_read_pod(reinterpret_cast<uint64_t>(delta_xy), raw_delta) &&
                std::isfinite(raw_delta[0]) && std::isfinite(raw_delta[1])) {
                const float scaled[2] = { raw_delta[0] * scale, raw_delta[1] * scale };
                if (std::isfinite(scaled[0]) && std::isfinite(scaled[1])) {
                    g_scaled_scroll_calls.fetch_add(1u, std::memory_order_relaxed);
                    return orig_fn(scroll_obj, scaled);
                }
            }
        }
    }

    return orig_fn(scroll_obj, delta_xy);
}

// ---- Hook 10: PromptHoldTick (RVA 0x022D7FE0) -------------------------------------------------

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

    const uint64_t prompt_addr = reinterpret_cast<uint64_t>(prompt);
    uint32_t start_ms = 0u;
    if (!safe_read_pod(prompt_addr + kOffPromptStartMs, start_ms) || start_ms == 0u)
        return;

    float dur_field = 0.0f;
    float end_ms    = 0.0f;
    if (!safe_read_pod(prompt_addr + kOffPromptDurationMs, dur_field) ||
        !safe_read_pod(prompt_addr + kOffPromptEndMs, end_ms) ||
        !std::isfinite(end_ms) || !std::isfinite(dur_field)) {
        return;
    }

    const float min_hold_ms      = static_cast<float>(g_cfg.min_hold_ms.load(std::memory_order_relaxed));
    const float max_safe_hold_ms = static_cast<float>(g_cfg.max_safe_hold_ms.load(std::memory_order_relaxed));
    const float hold_scale       = g_cfg.menu_hold_scale.load(std::memory_order_relaxed);

    // Strictly refuse to shorten holds whose configured duration exceeds MaxSafeHoldMs (e.g., destructive confirms).
    if (dur_field > max_safe_hold_ms)
        return;

    const float orig_dur_ms = end_ms - static_cast<float>(start_ms);
    if (!std::isfinite(orig_dur_ms) || orig_dur_ms <= min_hold_ms || orig_dur_ms > max_safe_hold_ms)
        return;

    const float scaled_dur_ms = std::max(min_hold_ms, orig_dur_ms * hold_scale);
    if (!std::isfinite(scaled_dur_ms) || scaled_dur_ms >= orig_dur_ms)
        return;

    const float new_end_ms = static_cast<float>(start_ms) + scaled_dur_ms;
    if (!std::isfinite(new_end_ms))
        return;

    if (!mark_hold_shortened_if_new(prompt, start_ms))
        return;

    if (!safe_write_pod(prompt_addr + kOffPromptEndMs, new_end_ms))
        return;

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
    ActiveHookScope hook_scope;
    const auto orig_fn = std::atomic_ref<PromptHoldTickFn>(g_orig_prompt_hold_tick).load(std::memory_order_acquire);
    if (!orig_fn)
        return 0;

    if (g_shutting_down.load(std::memory_order_acquire))
        return orig_fn(prompt, ctx);

    const bool can_shorten =
        prompt != nullptr &&
        g_cfg.enabled.load(std::memory_order_relaxed) &&
        !is_hard_excluded() &&
        !is_atm_ui_active_fast() &&
        is_menu_or_shop_visible();

    const uint64_t prompt_addr = reinterpret_cast<uint64_t>(prompt);
    uint32_t start_before = 0u;
    if (can_shorten) {
        if (safe_read_pod(prompt_addr + kOffPromptStartMs, start_before) && start_before != 0u) {
            maybe_shorten_menu_hold(prompt);
        }
    }

    const int32_t res = orig_fn(prompt, ctx);

    if (can_shorten && start_before == 0u && !g_shutting_down.load(std::memory_order_acquire)) {
        uint32_t start_after = 0u;
        if (safe_read_pod(prompt_addr + kOffPromptStartMs, start_after) && start_after != 0u) {
            maybe_shorten_menu_hold(prompt);
        }
    }

    return res;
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

    const bool u_prompt_hold     = unhook(g_hook_prompt_hold);
    const bool u_ui_scroll       = unhook(g_hook_ui_scroll);
    const bool u_input_repeat    = unhook(g_hook_input_repeat);
    const bool u_shop_cam_render = unhook(g_hook_shop_cam_render);
    const bool u_shop_cam_interp = unhook(g_hook_shop_cam_interp);
    const bool u_ui_timer        = unhook(g_hook_ui_timer);
    const bool u_scaleform       = unhook(g_hook_scaleform);
    const bool u_ui_tween        = unhook(g_hook_ui_tween);
    const bool u_hud_fader       = unhook(g_hook_hud_fader);
    const bool u_retained_ui     = unhook(g_hook_retained_ui);
    const bool all_unhooked = u_prompt_hold && u_ui_scroll && u_input_repeat &&
                              u_shop_cam_render && u_shop_cam_interp && u_ui_timer &&
                              u_scaleform && u_ui_tween && u_hud_fader && u_retained_ui;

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

    // Restore vanilla repeat cadence on shutdown (serialized with g_repeat_mutex + safe_write_pod).
    {
        std::lock_guard<std::mutex> lock(g_repeat_mutex);
        if (void* mgr = g_ui_input_mgr.load(std::memory_order_acquire)) {
            const uint32_t d = g_vanilla_repeat_delay_ms.load(std::memory_order_relaxed);
            const uint32_t i = g_vanilla_repeat_interval_ms.load(std::memory_order_relaxed);
            if (d > 0u && i > 0u && verify_ui_input_mgr_table_locked(mgr, d, i)) {
                const std::array<uint32_t, 4> vanilla_table = { d, i, d, i };
                (void)safe_write_pod(reinterpret_cast<uint64_t>(mgr) + kOffRepeatTable, vanilla_table);
            }
        }
        clear_ui_input_mgr_locked();
    }

    clear_transient_caches();

    g_in_cutscene.store(true, std::memory_order_relaxed);
    g_in_photo_mode_tick.store(true, std::memory_order_relaxed);
    g_in_loading_or_fade.store(true, std::memory_order_relaxed);
    g_in_minigame.store(false, std::memory_order_relaxed);
    g_is_game_paused.store(false, std::memory_order_relaxed);
    g_atm_ui_active.store(false, std::memory_order_relaxed);
    g_better_atm_ext_active.store(false, std::memory_order_relaxed);
    g_better_atm_repeat_delay_ms.store(0u, std::memory_order_relaxed);
    g_better_atm_repeat_interval_ms.store(0u, std::memory_order_relaxed);

    if (drained) {
        if (u_retained_ui)
            std::atomic_ref<RetainedUiAdvanceFn>(g_orig_retained_ui_advance).store(nullptr, std::memory_order_release);
        if (u_hud_fader)
            std::atomic_ref<HudFaderChannelsFn>(g_orig_hud_fader_channels).store(nullptr, std::memory_order_release);
        if (u_ui_tween)
            std::atomic_ref<UiTweenAdvanceFn>(g_orig_ui_tween_advance).store(nullptr, std::memory_order_release);
        if (u_scaleform)
            std::atomic_ref<ScaleformOrSmAdvanceFn>(g_orig_scaleform_advance).store(nullptr, std::memory_order_release);
        if (u_ui_timer)
            std::atomic_ref<UiTimerStartFn>(g_orig_ui_timer_start).store(nullptr, std::memory_order_release);
        if (u_shop_cam_interp)
            std::atomic_ref<SetCamActiveWithInterpFn>(g_orig_set_cam_interp).store(nullptr, std::memory_order_release);
        if (u_shop_cam_render)
            std::atomic_ref<RenderScriptCamsFn>(g_orig_render_script_cams).store(nullptr, std::memory_order_release);
        if (u_input_repeat)
            std::atomic_ref<UiInputRepeatTuningFn>(g_orig_ui_input_repeat).store(nullptr, std::memory_order_release);
        if (u_ui_scroll)
            std::atomic_ref<UiScrollApplyFn>(g_orig_ui_scroll_apply).store(nullptr, std::memory_order_release);
        if (u_prompt_hold)
            std::atomic_ref<PromptHoldTickFn>(g_orig_prompt_hold_tick).store(nullptr, std::memory_order_release);

        if (all_unhooked && tick_detached) {
            g_last_atm_probe_ms   = 0u;
            g_prev_loading_screen = false;
            g_last_summary_ms     = 0u;
            g_last_sum_total      = 0u;
            std::atomic_ref<HudScreenVisibleFn>(g_hud_screen_visible).store(nullptr, std::memory_order_release);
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

    // Verify all binary signatures before installing any hook (fail-closed).
    const bool sigs_ok =
        verify_signature("RetainedUI_Advance", kRvaRetainedUiAdvance, kSigRetainedUiAdvance) &&
        verify_signature("HudFaderChannels", kRvaHudFaderChannels, kSigHudFaderChannels) &&
        verify_signature("UiTween_Advance", kRvaUiTweenAdvance, kSigUiTweenAdvance) &&
        verify_signature("ScaleformOrSM_Advance", kRvaScaleformOrSmAdvance, kSigScaleformOrSmAdvance) &&
        verify_signature("UiTimer_Start", kRvaUiTimerStart, kSigUiTimerStart) &&
        verify_signature("SET_CAM_ACTIVE_WITH_INTERP_Impl", kRvaSetCamActiveWithInterp, kSigSetCamActiveWithInterp) &&
        verify_signature("RENDER_SCRIPT_CAMS_Impl", kRvaRenderScriptCams, kSigRenderScriptCams) &&
        verify_signature("UiInputRepeatTuning", kRvaUiInputRepeatTuning, kSigUiInputRepeatTuning) &&
        verify_signature("UiScrollApply", kRvaUiScrollApply, kSigUiScrollApply) &&
        verify_signature("PromptHoldTick", kRvaPromptHoldTick, kSigPromptHoldTick) &&
        verify_signature("HudScreenVisible", kRvaHudScreenVisible, kSigHudScreenVisible) &&
        verify_signature("HudVisibility", kRvaHudVisibility, kSigHudVisibility) &&
        verify_signature("GetHudMgr", kRvaGetHudMgr, kSigGetHudMgr) &&
        verify_signature("GetPauseFlag0", kRvaGetPauseFlag0, kSigGetPauseFlag0) &&
        verify_signature("GetPauseFlag1", kRvaGetPauseFlag1, kSigGetPauseFlag1) &&
        verify_signature("GetPauseMenuFlag", kRvaGetPauseMenuFlag, kSigGetPauseMenuFlag);
    if (!sigs_ok) {
        rollback_registrations();
        return VISE_OK;
    }

    if (!is_readable_range(img.base_address + kRvaHudMgrPtr, sizeof(void*)) ||
        !is_readable_range(img.base_address + kRvaAlertScreenMgrPtr, sizeof(void*)) ||
        !is_readable_range(img.base_address + kRvaPhotoModeFlags, sizeof(uint8_t)) ||
        !is_readable_range(img.base_address + kRvaUiScreenBlurTimer, sizeof(void*)) ||
        !is_readable_range(img.base_address + kRvaPauseMenuFlag, sizeof(uint8_t)) ||
        !is_readable_range(img.base_address + kRvaPauseFlag0, sizeof(uint8_t)) ||
        !is_readable_range(img.base_address + kRvaPauseFlag1, sizeof(uint8_t))) {
        log_line(VISE_LOG_WARN, true, "global HUD/alert/photo-mode/blur data RVAs unreadable — staying inert");
        rollback_registrations();
        return VISE_OK;
    }

    std::atomic_ref<HudScreenVisibleFn>(g_hud_screen_visible).store(
        reinterpret_cast<HudScreenVisibleFn>(img.base_address + kRvaHudScreenVisible),
        std::memory_order_release);

    auto install_hook = [&]<typename Fn>(const char* name, uint64_t rva, Fn* detour, Fn** orig,
                                         vise_handle_t* handle, std::span<const uint8_t> sig) -> bool {
        const auto st = api.register_hook<Fn>(rva, detour, orig, handle, sig);
        if (st != VISE_OK) {
            log_line(VISE_LOG_WARN, true, "register_hook(%s 0x%llX) failed (%s) — rolling back",
                     name, rva, vise_status_name(st));
            return false;
        }
        return true;
    };

    const bool hooked_ok =
        install_hook("RetainedUI_Advance", kRvaRetainedUiAdvance, &detour_retained_ui_advance, &g_orig_retained_ui_advance, &g_hook_retained_ui, kSigRetainedUiAdvance) &&
        install_hook("HudFaderChannels", kRvaHudFaderChannels, &detour_hud_fader_channels, &g_orig_hud_fader_channels, &g_hook_hud_fader, kSigHudFaderChannels) &&
        install_hook("UiTween_Advance", kRvaUiTweenAdvance, &detour_ui_tween_advance, &g_orig_ui_tween_advance, &g_hook_ui_tween, kSigUiTweenAdvance) &&
        install_hook("ScaleformOrSM_Advance", kRvaScaleformOrSmAdvance, &detour_scaleform_advance, &g_orig_scaleform_advance, &g_hook_scaleform, kSigScaleformOrSmAdvance) &&
        install_hook("UiTimer_Start", kRvaUiTimerStart, &detour_ui_timer_start, &g_orig_ui_timer_start, &g_hook_ui_timer, kSigUiTimerStart) &&
        install_hook("SET_CAM_ACTIVE_WITH_INTERP_Impl", kRvaSetCamActiveWithInterp, &detour_set_cam_active_with_interp, &g_orig_set_cam_interp, &g_hook_shop_cam_interp, kSigSetCamActiveWithInterp) &&
        install_hook("RENDER_SCRIPT_CAMS_Impl", kRvaRenderScriptCams, &detour_render_script_cams, &g_orig_render_script_cams, &g_hook_shop_cam_render, kSigRenderScriptCams) &&
        install_hook("UiInputRepeatTuning", kRvaUiInputRepeatTuning, &detour_ui_input_repeat_tuning, &g_orig_ui_input_repeat, &g_hook_input_repeat, kSigUiInputRepeatTuning) &&
        install_hook("UiScrollApply", kRvaUiScrollApply, &detour_ui_scroll_apply, &g_orig_ui_scroll_apply, &g_hook_ui_scroll, kSigUiScrollApply) &&
        install_hook("PromptHoldTick", kRvaPromptHoldTick, &detour_prompt_hold_tick, &g_orig_prompt_hold_tick, &g_hook_prompt_hold, kSigPromptHoldTick);

    if (!hooked_ok) {
        rollback_registrations();
        return VISE_OK;
    }

    if (const auto st = api.register_tick(&on_script_tick, nullptr, &g_tick_handle); st != VISE_OK) {
        log_line(VISE_LOG_WARN, true, "register_tick failed (%s) — rolling back", vise_status_name(st));
        rollback_registrations();
        return VISE_OK;
    }

    log_line(VISE_LOG_INFO, true,
             "hooked 10/10 UI hooks (RetainedUI=#%u HudFader=#%u UiTween=#%u Scaleform=#%u BlurTimer=#%u ShopCamInterp=#%u ShopCamRender=#%u Repeat=#%u Scroll=#%u PromptHold=#%u tick=#%u, zero DX12 hooks)",
             g_hook_retained_ui.id,
             g_hook_hud_fader.id,
             g_hook_ui_tween.id,
             g_hook_scaleform.id,
             g_hook_ui_timer.id,
             g_hook_shop_cam_interp.id,
             g_hook_shop_cam_render.id,
             g_hook_input_repeat.id,
             g_hook_ui_scroll.id,
             g_hook_prompt_hold.id,
             g_tick_handle.id);
    return VISE_OK;
}

VISE_PLUGIN_SHUTDOWN(const vise_host_api_v1* host)
{
    if (g_host.get() != host)
        return;

    const bool had_hooks = vise_handle_valid(g_hook_retained_ui) || vise_handle_valid(g_hook_hud_fader) ||
                           vise_handle_valid(g_hook_ui_tween) || vise_handle_valid(g_hook_scaleform) ||
                           vise_handle_valid(g_hook_ui_timer) || vise_handle_valid(g_hook_shop_cam_interp) ||
                           vise_handle_valid(g_hook_shop_cam_render) || vise_handle_valid(g_hook_input_repeat) ||
                           vise_handle_valid(g_hook_ui_scroll) || vise_handle_valid(g_hook_prompt_hold) ||
                           vise_handle_valid(g_tick_handle);

    if (had_hooks) {
        log_line(VISE_LOG_INFO, true,
                 "shutdown: unregistering all hooks & tick (ui=%llu fader=%llu tween=%llu loopSkip=%llu sf=%llu blur=%llu shopCam=%llu repeat=%llu scroll=%llu holds=%llu)",
                 static_cast<unsigned long long>(g_scaled_ui_frames.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(g_scaled_fader_frames.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(g_scaled_tween_calls.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(g_skipped_loop_tweens.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(g_fast_scaleform_calls.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(g_instant_blur_starts.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(g_snapped_shop_cams.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(g_tuned_repeat_calls.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(g_scaled_scroll_calls.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(g_shortened_holds.load(std::memory_order_relaxed)));
    } else {
        log_line(VISE_LOG_INFO, true, "shutdown: inert (no active hooks)");
    }

    const bool clean_unload = rollback_registrations();

    if (clean_unload) {
        g_host = vise::Host(nullptr);
    }
    close_log_file();
}
