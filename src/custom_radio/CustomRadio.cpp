// CustomRadio.cpp — First-party VISE ABI 1.6+ plugin for GTA VI 1.0.2.1 (Wishlist #23)
//
// Modular, real-time-safe custom radio song injector for GTA VI (1.0.2.1):
//   - Drop audio files (.mp3, .wav, .flac, .m4a, .aac, .wma, .ogg, .opus) into per-station
//     folders under <InstallRoot>\vise-mods\custom-radio\stations\<station_slug>\ (survives
//     VODKA bin\ upgrades!) across all 24 GTA VI stations, plus optional stations\custom\
//     (automatically disabled when empty).
//   - Auto-parses "Artist - Title.ext" from filenames with optional per-station tracks.ini
//     overrides (artist, title, gain_db, weight, slot, enabled).
//   - Binary-verified 1.0.2.1 hooks (4 VISE ABI 1.6+ hooks + VISE::_SET_TEXT_LABEL native API,
//     zero DX12 hooks, zero overlay, zero collision with VISE's built-in CText::FindEntry hook):
//       1. audWavePlayer::GenerateFrame          (RVA 0x00034EB0, VT_WAVE_PLAYER 0x065F4E20 slot 0)
//          Replaces the 256-sample 48 kHz float32 planar mix buffers ONLY for the sticky primary
//          audWavePlayer* on the active radio WP_SOUND_ID ([wp+0x34]), silencing concurrent
//          overlapping wave players (vanilla crossfade tracks, DJ speech, stems) so zero +6 dB
//          summation or speech-bus EQ jumps occur, reading from a lock-free double-banked SPSC
//          ring buffer fed by a background Media Foundation + WAV decoder thread (ZERO locks,
//          ZERO heap allocations, ZERO file I/O on the real-time audio thread). Applies post-limiter
//          +WP_HEADROOM ([wp+0xEC], clamped [-2,+12] dB) pre-compensation to cancel downstream
//          audEnvironmentSound 10^(-headroom_dB/20) attenuation while preserving 3D car
//          spatialization, cabin/door muffling, radio volume slider, pause/cutscene/dialogue
//          ducking, and smooth 25 ms fade-in/out ramps.
//       2. FindEntityRadioSongText               (RVA 0x04C0BBD0)
//       3. FindEntityRadioArtistText             (RVA 0x04C0BD00)
//          Paired with VISE::_SET_TEXT_LABEL / VISE::_CLEAR_TEXT_LABEL (resolved dynamically via
//          VISE host API) to display the custom song Title & Artist natively on the Radio Wheel
//          HUD while passing 100% of vanilla text lookups & non-player radios straight through.
//       4. TrackType1::ApplyTransitionMixParams  (RVA 0x00E0F930, VT_TrackType1 0x061DA120 +0xA8)
//          Substitutes neutral unity RadioTrackMixParams (0 dB volume, bypassed HPF/LPF/EQ) ONLY
//          for the active custom radio WP_SOUND_ID so underlying streaming music track outro/intro
//          crossfades and filter sweeps never dip or muffle custom songs mid-playback.
//       5. TrackType3::GetDuckingDb              (RVA 0x00B18800, called from TrackType1::ApplyMix)
//          Returns 0.0 dB ONLY for the active custom radio WP_SOUND_ID so underlying vanilla DJ
//          talkover ducking ([TrackType3+0x130]) never dips custom songs mid-playback, while
//          preserving station mute, g_RadioAudioEntity interactive-score fades, user radio volume,
//          3D spatialization/muffling, and pause/cutscene/dialogue ducking 100%.
//   - True vanilla-style live-broadcast station persistence: probes & caches exact track durations
//     asynchronously via Media Foundation (MF_PD_DURATION) + WAV headers and maintains a continuous
//     per-station broadcast clock so tuning away and back (or stepping out & re-entering) resumes
//     the exact same song right at its live broadcast timestamp via decoder seeking.
//   - 100% untouched pass-through when a station folder is empty (zero overhead, zero audio or
//     HUD mutation). Zero new hotkeys by default (ToggleKey=NONE), zero network calls, zero
//     save writes, clean shutdown & Media Foundation teardown on VISE_PLUGIN_SHUTDOWN.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <vise.hpp>

#include "AudioStreamer.hpp"
#include "BroadcastClock.hpp"
#include "HudLabelPool.hpp"
#include "MixFramePacer.hpp"
#include "RingBuffer.hpp"
#include "StationCatalog.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <span>
#include <share.h>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

