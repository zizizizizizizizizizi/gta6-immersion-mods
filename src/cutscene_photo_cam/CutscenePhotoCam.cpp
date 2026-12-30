// CutscenePhotoCam.cpp — First-party VISE ABI 1.6+ plugin for GTA VI 1.0.2.1 (v3.5.1)
//
// Turns GTA VI's native Photo Mode into a true zero-jump free camera EVERYWHERE —
// normal gameplay (on-foot and in-vehicle) AND cutscenes, load-in city cinematics,
// scripted scenes, and cinematic cameras — while preserving 100% of native Photo Mode
// features (Lens/FOV, DOF/Aperture/Focus, Roll, Filters, Lightbox/Positioned Light
// editing, Hide HUD, Capture, Reset Camera, live Free Cam <-> vanilla Orbit Cam
// switching in normal gameplay Photo Mode, Photo-Mode-ONLY Time & Weather scrubbing
// with guaranteed bit-exact restore on exit, and crisp DLSS + Ray Reconstruction +
// Raw Reflections + Frame Generation while moving):
//
//   1. camPhotoModeDirector::UpdateState (RVA 0x03223910):
//      Unlocks capability flags so EnsureCamera always instantiates full Photo Mode camera
//      0x12FB39D9 (instead of fixed 0x7FCBDB51) across both normal gameplay (when
//      GameplayFreeCam=1) and Cutscene (0x80) / Script (0x40) / Cinematic (0x20) directors,
//      while keeping fixed-preview UI screens (photo_flags & 0x10) untouched and triggering
//      guaranteed Time & Weather snapshot restore BEFORE script ticks resume on exit.
//   2. PhotoCam_0x12FB39D9::Update (RVA 0x03222D50):
//      Active for every unlocked Photo Mode free-cam session (plus Photo-Mode-ONLY Time &
//      Weather scrubbing across BOTH Free Cam and Vanilla Orbit Cam):
//        - Temporarily sets [cam + 0xC4] (camFrame::m_Flags) |= 0x04 ONLY during orig(cam)
//          when NOT editing a Lightbox (pre_light_editing == false) so 0x03222E06 skips
//          player-ped orbit tether / collision pull-in / rewind, then clears ONLY the 0x04
//          bit we injected on normal moving/idle frames while NEVER stripping bit 0x08
//          (FLAG_HAS_CUT_ORIENTATION / SetOrbitOrient). Keeps DLSS/Ray Reconstruction/FG
//          temporal motion vectors intact while letting Lightbox rotate/aim run natively.
//        - Supports live Free Cam <-> vanilla Orbit Cam toggle during normal gameplay Photo
//          Mode via ToggleKey (End) or configurable PadModeToggle (default BACK/View on
//          clean-release when Start/LB/RB are NOT held and no BACK+env scrub fired — zero
//          chord race with VODKA LB+RB+Back or Moonlight Back+Start, and leaving L3=Reset
//          Camera & R3=Warp Light 100% untouched), with 0.00 m / 0.00 deg live-frame
//          recapture on Orbit -> Free.
//        - Honors Positioned Light / Lightbox editing ([g_PhotoStudioLightingMgr + 0x58]),
//          modal AlertScreen, and director camera-move lock refcount ([dir + 0x430]) across
//          BOTH gameplay AND cutscene Photo Mode, freezing Free Cam at its exact pose on
//          both gamepad and keyboard while editing lights or UI modals.
//        - On frame 0, snapshots the exact live camera pose from [dir + 0x280..0x2BF]
//          (Right/Front/Up + unpacked world Pos) and exact live FOV from [cam + 0x70] before
//          orig(cam) runs so opening Photo Mode causes ZERO position, angle, roll, or FOV jump.
//        - Rotates in-place from the camera's own position using native OrbitOrient deltas
//          ([cam + 0x1260] yaw, [cam + 0x1264] pitch) + native Photo Mode UI Roll slider
//          ([dir + 0x3A4] / [dir + 0x3E0..0x3E4]), with OrbitOrient baseline resync across
//          OnActivate/Reset and hysteresis-gated System32 XInput Right Stick look fallback.
//        - Translates freely using GTA VI's native Photo Mode axis layout & damped feel:
//          RT/LT (or U/O on keyboard) = forward/backward, Left Stick Y (or W/S) = world
//          up/down, Left Stick X (or A/D) = strafe left/right, Shift fast (2.5x), Z slow
//          (0.35x), native Reset Camera (L3 / Ctrl via [dir+0x436] & 0x08) snaps back to
//          exact entry pose (zero raw Arrows/E/R/Q bindings.ini clashes!), clamped to a
//          generous sphere (FreeCamRadius=60m) centered on the exact entry camera position.
//        - Photo-Mode-ONLY Time & Weather scrubbing (zero bleed outside Photo Mode):
//          Controller BACK + RT/LT (time), BACK + LS Left/Right (weather preset), BACK +
//          LS Down hold (reset); Keyboard ,/. (time, Shift=+-60m), -/= (weather), / (reset).
//          Lazy snapshot captured ONLY on first scrub; exact restore on all 6 exit triggers.
//   3. camPhotoModeSettingsBehavior::OnActivate (RVA 0x0425CBA0):
//      Ensures [minFov, maxFov] always encloses the exact entry live FOV and raises narrow
//      telephoto maxFov caps to at least MinWideFovDeg (75 deg), re-normalizing params[4]
//      so entry stays at exact live FOV (0.00 deg jump) while allowing zooming narrower & wider.
//   4. CWeather::Update (RVA 0x00B0C990):
//      100% untouched pass-through when g_weather_refresh_frames <= 0; when Photo Mode
//      weather scrubbing or restore pulses a refresh, temporarily clears the 3 pause bytes
//      and sets weather-frozen [0x0AB461D0]=1 strictly around orig() so volumetric clouds,
//      fog, rain, wetness, and sky dome update visually while Photo Mode stays paused, then
//      immediately restores all 4 exact saved bytes.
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

constexpr const char* kPluginName    = "CutscenePhotoCam";
constexpr const char* kPluginVersion = "3.5.1";
constexpr const char* kPluginAuthor  = "gta6-mods";

constexpr float kPi     = 3.14159265358979323846f;
constexpr float kTwoPi  = 6.28318530717958647692f;
constexpr float kDeg2Rad = kPi / 180.0f;
constexpr float kMaxPitchRad = 85.0f * kDeg2Rad;

// Native Photo Mode feel constants (v3.3.0): brisk default speed, non-linear stick/trigger
// curve, exponential damping, and OrbitOrient hysteresis to prevent double-sensitivity.
constexpr float kDefaultFreeCamSpeed     = 2.4f;  // m/s (brisk framing pace; Shift=6.0, Z=0.84)
constexpr float kDefaultFreeCamLookSpeed = 0.90f; // rad/s (~52 deg/s) for fallback look
constexpr float kFastSpeedMult           = 2.5f;  // Shift
constexpr float kSlowSpeedMult           = 0.35f; // Z (avoids bindings.ini Ctrl=LS Reset Camera)
constexpr float kStickDeadzone           = 0.16f;
constexpr uint8_t kTriggerDeadzone       = 20u;
constexpr float kMoveSmoothTau           = 0.08f; // seconds (exponential velocity damping)
constexpr float kLookSmoothTau           = 0.06f; // seconds (exponential fallback look damping)
constexpr float kOrbitFallbackGraceSec   = 0.25f; // keep RS fallback quiet while OrbitOrient is active

// Verified GTA VI 1.0.2.1 (game_scarlett_master.exe) PE identity & RVAs.
constexpr uint32_t kExpectedCoffTimestamp = 0x6AF783D4u;
constexpr uint64_t kExpectedImageSize     = 184995840ull; // 0x0B06D000
constexpr uint64_t kMaxExpectedImageSize  = kExpectedImageSize + (16ull << 20); // allow native-PC appended sections (.pcdata/.pctext)

constexpr uint64_t kRvaUpdate               = 0x00BE0780ull; // camPhotoModeDirector::Update
constexpr uint64_t kRvaUpdateState          = 0x03223910ull; // camPhotoModeDirector::UpdateState
constexpr uint64_t kRvaEnsureCamera         = 0x03223F60ull; // camPhotoModeDirector::CreateCameraSelect
constexpr uint64_t kRvaPhotoCamUpdate       = 0x03222D50ull; // PhotoCam_0x12FB39D9::Update
constexpr uint64_t kRvaSettingsOnActivate   = 0x0425CBA0ull; // camPhotoModeSettingsBehavior::OnActivate
constexpr uint64_t kRvaWeatherUpdate        = 0x00B0C990ull; // CWeather::Update
constexpr uint64_t kRvaGetPhotoModeDirector = 0x04E6BE00ull; // returns [base + 0x098C14C8]
constexpr uint64_t kRvaGetActiveDirector    = 0x050EA1C0ull; // returns [base + 0x098C14E8]
constexpr uint64_t kRvaIsPhotoPauseActive   = 0x00885D90ull; // reads [base + 0x0A02CF1C] & 0x20
constexpr uint64_t kRvaSetLightEditing      = 0x04512900ull; // GRAPHICS::_SET_IS_POSITIONED_LIGHT_EDITING_ACTIVE impl
constexpr uint64_t kRvaSetLightEditingField = 0x01419670ull; // writes byte [g_PhotoStudioLightingMgr + 0x58]

constexpr uint64_t kRvaPhotoModeDirectorPtr = 0x098C14C8ull;
constexpr uint64_t kRvaActiveDirectorPtr    = 0x098C14E8ull;
constexpr uint64_t kRvaPhotoModeFlags       = 0x0A02CF1Cull;
constexpr uint64_t kRvaPhotoLightMgrPtr     = 0x0A02D000ull; // g_PhotoStudioLightingMgr* (+0x28 entries, +0x30 u16 count, +0x58 u8 editing, +0x5C i32 activeIdx)
constexpr size_t   kOffPhotoLightEntries    = 0x28u;
constexpr size_t   kOffPhotoLightCount      = 0x30u; // uint16_t RAGE atArray count (verified at 0x03185736)
constexpr size_t   kOffPhotoLightEditing    = 0x58u;
constexpr size_t   kOffPhotoLightActiveIdx  = 0x5Cu;
constexpr size_t   kSizePhotoLightEntry     = 0x90u;
constexpr size_t   kOffLightEntryPos        = 0x10u;
constexpr size_t   kOffLightEntryDir        = 0x20u;
constexpr int32_t  kMaxPhotoLightEntries    = 64;
constexpr uint64_t kRvaAlertScreenMgrPtr    = 0x09E24DF8ull; // g_AlertScreenMgr* (+0x14 u32 active)
constexpr size_t   kOffAlertScreenActive    = 0x14u;

// Verified 1.0.2.1 Clock, Weather, and Pause globals (Photo-Mode-ONLY Time & Weather scrub).
constexpr uint64_t kRvaClockHour              = 0x0AB5CDD0ull; // int32_t [0..23]
constexpr uint64_t kRvaClockMin               = 0x0AB5CDD4ull; // int32_t [0..59]
constexpr uint64_t kRvaClockSec               = 0x0AB5CDD8ull; // int32_t [0..59]
constexpr uint64_t kRvaClockMs                = 0x0AB5CDDCull; // int32_t [0..999]
constexpr uint64_t kRvaWeatherCount           = 0x0AB45E80ull; // uint32_t weather entry count
constexpr uint64_t kRvaWeatherTablePtr        = 0x0AB45EB8ull; // WeatherEntry* (stride 0x38, +0x00 joaat hash)
constexpr size_t   kSizeWeatherEntry          = 0x38u;
constexpr uint32_t kMaxWeatherTableScan       = 512u;
constexpr uint64_t kRvaWeatherPrevIdx         = 0x0AB46190ull; // int32_t
constexpr uint64_t kRvaWeatherNextIdx         = 0x0AB46194ull; // int32_t
constexpr uint64_t kRvaWeatherInterp          = 0x0AB46198ull; // float
// NOTE (v3.5.1): Intentionally do NOT snapshot/restore prev-frame cache (0x0AB4619C..0x0AB461A4)
// so CWeather::Update detects prev_frame != current on restore and fires native weather-change callbacks.
constexpr uint64_t kRvaWeatherPersist         = 0x0AB461ACull; // uint8_t
constexpr uint64_t kRvaWeatherExtraIdx        = 0x0AB461B0ull; // int32_t
constexpr uint64_t kRvaWeatherExtraState      = 0x0AB461B4ull; // uint32_t[6] (0x0AB461B4..0x0AB461CB)
constexpr uint64_t kRvaWeatherOverrideIdx     = 0x0AB461CCull; // int32_t
constexpr uint64_t kRvaWeatherFrozen          = 0x0AB461D0ull; // uint8_t
constexpr uint64_t kRvaWeatherForceIdx        = 0x0AB46418ull; // int32_t
constexpr uint64_t kRvaWeatherPauseByte0      = 0x0ABBE2E0ull; // uint8_t checked at CWeather::Update +0x06
constexpr uint64_t kRvaWeatherPauseByte1      = 0x07446278ull; // uint8_t checked via 0x04F7B6A0
constexpr uint64_t kRvaWeatherPauseByte2      = 0x0ABBE2E1ull; // uint8_t checked at CWeather::Update +0x20

// Verified camPhotoModeDirector member offsets (1.0.2.1).
constexpr size_t kOffDirectorState        = 0x258u; // int32_t (1=active, 3=inactive)
constexpr size_t kOffDirectorCamRight     = 0x280u; // float[4] exact active cinematic camera snapshot Right
constexpr size_t kOffDirectorCamFront     = 0x290u; // float[4] exact active cinematic camera snapshot Front
constexpr size_t kOffDirectorCamUp        = 0x2A0u; // float[4] exact active cinematic camera snapshot Up
constexpr size_t kOffDirectorCamPos       = 0x2B0u; // float[4] exact active cinematic camera snapshot unpacked Pos
constexpr size_t kOffDirectorActiveCam    = 0x2D0u; // camBaseCamera*
constexpr size_t kOffDirectorParams       = 0x390u; // float[8] normalized [0..1]: [4]=FOV (+0x3A0), [5]=Roll (+0x3A4)
constexpr size_t kOffDirectorBlendParams  = 0x3B0u; // float[8] blend targets: [4]=FOV (+0x3C0)
constexpr size_t kOffDirectorMinFov       = 0x3D8u; // float UI min FOV deg
constexpr size_t kOffDirectorMaxFov       = 0x3DCu; // float UI max FOV deg
constexpr size_t kOffDirectorMinRollDeg   = 0x3E0u; // float UI min Roll deg
constexpr size_t kOffDirectorMaxRollDeg   = 0x3E4u; // float UI max Roll deg
constexpr size_t kOffDirectorBlendAlpha   = 0x414u; // float [0..1] active param blend alpha (GetParams 0x032237E0)
constexpr size_t kOffDirectorBlendStartMs = 0x424u; // uint32_t non-zero while param blend active
constexpr size_t kOffDirectorRestrictRef1 = 0x42Cu; // int32_t UI-restricted script refcount
constexpr size_t kOffDirectorRestrictRef2 = 0x430u; // int32_t move/zoom-locked script refcount
constexpr size_t kOffDirectorStateFlags   = 0x434u; // bit1=active, bit2=prevActive, bit5=cinematic, bit6=script, bit7=cutscene
constexpr size_t kOffDirectorCapFlags     = 0x435u; // bit1=fixedCam(0x7FCBDB51), bit2=fullCam(0x12FB39D9), bit3=paramsReady(0x08), bit6=uiUnlocked, bit7=uiRestricted
constexpr size_t kOffDirectorLockFlags    = 0x436u; // bit0=cutscene/script lock, bit1=bounds lock, bit3=reset/orient override
constexpr uint8_t kDirectorCapParamsReady = 0x08u;  // cleared by CreateCameraSelect (0x03223F8D), set by SetParamsImmediate (0x03224278)

// Verified 0x12FB39D9 (Full Photo Mode camera) member offsets (1.0.2.1).
constexpr size_t kOffCamFrameRight        = 0x0020u; // float[4] Right
constexpr size_t kOffCamFrameFront        = 0x0030u; // float[4] Front (preserve w lane)
constexpr size_t kOffCamFrameUp           = 0x0040u; // float[4] Up    (preserve w lane)
constexpr size_t kOffCamFramePos          = 0x0050u; // float[4] 32m XY tile-packed Pos (z raw, w=uint16(tx)|(uint16(ty)<<16))
constexpr size_t kOffCamFov               = 0x0070u; // float FOV degrees [1..130]
constexpr size_t kOffCamUpdateFlags       = 0x00C4u; // uint16_t camFrame::m_Flags (+0x20+0xA4): bit 0x04=HasCutPosition, 0x08=HasCutOrientation
constexpr size_t kOffCamSecFrameRight     = 0x00D0u; // float[4] secondary frame Right (when [cam+0x29C] & 2)
constexpr size_t kOffCamSecUpdateFlags    = 0x0174u; // uint16_t secondary camFrame::m_Flags (+0xD0+0xA4)
constexpr uint16_t kCamFlagHasCutPos      = 0x0004u;
constexpr uint16_t kCamFlagHasCutOrient   = 0x0008u;
constexpr uint16_t kCamFlagCutMask        = kCamFlagHasCutPos | kCamFlagHasCutOrient;
constexpr size_t kOffCamFrameSelector     = 0x029Cu; // uint8_t bit 0x02 selects secondary frame
constexpr size_t kOffCamOrbitYaw          = 0x1260u; // float OrbitOrient yaw (rad, atan2(-front.x, front.y))
constexpr size_t kOffCamOrbitPitch        = 0x1264u; // float OrbitOrient pitch (rad, asin(front.z))

