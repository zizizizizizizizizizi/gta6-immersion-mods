// AggressiveDriveCam.cpp — First-party VISE ABI 1.6+ plugin for GTA VI 1.0.2.1 (Wishlist #25)
//
// Strengthens GTA VI's native third-person vehicle follow-camera auto-centering around corners,
// especially at low cornering speeds where vanilla's auto-center strength and heading spring
// stiffness stay weak until accelerating much faster — without fighting manual right-stick /
// mouse look, reverse gear, look-behind, drive-by aiming, first-person view, Photo Mode,
// SimpleCamera, VODKA F8 auto-center mode, or cutscenes.
//
// Binary-verified architecture (1.0.2.1 game_scarlett_master.exe + VODKA v0.8.0):
//   - VODKA v0.8.0 hooks the callsite 0x007C5EE1 (`call 0x00B69900`) to implement F8 mouse
//     auto-center suppression, and does NOT touch the inner callees of AutoCenterHelper::Update.
//   - Hooking inner callees AutoCenterHelper::UpdateSuppression (RVA 0x00B69A10) and
//     AutoCenterHelper::UpdateOrientation (RVA 0x00B69E10) has ZERO instruction-level conflict
//     with VODKA v0.8.0 and automatically respects VODKA's F8 Off / Auto mouse-look pause.
//   - Both hooks are strictly pass-through unless ALL driving safety gates are satisfied:
//       * script-tick verified: enabled, not loading/cutscene/player-switch, player playing,
//         gameplay + vehicle camera rendering, NOT first-person (both natives), NOT aiming,
//         NOT drive-by, NOT looking behind, NOT cinematic/hint cam, player is driver (seat -1),
//         allowed vehicle class (cars/quads; configurable bikes & boats; aircraft/trains off),
//         forward local velocity above MinForwardSpeedMps with reverse-gear cooldown hysteresis.
//       * camera-thread verified: GetActiveDirector() == GetGameplayDirector(), global camera
//         orbit-lock flag ([GetCameraGlobalFlags()+0x24] & 2) == 0, IsManualLook() == 0,
//         helper->suppression < 0.999, profileHeadingScale > 0.
//   - Temporary save/restore of channel floats around g_orig_update_orientation ensures ZERO
//     persistent mutation of engine metadata or camera channels, and strict blend clamping
//     (strength * profileHeadingScale * rate <= 1.0) prevents AngleLerp (0x053EDE80) overshoot.
//
// Zero DX12 swapchain hooks, zero overlay UI, zero default hotkeys (ToggleKey=NONE),
// 100% runtime-only (zero save writes).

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
#include <bit>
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

constexpr const char* kPluginName    = "AggressiveDriveCam";
constexpr const char* kPluginVersion = "1.7.1";
constexpr const char* kPluginAuthor  = "gta6-mods";

// Verified GTA VI 1.0.2.1 (game_scarlett_master.exe) PE identity.
constexpr uint32_t kExpectedCoffTimestamp = 0x6AF783D4u;
constexpr uint64_t kExpectedImageSize     = 184995840ull; // 0x0B06D000
constexpr uint64_t kMaxExpectedImageSize  = kExpectedImageSize + (16ull << 20); // allow native-PC appended sections (.pcdata/.pctext)

// Verified hook RVAs (1.0.2.1 — inner callees of AutoCenterHelper::Update 0x00B69900;
// zero overlap with VODKA v0.8.0's F8 callsite hook at 0x007C5EE1).
constexpr uint64_t kRvaUpdateSuppression = 0x00B69A10ull; // void(AutoCenterHelper* helper)
constexpr uint64_t kRvaUpdateOrientation = 0x00B69E10ull; // void(AutoCenterHelper* helper)

// Verified helper RVAs (1.0.2.1).
constexpr uint64_t kRvaIsManualLook             = 0x00B69CE0ull; // uint8_t(void* inputCtx, const void* meta)
constexpr uint64_t kRvaGetTimeMs                = 0x04ED0AB0ull; // uint32_t(int32_t clockId)
constexpr uint64_t kRvaGetActiveDirector        = 0x050EA1C0ull; // void*()
constexpr uint64_t kRvaGetGameplayDirector      = 0x05073C10ull; // void*()
constexpr uint64_t kRvaGetCameraGlobalFlags     = 0x04EB9B00ull; // void*() -> [rax+0x24] & 2 = orbit/look-behind lock
constexpr uint64_t kRvaGetCameraGlobalFlagsBody = 0x04EB9B10ull; // jump target of 0x04EB9B00
// Verified CControl right-stick axis helpers called inside AutoCenterHelper::IsManualLook (0x00B69D1B..0x00B69DE1).
constexpr uint64_t kRvaGetActiveControl         = 0x00512AE0ull; // void*()
constexpr uint64_t kRvaControlGetEntry          = 0x0501BDA0ull; // void(void* tbl, u8 mode, void** out, u32 id, u8 ext)
constexpr uint64_t kRvaControlGetInput          = 0x0501BC50ull; // void*(void* entry)
constexpr uint64_t kRvaControlReadAxis          = 0x04DB8640ull; // float(void* input, i32 idx, u32 flags)
constexpr uint64_t kRvaGlobalInputFlags         = 0x0A9B3F50ull; // uint32_t global CControl read flags
// Verified CVehicle / CVehicleControl throttle helpers (1.0.2.1, from VEHICLE::_GET_VEHICLE_STEERING_ANGLE 0x04AAA740
// and CVehicleControl::GetThrottle 0x04EC2D60 channel hash 0xEA0151DC).
constexpr uint64_t kRvaResolveVehicle           = 0x00D35050ull; // void*(const vise::NativeHandle* h)
constexpr uint64_t kRvaGetVehicleControl        = 0x04EC2D10ull; // void*(uint32_t vehPoolId)
constexpr uint64_t kRvaGetVehicleThrottle       = 0x04EC2D60ull; // float(void* vehControl)
constexpr size_t   kOffVehiclePoolId            = 0x009Cu;       // uint32_t [CVehicle + 0x9C]

// Verified AutoCenterHelper struct offsets (1.0.2.1, from 0x0585D4E0 / 0x00B69A10 / 0x00B69E10).
constexpr size_t kOffHelperProfileCount   = 0x000Cu; // uint32_t
constexpr size_t kOffHelperProfileStack   = 0x0010u; // void**
constexpr size_t kOffHelperInputCtx       = 0x0038u; // void*
constexpr size_t kOffHelperRateSpring48   = 0x0048u; // float (camSpring current value)
constexpr size_t kOffHelperHeadingSpring  = 0x0080u; // float (camAngleSpring output heading, rad)
constexpr size_t kOffHelperCurHeadingPtr  = 0x00D8u; // float*
constexpr size_t kOffHelperOutAnglesPtr   = 0x00E8u; // float* (vec4 [heading, pitch, heading, heading])
constexpr size_t kOffHelperTargetHeadPtr  = 0x0100u; // float* (channel 0x86)
constexpr size_t kOffHelperGlobalStrPtr   = 0x0110u; // float* (channel 0x76)
constexpr size_t kOffHelperHeadRateKPtr   = 0x0118u; // float* (channel 0x7C)
constexpr size_t kOffHelperHeadRateTgtPtr = 0x0128u; // float* (channel 0x77)
constexpr size_t kOffHelperPitchRatePtr   = 0x0130u; // float* (channel 0x7F)
constexpr size_t kOffHelperHeadSpringKPtr = 0x0138u; // float* (channel 0x78..0x7A)
constexpr size_t kOffHelperHeadDampPtr    = 0x0140u; // float* (channel 0x7B)
constexpr size_t kOffHelperPitchSpringK   = 0x0148u; // float* (channel 0x81..0x83)
constexpr size_t kOffHelperHeadOffsetPtr  = 0x0160u; // float* (channel 0x7E)
constexpr size_t kOffHelperHasHeadOffPtr  = 0x0168u; // uint8_t*
constexpr size_t kOffHelperSuppression    = 0x017Cu; // float (0 = active, 1 = suppressed)
constexpr size_t kOffHelperResumeTimeMs   = 0x0180u; // uint32_t (ms from GetTimeMs(1))
constexpr size_t kHelperMinSize           = 0x0188u;

// Verified AutoCenterProfileItem & metadata offsets (1.0.2.1).
constexpr size_t kOffProfileItemMeta      = 0x0010u; // const uint8_t*
constexpr size_t kOffProfileItemHeadScale = 0x0018u; // float
constexpr size_t kOffProfileItemPitchScl  = 0x001Cu; // float
constexpr size_t kProfileItemMinSize      = 0x0024u;
constexpr size_t kOffMetaRampSecLow       = 0x0018u; // float (vanilla low-speed post-look ramp duration, ~2.0s)
constexpr size_t kOffMetaRampSecHigh      = 0x001Cu; // float (vanilla high-speed post-look ramp duration, ~1.0s)
constexpr size_t kOffMetaUseIn8CFlag      = 0x0040u; // uint8_t (IsManualLook branch 2: [inputCtx+0x8C] > 1e-12)
constexpr size_t kOffMetaUseCtrlFlag      = 0x0041u; // uint8_t (IsManualLook branch 1: CControl RS axes > 1e-6)
constexpr size_t kOffMetaLinearDtFlag     = 0x0042u; // uint8_t (1 => StepAngleSpring overwrites with AngleLerp(dt))
constexpr size_t kMetaMinSize             = 0x0048u;

// Verified CControl & inputCtx offsets (1.0.2.1, from AutoCenterHelper::IsManualLook 0x00B69CE0).
constexpr size_t kOffCtrlTablePtr         = 0x0308u; // void* action entry table
constexpr size_t kOffCtrlModeByte         = 0x2A45u; // uint8_t active control mode byte
constexpr size_t kOffCtrlLookXId          = 0x2A68u; // uint16_t right-stick X action id (390)
constexpr size_t kOffCtrlLookXExt         = 0x2A6Au; // uint8_t  right-stick X mode match byte
constexpr size_t kOffCtrlLookYId          = 0x2A6Cu; // uint16_t right-stick Y action id (637)
constexpr size_t kOffCtrlLookYExt         = 0x2A6Eu; // uint8_t  right-stick Y mode match byte
constexpr size_t kOffInputCtxMag          = 0x008Cu; // float    inputCtx look magnitude ([meta+0x40] != 0)

// Verified camera global flags offset.
constexpr size_t  kOffCamGlobalFlagsByte = 0x0024u;
constexpr uint8_t kCamFlagOrbitLockBit   = 0x02u;

// Math constants & safety clamps.
constexpr float kPi    = 3.14159265358979323846f;
constexpr float kTwoPi = 6.28318530717958647692f;

constexpr float kMinFollowSpeedMult      = 1.00f;
constexpr float kMaxFollowSpeedMult      = 5.00f;
constexpr float kMinHeadingSpringKBound  = 0.00f;
constexpr float kMaxHeadingSpringKBound  = 200.00f;
constexpr float kMinDampingRatioBound    = 0.80f;
constexpr float kMaxDampingRatioBound    = 2.00f;
constexpr float kMinStrengthFloorBound   = 0.00f;
constexpr float kMaxStrengthFloorBound   = 1.00f;
constexpr float kMinForwardSpeedBound    = 0.20f;
constexpr float kMaxForwardSpeedBound    = 15.00f;
constexpr float kMinFullSpeedBound       = 1.00f;
constexpr float kMaxFullSpeedBound       = 30.00f;
constexpr float kMinPostLookRampSec      = 0.05f;
constexpr float kMaxPostLookRampSec      = 3.00f;
constexpr float kMinManualDelayScale     = 0.15f;
constexpr float kMaxManualDelayScale     = 2.00f;
constexpr float kMinManualDelaySecBound  = 0.15f;
constexpr float kMaxManualDelaySecBound  = 5.00f;
constexpr float kMinManualDeadzoneBound  = 0.00f;
constexpr float kMaxManualDeadzoneBound  = 0.45f;
constexpr float kMinCoastBoostScale      = 0.00f;
constexpr float kMaxCoastBoostScale      = 1.00f;
constexpr float kMinThrottleAttackTau    = 0.01f;
constexpr float kMaxThrottleAttackTau    = 1.00f;
constexpr float kMinThrottleReleaseTau   = 0.05f;
constexpr float kMaxThrottleReleaseTau   = 3.00f;
constexpr float kMinLaunchSpeedBound     = 0.05f;
constexpr float kMaxLaunchSpeedBound     = 10.00f;
constexpr float kMinSteerWakeRadBound    = 0.03f;
constexpr float kMaxSteerWakeRadBound    = 1.00f;
constexpr float kMinYawRateWakeBound     = 0.05f;
constexpr float kMaxYawRateWakeBound     = 2.00f;
constexpr float kMinPitchMultBound       = 0.50f;
constexpr float kMaxPitchMultBound       = 2.00f;
constexpr float kReverseThresholdMps     = -0.35f;
constexpr float kGasActiveThreshold      = 0.08f;
constexpr uint64_t kLoadingTickIntervalMs = 50u;   // 20 Hz polling while loading/settling
constexpr uint64_t kPostLoadingSettleMs   = 500u;  // stay off Story Mode load-handoff frame & fade-in

// Exact prologues verified against 1.0.2.1 game_scarlett_master.exe.
constexpr std::array<uint8_t, 16> kSigUpdateSuppression = {
    0x41, 0x57, 0x41, 0x56, 0x56, 0x57, 0x55, 0x53,
    0x48, 0x83, 0xEC, 0x48, 0xC5, 0xF8, 0x29, 0x7C
};
constexpr std::array<uint8_t, 16> kSigUpdateOrientation = {
    0x56, 0x57, 0x53, 0x48, 0x81, 0xEC, 0xA0, 0x00,
    0x00, 0x00, 0xC5, 0x78, 0x29, 0x9C, 0x24, 0x90
};
constexpr std::array<uint8_t, 16> kSigIsManualLook = {
    0x56, 0x57, 0x48, 0x83, 0xEC, 0x68, 0xC5, 0xF8,
    0x29, 0x7C, 0x24, 0x50, 0xC5, 0xF8, 0x29, 0x74
};
constexpr std::array<uint8_t, 16> kSigGetTimeMs = {
    0x85, 0xC9, 0x75, 0x07, 0x8B, 0x05, 0x86, 0xE4,
    0xCE, 0x05, 0xC3, 0x83, 0xF9, 0x01, 0x75, 0x07
};
constexpr std::array<uint8_t, 8> kSigGetActiveDirector = {
    0x48, 0x8B, 0x05, 0x21, 0x73, 0x7D, 0x04, 0xC3
};
constexpr std::array<uint8_t, 8> kSigGetGameplayDirector = {
    0x48, 0x8B, 0x05, 0xD1, 0xB0, 0x98, 0x04, 0xC3
};
constexpr std::array<uint8_t, 5> kSigGetCameraGlobalFlags = {
    0xE9, 0x0B, 0x00, 0x00, 0x00
};
constexpr std::array<uint8_t, 16> kSigGetCameraGlobalFlagsBody = {
    0xC4, 0xE2, 0x79, 0x78, 0x05, 0x4E, 0xF3, 0x29,
    0x01, 0x8B, 0x15, 0x99, 0xA1, 0xCC, 0x05, 0x48
};
constexpr std::array<uint8_t, 12> kSigGetActiveControl = {
    0x8B, 0x05, 0x2A, 0xA4, 0xB1, 0x09, 0x3B, 0x05, 0x70, 0x58, 0x44, 0x0A
};
constexpr std::array<uint8_t, 12> kSigControlGetEntry = {
    0x56, 0x48, 0x83, 0xEC, 0x20, 0x44, 0x89, 0xC8, 0x44, 0x0F, 0xB6, 0x4C
};
constexpr std::array<uint8_t, 12> kSigControlGetInput = {
    0x48, 0x85, 0xC9, 0x74, 0x0D, 0xF6, 0x81, 0x58, 0x01, 0x00, 0x00, 0x02
};
constexpr std::array<uint8_t, 12> kSigControlReadAxis = {
    0x56, 0x57, 0x48, 0x83, 0xEC, 0x28, 0x48, 0x89, 0xCF, 0x44, 0x89, 0xC6
};
constexpr std::array<uint8_t, 16> kSigResolveVehicle = {
    0x56, 0x48, 0x83, 0xEC, 0x20, 0xE8, 0x76, 0x22,
    0x70, 0xFF, 0x48, 0x85, 0xC0, 0x74, 0x1E, 0x48
};
constexpr std::array<uint8_t, 16> kSigGetVehicleControl = {
    0x89, 0xC8, 0x25, 0x00, 0x00, 0x3E, 0x00, 0x3D,
    0x00, 0x00, 0x04, 0x00, 0x75, 0x3A, 0x81, 0xE1
};
constexpr std::array<uint8_t, 16> kSigGetVehicleThrottle = {
    0x48, 0x83, 0xEC, 0x28, 0x48, 0x8D, 0x54, 0x24,
    0x20, 0x49, 0xB8, 0x00, 0x00, 0x00, 0x00, 0xDC
};