namespace {

using namespace custom_radio;

constexpr const char* kPluginName    = "CustomRadio";
constexpr const char* kPluginVersion = "2.2.0";
constexpr const char* kPluginAuthor  = "gta6-mods";

// Verified GTA VI 1.0.2.1 (game_scarlett_master.exe) PE identity.
constexpr uint32_t kExpectedCoffTimestamp = 0x6AF783D4u;
constexpr uint64_t kExpectedImageSize     = 184995840ull; // 0x0B06D000

// Verified hook RVAs (1.0.2.1).
// Note: VISE itself hooks CText::FindEntry (0x037580D0) to power VISE::_SET_TEXT_LABEL /
// VISE::_CLEAR_TEXT_LABEL, so CustomRadio uses VISE's native text-label override API instead
// of double-hooking 0x037580D0.
constexpr uint64_t kRvaWavePlayerGenerate        = 0x00034EB0ull; // bool(void* wavePlayer)
constexpr uint64_t kRvaFindEntityRadioSongText   = 0x04C0BBD0ull; // uint32_t(const NativeHandle* entity)
constexpr uint64_t kRvaFindEntityRadioArtistText = 0x04C0BD00ull; // uint32_t(const NativeHandle* entity)
constexpr uint64_t kRvaTrack1ApplyMix            = 0x00E0F930ull; // void(void* trackType1, const RadioTrackMixParams* mixParams)
constexpr uint64_t kRvaTrack3GetDuckingDb        = 0x00B18800ull; // float(void* trackType3Outer)

// Verified helper RVAs & globals (1.0.2.1).
constexpr uint64_t kRvaVtWavePlayer         = 0x065F4E20ull; // audWavePlayer vtable (slot 0 = GenerateFrame, slot 14 = GetHeadroom)
constexpr uint64_t kRvaWavePlayerGetHeadrm  = 0x00358BB0ull; // float(void* wp) -> [rcx+0xEC]
constexpr uint64_t kRvaVtTrackType1         = 0x061DA120ull; // streaming music TrackType1 vtable (+0x58 Update, +0x88 GetPlayTime, +0xA8 ApplyTransitionMixParams)
constexpr uint64_t kRvaTrack1Update         = 0x00126F60ull; // slot 11 (+0x58)
constexpr uint64_t kRvaTrack1GetTime        = 0x051D3B90ull; // slot 17 (+0x88)
constexpr uint64_t kRvaGetPlayerRadioSlot   = 0x04FD4560ull; // void*(void* radioAudioEntity)
constexpr uint64_t kRvaResolveEntityHandle  = 0x00350170ull; // CEntity*(const NativeHandle* handle)
constexpr uint64_t kRvaGetEntityRadioSlot   = 0x01BE5130ull; // audRadioSlot*(CEntity* entity)
constexpr uint64_t kRvaGetCurrentTrack      = 0x05103000ull; // jmp -> 0x05103030: void*(void* radioStation)
constexpr uint64_t kRvaGetCurrentTrackBody  = 0x05103030ull;
constexpr uint64_t kRvaGetTrackTextId       = 0x02462C30ull; // uint32_t(void* radioTrack)
constexpr uint64_t kRvaAudioLock            = 0x00004B40ull; // void(void* csToken)
constexpr uint64_t kRvaAudioUnlock          = 0x04D9DAB0ull; // void(void* csToken)
constexpr uint64_t kRvaMixBufManagerPtr     = 0x0A923120ull; // void** -> [+0x28] = float* mixBufBase
constexpr uint64_t kRvaAudioMixerPtr        = 0x0A924088ull; // void** -> g_AudioMixer ([+0x1548] = uint32_t m_NumMixFrames)
constexpr uint64_t kRvaRadioAudioEntityPtr  = 0x0AB5CDF8ull; // void** -> g_RadioAudioEntity
constexpr uint64_t kRvaAudioScriptLock      = 0x0AAD44E0ull; // sysCriticalSectionToken g_AudioScriptLock

// Verified instruction sites proving g_AudioMixer (+0x1548) increments strictly once per 5.333ms mix tick.
constexpr uint64_t kRvaGenerateFrameReadMix = 0x00035870ull; // mov rax, [g_AudioMixer]; mov edx, [rax+0x1548]
constexpr uint64_t kRvaMixBuffersIncFrame   = 0x006D9128ull; // inc dword ptr [rsi+0x1548]

// Verified struct offsets (1.0.2.1).
constexpr size_t kOffWpMixBufIds         = 0x0008u; // uint16_t[4] mixBufIndex per channel (0xFFFF = unused)
constexpr size_t kOffWpSoundId           = 0x0034u; // uint16_t WP_SOUND_ID (station audSyncId, matches [track->sync+0x08])
constexpr size_t kOffWpNumChannels       = 0x0078u; // uint16_t channel count (1=mono, 2=stereo)
constexpr size_t kOffWpHeadroomDb        = 0x00ECu; // float WP_HEADROOM (dB, from waveHeader+0x0A * 0.01f)
constexpr size_t kOffMixMgrBufBase       = 0x0028u; // float* base pointer of 256-float mix buffers
constexpr size_t kOffAudioMixerNumFrames = 0x1548u; // uint32_t m_NumMixFrames (incremented once per 256-sample tick)

constexpr size_t kOffSlotStationPtr      = 0x01C0u; // audRadioStation* tuned station on player radio slot
constexpr size_t kOffSlotRadioIsOn       = 0x03D7u; // uint8_t radio power state on player radio slot
constexpr size_t kOffStationMetaPtr      = 0x0360u; // station metadata object -> [+0x08] = uint32_t stationHash
constexpr size_t kOffMetaNameHash        = 0x0008u; // uint32_t JOAAT hash in audio metadata object
constexpr size_t kOffTrackSyncPtr        = 0x0078u; // TrackType1/inner sync object -> [+0x08] = uint16_t soundId
constexpr size_t kOffTrack3OuterSyncPtr  = 0x0088u; // TrackType3 outer (+0x10 inner + 0x78) -> sync object
constexpr size_t kOffTrackSyncSoundId    = 0x0008u; // uint16_t soundId matching WP_SOUND_ID
constexpr size_t kOffTrack1MixVolDb      = 0x0210u; // TrackType1 cached RadioTrackMixParams.volume_db (+0x110 + 0x100)
constexpr size_t kOffTrackSoundMetaPtr   = 0x02F8u; // track sound metadata object -> [+0x08] = uint32_t trackSoundHash

// Exact 16-byte prologues verified against 1.0.2.1 game_scarlett_master.exe.
constexpr std::array<uint8_t, 16> kSigWavePlayerGenerate = {
    0x55, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41,
    0x54, 0x56, 0x57, 0x53, 0x48, 0x81, 0xEC, 0x78
};
constexpr std::array<uint8_t, 16> kSigFindEntityRadioSongText = {
    0x56, 0x48, 0x83, 0xEC, 0x50, 0x48, 0x8B, 0x01,
    0x48, 0x8B, 0x49, 0x08, 0x48, 0x89, 0x44, 0x24
};
constexpr std::array<uint8_t, 16> kSigFindEntityRadioArtistText = {
    0x56, 0x48, 0x83, 0xEC, 0x50, 0x48, 0x8B, 0x01,
    0x48, 0x8B, 0x49, 0x08, 0x48, 0x89, 0x44, 0x24
};
// TrackType1::ApplyTransitionMixParams (0x00E0F930): pure AVX copy into [rcx+0x110..+0x245]
constexpr std::array<uint8_t, 16> kSigTrack1ApplyMix = {
    0xC5, 0xFC, 0x10, 0x02, 0xC5, 0xFC, 0x10, 0x4A,
    0x20, 0xC5, 0xFC, 0x11, 0x89, 0x30, 0x01, 0x00
};
// TrackType3::GetDuckingDb (0x00B18800): push rsi; push rdi; sub rsp,38h; vmovapd [rsp+20h],xmm6; mov eax,[rcx+64h]; cmp...
constexpr std::array<uint8_t, 16> kSigTrack3GetDuckingDb = {
    0x56, 0x57, 0x48, 0x83, 0xEC, 0x38, 0xC5, 0xF9,
    0x29, 0x74, 0x24, 0x20, 0x8B, 0x41, 0x64, 0x83
};
constexpr std::array<uint8_t, 16> kSigGetPlayerRadioSlot = {
    0x56, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x89, 0xCE,
    0x8B, 0x89, 0xA0, 0x0F, 0x00, 0x00, 0x48, 0x8B
};
constexpr std::array<uint8_t, 16> kSigResolveEntityHandle = {
    0x56, 0x48, 0x83, 0xEC, 0x20, 0xE8, 0x56, 0x71,
    0x0E, 0x00, 0x48, 0x85, 0xC0, 0x74, 0x1E, 0x48
};
constexpr std::array<uint8_t, 16> kSigGetEntityRadioSlot = {
    0x0F, 0xB6, 0x41, 0x30, 0x49, 0x89, 0xC8, 0x83,
    0xF8, 0x02, 0x75, 0x08, 0x4C, 0x89, 0xC1, 0xE9
};
constexpr std::array<uint8_t, 5> kSigGetCurrentTrackTramp = {
    0xE9, 0x2B, 0x00, 0x00, 0x00
};
// Pre-TLS prologue (11 bytes before Xbox gs:[0x58] TLS load, which VODKA redirects at load time).
constexpr std::array<uint8_t, 11> kSigGetCurrentTrackBody = {
    0x56, 0x48, 0x83, 0xEC, 0x30, 0x8B, 0x05, 0xF1, 0x5A, 0xD0, 0x01
};
constexpr std::array<uint8_t, 16> kSigGetTrackTextId = {
    0x56, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0x01,
    0x48, 0x89, 0xCE, 0xFF, 0x90, 0x88, 0x00, 0x00
};
constexpr std::array<uint8_t, 16> kSigAudioLock = {
    0x41, 0x57, 0x41, 0x56, 0x56, 0x57, 0x55, 0x53,
    0x48, 0x83, 0xEC, 0x28, 0x8B, 0x69, 0x1C, 0x48
};
constexpr std::array<uint8_t, 16> kSigAudioUnlock = {
    0x48, 0x8B, 0x01, 0xFF, 0x49, 0x10, 0x75, 0x2A,
    0x49, 0xB8, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF
};
// 0x00035870: mov rax, [rip+0x0A8EE811] (g_AudioMixer 0x0A924088); mov edx, [rax+0x1548]
constexpr std::array<uint8_t, 13> kSigGenerateFrameReadMix = {
    0x48, 0x8B, 0x05, 0x11, 0xE8, 0x8E, 0x0A,
    0x8B, 0x90, 0x48, 0x15, 0x00, 0x00
};
// 0x006D9128: inc dword ptr [rsi+0x1548]
constexpr std::array<uint8_t, 6> kSigMixBuffersIncFrame = {
    0xFF, 0x86, 0x48, 0x15, 0x00, 0x00
};

// Verified 1.0.2.1 native hashes (profiles/natives.1.0.2.1.json).
constexpr uint64_t kNatIsLoadingScreenActive    = 0x6F9A64F38E2B40A7ull; // ()->b
constexpr uint64_t kNatIsCutscenePlaying        = 0x5729033625EDA6F2ull; // ()->b
constexpr uint64_t kNatIsPlayerSwitchInProgress = 0xAD6886E212DF34E0ull; // ()->b
constexpr uint64_t kNatGetPlayerIndex           = 0x26A8372BB81C7A4Full; // ()->i32
constexpr uint64_t kNatIsPlayerPlaying          = 0x93551A734004CA67ull; // (i32)->b
constexpr uint64_t kNatPlayerPedId              = 0x6471F11FF69D8A77ull; // ()->h
constexpr uint64_t kNatDoesEntityExist          = 0xD1F0E9882BD42914ull; // (h)->b
constexpr uint64_t kNatGetVehiclePedIsUsing     = 0xE5D157829F6B52FEull; // (h,b)->h
constexpr uint64_t kNatGetEntityRadioIsOn       = 0x2D6C7D8A73506B74ull; // (h,b)->b (arg2=false checks radio_on && vtbl+0x68 audible)
constexpr uint64_t kNatIsRadioRetuning          = 0xB5DEB19A5EAE58C6ull; // ()->b
constexpr uint64_t kNatSkipRadioForward         = 0x71D163DA92244226ull; // ()->void
constexpr uint64_t kNatGetPauseStateFlags       = 0x720E1FEEB8C2F549ull; // ()->i32

using WavePlayerGenerateFn   = uint8_t(__fastcall*)(void* wp);
using FindEntityRadioTextFn  = uint32_t(__fastcall*)(const void* entity_handle_pair);
using RadioTrackApplyMixFn   = void(__fastcall*)(void* radio_track, const RadioTrackMixParams* mix_params);
using Track3GetDuckingDbFn   = float(__fastcall*)(void* track3_outer);
using GetPlayerRadioSlotFn   = void*(__fastcall*)(void* radio_entity);
using ResolveEntityHandleFn  = void*(__fastcall*)(const vise::NativeHandle* handle);
using GetEntityRadioSlotFn   = void*(__fastcall*)(void* entity);
using GetCurrentTrackFn      = void*(__fastcall*)(void* radio_station);
using GetTrackTextIdFn       = uint32_t(__fastcall*)(void* radio_track);
using AudioLockFn            = void(__fastcall*)(void* cs_token);
using AudioUnlockFn          = void(__fastcall*)(void* cs_token);

vise::Host    g_host{};
vise_handle_t g_hook_generate{};
vise_handle_t g_hook_song_text{};
vise_handle_t g_hook_artist_text{};
vise_handle_t g_hook_apply_mix{};
vise_handle_t g_hook_dj_duck{};
vise_handle_t g_tick_handle{};

WavePlayerGenerateFn  g_orig_generate    = nullptr;
FindEntityRadioTextFn g_orig_song_text   = nullptr;
FindEntityRadioTextFn g_orig_artist_text = nullptr;
RadioTrackApplyMixFn  g_orig_apply_mix   = nullptr;
Track3GetDuckingDbFn  g_orig_dj_duck     = nullptr;

constexpr RadioTrackMixParams kNeutralRadioTrackMixParams = make_neutral_radio_track_mix_params();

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

uint64_t g_nat_set_text_label   = 0u; // Resolved dynamically: VISE::_SET_TEXT_LABEL
uint64_t g_nat_clear_text_label = 0u; // Resolved dynamically: VISE::_CLEAR_TEXT_LABEL

GetPlayerRadioSlotFn  g_get_player_radio_slot = nullptr;
ResolveEntityHandleFn g_resolve_entity_handle = nullptr;
GetEntityRadioSlotFn  g_get_entity_radio_slot = nullptr;
GetCurrentTrackFn     g_get_current_track     = nullptr;
GetTrackTextIdFn      g_get_track_text_id     = nullptr;
AudioLockFn           g_audio_lock            = nullptr;
AudioUnlockFn         g_audio_unlock          = nullptr;

uint64_t g_image_base = 0;
uint64_t g_image_size = 0;

// ---- Configuration ----------------------------------------------------------------------------

enum class MixMode : int {
    Weighted     = 0, // Roll CustomTrackChance on each music track start
    Proportional = 1, // Probability = custom_count / (vanilla_estimate + custom_count)
    Replace      = 2, // 100% custom songs on any station that has files
};

struct Config {
    std::atomic<bool>    enabled{true};
    std::atomic<int>     toggle_vk{0};                 // NONE by default
    std::atomic<int>     reload_vk{0};                 // NONE by default
    std::atomic<int>     next_track_vk{0};             // NONE by default
    std::atomic<int>     mix_mode{static_cast<int>(MixMode::Weighted)};
    std::atomic<float>   custom_track_chance{0.50f};   // Used in Weighted mode (0.0..1.0)
    std::atomic<int>     vanilla_track_estimate{35};   // Used in Proportional mode
    std::atomic<bool>    shuffle{true};
    std::atomic<float>   master_gain_db{-3.0f};        // Sits naturally alongside GTA VI's -14 LUFS mix
    std::atomic<bool>    compensate_headroom{true};    // Match native WP_HEADROOM (+0xEC)
    std::atomic<int>     fade_ms{25};                  // Smooth fade-in/out ramp (5..250 ms)
    std::atomic<bool>    replace_dj_chatter{false};    // Keep vanilla DJ intros/commercials by default
    std::atomic<bool>    advance_vanilla_on_end{false};// Disabled by default: SKIP_RADIO_FORWARD (+300s) causes re-stream dead air
    std::atomic<bool>    hud_text_override{true};      // Show custom Artist & Title on native Radio Wheel HUD
    std::atomic<bool>    debug_log{false};
    std::wstring         root_dir_override;            // Optional explicit folder path
    std::string          custom_station_host{"the_vault_radio"};
};

Config g_cfg{};

// ---- Native HUD Song/Artist text override via VISE::_SET_TEXT_LABEL / _CLEAR_TEXT_LABEL -------
// Managed by HudLabelPool (script thread only): maintains >=3 verified global PRD0 radio label
// pairs plus observed live pairs, guaranteeing every custom track returns a hash DISTINCT from
// BOTH the previous custom track AND the underlying vanilla track so the Radio Wheel and
// Now-Playing pop-up banner always re-query CText::FindEntry immediately.
HudLabelPool          g_hud_pool{};

std::atomic<bool>     g_hud_override_active{false};
std::atomic<uint32_t> g_hud_song_hash{0u};
std::atomic<uint32_t> g_hud_artist_hash{0u};
std::atomic<uint32_t> g_last_orig_song_hash{0u};
std::atomic<bool>     g_hud_collision_detected{false};
std::atomic<uint64_t> g_player_ped_lo{0u};
std::atomic<uint64_t> g_player_ped_hi{0u};
std::atomic<uint64_t> g_player_veh_lo{0u};
std::atomic<uint64_t> g_player_veh_hi{0u};
std::atomic<uint64_t> g_prev_veh_lo{0u};
std::atomic<uint64_t> g_prev_veh_hi{0u};

// ---- Shared real-time audio state (script thread publishes -> audio thread consumes) ----------

AudioStreamer g_streamer{};

std::atomic<bool>     g_mixer_active{false};
std::atomic<uint16_t> g_target_sound_id{0xFFFFu};
std::atomic<uint64_t> g_active_track_gen{0u};
std::atomic<float>    g_active_track_gain_db{0.0f};
std::atomic<uint64_t> g_mixer_frames_injected{0u};
std::atomic<uint64_t> g_mixer_secondary_muted{0u};
std::atomic<uint64_t> g_mixer_wp_handoffs{0u};
std::atomic<uint64_t> g_hud_overrides_served{0u};
std::atomic<uint64_t> g_mix_overrides_applied{0u};
std::atomic<uint64_t> g_dj_ducks_blocked{0u};
std::atomic<uint64_t> g_sound_id_handoffs{0u};
std::atomic<uint64_t> g_live_seeks_performed{0u};
std::atomic<float>    g_debug_last_headroom_db{0.0f};

// Audio-thread-only state (NEVER touched from script thread).
MixFramePacer g_pacer{};

// ---- Script-thread-only radio library & playback state ----------------------------------------

constexpr uint64_t kSoundIdGraceMs = 2500u; // Grace period across vanilla track-to-track gaps

struct StationBank {
    std::string             slug;
    std::string             display_name;
    bool                    is_custom_only = false; // True for stations/custom/
    std::vector<TrackEntry> tracks;
    PlaylistSelector        selector;
    StationBroadcastClock   clock;
};

struct DurationProbeResult {
    uint64_t epoch       = 0u;
    size_t   bank_idx    = 0u;
    size_t   track_idx   = 0u;
    uint64_t duration_ms = 0u;
};

// Map from station JOAAT hash -> index in g_station_banks.
std::vector<StationBank>              g_station_banks;
std::unordered_map<uint32_t, size_t>  g_hash_to_bank;
size_t                                g_total_custom_tracks = 0;
uint64_t                              g_library_epoch       = 0u;
std::wstring                          g_resolved_root_dir;

std::mutex                       g_dur_mutex;
std::vector<DurationProbeResult> g_pending_durations;

uint32_t g_last_station_hash         = 0u;
uint32_t g_last_track_sound_hash     = 0u;
uint32_t g_last_track_text_id        = 0u;
bool     g_custom_playing            = false;
bool     g_pending_next_custom       = false;
bool     g_pending_station_tune      = false;
uint64_t g_next_gen                  = 1u;
uint64_t g_playing_gen               = 0u;
size_t   g_playing_bank_idx          = static_cast<size_t>(-1);
size_t   g_playing_track_idx         = static_cast<size_t>(-1);
uint64_t g_sound_id_missing_since_ms = 0u;
uint64_t g_last_player_ped_lo        = 0u;
uint64_t g_last_player_ped_hi        = 0u;
vise::NativeHandle g_last_player_veh{};
bool     g_attached_outside_veh      = false;
uint64_t g_radio_clock_ms            = 0u;
uint64_t g_last_clock_wall_ms        = 0u;
uint64_t g_custom_tracks_started     = 0u;
uint64_t g_last_summary_ms           = 0u;
uint64_t g_last_sum_frames           = 0u;
uint64_t g_last_sum_muted            = 0u;
uint64_t g_last_sum_wp_handoffs      = 0u;
uint64_t g_last_sum_hud              = 0u;
uint64_t g_last_sum_mix_overrides    = 0u;
uint64_t g_last_sum_dj_ducks         = 0u;
uint64_t g_last_sum_seeks            = 0u;
uint64_t g_last_sum_tracks           = 0u;
std::string g_active_hud_title;
std::string g_active_hud_artist;
uint64_t g_last_poll_ms              = 0u;
uint64_t g_last_key_poll_ms          = 0u;
bool     g_toggle_was_down           = false;
bool     g_reload_was_down           = false;
bool     g_next_was_down             = false;
PlaylistSelector g_mix_rng{0xA5A5F0F012345678ull};

std::mutex g_log_mutex;
FILE*      g_log_file = nullptr;

// ---- Logging & string conversion --------------------------------------------------------------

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

std::string wide_to_utf8(const std::wstring& w)
{
    if (w.empty()) return {};
    const int needed = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return {};
    std::string out(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), out.data(), needed, nullptr, nullptr);
    return out;
}

std::wstring utf8_to_wide(std::string_view s)
{
    if (s.empty()) return {};
    const int needed = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (needed <= 0) return {};
    std::wstring out(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), needed);
    return out;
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
    char body[640] = {};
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

// ---- Memory & signature verification ----------------------------------------------------------
// Init-only VirtualQuery check (NEVER call on runtime ticks or hooks; VODKA's sparse VAD tree
// makes each VirtualQuery syscall cost ~3-4 ms).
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