// Verified camPhotoModeSettingsBehavior member offsets (1.0.2.1).
constexpr size_t kOffBehMaxFov            = 0x0430u; // float runtime max FOV deg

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
constexpr std::array<uint8_t, 16> kSigPhotoCamUpdate = {
    0x41, 0x57, 0x41, 0x56, 0x41, 0x54, 0x56, 0x57,
    0x55, 0x53, 0x48, 0x81, 0xEC, 0x30, 0x01, 0x00
};
constexpr std::array<uint8_t, 16> kSigSettingsOnActivate = {
    0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54,
    0x56, 0x57, 0x55, 0x53, 0x48, 0x81, 0xEC, 0x78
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
constexpr std::array<uint8_t, 14> kSigSetLightEditing = {
    0x89, 0xCA, 0x48, 0x8B, 0x0D, 0xF7, 0xA6, 0xB1,
    0x05, 0xE9, 0x62, 0x6D, 0xF0, 0xFC
};
constexpr std::array<uint8_t, 4> kSigSetLightEditingField = {
    0x88, 0x51, 0x58, 0xC3
};
constexpr std::array<uint8_t, 16> kSigWeatherUpdate = {
    0x56, 0x57, 0x48, 0x83, 0xEC, 0x28, 0x80, 0x3D,
    0x43, 0x19, 0x0B, 0x0A, 0x00, 0x0F, 0x85, 0xA8
};

// Curated GTA VI 1.0.2.1 weather presets (resolved dynamically by JOAAT hash from g_WeatherTable,
// never hardcoded indices). First 12 are default; last 4 enabled only when IncludeExtremeWeather=1.
struct WeatherPresetDef {
    const char* name;
    uint32_t    hash;
    bool        extreme;
};

constexpr std::array<WeatherPresetDef, 16> kWeatherPresetDefs = {{
    { "Clear",          0xF5A87B65u, false },
    { "Sunny",          0x614A1F91u, false },
    { "Clouds",         0x30FDAF5Cu, false },
    { "Overcast",       0xBB898D2Du, false },
    { "Dark Overcast",  0x19D4F1D9u, false },
    { "Misty",          0x5974E8E5u, false },
    { "Fog",            0xD61BDE01u, false },
    { "Drizzle",        0x995C7F44u, false },
    { "Shower",         0xE72679D5u, false },
    { "Rain",           0x54A69840u, false },
    { "Thunder",        0xB677829Fu, false },
    { "Thunderstorm",   0x7C1C4A13u, false },
    { "Tropical Storm", 0x06695AA4u, true  },
    { "Hurricane",      0x320D0951u, true  },
    { "Sandstorm",      0xB17F6111u, true  },
    { "Hail",           0x75A9E268u, true  },
}};

struct ResolvedWeatherPreset {
    const char* name  = nullptr;
    uint32_t    hash  = 0u;
    int32_t     index = -1;
};

struct ClockHMSM {
    int32_t hour = 0;
    int32_t min  = 0;
    int32_t sec  = 0;
    int32_t ms   = 0;
};

struct PhotoEnvSnapshot {
    int32_t  clock_hour              = 0;
    int32_t  clock_min               = 0;
    int32_t  clock_sec               = 0;
    int32_t  clock_ms                = 0;
    int32_t  weather_prev_idx        = 0;
    int32_t  weather_next_idx        = 0;
    float    weather_interp          = 0.0f;
    uint8_t  weather_persist         = 0u;
    int32_t  weather_extra_idx       = -1;
    uint32_t weather_extra_state[6]  = {};
    int32_t  weather_override_idx    = -1;
    uint8_t  weather_frozen          = 0u;
    int32_t  weather_force_idx       = -1;
};

struct EnvInputState {
    uint64_t last_qpc               = 0u;
    int      pad_time_dir           = 0;
    float    pad_time_hold_sec      = 0.0f;
    int      pad_weather_dir        = 0;
    float    pad_weather_repeat_sec = 0.0f;
    float    pad_reset_hold_sec     = 0.0f;
    bool     pad_reset_fired        = false;
    int      kb_time_dir            = 0;
    float    kb_time_hold_sec       = 0.0f;
    int      kb_weather_dir         = 0;
    float    kb_weather_repeat_sec  = 0.0f;
    bool     kb_reset_was_down      = false;
};

// Minimal XInput structs (resolved dynamically so zero extra import dependencies).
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
constexpr uint16_t kPadStart         = 0x0010u;
constexpr uint16_t kPadBack          = 0x0020u;
constexpr uint16_t kPadLeftThumb     = 0x0040u;
constexpr uint16_t kPadRightThumb    = 0x0080u;
constexpr uint16_t kPadLeftShoulder  = 0x0100u;
constexpr uint16_t kPadRightShoulder = 0x0200u;
// Default PadModeToggle = View/Back button (strictly when Start/LB/RB are NOT held).
// R3 is GTA VI's native Lighting "Warp Light to Camera" (PHOTOMODE_WARP_LIGHT / uiInputMessageToggleExtraInfo)
// and L3 is native "Reset Camera" (PHOTOMODE_RESET_CAMERA / rage__fwuiInputMessageRename).
constexpr uint16_t kPadDefaultModeToggle = kPadBack;

using UpdateStateFn        = void(__fastcall*)(void* dir);
using PhotoCamUpdateFn     = void(__fastcall*)(void* cam);
using SettingsOnActivateFn = void(__fastcall*)(void* beh);
using WeatherUpdateFn      = void(__fastcall*)();
using IsAFn                = uint8_t(__fastcall*)(const void* obj, uint32_t class_hash);
using XInputGetStateFn     = uint32_t(WINAPI*)(uint32_t dwUserIndex, XInputState* pState);

struct Vec3 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

struct FreeCamState {
    void*    active_cam         = nullptr;
    Vec3     anchor_pos{};
    Vec3     free_pos{};
    Vec3     vel_world{};
    float    init_yaw           = 0.0f;
    float    init_pitch         = 0.0f;
    float    init_roll          = 0.0f;
    float    init_fov           = 0.0f;
    float    init_ui_roll_deg   = 0.0f;
    bool     ui_roll_latched    = false;
    bool     resync_orbit       = false;
    float    yaw                = 0.0f;
    float    pitch              = 0.0f;
    float    prev_orbit_yaw     = 0.0f;
    float    prev_orbit_pitch   = 0.0f;
    float    orbit_active_timer = 0.0f;
    float    smooth_look_x      = 0.0f;
    float    smooth_look_y      = 0.0f;
    uint32_t frame_index        = 0u;
    uint64_t last_tick_qpc      = 0u;
    bool     set_flag_0x04      = false;
};

constexpr uint64_t kPadBackTapMaxMs = 350u; // max clean tap duration for BACK when EnableEnvScrub=1

struct PadToggleReleaseState {
    bool     armed        = false; // target combo pressed cleanly without forbidden chord modifiers
    bool     contaminated = false; // forbidden chord button or env scrub seen before full release
    uint64_t press_ms     = 0u;    // GetTickCount64() timestamp when armed (caps long BACK holds)
};

// Global hook/lifecycle state.
vise::Host    g_host{};
vise_handle_t g_hook_update_state{};
vise_handle_t g_hook_photo_cam_update{};
vise_handle_t g_hook_settings_activate{};
vise_handle_t g_hook_weather_update{};
vise_handle_t g_tick_handle{};

UpdateStateFn        g_orig_update_state      = nullptr;
PhotoCamUpdateFn     g_orig_photo_cam_update  = nullptr;
SettingsOnActivateFn g_orig_settings_activate = nullptr;
WeatherUpdateFn      g_orig_weather_update    = nullptr;
XInputGetStateFn     g_xinput_get_state       = nullptr;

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

std::atomic<uint64_t> g_image_base{0u};
std::atomic<uint64_t> g_image_size{0u};
double                g_qpc_inv_freq = 0.0;

std::atomic<bool>  g_enabled{true};
std::atomic<bool>  g_gameplay_free_cam{true};
std::atomic<bool>  g_override_script_locks{true};
std::atomic<bool>  g_preserve_cutscene_pose{true};
std::atomic<float> g_free_cam_radius{60.0f};
std::atomic<float> g_free_cam_speed{kDefaultFreeCamSpeed};
std::atomic<float> g_free_cam_look_speed{kDefaultFreeCamLookSpeed};
std::atomic<float> g_min_wide_fov_deg{75.0f};
std::atomic<bool>     g_debug_log{false};
std::atomic<int>      g_toggle_vk{VK_END};
std::atomic<uint16_t> g_pad_mode_toggle_mask{kPadDefaultModeToggle};

// [Environment] Photo-Mode-ONLY Time & Weather scrubbing configuration.
std::atomic<bool>  g_enable_env_scrub{true};
std::atomic<float> g_time_scrub_hours_per_sec{3.0f};
std::atomic<int>   g_time_step_minutes{15};
std::atomic<bool>  g_include_extreme_weather{false};

std::atomic<bool> g_xinput_resolve_tried{false};
std::atomic<bool> g_light_mgr_verified{false};
std::atomic<bool> g_env_globals_verified{false};

// Photo-Mode-ONLY Time & Weather runtime state (lazy snapshot, atomic idempotent restore).
std::atomic<int32_t>  g_weather_refresh_frames{0};
std::atomic<bool>     g_env_dirty{false};
std::atomic<void*>    g_env_last_cam{nullptr};
std::mutex            g_env_mutex;
PhotoEnvSnapshot      g_env_snapshot{};
double                g_env_time_minutes   = 0.0;
bool                  g_env_time_active    = false;
int32_t               g_env_weather_cursor = -1;
std::array<ResolvedWeatherPreset, 16> g_weather_presets{};
size_t                g_weather_preset_count  = 0u;
uint64_t              g_weather_table_cached  = 0u;
uint32_t              g_weather_count_cached  = 0u;
EnvInputState         g_env_input{};
uint64_t              g_last_lightbox_diag_ms = 0u;
uint64_t              g_last_time_log_ms      = 0u;
std::atomic<uint64_t> g_env_scrub_count{0u};
std::atomic<uint64_t> g_env_restore_count{0u};

// State accessed on the game's camera update thread (shared fields synchronized via atomics/mutex).
std::atomic<void*> g_photo_dir{nullptr};
std::atomic<bool>  g_freecam_session{false};
std::atomic<bool>  g_session_is_gameplay{false};
std::atomic<bool>  g_gameplay_mode_free{true}; // live gameplay Free Cam (true) vs vanilla Orbit Cam (false)
std::atomic<bool>  g_pending_native_reset{false};
std::atomic<float> g_entry_live_fov{0.0f};
std::atomic<int32_t> g_entry_move_ref2{0};
bool               g_toggle_was_down        = false;
PadToggleReleaseState g_pad_toggle_state{};
bool               g_input_lock_logged      = false;
uint64_t           g_last_key_poll_ms       = 0;
bool               g_unlocked_this_entry    = false;
bool               g_logged_cam_this_entry  = false;
bool               g_logged_disabled_notice = false;
std::atomic<uint64_t> g_unlock_count{0u};
std::atomic<uint64_t> g_freecam_frames{0u};
std::atomic<uint64_t> g_mode_toggles{0u};
std::atomic<uint64_t> g_light_lock_frames{0u};
std::mutex         g_fc_roll_mutex;
FreeCamState       g_fc{};

std::mutex g_log_mutex;
FILE*      g_log_file = nullptr;

// ---- Math & 1.0.2.1 32m XY tile-packing helpers -----------------------------------------------

Vec3 vec_add(Vec3 a, Vec3 b) { return { a.x + b.x, a.y + b.y, a.z + b.z }; }
Vec3 vec_sub(Vec3 a, Vec3 b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
Vec3 vec_scale(Vec3 a, float s) { return { a.x * s, a.y * s, a.z * s }; }
float vec_dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec3 vec_cross(Vec3 a, Vec3 b)
{
    return {
        a.y * b.z - a.z * b.y,
        a.z * b.x - a.x * b.z,
        a.x * b.y - a.y * b.x
    };
}
float vec_len(Vec3 a) { return std::sqrt(vec_dot(a, a)); }
bool vec_finite(Vec3 a) { return std::isfinite(a.x) && std::isfinite(a.y) && std::isfinite(a.z); }

Vec3 vec_normalize(Vec3 a, Vec3 fallback)
{
    const float len = vec_len(a);
    if (!std::isfinite(len) || len < 1e-5f)
        return fallback;
    return vec_scale(a, 1.0f / len);
}

float wrap_pi(float rad)
{
    if (!std::isfinite(rad))
        return 0.0f;
    while (rad > kPi)  rad -= kTwoPi;
    while (rad < -kPi) rad += kTwoPi;
    return rad;
}

// Verified 1.0.2.1 32m XY tile-packing (0x00ED5520 / 0x03222E97):
//   Constant [0x146159C90] = (32.0f, 32.0f, 0.0f, 0.0f) — only X and Y are tiled; Z is raw float.
Vec3 unpack_tile_pos(const float* v4)
{
    uint32_t wbits = 0u;
    std::memcpy(&wbits, v4 + 3, sizeof(wbits));
    const int16_t tx = static_cast<int16_t>(wbits & 0xFFFFu);
    const int16_t ty = static_cast<int16_t>((wbits >> 16u) & 0xFFFFu);
    return {
        v4[0] + 32.0f * static_cast<float>(tx),
        v4[1] + 32.0f * static_cast<float>(ty),
        v4[2]
    };
}

void pack_tile_pos(Vec3 world, float* out_v4)
{
    if (!vec_finite(world) || !out_v4)
        return;
    const float txf = std::trunc(world.x / 32.0f);
    const float tyf = std::trunc(world.y / 32.0f);
    const int16_t tx = static_cast<int16_t>(std::clamp(txf, -32767.0f, 32767.0f));
    const int16_t ty = static_cast<int16_t>(std::clamp(tyf, -32767.0f, 32767.0f));
    out_v4[0] = world.x - 32.0f * static_cast<float>(tx);
    out_v4[1] = world.y - 32.0f * static_cast<float>(ty);
    out_v4[2] = world.z;
    const uint32_t wbits = static_cast<uint32_t>(static_cast<uint16_t>(tx)) |
                           (static_cast<uint32_t>(static_cast<uint16_t>(ty)) << 16u);
    std::memcpy(out_v4 + 3, &wbits, sizeof(wbits));
}

void build_basis_from_ypr(float yaw, float pitch, float roll, Vec3& out_right, Vec3& out_front, Vec3& out_up)
{
    const float cp = std::cos(pitch);
    const float sp = std::sin(pitch);
    const float sy = std::sin(yaw);
    const float cy = std::cos(yaw);

    // Matches verified RAGE / 0x01DBBE82 convention: yaw = atan2(-front.x, front.y), pitch = asin(front.z).
    out_front = vec_normalize({ -sy * cp, cy * cp, sp }, { 0.0f, 1.0f, 0.0f });

    // Right = normalize(Front x WorldUp); Up0 = Right0 x Front.
    Vec3 world_up{ 0.0f, 0.0f, 1.0f };
    if (std::fabs(out_front.z) > 0.999f) {
        world_up = { 0.0f, 1.0f, 0.0f };
    }
    const Vec3 right0 = vec_normalize(vec_cross(out_front, world_up), { 1.0f, 0.0f, 0.0f });
    const Vec3 up0    = vec_normalize(vec_cross(right0, out_front), { 0.0f, 0.0f, 1.0f });

    // Matches verified GTA VI 1.0.2.1 Roll/Up component (0x007C6310 / 0x007C686A) &
    // camPhotoModeSettingsBehavior::OnActivate (0x0425D411: atan2f(-Right.z, Up.z)):
    // positive roll rotates around +Front so Up moves toward +Right and Right moves toward -Up.
    const float cr = std::cos(roll);
    const float sr = std::sin(roll);
    out_right = vec_normalize(vec_sub(vec_scale(right0, cr), vec_scale(up0, sr)), right0);
    out_up    = vec_normalize(vec_add(vec_scale(up0, cr), vec_scale(right0, sr)), up0);
}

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

float apply_response_curve(float s)
{
    const float sc = std::clamp(s, 0.0f, 1.0f);
    // Gentle fine-framing response near deadzone (0.20*s + 0.80*s^2), full authority at 1.0.
    return sc * (0.20f + 0.80f * sc);
}

float exp_smooth_alpha(float dt, float tau)
{
    if (!std::isfinite(dt) || dt <= 0.0f || tau <= 1e-5f)
        return 1.0f;
    return std::clamp(1.0f - std::exp(-dt / tau), 0.0f, 1.0f);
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

    canonical_out = "END (fallback)";
    return VK_END;
}

uint16_t parse_pad_combo(std::string_view raw, std::string& canonical_out)
{
    const std::string s = trim_upper(raw);
    if (s.empty() || s == "NONE" || s == "OFF" || s == "0") {
        canonical_out = "NONE";
        return 0u;
    }
    if (s == "BACK" || s == "VIEW" || s == "SELECT") {
        canonical_out = "BACK";
        return kPadBack;
    }
    if (s == "START" || s == "MENU") {
        canonical_out = "START";
        return kPadStart;
    }
    if (s == "L3+R3" || s == "LS+RS" || s == "R3+L3" || s == "RS+LS") {
        canonical_out = "L3+R3";
        return kPadLeftThumb | kPadRightThumb;
    }
    if (s == "R3" || s == "RS") {
        canonical_out = "R3";
        return kPadRightThumb;
    }
    if (s == "LB+RB") {
        canonical_out = "LB+RB";
        return kPadLeftShoulder | kPadRightShoulder;
    }
    canonical_out = "BACK (fallback)";
    return kPadDefaultModeToggle;
}

float read_ini_float(const std::wstring& ini_path, const wchar_t* section,
                     const wchar_t* key, float def_val, float min_val, float max_val)
{
    wchar_t buf[64] = {};
    wchar_t def_buf[64] = {};
    std::swprintf(def_buf, std::size(def_buf), L"%.3f", static_cast<double>(def_val));
    GetPrivateProfileStringW(section, key, def_buf, buf, static_cast<DWORD>(std::size(buf)), ini_path.c_str());
    wchar_t* endp = nullptr;
    const double parsed = std::wcstod(buf, &endp);
    if (!endp || endp == buf || !std::isfinite(parsed))
        return def_val;
    return std::clamp(static_cast<float>(parsed), min_val, max_val);
}

void load_config(const std::wstring& ini_path)
{
    const bool  enabled        = GetPrivateProfileIntW(L"General", L"Enabled", 1, ini_path.c_str()) != 0;
    const bool  gameplay_fc    = GetPrivateProfileIntW(L"General", L"GameplayFreeCam", 1, ini_path.c_str()) != 0;
    const bool  override_locks = GetPrivateProfileIntW(L"General", L"OverrideScriptLocks", 1, ini_path.c_str()) != 0;
    const bool  preserve_pose  = GetPrivateProfileIntW(L"General", L"PreserveCutscenePose", 1, ini_path.c_str()) != 0;
    const float radius_m       = read_ini_float(ini_path, L"General", L"FreeCamRadius", 60.0f, 5.0f, 500.0f);
    const float speed_mps      = read_ini_float(ini_path, L"General", L"FreeCamSpeed", kDefaultFreeCamSpeed, 0.5f, 30.0f);
    const float look_speed_rps = read_ini_float(ini_path, L"General", L"FreeCamLookSpeed", kDefaultFreeCamLookSpeed, 0.2f, 5.0f);
    const float min_wide_fov   = read_ini_float(ini_path, L"General", L"MinWideFovDeg", 75.0f, 40.0f, 110.0f);
    const bool  debug_log      = GetPrivateProfileIntW(L"General", L"DebugLog", 0, ini_path.c_str()) != 0;

    const bool  enable_env_scrub   = GetPrivateProfileIntW(L"Environment", L"EnableEnvScrub", 1, ini_path.c_str()) != 0;
    const float time_scrub_hps     = read_ini_float(ini_path, L"Environment", L"TimeScrubHoursPerSec", 3.0f, 0.25f, 24.0f);
    const int   time_step_min_raw  = GetPrivateProfileIntW(L"Environment", L"TimeStepMinutes", 15, ini_path.c_str());
    const int   time_step_min      = std::clamp(time_step_min_raw, 1, 180);
    const bool  include_extreme_wx = GetPrivateProfileIntW(L"Environment", L"IncludeExtremeWeather", 0, ini_path.c_str()) != 0;

    wchar_t key_w[64] = {};
    GetPrivateProfileStringW(L"General", L"ToggleKey", L"END", key_w, static_cast<DWORD>(std::size(key_w)), ini_path.c_str());
    char key_utf8[64] = {};
    WideCharToMultiByte(CP_UTF8, 0, key_w, -1, key_utf8, static_cast<int>(sizeof(key_utf8) - 1), nullptr, nullptr);

    wchar_t pad_w[64] = {};
    GetPrivateProfileStringW(L"General", L"PadModeToggle", L"BACK", pad_w, static_cast<DWORD>(std::size(pad_w)), ini_path.c_str());
    char pad_utf8[64] = {};
    WideCharToMultiByte(CP_UTF8, 0, pad_w, -1, pad_utf8, static_cast<int>(sizeof(pad_utf8) - 1), nullptr, nullptr);

    std::string key_label;
    const int vk = parse_vk_name(key_utf8, key_label);
    std::string pad_label;
    const uint16_t pad_mask = parse_pad_combo(pad_utf8, pad_label);

    g_enabled.store(enabled, std::memory_order_relaxed);
    g_gameplay_free_cam.store(gameplay_fc, std::memory_order_relaxed);
    g_gameplay_mode_free.store(gameplay_fc, std::memory_order_relaxed);
    g_override_script_locks.store(override_locks, std::memory_order_relaxed);
    g_preserve_cutscene_pose.store(preserve_pose, std::memory_order_relaxed);
    g_free_cam_radius.store(radius_m, std::memory_order_relaxed);
    g_free_cam_speed.store(speed_mps, std::memory_order_relaxed);
    g_free_cam_look_speed.store(look_speed_rps, std::memory_order_relaxed);
    g_min_wide_fov_deg.store(min_wide_fov, std::memory_order_relaxed);
    g_debug_log.store(debug_log, std::memory_order_relaxed);
    g_toggle_vk.store(vk, std::memory_order_relaxed);
    g_pad_mode_toggle_mask.store(pad_mask, std::memory_order_relaxed);
    g_enable_env_scrub.store(enable_env_scrub, std::memory_order_relaxed);
    g_time_scrub_hours_per_sec.store(time_scrub_hps, std::memory_order_relaxed);
    g_time_step_minutes.store(time_step_min, std::memory_order_relaxed);
    g_include_extreme_weather.store(include_extreme_wx, std::memory_order_relaxed);

    log_line(VISE_LOG_INFO, true,
             "config: Enabled=%d GameplayFreeCam=%d OverrideScriptLocks=%d PreservePose=%d FreeCamRadius=%.1fm Speed=%.1fm/s LookSpeed=%.2frad/s MinWideFov=%.1f DebugLog=%d ToggleKey=%s (vk=0x%02X) PadModeToggle=%s (0x%04X) EnvScrub=%d TimeHps=%.2f TimeStep=%dm ExtremeWx=%d",
             enabled ? 1 : 0, gameplay_fc ? 1 : 0, override_locks ? 1 : 0, preserve_pose ? 1 : 0,
             static_cast<double>(radius_m), static_cast<double>(speed_mps), static_cast<double>(look_speed_rps),
             static_cast<double>(min_wide_fov),
             debug_log ? 1 : 0, key_label.c_str(), vk, pad_label.c_str(), static_cast<unsigned>(pad_mask),
             enable_env_scrub ? 1 : 0, static_cast<double>(time_scrub_hps), time_step_min,
             include_extreme_wx ? 1 : 0);
}

// ---- Memory, XInput & signature verification --------------------------------------------------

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

// Zero-syscall runtime SEH safe read/write helpers (<10 ns, zero C++ unwind objects).
// VirtualQuery under VODKA's sparse VAD tree costs ~3-4 ms per call and is strictly init-only.
inline bool is_canonical_user_addr(uint64_t addr, size_t len) noexcept
{
    if (addr < 0x10000ull || len == 0u || addr > 0x00007FFFFFFF0000ull)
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

bool safe_is_a(const void* obj, uint32_t class_hash)
{
    const uint64_t image_base = g_image_base.load(std::memory_order_acquire);
    const uint64_t image_size = g_image_size.load(std::memory_order_acquire);
    if (!obj || image_base == 0u || image_size == 0u)
        return false;
    const auto obj_addr = reinterpret_cast<uint64_t>(obj);
    const void* const* vtable = nullptr;
    if (!safe_read_pod(obj_addr, vtable) || !vtable)
        return false;
    void* fn_ptr = nullptr;
    if (!safe_read_pod(reinterpret_cast<uint64_t>(vtable) + sizeof(void*), fn_ptr) || !fn_ptr)
        return false;
    const uint64_t fn_addr = reinterpret_cast<uint64_t>(fn_ptr);
    if (fn_addr < image_base || fn_addr >= image_base + image_size)
        return false;
    const auto fn = reinterpret_cast<IsAFn>(fn_ptr);
    return fn(obj, class_hash) != 0;
}

void resolve_xinput()
{
    if (std::atomic_ref<XInputGetStateFn>(g_xinput_get_state).load(std::memory_order_acquire) ||
        g_xinput_resolve_tried.exchange(true, std::memory_order_acq_rel)) {
        return;
    }

    // Load real Windows XInput directly from System32 (never VISE's bin\xinput1_4.dll proxy).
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
                    std::atomic_ref<XInputGetStateFn>(g_xinput_get_state).store(
                        reinterpret_cast<XInputGetStateFn>(p), std::memory_order_release);
                    char narrow[64] = {};
                    WideCharToMultiByte(CP_UTF8, 0, name, -1, narrow, static_cast<int>(sizeof(narrow) - 1), nullptr, nullptr);
                    log_line(VISE_LOG_INFO, g_debug_log.load(std::memory_order_relaxed),
                             "resolved System32 XInput (%s) for slots 0..3", narrow);
                    return;
                }
                FreeLibrary(h);
            }
        }
    }

    // Rule 3: NEVER fall back to unscoped LoadLibraryW/GetModuleHandleW("xinput1_4.dll"),
    // which would resolve VISE's bin\xinput1_4.dll proxy instead of Windows System32 XInput.
    log_line(VISE_LOG_WARN, true, "failed to resolve System32 XInputGetState — keyboard free-cam still active");
}