// Verified 1.0.2.1 native hashes (profiles/natives.1.0.2.1.json & thunk-verified ABIs).
constexpr uint64_t kNatIsLoadingScreenActive    = 0x6F9A64F38E2B40A7ull; // ()->b   DLC::GET_IS_LOADING_SCREEN_ACTIVE
constexpr uint64_t kNatIsCutscenePlaying        = 0x5729033625EDA6F2ull; // ()->b   ANIMSCENE::_IS_CUTSCENE_PLAYING
constexpr uint64_t kNatIsPlayerSwitchInProgress = 0xAD6886E212DF34E0ull; // ()->b   STREAMING::IS_PLAYER_SWITCH_IN_PROGRESS
constexpr uint64_t kNatGetPlayerIndex           = 0x26A8372BB81C7A4Full; // ()->i32 PLAYER::GET_PLAYER_INDEX
constexpr uint64_t kNatIsPlayerPlaying          = 0x93551A734004CA67ull; // (i32)->b PLAYER::IS_PLAYER_PLAYING
constexpr uint64_t kNatPlayerPedId              = 0x6471F11FF69D8A77ull; // ()->h   PLAYER::PLAYER_PED_ID
constexpr uint64_t kNatDoesEntityExist          = 0xD1F0E9882BD42914ull; // (h)->b  ENTITY::DOES_ENTITY_EXIST
constexpr uint64_t kNatIsEntityDead             = 0x18AFB44582A4E077ull; // (h)->b  ENTITY::IS_ENTITY_DEAD
constexpr uint64_t kNatGetVehiclePedIsUsing     = 0xE5D157829F6B52FEull; // (h,b)->h PED::GET_VEHICLE_PED_IS_USING
constexpr uint64_t kNatGetPedInVehicleSeat      = 0x8F49AC9944BF22DDull; // (h,i32)->h VEHICLE::GET_PED_IN_VEHICLE_SEAT
constexpr uint64_t kNatIsGameplayCamRendering   = 0xB7CB1BED799F158Eull; // ()->b   CAMERA::IS_GAMEPLAY_CAM_RENDERING
// Note: CAMERA::_IS_VEHICLE_CAM_RENDERING (0x7989721DEFD1FBB7) returns false during standard
// third-person vehicle follow driving in 1.0.2.1; vehicle eligibility is already proven by
// driver == ped (seat -1) + IS_GAMEPLAY_CAM_RENDERING + camera-thread director/profile checks.
constexpr uint64_t kNatIsFullFirstPersonMode    = 0x6BA55EF6A2A154F5ull; // ()->b   CAMERA::_IS_IN_FULL_FIRST_PERSON_MODE
constexpr uint64_t kNatIsFirstPersonCamActive   = 0xE391F2AC5DB3E2CBull; // (b,b,b)->b CAMERA::IS_FIRST_PERSON_CAMERA_ACTIVE
constexpr uint64_t kNatIsAimCamActive           = 0x46F61F889670BA90ull; // ()->b   CAMERA::IS_AIM_CAM_ACTIVE
constexpr uint64_t kNatIsCamLookingBehind       = 0x02FB2A5D701F2DB0ull; // ()->b   CAMERA::IS_GAMEPLAY_CAM_LOOKING_BEHIND
constexpr uint64_t kNatIsCinematicCamRendering  = 0xCE552407408387F8ull; // ()->b   CAMERA::IS_CINEMATIC_CAM_RENDERING
constexpr uint64_t kNatIsGameplayHintActive     = 0xFDDC69CD2E8ECC64ull; // ()->b   CAMERA::IS_GAMEPLAY_HINT_ACTIVE
constexpr uint64_t kNatIsPedDoingDriveby        = 0xE4070D404D3F7933ull; // (h)->b  PED::IS_PED_DOING_DRIVEBY
constexpr uint64_t kNatIsPlayerFreeAiming       = 0xB41E31626C906982ull; // (i32)->b PLAYER::IS_PLAYER_FREE_AIMING
constexpr uint64_t kNatGetEntitySpeedVector     = 0x95BE623A0D24F67Eull; // (h,b)->v3 ENTITY::GET_ENTITY_SPEED_VECTOR
constexpr uint64_t kNatGetEntityRotVelocity     = 0x9749C5EA51F1FB46ull; // (h)->v3   ENTITY::GET_ENTITY_ROTATION_VELOCITY
constexpr uint64_t kNatGetVehicleSteeringAngle  = 0x44C7D18B3358FD04ull; // (h)->f32  VEHICLE::_GET_VEHICLE_STEERING_ANGLE
constexpr uint64_t kNatGetEntityModel           = 0x6DEF2C9A2589560Cull; // (h)->u64 ENTITY::GET_ENTITY_MODEL
constexpr uint64_t kNatIsModelCar               = 0x53852E42645E00E9ull; // (u64)->b VEHICLE::IS_THIS_MODEL_A_CAR
constexpr uint64_t kNatIsModelQuadbike          = 0xEAFCEB0E8164EABFull; // (u64)->b VEHICLE::IS_THIS_MODEL_A_QUADBIKE
constexpr uint64_t kNatIsModelBike              = 0xDEDA33888CCE42E0ull; // (u64)->b VEHICLE::IS_THIS_MODEL_A_BIKE
constexpr uint64_t kNatIsModelBicycle           = 0xD7CA5AE9D45F5198ull; // (u64)->b VEHICLE::IS_THIS_MODEL_A_BICYCLE
constexpr uint64_t kNatIsModelBoat              = 0xA48BC4EA86630383ull; // (u64)->b VEHICLE::IS_THIS_MODEL_A_BOAT
constexpr uint64_t kNatIsModelJetski            = 0xB9874E62FB539C94ull; // (u64)->b VEHICLE::_IS_THIS_MODEL_A_JETSKI

using UpdateSuppressionFn    = void(__fastcall*)(void* helper);
using UpdateOrientationFn    = void(__fastcall*)(void* helper);
using IsManualLookFn         = uint8_t(__fastcall*)(void* input_ctx, const void* meta);
using GetTimeMsFn            = uint32_t(__fastcall*)(int32_t clock_id);
using GetActiveDirectorFn    = void*(__fastcall*)();
using GetGameplayDirectorFn  = void*(__fastcall*)();
using GetCameraGlobalFlagsFn = void*(__fastcall*)();
using GetActiveControlFn     = void*(__fastcall*)();
using ControlGetEntryFn      = void(__fastcall*)(void* tbl, uint8_t mode, void** out_entry, uint32_t id, uint8_t extra);
using ControlGetInputFn      = void*(__fastcall*)(void* entry);
using ControlReadAxisFn      = float(__fastcall*)(void* input, int32_t idx, uint32_t flags);
using ResolveVehicleFn       = void*(__fastcall*)(const vise::NativeHandle* h);
using GetVehicleControlFn    = void*(__fastcall*)(uint32_t veh_pool_id);
using GetVehicleThrottleFn   = float(__fastcall*)(void* veh_ctrl);

vise::Host    g_host{};
vise_handle_t g_hook_update_suppression{};
vise_handle_t g_hook_update_orientation{};
vise_handle_t g_tick_handle{};

// Atomic hook/helper pointers + raw register_hook output slots so trampoline pointers
// stay valid from hook installation until all in-flight hook calls quiesce on shutdown.
alignas(alignof(void*)) UpdateSuppressionFn g_orig_update_suppression_raw = nullptr;
alignas(alignof(void*)) UpdateOrientationFn g_orig_update_orientation_raw = nullptr;

std::atomic<UpdateSuppressionFn>    g_orig_update_suppression{nullptr};
std::atomic<UpdateOrientationFn>    g_orig_update_orientation{nullptr};
std::atomic<IsManualLookFn>         g_is_manual_look{nullptr};
std::atomic<GetTimeMsFn>            g_get_time_ms{nullptr};
std::atomic<GetActiveDirectorFn>    g_get_active_director{nullptr};
std::atomic<GetGameplayDirectorFn>  g_get_gameplay_director{nullptr};
std::atomic<GetCameraGlobalFlagsFn> g_get_cam_global_flags{nullptr};
std::atomic<GetActiveControlFn>     g_get_active_control{nullptr};
std::atomic<ControlGetEntryFn>      g_control_get_entry{nullptr};
std::atomic<ControlGetInputFn>      g_control_get_input{nullptr};
std::atomic<ControlReadAxisFn>      g_control_read_axis{nullptr};
std::atomic<ResolveVehicleFn>       g_resolve_vehicle{nullptr};
std::atomic<GetVehicleControlFn>    g_get_vehicle_control{nullptr};
std::atomic<GetVehicleThrottleFn>   g_get_vehicle_throttle{nullptr};

std::atomic<uint32_t> g_active_hook_calls{0u};
std::atomic<uint32_t> g_active_tick_calls{0u};
std::atomic<bool>     g_shutting_down{false};

struct ScopedHookCall {
    ScopedHookCall() noexcept { g_active_hook_calls.fetch_add(1u, std::memory_order_acq_rel); }
    ~ScopedHookCall() noexcept { g_active_hook_calls.fetch_sub(1u, std::memory_order_acq_rel); }
    ScopedHookCall(const ScopedHookCall&) = delete;
    ScopedHookCall& operator=(const ScopedHookCall&) = delete;
};

struct ScopedTickCall {
    ScopedTickCall() noexcept { g_active_tick_calls.fetch_add(1u, std::memory_order_acq_rel); }
    ~ScopedTickCall() noexcept { g_active_tick_calls.fetch_sub(1u, std::memory_order_acq_rel); }
    ScopedTickCall(const ScopedTickCall&) = delete;
    ScopedTickCall& operator=(const ScopedTickCall&) = delete;
};

UpdateSuppressionFn load_orig_update_suppression() noexcept
{
    if (auto fn = g_orig_update_suppression.load(std::memory_order_acquire)) {
        return fn;
    }
    return std::atomic_ref<UpdateSuppressionFn>(g_orig_update_suppression_raw).load(std::memory_order_acquire);
}

UpdateOrientationFn load_orig_update_orientation() noexcept
{
    if (auto fn = g_orig_update_orientation.load(std::memory_order_acquire)) {
        return fn;
    }
    return std::atomic_ref<UpdateOrientationFn>(g_orig_update_orientation_raw).load(std::memory_order_acquire);
}

uint64_t g_image_base = 0;
uint64_t g_image_size = 0;
int64_t  g_qpc_freq   = 0;

struct Config {
    std::atomic<bool>  enabled{true};
    std::atomic<int>   toggle_vk{0};                    // NONE by default (collision-free)
    std::atomic<float> follow_speed_mult{2.40f};        // Natural-frequency multiplier (stiffness scales by mult^2)
    std::atomic<float> min_heading_spring_k{24.0f};     // Low-speed heading spring stiffness floor (rad^2/s^2)
    std::atomic<float> max_heading_spring_k{120.0f};    // Upper stiffness safety ceiling (rad^2/s^2)
    std::atomic<float> min_damping_ratio{1.00f};        // >=1.0 critically damped (zero overshoot/wobble)
    std::atomic<float> low_speed_strength_floor{1.00f}; // Floor on global auto-center strength at low cornering speeds
    std::atomic<float> low_speed_rate_floor{1.00f};     // Floor on yaw rate target (clamped so total blend <= 1.0)
    std::atomic<float> min_heading_rate_k{25.0f};       // Stiffness floor for yaw-rate smoothing spring (+0x48)
    std::atomic<float> min_forward_speed_mps{0.50f};         // Coasting forward speed where light boost begins (~1.8 km/h)
    std::atomic<float> full_follow_speed_mps{2.50f};         // Coasting forward speed where coasting boost reaches CoastBoostScale
    std::atomic<float> launch_min_forward_speed_mps{0.15f};  // Gas-pedal launch speed where full boost begins (~0.5 km/h)
    std::atomic<float> launch_full_forward_speed_mps{0.80f}; // Gas-pedal launch speed where boost reaches 100% (~2.9 km/h)
    std::atomic<float> coast_boost_scale{0.32f};             // Relaxed off-gas coasting auto-center scale (gas = 1.00)
    std::atomic<float> throttle_attack_tau_sec{0.06f};       // Fast smooth kick-in when pressing gas
    std::atomic<float> throttle_release_tau_sec{0.45f};      // Gradual ease-off when lifting off gas
    std::atomic<float> post_look_hold_sec{1.40f};            // Natural hold delay after releasing manual look (straight/coasting)
    std::atomic<float> active_turn_post_look_hold_sec{0.60f};// Shortened hold ONLY when actively steering/turning AND pressing gas
    std::atomic<float> post_look_ramp_sec{0.35f};            // Smooth ramp-in time AFTER post-look hold expires
    std::atomic<float> manual_look_delay_scale{0.55f};       // Scales profile future hold delay when [top+0x20] > 0
    std::atomic<float> min_manual_look_delay_sec{0.60f};
    std::atomic<float> max_manual_look_delay_sec{1.40f};
    std::atomic<float> manual_look_deadzone{0.08f};          // Tight radial deadzone filtering right-stick drift (enter manual look)
    std::atomic<float> manual_look_release_deadzone{0.04f};  // Hysteresis release deadzone (exit manual look smoothly)
    std::atomic<float> steer_wake_threshold_rad{0.14f};      // Real wheel steering angle (~8 deg) for active-turn detection
    std::atomic<float> yaw_rate_wake_threshold_rps{0.22f};   // Real vehicle yaw rate (~12.6 deg/s) for active-turn detection
    std::atomic<float> pitch_follow_mult{1.00f};             // 1.0 = keep vertical pitch 100% vanilla
    std::atomic<int>   reverse_cooldown_ms{450};             // Cooldown after reversing before re-enabling
    std::atomic<bool>  apply_to_bikes{true};                 // Apply to motorcycles & bicycles
    std::atomic<bool>  apply_to_boats{false};                // Off by default (boats/jetskis have wide turn radius)
    std::atomic<bool>  debug_log{false};
};

Config g_cfg{};

// Tear-free atomic packed snapshot of {fwd_cm_s, effective_boost, smooth_gas, flags}
// published by on_script_tick and consumed by camera hooks (single 64-bit atomic load/store).
constexpr uint16_t kSnapFlagActiveGasTurn = 0x0001u;
constexpr uint16_t kSnapFlagPressingGas   = 0x0002u;
constexpr uint16_t kSnapFlagTurningNow    = 0x0004u;

struct DriveStateSnapshot {
    float forward_speed_mps = 0.0f;
    float effective_boost   = 0.0f;
    float smooth_gas        = 0.0f;
    bool  active_gas_turn   = false;
    bool  pressing_gas      = false;
    bool  turning_now       = false;
};