// Zero-syscall runtime SEH safe read helper (<10 ns, zero C++ unwind objects).
inline bool is_canonical_user_addr(uint64_t addr, size_t len) noexcept
{
    if (addr < 0x10000ull || len == 0u || addr > 0x00007FFFFFFFFFFFull) return false;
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

bool verify_vtable_slots()
{
    const uint64_t vt_addr = g_image_base + kRvaVtWavePlayer;
    if (kRvaVtWavePlayer + 15u * 8u > g_image_size || !is_readable_range(vt_addr, 15u * 8u)) {
        log_line(VISE_LOG_WARN, true, "VT_WAVE_PLAYER (0x%llX) unreadable — staying inert", kRvaVtWavePlayer);
        return false;
    }
    const auto* vt = reinterpret_cast<const uint64_t*>(vt_addr);
    const uint64_t expect_slot0  = g_image_base + kRvaWavePlayerGenerate;
    const uint64_t expect_slot14 = g_image_base + kRvaWavePlayerGetHeadrm;
    if (vt[0] != expect_slot0 || vt[14] != expect_slot14) {
        log_line(VISE_LOG_WARN, true,
                 "VT_WAVE_PLAYER slot mismatch (slot0=0x%llX expect=0x%llX slot14=0x%llX expect=0x%llX) — staying inert",
                 vt[0], expect_slot0, vt[14], expect_slot14);
        return false;
    }

    const uint64_t rvt_addr = g_image_base + kRvaVtTrackType1;
    if (kRvaVtTrackType1 + 22u * 8u > g_image_size || !is_readable_range(rvt_addr, 22u * 8u)) {
        log_line(VISE_LOG_WARN, true, "VT_TrackType1 (0x%llX) unreadable — staying inert", kRvaVtTrackType1);
        return false;
    }
    const auto* rvt = reinterpret_cast<const uint64_t*>(rvt_addr);
    const uint64_t expect_rt_update  = g_image_base + kRvaTrack1Update;
    const uint64_t expect_rt_time    = g_image_base + kRvaTrack1GetTime;
    const uint64_t expect_rt_mix     = g_image_base + kRvaTrack1ApplyMix;
    if (rvt[11] != expect_rt_update || rvt[17] != expect_rt_time || rvt[21] != expect_rt_mix) {
        log_line(VISE_LOG_WARN, true,
                 "VT_TrackType1 slot mismatch (+0x58=0x%llX +0x88=0x%llX +0xA8=0x%llX) — staying inert",
                 rvt[11], rvt[17], rvt[21]);
        return false;
    }
    return true;
}

// ---- INI parsing ------------------------------------------------------------------------------

bool parse_bool(std::string_view val, bool fallback)
{
    const std::string u = to_upper_ascii(trim_ascii(val));
    if (u == "1" || u == "TRUE" || u == "YES" || u == "ON")  return true;
    if (u == "0" || u == "FALSE" || u == "NO" || u == "OFF") return false;
    return fallback;
}

float parse_float_clamped(std::string_view val, float fallback, float lo, float hi)
{
    const std::string s = trim_ascii(val);
    if (s.empty()) return fallback;
    char* end = nullptr;
    const float parsed = std::strtof(s.c_str(), &end);
    if (end == s.c_str() || !std::isfinite(parsed)) return fallback;
    return std::clamp(parsed, lo, hi);
}

int parse_int_clamped(std::string_view val, int fallback, int lo, int hi)
{
    const std::string s = trim_ascii(val);
    if (s.empty()) return fallback;
    char* end = nullptr;
    const long parsed = std::strtol(s.c_str(), &end, 10);
    if (end == s.c_str()) return fallback;
    return static_cast<int>(std::clamp<long>(parsed, lo, hi));
}

int parse_vk(std::string_view val, int fallback)
{
    const std::string u = to_upper_ascii(trim_ascii(val));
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

void load_config(const std::wstring& ini_path)
{
    FILE* f = _wfsopen(ini_path.c_str(), L"r", _SH_DENYNO);
    if (!f) {
        log_line(VISE_LOG_INFO, true,
                 "no CustomRadio.ini found; using defaults (enabled=1 mix=weighted chance=0.50 gain=%.1fdB fade=%dms toggle_vk=0x%02X)",
                 g_cfg.master_gain_db.load(), g_cfg.fade_ms.load(), g_cfg.toggle_vk.load());
        return;
    }

    char line_buf[512] = {};
    while (std::fgets(line_buf, sizeof(line_buf), f)) {
        std::string_view line(line_buf);
        const size_t comment = line.find_first_of(";#");
        if (comment != std::string_view::npos) line = line.substr(0, comment);
        const std::string t = trim_ascii(line);
        if (t.empty() || t.front() == '[') continue;
        const size_t eq = t.find('=');
        if (eq == std::string::npos) continue;

        const std::string key = to_upper_ascii(trim_ascii(std::string_view(t).substr(0, eq)));
        const std::string val = trim_ascii(std::string_view(t).substr(eq + 1));

        if (key == "ENABLED") {
            g_cfg.enabled.store(parse_bool(val, true), std::memory_order_relaxed);
        } else if (key == "TOGGLEKEY") {
            g_cfg.toggle_vk.store(parse_vk(val, 0), std::memory_order_relaxed);
        } else if (key == "RELOADKEY") {
            g_cfg.reload_vk.store(parse_vk(val, 0), std::memory_order_relaxed);
        } else if (key == "NEXTTRACKKEY") {
            g_cfg.next_track_vk.store(parse_vk(val, 0), std::memory_order_relaxed);
        } else if (key == "ROOTDIR") {
            if (!val.empty()) g_cfg.root_dir_override = utf8_to_wide(val);
        } else if (key == "MIXMODE") {
            const std::string m = to_lower_ascii(val);
            if (m == "proportional")      g_cfg.mix_mode.store(static_cast<int>(MixMode::Proportional), std::memory_order_relaxed);
            else if (m == "replace")      g_cfg.mix_mode.store(static_cast<int>(MixMode::Replace), std::memory_order_relaxed);
            else                          g_cfg.mix_mode.store(static_cast<int>(MixMode::Weighted), std::memory_order_relaxed);
        } else if (key == "CUSTOMTRACKCHANCE") {
            g_cfg.custom_track_chance.store(parse_float_clamped(val, 0.50f, 0.0f, 1.0f), std::memory_order_relaxed);
        } else if (key == "VANILLATRACKESTIMATE") {
            g_cfg.vanilla_track_estimate.store(parse_int_clamped(val, 35, 1, 200), std::memory_order_relaxed);
        } else if (key == "SHUFFLE") {
            g_cfg.shuffle.store(parse_bool(val, true), std::memory_order_relaxed);
        } else if (key == "MASTERGAINDB") {
            g_cfg.master_gain_db.store(parse_float_clamped(val, -3.0f, -24.0f, 12.0f), std::memory_order_relaxed);
        } else if (key == "COMPENSATENATIVEHEADROOM") {
            g_cfg.compensate_headroom.store(parse_bool(val, true), std::memory_order_relaxed);
        } else if (key == "FADEMS") {
            g_cfg.fade_ms.store(parse_int_clamped(val, 25, 5, 250), std::memory_order_relaxed);
        } else if (key == "REPLACEDJCHATTER") {
            g_cfg.replace_dj_chatter.store(parse_bool(val, false), std::memory_order_relaxed);
        } else if (key == "ADVANCEVANILLAONEND") {
            g_cfg.advance_vanilla_on_end.store(parse_bool(val, false), std::memory_order_relaxed);
        } else if (key == "HUDTEXTOVERRIDE") {
            g_cfg.hud_text_override.store(parse_bool(val, true), std::memory_order_relaxed);
        } else if (key == "CUSTOMSTATIONHOST") {
            if (!val.empty()) g_cfg.custom_station_host = normalize_slug(val);
        } else if (key == "DEBUGLOG") {
            g_cfg.debug_log.store(parse_bool(val, false), std::memory_order_relaxed);
        }
    }
    std::fclose(f);

    log_line(VISE_LOG_INFO, true,
             "config loaded: enabled=%d mix_mode=%d chance=%.2f shuffle=%d gain=%.1fdB comp_headroom=%d fade=%dms hud=%d custom_host=%s toggle_vk=0x%02X debug=%d",
             g_cfg.enabled.load() ? 1 : 0,
             g_cfg.mix_mode.load(),
             g_cfg.custom_track_chance.load(),
             g_cfg.shuffle.load() ? 1 : 0,
             g_cfg.master_gain_db.load(),
             g_cfg.compensate_headroom.load() ? 1 : 0,
             g_cfg.fade_ms.load(),
             g_cfg.hud_text_override.load() ? 1 : 0,
             g_cfg.custom_station_host.c_str(),
             g_cfg.toggle_vk.load(),
             g_cfg.debug_log.load() ? 1 : 0);
}

// ---- Folder & track scanner (script/init thread only; zero symlinks followed) -----------------

std::wstring resolve_custom_radio_root(const std::wstring& plugin_dir)
{
    std::wstring candidate;
    if (!g_cfg.root_dir_override.empty()) {
        const std::wstring& ov = g_cfg.root_dir_override;
        const bool is_abs = (ov.size() >= 2 && ov[1] == L':') ||
                            (ov.size() >= 2 && ov[0] == L'\\' && ov[1] == L'\\');
        if (is_abs) {
            candidate = ov;
        } else {
            // Relative to bin\ (parent of bin\plugins\)
            candidate = plugin_dir + L"..\\" + ov;
        }
    } else {
        // Default: <InstallRoot>\vise-mods\custom-radio (two levels above bin\plugins\)
        candidate = plugin_dir + L"..\\..\\vise-mods\\custom-radio";
    }

    wchar_t full[MAX_PATH] = {};
    const DWORD len = GetFullPathNameW(candidate.c_str(), static_cast<DWORD>(std::size(full)), full, nullptr);
    if (len > 0 && len < std::size(full)) {
        return std::wstring(full, len);
    }
    return candidate;
}

bool is_reparse_point_dir(const std::wstring& path)
{
    const DWORD attrs = GetFileAttributesW(path.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES) return false;
    return (attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
}

std::string read_text_file_utf8(const std::wstring& path)
{
    FILE* f = _wfsopen(path.c_str(), L"rb", _SH_DENYNO);
    if (!f) return {};
    if (_fseeki64(f, 0, SEEK_END) != 0) { std::fclose(f); return {}; }
    const long long sz = _ftelli64(f);
    if (sz <= 0 || sz > 2 * 1024 * 1024) { std::fclose(f); return {}; }
    _fseeki64(f, 0, SEEK_SET);
    std::string data(static_cast<size_t>(sz), '\0');
    const size_t got = std::fread(data.data(), 1, data.size(), f);
    std::fclose(f);
    data.resize(got);
    return data;
}

std::vector<TrackEntry> scan_station_directory(const std::wstring& dir_path,
                                               const std::string& station_display)
{
    std::vector<TrackEntry> tracks;
    if (is_reparse_point_dir(dir_path)) {
        log_line(VISE_LOG_WARN, true, "skipping reparse-point station folder: %s", wide_to_utf8(dir_path).c_str());
        return tracks;
    }

    // Optional tracks.ini overrides inside the station folder
    std::unordered_map<std::string, TrackOverride> overrides;
    const std::wstring ini_path = dir_path + L"\\tracks.ini";
    const std::string ini_content = read_text_file_utf8(ini_path);
    if (!ini_content.empty()) {
        overrides = parse_tracks_ini(ini_content);
    }

    WIN32_FIND_DATAW fd{};
    const std::wstring pattern = dir_path + L"\\*";
    HANDLE hFind = FindFirstFileW(pattern.c_str(), &fd);
    if (hFind == INVALID_HANDLE_VALUE) return tracks;

    do {
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) continue;
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) continue;

        const std::wstring fname_w(fd.cFileName);
        const std::string  fname_u8 = wide_to_utf8(fname_w);
        const size_t dot = fname_u8.find_last_of('.');
        if (dot == std::string::npos) continue;
        const std::string ext = fname_u8.substr(dot);
        if (!is_supported_audio_extension(ext)) continue;

        if (fd.nFileSizeHigh == 0u && fd.nFileSizeLow == 0u) {
            log_line(VISE_LOG_WARN, false, "skipping empty (0-byte) audio file '%s' in %s",
                     fname_u8.c_str(), station_display.c_str());
            continue;
        }

        const std::string key_lower = to_lower_ascii(fname_u8);
        const auto it = overrides.find(key_lower);
        if (it != overrides.end() && !it->second.enabled) {
            continue;
        }

        const ParsedTrackMeta parsed = parse_filename_metadata(fname_u8, station_display);

        TrackEntry tr{};
        tr.full_path     = dir_path + L"\\" + fname_w;
        tr.filename_utf8 = fname_u8;
        tr.artist        = (it != overrides.end() && it->second.has_artist) ? it->second.artist : parsed.artist;
        tr.title         = (it != overrides.end() && it->second.has_title)  ? it->second.title  : parsed.title;
        tr.gain_db       = (it != overrides.end() && it->second.has_gain_db) ? it->second.gain_db : 0.0f;
        tr.weight        = (it != overrides.end() && it->second.has_weight)  ? it->second.weight  : 1.0f;
        tr.slot          = (it != overrides.end() && it->second.has_slot)    ? it->second.slot    : -1;
        if (to_lower_ascii(ext) == ".wav") {
            tr.duration_ms = WavDecoder::probe_duration_ms(tr.full_path);
        }
        tracks.push_back(std::move(tr));
    } while (FindNextFileW(hFind, &fd));

    FindClose(hFind);

    // Deterministic ordering: explicit slot>=0 first in ascending order, then alphabetical by filename.
    std::sort(tracks.begin(), tracks.end(), [](const TrackEntry& a, const TrackEntry& b) {
        const bool a_slot = a.slot >= 0;
        const bool b_slot = b.slot >= 0;
        if (a_slot != b_slot) return a_slot;
        if (a_slot && a.slot != b.slot) return a.slot < b.slot;
        return to_lower_ascii(a.filename_utf8) < to_lower_ascii(b.filename_utf8);
    });

    return tracks;
}

void scan_library()
{
    ++g_library_epoch;
    {
        std::lock_guard<std::mutex> lock(g_dur_mutex);
        g_pending_durations.clear();
    }
    g_station_banks.clear();
    g_hash_to_bank.clear();
    g_total_custom_tracks = 0;

    if (g_resolved_root_dir.empty()) return;
    if (is_reparse_point_dir(g_resolved_root_dir)) {
        log_line(VISE_LOG_WARN, true, "refusing symlink/reparse root directory: %s",
                 wide_to_utf8(g_resolved_root_dir).c_str());
        return;
    }

    const std::wstring stations_dir = g_resolved_root_dir + L"\\stations";
    const DWORD attrs = GetFileAttributesW(stations_dir.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0 ||
        (attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
        log_line(VISE_LOG_INFO, true,
                 "library ready: 0 custom tracks (stations folder not populated yet at %s — 100%% vanilla pass-through)",
                 wide_to_utf8(stations_dir).c_str());
        return;
    }

    WIN32_FIND_DATAW fd{};
    const std::wstring pattern = stations_dir + L"\\*";
    HANDLE hFind = FindFirstFileW(pattern.c_str(), &fd);
    if (hFind == INVALID_HANDLE_VALUE) return;

    const uint64_t seed_base = GetTickCount64() ^ 0x517CC1B727220A95ull;
    std::vector<TrackEntry> custom_station_tracks;

    do {
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) continue;
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) continue;

        const std::wstring folder_w(fd.cFileName);
        if (folder_w == L"." || folder_w == L"..") continue;

        const std::string folder_u8 = wide_to_utf8(folder_w);
        const std::string slug_norm = normalize_slug(folder_u8);
        const std::wstring full_dir = stations_dir + L"\\" + folder_w;

        if (slug_norm == "custom") {
            custom_station_tracks = scan_station_directory(full_dir, "Custom Radio");
            continue;
        }

        const std::vector<uint32_t> hashes = resolve_folder_to_hashes(folder_u8);
        if (hashes.empty()) {
            log_line(VISE_LOG_WARN, false, "ignoring unrecognized station folder '%s'", folder_u8.c_str());
            continue;
        }

        const StationDef* st_def = find_station_by_hash(hashes[0]);
        const std::string display = st_def ? std::string(st_def->display_name) : folder_u8;
        std::vector<TrackEntry> tracks = scan_station_directory(full_dir, display);
        if (tracks.empty()) continue;

        const size_t bank_idx = g_station_banks.size();
        StationBank bank{};
        bank.slug           = st_def ? std::string(st_def->canonical_slug) : slug_norm;
        bank.display_name   = display;
        bank.is_custom_only = false;
        bank.tracks         = std::move(tracks);
        bank.selector       = PlaylistSelector(seed_base ^ (static_cast<uint64_t>(hashes[0]) << 17));
        bank.selector.reset(bank.tracks.size());

        g_total_custom_tracks += bank.tracks.size();
        for (uint32_t h : hashes) {
            g_hash_to_bank[h] = bank_idx;
        }
        log_line(VISE_LOG_INFO, true, "loaded station '%s' (0x%08X): %zu track(s) [first: \"%s\" - \"%s\"]",
                 bank.display_name.c_str(), hashes[0], bank.tracks.size(),
                 bank.tracks[0].artist.c_str(), bank.tracks[0].title.c_str());
        if (g_cfg.debug_log.load(std::memory_order_relaxed)) {
            for (size_t i = 0; i < bank.tracks.size(); ++i) {
                log_line(VISE_LOG_DEBUG, false, "  [%s #%zu] \"%s\" - \"%s\" (%s)",
                         bank.slug.c_str(), i + 1u,
                         bank.tracks[i].artist.c_str(),
                         bank.tracks[i].title.c_str(),
                         bank.tracks[i].filename_utf8.c_str());
            }
        }
        g_station_banks.push_back(std::move(bank));
    } while (FindNextFileW(hFind, &fd));

    FindClose(hFind);

    // Optional stations/custom/ — completely disabled when empty!
    if (!custom_station_tracks.empty()) {
        const std::string host_slug = g_cfg.custom_station_host.empty() ? "the_vault_radio" : g_cfg.custom_station_host;
        const std::vector<uint32_t> host_hashes = resolve_folder_to_hashes(host_slug);
        if (!host_hashes.empty()) {
            const size_t bank_idx = g_station_banks.size();
            StationBank bank{};
            bank.slug           = "custom";
            bank.display_name   = "Custom Radio";
            bank.is_custom_only = true;
            bank.tracks         = std::move(custom_station_tracks);
            bank.selector       = PlaylistSelector(seed_base ^ 0xC0570423ull);
            bank.selector.reset(bank.tracks.size());

            g_total_custom_tracks += bank.tracks.size();
            for (uint32_t h : host_hashes) {
                g_hash_to_bank[h] = bank_idx;
            }
            log_line(VISE_LOG_INFO, true,
                     "loaded stations/custom/ (%zu track(s), 100%% custom-only on host '%s' 0x%08X)",
                     bank.tracks.size(), host_slug.c_str(), host_hashes[0]);
            g_station_banks.push_back(std::move(bank));
        } else {
            log_line(VISE_LOG_WARN, true,
                     "stations/custom/ has %zu track(s) but CustomStationHost='%s' is invalid; skipping",
                     custom_station_tracks.size(), host_slug.c_str());
        }
    }

    log_line(VISE_LOG_INFO, true,
             "library scan complete: %zu active station(s), %zu custom track(s) (root=%s)",
             g_station_banks.size(), g_total_custom_tracks, wide_to_utf8(g_resolved_root_dir).c_str());
}