// Pure window-property gate: returns true ONLY when a same-process foreground window is
// the main game window (never a same-process WS_EX_LAYERED / WS_EX_TOOLWINDOW / WS_EX_NOACTIVATE
// overlay such as Modmee / SimpleCamera / ExtendedShops, owned dialog, or secondary window).
[[nodiscard]] inline bool is_main_game_window_props(
    bool     same_pid,
    bool     is_visible,
    bool     is_iconic,
    LONG_PTR ex_style,
    bool     has_owner,
    HWND     fg,
    HWND     main_game_hwnd) noexcept
{
    if (!fg || !same_pid || !is_visible || is_iconic)
        return false;
    if ((ex_style & (WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE)) != 0)
        return false;
    if (has_owner)
        return false;
    if (main_game_hwnd != nullptr && fg != main_game_hwnd)
        return false;
    return true;
}

struct MainGameWindowSearch {
    DWORD pid       = 0;
    HWND  best_hwnd = nullptr;
    int64_t best_area = 0;
};

BOOL CALLBACK enum_main_game_window_cb(HWND h, LPARAM lp)
{
    auto* st = reinterpret_cast<MainGameWindowSearch*>(lp);
    if (!st || !h || !IsWindowVisible(h) || IsIconic(h))
        return TRUE;
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (pid != st->pid)
        return TRUE;
    const LONG_PTR ex = GetWindowLongPtrW(h, GWL_EXSTYLE);
    if ((ex & (WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE)) != 0)
        return TRUE;
    if (GetWindow(h, GW_OWNER) != nullptr)
        return TRUE;
    RECT rc{};
    if (!GetWindowRect(h, &rc))
        return TRUE;
    const int64_t w = static_cast<int64_t>(rc.right) - static_cast<int64_t>(rc.left);
    const int64_t h_px = static_cast<int64_t>(rc.bottom) - static_cast<int64_t>(rc.top);
    if (w < 160 || h_px < 120)
        return TRUE;
    const int64_t area = w * h_px;
    if (area > st->best_area) {
        st->best_area = area;
        st->best_hwnd = h;
    }
    return TRUE;
}

std::atomic<HWND>     g_cached_main_game_hwnd{nullptr};
std::atomic<uint64_t> g_cached_main_game_hwnd_ms{0u};

HWND get_cached_main_game_window()
{
    const uint64_t now = GetTickCount64();
    const HWND cached = g_cached_main_game_hwnd.load(std::memory_order_acquire);
    const uint64_t last_ms = g_cached_main_game_hwnd_ms.load(std::memory_order_relaxed);
    if (cached && IsWindow(cached) && IsWindowVisible(cached) &&
        now >= last_ms && (now - last_ms) < 500u) {
        return cached;
    }
    MainGameWindowSearch search{};
    search.pid = GetCurrentProcessId();
    EnumWindows(&enum_main_game_window_cb, reinterpret_cast<LPARAM>(&search));
    g_cached_main_game_hwnd.store(search.best_hwnd, std::memory_order_release);
    g_cached_main_game_hwnd_ms.store(now, std::memory_order_relaxed);
    return search.best_hwnd;
}

bool is_foreground_main_game_window(HWND fg)
{
    if (!fg)
        return false;
    DWORD pid = 0;
    GetWindowThreadProcessId(fg, &pid);
    if (pid != GetCurrentProcessId())
        return false;
    const LONG_PTR ex = GetWindowLongPtrW(fg, GWL_EXSTYLE);
    const bool has_owner = (GetWindow(fg, GW_OWNER) != nullptr);
    const HWND main_hwnd = get_cached_main_game_window();
    return is_main_game_window_props(
        true,
        IsWindowVisible(fg) != FALSE,
        IsIconic(fg) != FALSE,
        ex,
        has_owner,
        fg,
        main_hwnd);
}

bool is_game_foreground()
{
    const HWND fg = GetForegroundWindow();
    return is_foreground_main_game_window(fg);
}

bool is_gamepad_allowed()
{
    const HWND fg = GetForegroundWindow();
    if (!fg)
        return true; // Moonlight/Sunshine borderless or null-fg desktop edge case
    return is_foreground_main_game_window(fg);
}

enum class ToggleKeyAction : uint8_t {
    NoOp = 0,
    ToggleFreeOrbit,
    TogglePluginEnabled,
};

// End-key scoping: inside gameplay Photo Mode toggles Free/Orbit; inside cutscene or any other
// Photo Mode stays a clean no-op (NEVER disables the plugin mid-Photo Mode!); outside Photo Mode
// toggles plugin enabled/disabled.
[[nodiscard]] inline constexpr ToggleKeyAction decide_toggle_key_action(
    bool in_gameplay_photo,
    bool in_any_photo_mode,
    bool ui_locked) noexcept
{
    if (in_gameplay_photo)
        return ToggleKeyAction::ToggleFreeOrbit;
    if (in_any_photo_mode || ui_locked)
        return ToggleKeyAction::NoOp;
    return ToggleKeyAction::TogglePluginEnabled;
}

bool is_photo_mode_active_now(const uint8_t* dir)
{
    const uint64_t image_base = g_image_base.load(std::memory_order_acquire);
    if (!dir || image_base == 0u)
        return false;
    uint8_t photo_flags = 0u;
    uint8_t flags434    = 0u;
    if (!safe_read_pod(image_base + kRvaPhotoModeFlags, photo_flags) ||
        !safe_read_pod(reinterpret_cast<uint64_t>(dir) + kOffDirectorStateFlags, flags434)) {
        return false;
    }
    return ((photo_flags & 0x20u) != 0u) && ((flags434 & 0x02u) != 0u);
}

void toggle_gameplay_photo_mode(const char* source)
{
    const bool next = !g_gameplay_mode_free.load(std::memory_order_acquire);
    g_gameplay_mode_free.store(next, std::memory_order_release);
    const uint64_t tc = g_mode_toggles.fetch_add(1u, std::memory_order_relaxed) + 1u;
    log_line(VISE_LOG_INFO, true,
             "gameplay photo mode switch #%llu (%s) -> %s",
             static_cast<unsigned long long>(tc),
             source,
             next ? "FREE CAM" : "ORBIT CAM");
}

void* get_live_photo_dir();
bool is_alert_screen_active();
bool is_positioned_light_editing_active();
bool is_dir_move_locked(const uint8_t* dir, int32_t& out_ref2) noexcept;
bool restore_env_snapshot_if_dirty(const char* reason);
void reset_env_input_state();

// Clean-release trigger for PadModeToggle (eliminates rising-edge chord race with
// VODKA LB+RB+Back and Moonlight Back+Start when PadModeToggle=BACK or START, and caps
// hold duration at 350ms when BACK also acts as the Photo Mode Time/Weather modifier).
bool update_pad_toggle_release(
    PadToggleReleaseState& st,
    uint16_t               buttons,
    uint16_t               pad_mask,
    uint64_t               now_ms,
    bool                   enforce_tap_max_ms) noexcept
{
    if (pad_mask == 0u) {
        st = {};
        return false;
    }
    uint16_t forbidden = 0u;
    if (pad_mask == kPadBack) {
        forbidden = kPadStart | kPadLeftShoulder | kPadRightShoulder;
    } else if (pad_mask == kPadStart) {
        forbidden = kPadBack | kPadLeftShoulder | kPadRightShoulder;
    }

    const bool mask_down     = (buttons & pad_mask) == pad_mask;
    const bool any_mask_down = (buttons & pad_mask) != 0u;
    const bool bad_down      = (buttons & forbidden) != 0u;

    if (bad_down) {
        st.armed        = false;
        st.contaminated = true;
        st.press_ms     = 0u;
        return false;
    }
    if (mask_down) {
        if (!st.contaminated && !st.armed) {
            st.armed    = true;
            st.press_ms = now_ms;
        }
        return false;
    }
    if (!any_mask_down) {
        bool fire = st.armed && !st.contaminated;
        if (fire && enforce_tap_max_ms) {
            fire = (st.press_ms > 0u) && (now_ms >= st.press_ms) && ((now_ms - st.press_ms) <= kPadBackTapMaxMs);
        }
        st.armed        = false;
        st.contaminated = false;
        st.press_ms     = 0u;
        return fire;
    }
    return false;
}

void poll_toggle_hotkey()
{
    const uint64_t now = GetTickCount64();
    if (now - g_last_key_poll_ms < 32u)
        return;
    g_last_key_poll_ms = now;

    // Periodic 300s changed-only counter summary (survives TerminateProcess exits).
    static uint64_t s_last_summary_ms = 0u;
    static uint64_t s_last_sum_total  = 0u;
    if (s_last_summary_ms == 0u) {
        s_last_summary_ms = now;
    } else if ((now - s_last_summary_ms) >= 300000u) {
        s_last_summary_ms = now;
        const uint64_t u  = g_unlock_count.load(std::memory_order_relaxed);
        const uint64_t f  = g_freecam_frames.load(std::memory_order_relaxed);
        const uint64_t t  = g_mode_toggles.load(std::memory_order_relaxed);
        const uint64_t l  = g_light_lock_frames.load(std::memory_order_relaxed);
        const uint64_t es = g_env_scrub_count.load(std::memory_order_relaxed);
        const uint64_t er = g_env_restore_count.load(std::memory_order_relaxed);
        const uint64_t tot = u + f + t + l + es + er;
        if (tot != s_last_sum_total) {
            s_last_sum_total = tot;
            log_line(VISE_LOG_INFO, false,
                     "periodic summary: unlocks=%llu freecam_frames=%llu mode_toggles=%llu light_lock_frames=%llu env_scrubs=%llu env_restores=%llu",
                     static_cast<unsigned long long>(u),
                     static_cast<unsigned long long>(f),
                     static_cast<unsigned long long>(t),
                     static_cast<unsigned long long>(l),
                     static_cast<unsigned long long>(es),
                     static_cast<unsigned long long>(er));
        }
    }

    const bool alert_open    = is_alert_screen_active();
    const bool light_editing = is_positioned_light_editing_active();
    int32_t dir_move_ref2 = 0;
    const auto* live_dir = static_cast<const uint8_t*>(get_live_photo_dir());
    const bool dir_move_locked = is_dir_move_locked(live_dir, dir_move_ref2);
    const bool ui_locked = alert_open || light_editing || dir_move_locked;
    const bool in_any_photo_mode =
        g_freecam_session.load(std::memory_order_acquire) ||
        is_photo_mode_active_now(live_dir);
    const bool in_gameplay_photo =
        !ui_locked &&
        g_freecam_session.load(std::memory_order_acquire) &&
        g_session_is_gameplay.load(std::memory_order_acquire) &&
        g_enabled.load(std::memory_order_relaxed) &&
        g_preserve_cutscene_pose.load(std::memory_order_relaxed);

    const int vk = g_toggle_vk.load(std::memory_order_relaxed);
    if (vk > 0) {
        const bool down = is_game_foreground() && ((GetAsyncKeyState(vk) & 0x8000) != 0);
        if (down && !g_toggle_was_down) {
            const ToggleKeyAction act = decide_toggle_key_action(in_gameplay_photo, in_any_photo_mode, ui_locked);
            if (act == ToggleKeyAction::ToggleFreeOrbit) {
                toggle_gameplay_photo_mode("keyboard");
            } else if (act == ToggleKeyAction::TogglePluginEnabled) {
                const bool next = !g_enabled.load(std::memory_order_relaxed);
                g_enabled.store(next, std::memory_order_relaxed);
                if (!next) {
                    (void)restore_env_snapshot_if_dirty("live_disable");
                    reset_env_input_state();
                }
                log_line(VISE_LOG_INFO, true, "live toggle -> %s", next ? "ENABLED" : "DISABLED");
            } else if (in_any_photo_mode && !ui_locked && g_debug_log.load(std::memory_order_relaxed)) {
                log_line(VISE_LOG_DEBUG, false,
                         "toggle key ignored inside non-gameplay photo mode (plugin stays enabled)");
            }
        }
        g_toggle_was_down = down;
    }

    // Controller Free Cam <-> Orbit Cam live toggle strictly inside normal gameplay Photo Mode
    // (cutscenes/cinematics stay Free Cam unlocked; suppressed during AlertScreen, Lightbox
    // editing, or director camera-move lock). Uses clean-release of BACK when !Start && !LB && !RB
    // so VODKA LB+RB+Back and Moonlight Back+Start never race. Polls System32 XInput slots 0..3.
    const uint16_t pad_mask = g_pad_mode_toggle_mask.load(std::memory_order_relaxed);
    if (in_gameplay_photo && pad_mask != 0u && is_gamepad_allowed()) {
        resolve_xinput();
        const auto xinput_fn = std::atomic_ref<XInputGetStateFn>(g_xinput_get_state).load(std::memory_order_acquire);
        uint16_t combined_buttons = 0u;
        if (xinput_fn) {
            for (uint32_t slot = 0u; slot < 4u; ++slot) {
                XInputState pad{};
                if (xinput_fn(slot, &pad) != 0u)
                    continue;
                combined_buttons |= pad.Gamepad.wButtons;
            }
        }
        const bool cap_tap_ms = g_enable_env_scrub.load(std::memory_order_relaxed) && (pad_mask == kPadBack);
        if (update_pad_toggle_release(g_pad_toggle_state, combined_buttons, pad_mask, now, cap_tap_ms)) {
            toggle_gameplay_photo_mode("gamepad");
        }
    } else if (!in_any_photo_mode) {
        g_pad_toggle_state = {};
    } else {
        // Keep contaminated=true while temporarily locked (AlertScreen / Lightbox / move-lock)
        // inside Photo Mode so releasing BACK after leaving a modal never fires a toggle.
        g_pad_toggle_state.armed        = false;
        g_pad_toggle_state.contaminated = true;
        g_pad_toggle_state.press_ms     = 0u;
    }
}

// Reads GTA VI's live Photo Mode UI Roll slider angle ONLY after camPhotoModeSettingsBehavior::OnActivate
// has initialized director params ([dir + 0x435] & 0x08 == bParamsInitialized) and valid roll limits.
// Prior to OnActivate on 2nd+ Photo Mode entries, ResetParams (0x05B77EE0) leaves params[5] = 1.0f while
// [dir + 0x3E0/+0x3E4] still hold [-90, +90] from the previous session — reading it early latched +90 deg
// and caused an exact 90-degree CCW frame roll once OnActivate reset params[5] to 0.5f (0 deg).
bool try_read_ui_roll_deg(const uint8_t* dir, float& out_deg)
{
    if (!dir)
        return false;
    const uint64_t dir_addr = reinterpret_cast<uint64_t>(dir);
    // SEH-safe check for (dir[kOffDirectorCapFlags] & kDirectorCapParamsReady) == 0u.
    uint8_t cap_flags = 0u;
    if (!safe_read_pod(dir_addr + kOffDirectorCapFlags, cap_flags) ||
        (cap_flags & kDirectorCapParamsReady) == 0u) {
        return false;
    }

    float min_r = 0.0f;
    float max_r = 0.0f;
    if (!safe_read_pod(dir_addr + kOffDirectorMinRollDeg, min_r) ||
        !safe_read_pod(dir_addr + kOffDirectorMaxRollDeg, max_r) ||
        !std::isfinite(min_r) || !std::isfinite(max_r) || (max_r - min_r) <= 1e-3f) {
        return false;
    }

    float t = 0.0f;
    if (!safe_read_pod(dir_addr + kOffDirectorParams + 5u * sizeof(float), t) || !std::isfinite(t))
        return false;

    // Match camPhotoModeDirector::GetParams (0x032237E0, 0x0322384F..0x03223868) blend interpolation.
    uint32_t blend_start_ms = 0u;
    if (safe_read_pod(dir_addr + kOffDirectorBlendStartMs, blend_start_ms) && blend_start_ms != 0u) {
        float b = 0.0f;
        float alpha = 0.0f;
        if (safe_read_pod(dir_addr + kOffDirectorBlendParams + 5u * sizeof(float), b) &&
            safe_read_pod(dir_addr + kOffDirectorBlendAlpha, alpha) &&
            std::isfinite(b) && std::isfinite(alpha)) {
            const float ac = std::clamp(alpha, 0.0f, 1.0f);
            t = t + (b - t) * ac;
        }
    }

    if (!std::isfinite(t))
        return false;

    const float tc = std::clamp(t, 0.0f, 1.0f);
    out_deg = min_r + (max_r - min_r) * tc;
    return std::isfinite(out_deg);
}