uint64_t pack_drive_state(float fwd_mps, float effective_boost, float smooth_gas, uint16_t flags) noexcept
{
    const uint16_t spd_cm = static_cast<uint16_t>(
        std::clamp(std::lround(std::clamp(fwd_mps, 0.0f, 655.0f) * 100.0f), 0l, 65535l));
    const uint16_t eb_u16 = static_cast<uint16_t>(
        std::clamp(std::lround(std::clamp(effective_boost, 0.0f, 1.0f) * 65535.0f), 0l, 65535l));
    const uint16_t sg_u16 = static_cast<uint16_t>(
        std::clamp(std::lround(std::clamp(smooth_gas, 0.0f, 1.0f) * 65535.0f), 0l, 65535l));
    return static_cast<uint64_t>(spd_cm) |
           (static_cast<uint64_t>(eb_u16) << 16u) |
           (static_cast<uint64_t>(sg_u16) << 32u) |
           (static_cast<uint64_t>(flags)  << 48u);
}

DriveStateSnapshot unpack_drive_state(uint64_t packed) noexcept
{
    DriveStateSnapshot snap{};
    snap.forward_speed_mps = static_cast<float>(packed & 0xFFFFull) * 0.01f;
    snap.effective_boost   = static_cast<float>((packed >> 16u) & 0xFFFFull) / 65535.0f;
    snap.smooth_gas        = static_cast<float>((packed >> 32u) & 0xFFFFull) / 65535.0f;
    const uint16_t flags   = static_cast<uint16_t>((packed >> 48u) & 0xFFFFull);
    snap.active_gas_turn   = (flags & kSnapFlagActiveGasTurn) != 0u;
    snap.pressing_gas      = (flags & kSnapFlagPressingGas)   != 0u;
    snap.turning_now       = (flags & kSnapFlagTurningNow)    != 0u;
    return snap;
}

std::atomic<uint64_t> g_packed_drive_state{0ull};
std::atomic<bool>     g_drive_eligible{false};
std::atomic<uint64_t> g_state_epoch{1u};

// Script-thread-only state (cached vehicle model check, reverse hysteresis, throttle smoothing, hotkey).
vise::NativeHandle g_cached_veh{};
bool               g_cached_veh_allowed = false;
uint64_t           g_reverse_until_ms   = 0u;
uint64_t           g_last_key_poll_ms   = 0u;
bool               g_toggle_was_down    = false;
float              g_smooth_gas         = 0.0f;
uint64_t           g_last_tick_ms       = 0u;
uint64_t           g_last_load_poll_ms  = 0u;
bool               g_was_loading        = false;
bool               g_loading_reset_done = false;
uint64_t           g_loading_settle_until_ms = 0u;

// Camera-thread-only state (meta+0x42 dt tracker, hysteresis manual-look state, post-look hold timer;
// all guarded by g_state_epoch so vehicle exit / reverse / Photo Mode / pause resets cleanly).
uint64_t g_last_cam_epoch       = 0u;
void*    g_last_helper_ptr      = nullptr;
int64_t  g_last_qpc_tick        = 0;
uint64_t g_last_sup_epoch       = 0u;
void*    g_last_sup_helper      = nullptr;
bool     g_in_manual_look       = false;
bool     g_has_recent_look      = false;
bool     g_look_ramp_started    = false;
uint32_t g_last_genuine_look_ms = 0u;
uint32_t g_look_ramp_start_ms   = 0u;

// Telemetry counters.
std::atomic<uint64_t> g_boosted_frames{0u};
std::atomic<uint64_t> g_linear_dt_frames{0u};
std::atomic<uint64_t> g_supp_ramps{0u};
std::atomic<uint64_t> g_post_look_holds{0u};
std::atomic<uint64_t> g_cooldown_clamps{0u};
std::atomic<uint64_t> g_manual_look_skips{0u};
std::atomic<uint64_t> g_drift_skips{0u};
std::atomic<uint64_t> g_active_gas_turn_wakes{0u};

// Diagnostic gate-skip telemetry (read only when DebugLog=1).
std::atomic<uint64_t> g_diag_sup_calls{0u};
std::atomic<uint64_t> g_diag_ori_calls{0u};
std::atomic<uint64_t> g_diag_ori_not_elig{0u};
std::atomic<uint64_t> g_diag_ori_not_dir{0u};
std::atomic<uint64_t> g_diag_ori_orbit_lock{0u};
std::atomic<uint64_t> g_diag_ori_prof_fail{0u};
std::atomic<uint64_t> g_diag_ori_supp_high{0u};
std::atomic<uint64_t> g_diag_ori_manual{0u};
std::atomic<uint64_t> g_diag_ori_ptr_fail{0u};
std::atomic<uint64_t> g_diag_ori_write_fail{0u};
std::atomic<float>    g_diag_last_supp{-1.0f};
std::atomic<float>    g_diag_last_hscale{-1.0f};
std::atomic<uint32_t> g_diag_last_prof_cnt{0u};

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
    if (mirror_to_host && !g_shutting_down.load(std::memory_order_acquire) && g_host.get()) {
        g_host.log(level, body);
    }
}

// ---- INI parsing ------------------------------------------------------------------------------