void enqueue_library_duration_probes()
{
    const uint64_t epoch = g_library_epoch;
    std::vector<AudioStreamer::DurationProbeJob> jobs;
    jobs.reserve(g_total_custom_tracks);
    for (size_t b = 0u; b < g_station_banks.size(); ++b) {
        const auto& tracks = g_station_banks[b].tracks;
        for (size_t t = 0u; t < tracks.size(); ++t) {
            if (tracks[t].duration_ms == 0u && !tracks[t].failed) {
                jobs.push_back({epoch, b, t, tracks[t].full_path});
            }
        }
    }
    // Pop from back in worker so reverse to probe in natural station/track order.
    // ALWAYS call enqueue_duration_probes even when `jobs` is empty so stale queued probes
    // from an earlier library epoch are immediately cancelled!
    std::reverse(jobs.begin(), jobs.end());
    g_streamer.enqueue_duration_probes(epoch, std::move(jobs), [](uint64_t ep, size_t b, size_t t, uint64_t dur_ms) {
        std::lock_guard<std::mutex> lock(g_dur_mutex);
        g_pending_durations.push_back({ep, b, t, dur_ms});
    });
}

void drain_probed_durations()
{
    std::vector<DurationProbeResult> batch;
    {
        std::lock_guard<std::mutex> lock(g_dur_mutex);
        if (g_pending_durations.empty()) return;
        batch.swap(g_pending_durations);
    }
    for (const auto& r : batch) {
        if (r.epoch != g_library_epoch) continue;
        if (r.bank_idx < g_station_banks.size() && r.track_idx < g_station_banks[r.bank_idx].tracks.size()) {
            g_station_banks[r.bank_idx].tracks[r.track_idx].duration_ms = r.duration_ms;
            g_station_banks[r.bank_idx].clock.update_active_duration(r.track_idx, r.duration_ms);
        }
    }
}