void* get_live_photo_dir()
{
    const uint64_t image_base = g_image_base.load(std::memory_order_acquire);
    if (image_base == 0u)
        return nullptr;
    void* live = nullptr;
    if (!safe_read_pod(image_base + kRvaPhotoModeDirectorPtr, live))
        return nullptr;
    if (live != nullptr) {
        g_photo_dir.store(live, std::memory_order_release);
    }
    return live;
}

bool is_alert_screen_active()
{
    const uint64_t image_base = g_image_base.load(std::memory_order_acquire);
    if (image_base == 0u)
        return false;
    const uint8_t* alert_mgr = nullptr;
    if (!safe_read_pod(image_base + kRvaAlertScreenMgrPtr, alert_mgr) || !alert_mgr)
        return false;
    uint32_t active = 0u;
    if (!safe_read_pod(reinterpret_cast<uint64_t>(alert_mgr) + kOffAlertScreenActive, active))
        return false;
    return active != 0u;
}

// Binary-verified (1.0.2.1): GRAPHICS::_SET_IS_POSITIONED_LIGHT_EDITING_ACTIVE (0x04512900 -> 0x01419670)
// writes byte [*(g_image_base + 0x0A02D000) + 0x58] whenever Photo Studio enters/exits Lightbox
// (Positioned Light) editing mode. Zero-syscall SEH read; fail-closed if init signature check failed.
bool is_positioned_light_editing_active()
{
    if (!g_light_mgr_verified.load(std::memory_order_relaxed))
        return false;
    const uint64_t image_base = g_image_base.load(std::memory_order_acquire);
    if (image_base == 0u)
        return false;
    uint64_t light_mgr = 0u;
    if (!safe_read_pod(image_base + kRvaPhotoLightMgrPtr, light_mgr) || light_mgr == 0u)
        return false;
    uint8_t editing = 0u;
    if (!safe_read_pod(light_mgr + kOffPhotoLightEditing, editing))
        return false;
    return editing != 0u;
}

bool is_dir_move_locked(const uint8_t* dir, int32_t& out_ref2) noexcept
{
    out_ref2 = 0;
    if (!dir)
        return false;
    if (!safe_read_pod(reinterpret_cast<uint64_t>(dir) + kOffDirectorRestrictRef2, out_ref2))
        return false;
    int32_t baseline = g_entry_move_ref2.load(std::memory_order_acquire);
    if (out_ref2 < baseline) {
        const int32_t clamped = (out_ref2 > 0) ? out_ref2 : 0;
        g_entry_move_ref2.store(clamped, std::memory_order_release);
        baseline = clamped;
    }
    return out_ref2 > baseline;
}

void reset_freecam_state()
{
    std::lock_guard<std::mutex> lock(g_fc_roll_mutex);
    g_fc = FreeCamState{};
    g_entry_live_fov.store(0.0f, std::memory_order_release);
    g_pending_native_reset.store(false, std::memory_order_release);
    g_input_lock_logged = false;
}

// ---- Item 5: Post-Update camFrame::m_Flags preservation & Lightbox telemetry ------------------

// Computes post-orig(cam) camFrame::m_Flags ([cam + 0xC4]).
// - Preserves DLSS/Ray Reconstruction/FG temporal motion vectors on normal moving frames by
//   clearing ONLY kCamFlagHasCutPos (0x04) that we injected before orig(cam).
// - NEVER strips kCamFlagHasCutOrient (0x08 / SetOrbitOrient) when light_editing == true,
//   when (orig_upd_flags & 0x08) != 0, or when ((post_upd_flags & 0x08) != 0 && !did_reset).
// - Asserts kCamFlagCutMask (0x0C) on single-frame Reset Camera teleports (did_reset).
[[nodiscard]] inline constexpr uint16_t compute_post_cam_update_flags(
    uint16_t orig_upd_flags,
    uint16_t post_upd_flags,
    bool     injected_cut_pos,
    bool     light_editing,
    bool     did_reset,
    bool     is_entry_frame,
    bool     is_live_reentry_from_orbit) noexcept
{
    if (did_reset) {
        return static_cast<uint16_t>(post_upd_flags | kCamFlagCutMask);
    }
    uint16_t out = post_upd_flags;
    if (is_entry_frame && !is_live_reentry_from_orbit) {
        if (injected_cut_pos) {
            out = static_cast<uint16_t>(out & ~kCamFlagHasCutPos);
        }
        out = static_cast<uint16_t>(out | (orig_upd_flags & kCamFlagCutMask));
        return out;
    }
    if (injected_cut_pos) {
        out = static_cast<uint16_t>(out & ~kCamFlagHasCutPos);
    }
    if (light_editing && (orig_upd_flags & kCamFlagHasCutOrient) != 0u) {
        out = static_cast<uint16_t>(out | kCamFlagHasCutOrient);
    }
    return out;
}

// Throttled (~4 Hz) DebugLog=1 Lightbox diagnostic telemetry (zero VirtualQuery, bounded snprintf).
void maybe_log_lightbox_telemetry(
    uint64_t cam_addr,
    uint16_t pre_flags,
    uint16_t post_flags,
    bool     light_editing,
    bool     in_freecam)
{
    if (!g_debug_log.load(std::memory_order_relaxed) ||
        !g_light_mgr_verified.load(std::memory_order_relaxed)) {
        return;
    }

    const uint64_t now_ms = GetTickCount64();
    if (now_ms >= g_last_lightbox_diag_ms && (now_ms - g_last_lightbox_diag_ms) < 250u) {
        return;
    }

    const uint64_t image_base = g_image_base.load(std::memory_order_acquire);
    if (image_base == 0u)
        return;

    uint64_t light_mgr = 0u;
    if (!safe_read_pod(image_base + kRvaPhotoLightMgrPtr, light_mgr) || light_mgr == 0u)
        return;

    int32_t active_idx = -1;
    (void)safe_read_pod(light_mgr + kOffPhotoLightActiveIdx, active_idx);
    if (!light_editing && active_idx < 0)
        return;

    g_last_lightbox_diag_ms = now_ms;

    float orbit_yaw = 0.0f;
    float orbit_pitch = 0.0f;
    (void)safe_read_pod(cam_addr + kOffCamOrbitYaw, orbit_yaw);
    (void)safe_read_pod(cam_addr + kOffCamOrbitPitch, orbit_pitch);

    char msg[384] = {};
    size_t pos = 0u;
    auto append_fmt = [&](const char* fmt, ...) {
        if (pos + 1u >= sizeof(msg))
            return;
        va_list ap;
        va_start(ap, fmt);
        const int n = std::vsnprintf(msg + pos, sizeof(msg) - pos, fmt, ap);
        va_end(ap);
        if (n > 0) {
            const size_t rem = sizeof(msg) - 1u - pos;
            pos += (static_cast<size_t>(n) < rem) ? static_cast<size_t>(n) : rem;
        }
    };

    append_fmt("lightbox diag (%s): lightEdit=%d activeIdx=%d preC4=0x%04X postC4=0x%04X orbit=(%.4f,%.4f)",
               in_freecam ? "free" : "orbit",
               light_editing ? 1 : 0,
               active_idx,
               static_cast<unsigned>(pre_flags),
               static_cast<unsigned>(post_flags),
               static_cast<double>(orbit_yaw),
               static_cast<double>(orbit_pitch));

    uint16_t entry_count = 0u;
    (void)safe_read_pod(light_mgr + kOffPhotoLightCount, entry_count);
    if (active_idx >= 0 &&
        active_idx < static_cast<int32_t>(entry_count) &&
        active_idx < kMaxPhotoLightEntries) {
        uint64_t entries_ptr = 0u;
        const size_t need_bytes = static_cast<size_t>(active_idx + 1) * kSizePhotoLightEntry;
        if (safe_read_pod(light_mgr + kOffPhotoLightEntries, entries_ptr) &&
            is_canonical_user_addr(entries_ptr, need_bytes)) {
            const uint64_t entry_addr = entries_ptr + static_cast<uint64_t>(active_idx) * kSizePhotoLightEntry;
            float lpos[3] = {};
            float ldir[3] = {};
            if (safe_read_pod(entry_addr + kOffLightEntryPos, lpos) &&
                safe_read_pod(entry_addr + kOffLightEntryDir, ldir)) {
                append_fmt(" pos=(%.2f,%.2f,%.2f) dir=(%.3f,%.3f,%.3f)",
                           static_cast<double>(lpos[0]), static_cast<double>(lpos[1]), static_cast<double>(lpos[2]),
                           static_cast<double>(ldir[0]), static_cast<double>(ldir[1]), static_cast<double>(ldir[2]));
            }
        }
    }

    log_line(VISE_LOG_DEBUG, false, "%s", msg);
}

// ---- Item 7: Photo-Mode-ONLY Time & Weather Scrubbing (zero bleed outside Photo Mode) ---------

[[nodiscard]] inline double wrap_day_minutes(double total_minutes) noexcept
{
    if (!std::isfinite(total_minutes))
        return 0.0;
    double m = std::fmod(total_minutes, 1440.0);
    if (m < 0.0)
        m += 1440.0;
    if (m >= 1440.0)
        m = 0.0;
    return m;
}

[[nodiscard]] inline ClockHMSM minutes_to_clock_hmsm(double total_minutes) noexcept
{
    const double m = wrap_day_minutes(total_minutes);
    const double total_ms_d = std::floor(m * 60000.0 + 0.5);
    int64_t total_ms = static_cast<int64_t>(total_ms_d) % 86400000LL;
    if (total_ms < 0)
        total_ms += 86400000LL;
    ClockHMSM out{};
    out.hour = static_cast<int32_t>(total_ms / 3600000LL);
    total_ms %= 3600000LL;
    out.min  = static_cast<int32_t>(total_ms / 60000LL);
    total_ms %= 60000LL;
    out.sec  = static_cast<int32_t>(total_ms / 1000LL);
    out.ms   = static_cast<int32_t>(total_ms % 1000LL);
    return out;
}

[[nodiscard]] inline double clock_hmsm_to_minutes(const ClockHMSM& c) noexcept
{
    const int32_t h  = std::clamp(c.hour, 0, 23);
    const int32_t mi = std::clamp(c.min,  0, 59);
    const int32_t s  = std::clamp(c.sec,  0, 59);
    const int32_t ms = std::clamp(c.ms,   0, 999);
    return static_cast<double>(h) * 60.0 +
           static_cast<double>(mi) +
           static_cast<double>(s) / 60.0 +
           static_cast<double>(ms) / 60000.0;
}

void reset_env_input_state()
{
    g_env_input = EnvInputState{};
}

bool resolve_weather_presets_if_needed()
{
    const uint64_t image_base = g_image_base.load(std::memory_order_acquire);
    if (image_base == 0u || !g_env_globals_verified.load(std::memory_order_relaxed))
        return false;

    uint32_t count = 0u;
    uint64_t table_ptr = 0u;
    if (!safe_read_pod(image_base + kRvaWeatherCount, count) ||
        !safe_read_pod(image_base + kRvaWeatherTablePtr, table_ptr) ||
        count == 0u || table_ptr == 0u) {
        return false;
    }

    const uint32_t scan_count = std::min(count, kMaxWeatherTableScan);
    if (!is_canonical_user_addr(table_ptr, static_cast<size_t>(scan_count) * kSizeWeatherEntry))
        return false;

    if (g_weather_preset_count > 0u &&
        table_ptr == g_weather_table_cached &&
        scan_count == g_weather_count_cached) {
        return true;
    }

    const bool include_extreme = g_include_extreme_weather.load(std::memory_order_relaxed);
    std::array<int32_t, kWeatherPresetDefs.size()> matched_idx{};
    matched_idx.fill(-1);

    for (uint32_t i = 0u; i < scan_count; ++i) {
        uint32_t hash = 0u;
        if (!safe_read_pod(table_ptr + static_cast<uint64_t>(i) * kSizeWeatherEntry, hash))
            continue;
        for (size_t k = 0u; k < kWeatherPresetDefs.size(); ++k) {
            if (matched_idx[k] >= 0)
                continue;
            if (kWeatherPresetDefs[k].extreme && !include_extreme)
                continue;
            if (hash == kWeatherPresetDefs[k].hash) {
                matched_idx[k] = static_cast<int32_t>(i);
                break;
            }
        }
    }

    size_t out_count = 0u;
    for (size_t k = 0u; k < kWeatherPresetDefs.size(); ++k) {
        if (matched_idx[k] >= 0) {
            g_weather_presets[out_count++] = ResolvedWeatherPreset{
                kWeatherPresetDefs[k].name,
                kWeatherPresetDefs[k].hash,
                matched_idx[k]
            };
        }
    }

    g_weather_preset_count = out_count;
    if (out_count > 0u) {
        g_weather_table_cached = table_ptr;
        g_weather_count_cached = scan_count;
        log_line(VISE_LOG_INFO, g_debug_log.load(std::memory_order_relaxed),
                 "resolved %zu weather presets dynamically from g_WeatherTable (count=%u, extreme=%d)",
                 out_count, static_cast<unsigned>(scan_count), include_extreme ? 1 : 0);
    }
    return out_count > 0u;
}

bool capture_env_snapshot_if_clean(void* cam)
{
    if (g_env_dirty.load(std::memory_order_acquire))
        return true;

    const uint64_t image_base = g_image_base.load(std::memory_order_acquire);
    if (image_base == 0u || !g_env_globals_verified.load(std::memory_order_relaxed))
        return false;

    std::lock_guard<std::mutex> lock(g_env_mutex);
    if (g_env_dirty.load(std::memory_order_relaxed))
        return true;

    PhotoEnvSnapshot snap{};
    const bool ok =
        safe_read_pod(image_base + kRvaClockHour,          snap.clock_hour) &&
        safe_read_pod(image_base + kRvaClockMin,           snap.clock_min) &&
        safe_read_pod(image_base + kRvaClockSec,           snap.clock_sec) &&
        safe_read_pod(image_base + kRvaClockMs,            snap.clock_ms) &&
        safe_read_pod(image_base + kRvaWeatherPrevIdx,     snap.weather_prev_idx) &&
        safe_read_pod(image_base + kRvaWeatherNextIdx,     snap.weather_next_idx) &&
        safe_read_pod(image_base + kRvaWeatherInterp,      snap.weather_interp) &&
        safe_read_pod(image_base + kRvaWeatherPersist,     snap.weather_persist) &&
        safe_read_pod(image_base + kRvaWeatherExtraIdx,    snap.weather_extra_idx) &&
        safe_read_pod(image_base + kRvaWeatherExtraState,  snap.weather_extra_state) &&
        safe_read_pod(image_base + kRvaWeatherOverrideIdx, snap.weather_override_idx) &&
        safe_read_pod(image_base + kRvaWeatherFrozen,      snap.weather_frozen) &&
        safe_read_pod(image_base + kRvaWeatherForceIdx,    snap.weather_force_idx);
    if (!ok)
        return false;

    g_env_snapshot = snap;
    g_env_last_cam.store(cam, std::memory_order_release);
    g_env_dirty.store(true, std::memory_order_release);

    log_line(VISE_LOG_INFO, g_debug_log.load(std::memory_order_relaxed),
             "env snapshot captured: clock=%02d:%02d:%02d.%03d weather=(prev=%d next=%d interp=%.2f ovr=%d)",
             snap.clock_hour, snap.clock_min, snap.clock_sec, snap.clock_ms,
             snap.weather_prev_idx, snap.weather_next_idx,
             static_cast<double>(snap.weather_interp), snap.weather_override_idx);
    return true;
}

bool restore_env_snapshot_if_dirty(const char* reason)
{
    if (!g_env_dirty.exchange(false, std::memory_order_acq_rel))
        return false;

    PhotoEnvSnapshot snap{};
    {
        std::lock_guard<std::mutex> lock(g_env_mutex);
        snap                 = g_env_snapshot;
        g_env_time_active    = false;
        g_env_time_minutes   = 0.0;
        g_env_weather_cursor = -1;
    }
    g_env_last_cam.store(nullptr, std::memory_order_release);

    const uint64_t image_base = g_image_base.load(std::memory_order_acquire);
    if (image_base != 0u && g_env_globals_verified.load(std::memory_order_relaxed)) {
        (void)safe_write_pod(image_base + kRvaClockHour,          snap.clock_hour);
        (void)safe_write_pod(image_base + kRvaClockMin,           snap.clock_min);
        (void)safe_write_pod(image_base + kRvaClockSec,           snap.clock_sec);
        (void)safe_write_pod(image_base + kRvaClockMs,            snap.clock_ms);
        (void)safe_write_pod(image_base + kRvaWeatherPrevIdx,     snap.weather_prev_idx);
        (void)safe_write_pod(image_base + kRvaWeatherNextIdx,     snap.weather_next_idx);
        (void)safe_write_pod(image_base + kRvaWeatherInterp,      snap.weather_interp);
        (void)safe_write_pod(image_base + kRvaWeatherPersist,     snap.weather_persist);
        (void)safe_write_pod(image_base + kRvaWeatherExtraIdx,    snap.weather_extra_idx);
        (void)safe_write_pod(image_base + kRvaWeatherExtraState,  snap.weather_extra_state);
        (void)safe_write_pod(image_base + kRvaWeatherOverrideIdx, snap.weather_override_idx);
        (void)safe_write_pod(image_base + kRvaWeatherFrozen,      snap.weather_frozen);
        (void)safe_write_pod(image_base + kRvaWeatherForceIdx,    snap.weather_force_idx);

        // Pulse CWeather::Update pause-bypass ONLY if Photo Mode pause is still active
        // (e.g. in-Photo-Mode user reset or live disable). On normal Photo Mode exit the game
        // is already unpausing, so CWeather::Update evaluates naturally without zeroing pause bytes.
        uint8_t photo_flags = 0u;
        if (!g_shutting_down.load(std::memory_order_acquire) &&
            safe_read_pod(image_base + kRvaPhotoModeFlags, photo_flags) &&
            (photo_flags & 0x20u) != 0u) {
            g_weather_refresh_frames.store(2, std::memory_order_release);
        }
    }

    g_env_restore_count.fetch_add(1u, std::memory_order_relaxed);
    log_line(VISE_LOG_INFO, g_debug_log.load(std::memory_order_relaxed),
             "env snapshot restored (%s): clock=%02d:%02d:%02d.%03d weather=(prev=%d next=%d interp=%.2f ovr=%d)",
             reason ? reason : "unknown",
             snap.clock_hour, snap.clock_min, snap.clock_sec, snap.clock_ms,
             snap.weather_prev_idx, snap.weather_next_idx,
             static_cast<double>(snap.weather_interp), snap.weather_override_idx);
    return true;
}

void apply_env_time_delta(void* cam, double delta_minutes, bool is_step_log)
{
    if (!std::isfinite(delta_minutes) || std::fabs(delta_minutes) < 1e-6)
        return;

    const uint64_t image_base = g_image_base.load(std::memory_order_acquire);
    if (image_base == 0u || !capture_env_snapshot_if_clean(cam))
        return;

    ClockHMSM out{};
    {
        std::lock_guard<std::mutex> lock(g_env_mutex);
        if (!g_env_time_active) {
            ClockHMSM cur{};
            if (safe_read_pod(image_base + kRvaClockHour, cur.hour) &&
                safe_read_pod(image_base + kRvaClockMin,  cur.min) &&
                safe_read_pod(image_base + kRvaClockSec,  cur.sec) &&
                safe_read_pod(image_base + kRvaClockMs,   cur.ms)) {
                g_env_time_minutes = clock_hmsm_to_minutes(cur);
            } else {
                g_env_time_minutes = clock_hmsm_to_minutes(ClockHMSM{
                    g_env_snapshot.clock_hour, g_env_snapshot.clock_min,
                    g_env_snapshot.clock_sec,  g_env_snapshot.clock_ms
                });
            }
            g_env_time_active = true;
        }
        g_env_time_minutes = wrap_day_minutes(g_env_time_minutes + delta_minutes);
        out = minutes_to_clock_hmsm(g_env_time_minutes);
    }

    (void)safe_write_pod(image_base + kRvaClockHour, out.hour);
    (void)safe_write_pod(image_base + kRvaClockMin,  out.min);
    (void)safe_write_pod(image_base + kRvaClockSec,  out.sec);
    (void)safe_write_pod(image_base + kRvaClockMs,   out.ms);

    g_env_scrub_count.fetch_add(1u, std::memory_order_relaxed);
    const uint64_t now_ms = GetTickCount64();
    if (is_step_log || now_ms < g_last_time_log_ms || (now_ms - g_last_time_log_ms) >= 500u) {
        g_last_time_log_ms = now_ms;
        log_line(VISE_LOG_INFO, g_debug_log.load(std::memory_order_relaxed),
                 "env time -> %02d:%02d:%02d", out.hour, out.min, out.sec);
    }
}