std::string trim(std::string_view sv)
{
    size_t a = 0;
    size_t b = sv.size();
    while (a < b && std::isspace(static_cast<unsigned char>(sv[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(sv[b - 1]))) --b;
    return std::string(sv.substr(a, b - a));
}

std::string to_upper(std::string s)
{
    for (char& ch : s) {
        ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
    }
    return s;
}

bool parse_bool(std::string_view val, bool fallback)
{
    const std::string u = to_upper(trim(val));
    if (u == "1" || u == "TRUE" || u == "YES" || u == "ON")  return true;
    if (u == "0" || u == "FALSE" || u == "NO" || u == "OFF") return false;
    return fallback;
}

float parse_float_clamped(std::string_view val, float fallback, float lo, float hi)
{
    const std::string s = trim(val);
    if (s.empty()) return fallback;
    char* end = nullptr;
    const float parsed = std::strtof(s.c_str(), &end);
    if (end == s.c_str() || !std::isfinite(parsed)) return fallback;
    return std::clamp(parsed, lo, hi);
}

int parse_int_clamped(std::string_view val, int fallback, int lo, int hi)
{
    const std::string s = trim(val);
    if (s.empty()) return fallback;
    char* end = nullptr;
    const long parsed = std::strtol(s.c_str(), &end, 10);
    if (end == s.c_str()) return fallback;
    return static_cast<int>(std::clamp<long>(parsed, lo, hi));
}

int parse_vk(std::string_view val, int fallback)
{
    const std::string u = to_upper(trim(val));
    if (u.empty()) return fallback;
    if (u == "NONE" || u == "OFF" || u == "0" || u == "DISABLED") return 0;
    if (u == "NUMLOCK" || u == "VK_NUMLOCK")       return VK_NUMLOCK;
    if (u == "PAUSE" || u == "VK_PAUSE")           return VK_PAUSE;
    if (u == "SCROLLLOCK" || u == "VK_SCROLL")     return VK_SCROLL;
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

void load_config(const std::wstring& path)
{
    FILE* f = _wfsopen(path.c_str(), L"r", _SH_DENYNO);
    if (!f) {
        log_line(VISE_LOG_INFO, true,
                 "no AggressiveDriveCam.ini found; using defaults (enabled=1 speed_mult=%.2fx min_k=%.1f full_mps=%.1f toggle_vk=0x%02X)",
                 g_cfg.follow_speed_mult.load(),
                 g_cfg.min_heading_spring_k.load(),
                 g_cfg.full_follow_speed_mps.load(),
                 g_cfg.toggle_vk.load());
        return;
    }

    char line_buf[512] = {};
    while (std::fgets(line_buf, sizeof(line_buf), f)) {
        std::string_view line(line_buf);
        const size_t comment = line.find_first_of(";#");
        if (comment != std::string_view::npos) line = line.substr(0, comment);
        const std::string t = trim(line);
        if (t.empty() || t.front() == '[') continue;
        const size_t eq = t.find('=');
        if (eq == std::string::npos) continue;

        const std::string key = to_upper(trim(std::string_view(t).substr(0, eq)));
        const std::string val = trim(std::string_view(t).substr(eq + 1));

        if (key == "ENABLED") {
            g_cfg.enabled.store(parse_bool(val, true), std::memory_order_relaxed);
        } else if (key == "TOGGLEKEY") {
            g_cfg.toggle_vk.store(parse_vk(val, 0), std::memory_order_relaxed);
        } else if (key == "FOLLOWSPEEDMULTIPLIER") {
            g_cfg.follow_speed_mult.store(
                parse_float_clamped(val, 2.40f, kMinFollowSpeedMult, kMaxFollowSpeedMult),
                std::memory_order_relaxed);
        } else if (key == "MINHEADINGSPRINGK") {
            g_cfg.min_heading_spring_k.store(
                parse_float_clamped(val, 24.0f, kMinHeadingSpringKBound, kMaxHeadingSpringKBound),
                std::memory_order_relaxed);
        } else if (key == "MAXHEADINGSPRINGK") {
            g_cfg.max_heading_spring_k.store(
                parse_float_clamped(val, 120.0f, 10.0f, kMaxHeadingSpringKBound),
                std::memory_order_relaxed);
        } else if (key == "MINDAMPINGRATIO") {
            g_cfg.min_damping_ratio.store(
                parse_float_clamped(val, 1.00f, kMinDampingRatioBound, kMaxDampingRatioBound),
                std::memory_order_relaxed);
        } else if (key == "LOWSPEEDSTRENGTHFLOOR") {
            g_cfg.low_speed_strength_floor.store(
                parse_float_clamped(val, 1.00f, kMinStrengthFloorBound, kMaxStrengthFloorBound),
                std::memory_order_relaxed);
        } else if (key == "LOWSPEEDHEADINGRATEFLOOR") {
            g_cfg.low_speed_rate_floor.store(
                parse_float_clamped(val, 1.00f, kMinStrengthFloorBound, kMaxStrengthFloorBound),
                std::memory_order_relaxed);
        } else if (key == "MINHEADINGRATESPRINGK") {
            g_cfg.min_heading_rate_k.store(
                parse_float_clamped(val, 25.0f, 0.0f, 120.0f),
                std::memory_order_relaxed);
        } else if (key == "MINFORWARDSPEEDMPS") {
            g_cfg.min_forward_speed_mps.store(
                parse_float_clamped(val, 0.50f, kMinForwardSpeedBound, kMaxForwardSpeedBound),
                std::memory_order_relaxed);
        } else if (key == "FULLFOLLOWSPEEDMPS") {
            g_cfg.full_follow_speed_mps.store(
                parse_float_clamped(val, 2.50f, kMinFullSpeedBound, kMaxFullSpeedBound),
                std::memory_order_relaxed);
        } else if (key == "LAUNCHMINFORWARDSPEEDMPS") {
            g_cfg.launch_min_forward_speed_mps.store(
                parse_float_clamped(val, 0.15f, kMinLaunchSpeedBound, kMaxLaunchSpeedBound),
                std::memory_order_relaxed);
        } else if (key == "LAUNCHFULLFORWARDSPEEDMPS") {
            g_cfg.launch_full_forward_speed_mps.store(
                parse_float_clamped(val, 0.80f, 0.20f, kMaxLaunchSpeedBound),
                std::memory_order_relaxed);
        } else if (key == "COASTBOOSTSCALE") {
            g_cfg.coast_boost_scale.store(
                parse_float_clamped(val, 0.32f, kMinCoastBoostScale, kMaxCoastBoostScale),
                std::memory_order_relaxed);
        } else if (key == "THROTTLEATTACKTAUSEC") {
            g_cfg.throttle_attack_tau_sec.store(
                parse_float_clamped(val, 0.06f, kMinThrottleAttackTau, kMaxThrottleAttackTau),
                std::memory_order_relaxed);
        } else if (key == "THROTTLERELEASETAUSEC") {
            g_cfg.throttle_release_tau_sec.store(
                parse_float_clamped(val, 0.45f, kMinThrottleReleaseTau, kMaxThrottleReleaseTau),
                std::memory_order_relaxed);
        } else if (key == "POSTLOOKHOLDSEC") {
            g_cfg.post_look_hold_sec.store(
                parse_float_clamped(val, 1.40f, kMinManualDelaySecBound, kMaxManualDelaySecBound),
                std::memory_order_relaxed);
        } else if (key == "ACTIVETURNPOSTLOOKHOLDSEC") {
            g_cfg.active_turn_post_look_hold_sec.store(
                parse_float_clamped(val, 0.60f, kMinManualDelaySecBound, kMaxManualDelaySecBound),
                std::memory_order_relaxed);
        } else if (key == "POSTLOOKRAMPSEC") {
            g_cfg.post_look_ramp_sec.store(
                parse_float_clamped(val, 0.35f, kMinPostLookRampSec, kMaxPostLookRampSec),
                std::memory_order_relaxed);
        } else if (key == "MANUALLOOKDELAYSCALE") {
            g_cfg.manual_look_delay_scale.store(
                parse_float_clamped(val, 0.55f, kMinManualDelayScale, kMaxManualDelayScale),
                std::memory_order_relaxed);
        } else if (key == "MINMANUALLOOKDELAYSEC") {
            g_cfg.min_manual_look_delay_sec.store(
                parse_float_clamped(val, 0.60f, kMinManualDelaySecBound, kMaxManualDelaySecBound),
                std::memory_order_relaxed);
        } else if (key == "MAXMANUALLOOKDELAYSEC") {
            g_cfg.max_manual_look_delay_sec.store(
                parse_float_clamped(val, 1.40f, kMinManualDelaySecBound, kMaxManualDelaySecBound),
                std::memory_order_relaxed);
        } else if (key == "MANUALLOOKDEADZONE") {
            g_cfg.manual_look_deadzone.store(
                parse_float_clamped(val, 0.08f, kMinManualDeadzoneBound, kMaxManualDeadzoneBound),
                std::memory_order_relaxed);
        } else if (key == "MANUALLOOKRELEASEDEADZONE") {
            g_cfg.manual_look_release_deadzone.store(
                parse_float_clamped(val, 0.04f, kMinManualDeadzoneBound, kMaxManualDeadzoneBound),
                std::memory_order_relaxed);
        } else if (key == "STEERWAKETHRESHOLDRAD") {
            g_cfg.steer_wake_threshold_rad.store(
                parse_float_clamped(val, 0.14f, kMinSteerWakeRadBound, kMaxSteerWakeRadBound),
                std::memory_order_relaxed);
        } else if (key == "YAWRATEWAKETHRESHOLDRPS") {
            g_cfg.yaw_rate_wake_threshold_rps.store(
                parse_float_clamped(val, 0.22f, kMinYawRateWakeBound, kMaxYawRateWakeBound),
                std::memory_order_relaxed);
        } else if (key == "PITCHFOLLOWMULTIPLIER") {
            g_cfg.pitch_follow_mult.store(
                parse_float_clamped(val, 1.00f, kMinPitchMultBound, kMaxPitchMultBound),
                std::memory_order_relaxed);
        } else if (key == "REVERSECOOLDOWNMS") {
            g_cfg.reverse_cooldown_ms.store(
                parse_int_clamped(val, 450, 0, 3000),
                std::memory_order_relaxed);
        } else if (key == "APPLYTOBIKES") {
            g_cfg.apply_to_bikes.store(parse_bool(val, true), std::memory_order_relaxed);
        } else if (key == "APPLYTOBOATS") {
            g_cfg.apply_to_boats.store(parse_bool(val, false), std::memory_order_relaxed);
        } else if (key == "DEBUGLOG") {
            g_cfg.debug_log.store(parse_bool(val, false), std::memory_order_relaxed);
        }
    }
    std::fclose(f);

    // Ensure coupled ranges remain ordered even with unusual user INI edits.
    const float min_k = g_cfg.min_heading_spring_k.load(std::memory_order_relaxed);
    const float max_k = g_cfg.max_heading_spring_k.load(std::memory_order_relaxed);
    if (max_k < min_k) {
        g_cfg.max_heading_spring_k.store(min_k, std::memory_order_relaxed);
    }
    const float min_spd = g_cfg.min_forward_speed_mps.load(std::memory_order_relaxed);
    const float full_spd = g_cfg.full_follow_speed_mps.load(std::memory_order_relaxed);
    if (full_spd < min_spd + 0.50f) {
        g_cfg.full_follow_speed_mps.store(min_spd + 0.50f, std::memory_order_relaxed);
    }
    const float min_del = g_cfg.min_manual_look_delay_sec.load(std::memory_order_relaxed);
    const float max_del = g_cfg.max_manual_look_delay_sec.load(std::memory_order_relaxed);
    if (max_del < min_del) {
        g_cfg.max_manual_look_delay_sec.store(min_del, std::memory_order_relaxed);
    }
    const float lmin = g_cfg.launch_min_forward_speed_mps.load(std::memory_order_relaxed);
    const float lfull = g_cfg.launch_full_forward_speed_mps.load(std::memory_order_relaxed);
    if (lfull < lmin + 0.15f) {
        g_cfg.launch_full_forward_speed_mps.store(lmin + 0.15f, std::memory_order_relaxed);
    }
    const float hold_s = g_cfg.post_look_hold_sec.load(std::memory_order_relaxed);
    const float turn_hold_s = g_cfg.active_turn_post_look_hold_sec.load(std::memory_order_relaxed);
    if (turn_hold_s > hold_s) {
        g_cfg.active_turn_post_look_hold_sec.store(hold_s, std::memory_order_relaxed);
    }
    const float dz = g_cfg.manual_look_deadzone.load(std::memory_order_relaxed);
    const float rel_dz = g_cfg.manual_look_release_deadzone.load(std::memory_order_relaxed);
    if (rel_dz > dz) {
        g_cfg.manual_look_release_deadzone.store(dz, std::memory_order_relaxed);
    }

    log_line(VISE_LOG_INFO, true,
             "config loaded: enabled=%d speed_mult=%.2fx spring_k=[%.1f..%.1f] damp>=%.2f coast=%.2f launch=[%.2f..%.2f]m/s spd=[%.2f..%.2f]m/s tau=[%.2f/%.2f]s hold=%.2fs(turn=%.2fs) ramp=%.2fs dz=%.2f(rel=%.2f) steer>=%.2frad yaw>=%.2frps bikes=%d boats=%d toggle_vk=0x%02X debug=%d",
             g_cfg.enabled.load() ? 1 : 0,
             g_cfg.follow_speed_mult.load(),
             g_cfg.min_heading_spring_k.load(),
             g_cfg.max_heading_spring_k.load(),
             g_cfg.min_damping_ratio.load(),
             g_cfg.coast_boost_scale.load(),
             g_cfg.launch_min_forward_speed_mps.load(),
             g_cfg.launch_full_forward_speed_mps.load(),
             g_cfg.min_forward_speed_mps.load(),
             g_cfg.full_follow_speed_mps.load(),
             g_cfg.throttle_attack_tau_sec.load(),
             g_cfg.throttle_release_tau_sec.load(),
             g_cfg.post_look_hold_sec.load(),
             g_cfg.active_turn_post_look_hold_sec.load(),
             g_cfg.post_look_ramp_sec.load(),
             g_cfg.manual_look_deadzone.load(),
             g_cfg.manual_look_release_deadzone.load(),
             g_cfg.steer_wake_threshold_rad.load(),
             g_cfg.yaw_rate_wake_threshold_rps.load(),
             g_cfg.apply_to_bikes.load() ? 1 : 0,
             g_cfg.apply_to_boats.load() ? 1 : 0,
             g_cfg.toggle_vk.load(),
             g_cfg.debug_log.load() ? 1 : 0);
}

// ---- Memory, signature & math helpers ---------------------------------------------------------

bool is_readable_range(uint64_t addr, size_t len)
{
    if (addr < 0x10000ull || len == 0) return false;
    uint64_t cur = addr;
    const uint64_t end = addr + len;
    if (end < cur) return false;
    while (cur < end) {
        MEMORY_BASIC_INFORMATION mbi{};
        if (VirtualQuery(reinterpret_cast<LPCVOID>(cur), &mbi, sizeof(mbi)) != sizeof(mbi)) return false;
        if (mbi.State != MEM_COMMIT) return false;
        const DWORD prot = mbi.Protect;
        if ((prot & (PAGE_GUARD | PAGE_NOACCESS)) != 0) return false;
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

// Zero-syscall runtime SEH safe memory helpers (<10 ns, zero C++ unwind objects).
// VirtualQuery under VODKA's sparse VAD tree costs ~3-4 ms per call and is strictly init-only.
// Replaces legacy probe_readable_seh / probe_writable_seh (avoiding non-atomic RMW) and
// ValidatedRangeCache (is_readable_cached / is_writable_cached) with direct per-access SEH reads/writes.
inline bool is_canonical_user_addr(uint64_t addr, size_t len) noexcept
{
    if (addr < 0x10000ull || len == 0u || addr > 0x00007FFFFFFF0000ull) return false;
    const uint64_t end = addr + len;
    return end >= addr && end <= 0x00007FFFFFFF0000ull;
}

template <typename T>
bool safe_read_pod(uint64_t addr, T& out) noexcept
{
    static_assert(std::is_trivially_copyable_v<T>);
    if (!is_canonical_user_addr(addr, sizeof(T))) return false;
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
    if (!is_canonical_user_addr(addr, sizeof(T))) return false;
    __try {
        std::memcpy(reinterpret_cast<void*>(addr), &val, sizeof(T));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool is_game_foreground()
{
    const HWND fg = GetForegroundWindow();
    if (!fg) return false;
    DWORD pid = 0;
    GetWindowThreadProcessId(fg, &pid);
    return pid == GetCurrentProcessId();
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
    const auto* actual = reinterpret_cast<const uint8_t*>(addr);
    if (std::memcmp(actual, expected.data(), N) != 0) {
        log_line(VISE_LOG_WARN, true, "signature mismatch at %s (0x%llX) — staying inert", label, rva);
        return false;
    }
    return true;
}

float wrap_angle_rad(float rad)
{
    if (!std::isfinite(rad)) return 0.0f;
    while (rad > kPi)  rad -= kTwoPi;
    while (rad < -kPi) rad += kTwoPi;
    return rad;
}

float smoothstep01(float edge0, float edge1, float x)
{
    if (edge1 <= edge0) return (x >= edge1) ? 1.0f : 0.0f;
    const float t = std::clamp((x - edge0) / (edge1 - edge0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

// ---- Native invocation helpers (script thread only) -------------------------------------------

bool invoke_bool_0(uint64_t hash, bool fallback)
{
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

bool invoke_bool_handle(uint64_t hash, vise::NativeHandle h, bool fallback)
{
    vise::NativeCall nc{};
    nc.push_handle(h);
    if (g_host.invoke_native(hash, nc) != VISE_OK) return fallback;
    return nc.return_bool();
}

bool invoke_bool_u64(uint64_t hash, uint64_t a0, bool fallback)
{
    vise::NativeCall nc{};
    nc.push_u64(a0);
    if (g_host.invoke_native(hash, nc) != VISE_OK) return fallback;
    return nc.return_bool();
}

bool invoke_bool_3b(uint64_t hash, bool b0, bool b1, bool b2, bool fallback)
{
    vise::NativeCall nc{};
    nc.push_bool(b0);
    nc.push_bool(b1);
    nc.push_bool(b2);
    if (g_host.invoke_native(hash, nc) != VISE_OK) return fallback;
    return nc.return_bool();
}

int32_t invoke_i32_0(uint64_t hash, int32_t fallback)
{
    vise::NativeCall nc{};
    if (g_host.invoke_native(hash, nc) != VISE_OK) return fallback;
    return nc.return_i32();
}

uint64_t invoke_u64_handle(uint64_t hash, vise::NativeHandle h)
{
    vise::NativeCall nc{};
    nc.push_handle(h);
    if (g_host.invoke_native(hash, nc) != VISE_OK) return 0u;
    return nc.return_u64();
}

vise::NativeHandle invoke_handle_0(uint64_t hash)
{
    vise::NativeCall nc{};
    if (g_host.invoke_native(hash, nc) != VISE_OK) return {};
    return nc.return_handle();
}

vise::NativeHandle invoke_handle_hb(uint64_t hash, vise::NativeHandle h, bool b)
{
    vise::NativeCall nc{};
    nc.push_handle(h);
    nc.push_bool(b);
    if (g_host.invoke_native(hash, nc) != VISE_OK) return {};
    return nc.return_handle();
}

vise::NativeHandle invoke_handle_hi32(uint64_t hash, vise::NativeHandle h, int32_t v)
{
    vise::NativeCall nc{};
    nc.push_handle(h);
    nc.push_i32(v);
    if (g_host.invoke_native(hash, nc) != VISE_OK) return {};
    return nc.return_handle();
}

bool invoke_vec3_hb(uint64_t hash, vise::NativeHandle h, bool b, vise::Vec3& out_v)
{
    vise::NativeCall nc{};
    nc.push_handle(h);
    nc.push_bool(b);
    if (g_host.invoke_native(hash, nc) != VISE_OK) return false;
    out_v = nc.return_vec3();
    return std::isfinite(out_v.x) && std::isfinite(out_v.y) && std::isfinite(out_v.z);
}

bool invoke_vec3_h(uint64_t hash, vise::NativeHandle h, vise::Vec3& out_v)
{
    vise::NativeCall nc{};
    nc.push_handle(h);
    if (g_host.invoke_native(hash, nc) != VISE_OK) return false;
    out_v = nc.return_vec3();
    return std::isfinite(out_v.x) && std::isfinite(out_v.y) && std::isfinite(out_v.z);
}

bool invoke_f32_h(uint64_t hash, vise::NativeHandle h, float& out_f)
{
    vise::NativeCall nc{};
    nc.push_handle(h);
    if (g_host.invoke_native(hash, nc) != VISE_OK) return false;
    out_f = nc.return_f32();
    return std::isfinite(out_f);
}

// Script-thread-only safe reader for CVehicleControl::GetThrottle (0x04EC2D60).
// Matches VEHICLE::_GET_VEHICLE_STEERING_ANGLE (0x04AAA740) -> ResolveVeh(0x00D35050) ->
// [veh+0x9C] -> GetVehControl(0x04EC2D10) -> GetThrottle(0x04EC2D60). Zero hot-path VirtualQuery.
bool read_vehicle_throttle_safe(vise::NativeHandle veh, float& out_throttle) noexcept
{
    out_throttle = 0.0f;
    if (!veh.valid()) return false;
    const auto fn_resolve  = g_resolve_vehicle.load(std::memory_order_acquire);
    const auto fn_get_ctrl = g_get_vehicle_control.load(std::memory_order_acquire);
    const auto fn_get_thr  = g_get_vehicle_throttle.load(std::memory_order_acquire);
    if (!fn_resolve || !fn_get_ctrl || !fn_get_thr) return false;

    void* const veh_ptr = fn_resolve(&veh);
    if (!veh_ptr) return false;
    uint32_t pool_id = 0u;
    if (!safe_read_pod(reinterpret_cast<uint64_t>(veh_ptr) + kOffVehiclePoolId, pool_id) || pool_id == 0u) {
        return false;
    }

    void* const ctrl = fn_get_ctrl(pool_id);
    if (!ctrl || !is_canonical_user_addr(reinterpret_cast<uint64_t>(ctrl), 0x30u)) {
        return false;
    }

    const float raw = fn_get_thr(ctrl);
    if (!std::isfinite(raw)) return false;
    out_throttle = std::clamp(raw, 0.0f, 1.0f);
    return true;
}

bool same_handle(vise::NativeHandle a, vise::NativeHandle b)
{
    return a.lo == b.lo && a.hi == b.hi;
}

bool is_vehicle_model_allowed(vise::NativeHandle veh)
{
    if (same_handle(veh, g_cached_veh)) {
        return g_cached_veh_allowed;
    }

    const uint64_t model = invoke_u64_handle(kNatGetEntityModel, veh);
    bool allowed = false;
    if (model != 0u) {
        if (invoke_bool_u64(kNatIsModelCar, model, false) ||
            invoke_bool_u64(kNatIsModelQuadbike, model, false)) {
            allowed = true;
        } else if (g_cfg.apply_to_bikes.load(std::memory_order_relaxed) &&
                   (invoke_bool_u64(kNatIsModelBike, model, false) ||
                    invoke_bool_u64(kNatIsModelBicycle, model, false))) {
            allowed = true;
        } else if (g_cfg.apply_to_boats.load(std::memory_order_relaxed) &&
                   (invoke_bool_u64(kNatIsModelBoat, model, false) ||
                    invoke_bool_u64(kNatIsModelJetski, model, false))) {
            allowed = true;
        }
    }
    g_cached_veh = veh;
    g_cached_veh_allowed = allowed;
    return allowed;
}

void invalidate_drive_state(bool clear_cached_veh)
{
    g_packed_drive_state.store(0ull, std::memory_order_release);
    const bool was_eligible = g_drive_eligible.exchange(false, std::memory_order_acq_rel);
    if (was_eligible) {
        g_state_epoch.fetch_add(1u, std::memory_order_acq_rel);
    }
    if (clear_cached_veh) {
        g_smooth_gas = 0.0f;
        g_cached_veh = {};
        g_cached_veh_allowed = false;
    }
}

void publish_drive_state(float fwd_mps, float effective_boost, float smooth_gas, uint16_t flags)
{
    g_packed_drive_state.store(
        pack_drive_state(fwd_mps, effective_boost, smooth_gas, flags),
        std::memory_order_release);
    g_drive_eligible.store(true, std::memory_order_release);
}

// ---- Camera-thread helpers --------------------------------------------------------------------

bool is_gameplay_director_active()
{
    const auto get_active   = g_get_active_director.load(std::memory_order_acquire);
    const auto get_gameplay = g_get_gameplay_director.load(std::memory_order_acquire);
    if (!get_active || !get_gameplay) return false;
    void* const active   = get_active();
    void* const gameplay = get_gameplay();
    return active != nullptr && gameplay != nullptr && active == gameplay;
}

bool is_cam_orbit_locked()
{
    const auto get_flags = g_get_cam_global_flags.load(std::memory_order_acquire);
    if (!get_flags) return true; // fail closed
    void* const flags_ptr = get_flags();
    uint8_t flags = 0u;
    if (!flags_ptr || !safe_read_pod(reinterpret_cast<uint64_t>(flags_ptr) + kOffCamGlobalFlagsByte, flags)) {
        return true;
    }
    return (flags & kCamFlagOrbitLockBit) != 0u;
}

struct ResolvedProfile {
    uint64_t       helper_addr   = 0u;
    const uint8_t* meta          = nullptr;
    void*          input_ctx     = nullptr;
    float          head_scale    = 0.0f;
    float          pitch_scale   = 0.0f;
    uint8_t        linear_dt     = 0u;
};

bool resolve_helper_profile(void* helper, ResolvedProfile& out)
{
    if (!helper) return false;
    const uint64_t h_addr = reinterpret_cast<uint64_t>(helper);
    if (!is_canonical_user_addr(h_addr, kHelperMinSize)) return false;

    uint32_t count = 0u;
    if (!safe_read_pod(h_addr + kOffHelperProfileCount, count) || count == 0u || count > 64u) {
        return false;
    }

    void* const* stack = nullptr;
    if (!safe_read_pod(h_addr + kOffHelperProfileStack, stack) || !stack) {
        return false;
    }

    const void* top_ptr = nullptr;
    if (!safe_read_pod(reinterpret_cast<uint64_t>(stack) + static_cast<size_t>(count - 1u) * sizeof(void*), top_ptr) ||
        !top_ptr) {
        return false;
    }
    const uint64_t top_addr = reinterpret_cast<uint64_t>(top_ptr);
    if (!is_canonical_user_addr(top_addr, kProfileItemMinSize)) return false;

    const uint8_t* meta = nullptr;
    if (!safe_read_pod(top_addr + kOffProfileItemMeta, meta) || !meta) {
        return false;
    }
    const uint64_t meta_addr = reinterpret_cast<uint64_t>(meta);
    if (!is_canonical_user_addr(meta_addr, kMetaMinSize)) return false;

    uint8_t linear_dt = 0u;
    if (!safe_read_pod(meta_addr + kOffMetaLinearDtFlag, linear_dt)) {
        return false;
    }

    void* input_ctx = nullptr;
    if (!safe_read_pod(h_addr + kOffHelperInputCtx, input_ctx) ||
        !is_canonical_user_addr(reinterpret_cast<uint64_t>(input_ctx), sizeof(void*))) {
        return false;
    }

    float head_scale  = 0.0f;
    float pitch_scale = 0.0f;
    if (!safe_read_pod(top_addr + kOffProfileItemHeadScale, head_scale) ||
        !safe_read_pod(top_addr + kOffProfileItemPitchScl, pitch_scale) ||
        !std::isfinite(head_scale) || !std::isfinite(pitch_scale)) {
        return false;
    }

    out.helper_addr = h_addr;
    out.meta        = meta;
    out.input_ctx   = input_ctx;
    out.head_scale  = head_scale;
    out.pitch_scale = pitch_scale;
    out.linear_dt   = linear_dt;
    return true;
}

// Disassembly of AutoCenterHelper::IsManualLook (0x00B69CE0) proves that during driving
// (meta[0x41] == 1), vanilla reads CControl right-stick axes id=637 (ctrl+0x2A6C) and
// id=390 (ctrl+0x2A68) and compares |ax| > 1.0e-6f (0x145FC6F00) — near-zero deadzone!
// Any slight controller right-stick drift or resting thumb above 0.0001% slams
// helper->suppression = 1.0f and resets resumeTimeMs on every frame. Classify raw
// IsManualLook output against configurable radial ManualLookDeadzone (fail-closed if
// any helper/pointer cannot be read).
enum class ManualLookState : uint8_t {
    None    = 0u,
    Drift   = 1u,
    Genuine = 2u,
};

ManualLookState classify_manual_look(const ResolvedProfile& prof, float& out_mag, bool update_hysteresis) noexcept
{
    out_mag = 0.0f;
    const auto is_manual_look = g_is_manual_look.load(std::memory_order_acquire);
    if (!is_manual_look) {
        if (update_hysteresis) g_in_manual_look = true;
        return ManualLookState::Genuine; // fail-closed
    }

    const uint8_t raw_manual = is_manual_look(prof.input_ctx, prof.meta);
    if (raw_manual == 0u) {
        if (update_hysteresis) g_in_manual_look = false;
        return ManualLookState::None;
    }

    const float enter_dz   = g_cfg.manual_look_deadzone.load(std::memory_order_relaxed);
    const float release_dz = std::min(enter_dz, g_cfg.manual_look_release_deadzone.load(std::memory_order_relaxed));
    const float active_dz  = g_in_manual_look ? release_dz : enter_dz;
    if (enter_dz <= 0.0001f) {
        out_mag = 1.0f;
        if (update_hysteresis) g_in_manual_look = true;
        return ManualLookState::Genuine;
    }

    const uint64_t meta_addr = reinterpret_cast<uint64_t>(prof.meta);
    uint8_t use_ctrl = 0u;
    uint8_t use_in8c = 0u;
    if (!safe_read_pod(meta_addr + kOffMetaUseCtrlFlag, use_ctrl) ||
        !safe_read_pod(meta_addr + kOffMetaUseIn8CFlag, use_in8c)) {
        out_mag = 1.0f;
        if (update_hysteresis) g_in_manual_look = true;
        return ManualLookState::Genuine;
    }

    if (use_ctrl == 1u) {
        const auto fn_get_ctrl  = g_get_active_control.load(std::memory_order_acquire);
        const auto fn_get_entry = g_control_get_entry.load(std::memory_order_acquire);
        const auto fn_get_input = g_control_get_input.load(std::memory_order_acquire);
        const auto fn_read_axis = g_control_read_axis.load(std::memory_order_acquire);
        if (!fn_get_ctrl || !fn_get_entry || !fn_get_input || !fn_read_axis || g_image_base == 0u) {
            out_mag = 1.0f;
            if (update_hysteresis) g_in_manual_look = true;
            return ManualLookState::Genuine;
        }
        void* const ctrl_ptr = fn_get_ctrl();
        if (!ctrl_ptr) {
            out_mag = 1.0f;
            if (update_hysteresis) g_in_manual_look = true;
            return ManualLookState::Genuine;
        }
        const uint64_t ca = reinterpret_cast<uint64_t>(ctrl_ptr);
        void* tbl = nullptr;
        uint8_t mode_byte = 0u;
        uint16_t id_y = 0u;
        uint8_t  ext_y = 0u;
        uint16_t id_x = 0u;
        uint8_t  ext_x = 0u;
        uint32_t gflags = 0u;
        if (!safe_read_pod(ca + kOffCtrlTablePtr, tbl) || !tbl ||
            !is_canonical_user_addr(reinterpret_cast<uint64_t>(tbl), 0x160u) ||
            !safe_read_pod(ca + kOffCtrlModeByte, mode_byte) ||
            !safe_read_pod(ca + kOffCtrlLookYId, id_y) ||
            !safe_read_pod(ca + kOffCtrlLookYExt, ext_y) ||
            !safe_read_pod(ca + kOffCtrlLookXId, id_x) ||
            !safe_read_pod(ca + kOffCtrlLookXExt, ext_x) ||
            !safe_read_pod(g_image_base + kRvaGlobalInputFlags, gflags)) {
            out_mag = 1.0f;
            if (update_hysteresis) g_in_manual_look = true;
            return ManualLookState::Genuine;
        }

        void* e_y = nullptr;
        void* e_x = nullptr;
        fn_get_entry(tbl, mode_byte, &e_y, id_y, ext_y);
        fn_get_entry(tbl, mode_byte, &e_x, id_x, ext_x);
        void* const in_y = fn_get_input(e_y);
        void* const in_x = fn_get_input(e_x);
        if (!in_y || !in_x) {
            out_mag = 1.0f;
            if (update_hysteresis) g_in_manual_look = true;
            return ManualLookState::Genuine;
        }

        const float ax_y = fn_read_axis(in_y, 0, gflags);
        const float ax_x = fn_read_axis(in_x, 0, gflags);
        if (!std::isfinite(ax_x) || !std::isfinite(ax_y)) {
            out_mag = 1.0f;
            if (update_hysteresis) g_in_manual_look = true;
            return ManualLookState::Genuine;
        }

        const float mag = std::hypot(ax_x, ax_y);
        out_mag = mag;
        const bool is_genuine = (mag >= active_dz);
        if (update_hysteresis) g_in_manual_look = is_genuine;
        return is_genuine ? ManualLookState::Genuine : ManualLookState::Drift;
    }

    if (use_in8c != 0u) {
        float mag = 0.0f;
        if (safe_read_pod(reinterpret_cast<uint64_t>(prof.input_ctx) + kOffInputCtxMag, mag) &&
            std::isfinite(mag)) {
            out_mag = std::fabs(mag);
            const bool is_genuine = (out_mag >= active_dz);
            if (update_hysteresis) g_in_manual_look = is_genuine;
            return is_genuine ? ManualLookState::Genuine : ManualLookState::Drift;
        }
    }

    out_mag = 1.0f;
    if (update_hysteresis) g_in_manual_look = true;
    return ManualLookState::Genuine;
}

uint32_t read_vanilla_max_ramp_ms(const uint8_t* meta) noexcept
{
    float r_low = 2.0f;
    float r_high = 1.0f;
    const uint64_t ma = reinterpret_cast<uint64_t>(meta);
    (void)safe_read_pod(ma + kOffMetaRampSecLow, r_low);
    (void)safe_read_pod(ma + kOffMetaRampSecHigh, r_high);
    if (!std::isfinite(r_low) || r_low < 0.0f) r_low = 2.0f;
    if (!std::isfinite(r_high) || r_high < 0.0f) r_high = 1.0f;
    const float max_sec = std::clamp(std::max(r_low, r_high), 0.5f, 10.0f);
    return static_cast<uint32_t>(std::ceil(max_sec * 1000.0f)) + 250u;
}

// ---- Camera Hooks -----------------------------------------------------------------------------

void __fastcall detour_update_suppression(void* helper)
{
    ScopedHookCall active_guard{};
    g_diag_sup_calls.fetch_add(1u, std::memory_order_relaxed);
    const auto orig = load_orig_update_suppression();
    if (!orig) return;

    const auto is_manual_look = g_is_manual_look.load(std::memory_order_acquire);
    const auto get_time_ms    = g_get_time_ms.load(std::memory_order_acquire);

    // Fast path: 100% untouched pass-through outside active forward driving or during shutdown.
    if (g_shutting_down.load(std::memory_order_acquire) ||
        !g_cfg.enabled.load(std::memory_order_relaxed) ||
        !g_drive_eligible.load(std::memory_order_acquire) ||
        !helper || !is_manual_look || !get_time_ms) {
        orig(helper);
        return;
    }

    const uint64_t h_addr = reinterpret_cast<uint64_t>(helper);
    const uint32_t now_ms = get_time_ms(1);
    uint32_t before_resume_ms = 0u;
    float    before_supp      = 0.0f;
    const bool have_before_resume = safe_read_pod(h_addr + kOffHelperResumeTimeMs, before_resume_ms);
    const bool have_before_supp   = safe_read_pod(h_addr + kOffHelperSuppression, before_supp) &&
                                    std::isfinite(before_supp);

    orig(helper);

    if (!g_drive_eligible.load(std::memory_order_acquire) ||
        !is_gameplay_director_active() || is_cam_orbit_locked()) {
        return;
    }

    ResolvedProfile prof{};
    if (!resolve_helper_profile(helper, prof)) return;

    const uint64_t cur_epoch = g_state_epoch.load(std::memory_order_acquire);
    if (cur_epoch != g_last_sup_epoch || helper != g_last_sup_helper) {
        g_last_sup_epoch       = cur_epoch;
        g_last_sup_helper      = helper;
        g_in_manual_look       = false;
        g_has_recent_look      = false;
        g_look_ramp_started    = false;
        g_last_genuine_look_ms = 0u;
        g_look_ramp_start_ms   = 0u;
    }

    const DriveStateSnapshot snap = unpack_drive_state(g_packed_drive_state.load(std::memory_order_acquire));
    if (!std::isfinite(snap.forward_speed_mps) || !std::isfinite(snap.effective_boost) ||
        snap.effective_boost <= 0.0001f || !g_drive_eligible.load(std::memory_order_acquire)) {
        return;
    }

    uint32_t after_resume_ms = 0u;
    float    after_supp      = 0.0f;
    if (!safe_read_pod(prof.helper_addr + kOffHelperResumeTimeMs, after_resume_ms) ||
        !safe_read_pod(prof.helper_addr + kOffHelperSuppression, after_supp)) {
        return;
    }

    float look_mag = 0.0f;
    const ManualLookState ml_state = classify_manual_look(prof, look_mag, true);

    const bool  active_turn = snap.active_gas_turn;
    const float hold_sec = active_turn
        ? g_cfg.active_turn_post_look_hold_sec.load(std::memory_order_relaxed)
        : g_cfg.post_look_hold_sec.load(std::memory_order_relaxed);
    const float hold_ms = hold_sec * 1000.0f;
    const float delay_scale = g_cfg.manual_look_delay_scale.load(std::memory_order_relaxed);

    // 1. Genuine intentional right-stick / manual look: ALWAYS yield 100% (suppression stays 1.0)
    //    and latch g_last_genuine_look_ms so releasing the stick honors PostLookHoldSec cleanly.
    if (ml_state == ManualLookState::Genuine) {
        g_manual_look_skips.fetch_add(1u, std::memory_order_relaxed);
        g_has_recent_look      = true;
        g_look_ramp_started    = false;
        g_last_genuine_look_ms = now_ms;
        g_look_ramp_start_ms   = 0u;
        const int32_t orig_delay_ms = static_cast<int32_t>(after_resume_ms - now_ms);
        if (orig_delay_ms > 0 && orig_delay_ms < 15000) {
            const float min_ms = g_cfg.min_manual_look_delay_sec.load(std::memory_order_relaxed) * 1000.0f;
            const float max_ms = g_cfg.max_manual_look_delay_sec.load(std::memory_order_relaxed) * 1000.0f;
            const float scaled_ms = std::clamp(static_cast<float>(orig_delay_ms) * delay_scale, min_ms, std::min(max_ms, hold_ms));
            if (scaled_ms < static_cast<float>(orig_delay_ms)) {
                const uint32_t next_resume_ms = now_ms + static_cast<uint32_t>(scaled_ms);
                if (safe_write_pod(prof.helper_addr + kOffHelperResumeTimeMs, next_resume_ms)) {
                    g_cooldown_clamps.fetch_add(1u, std::memory_order_relaxed);
                }
            }
        }
        return;
    }

    // 2. Sub-deadzone stick drift (1e-6 < mag < active deadzone): vanilla's IsManualLook
    //    returned 1 and orig(helper) falsely slammed suppression=1.0 and resumeTimeMs=now_ms.
    //    Restore pre-call resumeTimeMs and suppression so drift cannot latch or ignore turns,
    //    then fall through cleanly so any genuine prior hold/ramp continues undisturbed.
    if (ml_state == ManualLookState::Drift) {
        g_drift_skips.fetch_add(1u, std::memory_order_relaxed);
        if (have_before_resume) {
            after_resume_ms = before_resume_ms;
            (void)safe_write_pod(prof.helper_addr + kOffHelperResumeTimeMs, after_resume_ms);
        }
        after_supp = have_before_supp ? std::clamp(before_supp, 0.0f, 1.0f) : 0.0f;
        (void)safe_write_pod(prof.helper_addr + kOffHelperSuppression, after_supp);
    }

    // 3. Explicit post-look hold & smooth ramp-in after releasing a genuine manual look.
    //    Straight / coasting holds PostLookHoldSec (1.40s default) so looking around feels natural.
    //    Actively steering/turning + pressing gas (verified wheel steering or vehicle yaw rate +
    //    CVehicleControl::GetThrottle) shortens the hold to ActiveTurnPostLookHoldSec (0.60s).
    if (g_has_recent_look) {
        const int32_t elapsed_ms = static_cast<int32_t>(now_ms - g_last_genuine_look_ms);
        if (elapsed_ms < 0 || elapsed_ms > 15000) {
            g_has_recent_look   = false;
            g_look_ramp_started = false;
        } else {
            const float elapsed_s = static_cast<float>(elapsed_ms) * 0.001f;
            float ramp_s = g_cfg.post_look_ramp_sec.load(std::memory_order_relaxed);
            if (active_turn) {
                ramp_s = std::max(0.15f, ramp_s * 0.70f);
            }

            if (!g_look_ramp_started && elapsed_s < hold_sec) {
                (void)safe_write_pod(prof.helper_addr + kOffHelperSuppression, 1.0f);
                (void)safe_write_pod(prof.helper_addr + kOffHelperResumeTimeMs, now_ms);
                g_post_look_holds.fetch_add(1u, std::memory_order_relaxed);
                return;
            }

            // Latch monotonic ramp start once hold expires so straightening the wheel slightly
            // mid-corner never snaps suppression back to 1.0 and freezes the camera mid-swing.
            if (!g_look_ramp_started) {
                g_look_ramp_started  = true;
                g_look_ramp_start_ms = now_ms;
                if (active_turn && elapsed_s < g_cfg.post_look_hold_sec.load(std::memory_order_relaxed)) {
                    g_active_gas_turn_wakes.fetch_add(1u, std::memory_order_relaxed);
                }
            }

            const int32_t ramp_elapsed_ms = static_cast<int32_t>(now_ms - g_look_ramp_start_ms);
            const float ramp_elapsed_s = (ramp_elapsed_ms > 0) ? (static_cast<float>(ramp_elapsed_ms) * 0.001f) : 0.0f;
            if (ramp_elapsed_s < ramp_s) {
                const float t = std::clamp(ramp_elapsed_s / ramp_s, 0.0f, 1.0f);
                const float smooth_t = t * t * (3.0f - 2.0f * t);
                const float target_supp = std::clamp(1.0f - smooth_t, 0.0f, 1.0f);
                if (safe_write_pod(prof.helper_addr + kOffHelperSuppression, target_supp)) {
                    g_supp_ramps.fetch_add(1u, std::memory_order_relaxed);
                }
                (void)safe_write_pod(prof.helper_addr + kOffHelperResumeTimeMs, now_ms);
                return;
            }

            // Hold + smooth ramp complete: backdate resumeTimeMs past vanilla's meta[0x18..0x1C]
            // ramp tail so vanilla naturally stays at suppression == 0.0.
            const uint32_t clear_back_ms = read_vanilla_max_ramp_ms(prof.meta);
            const uint32_t cleared_resume_ms = now_ms - clear_back_ms;
            if (safe_write_pod(prof.helper_addr + kOffHelperSuppression, 0.0f)) {
                g_supp_ramps.fetch_add(1u, std::memory_order_relaxed);
            }
            if (safe_write_pod(prof.helper_addr + kOffHelperResumeTimeMs, cleared_resume_ms)) {
                g_cooldown_clamps.fetch_add(1u, std::memory_order_relaxed);
            }
            g_has_recent_look   = false;
            g_look_ramp_started = false;
            return;
        }
    }

    // 4. Residual vanilla cooldown/ramp guard (when no recent genuine look was tracked by us,
    //    e.g., resuming immediately after exiting pause/vehicle entry).
    const int32_t remaining_ms = static_cast<int32_t>(after_resume_ms - now_ms);
    if (remaining_ms > 0 && remaining_ms < 15000) {
        if (static_cast<float>(remaining_ms) > hold_ms) {
            const uint32_t clamped_resume_ms = now_ms + static_cast<uint32_t>(hold_ms);
            if (safe_write_pod(prof.helper_addr + kOffHelperResumeTimeMs, clamped_resume_ms)) {
                g_cooldown_clamps.fetch_add(1u, std::memory_order_relaxed);
            }
        }
        return;
    }

    if (!std::isfinite(after_supp) || after_supp <= 0.0001f) {
        return;
    }

    const int32_t since_resume_ms = -remaining_ms;
    const float ramp_s = active_turn
        ? std::max(0.15f, g_cfg.post_look_ramp_sec.load(std::memory_order_relaxed) * 0.70f)
        : g_cfg.post_look_ramp_sec.load(std::memory_order_relaxed);
    const float elapsed_s = static_cast<float>(since_resume_ms) * 0.001f;
    const float target_max_supp = std::clamp(1.0f - (elapsed_s / ramp_s), 0.0f, 1.0f);
    if (target_max_supp <= 0.0001f) {
        const uint32_t clear_back_ms = read_vanilla_max_ramp_ms(prof.meta);
        const uint32_t cleared_resume_ms = now_ms - clear_back_ms;
        if (safe_write_pod(prof.helper_addr + kOffHelperSuppression, 0.0f)) {
            g_supp_ramps.fetch_add(1u, std::memory_order_relaxed);
        }
        if (safe_write_pod(prof.helper_addr + kOffHelperResumeTimeMs, cleared_resume_ms)) {
            g_cooldown_clamps.fetch_add(1u, std::memory_order_relaxed);
        }
    } else if (after_supp > target_max_supp) {
        if (safe_write_pod(prof.helper_addr + kOffHelperSuppression, target_max_supp)) {
            g_supp_ramps.fetch_add(1u, std::memory_order_relaxed);
        }
    }
}

void __fastcall detour_update_orientation(void* helper)
{
    ScopedHookCall active_guard{};
    g_diag_ori_calls.fetch_add(1u, std::memory_order_relaxed);
    const auto orig = load_orig_update_orientation();
    if (!orig) return;

    const auto is_manual_look = g_is_manual_look.load(std::memory_order_acquire);

    // Fast path: 100% untouched pass-through outside active forward driving or during shutdown.
    if (g_shutting_down.load(std::memory_order_acquire) ||
        !g_cfg.enabled.load(std::memory_order_relaxed) ||
        !g_drive_eligible.load(std::memory_order_acquire) ||
        !helper || !is_manual_look) {
        g_diag_ori_not_elig.fetch_add(1u, std::memory_order_relaxed);
        orig(helper);
        return;
    }

    if (!is_gameplay_director_active()) {
        g_diag_ori_not_dir.fetch_add(1u, std::memory_order_relaxed);
        orig(helper);
        return;
    }

    const uint64_t cur_epoch = g_state_epoch.load(std::memory_order_acquire);
    const DriveStateSnapshot snap = unpack_drive_state(g_packed_drive_state.load(std::memory_order_acquire));
    if (!std::isfinite(snap.forward_speed_mps) || !std::isfinite(snap.effective_boost) ||
        snap.effective_boost <= 0.0001f || !g_drive_eligible.load(std::memory_order_acquire)) {
        g_diag_ori_not_elig.fetch_add(1u, std::memory_order_relaxed);
        orig(helper);
        return;
    }

    if (is_cam_orbit_locked()) {
        g_diag_ori_orbit_lock.fetch_add(1u, std::memory_order_relaxed);
        orig(helper);
        return;
    }

    ResolvedProfile prof{};
    if (!resolve_helper_profile(helper, prof)) {
        uint32_t cnt = 0u;
        (void)safe_read_pod(reinterpret_cast<uint64_t>(helper) + kOffHelperProfileCount, cnt);
        g_diag_last_prof_cnt.store(cnt, std::memory_order_relaxed);
        g_diag_ori_prof_fail.fetch_add(1u, std::memory_order_relaxed);
        orig(helper);
        return;
    }

    float supp = 1.0f;
    const bool supp_ok = safe_read_pod(prof.helper_addr + kOffHelperSuppression, supp);
    g_diag_last_supp.store(supp_ok ? supp : -99.0f, std::memory_order_relaxed);
    g_diag_last_hscale.store(prof.head_scale, std::memory_order_relaxed);
    if (!supp_ok || !std::isfinite(supp) || supp >= 0.999f || prof.head_scale <= 0.0001f) {
        g_diag_ori_supp_high.fetch_add(1u, std::memory_order_relaxed);
        orig(helper);
        return;
    }

    float ori_look_mag = 0.0f;
    if (classify_manual_look(prof, ori_look_mag, false) == ManualLookState::Genuine) {
        g_diag_ori_manual.fetch_add(1u, std::memory_order_relaxed);
        orig(helper);
        return;
    }

    // Read all required channel float pointers safely via zero-syscall SEH POD helpers.
    float* p_cur_heading = nullptr;
    float* p_out_angles  = nullptr;
    float* p_target_head = nullptr;
    float* p_global_str  = nullptr;
    float* p_head_rate_k = nullptr;
    float* p_head_rate   = nullptr;
    float* p_head_spr_k  = nullptr;
    float* p_head_damp   = nullptr;
    if (!safe_read_pod(prof.helper_addr + kOffHelperCurHeadingPtr, p_cur_heading) ||
        !safe_read_pod(prof.helper_addr + kOffHelperOutAnglesPtr,  p_out_angles)  ||
        !safe_read_pod(prof.helper_addr + kOffHelperTargetHeadPtr, p_target_head) ||
        !safe_read_pod(prof.helper_addr + kOffHelperGlobalStrPtr,  p_global_str)  ||
        !safe_read_pod(prof.helper_addr + kOffHelperHeadRateKPtr,  p_head_rate_k) ||
        !safe_read_pod(prof.helper_addr + kOffHelperHeadRateTgtPtr, p_head_rate)  ||
        !safe_read_pod(prof.helper_addr + kOffHelperHeadSpringKPtr, p_head_spr_k) ||
        !safe_read_pod(prof.helper_addr + kOffHelperHeadDampPtr,   p_head_damp)   ||
        !p_cur_heading || !p_out_angles || !p_target_head ||
        !p_global_str || !p_head_rate_k || !p_head_rate || !p_head_spr_k || !p_head_damp) {
        g_diag_ori_ptr_fail.fetch_add(1u, std::memory_order_relaxed);
        orig(helper);
        return;
    }

    const uint64_t addr_cur_heading = reinterpret_cast<uint64_t>(p_cur_heading);
    const uint64_t addr_out_angles  = reinterpret_cast<uint64_t>(p_out_angles);
    const uint64_t addr_target_head = reinterpret_cast<uint64_t>(p_target_head);
    const uint64_t addr_global_str  = reinterpret_cast<uint64_t>(p_global_str);
    const uint64_t addr_head_rate_k = reinterpret_cast<uint64_t>(p_head_rate_k);
    const uint64_t addr_head_rate   = reinterpret_cast<uint64_t>(p_head_rate);
    const uint64_t addr_head_spr_k  = reinterpret_cast<uint64_t>(p_head_spr_k);
    const uint64_t addr_head_damp   = reinterpret_cast<uint64_t>(p_head_damp);

    if (!is_canonical_user_addr(addr_out_angles, sizeof(float) * 4u)) {
        orig(helper);
        return;
    }

    float orig_str    = 0.0f;
    float orig_rate_k = 0.0f;
    float orig_rate   = 0.0f;
    float orig_spr_k  = 0.0f;
    float orig_damp   = 0.0f;
    float cur_heading = 0.0f;
    float tgt_heading = 0.0f;
    if (!safe_read_pod(addr_global_str, orig_str) ||
        !safe_read_pod(addr_head_rate_k, orig_rate_k) ||
        !safe_read_pod(addr_head_rate, orig_rate) ||
        !safe_read_pod(addr_head_spr_k, orig_spr_k) ||
        !safe_read_pod(addr_head_damp, orig_damp) ||
        !safe_read_pod(addr_cur_heading, cur_heading) ||
        !safe_read_pod(addr_target_head, tgt_heading)) {
        orig(helper);
        return;
    }

    if (!std::isfinite(orig_str) || !std::isfinite(orig_rate_k) || !std::isfinite(orig_rate) ||
        !std::isfinite(orig_spr_k) || !std::isfinite(orig_damp) ||
        !std::isfinite(cur_heading) || !std::isfinite(tgt_heading)) {
        orig(helper);
        return;
    }

    // Optional heading offset channel (matches 0x00B69E62..0x00B69EB1).
    const uint8_t* p_has_head_off = nullptr;
    uint8_t has_head_off_val = 0u;
    if (safe_read_pod(prof.helper_addr + kOffHelperHasHeadOffPtr, p_has_head_off) &&
        p_has_head_off &&
        safe_read_pod(reinterpret_cast<uint64_t>(p_has_head_off), has_head_off_val) &&
        has_head_off_val == 1u) {
        const float* p_head_off = nullptr;
        float head_off_val = 0.0f;
        if (safe_read_pod(prof.helper_addr + kOffHelperHeadOffsetPtr, p_head_off) &&
            p_head_off &&
            safe_read_pod(reinterpret_cast<uint64_t>(p_head_off), head_off_val) &&
            std::isfinite(head_off_val)) {
            tgt_heading = wrap_angle_rad(tgt_heading + head_off_val);
        }
    }

    // Optional pitch channels (for exact pitch isolation when raising *pGlobalStrength).
    float* p_pitch_rate  = nullptr;
    float* p_pitch_spr_k = nullptr;
    (void)safe_read_pod(prof.helper_addr + kOffHelperPitchRatePtr, p_pitch_rate);
    (void)safe_read_pod(prof.helper_addr + kOffHelperPitchSpringK, p_pitch_spr_k);
    const uint64_t addr_pitch_rate  = reinterpret_cast<uint64_t>(p_pitch_rate);
    const uint64_t addr_pitch_spr_k = reinterpret_cast<uint64_t>(p_pitch_spr_k);
    float orig_pitch_rate  = 0.0f;
    float orig_pitch_spr_k = 0.0f;
    const bool has_pitch_rate =
        p_pitch_rate != nullptr &&
        safe_read_pod(addr_pitch_rate, orig_pitch_rate) &&
        std::isfinite(orig_pitch_rate);
    const bool has_pitch_spr_k =
        p_pitch_spr_k != nullptr &&
        safe_read_pod(addr_pitch_spr_k, orig_pitch_spr_k) &&
        std::isfinite(orig_pitch_spr_k);

    // Load user tuning parameters & throttle-modulated effective boost.
    // On gas (eb = 1.00): full snappy cornering boost; coasting off-gas (eb = CoastBoostScale):
    // smoothly eases down to relaxed low-strength centering.
    const float eb           = snap.effective_boost;
    const float speed_mult   = g_cfg.follow_speed_mult.load(std::memory_order_relaxed);
    const float min_spr_k    = g_cfg.min_heading_spring_k.load(std::memory_order_relaxed);
    const float max_spr_k    = g_cfg.max_heading_spring_k.load(std::memory_order_relaxed);
    const float min_damp     = g_cfg.min_damping_ratio.load(std::memory_order_relaxed);
    const float str_floor    = g_cfg.low_speed_strength_floor.load(std::memory_order_relaxed);
    const float rate_floor   = g_cfg.low_speed_rate_floor.load(std::memory_order_relaxed);
    const float min_rate_k   = g_cfg.min_heading_rate_k.load(std::memory_order_relaxed);
    const float pitch_mult   = g_cfg.pitch_follow_mult.load(std::memory_order_relaxed);

    // 1. Raise global strength floor smoothly based on effective_boost (gas vs coast).
    const float new_str = std::clamp(std::max(orig_str, eb * str_floor), 0.0f, 1.0f);

    // 2. Raise heading follow rate target, strictly clamped so AngleLerp (0x053EDE80)
    //    blend = (1 - supp) * new_str * prof.head_scale * rate NEVER exceeds 1.0 (zero overshoot!).
    const float denom_h = new_str * prof.head_scale;
    const float max_safe_rate = (denom_h > 1e-4f) ? (1.0f / denom_h) : 1.0f;
    const float new_rate = std::clamp(
        std::max(orig_rate, eb * rate_floor),
        0.0f,
        std::min(1.0f, max_safe_rate));

    // 3. Ensure rate smoothing spring (+0x48) catches up quickly on corner entry.
    const float new_rate_k = std::max(orig_rate_k, eb * min_rate_k);

    // 4. Boost angular spring natural frequency scaled by effective_boost (gas = full mult,
    //    coasting = eased mult & floor), enforcing critical damping (>= 1.0).
    const float eff_mult  = 1.0f + eb * (speed_mult - 1.0f);
    const float scaled_k  = orig_spr_k * eff_mult * eff_mult;
    const float floor_k   = eb * min_spr_k;
    const float target_k  = std::max(orig_spr_k, std::max(scaled_k, floor_k));
    const float new_spr_k = std::clamp(target_k, orig_spr_k, std::max(orig_spr_k, max_spr_k));
    const float new_damp  = std::max(orig_damp, min_damp);

    // 5. Pitch isolation: compensate *pPitchRateTgt whenever *pGlobalStrength was raised so
    //    vertical pitch stays 100% vanilla when PitchFollowMultiplier == 1.0.
    float new_pitch_rate  = orig_pitch_rate;
    float new_pitch_spr_k = orig_pitch_spr_k;
    if (has_pitch_rate && orig_pitch_rate > 0.0f && new_str > 1e-4f) {
        const float comp = (orig_str / new_str) * pitch_mult;
        const float denom_p = new_str * std::max(prof.pitch_scale, 1e-4f);
        const float max_safe_pitch = (denom_p > 1e-4f) ? (1.0f / denom_p) : 1.0f;
        new_pitch_rate = std::clamp(orig_pitch_rate * comp, 0.0f, std::min(1.0f, max_safe_pitch));
    }
    if (has_pitch_spr_k && std::fabs(pitch_mult - 1.0f) > 0.005f && orig_pitch_spr_k > 0.0f) {
        new_pitch_spr_k = std::clamp(orig_pitch_spr_k * pitch_mult * pitch_mult, 0.0f, max_spr_k);
    }

    // Apply temporarily via SEH writes, execute vanilla UpdateOrientation, and immediately restore.
    bool w_str = false;
    bool w_rk  = false;
    bool w_r   = false;
    bool w_sk  = false;
    bool w_d   = false;
    bool w_pr  = false;
    bool w_psk = false;
    auto restore_channels = [&]() noexcept {
        if (w_str) (void)safe_write_pod(addr_global_str, orig_str);
        if (w_rk)  (void)safe_write_pod(addr_head_rate_k, orig_rate_k);
        if (w_r)   (void)safe_write_pod(addr_head_rate, orig_rate);
        if (w_sk)  (void)safe_write_pod(addr_head_spr_k, orig_spr_k);
        if (w_d)   (void)safe_write_pod(addr_head_damp, orig_damp);
        if (has_pitch_rate  && w_pr)  (void)safe_write_pod(addr_pitch_rate, orig_pitch_rate);
        if (has_pitch_spr_k && w_psk) (void)safe_write_pod(addr_pitch_spr_k, orig_pitch_spr_k);
    };

    w_str = safe_write_pod(addr_global_str, new_str);
    w_rk  = w_str && safe_write_pod(addr_head_rate_k, new_rate_k);
    w_r   = w_rk  && safe_write_pod(addr_head_rate, new_rate);
    w_sk  = w_r   && safe_write_pod(addr_head_spr_k, new_spr_k);
    w_d   = w_sk  && safe_write_pod(addr_head_damp, new_damp);
    w_pr  = w_d   && (!has_pitch_rate  || safe_write_pod(addr_pitch_rate, new_pitch_rate));
    w_psk = w_pr  && (!has_pitch_spr_k || safe_write_pod(addr_pitch_spr_k, new_pitch_spr_k));
    if (!w_psk) {
        g_diag_ori_write_fail.fetch_add(1u, std::memory_order_relaxed);
        restore_channels();
        orig(helper);
        return;
    }

    orig(helper);

    restore_channels();

    // Fallback for profiles where [meta + 0x42] == 1: StepAngleSpring (0x00B6A4F0) overwrites
    // the damped spring output with a slow AngleLerp(cur, desired, dt). Apply a smooth,
    // frame-rate-independent exponential catch-up using our boosted omega = sqrt(new_spr_k).
    if (prof.linear_dt == 1u && g_qpc_freq > 0) {
        LARGE_INTEGER now_qpc{};
        QueryPerformanceCounter(&now_qpc);
        float dt = 1.0f / 60.0f;
        if (g_last_cam_epoch == cur_epoch && g_last_helper_ptr == helper && g_last_qpc_tick > 0 &&
            now_qpc.QuadPart > g_last_qpc_tick) {
            dt = static_cast<float>(static_cast<double>(now_qpc.QuadPart - g_last_qpc_tick) /
                                    static_cast<double>(g_qpc_freq));
            dt = std::clamp(dt, 0.001f, 0.050f);
        }
        g_last_cam_epoch  = cur_epoch;
        g_last_helper_ptr = helper;
        g_last_qpc_tick   = now_qpc.QuadPart;

        float smoothed_rate = 0.0f;
        if (safe_read_pod(prof.helper_addr + kOffHelperRateSpring48, smoothed_rate) &&
            std::isfinite(smoothed_rate) && smoothed_rate > 0.0f) {
            const float blend = std::clamp((1.0f - supp) * new_str * prof.head_scale * smoothed_rate, 0.0f, 1.0f);
            const float delta_to_tgt = wrap_angle_rad(tgt_heading - cur_heading);
            const float desired_heading = wrap_angle_rad(cur_heading + delta_to_tgt * blend);
            const float omega = std::sqrt(std::max(new_spr_k, 1.0f));
            const float alpha = std::clamp(1.0f - std::exp(-omega * dt), 0.0f, 1.0f);
            const float stepped = wrap_angle_rad(cur_heading + wrap_angle_rad(desired_heading - cur_heading) * alpha);
            if (std::isfinite(stepped) &&
                safe_write_pod(prof.helper_addr + kOffHelperHeadingSpring, stepped)) {
                (void)safe_write_pod(addr_out_angles + 0u * sizeof(float), stepped);
                (void)safe_write_pod(addr_out_angles + 2u * sizeof(float), stepped);
                (void)safe_write_pod(addr_out_angles + 3u * sizeof(float), stepped);
                g_linear_dt_frames.fetch_add(1u, std::memory_order_relaxed);
            }
        }
    }

    const uint64_t n = g_boosted_frames.fetch_add(1u, std::memory_order_relaxed) + 1u;
    if (n == 1u) {
        log_line(VISE_LOG_INFO, true,
                 "first vehicle auto-center boost applied: fwd=%.2fm/s eb=%.2f gas=%.2f turn=%d meta42=%u profH=%.2f supp=%.2f str=%.2f->%.2f rate=%.2f->%.2f sprK=%.1f->%.1f damp=%.2f->%.2f",
                 snap.forward_speed_mps,
                 eb,
                 snap.smooth_gas,
                 snap.active_gas_turn ? 1 : 0,
                 static_cast<unsigned>(prof.linear_dt),
                 prof.head_scale,
                 supp,
                 orig_str, new_str,
                 orig_rate, new_rate,
                 orig_spr_k, new_spr_k,
                 orig_damp, new_damp);
    } else if (g_cfg.debug_log.load(std::memory_order_relaxed) && (n % 300u) == 0u) {
        log_line(VISE_LOG_DEBUG, false,
                 "boost frame #%llu: fwd=%.2fm/s eb=%.2f gas=%.2f turn=%d str=%.2f->%.2f rate=%.2f->%.2f sprK=%.1f->%.1f",
                 static_cast<unsigned long long>(n),
                 snap.forward_speed_mps,
                 eb,
                 snap.smooth_gas,
                 snap.active_gas_turn ? 1 : 0,
                 orig_str, new_str,
                 orig_rate, new_rate,
                 orig_spr_k, new_spr_k);
    }
}

// ---- Script tick (strict driving state gate + hygiene + optional hotkey) ----------------------

void VISE_CALL on_script_tick(void* /*user_data*/, double /*dt*/)
{
    ScopedTickCall tick_guard{};
    if (g_shutting_down.load(std::memory_order_acquire)) {
        return;
    }

    const uint64_t now_ms = GetTickCount64();

    // Poll optional live toggle hotkey (~20 Hz, strictly foreground-gated; disabled when ToggleKey=NONE).
    const int vk = g_cfg.toggle_vk.load(std::memory_order_relaxed);
    if (vk > 0 && (now_ms - g_last_key_poll_ms) >= 50u) {
        g_last_key_poll_ms = now_ms;
        const bool down = is_game_foreground() && ((GetAsyncKeyState(vk) & 0x8000) != 0);
        if (down && !g_toggle_was_down) {
            const bool next = !g_cfg.enabled.load(std::memory_order_relaxed);
            g_cfg.enabled.store(next, std::memory_order_relaxed);
            log_line(VISE_LOG_INFO, true, "toggled %s via hotkey (vk=0x%02X)",
                     next ? "ON" : "OFF", vk);
            if (!next) {
                invalidate_drive_state(false);
            }
        }
        g_toggle_was_down = down;
    }

    if (!g_cfg.enabled.load(std::memory_order_relaxed)) {
        invalidate_drive_state(false);
        return;
    }

    // Periodic 300s changed-only counter summary (survives TerminateProcess exits).
    static uint64_t s_last_summary_ms = 0u;
    static uint64_t s_last_sum_total  = 0u;
    if (s_last_summary_ms == 0u) {
        s_last_summary_ms = now_ms;
    } else if ((now_ms - s_last_summary_ms) >= 300000u) {
        s_last_summary_ms = now_ms;
        const uint64_t bf = g_boosted_frames.load(std::memory_order_relaxed);
        const uint64_t sr = g_supp_ramps.load(std::memory_order_relaxed);
        const uint64_t ph = g_post_look_holds.load(std::memory_order_relaxed);
        const uint64_t cc = g_cooldown_clamps.load(std::memory_order_relaxed);
        const uint64_t ml = g_manual_look_skips.load(std::memory_order_relaxed);
        const uint64_t dr = g_drift_skips.load(std::memory_order_relaxed);
        const uint64_t tw = g_active_gas_turn_wakes.load(std::memory_order_relaxed);
        const uint64_t ld = g_linear_dt_frames.load(std::memory_order_relaxed);
        const uint64_t tot = bf + sr + ph + cc + ml + dr + tw + ld;
        if (tot != s_last_sum_total) {
            s_last_sum_total = tot;
            log_line(VISE_LOG_INFO, false,
                     "periodic summary: boosted=%llu post_holds=%llu supp_ramps=%llu cooldown_clamps=%llu turn_wakes=%llu manual_skips=%llu drift_ignored=%llu linear_dt=%llu",
                     static_cast<unsigned long long>(bf),
                     static_cast<unsigned long long>(ph),
                     static_cast<unsigned long long>(sr),
                     static_cast<unsigned long long>(cc),
                     static_cast<unsigned long long>(tw),
                     static_cast<unsigned long long>(ml),
                     static_cast<unsigned long long>(dr),
                     static_cast<unsigned long long>(ld));
        }
    }

    // Pace loading/settle polling at 20 Hz and stay completely off the Story Mode load-handoff
    // frame & fade-in transition with zero cold gameplay natives while remaining fail-closed.
    const bool in_load_or_settle =
        g_was_loading || (g_loading_settle_until_ms != 0u && now_ms < g_loading_settle_until_ms);
    if (in_load_or_settle) {
        if (g_last_load_poll_ms != 0u && now_ms >= g_last_load_poll_ms &&
            (now_ms - g_last_load_poll_ms) < kLoadingTickIntervalMs) {
            return;
        }
        g_last_load_poll_ms = now_ms;
    }

    if (g_loading_settle_until_ms != 0u && now_ms < g_loading_settle_until_ms) {
        return;
    }

    // Rule 4: loading screen, cutscene, and protagonist-switch hygiene (fail-closed fallbacks).
    if (invoke_bool_0(kNatIsLoadingScreenActive, true)) {
        g_was_loading = true;
        g_loading_settle_until_ms = 0u;
        g_last_load_poll_ms = now_ms;
        if (!g_loading_reset_done) {
            invalidate_drive_state(true);
            g_reverse_until_ms = 0u;
            g_loading_reset_done = true;
        }
        return;
    }
    if (g_was_loading) {
        g_was_loading = false;
        g_loading_settle_until_ms = now_ms + kPostLoadingSettleMs;
        g_last_load_poll_ms = now_ms;
        return;
    }
    g_loading_settle_until_ms = 0u;
    g_loading_reset_done = false;

    if (invoke_bool_0(kNatIsCutscenePlaying, true) ||
        invoke_bool_0(kNatIsPlayerSwitchInProgress, true)) {
        invalidate_drive_state(true);
        g_reverse_until_ms = 0u;
        return;
    }

    const int32_t player_idx = invoke_i32_0(kNatGetPlayerIndex, -1);
    if (player_idx < 0 || !invoke_bool_i32(kNatIsPlayerPlaying, player_idx, false)) {
        invalidate_drive_state(true);
        return;
    }

    const bool dbg = g_cfg.debug_log.load(std::memory_order_relaxed);
    static uint64_t s_last_diag_ms = 0u;
    const bool log_diag_now = dbg && (s_last_diag_ms == 0u || (now_ms - s_last_diag_ms) >= 1500u);

    const vise::NativeHandle ped = invoke_handle_0(kNatPlayerPedId);
    if (!ped.valid() ||
        !invoke_bool_handle(kNatDoesEntityExist, ped, false) ||
        invoke_bool_handle(kNatIsEntityDead, ped, true)) {
        invalidate_drive_state(true);
        return;
    }

    const vise::NativeHandle veh = invoke_handle_hb(kNatGetVehiclePedIsUsing, ped, false);
    if (!veh.valid() || !invoke_bool_handle(kNatDoesEntityExist, veh, false)) {
        if (log_diag_now) {
            s_last_diag_ms = now_ms;
            log_line(VISE_LOG_DEBUG, false,
                     "diag(on-foot): sup=%llu ori=%llu notElig=%llu boost=%llu",
                     static_cast<unsigned long long>(g_diag_sup_calls.load(std::memory_order_relaxed)),
                     static_cast<unsigned long long>(g_diag_ori_calls.load(std::memory_order_relaxed)),
                     static_cast<unsigned long long>(g_diag_ori_not_elig.load(std::memory_order_relaxed)),
                     static_cast<unsigned long long>(g_boosted_frames.load(std::memory_order_relaxed)));
        }
        invalidate_drive_state(true);
        g_reverse_until_ms = 0u;
        return;
    }

    const vise::NativeHandle driver = invoke_handle_hi32(kNatGetPedInVehicleSeat, veh, -1);
    if (!driver.valid() || !same_handle(driver, ped)) {
        invalidate_drive_state(true);
        return;
    }

    // Must be rendering the third-person gameplay camera while driving (automatically excludes
    // Photo Mode, SimpleCamera script cams, cutscenes, first-person, aiming, look-behind,
    // cinematic hood/orbit cams, and scripted hint cams).
    const bool gcam    = invoke_bool_0(kNatIsGameplayCamRendering, false);
    const bool fp_full = invoke_bool_0(kNatIsFullFirstPersonMode, true);
    const bool fp_act  = invoke_bool_3b(kNatIsFirstPersonCamActive, true, false, true, true);
    const bool aim_cam = invoke_bool_0(kNatIsAimCamActive, true);
    const bool behind  = invoke_bool_0(kNatIsCamLookingBehind, true);
    const bool cine    = invoke_bool_0(kNatIsCinematicCamRendering, true);
    const bool hint    = invoke_bool_0(kNatIsGameplayHintActive, true);
    const bool freeaim = invoke_bool_i32(kNatIsPlayerFreeAiming, player_idx, true);
    const bool driveby = invoke_bool_handle(kNatIsPedDoingDriveby, ped, true);
    const bool model_ok = is_vehicle_model_allowed(veh);

    vise::Vec3 local_vel{};
    const bool vel_ok = invoke_vec3_hb(kNatGetEntitySpeedVector, veh, true, local_vel);

    // Read real vehicle steering angle, yaw angular velocity, and CVehicleControl throttle.
    float throttle_val = 0.0f;
    const bool thr_ok = read_vehicle_throttle_safe(veh, throttle_val);
    float steer_rad = 0.0f;
    const bool steer_ok = invoke_f32_h(kNatGetVehicleSteeringAngle, veh, steer_rad);
    vise::Vec3 rot_vel{};
    const bool rot_ok = invoke_vec3_h(kNatGetEntityRotVelocity, veh, rot_vel);

    float dt_s = 1.0f / 60.0f;
    if (g_last_tick_ms > 0u && now_ms > g_last_tick_ms) {
        dt_s = std::clamp(static_cast<float>(now_ms - g_last_tick_ms) * 0.001f, 0.001f, 0.100f);
    }
    g_last_tick_ms = now_ms;

    const float gas_raw = thr_ok ? smoothstep01(0.05f, 0.25f, throttle_val) : 0.0f;
    const float tau_s = (gas_raw > g_smooth_gas)
        ? g_cfg.throttle_attack_tau_sec.load(std::memory_order_relaxed)
        : g_cfg.throttle_release_tau_sec.load(std::memory_order_relaxed);
    const float alpha = 1.0f - std::exp(-dt_s / std::max(tau_s, 0.005f));
    g_smooth_gas = std::clamp(g_smooth_gas + (gas_raw - g_smooth_gas) * alpha, 0.0f, 1.0f);

    const float steer_thresh = g_cfg.steer_wake_threshold_rad.load(std::memory_order_relaxed);
    const float yaw_thresh   = g_cfg.yaw_rate_wake_threshold_rps.load(std::memory_order_relaxed);
    const bool  pressing_gas = (thr_ok && throttle_val >= kGasActiveThreshold) || (g_smooth_gas >= 0.20f);
    const bool  turning_now  = (steer_ok && std::fabs(steer_rad) >= steer_thresh) ||
                               (rot_ok && std::fabs(rot_vel.z) >= yaw_thresh);
    const bool  active_gas_turn = pressing_gas && turning_now;

    if (log_diag_now) {
        s_last_diag_ms = now_ms;
        const uint64_t mdl = invoke_u64_handle(kNatGetEntityModel, veh);
        log_line(VISE_LOG_DEBUG, false,
                 "diag(driver): gcam=%d fpFull=%d fpAct=%d aim=%d beh=%d cine=%d hint=%d faim=%d dby=%d mdl=0x%llX(ok=%d) velOk=%d(%.2f,%.2f,%.2f) thr=%d(%.2f,sg=%.2f) str=%d(%.2f) yaw=%d(%.2f) turn=%d | sup=%llu ori=%llu(elig=%llu dir=%llu orb=%llu prof=%llu(cnt=%u) suppHi=%llu(s=%.2f,h=%.2f) man=%llu/%llu drift=%llu hold=%llu wake=%llu clamp=%llu ramp=%llu rev=%d ptr=%llu wr=%llu boost=%llu)",
                 gcam ? 1 : 0, fp_full ? 1 : 0, fp_act ? 1 : 0,
                 aim_cam ? 1 : 0, behind ? 1 : 0, cine ? 1 : 0, hint ? 1 : 0,
                 freeaim ? 1 : 0, driveby ? 1 : 0,
                 static_cast<unsigned long long>(mdl), model_ok ? 1 : 0,
                 vel_ok ? 1 : 0, local_vel.x, local_vel.y, local_vel.z,
                 thr_ok ? 1 : 0, throttle_val, g_smooth_gas,
                 steer_ok ? 1 : 0, steer_rad,
                 rot_ok ? 1 : 0, rot_vel.z,
                 active_gas_turn ? 1 : 0,
                 static_cast<unsigned long long>(g_diag_sup_calls.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(g_diag_ori_calls.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(g_diag_ori_not_elig.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(g_diag_ori_not_dir.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(g_diag_ori_orbit_lock.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(g_diag_ori_prof_fail.load(std::memory_order_relaxed)),
                 static_cast<unsigned>(g_diag_last_prof_cnt.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(g_diag_ori_supp_high.load(std::memory_order_relaxed)),
                 g_diag_last_supp.load(std::memory_order_relaxed),
                 g_diag_last_hscale.load(std::memory_order_relaxed),
                 static_cast<unsigned long long>(g_manual_look_skips.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(g_diag_ori_manual.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(g_drift_skips.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(g_post_look_holds.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(g_active_gas_turn_wakes.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(g_cooldown_clamps.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(g_supp_ramps.load(std::memory_order_relaxed)),
                 (now_ms < g_reverse_until_ms || local_vel.y < kReverseThresholdMps) ? 1 : 0,
                 static_cast<unsigned long long>(g_diag_ori_ptr_fail.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(g_diag_ori_write_fail.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(g_boosted_frames.load(std::memory_order_relaxed)));
    }

    if (!gcam || fp_full || fp_act || aim_cam || behind || cine || hint || freeaim || driveby ||
        !model_ok || !vel_ok) {
        invalidate_drive_state(false);
        return;
    }

    const float fwd_mps = local_vel.y;
    if (fwd_mps < kReverseThresholdMps) {
        const int cool_ms = g_cfg.reverse_cooldown_ms.load(std::memory_order_relaxed);
        g_reverse_until_ms = now_ms + static_cast<uint64_t>(std::max(0, cool_ms));
        g_smooth_gas = 0.0f;
        invalidate_drive_state(false);
        return;
    }

    if (now_ms < g_reverse_until_ms) {
        invalidate_drive_state(false);
        return;
    }

    const float min_spd    = g_cfg.min_forward_speed_mps.load(std::memory_order_relaxed);
    const float full_spd   = g_cfg.full_follow_speed_mps.load(std::memory_order_relaxed);
    const float launch_min = g_cfg.launch_min_forward_speed_mps.load(std::memory_order_relaxed);
    const float launch_ful = g_cfg.launch_full_forward_speed_mps.load(std::memory_order_relaxed);
    const float coast_scl  = g_cfg.coast_boost_scale.load(std::memory_order_relaxed);

    const float coast_f = smoothstep01(min_spd, full_spd, fwd_mps) * coast_scl;
    const float gas_f   = smoothstep01(launch_min, launch_ful, fwd_mps);
    const float effective_boost = std::clamp(coast_f + g_smooth_gas * (gas_f - coast_f), 0.0f, 1.0f);

    if (effective_boost <= 0.0001f) {
        invalidate_drive_state(false);
        return;
    }

    uint16_t flags = 0u;
    if (active_gas_turn) flags |= kSnapFlagActiveGasTurn;
    if (pressing_gas)    flags |= kSnapFlagPressingGas;
    if (turning_now)     flags |= kSnapFlagTurningNow;
    publish_drive_state(fwd_mps, effective_boost, g_smooth_gas, flags);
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
    invalidate_drive_state(true);

    if (vise_handle_valid(g_tick_handle)) {
        (void)g_host.unregister_tick(g_tick_handle);
        g_tick_handle = {};
    }

    bool all_unregistered = true;
    all_unregistered &= unregister_hook_with_retry("AutoCenterHelper::UpdateOrientation", g_hook_update_orientation);
    all_unregistered &= unregister_hook_with_retry("AutoCenterHelper::UpdateSuppression", g_hook_update_suppression);

    // Brief grace period to close prologue-preemption window, then quiesce hooks & ticks.
    Sleep(2);
    for (int i = 0; i < 100 &&
         (g_active_hook_calls.load(std::memory_order_acquire) > 0u ||
          g_active_tick_calls.load(std::memory_order_acquire) > 0u); ++i) {
        Sleep(1);
    }

    const bool drained = (g_active_hook_calls.load(std::memory_order_acquire) == 0u &&
                          g_active_tick_calls.load(std::memory_order_acquire) == 0u);
    // Per vise.h:332, preserve g_orig_* trampolines whenever ANY hook failed to unregister so
    // still-attached detours always forward cleanly to vanilla instead of dropping camera calls.
    if (all_unregistered && drained) {
        g_orig_update_suppression.store(nullptr, std::memory_order_release);
        g_orig_update_orientation.store(nullptr, std::memory_order_release);
        std::atomic_ref<UpdateSuppressionFn>(g_orig_update_suppression_raw).store(nullptr, std::memory_order_release);
        std::atomic_ref<UpdateOrientationFn>(g_orig_update_orientation_raw).store(nullptr, std::memory_order_release);
        g_is_manual_look.store(nullptr, std::memory_order_release);
        g_get_time_ms.store(nullptr, std::memory_order_release);
        g_get_active_director.store(nullptr, std::memory_order_release);
        g_get_gameplay_director.store(nullptr, std::memory_order_release);
        g_get_cam_global_flags.store(nullptr, std::memory_order_release);
        g_get_active_control.store(nullptr, std::memory_order_release);
        g_control_get_entry.store(nullptr, std::memory_order_release);
        g_control_get_input.store(nullptr, std::memory_order_release);
        g_control_read_axis.store(nullptr, std::memory_order_release);
        g_resolve_vehicle.store(nullptr, std::memory_order_release);
        g_get_vehicle_control.store(nullptr, std::memory_order_release);
        g_get_vehicle_throttle.store(nullptr, std::memory_order_release);
        g_image_base           = 0;
        g_image_size           = 0;
        g_reverse_until_ms     = 0u;
        g_smooth_gas              = 0.0f;
        g_last_tick_ms            = 0u;
        g_last_load_poll_ms       = 0u;
        g_was_loading             = false;
        g_loading_reset_done      = false;
        g_loading_settle_until_ms = 0u;
        g_last_cam_epoch       = 0u;
        g_last_helper_ptr      = nullptr;
        g_last_qpc_tick        = 0;
        g_last_sup_epoch       = 0u;
        g_last_sup_helper      = nullptr;
        g_in_manual_look       = false;
        g_has_recent_look      = false;
        g_look_ramp_started    = false;
        g_last_genuine_look_ms = 0u;
        g_look_ramp_start_ms   = 0u;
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
        g_qpc_freq = freq.QuadPart;
    }

    const std::wstring dir = get_plugin_directory();
    open_log_file(dir + L"AggressiveDriveCam.log");
    log_line(VISE_LOG_INFO, true, "v%s init (VISE ABI %u.%u)",
             kPluginVersion,
             static_cast<unsigned>(host->abi_major),
             static_cast<unsigned>(host->abi_minor));

    load_config(dir + L"AggressiveDriveCam.ini");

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

    g_image_base = img.base_address;
    g_image_size = img.image_size;

    const bool sigs_ok =
        verify_signature("UpdateSuppression",        kRvaUpdateSuppression,        kSigUpdateSuppression) &&
        verify_signature("UpdateOrientation",        kRvaUpdateOrientation,        kSigUpdateOrientation) &&
        verify_signature("IsManualLook",             kRvaIsManualLook,             kSigIsManualLook) &&
        verify_signature("GetTimeMs",                kRvaGetTimeMs,                kSigGetTimeMs) &&
        verify_signature("GetActiveDirector",        kRvaGetActiveDirector,        kSigGetActiveDirector) &&
        verify_signature("GetGameplayDirector",      kRvaGetGameplayDirector,      kSigGetGameplayDirector) &&
        verify_signature("GetCameraGlobalFlags",     kRvaGetCameraGlobalFlags,     kSigGetCameraGlobalFlags) &&
        verify_signature("GetCameraGlobalFlagsBody", kRvaGetCameraGlobalFlagsBody, kSigGetCameraGlobalFlagsBody) &&
        verify_signature("GetActiveControl",         kRvaGetActiveControl,         kSigGetActiveControl) &&
        verify_signature("ControlGetEntry",          kRvaControlGetEntry,          kSigControlGetEntry) &&
        verify_signature("ControlGetInput",          kRvaControlGetInput,          kSigControlGetInput) &&
        verify_signature("ControlReadAxis",          kRvaControlReadAxis,          kSigControlReadAxis) &&
        verify_signature("ResolveVehicle",           kRvaResolveVehicle,           kSigResolveVehicle) &&
        verify_signature("GetVehicleControl",        kRvaGetVehicleControl,        kSigGetVehicleControl) &&
        verify_signature("GetVehicleThrottle",       kRvaGetVehicleThrottle,       kSigGetVehicleThrottle);
    if (!sigs_ok) {
        rollback_registrations();
        return VISE_OK;
    }

    g_shutting_down.store(false, std::memory_order_release);
    g_is_manual_look.store(reinterpret_cast<IsManualLookFn>(g_image_base + kRvaIsManualLook), std::memory_order_release);
    g_get_time_ms.store(reinterpret_cast<GetTimeMsFn>(g_image_base + kRvaGetTimeMs), std::memory_order_release);
    g_get_active_director.store(reinterpret_cast<GetActiveDirectorFn>(g_image_base + kRvaGetActiveDirector), std::memory_order_release);
    g_get_gameplay_director.store(reinterpret_cast<GetGameplayDirectorFn>(g_image_base + kRvaGetGameplayDirector), std::memory_order_release);
    g_get_cam_global_flags.store(reinterpret_cast<GetCameraGlobalFlagsFn>(g_image_base + kRvaGetCameraGlobalFlags), std::memory_order_release);
    g_get_active_control.store(reinterpret_cast<GetActiveControlFn>(g_image_base + kRvaGetActiveControl), std::memory_order_release);
    g_control_get_entry.store(reinterpret_cast<ControlGetEntryFn>(g_image_base + kRvaControlGetEntry), std::memory_order_release);
    g_control_get_input.store(reinterpret_cast<ControlGetInputFn>(g_image_base + kRvaControlGetInput), std::memory_order_release);
    g_control_read_axis.store(reinterpret_cast<ControlReadAxisFn>(g_image_base + kRvaControlReadAxis), std::memory_order_release);
    g_resolve_vehicle.store(reinterpret_cast<ResolveVehicleFn>(g_image_base + kRvaResolveVehicle), std::memory_order_release);
    g_get_vehicle_control.store(reinterpret_cast<GetVehicleControlFn>(g_image_base + kRvaGetVehicleControl), std::memory_order_release);
    g_get_vehicle_throttle.store(reinterpret_cast<GetVehicleThrottleFn>(g_image_base + kRvaGetVehicleThrottle), std::memory_order_release);

    auto st = api.register_hook<void(__fastcall)(void*)>(
        kRvaUpdateSuppression, &detour_update_suppression, &g_orig_update_suppression_raw, &g_hook_update_suppression,
        std::span<const uint8_t>(kSigUpdateSuppression));
    if (st != VISE_OK) {
        log_line(VISE_LOG_WARN, true, "register_hook(UpdateSuppression 0x%llX) failed (%s) — rolling back",
                 kRvaUpdateSuppression, vise_status_name(st));
        rollback_registrations();
        return VISE_OK;
    }
    g_orig_update_suppression.store(g_orig_update_suppression_raw, std::memory_order_release);

    st = api.register_hook<void(__fastcall)(void*)>(
        kRvaUpdateOrientation, &detour_update_orientation, &g_orig_update_orientation_raw, &g_hook_update_orientation,
        std::span<const uint8_t>(kSigUpdateOrientation));
    if (st != VISE_OK) {
        log_line(VISE_LOG_WARN, true, "register_hook(UpdateOrientation 0x%llX) failed (%s) — rolling back",
                 kRvaUpdateOrientation, vise_status_name(st));
        rollback_registrations();
        return VISE_OK;
    }
    g_orig_update_orientation.store(g_orig_update_orientation_raw, std::memory_order_release);

    st = api.register_tick(&on_script_tick, nullptr, &g_tick_handle);
    if (st != VISE_OK) {
        log_line(VISE_LOG_WARN, true, "register_tick failed (%s) — rolling back", vise_status_name(st));
        rollback_registrations();
        return VISE_OK;
    }

    log_line(VISE_LOG_INFO, true,
             "hooked 2/2 vehicle auto-center hooks (UpdateSuppression=0x%08llX #%u UpdateOrientation=0x%08llX #%u) + tick #%u (speed_mult=%.2fx min_k=%.1f full_mps=%.1f bikes=%d boats=%d, zero DX12 hooks)",
             kRvaUpdateSuppression, g_hook_update_suppression.id,
             kRvaUpdateOrientation, g_hook_update_orientation.id,
             g_tick_handle.id,
             g_cfg.follow_speed_mult.load(std::memory_order_relaxed),
             g_cfg.min_heading_spring_k.load(std::memory_order_relaxed),
             g_cfg.full_follow_speed_mps.load(std::memory_order_relaxed),
             g_cfg.apply_to_bikes.load(std::memory_order_relaxed) ? 1 : 0,
             g_cfg.apply_to_boats.load(std::memory_order_relaxed) ? 1 : 0);
    return VISE_OK;
}

VISE_PLUGIN_SHUTDOWN(const vise_host_api_v1* host)
{
    if (g_host.get() != host)
        return;

    const bool had_hooks = vise_handle_valid(g_hook_update_suppression) ||
                           vise_handle_valid(g_hook_update_orientation) ||
                           vise_handle_valid(g_tick_handle);
    if (had_hooks) {
        log_line(VISE_LOG_INFO, true,
                 "shutdown: unregistering 2 hooks & tick (boosted_frames=%llu linear_dt_frames=%llu post_holds=%llu supp_ramps=%llu cooldown_clamps=%llu turn_wakes=%llu manual_look_skips=%llu drift_ignored=%llu)",
                 static_cast<unsigned long long>(g_boosted_frames.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(g_linear_dt_frames.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(g_post_look_holds.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(g_supp_ramps.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(g_cooldown_clamps.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(g_active_gas_turn_wakes.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(g_manual_look_skips.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(g_drift_skips.load(std::memory_order_relaxed)));
    } else {
        log_line(VISE_LOG_INFO, true, "shutdown: inert (no active hooks)");
    }

    if (rollback_registrations()) {
        g_host = vise::Host(nullptr);
    }
    close_log_file();
}