void reset_all_station_clocks()
{
    for (auto& bank : g_station_banks) {
        bank.clock.reset();
    }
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

bool invoke_bool_handle_b(uint64_t hash, vise::NativeHandle h, bool b, bool fallback)
{
    vise::NativeCall nc{};
    nc.push_handle(h);
    nc.push_bool(b);
    if (g_host.invoke_native(hash, nc) != VISE_OK) return fallback;
    return nc.return_bool();
}

int32_t invoke_i32_0(uint64_t hash, int32_t fallback)
{
    vise::NativeCall nc{};
    if (g_host.invoke_native(hash, nc) != VISE_OK) return fallback;
    return nc.return_i32();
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

void invoke_void_0(uint64_t hash)
{
    vise::NativeCall nc{};
    (void)g_host.invoke_native(hash, nc);
}

// ---- Playback control helpers (script thread only) --------------------------------------------

bool set_vise_text_label(uint32_t label_hash, const std::string& text)
{
    if (g_nat_set_text_label == 0u || label_hash == 0u || text.empty()) return false;
    const std::string safe = sanitize_hud_text(text, 120u);
    if (safe.empty()) return false;
    char buf[192] = {};
    const size_t n = (std::min<size_t>)(safe.size(), sizeof(buf) - 1u);
    if (n > 0u) std::memcpy(buf, safe.data(), n);
    buf[n] = '\0';

    vise::NativeCall nc{};
    nc.push_u32(label_hash);
    nc.push_u64(reinterpret_cast<uint64_t>(buf));
    if (g_host.invoke_native(g_nat_set_text_label, nc) != VISE_OK) return false;
    return nc.return_bool();
}

void clear_vise_text_label(uint32_t label_hash)
{
    if (g_nat_clear_text_label == 0u || label_hash == 0u) return;
    vise::NativeCall nc{};
    nc.push_u32(label_hash);
    (void)g_host.invoke_native(g_nat_clear_text_label, nc);
}

void record_observed_radio_text_id(uint32_t track_text_id)
{
    g_hud_pool.record_observed(track_text_id);
}

void clear_hud_text(bool allow_natives)
{
    g_hud_override_active.store(false, std::memory_order_release);
    g_hud_song_hash.store(0u, std::memory_order_release);
    g_hud_artist_hash.store(0u, std::memory_order_release);
    g_hud_collision_detected.store(false, std::memory_order_release);
    g_hud_pool.clear_owned([allow_natives](uint32_t h) {
        if (allow_natives) clear_vise_text_label(h);
    });
}

void publish_hud_text(const std::string& title, const std::string& artist, uint32_t track_text_id)
{
    clear_hud_text(true);

    if (!g_cfg.hud_text_override.load(std::memory_order_relaxed) || g_nat_set_text_label == 0u) {
        return;
    }

    const uint32_t avoid_vanilla = g_last_orig_song_hash.load(std::memory_order_acquire);
    uint32_t chosen_song   = 0u;
    uint32_t chosen_artist = 0u;
    const bool ok = g_hud_pool.publish(
        title,
        artist,
        track_text_id,
        avoid_vanilla,
        [](uint32_t h, const std::string& t) { return set_vise_text_label(h, t); },
        [](uint32_t h) { clear_vise_text_label(h); },
        chosen_song,
        chosen_artist);

    if (ok) {
        g_hud_song_hash.store(chosen_song, std::memory_order_release);
        g_hud_artist_hash.store(chosen_artist, std::memory_order_release);
        g_hud_override_active.store(true, std::memory_order_release);
        if (g_cfg.debug_log.load(std::memory_order_relaxed)) {
            log_line(VISE_LOG_DEBUG, false,
                     "HUD label bound: song=0x%08X artist=0x%08X (avoid_vanilla=0x%08X text_id=%u)",
                     chosen_song, chosen_artist, avoid_vanilla, track_text_id);
        }
    } else {
        log_line(VISE_LOG_WARN, false,
                 "HUD label publish found no loaded PRD0 label slot (text_id=%u)", track_text_id);
    }
}

void stop_custom_playback(bool reset_station_tracking, bool allow_natives = true)
{
    if (g_custom_playing || g_mixer_active.load(std::memory_order_relaxed)) {
        const uint64_t stop_gen = ++g_next_gen;
        g_mixer_active.store(false, std::memory_order_release);
        g_target_sound_id.store(0xFFFFu, std::memory_order_release);
        g_active_track_gen.store(0u, std::memory_order_release);
        g_streamer.stop_playback(stop_gen);
        clear_hud_text(allow_natives);
    }
    g_custom_playing            = false;
    g_pending_next_custom       = false;
    g_playing_gen               = 0u;
    g_playing_bank_idx          = static_cast<size_t>(-1);
    g_playing_track_idx         = static_cast<size_t>(-1);
    g_sound_id_missing_since_ms = 0u;
    g_active_hud_title.clear();
    g_active_hud_artist.clear();
    if (reset_station_tracking) {
        g_last_station_hash     = 0u;
        g_last_track_sound_hash = 0u;
        g_last_track_text_id    = 0u;
        g_pending_station_tune  = false;
        g_last_orig_song_hash.store(0u, std::memory_order_release);
    }
}

bool start_custom_track_at(size_t bank_idx,
                           size_t tr_idx,
                           uint64_t seek_ms,
                           uint16_t sound_id,
                           uint32_t track_text_id,
                           bool resumed_same_track)
{
    if (bank_idx >= g_station_banks.size()) return false;
    StationBank& bank = g_station_banks[bank_idx];
    if (tr_idx >= bank.tracks.size()) return false;

    const TrackEntry& tr = bank.tracks[tr_idx];
    const uint64_t gen = ++g_next_gen;
    // Ignore tiny sub-250ms resume offsets so brand-new / immediately chained tracks don't
    // perform or log spurious 16ms seeks.
    const uint64_t effective_seek_ms = (seek_ms >= 250u) ? seek_ms : 0u;

    g_playing_gen               = gen;
    g_playing_bank_idx          = bank_idx;
    g_playing_track_idx         = tr_idx;
    g_sound_id_missing_since_ms = 0u;
    g_pending_next_custom       = false;
    g_pending_station_tune      = false;
    g_custom_playing            = true;
    g_active_hud_title          = tr.title;
    g_active_hud_artist         = tr.artist;

    g_active_track_gain_db.store(tr.gain_db, std::memory_order_relaxed);
    g_target_sound_id.store(sound_id, std::memory_order_release);
    g_active_track_gen.store(gen, std::memory_order_release);
    g_mixer_active.store(true, std::memory_order_release);

    // Publish HUD text IMMEDIATELY (0 ms latency) on a label hash guaranteed distinct from both
    // the previous custom hash and the underlying vanilla track hash, eliminating the 250 ms
    // vanilla-text race on Radio Wheel / Now-Playing banners. If the background decoder later
    // reports error_generation() for a corrupt file, rollback/quarantine immediately clears or
    // replaces the HUD text.
    publish_hud_text(tr.title, tr.artist, track_text_id);

    g_streamer.request_track(tr.full_path, gen, effective_seek_ms);
    ++g_custom_tracks_started;
    if (effective_seek_ms > 0u) {
        g_live_seeks_performed.fetch_add(1u, std::memory_order_relaxed);
    }

    log_line(VISE_LOG_INFO, true,
             "%s custom track on %s: \"%s - %s\" (seek=%llums dur=%llums gain=%+.1fdB sound_id=%u gen=%llu hud=0x%08X)",
             resumed_same_track ? "resuming" : "playing",
             bank.display_name.c_str(),
             tr.artist.c_str(),
             tr.title.c_str(),
             static_cast<unsigned long long>(effective_seek_ms),
             static_cast<unsigned long long>(tr.duration_ms),
             tr.gain_db,
             static_cast<unsigned>(sound_id),
             static_cast<unsigned long long>(gen),
             g_hud_song_hash.load(std::memory_order_relaxed));
    return true;
}

bool is_always_custom_station(const StationBank& bank)
{
    const auto mode = static_cast<MixMode>(g_cfg.mix_mode.load(std::memory_order_relaxed));
    return bank.is_custom_only || mode == MixMode::Replace;
}

bool should_inject_custom_track(const StationBank& bank)
{
    if (bank.tracks.empty()) return false;
    if (is_always_custom_station(bank)) return true;

    const auto mode = static_cast<MixMode>(g_cfg.mix_mode.load(std::memory_order_relaxed));
    double prob = 0.5;
    if (mode == MixMode::Proportional) {
        const double c = static_cast<double>(bank.tracks.size());
        const double v = static_cast<double>(std::max(1, g_cfg.vanilla_track_estimate.load(std::memory_order_relaxed)));
        prob = c / (c + v);
    } else {
        prob = static_cast<double>(std::clamp(g_cfg.custom_track_chance.load(std::memory_order_relaxed), 0.0f, 1.0f));
    }
    if (prob <= 0.0) return false;
    if (prob >= 1.0) return true;
    return g_mix_rng.next_unit_double() < prob;
}

// ---- Live Radio State Probe (script thread only, under g_AudioScriptLock, ZERO VirtualQuery) --

struct RadioProbe {
    bool     radio_on         = false;
    bool     from_outside_veh = false;
    uint32_t station_hash     = 0u;
    uint32_t track_sound_hash = 0u;
    uint32_t track_text_id    = 0u;
    uint16_t sound_id         = 0xFFFFu;
    float    track_mix_vol_db = 0.0f;
};

void read_radio_slot_locked(void* slot, RadioProbe& res)
{
    const uint64_t slot_addr = reinterpret_cast<uint64_t>(slot);
    uint8_t radio_on_byte = 0u;
    if (!safe_read_pod(slot_addr + kOffSlotRadioIsOn, radio_on_byte) || radio_on_byte == 0u) {
        return;
    }
    res.radio_on = true;

    void* station = nullptr;
    if (!safe_read_pod(slot_addr + kOffSlotStationPtr, station) || !station) {
        return;
    }
    const uint64_t st_addr = reinterpret_cast<uint64_t>(station);

    void* st_meta = nullptr;
    if (safe_read_pod(st_addr + kOffStationMetaPtr, st_meta) && st_meta) {
        uint32_t sh = 0u;
        if (safe_read_pod(reinterpret_cast<uint64_t>(st_meta) + kOffMetaNameHash, sh)) {
            res.station_hash = sh;
        }
    }

    void* const track = g_get_current_track(station);
    if (!track || !is_canonical_user_addr(reinterpret_cast<uint64_t>(track), 0x310u)) {
        return;
    }
    const uint64_t tr_addr = reinterpret_cast<uint64_t>(track);

    void* sync_obj = nullptr;
    if (safe_read_pod(tr_addr + kOffTrackSyncPtr, sync_obj) && sync_obj) {
        uint16_t sid = 0xFFFFu;
        if (safe_read_pod(reinterpret_cast<uint64_t>(sync_obj) + kOffTrackSyncSoundId, sid)) {
            res.sound_id = sid;
        }
    }

    uint64_t tr_vtbl = 0u;
    if (safe_read_pod(tr_addr, tr_vtbl) && tr_vtbl == (g_image_base + kRvaVtTrackType1)) {
        float mix_vol_db = 0.0f;
        if (safe_read_pod(tr_addr + kOffTrack1MixVolDb, mix_vol_db) && std::isfinite(mix_vol_db)) {
            res.track_mix_vol_db = mix_vol_db;
        }
    }

    void* sound_meta = nullptr;
    if (safe_read_pod(tr_addr + kOffTrackSoundMetaPtr, sound_meta) && sound_meta) {
        uint32_t tsh = 0u;
        if (safe_read_pod(reinterpret_cast<uint64_t>(sound_meta) + kOffMetaNameHash, tsh)) {
            res.track_sound_hash = tsh;
        }
    }

    res.track_text_id = g_get_track_text_id(track);
}

// Clears any stale vanilla transition fade-in/out dip (< -0.01 dB) on the active audRadioTrack
// when CustomRadio attaches mid-transition or hands off across a vanilla track boundary.
void reset_active_track_mix_if_dipped(const vise::NativeHandle* outside_veh_fallback, uint16_t expected_sound_id)
{
    if (expected_sound_id == 0xFFFFu || g_shutting_down.load(std::memory_order_acquire)) return;
    if (!g_get_player_radio_slot || !g_get_current_track || !g_audio_lock || !g_audio_unlock) return;

    const auto orig_apply = std::atomic_ref<RadioTrackApplyMixFn>(g_orig_apply_mix).load(std::memory_order_acquire);
    if (!orig_apply) return;

    void* radio_entity = nullptr;
    if (!safe_read_pod(g_image_base + kRvaRadioAudioEntityPtr, radio_entity) ||
        !radio_entity || !is_canonical_user_addr(reinterpret_cast<uint64_t>(radio_entity), 0x1000u)) {
        return;
    }

    auto try_reset_slot = [&](void* slot) -> bool {
        if (!slot) return false;
        const uint64_t slot_addr = reinterpret_cast<uint64_t>(slot);
        uint8_t on_byte = 0u;
        if (!safe_read_pod(slot_addr + kOffSlotRadioIsOn, on_byte) || on_byte == 0u) return false;
        void* station = nullptr;
        if (!safe_read_pod(slot_addr + kOffSlotStationPtr, station) || !station) return false;
        void* const track = g_get_current_track(station);
        if (!track || !is_canonical_user_addr(reinterpret_cast<uint64_t>(track), 0x310u)) return false;
        const uint64_t tr_addr = reinterpret_cast<uint64_t>(track);

        uint64_t vtbl = 0u;
        if (!safe_read_pod(tr_addr, vtbl) || vtbl != (g_image_base + kRvaVtTrackType1)) return false;

        void* sync_obj = nullptr;
        uint16_t sid = 0xFFFFu;
        if (!safe_read_pod(tr_addr + kOffTrackSyncPtr, sync_obj) || !sync_obj ||
            !safe_read_pod(reinterpret_cast<uint64_t>(sync_obj) + kOffTrackSyncSoundId, sid) ||
            sid != expected_sound_id) {
            return false;
        }

        float vol_db = 0.0f;
        if (!safe_read_pod(tr_addr + kOffTrack1MixVolDb, vol_db) || !std::isfinite(vol_db) || vol_db >= -0.01f) {
            return false;
        }

        orig_apply(track, &kNeutralRadioTrackMixParams);
        g_mix_overrides_applied.fetch_add(1u, std::memory_order_relaxed);
        if (g_cfg.debug_log.load(std::memory_order_relaxed)) {
            log_line(VISE_LOG_DEBUG, false,
                     "cleared stale TrackType1 transition dip on sound_id=%u (was %+.2fdB -> 0.00dB)",
                     static_cast<unsigned>(sid), vol_db);
        }
        return true;
    };

    void* const lock_obj = reinterpret_cast<void*>(g_image_base + kRvaAudioScriptLock);
    g_audio_lock(lock_obj);

    bool cleared = try_reset_slot(g_get_player_radio_slot(radio_entity));
    if (!cleared && outside_veh_fallback && outside_veh_fallback->valid() &&
        g_resolve_entity_handle && g_get_entity_radio_slot) {
        void* const ent = g_resolve_entity_handle(outside_veh_fallback);
        if (ent && is_canonical_user_addr(reinterpret_cast<uint64_t>(ent), 0x40u)) {
            (void)try_reset_slot(g_get_entity_radio_slot(ent));
        }
    }

    g_audio_unlock(lock_obj);
}

RadioProbe probe_player_radio(const vise::NativeHandle* outside_veh_fallback)
{
    RadioProbe res{};
    if (!g_get_player_radio_slot || !g_get_current_track || !g_get_track_text_id ||
        !g_audio_lock || !g_audio_unlock) {
        return res;
    }

    void* radio_entity = nullptr;
    if (!safe_read_pod(g_image_base + kRvaRadioAudioEntityPtr, radio_entity) ||
        !radio_entity || !is_canonical_user_addr(reinterpret_cast<uint64_t>(radio_entity), 0x1000u)) {
        return res;
    }

    void* const lock_obj = reinterpret_cast<void*>(g_image_base + kRvaAudioScriptLock);
    g_audio_lock(lock_obj);

    void* slot = g_get_player_radio_slot(radio_entity);
    if (slot) {
        read_radio_slot_locked(slot, res);
    }

    // Double-tap Y exit (engine + outside car speakers left running): GetPlayerRadioSlot returns
    // NULL once [g_RadioAudioEntity+0xF90] clears on exit, while the vehicle's audRadioSlot* is
    // still live and audible. Follow it via ResolveEntityHandle -> GetEntityRadioSlot so custom
    // tracks stay attached seamlessly to the car's 3D speakers and resume cleanly on re-entry!
    if ((!res.radio_on || res.station_hash == 0u) &&
        outside_veh_fallback && outside_veh_fallback->valid() &&
        g_resolve_entity_handle && g_get_entity_radio_slot) {
        void* const ent = g_resolve_entity_handle(outside_veh_fallback);
        if (ent && is_canonical_user_addr(reinterpret_cast<uint64_t>(ent), 0x40u)) {
            void* const vslot = g_get_entity_radio_slot(ent);
            if (vslot) {
                RadioProbe vres{};
                read_radio_slot_locked(vslot, vres);
                if (vres.radio_on && vres.station_hash != 0u) {
                    vres.from_outside_veh = true;
                    res = vres;
                }
            }
        }
    }

    g_audio_unlock(lock_obj);
    return res;
}

// ---- Hook 1: Real-time 48 kHz audio mixer (audWavePlayer::GenerateFrame, RVA 0x00034EB0) ------
// STRICTLY REAL-TIME SAFE: ZERO file I/O, ZERO heap allocations, ZERO mutexes, ZERO syscalls!

inline bool read_audio_mix_frame(uint32_t& out_frame) noexcept
{
    void* const mixer = *reinterpret_cast<void* const*>(g_image_base + kRvaAudioMixerPtr);
    const uint64_t maddr = reinterpret_cast<uint64_t>(mixer);
    if (!is_canonical_user_addr(maddr, kOffAudioMixerNumFrames + sizeof(uint32_t))) {
        return false;
    }
    out_frame = *reinterpret_cast<const uint32_t*>(maddr + kOffAudioMixerNumFrames);
    return true;
}

inline bool resolve_wave_mix_buffers(const uint8_t* wp_bytes,
                                     uint16_t& out_num_ch,
                                     float*& out_buf_base,
                                     float*& out_ch0,
                                     float*& out_ch1) noexcept
{
    out_num_ch = *reinterpret_cast<const uint16_t*>(wp_bytes + kOffWpNumChannels);
    if (out_num_ch == 0u || out_num_ch > 4u) return false;

    const uint16_t buf_id_0 = *reinterpret_cast<const uint16_t*>(wp_bytes + kOffWpMixBufIds);
    if (buf_id_0 == 0xFFFFu) return false;
    const uint16_t buf_id_1 = (out_num_ch >= 2u)
        ? *reinterpret_cast<const uint16_t*>(wp_bytes + kOffWpMixBufIds + 2u)
        : 0xFFFFu;

    void* const mix_mgr = *reinterpret_cast<void* const*>(g_image_base + kRvaMixBufManagerPtr);
    if (!mix_mgr || reinterpret_cast<uintptr_t>(mix_mgr) < 0x10000u) return false;
    out_buf_base = *reinterpret_cast<float* const*>(
        static_cast<const uint8_t*>(mix_mgr) + kOffMixMgrBufBase);
    if (!out_buf_base || reinterpret_cast<uintptr_t>(out_buf_base) < 0x10000u) return false;

    out_ch0 = out_buf_base + (static_cast<size_t>(buf_id_0) << 8);
    out_ch1 = (out_num_ch >= 2u && buf_id_1 != 0xFFFFu)
        ? (out_buf_base + (static_cast<size_t>(buf_id_1) << 8))
        : nullptr;
    return true;
}

uint8_t __fastcall detour_generate_frame(void* wp)
{
    ActiveHookScope hook_scope;
    const auto orig_fn = std::atomic_ref<WavePlayerGenerateFn>(g_orig_generate).load(std::memory_order_acquire);
    if (!orig_fn) return 0u;
    const uint8_t ok = orig_fn(wp);
    if (g_shutting_down.load(std::memory_order_acquire) ||
        ok == 0u || !wp || reinterpret_cast<uintptr_t>(wp) < 0x10000u) {
        return ok;
    }

    const auto* wp_bytes = static_cast<const uint8_t*>(wp);
    const uint16_t sound_id = *reinterpret_cast<const uint16_t*>(wp_bytes + kOffWpSoundId);
    const uint32_t fade_frames = static_cast<uint32_t>(
        std::clamp(g_cfg.fade_ms.load(std::memory_order_relaxed), 5, 250)) * (kRadioSampleRate / 1000u);

    const bool active = g_cfg.enabled.load(std::memory_order_relaxed) &&
                        g_mixer_active.load(std::memory_order_acquire);

    // Ultra-fast pass-through when disabled/inactive, with smooth per-mix-frame vanilla fade-back
    // on the previously ducked sound_id so EOF/ToggleKey/error stops never hard-pop back to 100%.
    if (!active) {
        if (!g_pacer.needs_inactive_work()) {
            return ok;
        }
        uint32_t mix_frame = 0u;
        const bool has_mix_frame = read_audio_mix_frame(mix_frame);
        float* buf_base = nullptr;
        float* ch0 = nullptr;
        float* ch1 = nullptr;
        uint16_t num_ch = 0u;
        if (sound_id == g_pacer.pending_release_sound_id()) {
            (void)resolve_wave_mix_buffers(wp_bytes, num_ch, buf_base, ch0, ch1);
        }
        g_pacer.process_inactive_wave(mix_frame, has_mix_frame, sound_id, fade_frames, ch0, ch1);
        return ok;
    }

    const uint16_t target_id = g_target_sound_id.load(std::memory_order_acquire);
    if (sound_id == 0xFFFFu || target_id == 0xFFFFu || sound_id != target_id) {
        return ok;
    }

    uint16_t num_ch = 0u;
    float* buf_base = nullptr;
    float* ch0 = nullptr;
    float* ch1 = nullptr;
    if (!resolve_wave_mix_buffers(wp_bytes, num_ch, buf_base, ch0, ch1)) {
        return ok;
    }

    // Separate user loudness gain (soft-limited) from post-limiter WP_HEADROOM pre-compensation.
    // audEnvironmentSound::InitVoice (0x04FFFBA0) + AudioUpdate (0x014814F0) multiply the voice
    // gain downstream by min(10^(-WP_HEADROOM/20), 1.25893f), so multiplying AFTER soft_limit()
    // by db_to_linear(+clamp(WP_HEADROOM, -2.0f, 12.0f)) cancels vanilla headroom cleanly to ~0 dB
    // without crushing peaks through soft_limit().
    const float user_gain_db = g_cfg.master_gain_db.load(std::memory_order_relaxed) +
                               g_active_track_gain_db.load(std::memory_order_relaxed);
    const float user_gain_lin = db_to_linear(user_gain_db);
    const float native_headroom = *reinterpret_cast<const float*>(wp_bytes + kOffWpHeadroomDb);
    if (std::isfinite(native_headroom)) {
        g_debug_last_headroom_db.store(native_headroom, std::memory_order_relaxed);
    }
    const float headroom_comp_lin = compute_headroom_comp_linear(
        native_headroom, g_cfg.compensate_headroom.load(std::memory_order_relaxed));

    uint32_t mix_frame = 0u;
    const bool has_mix_frame = read_audio_mix_frame(mix_frame);
    const uint64_t cur_gen = g_active_track_gen.load(std::memory_order_acquire);

    const ActiveWaveOutcome outcome = g_pacer.process_active_wave(
        reinterpret_cast<uintptr_t>(wp),
        num_ch,
        mix_frame,
        has_mix_frame,
        cur_gen,
        sound_id,
        fade_frames,
        user_gain_lin,
        headroom_comp_lin,
        ch0,
        ch1,
        [](float* out_l, float* out_r, uint32_t frames, uint64_t gen, bool& out_eof) noexcept {
            return g_streamer.pop_for_mixer(out_l, out_r, frames, gen, out_eof);
        });

    if (outcome == ActiveWaveOutcome::PassThroughDucked) {
        return ok;
    }

    // Zero any extra channels (3..4) on mixed or muted overlapping wave players.
    for (uint16_t c = 2u; c < num_ch; ++c) {
        const uint16_t bid = *reinterpret_cast<const uint16_t*>(wp_bytes + kOffWpMixBufIds + c * 2u);
        if (bid != 0xFFFFu) {
            std::memset(buf_base + (static_cast<size_t>(bid) << 8), 0, kMixerFrameSize * sizeof(float));
        }
    }

    if (outcome == ActiveWaveOutcome::PrimaryMixed) {
        g_mixer_frames_injected.fetch_add(1u, std::memory_order_relaxed);
    } else if (outcome == ActiveWaveOutcome::PrimaryPromoted) {
        g_mixer_frames_injected.fetch_add(1u, std::memory_order_relaxed);
        g_mixer_wp_handoffs.fetch_add(1u, std::memory_order_relaxed);
    } else if (outcome == ActiveWaveOutcome::SecondaryMuted) {
        g_mixer_secondary_muted.fetch_add(1u, std::memory_order_relaxed);
    }
    return ok;
}

// ---- Hooks 2 & 3: HUD Song & Artist text hashes (0x04C0BBD0 / 0x04C0BD00) ---------------------

bool matches_player_entity_handle(const void* entity_handle_pair) noexcept
{
    if (!entity_handle_pair || reinterpret_cast<uintptr_t>(entity_handle_pair) < 0x10000u) {
        return false;
    }
    const auto* h = static_cast<const uint64_t*>(entity_handle_pair);
    const uint64_t lo = h[0];
    const uint64_t hi = h[1];
    if (lo == 0u && hi == 0u) return false;

    const uint64_t ped_lo = g_player_ped_lo.load(std::memory_order_acquire);
    const uint64_t ped_hi = g_player_ped_hi.load(std::memory_order_acquire);
    if (lo == ped_lo && hi == ped_hi) return true;

    const uint64_t veh_lo = g_player_veh_lo.load(std::memory_order_acquire);
    const uint64_t veh_hi = g_player_veh_hi.load(std::memory_order_acquire);
    if ((veh_lo != 0u || veh_hi != 0u) && lo == veh_lo && hi == veh_hi) return true;

    const uint64_t pveh_lo = g_prev_veh_lo.load(std::memory_order_acquire);
    const uint64_t pveh_hi = g_prev_veh_hi.load(std::memory_order_acquire);
    if ((pveh_lo != 0u || pveh_hi != 0u) && lo == pveh_lo && hi == pveh_hi) return true;

    return false;
}

uint32_t __fastcall detour_find_song_text(const void* entity_handle_pair)
{
    ActiveHookScope hook_scope;
    const auto orig_fn = std::atomic_ref<FindEntityRadioTextFn>(g_orig_song_text).load(std::memory_order_acquire);
    if (!orig_fn) return 0u;
    const uint32_t orig = orig_fn(entity_handle_pair);
    if (g_shutting_down.load(std::memory_order_acquire)) return orig;

    if (matches_player_entity_handle(entity_handle_pair)) {
        if (orig != 0u) {
            g_last_orig_song_hash.store(orig, std::memory_order_release);
        }
        if (g_cfg.enabled.load(std::memory_order_relaxed) &&
            g_hud_override_active.load(std::memory_order_acquire)) {
            const uint32_t h = g_hud_song_hash.load(std::memory_order_acquire);
            if (h != 0u) {
                // Self-heal if underlying vanilla track shifted onto the exact hash we currently own.
                if (orig == h) {
                    g_hud_collision_detected.store(true, std::memory_order_release);
                }
                g_hud_overrides_served.fetch_add(1u, std::memory_order_relaxed);
                return h;
            }
        }
    }
    return orig;
}

uint32_t __fastcall detour_find_artist_text(const void* entity_handle_pair)
{
    ActiveHookScope hook_scope;
    const auto orig_fn = std::atomic_ref<FindEntityRadioTextFn>(g_orig_artist_text).load(std::memory_order_acquire);
    if (!orig_fn) return 0u;
    const uint32_t orig = orig_fn(entity_handle_pair);
    if (g_shutting_down.load(std::memory_order_acquire)) return orig;

    if (g_cfg.enabled.load(std::memory_order_relaxed) &&
        g_hud_override_active.load(std::memory_order_acquire) &&
        matches_player_entity_handle(entity_handle_pair)) {
        const uint32_t h = g_hud_artist_hash.load(std::memory_order_acquire);
        if (h != 0u) {
            return h;
        }
    }
    return orig;
}

// ---- Hook 4: Neutralize TrackType1 streaming transition fades/EQ (0x00E0F930) ----------------
// audRadioTransition::Update (0x00E0F680) calls TrackType1::ApplyTransitionMixParams (0x00E0F930,
// VT_TrackType1 0x061DA120 +0xA8) to ramp outgoing/incoming streaming music tracks (-6..-100 dB
// + HPF/LPF/2-band EQ sweeps). Substituting neutral unity RadioTrackMixParams ONLY for the active
// custom sound_id eliminates mid-song crossfade dips & filter muffling while preserving station
// mute, g_RadioAudioEntity interactive-score fades, user radio volume, 3D car spatialization/door
// muffling (0x0245CB80), and pause/cutscene/dialogue ducking 100%.

void __fastcall detour_apply_transition_mix(void* radio_track, const RadioTrackMixParams* mix_params)
{
    ActiveHookScope hook_scope;
    const auto orig_fn = std::atomic_ref<RadioTrackApplyMixFn>(g_orig_apply_mix).load(std::memory_order_acquire);
    if (!orig_fn) return;

    if (!g_shutting_down.load(std::memory_order_acquire) &&
        radio_track && mix_params &&
        g_cfg.enabled.load(std::memory_order_relaxed) &&
        g_mixer_active.load(std::memory_order_acquire)) {
        const uint16_t target_id = g_target_sound_id.load(std::memory_order_acquire);
        if (target_id != 0xFFFFu) {
            const uint64_t tr_addr = reinterpret_cast<uint64_t>(radio_track);
            void* sync_obj = nullptr;
            uint16_t sid = 0xFFFFu;
            if (safe_read_pod(tr_addr + kOffTrackSyncPtr, sync_obj) && sync_obj &&
                safe_read_pod(reinterpret_cast<uint64_t>(sync_obj) + kOffTrackSyncSoundId, sid) &&
                sid == target_id) {
                g_mix_overrides_applied.fetch_add(1u, std::memory_order_relaxed);
                orig_fn(radio_track, &kNeutralRadioTrackMixParams);
                return;
            }
        }
    }

    orig_fn(radio_track, mix_params);
}

// ---- Hook 5: Neutralize DJ talkover ducking on active custom station (0x00B18800) ------------
// TrackType1::ApplyMix (0x00B182F0) -> 0x00B187A0 -> TrackType3::GetDuckingDb (0x00B18800) reads
// [TrackType3Outer + 0x130] negative dB ducking whenever a vanilla DJ talks over the station's
// sync_obj ([TrackType3Outer + 0x88]). Returning 0.0f ONLY for the active custom WP_SOUND_ID
// keeps custom tracks at exact 0.00 dB across DJ chatter while leaving vanilla stations untouched.

float __fastcall detour_track3_get_ducking_db(void* track3_outer)
{
    ActiveHookScope hook_scope;
    const auto orig_fn = std::atomic_ref<Track3GetDuckingDbFn>(g_orig_dj_duck).load(std::memory_order_acquire);
    if (!orig_fn) return 0.0f;

    if (!g_shutting_down.load(std::memory_order_acquire) &&
        track3_outer &&
        g_cfg.enabled.load(std::memory_order_relaxed) &&
        g_mixer_active.load(std::memory_order_acquire)) {
        const uint16_t target_id = g_target_sound_id.load(std::memory_order_acquire);
        if (target_id != 0xFFFFu) {
            const uint64_t outer_addr = reinterpret_cast<uint64_t>(track3_outer);
            void* sync_obj = nullptr;
            uint16_t sid = 0xFFFFu;
            if (safe_read_pod(outer_addr + kOffTrack3OuterSyncPtr, sync_obj) && sync_obj &&
                safe_read_pod(reinterpret_cast<uint64_t>(sync_obj) + kOffTrackSyncSoundId, sid) &&
                sid == target_id) {
                g_dj_ducks_blocked.fetch_add(1u, std::memory_order_relaxed);
                return 0.0f;
            }
        }
    }

    return orig_fn(track3_outer);
}

// ---- Script tick (world hygiene, station/track detection, optional foreground hotkeys) --------

void poll_optional_hotkeys(uint64_t now_ms)
{
    const int toggle_vk = g_cfg.toggle_vk.load(std::memory_order_relaxed);
    const int reload_vk = g_cfg.reload_vk.load(std::memory_order_relaxed);
    const int next_vk   = g_cfg.next_track_vk.load(std::memory_order_relaxed);
    if (toggle_vk <= 0 && reload_vk <= 0 && next_vk <= 0) return;

    if ((now_ms - g_last_key_poll_ms) < 50u) return;
    g_last_key_poll_ms = now_ms;

    const bool fg = is_game_foreground();

    if (toggle_vk > 0) {
        const bool down = fg && ((GetAsyncKeyState(toggle_vk) & 0x8000) != 0);
        if (down && !g_toggle_was_down) {
            const bool next = !g_cfg.enabled.load(std::memory_order_relaxed);
            g_cfg.enabled.store(next, std::memory_order_relaxed);
            log_line(VISE_LOG_INFO, true, "toggled %s via hotkey (vk=0x%02X)", next ? "ON" : "OFF", toggle_vk);
            if (!next) stop_custom_playback(true);
        }
        g_toggle_was_down = down;
    }

    if (reload_vk > 0) {
        const bool down = fg && ((GetAsyncKeyState(reload_vk) & 0x8000) != 0);
        if (down && !g_reload_was_down) {
            stop_custom_playback(true);
            scan_library();
            enqueue_library_duration_probes();
        }
        g_reload_was_down = down;
    }

    if (next_vk > 0) {
        const bool down = fg && ((GetAsyncKeyState(next_vk) & 0x8000) != 0);
        if (down && !g_next_was_down && g_custom_playing && g_playing_bank_idx < g_station_banks.size()) {
            const uint16_t sid = g_target_sound_id.load(std::memory_order_acquire);
            if (sid != 0xFFFFu) {
                StationBank& bank = g_station_banks[g_playing_bank_idx];
                const BroadcastDecision dec = bank.clock.force_next_custom(
                    g_radio_clock_ms, bank.tracks, bank.selector,
                    g_cfg.shuffle.load(std::memory_order_relaxed));
                if (dec.play_custom) {
                    start_custom_track_at(g_playing_bank_idx, dec.track_idx, dec.seek_ms,
                                          sid, g_last_track_text_id, /*resumed_same_track=*/false);
                }
            }
        }
        g_next_was_down = down;
    }
}

void VISE_CALL on_script_tick(void* /*user_data*/, double /*dt*/)
{
    ActiveTickScope tick_scope;
    if (g_shutting_down.load(std::memory_order_acquire)) return;
    const uint64_t now_ms = GetTickCount64();
    poll_optional_hotkeys(now_ms);

    // 100% zero-overhead pass-through when disabled or library has zero custom tracks.
    if (!g_cfg.enabled.load(std::memory_order_relaxed) || g_total_custom_tracks == 0) {
        if (g_custom_playing) stop_custom_playback(true);
        return;
    }

    // Poll at ~60 Hz (16 ms) while in a vehicle or actively playing custom radio so station tunes,
    // HUD updates, and EOF handoffs have zero perceptible lag; 50 ms on foot with no active car.
    const uint64_t poll_interval_ms = (g_custom_playing || g_last_player_veh.valid()) ? 16u : 50u;
    if ((now_ms - g_last_poll_ms) < poll_interval_ms) return;
    g_last_poll_ms = now_ms;

    // Periodic 300s changed-only counter summary (survives TerminateProcess exits).
    if (g_last_summary_ms == 0u) {
        g_last_summary_ms = now_ms;
    } else if ((now_ms - g_last_summary_ms) >= 300000u) {
        g_last_summary_ms = now_ms;
        const uint64_t cur_frames = g_mixer_frames_injected.load(std::memory_order_relaxed);
        const uint64_t cur_muted  = g_mixer_secondary_muted.load(std::memory_order_relaxed);
        const uint64_t cur_wph    = g_mixer_wp_handoffs.load(std::memory_order_relaxed);
        const uint64_t cur_hud    = g_hud_overrides_served.load(std::memory_order_relaxed);
        const uint64_t cur_mix    = g_mix_overrides_applied.load(std::memory_order_relaxed);
        const uint64_t cur_dj     = g_dj_ducks_blocked.load(std::memory_order_relaxed);
        const uint64_t cur_seeks  = g_live_seeks_performed.load(std::memory_order_relaxed);
        if (cur_frames != g_last_sum_frames || cur_muted != g_last_sum_muted ||
            cur_wph != g_last_sum_wp_handoffs || cur_hud != g_last_sum_hud ||
            cur_mix != g_last_sum_mix_overrides || cur_dj != g_last_sum_dj_ducks ||
            cur_seeks != g_last_sum_seeks || g_custom_tracks_started != g_last_sum_tracks) {
            g_last_sum_frames        = cur_frames;
            g_last_sum_muted         = cur_muted;
            g_last_sum_wp_handoffs   = cur_wph;
            g_last_sum_hud           = cur_hud;
            g_last_sum_mix_overrides = cur_mix;
            g_last_sum_dj_ducks      = cur_dj;
            g_last_sum_seeks         = cur_seeks;
            g_last_sum_tracks        = g_custom_tracks_started;
            log_line(VISE_LOG_INFO, false,
                     "periodic summary: tracks=%llu mixer_blocks=%llu secondary_muted=%llu wp_handoffs=%llu hud_overrides=%llu mix_overrides=%llu dj_ducks_blocked=%llu seeks=%llu last_headroom=%+.2fdB",
                     static_cast<unsigned long long>(g_custom_tracks_started),
                     static_cast<unsigned long long>(cur_frames),
                     static_cast<unsigned long long>(cur_muted),
                     static_cast<unsigned long long>(cur_wph),
                     static_cast<unsigned long long>(cur_hud),
                     static_cast<unsigned long long>(cur_mix),
                     static_cast<unsigned long long>(cur_dj),
                     static_cast<unsigned long long>(cur_seeks),
                     g_debug_last_headroom_db.load(std::memory_order_relaxed));
        }
    }

    // Drain any asynchronously probed track durations from the background worker thread.
    drain_probed_durations();

    // Rule 4: save-reload, cutscene, loading screen, and protagonist-switch hygiene.
    if (invoke_bool_0(kNatIsLoadingScreenActive, true)) {
        g_last_player_veh      = {};
        g_attached_outside_veh = false;
        g_last_clock_wall_ms   = 0u;
        stop_custom_playback(true);
        reset_all_station_clocks();
        return;
    }
    if (invoke_bool_0(kNatIsCutscenePlaying, false) ||
        invoke_bool_0(kNatIsPlayerSwitchInProgress, false)) {
        g_last_player_veh      = {};
        g_attached_outside_veh = false;
        g_last_clock_wall_ms   = 0u;
        stop_custom_playback(true);
        return;
    }

    const int32_t player_idx = invoke_i32_0(kNatGetPlayerIndex, -1);
    if (player_idx < 0 || !invoke_bool_i32(kNatIsPlayerPlaying, player_idx, false)) {
        g_last_player_veh      = {};
        g_attached_outside_veh = false;
        g_last_clock_wall_ms   = 0u;
        stop_custom_playback(true);
        return;
    }

    const vise::NativeHandle ped = invoke_handle_0(kNatPlayerPedId);
    if (!ped.valid() || !invoke_bool_handle(kNatDoesEntityExist, ped, false)) {
        g_last_player_veh      = {};
        g_attached_outside_veh = false;
        g_last_clock_wall_ms   = 0u;
        stop_custom_playback(true);
        return;
    }
    // Catch instant protagonist switch / save reload even if IS_PLAYER_SWITCH_IN_PROGRESS didn't fire.
    if ((g_last_player_ped_lo != 0u || g_last_player_ped_hi != 0u) &&
        (ped.lo != g_last_player_ped_lo || ped.hi != g_last_player_ped_hi)) {
        g_last_player_veh      = {};
        g_attached_outside_veh = false;
        stop_custom_playback(true);
    }
    g_last_player_ped_lo = ped.lo;
    g_last_player_ped_hi = ped.hi;

    // Advance continuous pause-safe live broadcast clock: freeze while pause menu is active
    // AND clamp dt <=250 ms per tick so station time never drifts across pause menus or hitches.
    const bool game_paused = (invoke_i32_0(kNatGetPauseStateFlags, 0) != 0);
    if (game_paused || g_last_clock_wall_ms == 0u || now_ms < g_last_clock_wall_ms) {
        g_last_clock_wall_ms = now_ms;
    } else {
        const uint64_t dt_ms = (std::min<uint64_t>)(now_ms - g_last_clock_wall_ms, 250u);
        g_radio_clock_ms += dt_ms;
        g_last_clock_wall_ms = now_ms;
    }

    const vise::NativeHandle veh = invoke_handle_hb(kNatGetVehiclePedIsUsing, ped, false);
    g_player_ped_lo.store(ped.lo, std::memory_order_release);
    g_player_ped_hi.store(ped.hi, std::memory_order_release);

    const vise::NativeHandle* outside_fallback = nullptr;
    if (veh.valid() && invoke_bool_handle(kNatDoesEntityExist, veh, false)) {
        g_last_player_veh = veh;
        g_player_veh_lo.store(veh.lo, std::memory_order_release);
        g_player_veh_hi.store(veh.hi, std::memory_order_release);
        g_prev_veh_lo.store(veh.lo, std::memory_order_release);
        g_prev_veh_hi.store(veh.hi, std::memory_order_release);
    } else if (g_last_player_veh.valid() &&
               invoke_bool_handle(kNatDoesEntityExist, g_last_player_veh, false) &&
               invoke_bool_handle_b(kNatGetEntityRadioIsOn, g_last_player_veh, false, false)) {
        // Player exited car (e.g., double-tap Y) with engine/radio still running and audible!
        outside_fallback = &g_last_player_veh;
        g_player_veh_lo.store(g_last_player_veh.lo, std::memory_order_release);
        g_player_veh_hi.store(g_last_player_veh.hi, std::memory_order_release);
        g_prev_veh_lo.store(g_last_player_veh.lo, std::memory_order_release);
        g_prev_veh_hi.store(g_last_player_veh.hi, std::memory_order_release);
    } else {
        if (g_attached_outside_veh) {
            g_attached_outside_veh = false;
            log_line(VISE_LOG_INFO, false, "detached from vehicle outside speakers (radio off or out of audible range)");
        }
        g_last_player_veh = {};
        g_player_veh_lo.store(0u, std::memory_order_release);
        g_player_veh_hi.store(0u, std::memory_order_release);
        g_prev_veh_lo.store(0u, std::memory_order_release);
        g_prev_veh_hi.store(0u, std::memory_order_release);
    }

    if (invoke_bool_0(kNatIsRadioRetuning, false)) {
        stop_custom_playback(true);
        return;
    }

    const RadioProbe rp = probe_player_radio(outside_fallback);
    if (!rp.radio_on || rp.station_hash == 0u) {
        if (g_attached_outside_veh) {
            g_attached_outside_veh = false;
            log_line(VISE_LOG_INFO, false, "detached from vehicle outside speakers (slot inactive)");
        }
        stop_custom_playback(true);
        return;
    }

    if (rp.from_outside_veh && !g_attached_outside_veh) {
        g_attached_outside_veh = true;
        log_line(VISE_LOG_INFO, false, "continuing custom radio on vehicle outside 3D speakers (station=0x%08X)", rp.station_hash);
    } else if (!rp.from_outside_veh && g_attached_outside_veh) {
        g_attached_outside_veh = false;
        log_line(VISE_LOG_INFO, false, "re-attached custom radio inside vehicle (station=0x%08X)", rp.station_hash);
    }

    // Observe real loaded radio track text labels for VISE::_SET_TEXT_LABEL HUD overrides.
    if (rp.track_text_id > 1u) {
        record_observed_radio_text_id(rp.track_text_id);
    }

    // Look up whether this station has any custom tracks (100% pass-through if empty!).
    const auto bank_it = g_hash_to_bank.find(rp.station_hash);
    if (bank_it == g_hash_to_bank.end()) {
        stop_custom_playback(true);
        g_last_station_hash = rp.station_hash;
        return;
    }

    const size_t bank_idx = bank_it->second;
    StationBank& bank = g_station_banks[bank_idx];

    // Did the player tune to a different station?
    const bool station_changed = (rp.station_hash != g_last_station_hash);
    if (station_changed) {
        stop_custom_playback(false);
        g_last_station_hash     = rp.station_hash;
        g_last_track_sound_hash = 0u;
        g_last_track_text_id    = 0u;
        g_pending_station_tune  = true;
        g_last_orig_song_hash.store(0u, std::memory_order_release);
    }

    // Handle active custom playback: ALWAYS check error_generation() and eof_generation() BEFORE
    // the sound_id == 0xFFFFu grace wait so EOF never stalls behind a transient vanilla gap
    // (fixes silent dead air during parked/idle-camera transitions).
    if (g_custom_playing) {
        // Backfill exact duration from decoder if this track started before background probe reached it.
        if (g_playing_bank_idx < g_station_banks.size() &&
            g_playing_track_idx < g_station_banks[g_playing_bank_idx].tracks.size()) {
            auto& active_bank = g_station_banks[g_playing_bank_idx];
            if (active_bank.tracks[g_playing_track_idx].duration_ms == 0u) {
                const uint64_t opened_dur = g_streamer.last_opened_duration_ms(g_playing_gen);
                if (opened_dur > 0u) {
                    active_bank.tracks[g_playing_track_idx].duration_ms = opened_dur;
                    active_bank.clock.update_active_duration(g_playing_track_idx, opened_dur);
                }
            }
        }

        // 1. Check decoder open/0-frame error on current generation -> quarantine & roll over cleanly.
        if (g_streamer.error_generation() == g_playing_gen) {
            std::string failed_name = "<unknown>";
            if (g_playing_bank_idx < g_station_banks.size() &&
                g_playing_track_idx < g_station_banks[g_playing_bank_idx].tracks.size()) {
                auto& bad_tr = g_station_banks[g_playing_bank_idx].tracks[g_playing_track_idx];
                bad_tr.failed = true;
                failed_name = bad_tr.filename_utf8;
            }
            log_line(VISE_LOG_WARN, true,
                     "quarantining unreadable track '%s' (gen=%llu)",
                     failed_name.c_str(),
                     static_cast<unsigned long long>(g_playing_gen));
            stop_custom_playback(false);
            if (rp.sound_id != 0xFFFFu) {
                const BroadcastDecision dec = bank.clock.force_next_custom(
                    g_radio_clock_ms, bank.tracks, bank.selector,
                    g_cfg.shuffle.load(std::memory_order_relaxed));
                if (!dec.play_custom ||
                    !start_custom_track_at(bank_idx, dec.track_idx, dec.seek_ms,
                                           rp.sound_id, rp.track_text_id, /*resumed_same_track=*/false)) {
                    g_last_track_sound_hash = rp.track_sound_hash;
                    g_last_track_text_id    = rp.track_text_id;
                }
            } else {
                g_pending_next_custom = true;
            }
            return;
        }

        // 2. Check natural EOF BEFORE sound_id == 0xFFFFu grace return so EOF transitions
        //    immediately with zero dead air in driving, parked, idle-camera, and outside-car states.
        if (g_streamer.eof_generation() == g_playing_gen) {
            if (g_cfg.debug_log.load(std::memory_order_relaxed)) {
                log_line(VISE_LOG_DEBUG, false, "custom track finished (gen=%llu sound_id=%u)",
                         static_cast<unsigned long long>(g_playing_gen),
                         static_cast<unsigned>(rp.sound_id));
            }
            const BroadcastDecision dec = bank.clock.advance_next_slot(
                g_radio_clock_ms,
                bank.tracks,
                bank.selector,
                g_cfg.shuffle.load(std::memory_order_relaxed),
                is_always_custom_station(bank),
                [&]() { return should_inject_custom_track(bank); });

            if (dec.play_custom) {
                if (rp.sound_id != 0xFFFFu) {
                    if (!start_custom_track_at(bank_idx, dec.track_idx, dec.seek_ms,
                                               rp.sound_id, rp.track_text_id, /*resumed_same_track=*/false)) {
                        stop_custom_playback(false);
                    }
                } else {
                    stop_custom_playback(false);
                    g_pending_next_custom = true;
                }
            } else {
                // Smoothly release vanilla ducking back to 1.0x on the already-streaming live
                // vanilla wave player (0 ms dead air; avoids SKIP_RADIO_FORWARD +300s seek stalls).
                stop_custom_playback(false);
                g_last_track_sound_hash = rp.track_sound_hash;
                g_last_track_text_id    = rp.track_text_id;
                if (g_cfg.advance_vanilla_on_end.load(std::memory_order_relaxed)) {
                    invoke_void_0(kNatSkipRadioForward);
                }
            }
            return;
        }

        // 3. Self-heal HUD label hash if underlying vanilla track shifted onto the exact hash we own.
        if (g_hud_collision_detected.exchange(false, std::memory_order_acq_rel) &&
            !g_active_hud_title.empty()) {
            publish_hud_text(g_active_hud_title, g_active_hud_artist, rp.track_text_id);
        }

        // 4. Survive transient sound_id == 0xFFFFu vanilla track-to-track gaps on the same station.
        if (rp.sound_id == 0xFFFFu) {
            if (g_sound_id_missing_since_ms == 0u) {
                g_sound_id_missing_since_ms = now_ms;
            }
            if ((now_ms - g_sound_id_missing_since_ms) > kSoundIdGraceMs) {
                log_line(VISE_LOG_WARN, false,
                         "radio wave sound_id stayed invalid for >%llums — stopping custom track",
                         static_cast<unsigned long long>(kSoundIdGraceMs));
                stop_custom_playback(true);
            }
            return;
        }
        g_sound_id_missing_since_ms = 0u;

        // Keep following the active sound_id on the SAME station so our custom song plays in full
        // even if the underlying vanilla track ended earlier!
        const uint16_t prev_sid = g_target_sound_id.load(std::memory_order_acquire);
        if (prev_sid != rp.sound_id) {
            g_target_sound_id.store(rp.sound_id, std::memory_order_release);
            g_sound_id_handoffs.fetch_add(1u, std::memory_order_relaxed);
            log_line(VISE_LOG_INFO, false,
                     "mid-song vanilla sound_id handoff: %u -> %u (track_vol=%+.2fdB last_headroom=%+.2fdB)",
                     static_cast<unsigned>(prev_sid),
                     static_cast<unsigned>(rp.sound_id),
                     rp.track_mix_vol_db,
                     g_debug_last_headroom_db.load(std::memory_order_relaxed));
        }
        if (rp.track_mix_vol_db < -0.01f) {
            reset_active_track_mix_if_dipped(outside_fallback, rp.sound_id);
        }
        return;
    }

    if (rp.sound_id == 0xFFFFu) {
        return;
    }

    // If a chained custom track was waiting for a brief sound_id == 0xFFFFu gap to clear, launch it now.
    if (g_pending_next_custom) {
        g_pending_next_custom   = false;
        g_last_track_sound_hash = rp.track_sound_hash;
        g_last_track_text_id    = rp.track_text_id;
        const BroadcastDecision dec = bank.clock.resolve_at(
            g_radio_clock_ms,
            bank.tracks,
            bank.selector,
            g_cfg.shuffle.load(std::memory_order_relaxed),
            /*always_custom=*/true,
            []() { return true; });
        if (dec.play_custom &&
            start_custom_track_at(bank_idx, dec.track_idx, dec.seek_ms,
                                  rp.sound_id, rp.track_text_id, dec.resumed_same_track) &&
            rp.track_mix_vol_db < -0.01f) {
            reset_active_track_mix_if_dipped(outside_fallback, rp.sound_id);
        }
        return;
    }

    // Not currently playing custom audio:
    //   - On station tune / car re-entry (`station_changed`): consult this station's continuous
    //     live BroadcastClock FIRST so returning to a station resumes the EXACT SAME SONG at its
    //     live broadcast offset (or rolls naturally along the schedule if past EOF)!
    //   - On vanilla track change while already tuned (`track_changed`): advance to next broadcast slot.
    const bool is_music_track = (rp.track_text_id > 1u);
    const bool allow_slot = bank.is_custom_only || is_music_track ||
                            g_cfg.replace_dj_chatter.load(std::memory_order_relaxed);
    const bool track_changed = (rp.track_sound_hash != 0u && rp.track_sound_hash != g_last_track_sound_hash) ||
                               (rp.track_text_id > 1u && rp.track_text_id != g_last_track_text_id);

    if (station_changed || g_pending_station_tune) {
        g_pending_station_tune  = false;
        g_last_track_sound_hash = rp.track_sound_hash;
        g_last_track_text_id    = rp.track_text_id;
        const bool already_custom_on_air = bank.clock.state().initialized && bank.clock.state().active_is_custom;
        if (already_custom_on_air || allow_slot) {
            const BroadcastDecision dec = bank.clock.resolve_at(
                g_radio_clock_ms,
                bank.tracks,
                bank.selector,
                g_cfg.shuffle.load(std::memory_order_relaxed),
                is_always_custom_station(bank),
                [&]() { return should_inject_custom_track(bank); });
            if (dec.play_custom) {
                if (start_custom_track_at(bank_idx, dec.track_idx, dec.seek_ms,
                                          rp.sound_id, rp.track_text_id, dec.resumed_same_track) &&
                    rp.track_mix_vol_db < -0.01f) {
                    reset_active_track_mix_if_dipped(outside_fallback, rp.sound_id);
                }
            }
        }
    } else if (track_changed) {
        g_last_track_sound_hash = rp.track_sound_hash;
        g_last_track_text_id    = rp.track_text_id;
        if (allow_slot) {
            const BroadcastDecision dec = bank.clock.advance_next_slot(
                g_radio_clock_ms,
                bank.tracks,
                bank.selector,
                g_cfg.shuffle.load(std::memory_order_relaxed),
                is_always_custom_station(bank),
                [&]() { return should_inject_custom_track(bank); });
            if (dec.play_custom) {
                if (start_custom_track_at(bank_idx, dec.track_idx, dec.seek_ms,
                                          rp.sound_id, rp.track_text_id, /*resumed_same_track=*/false) &&
                    rp.track_mix_vol_db < -0.01f) {
                    reset_active_track_mix_if_dipped(outside_fallback, rp.sound_id);
                }
            }
        } else {
            bank.clock.mark_vanilla_on_air(g_radio_clock_ms);
        }
    }
}

// ---- Rollback & clean shutdown ----------------------------------------------------------------

bool rollback_registrations()
{
    g_shutting_down.store(true, std::memory_order_release);
    stop_custom_playback(true, /*allow_natives=*/false);

    if (vise_handle_valid(g_tick_handle)) {
        g_host.unregister_tick(g_tick_handle);
        g_tick_handle = {};
    }
    if (vise_handle_valid(g_hook_dj_duck)) {
        g_host.unregister_hook(g_hook_dj_duck);
        g_hook_dj_duck = {};
    }
    if (vise_handle_valid(g_hook_apply_mix)) {
        g_host.unregister_hook(g_hook_apply_mix);
        g_hook_apply_mix = {};
    }
    if (vise_handle_valid(g_hook_artist_text)) {
        g_host.unregister_hook(g_hook_artist_text);
        g_hook_artist_text = {};
    }
    if (vise_handle_valid(g_hook_song_text)) {
        g_host.unregister_hook(g_hook_song_text);
        g_hook_song_text = {};
    }
    if (vise_handle_valid(g_hook_generate)) {
        g_host.unregister_hook(g_hook_generate);
        g_hook_generate = {};
    }

    // Brief grace period after unregistering hooks to close any prologue-preemption window,
    // followed by a bounded quiesce drain across BOTH hook detours and script ticks.
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
    for (int i = 0; i < 150 &&
         (g_hook_in_flight.load(std::memory_order_acquire) != 0u ||
          g_tick_in_flight.load(std::memory_order_acquire) != 0u); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    g_streamer.shutdown();

    const bool drained = (g_hook_in_flight.load(std::memory_order_acquire) == 0u &&
                          g_tick_in_flight.load(std::memory_order_acquire) == 0u);
    if (drained) {
        std::atomic_ref<WavePlayerGenerateFn>(g_orig_generate).store(nullptr, std::memory_order_release);
        std::atomic_ref<FindEntityRadioTextFn>(g_orig_song_text).store(nullptr, std::memory_order_release);
        std::atomic_ref<FindEntityRadioTextFn>(g_orig_artist_text).store(nullptr, std::memory_order_release);
        std::atomic_ref<RadioTrackApplyMixFn>(g_orig_apply_mix).store(nullptr, std::memory_order_release);
        std::atomic_ref<Track3GetDuckingDbFn>(g_orig_dj_duck).store(nullptr, std::memory_order_release);
        g_nat_set_text_label    = 0u;
        g_nat_clear_text_label  = 0u;
        g_get_player_radio_slot = nullptr;
        g_resolve_entity_handle = nullptr;
        g_get_entity_radio_slot = nullptr;
        g_get_current_track     = nullptr;
        g_get_track_text_id     = nullptr;
        g_audio_lock            = nullptr;
        g_audio_unlock          = nullptr;
        g_image_base            = 0;
        g_image_size            = 0;
        {
            std::lock_guard<std::mutex> lock(g_dur_mutex);
            g_pending_durations.clear();
        }
        g_station_banks.clear();
        g_hash_to_bank.clear();
        g_total_custom_tracks        = 0;
        g_library_epoch              = 0u;
        g_radio_clock_ms             = 0u;
        g_last_clock_wall_ms         = 0u;
        g_hud_pool.reset_all();
        g_last_orig_song_hash.store(0u, std::memory_order_release);
        g_hud_collision_detected.store(false, std::memory_order_release);
        g_prev_veh_lo.store(0u, std::memory_order_release);
        g_prev_veh_hi.store(0u, std::memory_order_release);
        g_last_player_ped_lo         = 0u;
        g_last_player_ped_hi         = 0u;
        g_last_player_veh            = {};
        g_attached_outside_veh       = false;
        g_pending_next_custom        = false;
        g_pending_station_tune       = false;
        g_pacer.reset_all();
    }
    return drained;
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
    open_log_file(dir + L"CustomRadio.log");
    log_line(VISE_LOG_INFO, true, "CustomRadio v%s initializing (VISE ABI %u.%u)",
             kPluginVersion,
             static_cast<unsigned>(host->abi_major),
             static_cast<unsigned>(host->abi_minor));

    load_config(dir + L"CustomRadio.ini");
    g_resolved_root_dir = resolve_custom_radio_root(dir);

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
                 "unsupported game binary (timestamp=0x%08X size=%llu; expected 0x%08X / %llu) — staying inert",
                 img.coff_timestamp,
                 static_cast<unsigned long long>(img.image_size),
                 kExpectedCoffTimestamp,
                 static_cast<unsigned long long>(kExpectedImageSize));
        return VISE_OK;
    }

    g_image_base = img.base_address;
    g_image_size = img.image_size;

    // Verify all 1.0.2.1 hook & helper prologues + VT_WAVE_PLAYER + VT_TrackType1 before installing a single hook.
    if (!verify_vtable_slots() ||
        !verify_signature("audWavePlayer::GenerateFrame",          kRvaWavePlayerGenerate,        kSigWavePlayerGenerate) ||
        !verify_signature("FindEntityRadioSongText",               kRvaFindEntityRadioSongText,   kSigFindEntityRadioSongText) ||
        !verify_signature("FindEntityRadioArtistText",             kRvaFindEntityRadioArtistText, kSigFindEntityRadioArtistText) ||
        !verify_signature("TrackType1::ApplyTransitionMixParams",  kRvaTrack1ApplyMix,            kSigTrack1ApplyMix) ||
        !verify_signature("TrackType3::GetDuckingDb",              kRvaTrack3GetDuckingDb,        kSigTrack3GetDuckingDb) ||
        !verify_signature("GetPlayerRadioSlot",                    kRvaGetPlayerRadioSlot,        kSigGetPlayerRadioSlot) ||
        !verify_signature("ResolveEntityHandle",                   kRvaResolveEntityHandle,       kSigResolveEntityHandle) ||
        !verify_signature("GetEntityRadioSlot",                    kRvaGetEntityRadioSlot,        kSigGetEntityRadioSlot) ||
        !verify_signature("GetCurrentTrack_Tramp",                 kRvaGetCurrentTrack,           kSigGetCurrentTrackTramp) ||
        !verify_signature("GetCurrentTrack_Body",                  kRvaGetCurrentTrackBody,       kSigGetCurrentTrackBody) ||
        !verify_signature("GetTrackTextId",                        kRvaGetTrackTextId,            kSigGetTrackTextId) ||
        !verify_signature("AudioScriptLock",                       kRvaAudioLock,                 kSigAudioLock) ||
        !verify_signature("AudioScriptUnlock",                     kRvaAudioUnlock,               kSigAudioUnlock) ||
        !verify_signature("GenerateFrameReadMix",                  kRvaGenerateFrameReadMix,      kSigGenerateFrameReadMix) ||
        !verify_signature("MixBuffersIncFrame",                    kRvaMixBuffersIncFrame,        kSigMixBuffersIncFrame)) {
        return VISE_OK;
    }

    // Resolve VISE's built-in text label override natives (avoids colliding with VISE's CText::FindEntry hook).
    uint64_t nat_set = 0u, nat_clr = 0u;
    if (api.resolve_native_name("VISE::_SET_TEXT_LABEL", &nat_set) == VISE_OK &&
        api.resolve_native_name("VISE::_CLEAR_TEXT_LABEL", &nat_clr) == VISE_OK) {
        g_nat_set_text_label   = nat_set;
        g_nat_clear_text_label = nat_clr;
    }

    // Bind verified helper function pointers.
    g_get_player_radio_slot = reinterpret_cast<GetPlayerRadioSlotFn>(g_image_base + kRvaGetPlayerRadioSlot);
    g_resolve_entity_handle = reinterpret_cast<ResolveEntityHandleFn>(g_image_base + kRvaResolveEntityHandle);
    g_get_entity_radio_slot = reinterpret_cast<GetEntityRadioSlotFn>(g_image_base + kRvaGetEntityRadioSlot);
    g_get_current_track     = reinterpret_cast<GetCurrentTrackFn>(g_image_base + kRvaGetCurrentTrack);
    g_get_track_text_id     = reinterpret_cast<GetTrackTextIdFn>(g_image_base + kRvaGetTrackTextId);
    g_audio_lock            = reinterpret_cast<AudioLockFn>(g_image_base + kRvaAudioLock);
    g_audio_unlock          = reinterpret_cast<AudioUnlockFn>(g_image_base + kRvaAudioUnlock);

    // Scan drop-in station folders before arming audio worker & hooks.
    scan_library();

    // Start background decoder/resampler thread (Media Foundation + WAV fallback) and enqueue
    // asynchronous duration probes so VISE_PLUGIN_ENTRY stays instant (<15 ms).
    g_streamer.start([](bool is_warn, const std::string& msg) {
        log_line(is_warn ? VISE_LOG_WARN : VISE_LOG_INFO, is_warn, "[worker] %s", msg.c_str());
    });
    enqueue_library_duration_probes();

    // Install all 5 binary-verified VISE ABI 1.6+ hooks (fail-closed rollback on any failure).
    auto st = api.register_hook<uint8_t(__fastcall)(void*)>(
        kRvaWavePlayerGenerate,
        &detour_generate_frame,
        &g_orig_generate,
        &g_hook_generate,
        std::span<const uint8_t>(kSigWavePlayerGenerate));
    if (st != VISE_OK || !g_orig_generate) {
        log_line(VISE_LOG_ERROR, true, "register_hook(audWavePlayer::GenerateFrame) failed (%s) — rolling back", vise_status_name(st));
        rollback_registrations();
        return VISE_OK;
    }

    st = api.register_hook<uint32_t(__fastcall)(const void*)>(
        kRvaFindEntityRadioSongText,
        &detour_find_song_text,
        &g_orig_song_text,
        &g_hook_song_text,
        std::span<const uint8_t>(kSigFindEntityRadioSongText));
    if (st != VISE_OK || !g_orig_song_text) {
        log_line(VISE_LOG_ERROR, true, "register_hook(FindEntityRadioSongText) failed (%s) — rolling back", vise_status_name(st));
        rollback_registrations();
        return VISE_OK;
    }

    st = api.register_hook<uint32_t(__fastcall)(const void*)>(
        kRvaFindEntityRadioArtistText,
        &detour_find_artist_text,
        &g_orig_artist_text,
        &g_hook_artist_text,
        std::span<const uint8_t>(kSigFindEntityRadioArtistText));
    if (st != VISE_OK || !g_orig_artist_text) {
        log_line(VISE_LOG_ERROR, true, "register_hook(FindEntityRadioArtistText) failed (%s) — rolling back", vise_status_name(st));
        rollback_registrations();
        return VISE_OK;
    }

    st = api.register_hook<void(__fastcall)(void*, const RadioTrackMixParams*)>(
        kRvaTrack1ApplyMix,
        &detour_apply_transition_mix,
        &g_orig_apply_mix,
        &g_hook_apply_mix,
        std::span<const uint8_t>(kSigTrack1ApplyMix));
    if (st != VISE_OK || !g_orig_apply_mix) {
        log_line(VISE_LOG_ERROR, true, "register_hook(TrackType1::ApplyTransitionMixParams) failed (%s) — rolling back", vise_status_name(st));
        rollback_registrations();
        return VISE_OK;
    }

    st = api.register_hook<float(__fastcall)(void*)>(
        kRvaTrack3GetDuckingDb,
        &detour_track3_get_ducking_db,
        &g_orig_dj_duck,
        &g_hook_dj_duck,
        std::span<const uint8_t>(kSigTrack3GetDuckingDb));
    if (st != VISE_OK || !g_orig_dj_duck) {
        log_line(VISE_LOG_ERROR, true, "register_hook(TrackType3::GetDuckingDb) failed (%s) — rolling back", vise_status_name(st));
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
             "hooked 5/5 custom radio hooks (GenerateFrame=0x00034EB0 #%u, SongText=0x04C0BBD0 #%u, ArtistText=0x04C0BD00 #%u, Track1Mix=0x00E0F930 #%u, Track3DjDuck=0x00B18800 #%u, tick=#%u, vise_text_labels=%s, stations=%zu, tracks=%zu, zero DX12 hooks)",
             g_hook_generate.id,
             g_hook_song_text.id,
             g_hook_artist_text.id,
             g_hook_apply_mix.id,
             g_hook_dj_duck.id,
             g_tick_handle.id,
             (g_nat_set_text_label != 0u && g_nat_clear_text_label != 0u) ? "ready" : "unavailable",
             g_station_banks.size(),
             g_total_custom_tracks);
    return VISE_OK;
}

VISE_PLUGIN_SHUTDOWN(const vise_host_api_v1* host)
{
    if (g_host.get() != host) return;

    log_line(VISE_LOG_INFO, true,
             "shutting down (mixer_blocks=%llu secondary_muted=%llu wp_handoffs=%llu hud_overrides=%llu mix_overrides=%llu dj_ducks_blocked=%llu seeks=%llu last_headroom=%+.2fdB)",
             static_cast<unsigned long long>(g_mixer_frames_injected.load()),
             static_cast<unsigned long long>(g_mixer_secondary_muted.load()),
             static_cast<unsigned long long>(g_mixer_wp_handoffs.load()),
             static_cast<unsigned long long>(g_hud_overrides_served.load()),
             static_cast<unsigned long long>(g_mix_overrides_applied.load()),
             static_cast<unsigned long long>(g_dj_ducks_blocked.load()),
             static_cast<unsigned long long>(g_live_seeks_performed.load()),
             g_debug_last_headroom_db.load(std::memory_order_relaxed));
    const bool drained = rollback_registrations();
    if (drained) {
        g_host = vise::Host(nullptr);
    }
    close_log_file();
}