void apply_env_weather_step(void* cam, int direction)
{
    if (direction == 0)
        return;
    const uint64_t image_base = g_image_base.load(std::memory_order_acquire);
    if (image_base == 0u || !resolve_weather_presets_if_needed() || g_weather_preset_count == 0u)
        return;
    if (!capture_env_snapshot_if_clean(cam))
        return;

    const int32_t n = static_cast<int32_t>(g_weather_preset_count);
    int32_t next_cursor = 0;
    {
        std::lock_guard<std::mutex> lock(g_env_mutex);
        if (g_env_weather_cursor < 0 || g_env_weather_cursor >= n) {
            int32_t cur_prev = -1;
            int32_t cur_next = -1;
            float   cur_interp = 0.0f;
            (void)safe_read_pod(image_base + kRvaWeatherPrevIdx, cur_prev);
            (void)safe_read_pod(image_base + kRvaWeatherNextIdx, cur_next);
            (void)safe_read_pod(image_base + kRvaWeatherInterp,  cur_interp);
            const int32_t live_idx = (std::isfinite(cur_interp) && cur_interp >= 0.5f && cur_next >= 0) ? cur_next : cur_prev;
            int32_t matched = -1;
            for (int32_t k = 0; k < n; ++k) {
                if (g_weather_presets[static_cast<size_t>(k)].index == live_idx) {
                    matched = k;
                    break;
                }
            }
            if (matched >= 0) {
                next_cursor = (matched + (direction > 0 ? 1 : (n - 1))) % n;
            } else {
                next_cursor = (direction > 0) ? 0 : (n - 1);
            }
        } else {
            next_cursor = (g_env_weather_cursor + (direction > 0 ? 1 : (n - 1))) % n;
        }
        g_env_weather_cursor = next_cursor;
    }

    const ResolvedWeatherPreset& preset = g_weather_presets[static_cast<size_t>(next_cursor)];
    const int32_t idx        = preset.index;
    const float   zero_f     = 0.0f;
    const int32_t neg_one    = -1;
    const uint8_t persist_on = 1u;

    (void)safe_write_pod(image_base + kRvaWeatherPrevIdx,     idx);
    (void)safe_write_pod(image_base + kRvaWeatherNextIdx,     idx);
    (void)safe_write_pod(image_base + kRvaWeatherInterp,      zero_f);
    (void)safe_write_pod(image_base + kRvaWeatherOverrideIdx, idx);
    (void)safe_write_pod(image_base + kRvaWeatherExtraIdx,    neg_one);
    (void)safe_write_pod(image_base + kRvaWeatherForceIdx,    neg_one);
    (void)safe_write_pod(image_base + kRvaWeatherPersist,     persist_on);

    g_weather_refresh_frames.store(3, std::memory_order_release);
    g_env_scrub_count.fetch_add(1u, std::memory_order_relaxed);
    log_line(VISE_LOG_INFO, g_debug_log.load(std::memory_order_relaxed),
             "env weather -> %s (%d/%d, idx=%d, hash=0x%08X)",
             preset.name ? preset.name : "?",
             next_cursor + 1, n, idx, static_cast<unsigned>(preset.hash));
}

// Polls Photo-Mode-ONLY Time & Weather controls across BOTH Free Cam and Vanilla Orbit Cam.
// Returns true in *out_back_mod_held when controller BACK is held as the env scrub modifier
// so Free Cam suppresses camera move/look while BACK+RT/LT/LS is active.
void poll_photo_env_scrub(void* cam, bool allowed, bool* out_back_mod_held)
{
    if (out_back_mod_held)
        *out_back_mod_held = false;

    if (!allowed || !cam ||
        !g_enabled.load(std::memory_order_relaxed) ||
        !g_enable_env_scrub.load(std::memory_order_relaxed) ||
        !g_env_globals_verified.load(std::memory_order_relaxed)) {
        reset_env_input_state();
        return;
    }

    LARGE_INTEGER now_qpc{};
    QueryPerformanceCounter(&now_qpc);
    const uint64_t now_u = static_cast<uint64_t>(now_qpc.QuadPart);
    float dt = 1.0f / 60.0f;
    if (g_qpc_inv_freq > 0.0 && g_env_input.last_qpc > 0u && now_u > g_env_input.last_qpc) {
        dt = static_cast<float>(static_cast<double>(now_u - g_env_input.last_qpc) * g_qpc_inv_freq);
        dt = std::clamp(dt, 0.0005f, 0.10f);
    }
    g_env_input.last_qpc = now_u;

    const double hours_per_sec = static_cast<double>(g_time_scrub_hours_per_sec.load(std::memory_order_relaxed));
    const double step_minutes  = static_cast<double>(g_time_step_minutes.load(std::memory_order_relaxed));

    // 1. Controller (System32 XInput slots 0..3 + Moonlight-safe foreground check):
    //    Hold BACK (strictly when !Start && !LB && !RB) as modifier:
    //      BACK + RT/LT       : Time forward/back (tap +-TimeStepMinutes, hold >0.25s smooth scrub)
    //      BACK + LS R / L    : Weather next/prev preset (|lx| > 0.55, edge + 0.35s repeat)
    //      BACK + LS Down     : Reset Time & Weather (ly < -0.55 held >= 0.40s, one-shot)
    //    Any env input while BACK is held marks g_pad_toggle_state.contaminated = true so
    //    releasing BACK NEVER fires the Free<->Orbit toggle.
    if (is_gamepad_allowed()) {
        resolve_xinput();
        const auto xinput_fn = std::atomic_ref<XInputGetStateFn>(g_xinput_get_state).load(std::memory_order_acquire);
        uint16_t combined_buttons = 0u;
        float rt_max = 0.0f;
        float lt_max = 0.0f;
        float lx_best = 0.0f;
        float ly_best = 0.0f;

        if (xinput_fn) {
            for (uint32_t slot = 0u; slot < 4u; ++slot) {
                XInputState pad{};
                if (xinput_fn(slot, &pad) != 0u)
                    continue;
                combined_buttons |= pad.Gamepad.wButtons;
                if (pad.Gamepad.bRightTrigger > kTriggerDeadzone) {
                    const float v = static_cast<float>(pad.Gamepad.bRightTrigger - kTriggerDeadzone) /
                                    static_cast<float>(255u - kTriggerDeadzone);
                    rt_max = std::max(rt_max, std::clamp(v, 0.0f, 1.0f));
                }
                if (pad.Gamepad.bLeftTrigger > kTriggerDeadzone) {
                    const float v = static_cast<float>(pad.Gamepad.bLeftTrigger - kTriggerDeadzone) /
                                    static_cast<float>(255u - kTriggerDeadzone);
                    lt_max = std::max(lt_max, std::clamp(v, 0.0f, 1.0f));
                }
                const float lx = std::clamp(static_cast<float>(pad.Gamepad.sThumbLX) / 32767.0f, -1.0f, 1.0f);
                const float ly = std::clamp(static_cast<float>(pad.Gamepad.sThumbLY) / 32767.0f, -1.0f, 1.0f);
                if (std::fabs(lx) > std::fabs(lx_best)) lx_best = lx;
                if (std::fabs(ly) > std::fabs(ly_best)) ly_best = ly;
            }
        }

        const bool back_clean = ((combined_buttons & kPadBack) != 0u) &&
                                ((combined_buttons & (kPadStart | kPadLeftShoulder | kPadRightShoulder)) == 0u);
        if (out_back_mod_held)
            *out_back_mod_held = back_clean;

        if (back_clean) {
            const int time_dir = (rt_max > 0.0f ? 1 : 0) - (lt_max > 0.0f ? 1 : 0);
            const float time_mag = (time_dir > 0) ? rt_max : ((time_dir < 0) ? lt_max : 0.0f);
            if (time_dir != 0) {
                g_pad_toggle_state.armed        = false;
                g_pad_toggle_state.contaminated = true;
                if (time_dir != g_env_input.pad_time_dir) {
                    apply_env_time_delta(cam, static_cast<double>(time_dir) * step_minutes, true);
                    g_env_input.pad_time_dir      = time_dir;
                    g_env_input.pad_time_hold_sec = 0.0f;
                } else {
                    g_env_input.pad_time_hold_sec += dt;
                    if (g_env_input.pad_time_hold_sec > 0.25f) {
                        const double delta_m = static_cast<double>(time_dir) *
                                               static_cast<double>(apply_response_curve(time_mag)) *
                                               (hours_per_sec * 60.0) * static_cast<double>(dt);
                        apply_env_time_delta(cam, delta_m, false);
                    }
                }
            } else {
                g_env_input.pad_time_dir      = 0;
                g_env_input.pad_time_hold_sec = 0.0f;
            }

            const int wx_dir = (lx_best > 0.55f) ? 1 : ((lx_best < -0.55f) ? -1 : 0);
            if (wx_dir != 0) {
                g_pad_toggle_state.armed        = false;
                g_pad_toggle_state.contaminated = true;
                if (wx_dir != g_env_input.pad_weather_dir) {
                    apply_env_weather_step(cam, wx_dir);
                    g_env_input.pad_weather_dir        = wx_dir;
                    g_env_input.pad_weather_repeat_sec = 0.35f;
                } else {
                    g_env_input.pad_weather_repeat_sec -= dt;
                    if (g_env_input.pad_weather_repeat_sec <= 0.0f) {
                        apply_env_weather_step(cam, wx_dir);
                        g_env_input.pad_weather_repeat_sec = 0.35f;
                    }
                }
            } else {
                g_env_input.pad_weather_dir        = 0;
                g_env_input.pad_weather_repeat_sec = 0.0f;
            }

            if (ly_best < -0.55f && std::fabs(lx_best) <= 0.55f) {
                g_pad_toggle_state.armed        = false;
                g_pad_toggle_state.contaminated = true;
                if (!g_env_input.pad_reset_fired) {
                    g_env_input.pad_reset_hold_sec += dt;
                    if (g_env_input.pad_reset_hold_sec >= 0.40f) {
                        (void)restore_env_snapshot_if_dirty("user_reset_pad");
                        g_env_input.pad_reset_fired = true;
                    }
                }
            } else {
                g_env_input.pad_reset_hold_sec = 0.0f;
                g_env_input.pad_reset_fired    = false;
            }
        } else {
            g_env_input.pad_time_dir           = 0;
            g_env_input.pad_time_hold_sec      = 0.0f;
            g_env_input.pad_weather_dir        = 0;
            g_env_input.pad_weather_repeat_sec = 0.0f;
            g_env_input.pad_reset_hold_sec     = 0.0f;
            g_env_input.pad_reset_fired        = false;
        }
    } else {
        g_env_input.pad_time_dir           = 0;
        g_env_input.pad_time_hold_sec      = 0.0f;
        g_env_input.pad_weather_dir        = 0;
        g_env_input.pad_weather_repeat_sec = 0.0f;
        g_env_input.pad_reset_hold_sec     = 0.0f;
        g_env_input.pad_reset_fired        = false;
    }

    // 2. Keyboard (strictly foreground main game window):
    //      , / . (VK_OEM_COMMA / VK_OEM_PERIOD) : Time -step / +step (Shift = +-60m; hold >0.30s smooth)
    //      - / = (VK_OEM_MINUS / VK_OEM_PLUS)   : Weather prev / next preset (edge + 0.35s repeat)
    //      /     (VK_OEM_2)                     : Reset Time & Weather to entry snapshot
    if (is_game_foreground()) {
        const bool comma_down = (GetAsyncKeyState(VK_OEM_COMMA)  & 0x8000) != 0;
        const bool dot_down   = (GetAsyncKeyState(VK_OEM_PERIOD) & 0x8000) != 0;
        const bool minus_down = (GetAsyncKeyState(VK_OEM_MINUS)  & 0x8000) != 0;
        const bool plus_down  = (GetAsyncKeyState(VK_OEM_PLUS)   & 0x8000) != 0;
        const bool slash_down = (GetAsyncKeyState(VK_OEM_2)      & 0x8000) != 0;
        const bool shift_down = (GetAsyncKeyState(VK_SHIFT)      & 0x8000) != 0;

        const int kb_time_dir = (dot_down ? 1 : 0) - (comma_down ? 1 : 0);
        if (kb_time_dir != 0) {
            if (kb_time_dir != g_env_input.kb_time_dir) {
                const double step = shift_down ? 60.0 : step_minutes;
                apply_env_time_delta(cam, static_cast<double>(kb_time_dir) * step, true);
                g_env_input.kb_time_dir      = kb_time_dir;
                g_env_input.kb_time_hold_sec = 0.0f;
            } else {
                g_env_input.kb_time_hold_sec += dt;
                if (g_env_input.kb_time_hold_sec > 0.30f) {
                    const double mult = shift_down ? 2.0 : 1.0;
                    const double delta_m = static_cast<double>(kb_time_dir) *
                                           (hours_per_sec * 60.0) * mult * static_cast<double>(dt);
                    apply_env_time_delta(cam, delta_m, false);
                }
            }
        } else {
            g_env_input.kb_time_dir      = 0;
            g_env_input.kb_time_hold_sec = 0.0f;
        }

        const int kb_wx_dir = (plus_down ? 1 : 0) - (minus_down ? 1 : 0);
        if (kb_wx_dir != 0) {
            if (kb_wx_dir != g_env_input.kb_weather_dir) {
                apply_env_weather_step(cam, kb_wx_dir);
                g_env_input.kb_weather_dir        = kb_wx_dir;
                g_env_input.kb_weather_repeat_sec = 0.35f;
            } else {
                g_env_input.kb_weather_repeat_sec -= dt;
                if (g_env_input.kb_weather_repeat_sec <= 0.0f) {
                    apply_env_weather_step(cam, kb_wx_dir);
                    g_env_input.kb_weather_repeat_sec = 0.35f;
                }
            }
        } else {
            g_env_input.kb_weather_dir        = 0;
            g_env_input.kb_weather_repeat_sec = 0.0f;
        }

        if (slash_down && !g_env_input.kb_reset_was_down) {
            (void)restore_env_snapshot_if_dirty("user_reset_kb");
        }
        g_env_input.kb_reset_was_down = slash_down;
    } else {
        g_env_input.kb_time_dir           = 0;
        g_env_input.kb_time_hold_sec      = 0.0f;
        g_env_input.kb_weather_dir        = 0;
        g_env_input.kb_weather_repeat_sec = 0.0f;
        g_env_input.kb_reset_was_down     = false;
    }
}

// ---- Hook 1: camPhotoModeDirector::UpdateState (RVA 0x03223910) -------------------------------

void __fastcall detour_update_state(void* dir)
{
    ActiveHookScope hook_scope{};
    const auto orig = std::atomic_ref<UpdateStateFn>(g_orig_update_state).load(std::memory_order_acquire);
    if (!orig)
        return;

    if (g_shutting_down.load(std::memory_order_acquire)) {
        orig(dir);
        return;
    }

    const uint64_t image_base = g_image_base.load(std::memory_order_acquire);
    const uint64_t dir_addr   = reinterpret_cast<uint64_t>(dir);

    // Binary-verified (1.0.2.1): camPhotoModeDirector::Update (0x00BE0780) clears
    // [dir + 0x436] & 0x08 (Reset Camera request) at RVA 0x00BE0878 AFTER UpdateState
    // returns and BEFORE PhotoCam_0x12FB39D9::Update runs. Capture it here ONLY while Free Cam
    // is active so a native Reset Camera done in vanilla Orbit Cam never fires later on re-entry.
    const bool freecam_consuming_reset =
        g_freecam_session.load(std::memory_order_acquire) &&
        (!g_session_is_gameplay.load(std::memory_order_acquire) ||
         g_gameplay_mode_free.load(std::memory_order_acquire));
    uint8_t pre_lock436 = 0u;
    if (freecam_consuming_reset && dir && safe_read_pod(dir_addr + kOffDirectorLockFlags, pre_lock436) &&
        (pre_lock436 & 0x08u) != 0u) {
        g_pending_native_reset.store(true, std::memory_order_release);
    }

    // Binary-verified (1.0.2.1): UpdateState (0x03223910) reads +0x42C/+0x430 ONLY to compute
    // the output bits of +0x435/+0x436, and UI predicate 0x04614100 reads ONLY ([dir+0x435] & 0x40).
    // Calling orig(dir) completely untouched avoids both Frame-0 normal-gameplay scope leakage
    // and any non-atomic write/restore race against script refcounts at +0x42C/+0x430.
    orig(dir);

    uint8_t post_lock436 = 0u;
    if (freecam_consuming_reset && dir && safe_read_pod(dir_addr + kOffDirectorLockFlags, post_lock436) &&
        (post_lock436 & 0x08u) != 0u) {
        g_pending_native_reset.store(true, std::memory_order_release);
    } else if (!freecam_consuming_reset) {
        g_pending_native_reset.store(false, std::memory_order_release);
    }

    poll_toggle_hotkey();

    if (!dir || image_base == 0u)
        return;

    g_photo_dir.store(dir, std::memory_order_release);

    uint8_t photo_flags = 0u;
    uint8_t flags434    = 0u;
    int32_t dir_state   = 0;
    void*   active_cam  = nullptr;
    if (!safe_read_pod(image_base + kRvaPhotoModeFlags, photo_flags) ||
        !safe_read_pod(dir_addr + kOffDirectorStateFlags, flags434) ||
        !safe_read_pod(dir_addr + kOffDirectorState, dir_state) ||
        !safe_read_pod(dir_addr + kOffDirectorActiveCam, active_cam)) {
        return;
    }

    // Reset per-entry latch whenever Photo Mode pause is no longer active.
    // Restore Time & Weather snapshot BEFORE gameplay/script ticks resume (Trigger #1).
    // NOTE: Do NOT gate on (dir_state == 3 && active_cam == nullptr): on Frame 0 of entering
    // Photo Mode, UpdateState runs BEFORE CreateCameraSelect and BEFORE Update sets dir_state=1,
    // so dir_state is still 3 and active_cam is still nullptr on the exact frame we must unlock.
    if ((photo_flags & 0x20u) == 0 || (flags434 & 0x02u) == 0) {
        (void)restore_env_snapshot_if_dirty("photo_exit");
        reset_env_input_state();
        g_freecam_session.store(false, std::memory_order_release);
        g_session_is_gameplay.store(false, std::memory_order_release);
        g_gameplay_mode_free.store(g_gameplay_free_cam.load(std::memory_order_relaxed), std::memory_order_release);
        g_unlocked_this_entry    = false;
        g_logged_cam_this_entry  = false;
        g_logged_disabled_notice = false;
        g_pad_toggle_state       = {};
        g_entry_move_ref2.store(0, std::memory_order_release);
        reset_freecam_state();
        return;
    }

    // Never override fixed-preview UI screens (screenHash == 0xA6D965B7); restore env & clear stale session (Trigger #2).
    if ((photo_flags & 0x10u) != 0) {
        (void)restore_env_snapshot_if_dirty("fixed_preview_ui");
        reset_env_input_state();
        g_freecam_session.store(false, std::memory_order_release);
        g_session_is_gameplay.store(false, std::memory_order_release);
        reset_freecam_state();
        return;
    }

    // Restore if active_cam dropped or swapped during reload/switch/cutscene transition (Trigger #5).
    if (g_env_dirty.load(std::memory_order_acquire)) {
        void* env_cam = g_env_last_cam.load(std::memory_order_acquire);
        if (env_cam != nullptr && active_cam != env_cam) {
            (void)restore_env_snapshot_if_dirty("cam_transition");
            reset_env_input_state();
        }
    }

    void* active_dir = nullptr;
    if (!safe_read_pod(image_base + kRvaActiveDirectorPtr, active_dir))
        return;

    // Once EnsureCamera has instantiated the Photo Mode camera after our unlock, log class verification once.
    if (g_unlocked_this_entry && !g_logged_cam_this_entry && active_cam != nullptr) {
        g_logged_cam_this_entry = true;
        const bool is_full  = safe_is_a(active_cam, kHashFullPhotoCam);
        const bool is_fixed = safe_is_a(active_cam, kHashFixedPhotoCam);
        float cam_pos[3] = {};
        (void)safe_read_pod(dir_addr + kOffDirectorCamPos, cam_pos);
        const uint64_t fov_addr = reinterpret_cast<uint64_t>(active_cam) + kOffCamFov;
        float fov = 0.0f;
        (void)safe_read_pod(fov_addr, fov);
        log_line(VISE_LOG_INFO, g_debug_log.load(std::memory_order_relaxed),
                 "photo cam instantiated (mode=%s): ptr=0x%p full_0x12FB39D9=%d fixed_0x7FCBDB51=%d pos=(%.2f, %.2f, %.2f) fov=%.1f freeCam=%d",
                 g_session_is_gameplay.load(std::memory_order_relaxed) ? "gameplay" : "cutscene",
                 active_cam, is_full ? 1 : 0, is_fixed ? 1 : 0,
                 cam_pos[0], cam_pos[1], cam_pos[2], static_cast<double>(fov),
                 g_preserve_cutscene_pose.load(std::memory_order_relaxed) ? 1 : 0);
    }

    // Once camPhotoModeDirector is the active rendered director, UpdateState early-returns and
    // preserves the latched capability bits — nothing further to touch here.
    if (active_dir == dir)
        return;

    uint8_t old435 = 0u;
    uint8_t old436 = 0u;
    if (!safe_read_pod(dir_addr + kOffDirectorCapFlags, old435) ||
        !safe_read_pod(dir_addr + kOffDirectorLockFlags, old436)) {
        return;
    }

    // Determine whether this entry is normal gameplay (flags434 & 0x10) or cutscene/script/cinematic.
    const bool is_cutscene_or_cine =
        ((flags434 & 0xE0u) != 0u) ||
        ((flags434 & 0x10u) == 0u && (old435 & 0x02u) != 0u && (old435 & 0x04u) == 0u);
    const bool is_gameplay_entry = ((flags434 & 0x10u) != 0u) && !is_cutscene_or_cine;

    if (!is_cutscene_or_cine && !g_gameplay_free_cam.load(std::memory_order_relaxed)) {
        g_freecam_session.store(false, std::memory_order_release);
        g_session_is_gameplay.store(false, std::memory_order_release);
        return;
    }

    if (!g_enabled.load(std::memory_order_relaxed)) {
        (void)restore_env_snapshot_if_dirty("disabled");
        reset_env_input_state();
        g_freecam_session.store(false, std::memory_order_release);
        g_session_is_gameplay.store(false, std::memory_order_release);
        if (!g_logged_disabled_notice && g_debug_log.load(std::memory_order_relaxed)) {
            g_logged_disabled_notice = true;
            log_line(VISE_LOG_DEBUG, false,
                     "photo entry passed through untouched (Enabled=0, flags434=0x%02X)",
                     flags434);
        }
        return;
    }

    int32_t cur_ref1 = 0;
    int32_t cur_ref2 = 0;
    (void)safe_read_pod(dir_addr + kOffDirectorRestrictRef1, cur_ref1);
    (void)safe_read_pod(dir_addr + kOffDirectorRestrictRef2, cur_ref2);
    if (!g_override_script_locks.load(std::memory_order_relaxed) && (cur_ref1 > 0 || cur_ref2 > 0)) {
        g_freecam_session.store(false, std::memory_order_release);
        g_session_is_gameplay.store(false, std::memory_order_release);
        return;
    }

    g_session_is_gameplay.store(is_gameplay_entry, std::memory_order_release);
    g_freecam_session.store(true, std::memory_order_release);

    // Flip pre-entry capability bits so EnsureCamera ALWAYS instantiates 0x12FB39D9 (full Photo Mode cam)
    // and UI predicate 0x04614100 keeps camera controls unlocked (ref1/ref2 are never mutated).
    const uint8_t new436 = static_cast<uint8_t>(old436 & ~0x03u);
    const uint8_t new435 = static_cast<uint8_t>((old435 & ~0x82u) | 0x44u);
    if (!safe_write_pod(dir_addr + kOffDirectorLockFlags, new436) ||
        !safe_write_pod(dir_addr + kOffDirectorCapFlags, new435)) {
        return;
    }

    if (!g_unlocked_this_entry) {
        g_unlocked_this_entry = true;
        g_entry_move_ref2.store((cur_ref2 > 0) ? cur_ref2 : 0, std::memory_order_release);
        const uint64_t uc = g_unlock_count.fetch_add(1u, std::memory_order_relaxed) + 1u;
        log_line(VISE_LOG_INFO, g_debug_log.load(std::memory_order_relaxed),
                 "unlocked photo mode #%llu (mode=%s): dirFlags=0x%02X dirState=%d cap=0x%02X->0x%02X lock=0x%02X->0x%02X refs=(%d,%d)",
                 static_cast<unsigned long long>(uc),
                 is_gameplay_entry ? "gameplay" : "cutscene",
                 flags434, dir_state, old435, new435, old436, new436,
                 cur_ref1, cur_ref2);
    }
}

// ---- Hook 2: PhotoCam_0x12FB39D9::Update (RVA 0x03222D50) -------------------------------------
// Strictly gated to cutscene/cinematic/script Photo Mode sessions (g_cutscene_session == true).
// Preserves exact entry cinematic pose & FOV, rotates in-place from the camera's own position,
// and translates freely within a configurable sphere centered on the cinematic camera itself.

void write_cam_frame(uint8_t* c, Vec3 right, Vec3 front, Vec3 up, Vec3 world_pos)
{
    if (!c || !vec_finite(right) || !vec_finite(front) || !vec_finite(up) || !vec_finite(world_pos))
        return;

    const uint64_t cam_addr = reinterpret_cast<uint64_t>(c);
    auto write_slot = [&](size_t base_off) {
        const float r4[4] = { right.x, right.y, right.z, 0.0f };
        // Preserve w lanes on Front (+0x30) and Up (+0x40), matching 0x03223133..0x03223146.
        const float f3[3] = { front.x, front.y, front.z };
        const float u3[3] = { up.x,    up.y,    up.z };
        float p4[4] = {};
        pack_tile_pos(world_pos, p4);

        (void)safe_write_pod(cam_addr + base_off + 0x00u, r4);
        (void)safe_write_pod(cam_addr + base_off + 0x10u, f3);
        (void)safe_write_pod(cam_addr + base_off + 0x20u, u3);
        (void)safe_write_pod(cam_addr + base_off + 0x30u, p4);
    };

    write_slot(kOffCamFrameRight);
    uint8_t frame_sel = 0u;
    if (safe_read_pod(cam_addr + kOffCamFrameSelector, frame_sel) && (frame_sel & 0x02u) != 0u) {
        write_slot(kOffCamSecFrameRight);
    }
}

void init_freecam_from_snapshot(void* cam, const uint8_t* dir, bool prefer_live_cam_frame)
{
    const uint64_t cam_addr = reinterpret_cast<uint64_t>(cam);
    const uint64_t dir_addr = reinterpret_cast<uint64_t>(dir);
    Vec3 init_right{ 1.0f, 0.0f, 0.0f };
    Vec3 init_front{ 0.0f, 1.0f, 0.0f };
    Vec3 init_up{ 0.0f, 0.0f, 1.0f };
    Vec3 anchor{};

    bool used_snapshot = false;
    if (!prefer_live_cam_frame && dir) {
        float sr[4] = {}, sf[4] = {}, su[4] = {}, sp[4] = {};
        if (safe_read_pod(dir_addr + kOffDirectorCamRight, sr) &&
            safe_read_pod(dir_addr + kOffDirectorCamFront, sf) &&
            safe_read_pod(dir_addr + kOffDirectorCamUp, su) &&
            safe_read_pod(dir_addr + kOffDirectorCamPos, sp)) {
            Vec3 r{ sr[0], sr[1], sr[2] };
            Vec3 f{ sf[0], sf[1], sf[2] };
            Vec3 u{ su[0], su[1], su[2] };
            Vec3 p{ sp[0], sp[1], sp[2] };
            if (vec_finite(r) && vec_finite(f) && vec_finite(u) && vec_finite(p) &&
                vec_len(f) > 0.5f && vec_len(r) > 0.5f) {
                init_right = vec_normalize(r, init_right);
                init_front = vec_normalize(f, init_front);
                init_up    = vec_normalize(u, init_up);
                anchor     = p;
                used_snapshot = true;
            }
        }
    }

    if (!used_snapshot) {
        size_t base_off = kOffCamFrameRight;
        uint8_t frame_sel = 0u;
        if (safe_read_pod(cam_addr + kOffCamFrameSelector, frame_sel) && (frame_sel & 0x02u) != 0u) {
            base_off = kOffCamSecFrameRight;
        }
        float cr[4] = {}, cf[4] = {}, cu[4] = {}, cp[4] = {};
        if (safe_read_pod(cam_addr + base_off + 0x00u, cr) &&
            safe_read_pod(cam_addr + base_off + 0x10u, cf) &&
            safe_read_pod(cam_addr + base_off + 0x20u, cu) &&
            safe_read_pod(cam_addr + base_off + 0x30u, cp)) {
            init_right = vec_normalize({ cr[0], cr[1], cr[2] }, init_right);
            init_front = vec_normalize({ cf[0], cf[1], cf[2] }, init_front);
            init_up    = vec_normalize({ cu[0], cu[1], cu[2] }, init_up);
            anchor     = unpack_tile_pos(cp);
        }
    }

    const float init_yaw   = std::atan2(-init_front.x, init_front.y);
    const float init_pitch = std::asin(std::clamp(init_front.z, -1.0f, 1.0f));

    Vec3 world_up{ 0.0f, 0.0f, 1.0f };
    if (std::fabs(init_front.z) > 0.999f)
        world_up = { 0.0f, 1.0f, 0.0f };
    const Vec3 right0 = vec_normalize(vec_cross(init_front, world_up), { 1.0f, 0.0f, 0.0f });
    const Vec3 up0    = vec_normalize(vec_cross(right0, init_front), { 0.0f, 0.0f, 1.0f });
    // Matches native GTA VI roll sign (0x007C6310 & 0x0425D411: atan2(-Right.z, Up.z)).
    const float init_roll = std::atan2(-vec_dot(init_right, up0), vec_dot(init_right, right0));

    LARGE_INTEGER qpc{};
    QueryPerformanceCounter(&qpc);

    float ui_roll_deg = 0.0f;
    const bool ui_roll_ready = try_read_ui_roll_deg(dir, ui_roll_deg);

    float prev_orbit_yaw   = 0.0f;
    float prev_orbit_pitch = 0.0f;
    (void)safe_read_pod(cam_addr + kOffCamOrbitYaw, prev_orbit_yaw);
    (void)safe_read_pod(cam_addr + kOffCamOrbitPitch, prev_orbit_pitch);

    const float latched_ui_roll = ui_roll_ready ? ui_roll_deg : 0.0f;
    const float live_fov = g_entry_live_fov.load(std::memory_order_acquire);
    {
        std::lock_guard<std::mutex> lock(g_fc_roll_mutex);
        g_fc.active_cam       = cam;
        g_fc.init_ui_roll_deg = latched_ui_roll;
        g_fc.ui_roll_latched  = ui_roll_ready;
        g_fc.resync_orbit     = false;
    }
    g_fc.anchor_pos         = anchor;
    g_fc.free_pos           = anchor;
    g_fc.vel_world          = {};
    g_fc.init_yaw           = init_yaw;
    g_fc.init_pitch         = init_pitch;
    g_fc.init_roll          = init_roll;
    g_fc.init_fov           = live_fov;
    g_fc.yaw                = init_yaw;
    g_fc.pitch              = init_pitch;
    g_fc.prev_orbit_yaw     = prev_orbit_yaw;
    g_fc.prev_orbit_pitch   = prev_orbit_pitch;
    g_fc.orbit_active_timer = 0.0f;
    g_fc.smooth_look_x      = 0.0f;
    g_fc.smooth_look_y      = 0.0f;
    g_fc.frame_index        = 0u;
    g_fc.last_tick_qpc      = static_cast<uint64_t>(qpc.QuadPart);

    float fov = 0.0f;
    (void)safe_read_pod(cam_addr + kOffCamFov, fov);
    uint8_t cap435 = 0u;
    if (dir) {
        (void)safe_read_pod(dir_addr + kOffDirectorCapFlags, cap435);
    }
    log_line(VISE_LOG_INFO, g_debug_log.load(std::memory_order_relaxed),
             "freecam latched (mode=%s, snapshot=%d): anchor=(%.2f, %.2f, %.2f) yaw=%.1fdeg pitch=%.1fdeg roll=%.1fdeg liveFov=%.2f postFov=%.2f radius=%.1fm cap435=0x%02X uiRollLatched=%d uiRoll=%.1fdeg",
             g_session_is_gameplay.load(std::memory_order_relaxed) ? "gameplay" : "cutscene",
             used_snapshot ? 1 : 0,
             static_cast<double>(anchor.x), static_cast<double>(anchor.y), static_cast<double>(anchor.z),
             static_cast<double>(init_yaw / kDeg2Rad),
             static_cast<double>(init_pitch / kDeg2Rad),
             static_cast<double>(init_roll / kDeg2Rad),
             static_cast<double>(live_fov),
             static_cast<double>(fov),
             static_cast<double>(g_free_cam_radius.load(std::memory_order_relaxed)),
             static_cast<unsigned>(cap435),
             ui_roll_ready ? 1 : 0,
             static_cast<double>(latched_ui_roll));
}

void __fastcall detour_photo_cam_update(void* cam)
{
    ActiveHookScope hook_scope{};
    const auto orig = std::atomic_ref<PhotoCamUpdateFn>(g_orig_photo_cam_update).load(std::memory_order_acquire);
    if (!orig)
        return;

    if (g_shutting_down.load(std::memory_order_acquire)) {
        orig(cam);
        return;
    }

    // Pass through untouched whenever free-cam session is inactive, disabled, OR the user
    // toggled to vanilla Orbit Cam live during normal gameplay Photo Mode.
    // Note: Photo-Mode-ONLY Time & Weather scrubbing runs in BOTH Free Cam AND Vanilla Orbit Cam!
    const bool is_gameplay = g_session_is_gameplay.load(std::memory_order_acquire);
    const bool mode_wants_freecam = !is_gameplay || g_gameplay_mode_free.load(std::memory_order_acquire);
    if (!cam || !g_freecam_session.load(std::memory_order_acquire) ||
        !g_enabled.load(std::memory_order_relaxed) ||
        !g_preserve_cutscene_pose.load(std::memory_order_relaxed) ||
        !mode_wants_freecam) {
        if (!g_enabled.load(std::memory_order_relaxed)) {
            (void)restore_env_snapshot_if_dirty("disabled");
            reset_env_input_state();
        }
        bool was_our_cam = false;
        {
            std::lock_guard<std::mutex> lock(g_fc_roll_mutex);
            if (cam && g_fc.active_cam == cam) {
                was_our_cam = true;
            }
        }
        if (was_our_cam) {
            const uint64_t cam_addr = reinterpret_cast<uint64_t>(cam);
            uint16_t upd_flags = 0u;
            if (safe_read_pod(cam_addr + kOffCamUpdateFlags, upd_flags)) {
                const uint16_t clean_flags = static_cast<uint16_t>(upd_flags & ~kCamFlagHasCutPos);
                (void)safe_write_pod(cam_addr + kOffCamUpdateFlags, clean_flags);
            }
            reset_freecam_state();
        }
        if (cam && g_enabled.load(std::memory_order_relaxed)) {
            auto* d_orbit = static_cast<uint8_t*>(get_live_photo_dir());
            const uint64_t cam_addr = reinterpret_cast<uint64_t>(cam);
            if (g_env_dirty.load(std::memory_order_acquire)) {
                void* env_cam = g_env_last_cam.load(std::memory_order_acquire);
                if (env_cam != nullptr && env_cam != cam) {
                    (void)restore_env_snapshot_if_dirty("cam_changed");
                }
            }
            const bool photo_active = is_photo_mode_active_now(d_orbit);
            uint16_t pre_flags = 0u;
            if (photo_active && g_debug_log.load(std::memory_order_relaxed)) {
                (void)safe_read_pod(cam_addr + kOffCamUpdateFlags, pre_flags);
            }
            bool env_back_mod_held_o = false;
            if (photo_active) {
                const bool alert_open_o    = is_alert_screen_active();
                const bool light_editing_o = is_positioned_light_editing_active();
                int32_t dir_ref2_o = 0;
                const bool dir_locked_o    = is_dir_move_locked(d_orbit, dir_ref2_o);
                poll_photo_env_scrub(cam, !alert_open_o && !light_editing_o && !dir_locked_o, &env_back_mod_held_o);
            } else {
                reset_env_input_state();
            }
            // Freeze Vanilla Orbit Cam pose while BACK is held for Time/Weather scrubbing
            // so BACK+RT/LT/LS never zooms or pans the Orbit Camera.
            float pre_pri_o[16] = {};
            float pre_sec_o[16] = {};
            float pre_oy_o      = 0.0f;
            float pre_op_o      = 0.0f;
            uint8_t pre_sel_o   = 0u;
            bool froze_orbit_o  = false;
            bool froze_sec_o    = false;
            if (photo_active && env_back_mod_held_o) {
                froze_orbit_o = safe_read_pod(cam_addr + kOffCamFrameRight, pre_pri_o) &&
                                safe_read_pod(cam_addr + kOffCamOrbitYaw, pre_oy_o) &&
                                safe_read_pod(cam_addr + kOffCamOrbitPitch, pre_op_o);
                if (froze_orbit_o &&
                    safe_read_pod(cam_addr + kOffCamFrameSelector, pre_sel_o) &&
                    (pre_sel_o & 0x02u) != 0u) {
                    froze_sec_o = safe_read_pod(cam_addr + kOffCamSecFrameRight, pre_sec_o);
                }
            }
            orig(cam);
            if (froze_orbit_o) {
                (void)safe_write_pod(cam_addr + kOffCamFrameRight, pre_pri_o);
                (void)safe_write_pod(cam_addr + kOffCamOrbitYaw, pre_oy_o);
                (void)safe_write_pod(cam_addr + kOffCamOrbitPitch, pre_op_o);
                if (froze_sec_o) {
                    (void)safe_write_pod(cam_addr + kOffCamSecFrameRight, pre_sec_o);
                }
            }
            if (photo_active && g_debug_log.load(std::memory_order_relaxed)) {
                uint16_t post_flags = pre_flags;
                (void)safe_read_pod(cam_addr + kOffCamUpdateFlags, post_flags);
                maybe_log_lightbox_telemetry(cam_addr, pre_flags, post_flags,
                                             is_positioned_light_editing_active(), false);
            }
            return;
        }
        orig(cam);
        return;
    }

    auto* c = static_cast<uint8_t*>(cam);
    auto* d = static_cast<uint8_t*>(get_live_photo_dir());
    const uint64_t cam_addr = reinterpret_cast<uint64_t>(c);
    const uint64_t dir_addr = reinterpret_cast<uint64_t>(d);

    if (g_env_dirty.load(std::memory_order_acquire)) {
        void* env_cam = g_env_last_cam.load(std::memory_order_acquire);
        if (env_cam != nullptr && env_cam != cam) {
            (void)restore_env_snapshot_if_dirty("cam_changed");
        }
    }

    // On Frame 0 BEFORE orig(cam) (which invokes camPhotoModeSettingsBehavior::OnActivate),
    // capture the exact live camera FOV cloned by CreateCamera (0x04164A60) so OnActivate
    // preserves 0.00 deg FOV jump across both gameplay and cutscene Photo Mode entries.
    void* pre_active_cam = nullptr;
    {
        std::lock_guard<std::mutex> lock(g_fc_roll_mutex);
        pre_active_cam = g_fc.active_cam;
    }
    if (pre_active_cam != cam) {
        float pre_fov = 0.0f;
        if (safe_read_pod(cam_addr + kOffCamFov, pre_fov) &&
            std::isfinite(pre_fov) && pre_fov >= 5.0f && pre_fov <= 125.0f) {
            g_entry_live_fov.store(pre_fov, std::memory_order_release);
        }
    }

    // Check before orig(cam) whether this is an in-session Orbit -> Free Cam live toggle
    // (director params are already initialized: cap435 & 0x08 != 0) vs fresh Photo Mode entry.
    bool is_live_reentry_from_orbit = false;
    if (pre_active_cam != cam && is_gameplay && d != nullptr) {
        uint8_t cap435 = 0u;
        if (safe_read_pod(dir_addr + kOffDirectorCapFlags, cap435) &&
            (cap435 & kDirectorCapParamsReady) != 0u) {
            is_live_reentry_from_orbit = true;
        }
    }

    // Temporarily set [cam + 0xC4] (camFrame::m_Flags) |= FLAG_HAS_CUT_POSITION (0x04) ONLY
    // during orig(cam) AND ONLY when NOT editing a Lightbox (pre_light_editing == false) and NOT
    // re-entering live from Orbit so PhotoCam_0x12FB39D9::Update (0x03222E06) skips player-ped
    // collision pull-in / spherecast / orbit rewind while letting Lightbox rotate/aim run natively!
    // CRITICAL (v3.1.0 DLSS/RR fix + v3.5.0 Lightbox fix): NEVER leave injected bit 0x04 set
    // after orig(cam) returns on normal moving frames (preserves DLSS/RR/FG temporal motion
    // vectors), and NEVER strip bit 0x08 (FLAG_HAS_CUT_ORIENTATION / SetOrbitOrient)!
    const bool pre_light_editing = is_positioned_light_editing_active();
    uint16_t orig_upd_flags = 0u;
    const bool have_upd_flags = safe_read_pod(cam_addr + kOffCamUpdateFlags, orig_upd_flags);
    const bool injected_cut_pos = have_upd_flags && !pre_light_editing && !is_live_reentry_from_orbit &&
                                  ((orig_upd_flags & kCamFlagHasCutPos) == 0u);
    if (injected_cut_pos) {
        const uint16_t patched_flags = static_cast<uint16_t>(orig_upd_flags | kCamFlagHasCutPos);
        (void)safe_write_pod(cam_addr + kOffCamUpdateFlags, patched_flags);
    }

    orig(cam);

    void* cur_active_cam = nullptr;
    bool need_orbit_resync = false;
    {
        std::lock_guard<std::mutex> lock(g_fc_roll_mutex);
        cur_active_cam = g_fc.active_cam;
        need_orbit_resync = g_fc.resync_orbit;
        g_fc.resync_orbit = false;
    }
    const bool is_entry_frame = (cur_active_cam != cam);
    if (is_entry_frame) {
        // When toggling Orbit Cam -> Free Cam live inside gameplay Photo Mode, capture the
        // exact live Orbit camera frame from [cam + 0x20..0x5F] (0.00 m / 0.00 deg jump!).
        // On fresh Photo Mode entry, snapshot [dir + 0x280..0x2BF] before OnActivate clamps orbit.
        init_freecam_from_snapshot(cam, d, is_live_reentry_from_orbit);
        std::lock_guard<std::mutex> lock(g_fc_roll_mutex);
        g_fc.set_flag_0x04 = false;
    }

    // Ensure exact entry FOV on Frame 0 before any user Lens slider input (only on fresh entry,
    // not when re-entering Free Cam live from Orbit where user may have tuned the Lens slider).
    if (is_entry_frame && !is_live_reentry_from_orbit &&
        std::isfinite(g_fc.init_fov) && g_fc.init_fov >= 5.0f && g_fc.init_fov <= 125.0f) {
        (void)safe_write_pod(cam_addr + kOffCamFov, g_fc.init_fov);
    }

    // Wall-clock dt (simulation clock is paused during Photo Mode).
    LARGE_INTEGER now_qpc{};
    QueryPerformanceCounter(&now_qpc);
    const uint64_t now_u = static_cast<uint64_t>(now_qpc.QuadPart);
    float dt = 1.0f / 60.0f;
    if (g_qpc_inv_freq > 0.0 && now_u > g_fc.last_tick_qpc) {
        dt = static_cast<float>(static_cast<double>(now_u - g_fc.last_tick_qpc) * g_qpc_inv_freq);
        dt = std::clamp(dt, 0.0005f, 0.10f);
    }
    g_fc.last_tick_qpc = now_u;

    // Poll XInput across all 4 slots (0..3) via System32\xinput1_4.dll so Moonlight/Sunshine
    // virtual controllers on slots 1..3 work identically to slot 0.
    // Axis mapping matches GTA VI native Photo Mode (0x0425C8C0 + bindings.ini):
    //   RT / LT (or U / O on keyboard) -> move forward / backward (+Front / -Front)
    //   Left Stick Y (or W / S)        -> move up / down (+WorldUp / -WorldUp)
    //   Left Stick X (or D / A)        -> strafe right / left (+Right / -Right)
    //   Right Stick / Mouse / I-J-K-L  -> rotate / look (native OrbitOrient primary + damped RS fallback)
    // Pause free-cam movement/look input while a modal AlertScreen, Photo Studio Lightbox
    // (Positioned Light) editing mode, or director camera-move lock ([dir + 0x430], honored in
    // BOTH gameplay AND cutscene Photo Mode!) is active, holding the exact frozen Free Cam pose.
    const bool alert_open    = is_alert_screen_active();
    const bool light_editing = is_positioned_light_editing_active();
    int32_t dir_move_ref2 = 0;
    const bool dir_move_locked = is_dir_move_locked(d, dir_move_ref2);
    const bool camera_input_locked = alert_open || light_editing || dir_move_locked;

    if (camera_input_locked) {
        if (light_editing || dir_move_locked) {
            g_light_lock_frames.fetch_add(1u, std::memory_order_relaxed);
        }
        if (!g_input_lock_logged) {
            g_input_lock_logged = true;
            log_line(VISE_LOG_INFO, g_debug_log.load(std::memory_order_relaxed),
                     "camera input locked (lightEdit=%d alert=%d dirRef2=%d) — holding exact freecam pose",
                     light_editing ? 1 : 0, alert_open ? 1 : 0, dir_move_ref2);
        }
    } else if (g_input_lock_logged) {
        g_input_lock_logged = false;
        log_line(VISE_LOG_INFO, g_debug_log.load(std::memory_order_relaxed),
                 "camera input unlocked — resuming freecam from exact pose");
    }

    // Poll Photo-Mode-ONLY Time & Weather controls (while BACK is held with EnableEnvScrub=1,
    // suppress Free Cam gamepad move/look so RT/LT/LS don't budge the camera).
    bool env_back_mod_held = false;
    const bool env_allowed = !camera_input_locked && is_photo_mode_active_now(d);
    poll_photo_env_scrub(cam, env_allowed, &env_back_mod_held);

    const bool fg = !camera_input_locked && is_game_foreground();
    const bool pad_ok = !camera_input_locked && !env_back_mod_held && is_gamepad_allowed();

    float move_right = 0.0f; // strafe right/left (LS X, D/A)
    float move_fwd   = 0.0f; // forward/backward  (RT/LT, U/O)
    float move_up    = 0.0f; // world up/down     (LS Y, W/S)
    float pad_look_x = 0.0f; // direct right-stick yaw fallback (only when OrbitOrient is idle)
    float pad_look_y = 0.0f; // direct right-stick pitch fallback
    float speed_mult = 1.0f;

    if (pad_ok) {
        resolve_xinput();
        const auto xinput_fn = std::atomic_ref<XInputGetStateFn>(g_xinput_get_state).load(std::memory_order_acquire);
        if (xinput_fn) {
            auto norm_stick = [](int16_t v) -> float {
                const float f = std::clamp(static_cast<float>(v) / 32767.0f, -1.0f, 1.0f);
                const float a = std::fabs(f);
                if (a <= kStickDeadzone)
                    return 0.0f;
                const float s = (a - kStickDeadzone) / (1.0f - kStickDeadzone);
                const float curved = apply_response_curve(s);
                return (f < 0.0f) ? -curved : curved;
            };
            auto norm_trig = [](uint8_t v) -> float {
                if (v <= kTriggerDeadzone)
                    return 0.0f;
                const float s = static_cast<float>(v - kTriggerDeadzone) /
                                static_cast<float>(255u - kTriggerDeadzone);
                return apply_response_curve(s);
            };

            for (uint32_t slot = 0u; slot < 4u; ++slot) {
                XInputState pad{};
                if (xinput_fn(slot, &pad) != 0u)
                    continue;
                move_right += norm_stick(pad.Gamepad.sThumbLX);
                move_up    += norm_stick(pad.Gamepad.sThumbLY);
                move_fwd   += norm_trig(pad.Gamepad.bRightTrigger) - norm_trig(pad.Gamepad.bLeftTrigger);
                pad_look_x += norm_stick(pad.Gamepad.sThumbRX);
                pad_look_y += norm_stick(pad.Gamepad.sThumbRY);
                // NOTE (v3.2.0): Do NOT bind L3 (kPadLeftThumb) as fast-speed modifier — L3 is
                // GTA VI's native Photo Studio "Reset Camera" (PHOTOMODE_RESET_CAMERA).
            }
        }
    }

    // Non-conflicting keyboard controls (v3.3.0): strictly gated on fg (!camera_input_locked).
    // Never poll raw Arrows (=D-Pad), E (=D-Pad Right), R (=B/Back), Q (=RB tab), or Ctrl (=LS Reset)
    // which clash directly with Tequila bin\native\bindings.ini inside Photo Studio!
    if (fg) {
        if ((GetAsyncKeyState('D') & 0x8000) != 0) move_right += 1.0f;
        if ((GetAsyncKeyState('A') & 0x8000) != 0) move_right -= 1.0f;
        if ((GetAsyncKeyState('W') & 0x8000) != 0) move_up    += 1.0f;
        if ((GetAsyncKeyState('S') & 0x8000) != 0) move_up    -= 1.0f;
        if ((GetAsyncKeyState('U') & 0x8000) != 0) move_fwd   += 1.0f;
        if ((GetAsyncKeyState('O') & 0x8000) != 0) move_fwd   -= 1.0f;
        if ((GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0) speed_mult = kFastSpeedMult;
        if ((GetAsyncKeyState('Z') & 0x8000) != 0)      speed_mult = kSlowSpeedMult;
    }

    // 1. In-place rotation from camera's own position via native OrbitOrient deltas
    //    (automatically respects native Photo Mode sensitivity, inversion, deadzone, and mouse/pad/IJKL look),
    //    with OrbitOrient baseline resync during Frame 0..1 / OnActivate settle / camera_input_locked
    //    and hysteresis-gated System32 XInput RS fallback.
    bool orbit_moved = false;
    float orbit_yaw   = 0.0f;
    float orbit_pitch = 0.0f;
    if (safe_read_pod(cam_addr + kOffCamOrbitYaw, orbit_yaw) &&
        safe_read_pod(cam_addr + kOffCamOrbitPitch, orbit_pitch) &&
        std::isfinite(orbit_yaw) && std::isfinite(orbit_pitch)) {
        if (is_entry_frame || need_orbit_resync || g_fc.frame_index < 2u ||
            camera_input_locked || env_back_mod_held) {
            g_fc.prev_orbit_yaw   = orbit_yaw;
            g_fc.prev_orbit_pitch = orbit_pitch;
        } else {
            const float dyaw   = wrap_pi(orbit_yaw - g_fc.prev_orbit_yaw);
            const float dpitch = orbit_pitch - g_fc.prev_orbit_pitch;
            // Guard against sudden discontinuities (e.g., native Reset Camera jump).
            if (std::fabs(dyaw) < 0.75f && std::fabs(dpitch) < 0.75f) {
                if (std::fabs(dyaw) > 1e-5f || std::fabs(dpitch) > 1e-5f) {
                    orbit_moved = true;
                }
                g_fc.yaw   = wrap_pi(g_fc.yaw + dyaw);
                g_fc.pitch = std::clamp(g_fc.pitch + dpitch, -kMaxPitchRad, kMaxPitchRad);
            }
            g_fc.prev_orbit_yaw   = orbit_yaw;
            g_fc.prev_orbit_pitch = orbit_pitch;
        }
    }
    if (g_fc.frame_index < 1000000u) {
        ++g_fc.frame_index;
    }

    if (camera_input_locked) {
        // Hard-freeze velocity and look smoothing while editing a Lightbox / modal alert
        // so camera moves 0.000m / 0.000deg and resumes with zero residual drift afterward.
        g_fc.vel_world          = {};
        g_fc.smooth_look_x      = 0.0f;
        g_fc.smooth_look_y      = 0.0f;
        g_fc.orbit_active_timer = 0.0f;
        g_pending_native_reset.store(false, std::memory_order_release);
    } else if (orbit_moved) {
        g_fc.orbit_active_timer = kOrbitFallbackGraceSec;
        g_fc.smooth_look_x = 0.0f;
        g_fc.smooth_look_y = 0.0f;
    } else if (g_fc.orbit_active_timer > 0.0f) {
        g_fc.orbit_active_timer = std::max(0.0f, g_fc.orbit_active_timer - dt);
    }

    const float target_look_x = camera_input_locked ? 0.0f : std::clamp(
        (g_fc.orbit_active_timer <= 0.0f ? pad_look_x : 0.0f), -1.0f, 1.0f);
    const float target_look_y = camera_input_locked ? 0.0f : std::clamp(
        (g_fc.orbit_active_timer <= 0.0f ? pad_look_y : 0.0f), -1.0f, 1.0f);

    if (!camera_input_locked && !orbit_moved) {
        const float look_alpha = exp_smooth_alpha(dt, kLookSmoothTau);
        g_fc.smooth_look_x += (target_look_x - g_fc.smooth_look_x) * look_alpha;
        g_fc.smooth_look_y += (target_look_y - g_fc.smooth_look_y) * look_alpha;
        if (target_look_x == 0.0f && std::fabs(g_fc.smooth_look_x) < 1e-4f) g_fc.smooth_look_x = 0.0f;
        if (target_look_y == 0.0f && std::fabs(g_fc.smooth_look_y) < 1e-4f) g_fc.smooth_look_y = 0.0f;

        if (g_fc.smooth_look_x != 0.0f || g_fc.smooth_look_y != 0.0f) {
            const float look_speed = g_free_cam_look_speed.load(std::memory_order_relaxed);
            // RAGE convention: yaw = atan2(-front.x, front.y), so turning right decreases yaw.
            g_fc.yaw   = wrap_pi(g_fc.yaw - g_fc.smooth_look_x * look_speed * dt);
            g_fc.pitch = std::clamp(g_fc.pitch + g_fc.smooth_look_y * look_speed * dt, -kMaxPitchRad, kMaxPitchRad);
        }
    }

    // Honor native Photo Mode Reset Camera flag ([dir+0x436] & 0x08, captured in UpdateState
    // before Director::Update clears bit 0x08 at 0x00BE0878; triggered natively by L3 / Ctrl).
    uint8_t lock436 = 0u;
    const bool native_reset_now = !camera_input_locked && d != nullptr &&
                                  safe_read_pod(dir_addr + kOffDirectorLockFlags, lock436) &&
                                  ((lock436 & 0x08u) != 0u);
    const bool did_reset = !camera_input_locked &&
                           (g_pending_native_reset.exchange(false, std::memory_order_acq_rel) || native_reset_now);
    if (did_reset) {
        g_fc.free_pos           = g_fc.anchor_pos;
        g_fc.vel_world          = {};
        g_fc.yaw                = g_fc.init_yaw;
        g_fc.pitch              = g_fc.init_pitch;
        g_fc.smooth_look_x      = 0.0f;
        g_fc.smooth_look_y      = 0.0f;
        g_fc.orbit_active_timer = 0.0f;
        if (std::isfinite(orbit_yaw) && std::isfinite(orbit_pitch)) {
            g_fc.prev_orbit_yaw   = orbit_yaw;
            g_fc.prev_orbit_pitch = orbit_pitch;
        }
        log_line(VISE_LOG_INFO, g_debug_log.load(std::memory_order_relaxed),
                 "freecam reset to initial pose (native=1)");
    }

    // Apply initial cinematic roll + live Photo Mode UI Roll slider delta (strictly gated on
    // native bParamsInitialized [dir + 0x435] & 0x08 so pre-OnActivate params[5]=1.0f never latches).
    float ui_roll_delta_rad = 0.0f;
    float cur_ui_roll_deg   = 0.0f;
    if (try_read_ui_roll_deg(d, cur_ui_roll_deg)) {
        std::lock_guard<std::mutex> lock(g_fc_roll_mutex);
        if (!g_fc.ui_roll_latched) {
            g_fc.init_ui_roll_deg = cur_ui_roll_deg;
            g_fc.ui_roll_latched  = true;
        } else {
            ui_roll_delta_rad = (cur_ui_roll_deg - g_fc.init_ui_roll_deg) * kDeg2Rad;
        }
    }
    const float total_roll = g_fc.init_roll + ui_roll_delta_rad;

    Vec3 right{}, front{}, up{};
    build_basis_from_ypr(g_fc.yaw, g_fc.pitch, total_roll, right, front, up);

    // 2. Smoothly damped camera-relative free translation matching native Photo Mode axes:
    //    RT/LT (E/Q) = forward/back, Left Stick Y (W/S) = world up/down, Left Stick X (A/D) = strafe.
    move_right = std::clamp(move_right, -1.0f, 1.0f);
    move_fwd   = std::clamp(move_fwd,   -1.0f, 1.0f);
    move_up    = std::clamp(move_up,    -1.0f, 1.0f);

    const float speed = g_free_cam_speed.load(std::memory_order_relaxed) * speed_mult;
    const Vec3 target_vel = vec_add(
        vec_add(vec_scale(right, move_right * speed), vec_scale(front, move_fwd * speed)),
        Vec3{ 0.0f, 0.0f, move_up * speed });

    const float move_alpha = exp_smooth_alpha(dt, kMoveSmoothTau);
    g_fc.vel_world = vec_add(g_fc.vel_world, vec_scale(vec_sub(target_vel, g_fc.vel_world), move_alpha));

    const bool no_move_input = (move_right == 0.0f && move_fwd == 0.0f && move_up == 0.0f);
    if (no_move_input && vec_len(g_fc.vel_world) < 1e-3f) {
        g_fc.vel_world = {};
    }

    if (vec_len(g_fc.vel_world) > 0.0f) {
        g_fc.free_pos = vec_add(g_fc.free_pos, vec_scale(g_fc.vel_world, dt));

        // Clamp within sphere centered on initial cinematic camera anchor (not distant player ped).
        const float max_r = g_free_cam_radius.load(std::memory_order_relaxed);
        const Vec3 offset = vec_sub(g_fc.free_pos, g_fc.anchor_pos);
        const float len = vec_len(offset);
        if (len > max_r && len > 1e-4f) {
            g_fc.free_pos = vec_add(g_fc.anchor_pos, vec_scale(offset, max_r / len));
        }
    }

    // 3. Restore camFrame::m_Flags ([cam + 0xC4]) so DLSS + Ray Reconstruction + Raw Reflections
    //    receive accurate continuous camera motion vectors while Free Cam moves, WITHOUT ever
    //    stripping kCamFlagHasCutOrient (0x08 / SetOrbitOrient) during Lightbox editing or on
    //    frames where the engine set bit 0x08!
    uint16_t final_flags = orig_upd_flags;
    if (have_upd_flags) {
        uint16_t post_upd_flags = orig_upd_flags;
        (void)safe_read_pod(cam_addr + kOffCamUpdateFlags, post_upd_flags);
        final_flags = compute_post_cam_update_flags(
            orig_upd_flags, post_upd_flags, injected_cut_pos, light_editing,
            did_reset, is_entry_frame, is_live_reentry_from_orbit);
        if (final_flags != post_upd_flags) {
            (void)safe_write_pod(cam_addr + kOffCamUpdateFlags, final_flags);
        }
        uint8_t frame_sel = 0u;
        if (safe_read_pod(cam_addr + kOffCamFrameSelector, frame_sel) && (frame_sel & 0x02u) != 0u) {
            uint16_t sec_flags = 0u;
            if (safe_read_pod(cam_addr + kOffCamSecUpdateFlags, sec_flags)) {
                uint16_t final_sec = sec_flags;
                if (did_reset) {
                    final_sec = static_cast<uint16_t>(sec_flags | kCamFlagCutMask);
                } else if (injected_cut_pos && !light_editing) {
                    final_sec = static_cast<uint16_t>(sec_flags & ~kCamFlagHasCutPos);
                }
                if (final_sec != sec_flags) {
                    (void)safe_write_pod(cam_addr + kOffCamSecUpdateFlags, final_sec);
                }
            }
        }
    }

    maybe_log_lightbox_telemetry(cam_addr, orig_upd_flags, final_flags, light_editing, true);

    // 4. Publish exact frame (fail-closed if any angle/position became non-finite).
    if (!std::isfinite(g_fc.yaw) || !std::isfinite(g_fc.pitch) || !std::isfinite(total_roll) ||
        !vec_finite(g_fc.free_pos)) {
        return;
    }
    write_cam_frame(c, right, front, up, g_fc.free_pos);
    g_freecam_frames.fetch_add(1u, std::memory_order_relaxed);
}

// ---- Hook 3: camPhotoModeSettingsBehavior::OnActivate (RVA 0x0425CBA0) ------------------------
// Ensures narrow telephoto cutscene shots still allow zooming wider with the native Lens slider
// while keeping the exact entry cinematic FOV (0.00 deg jump on entry).

void __fastcall detour_settings_on_activate(void* beh)
{
    ActiveHookScope hook_scope{};
    const auto orig = std::atomic_ref<SettingsOnActivateFn>(g_orig_settings_activate).load(std::memory_order_acquire);
    if (!orig)
        return;

    if (g_shutting_down.load(std::memory_order_acquire)) {
        orig(beh);
        return;
    }

    orig(beh);

    void* live_dir = get_live_photo_dir();
    if (!beh || !live_dir || !g_freecam_session.load(std::memory_order_acquire) ||
        !g_enabled.load(std::memory_order_relaxed) ||
        !g_preserve_cutscene_pose.load(std::memory_order_relaxed)) {
        return;
    }

    const uint64_t beh_addr = reinterpret_cast<uint64_t>(beh);
    const uint64_t dir_addr = reinterpret_cast<uint64_t>(live_dir);
    auto* d = static_cast<uint8_t*>(live_dir);

    float beh_max_fov = 0.0f;
    float min_fov     = 0.0f;
    const float target_max = g_min_wide_fov_deg.load(std::memory_order_relaxed);
    const float entry_fov  = g_entry_live_fov.load(std::memory_order_acquire);

    if (safe_read_pod(beh_addr + kOffBehMaxFov, beh_max_fov) &&
        safe_read_pod(dir_addr + kOffDirectorMinFov, min_fov) &&
        std::isfinite(beh_max_fov) && std::isfinite(min_fov) &&
        beh_max_fov > 1.0f && min_fov > 1.0f) {
        const float live_fov = (std::isfinite(entry_fov) && entry_fov >= 5.0f && entry_fov <= 120.0f)
                                   ? entry_fov
                                   : beh_max_fov;
        const float new_min = std::min(min_fov, live_fov);
        const float new_max = std::min(120.0f, std::max({ beh_max_fov, target_max, live_fov }));
        if (new_max > new_min + 0.1f) {
            const float norm = std::clamp((live_fov - new_min) / (new_max - new_min), 0.0f, 1.0f);
            (void)safe_write_pod(beh_addr + kOffBehMaxFov, new_max);
            (void)safe_write_pod(dir_addr + kOffDirectorMinFov, new_min);
            (void)safe_write_pod(dir_addr + kOffDirectorMaxFov, new_max);
            (void)safe_write_pod(dir_addr + kOffDirectorParams + 4u * sizeof(float), norm);
            (void)safe_write_pod(dir_addr + kOffDirectorBlendParams + 4u * sizeof(float), norm);
        }
    }

    // Re-latch UI Roll baseline & flag OrbitOrient resync right after OnActivate populates
    // [dir + 0x3A4] & sets [dir + 0x435] |= 0x08 so entry has 0.00 deg yaw/pitch/roll jump.
    float ui_roll_deg = 0.0f;
    const bool have_ui_roll = try_read_ui_roll_deg(d, ui_roll_deg);
    {
        std::lock_guard<std::mutex> lock(g_fc_roll_mutex);
        g_fc.resync_orbit = true;
        if (g_fc.active_cam != nullptr) {
            if (have_ui_roll) {
                g_fc.init_ui_roll_deg = ui_roll_deg;
                g_fc.ui_roll_latched  = true;
            } else {
                g_fc.ui_roll_latched = false;
            }
        }
    }
}

// ---- Hook 4: CWeather::Update (RVA 0x00B0C990) ------------------------------------------------
// 100% untouched pass-through when g_weather_refresh_frames <= 0 (all normal gameplay & idle
// Photo Mode frames). When Photo Mode weather scrubbing or exit-restore requests a visual refresh
// while paused, temporarily clears the 3 pause bytes checked at 0x00B0C996..0x00B0C9B7 and sets
// weather-frozen [0x0AB461D0]=1 strictly around orig() so volumetric clouds, fog, rain, wetness,
// and sky dome evaluate without advancing any weather cycle timer, then immediately restores the
// exact 4 saved bytes before returning.

void __fastcall detour_weather_update()
{
    ActiveHookScope hook_scope{};
    const auto orig = std::atomic_ref<WeatherUpdateFn>(g_orig_weather_update).load(std::memory_order_acquire);
    if (!orig)
        return;

    if (g_shutting_down.load(std::memory_order_acquire)) {
        orig();
        return;
    }

    if (g_weather_refresh_frames.load(std::memory_order_acquire) <= 0) {
        orig();
        return;
    }

    const uint64_t image_base = g_image_base.load(std::memory_order_acquire);
    if (image_base == 0u || !g_env_globals_verified.load(std::memory_order_relaxed)) {
        g_weather_refresh_frames.store(0, std::memory_order_release);
        orig();
        return;
    }

    uint8_t saved_p0     = 0u;
    uint8_t saved_p1     = 0u;
    uint8_t saved_p2     = 0u;
    uint8_t saved_frozen = 0u;
    const bool read_ok =
        safe_read_pod(image_base + kRvaWeatherPauseByte0, saved_p0) &&
        safe_read_pod(image_base + kRvaWeatherPauseByte1, saved_p1) &&
        safe_read_pod(image_base + kRvaWeatherPauseByte2, saved_p2) &&
        safe_read_pod(image_base + kRvaWeatherFrozen,     saved_frozen);
    if (!read_ok) {
        g_weather_refresh_frames.store(0, std::memory_order_release);
        orig();
        return;
    }

    const uint8_t zero = 0u;
    const uint8_t one  = 1u;
    (void)safe_write_pod(image_base + kRvaWeatherPauseByte0, zero);
    (void)safe_write_pod(image_base + kRvaWeatherPauseByte1, zero);
    (void)safe_write_pod(image_base + kRvaWeatherPauseByte2, zero);
    (void)safe_write_pod(image_base + kRvaWeatherFrozen,     one);

    orig();

    (void)safe_write_pod(image_base + kRvaWeatherPauseByte0, saved_p0);
    (void)safe_write_pod(image_base + kRvaWeatherPauseByte1, saved_p1);
    (void)safe_write_pod(image_base + kRvaWeatherPauseByte2, saved_p2);
    (void)safe_write_pod(image_base + kRvaWeatherFrozen,     saved_frozen);

    int32_t expected = g_weather_refresh_frames.load(std::memory_order_acquire);
    while (expected > 0 &&
           !g_weather_refresh_frames.compare_exchange_weak(
               expected, expected - 1, std::memory_order_acq_rel, std::memory_order_acquire)) {
    }
}

// Script-tick safety fallback: guarantees any dirty Photo Mode Time/Weather snapshot is
// restored immediately if Photo Mode terminates via save reload, death, or cutscene abort
// without another camPhotoModeDirector::UpdateState tick. Zero cost when g_env_dirty == false.
void VISE_CALL on_script_tick(void*, double)
{
    if (g_shutting_down.load(std::memory_order_acquire) ||
        !g_env_dirty.load(std::memory_order_acquire)) {
        return;
    }
    ActiveTickScope tick_scope{};
    if (g_shutting_down.load(std::memory_order_acquire)) {
        return;
    }
    const auto* dir = static_cast<const uint8_t*>(get_live_photo_dir());
    if (!is_photo_mode_active_now(dir)) {
        (void)restore_env_snapshot_if_dirty("script_tick_exit");
        reset_env_input_state();
    }
}

bool unregister_hook_with_retry(const char* label, vise_handle_t& handle)
{
    if (!vise_handle_valid(handle)) {
        return true;
    }
    vise_status_t st = VISE_OK;
    for (int attempt = 0; attempt < 25; ++attempt) {
        st = g_host.unregister_hook(handle);
        if (st == VISE_OK || st == VISE_ERR_NOT_FOUND) {
            handle = {};
            return true;
        }
        if (st != VISE_ERR_UNAVAILABLE) {
            break;
        }
        Sleep(1);
    }
    log_line(VISE_LOG_WARN, false,
             "unregister_hook(%s #%u) still attached (%s) — keeping trampoline live for vanilla pass-through",
             label, static_cast<unsigned>(handle.id), vise_status_name(st));
    return false;
}

bool rollback_registrations()
{
    g_shutting_down.store(true, std::memory_order_release);
    g_weather_refresh_frames.store(0, std::memory_order_release);

    if (vise_handle_valid(g_tick_handle) && g_host) {
        const auto st = g_host.unregister_tick(g_tick_handle);
        if (st == VISE_OK || st == VISE_ERR_NOT_FOUND) {
            g_tick_handle = {};
        }
    }

    bool all_unregistered = true;
    all_unregistered &= unregister_hook_with_retry("CWeather::Update",                         g_hook_weather_update);
    all_unregistered &= unregister_hook_with_retry("camPhotoModeSettingsBehavior::OnActivate", g_hook_settings_activate);
    all_unregistered &= unregister_hook_with_retry("PhotoCam_0x12FB39D9::Update",              g_hook_photo_cam_update);
    all_unregistered &= unregister_hook_with_retry("camPhotoModeDirector::UpdateState",        g_hook_update_state);

    // Brief grace period to close prologue-preemption window, then bounded quiesce (~100 ms max).
    Sleep(2);
    for (int i = 0;
         i < 100 && (g_hook_in_flight.load(std::memory_order_acquire) != 0u ||
                     g_tick_in_flight.load(std::memory_order_acquire) != 0u);
         ++i) {
        Sleep(1);
    }

    // Guaranteed fail-safe restore Trigger #6: restore snapshotted Time & Weather AFTER
    // quiescing all hooks/ticks (eliminates concurrent hook races) and BEFORE zeroing globals.
    (void)restore_env_snapshot_if_dirty("shutdown");

    g_freecam_session.store(false, std::memory_order_release);
    g_session_is_gameplay.store(false, std::memory_order_release);
    g_photo_dir.store(nullptr, std::memory_order_release);
    g_cached_main_game_hwnd.store(nullptr, std::memory_order_release);
    g_cached_main_game_hwnd_ms.store(0u, std::memory_order_relaxed);
    reset_env_input_state();

    const bool drained = (g_hook_in_flight.load(std::memory_order_acquire) == 0u) &&
                         (g_tick_in_flight.load(std::memory_order_acquire) == 0u);
    // Per vise.h:332, preserve g_orig_* trampolines whenever ANY hook failed to unregister so
    // still-attached detours always forward safely to vanilla instead of dropping camera updates.
    if (all_unregistered && drained) {
        std::atomic_ref<WeatherUpdateFn>(g_orig_weather_update).store(nullptr, std::memory_order_release);
        std::atomic_ref<SettingsOnActivateFn>(g_orig_settings_activate).store(nullptr, std::memory_order_release);
        std::atomic_ref<PhotoCamUpdateFn>(g_orig_photo_cam_update).store(nullptr, std::memory_order_release);
        std::atomic_ref<UpdateStateFn>(g_orig_update_state).store(nullptr, std::memory_order_release);
        std::atomic_ref<XInputGetStateFn>(g_xinput_get_state).store(nullptr, std::memory_order_release);
        g_xinput_resolve_tried.store(false, std::memory_order_release);
        g_env_globals_verified.store(false, std::memory_order_release);
        g_weather_preset_count   = 0u;
        g_weather_table_cached   = 0u;
        g_weather_count_cached   = 0u;
        g_unlocked_this_entry    = false;
        g_logged_cam_this_entry  = false;
        g_logged_disabled_notice = false;
        reset_freecam_state();
        g_image_base.store(0u, std::memory_order_release);
        g_image_size.store(0u, std::memory_order_release);
    }
    return all_unregistered && drained;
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

    LARGE_INTEGER freq{};
    if (QueryPerformanceFrequency(&freq) && freq.QuadPart > 0) {
        g_qpc_inv_freq = 1.0 / static_cast<double>(freq.QuadPart);
    }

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
    g_shutting_down.store(false, std::memory_order_release);

    // Verify all binary signatures before installing any hook (fail-closed on any mismatch).
    const bool sigs_ok =
        verify_signature("camPhotoModeDirector::UpdateState", kRvaUpdateState, kSigUpdateState) &&
        verify_signature("camPhotoModeDirector::Update", kRvaUpdate, kSigUpdateCallSite) &&
        verify_signature("camPhotoModeDirector::EnsureCamera", kRvaEnsureCamera, kSigEnsureCamera) &&
        verify_signature("PhotoCam_0x12FB39D9::Update", kRvaPhotoCamUpdate, kSigPhotoCamUpdate) &&
        verify_signature("camPhotoModeSettingsBehavior::OnActivate", kRvaSettingsOnActivate, kSigSettingsOnActivate) &&
        verify_signature("CWeather::Update", kRvaWeatherUpdate, kSigWeatherUpdate) &&
        verify_signature("GetPhotoModeDirector", kRvaGetPhotoModeDirector, kSigGetPhotoModeDirector) &&
        verify_signature("GetActiveDirector", kRvaGetActiveDirector, kSigGetActiveDirector) &&
        verify_signature("IsPhotoPauseActive", kRvaIsPhotoPauseActive, kSigIsPhotoPauseActive);
    if (!sigs_ok) {
        rollback_registrations();
        return VISE_OK;
    }

    // Verify Photo Studio Positioned Light (Lightbox) editing global & setter signatures (init-only).
    const bool light_mgr_ok =
        verify_signature("SetIsPositionedLightEditingActive", kRvaSetLightEditing, kSigSetLightEditing) &&
        verify_signature("SetIsPositionedLightEditingActive::Field", kRvaSetLightEditingField, kSigSetLightEditingField) &&
        is_readable_range(img.base_address + kRvaPhotoLightMgrPtr, sizeof(void*));
    g_light_mgr_verified.store(light_mgr_ok, std::memory_order_release);
    if (!light_mgr_ok) {
        log_line(VISE_LOG_WARN, true, "Photo Studio Lightbox editing global signature mismatch — light-edit lock disabled");
    }

    // Verify Clock, Weather, and Pause global RVAs (init-only VirtualQuery).
    const bool env_globals_ok =
        is_readable_range(img.base_address + kRvaClockHour, 4u * sizeof(int32_t)) &&
        is_readable_range(img.base_address + kRvaWeatherCount, sizeof(uint32_t)) &&
        is_readable_range(img.base_address + kRvaWeatherTablePtr, sizeof(void*)) &&
        is_readable_range(img.base_address + kRvaWeatherPrevIdx, (kRvaWeatherFrozen - kRvaWeatherPrevIdx) + 1u) &&
        is_readable_range(img.base_address + kRvaWeatherForceIdx, sizeof(int32_t)) &&
        is_readable_range(img.base_address + kRvaWeatherPauseByte0, 2u) &&
        is_readable_range(img.base_address + kRvaWeatherPauseByte1, 1u);
    g_env_globals_verified.store(env_globals_ok, std::memory_order_release);
    if (!env_globals_ok) {
        log_line(VISE_LOG_WARN, true, "Photo Mode Time/Weather global RVAs unreadable — env scrubbing disabled");
    }

    if (!is_readable_range(img.base_address + kRvaPhotoModeDirectorPtr, sizeof(void*)) ||
        !is_readable_range(img.base_address + kRvaActiveDirectorPtr, sizeof(void*)) ||
        !is_readable_range(img.base_address + kRvaPhotoModeFlags, sizeof(uint8_t))) {
        log_line(VISE_LOG_WARN, true, "global camera data RVAs unreadable — staying inert");
        rollback_registrations();
        return VISE_OK;
    }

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
        install("camPhotoModeDirector::UpdateState", kRvaUpdateState, &detour_update_state, &g_orig_update_state, &g_hook_update_state, kSigUpdateState) &&
        install("PhotoCam_0x12FB39D9::Update", kRvaPhotoCamUpdate, &detour_photo_cam_update, &g_orig_photo_cam_update, &g_hook_photo_cam_update, kSigPhotoCamUpdate) &&
        install("camPhotoModeSettingsBehavior::OnActivate", kRvaSettingsOnActivate, &detour_settings_on_activate, &g_orig_settings_activate, &g_hook_settings_activate, kSigSettingsOnActivate) &&
        install("CWeather::Update", kRvaWeatherUpdate, &detour_weather_update, &g_orig_weather_update, &g_hook_weather_update, kSigWeatherUpdate);

    if (!ok) {
        rollback_registrations();
        return VISE_OK;
    }

    bool tick_registered = false;
    if (api.has_capability("script_tick") && host->register_tick && host->unregister_tick) {
        if (api.register_tick(&on_script_tick, nullptr, &g_tick_handle) == VISE_OK) {
            tick_registered = true;
        } else {
            g_tick_handle = {};
        }
    }

    log_line(VISE_LOG_INFO, true,
             "hooked 4/4 photo mode hooks (UpdateState=0x%08llX #%u, PhotoCamUpdate=0x%08llX #%u, SettingsOnActivate=0x%08llX #%u, WeatherUpdate=0x%08llX #%u, tick=%u, lightEditGate=%s, envScrub=%s, base=0x%llX, zero DX12 hooks)",
             kRvaUpdateState, g_hook_update_state.id,
             kRvaPhotoCamUpdate, g_hook_photo_cam_update.id,
             kRvaSettingsOnActivate, g_hook_settings_activate.id,
             kRvaWeatherUpdate, g_hook_weather_update.id,
             tick_registered ? static_cast<unsigned>(g_tick_handle.id) : 0u,
             light_mgr_ok ? "ready" : "off",
             (env_globals_ok && g_enable_env_scrub.load(std::memory_order_relaxed)) ? "ready" : "off",
             img.base_address);
    return VISE_OK;
}

VISE_PLUGIN_SHUTDOWN(const vise_host_api_v1* host)
{
    if (g_host.get() != host)
        return;

    const bool had_hooks = vise_handle_valid(g_hook_update_state) ||
                           vise_handle_valid(g_hook_photo_cam_update) ||
                           vise_handle_valid(g_hook_settings_activate) ||
                           vise_handle_valid(g_hook_weather_update);

    if (had_hooks) {
        log_line(VISE_LOG_INFO, true,
                 "shutdown: unregistering all 4 hooks (total_unlocks=%llu freecam_frames=%llu mode_toggles=%llu light_lock_frames=%llu env_scrubs=%llu env_restores=%llu)",
                 static_cast<unsigned long long>(g_unlock_count.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(g_freecam_frames.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(g_mode_toggles.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(g_light_lock_frames.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(g_env_scrub_count.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(g_env_restore_count.load(std::memory_order_relaxed)));
    } else {
        log_line(VISE_LOG_INFO, true, "shutdown: inert (no active hooks)");
    }

    if (rollback_registrations()) {
        g_host = vise::Host(nullptr);
    }
    close_log_file();
}
